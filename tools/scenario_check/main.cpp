// scenario_check: the half of scenario_run that needs no editor and no GPU --
// reading scenario files, reading and comparing pictures, reading the log,
// judging timings, and judging what a scenario expects of the game (playtest) --
// on made-up inputs with known answers. CI runs it; the rendering half needs a GPU and runs on a developer's machine.

#include "../scenario_run/scenario.h"

#include "playtest/play_tape.h"
#include "playtest/play_test.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace pt = schizo::playtest;
namespace sc = gws::scenario;
namespace tr = gws::trace;

static int g_failed = 0, g_passed = 0;
#define CHECK(cond, ...)                                                              \
    do {                                                                              \
        if (cond) { ++g_passed; }                                                     \
        else { ++g_failed; std::printf("FAIL %s:%d  ", __FILE__, __LINE__);           \
               std::printf(__VA_ARGS__); std::printf("\n"); }                         \
    } while (0)

static sc::Image noise_image(int w, int h, unsigned seed) {
    sc::Image img;
    img.w = w; img.h = h;
    img.bgr.resize(static_cast<size_t>(w) * h * 3);
    unsigned s = seed;
    for (auto& b : img.bgr) { s = s * 1664525u + 1013904223u; b = uint8_t(40 + (s >> 24) % 160); }
    return img;
}

static void parsing() {
    sc::Scenario s;
    std::string err;
    const char* text =
        "# a lake\n"
        "scene  = scenes/main.scene\n"
        "frames = 240   # then exit\n"
        "camera = 0, 30, 60,  0, 0, 0\n"
        "shots  = 240, 200\n"
        "env    = GWS_WATER_FFT=1\n"
        "env    = GWS_NO_FX\n"
        "max_changed = 0.5%\n"
        "perf = fail\n";
    CHECK(sc::parse(text, s, err), "parse: %s", err.c_str());
    CHECK(s.scene == "scenes/main.scene" && s.frames == 240, "scene/frames");
    CHECK(s.camera == "0,30,60,0,0,0", "camera normalised: %s", s.camera.c_str());
    CHECK(s.shot_frames() == std::vector<int>({200, 240}), "shots sorted");
    CHECK(s.env.size() == 2 && s.env[1].first == "GWS_NO_FX" && s.env[1].second == "1", "env, bare name means 1");
    CHECK(std::fabs(s.max_changed - 0.005) < 1e-12, "0.5%% is 0.005: %g", s.max_changed);
    CHECK(s.perf == "fail", "perf");

    sc::Scenario d;
    CHECK(sc::parse("scene = a.scene\n", d, err) && d.shot_frames() == std::vector<int>({300}), "default: the last frame");

    auto bad_ = [] { return sc::Scenario{}; };
    sc::Scenario bad = bad_();
    CHECK(!sc::parse("scene = a\nframs = 10\n", bad, err) && err.find("frams") != std::string::npos, "a typo is an error: %s", err.c_str());
    bad = bad_();
    CHECK(!sc::parse("frames = 10\n", bad, err), "no scene is an error");
    bad = bad_();
    CHECK(!sc::parse("scene = a\nframes = 100\nshots = 150\n", bad, err), "a shot past the end is an error");
    bad = bad_();
    CHECK(!sc::parse("scene = a\ncamera = 1,2,3\n", bad, err), "a camera needs six numbers");
}

