// ============================================================================
// gpu_zones.cpp — see gpu_zones.h.
// ============================================================================

#include "gpu_zones.h"
#ifndef GWS_ZONES_NO_VULKAN
#include "gpu_checkpoints.h"
#endif

#ifndef GWS_ZONES_NO_VULKAN
#include "gpu_profiler.h"
#include "profiler/profiler.h"
#include "profiler/trace.h"
#include "profiler/live_switches.h"
#include <spdlog/spdlog.h>
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <time.h>
#endif
#endif

#include <algorithm>
#include <cstdint>

namespace engine::vulkan {

// ---------------------------------------------------------------------------
// ZoneRegistry
// ---------------------------------------------------------------------------

uint32_t ZoneRegistry::index_of(const std::string& name) {
    const auto it = index_.find(name);
    if (it != index_.end()) return it->second;
    // Refuse rather than wrap: two zones sharing a slot would report one as the
    // other, which is a confident wrong number -- the precise failure this
    // system replaced.
    if (names_.size() >= kMaxZones) return kInvalid;

    const uint32_t idx = static_cast<uint32_t>(names_.size());
    names_.push_back(name);
    index_.emplace(name, idx);
    ran_.push_back(false);
    return idx;
}

uint32_t ZoneRegistry::find(const std::string& name) const {
    const auto it = index_.find(name);
    return it == index_.end() ? kInvalid : it->second;
}

void ZoneRegistry::begin_frame() {
    // Names and slots persist; only liveness resets. A zone that is not
    // dispatched this frame must report absence, not its last value.
    std::fill(ran_.begin(), ran_.end(), false);
}

void ZoneRegistry::mark_ran(uint32_t index) {
    if (index >= ran_.size()) return;
    ran_[index] = true;
}

bool ZoneRegistry::ran(uint32_t index) const {
    return index < ran_.size() && ran_[index];
}

uint32_t ZoneRegistry::ran_count() const {
    uint32_t n = 0;
    for (bool b : ran_) if (b) ++n;
    return n;
}

#ifndef GWS_ZONES_NO_VULKAN
// ---------------------------------------------------------------------------
// GpuZones
// ---------------------------------------------------------------------------

// ---- PassStats ---------------------------------------------------------------

bool PassStats::s_open_ = false;

bool PassStats::init(VkDevice device, bool feature_enabled, uint32_t slots, uint32_t rings) {
    if (!feature_enabled || device == VK_NULL_HANDLE || slots == 0 || rings == 0) return false;
    VkQueryPoolCreateInfo qp{};
    qp.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qp.queryType  = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    qp.queryCount = slots * rings;
    // Vulkan returns them in bit order: the order of kGpuStatNames.
    qp.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT |
                            VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT |
                            VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
                            VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT |
                            VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT |
                            VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT |
                            VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;
    if (vkCreateQueryPool(device, &qp, nullptr, &pool_) != VK_SUCCESS) { pool_ = VK_NULL_HANDLE; return false; }
    slots_ = slots; rings_ = rings;
    counted_.assign(static_cast<size_t>(slots) * rings, 0);
    return true;
}

void PassStats::shutdown(VkDevice device) {
    if (pool_ != VK_NULL_HANDLE) vkDestroyQueryPool(device, pool_, nullptr);
    pool_ = VK_NULL_HANDLE;
}

void PassStats::begin_frame(VkCommandBuffer cmd, uint32_t ring, bool on) {
    if (open_ != ~0u) { s_open_ = false; open_ = ~0u; }   // a frame left one open: never ended in Vulkan's eyes either
    ring_ = ring % (rings_ ? rings_ : 1);
    on_   = on && pool_ != VK_NULL_HANDLE && cmd != VK_NULL_HANDLE;
    if (pool_ == VK_NULL_HANDLE) return;
    // Only this ring's slots are forgotten; another ring may still be read.
    std::fill(counted_.begin() + static_cast<std::ptrdiff_t>(ring_ * slots_),
              counted_.begin() + static_cast<std::ptrdiff_t>((ring_ + 1) * slots_), uint8_t{0});
    if (on_) vkCmdResetQueryPool(cmd, pool_, ring_ * slots_, slots_);
}

bool PassStats::begin(VkCommandBuffer cmd, uint32_t slot) {
    if (!on_ || s_open_ || slot >= slots_ || cmd == VK_NULL_HANDLE) return false;
    vkCmdBeginQuery(cmd, pool_, ring_ * slots_ + slot, 0);
    s_open_ = true;
    open_   = slot;
    return true;
}

void PassStats::end(VkCommandBuffer cmd) {
    if (open_ == ~0u) return;
    vkCmdEndQuery(cmd, pool_, ring_ * slots_ + open_);
    counted_[static_cast<size_t>(ring_) * slots_ + open_] = 1;
    s_open_ = false;
    open_   = ~0u;
}

bool PassStats::read(VkDevice device, uint32_t ring, uint32_t slot, Values& out) const {
    if (pool_ == VK_NULL_HANDLE || ring >= rings_ || slot >= slots_) return false;
    if (!counted_[static_cast<size_t>(ring) * slots_ + slot]) return false;
    return vkGetQueryPoolResults(device, pool_, ring * slots_ + slot, 1, sizeof(Values), out, sizeof(Values),
                                 VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
}

// ---- GpuZones ------------------------------------------------------------------

bool GpuZones::init(VkPhysicalDevice phys, VkDevice device, uint32_t graphics_queue_family) {
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(phys, &props);
    period_ns_ = static_cast<double>(props.limits.timestampPeriod);

    uint32_t qf_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &qf_count, nullptr);
    std::vector<VkQueueFamilyProperties> qfs(qf_count);
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &qf_count, qfs.data());

