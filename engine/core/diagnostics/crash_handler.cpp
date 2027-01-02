#include "crash_handler.h"
#include "image_base.h"

#include <spdlog/spdlog.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/ringbuffer_sink.h>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <chrono>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <dbghelp.h>
#  include <tlhelp32.h>
#else
#  include "linux_stacks.h"
#  include <fcntl.h>
#  include <signal.h>
#  include <sys/file.h>
#  include <unistd.h>
#endif

namespace gws::diag {

namespace {

CrashConfig                                    g_config;
std::atomic<bool>                              g_installed{false};
// The program's base address as its file has it, read at the start: a crash is
// no moment to go looking for files.
[[maybe_unused]] uint64_t                      g_exe_base = 0;

// Create a directory tree (all intermediate components), no-throw.
void ensure_dir(const std::string& dir) {
    if (dir.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
}

// Of the files in `dir` named <start>...<end>, only the `keep` newest stay.
void keep_newest(const std::string& dir, std::string_view start, std::string_view end, size_t keep) {
    namespace fs = std::filesystem;
    const fs::path first(start), last(end);     // (compared as the system has them: any name is possible)
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), none; !ec && it != none; it.increment(ec)) {
        const fs::path name = it->path().filename();
        std::error_code no;
        if (name.native().starts_with(first.native()) && name.native().ends_with(last.native()) && it->is_regular_file(no))
            files.emplace_back(it->last_write_time(no), it->path());
    }
    if (files.size() <= keep) return;
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = keep; i < files.size(); ++i) fs::remove(files[i].second, ec);
}
std::atomic<bool>                              g_in_handler{false};
std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> g_ring;

// spdlog is built with SPDLOG_WCHAR_FILENAMES here, so filename_t is std::wstring
// on Windows — convert our UTF-8 std::string path to the expected type.
spdlog::filename_t to_filename(const std::string& s) {
#if defined(_WIN32) && defined(SPDLOG_WCHAR_FILENAMES)
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
#else
    return s;
#endif
}

// The time, for the head of a report. In a file name the number of this process
// follows: two programs that stop in the same second write two reports.
std::string timestamp(bool for_filename) {
#if defined(_WIN32)
    SYSTEMTIME t;
    GetLocalTime(&t);
    char buf[48];
    if (for_filename)
        std::snprintf(buf, sizeof buf, "%04d%02d%02d_%02d%02d%02d_%lu",
                      t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, GetCurrentProcessId());
    else
        std::snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d",
                      t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return buf;
#else
    std::time_t tt = std::time(nullptr);
    std::tm tm{};
#  if defined(_MSC_VER)
    localtime_s(&tm, &tt);
#  else
    localtime_r(&tt, &tm);
#  endif
    char buf[32];
    std::strftime(buf, sizeof buf, for_filename ? "%Y%m%d_%H%M%S" : "%Y-%m-%d %H:%M:%S", &tm);
    return for_filename ? buf + ("_" + std::to_string(getpid())) : buf;
#endif
}

void append_recent_log(std::ostringstream& out) {
    out << "\n--- recent log (newest last) ---\n";
    const auto lines = recent_log_lines();
    if (lines.empty()) { out << "(no ring-buffer sink installed)\n"; return; }
    for (const auto& l : lines) {
        out << l;
        if (l.empty() || l.back() != '\n') out << '\n';
    }
}

void append_system_info(std::ostringstream& out) {
    out << "\n--- system ---\n";
#if defined(_WIN32)
    // OS version straight from the kernel (GetVersionEx lies without a manifest).
    typedef LONG (WINAPI * RtlGetVersionPtr)(PRTL_OSVERSIONINFOW);
    RTL_OSVERSIONINFOW vi{};
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (HMODULE nt = GetModuleHandleW(L"ntdll.dll")) {
        if (auto p = reinterpret_cast<RtlGetVersionPtr>(GetProcAddress(nt, "RtlGetVersion")))
            p(&vi);
    }
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    GlobalMemoryStatusEx(&mem);
    char buf[256];
    std::snprintf(buf, sizeof buf, "os:  Windows %lu.%lu build %lu\n",
                  vi.dwMajorVersion, vi.dwMinorVersion, vi.dwBuildNumber);
    out << buf;
    std::snprintf(buf, sizeof buf, "cpu: %lu logical processors\n", si.dwNumberOfProcessors);
    out << buf;
    std::snprintf(buf, sizeof buf, "ram: %.1f GB total, %.1f GB available\n",
                  mem.ullTotalPhys / (1024.0 * 1024 * 1024),
                  mem.ullAvailPhys / (1024.0 * 1024 * 1024));
    out << buf;
    // Per-process too: a stall that eats memory is a very different bug
    // depending on whether the memory was ours.
    out << "mem: " << memory_summary() << "\n";
#else
    out << linux_stacks::system();
#endif
}

// ---- breadcrumbs + frame history --------------------------------------------

std::mutex g_crumb_mutex;
struct Crumb { uint64_t at_ns; std::string text; };
std::vector<Crumb> g_crumbs;          // ring, newest appended
size_t             g_crumb_next = 0;
constexpr size_t   kMaxCrumbs = 96;

std::mutex          g_frame_mutex;
std::vector<double> g_frame_ms;       // ring of recent frame times
size_t              g_frame_next = 0;
constexpr size_t    kMaxFrames = 240;

uint64_t mono_ns();   // defined with the watchdog below

