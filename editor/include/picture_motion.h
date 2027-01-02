#pragma once
/**
 * @file picture_motion.h
 * @brief How the picture moves from frame to frame: when it is wanted, and what tells it that
 *        the last picture says nothing about this one.
 *
 * Nothing is made or recorded until somebody wants it: upscaling (picture_upscale.h), motion blur (picture_lens.h), and the
 * live switch MotionView (View > Debug switches, GWS_MOTION_VIEW=1), which shows it as colours.
 * vulkan_motion_pass.h says what is in the picture.
 */

#include "vulkan/last_view.h"
#include "vulkan/vulkan_motion_pass.h"
#include "vulkan/vulkan_render_graph.h"

#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

#include <memory>
#include <vector>

namespace gws::renderer::gpu {
class VulkanDevice;
class VulkanGBuffer;
class VulkanPostProcessing;
}

namespace schizo::editor {

class PictureMotion {
public:
    /// At every frame that draws the scene, after its geometry. Another `scene`, or Play that
    /// begins or ends, is another picture. `camera` as it was drawn with, `proj` and `shift` from picture_upscale.h.
    void frame(gws::renderer::gpu::VulkanDevice& device, VkCommandBuffer cmd, const std::shared_ptr<const void>& scene, bool playing,
               const gws::renderer::gpu::VulkanGBuffer& picture, const gws::renderer::gpu::CameraData& camera, const glm::mat4& proj, const glm::vec2& shift,
               const std::vector<gws::renderer::gpu::DrawItem>& draws, const std::vector<glm::mat4>& moves);
    /// Over the finished picture, when the switch is on.
    void show(VkCommandBuffer cmd, const gws::renderer::gpu::VulkanPostProcessing& picture);

    /// Whether anybody does. Characters keep their last pose then.
    static bool wanted();
    /// A frame that does not draw the scene, or a world that was moved under the camera.
    void cut() { last_.forget(); }
    /// The pictures are made anew; the card has nothing to do.
    void resized();
    /// Before the device goes.
    void shutdown() { pass_.destroy(); }

    const gws::renderer::gpu::LastView& last() const { return last_; }
    /// This frame's motion, ready to be read by a shader; null when there is none.
    VkImageView view() const { return ran_ ? pass_.get_view() : VK_NULL_HANDLE; }

private:
    gws::renderer::gpu::LastView         last_;
    gws::renderer::gpu::VulkanMotionPass pass_;
    std::weak_ptr<const void>            scene_;
    bool                                 playing_ = false;
    bool                                 ran_ = false;      // in this frame
};

/// The one of this program.
PictureMotion& picture_motion();

}  // namespace schizo::editor
