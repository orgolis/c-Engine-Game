// ============================================================================
// crash_check — verifies the gws_diagnostics crash handler + reporting.
// ============================================================================
//
// Parent mode (no args): tests the in-process pieces (ring-buffer log capture,
// non-terminating write_report, the folder keeps the newest reports only), then
// spawns itself once per crash type (segv / abort / throw / worker) and confirms
// each dying child left a crash report on disk with what the other threads were
// doing, and that the line in it that names the frames does name them: it is run
// here as a developer would.
//
// Child mode (`--crash <type> <report_dir>`): installs the handler and triggers
// the crash — the handler writes the report and terminates the process.
//
// Hang mode (`--hang <idle|stall|busy> <report_dir>`): arms the hang watchdog and
// stops ticking -- `idle` inside hang_waiting_for_events (a minimized window:
// no report may be written), `stall` without it (a report must be). `busy` stalls
// three times with every thread in the heap, as while a scene loads: the report must
// not turn that into a standstill without end.

#include "diagnostics/crash_handler.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
#include <thread>
#include <chrono>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <signal.h>
#  include <sys/syscall.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

namespace fs = std::filesystem;

// ---- child: install + crash ------------------------------------------------
static int child_crash(const std::string& type, const std::string& dir) {
    gws::diag::CrashConfig cc;
    cc.app_name    = "crash_check";
    cc.version     = "test";
    cc.report_dir  = dir;
    cc.show_dialog = false;   // headless — never pop a MessageBox
    cc.context_provider = [] { return std::string("test-context-marker\n"); };
    if (type == "segv") {
        std::ofstream(fs::path(dir) / "run.play") << "what was pressed";
        cc.take_along = [dir] { return (fs::path(dir) / "run.play").string(); };
    }
    gws::diag::init_logging(dir, "crash_check");
    gws::diag::install_crash_handler(cc);
    spdlog::info("crash_check child: about to crash via '{}'", type);

    if (type == "segv")  { volatile int* p = nullptr; *p = 42; }
    else if (type == "abort") { std::abort(); }
    else if (type == "throw") { throw std::runtime_error("boom from crash_check"); }
    else if (type == "worker") {
#if defined(_WIN32)
        spdlog::info("the main thread is {}", GetCurrentThreadId());
#else
        spdlog::info("the main thread is {}", syscall(SYS_gettid));
#endif
        std::thread([] { volatile int* p = nullptr; *p = 42; }).join();
    }
    return 0;  // unreachable if the crash + handler worked
}

// ---- child: hammer the log file -------------------------------------------
// Two of these run at once. Before one-process-per-file they shared a handle
// and tore each other's lines -- four such tears are visible in the shipped
// editor.log, one of them mid-timestamp, and past the rotation threshold the
// damage stops being cosmetic and starts deleting lines outright.
static int child_logspam(const std::string& dir, const std::string& tag) {
    gws::diag::init_logging(dir, "crash_check_log");
    for (int i = 0; i < 3000; ++i)
        spdlog::info("[{}] line {:04d} padding-padding-padding-padding", tag, i);
    if (auto l = spdlog::default_logger()) l->flush();
    return 0;
}

// Takes memory and gives it back, as loading does.
static void use_the_heap(unsigned r, const std::function<bool()>& on) {
    std::vector<void*> held(64);
    while (on()) {
        for (int i = 0; i < 500; ++i) {
            r = r * 1664525u + 1013904223u;
            void*& p = held[r >> 8 & 63u];
            std::free(p);
            p = std::malloc((r >> 14) % (r & 1u ? 300000u : 3000u) + 1u);
        }
    }
    for (void* p : held) std::free(p);
}

static std::vector<fs::path> reports_in(const fs::path& dir) {
    std::vector<fs::path> found;
    std::error_code ec;
    for (auto& f : fs::directory_iterator(dir, ec))
        if (f.path().filename().string().rfind("hang_report_", 0) == 0) found.push_back(f.path());
    std::sort(found.begin(), found.end());
    return found;
}