void append_breadcrumbs(std::ostringstream& out) {
    out << "\n--- breadcrumbs (newest last) ---\n";
    std::lock_guard<std::mutex> lk(g_crumb_mutex);
    if (g_crumbs.empty()) { out << "(none recorded)\n"; return; }
    const uint64_t now = mono_ns();
    // Walk the ring oldest-first.
    for (size_t i = 0; i < g_crumbs.size(); ++i) {
        const Crumb& c = g_crumbs[(g_crumb_next + i) % g_crumbs.size()];
        if (c.text.empty()) continue;
        char buf[32];
        std::snprintf(buf, sizeof buf, "-%7.2fs  ", double(now - c.at_ns) / 1.0e9);
        out << buf << c.text << "\n";
    }
}

void append_frame_history(std::ostringstream& out) {
    out << "\n--- frame times, most recent last (ms) ---\n";
    std::lock_guard<std::mutex> lk(g_frame_mutex);
    if (g_frame_ms.empty()) { out << "(none recorded)\n"; return; }
    double sum = 0.0, worst = 0.0;
    for (double v : g_frame_ms) { sum += v; if (v > worst) worst = v; }
    char buf[128];
    std::snprintf(buf, sizeof buf, "count %zu, mean %.2fms (%.0f fps), worst %.2fms\n",
                  g_frame_ms.size(), sum / double(g_frame_ms.size()),
                  1000.0 / (sum / double(g_frame_ms.size())), worst);
    out << buf;
    int printed = 0;
    for (size_t i = 0; i < g_frame_ms.size(); ++i) {
        const double v = g_frame_ms[(g_frame_next + i) % g_frame_ms.size()];
        std::snprintf(buf, sizeof buf, "%7.2f", v);
        out << buf;
        if (++printed % 12 == 0) out << "\n";
    }
    if (printed % 12 != 0) out << "\n";
}

#if defined(_WIN32)
// --- Windows stack walk + symbolization via DbgHelp -------------------------

std::string exception_code_string(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:      return "ACCESS_VIOLATION";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "ARRAY_BOUNDS_EXCEEDED";
        case EXCEPTION_DATATYPE_MISALIGNMENT: return "DATATYPE_MISALIGNMENT";
        case EXCEPTION_FLT_DIVIDE_BY_ZERO:    return "FLT_DIVIDE_BY_ZERO";
        case EXCEPTION_ILLEGAL_INSTRUCTION:   return "ILLEGAL_INSTRUCTION";
        case EXCEPTION_INT_DIVIDE_BY_ZERO:    return "INT_DIVIDE_BY_ZERO";
        case EXCEPTION_PRIV_INSTRUCTION:      return "PRIV_INSTRUCTION";
        case EXCEPTION_STACK_OVERFLOW:        return "STACK_OVERFLOW";
        case EXCEPTION_IN_PAGE_ERROR:         return "IN_PAGE_ERROR";
        case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "NONCONTINUABLE_EXCEPTION";
        default: {
            char b[32]; std::snprintf(b, sizeof b, "0x%08lX", code); return b;
        }
    }
}

// Another thread as it was at one moment: its registers and a copy of its stack.
struct Stopped {
    CONTEXT           ctx{};
    uint64_t          from = 0;      // where the copy starts: the innermost end
    std::vector<char> stack;
};

// Stops the thread just long enough to copy that. It runs on while the copy is read: a
// thread that is busy, not stuck, would pull its stack away from under the reader.
// Between stopping and resuming nothing may allocate or lock, also not inside a call to
// the system: the thread may be in the heap at that moment, and then both wait forever.
//
// This is also why no report comes with a memory dump. MiniDumpWriteDump stops every
// thread of the process and then allocates, so a standstill of five seconds while a
// scene loaded became one without end, about 1 in 50 times until v0.9.51. A snapshot of
// the process (PssCaptureSnapshot) does not help, the threads are stopped all the same.
// Another process could do it, but nobody could read the dump: GCC leaves no symbols
// that the debuggers of Windows know.
bool stop_and_copy(HANDLE thread, Stopped& out) {
    out.ctx.ContextFlags = CONTEXT_FULL;
    out.stack.resize(size_t{1} << 20);          // the outer end of a larger one is read where it is
    if (SuspendThread(thread) == DWORD(-1)) return false;
    size_t used = 0;
    const BOOL got = GetThreadContext(thread, &out.ctx);
    if (got) {
        out.from = out.ctx.Rsp;
        uint64_t end = out.from;
        const void* of = nullptr;
        MEMORY_BASIC_INFORMATION m{};
        while (VirtualQuery(reinterpret_cast<const void*>(end), &m, sizeof m) == sizeof m && m.State == MEM_COMMIT &&
               (of == nullptr || of == m.AllocationBase)) {
            of = m.AllocationBase;
            end = reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize;
        }
        used = std::min<size_t>(end - out.from, out.stack.size());
        std::memcpy(out.stack.data(), reinterpret_cast<const void*>(out.from), used);
    }
    ResumeThread(thread);
    out.stack.resize(used);
    return got != FALSE;
}

// DbgHelp works for one thread at a time, and does not say whose stack it reads.
std::recursive_mutex g_dbghelp_mutex;
const Stopped*       g_reading = nullptr;

