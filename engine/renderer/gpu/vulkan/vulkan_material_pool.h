/**
 * @file vulkan_material_pool.h
 * @brief Where materials get their place on the graphics card from.
 *
 * A place is a descriptor set and room for the material's numbers (its uniform buffer).
 * They come in blocks, and when one is full the next is made. A pool for a fixed count is
 * a limit that a large map runs into sooner or later: with 512 the models that came after
 * it were not drawn. A block has one buffer for all its materials, so the driver keeps one
 * allocation for 256 of them instead of 256 (many cards allow 4,096 in all).
 *
 * For the thread that owns the device. A place given back is used again: what has it must
 * not be drawn by the card any more (as with vkFreeDescriptorSets).
 */

#pragma once

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace gws::renderer::gpu {

class VulkanDevice;

class MaterialPool {
public:
    /// `numbers`: the bytes of a material's uniform buffer (binding 0 of `layout`), `pictures`:
    /// its image samplers, `block`: how many materials are made room for at a time.
    MaterialPool(VulkanDevice& device, VkDescriptorSetLayout layout, uint32_t numbers, uint32_t pictures, uint32_t block = 256);
    ~MaterialPool();
    MaterialPool(const MaterialPool&) = delete;
    MaterialPool& operator=(const MaterialPool&) = delete;

    struct Place {
        VkDescriptorSet set    = VK_NULL_HANDLE;   // its binding 0 is already this place's room
        void*           memory = nullptr;          // write its numbers here; the card sees them after flush()
        uint32_t        block  = 0, slot = 0;
        explicit operator bool() const { return set != VK_NULL_HANDLE; }
    };
    /// An empty one when the card has no memory for another block (the log says so).
    Place take();
    void  flush(const Place& place);
    void  give_back(Place& place);

    VulkanDevice& device() const { return device_; }
    size_t in_use() const { return in_use_; }
    size_t blocks() const { return blocks_.size(); }

private:
    struct Block;
    bool add_block();

    VulkanDevice&                       device_;
    VkDescriptorSetLayout               layout_;
    uint32_t                            numbers_, pictures_, block_, stride_;
    size_t                              in_use_ = 0;
    std::vector<std::unique_ptr<Block>> blocks_;
};

}  // namespace gws::renderer::gpu
