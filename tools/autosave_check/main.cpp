// ============================================================================
// autosave_check -- what was not saved is there after the editor went down.
//
// The editors here are real processes: this program again, as a child that opens a
// project, makes copies and is then ended the hard way, as by a crash or the Task
// Manager. What the next one finds is what counts:
//
//   - the last whole copy, however the editor ended and whatever it was doing;
//   - nothing of an editor that is still running, or that was closed;
//   - at once, also when the crashed editor is still there with its message, or when a
//     program that it had started runs on.
//
// And nothing in .autosave is touched that no editor has put there.
//
// Then when a copy is made, with a clock that this check sets, and what the next start
// asks, answered with the mouse and the keys.
//
//   autosave_check                    the check
//   autosave_check --editor <what> <project>     one of the children
// ============================================================================
#include "autosave.h"
#include "autosave_folder.h"
#include "diagnostics/crash_handler.h"
#include "project_question.h"
#include "save_files.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace schizo::editor;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

std::string utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return {reinterpret_cast<const char*>(s.data()), s.size()};
}

fs::path from_utf8(const std::string& s) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size())); }

std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

void write(const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; }

// Until it is so, or ten seconds are over.
template <class F>
bool soon(F so) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!so()) {
        if (std::chrono::steady_clock::now() > until) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

// ---- another process ------------------------------------------------------------

std::string g_me;

class Child {
public:
    explicit Child(const std::vector<std::string>& args) {
#ifdef _WIN32
        std::string line = "\"" + g_me + "\"";
        for (const std::string& a : args) line += " \"" + a + "\"";
        const auto wide = [](const std::string& s) {
            std::wstring w(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0)), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), static_cast<int>(w.size()));
            return w;
        };
        std::wstring w = wide(line);
        STARTUPINFOW si{};
        si.cb = sizeof si;
        // Everything that can be passed on is passed on, as when the editor starts a terminal.
        ok_ = CreateProcessW(nullptr, w.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi_) != 0;
#else
        pid_ = fork();
        if (pid_ == 0) {
            std::vector<char*> argv{const_cast<char*>(g_me.c_str())};
            for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
            argv.push_back(nullptr);
            // (What it says when it crashes is not for the output of this check.)
            const int none = ::open("/dev/null", O_WRONLY);
            if (none >= 0) ::dup2(none, 2);
            execv(g_me.c_str(), argv.data());
            _exit(127);
        }
        ok_ = pid_ > 0;
#endif
    }
    ~Child() { end(); }

    bool runs() {
#ifdef _WIN32
        return ok_ && WaitForSingleObject(pi_.hProcess, 0) == WAIT_TIMEOUT;
#else
        if (!ok_ || gone_) return false;
        gone_ = waitpid(pid_, nullptr, WNOHANG) == pid_;
        return !gone_;
#endif
    }

    // As the Task Manager does it: no line of the program runs any more.
    void end() {
        if (!ok_) return;
        ok_ = false;
#ifdef _WIN32
        TerminateProcess(pi_.hProcess, 1);
        WaitForSingleObject(pi_.hProcess, 10000);
        CloseHandle(pi_.hProcess);
        CloseHandle(pi_.hThread);
#else
        if (!gone_) {
            kill(pid_, SIGKILL);
            waitpid(pid_, nullptr, 0);
        }
#endif
    }

private:
    bool ok_ = false;
#ifdef _WIN32
    PROCESS_INFORMATION pi_{};
#else
    pid_t pid_ = 0;
    bool  gone_ = false;
#endif
};

// ---- the children ---------------------------------------------------------------

// A copy of two documents, `what` in both, so that a mixture of two copies shows.
bool make_copy(AutosaveFolder& f, const std::string& what) {
    const fs::path at = f.begin_copy();
    if (at.empty()) return false;
    write(at / "main.scene", "scene " + what);
    write(at / "main.scene.gameplay", "gameplay " + what);
    write(at / "fire.vfx", "effect " + what);
    return f.finish_copy({{"scene", "scenes/main.scene", "main.scene"}, {"effect", "assets/fire.vfx", "fire.vfx"}});
}