BOOL CALLBACK read_memory(HANDLE proc, DWORD64 at, PVOID to, DWORD size, LPDWORD read) {
    if (g_reading != nullptr && at >= g_reading->from && at + size <= g_reading->from + g_reading->stack.size()) {
        std::memcpy(to, g_reading->stack.data() + (at - g_reading->from), size);
        *read = size;
        return TRUE;
    }
    SIZE_T n = 0;
    const BOOL ok = ReadProcessMemory(proc, reinterpret_cast<LPCVOID>(at), to, size, &n);
    *read = static_cast<DWORD>(n);
    return ok;
}

// Append a symbolized call stack. `ctx` may be a crash context (from SEH) or
// a freshly captured one. Frames print module+RVA always (works on stripped
// builds → symbolize offline with addr2line) plus symbol/file:line when DbgHelp
// can resolve them.
// `thread` defaults to the caller; the stack of another one comes as a copy.
void append_stack(std::ostringstream& out, CONTEXT ctx, const char* what,
                  HANDLE thread_in = nullptr, const Stopped* copy = nullptr) {
    const HANDLE proc = GetCurrentProcess();
    const HANDLE thread = (thread_in != nullptr) ? thread_in : GetCurrentThread();
    std::lock_guard<std::recursive_mutex> one_at_a_time(g_dbghelp_mutex);

    // ONCE per process, not once per stack. SymInitialize with
    // fInvadeProcess=TRUE enumerates and loads symbols for every loaded
    // module -- including the ~100MB NVIDIA driver DLLs. A hang report walks
    // 3 main-thread samples plus up to 16 other threads, so calling it per
    // stack ran it 19 times and made the report itself consume gigabytes and
    // seconds, inflating the very stall it was measuring. No SymCleanup either:
    // without the list of modules StackWalk64 guesses, and gets lost after a frame.
    static bool sym_ready = false;
    if (!sym_ready) {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        SymInitialize(proc, nullptr, TRUE);
        sym_ready = true;
    } else {
        SymRefreshModuleList(proc);             // (what was loaded since: scripts, a driver)
    }
    g_reading = copy;

    STACKFRAME64 frame{};
    frame.AddrPC.Offset    = ctx.Rip; frame.AddrPC.Mode    = AddrModeFlat;
    frame.AddrFrame.Offset = ctx.Rbp; frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = ctx.Rsp; frame.AddrStack.Mode = AddrModeFlat;

    out << "\n--- call stack (" << what << ") ---\n";
    std::ostringstream addresses;   // the program's own frames, for the addr2line line below
    std::string main_module;

    alignas(SYMBOL_INFO) char sym_buf[sizeof(SYMBOL_INFO) + MAX_SYM_NAME] = {};
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(sym_buf);
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen   = MAX_SYM_NAME;

    for (int i = 0; i < 64; ++i) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thread, &frame, &ctx,
                         read_memory, SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
            break;
        const DWORD64 addr = frame.AddrPC.Offset;
        if (addr == 0) break;

        // Module + RVA (reliable without symbols).
        HMODULE mod = nullptr;
        char modname[MAX_PATH] = "?";
        DWORD64 base = 0;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(addr), &mod) && mod) {
            char full[MAX_PATH];
            if (GetModuleFileNameA(mod, full, MAX_PATH)) {
                const char* slash = std::strrchr(full, '\\');
                std::snprintf(modname, sizeof modname, "%s", slash ? slash + 1 : full);
            }
            base = reinterpret_cast<DWORD64>(mod);
        }
        const DWORD64 rva = base ? (addr - base) : 0;

        char head[128];
        std::snprintf(head, sizeof head, "#%02d  %-20s +0x%08llX",
                      i, modname, static_cast<unsigned long long>(rva));
        out << head;

        // Best-effort symbol + line. Of our own program Windows knows the few names
        // it exports, and would put the nearest one on every frame.
        const bool own = std::strstr(modname, ".exe") != nullptr;
        DWORD64 disp = 0;
        if (!own && SymFromAddr(proc, addr, &disp, sym)) {
            char far_in[24];
            std::snprintf(far_in, sizeof far_in, "+0x%llX", static_cast<unsigned long long>(disp));
            out << "  " << sym->Name << far_in;
        }
        IMAGEHLP_LINE64 line{}; line.SizeOfStruct = sizeof(line);
        DWORD ld = 0;
        if (SymGetLineFromAddr64(proc, addr, &ld, &line)) {
            const char* slash = std::strrchr(line.FileName, '\\');
            out << "  (" << (slash ? slash + 1 : line.FileName) << ":" << line.LineNumber << ")";
        }
        char tail[48];
        std::snprintf(tail, sizeof tail, "   [0x%016llX]", static_cast<unsigned long long>(addr));
        out << tail << "\n";

        // The program's own frames, as addr2line wants them: it counts from the base
        // the file names, and finds nothing for an offset alone.
        if (own) {
            if (main_module.empty()) main_module = modname;
            char r[24];
            std::snprintf(r, sizeof r, "0x%llX ", static_cast<unsigned long long>(g_exe_base + rva));
            addresses << r;
        }
    }

    if (!main_module.empty()) {
        out << "\n--- symbolize offline (dev machine, matching UNSTRIPPED build) ---\n";
        out << "addr2line -f -C -e " << main_module << " " << addresses.str() << "\n";
    }
    g_reading = nullptr;
}

std::string other_threads(HANDLE but = nullptr);   // defined with the watchdog below
#endif  // _WIN32

