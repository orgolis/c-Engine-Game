#pragma once

// ============================================================
// Trace recorder (engine tracking tool, phase T1)
// ============================================================
//
// The profiler (profiler.h) folds each frame's zones into per-tag totals and
// throws the timeline away -- enough for an overlay, not for finding the one
// microsecond hitch or seeing which thread waited on which. This keeps the
// raw timeline instead: every zone of every thread, the GPU's zones placed on
// the same clock, per-frame counters and the warnings and errors logged, for
// the last N frames in a ring. On request (GWS_TRACE, the Performance window,
// a spike) the ring is written as Chrome trace JSON -- open it in
// https://ui.perfetto.dev (or chrome://tracing).
//
// Off by default; when off every entry point is one relaxed atomic load and a
// branch. Works in Release builds.
//
// Environment:
//   GWS_TRACE=path.json     record from the start; write the ring there at exit
//   GWS_TRACE_FRAMES=n      ring size in frames (default 300)
//   GWS_TRACE_SPIKES=dir    while recording, a frame over GWS_SLOW_FRAME_MS
//                           (default 100) writes the ring around it to
//                           dir/spike_<frame>.json (at most 5 a run)

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gws::trace {

namespace detail {
inline std::atomic<bool> g_on{false};
}

/// Recording now. One relaxed load: guard anything costly behind it.
inline bool enabled() { return detail::g_on.load(std::memory_order_relaxed); }
void set_enabled(bool on);

/// Read GWS_TRACE / GWS_TRACE_FRAMES / GWS_TRACE_SPIKES, hook into the
/// profiler and the log. Call once at startup, after the logger exists.
void init_from_env();
/// Write the GWS_TRACE file if one was asked for. Call once at exit.
void shutdown();

/// A value for the current frame (a track in the viewer). `name` must be a
/// string literal or otherwise outlive the recorder. The last value set in a
/// frame wins; `add_counter` sums instead.
void counter(const char* name, double value);
void add_counter(const char* name, double value);

/// Something that happened at one moment: a warning, an error, a hitch.
/// level: 0 info, 1 warning, 2 error.
void instant(const char* category, std::string message, int level);

/// The next frame ended is named this in the trace ("startup": the editor's
/// start, recorded as a frame of its own, before frame 1), not "frame N".
/// A string literal (kept by pointer).
void label_next_frame(const char* label);

/// Name the calling thread in the trace ("main", "worker 3").
void name_thread(const char* name);

/// GPU zones, already on the host clock (steady_clock ns, as the profiler).
/// What a GPU pass did, from a pipeline-statistics query (GWS_GPU_STATS), in
/// Vulkan's order: input-assembly vertices and primitives, vertex shader runs,
/// primitives into and out of clipping, fragment (pixel) shader runs, compute
/// shader runs. In the trace they are the zone's args under these names.
inline constexpr int kGpuStatCount = 7;
inline constexpr const char* kGpuStatNames[kGpuStatCount] = {
    "ia_vertices", "ia_primitives", "vs_invocations", "clip_invocations",
    "clip_primitives", "fs_invocations", "cs_invocations"};
enum GpuStat { IaVertices, IaPrimitives, VsInvocations, ClipInvocations, ClipPrimitives, FsInvocations, CsInvocations };

struct GpuEvent {
    std::string name;
    uint64_t    start_ns = 0;
    uint64_t    end_ns   = 0;
    uint32_t    track    = 1;   // 1: the GPU zones (GpuZones), 2: the render graph's stages
    bool        has_stats = false;
    uint64_t    stats[kGpuStatCount] = {};
};
/// One GPU frame's zones. `calibrated`: placed by calibrated timestamps
/// (exact); otherwise anchored to when the frame was recorded (durations
/// exact, position approximate).
void gpu_frame(std::vector<GpuEvent> events, bool calibrated);

/// Write the last `frames` frames (0: the whole ring) as Chrome trace JSON.
bool write(const std::string& path, size_t frames = 0);
/// Ask for a write at the end of the current frame (from UI code).
void request_write(const std::string& path, size_t frames = 0);

/// What one empty zone costs on this machine (ns), measured at init.
double zone_cost_ns();
/// Frames in the ring now, and its capacity.
size_t frames_recorded();
size_t capacity();
/// Path of the last file written ("" if none).
std::string last_written();

}  // namespace gws::trace
