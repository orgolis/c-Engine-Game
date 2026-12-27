/**
 * @file vulkan_light_list.h
 * @brief The lights on the card, where the sun's shadow maps lie, and for each cell of the view the ones that reach it.
 *
 * One buffer for everybody who lights something: the grid (light_grid.h), the lights, the
 * lists. A shader includes light_list.glsl and binds buffer() whole.
 */
#pragma once

#include "gpu_memory.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace gws::renderer::gpu {

class VulkanDevice;
struct Light;
struct SunMapSet;

class VulkanLightList {
public:
    static constexpr uint32_t kMost = 1024;   // MAX_LIGHTS in light_list.glsl

    VulkanLightList() = default;
    ~VulkanLightList() { destroy(); }
    VulkanLightList(const VulkanLightList&) = delete;
    VulkanLightList& operator=(const VulkanLightList&) = delete;

    /// False: no buffer. Without the pass that sorts, every light counts everywhere.
    bool create(VulkanDevice* device);
    void destroy();

    /// The frame's lights, outside a render pass, before anything is lit.
    void record(VkCommandBuffer cmd, const std::vector<Light>& lights, const glm::mat4& view, const glm::mat4& proj, const glm::vec3& eye,
                const SunMapSet& sun);

    VkBuffer buffer() const { return buffer_; }

private:
    VulkanDevice*         device_ = nullptr;
    VkBuffer              buffer_ = VK_NULL_HANDLE;
    GpuMemory        memory_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool      pool_ = VK_NULL_HANDLE;
    VkDescriptorSet       set_ = VK_NULL_HANDLE;
    VkPipelineLayout      layout_ = VK_NULL_HANDLE;
    VkPipeline            pipeline_ = VK_NULL_HANDLE;
    std::vector<unsigned char> head_;          // the grid and the balls
};

}  // namespace gws::renderer::gpu