// The single place a report is built + written. `ep`: on Windows the exception's record
// (only for SEH), on Linux the address the stack starts at (or null: here).
std::string do_write_report(const std::string& reason, void* ep_void) {
    std::ostringstream out;
    out << "=== " << g_config.app_name << " crash report ===\n";
    out << "time:    " << timestamp(false) << "\n";
    out << "app:     " << g_config.app_name << " " << g_config.version << "\n";
    if (!g_config.build_info.empty()) out << "build:   " << g_config.build_info << "\n";
    out << "reason:  " << reason << "\n";

    if (g_config.context_provider) {
        std::string ctx;
        try { ctx = g_config.context_provider(); } catch (...) {}
        if (!ctx.empty()) out << "\n--- app context ---\n" << ctx
                              << (ctx.back() == '\n' ? "" : "\n");
    }

#if defined(_WIN32)
    auto* ep = static_cast<EXCEPTION_POINTERS*>(ep_void);
    CONTEXT ctx{};
    if (ep && ep->ContextRecord) ctx = *ep->ContextRecord;
    else                          RtlCaptureContext(&ctx);
    append_stack(out, ctx, "crashing thread");
#else
    out << linux_stacks::here("crashing thread", ep_void);
#endif

    append_frame_history(out);
    append_breadcrumbs(out);
    append_system_info(out);
    append_recent_log(out);

    // Write the report file.
    std::string report_path;
    if (!g_config.report_dir.empty())
        report_path = g_config.report_dir + "/crash_report_" + timestamp(true) + ".txt";
    const std::string text = out.str();
    std::ofstream f;
    if (!report_path.empty()) f.open(report_path, std::ios::trunc);
    if (f) f << text << std::flush;
    // Always mirror to stderr so a terminal run shows it even if the file failed.
    std::fputs(text.c_str(), stderr);
    std::fflush(stderr);
#if defined(_WIN32)
    // What the others were doing. Last, and what is above is in the file by now: a
    // process that is broken enough can crash once more while its stacks are read.
    if (f) f << "\n=== other threads ===\n" << other_threads() << std::flush;
#else
    if (f) f << "\n=== other threads ===\n" << linux_stacks::other_threads() << std::flush;
#endif
    return report_path;
}

void flush_logs() {
    if (auto l = spdlog::default_logger()) l->flush();
}

// What goes with the report (CrashConfig::take_along): its copy, or nothing.
std::string copy_beside(const std::string& report) {
    if (!g_config.take_along) return {};
    try {
        namespace fs = std::filesystem;
        const std::string from = g_config.take_along();
        if (from.empty()) return {};
        const fs::path file(std::u8string(from.begin(), from.end()));
        fs::path to(report);
        to.replace_extension(file.extension());
        std::error_code ec;
        return fs::copy_file(file, to, fs::copy_options::overwrite_existing, ec) && !ec ? to.string() : std::string();
    } catch (...) { return {}; }
}

// The terminal path shared by every handler: guard re-entrancy, build the
// report, flush, optionally show a dialog, and return the report path.
std::string handle_fatal(const std::string& reason, void* ep) {
    bool expected = false;
    if (!g_in_handler.compare_exchange_strong(expected, true)) return {};  // already crashing
    const char* more = g_config.on_crash ? g_config.on_crash() : nullptr;
    flush_logs();
    const std::string path = do_write_report(reason, ep);
    flush_logs();
    const std::string beside = path.empty() ? std::string() : copy_beside(path);
    (void)more;
#if defined(_WIN32)
    if (g_config.show_dialog) {
        std::string msg = g_config.app_name + " crashed.\n\n" + reason + "\n\n";
        msg += path.empty() ? "Could not write a crash report."
                            : ("A crash report was saved to:\n" + path);
        if (!beside.empty()) msg += "\n\nA recording of the game up to here is beside it. Send both.";
        if (more != nullptr && *more != '\0') msg += std::string("\n\n") + more;
        MessageBoxA(nullptr, msg.c_str(), (g_config.app_name + " — crash").c_str(),
                    MB_OK | MB_ICONERROR | MB_TOPMOST);
    }
#endif
    return path;
}

// ---- OS-level handlers ------------------------------------------------------
#if defined(_WIN32)
LONG WINAPI seh_filter(EXCEPTION_POINTERS* ep) {
    std::string reason = "SEH exception ";
    if (ep && ep->ExceptionRecord) {
        const auto& r = *ep->ExceptionRecord;
        reason += exception_code_string(r.ExceptionCode);
        if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2) {
            char b[96];
            std::snprintf(b, sizeof b, " %s 0x%016llX",
                          r.ExceptionInformation[0] == 1 ? "writing" :
                          r.ExceptionInformation[0] == 8 ? "executing" : "reading",
                          static_cast<unsigned long long>(r.ExceptionInformation[1]));
            reason += b;
        }
    } else {
        reason += "(no record)";
    }
    handle_fatal(reason, ep);
    return EXCEPTION_EXECUTE_HANDLER;  // let the process die after we've reported
}
#endif

void terminate_handler() {
    std::string reason = "std::terminate (uncaught exception)";
    if (auto e = std::current_exception()) {
        try { std::rethrow_exception(e); }
        catch (const std::exception& ex) { reason = std::string("uncaught std::exception: ") + ex.what(); }
        catch (...)                       { reason = "uncaught non-standard exception"; }
    }
#if defined(_WIN32)
    handle_fatal(reason, nullptr);
#else
    handle_fatal(reason, __builtin_return_address(0));
#endif
    std::_Exit(3);
}

