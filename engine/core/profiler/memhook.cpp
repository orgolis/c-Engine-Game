// The global operator new / delete, replaced (memtrack.h). Linked into an
// executable as an object (gws_memhook), never from a static library: a
// library member defining operator new is only pulled in if nothing else
// defined it first, which would make tracking depend on link order.
//
// Each block carries a 16-byte header just before the pointer handed out:
// its size, and the zone it was made in, with a mark in the size's top bits.
// A delete charges the free to that zone. Over-aligned blocks put the header
// at the end of a padding of `align` bytes. The mode (counting or plain
// malloc) is fixed by the first allocation: GWS_MEMTRACK=0 is plain malloc,
// and so is a process with the C++ runtime as a DLL (link it statically).

#include "profiler/memtrack.h"
#include "profiler/profiler.h"

#include <cstdlib>
#include <new>
#include <cstdint>
#if defined(_WIN32)
#  include <malloc.h>
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace {

constexpr uint64_t kMark     = 0xA11Cull << 48;
constexpr uint64_t kMarkMask = 0xFFFFull << 48;
// Below the mark: the size (36 bits, 64 GB) and an allocation-site tag (12).
constexpr uint64_t kSizeMask = (1ull << gws::mem::kSizeBits) - 1;
constexpr size_t   kHdr      = gws::mem::kHeader;

struct Header {
    uint64_t    size_mark;   // size | kMark
    const char* zone;
};
static_assert(sizeof(Header) == kHdr, "the header is 16 bytes");

// -1 undecided, 0 plain, 1 counting. Plain data: set by the first call.
int g_mode = -1;

inline bool counting() {
    if (g_mode < 0) {
        const char* v = std::getenv("GWS_MEMTRACK");   // no allocation
        g_mode = (v && v[0] == '0') ? 0 : 1;
#if defined(_WIN32)
        // A C++ runtime loaded as a DLL keeps its own operator new / delete:
        // it would free our blocks without the header (heap corruption). The
        // header scheme needs one operator new in the process, so stay plain.
        if (GetModuleHandleA("libstdc++-6.dll") || GetModuleHandleA("libc++.dll"))
            g_mode = 0;
#endif
    }
    return g_mode == 1;
}

// No thread_local here: on MinGW touching one allocates (emulated TLS), and
// during a thread's teardown that could reuse memory still being torn down.
// The counting allocates nothing, and current_zone() never does.

void* alloc(size_t size, size_t align, bool nothrow) {
    if (size == 0) size = 1;
    const bool over = align > alignof(std::max_align_t);
    if (!counting()) {
        void* p = nullptr;
#if defined(_WIN32)
        p = over ? _aligned_malloc(size, align) : std::malloc(size);
#else
        if (over) { if (posix_memalign(&p, align, size) != 0) p = nullptr; }
        else p = std::malloc(size);
#endif
        if (!p && !nothrow) throw std::bad_alloc();
        return p;
    }
    if (static_cast<uint64_t>(size) > kSizeMask) {   // does not fit the header (and no machine has it)
        if (nothrow) return nullptr;
        throw std::bad_alloc();
    }
    const size_t pad = over ? (align > kHdr ? align : kHdr) : kHdr;
    void* raw = nullptr;
#if defined(_WIN32)
    raw = over ? _aligned_malloc(size + pad, align) : std::malloc(size + pad);
#else
    if (over) { if (posix_memalign(&raw, align, size + pad) != 0) raw = nullptr; }
    else raw = std::malloc(size + pad);
#endif
    if (!raw) {
        if (nothrow) return nullptr;
        throw std::bad_alloc();
    }
    char* user = static_cast<char*>(raw) + pad;
    Header* h = reinterpret_cast<Header*>(user - kHdr);
    const char* zone = gws::profile::current_zone();
    gws::mem::on_alloc(size, zone);
    uint64_t tag = 0;
    if (gws::mem::g_site_watch.load(std::memory_order_relaxed)) tag = gws::mem::record_site(size, zone);
    h->size_mark = static_cast<uint64_t>(size) | (tag << gws::mem::kSizeBits) | kMark;
    h->zone = zone;
    return user;
}

void release(void* p, size_t align) {
    if (!p) return;
    const bool over = align > alignof(std::max_align_t);
    if (g_mode != 1) {
#if defined(_WIN32)
        if (over) _aligned_free(p); else std::free(p);
#else
        std::free(p);
#endif
        return;
    }
    Header* h = reinterpret_cast<Header*>(static_cast<char*>(p) - kHdr);
    if ((h->size_mark & kMarkMask) != kMark) {
        // Not one of ours (memory from another module's operator new): hand it
        // back as it came.
#if defined(_WIN32)
        if (over) _aligned_free(p); else std::free(p);
#else
        std::free(p);
#endif
        return;
    }
    const size_t size = static_cast<size_t>(h->size_mark & kSizeMask);
    if (const uint32_t tag = static_cast<uint32_t>((h->size_mark & ~kMarkMask) >> gws::mem::kSizeBits))
        gws::mem::site_freed(tag);
    const char* zone = h->zone;
    h->size_mark = 0;   // a second delete of the same block is not counted twice
    gws::mem::on_free(size, zone);
    const size_t pad = over ? (align > kHdr ? align : kHdr) : kHdr;
    void* raw = static_cast<char*>(p) - pad;
#if defined(_WIN32)
    if (over) _aligned_free(raw); else std::free(raw);
#else
    std::free(raw);
#endif
}

}  // namespace

void* operator new(size_t n) { return alloc(n, 0, false); }
void* operator new[](size_t n) { return alloc(n, 0, false); }
void* operator new(size_t n, const std::nothrow_t&) noexcept { return alloc(n, 0, true); }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { return alloc(n, 0, true); }
void* operator new(size_t n, std::align_val_t a) { return alloc(n, static_cast<size_t>(a), false); }
void* operator new[](size_t n, std::align_val_t a) { return alloc(n, static_cast<size_t>(a), false); }
void* operator new(size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return alloc(n, static_cast<size_t>(a), true); }
void* operator new[](size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return alloc(n, static_cast<size_t>(a), true); }

void operator delete(void* p) noexcept { release(p, 0); }
void operator delete[](void* p) noexcept { release(p, 0); }
void operator delete(void* p, size_t) noexcept { release(p, 0); }
void operator delete[](void* p, size_t) noexcept { release(p, 0); }
void operator delete(void* p, const std::nothrow_t&) noexcept { release(p, 0); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { release(p, 0); }
void operator delete(void* p, std::align_val_t a) noexcept { release(p, static_cast<size_t>(a)); }
void operator delete[](void* p, std::align_val_t a) noexcept { release(p, static_cast<size_t>(a)); }
void operator delete(void* p, size_t, std::align_val_t a) noexcept { release(p, static_cast<size_t>(a)); }
void operator delete[](void* p, size_t, std::align_val_t a) noexcept { release(p, static_cast<size_t>(a)); }
void operator delete(void* p, std::align_val_t a, const std::nothrow_t&) noexcept { release(p, static_cast<size_t>(a)); }
void operator delete[](void* p, std::align_val_t a, const std::nothrow_t&) noexcept { release(p, static_cast<size_t>(a)); }
