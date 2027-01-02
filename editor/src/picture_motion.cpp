#include "picture_motion.h"
#include "picture_lens.h"
#include "picture_upscale.h"

#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_g_buffer.h"
#include "vulkan/vulkan_post_processing.h"

#include "profiler/live_switches.h"

namespace schizo::editor {

PictureMotion& picture_motion() {
    static PictureMotion one;
    return one;
}

bool PictureMotion::wanted() { return picture_upscale().on() || picture_lens().motion() || ::gws::live::on(::gws::live::MotionView); }

void PictureMotion::frame(gws::renderer::gpu::VulkanDevice& device, VkCommandBuffer cmd, const std::shared_ptr<const void>& scene, bool playing,
                          const gws::renderer::gpu::VulkanGBuffer& picture, const gws::renderer::gpu::CameraData& camera, const glm::mat4& proj,
                          const glm::vec2& shift,
                          const std::vector<gws::renderer::gpu::DrawItem>& draws, const std::vector<glm::mat4>& moves) {
    if (scene_.lock() != scene || playing_ != playing) {
        cut();
        scene_   = scene;
        playing_ = playing;
    }
    last_.frame(proj * camera.view, camera.position);
    ran_ = wanted() &&
           pass_.run(&device, cmd, {picture.get_depth_view(), picture.get_width(), picture.get_height()}, last_, shift, camera.position, draws, moves);
}

void PictureMotion::show(VkCommandBuffer cmd, const gws::renderer::gpu::VulkanPostProcessing& picture) {
    if (ran_ && ::gws::live::on(::gws::live::MotionView)) pass_.show(cmd, picture.get_output_image(), picture.output_format(), picture.output_width(), picture.output_height());
}

void PictureMotion::resized() {
    pass_.forget_target();
    cut();
}

}  // namespace schizo::editor
