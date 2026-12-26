#pragma once

// ============================================================
// Core CPU Profiler  (Master Plan Stage 0.6 / Pillar N1–N3 baseline)
// ============================================================
//
// The instrumentation API the plan wants standing *now* so every later stage
// is born instrumented (the full flame-graph UI is Stage 14). A scoped CPU
// timer emits {tag, thread, start, end} into a PER-THREAD buffer — so it works
// correctly across the job system's worker threads with no contention on the
// hot path (each thread only touches its own buffer while a frame runs).
//
// Collection model (matches this engine's fork-join execution): all parallel
// work (parallel_for / parallel_each) is synchronous — the main thread blocks
// until every task returns — so at end_frame() NO worker is running profiled
// code. end_frame() therefore safely walks every thread's buffer, merges into
// per-tag stats, and clears. (The plan's "drained by idle workers" is the same
// idea; this is the simple correct v1.)
//
// Zero-cost when GWS_PROFILE_ENABLED == 0 (macros expand to nothing).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <spdlog/spdlog.h>

#ifndef GWS_PROFILE_ENABLED
#  define GWS_PROFILE_ENABLED 1   // cheap (coarse zones); leave on by default.
#endif

namespace gws::profile {

using profile_clock = std::chrono::steady_clock;

inline uint64_t steady_ns() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            profile_clock::now().time_since_epoch()).count());
}

// The profiler's clock. On x86 with an invariant TSC: the CPU's cycle counter,
// scaled to nanoseconds by a 10 ms measurement against steady_clock at first
// use -- ~9 ns a read and sub-nanosecond steps, where steady_clock on Windows
// is ~36 ns and steps in 100 ns (QPC at 10 MHz). Elsewhere steady_clock.
// Same epoch as steady_clock (to within that measurement); durations are good
// to ~1e-5 of their length. GWS_PROFILE_STEADY_CLOCK=1 forces steady_clock.
struct Clock {
    bool     tsc = false;
    uint64_t base_tsc = 0, base_ns = 0;
    double   ns_per_tick = 0.0;
    Clock() {
#if defined(__x86_64__) && defined(__GNUC__)
        if (std::getenv("GWS_PROFILE_STEADY_CLOCK")) return;
        unsigned int a = 0, b = 0, c = 0, d = 0;
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000000u));
        if (a < 0x80000007u) return;
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000007u));
        if (!(d & (1u << 8))) return;                      // not invariant: varies with power states
        const uint64_t n0 = steady_ns(), t0 = __builtin_ia32_rdtsc();
        uint64_t n1 = n0, t1 = t0;
        while (n1 - n0 < 10000000ull) { n1 = steady_ns(); t1 = __builtin_ia32_rdtsc(); }
        if (t1 <= t0) return;
        ns_per_tick = double(n1 - n0) / double(t1 - t0);
        base_tsc = t1;
        base_ns  = n1;
        tsc = true;
#endif
    }
    static const Clock& get() { static const Clock c; return c; }
};

inline uint64_t now_ns() {
#if defined(__x86_64__) && defined(__GNUC__)
    const Clock& c = Clock::get();
    if (c.tsc) {
        const int64_t dt = static_cast<int64_t>(__builtin_ia32_rdtsc() - c.base_tsc);
        return c.base_ns + static_cast<uint64_t>(static_cast<int64_t>(double(dt) * c.ns_per_tick));
    }
#endif
    return steady_ns();
}
/// What the clock is: "tsc" (with its ns per tick) or "steady".
inline bool clock_is_tsc() { return Clock::get().tsc; }
inline double clock_ns_per_tick() { return Clock::get().ns_per_tick; }

// One completed zone. `tag` is a string literal (stable address); we only
// build std::strings at aggregation time, never on the hot path.
struct Event {
    const char* tag;
    uint64_t    start_ns;
    uint64_t    end_ns;
    uint32_t    thread_id;
    uint32_t    depth;       // nesting level within this thread (for flame UI)
};

// The zones open on a thread, innermost last: the memory hook charges an
// allocation to the innermost (memtrack.h).
struct ZoneStack {
    static constexpr uint32_t kMax = 64;
    const char* tags[kMax] = {};
    uint64_t    starts[kMax] = {};     // when each opened (now_ns): how long it has run, for a hang report
    uint32_t    depth = 0;
    const char* phase = nullptr;   // set_phase(): the charge outside any zone
};

