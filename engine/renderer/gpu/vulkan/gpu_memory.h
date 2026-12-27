/**
 * @file gpu_memory.h
 * @brief Memory for one picture or one buffer on the graphics card.
 *
 * All of it comes from the device's allocator (VMA): small things share large blocks, large
 * pictures get memory of their own. Nothing in the
 * renderer calls vkAllocateMemory itself.
 *
 *     vkCreateImage(vk, &ii, nullptr, &image_);
 *     if (!memory_for(image_, memory_)) return false;
 *     ...
 *     vkDestroyImage(vk, image_, nullptr);
 *     give_back(memory_);
 */
#pragma once

#include <vulkan/vulkan.h>

#include <source_location>

struct VmaAllocation_T;
struct VmaAllocator_T;

namespace gws::renderer::gpu {

/// One piece of memory. Null: none.
using GpuMemory = VmaAllocation_T*;

enum class MemoryFor {
    Card,           ///< the card alone reads and writes it
    Writing,        ///< the CPU writes it, often: main memory
    WritingOnCard,  ///< the CPU writes it seldom, the card reads it often: the card's memory if it has such
    Reading,        ///< the CPU reads what the card wrote
};

/// Takes memory for `image` and ties the two together. False: there is none left (logged).
/// Call sites are told apart in the tracking tool by `from`.
[[nodiscard]] bool memory_for(VkImage image, GpuMemory& memory,
                              std::source_location from = std::source_location::current());
/// The same for a buffer. What the CPU writes or reads is reachable at `*at` until the memory
/// is given back; nothing has to be flushed.
[[nodiscard]] bool memory_for(VkBuffer buffer, GpuMemory& memory, MemoryFor use = MemoryFor::Card, void** at = nullptr,
                              std::source_location from = std::source_location::current());
/// Does nothing without memory. The picture or buffer goes first.
void give_back(GpuMemory& memory);
VkDeviceSize bytes_of(GpuMemory memory);

/// Where it all comes from; VulkanDevice says so. Null when the device goes.
void take_memory_from(VmaAllocator_T* allocator);

}  // namespace gws::renderer::gpu
