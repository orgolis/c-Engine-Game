/**
 * @file upscale_frame.h
 * @brief What the upscaler has to know about a frame, worked out without Vulkan.
 *
 * The camera is shifted by a part of a pixel in every frame, along a row that covers the
 * pixel evenly. So a small picture shows other points of the scene each time, and several of
 * them together hold more than one of its pixels can.
 *
 * AMD's FSR 3.1.4 (third_party/fsr3) gives the numbers and the layout of UpscaleConstants; its
 * ffx_fsr3upscaler.cpp works them out the same way. cameradepth_check looks at them.
 */
#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gws::renderer::gpu {

/// How many places the shift goes through before it begins again. More for a smaller picture.
inline int shift_steps(uint32_t width, uint32_t full_width) {
    const float r = static_cast<float>(full_width) / static_cast<float>(std::max(width, 1u));
    return std::max(1, static_cast<int>(8.0f * r * r));
}

/// The shift of a frame in pixels of the small picture, -0.5..0.5 (Halton 2, 3).
inline glm::vec2 shift_of(uint64_t frame, int steps) {
    const auto halton = [](uint32_t i, uint32_t base) {
        float f = 1.0f, r = 0.0f;
        for (; i > 0; i /= base) {
            f /= static_cast<float>(base);
            r += f * static_cast<float>(i % base);
        }
        return r;
    };
    const uint32_t i = static_cast<uint32_t>(frame % static_cast<uint64_t>(std::max(steps, 1))) + 1u;
    return {halton(i, 2) - 0.5f, halton(i, 3) - 0.5f};
}

/// The projection that draws everything `shift` pixels further to the right and down.
inline glm::mat4 shifted(const glm::mat4& proj, const glm::vec2& shift, uint32_t width, uint32_t height) {
    glm::mat4 m(1.0f);
    m[3][0] = 2.0f * shift.x / static_cast<float>(std::max(width, 1u));
    m[3][1] = 2.0f * shift.y / static_cast<float>(std::max(height, 1u));
    return m * proj;
}

/// cbFSR3UPSCALER_t in third_party/fsr3/fsr3upscaler/ffx_fsr3upscaler_callbacks_glsl.h.
struct UpscaleConstants {
    glm::ivec2 size{0}, size_before{0};
    glm::ivec2 full{0}, full_before{0};
    glm::ivec2 size_max{0}, full_max{0};
    glm::vec4  depth_to_view{0.0f};
    glm::vec2  shift{0.0f}, shift_before{0.0f};
    glm::vec2  motion_scale{0.0f}, smaller{1.0f};
    glm::vec2  motion_without_shift{0.0f};
    float      tan_half_width = 1.0f;
    float      steps = 0.0f;
    float      seconds = 0.0f;
    float      exposure_change = 1.0f;
    float      metres = 1.0f;
    float      frame = 0.0f;               // since the last cut
    float      velocity = 1.0f;
    float      reactive = 1.0f;
    float      shading_change = 1.0f;
    float      added_per_frame = 1.0f / 3.0f;
    float      after_uncovering = -1.0f / 3.0f;
    float      pad[3]{};
};
static_assert(sizeof(UpscaleConstants) == 160);

/// The next frame's: `size` of pictures that are `size_max` large. `proj`: the camera's without the shift, depth 1 near and 0 far.
inline void next_frame(UpscaleConstants& c, const glm::ivec2& size, const glm::ivec2& size_max, const glm::ivec2& full, const glm::mat4& proj,
                       const glm::vec2& shift, float seconds, bool anew) {
    c.size_before  = c.size;
    c.full_before  = c.full;
    c.shift_before = c.shift;
    c.size     = size;
    c.size_max = size_max;
    c.full = c.full_max = full;
    c.shift = shift;
    // depth = (a * z + b) / -z, so the distance -z is b / (depth + a)
    c.depth_to_view  = {-proj[2][2], proj[3][2], 1.0f / proj[0][0], 1.0f / std::abs(proj[1][1])};
    c.tan_half_width = 1.0f / std::abs(proj[0][0]);
    // The motion pass writes this place less the last one, in parts of the picture; asked for is the way back.
    c.motion_scale = glm::vec2(-1.0f);
    c.smaller      = glm::vec2(size) / glm::vec2(full);
    c.seconds      = std::clamp(seconds, 0.0f, 1.0f);
    const auto steps = static_cast<float>(shift_steps(static_cast<uint32_t>(size.x), static_cast<uint32_t>(full.x)));
    if (anew || c.steps == 0.0f) c.steps = steps;
    else if (steps != c.steps) c.steps += steps > c.steps ? 1.0f : -1.0f;
    c.frame = anew ? 0.0f : c.frame + 1.0f;
}

}  // namespace gws::renderer::gpu
