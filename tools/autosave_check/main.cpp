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
//   autosave_check                    the check
//   autosave_check --editor <what> <project>     one of the children
// ============================================================================
#include "autosave_folder.h"

#include "diagnostics/crash_handler.h"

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
#include <string>
#include <thread>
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

    std::error_code ec;
    fs::remove_all("autosave_check_tmp", ec);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