// The lines that play: what they mean, and that a wrong one is an error.
static void play_lines() {
    sc::Scenario s;
    std::string err;
    const char* text =
        "scene  = a.scene\n"
        "press  = E @ 60 for 5\n"
        "press  = move_forward + sprint @ 1 for 120\n"
        "expect = flag door_open by 200   # it opens\n"
        "expect = event quest.done >= 2 by 150\n"
        "expect = attribute Player.Health > 50 at 90\n"
        "expect = position Big Door.y>=2.5 by 210\n"
        "never  = event died\n";
    CHECK(sc::parse(text, s, err), "play lines: %s", err.c_str());
    const pt::Plan& p = s.play_test;
    CHECK(p.presses.size() == 2 && p.expectations.size() == 5, "%zu presses, %zu expectations", p.presses.size(), p.expectations.size());
    if (p.presses.size() == 2 && p.expectations.size() == 5) {
        CHECK(p.presses[0].from == 60 && p.presses[0].frames == 5 && p.presses[1].names == std::vector<std::string>({"move_forward", "sprint"}), "presses");
        const auto& door = p.expectations[3].condition;
        CHECK(door.what == pt::Condition::What::Position && door.object == "Big Door" && door.name == "y" && door.number == 2.5, "an object with a space in its name: '%s' '%s'",
              door.object.c_str(), door.name.c_str());
        CHECK(p.expectations[2].when == pt::Expectation::When::At && p.expectations[2].frame == 90, "at");
        CHECK(p.expectations[4].when == pt::Expectation::When::Never, "never");
    }
    // Nothing said about Play or frames: Play begins by itself and lasts as long as is asked for.
    CHECK(s.play == 10 && s.play_test.frames == 210 && s.frames == 221, "play %d, %d frames of it, %d in all", s.play, s.play_test.frames, s.frames);
    CHECK(s.expects() && !s.pictures(), "it only expects: no pictures");
    sc::Scenario both;
    CHECK(sc::parse("scene = a\nshots = 80\nexpect = flag f by 40\n", both, err) && both.pictures() && both.frames == 80, "shots are still compared, and the run lasts for them: %d %s", both.frames, err.c_str());
    sc::Scenario view;
    CHECK(sc::parse("scene = a\n", view, err) && !view.expects() && view.pictures() && view.play == 0, "a view is what it was");

    pt::Plan back;
    CHECK(pt::from_text(pt::to_text(p), back, err) && back.expectations.size() == 5 && back.presses.size() == 2 && back.frames == 210 && pt::to_text(back) == pt::to_text(p),
          "a plan goes to the editor and comes back: %s", err.c_str());

    const char* wrong[] = {
        "expect = flag door_open",                  // by when?
        "expect = flg door_open by 5",
        "expect = flag door_open by soon",
        "expect = flag door_open = by 5",
        "expect = flag door_open == open by 5",
        "expect = flag door_open by 0",
        "expect = event e at 5",                    // came at it, or came until it?
        "expect = attribute Player.Health by 5",    // compared with what?
        "expect = attribute Health > 5 by 5",       // whose?
        "expect = position Door.w > 5 by 5",
        "never  = event e by 5",
        "press  = E",
        "press  = E @ 0",
        "press  = E @ 5 for 0",
        "press  = @ 5",
        "expct  = flag f by 5",
        "play = 0\nexpect = flag f by 5",
        "fixed_dt = 0\nexpect = flag f by 5",
        "frames = 40\nexpect = flag f by 50",       // the run is over by then
        "never  = event died",                      // of how long a run? (the default of 300 frames is one)
    };
    for (const char* w : wrong) {
        sc::Scenario bad;
        err.clear();
        const bool read = sc::parse(std::string("scene = a\n") + w + "\n", bad, err);
        if (std::string(w).rfind("never  = event died", 0) == 0) CHECK(read && bad.play_test.frames == 289, "never alone lasts for the default: %d %s", bad.play_test.frames, err.c_str());
        else CHECK(!read && !err.empty(), "an error, please: %s", w);
    }
}