const char* signal_name(int sig) {
    return sig == SIGSEGV ? "SIGSEGV" : sig == SIGABRT ? "SIGABRT"
         : sig == SIGFPE  ? "SIGFPE"  : sig == SIGILL  ? "SIGILL" : "signal";
}

#if defined(_WIN32)
void signal_handler(int sig) {
    handle_fatal(std::string("signal ") + signal_name(sig), nullptr);
    std::_Exit(3);
}
#else
void signal_handler(int sig, siginfo_t* info, void* context) {
    std::string reason = std::string("signal ") + (sig == SIGBUS ? "SIGBUS" : signal_name(sig));
    if ((sig == SIGSEGV || sig == SIGBUS) && info != nullptr) {
        char b[48];
        std::snprintf(b, sizeof b, " at 0x%016llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(info->si_addr)));
        reason += b;
    }
    handle_fatal(reason, const_cast<void*>(linux_stacks::address_of(context)));
    std::_Exit(3);
}
#endif

// ---- hang watchdog ----------------------------------------------------------

std::atomic<uint64_t> g_heartbeat_ns{0};
std::atomic<bool>     g_waiting_for_events{false};   // hang_waiting_for_events()
std::atomic<bool>     g_watchdog_stop{false};
// HangPatience: how many are alive, for how many frames after that it still holds, and why.
constexpr int    kPatientFrames = 30;
constexpr double kPatience      = 12.0;    // times as long
std::atomic<int>         g_patient{0};
std::atomic<int>         g_patient_frames{kPatientFrames};
std::atomic<const char*> g_patient_for{"the start of the program"};
std::unique_ptr<std::thread> g_watchdog_thread;
#if defined(_WIN32)
HANDLE g_main_thread = nullptr;
#else
int g_main_thread = 0;
#endif

uint64_t mono_ns() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

#if defined(_WIN32)
// Best-effort thread name (Win10 1607+). Resolved dynamically because MinGW's
// import libs do not always carry it.
std::string thread_name_of(HANDLE th) {
    using GetThreadDescriptionFn = HRESULT (WINAPI*)(HANDLE, PWSTR*);
    static auto fn = reinterpret_cast<GetThreadDescriptionFn>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription"));
    if (fn == nullptr) return "";
    PWSTR desc = nullptr;
    if (FAILED(fn(th, &desc)) || desc == nullptr) return "";
    char buf[128] = {};
    WideCharToMultiByte(CP_UTF8, 0, desc, -1, buf, sizeof buf - 1, nullptr, nullptr);
    LocalFree(desc);
    return buf;
}

// Every OTHER thread in the process. When the main thread is parked in
// vkWaitForFences or a job-system wait, its own stack says only "waiting" --
// the answer is on whichever thread is not finishing. Sampling only the stuck
// thread would have made this whole exercise say "it is waiting" and stop.
// (Without the calling thread, and without `but`.)
std::string other_threads(HANDLE but) {
    std::ostringstream out;
    const DWORD me = GetCurrentThreadId();
    const DWORD but_id = but != nullptr ? GetThreadId(but) : 0;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return "(thread snapshot failed)\n";

    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    int sampled = 0;
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != GetCurrentProcessId()) continue;
            if (te.th32ThreadID == me || te.th32ThreadID == but_id) continue;
            if (++sampled > 16) break;              // keep the report bounded

            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                                   THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (th == nullptr) continue;

            if (Stopped was; stop_and_copy(th, was)) {
                const std::string nm = thread_name_of(th);
                out << "\n[thread " << te.th32ThreadID;
                if (!nm.empty()) out << " \"" << nm << "\"";
                out << "]\n";
                append_stack(out, was.ctx, "other thread", th, &was);
            }
            CloseHandle(th);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    if (sampled == 0) out << "(no other threads)\n";
    return out.str();
}

std::string sample_hung_stack() {
    if (g_main_thread == nullptr) return "(no main thread handle)\n";
    Stopped was;
    if (!stop_and_copy(g_main_thread, was)) return "(it could not be stopped)\n";
    std::ostringstream out;
    append_stack(out, was.ctx, "hung thread", g_main_thread, &was);
    return out.str();
}
#endif

#if defined(_WIN32)
// Is the main thread merely PARKED, rather than stuck?
//
// The watchdog fires on "the main loop stopped ticking", and a modal Windows
// dialog stops it entirely legitimately -- every hang report on the reporting
// machine turned out to be this. All three showed the same innermost frame,
// and one showed the whole chain:
//
//     NtUserWaitMessage <- IsDialogMessageA <- DialogBoxIndirectParamW <- comdlg32
//
// which is a file-open dialog sitting there while somebody reads it. Each of
// those wrote a report titled HANG.
//
// NtUserWaitMessage is a sound discriminator rather than a guess: a thread
// inside it is blocked waiting for INPUT and is by definition consuming
// nothing. A genuine freeze parks somewhere else entirely -- a fence wait, a
// lock, or a spin -- and still reports.
//
// Costs one suspend-and-walk, versus the 4 s of sampling it avoids.
bool main_thread_is_parked_on_input() {
    const std::string top = sample_hung_stack();
    // Look only at the innermost frame: deeper frames are the app's own code,
    // which is where it will resume from and says nothing about being stuck.
    const size_t first = top.find("#00");
    if (first == std::string::npos) return false;
    const size_t eol = top.find('\n', first);
    const std::string frame0 = top.substr(first, eol == std::string::npos ? std::string::npos
                                                                          : eol - first);
    return frame0.find("NtUserWaitMessage") != std::string::npos ||
           frame0.find("NtUserMsgWaitForMultipleObjects") != std::string::npos;
}
#endif

