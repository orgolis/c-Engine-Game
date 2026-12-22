#include "profiler/memtrack.h"
#include "profiler/profiler.h"
#include "profiler/gpumem.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <cstdio>
#include <cstring>
#include <cstdint>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <psapi.h>
#else
#  include <unistd.h>
#endif

namespace gws::mem {
namespace {

// Zones by their tag pointer (string literals: stable), open addressing.
// Plain atomics in static storage: nothing here allocates. Only running
// totals are kept on the hot path (two atomic adds an allocation, two a
// free); live bytes, the frame's numbers and the peak are worked out from
// them at each frame's end.
struct Slot {
    std::atomic<const char*> zone{nullptr};
    std::atomic<int64_t> allocs{0}, alloc_bytes{0}, frees{0}, free_bytes{0};
    // At the last frame's end (end_frame only).
    int64_t prev_allocs = 0, prev_alloc_bytes = 0, prev_frees = 0;
    int64_t last_allocs = 0, last_alloc_bytes = 0, last_frees = 0;
};
constexpr size_t kSlots = 2048;
Slot g_slots[kSlots];
const char* const kOther = "(other zones)";

std::atomic<bool> g_active{false};
std::mutex        g_frame_m;   // end_frame against readers of the rolled numbers
FrameMem          g_last;
int64_t           g_peak = 0;

Slot& slot_for(const char* zone) {
    size_t h = (reinterpret_cast<uintptr_t>(zone) >> 3) * 0x9E3779B97F4A7C15ull >> 53;   // 11 bits
    for (size_t i = 0; i < 64; ++i) {
        Slot& s = g_slots[(h + i) & (kSlots - 1)];
        const char* cur = s.zone.load(std::memory_order_acquire);
        if (cur == zone) return s;
        if (cur == nullptr) {
            const char* expected = nullptr;
            if (s.zone.compare_exchange_strong(expected, zone, std::memory_order_acq_rel)) return s;
            if (expected == zone) return s;
        }
    }
    // Crowded: one shared slot (found the same way).
    return zone == kOther ? g_slots[0] : slot_for(kOther);
}

}  // namespace

void on_alloc(size_t bytes, const char* zone) {
    if (!g_active.load(std::memory_order_relaxed)) g_active.store(true, std::memory_order_relaxed);
    Slot& s = slot_for(zone);
    s.allocs.fetch_add(1, std::memory_order_relaxed);
    s.alloc_bytes.fetch_add(static_cast<int64_t>(bytes), std::memory_order_relaxed);
}

std::atomic<bool> g_site_watch{false};

namespace {
struct SiteSlot {
    std::atomic<uint32_t> state{0};   // 0 empty, 2 recorded, 3 recorded and freed
    uint64_t bytes = 0;
    uint16_t n = 0;
    void*    pc[kSiteDepth];
};
SiteSlot              g_site_slots[kSiteSlots];
char                  g_site_zone[128];
std::atomic<uint32_t> g_site_every{16}, g_site_count{0}, g_site_next{0}, g_site_parity{0};
}  // namespace

uint32_t record_site(size_t bytes, const char* zone) {
    if (!zone || std::strcmp(zone, g_site_zone) != 0) return 0;
    const uint32_t every = g_site_every.load(std::memory_order_relaxed);
    if (every > 1 && g_site_count.fetch_add(1, std::memory_order_relaxed) % every != 0) return 0;
    const uint32_t i = g_site_next.fetch_add(1, std::memory_order_relaxed);
    if (i >= kSiteSlots) return 0;
    SiteSlot& s = g_site_slots[i];
    s.bytes = bytes;
#if defined(_WIN32)
    s.n = RtlCaptureStackBackTrace(1, kSiteDepth, s.pc, nullptr);   // from the hook up; allocates nothing
#else
    s.n = 0;
#endif
    s.state.store(2, std::memory_order_release);
    return ((g_site_parity.load(std::memory_order_relaxed) & 1u) << 11) | (i + 1);
}

void site_freed(uint32_t tag) {
    const uint32_t i = (tag & 0x7FFu) - 1;
    if (i >= kSiteSlots || ((tag >> 11) & 1u) != (g_site_parity.load(std::memory_order_relaxed) & 1u)) return;
    uint32_t want = 2;
    g_site_slots[i].state.compare_exchange_strong(want, 3, std::memory_order_acq_rel);
}

bool site_watch_begin(const char* zone, uint32_t every) {
    if (g_site_watch.load() || !zone) return false;
    g_site_parity.fetch_add(1);   // frees of an earlier watch's blocks no longer count
    const uint32_t used = std::min(g_site_next.load(), kSiteSlots);
    for (uint32_t i = 0; i < used; ++i) g_site_slots[i].state.store(0);
    std::snprintf(g_site_zone, sizeof g_site_zone, "%s", zone);
    g_site_every.store(every ? every : 1);
    g_site_count.store(0);
    g_site_next.store(0);
    g_site_watch.store(true, std::memory_order_release);
    return true;
}

void site_watch_stop() { g_site_watch.store(false, std::memory_order_release); }

std::vector<SiteRecord> site_records() {
    std::vector<SiteRecord> out;
    const uint32_t used = std::min(g_site_next.load(), kSiteSlots);
    out.reserve(used);
    for (uint32_t i = 0; i < used; ++i) {
        const uint32_t st = g_site_slots[i].state.load(std::memory_order_acquire);
        if (st < 2) continue;
        SiteRecord r;
        r.bytes = g_site_slots[i].bytes;
        r.freed = st == 3;
        r.n = std::min<int>(g_site_slots[i].n, kSiteDepth);
        for (int k = 0; k < r.n; ++k) r.pc[k] = g_site_slots[i].pc[k];
        out.push_back(r);
    }
    return out;
}

void on_free(size_t bytes, const char* zone) {
    Slot& s = slot_for(zone);
    s.frees.fetch_add(1, std::memory_order_relaxed);
    s.free_bytes.fetch_add(static_cast<int64_t>(bytes), std::memory_order_relaxed);
}

bool active() { return g_active.load(std::memory_order_relaxed); }

void process_memory(uint64_t& private_bytes, uint64_t& working_set) {
    private_bytes = working_set = 0;
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        private_bytes = pmc.PrivateUsage;
        working_set   = pmc.WorkingSetSize;
    }
#else
    // /proc/self/statm: size resident shared text lib data dt (pages). Data
    // (heap + stacks) stands for private bytes.
    if (FILE* f = std::fopen("/proc/self/statm", "r")) {
        unsigned long long size = 0, res = 0, shared = 0, text = 0, lib = 0, data = 0;
        if (std::fscanf(f, "%llu %llu %llu %llu %llu %llu", &size, &res, &shared, &text, &lib, &data) == 6) {
            const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
            private_bytes = data * page;
            working_set   = res * page;
        }
        std::fclose(f);
    }
#endif
}