namespace {

/// A game of `frames` frames in which the flag `door` is 1 from frame 5 to 7 and `slow` counts them.
pt::Report play_a_game(const std::string& lines, int frames, const std::function<void(pt::Run&)>& also = {}) {
    pt::Plan plan;
    std::string err;
    size_t at = 0;
    while (at < lines.size()) {
        const size_t end = lines.find('\n', at), eq = lines.find('=', at);
        const std::string key = lines.substr(at, eq - at);
        CHECK(pt::read_line(key, lines.substr(eq + 1, end - eq - 1), plan, err), "%s: %s", lines.c_str(), err.c_str());
        at = end + 1;
    }
    plan.frames = 20;
    pt::Run run(plan);
    for (int f = 1; f <= frames; ++f) {
        run.begin_frame();
        if (f == 6) run.event("bell");
        if (also) also(run);
        run.judge([f](const pt::Condition& c) -> pt::Reading {
            if (c.name == "door") return {true, f >= 5 && f <= 7 ? 1.0 : 0.0, {}};
            if (c.name == "slow") return {true, static_cast<double>(f), {}};
            return {false, 0.0, "there is no object '" + c.object + "'"};
        });
    }
    return run.report();
}

}  // namespace

// The judge, on a game whose every frame is known.
static void judging() {
    const auto passes = [](const std::string& line, int frames = 20) { return play_a_game(line + "\n", frames).passed(); };
    const struct { const char* line; bool passes; } known[] = {
        {"expect=flag door by 5", true},            {"expect=flag door by 4", false},
        {"expect=flag door by 20", true},           // it was open, though it is shut at the end
        {"expect=flag door at 7", true},            {"expect=flag door at 8", false},
        {"expect=flag door == 0 at 8", true},
        {"expect=flag slow > 9 by 10", true},       {"expect=flag slow >= 10 by 9", false},
        {"never=flag door", false},                 {"never=flag slow > 20", true},
        {"never=flag slow == 20", false},            // the last frame counts
        {"expect=event bell by 6", true},           {"expect=event bell by 5", false},
        {"expect=event bell >= 2 by 20", false},    {"never=event bell", false},
        {"never=event died", true},
        // What is not there is not 0.
        {"expect=attribute Ghost.Health < 1 by 9", false}, {"expect=attribute Ghost.Health == 0 at 9", false}, {"never=attribute Ghost.Health > 1", false},
    };
    for (const auto& k : known) CHECK(passes(k.line) == k.passes, "%s should %s", k.line, k.passes ? "pass" : "fail");

    // The run ended early: what was not decided has failed, "never" too.
    CHECK(!passes("never=event died", 19) && !passes("expect=flag door at 20", 19), "a run that ends early");

    // A failure says what was asked for, by when, and what was there instead.
    const auto lines_have = [](const pt::Report& r, const char* what) {
        for (const auto& l : pt::lines_of(r)) if (l.find(what) != std::string::npos) return true;
        return false;
    };
    pt::Report r = play_a_game("expect=flag slow > 40 by 12\nexpect=attribute Ghost.Health > 1 by 9\nexpect=flag door by 9\n", 20);
    CHECK(!r.passed() && r.verdicts.size() == 3 && r.verdicts[2].passed, "one of three");
    CHECK(lines_have(r, "slow > 40 by 12") && lines_have(r, "12") && lines_have(r, "no object 'Ghost'"), "the text of a failure: %s", r.verdicts[0].detail.c_str());

    // The report goes through a file. Half of one is none.
    pt::Report back;
    const std::string text = pt::to_text(r);
    CHECK(pt::from_text(text, back) && pt::lines_of(back) == pt::lines_of(r) && !back.passed(), "a report comes back");
    CHECK(!pt::from_text(text.substr(0, text.size() / 2), back) && !pt::from_text("", back), "half a report is none");

    // A problem fails a run whose every line passed.
    r = play_a_game("expect=flag door by 9\n", 20, [](pt::Run& run) { run.problem("a script\ndoes not run"); });
    CHECK(!r.passed() && r.problems.size() == 1 && r.problems[0] == "a script does not run", "a problem, said once and in one line: %zu", r.problems.size());
}