/// Names what this thread is doing outside any zone ("startup.device",
/// "teardown", ...): an allocation made with no zone open is charged to it.
/// A string literal (kept by pointer); nullptr clears it.
void set_phase(const char* phase);

/// The innermost zone open on this thread ("(no zone)" outside any, or on a
/// thread that never opened one). Never allocates: safe from operator new,
/// and while a thread is being torn down (profiler.cpp).
const char* current_zone();
/// The innermost zone open on this thread, or nullptr (no phase fallback).
const char* current_zone_tag();

/// Names this thread in traces ("job worker 3"). Copied.
void set_thread_name(const char* name);
/// Every named thread, by the profiler's thread id.
std::unordered_map<uint32_t, std::string> thread_names();
/// A zone tag that is not a literal ("task: Import rock.obj"): one stored copy
/// per distinct text, kept for the program's life. For names made at run time
/// that repeat (tasks, asset kinds) -- not one per frame.
const char* intern(const std::string& text);

struct ThreadBuffer {
    std::vector<Event> events;
    uint32_t           depth     = 0;
    uint32_t           thread_id = 0;
    ZoneStack*         zones     = nullptr;   // this thread's t_zones
    // Held while this thread appends an event and while end_frame (another
    // thread) collects and clears them: a worker's zone -- a task, a job --
    // can close at any moment, also during end_frame. Uncontended almost
    // always: a few ns.
    std::atomic_flag   busy = ATOMIC_FLAG_INIT;
    void lock()   { while (busy.test_and_set(std::memory_order_acquire)) {} }
    void unlock() { busy.clear(std::memory_order_release); }
    ~ThreadBuffer();             // unregisters from the profiler (defined below)
};

ThreadBuffer& thread_buffer();   // the calling thread's (below)

class Profiler {
public:
    // Never destroyed: threads that end during process exit still hand their
    // buffers back to it.
    static Profiler& instance() { static Profiler* p = new Profiler; return *p; }

    struct TagStat {
        uint64_t total_ns = 0;   // summed across ALL threads (total CPU work)
        uint64_t max_ns   = 0;   // slowest single call
        uint32_t calls    = 0;
        // On the main thread alone: the frame waits for these.
        uint64_t main_ns  = 0;
        uint64_t own_ns   = 0;          // ... without the zones inside it
        const char* under = nullptr;    // the zone it was in, for the longest call
    };

    void register_buffer(ThreadBuffer* b) {
        std::lock_guard<std::mutex> lk(mutex_);
        buffers_.push_back(b);
    }
    // Called from a thread's ThreadBuffer dtor (thread exiting). Salvage its
    // not-yet-collected events into `retired_` so a thread that ends mid-frame
    // doesn't silently drop its data, then drop the dangling pointer.
    void retire_buffer(ThreadBuffer* b);  // defined after ThreadBuffer is complete

    void begin_frame() { frame_begin_ns_ = now_ns(); }

    // The raw timeline, for the trace recorder (trace.h): when set, each
    // end_frame hands it every event of the frame (all threads) before they
    // are folded into totals and cleared -- outside the profiler's lock.
    using FrameSink = void (*)(uint64_t begin_ns, uint64_t end_ns, std::vector<Event>& events, bool slow);
    void set_frame_sink(FrameSink s) { sink_.store(s, std::memory_order_relaxed); }
    // Run first in every end_frame, before the sink (the memory tracker rolls
    // its per-frame numbers here, so the trace records this frame's).
    using FrameHook = void (*)();
    void set_frame_hook(FrameHook h) { hook_.store(h, std::memory_order_relaxed); }