void end_frame() {
    gpumem::end_frame();   // the GPU side rolls with it (gpumem.h)
    FrameMem m;
    for (Slot& s : g_slots) {
        if (!s.zone.load(std::memory_order_relaxed)) continue;
        const int64_t a = s.allocs.load(std::memory_order_relaxed), ab = s.alloc_bytes.load(std::memory_order_relaxed);
        const int64_t f = s.frees.load(std::memory_order_relaxed), fb = s.free_bytes.load(std::memory_order_relaxed);
        std::lock_guard<std::mutex> lk(g_frame_m);
        s.last_allocs = a - s.prev_allocs;
        s.last_alloc_bytes = ab - s.prev_alloc_bytes;
        s.last_frees = f - s.prev_frees;
        s.prev_allocs = a; s.prev_alloc_bytes = ab; s.prev_frees = f;
        m.live_bytes += ab - fb;
        m.live_count += a - f;
        m.allocs += s.last_allocs;
        m.alloc_bytes += s.last_alloc_bytes;
        m.frees += s.last_frees;
    }
    // The process's view: every 4th frame (a few microseconds a read).
    static uint32_t n = 0;
    static uint64_t priv = 0, ws = 0;
    if ((n++ & 3u) == 0) process_memory(priv, ws);
    std::lock_guard<std::mutex> lk(g_frame_m);
    g_peak = std::max(g_peak, m.live_bytes);
    m.peak_bytes = g_peak;
    m.process_private = priv;
    m.process_working_set = ws;
    m.untracked = priv ? static_cast<int64_t>(priv) - (m.live_bytes + m.live_count * static_cast<int64_t>(kHeader)) : 0;
    g_last = m;
}

void init() {
    profile::Profiler::instance().set_frame_hook(&end_frame);
}

FrameMem last_frame() {
    std::lock_guard<std::mutex> lk(g_frame_m);
    return g_last;
}

std::vector<ZoneMem> zones() {
    std::vector<ZoneMem> out;
    std::lock_guard<std::mutex> lk(g_frame_m);
    for (const Slot& s : g_slots) {
        const char* z = s.zone.load(std::memory_order_relaxed);
        if (!z) continue;
        ZoneMem m;
        m.zone = z;
        const int64_t a = s.allocs.load(std::memory_order_relaxed), f = s.frees.load(std::memory_order_relaxed);
        m.live_bytes = s.alloc_bytes.load(std::memory_order_relaxed) - s.free_bytes.load(std::memory_order_relaxed);
        m.live_count = a - f;
        m.frame_alloc_bytes = s.last_alloc_bytes;
        m.frame_allocs = s.last_allocs;
        m.frame_frees = s.last_frees;
        m.total_allocs = a;
        out.push_back(m);
    }
    std::sort(out.begin(), out.end(), [](const ZoneMem& a, const ZoneMem& b) { return a.live_bytes > b.live_bytes; });
    return out;
}

std::string live_report(size_t top) {
    const auto zs = zones();
    std::string o;
    char b[256];
    int64_t live = 0, count = 0;
    for (const auto& z : zs) { live += z.live_bytes; count += z.live_count; }
    std::snprintf(b, sizeof b, "%.2f MB in %lld blocks still live", double(live) / (1024.0 * 1024.0),
                  static_cast<long long>(count));
    o += b;
    for (size_t i = 0; i < zs.size() && i < top; ++i) {
        if (zs[i].live_bytes <= 0) break;
        std::snprintf(b, sizeof b, " | %s %.2f MB x%lld", zs[i].zone, double(zs[i].live_bytes) / (1024.0 * 1024.0),
                      static_cast<long long>(zs[i].live_count));
        o += b;
    }
    return o;
}

}  // namespace gws::mem