// Which keys are down in which frame.
static void pressing() {
    schizo::input::ActionMap map;
    pt::Plan plan;
    std::string err;
    CHECK(pt::read_line("press", "interact @ 3 for 2", plan, err) && pt::read_line("press", "F5 @ 4", plan, err), "%s", err.c_str());
    plan.frames = 6;
    pt::Run run(plan);
    run.bind(map);
    std::string e, f5;
    for (int f = 1; f <= 6; ++f) {
        run.begin_frame();
        e += run.holds(schizo::input::key_code("E")) ? '1' : '0';
        f5 += run.holds(schizo::input::key_code("F5")) ? '1' : '0';
        run.judge([](const pt::Condition&) { return pt::Reading{}; });
    }
    CHECK(e == "001100" && f5 == "000100", "E %s, F5 %s", e.c_str(), f5.c_str());
    CHECK(run.report().passed(), "nothing is wrong with it");

    pt::Plan typo;
    CHECK(pt::read_line("press", "intract @ 3", typo, err), "%s", err.c_str());
    typo.frames = 5;
    pt::Run none(typo);
    none.bind(map);
    CHECK(!none.report().problems.empty(), "no such key or action");
}

static void pictures() {
    namespace fs = std::filesystem;
    const sc::Image a = noise_image(64, 48, 7);

    // A file round trip, both row orders.
    const fs::path dir = fs::temp_directory_path() / "scenario_check";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string p = (dir / "a.tga").string();
    sc::Image back;
    CHECK(sc::write_tga(p, a) && sc::read_tga(p, back) && back.w == a.w && back.h == a.h && back.bgr == a.bgr, "tga round trip");
    {   // bottom-up 24-bit, what --screenshot writes
        std::vector<uint8_t> f = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2, 0, 24, 0};
        const uint8_t rows[2][6] = {{1, 2, 3, 4, 5, 6}, {7, 8, 9, 10, 11, 12}};   // bottom row first
        for (auto& r : rows) f.insert(f.end(), r, r + 6);
        const std::string q = (dir / "b.tga").string();
        FILE* h = std::fopen(q.c_str(), "wb");
        std::fwrite(f.data(), 1, f.size(), h);
        std::fclose(h);
        sc::Image b;
        CHECK(sc::read_tga(q, b) && b.bgr[0] == 7 && b.bgr[6] == 1, "bottom-up rows come out top first");
    }
    CHECK(sc::write_bmp((dir / "a.bmp").string(), a) && fs::file_size(dir / "a.bmp") == 54 + 64 * 3 * 48, "bmp size");

    // The same picture: nothing changed.
    sc::ImageDiff d = sc::diff_images(a, a, 16);
    CHECK(d.changed == 0 && d.max_delta == 0 && d.x1 < d.x0, "identical: no change");

    // Small noise everywhere (TAA, dithering): under the tolerance.
    sc::Image n = a;
    for (size_t i = 0; i < n.bgr.size(); i += 7) n.bgr[i] = uint8_t(n.bgr[i] + 9);
    d = sc::diff_images(a, n, 16);
    CHECK(d.changed == 0 && d.max_delta == 9, "noise under the tolerance: changed %zu max %d", d.changed, d.max_delta);

    // A block that moved: found, boxed, counted.
    sc::Image m = a;
    for (int y = 10; y < 20; ++y)
        for (int x = 30; x < 40; ++x)
            for (int c = 0; c < 3; ++c) m.bgr[(static_cast<size_t>(y) * m.w + x) * 3 + c] = 255;
    d = sc::diff_images(a, m, 16);
    CHECK(d.changed > 80 && d.changed <= 100, "block: %zu changed", d.changed);
    CHECK(d.x0 >= 30 && d.x1 <= 39 && d.y0 >= 10 && d.y1 <= 19, "block box %d-%d %d-%d", d.x0, d.x1, d.y0, d.y1);
    CHECK(d.changed_frac > 0.005, "a 10x10 block in 64x48 is over 0.5%%");
    CHECK(d.picture.bgr[(15 * 64 + 35) * 3 + 2] >= 128 && d.picture.bgr[(15 * 64 + 35) * 3 + 0] == 0, "changed pixels drawn red");

    // A different size is its own failure.
    d = sc::diff_images(a, noise_image(32, 48, 7), 16);
    CHECK(d.size_mismatch, "size mismatch");

    // Cropping to the viewport, clipped to the picture.
    const sc::Image c = sc::crop(a, 60, 40, 10, 10);
    CHECK(c.w == 4 && c.h == 8 && c.bgr[0] == a.bgr[(40 * 64 + 60) * 3], "crop clips: %dx%d", c.w, c.h);
    CHECK(sc::half(a).w == 32 && sc::half(a).h == 24, "half");
    fs::remove_all(dir, ec);
}