// `apart`: the time between two samples of the stack.
void write_hang_report(double stalled_seconds, std::chrono::duration<double> apart) {
    // Announce BEFORE sampling. Collecting three stacks takes about four
    // seconds, and a frozen editor is usually killed by the user long before
    // that -- so the detection itself has to reach the log immediately, or the
    // whole report dies with the process and the freeze leaves no trace at all.
    spdlog::critical("[hang] main loop stalled {:.1f}s — sampling stacks...", stalled_seconds);
    if (auto l = spdlog::default_logger()) l->flush();

    std::ostringstream out;
    out << "=== " << g_config.app_name << " HANG report ===\n";
    out << "time:    " << timestamp(false) << "\n";
    out << "app:     " << g_config.app_name << " " << g_config.version << "\n";
    if (!g_config.build_info.empty()) out << "build:   " << g_config.build_info << "\n";
    out << "reason:  main loop stopped ticking for " << stalled_seconds << "s\n";
    out << "\nNOTE: this is a FREEZE, not a crash. Nothing threw and nothing\n"
           "signalled, so no crash report exists for it.\n";

    if (g_config.context_provider) {
        std::string c;
        try { c = g_config.context_provider(); } catch (...) {}
        if (!c.empty()) out << "\n--- app context ---\n" << c
                            << (c.back() == '\n' ? "" : "\n");
    }
    // What was running, by name: the steps open on each thread and for how
    // long. Readable without symbols, so it comes first -- and goes to the log
    // now, since the stack samples take seconds and the user may kill it.
    if (g_config.hang_provider) {
        std::string h;
        try { h = g_config.hang_provider(); } catch (...) {}
        if (!h.empty()) {
            out << "\n--- what was running ---\n" << h << (h.back() == '\n' ? "" : "\n");
            spdlog::critical("[hang] what was running:\n{}", h);
            if (auto l = spdlog::default_logger()) l->flush();
        }
    }

#if !defined(_WIN32)
    const auto sample_hung_stack = [] { return linux_stacks::stack_of(g_main_thread, "hung thread"); };
    using linux_stacks::other_threads;
#endif
    // Three samples: identical stacks mean a spin or a blocking wait; a moving
    // stack means it is grinding, not stuck.
    for (int i = 0; i < 3; ++i) {
        out << "\n=== sample " << (i + 1) << " of 3 ===\n";
        out << sample_hung_stack();
        if (i < 2) std::this_thread::sleep_for(apart);
    }
    // Once is enough for the rest: if the main thread is blocked, what matters
    // is which other thread is holding things up, not how it evolves.
    out << "\n=== other threads ===\n" << other_threads(g_main_thread);

    append_frame_history(out);
    append_breadcrumbs(out);
    append_system_info(out);
    append_recent_log(out);

    std::string path;
    if (!g_config.report_dir.empty())
        path = g_config.report_dir + "/hang_report_" + timestamp(true) + ".txt";
    const std::string text = out.str();
    if (!path.empty()) {
        std::ofstream f(path, std::ios::trunc);
        if (f) f << text;
    }
    // Also name it in the log, so the ordinary editor.log says a hang happened
    // and where the full report went.
    spdlog::critical("[hang] main loop stalled {:.1f}s — report: {}",
                     stalled_seconds, path.empty() ? "(not written)" : path);
    if (auto l = spdlog::default_logger()) l->flush();
}

void watchdog_loop(double threshold_s) {
    bool reported_this_stall = false, said_so = false;
    uint64_t last_seen = g_heartbeat_ns.load(std::memory_order_relaxed);
    while (!g_watchdog_stop.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const uint64_t beat = g_heartbeat_ns.load(std::memory_order_relaxed);
        if (beat == 0) continue;          // not started ticking yet
        if (beat != last_seen) {          // a new frame began; re-arm reporting
            last_seen = beat;
            reported_this_stall = said_so = false;
        }
        // Measured against the CURRENT beat on every poll, not only when the
        // beat is unchanged between two polls -- the earlier version needed a
        // stall to straddle two consecutive polls, so it slept straight
        // through a 735ms stall that the frame timer did report.
        const double stalled = double(mono_ns() - beat) / 1.0e9;
        if (stalled < threshold_s) continue;
        if ((g_patient.load() > 0 || g_patient_frames.load() > 0) && stalled < threshold_s * kPatience) {
            if (!said_so)
                spdlog::info("[hang] {}: more than {:.0f} s without a frame so far, a report is written after {:.0f} s",
                             g_patient_for.load(), threshold_s, threshold_s * kPatience);
            said_so = true;
            continue;
        }
        if (!reported_this_stall) {
            reported_this_stall = true;   // once per stall, not once per check
            // Asleep in the window system's wait on purpose (minimized): said by the
            // main loop itself, so it holds in a stripped build whose stack has no names.
            if (g_waiting_for_events.load(std::memory_order_relaxed)) {
                spdlog::info("[hang] main loop idle {:.1f}s waiting for the window (minimized) -- not a hang, no report written",
                             stalled);
                continue;
            }
#if defined(_WIN32)
            if (main_thread_is_parked_on_input()) {
                // Not a hang: a modal dialog is open, or the window is simply
                // waiting for input. Say it once so the gap in the timeline is
                // explained, and write no report.
                spdlog::info("[hang] main loop idle {:.1f}s waiting on window messages "
                             "(modal dialog or no input) — not a hang, no report written",
                             stalled);
                continue;
            }
#endif
            write_hang_report(stalled, std::chrono::duration<double>(threshold_s * 0.4));   // (2 s for the usual 5)
        }
    }
}

}  // namespace

