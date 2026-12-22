#pragma once

// ============================================================
// CPU memory tracking (engine tracking tool, phase T2)
// ============================================================
//
// Every C++ allocation (the global operator new / delete, all forms, replaced
// in memhook.cpp -- linked into the executables that want it): its size and
// the profiler zone it was made in (the innermost one open on that thread),
// so memory is charged to the pass that asked for it. A free is charged back
// to the zone that allocated, on whatever thread it happens.
//
// Per frame: allocations and frees (count, bytes), live heap, its peak; per
// zone: live bytes and count, this frame's allocations. Next to it the
// process's own view (private bytes, working set): the difference is memory
// this does not see -- malloc in C libraries, the driver, the OS -- shown as
// "untracked", not hidden.
//
// GWS_MEMTRACK=0 at startup: operator new is plain malloc (no header, no
// counting). The hook's own bookkeeping never calls operator new.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gws::mem {

/// The hook calls these (memhook.cpp). Not for other callers.
void on_alloc(size_t bytes, const char* zone);
void on_free(size_t bytes, const char* zone);

/// The hook is linked in and counting.
bool active();
/// Header bytes the hook adds to each allocation.
constexpr size_t kHeader = 16;

struct ZoneMem {
    const char* zone = "";
    int64_t live_bytes = 0, live_count = 0;
    int64_t frame_alloc_bytes = 0, frame_allocs = 0, frame_frees = 0;
    int64_t total_allocs = 0;
};

struct FrameMem {
    int64_t live_bytes = 0, live_count = 0, peak_bytes = 0;
    int64_t allocs = 0, frees = 0, alloc_bytes = 0, free_bytes = 0;   // this frame
    uint64_t process_private = 0, process_working_set = 0;            // 0: not known
    /// The process's private bytes less what the hook sees live (with its
    /// headers): C allocations, driver, OS. 0 when the process is not known.
    int64_t untracked = 0;
};

/// Roll the frame's counters (the profiler calls it at each frame's end once
/// init() ran) and read the process's memory.
void end_frame();
/// Hook end_frame into the profiler. Called by gws::trace::init_from_env.
void init();
/// The last completed frame.
FrameMem last_frame();
/// Every zone seen, live bytes first (the last frame's allocation counts).
std::vector<ZoneMem> zones();
/// The process's memory now (private bytes, working set; 0 when unknown).
void process_memory(uint64_t& private_bytes, uint64_t& working_set);
/// "live at exit" lines: the zones still holding memory, largest first.
std::string live_report(size_t top = 15);

// ---- allocation sites (memwatch.h's find_alloc_sites) ----------------------
// While a watch runs, the hook records the call stack of one allocation in N
// made in the watched zone into fixed slots (nothing allocated), and puts the
// slot's tag in the block's header, so its free is seen too.
constexpr int      kSizeBits  = 36;   // the header: size in the low bits, then the tag, then the mark
constexpr uint32_t kSiteSlots = 2047; // tags: 11 bits of slot + 1 of which watch
constexpr int      kSiteDepth = 32;
extern std::atomic<bool> g_site_watch;
/// The hook, while g_site_watch: the tag (0: not recorded).
uint32_t record_site(size_t bytes, const char* zone);
/// The hook, freeing a block with a tag.
void site_freed(uint32_t tag);
struct SiteRecord {
    uint64_t bytes = 0;
    bool     freed = false;
    int      n = 0;
    void*    pc[kSiteDepth] = {};
};
/// Start recording one allocation in `every` in `zone` (false if one runs).
bool site_watch_begin(const char* zone, uint32_t every);
/// Stop recording (frees of the recorded blocks are still seen).
void site_watch_stop();
/// The recorded allocations, and whether each was freed since.
std::vector<SiteRecord> site_records();

}  // namespace gws::mem