static void logs() {
    const std::string log =
        "[2026-12-19 10:00:01.123] [info] started\n"
        "[2026-12-19 10:00:01.200] [editor] [error] buffer 12 lost\n"
        "[2026-12-19 10:00:01.300] [editor] [error] buffer 7 lost\n"
        "[2026-12-19 10:00:01.400] [critical] device lost\n"
        "Validation Error: [ VUID-vkCmdDraw-None-02699 ] Object 0: handle = 0x1234\n"
        "[2026-12-19 10:00:01.500] [warning] slow frame\n";
    const sc::LogScan s = sc::scan_log(log);
    CHECK(s.errors == 2 && s.criticals == 1 && s.validation == 1, "counts %d %d %d", s.errors, s.criticals, s.validation);
    CHECK(s.shapes.size() == 3, "two 'buffer N lost' are one problem: %zu shapes", s.shapes.size());
    CHECK(!s.shapes.empty() && s.shapes[0] == "[error] buffer # lost", "shape: '%s'", s.shapes.empty() ? "" : s.shapes[0].c_str());
}

static tr::Comparison comparison(double p50a, double p50b, std::vector<std::pair<double, double>> zones) {
    tr::Comparison c;
    c.a.frames = c.b.frames = 100;
    c.a.frame_p50 = p50a; c.b.frame_p50 = p50b;
    int i = 0;
    for (const auto& [a, b] : zones) {
        tr::ZoneDelta z;
        z.name = "zone" + std::to_string(i++);
        z.a_ms = a; z.b_ms = b;
        c.zones.push_back(z);
    }
    return c;
}

static void budgets_and_rounds() {
    sc::Scenario s;
    std::string why;
    CHECK(sc::parse("scene = a.scene\nbudget = cmd.draws 200 2x\nbudget = gpu.kind.textures_MB 50\n", s, why) && s.budgets.size() == 2 &&
              s.budgets[0].times == 2.0 && s.budgets[1].times == 4.0, "two budgets: %s", why.c_str());
    sc::Scenario t;
    CHECK(!sc::parse("scene = a.scene\nbudget = cmd.draws\n", t, why) && !sc::parse("scene = a.scene\nbudget = cmd.draws 200 2\n", t, why),
          "a budget without a number, or with times that are none, is an error");
    tr::Summary now;
    now.counter_mean = {{"cmd.draws", 390.0}, {"gpu.kind.textures_MB", 40.0}};
    auto v = sc::judge_budgets(now, s);
    CHECK(v.size() == 2 && !v[0].failed && !v[1].failed && v[0].text.find("over it") != std::string::npos, "over a budget is said, twice as much fails");
    now.counter_mean["cmd.draws"] = 401.0;
    CHECK(sc::judge_budgets(now, s)[0].failed, "more than twice the draws");
    now.counter_mean["cmd.draws"] = 100.0; now.counter_mean["gpu.kind.textures_MB"] = 201.0;
    CHECK(sc::judge_budgets(now, s)[1].failed, "more than four times the textures");
    now.counter_mean.erase("gpu.kind.textures_MB");
    CHECK(sc::judge_budgets(now, s)[1].failed, "a counter that is gone does not pass for nothing");

    // Three rounds, another program busy beside the second: the middle one counts, and the
    // slowdown of zone0, there in all three, shows.
    const auto all = sc::middle_of({comparison(10.0, 11.0, {{1.0, 2.0}, {3, 3}}), comparison(30.0, 12.0, {{9.0, 2.1}, {9, 3}}), comparison(10.2, 11.2, {{1.1, 1.9}, {3, 3.1}})});
    CHECK(all.a.frame_p50 == 10.2 && all.b.frame_p50 == 11.2 && all.zones.size() == 2 && all.zones[0].name == "zone0" && all.zones[0].a_ms == 1.1 && all.zones[0].b_ms == 2.0,
          "the middle of three rounds: frame %.1f -> %.1f", all.a.frame_p50, all.b.frame_p50);
    const auto p = sc::judge_perf(all, sc::Scenario{}, true);
    CHECK(p.judged && p.slower.size() == 1 && p.slower[0].find("zone0") != std::string::npos, "one zone is slower: %zu", p.slower.size());
    // By turns on one machine, everything three times as slow is the program.
    CHECK(sc::judge_perf(comparison(16.0, 48.0, {{1, 3}, {2, 6}, {3, 9}, {1, 3.1}, {0.5, 1.5}, {4, 12}}), sc::Scenario{}, true).slower.size() == 7, "all of it slower");
}

