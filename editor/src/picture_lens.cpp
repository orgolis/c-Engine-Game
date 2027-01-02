#include "picture_lens.h"
#include "photo_mode.h"
#include "picture_motion.h"
#include "picture_upscale.h"
#include "scene_look.h"

#include "vulkan/drawn_part.h"
#include "vulkan/target_formats.h"
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_g_buffer.h"
#include "vulkan/vulkan_lighting_pass.h"

namespace schizo::editor {

PictureLens& picture_lens() {
    static PictureLens one;
    return one;
}

void PictureLens::look(const schizo::scene::SceneLook& look, bool moving) {
    look_.focus          = look.focus;
    look_.distance       = look.focus_distance;
    look_.strength       = look.focus_strength;
    look_.strength_front = look.focus_front;
    look_.motion         = look.motion && moving;
    look_.shutter        = look.motion_amount;
    photo_mode().lens(look_);
}

void PictureLens::frame(gws::renderer::gpu::VulkanDevice& device, VkCommandBuffer cmd, const gws::renderer::gpu::VulkanLightingPass& lit,
                        const gws::renderer::gpu::VulkanGBuffer& picture, const PictureMotion& motion, const glm::mat4& proj, float seconds) {
    if (!on()) return;
    const PictureUpscale& large = picture_upscale();
    const bool whole = motion.last().goes_on();      // false: the last picture was of something else
    gws::renderer::gpu::VulkanLens::Frame f;
    f.picture      = large.on() ? large.image() : lit.get_output_image();
    f.format       = large.on() ? gws::renderer::gpu::VulkanUpscaler::kFormat : gws::renderer::gpu::kLitFormat;
    f.picture_view = large.on() ? large.view() : lit.get_output_view();
    f.size         = large.on() ? large.full() : glm::uvec2(picture.get_width(), picture.get_height());
    f.depth        = picture.get_depth_view();
    f.motion       = whole ? motion.view() : VK_NULL_HANDLE;
    f.share        = gws::renderer::gpu::drawn_part().share();
    f.proj         = proj;
    f.shift        = large.shift();
    f.seconds      = seconds;
    f.anew         = motion.view() && !whole;
    lens_.run(&device, cmd, f, look_);
}

}  // namespace schizo::editor
