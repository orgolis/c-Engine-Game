// A program is looked at from another one (profiler/watch.h).
#include "profiler/capture.h"
#include "profiler/profiler.h"
#include "profiler/trace.h"
#include "profiler/watch.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>

namespace {
int failures = 0;
void check(const char* what, bool ok) {
    std::printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}
bool until(const std::function<bool()>& done) {
    for (int i = 0; i < 500; ++i) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}
}  // namespace

int main() {
    using gws::watch::Viewer;
    std::printf("watch_check\n");
    gws::trace::init_from_env();

    check("without being asked, no door is open", gws::watch::port() == 0);
    char self[] = "program", word[] = "--watch", no[] = "--port", number[] = "1";
    char* plain[] = {self, no, number};
    gws::watch::open_from(3, plain, "x");
    check("nor with other words behind the program's name", gws::watch::port() == 0);
    (void)word;

    check("it opens", gws::watch::open("a test\nof two lines", 0) && gws::watch::port() != 0);
    check("with a code of six digits", gws::watch::code().size() == 6);
    const std::string at = "127.0.0.1:" + std::to_string(gws::watch::port()), code = gws::watch::code();

    // The program that is looked at: frames with two zones and a counter.
    std::atomic<bool> stop{false};
    std::thread program([&stop] {
        for (int i = 0; !stop; ++i) {
            GWS_PROFILE_FRAME_BEGIN();
            {
                GWS_PROFILE_ZONE("outer");
                GWS_PROFILE_ZONE("inner \"quoted\"");
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            gws::trace::counter("things", i);
            GWS_PROFILE_FRAME_END();
        }
    });

    Viewer wrong;
    wrong.connect(at, "nonsense");
    check("a wrong code is refused", until([&] { return wrong.state() == Viewer::State::Off; }) && wrong.problem() == "the code is wrong");

    Viewer v;
    v.connect(" " + at + " ", code);
    check("the right one is let in", until([&] { return v.state() == Viewer::State::On; }));
    check("and reads who it is, in one line", v.name() == "a test of two lines");
    check("nothing was being recorded", !gws::trace::enabled());
    v.record(true);
    check("recording goes on from afar", until([&] { return gws::trace::enabled() && v.status().recording && v.status().frames > 20; }));

    Viewer second;
    second.connect(at, code);
    check("a second one is told that it is taken", until([&] { return second.state() == Viewer::State::Off; }) && second.problem() == "somebody else is looking at it");

    gws::trace::Capture c;
    std::string text;
    v.ask(20);
    check("a capture arrives", until([&] { return v.take(c, &text); }) && !v.waiting());
    check("with the frames asked for", c.frames.size() == 20);
    size_t inner = 0;
    for (const auto& t : c.tracks)
        for (const auto& z : t.zones) inner += std::string(z.name) == "inner \"quoted\"" && z.depth == 1;
    check("every zone in its place", inner == 20);
    check("and the counter", c.counters.count("things") == 1);
    check("its text is a file as the recorder writes it", text.rfind("{\"displayTimeUnit\"", 0) == 0 && text.find("\"frames\":20") != std::string::npos);
    check("it is taken once", !v.take(c));

    v.disconnect();
    check("when the viewer leaves, recording is as it was", until([&] { return !gws::trace::enabled(); }));
    v.connect(at, code);
    check("and the next one can come", until([&] { return v.state() == Viewer::State::On; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    const uint64_t before = v.status().frames;
    v.record(true);
    until([&] { return v.status().recording && v.status().frames > before + 20; });
    v.ask(1000);
    double longest = 0.0;
    check("a capture over the pause arrives", until([&] { return v.take(c); }) && c.frames.size() > 40);
    for (const auto& f : c.frames) longest = std::max(longest, f.dur_us / 1000.0);
    check("the time nothing was recorded is no frame", longest < 500.0);

    // A server sleeps until its next step is due: that is no work of its own.
    gws::trace::Capture asleep;
    gws::trace::CapTrack main_thread;
    main_thread.name = "main";
    double now = 0.0;
    for (int i = 0; i < 40; ++i) {
        const double wait = i == 20 ? 31000.0 : 15000.0;
        asleep.frames.push_back({uint64_t(i), now, wait + 100.0});
        main_thread.zones.push_back({"server.tick", now, 100.0, 0});
        main_thread.zones.push_back({"server.wait", now + 100.0, wait, 0});
        now += wait + 100.0;
    }
    asleep.tracks.push_back(main_thread);
    const auto slow = gws::trace::diagnose(asleep);
    check("a server that is woken late is not at work", slow.size() == 1 && slow[0].frame == 20 && slow[0].cause == gws::trace::Cause::Outside);
    gws::watch::close();
    check("a closed door is noticed", until([&] { return v.state() == Viewer::State::Off; }) && !v.problem().empty());
    v.connect(at, code);
    check("nobody there: it says so", until([&] { return v.state() == Viewer::State::Off; }) && v.problem().find("--watch") != std::string::npos);
    v.connect("", "");
    check("no address: it says so", v.state() == Viewer::State::Off && !v.problem().empty());

    stop = true;
    program.join();
    std::printf("\n%s watch_check\n", failures ? "FAIL" : "OK  ");
    return failures ? 1 : 0;
}
