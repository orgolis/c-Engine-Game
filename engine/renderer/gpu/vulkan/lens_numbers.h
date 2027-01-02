#pragma once
/**
 * @file lens_numbers.h
 * @brief What the lens of vulkan_lens.h is told for a frame, worked out without a graphics card.
 */

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gws::renderer::gpu {

struct LensLook {
    bool  focus = false;           // what is nearer or farther than the focus is blurred
    float distance = 0.0f;         // in m; 0: whatever is in the middle of the picture
    float strength = 0.3f;         // 0..1
    float strength_front = 1.0f;   // of that, for what is in front of the focus: 0 keeps a weapon in the hand sharp
    bool  motion = false;          // what moves is smeared along its way
    float shutter = 0.5f;          // 0..1: how much of a 60th of a second is seen at once

    bool on() const { return focus || motion; }
    bool operator==(const LensLook&) const = default;
};

/// The push constants of tools/lens.glsl.
struct LensNumbers {
    glm::vec4 depth{0.0f}, size{0.0f}, share{1.0f}, blur{0.0f}, move{0.0f};
};

inline constexpr float kWidestBlur = 0.025f;    // a point's radius, in parts of the picture's height
inline constexpr float kLongestMove = 0.06f;    // the same for a way

/// The two numbers that make 1 / distance of a depth: (z + x) * y. Zero for a projection without perspective.
inline glm::vec2 near_from_depth(const glm::mat4& proj) {
    if (proj[2][3] == 0.0f || proj[3][2] == 0.0f) return glm::vec2(0.0f);
    // clip z = P22 * z + P32 and w = -z, so depth = P32 / distance - P22.
    return {proj[2][2], 1.0f / proj[3][2]};
}

inline LensNumbers lens_numbers(const LensLook& look, const glm::uvec2& size, const glm::vec2& share, const glm::mat4& proj, const glm::vec2& shift, float seconds,
                                bool anew) {
    LensNumbers n;
    const glm::vec2 full(size), half = glm::max(glm::vec2(size / 2u), glm::vec2(1.0f));
    const float     widest = kWidestBlur * half.y, longest = kLongestMove * full.y;
    n.depth = glm::vec4(near_from_depth(proj), 0.5f * shift);
    n.size  = glm::vec4(full, half);
    n.share = glm::vec4(share, std::ceil(widest) + 1.0f, std::ceil(0.5f * longest) + 1.0f);
    // At full strength a far wall behind somebody at 8 m is as blurred as it gets, at 0.5 behind somebody at 2 m.
    const float strength = std::clamp(look.strength, 0.0f, 1.0f), s = strength * strength * 8.0f * widest;
    n.blur = glm::vec4(s, s * std::clamp(look.strength_front, 0.0f, 1.0f), widest, look.distance > 0.0f ? 1.0f / std::max(look.distance, 0.05f) : 0.0f);
    // The same length whatever the frame rate: a frame's motion is that of its own time.
    const float open = std::clamp(look.shutter, 0.0f, 1.0f) / 60.0f;
    n.move = glm::vec4(seconds > 1e-4f ? std::min(open / seconds, 8.0f) : 0.0f, longest, anew ? 1.0f : 1.0f - std::exp(-std::max(seconds, 0.0f) / 0.12f), 0.0f);
    return n;
}

}  // namespace gws::renderer::gpu
