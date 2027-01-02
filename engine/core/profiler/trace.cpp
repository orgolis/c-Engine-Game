#include "profiler/trace.h"
#include "profiler/profiler.h"
#include "profiler/memtrack.h"
#include "profiler/gpumem.h"
#include "profiler/capture.h"

#include <spdlog/sinks/base_sink.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <limits>
#include <map>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <cstdint>

namespace gws::trace {
namespace {

struct Instant {
    uint64_t    ts = 0;
    int         level = 0;
    uint32_t    tid = 0;
    const char* category = "";
    std::string message;
};

struct Frame {
    uint64_t index = 0, begin_ns = 0, end_ns = 0;
    const char* label = nullptr;   // "startup" (label_next_frame); else "frame N"
    std::vector<profile::Event>                  cpu;
    std::vector<std::pair<const char*, double>>  counters;
    std::vector<Instant>                         instants;
    // One stacked counter: this frame's allocations (KB) by zone, the largest.
    std::vector<std::pair<const char*, double>>  zone_alloc_kb;
};

struct GpuBatch {
    bool                  calibrated = false;
    std::vector<GpuEvent> events;
};

class Recorder {
public:
    static Recorder& get() { static Recorder r; return r; }

    std::mutex m;
    std::deque<Frame>    ring;
    std::deque<GpuBatch> gpu;
    size_t               cap = 300;
    uint64_t             frames = 0;
    // This frame's, until it ends.
    std::vector<std::pair<const char*, double>> counters;
    std::vector<Instant>                        instants;
    // Writes.
    std::string exit_path, spike_dir, last_path;
    int         spikes_written = 0;
    uint64_t    spike_due = 0;          // frame index to write a spike at (0: none)
    uint64_t    spike_frame = 0;
    // The spike catcher (docs/testing/TRACKING.md): what triggers a write.
    bool        catcher = false;        // set_spike_catcher / GWS_TRACE_SPIKES
    bool        catcher_started_recording = false;
    std::string spike_reason;
    std::deque<double>   recent_ms;     // the last 120 frame times (the running median)
    std::deque<uint64_t> hitches;       // frames over 1.5x the median in the last 120
    double      alternating_ms = 0.0;   // short and long frames in turn: how long the long ones are; 0: no
    uint64_t    alternated = 0;         // the last frame that belonged to such a run
    bool        alternation_caught = false;   // that run has its file already
    uint64_t    cooldown_until = 0;     // no new trigger before this frame
    double      last_heap_mb = -1.0, last_gpu_mb = -1.0;
    std::vector<std::string> notices;   // spikes written, for the editor (take_spike_notices)
    std::string requested_path;
    const char* next_label = nullptr;   // label_next_frame()
    size_t      requested_frames = 0;
    double      zone_ns = 0.0;
    double      last_record_us = 0.0;
    uint64_t    last_end = 0;           // the previous frame's end: frames run end to end
    std::mutex  write_m;                // one file written at a time (off the frame)
    std::atomic<int> pending{0};        // writes not finished (exit waits for them)