    const bool valid_bits = graphics_queue_family < qfs.size() &&
                            qfs[graphics_queue_family].timestampValidBits > 0;
    if (valid_bits && qfs[graphics_queue_family].timestampValidBits < 64)
        ts_mask_ = (1ull << qfs[graphics_queue_family].timestampValidBits) - 1ull;
    supported_ = (period_ns_ > 0.0) && valid_bits;
    if (!supported_) {
        spdlog::warn("[gpu-zones] device reports no usable timestamps - GPU profiling disabled");
        return false;
    }

    VkQueryPoolCreateInfo qp{};
    qp.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qp.queryType  = VK_QUERY_TYPE_TIMESTAMP;
    qp.queryCount = ZoneRegistry::kMaxZones * 2 * kRings;
    if (vkCreateQueryPool(device, &qp, nullptr, &pool_) != VK_SUCCESS) {
        spdlog::warn("[gpu-zones] failed to create the timestamp query pool");
        supported_ = false;
        return false;
    }
    spdlog::info("[gpu-zones] ready: up to {} zones, {} frames deep, {:.1f} ns/tick",
                 ZoneRegistry::kMaxZones, kRings, period_ns_);
    return true;
}

void GpuZones::enable_stats(VkDevice device, bool feature_enabled) {
    if (!supported_) return;
    if (stats_.init(device, feature_enabled, ZoneRegistry::kMaxZones, kRings))
        spdlog::info("[gpu-zones] pipeline statistics available (GWS_GPU_STATS=1 counts each pass's work)");
}