int editor(const std::string& what, const fs::path& project) {
    const auto wait = [] { std::this_thread::sleep_for(std::chrono::seconds(60)); };
    if (what == "sleep") {                       // until this check is over
        for (int i = 0; i < 1200 && fs::exists(project); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        return 0;
    }

    AutosaveFolder f;
    if (!f.begin(project)) return 3;
    const auto ready = [&](const std::string& name) { write(project / name, "ready"); };
    if (what == "opening") { ready(what); wait(); }
    f.opened();
    if (what == "nothing") { ready(what); wait(); }
    if (!make_copy(f, "one")) return 4;
    if (what == "saved") { f.clear(); ready(what); wait(); }
    if (what == "closed") { f.end(); return 0; }
    if (what == "again") {                       // copy after copy, until it is ended in the middle of one
        ready(what);
        for (int i = 0; i < 100000; ++i)
            if (!make_copy(f, std::to_string(i))) return 5;
    }
    if (what == "parent") {                      // with a program that it has started, and that stays
        Child stays({"--editor", "sleep", utf8(project)});
        ready(what);
        wait();
    }
    if (what == "crash") {                       // the handler takes its time: its message is open
        static AutosaveFolder* folder = &f;
        static fs::path        in = project;
        gws::diag::CrashConfig cc;
        cc.app_name         = "autosave_check";
        cc.show_dialog      = false;
        cc.on_crash         = [] { folder->crashed(); return ""; };
        cc.context_provider = [wait]() -> std::string { write(in / "crash", "ready"); wait(); return ""; };
        gws::diag::install_crash_handler(cc);
        volatile int* nowhere = nullptr;
        *nowhere = 1;
    }
    ready(what);
    wait();
    return 0;
}

// Started, and at the point its name stands for.
struct Editor {
    Editor(const std::string& what, const fs::path& project)
        : process({"--editor", what, utf8(project)}), ready(soon([&] { return fs::exists(project / what); })) {}
    Child process;
    bool  ready;
};

// ---- the check ------------------------------------------------------------------

struct Project {
    explicit Project(const std::string& name) : folder(fs::absolute("autosave_check_tmp") / from_utf8(name)) {
        fs::remove_all(folder);
        fs::create_directories(folder);
    }
    fs::path autosave() const { return folder / kAutosaveFolder; }
    fs::path folder;
};

std::size_t how_many_in(const fs::path& folder) {
    std::error_code ec;
    std::size_t n = 0;
    for (const auto& e : fs::directory_iterator(folder, ec)) { (void)e; ++n; }
    return n;
}

bool is_the_copy(const LeftOver& l, const std::string& what) {
    return l.documents.size() == 2 && l.documents[0].kind == "scene" && l.documents[0].original == "scenes/main.scene" &&
           l.documents[1].kind == "effect" && l.documents[1].file == "fire.vfx" && read(l.copy / "main.scene") == "scene " + what &&
           read(l.copy / "main.scene.gameplay") == "gameplay " + what && read(l.copy / "fire.vfx") == "effect " + what;
}

void editors_that_end() {
    std::printf("An editor with something that is not saved:\n");
    {
        Project p("runs");
        Editor e("copied", p.folder);
        check(e.ready && left_overs(p.folder).empty(), "while it runs, nobody else is offered its copy");
        check(fs::exists(p.autosave() / ".gitignore"), "the folder does not get into a git repository");
        e.process.end();
        auto found = left_overs(p.folder);
        check(found.size() == 1 && is_the_copy(found[0], "one"), "ended from outside, its copy is there, whole");
        check(found.size() == 1 && !found[0].opening && std::abs(std::difftime(std::time(nullptr), found[0].saved)) < 60, "with the time it was made");
        check(left_overs(p.folder).empty(), "a second editor that starts now is not offered it too");
        if (!found.empty()) delete_left_over(found[0]);
        check(!fs::exists(p.autosave()), "deleted, nothing of it is left in the project");
    }
    {
        Project p("crash");
        Editor e("crash", p.folder);
        check(e.ready && e.process.runs(), "crashed, it is still there with its message");
        const auto found = left_overs(p.folder);
        check(found.size() == 1 && is_the_copy(found[0], "one"), "and the next start has its copy already");
    }
    {
        Project p("parent");
        Editor e("parent", p.folder);
        e.process.end();
        const auto found = left_overs(p.folder);
        check(e.ready && found.size() == 1 && is_the_copy(found[0], "one"), "a program that it had started runs on: its copy is there all the same");
    }
    {
        int whole = 0;
        const int times = 25;
        for (int i = 0; i < times; ++i) {
            Project p("again");
            Editor e("again", p.folder);
            std::this_thread::sleep_for(std::chrono::microseconds(1700 * i % 23000));
            e.process.end();
            const auto found = left_overs(p.folder);
            const std::string scene = found.size() == 1 ? read(found[0].copy / "main.scene") : "";
            if (scene.size() > 6 && is_the_copy(found[0], scene.substr(6))) ++whole;
        }
        check(whole == times, "ended while it makes copy after copy, " + std::to_string(times) + " times: one whole copy each time (" + std::to_string(whole) + ")");
    }

    std::printf("With nothing to bring back:\n");
    {
        Project p("closed");
        Child c({"--editor", "closed", utf8(p.folder)});
        check(soon([&] { return !c.runs(); }) && !fs::exists(p.autosave()), "closed, it takes everything away");
    }
    for (const char* what : {"nothing", "saved"}) {
        Project p(what);
        Editor e(what, p.folder);
        e.process.end();
        check(e.ready && left_overs(p.folder).empty() && !fs::exists(p.autosave()),
              std::string(what) == "saved" ? "everything was saved when it was ended: no question, and nothing is left"
                                           : "nothing was changed when it was ended: no question, and nothing is left");
    }
    {
        Project p("opening");
        Editor e("opening", p.folder);
        e.process.end();
        const auto found = left_overs(p.folder);
        check(e.ready && found.size() == 1 && found[0].opening && found[0].copy.empty(), "ended while it opened the project: that is told");
    }
}

void several() {
    std::printf("Several:\n");
    Project p("Übung ä");
    AutosaveFolder a, b;
    check(a.begin(p.folder) && b.begin(p.folder), "two editors have the project open, in a folder with other letters");
    a.opened();
    b.opened();
    make_copy(a, "of a");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));       // the names count seconds
    AutosaveFolder c;
    c.begin(p.folder);
    c.opened();
    make_copy(c, "of c, one");
    make_copy(c, "of c, two");
    b.end();
    check(a.active() && c.active() && a.has_copy(), "one is closed, the others keep theirs");
    a.crashed();
    c.crashed();
    auto found = left_overs(p.folder);
    check(found.size() == 2 && is_the_copy(found[0], "of c, two") && is_the_copy(found[1], "of a"), "two went down: the newest first, each with its last copy");
    for (auto& l : found) delete_left_over(l);
    check(!fs::exists(p.autosave()), "deleted, nothing of them is left");
}