static void timings() {
    sc::Scenario s;   // 15% and 0.2 ms
    // One zone got slower, the rest the same.
    sc::PerfVerdict v = sc::judge_perf(comparison(16.0, 17.2, {{1.0, 2.2}, {3, 3}, {2, 2}, {1, 1.02}, {0.5, 0.5}, {4, 4.1}}), s);
    CHECK(v.judged && v.slower.size() == 1 && v.slower[0].find("zone0") != std::string::npos, "one zone slower: %zu", v.slower.size());

    // Below the floor: 0.05 -> 0.12 ms is +140% but nothing to chase.
    v = sc::judge_perf(comparison(16.0, 16.0, {{0.05, 0.12}, {3, 3}}), s);
    CHECK(v.judged && v.slower.empty(), "tiny zones are not regressions");

    // The whole machine got slower: every zone x3, the frame x3 -- not 6 regressions.
    v = sc::judge_perf(comparison(16.0, 48.0, {{1, 3}, {2, 6}, {3, 9}, {1, 3.1}, {0.5, 1.5}, {4, 12}}), s);
    CHECK(v.machine_slow && !v.judged && !v.regressed() && v.scale > 2.5, "machine slow, scale %.2f", v.scale);

    // The frame itself slower.
    v = sc::judge_perf(comparison(16.0, 21.0, {{1, 1}, {2, 2}}), s);
    CHECK(v.regressed() && v.slower[0].find("frame") != std::string::npos, "frame median slower");

    // Faster is reported, not failed.
    v = sc::judge_perf(comparison(16.0, 16.0, {{3.0, 1.0}}), s);
    CHECK(v.judged && v.slower.empty() && v.faster.size() == 1, "faster");
}

static void warmup() {
    tr::Capture c;
    for (uint64_t i = 0; i < 10; ++i) c.frames.push_back({i, i * 10000.0, i < 5 ? 9000.0 : 4000.0});
    tr::CapTrack t;
    t.name = "main";
    for (uint64_t i = 0; i < 10; ++i) t.zones.push_back({"work", i * 10000.0, i < 5 ? 8000.0 : 3000.0, 0});
    c.tracks.push_back(t);
    c.counters["heap"] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    const tr::Capture w = sc::from_frame(c, 5);
    CHECK(w.frames.size() == 5 && w.frames[0].index == 5 && w.frames[0].begin_us == 0.0, "frames from 5, shifted");
    CHECK(w.tracks.size() == 1 && w.tracks[0].zones.size() == 5 && w.tracks[0].zones[0].start_us == 0.0, "zones from 5");
    CHECK(w.counters.at("heap").size() == 5 && w.counters.at("heap")[0] == 6, "counters sliced");
    const tr::Summary s = tr::summarize(w);
    CHECK(std::fabs(s.frame_p50 - 4.0) < 0.01, "loading frames left out: median %.3f", s.frame_p50);
    CHECK(sc::from_frame(c, 50).frames.size() == 10, "past the end: the whole capture");
}

