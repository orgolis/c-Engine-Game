/**
 * @file vulkan_upscaler.h
 * @brief A full-size picture out of a smaller one and the frames before it.
 *
 * AMD's FSR 3.1.4 upscaler as eight compute steps in the frame's own command buffer. Its
 * shaders lie in tools/fsr3 (MIT) and are compiled like all others (tools/upscale_*.comp);
 * what its SDK does on the CPU is here and in upscale_frame.h. So it runs wherever the
 * renderer does, and no DLL comes with a game.
 *
 * It wants the lit picture before exposure and bloom, the depth, how the picture moves
 * (vulkan_motion_pass.h), and a camera that was shifted (upscale_frame.h). Nothing is made
 * until the first run.
 */
#pragma once

#include "gpu_memory.h"

#include "upscale_frame.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>

namespace gws::renderer::gpu {

class VulkanDevice;

class VulkanUpscaler {
public:
    static constexpr VkFormat kFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

    struct Frame {
        VkImageView colour = VK_NULL_HANDLE;      // lit, HDR; ready to be read by a shader
        VkImageView depth  = VK_NULL_HANDLE;      // the G-buffer's; ready to be read
        VkImageView motion = VK_NULL_HANDLE;      // VulkanMotionPass::get_view()
        glm::uvec2  size{0};                      // how much of them is drawn; 0: all
        glm::mat4   proj{1.0f};                   // without the shift
        glm::vec2   shift{0.0f};                  // in pixels of the small picture (shift_of)
        float       seconds   = 0.0f;             // since the last frame
        float       sharpness = 0.5f;             // 0..1
        bool        anew      = false;            // nothing of the last frame belongs to this one
    };

    VulkanUpscaler() = default;
    ~VulkanUpscaler() { destroy(); }
    VulkanUpscaler(const VulkanUpscaler&) = delete;
    VulkanUpscaler& operator=(const VulkanUpscaler&) = delete;

    /// The images for a picture of `width` x `height` that becomes one of `full_width` x
    /// `full_height`. The card has nothing to do. False when they could not be made.
    bool resize(VulkanDevice* device, uint32_t width, uint32_t height, uint32_t full_width, uint32_t full_height);

    /// Once a frame, outside of a render pass. The views stay the same until resize().
    bool run(VkCommandBuffer cmd, const Frame& frame);

    /// The large picture, ready to be read by a fragment shader after run().
    VkImageView get_view() const { return images_[kOutput].view; }
    VkImage     get_image() const { return images_[kOutput].image; }
    bool        ready() const { return images_[kOutput].view != VK_NULL_HANDLE; }
    uint64_t    bytes() const { return bytes_; }

    /// Lets go of the images; the card has nothing to do.
    void forget_images();
    void destroy();

private:
    enum Img : uint8_t {
        kAccumulation0, kAccumulation1, kLuma0, kLuma1, kHistory0, kHistory1, kBig0, kBig1,
        kBetween, kShading, kLocks, kMips, kFar, kReactive, kDilatedMotion, kDilatedDepth, kBeforeDepth,
        kAtomic, kLut, kNothing, kInfo, kOutput,
        kImages
    };
    struct Image {
        VkImage        image = VK_NULL_HANDLE;
        GpuMemory      memory = VK_NULL_HANDLE;
        VkImageView    view = VK_NULL_HANDLE;      // all levels
        uint32_t       levels = 1;
    };
    static constexpr uint32_t kSteps = 8;

    bool make();
    bool make_image(Img which, VkFormat format, uint32_t w, uint32_t h, uint32_t levels = 1);
    bool write_sets(const Frame& f);
    void clear(VkCommandBuffer cmd, Img which, const VkClearColorValue& to) const;

    VulkanDevice*                                   device_ = nullptr;
    std::array<Image, kImages>                      images_{};
    std::array<VkImageView, 6>                      levels_{};             // of kMips, one each
    std::array<VkDescriptorSetLayout, kSteps>       set_layouts_{};
    std::array<VkPipelineLayout, kSteps>            layouts_{};
    std::array<VkPipeline, kSteps>                  pipelines_{};
    std::array<std::array<VkDescriptorSet, kSteps>, 2> sets_{};            // the two of each turn change places
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkSampler        linear_ = VK_NULL_HANDLE, point_ = VK_NULL_HANDLE;
    VkBuffer         constants_ = VK_NULL_HANDLE;
    GpuMemory        constants_memory_ = VK_NULL_HANDLE;
    UpscaleConstants numbers_;
    glm::ivec2       size_{0}, full_{0};
    std::array<VkImageView, 3> given_{};                                   // the ones the sets name
    uint32_t         turn_ = 0;
    uint64_t         bytes_ = 0;
    bool             fresh_ = false, failed_ = false;
};

}  // namespace gws::renderer::gpu
