#pragma once

// ============================================================
// GPU memory and command counting (engine tracking tool, phase T3)
// ============================================================
//
// The bookkeeping, free of Vulkan: the renderer feeds it (gws_vk_track.h,
// force-included into the Vulkan code, routes every vkAllocateMemory /
// vkFreeMemory here with the file:line that asked, VMA's own device memory
// arrives through its callbacks, and the vkCmd* calls bump the counters).
//
// Per frame: device memory live (all of it, and on device-local heaps), this
// frame's allocations and frees, VMA's used bytes against its blocks, the
// driver's own usage and budget per heap (VK_EXT_memory_budget) -- the
// difference to what is tracked is "untracked" (swapchain, driver internals,
// anything allocated past the wrapper) -- and the frame's commands: draws,
// dispatches, copies and their bytes, barriers, binds, render passes.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gws::gpumem {

// ---- commands (bumped from the recording threads; rolled each frame) ------
struct Cmd {
    std::atomic<uint64_t> draws{0}, draws_indexed{0}, draws_indirect{0};
    std::atomic<uint64_t> dispatches{0};
    std::atomic<uint64_t> copies{0}, copy_bytes{0};   // bytes: buffer copies, updates, fills
    std::atomic<uint64_t> barriers{0}, barrier_items{0};
    std::atomic<uint64_t> pipeline_binds{0}, descriptor_binds{0}, push_constants{0};
    std::atomic<uint64_t> render_passes{0}, clears{0};
};
extern Cmd g_cmd;

inline void bump(std::atomic<uint64_t>& c, uint64_t n = 1) { c.fetch_add(n, std::memory_order_relaxed); }

struct CmdFrame {
    uint64_t draws = 0, draws_indexed = 0, draws_indirect = 0, dispatches = 0;
    uint64_t copies = 0, copy_bytes = 0, barriers = 0, barrier_items = 0;
    uint64_t pipeline_binds = 0, descriptor_binds = 0, push_constants = 0;
    uint64_t render_passes = 0, clears = 0;
};

// ---- device memory ---------------------------------------------------------
/// What a piece of memory is for. One part of a block of VMA has a kind of its own.
enum class Kind : uint8_t {
    Vertices, Indices,       // of models
    RayTracing, RayScratch,  // the structures rays walk; the room for building them and what goes into them
    Textures, Terrain, Plants,
    Targets,                 // what the passes draw into, and their own small buffers
    Written,                 // written by the CPU: every frame's numbers, uploads
    Other,
    Count,
};
const char* kind_name(Kind k);

/// Memory taken on this thread while it stands is of this kind, whatever it looks like (the
/// meshes of the ground are vertices and indices too).
class KindScope {
public:
    explicit KindScope(Kind k);
    ~KindScope();
    KindScope(const KindScope&) = delete;
    KindScope& operator=(const KindScope&) = delete;
private:
    Kind before_;
};
/// The kind a KindScope on this thread says; Count without one.
Kind scoped_kind();

/// Memory taken on this thread while it stands is listed under this place ("file.cpp:123",
/// kept by pointer for good), although it lies in one of VMA's blocks.
class SiteScope {
public:
    explicit SiteScope(const char* site);
    ~SiteScope();
    SiteScope(const SiteScope&) = delete;
    SiteScope& operator=(const SiteScope&) = delete;
private:
    const char* before_;
};
/// The place a SiteScope on this thread says; null without one.
const char* scoped_site();

struct KindMem {
    int64_t card = 0, host = 0;   // bytes on the graphics card's own heaps, and in main memory
    int64_t count = 0;
    int64_t bytes() const { return card + host; }
};

/// A device memory allocation (handle as an integer), its heap, and who made
/// it (a string literal kept by pointer: "file.cpp:123", "VMA block").
/// `kind` Count: a block of VMA, whose parts say what they are for with on_part.
void on_alloc(uint64_t handle, uint64_t bytes, uint32_t heap, const char* site, Kind kind = Kind::Other);
void on_free(uint64_t handle);
/// A part of a VMA block taken (or, with `taken` false, given back). `site`: who asked, if known.
void on_part(Kind kind, uint64_t bytes, bool on_card, bool taken, const char* site = nullptr);

struct Heap {
    uint64_t size = 0;
    bool     device_local = false;
    uint64_t usage = 0, budget = 0;   // the driver's (0 = not known)
};
/// The heaps (sizes and flags once; usage and budget when polled).
void set_heaps(const Heap* heaps, uint32_t n);
/// VMA: bytes its allocations use, and the bytes of its blocks.
void set_vma(uint64_t used_bytes, uint64_t block_bytes);
/// Run at the start of each end_frame (the renderer polls the driver there).
void set_poller(void (*fn)());

struct SiteMem {
    const char* site = "";
    int64_t live_bytes = 0, live_count = 0;
    int64_t allocs = 0, alloc_bytes = 0;   // since start
    uint32_t heap_mask = 0;
    bool     part = false;   // lies in blocks of VMA, which have a row of their own: not to be added up with it
};

struct FrameGpu {
    int64_t  live_bytes = 0, live_count = 0, live_device_local = 0;
    int64_t  peak_bytes = 0;
    int64_t  allocs = 0, frees = 0, alloc_bytes = 0;   // this frame
    uint64_t usage_device_local = 0, budget_device_local = 0;
    int64_t  untracked = 0;              // usage on device-local heaps less tracked there
    bool     budget_known = false;
    uint64_t vma_used = 0, vma_blocks = 0;
    KindMem  kinds[size_t(Kind::Count)];
    KindMem  unused;                     // in VMA's blocks, taken by nothing. All kinds and this: live_bytes
    CmdFrame cmd;
};

/// Anything seen yet (an allocation or a command).
bool active();
/// Roll the frame: commands and this frame's allocations (memtrack's frame hook).
void end_frame();
FrameGpu last_frame();
std::vector<SiteMem> sites();
std::vector<Heap> heaps();
/// "X MB in N allocations still live | site MB xN | ..." (largest first).
std::string live_report(size_t top = 15);
/// What the memory is for now, largest first, and the driver's use and budget:
/// "vertices X MB | textures Y MB (Z in main memory) | ... | driver: A of B MB".
std::string kinds_report();

}  // namespace gws::gpumem
