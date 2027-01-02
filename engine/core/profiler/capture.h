#pragma once

// ============================================================
// Captures: a trace held in memory, read back, summed up and compared
// (engine tracking tool, phase T5)
// ============================================================
//
// trace.h records the last frames and writes them as Chrome trace JSON. This
// is the other half: a capture -- the recorder's ring copied out (`snapshot`)
// or a written file read back (`load`) -- in one shape the editor's Tracking
// window draws and `trace_check` prints:
//
//   summarize(c)     frame times (median, p95, p99), each zone's cost per
//                    frame, and the issues found in it: spikes and what ran
//                    in them, stutter, warnings and errors, memory that only
//                    grows, the GPU budget, allocations a frame, untimed time
//   compare(a, b)    the same zone by zone across two captures (another
//                    version, another setting): what got slower, what faster
//
// Times are microseconds from the capture's first frame.

#include <cstddef>
#include <cstdint>
#include <map>
#include <array>
#include <string>
#include <vector>

namespace gws::trace {

struct CapZone {
    const char* name = "";     // interned (profile::intern): compare by pointer within one process
    double      start_us = 0.0, dur_us = 0.0;
    uint32_t    depth = 0;     // nesting on its track
    int32_t     stats = -1;    // a GPU zone's pipeline statistics: index into Capture::gpu_stats (-1: none)
};

struct CapTrack {
    std::string          name;
    bool                 gpu = false;
    uint32_t             id = 0;      // thread id (CPU) or GPU track (1 zones, 2 render graph stages)
    uint32_t             max_depth = 0;
    std::vector<CapZone> zones;       // by start
};

struct CapFrame {
    uint64_t index = 0;
    double   begin_us = 0.0, dur_us = 0.0;
};

struct CapInstant {
    double      ts_us = 0.0;
    int         level = 0;            // 0 info, 1 warning, 2 error
    std::string message;
    std::string category;             // "log" (a warning or error logged), "event" (scene loaded, Play, a reload ...)
};

struct Capture {
    std::string                                source;   // the file, or "live"
    std::vector<CapFrame>                      frames;
    std::vector<CapTrack>                      tracks;   // CPU threads ("main" first), then the GPU's
    std::map<std::string, std::vector<double>> counters; // one value per frame (NaN: not set that frame)
    std::vector<CapInstant>                    instants;
    double                                     zone_cost_ns = 0.0;
    /// GPU zones' pipeline statistics (GWS_GPU_STATS), kGpuStatCount each
    /// (trace.h's order), pointed at by CapZone::stats.
    std::vector<std::array<uint64_t, 7>>       gpu_stats;
    bool empty() const { return frames.empty(); }
    /// The frame a moment falls in (-1: none).
    int frame_at(double us) const;
};

/// Names in order with their numbers as numbers ("job worker 2" before "job worker 10").
bool natural_less(const std::string& a, const std::string& b);

/// The recorder's ring (its last `frames` frames, 0: all) as a capture.
/// Empty when nothing was recorded.
Capture snapshot(size_t frames = 0);
/// A trace written by trace::write (or any Chrome trace with the same
/// layout: pid 1 CPU with tid 0 the frames, pid 2 GPU, pid 3 counters).
bool load(const std::string& path, Capture& out, std::string* error = nullptr);
/// The same from the file's text (trace.h `text`, sent from another computer).
bool load_text(const std::string& text, Capture& out, std::string* error = nullptr);

struct ZoneStat {
    std::string name;
    bool        gpu = false;
    double      ms_per_frame = 0.0;     // all threads (or GPU tracks) summed, nested zones in their parents too
    double      calls_per_frame = 0.0;
    double      p95_frame_ms = 0.0;     // its total in a frame, the 95th percentile
    double      max_call_ms = 0.0;      // the longest single call
    /// GPU zones with pipeline statistics: each statistic a frame (trace.h's
    /// kGpuStatNames order), averaged over the frames it ran in.
    bool        has_stats = false;
    double      stats_per_frame[7] = {};
};

struct Issue {
    int         level = 0;              // 0 note, 1 worth a look, 2 a problem
    std::string text;
    double      ts_us = -1.0;           // where to look (-1: the whole capture)
};

/// Why one slow frame was slow (docs/testing/TRACKING.md). A frame's time is
/// the main thread's work plus its waits (for the GPU, the swapchain, the
/// display); the GPU's own zones and what was in the frame say which.
enum class Cause : uint8_t {
    CpuWork,    // the main thread worked longer: the zones that grew are named
    GpuWork,    // it waited, and the GPU was running our passes meanwhile
    Display,    // it waited, the GPU was idle: held until the screen took a frame (vsync)
    Outside,    // it waited, the GPU was idle, no vsync: something outside the engine held our work up
    Stall,      // one zone ran long (a load, a build, a wait inside it)
};
const char* cause_name(Cause c);

struct FrameVerdict {
    size_t   frame = 0;                 // index into Capture::frames
    double   begin_us = 0, ms = 0;
    Cause    cause = Cause::CpuWork;
    double   work_ms = 0;               // the main thread outside its waits
    double   wait_ms = 0;               // waiting for the GPU, the swapchain, the display
    double   gpu_ms = 0;                // the GPU's zones (merged) while it waited
    std::string text;                   // one line: what happened and where
};

/// Every second frame long and the ones between short: 13, 27, 13, 27 ms. Something then
/// takes turns, frame by frame. `ms`: frame times in their order. Nine in ten have to go up
/// after down or down after up, by 2 ms and a seventh of a frame: mere unrest does that for
/// two in three, and "short, short, long" for one.
struct Alternation {
    bool   on = false;
    double short_ms = 0, long_ms = 0;   // the usual one of each
    static constexpr size_t kFrames = 60;   // in how many it shows
};
Alternation alternation(const double* ms, size_t n);

/// Each frame over 1.5x the median (and 2 ms over it), with its cause.
std::vector<FrameVerdict> diagnose(const Capture& c);

struct Summary {
    size_t frames = 0;
    double frame_avg = 0, frame_p50 = 0, frame_p95 = 0, frame_p99 = 0, frame_max = 0;
    double main_coverage = 0;           // share of the main thread's frame time inside zones
    double gpu_busy_ms = 0;             // the GPU's zones (merged) per frame
    std::vector<ZoneStat>         zones;          // costliest first
    std::map<std::string, double> counter_mean;
    std::vector<Issue>            issues;         // worst first
    std::vector<FrameVerdict>     verdicts;       // the slow frames and why, in frame order
    double frame_jitter_ms = 0;         // median change of the frame time from one frame to the next
};

Summary summarize(const Capture& c);

/// The chain of longest zones in a span of the main thread, outermost first:
/// "play.begin > play.start_playback > physics.bodies".
std::string hot_path(const Capture& c, double t0_us, double t1_us, size_t depth = 4);

struct ZoneDelta {
    std::string name;
    bool        gpu = false;
    double      a_ms = 0, b_ms = 0;          // per frame
    double      a_calls = 0, b_calls = 0;    // per frame
    double delta() const { return b_ms - a_ms; }
};

struct CounterDelta {
    std::string name;
    double      a = 0, b = 0;                // means
};

struct Comparison {
    Summary                   a, b;
    std::vector<ZoneDelta>    zones;         // the largest change first
    std::vector<CounterDelta> counters;
};

Comparison compare(const Capture& a, const Capture& b);
/// As text: frame times, then the `top` zones that changed most, then counters.
std::string format_comparison(const Comparison& c, size_t top = 30);
/// The issues as text, one a line.
std::string format_issues(const Summary& s);

}  // namespace gws::trace