// ---- public API -------------------------------------------------------------

void install_crash_handler(const CrashConfig& cfg) {
    g_config = cfg;
    ensure_dir(g_config.report_dir);
    if (!g_config.report_dir.empty()) {
        keep_newest(g_config.report_dir, "crash_report_", ".txt", 50);
        keep_newest(g_config.report_dir, "hang_report_", ".txt", 50);
        keep_newest(g_config.report_dir, "crash_report_", ".play", 10);      // (take_along: with the whole scene in it)
        // Up to v0.9.51 each had a memory dump of 8 MB and more beside it, and all of them stayed.
        keep_newest(g_config.report_dir, "crash_", ".dmp", 0);
        keep_newest(g_config.report_dir, "hang_", ".dmp", 0);
    }
#if defined(_WIN32)
    if (char exe[MAX_PATH] = {}; GetModuleFileNameA(nullptr, exe, MAX_PATH))
        g_exe_base = preferred_image_base(exe);
    SetUnhandledExceptionFilter(seh_filter);
    // Route CRT fatal errors (invalid-parameter, pure-virtual) through abort→SIGABRT.
    SetErrorMode(SetErrorMode(0) | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
    std::set_terminate(terminate_handler);
#if defined(_WIN32)
    std::signal(SIGABRT, signal_handler);
    std::signal(SIGSEGV, signal_handler);
    std::signal(SIGFPE,  signal_handler);
    std::signal(SIGILL,  signal_handler);
#else
    linux_stacks::prepare();
    struct sigaction act{};
    act.sa_sigaction = signal_handler;
    act.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;     // (a crash inside the handler ends the program)
    sigemptyset(&act.sa_mask);
    for (const int sig : {SIGABRT, SIGSEGV, SIGFPE, SIGILL, SIGBUS}) sigaction(sig, &act, nullptr);
#endif
    g_installed = true;
    spdlog::info("[diag] crash handler installed (reports -> {})",
                 g_config.report_dir.empty() ? "(stderr only)" : g_config.report_dir);
}

std::string memory_summary() {
#if defined(_WIN32)
    // Per-process counters. K32GetProcessMemoryInfo lives in kernel32, so this
    // needs no extra link library.
    struct PMCEX {                       // PROCESS_MEMORY_COUNTERS_EX layout
        DWORD  cb; DWORD PageFaultCount;
        SIZE_T PeakWorkingSetSize, WorkingSetSize;
        SIZE_T QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage;
        SIZE_T QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage;
        SIZE_T PagefileUsage, PeakPagefileUsage, PrivateUsage;
    };
    using Fn = BOOL (WINAPI*)(HANDLE, void*, DWORD);
    static auto fn = reinterpret_cast<Fn>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32GetProcessMemoryInfo"));

    double ws_gb = 0.0, priv_gb = 0.0;
    if (fn != nullptr) {
        PMCEX pmc{};
        pmc.cb = sizeof(pmc);
        if (fn(GetCurrentProcess(), &pmc, sizeof(pmc))) {
            ws_gb   = double(pmc.WorkingSetSize) / (1024.0 * 1024 * 1024);
            priv_gb = double(pmc.PrivateUsage)   / (1024.0 * 1024 * 1024);
        }
    }
    MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);
    GlobalMemoryStatusEx(&ms);
    char b[192];
    std::snprintf(b, sizeof b, "proc ws %.2f GB, private %.2f GB | sys %.1f/%.1f GB free",
                  ws_gb, priv_gb,
                  ms.ullAvailPhys / (1024.0 * 1024 * 1024),
                  ms.ullTotalPhys / (1024.0 * 1024 * 1024));
    return b;
#else
    return linux_stacks::memory();
#endif
}

void install_hang_watchdog(double seconds) {
    if (g_watchdog_thread) return;   // idempotent
#if defined(_WIN32)
    // A pseudo-handle from GetCurrentThread() is only meaningful to the thread
    // that asked for it, so duplicate it into a real one the watchdog can use.
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
                         GetCurrentProcess(), &g_main_thread,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        spdlog::warn("[hang] could not duplicate main thread handle; watchdog disabled");
        return;
    }
#else
    linux_stacks::prepare();
    g_main_thread = linux_stacks::this_thread();
#endif
    g_heartbeat_ns.store(mono_ns(), std::memory_order_relaxed);
    g_watchdog_stop.store(false, std::memory_order_relaxed);
    g_watchdog_thread = std::make_unique<std::thread>(watchdog_loop, seconds);
    g_watchdog_thread->detach();      // outlives shutdown; process exit reaps it
    spdlog::info("[hang] watchdog armed — reports a stack if a frame takes over {:.1f}s",
                 seconds);
}

void breadcrumb(std::string text) {
    std::lock_guard<std::mutex> lk(g_crumb_mutex);
    if (g_crumbs.size() < kMaxCrumbs) {
        g_crumbs.push_back(Crumb{mono_ns(), std::move(text)});
        g_crumb_next = 0;                     // still filling; oldest is index 0
    } else {
        g_crumbs[g_crumb_next] = Crumb{mono_ns(), std::move(text)};
        g_crumb_next = (g_crumb_next + 1) % kMaxCrumbs;
    }
}

