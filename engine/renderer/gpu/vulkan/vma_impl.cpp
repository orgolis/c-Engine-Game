// The one translation unit that compiles the Vulkan Memory Allocator.
//
// VMA (third_party/vma/include/vk_mem_alloc.h, v3.1.0, MIT, AMD) replaces a
// vkAllocateMemory per mesh buffer with sub-allocations out of large blocks.
// Drivers commonly cap live allocations at 4096 (maxMemoryAllocationCount), so
// one allocation per asset was a ceiling on project size the engine did not
// know it had (PERFORMANCE_AUDIT.md F9). Function pointers are fetched at run
// time (VMA_DYNAMIC_VULKAN_FUNCTIONS, set by the vma target).
// VMA calls Vulkan through its own function pointers: no counting macros here.
#include "gws_vk_untrack.h"
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wparentheses"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
// The functions that take and give back memory are compiled under other names; the ones the
// engine calls are below. So each piece is counted by what it is for (profiler/gpumem.h) here,
// in one place, and nobody who allocates has to think of it.
#define vmaCreateBuffer              vma_plain_create_buffer
#define vmaCreateBufferWithAlignment vma_plain_create_buffer_aligned
#define vmaCreateImage               vma_plain_create_image
#define vmaAllocateMemory            vma_plain_allocate
#define vmaAllocateMemoryForBuffer   vma_plain_allocate_for_buffer
#define vmaAllocateMemoryForImage    vma_plain_allocate_for_image
#define vmaDestroyBuffer             vma_plain_destroy_buffer
#define vmaDestroyImage              vma_plain_destroy_image
#define vmaFreeMemory                vma_plain_free
#define VMA_IMPLEMENTATION
#include "vk_mem_alloc.h"
#undef vmaCreateBuffer
#undef vmaCreateBufferWithAlignment
#undef vmaCreateImage
#undef vmaAllocateMemory
#undef vmaAllocateMemoryForBuffer
#undef vmaAllocateMemoryForImage
#undef vmaDestroyBuffer
#undef vmaDestroyImage
#undef vmaFreeMemory
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include "profiler/gpumem.h"

#include <cstdint>

namespace {

using gws::gpumem::Kind;

Kind kind_of(const VkBufferCreateInfo& b, const VmaAllocationCreateInfo& a) {
    if (b.usage & VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR) return Kind::RayTracing;
    if (a.flags & (VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT))
        return Kind::Written;
    if (const Kind k = gws::gpumem::scoped_kind(); k != Kind::Count) return k;
    if (b.usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) return Kind::Vertices;
    if (b.usage & VK_BUFFER_USAGE_INDEX_BUFFER_BIT) return Kind::Indices;
    return Kind::Other;
}

bool on_card(VmaAllocator vma, uint32_t type) {
    const VkPhysicalDeviceMemoryProperties& mp = vma->m_MemProps;
    return (mp.memoryHeaps[mp.memoryTypes[type].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
}

Kind or_said(Kind otherwise) {
    const Kind k = gws::gpumem::scoped_kind();
    return k != Kind::Count ? k : otherwise;
}

/// The kind and who asked go with the allocation, in its user data (nothing else uses that):
/// the kind in the lowest 8 bits, the rest is the place (an address has 48 bits at most).
VkResult taken(VkResult r, VmaAllocator vma, VmaAllocation* a, Kind kind) {
    if (r != VK_SUCCESS || a == nullptr || *a == nullptr) return r;
    const char* site = gws::gpumem::scoped_site();
    vmaSetAllocationUserData(vma, *a, reinterpret_cast<void*>((reinterpret_cast<uintptr_t>(site) << 8) | (uintptr_t(kind) + 1)));
    gws::gpumem::on_part(kind, (*a)->GetSize(), on_card(vma, (*a)->GetMemoryTypeIndex()), true, site);
    return r;
}

void given_back(VmaAllocator vma, VmaAllocation a) {
    if (a == nullptr) return;
    if (const auto tag = reinterpret_cast<uintptr_t>(a->GetUserData()); tag != 0)
        gws::gpumem::on_part(Kind((tag & 0xFF) - 1), a->GetSize(), on_card(vma, a->GetMemoryTypeIndex()), false,
                             reinterpret_cast<const char*>(tag >> 8));
}

}  // namespace

extern "C" {

VMA_CALL_PRE VkResult VMA_CALL_POST vmaCreateBuffer(VmaAllocator vma, const VkBufferCreateInfo* b, const VmaAllocationCreateInfo* c,
                                                    VkBuffer* buffer, VmaAllocation* a, VmaAllocationInfo* info) {
    return taken(vma_plain_create_buffer(vma, b, c, buffer, a, info), vma, a, kind_of(*b, *c));
}
VMA_CALL_PRE VkResult VMA_CALL_POST vmaCreateBufferWithAlignment(VmaAllocator vma, const VkBufferCreateInfo* b, const VmaAllocationCreateInfo* c,
                                                                 VkDeviceSize align, VkBuffer* buffer, VmaAllocation* a, VmaAllocationInfo* info) {
    return taken(vma_plain_create_buffer_aligned(vma, b, c, align, buffer, a, info), vma, a, kind_of(*b, *c));
}
VMA_CALL_PRE VkResult VMA_CALL_POST vmaCreateImage(VmaAllocator vma, const VkImageCreateInfo* i, const VmaAllocationCreateInfo* c,
                                                   VkImage* image, VmaAllocation* a, VmaAllocationInfo* info) {
    return taken(vma_plain_create_image(vma, i, c, image, a, info), vma, a, Kind::Textures);
}
VMA_CALL_PRE VkResult VMA_CALL_POST vmaAllocateMemory(VmaAllocator vma, const VkMemoryRequirements* r, const VmaAllocationCreateInfo* c,
                                                      VmaAllocation* a, VmaAllocationInfo* info) {
    return taken(vma_plain_allocate(vma, r, c, a, info), vma, a, or_said(Kind::Other));
}
VMA_CALL_PRE VkResult VMA_CALL_POST vmaAllocateMemoryForBuffer(VmaAllocator vma, VkBuffer buffer, const VmaAllocationCreateInfo* c,
                                                               VmaAllocation* a, VmaAllocationInfo* info) {
    return taken(vma_plain_allocate_for_buffer(vma, buffer, c, a, info), vma, a, or_said(Kind::Other));
}
VMA_CALL_PRE VkResult VMA_CALL_POST vmaAllocateMemoryForImage(VmaAllocator vma, VkImage image, const VmaAllocationCreateInfo* c,
                                                              VmaAllocation* a, VmaAllocationInfo* info) {
    return taken(vma_plain_allocate_for_image(vma, image, c, a, info), vma, a, or_said(Kind::Textures));
}
VMA_CALL_PRE void VMA_CALL_POST vmaDestroyBuffer(VmaAllocator vma, VkBuffer buffer, VmaAllocation a) {
    given_back(vma, a);
    vma_plain_destroy_buffer(vma, buffer, a);
}
VMA_CALL_PRE void VMA_CALL_POST vmaDestroyImage(VmaAllocator vma, VkImage image, VmaAllocation a) {
    given_back(vma, a);
    vma_plain_destroy_image(vma, image, a);
}
VMA_CALL_PRE void VMA_CALL_POST vmaFreeMemory(VmaAllocator vma, VmaAllocation a) {
    given_back(vma, a);
    vma_plain_free(vma, a);
}

}  // extern "C"
