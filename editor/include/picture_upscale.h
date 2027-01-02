#pragma once
/**
 * @file picture_upscale.h
 * @brief The scene drawn small and shown large: when that happens, and the camera's shift for it.
 *
 * With a render scale below 100 % and RenderSettings::upscaling, everything up to exposure is
 * drawn at the small size, vulkan_upscaler.h makes the full-size picture out of it, and bloom,
 * tone map and the rest work on that. Without it the small picture is stretched.
 * With RenderSettings::hold_fps the size changes from frame to frame (held_rate.h).
 */

#include "vulkan/vulkan_render_graph.h"
#include "vulkan/vulkan_upscaler.h"

#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

#include <cmath>
#include <cstdint>

namespace gws::renderer::gpu {
class VulkanDevice;
class VulkanGBuffer;
}

namespace schizo::editor {

class PictureMotion;

class PictureUpscale {
public:
    struct Sizes {
        glm::uvec2 drawn, full;      // the scene's pictures, and the one shown
        bool       held = false;     // the drawn part changes (held_rate.h)
        bool operator==(const Sizes&) const = default;
    };
    /// For a panel of that size in pixels and the settings of RenderSettings. The same twice
    /// when nothing is to be upscaled.
    Sizes sizes(const glm::vec2& panel, float scale, bool upscaling, bool held) const;

    /// The scene's pictures were made anew; the card has nothing to do. What post-processing
    /// has to read: the large picture, or `lit` itself.
    VkImageView resized(gws::renderer::gpu::VulkanDevice& device, VkImageView lit, const Sizes& sizes);

    /// Before camera(): how much of each side this frame fills, 0..1. In steps of 8 pixels.
    void part(float share);
    /// What part() made of it.
    const glm::uvec2& drawn() const { return now_; }

    bool on() const { return on_; }
    /// The large picture, while it is on.
    VkImage           image() const { return upscaler_.get_image(); }
    VkImageView       view() const { return upscaler_.get_view(); }
    const glm::uvec2& full() const { return full_; }

    /// Shifts the frame's camera by a part of a pixel. Everything that draws takes it from then on.
    void camera(gws::renderer::gpu::CameraData& cam, uint64_t frame);
    /// VulkanGBuffer::set_texture_bias: textures as fine as the large picture can show, and one
    /// step more, which the shifted frames put together again.
    float texture_bias() const { return on_ ? std::log2(static_cast<float>(now_.x) / static_cast<float>(full_.x)) - 1.0f : 0.0f; }
    /// The projection before that, and the shift in clip space.
    const glm::mat4& steady_proj() const { return proj_; }
    glm::vec2        shift() const { return on_ ? 2.0f * shift_ / glm::vec2(now_) : glm::vec2(0.0f); }

    /// After everything that adds light to the scene, before exposure.
    void frame(VkCommandBuffer cmd, VkImageView lit, const gws::renderer::gpu::VulkanGBuffer& picture, const PictureMotion& motion, float seconds,
               float sharpness);

    void shutdown() { upscaler_.destroy(); }

private:
    gws::renderer::gpu::VulkanUpscaler upscaler_;
    glm::uvec2 size_{0}, now_{0}, full_{0};
    glm::mat4  proj_{1.0f};
    glm::vec2  shift_{0.0f};
    bool       on_ = false, broken_ = false;
};

/// The one of this program.
PictureUpscale& picture_upscale();

}  // namespace schizo::editor
