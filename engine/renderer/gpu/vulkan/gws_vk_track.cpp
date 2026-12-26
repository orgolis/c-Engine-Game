// The counted vkAllocateMemory / vkFreeMemory, VMA's device-memory callbacks,
// and the per-frame poll of the driver's budget and VMA (gws_vk_track.h).

#include "gws_vk_track.h"
#include "gws_vk_untrack.h"

#include <vulkan/vulkan.h>

#include "vk_mem_alloc.h"
#include "profiler/gpumem.h"

#include <mutex>
#include <string_view>
#include <cstdint>

namespace gws::vktrack {

namespace {

struct State {
    std::mutex       m;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    bool             budget_ext = false;
    VmaAllocator     vma = nullptr;
    uint32_t         type_heap[VK_MAX_MEMORY_TYPES] = {};
    bool             type_written[VK_MAX_MEMORY_TYPES] = {};   // the CPU can write it
    uint32_t         heap_count = 0;
    gpumem::Heap     heaps[VK_MAX_MEMORY_HEAPS] = {};
    uint32_t         frame = 0;
};

State& st() {
    static State* s = new State;   // never destroyed: frees may come during exit
    return *s;
}

uint64_t handle_of(VkDeviceMemory m) { return (uint64_t)(m); }

uint32_t heap_of(uint32_t type) {
    State& s = st();
    return type < VK_MAX_MEMORY_TYPES ? s.type_heap[type] : 0;
}

// What an allocation of its own is for: a KindScope says it, or the file that asked. What VMA
// hands out is told apart in vma_impl.cpp.
gpumem::Kind kind_of(const char* site, uint32_t type) {
    using gpumem::Kind;
    if (const Kind k = gpumem::scoped_kind(); k != Kind::Count) return k;
    const std::string_view at(site);
    const auto in = [&at](const char* file) { return at.find(file) != std::string_view::npos; };
    if (in("vulkan_rt_scene")) return Kind::RayTracing;
    if (type < VK_MAX_MEMORY_TYPES && st().type_written[type]) return Kind::Written;
    if (in("vulkan_skinned_mesh")) return Kind::Vertices;
    if (in("vulkan_texture") || in("environment_map") || in("imgui_impl_vulkan")) return Kind::Textures;
    return in("vulkan_") ? Kind::Targets : Kind::Other;
}

void VKAPI_PTR vma_alloc(VmaAllocator, uint32_t type, VkDeviceMemory memory, VkDeviceSize size, void*) {
    gpumem::on_alloc(handle_of(memory), size, heap_of(type), "VMA (blocks and dedicated)", gpumem::Kind::Count);
}
void VKAPI_PTR vma_free(VmaAllocator, uint32_t, VkDeviceMemory memory, VkDeviceSize, void*) {
    gpumem::on_free(handle_of(memory));
}

// The driver's usage and budget per heap every 4th frame (a call into the
// driver), VMA's statistics every frame (its own counters).
void poll() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.m);
    if (s.physical == VK_NULL_HANDLE) return;
    if (s.budget_ext && (s.frame++ & 3u) == 0) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
        props.pNext = &budget;
        vkGetPhysicalDeviceMemoryProperties2(s.physical, &props);
        for (uint32_t h = 0; h < s.heap_count; ++h) {
            s.heaps[h].usage = budget.heapUsage[h];
            s.heaps[h].budget = budget.heapBudget[h];
        }
        gpumem::set_heaps(s.heaps, s.heap_count);
    }
    if (s.vma) {
        VmaBudget b[VK_MAX_MEMORY_HEAPS] = {};
        vmaGetHeapBudgets(s.vma, b);
        uint64_t used = 0, blocks = 0;
        for (uint32_t h = 0; h < s.heap_count; ++h) {
            used += b[h].statistics.allocationBytes;
            blocks += b[h].statistics.blockBytes;
        }
        gpumem::set_vma(used, blocks);
    }
}

}  // namespace

int allocate(const char* site, VkDevice_T* device, const VkMemoryAllocateInfo* info,
             const VkAllocationCallbacks* cb, VkDeviceMemory_T** memory) {
    const VkResult r = vkAllocateMemory(device, info, cb, memory);
    if (r == VK_SUCCESS && memory && info)
        gpumem::on_alloc(handle_of(*memory), info->allocationSize, heap_of(info->memoryTypeIndex), site,
                         kind_of(site, info->memoryTypeIndex));
    return static_cast<int>(r);
}