void GpuZones::shutdown(VkDevice device) {
    stats_.shutdown(device);
    if (pool_ != VK_NULL_HANDLE) {
        vkDestroyQueryPool(device, pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
    }
    supported_ = false;
}

void GpuZones::enable_calibration(VkDevice device, bool extension_enabled) {
    if (!extension_enabled || device == VK_NULL_HANDLE) return;
    get_calibrated_ = reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(
        vkGetDeviceProcAddr(device, "vkGetCalibratedTimestampsKHR"));
    if (!get_calibrated_)
        get_calibrated_ = reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(
            vkGetDeviceProcAddr(device, "vkGetCalibratedTimestampsEXT"));
    cal_device_ = device;
    calibrate();
    spdlog::info("[gpu-zones] GPU clock {} the CPU's", calibrated_ ? "calibrated against" : "could not be calibrated against");
}

// One GPU tick count and the CPU's steady clock at the same moment: the
// driver reads the GPU and the OS clock together; the OS clock is then put on
// the profiler's clock (now_ns) by reading both here, back to back.
void GpuZones::calibrate() {
    if (!get_calibrated_ || cal_device_ == VK_NULL_HANDLE) return;
    VkCalibratedTimestampInfoKHR info[2]{};
    info[0].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
    info[0].timeDomain = VK_TIME_DOMAIN_DEVICE_KHR;
    info[1].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
#if defined(_WIN32)
    info[1].timeDomain = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR;
#else
    info[1].timeDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
#endif
    uint64_t ts[2] = {0, 0}, deviation = 0;
    if (get_calibrated_(cal_device_, 2, info, ts, &deviation) != VK_SUCCESS) { calibrated_ = false; return; }
    const uint64_t mine_ns = gws::profile::now_ns();
#if defined(_WIN32)
    LARGE_INTEGER pc{}, freq{};
    QueryPerformanceCounter(&pc);
    QueryPerformanceFrequency(&freq);
    const double host_ns_ago = double(static_cast<int64_t>(pc.QuadPart) - static_cast<int64_t>(ts[1])) * 1.0e9 /
                               double(freq.QuadPart);
#else
    timespec tsp{};
    clock_gettime(CLOCK_MONOTONIC, &tsp);
    const double host_ns_ago = double(int64_t(tsp.tv_sec) * 1000000000ll + tsp.tv_nsec - static_cast<int64_t>(ts[1]));
#endif
    cal_gpu_ticks_ = ts[0];
    cal_cpu_ns_    = mine_ns - static_cast<uint64_t>(std::max(0.0, host_ns_ago));
    calibrated_    = true;
}

void GpuZones::begin_frame(VkCommandBuffer cmd, uint64_t frame_index) {
    zones_.begin_frame();
    open_zone_ = ZoneRegistry::kInvalid;
    if (!supported_ || cmd == VK_NULL_HANDLE) return;

    frame_index_ = frame_index;
    write_ring_  = static_cast<uint32_t>(frame_index % kRings);
    ring_cpu_ns_[write_ring_] = gws::profile::now_ns();
    // Every frame while tracing: the GPU clock and the CPU's drift apart by some ppm.
    if (get_calibrated_ && gws::trace::enabled()) calibrate();

    // Reset the whole ring, not just the zones used last frame: a slot left
    // unreset from an older frame would return a stale result that looks valid.
    vkCmdResetQueryPool(cmd, pool_,
                        write_ring_ * ZoneRegistry::kMaxZones * 2,
                        ZoneRegistry::kMaxZones * 2);
    ring_written_[write_ring_] = true;
    for (uint32_t i = 0; i < ZoneRegistry::kMaxZones; ++i) ran_in_ring_[write_ring_][i] = false;
    stats_.begin_frame(cmd, write_ring_, ::gws::live::on(::gws::live::GpuStats));
    stats_open_ = false;
}

void GpuZones::begin_zone(VkCommandBuffer cmd, const std::string& name, bool count) {
    if (!supported_ || cmd == VK_NULL_HANDLE) return;
    if (open_zone_ != ZoneRegistry::kInvalid) {
        // Overlapping zones would write two begins before an end and silently
        // mis-attribute both. Say so rather than produce a plausible number.
        spdlog::warn("[gpu-zones] '{}' opened while '{}' is still open - ignored",
                     name, zones_.name_at(open_zone_));
        return;
    }
    const uint32_t idx = zones_.index_of(name);
    if (idx == ZoneRegistry::kInvalid) {
        spdlog::warn("[gpu-zones] zone table full ({}) - '{}' is not being timed",
                     ZoneRegistry::kMaxZones, name);
        return;
    }
    open_zone_ = idx;
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        pool_, begin_slot(idx, write_ring_));
    stats_open_ = count && stats_.begin(cmd, idx);
    if (gws::gpu_ckpt::enabled()) gws::gpu_ckpt::mark(cmd, gws::gpu_ckpt::intern(name));
}