// ---- child: the hang watchdog, idle or stalled ------------------------------
static int child_hang(const std::string& mode, const std::string& dir) {
    // The report is written beside the stall, and takes longer on a slow computer.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    const auto report_missing = [&dir, until](size_t number = 1) {
        return reports_in(dir).size() < number && std::chrono::steady_clock::now() < until;
    };
    gws::diag::CrashConfig cc;
    cc.app_name    = "crash_check";
    cc.version     = "test";
    cc.report_dir  = dir;
    cc.show_dialog = false;
    gws::diag::install_crash_handler(cc);
    if (mode == "busy") {
        gws::diag::install_hang_watchdog(0.2);
        std::atomic<bool> stop{false};
        std::vector<std::thread> threads;
        for (unsigned i = 0; i < 2; ++i)      // (more of them only make the report take longer)
            threads.emplace_back([&stop, i] { use_the_heap(1000u + i, [&stop] { return !stop.load(); }); });
        while (report_missing(3)) {
            gws::diag::hang_heartbeat();
            const size_t so_far = reports_in(dir).size();
            const auto again = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            use_the_heap(1, [&] { return reports_in(dir).size() == so_far && std::chrono::steady_clock::now() < again; });
        }
        stop = true;
        for (auto& t : threads) t.join();
        return 0;
    }
    std::thread([] { std::this_thread::sleep_for(std::chrono::minutes(5)); }).detach();   // another thread for the report
    gws::diag::install_hang_watchdog(1.0);
    gws::diag::hang_heartbeat();
    for (int i = 0; i < 40; ++i) gws::diag::hang_heartbeat();     // past the start, which may take longer
    if (mode == "load" || mode == "stuck") {
        {
            const gws::diag::HangPatience patience("a scene is loaded");
            std::this_thread::sleep_for(std::chrono::milliseconds(4000));
            while (mode == "stuck" && report_missing()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        gws::diag::hang_heartbeat();
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));   // the first frame after it
        gws::diag::hang_heartbeat();
        return 0;
    }
    if (mode == "idle") gws::diag::hang_waiting_for_events(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(4000));
    if (mode == "idle") gws::diag::hang_waiting_for_events(false);
    gws::diag::hang_heartbeat();
    while (mode == "stall" && report_missing()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    return 0;
}

// The system's words for starting a program, waiting for it, and finding itself.
#if defined(_WIN32)
using Process = HANDLE;
static unsigned long number_of(Process p) { return GetProcessId(p); }
static HANDLE spawn(const std::string& exe, const std::string& args) {
    std::string cmd = "\"" + exe + "\" " + args;
    std::vector<char> buf(cmd.begin(), cmd.end()); buf.push_back('\0');
    STARTUPINFOA si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, buf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}
