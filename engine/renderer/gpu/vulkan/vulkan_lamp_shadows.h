/**
 * @file vulkan_lamp_shadows.h
 * @brief Shadows of point and spot lights on a card without ray tracing.
 *
 *   offer()   the lamps of the frame that throw one, while the lights are gathered
 *   choose()  who gets tiles (lamp_tiles.h) and which are drawn again; tells the lighting
 *   record()  draws them, inside the shadow stage
 *
 * The picture (64 MB) is made when the first lamp asks for it. Plants the card draws by itself
 * throw no shadow from a lamp.
 */
#pragma once

#include "gpu_memory.h"

#include "lamp_tiles.h"
#include "vulkan_sun_shadows.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

namespace gws::renderer::gpu {

class VulkanDevice;
class VulkanLightingPass;

class LampShadows {
public:
    LampShadows() = default;
    ~LampShadows() { destroy(); }
    LampShadows(const LampShadows&) = delete;
    LampShadows& operator=(const LampShadows&) = delete;
    void destroy();

    void begin() { lamps_.clear(); lights_.clear(); }
    /// `light`: its place in the lighting's list. `detail`: Lamp::detail.
    void offer(uint32_t light, uint64_t id, const VulkanLightingPass& lighting, int detail);
    bool any() const { return !lamps_.empty(); }

    /// True when the picture has just been made: view() has to be bound.
    bool ready(VulkanDevice* device);
    VkImageView view() const { return view_; }
    VkSampler   sampler() const { return sampler_; }

    void choose(const SunShadows::Casters& casters, VulkanLightingPass& lighting, const glm::vec3& eye, uint64_t frame);
    void record(VkCommandBuffer cmd, VulkanShadowMap& shapes);

private:
    struct Job { Lamp lamp; uint32_t first; std::vector<DrawItem> draws; };

    VulkanDevice*  device_  = nullptr;
    VkImage        image_   = VK_NULL_HANDLE;
    GpuMemory      memory_  = VK_NULL_HANDLE;
    VkImageView    view_    = VK_NULL_HANDLE;
    VkSampler      sampler_ = VK_NULL_HANDLE;
    VkRenderPass   pass_    = VK_NULL_HANDLE;   // keeps what is there
    VkFramebuffer  frame_   = VK_NULL_HANDLE;
    bool           failed_  = false, fresh_ = false;

    LampPlan              plan_;
    std::vector<Lamp>     lamps_;
    std::vector<uint32_t> lights_;   // lamps_[i] is this light
    std::vector<Job>      jobs_;
    uint32_t              job_count_ = 0;
    std::vector<DrawItem> face_;
    glm::vec3             eye_{0.0f};   // the ground has to be as fine as where it is looked at from
};

}  // namespace gws::renderer::gpu
