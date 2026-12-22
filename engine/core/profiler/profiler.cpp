// The profiler's per-thread state: each thread's event buffer and the stack of
// zones open on it (profiler.h).
//
// On MinGW, thread_local uses emulated TLS, and at thread exit that storage is
// freed BEFORE the C++ thread_local destructors run (winpthreads' key
// destructors come first, then the TLS callback that runs the destructor
// list). A thread_local ThreadBuffer was therefore destroyed after its memory
// had gone back to the heap -- and anything that allocated during the
// teardown (the memory hook touching another thread_local, say) could reuse it
// first: the buffer handed its "events" back from someone else's memory. So
// there the state lives in fiber-local storage, whose exit callback runs
// while it is still ours. Elsewhere native thread_local is sound.

#include "profiler/profiler.h"

#include <mutex>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <cstdint>

#if defined(_WIN32) && defined(__MINGW32__)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace gws::profile {

namespace {

struct PerThread {
    ThreadBuffer tb;
    ZoneStack    zs;
};

uint32_t this_thread_id() {
    return static_cast<uint32_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
}

const char* innermost(const ZoneStack& z) {
    const char* none = z.phase ? z.phase : "(no zone)";
    if (z.depth == 0) return none;
    const char* t = z.tags[(z.depth < ZoneStack::kMax ? z.depth : ZoneStack::kMax) - 1];
    return t ? t : none;
}

#if defined(_WIN32) && defined(__MINGW32__)

void WINAPI on_thread_exit(void* v);

DWORD slot() {
    static std::atomic<DWORD> s{FLS_OUT_OF_INDEXES};   // constant-initialised: no guard
    DWORD cur = s.load(std::memory_order_acquire);
    if (cur != FLS_OUT_OF_INDEXES) return cur;
    const DWORD n = FlsAlloc(&on_thread_exit);
    DWORD expected = FLS_OUT_OF_INDEXES;
    if (!s.compare_exchange_strong(expected, n, std::memory_order_acq_rel)) {
        FlsFree(n);
        return expected;
    }
    return n;
}

void WINAPI on_thread_exit(void* v) {
    auto* p = static_cast<PerThread*>(v);
    if (!p) return;
    FlsSetValue(slot(), nullptr);   // from here this thread has no zones (and the hook sees none)
    delete p;                       // ~ThreadBuffer hands its events to the profiler
}

PerThread* current() {
    const DWORD err = GetLastError();   // FlsGetValue sets it; operator new must not
    auto* p = static_cast<PerThread*>(FlsGetValue(slot()));
    SetLastError(err);
    return p;
}

#endif

}  // namespace

#if defined(_WIN32) && defined(__MINGW32__)

ThreadBuffer& thread_buffer() {
    if (PerThread* p = current()) return p->tb;
    auto* p = new PerThread;   // operator new's hook sees no zones here yet: no recursion
    p->tb.thread_id = this_thread_id();
    p->tb.zones = &p->zs;
    FlsSetValue(slot(), p);
    Profiler::instance().register_buffer(&p->tb);
    return p->tb;
}

const char* current_zone() {
    const PerThread* p = current();
    return p ? innermost(p->zs) : "(no zone)";
}

const char* current_zone_tag() {
    const PerThread* p = current();
    if (!p || p->zs.depth == 0) return nullptr;
    const ZoneStack& z = p->zs;
    return z.tags[(z.depth < ZoneStack::kMax ? z.depth : ZoneStack::kMax) - 1];
}

void set_phase(const char* phase) { thread_buffer().zones->phase = phase; }

#else

namespace {
thread_local ZoneStack t_zones;   // plain data: native TLS, no constructor to run
}

ThreadBuffer& thread_buffer() {
    thread_local ThreadBuffer tb;
    thread_local bool registered = [](ThreadBuffer* b) {
        b->thread_id = this_thread_id();
        b->zones = &t_zones;
        Profiler::instance().register_buffer(b);
        return true;
    }(&tb);
    (void)registered;
    return tb;
}

const char* current_zone() { return innermost(t_zones); }

const char* current_zone_tag() {
    const ZoneStack& z = t_zones;
    return z.depth ? z.tags[(z.depth < ZoneStack::kMax ? z.depth : ZoneStack::kMax) - 1] : nullptr;
}

void set_phase(const char* phase) { t_zones.phase = phase; }

#endif

namespace {
std::mutex& names_mutex() { static std::mutex* m = new std::mutex; return *m; }
std::unordered_map<uint32_t, std::string>& names() {
    static auto* n = new std::unordered_map<uint32_t, std::string>;   // never destroyed
    return *n;
}
}  // namespace

void set_thread_name(const char* name) {
    const uint32_t tid = thread_buffer().thread_id;
    std::lock_guard<std::mutex> lk(names_mutex());
    names()[tid] = name ? name : "";
}

std::unordered_map<uint32_t, std::string> thread_names() {
    std::lock_guard<std::mutex> lk(names_mutex());
    return names();
}

std::string Profiler::open_zones_report() {
    // The main thread may be stuck holding the lock (inside end_frame):
    // try for a while, then read without it -- this is a diagnostic.
    bool locked = false;
    for (int i = 0; i < 50 && !(locked = mutex_.try_lock()); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    // Held while reading: a thread that ends meanwhile retires its buffer
    // under this lock, so none is freed under us (unless it could not be had).
    const auto names = thread_names();
    const std::vector<ThreadBuffer*>& bufs = buffers_;
    const uint64_t now = now_ns();
    std::vector<std::pair<std::string, std::string>> rows;
    for (ThreadBuffer* b : bufs) {
        if (!b || !b->zones) continue;
        const ZoneStack& z = *b->zones;
        const uint32_t d = std::min(z.depth, ZoneStack::kMax);
        if (d == 0) continue;
        std::string line;
        for (uint32_t k = 0; k < d; ++k) {
            const char* t = z.tags[k];
            if (!t) continue;
            const double s = z.starts[k] && z.starts[k] < now ? double(now - z.starts[k]) / 1.0e9 : 0.0;
            char buf[64];
            std::snprintf(buf, sizeof buf, s >= 1.0 ? " %.2f s" : " %.1f ms", s >= 1.0 ? s : s * 1000.0);
            if (!line.empty()) line += " > ";
            line += t;
            line += buf;
        }
        const auto it = names.find(b->thread_id);
        rows.push_back({it != names.end() ? it->second : "thread " + std::to_string(b->thread_id), line});
    }
    if (locked) mutex_.unlock();
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first == "main" && b.first != "main"; });
    std::string out;
    for (size_t i = 0; i < rows.size() && i < 24; ++i) out += rows[i].first + ": " + rows[i].second + "\n";
    if (rows.size() > 24) out += "(" + std::to_string(rows.size() - 24) + " more threads)\n";
    return out;
}

const char* intern(const std::string& text) {
    static std::mutex* m = new std::mutex;
    static auto* set = new std::unordered_set<std::string>;   // never destroyed: tags outlive everything
    std::lock_guard<std::mutex> lk(*m);
    return set->insert(text).first->c_str();
}

}  // namespace gws::profile