void record_frame_ms(double ms) {
    std::lock_guard<std::mutex> lk(g_frame_mutex);
    if (g_frame_ms.size() < kMaxFrames) {
        g_frame_ms.push_back(ms);
        g_frame_next = 0;
    } else {
        g_frame_ms[g_frame_next] = ms;
        g_frame_next = (g_frame_next + 1) % kMaxFrames;
    }
}

void hang_heartbeat() {
    g_heartbeat_ns.store(mono_ns(), std::memory_order_relaxed);
    if (g_patient.load(std::memory_order_relaxed) == 0 && g_patient_frames.load(std::memory_order_relaxed) > 0)
        g_patient_frames.fetch_sub(1, std::memory_order_relaxed);
}

HangPatience::HangPatience(const char* what) {
    g_patient_for = what;
    ++g_patient;
}

HangPatience::~HangPatience() {
    g_patient_frames = kPatientFrames;
    --g_patient;
}

void hang_waiting_for_events(bool waiting) {
    g_waiting_for_events.store(waiting, std::memory_order_relaxed);
    if (!waiting) g_heartbeat_ns.store(mono_ns(), std::memory_order_relaxed);   // the wait is not counted as a stall
}

std::string write_report(const std::string& reason) {
    // Non-terminating: don't latch g_in_handler.
    flush_logs();
    return do_write_report("MANUAL: " + reason, nullptr);
}

// ---- logging plumbing -------------------------------------------------------

void init_logging(const std::string& log_dir, const std::string& app_name, size_t ring_capacity) {
    auto logger = spdlog::default_logger();
    if (!logger) return;

    // Ring buffer: the last N formatted lines, available crash-time.
    g_ring = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(ring_capacity);
    logger->sinks().push_back(g_ring);

    // Rotating file: survives the process, tail is the pre-crash history.
    if (!log_dir.empty()) {
        try {
            ensure_dir(log_dir);
            std::string path = log_dir + "/" + app_name + ".log";

            // ONE PROCESS PER FILE. rotating_file_sink_mt is thread-safe, not
            // process-safe: two editors each hold their own handle and their own
            // mutex, so their writes interleave -- four torn lines are visible
            // in the shipped log, one of them mid-timestamp. Past the 5 MB
            // rotation threshold it stops being merely ugly and becomes lossy:
            // one process renames the file and opens a new one while the other
            // keeps writing into the renamed copy, and those lines are gone.
            //
            // That corrupted the evidence for a real investigation. A session
            // where two editors ran at once -- one throttled to 20 fps in the
            // background -- merged into what read as a single session stalling
            // 492 times, and the GPU-contention artefacts looked like the bug
            // being hunted.
            //
            // A named mutex rather than a lock file, because the OS releases it
            // when the process dies: a crashed editor never leaves a stale claim
            // that would push every later run onto a suffixed name. (On Linux a
            // lock on a file, which the system lets go of in the same way.)
            bool second_instance = false;
#if defined(_WIN32)
            {
                static HANDLE s_log_claim = nullptr;   // held for process lifetime
                const std::string claim = "Local\\GWS_log_" + app_name;
                s_log_claim = CreateMutexA(nullptr, TRUE, claim.c_str());
                if (s_log_claim == nullptr || GetLastError() == ERROR_ALREADY_EXISTS)
                    second_instance = true;
            }
            const unsigned long me = GetCurrentProcessId();
#else
            static int s_log_claim = -1;               // held for process lifetime
            if (s_log_claim < 0) s_log_claim = open((log_dir + "/" + app_name + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
            second_instance = s_log_claim >= 0 && flock(s_log_claim, LOCK_EX | LOCK_NB) != 0;
            const unsigned long me = static_cast<unsigned long>(getpid());
#endif
            if (second_instance) {
                keep_newest(log_dir, app_name + "-", ".log", 20);
                path = log_dir + "/" + app_name + "-" + std::to_string(me) + ".log";
            }
            auto file = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
                to_filename(path), /*max_size*/ static_cast<size_t>(5 * 1024 * 1024),
                /*max_files*/ static_cast<size_t>(3));
            logger->sinks().push_back(file);
            if (second_instance) {
                // Say so in the log itself. Someone reading a suffixed file has
                // to know another editor was running, or the two half-timelines
                // are more misleading than one interleaved one.
                spdlog::warn("[diag] another {} is already running — this process logs to {} "
                             "(one process per file; see crash_handler.cpp)", app_name, path);
            }
        } catch (const std::exception& e) {
            spdlog::warn("[diag] file logging unavailable: {}", e.what());
        }
    }
    // flush_on(info) meant EVERY info/warning line hit the disk synchronously.
    // That is fine at a handful of lines a second and ruinous when something
    // logs per frame -- a stuck audio clip was logging at frame rate, so the
    // renderer was paying a disk flush every frame. Errors still flush
    // immediately (they precede the interesting failures), everything else is
    // flushed on a 1s timer, and the crash/hang paths flush explicitly before
    // writing a report, so nothing is lost where it matters.
    logger->flush_on(spdlog::level::err);
    spdlog::flush_every(std::chrono::seconds(1));
}

std::vector<std::string> recent_log_lines(size_t count) {
    if (!g_ring) return {};
    return g_ring->last_formatted(count);
}

}  // namespace gws::diag