void GpuZones::end_zone(VkCommandBuffer cmd) {
    if (!supported_ || cmd == VK_NULL_HANDLE) return;
    if (open_zone_ == ZoneRegistry::kInvalid) return;   // unbalanced end; ignore
    if (stats_open_) { stats_.end(cmd); stats_open_ = false; }
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                        pool_, end_slot(open_zone_, write_ring_));
    if (gws::gpu_ckpt::enabled()) gws::gpu_ckpt::mark(cmd, gws::gpu_ckpt::intern(zones_.name_at(open_zone_) + " (done)"));
    zones_.mark_ran(open_zone_);
    ran_in_ring_[write_ring_][open_zone_] = true;
    open_zone_ = ZoneRegistry::kInvalid;
}

void GpuZones::end_frame(VkDevice device) {
    if (!supported_ || pool_ == VK_NULL_HANDLE) return;
    if (open_zone_ != ZoneRegistry::kInvalid) {
        spdlog::warn("[gpu-zones] frame ended with '{}' still open",
                     zones_.name_at(open_zone_));
        open_zone_ = ZoneRegistry::kInvalid;
    }

    // Probe from the NEWEST ring backwards for one whose results are actually
    // available. Which frame the caller's fence belongs to depends on how many
    // frames the app keeps in flight, which this class does not know; guessing
    // wrong means always reading a ring that is still executing and therefore
    // never reporting anything at all. A handful of non-blocking queries is
    // correct for any frames-in-flight count up to kRings.
    // Start ONE ring back. end_frame() runs before this frame's command buffer
    // is submitted, so the ring it is writing has had its reset recorded but
    // not executed: probing it read queries that were never reset (the first
    // frames: VUID-vkGetQueryPoolResults-None-09401) or, later, results left
    // there kRings frames ago -- which succeeded, and reported stale timings
    // as the newest.
    // Each in-flight ring (but this frame's): complete when every zone that
    // ran in it is back -- not only the first: a ring whose early zones are
    // done while the GPU still runs that frame's later ones would drop those.
    bool complete[kRings] = {};
    for (uint32_t back = 1; back < kRings; ++back) {
        const uint32_t ring = (write_ring_ + kRings - back) % kRings;
        if (!ring_written_[ring]) continue;
        bool any = false, all = true;
        for (uint32_t z = 0; z < zones_.count() && all; ++z) {
            if (!ran_in_ring_[ring][z]) continue;
            any = true;
            uint64_t probe[2] = {0, 0};
            all = vkGetQueryPoolResults(device, pool_, begin_slot(z, ring), 2,
                                        sizeof(probe), probe, sizeof(uint64_t),
                                        VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
        }
        complete[ring] = any && all;
    }
    // The trace: every complete ring not traced yet, oldest first. Taking only
    // the newest skipped a frame whenever the next frame found no newer one.
    if (gws::trace::enabled())
        for (uint32_t back = kRings - 1; back >= 1; --back) {
            const uint32_t ring = (write_ring_ + kRings - back) % kRings;
            if (complete[ring] && ring_cpu_ns_[ring] > last_traced_ring_ns_) {
                trace_ring(device, ring);
                last_traced_ring_ns_ = ring_cpu_ns_[ring];
            }
        }
    // The panel: the newest complete ring.
    uint32_t read_ring = write_ring_;
    bool     found     = false;
    for (uint32_t back = 1; back < kRings && !found; ++back) {
        const uint32_t ring = (write_ring_ + kRings - back) % kRings;
        if (complete[ring]) { read_ring = ring; found = true; }
    }
    if (!found) return;   // nothing complete yet; leave the last frame's numbers up

    std::vector<std::pair<std::string, float>> out;
    out.reserve(zones_.count());
    for (uint32_t z = 0; z < zones_.count(); ++z) {
        // Did not run in that frame: report 0. This is the whole point -- an
        // effect the user just switched off must stop showing a cost.
        if (!ran_in_ring_[read_ring][z]) {
            last_ms_[z] = 0.0f;
            out.emplace_back(zones_.name_at(z), 0.0f);
            continue;
        }
        uint64_t ts[2] = {0, 0};
        const VkResult vr = vkGetQueryPoolResults(
            device, pool_, begin_slot(z, read_ring), 2,
            sizeof(ts), ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
        if (vr == VK_SUCCESS && ts[1] > ts[0]) {
            const double ns = static_cast<double>(ts[1] - ts[0]) * period_ns_;
            last_ms_[z] = static_cast<float>(ns / 1.0e6);
        }
        // Ran but the result is not back: keep the previous value rather than
        // flickering to zero.
        out.emplace_back(zones_.name_at(z), last_ms_[z]);
    }

    // Additive. This was submit_frame(), which zeroes every pass absent from
    // its argument -- i.e. all five render-graph stages, which the graph had
    // reported moments earlier. The graph was moved to submit_partial() in F2
    // so it would stop clobbering these compute zones; this call was never
    // moved, so the clobbering simply ran the other way. The cost: the GPU
    // table and the [health] total reported ~6 ms while the lighting stage
    // alone took 23 ms, and the frame's real bottleneck read as 0.00.
    //
    // Zones that did not run are already in `out` as an explicit 0, so the
    // additive call loses nothing: "this pass stopped" is still reported, by
    // the only producer that knows it.
    GPUProfiler::instance().submit_partial(out);
}

void GpuZones::trace_ring(VkDevice device, uint32_t ring) {
    std::vector<gws::trace::GpuEvent> traced;
    uint64_t first_tick = ~0ull;
    for (uint32_t z = 0; z < zones_.count(); ++z) {
        if (!ran_in_ring_[ring][z]) continue;
        uint64_t ts[2] = {0, 0};
        if (vkGetQueryPoolResults(device, pool_, begin_slot(z, ring), 2, sizeof(ts), ts, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ts[1] > ts[0]) {
            gws::trace::GpuEvent ev{zones_.name_at(z), ts[0], ts[1]};   // ticks for now
            ev.has_stats = stats_.read(device, ring, z, ev.stats);
            traced.push_back(std::move(ev));
            first_tick = std::min(first_tick, ts[0]);
        }
    }
    if (traced.empty()) return;
    auto to_ns = [&](uint64_t tick) -> uint64_t {
        if (calibrated_) {
            // Ticks since the calibration, signed (a zone can predate it),
            // within the queue's valid timestamp bits.
            const uint64_t raw = (tick - cal_gpu_ticks_) & ts_mask_;
            int64_t d = static_cast<int64_t>(raw);
            if (ts_mask_ != ~0ull && raw > (ts_mask_ >> 1)) d -= static_cast<int64_t>(ts_mask_ + 1ull);
            return cal_cpu_ns_ + static_cast<uint64_t>(static_cast<double>(d) * period_ns_);
        }
        return ring_cpu_ns_[ring] + static_cast<uint64_t>(static_cast<double>(tick - first_tick) * period_ns_);
    };
    for (gws::trace::GpuEvent& e : traced) {
        e.start_ns = to_ns(e.start_ns);
        e.end_ns   = to_ns(e.end_ns);
    }
    gws::trace::gpu_frame(std::move(traced), calibrated_);
}

void GpuZones::trace_ticks(std::vector<gws::trace::GpuEvent> events, uint32_t track) {
    if (!calibrated_ || events.empty() || !gws::trace::enabled()) return;
    auto to_ns = [&](uint64_t tick) -> uint64_t {
        const uint64_t raw = (tick - cal_gpu_ticks_) & ts_mask_;
        int64_t d = static_cast<int64_t>(raw);
        if (ts_mask_ != ~0ull && raw > (ts_mask_ >> 1)) d -= static_cast<int64_t>(ts_mask_ + 1ull);
        return cal_cpu_ns_ + static_cast<uint64_t>(static_cast<double>(d) * period_ns_);
    };
    for (gws::trace::GpuEvent& e : events) {
        e.start_ns = to_ns(e.start_ns);
        e.end_ns   = to_ns(e.end_ns);
        e.track    = track;
    }
    gws::trace::gpu_frame(std::move(events), true);
}
#endif  // !GWS_ZONES_NO_VULKAN

}  // namespace engine::vulkan