    void set_counter(const char* name, double v, bool add) {
        for (auto& c : counters)
            if (c.first == name || std::string_view(c.first) == name) { c.second = add ? c.second + v : v; return; }
        counters.emplace_back(name, v);
    }
};

double measure_zone_cost() {
    // Empty zones on this thread, then their events dropped again: what the
    // instrumentation itself costs per zone.
    auto& tb = profile::thread_buffer();
    const size_t keep = tb.events.size();
    constexpr int kN = 20000;
    tb.events.reserve(keep + kN);
    const uint64_t t0 = profile::now_ns();
    for (int i = 0; i < kN; ++i) { profile::ScopedZone z("trace.calibrate"); }
    const uint64_t t1 = profile::now_ns();
    tb.events.resize(keep);
    return double(t1 - t0) / kN;
}

void on_frame(uint64_t begin_ns, uint64_t end_ns, std::vector<profile::Event>& events, bool slow);

// Warnings and errors from the log, as instants on the thread that logged them.
class LogSink final : public spdlog::sinks::base_sink<std::mutex> {
protected:
    void sink_it_(const spdlog::details::log_msg& msg) override {
        if (!enabled() || msg.level < spdlog::level::warn) return;
        std::string text(msg.payload.data(), msg.payload.size());
        instant("log", std::move(text), msg.level >= spdlog::level::err ? 2 : 1);
    }
    void flush_() override {}
};

std::string json_escape(std::string_view s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (const char c : s) {
        switch (c) {
            case '"':  o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b;
                } else o += c;
        }
    }
    return o;
}

// Microseconds with nanosecond digits, from `base`.
void put_us(std::string& o, uint64_t ns, uint64_t base) {
    char b[40];
    const double us = (static_cast<double>(static_cast<int64_t>(ns - base))) / 1000.0;
    std::snprintf(b, sizeof b, "%.3f", us);
    o += b;
}

struct Snapshot {
    std::string          meta;          // more otherData fields (",\"spike_frame\":12"), or empty
    std::deque<Frame>    ring;
    std::deque<GpuBatch> gpu;
    std::unordered_map<uint32_t, std::string> thread_names;
    double zone_ns = 0.0;
};

bool write_snapshot(const Snapshot& r, const std::string& path, size_t frames, std::string& written);

bool write_locked(Recorder& r, const std::string& path, size_t frames) {
    Snapshot s;
    const size_t n = (frames == 0 || frames > r.ring.size()) ? r.ring.size() : frames;
    s.ring.assign(r.ring.end() - static_cast<std::ptrdiff_t>(n), r.ring.end());
    s.gpu = r.gpu;
    s.thread_names = profile::thread_names();
    s.zone_ns = r.zone_ns;
    std::string written;
    const bool ok = write_snapshot(s, path, 0, written);
    if (ok) r.last_path = written;
    return ok;
}

// After a spike's file is written: its verdict (capture.h diagnose) as the
// editor's notice, and the oldest spike files beyond kKeep removed.
void spike_written(const std::string& path, uint64_t frame, const std::string& reason) {
    std::string text = reason;
    Capture c;
    if (load(path, c)) {
        for (const FrameVerdict& v : diagnose(c))
            if (c.frames[v.frame].index == frame) {
                char b[96];   // the verdict's text starts with its cause
                std::snprintf(b, sizeof b, "frame %llu, %.1f ms -- ", static_cast<unsigned long long>(frame), v.ms);
                text = b + v.text;
                break;
            }
        // One frame's verdict says nothing about frames that take turns.
        if (reason.rfind("alternating", 0) == 0 || reason.rfind("hitches", 0) == 0)
            for (const Issue& i : summarize(c).issues)
                if (i.text.rfind("alternating frames", 0) == 0 || i.text.rfind("missed refreshes", 0) == 0) { text = i.text; break; }
    }
    spdlog::info("[spike] {} -- {}", text, path);
    constexpr size_t kKeep = 10;   // ~16 MB each in a large scene
    std::error_code ec;
    std::vector<std::filesystem::directory_entry> files;
    for (const auto& de : std::filesystem::directory_iterator(std::filesystem::path(path).parent_path(), ec))
        if (de.is_regular_file(ec) && de.path().filename().string().rfind("spike_", 0) == 0) files.push_back(de);
    if (files.size() > kKeep) {
        std::sort(files.begin(), files.end(), [&](const auto& a, const auto& b) {
            return a.last_write_time(ec) < b.last_write_time(ec);
        });
        for (size_t i = 0; i + kKeep < files.size(); ++i) std::filesystem::remove(files[i].path(), ec);
    }
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    if (r.notices.size() < 16) r.notices.push_back(text);
}

void write_async(const std::string& path, size_t frames, std::string meta = {}, uint64_t spike_frame = ~0ull,
                 std::string reason = {}) {
    auto snap = std::make_shared<Snapshot>();
    snap->meta = std::move(meta);
    Recorder& r = Recorder::get();
    {
        std::lock_guard<std::mutex> lk(r.m);
        const size_t n = (frames == 0 || frames > r.ring.size()) ? r.ring.size() : frames;
        snap->ring.assign(r.ring.end() - static_cast<std::ptrdiff_t>(n), r.ring.end());
        snap->gpu = r.gpu;
        snap->thread_names = profile::thread_names();
        snap->zone_ns = r.zone_ns;
    }
    r.pending.fetch_add(1);
    std::thread([snap, path, spike_frame, reason] {
        Recorder& rr = Recorder::get();
        std::lock_guard<std::mutex> wl(rr.write_m);
        std::string written;
        if (write_snapshot(*snap, path, 0, written)) {
            { std::lock_guard<std::mutex> lk(rr.m); rr.last_path = written; }
            spdlog::info("[trace] {} frames written to {}", snap->ring.size(), path);
            if (spike_frame != ~0ull) spike_written(path, spike_frame, reason);
        } else {
            spdlog::warn("[trace] could not write {}", path);
        }
        rr.pending.fetch_sub(1);
    }).detach();
}

std::string snapshot_text(const Snapshot& r, size_t frames) {
    if (r.ring.empty()) return {};
    const size_t n = (frames == 0 || frames > r.ring.size()) ? r.ring.size() : frames;
    const size_t first = r.ring.size() - n;
    const uint64_t base = r.ring[first].begin_ns;
    const uint64_t last_end = r.ring.back().end_ns;

    std::string o;
    o.reserve(1 << 20);
    o += "{\"displayTimeUnit\":\"ns\",\"traceEvents\":[\n";
    bool comma = false;
    auto ev = [&](const std::string& e) { if (comma) o += ",\n"; o += e; comma = true; };
    ev("{\"ph\":\"M\",\"pid\":1,\"name\":\"process_name\",\"args\":{\"name\":\"CPU\"}}");
    ev("{\"ph\":\"M\",\"pid\":2,\"name\":\"process_name\",\"args\":{\"name\":\"GPU\"}}");
    ev("{\"ph\":\"M\",\"pid\":3,\"name\":\"process_name\",\"args\":{\"name\":\"Counters\"}}");
    ev("{\"ph\":\"M\",\"pid\":1,\"tid\":0,\"name\":\"thread_name\",\"args\":{\"name\":\"Frames\"}}");
    ev("{\"ph\":\"M\",\"pid\":1,\"tid\":0,\"name\":\"thread_sort_index\",\"args\":{\"sort_index\":-1}}");
    ev("{\"ph\":\"M\",\"pid\":2,\"tid\":1,\"name\":\"thread_name\",\"args\":{\"name\":\"GPU queue\"}}");
    ev("{\"ph\":\"M\",\"pid\":2,\"tid\":2,\"name\":\"thread_name\",\"args\":{\"name\":\"GPU render graph stages\"}}");
    for (const auto& [tid, name] : r.thread_names)
        ev("{\"ph\":\"M\",\"pid\":1,\"tid\":" + std::to_string(tid) + ",\"name\":\"thread_name\",\"args\":{\"name\":\"" +
           json_escape(name) + "\"}}");

    std::string e;
    for (size_t i = first; i < r.ring.size(); ++i) {
        const Frame& f = r.ring[i];
        e = "{\"ph\":\"X\",\"pid\":1,\"tid\":0,\"name\":\"" +
            (f.label ? std::string(f.label) : "frame " + std::to_string(f.index)) + "\",\"cat\":\"frame\",\"ts\":";
        put_us(e, f.begin_ns, base); e += ",\"dur\":"; put_us(e, f.end_ns, f.begin_ns);
        e += ",\"args\":{\"frame\":" + std::to_string(f.index) + "}}";
        ev(e);
        for (const profile::Event& z : f.cpu) {
            e = "{\"ph\":\"X\",\"pid\":1,\"tid\":" + std::to_string(z.thread_id) + ",\"name\":\"" + json_escape(z.tag) +
                "\",\"ts\":";
            put_us(e, z.start_ns, base); e += ",\"dur\":"; put_us(e, z.end_ns, z.start_ns);
            e += "}";
            ev(e);
        }
        for (const auto& [name, v] : f.counters) {
            char b[64]; std::snprintf(b, sizeof b, "%.6g", v);
            e = "{\"ph\":\"C\",\"pid\":3,\"name\":\"" + json_escape(name) + "\",\"ts\":";
            put_us(e, f.begin_ns, base);
            e += ",\"args\":{\"value\":" + std::string(b) + "}}";
            ev(e);
        }
        if (!f.zone_alloc_kb.empty()) {
            e = "{\"ph\":\"C\",\"pid\":3,\"name\":\"mem.alloc_KB_by_zone\",\"ts\":";
            put_us(e, f.begin_ns, base);
            e += ",\"args\":{";
            for (size_t k = 0; k < f.zone_alloc_kb.size(); ++k) {
                char b[64]; std::snprintf(b, sizeof b, "%.6g", f.zone_alloc_kb[k].second);
                if (k) e += ",";
                e += "\"" + json_escape(f.zone_alloc_kb[k].first) + "\":" + b;
            }
            e += "}}";
            ev(e);
        }
        for (const Instant& in : f.instants) {
            e = "{\"ph\":\"i\",\"s\":\"t\",\"pid\":1,\"tid\":" + std::to_string(in.tid) + ",\"cat\":\"" +
                json_escape(in.category) + "\",\"name\":\"" + (in.level >= 2 ? "error" : in.level == 1 ? "warning" : "info") +
                "\",\"ts\":";
            put_us(e, in.ts, base);
            e += ",\"args\":{\"message\":\"" + json_escape(in.message) + "\",\"level\":" + std::to_string(in.level) + "}}";
            ev(e);
        }
    }
    bool calibrated = false;
    for (const GpuBatch& g : r.gpu) {
        for (const GpuEvent& z : g.events) {
            if (z.end_ns < base || z.start_ns > last_end) continue;
            calibrated = calibrated || g.calibrated;
            e = "{\"ph\":\"X\",\"pid\":2,\"tid\":" + std::to_string(z.track) + ",\"name\":\"" + json_escape(z.name) + "\",\"ts\":";
            put_us(e, z.start_ns, base); e += ",\"dur\":"; put_us(e, z.end_ns, z.start_ns);
            e += std::string(",\"args\":{\"placement\":\"") + (g.calibrated ? "calibrated" : "approximate") + "\"";
            if (z.has_stats)
                for (int k = 0; k < kGpuStatCount; ++k)
                    e += std::string(",\"") + kGpuStatNames[k] + "\":" + std::to_string(z.stats[k]);
            e += "}}";
            ev(e);
        }
    }
    char meta[256];
    std::snprintf(meta, sizeof meta,
                  "\n],\"otherData\":{\"engine\":\"GameWorldshaper\",\"frames\":%zu,\"first_frame\":%llu,"
                  "\"zone_cost_ns\":%.2f,\"gpu_calibrated\":%s,\"clock\":\"%s\",\"clock_ns_per_tick\":%.6f}}\n",
                  n, static_cast<unsigned long long>(r.ring[first].index), r.zone_ns, calibrated ? "true" : "false",
                  profile::clock_is_tsc() ? "tsc" : "steady", profile::clock_ns_per_tick());
    std::string m = meta;
    if (!r.meta.empty()) m.insert(m.size() - 3, r.meta);   // before the closing "}}\n"
    o += m;
    return o;
}

bool write_snapshot(const Snapshot& r, const std::string& path, size_t frames, std::string& written) {
    const std::string o = snapshot_text(r, frames);
    if (o.empty()) return false;
    std::error_code ec;
    const std::filesystem::path p(path);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const bool ok = std::fwrite(o.data(), 1, o.size(), fp) == o.size();
    std::fclose(fp);
    if (ok) written = path;
    return ok;
}

// The spike waiting for its frames after: its file name and otherData. Under r.m.
void take_due_spike(Recorder& r, std::string& path, std::string& meta, std::string& reason, uint64_t& frame) {
    const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", std::localtime(&t));
    path = (std::filesystem::path(r.spike_dir) /
            ("spike_" + std::string(stamp) + "_f" + std::to_string(r.spike_frame) + ".json")).string();
    meta = ",\"spike_frame\":" + std::to_string(r.spike_frame) + ",\"spike_reason\":\"" + json_escape(r.spike_reason) + "\"";
    reason = r.spike_reason;
    frame = r.spike_frame;
    ++r.spikes_written;
    r.spike_due = 0;
}

void on_frame(uint64_t begin_ns, uint64_t end_ns, std::vector<profile::Event>& events, bool slow) {
    if (!enabled()) return;
    GWS_PROFILE_ZONE("trace.record");
    const uint64_t t0 = profile::now_ns();
    Recorder& r = Recorder::get();
    // Memory (memtrack.h, rolled just before this): the frame's counters, and
    // its allocations by zone (the 8 largest, the rest together).
    std::vector<std::pair<const char*, double>> zone_kb;
    if (mem::active()) {
        const mem::FrameMem m = mem::last_frame();
        constexpr double MB = 1024.0 * 1024.0;
        std::lock_guard<std::mutex> lk(r.m);
        r.set_counter("mem.heap_live_MB", double(m.live_bytes) / MB, false);
        r.set_counter("mem.allocs", double(m.allocs), false);
        r.set_counter("mem.frees", double(m.frees), false);
        r.set_counter("mem.alloc_KB", double(m.alloc_bytes) / 1024.0, false);
        if (m.process_private) {
            r.set_counter("proc.private_MB", double(m.process_private) / MB, false);
            r.set_counter("proc.working_set_MB", double(m.process_working_set) / MB, false);
            r.set_counter("mem.untracked_MB", double(m.untracked) / MB, false);
        }
    }
    if (gpumem::active()) {
        // GPU memory and the frame's commands (gpumem.h, rolled with memtrack).
        const gpumem::FrameGpu g = gpumem::last_frame();
        constexpr double MB = 1024.0 * 1024.0;
        std::lock_guard<std::mutex> lk(r.m);
        r.set_counter("gpu.mem_live_MB", double(g.live_bytes) / MB, false);
        r.set_counter("gpu.mem_device_local_MB", double(g.live_device_local) / MB, false);
        r.set_counter("gpu.mem_allocations", double(g.live_count), false);
        r.set_counter("gpu.allocs", double(g.allocs), false);
        r.set_counter("gpu.frees", double(g.frees), false);
        static const char* const kKinds[size_t(gpumem::Kind::Count)] = {
            "gpu.kind.vertices_MB", "gpu.kind.indices_MB", "gpu.kind.ray_tracing_MB", "gpu.kind.ray_scratch_MB",
            "gpu.kind.textures_MB", "gpu.kind.terrain_MB", "gpu.kind.plants_MB", "gpu.kind.targets_MB",
            "gpu.kind.written_MB", "gpu.kind.other_MB"};
        for (size_t k = 0; k < size_t(gpumem::Kind::Count); ++k)
            r.set_counter(kKinds[k], double(g.kinds[k].bytes()) / MB, false);
        r.set_counter("gpu.kind.unused_MB", double(g.unused.bytes()) / MB, false);
        if (g.vma_blocks) {
            r.set_counter("gpu.vma_used_MB", double(g.vma_used) / MB, false);
            r.set_counter("gpu.vma_blocks_MB", double(g.vma_blocks) / MB, false);
        }
        if (g.budget_known) {
            r.set_counter("gpu.driver_usage_MB", double(g.usage_device_local) / MB, false);
            r.set_counter("gpu.budget_MB", double(g.budget_device_local) / MB, false);
            r.set_counter("gpu.untracked_MB", double(g.untracked) / MB, false);
        }
        const gpumem::CmdFrame& c = g.cmd;
        r.set_counter("cmd.draws", double(c.draws + c.draws_indexed + c.draws_indirect), false);
        r.set_counter("cmd.draws_indirect", double(c.draws_indirect), false);
        r.set_counter("cmd.dispatches", double(c.dispatches), false);
        r.set_counter("cmd.copies", double(c.copies), false);
        r.set_counter("cmd.copy_KB", double(c.copy_bytes) / 1024.0, false);
        r.set_counter("cmd.barriers", double(c.barriers), false);
        r.set_counter("cmd.barrier_items", double(c.barrier_items), false);
        r.set_counter("cmd.pipeline_binds", double(c.pipeline_binds), false);
        r.set_counter("cmd.descriptor_binds", double(c.descriptor_binds), false);
        r.set_counter("cmd.push_constants", double(c.push_constants), false);
        r.set_counter("cmd.render_passes", double(c.render_passes), false);
        r.set_counter("cmd.clears", double(c.clears), false);
    }
    if (mem::active()) {
        auto zs = mem::zones();
        std::sort(zs.begin(), zs.end(), [](const mem::ZoneMem& a, const mem::ZoneMem& b) {
            return a.frame_alloc_bytes > b.frame_alloc_bytes;
        });
        double rest = 0.0;
        for (size_t i = 0; i < zs.size(); ++i) {
            if (zs[i].frame_alloc_bytes <= 0) break;
            if (i < 8) zone_kb.emplace_back(zs[i].zone, double(zs[i].frame_alloc_bytes) / 1024.0);
            else rest += double(zs[i].frame_alloc_bytes) / 1024.0;
        }
        if (rest > 0.0) zone_kb.emplace_back("(the rest)", rest);
    }
    std::string write_path;
    size_t write_frames = 0;
    std::string spike_meta, spike_reason;
    uint64_t spike_frame = ~0ull;
    {
        std::lock_guard<std::mutex> lk(r.m);
        Frame f;
        f.index    = r.frames++;
        f.label    = r.next_label;
        r.next_label = nullptr;
        // From the previous frame's end: what runs between end_frame and the
        // next begin_frame (polling events, the swap) is in a frame too.
        // The first frame reaches back to its earliest event (on this thread:
        // a worker's long task that ends now started frames ago, and is drawn
        // where it ran, not stretched into this frame).
        f.begin_ns = r.last_end != 0 && r.last_end < begin_ns ? r.last_end : begin_ns;
        if (r.last_end == 0) {
            const uint32_t me = profile::thread_buffer().thread_id;
            for (const profile::Event& e : events)
                if (e.thread_id == me) f.begin_ns = std::min(f.begin_ns, e.start_ns);
        }
        f.end_ns   = end_ns;
        r.last_end = end_ns;
        f.cpu      = events;
        r.set_counter("frame_ms", double(end_ns - begin_ns) / 1.0e6, false);
        r.set_counter("trace.record_us", r.last_record_us, false);
        f.counters.swap(r.counters);
        f.instants.swap(r.instants);
        f.zone_alloc_kb.swap(zone_kb);
        r.ring.push_back(std::move(f));
        while (r.ring.size() > r.cap) r.ring.pop_front();
        // GPU batches older than the ring.
        const uint64_t oldest = r.ring.front().begin_ns;
        while (!r.gpu.empty() && (r.gpu.front().events.empty() || r.gpu.front().events.back().end_ns < oldest))
            r.gpu.pop_front();

        // The spike catcher: a frame far over the running median, a stall, frames
        // that take turns, a run of hitches or a jump in memory; the ring written once half of it
        // has passed, so the file holds as much before the trigger as after.
        const uint64_t idx = r.ring.back().index;
        const double ms = double(end_ns - begin_ns) / 1.0e6;
        double med = 0.0;
        if (r.recent_ms.size() >= 30) {
            std::vector<double> v(r.recent_ms.begin(), r.recent_ms.end());
            std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
            med = v[v.size() / 2];
        }
        // Every second frame long: no spike and no hitch, however long, and the
        // median of such frames is the one or the other. What sticks out of the
        // long ones still is one. A few frames out of turn do not end the run.
        Alternation turns;
        if (r.recent_ms.size() + 1 >= Alternation::kFrames) {
            std::vector<double> last(r.recent_ms.end() - static_cast<std::ptrdiff_t>(Alternation::kFrames - 1), r.recent_ms.end());
            last.push_back(ms);
            turns = alternation(last.data(), last.size());
        }
        if (turns.on) {
            r.alternating_ms = turns.long_ms;
            r.alternated = idx;
            // Its first long frames were taken for hitches: that file names it.
            if (r.spike_due != 0 && r.spike_reason.rfind("hitches", 0) == 0) r.alternation_caught = true;
        } else if (idx > r.alternated + 2 * Alternation::kFrames) {
            r.alternating_ms = 0.0;
            r.alternation_caught = false;
        }
        med = std::max(med, r.alternating_ms);
        char why[160] = "";
        if (ms > 250.0 || slow)
            std::snprintf(why, sizeof why, "stall: %.1f ms", ms);
        else if (turns.on && !r.alternation_caught)
            std::snprintf(why, sizeof why, "alternating frames: %.1f ms / %.1f ms", turns.short_ms, turns.long_ms);
        else if (med > 0.0 && ms > std::max(2.0 * med, med + 8.0))
            std::snprintf(why, sizeof why, "spike: %.1f ms against a median of %.1f ms", ms, med);
        if (med > 0.0 && ms > 1.5 * med && ms - med > 2.0) r.hitches.push_back(idx);
        while (!r.hitches.empty() && r.hitches.front() + 120 < idx) r.hitches.pop_front();
        if (!*why && r.hitches.size() >= 6)
            std::snprintf(why, sizeof why, "hitches: %zu frames over 1.5x the median (%.1f ms) in 120 frames",
                          r.hitches.size(), med);
        for (const auto& [name, val] : r.ring.back().counters) {
            const bool heap = std::strcmp(name, "mem.heap_live_MB") == 0, gpu = std::strcmp(name, "gpu.mem_live_MB") == 0;
            if (!heap && !gpu) continue;
            double& last = heap ? r.last_heap_mb : r.last_gpu_mb;
            if (!*why && last >= 0.0 && val - last > (heap ? 64.0 : 128.0))
                std::snprintf(why, sizeof why, "memory: %s +%.0f MB in one frame", heap ? "CPU heap" : "GPU memory", val - last);
            last = val;
        }
        r.recent_ms.push_back(ms);
        if (r.recent_ms.size() > 120) r.recent_ms.pop_front();
        // Not the first 60 frames: starting up is slow by nature.
        if (*why && r.catcher && !r.spike_dir.empty() && idx >= 60 && idx >= r.cooldown_until && r.spikes_written < 10 &&
            r.spike_due == 0) {
            r.spike_due = idx + r.cap / 2;
            r.spike_frame = idx;
            r.spike_reason = why;
            r.alternation_caught = r.alternation_caught || turns.on;
            if (r.hitches.size() >= 6) r.hitches.clear();
        }
        if (r.spike_due != 0 && idx >= r.spike_due) {
            take_due_spike(r, write_path, spike_meta, spike_reason, spike_frame);
            write_frames = r.cap;
            r.cooldown_until = idx + r.cap / 2;
        } else if (!r.requested_path.empty()) {
            write_path.swap(r.requested_path);
            write_frames = r.requested_frames;
        }
    }
    // Written off the frame: the ring's frames copied (a fraction of a ms),
    // formatted and saved on a thread of its own -- a 14 ms write inside the
    // frame was a spike of its own.
    if (!write_path.empty()) write_async(write_path, write_frames, std::move(spike_meta), spike_frame, std::move(spike_reason));
    Recorder::get().last_record_us = double(profile::now_ns() - t0) / 1000.0;
}

}  // namespace

