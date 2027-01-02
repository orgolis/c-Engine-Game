#include "linux_stacks.h"

#include <cxxabi.h>
#include <dlfcn.h>
#include <elf.h>
#include <execinfo.h>
#include <link.h>
#include <signal.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

namespace gws::diag::linux_stacks {

namespace {

constexpr int kMost = 80;                 // frames
constexpr int kAsk  = SIGUSR2;

// What the thread that was asked writes down. g_asked: 0 nobody, else its number, and
// minus that once it has begun to write.
std::atomic<int>         g_asked{0};
std::atomic<bool>        g_answered{false};
void*                    g_frames[kMost];
int                      g_count = 0;
const void*              g_at    = nullptr;
std::mutex               g_one_at_a_time;

int thread_number() { return static_cast<int>(syscall(SYS_gettid)); }

void answer(int, siginfo_t*, void* context) {
    const int was = errno;
    int me = thread_number();
    if (g_asked.compare_exchange_strong(me, -me)) {
        g_count = backtrace(g_frames, kMost);
        g_at = address_of(context);
        g_answered.store(true, std::memory_order_release);
    }
    errno = was;
}

std::string name_of(const char* symbol) {
    int status = 0;
    char* plain = abi::__cxa_demangle(symbol, nullptr, nullptr, &status);
    std::string s = status == 0 && plain != nullptr ? plain : symbol;
    std::free(plain);
    return s;
}

std::string program_name() {
    char path[4096];
    const ssize_t n = readlink("/proc/self/exe", path, sizeof path);
    const std::string all(path, n > 0 ? static_cast<size_t>(n) : 0);
    return all.substr(all.find_last_of('/') + 1);
}

void write(std::ostringstream& out, const char* what, void* const* frames, int count, const void* from) {
    // The program itself: where the system put it, and whether its file counts from 0.
    Dl_info self{};
    dladdr(reinterpret_cast<const void*>(&prepare), &self);
    const auto* head = static_cast<const ElfW(Ehdr)*>(self.dli_fbase);
    const bool counts_from_zero = head != nullptr && head->e_type == ET_DYN;
    const std::string program = program_name();

    int first = 0;
    for (int i = 0; from != nullptr && i < count; ++i)
        if (frames[i] == from) { first = i; break; }

    out << "\n--- call stack (" << what << ") ---\n";
    std::ostringstream addresses;
    const auto line = [&](int number, const void* address) {
        Dl_info in{};
        std::string module = "?";
        uint64_t offset = 0;
        const auto at = reinterpret_cast<uint64_t>(address);
        const bool known = dladdr(address, &in) != 0 && in.dli_fbase != nullptr;
        const bool own = known && in.dli_fbase == self.dli_fbase;
        if (known) {
            const std::string file = in.dli_fname != nullptr ? in.dli_fname : "?";
            module = own ? program : file.substr(file.find_last_of('/') + 1);
            offset = at - reinterpret_cast<uint64_t>(in.dli_fbase);
        }
        char text[160];
        std::snprintf(text, sizeof text, "#%02d  %-20s +0x%08llX", number, module.c_str(), static_cast<unsigned long long>(offset));
        out << text;
        if (known && !own && in.dli_sname != nullptr) {
            std::snprintf(text, sizeof text, "+0x%llX", static_cast<unsigned long long>(at - reinterpret_cast<uint64_t>(in.dli_saddr)));
            out << "  " << name_of(in.dli_sname) << text;
        }
        std::snprintf(text, sizeof text, "   [0x%016llX]", static_cast<unsigned long long>(at));
        out << text << "\n";
        if (own) {
            std::snprintf(text, sizeof text, "0x%llX ", static_cast<unsigned long long>(counts_from_zero ? offset : at));
            addresses << text;
        }
    };
    int number = 0;
    // A jump to nowhere: no frame has that address, so it is said before the others.
    if (from != nullptr && count > 0 && frames[first] != from) line(number++, from);
    for (int i = first; i < count; ++i) line(number++, frames[i]);

    if (!addresses.str().empty()) {
        out << "\n--- symbolize offline (dev machine, matching UNSTRIPPED build) ---\n";
        out << "addr2line -f -C -e " << program << " " << addresses.str() << "\n";
    }
}

std::string first_line(const std::string& file) {
    std::ifstream f(file);
    std::string s;
    std::getline(f, s);
    return s;
}

// "MemTotal:  32768 kB" in a file of /proc, in GB.
double gigabytes(const char* file, const std::string& key) {
    std::ifstream f(file);
    for (std::string s; std::getline(f, s);)
        if (s.rfind(key + ":", 0) == 0) return std::strtod(s.c_str() + key.size() + 1, nullptr) / (1024.0 * 1024.0);
    return 0.0;
}

}  // namespace

void prepare() {
    void* some[4];
    (void)backtrace(some, 4);

    alignas(16) static char room[256 * 1024];
    stack_t own{};
    own.ss_sp = room;
    own.ss_size = sizeof room;
    sigaltstack(&own, nullptr);

    struct sigaction act{};
    act.sa_sigaction = answer;
    act.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&act.sa_mask);
    sigaction(kAsk, &act, nullptr);
}