void what_is_in_the_folder() {
    std::printf("What is in the folder:\n");
    Project p("inside");
    {
        AutosaveFolder f;
        f.begin(p.folder);
        f.opened();
        make_copy(f, "whole");
        const fs::path half = f.begin_copy();                            // and here it goes down
        write(half / "main.scene", "scene of the next");
        f.crashed();
    }
    auto found = left_overs(p.folder);
    check(found.size() == 1 && is_the_copy(found[0], "whole"), "a copy that is not finished does not count: the one before it");
    if (found.empty()) return;
    const fs::path folder = found[0].folder, copy = found[0].copy;
    const std::string list = read(copy / "copy.txt");
    found.clear();                                                       // let go of again, as when the next one goes down as well

    fs::remove(copy / "fire.vfx");
    check(left_overs(p.folder).empty() && !fs::exists(folder), "a copy with a file missing is none");

    const auto put = [&](const std::string& name, const std::string& text) {
        const fs::path at = p.autosave() / name / "copy_1";
        fs::create_directories(at);
        for (const char* f : {"main.scene", "main.scene.gameplay", "fire.vfx"}) write(at / f, "x");
        write(at / "copy.txt", text);
        return p.autosave() / name;
    };
    const fs::path newer = put("20250101_120000_7", "GameWorldshaper autosave 2\n" + list.substr(list.find('\n') + 1));
    check(left_overs(p.folder).empty() && fs::exists(newer / "copy_1" / "fire.vfx"), "one from a newer editor is left for that one");
    const fs::path outside = put("20250101_120000_8", "GameWorldshaper autosave 1\nTIME=1\n\n[scene]\nORIGINAL=a.scene\nFILE=../../../secret.scene\n");
    write(p.folder / "secret.scene", "x");
    check(left_overs(p.folder).empty() && !fs::exists(outside) && fs::exists(p.folder / "secret.scene"), "a list that points out of the copy is refused");

    // Not from an editor: a folder of the user's own, and one file.
    for (const char* name : {"my backup", "20250101_120000", "20250101_120000_x", "2025_120000_7", "20250101_120000_7_"}) {
        fs::create_directories(p.autosave() / name);
        write(p.autosave() / name / "keep.txt", "keep");
    }
    write(p.autosave() / "20250101_120000_9", "a file");
    left_overs(p.folder);
    bool all = fs::exists(p.autosave() / "20250101_120000_9");
    for (const char* name : {"my backup", "20250101_120000", "20250101_120000_x", "2025_120000_7", "20250101_120000_7_"})
        all = all && how_many_in(p.autosave() / name) == 1;
    check(all, "what no editor has put there is left alone");

    Project q("no room");
    write(q.autosave(), "a file has the name of the folder");
    AutosaveFolder f;
    const bool begun = f.begin(q.folder);
    check(!begun && !f.active() && !f.why().empty(), "where nothing can be written there are no copies, and it says why: " + f.why());
    check(f.begin_copy().empty() && !f.finish_copy({{"scene", "a", "b"}}), "and asking for one does no harm");
    f.clear();
    f.opened();
    f.end();
}