// A recorded run, written and read back: every frame comes back exactly, a file that is
// broken off is good up to there, and one that is none says so.
static void tapes() {
    std::stringstream file;
    pt::TapeHead head;
    head.engine = "0.9.69";
    head.scene = "scenes/a scene.scene";
    head.seed = 0xfedcba9876543210ull;
    head.settings = {{"key.jump", "Space"}, {"mode", ""}};
    head.files = {{"assets/gameplay/items/a b.item", 77}};
    head.texts = {{"scene", "SCENE_VERSION=2\nframes\n\nlast line"}, {"save/a b.sav", ""}};
    std::vector<pt::TapeFrame> frames(300);
    for (std::size_t i = 0; i < frames.size(); ++i) {
        auto& f = frames[i];
        f.dt = i % 7 ? 0.0166667f : 0.0301f;
        if (i > 20 && i < 90) f.down = {32, 87};
        if (i % 3 == 0) { f.look[0] = static_cast<float>(i) * 0.25f; f.script_look[1] = -1.0f; }
        if (i == 50) { f.wheel = -1.0f; f.typed = {0x48, 0x1F600}; f.keys = pt::TapeFrame::Enter; }
        f.is = i == 120 ? 0 : pt::TapeFrame::Focused | pt::TapeFrame::HasMouse;
        if (i > 200) { f.pad.buttons = 5; f.pad.axes[2] = 0.5f; f.pointer[0] = 12.5f; f.view[0] = 1280.0f; f.view[1] = 720.0f; }
        if (i % 60 == 59) { f.summed = true; f.sum = {i, i * 3, ~std::uint64_t(i)}; }
    }
    {
        pt::TapeWriter to(file);
        to.head(head);
        for (const auto& f : frames) to.frame(f);
        CHECK(to.good(), "tape: written");
    }
    const std::string bytes = file.str();
    CHECK(bytes.size() < 300 * 16 + 800, "tape: a frame takes a few bytes");
    {
        pt::TapeReader from(file);
        pt::TapeHead back;
        std::string error;
        CHECK(from.head(back, error) && error.empty(), "tape: its head is read");
        CHECK(back.engine == head.engine && back.scene == head.scene && back.seed == head.seed && back.settings == head.settings &&
                                                back.files == head.files && back.texts == head.texts, "tape: the head is the same");
        bool same = true;
        pt::TapeFrame f;
        for (const auto& wanted : frames) same = same && from.frame(f) && f == wanted;
        CHECK(same, "tape: every frame is the same");
        CHECK(!from.frame(f), "tape: then it ends");
    }
    {
        std::istringstream cut(bytes.substr(0, bytes.size() - 11));     // in the middle of the last one
        pt::TapeReader from(cut);
        pt::TapeHead back;
        std::string error;
        std::size_t n = 0;
        pt::TapeFrame f;
        if (from.head(back, error)) while (from.frame(f)) ++n;
        CHECK(n == frames.size() - 1, "tape: one that is broken off is good up to there");
    }
    for (const char* no : {"", "SCENE_VERSION=2\n", "GAMEWORLDSHAPER_TAPE 99\nframes\n", "GAMEWORLDSHAPER_TAPE 1\ntext 5000 scene\nabc"}) {
        std::istringstream in(no);
        pt::TapeReader from(in);
        pt::TapeHead back;
        std::string error;
        CHECK(!from.head(back, error) && !error.empty(), "tape: a file that is none says why");
    }
    pt::Sum a, b, c;
    a.add(std::string("one")); a.add(std::string("two"));
    b.add(std::string("one")); b.add(std::string("two"));
    c.add(std::string("onet")); c.add(std::string("wo"));
    CHECK(a.value() == b.value() && a.value() != c.value(), "tape: a sum is the same for the same, and not for other parts");
}

int main() {
    parsing();
    play_lines();
    judging();
    pressing();
    pictures();
    logs();
    timings();
    budgets_and_rounds();
    warmup();
    tapes();
    std::printf("scenario_check: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
