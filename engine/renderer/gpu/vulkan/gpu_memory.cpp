#include "gpu_memory.h"

#include "profiler/gpumem.h"

#include "vk_mem_alloc.h"
#include <spdlog/spdlog.h>

#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace gws::renderer::gpu {

namespace {

using gws::gpumem::Kind;

VmaAllocator g_from = nullptr;
VkDevice     g_device = VK_NULL_HANDLE;

constexpr VkDeviceSize kOwnMemory = 1u << 20;

/// "file.cpp:123", one string for each place, kept for good.
const char* site_of(const std::source_location& at) {
    static std::mutex m;
    static auto* known = new std::map<std::pair<const char*, uint_least32_t>, std::string>;   // frees may come during exit
    const std::lock_guard<std::mutex> lock(m);
    std::string& s = (*known)[{at.file_name(), at.line()}];
    if (s.empty()) s = std::string(at.file_name()) + ":" + std::to_string(at.line());
    return s.c_str();
}

/// What the tracking tool files it under: a KindScope says it, or else the file that asked.
Kind kind_of(const std::source_location& from, MemoryFor use) {
    if (const Kind k = gws::gpumem::scoped_kind(); k != Kind::Count) return k;
    if (use != MemoryFor::Card) return Kind::Written;
    const std::string_view file(from.file_name());
    const auto in = [&file](const char* name) { return file.find(name) != std::string_view::npos; };
    return in("vulkan_texture") || in("environment_map") ? Kind::Textures : Kind::Targets;
}

VmaAllocationCreateInfo wants(MemoryFor use) {
    constexpr VkMemoryPropertyFlags kReachable = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VmaAllocationCreateInfo ci{};
    ci.requiredFlags = use == MemoryFor::Card ? VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) : kReachable;
    if (use == MemoryFor::Reading) ci.preferredFlags = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    if (use == MemoryFor::WritingOnCard) ci.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    if (use != MemoryFor::Card) ci.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    return ci;
}

bool failed(VkResult r, GpuMemory& memory, const std::source_location& from) {
    memory = nullptr;
    spdlog::error("[memory] no graphics memory for {}:{} (VkResult {})", from.file_name(), from.line(), int(r));
    return false;
}

}  // namespace

void take_memory_from(VmaAllocator_T* allocator) {
    g_from = allocator;
    VmaAllocatorInfo info{};
    if (allocator != nullptr) vmaGetAllocatorInfo(allocator, &info);
    g_device = info.device;
}

bool memory_for(VkImage image, GpuMemory& memory, std::source_location from) {
    if (g_from == nullptr) return failed(VK_ERROR_INITIALIZATION_FAILED, memory, from);
    const gws::gpumem::KindScope kind(kind_of(from, MemoryFor::Card));
    const gws::gpumem::SiteScope site(site_of(from));
    VmaAllocationCreateInfo ci = wants(MemoryFor::Card);
    // A large picture gets memory of its own: a few dozen of them would each leave the end of a
    // block unused, 100 MB in all. What is small shares the blocks.
    VkMemoryRequirements need{};
    vkGetImageMemoryRequirements(g_device, image, &need);
    if (need.size >= kOwnMemory) ci.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    if (const VkResult r = vmaAllocateMemoryForImage(g_from, image, &ci, &memory, nullptr); r != VK_SUCCESS)
        return failed(r, memory, from);
    if (const VkResult r = vmaBindImageMemory(g_from, memory, image); r != VK_SUCCESS) {
        give_back(memory);
        return failed(r, memory, from);
    }
    return true;
}

bool memory_for(VkBuffer buffer, GpuMemory& memory, MemoryFor use, void** at, std::source_location from) {
    if (at) *at = nullptr;
    if (g_from == nullptr) return failed(VK_ERROR_INITIALIZATION_FAILED, memory, from);
    const gws::gpumem::KindScope kind(kind_of(from, use));
    const gws::gpumem::SiteScope site(site_of(from));
    const VmaAllocationCreateInfo ci = wants(use);
    VmaAllocationInfo info{};
    if (const VkResult r = vmaAllocateMemoryForBuffer(g_from, buffer, &ci, &memory, &info); r != VK_SUCCESS)
        return failed(r, memory, from);
    if (const VkResult r = vmaBindBufferMemory(g_from, memory, buffer); r != VK_SUCCESS) {
        give_back(memory);
        return failed(r, memory, from);
    }
    if (at) *at = info.pMappedData;
    return true;
}

void give_back(GpuMemory& memory) {
    if (memory != nullptr && g_from != nullptr) vmaFreeMemory(g_from, memory);
    memory = nullptr;
}

VkDeviceSize bytes_of(GpuMemory memory) {
    if (memory == nullptr || g_from == nullptr) return 0;
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(g_from, memory, &info);
    return info.size;
}

}  // namespace gws::renderer::gpu
