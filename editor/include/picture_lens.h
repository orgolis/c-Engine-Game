#pragma once
/**
 * @file picture_lens.h
 * @brief The lens and the shutter of the scene's camera: depth of field and motion blur.
 *
 * What they do is part of the scene's look (scene_look.h, LOOK_FOCUS… and LOOK_MOTION…), so a
 * scene has its own and an exported game shows it. vulkan_lens.h does the work.
 */

#include "vulkan/vulkan_lens.h"

#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

namespace gws::renderer::gpu {
class VulkanDevice;
class VulkanGBuffer;
class VulkanLightingPass;
}
namespace schizo::scene {
struct SceneLook;
}

namespace schizo::editor {

class PictureMotion;

class PictureLens {
public:
    /// Each frame, before it is drawn. `moving`: whether anything may be smeared at all; the
    /// editor's own camera is not, only the game's is.
    void look(const schizo::scene::SceneLook& look, bool moving);
    /// The motion picture is needed (PictureMotion::wanted()).
    bool motion() const { return look_.motion; }
    bool on() const { return look_.on(); }

    /// After upscaling, before exposure.
    void frame(gws::renderer::gpu::VulkanDevice& device, VkCommandBuffer cmd, const gws::renderer::gpu::VulkanLightingPass& lit,
               const gws::renderer::gpu::VulkanGBuffer& picture, const PictureMotion& motion, const glm::mat4& proj, float seconds);

    /// The pictures are made anew; the card has nothing to do.
    void resized() { lens_.forget_images(); }
    void shutdown() { lens_.destroy(); }

private:
    gws::renderer::gpu::VulkanLens lens_;
    gws::renderer::gpu::LensLook   look_;
};

/// The one of this program.
PictureLens& picture_lens();

}  // namespace schizo::editor
