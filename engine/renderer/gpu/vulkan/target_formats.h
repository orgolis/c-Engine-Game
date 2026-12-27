/**
 * @file target_formats.h
 * @brief What the pictures as large as the screen are stored in. Each one format, said once.
 *
 * Four bytes a pixel where eight show nothing more. Pictures with something in alpha, and those
 * that go on from their own last frame (TAA, the upscaler), stay at 16 bits a channel: a small
 * step towards the new frame would be rounded away there, and leave a trail.
 */
#pragma once

#include <vulkan/vulkan.h>

namespace gws::renderer::gpu {

/// The lit scene and copies of it, and the glow made from it. Has no alpha.
inline constexpr VkFormat kLitFormat = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
/// Normal, roughness, and whether there is a surface: tools/normal_target.glsl packs it.
inline constexpr VkFormat kNormalFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
/// The finished picture has what the screen has, eight bits a channel, and spaced as the eye
/// sees them: the card does it for linear values, else the tone mapping has.
constexpr VkFormat finished_format(bool linear) { return linear ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM; }

}  // namespace gws::renderer::gpu
