#include "picture_upscale.h"
#include "picture_motion.h"

#include "vulkan/drawn_part.h"
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_g_buffer.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace schizo::editor {

PictureUpscale& picture_upscale() {
    static PictureUpscale one;
    return one;
}

PictureUpscale::Sizes PictureUpscale::sizes(const glm::vec2& panel, float scale, bool upscaling, bool held) const {
    const auto whole = [](const glm::vec2& v) { return glm::uvec2(glm::clamp(v + 0.5f, glm::vec2(64.0f), glm::vec2(8192.0f))); };
    const glm::uvec2 drawn = whole(panel * scale);
    held = held && !broken_;
    if (!held && (!upscaling || broken_ || scale > 0.99f || scale <= 0.0f)) return {drawn, drawn, false};
    // Whole blocks of 8, so that half of it and any part() of it is whole as well.
    return {held ? drawn / 8u * 8u : drawn, glm::max(whole(panel), drawn), held};
}

VkImageView PictureUpscale::resized(gws::renderer::gpu::VulkanDevice& device, VkImageView lit, const Sizes& sizes) {
    size_ = now_ = sizes.drawn;
    full_ = sizes.full;
    on_   = false;
    gws::renderer::gpu::drawn_part() = {};
    upscaler_.forget_images();
    if (size_ == full_ && !sizes.held) return lit;
    on_ = upscaler_.resize(&device, size_.x, size_.y, full_.x, full_.y);
    if (!on_) broken_ = true;
    return on_ ? upscaler_.get_view() : lit;
}

void PictureUpscale::part(float share) {
    gws::renderer::gpu::DrawnPart& p = gws::renderer::gpu::drawn_part();
    p.before = p.share();
    if (!on_ || share >= 1.0f) now_ = size_;
    else now_ = glm::clamp(glm::uvec2(glm::vec2(size_) * share / 8.0f + 0.5f) * 8u, glm::min(glm::uvec2(16), size_), size_);
    p.size = now_;
    p.of   = size_;
}

void PictureUpscale::camera(gws::renderer::gpu::CameraData& cam, uint64_t frame) {
    proj_ = cam.proj;
    if (!on_) return;
    shift_   = gws::renderer::gpu::shift_of(frame, gws::renderer::gpu::shift_steps(now_.x, full_.x));
    cam.proj = gws::renderer::gpu::shifted(cam.proj, shift_, now_.x, now_.y);
}

void PictureUpscale::frame(VkCommandBuffer cmd, VkImageView lit, const gws::renderer::gpu::VulkanGBuffer& picture, const PictureMotion& motion, float seconds,
                           float sharpness) {
    if (!on_) return;
    gws::renderer::gpu::VulkanUpscaler::Frame f;
    f.colour    = lit;
    f.depth     = picture.get_depth_view();
    f.motion    = motion.view();
    f.size      = now_;
    f.proj      = proj_;
    f.shift     = shift_;
    f.seconds   = seconds;
    f.sharpness = sharpness;
    f.anew      = !motion.last().goes_on();
    if (upscaler_.run(cmd, f) || broken_) return;
    spdlog::error("[upscaling] could not run; the picture is stretched from now on");
    broken_ = true;      // sizes() answers with the small one, and the pictures are made anew
}

}  // namespace schizo::editor
