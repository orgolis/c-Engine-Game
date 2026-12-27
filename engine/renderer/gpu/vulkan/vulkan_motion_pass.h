/**
 * @file vulkan_motion_pass.h
 * @brief How far each point of the picture has come on the screen since the last frame.
 *
 * Upscaling and everything else that goes on from the last picture asks for this. The
 * G-buffer knows nothing of it: the pass works from the finished depth, and nothing is made
 * or recorded until somebody wants the motion.
 *
 *   1. the camera   every point, as if it stood still (motion_camera.frag)
 *   2. what moved   drawn again over that (motion_object.frag): DrawItem::moved, with the
 *                   frame's list of ways (SceneDraws::moves). A character with the pose it
 *                   had in the last frame (Mesh::shape_before)
 *
 * The picture holds this frame's place less the last one's, in parts of the screen (x to the
 * right, y down): RG16F. It is ready to be read by a shader afterwards.
 */
#pragma once

#include "gpu_memory.h"

#include "last_view.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gws::renderer::gpu {

class VulkanDevice;
struct DrawItem;

class VulkanMotionPass {
public:
    static constexpr VkFormat kFormat = VK_FORMAT_R16G16_SFLOAT;

    /// The G-buffer's depth, ready to be read by a shader.
    struct Depth {
        VkImageView view = VK_NULL_HANDLE;
        uint32_t    width = 0, height = 0;
    };

    VulkanMotionPass() = default;
    ~VulkanMotionPass() { destroy(); }
    VulkanMotionPass(const VulkanMotionPass&) = delete;
    VulkanMotionPass& operator=(const VulkanMotionPass&) = delete;

    /// Once a frame at most, after the geometry. `shift`: what the picture was drawn with beside
    /// `camera`, in clip space; it is not motion. `eye`: the one the G-buffer chose its levels of
    /// detail with. `draws`: those that did not move are passed over. False when something could
    /// not be made; get_view() is null then.
    bool run(VulkanDevice* device, VkCommandBuffer cmd, const Depth& depth, const LastView& camera, const glm::vec2& shift, const glm::vec3& eye,
             const std::vector<DrawItem>& draws, const std::vector<glm::mat4>& moves);

    /// The motion as colours over a finished picture (RGBA16F, ready to be read, before and after),
    /// in the same frame after run(). `picture` stays the same until forget_target().
    void show(VkCommandBuffer cmd, VkImageView picture, VkFormat format, uint32_t width, uint32_t height);

    VkImageView get_view() const { return view_; }
    VkImage     get_image() const { return image_; }
    /// How many were drawn again the last time.
    uint32_t    drawn() const { return drawn_; }

    /// The depth is about to be made anew, or nobody wants the motion any more. The card has
    /// nothing left to do.
    void forget_target();
    void destroy();

private:
    struct Buffer {
        VkBuffer        buffer = VK_NULL_HANDLE;
        GpuMemory       memory = VK_NULL_HANDLE;
        void*           at = nullptr;
        VkDeviceSize    room = 0;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkImageView     depth = VK_NULL_HANDLE;      // the one its set names
    };
    bool make();
    bool make_target(const Depth& depth);
    bool fill(Buffer& b, const Depth& depth, const LastView& camera, const std::vector<glm::mat4>& moves);
    bool make_show(VkImageView picture, VkFormat format, uint32_t width, uint32_t height);
    enum class What { Camera, Objects, ObjectsClamped, Skinned, SkinnedClamped, Show };
    VkPipeline pipeline(What what);

    VulkanDevice*         device_ = nullptr;
    VkRenderPass          pass_ = VK_NULL_HANDLE;
    VkSampler             sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool      pool_ = VK_NULL_HANDLE;
    VkPipelineLayout      layout_ = VK_NULL_HANDLE;
    VkPipeline            camera_ = VK_NULL_HANDLE, objects_ = VK_NULL_HANDLE, objects_clamp_ = VK_NULL_HANDLE;
    VkPipeline            skinned_ = VK_NULL_HANDLE, skinned_clamp_ = VK_NULL_HANDLE;
    VkImage               image_ = VK_NULL_HANDLE;
    GpuMemory        memory_ = VK_NULL_HANDLE;
    VkImageView           view_ = VK_NULL_HANDLE;
    VkFramebuffer         framebuffer_ = VK_NULL_HANDLE;
    uint32_t              width_ = 0, height_ = 0;
    VkRenderPass          show_pass_ = VK_NULL_HANDLE;
    VkFramebuffer         show_framebuffer_ = VK_NULL_HANDLE;
    VkDescriptorSet       show_set_ = VK_NULL_HANDLE;
    VkPipeline            show_ = VK_NULL_HANDLE;
    std::array<Buffer, 3> buffers_;                // one more than there are frames under way
    size_t                turn_ = 0;
    uint32_t              drawn_ = 0;
    bool                  failed_ = false;         // said once, not in every frame
};

}  // namespace gws::renderer::gpu
