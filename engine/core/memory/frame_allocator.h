#pragma once

#include "arena_allocator.h"
#include "alloc_worker.h"

#include <algorithm>
#include <memory>
#include <vector>
#include <cstdint>

namespace gws::memory {

// ====================
// Frame Allocator (double-buffered, per-worker)  (Pillar A1 / Stage 0.1)
// ====================
//
// Per-frame transient arena that is reset once per frame and DOUBLE-
// BUFFERED (two arenas ping-pong), so frame N's results survive into frame
// N+1's first reads.
//
// THREAD-SAFE BY PARTITIONING: it holds one double-buffered arena PER
// WORKER. allocate() routes to the calling thread's worker arena (via
// gws::memory::alloc_worker_index(), set by the job system), so concurrent
// allocations from different workers never contend and need no lock.
// begin_frame() is called once by the main thread at the top of the frame
// (no jobs running) and flips every worker's buffers.
//
// A buffer starts empty. The first allocation of a worker makes a block, and one that does not
// fit makes a larger one beside it. At the next reset they become one block as large as all of
// them, so after a frame or two there is one again. It never says no for want of room.
//
//   FrameAllocator g_frame(64*1024, js.worker_count());
//   // top of loop (main thread):  g_frame.begin_frame();
//   // in any job on any worker:    T* p = g_frame.alloc_array<T>(n);

class FrameAllocator {
public:
    /// `first_block`: the least a worker's buffer takes once it is used.
    explicit FrameAllocator(size_t first_block = 64u * 1024u, uint32_t num_workers = 1)
        : first_block_(first_block), slots_(num_workers == 0 ? 1 : num_workers) {}

    FrameAllocator(const FrameAllocator&)            = delete;
    FrameAllocator& operator=(const FrameAllocator&) = delete;

    // Main thread only, top of frame: flip + reset every worker's buffer.
    void begin_frame() {
        for (Slot& s : slots_) {
            s.now ^= 1;
            s.buffer[s.now].reset();
        }
        ++frame_;
    }

    void* allocate(size_t size, size_t alignment = 16) {
        Slot& s = slot();
        return s.buffer[s.now].allocate(size, alignment, first_block_);
    }
    void* allocate(size_t size, size_t alignment, AllocationTag /*tag*/) { return allocate(size, alignment); }
    template <typename T>
    T* alloc_array(size_t count) {
        return static_cast<T*>(allocate(sizeof(T) * count, alignof(T)));
    }

    uint64_t        frame() const { return frame_; }
    uint32_t        worker_count() const { return static_cast<uint32_t>(slots_.size()); }

    // What is used of this frame's buffers, of all workers.
    size_t total_used() const {
        size_t n = 0;
        for (const Slot& s : slots_) n += s.buffer[s.now].used();
        return n;
    }
    // What all buffers of all workers take.
    size_t total_reserved() const {
        size_t n = 0;
        for (const Slot& s : slots_) n += s.buffer[0].reserved() + s.buffer[1].reserved();
        return n;
    }

private:
    struct Buffer {
        std::vector<std::unique_ptr<ArenaAllocator>> blocks;   // the last one is being filled

        void* allocate(size_t size, size_t alignment, size_t first) {
            if (!blocks.empty())
                if (void* p = blocks.back()->allocate(size, alignment)) return p;
            blocks.push_back(std::make_unique<ArenaAllocator>(std::max({first, 2 * reserved(), size + alignment})));
            return blocks.back()->allocate(size, alignment);
        }
        void reset() {
            if (blocks.size() > 1) {
                const size_t all = reserved();
                blocks.clear();
                blocks.push_back(std::make_unique<ArenaAllocator>(all));
            } else if (!blocks.empty()) {
                blocks.front()->reset();
            }
        }
        size_t used() const     { size_t n = 0; for (const auto& b : blocks) n += b->used();     return n; }
        size_t reserved() const { size_t n = 0; for (const auto& b : blocks) n += b->capacity(); return n; }
    };
    struct Slot {
        Buffer   buffer[2];
        uint32_t now = 0;
    };
    Slot& slot() {
        uint32_t i = alloc_worker_index();
        if (i >= slots_.size()) i = 0;  // out-of-range guard
        return slots_[i];
    }

    size_t            first_block_;
    std::vector<Slot> slots_;
    uint64_t          frame_ = 0;
};

}  // namespace gws::memory