    // Call from the main thread when no worker is running profiled code.
    void end_frame() {
        if (const FrameHook h = hook_.load(std::memory_order_relaxed)) h();
        const FrameSink sink = sink_.load(std::memory_order_relaxed);
        bool slow = false;
        uint64_t begin = 0, end = 0;
        {
        const uint32_t main_thread = thread_buffer().thread_id;   // (before the lock: the first call takes it too)
        end = now_ns();
        std::lock_guard<std::mutex> lk(mutex_);
        begin = frame_begin_ns_;
        // Each thread's events, taken under its lock (it may be appending).
        frame_events_.clear();
        for (ThreadBuffer* b : buffers_) {
            b->lock();
            frame_events_.insert(frame_events_.end(), b->events.begin(), b->events.end());
            b->events.clear();
            // The zones still open on it stay open: its depth is theirs.
            b->depth = b->zones ? b->zones->depth : 0;
            b->unlock();
        }
        frame_events_.insert(frame_events_.end(), retired_.begin(), retired_.end());   // threads that exited
        retired_.clear();
        last_.clear();
        last_frame_ns_ = end - frame_begin_ns_;
        // A thread's zones are noted as they end, so from the back each comes after the one it is in.
        struct Open { const Event* e = nullptr; TagStat* s = nullptr; };
        Open open[ZoneStack::kMax];
        uint32_t thread = ~0u;
        for (auto it = frame_events_.rbegin(); it != frame_events_.rend(); ++it) {
            const Event& e = *it;
            TagStat& s = last_[e.tag];
            const uint64_t d = e.end_ns - e.start_ns;
            s.total_ns += d;
            s.calls    += 1;
            const bool longest = d > s.max_ns;
            if (longest) s.max_ns = d;
            if (e.thread_id != thread) { thread = e.thread_id; std::fill(std::begin(open), std::end(open), Open{}); }
            if (thread != main_thread) continue;
            s.main_ns += d;
            s.own_ns  += d;
            if (e.depth >= ZoneStack::kMax) continue;
            open[e.depth] = {&e, &s};
            if (e.depth == 0) continue;
            const Open& in = open[e.depth - 1];
            if (!in.e || in.e->start_ns > e.start_ns || in.e->end_ns < e.end_ns) continue;   // it is still open
            in.s->own_ns -= d;
            if (longest) s.under = in.e->tag;
        }
        if (sink) sink_events_.swap(frame_events_);

        // A frame that took absurdly long is the single most useful thing this
        // profiler knows, and until now it only showed it in an on-screen
        // overlay -- which nobody can read during the freeze they are trying to
        // report. Frames over the threshold name themselves in the log
        // instead, so "it freezes when I click" arrives as a measurement.
        // Threshold in ms via GWS_SLOW_FRAME_MS, default 100.
        static const double slow_ms = [] {
            const char* v = std::getenv("GWS_SLOW_FRAME_MS");
            const double d = (v != nullptr) ? std::atof(v) : 0.0;
            return (d > 0.0) ? d : 100.0;
        }();
        const double frame_ms = double(last_frame_ns_) / 1.0e6;
        if (frame_ms >= slow_ms) {
            slow = true;
            ++slow_frames_;
            // Unbounded logging would itself stall a machine that is already
            // stalling; the first 40 are plenty to find a culprit.
            static const uint64_t slow_max = [] {   // GWS_SLOW_FRAME_MAX: more of them (a measurement run)
                const char* v = std::getenv("GWS_SLOW_FRAME_MAX");
                return v ? static_cast<uint64_t>(std::atoll(v)) : uint64_t(40);
            }();
            if (slow_frames_ <= slow_max) {
                // spdlog rather than stderr: the Hub launches the editor with no
                // console, so a stderr-only report is lost in exactly the case
                // this exists for -- someone reproducing a freeze on their own
                // machine. This lands in editor.log.
                // format_report() only reads last_, so it is safe under the lock.
                spdlog::warn("[slow-frame] {}", format_report());
            }
        }
        }
        if (sink) sink(begin, end, sink_events_, slow);
    }

    uint64_t slow_frame_count() const { return slow_frames_; }

    /// The zones open on every thread right now, outermost first, each with
    /// how long it has been open: "main: play.begin 5.21 s > physics.bodies
    /// 4.90 s". For a hang report, read from another thread while the frame is
    /// stuck: the stacks are read without their threads stopping (a torn read
    /// can show a zone that just closed; the names are literals or interned).
    /// Threads with nothing open are left out. Defined in profiler.cpp.
    std::string open_zones_report();

    const std::unordered_map<std::string, TagStat>& last_frame() const { return last_; }
    uint64_t last_frame_ns() const { return last_frame_ns_; }