// Whether it comes to its end by itself. One that does not is ended.
static bool ends(HANDLE process) {
    if (process == nullptr) return false;
    const bool ended = WaitForSingleObject(process, 90000) == WAIT_OBJECT_0;
    if (!ended) TerminateProcess(process, 1);
    CloseHandle(process);
    return ended;
}
static std::string self_path() {
    char b[MAX_PATH]; DWORD n = GetModuleFileNameA(nullptr, b, MAX_PATH);
    return std::string(b, n);
}
// addr2line's command, or nothing when it is not on this computer.
static std::string addr2line(const std::string& arguments) {
    std::string tool;
    char buf[MAX_PATH] = {};
    if (SearchPathA(nullptr, "addr2line.exe", nullptr, MAX_PATH, buf, nullptr)) tool = buf;
    else if (fs::exists("C:/Strawberry/c/bin/addr2line.exe")) tool = "C:/Strawberry/c/bin/addr2line.exe";
    // (cmd takes one pair of quotes off a command that starts with one)
    return tool.empty() ? tool : "\"\"" + tool + "\" " + arguments + "\"";
}
// What every stack of a whole report ends with: where the system starts a thread.
static bool is_whole(const std::string& stack) { return stack.find("BaseThreadInitThunk") != std::string::npos; }
#else
using Process = pid_t;
static unsigned long number_of(Process p) { return static_cast<unsigned long>(p); }
static Process spawn(const std::string& exe, const std::string& args) {
    const std::string cmd = "exec \"" + exe + "\" " + args + " 2>/dev/null";
    const pid_t child = fork();
    if (child == 0) {
        execl("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    return child;
}
static bool ends(Process process) {
    if (process <= 0) return false;
    for (int i = 0; i < 9000; ++i) {
        if (waitpid(process, nullptr, WNOHANG) == process) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    kill(process, SIGKILL);
    waitpid(process, nullptr, 0);
    return false;
}
static std::string self_path() {
    std::error_code ec;
    return fs::read_symlink("/proc/self/exe", ec).string();
}
static std::string addr2line(const std::string& arguments) {
    return std::system("command -v addr2line >/dev/null 2>&1") == 0 ? "addr2line " + arguments : std::string();
}
// The main thread's ends in the program's own start, called by the C library; any other in the library.
static bool is_whole(const std::string& stack) {
    std::vector<std::string> frames;
    for (size_t at = stack.find("\n#"); at != std::string::npos; at = stack.find("\n#", at + 1))
        frames.push_back(stack.substr(at + 1, stack.find('\n', at + 1) - at - 1));
    for (size_t i = frames.size() > 2 ? frames.size() - 2 : 0; i < frames.size(); ++i)
        if (frames[i].find("libc.so") != std::string::npos) return true;
    return false;
}
#define _popen popen
#define _pclose pclose
#endif

// The addresses of a report's (first) line "addr2line -f -C -e <program> <addresses>".
static std::string reported_addresses(const fs::path& report, const std::string& program) {
    const std::string head = "addr2line -f -C -e " + program + " ";
    std::ifstream f(report);
    for (std::string line; std::getline(f, line);)
        if (line.rfind(head, 0) == 0) return line.substr(head.size());
    return {};
}

// What addr2line says about them: a line with the function, one with the place,
// for each address. Empty when there is no addr2line on this computer.
static std::vector<std::string> name_addresses(const std::string& exe, const std::string& addresses) {
    std::vector<std::string> lines;
    const std::string cmd = addr2line("-f -C -e \"" + exe + "\" " + addresses);
    if (cmd.empty()) return lines;
    if (FILE* p = _popen(cmd.c_str(), "r")) {
        char line[1024];
        while (std::fgets(line, sizeof line, p)) {
            std::string s(line);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            lines.push_back(s);
        }
        _pclose(p);
    }
    return lines;
}

static std::string read_all(const fs::path& p) {
    std::ifstream f(p);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    if (argc >= 4 && std::string(argv[1]) == "--crash")
        return child_crash(argv[2], argv[3]);
    if (argc >= 4 && std::string(argv[1]) == "--logspam")
        return child_logspam(argv[2], argv[3]);
    if (argc >= 4 && std::string(argv[1]) == "--hang")
        return child_hang(argv[2], argv[3]);

    std::printf("crash_check: crash handler + reporting\n");
    std::error_code ec;
    fs::path base = fs::temp_directory_path(ec) / "gws_crash_check";
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);

    int fails = 0;
    auto check = [&](const std::string& what, bool ok) {
        std::printf("  [%s] %s\n", ok ? " OK " : "FAIL", what.c_str());
        if (!ok) ++fails;
    };

    // ---- 1) in-process: ring buffer + non-terminating write_report ----------
    {
        fs::path d = base / "manual";
        fs::create_directories(d, ec);
        gws::diag::init_logging(d.string(), "crash_check");
        spdlog::info("marker-line-alpha");
        spdlog::warn("marker-line-bravo");

        auto lines = gws::diag::recent_log_lines(50);
        bool has = false;
        for (const auto& l : lines) if (l.find("marker-line-bravo") != std::string::npos) has = true;
        check("ring buffer captures recent log lines", has);

        gws::diag::CrashConfig cc;
        cc.app_name = "crash_check"; cc.report_dir = d.string(); cc.show_dialog = false;
        gws::diag::install_crash_handler(cc);

        std::string rp = gws::diag::write_report("manual self-test");
        check("write_report() creates a report file", !rp.empty() && fs::exists(rp, ec));
        if (!rp.empty() && fs::exists(rp, ec)) {
            const std::string all = read_all(rp);
            check("report embeds the recent log", all.find("marker-line-bravo") != std::string::npos);
            check("report embeds system info",     all.find("--- system ---") != std::string::npos);
        }
    }

    // ---- 1b) the folder keeps the newest reports, and no memory dumps --------
    {
        fs::path d = base / "keep";
        fs::create_directories(d, ec);
        const auto now = fs::file_time_type::clock::now();
        const auto make = [&](const std::string& name, int days_old) {
            std::ofstream(d / name) << name;
            fs::last_write_time(d / name, now - std::chrono::hours(24 * days_old), ec);
        };
        for (int i = 0; i < 60; ++i) {
            make("crash_report_" + std::to_string(i) + ".txt", 60 - i);
            make("hang_report_" + std::to_string(i) + ".txt", i);
        }
        for (const char* name : {"crash_20260801_120000.dmp", "hang_20260801_120000.dmp"}) make(name, 1);
        const std::vector<const char*> others = {"editor.log", "editor-1234.log", "crash_notes.txt", "my hang_report_1.txt", "world.dmp"};
        for (const char* name : others) make(name, 400);
        gws::diag::CrashConfig cc;
        cc.app_name = "crash_check"; cc.report_dir = d.string(); cc.show_dialog = false;
        gws::diag::install_crash_handler(cc);

        bool newest = true, dumps = false, all_others = true;
        for (int i = 0; i < 60; ++i) {
            newest &= fs::exists(d / ("crash_report_" + std::to_string(i) + ".txt")) == (i >= 10);
            newest &= fs::exists(d / ("hang_report_" + std::to_string(i) + ".txt")) == (i < 50);
        }
        for (auto& f : fs::directory_iterator(d, ec)) dumps |= f.path().filename().string().find("_20260801_") != std::string::npos;
        for (const char* name : others) all_others &= fs::exists(d / name);
        check("the folder keeps the 50 newest reports of each kind", newest);
        check("the memory dumps of older versions go", !dumps);
        check("nothing else in the folder is touched", all_others);
    }

    // ---- 2) child processes: each crash type leaves a report ----------------
    const std::string self = self_path();
    // All children run side by side; their results are read one after the other.
    const std::vector<const char*> crashes = {"segv", "abort", "throw", "worker"}, hangs = {"idle", "stall", "busy", "load", "stuck"};
    std::vector<Process> crashing, hanging;
    const auto start = [&](const char* mode, const std::string& type, const std::string& folder) {
        fs::create_directories(base / folder, ec);
        return spawn(self, std::string(mode) + " " + type + " \"" + (base / folder).string() + "\"");
    };
    for (const char* mode : hangs)   hanging.push_back(start("--hang", mode, std::string("hang_") + mode));
    for (const char* type : crashes) crashing.push_back(start("--crash", type, type));
    for (size_t i = 0; i < crashes.size(); ++i) {
        const char* type = crashes[i];
        const fs::path d = base / type;
        std::printf("  child that crashes (%s)\n", type);
        const std::string number = std::to_string(number_of(crashing[i]));
        ends(crashing[i]);

        bool report = false;
        fs::path report_file;
        for (auto& e : fs::directory_iterator(d, ec)) {
            const auto name = e.path().filename().string();
            if (name.rfind("crash_report_", 0) == 0 && e.path().extension() == ".txt") {
                report = true;
                report_file = e.path();
            }
        }
        check(std::string("child '") + type + "' wrote a crash report", report);
        const std::string stem = report_file.stem().string();
        if (std::string(type) == "segv")
            check("  with the file that goes along, under its name", read_all(fs::path(report_file).replace_extension(".play")) == "what was pressed");
        check("  with its number in the name, so two that crash together write two",
              stem.size() > number.size() && stem.substr(stem.size() - number.size()) == number);
        const std::string text = read_all(report_file);
        const size_t others = text.find("=== other threads ===");
        check("  with what the other threads were doing", others != std::string::npos && text.find("\n#00 ", others) != std::string::npos);
        if (std::string(type) == "worker") {
            const std::string says = "the main thread is ";
            const size_t at = text.find(says);
            const unsigned long id = at == std::string::npos ? 0 : std::strtoul(text.c_str() + at + says.size(), nullptr, 10);
            check("  the main thread among them, when another one crashed",
                  text.find("[thread " + std::to_string(id), others) != std::string::npos);
        }

        // The line for addr2line has to work as it stands. It gave addresses
        // without the program's base once, and every name came out as "??".
        if (std::string(type) == "segv") {
            const std::string addresses = reported_addresses(report_file, fs::path(self).filename().string());
            check("the report has a line for addr2line", !addresses.empty());
            const std::vector<std::string> named = name_addresses(self, addresses);
            if (named.empty()) {
                std::printf("  (no addr2line on this computer: its answer is not checked)\n");
            } else {
                std::printf("  addr2line: %s, %s\n", named[0].c_str(), named.size() > 1 ? named[1].c_str() : "");
                check("addr2line names the function that crashed", named[0].find("??") == std::string::npos);
            }
        }
    }

    // ---- 3) two processes must not share one log file -----------------------
    {
        fs::path d = base / "lograce";
        fs::create_directories(d, ec);
        std::printf("  spawning two concurrent loggers...\n");
        Process ha = spawn(self, "--logspam \"" + d.string() + "\" A");
        Process hb = spawn(self, "--logspam \"" + d.string() + "\" B");
        ends(ha);
        ends(hb);

        std::vector<fs::path> logs;
        for (auto& e : fs::directory_iterator(d, ec))
            if (e.path().extension() == ".log") logs.push_back(e.path());
        check("two concurrent processes get two log files", logs.size() == 2);

        // The property that actually matters. A torn write is a line with a
        // timestamp somewhere other than the start -- one process's bytes
        // landing in the middle of another's line.
        int torn = 0, mixed = 0;
        for (const auto& lp : logs) {
            std::ifstream f(lp);
            std::string line; bool sawA = false, sawB = false;
            while (std::getline(f, line)) {
                if (line.find("[20", 1) != std::string::npos) ++torn;
                if (line.find("[A]") != std::string::npos) sawA = true;
                if (line.find("[B]") != std::string::npos) sawB = true;
            }
            if (sawA && sawB) ++mixed;
        }
        check("no torn writes across either log", torn == 0);
        check("neither log carries both processes' lines", mixed == 0);
    }

    // ---- 4) the hang watchdog: a wait for the window is not a hang -----------
    for (size_t i = 0; i < hangs.size(); ++i) {
        const std::string mode = hangs[i];
        const bool ended = ends(hanging[i]);
        const std::vector<fs::path> reports = reports_in(base / ("hang_" + mode));
        if (mode == "idle") {
            check("hang watchdog: asleep waiting for the window (minimized) -- no hang report", reports.empty());
            continue;
        }
        if (mode == "load") {
            check("hang watchdog: a scene that takes four times as long to load, and a slow frame after it -- no hang report",
                  ended && reports.empty());
            continue;
        }
        if (mode == "stuck")
            check("hang watchdog: one that never ends -- a hang report", ended && !reports.empty());
        else if (mode == "stall")
            check("hang watchdog: a real stall of the same length -- a hang report", ended && !reports.empty());
        else
            check("hang watchdog: reports about a program busy with its heap do not stop it for good", ended && reports.size() >= 3);

        // Every stack goes down to where the system starts a thread. They ended after a line or
        // two once, also those of a thread that runs on while its stack is read.
        size_t stacks = 0, whole = 0, main_thread = 0;
        for (const fs::path& r : reports) {
            const std::string text = read_all(r), head = "--- call stack (";
            for (size_t at = text.find(head); at != std::string::npos;) {
                const size_t next = text.find(head, at + 1);
                const std::string stack = text.substr(at, next == std::string::npos ? next : next - at);
                ++stacks;
                main_thread += stack.rfind(head + "hung thread", 0) == 0;
                whole += is_whole(stack);
                at = next;
            }
        }
        std::printf("  %s: %zu reports, %zu of %zu stacks are whole\n", mode.c_str(), reports.size(), whole, stacks);
        check("  three stacks of the main thread, and what the others did", main_thread == 3 * reports.size() && stacks > main_thread);
        check("  every stack is whole", stacks > 0 && whole == stacks);
    }

    fs::remove_all(base, ec);
    std::printf("crash_check: %s\n", fails == 0 ? "ALL OK" : "FAILED");
    return fails == 0 ? 0 : 1;
}