void set_enabled(bool on) {
    if (on && !enabled()) {   // the time it was off belongs to no frame
        Recorder& r = Recorder::get();
        std::lock_guard<std::mutex> lk(r.m);
        r.last_end = 0;
    }
    detail::g_on.store(on, std::memory_order_relaxed);
    profile::Profiler::instance().set_frame_sink(on ? &on_frame : nullptr);
}

void set_spike_catcher(const std::string& dir, bool on) {
    Recorder& r = Recorder::get();
    {
        std::lock_guard<std::mutex> lk(r.m);
        if (!dir.empty()) r.spike_dir = dir;
        if (on == r.catcher) return;
        r.catcher = on;
        r.spike_due = 0;
    }
    if (on && !enabled()) { set_enabled(true); r.catcher_started_recording = true; }
    if (!on && r.catcher_started_recording && r.exit_path.empty()) { set_enabled(false); r.catcher_started_recording = false; }
}

bool spike_catcher_on() {
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    return r.catcher && enabled();
}

std::string spike_dir() {
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    return r.spike_dir;
}

std::string recent_events_report(size_t n) {
    if (!enabled()) return {};
    Recorder& r = Recorder::get();
    // The frame may be stuck holding the lock: try briefly.
    std::unique_lock<std::mutex> lk(r.m, std::defer_lock);
    for (int i = 0; i < 50 && !lk.try_lock(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!lk.owns_lock()) return "(the recorder is busy)\n";
    std::vector<const Instant*> picked;
    for (auto it = r.instants.rbegin(); it != r.instants.rend() && picked.size() < n; ++it) picked.push_back(&*it);
    for (auto f = r.ring.rbegin(); f != r.ring.rend() && picked.size() < n; ++f)
        for (auto it = f->instants.rbegin(); it != f->instants.rend() && picked.size() < n; ++it) picked.push_back(&*it);
    const uint64_t now = profile::now_ns();
    std::string out;
    for (auto it = picked.rbegin(); it != picked.rend(); ++it) {
        const Instant& in = **it;
        char b[48];
        const double ago = in.ts < now ? double(now - in.ts) / 1.0e9 : 0.0;
        std::snprintf(b, sizeof b, "%8.2f s ago  ", ago);
        out += b;
        out += (in.level >= 2 ? "error: " : in.level == 1 ? "warning: " : "");
        out += in.message.substr(0, 200);
        out += "\n";
    }
    return out;
}

std::vector<std::string> take_spike_notices() {
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    std::vector<std::string> out;
    out.swap(r.notices);
    return out;
}

void label_next_frame(const char* label) {
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    r.next_label = label;
}

void init_from_env() {
    static bool once = false;
    if (once) return;
    once = true;
    Recorder& r = Recorder::get();
    if (const char* v = std::getenv("GWS_TRACE_FRAMES")) {
        const long n = std::atol(v);
        if (n > 0) r.cap = static_cast<size_t>(n);
    }
    if (const char* v = std::getenv("GWS_TRACE_SPIKES"); v && *v) { r.spike_dir = v; r.catcher = true; }
    if (auto lg = spdlog::default_logger()) lg->sinks().push_back(std::make_shared<LogSink>());
    mem::init();   // the memory tracker's frame roll (whether recording or not)
    r.zone_ns = measure_zone_cost();
    name_thread("main");
    if (const char* v = std::getenv("GWS_TRACE"); v && *v) {
        r.exit_path = v;
        set_enabled(true);
        spdlog::info("[trace] recording (ring {} frames), written to {} at exit; one zone costs {:.1f} ns, clock {}",
                     r.cap, r.exit_path, r.zone_ns, profile::clock_is_tsc() ? "TSC" : "steady_clock");
    } else if (!r.spike_dir.empty()) {
        set_enabled(true);
        spdlog::info("[trace] recording for spikes into {}", r.spike_dir);
    }
}

void shutdown() {
    Recorder& r = Recorder::get();
    if (mem::active()) spdlog::info("[mem] at close (before teardown): {}", mem::live_report(8));
    if (gpumem::active()) spdlog::info("[gpu-mem] at close (before teardown): {}", gpumem::live_report(8));
    if (gpumem::active()) spdlog::info("[gpu-mem] at close, by kind: {}", gpumem::kinds_report());
    // A spike still waiting for its frames after (the editor closed, or a
    // freeze that ended just before): written now, with the frames there are.
    {
        std::string path, meta, reason;
        uint64_t frame = ~0ull;
        {
            std::lock_guard<std::mutex> lk(r.m);
            if (r.spike_due != 0 && enabled()) take_due_spike(r, path, meta, reason, frame);
        }
        if (!path.empty()) write_async(path, 0, std::move(meta), frame, std::move(reason));
    }
    // Writes still running (a spike, Save trace): let them finish (5 s at most).
    for (int i = 0; i < 500 && r.pending.load() > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::string path;
    {
        std::lock_guard<std::mutex> lk(r.m);
        path = r.exit_path;
    }
    if (!path.empty() && enabled()) {
        if (write(path, 0)) spdlog::info("[trace] written to {}", path);
        else spdlog::warn("[trace] could not write {}", path);
    }
    set_enabled(false);
}

void counter(const char* name, double value) {
    if (!enabled()) return;
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    r.set_counter(name, value, false);
}

void add_counter(const char* name, double value) {
    if (!enabled()) return;
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    r.set_counter(name, value, true);
}

void instant(const char* category, std::string message, int level) {
    if (!enabled()) return;
    Instant in;
    in.ts = profile::now_ns();
    in.level = level;
    in.category = category;
    in.message = std::move(message);
    in.tid = profile::thread_buffer().thread_id;
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    if (r.instants.size() < 1000) r.instants.push_back(std::move(in));   // a storm of one warning stays bounded
}

void name_thread(const char* name) { profile::set_thread_name(name); }

void gpu_frame(std::vector<GpuEvent> events, bool calibrated) {
    if (!enabled() || events.empty()) return;
    std::sort(events.begin(), events.end(), [](const GpuEvent& a, const GpuEvent& b) { return a.start_ns < b.start_ns; });
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    r.gpu.push_back(GpuBatch{calibrated, std::move(events)});
}

bool write(const std::string& path, size_t frames) {
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    return write_locked(r, path, frames);
}

std::string text(size_t frames) {
    Snapshot s;
    {
        Recorder& r = Recorder::get();
        std::lock_guard<std::mutex> lk(r.m);
        const size_t n = (frames == 0 || frames > r.ring.size()) ? r.ring.size() : frames;
        s.ring.assign(r.ring.end() - static_cast<std::ptrdiff_t>(n), r.ring.end());
        s.gpu = r.gpu;
        s.thread_names = profile::thread_names();
        s.zone_ns = r.zone_ns;
    }
    return snapshot_text(s, 0);
}

void request_write(const std::string& path, size_t frames) {
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    r.requested_path = path;
    r.requested_frames = frames;
}

double zone_cost_ns() { return Recorder::get().zone_ns; }

Capture snapshot(size_t frames) {
    Capture c;
    c.source = "live";
    std::deque<Frame> ring;
    std::deque<GpuBatch> gpu;
    {
        Recorder& r = Recorder::get();
        std::lock_guard<std::mutex> lk(r.m);
        const size_t n = (frames == 0 || frames > r.ring.size()) ? r.ring.size() : frames;
        ring.assign(r.ring.end() - static_cast<std::ptrdiff_t>(n), r.ring.end());
        gpu = r.gpu;
        c.zone_cost_ns = r.zone_ns;
    }
    if (ring.empty()) return c;
    const uint64_t base = ring.front().begin_ns, last_end = ring.back().end_ns;
    auto us = [base](uint64_t ns) { return double(static_cast<int64_t>(ns - base)) / 1000.0; };
    const auto names = profile::thread_names();
    std::map<uint32_t, CapTrack> cpu, gt;
    for (size_t i = 0; i < ring.size(); ++i) {
        const Frame& f = ring[i];
        c.frames.push_back({f.index, us(f.begin_ns), double(f.end_ns - f.begin_ns) / 1000.0});
        for (const profile::Event& e : f.cpu) {
            CapTrack& t = cpu[e.thread_id];
            t.id = e.thread_id;
            t.zones.push_back({e.tag, us(e.start_ns), double(e.end_ns - e.start_ns) / 1000.0, e.depth});
        }
        for (const auto& [name, v] : f.counters) {
            auto& cv = c.counters[name];
            if (cv.empty()) cv.assign(ring.size(), std::numeric_limits<double>::quiet_NaN());
            cv[i] = v;
        }
        for (const Instant& in : f.instants) c.instants.push_back({us(in.ts), in.level, in.message, in.category ? in.category : ""});
    }
    for (const GpuBatch& g : gpu)
        for (const GpuEvent& z : g.events) {
            if (z.end_ns < base || z.start_ns > last_end) continue;
            CapTrack& t = gt[z.track];
            t.gpu = true; t.id = z.track;
            CapZone cz{profile::intern(z.name), us(z.start_ns), double(z.end_ns - z.start_ns) / 1000.0, 0};
            if (z.has_stats) {
                cz.stats = static_cast<int32_t>(c.gpu_stats.size());
                std::array<uint64_t, 7> st{};
                for (int k = 0; k < kGpuStatCount; ++k) st[static_cast<size_t>(k)] = z.stats[k];
                c.gpu_stats.push_back(st);
            }
            t.zones.push_back(cz);
        }
    auto finish = [](CapTrack& t) {
        std::sort(t.zones.begin(), t.zones.end(), [](const CapZone& a, const CapZone& b) {
            return a.start_us != b.start_us ? a.start_us < b.start_us : a.dur_us > b.dur_us;
        });
        std::vector<double> open;
        for (CapZone& z : t.zones) {
            if (t.gpu) {   // GPU zones: depth from containment, as when read back
                while (!open.empty() && open.back() <= z.start_us + 1e-3) open.pop_back();
                z.depth = static_cast<uint32_t>(open.size());
                open.push_back(z.start_us + z.dur_us);
            }
            t.max_depth = std::max(t.max_depth, z.depth);
        }
    };
    std::vector<CapTrack> cpus;
    for (auto& [tid, t] : cpu) {
        auto it = names.find(tid);
        t.name = it != names.end() ? it->second : "thread " + std::to_string(tid);
        finish(t);
        cpus.push_back(std::move(t));
    }
    std::stable_sort(cpus.begin(), cpus.end(), [](const CapTrack& a, const CapTrack& b) {
        if ((a.name == "main") != (b.name == "main")) return a.name == "main";
        return natural_less(a.name, b.name);
    });
    for (auto& t : cpus) c.tracks.push_back(std::move(t));
    for (auto& [id, t] : gt) {
        t.name = id == 1 ? "GPU queue" : id == 2 ? "GPU render graph stages" : "GPU " + std::to_string(id);
        finish(t);
        c.tracks.push_back(std::move(t));
    }
    return c;
}

size_t frames_recorded() {
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    return r.ring.size();
}

size_t capacity() { return Recorder::get().cap; }

std::string last_written() {
    Recorder& r = Recorder::get();
    std::lock_guard<std::mutex> lk(r.m);
    return r.last_path;
}

}  // namespace gws::trace