    // One-line, longest-first report. Times in ms.
    std::string format_report() const {
        std::vector<std::pair<std::string, TagStat>> v(last_.begin(), last_.end());
        std::sort(v.begin(), v.end(),
                  [](const auto& a, const auto& b) { return a.second.total_ns > b.second.total_ns; });
        char buf[256];
        std::snprintf(buf, sizeof buf, "frame %.3fms", last_frame_ns_ / 1.0e6);
        std::string out = buf;
        for (const auto& [tag, s] : v) {
            std::snprintf(buf, sizeof buf, " | %s %.3fms x%u (max %.3fms)",
                          tag.c_str(), s.total_ns / 1.0e6, s.calls, s.max_ns / 1.0e6);
            out += buf;
        }
        return out;
    }

private:
    std::mutex                                mutex_;
    std::vector<ThreadBuffer*>                buffers_;
    std::vector<Event>                        retired_;   // from exited threads
    std::vector<Event>                        sink_events_;   // this frame's, for the sink
    std::vector<Event>                        frame_events_;  // this frame's, every thread
    std::atomic<FrameSink>                    sink_{nullptr};
    std::atomic<FrameHook>                    hook_{nullptr};
    std::unordered_map<std::string, TagStat>  last_;
    uint64_t                                  slow_frames_    = 0;
    uint64_t                                  frame_begin_ns_ = 0;
    uint64_t                                  last_frame_ns_  = 0;
};

inline void Profiler::retire_buffer(ThreadBuffer* b) {
    std::lock_guard<std::mutex> lk(mutex_);
    b->lock();
    retired_.insert(retired_.end(), b->events.begin(), b->events.end());
    b->unlock();
    buffers_.erase(std::remove(buffers_.begin(), buffers_.end(), b),
                   buffers_.end());
}

inline ThreadBuffer::~ThreadBuffer() {
    Profiler::instance().retire_buffer(this);
}

// The calling thread's buffer (registered once, on first use). In
// profiler.cpp: on MinGW a C++ thread_local's storage is freed before its
// destructor runs at thread exit, so the buffer lives in fiber-local storage
// there, handed back to the profiler by the slot's exit callback.
ThreadBuffer& thread_buffer();

// RAII zone: records a {tag,thread,start,end} event for its lifetime.
class ScopedZone {
public:
    // The thread's buffer is looked up once (thread_local access is a call on
    // this toolchain) and kept for the destructor.
    explicit ScopedZone(const char* tag) : tag_(tag), tb_(&thread_buffer()) {
        depth_ = tb_->depth++;
        start_ = now_ns();
        ZoneStack& z = *tb_->zones;
        if (z.depth < ZoneStack::kMax) { z.tags[z.depth] = tag; z.starts[z.depth] = start_; }
        ++z.depth;
    }
    ~ScopedZone() {
        const uint64_t end = now_ns();
        if (tb_->depth) --tb_->depth;
        if (tb_->zones->depth) --tb_->zones->depth;
        tb_->lock();
        tb_->events.push_back(Event{ tag_, start_, end, tb_->thread_id, depth_ });
        tb_->unlock();
    }
    ScopedZone(const ScopedZone&) = delete;
    ScopedZone& operator=(const ScopedZone&) = delete;
private:
    const char*   tag_;
    ThreadBuffer* tb_;
    uint64_t      start_;
    uint32_t      depth_;
};

}  // namespace gws::profile

#if GWS_PROFILE_ENABLED
#  define GWS_PROFILE_CONCAT2(a, b) a##b
#  define GWS_PROFILE_CONCAT(a, b)  GWS_PROFILE_CONCAT2(a, b)
#  define GWS_PROFILE_ZONE(tag) \
       ::gws::profile::ScopedZone GWS_PROFILE_CONCAT(_gws_zone_, __LINE__){ tag }
#  define GWS_PROFILE_FRAME_BEGIN() ::gws::profile::Profiler::instance().begin_frame()
#  define GWS_PROFILE_FRAME_END()   ::gws::profile::Profiler::instance().end_frame()
#else
#  define GWS_PROFILE_ZONE(tag)     ((void)0)
#  define GWS_PROFILE_FRAME_BEGIN() ((void)0)
#  define GWS_PROFILE_FRAME_END()   ((void)0)
#endif
