#include "vulkan_material_pool.h"
#include "vulkan_device.h"

#include <spdlog/spdlog.h>
#include <vk_mem_alloc.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace gws::renderer::gpu {

struct MaterialPool::Block {
    VkDescriptorPool             pool   = VK_NULL_HANDLE;
    VkBuffer                     buffer = VK_NULL_HANDLE;
    VmaAllocation                memory = nullptr;
    std::byte*                   mapped = nullptr;
    std::vector<VkDescriptorSet> sets;
    std::deque<uint32_t>         free;      // slots: the one that has been free the longest goes first
};

MaterialPool::MaterialPool(VulkanDevice& device, VkDescriptorSetLayout layout, uint32_t numbers, uint32_t pictures, uint32_t block)
    : device_(device), layout_(layout), numbers_(numbers), pictures_(pictures), block_(std::max(1u, block)) {
    VkPhysicalDeviceProperties card{};
    vkGetPhysicalDeviceProperties(device_.get_physical_device(), &card);
    const uint32_t step = static_cast<uint32_t>(std::max<VkDeviceSize>(1, card.limits.minUniformBufferOffsetAlignment));
    stride_ = (numbers + step - 1) / step * step;
}

MaterialPool::~MaterialPool() {
    if (in_use_) spdlog::warn("[materials] {} materials are still there when their pool goes", in_use_);
    for (const auto& b : blocks_) {
        vkDestroyDescriptorPool(device_.get_device(), b->pool, nullptr);
        if (b->buffer != VK_NULL_HANDLE) vmaDestroyBuffer(device_.allocator(), b->buffer, b->memory);
    }
}

bool MaterialPool::add_block() {
    auto b = std::make_unique<Block>();
    const VkDevice vk = device_.get_device();
    const auto fail = [&](const char* what) {
        spdlog::error("[materials] no room for more than {} materials: {}", blocks_.size() * block_, what);
        if (b->pool != VK_NULL_HANDLE) vkDestroyDescriptorPool(vk, b->pool, nullptr);
        if (b->buffer != VK_NULL_HANDLE) vmaDestroyBuffer(device_.allocator(), b->buffer, b->memory);
        return false;
    };

    // On the card where the processor can write there, else in the computer's memory.
    VkBufferCreateInfo bi{};
    bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size        = static_cast<VkDeviceSize>(stride_) * block_;
    bi.usage       = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(device_.allocator(), &bi, &ai, &b->buffer, &b->memory, &info) != VK_SUCCESS || !info.pMappedData)
        return fail("no memory for their numbers");
    b->mapped = static_cast<std::byte*>(info.pMappedData);

    const std::array<VkDescriptorPoolSize, 2> sizes{{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, block_},
                                                     {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, block_ * std::max(1u, pictures_)}}};
    VkDescriptorPoolCreateInfo pi{};
    pi.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets       = block_;
    pi.poolSizeCount = static_cast<uint32_t>(sizes.size());
    pi.pPoolSizes    = sizes.data();
    if (vkCreateDescriptorPool(vk, &pi, nullptr, &b->pool) != VK_SUCCESS) return fail("vkCreateDescriptorPool");

    b->sets.resize(block_);
    const std::vector<VkDescriptorSetLayout> layouts(block_, layout_);
    VkDescriptorSetAllocateInfo si{};
    si.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    si.descriptorPool     = b->pool;
    si.descriptorSetCount = block_;
    si.pSetLayouts        = layouts.data();
    if (vkAllocateDescriptorSets(vk, &si, b->sets.data()) != VK_SUCCESS) return fail("vkAllocateDescriptorSets");

    // Each set's room is always the same.
    std::vector<VkDescriptorBufferInfo> room(block_);
    std::vector<VkWriteDescriptorSet>   writes(block_);
    for (uint32_t i = 0; i < block_; ++i) {
        room[i] = {b->buffer, static_cast<VkDeviceSize>(stride_) * i, numbers_};
        writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet          = b->sets[i];
        writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[i].descriptorCount = 1;
        writes[i].pBufferInfo     = &room[i];
    }
    vkUpdateDescriptorSets(vk, block_, writes.data(), 0, nullptr);

    for (uint32_t i = 0; i < block_; ++i) b->free.push_back(i);
    blocks_.push_back(std::move(b));
    return true;
}

MaterialPool::Place MaterialPool::take() {
    size_t in = 0;
    while (in < blocks_.size() && blocks_[in]->free.empty()) ++in;
    if (in == blocks_.size() && !add_block()) return {};
    Block& b = *blocks_[in];
    Place p;
    p.block  = static_cast<uint32_t>(in);
    p.slot   = b.free.front();
    p.set    = b.sets[p.slot];
    p.memory = b.mapped + static_cast<size_t>(stride_) * p.slot;
    b.free.pop_front();
    ++in_use_;
    return p;
}

void MaterialPool::flush(const Place& p) {      // nothing to do on most cards: their memory is coherent
    if (p) vmaFlushAllocation(device_.allocator(), blocks_[p.block]->memory, static_cast<VkDeviceSize>(stride_) * p.slot, numbers_);
}

void MaterialPool::give_back(Place& p) {
    if (!p) return;
    blocks_[p.block]->free.push_back(p.slot);
    --in_use_;
    p = {};
}

}  // namespace gws::renderer::gpu