const void* address_of(const void* context) {
    if (context == nullptr) return nullptr;
    [[maybe_unused]] const auto* c = static_cast<const ucontext_t*>(context);
#if defined(__x86_64__)
    return reinterpret_cast<const void*>(c->uc_mcontext.gregs[REG_RIP]);
#elif defined(__aarch64__)
    return reinterpret_cast<const void*>(c->uc_mcontext.pc);
#else
    return nullptr;
#endif
}

std::string here(const char* what, const void* from) {
    void* frames[kMost];
    const int count = backtrace(frames, kMost);
    std::ostringstream out;
    write(out, what, frames, count, from);
    return out.str();
}

int this_thread() { return thread_number(); }

std::string stack_of(int thread, const char* what) {
    std::lock_guard<std::mutex> lock(g_one_at_a_time);
    g_answered = false;
    g_asked = thread;
    if (syscall(SYS_tgkill, getpid(), thread, kAsk) != 0) { g_asked = 0; return "(it is gone)\n"; }
    const auto wait = [](int milliseconds) {
        for (int i = 0; i < milliseconds && !g_answered.load(std::memory_order_acquire); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return g_answered.load(std::memory_order_acquire);
    };
    if (!wait(500)) {
        int still = thread;
        if (g_asked.compare_exchange_strong(still, 0)) return "(it does not answer: it waits inside the system)\n";
        if (!wait(2000)) return "(its stack could not be read)\n";      // (it had begun just then)
    }
    std::ostringstream out;
    write(out, what, g_frames, g_count, g_at);
    g_asked = 0;
    return out.str();
}

std::string other_threads(int but) {
    std::ostringstream out;
    const int me = thread_number();
    int asked = 0;
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/proc/self/task", ec), end; !ec && it != end; it.increment(ec)) {
        const int thread = std::atoi(it->path().filename().c_str());
        if (thread == 0 || thread == me || thread == but) continue;
        if (++asked > 16) break;                // keep the report bounded
        out << "\n[thread " << thread;
        if (const std::string name = first_line(it->path().string() + "/comm"); !name.empty()) out << " \"" << name << "\"";
        out << "]\n" << stack_of(thread, "other thread");
    }
    if (asked == 0) out << "(no other threads)\n";
    return out.str();
}

std::string memory() {
    char b[192];
    std::snprintf(b, sizeof b, "proc ws %.2f GB, private %.2f GB | sys %.1f/%.1f GB free",
                  gigabytes("/proc/self/status", "VmRSS"), gigabytes("/proc/self/status", "VmData"),
                  gigabytes("/proc/meminfo", "MemAvailable"), gigabytes("/proc/meminfo", "MemTotal"));
    return b;
}

std::string system() {
    std::ostringstream out;
    std::string distribution = "Linux";
    std::ifstream f("/etc/os-release");
    for (std::string s; std::getline(f, s);)
        if (s.rfind("PRETTY_NAME=", 0) == 0) {
            distribution = s.substr(12);
            std::erase(distribution, '"');
        }
    utsname kernel{};
    uname(&kernel);
    char b[128];
    std::snprintf(b, sizeof b, "ram: %.1f GB total, %.1f GB available\n", gigabytes("/proc/meminfo", "MemTotal"),
                  gigabytes("/proc/meminfo", "MemAvailable"));
    out << "os:  " << distribution << ", kernel " << kernel.release << "\n"
        << "cpu: " << std::thread::hardware_concurrency() << " logical processors\n" << b << "mem: " << memory() << "\n";
    return out.str();
}

}  // namespace gws::diag::linux_stacks
