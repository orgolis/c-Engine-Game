/**
 * @file vulkan_debug_lines.h
 * @brief Lines in the world over the finished picture: what View > Show draws.
 *
 * Drawn into the picture after the tone mapping, so that neither the exposure nor the bloom
 * touches their colours. They look at the scene's depth picture themselves: what is behind
 * something is faint, not hidden. That picture may be smaller than the one drawn into.
 *
 * Without lines nothing is made and nothing is recorded: the pipeline, the render pass and the
 * buffers come with the first line that is drawn.
 */
#pragma once

#include "gpu_memory.h"

#include "../debug_line.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gws::renderer::gpu {

class VulkanDevice;

class VulkanDebugLines {
public:
    /// Both pictures are ready to be read by a shader, before and after.
    struct Target {
        VkImageView picture = VK_NULL_HANDLE;
        VkFormat    format  = VK_FORMAT_UNDEFINED;
        uint32_t    width = 0, height = 0;
        VkImageView depth = VK_NULL_HANDLE;        ///< 1 near, 0 far (camera_depth.h)
        bool        linear = false;                ///< the picture holds linear light, not what the screen shows
    };

    VulkanDebugLines() = default;
    ~VulkanDebugLines() { destroy(); }
    VulkanDebugLines(const VulkanDebugLines&) = delete;
    VulkanDebugLines& operator=(const VulkanDebugLines&) = delete;

    /// Once a frame at most. `version`: another number whenever the lines have changed; the
    /// same ones are not copied again. False when something could not be made.
    bool draw(VulkanDevice* device, VkCommandBuffer cmd, const Target& target, const glm::mat4& view_proj,
              const std::vector<DebugLine>& lines, uint64_t version);

    /// The pictures are about to be made anew. The card has nothing left to do.
    void forget_target();
    void destroy();

    /// Whether anything has been made.
    bool made() const { return pipeline_ != VK_NULL_HANDLE || buffers_[0].buffer != VK_NULL_HANDLE; }

private:
    struct Buffer {
        VkBuffer       buffer = VK_NULL_HANDLE;
        GpuMemory      memory = VK_NULL_HANDLE;
        void*          at = nullptr;
        size_t         room = 0;                   // lines
        uint64_t       version = 0;
        bool           filled = false;
    };
    bool make(VkFormat format);
    bool make_pipeline();
    bool aim(const Target& target);
    bool grow(Buffer& b, size_t lines);
    void release(Buffer& b);

    VulkanDevice*         device_ = nullptr;
    VkFormat              format_ = VK_FORMAT_UNDEFINED;
    VkRenderPass          pass_ = VK_NULL_HANDLE;
    VkFramebuffer         framebuffer_ = VK_NULL_HANDLE;
    VkSampler             sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool      pool_ = VK_NULL_HANDLE;
    VkDescriptorSet       set_ = VK_NULL_HANDLE;
    VkPipelineLayout      layout_ = VK_NULL_HANDLE;
    VkPipeline            pipeline_ = VK_NULL_HANDLE;
    std::array<Buffer, 3> buffers_;                // one more than there are frames under way
    size_t                turn_ = 0;
    bool                  failed_ = false;         // said once, not in every frame
};

}  // namespace gws::renderer::gpu