void release(VkDevice_T* device, VkDeviceMemory_T* memory, const VkAllocationCallbacks* cb) {
    if (memory != VK_NULL_HANDLE) gpumem::on_free(handle_of(memory));
    vkFreeMemory(device, memory, cb);
}

void attach_vma(void* vma_allocator) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.m);
    s.vma = static_cast<VmaAllocator>(vma_allocator);
}

void init(VkPhysicalDevice_T* physical, bool memory_budget) {
    State& s = st();
    {
        std::lock_guard<std::mutex> lk(s.m);
        s.physical = physical;
        s.budget_ext = memory_budget;
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(physical, &mp);
        for (uint32_t t = 0; t < mp.memoryTypeCount; ++t) {
            s.type_heap[t] = mp.memoryTypes[t].heapIndex;
            s.type_written[t] = (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
        }
        s.heap_count = mp.memoryHeapCount;
        for (uint32_t h = 0; h < mp.memoryHeapCount; ++h) {
            s.heaps[h].size = mp.memoryHeaps[h].size;
            s.heaps[h].device_local = (mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
        }
        gpumem::set_heaps(s.heaps, s.heap_count);
    }
    gpumem::set_poller(&poll);
}

void shutdown() {
    gpumem::set_poller(nullptr);
    State& s = st();
    std::lock_guard<std::mutex> lk(s.m);
    s.physical = VK_NULL_HANDLE;
    s.vma = nullptr;
}

void count(int counter) {
    using gpumem::bump;
    using gpumem::g_cmd;
    switch (counter) {
        case kDraws:           bump(g_cmd.draws); break;
        case kDrawsIndexed:    bump(g_cmd.draws_indexed); break;
        case kDrawsIndirect:   bump(g_cmd.draws_indirect); break;
        case kDispatches:      bump(g_cmd.dispatches); break;
        case kCopies:          bump(g_cmd.copies); break;
        case kClears:          bump(g_cmd.clears); break;
        case kPipelineBinds:   bump(g_cmd.pipeline_binds); break;
        case kDescriptorBinds: bump(g_cmd.descriptor_binds); break;
        case kPushConstants:   bump(g_cmd.push_constants); break;
        case kRenderPasses:    bump(g_cmd.render_passes); break;
        default: break;
    }
}

void cmd_copy_buffer(VkCommandBuffer_T* cb, VkBuffer_T* src, VkBuffer_T* dst, unsigned n, const VkBufferCopy* r) {
    uint64_t bytes = 0;
    for (unsigned i = 0; i < n; ++i) bytes += r[i].size;
    gpumem::bump(gpumem::g_cmd.copies);
    gpumem::bump(gpumem::g_cmd.copy_bytes, bytes);
    vkCmdCopyBuffer(cb, src, dst, n, r);
}

void cmd_update_buffer(VkCommandBuffer_T* cb, VkBuffer_T* dst, unsigned long long off, unsigned long long size,
                       const void* data) {
    gpumem::bump(gpumem::g_cmd.copies);
    gpumem::bump(gpumem::g_cmd.copy_bytes, size);
    vkCmdUpdateBuffer(cb, dst, off, size, data);
}

void cmd_fill_buffer(VkCommandBuffer_T* cb, VkBuffer_T* dst, unsigned long long off, unsigned long long size,
                     unsigned value) {
    gpumem::bump(gpumem::g_cmd.clears);
    vkCmdFillBuffer(cb, dst, off, size, value);
}

void cmd_pipeline_barrier(VkCommandBuffer_T* cb, unsigned src, unsigned dst, unsigned dep,
                          unsigned nm, const VkMemoryBarrier* m, unsigned nb, const VkBufferMemoryBarrier* b,
                          unsigned ni, const VkImageMemoryBarrier* i) {
    gpumem::bump(gpumem::g_cmd.barriers);
    gpumem::bump(gpumem::g_cmd.barrier_items, uint64_t(nm) + nb + ni);
    vkCmdPipelineBarrier(cb, src, dst, dep, nm, m, nb, b, ni, i);
}

const void* vma_callbacks() {
    static const VmaDeviceMemoryCallbacks cbs{&vma_alloc, &vma_free, nullptr};
    return &cbs;
}

}  // namespace gws::vktrack
