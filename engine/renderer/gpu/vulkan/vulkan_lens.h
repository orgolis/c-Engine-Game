#pragma once
/**
 * @file vulkan_lens.h
 * @brief What a camera's lens and shutter do to the picture: what is out of focus is blurred, what
 *        moves is smeared.
 *
 * Works on the lit picture at its full size, after upscaling and before exposure and bloom, so that
 * bright points become bright discs. The result is put back into the picture it came from: what
 * reads that needs to know nothing, and the lens can come and go from one frame to the next.
 *
 * Out of focus: half the size, every point as a disc; what is in front of the focus lies over what
 * is behind it. Motion: the picture of vulkan_motion_pass.h. Nothing is made before it is wanted,
 * and nothing runs while it is off.
 *
 * Glass, particles and water are not in the G-buffer's depth: they are as sharp as what is behind them.
 */

#include "gpu_memory.h"
#include "lens_numbers.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>

namespace gws::renderer::gpu {

class VulkanDevice;

class VulkanLens {
public:
    struct Frame {
        VkImage     picture = VK_NULL_HANDLE;     // lit, HDR, ready to be read by a shader; may be copied to
        VkFormat    format = VK_FORMAT_UNDEFINED; // its
        VkImageView picture_view = VK_NULL_HANDLE;
        glm::uvec2  size{0};                      // of it
        VkImageView depth  = VK_NULL_HANDLE;      // the G-buffer's; ready to be read
        VkImageView motion = VK_NULL_HANDLE;      // VulkanMotionPass::get_view(); null: no smearing in this frame
        glm::vec2   share{1.0f};                  // how much of those two is drawn
        glm::mat4   proj{1.0f};                   // without upscaling's shift
        glm::vec2   shift{0.0f};                  // that, in clip space
        float       seconds = 0.0f;               // since the last frame
        bool        anew    = false;              // another camera: its focus is there at once
    };

    VulkanLens() = default;
    ~VulkanLens() { destroy(); }
    VulkanLens(const VulkanLens&) = delete;
    VulkanLens& operator=(const VulkanLens&) = delete;

    /// Once a frame, outside of a render pass. False when it could not be made.
    bool run(VulkanDevice* device, VkCommandBuffer cmd, const Frame& frame, const LensLook& look);

    /// Before pictures of another size come: lets go of everything of that size. The card has nothing to do.
    void forget_images();
    void destroy();
    uint64_t bytes() const { return bytes_; }

private:
    enum Img : uint8_t { kFocus, kSmall, kSpreadTiles, kSpreadAround, kBehind, kFront, kMoveTiles, kMoveAround, kResult, kImages };
    struct Image {
        VkImage     image = VK_NULL_HANDLE;
        GpuMemory   memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        glm::uvec2  size{0};
    };
    static constexpr uint32_t kSteps = 9;

    bool make();
    bool make_image(Img which, VkFormat format, const glm::uvec2& size);
    bool make_images(const glm::uvec2& size);
    void write_sets(const Frame& f);
    void step(VkCommandBuffer cmd, uint32_t which, const glm::uvec2& size) const;
    void put_back(VkCommandBuffer cmd, const Frame& f) const;

    VulkanDevice*                                      device_ = nullptr;
    std::array<Image, kImages>                         images_{};
    std::array<VkDescriptorSetLayout, kSteps>          set_layouts_{};
    std::array<VkPipelineLayout, kSteps>               layouts_{};
    std::array<VkPipeline, kSteps>                     pipelines_{};
    std::array<VkDescriptorSet, kSteps>                sets_{};
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkSampler        linear_ = VK_NULL_HANDLE, point_ = VK_NULL_HANDLE;
    glm::uvec2       size_{0};
    std::array<VkImageView, 3> given_{};               // the ones the sets name
    uint64_t         bytes_ = 0;
    bool             fresh_ = false, focused_ = false, failed_ = false;
};

}  // namespace gws::renderer::gpu
