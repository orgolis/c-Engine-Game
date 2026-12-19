#include "profiler/gpumem.h"

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <cstdint>

namespace gws::gpumem {

Cmd g_cmd;

namespace {

struct Rec {
    uint64_t    bytes;
    uint32_t    heap;
    const char* site;
};

struct State {
    std::mutex m;
    std::unordered_map<uint64_t, Rec> live;
    std::unordered_map<const char*, SiteMem> sites;
    std::vector<Heap> heaps;
    int64_t live_bytes = 0, live_count = 0, live_device_local = 0, peak = 0;
    int64_t f_allocs = 0, f_frees = 0, f_alloc_bytes = 0;   // this frame so far
    uint64_t vma_used = 0, vma_blocks = 0;
    void (*poller)() = nullptr;
    FrameGpu last;
    std::atomic<bool> active{false};
};

State& st() {
    static State* s = new State;   // never destroyed: frees may come during exit
    return *s;
}

bool device_local(const State& s, uint32_t heap) {
    return heap < s.heaps.size() && s.heaps[heap].device_local;
}

uint64_t take(std::atomic<uint64_t>& c) { return c.exchange(0, std::memory_order_relaxed); }

}  // namespace

void on_alloc(uint64_t handle, uint64_t bytes, uint32_t heap, const char* site) {
    State& s = st();
    s.active.store(true, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(s.m);
    s.live[handle] = Rec{bytes, heap, site};
    SiteMem& sm = s.sites[site];
    sm.site = site;
    sm.live_bytes += int64_t(bytes);
    sm.live_count += 1;
    sm.allocs += 1;
    sm.alloc_bytes += int64_t(bytes);
    if (heap < 32) sm.heap_mask |= 1u << heap;
    s.live_bytes += int64_t(bytes);
    s.live_count += 1;
    if (device_local(s, heap)) s.live_device_local += int64_t(bytes);
    s.peak = std::max(s.peak, s.live_bytes);
    s.f_allocs += 1;
    s.f_alloc_bytes += int64_t(bytes);
}

void on_free(uint64_t handle) {
    if (handle == 0) return;
    State& s = st();
    std::lock_guard<std::mutex> lk(s.m);
    auto it = s.live.find(handle);
    if (it == s.live.end()) return;   // not seen allocated (made before the wrapper)
    const Rec r = it->second;
    s.live.erase(it);
    SiteMem& sm = s.sites[r.site];
    sm.live_bytes -= int64_t(r.bytes);
    sm.live_count -= 1;
    s.live_bytes -= int64_t(r.bytes);
    s.live_count -= 1;
    if (device_local(s, r.heap)) s.live_device_local -= int64_t(r.bytes);
    s.f_frees += 1;
}

void set_heaps(const Heap* heaps, uint32_t n) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.m);
    const bool first = s.heaps.size() != n;
    s.heaps.assign(heaps, heaps + n);
    if (first) {
        // Allocations made before the heaps were known: count them again.
        s.live_device_local = 0;
        for (const auto& [h, r] : s.live)
            if (device_local(s, r.heap)) s.live_device_local += int64_t(r.bytes);
    }
}

void set_vma(uint64_t used_bytes, uint64_t block_bytes) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.m);
    s.vma_used = used_bytes;
    s.vma_blocks = block_bytes;
}

void set_poller(void (*fn)()) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.m);
    s.poller = fn;
}

bool active() { return st().active.load(std::memory_order_relaxed); }

void end_frame() {
    State& s = st();
    void (*poll)() = nullptr;
    {
        std::lock_guard<std::mutex> lk(s.m);
        poll = s.poller;
    }
    if (poll) poll();   // outside the lock: it calls set_heaps / set_vma

    CmdFrame c;
    c.draws            = take(g_cmd.draws);
    c.draws_indexed    = take(g_cmd.draws_indexed);
    c.draws_indirect   = take(g_cmd.draws_indirect);
    c.dispatches       = take(g_cmd.dispatches);
    c.copies           = take(g_cmd.copies);
    c.copy_bytes       = take(g_cmd.copy_bytes);
    c.barriers         = take(g_cmd.barriers);
    c.barrier_items    = take(g_cmd.barrier_items);
    c.pipeline_binds   = take(g_cmd.pipeline_binds);
    c.descriptor_binds = take(g_cmd.descriptor_binds);
    c.push_constants   = take(g_cmd.push_constants);
    c.render_passes    = take(g_cmd.render_passes);
    c.clears           = take(g_cmd.clears);
    if (c.draws || c.draws_indexed || c.dispatches || c.copies || c.barriers || c.render_passes)
        s.active.store(true, std::memory_order_relaxed);

    std::lock_guard<std::mutex> lk(s.m);
    FrameGpu f;
    f.live_bytes = s.live_bytes;
    f.live_count = s.live_count;
    f.live_device_local = s.live_device_local;
    f.peak_bytes = s.peak;
    f.allocs = s.f_allocs;
    f.frees = s.f_frees;
    f.alloc_bytes = s.f_alloc_bytes;
    s.f_allocs = s.f_frees = s.f_alloc_bytes = 0;
    for (const Heap& h : s.heaps) {
        if (!h.device_local) continue;
        f.usage_device_local += h.usage;
        f.budget_device_local += h.budget;
    }
    f.budget_known = f.budget_device_local != 0;
    f.untracked = f.budget_known ? int64_t(f.usage_device_local) - f.live_device_local : 0;
    f.vma_used = s.vma_used;
    f.vma_blocks = s.vma_blocks;
    f.cmd = c;
    s.last = f;
}

FrameGpu last_frame() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.m);
    return s.last;
}

std::vector<SiteMem> sites() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.m);
    std::vector<SiteMem> out;
    out.reserve(s.sites.size());
    for (const auto& [k, v] : s.sites) out.push_back(v);
    return out;
}

std::vector<Heap> heaps() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.m);
    return s.heaps;
}

std::string live_report(size_t top) {
    std::vector<SiteMem> v = sites();
    v.erase(std::remove_if(v.begin(), v.end(), [](const SiteMem& m) { return m.live_count <= 0; }), v.end());
    std::sort(v.begin(), v.end(), [](const SiteMem& a, const SiteMem& b) { return a.live_bytes > b.live_bytes; });
    int64_t bytes = 0, count = 0;
    for (const SiteMem& m : v) { bytes += m.live_bytes; count += m.live_count; }
    char buf[256];
    std::snprintf(buf, sizeof buf, "%.2f MB in %lld allocations still live", double(bytes) / (1024.0 * 1024.0),
                  static_cast<long long>(count));
    std::string out = buf;
    for (size_t i = 0; i < v.size() && i < top; ++i) {
        // The site's file without its directories.
        const char* site = v[i].site;
        for (const char* p = site; *p; ++p)
            if (*p == '/' || *p == '\\') site = p + 1;
        std::snprintf(buf, sizeof buf, " | %s %.2f MB x%lld", site, double(v[i].live_bytes) / (1024.0 * 1024.0),
                      static_cast<long long>(v[i].live_count));
        out += buf;
    }
    return out;
}

}  // namespace gws::gpumem
