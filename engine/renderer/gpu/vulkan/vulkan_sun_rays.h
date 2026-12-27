/**
 * @file vulkan_sun_rays.h
 * @brief How much of the sun each pixel sees, found with few rays.
 *
 * Eight rays for each pixel at the edge of a shadow and one for all the others were most of
 * the lighting's time. Here one ray for every four pixels says where there is an edge at all
 * (sun_rays_seek.comp). Only there more are traced, two in each frame, and what the frames
 * before found is kept (sun_rays.comp says when it is not).
 *
 * The lighting reads the finished picture (VulkanLightingPass::set_sun_rays). Lamps are not in
 * it: their rays stay in the lighting. Nothing is made until ray-traced shadows are on.
 */
#pragma once

#include "gpu_memory.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>

namespace gws::renderer::gpu {

class VulkanDevice;

class SunRays {
public:
    struct Frame {
        VkImageView depth = VK_NULL_HANDLE, normal = VK_NULL_HANDLE;   // the G-buffer's, ready to be read
        uint32_t    width = 0, height = 0;          // of its pictures
        VkAccelerationStructureKHR scene = VK_NULL_HANDLE;
        glm::mat4   view{1.0f}, proj{1.0f};         // as the picture was drawn
        glm::vec3   eye{0.0f};
        glm::vec3   to_sun{0.0f, 1.0f, 0.0f};
        float       softness = 1.0f;                // 0: a hard edge
        float       reach = 0.0f;                   // the shadow distance (m), 0: no limit
        int         rays = 8;                       // for a pixel at an edge that nothing is known of
    };

    SunRays() = default;
    ~SunRays() { destroy(); }
    SunRays(const SunRays&) = delete;
    SunRays& operator=(const SunRays&) = delete;

    /// Makes the pictures for that size if they are not there. True when get_view() is another
    /// one now (none: no memory); the card is idle then, so that it can be bound.
    bool ready(VulkanDevice* device, uint32_t width, uint32_t height);
    /// After the geometry and the building of the rays' scene, before the lighting. False: the
    /// lighting has to trace for itself.
    bool run(VkCommandBuffer cmd, const Frame& frame);
    /// Another scene, or a frame without this: what is known says nothing about the next one.
    void forget() { knows_ = false; }

    /// R8, 1 where the whole sun is seen; in the layout GENERAL.
    VkImageView get_view() const { return sun_.view; }

    void destroy();

private:
    struct Picture {
        VkImage        image = VK_NULL_HANDLE;
        GpuMemory      memory = VK_NULL_HANDLE;
        VkImageView    view = VK_NULL_HANDLE;
    };
    bool make();
    bool make_picture(Picture& p, VkFormat format, uint32_t width, uint32_t height);
    void drop(Picture& p);
    void drop_pictures();
    void bind(VkDescriptorSet set, const Frame& frame) const;

    VulkanDevice*         device_ = nullptr;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool      pool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 3> sets_{};     // one more than there are frames under way
    VkPipelineLayout      layout_ = VK_NULL_HANDLE;
    VkPipeline            seek_ = VK_NULL_HANDLE, look_ = VK_NULL_HANDLE;
    VkSampler             sampler_ = VK_NULL_HANDLE;
    VkBuffer              block_ = VK_NULL_HANDLE;
    GpuMemory        block_memory_ = VK_NULL_HANDLE;
    Picture               found_, sun_;         // the first rays; the result
    std::array<Picture, 2> known_;              // what is known, of this frame and the one before
    uint32_t              width_ = 0, height_ = 0;
    uint32_t              turn_ = 0;
    bool                  fresh_ = false;       // the pictures have no layout yet
    bool                  knows_ = false, failed_ = false;
    glm::mat4             before_{1.0f};
    glm::vec3             eye_{0.0f};
    glm::ivec2            drawn_{0};
};

}  // namespace gws::renderer::gpu