// ---- when there is a copy -------------------------------------------------------

// An editor without windows: some files that are open in it, and a clock.
struct Desk {
    struct Document {
        std::string kind, file, text;
        int         version = 1;
        bool        unsaved = false;
    };

    explicit Desk(const std::string& name, bool saves = true) : project(name) {
        fs::create_directories(project.folder / "scenes");
        documents = {{"scene", utf8(project.folder / "scenes/main.scene"), "as saved"}, {"effect", utf8(project.folder / "fire.vfx"), "as saved"}};
        for (Document& d : documents) save(d);
        autosave.on = saves;
        autosave.begin(project.folder);
        wait(30.0);                                  // it is open, and not only just
    }

    void change(Document& d, const std::string& text) {
        d.text    = text;
        d.unsaved = true;
        ++d.version;
    }
    void save(Document& d) {
        write(from_utf8(d.file), d.text);
        // (Two in one tick of the file system would have the same time.)
        fs::last_write_time(from_utf8(d.file), fs::file_time_type::clock::now() + std::chrono::seconds(++saves_));
        d.unsaved = false;
    }
    std::vector<UnsavedWork> unsaved() {
        std::vector<UnsavedWork> out;
        for (Document& d : documents) {
            if (!d.unsaved) continue;
            UnsavedWork w{"", {}};
            w.kind     = d.kind;
            w.original = d.file;
            w.version  = static_cast<std::uint64_t>(d.version);
            w.copy     = [this, &d](const std::string& to) {
                std::this_thread::sleep_for(std::chrono::milliseconds(copy_takes));
                return fails.empty() ? schizo::scene::write_file(to, d.text) : fails;
            };
            out.push_back(std::move(w));
        }
        return out;
    }
    void frame() {
        autosave.frame({now, loading, playing, busy}, [this] { return unsaved(); });
        now += 0.25;
        if (const fs::path at = copy(); !at.empty() && at != last_) {
            last_ = at;
            ++copies;
        }
    }
    void wait(double seconds) { for (const double until = now + seconds; now < until;) frame(); }
    // A copy that does not wait for the two minutes. How soon it comes depends on how long
    // the last one took: on a busy computer that can be a while.
    bool soon() {
        const int before = copies;
        for (const double until = now + 90.0; now < until && copies == before;) frame();
        return copies == before + 1;
    }

    // Its own folder in .autosave, and the copy in there.
    fs::path own() const {
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(project.autosave(), ec))
            if (e.is_directory() && e.path() != kept) return e.path();
        return {};
    }
    fs::path copy() const {
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(own(), ec))
            if (fs::exists(e.path() / "copy.txt")) return e.path();
        return {};
    }
    std::string in_copy(const std::string& file) const { return copy().empty() ? "" : read(copy() / file); }

    Project               project;
    Autosave              autosave;
    std::vector<Document> documents;
    double                now = 1000.0;
    bool                  loading = false, playing = false, busy = false;
    int                   copies = 0, copy_takes = 0;
    std::string           fails;
    fs::path              kept;                      // of an editor before this one

private:
    int      saves_ = 0;
    fs::path last_;
};

void when_there_is_a_copy() {
    std::printf("When there is a copy (autosave after 2 minutes):\n");
    {
        Desk d("when");
        Desk::Document &scene = d.documents[0], &effect = d.documents[1];
        d.wait(1200.0);
        check(d.copies == 0 && !d.own().empty(), "nothing has changed for twenty minutes: none");
        d.change(scene, "one");
        d.wait(118.0);
        check(d.copies == 0, "two minutes after the first change...");
        d.wait(4.0);
        check(d.copies == 1 && d.in_copy("1_main.scene") == "one", "...there is one, with the change");
        check(read(from_utf8(scene.file)) == "as saved", "the scene's own file is as it was saved");
        d.wait(1200.0);
        check(d.copies == 1, "nothing has changed since: no other one for twenty minutes");

        for (int i = 0; i < 600; ++i) { d.change(scene, "two " + std::to_string(i)); d.wait(1.0); }
        check(d.copies == 5 || d.copies == 6, "changed for ten minutes without a stop: one every two minutes (" + std::to_string(d.copies - 1) + ")");
        d.wait(130.0);
        const int before = d.copies;
        d.change(effect, "burns");
        d.wait(130.0);
        check(d.copies == before + 1 && d.in_copy("1_main.scene") == "two 599" && d.in_copy("2_fire.vfx") == "burns", "with an effect that is not saved either: both are in the next one");

        d.busy = true;
        d.change(scene, "three");
        d.wait(600.0);
        const bool waited = d.copies == before + 1;
        d.busy = false;
        d.frame();
        check(waited && d.copies == before + 2, "while somebody drags or types it waits, and comes in the first frame after that");

        d.change(scene, "four");
        d.save(scene);
        d.change(scene, "five");
        check(d.soon() && d.in_copy("1_main.scene") == "five", "the scene was saved and changed again: at once, the copy was older than the file");
        d.save(effect);
        check(d.soon() && !fs::exists(d.copy() / "2_fire.vfx"), "the effect was saved: at once, one without it");
        d.save(scene);
        d.wait(1.0);
        check(d.copy().empty() && !d.own().empty(), "everything is saved: none");

        d.change(scene, "six");
        d.autosave.before_play([&] { return d.unsaved(); });
        const bool at_once = d.in_copy("1_main.scene") == "six";
        d.playing = true;
        const int then = d.copies;
        for (int i = 0; i < 600; ++i) { d.change(scene, "in Play"); d.wait(1.0); }
        check(at_once && d.copies <= then + 1 && d.in_copy("1_main.scene") == "six", "Play begins: one at once, and none of what the game makes of the scene");
        d.playing = false;

        d.autosave.minutes = 0;
        d.wait(600.0);
        check(d.copy().empty(), "switched off: none");
        d.autosave.minutes = 2;
        d.wait(130.0);
        check(!d.copy().empty(), "and on again: there is one");
        d.autosave.end();
        check(!fs::exists(d.project.autosave()), "the project is closed: nothing is left of it, whatever was not saved");
    }
    {
        Desk d("trouble");
        d.change(d.documents[0], "one");
        d.wait(130.0);
        d.fails = "the disk is full";
        d.change(d.documents[0], "two");
        d.wait(130.0);
        check(d.in_copy("1_main.scene") == "one" && d.autosave.problem() == "the disk is full", "one that cannot be written: the one before it stays, and it says why");
        d.fails.clear();
        d.wait(130.0);
        check(d.in_copy("1_main.scene") == "two" && d.autosave.problem().empty(), "it is tried again");
        check(d.autosave.crashed(), "the editor goes down: it can say that there is a copy");
        const auto found = left_overs(d.project.folder);
        check(found.size() == 1 && found[0].documents.size() == 1 && found[0].documents[0].kind == "scene" && found[0].documents[0].original == "scenes/main.scene",
              "which file it was is written from the project's folder");
    }
    {
        Desk d("slow");
        d.copy_takes = 25;                           // 200 times that is the least there is between two
        for (int i = 0; i < 60; ++i) {               // saved and changed every second
            d.change(d.documents[0], std::to_string(i));
            d.save(d.documents[0]);
            d.change(d.documents[0], std::to_string(i) + "+");
            if (i == 0) d.autosave.copy_now([&] { return d.unsaved(); });
            d.wait(1.0);
        }
        check(d.copies >= 2 && d.copies <= 13, "one that takes 25 ms is not made more often than every 5 seconds (" + std::to_string(d.copies) + " in a minute)");
    }
    {
        Desk d("a game", false);
        d.change(d.documents[0], "one");
        d.wait(600.0);
        d.autosave.before_play([&] { return d.unsaved(); });
        check(!fs::exists(d.project.autosave()) && !d.autosave.crashed(), "in a game, or a run that nobody watches: never");
    }

    std::printf("While the project is opened:\n");
    const auto still_opening = [](const Desk& d) { return fs::exists(d.own() / "opening"); };
    {
        Desk d("opening");
        d.autosave.end();
        d.autosave.begin(d.project.folder);
        const bool at_first = still_opening(d);
        d.wait(9.0);
        const bool soon_after = still_opening(d);
        d.wait(2.0);
        check(at_first && soon_after && !still_opening(d), "a crash within ten seconds is one of opening it");
        d.autosave.end();
        d.autosave.begin(d.project.folder);
        d.loading = true;
        d.wait(100.0);
        const bool while_loading = still_opening(d);
        d.wait(25.0);
        check(while_loading && !still_opening(d), "with files that are still being read it takes longer, but not for ever");
        d.autosave.end();
        d.autosave.begin(d.project.folder);
        d.frame();
        d.autosave.before_play([&] { return d.unsaved(); });
        check(!still_opening(d), "Play has begun: from then on it is one of the game");
    }
    std::printf("Opened again from a copy:\n");
    for (const bool saved : {false, true}) {
        Desk d(saved ? "again, saved" : "again");
        d.autosave.end();
        {
            AutosaveFolder gone;
            gone.begin(d.project.folder);
            gone.opened();
            make_copy(gone, "one");
            gone.crashed();
        }
        auto found = left_overs(d.project.folder);
        if (found.size() != 1) { check(false, "(there is one)"); return; }
        const fs::path old = d.kept = found[0].folder;
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        d.autosave.begin(d.project.folder);
        d.autosave.keep(std::move(found[0]));
        d.change(d.documents[0], "one");
        d.wait(60.0);
        const bool stays = fs::exists(old) && d.copies == 0;
        if (saved) {
            d.save(d.documents[0]);
            d.wait(1.0);
            check(stays && !fs::exists(old), "it is saved: the copy is not needed any more");
        } else {
            d.wait(70.0);
            check(stays && !fs::exists(old) && d.in_copy("1_main.scene") == "one", "that copy stays until there is a new one");
        }
    }
    {
        Desk d("again, crashed");
        d.autosave.end();
        {
            AutosaveFolder gone;
            gone.begin(d.project.folder);
            gone.opened();
            make_copy(gone, "one");
            gone.crashed();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        d.autosave.begin(d.project.folder);
        d.autosave.keep(std::move(left_overs(d.project.folder).at(0)));
        d.change(d.documents[0], "one");
        d.wait(20.0);
        const bool said = d.autosave.crashed();
        const auto found = left_overs(d.project.folder);
        check(said && found.size() == 1 && is_the_copy(found[0], "one"), "the editor goes down again before that: it is offered again");
    }

    std::tm t{};
    t.tm_year = 101; t.tm_mon = 11; t.tm_mday = 3; t.tm_hour = 9; t.tm_min = 5; t.tm_isdst = -1;
    check(when_text(std::mktime(&t)) == "3 December, 09:05" && when_text(std::time(nullptr)).rfind("today, ", 0) == 0, "when that was, for the user: " + when_text(std::time(nullptr)));

    Project p("one file");
    const std::string file = utf8(p.folder / "a.txt");
    const bool        ok = schizo::scene::write_file(file, "first").empty() && schizo::scene::write_file(file, "second").empty();
    fs::create_directories(p.folder / "folder.txt" / "in it");
    const std::string why = schizo::scene::write_file(utf8(p.folder / "folder.txt"), "text");
    check(ok && read(p.folder / "a.txt") == "second" && how_many_in(p.folder) == 2 && !why.empty(), "a file is written whole, or it says why not: " + why);
}

// ---- what the next start asks ---------------------------------------------------

struct Screen {
    std::optional<ProjectQuestion> question;
    ProjectQuestion::Answer        answer = ProjectQuestion::Answer::None;
    std::string                    text;             // what is to be read in the window

    void frame() {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1200, 700);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::LogToBuffer();
        if (question && answer == ProjectQuestion::Answer::None) answer = question->frame();
        text = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
        ImGui::Render();
        for (ImTextureData* t : *ImGui::GetDrawData()->Textures)   // "uploaded"
            if (t->Status == ImTextureStatus_WantDestroy) { t->SetTexID(ImTextureID_Invalid); t->SetStatus(ImTextureStatus_Destroyed); }
            else if (t->Status != ImTextureStatus_OK)     { t->SetTexID(static_cast<ImTextureID>(1)); t->SetStatus(ImTextureStatus_OK); }
    }
    // As when the project is opened. False: there is nothing to ask.
    bool ask(const Project& p, bool without_scripts = false) {
        question.reset();
        frame();
        question = ProjectQuestion::before(p.folder, "My Game", without_scripts);
        answer   = ProjectQuestion::Answer::None;
        for (int i = 0; i < 4; ++i) frame();         // the window finds its size
        return question.has_value();
    }
    // Clicks what has this label. False when there is no such thing.
    bool press(const char* label) {
        for (int i = 0; i < 3; ++i) frame();
        ImGuiContext& g = *ImGui::GetCurrentContext();
        if (g.OpenPopupStack.empty()) return false;
        ImGuiWindow* w = g.OpenPopupStack.back().Window;
        const ImGuiID id = ImHashStr(label, 0, w->ID);
        const ImRect r = w->Rect();
        for (float y = r.Min.y; y < r.Max.y; y += 5.0f)
            for (float x = r.Min.x + 6.0f; x < r.Max.x; x += 12.0f) {
                ImGui::GetIO().AddMousePosEvent(x, y);
                frame();
                if (g.HoveredId != id) continue;
                ImGui::GetIO().AddMouseButtonEvent(0, true);  frame();
                ImGui::GetIO().AddMouseButtonEvent(0, false); frame();
                ImGui::GetIO().AddMousePosEvent(-100.0f, -100.0f); frame();
                return true;
            }
        return false;
    }
    void key(ImGuiKey k) {
        for (int i = 0; i < 3; ++i) frame();
        ImGui::GetIO().AddKeyEvent(k, true);  frame();
        ImGui::GetIO().AddKeyEvent(k, false); frame();
    }
    bool says(const std::string& what) const { return text.find(what) != std::string::npos; }
};

// An editor went down with this project: `what` was not saved, nothing when that is empty.
void went_down(const Project& p, const std::string& what, bool opening) {
    AutosaveFolder f;
    f.begin(p.folder);
    if (!opening) f.opened();
    if (!what.empty()) make_copy(f, what);
    f.crashed();
}

void the_question() {
    std::printf("What the next start asks:\n");
    using Answer = ProjectQuestion::Answer;
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;   // as the editor has it
    Screen s;
    {
        Project p("question");
        check(!s.ask(p), "nothing, when nothing happened");
        went_down(p, "", false);
        check(!s.ask(p) && !fs::exists(p.autosave()), "nothing, when everything was saved");

        fs::create_directories(p.folder / "scenes");
        write(p.folder / "scenes/main.scene", "x");
        fs::last_write_time(p.folder / "scenes/main.scene", fs::file_time_type::clock::now() - std::chrono::hours(1));
        went_down(p, "one", false);
        check(s.ask(p) && s.says("My Game was not closed properly") && s.says("main.scene") && !s.says("newer") && !s.question->without_scripts,
              "what was not saved is offered, by the names of its files");
        check(s.says("fire.vfx   (its file is not there any more)"), "a file that is gone by now is said to be");
        fs::last_write_time(p.folder / "scenes/main.scene", fs::file_time_type::clock::now() + std::chrono::seconds(30));
        s.ask(p);
        check(s.says("main.scene   (its file is newer than the copy: "), "and one that was written since the copy as well");
        for (int i = 0; i < 100; ++i) s.frame();
        check(s.answer == Answer::None && !left_overs(p.folder).size(), "it waits, and no second editor is asked the same");
        s.key(ImGuiKey_Escape);
        check(s.answer == Answer::Back, "Escape: not opened");
        check(s.ask(p) && s.press("Back to the projects") && s.answer == Answer::Back, "and so does the button");
        check(s.ask(p) && s.press("Open what was saved") && s.answer == Answer::Saved, "opened as it was saved");
        check(s.ask(p) && s.press("Open an empty scene") && s.answer == Answer::Empty, "opened without a scene");
        check(s.ask(p) && s.press("Without scripts and editor extensions") && s.answer == Answer::None && s.question->without_scripts && s.press("Without scripts and editor extensions") && !s.question->without_scripts,
              "without scripts and extensions, when somebody ticks that");
        s.ask(p);
        s.key(ImGuiKey_Enter);
        LeftOver l = s.question->take_copy();
        check(s.answer == Answer::Copy && is_the_copy(l, "one"), "until then the copy was still there each time; Enter opens it");
        l = {};
        check(s.ask(p, true) && s.question->without_scripts && s.press("Open the copy") && s.answer == Answer::Copy, "the button too; and --safe-start has ticked the box");
        check(s.ask(p) && s.press("Delete the copy...") && s.answer == Answer::None && s.press("Keep it") && s.press("Delete the copy...") && s.press("Delete it") && s.answer == Answer::None,
              "deleting it is asked twice");
        check(!s.says("in a copy") && s.press("Open") && s.answer == Answer::Saved && !s.ask(p) && !fs::exists(p.autosave()), "it is gone then, and the project can be opened");
    }
    {
        Project p("stopped while opening");
        went_down(p, "", true);
        check(s.ask(p) && s.says("while it was opening this project") && s.question->without_scripts, "it went down while it opened the project: the box is ticked");
        s.key(ImGuiKey_Escape);
        check(s.ask(p), "not opened, that is asked again");
        s.key(ImGuiKey_Enter);
        check(s.answer == Answer::Saved && s.question->without_scripts && !s.ask(p), "opened, it is not");
    }
    {
        Project p("two of them");
        went_down(p, "older", false);
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        went_down(p, "newer", true);
        check(s.ask(p) && s.says("older copies too (1)") && s.question->without_scripts, "two of them: the newer one is offered");
        s.key(ImGuiKey_Enter);
        LeftOver l = s.question->take_copy();
        const bool newer = is_the_copy(l, "newer");
        delete_left_over(l);
        check(newer && s.ask(p) && !s.question->without_scripts && is_the_copy(s.question->take_copy(), "older"), "and the older one at the next start");
    }
    s.question.reset();
    ImGui::DestroyContext();
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
    wchar_t me[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, me, MAX_PATH);
    g_me = utf8(fs::path(me));
#else
    g_me = utf8(fs::canonical("/proc/self/exe"));
#endif
    if (argc == 4 && std::strcmp(argv[1], "--editor") == 0) return editor(argv[2], from_utf8(argv[3]));

    editors_that_end();
    several();
    what_is_in_the_folder();
    when_there_is_a_copy();
    the_question();

    std::error_code ec;
    fs::remove_all("autosave_check_tmp", ec);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
