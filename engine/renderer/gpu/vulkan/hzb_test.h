/**
 * @file hzb_test.h
 * @brief Is a box hidden behind what an earlier frame showed?
 *
 * The test VulkanHzbCuller makes for every draw, without Vulkan, so that
 * cameradepth_check can ask it. The depths are the camera's (camera_depth.h):
 * nearer is greater.
 */
#pragma once

#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace gws::renderer::gpu {

enum class HzbVerdict : uint8_t {
    Visible,        ///< in front of something, or too close to say
    Hidden,         ///< all of it lies behind what was seen there
    OffScreen,      ///< wholly off that frame's screen: nothing is known about it
    PartlyOff,      ///< partly off it: nothing is known about that part
    AtTheEye,       ///< it reaches behind the eye or in front of the near plane
};

/// `furthest`: width * height depths, each the furthest of its part of the screen;
/// `view_proj`: the matrix of the frame they are from.
inline HzbVerdict hzb_test_box(const float* furthest, uint32_t width, uint32_t height,
                               const glm::mat4& view_proj, const glm::vec3& mn, const glm::vec3& mx) {
    constexpr float kInf = std::numeric_limits<float>::infinity();
    glm::vec2 lo(kInf), hi(-kInf);
    float nearest = -kInf;
    for (int c = 0; c < 8; ++c) {
        const glm::vec4 clip = view_proj * glm::vec4((c & 1) ? mx.x : mn.x, (c & 2) ? mx.y : mn.y, (c & 4) ? mx.z : mn.z, 1.0f);
        if (clip.w <= 0.0f) return HzbVerdict::AtTheEye;
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        lo = glm::min(lo, glm::vec2(ndc));
        hi = glm::max(hi, glm::vec2(ndc));
        nearest = std::max(nearest, ndc.z);
    }
    // Off that screen -- wholly or in part -- is NOT hidden: the picture is a
    // frame or two old and knows nothing about what lay outside its view. The
    // draws tested here already passed THIS frame's frustum, so a box off the old
    // screen is one the camera has turned or moved toward.
    if (hi.x < -1.0f || lo.x > 1.0f || hi.y < -1.0f || lo.y > 1.0f || nearest < 0.0f) return HzbVerdict::OffScreen;
    if (lo.x < -1.0f || hi.x > 1.0f || lo.y < -1.0f || hi.y > 1.0f) return HzbVerdict::PartlyOff;
    if (nearest > 1.0f) return HzbVerdict::AtTheEye;

    const float w = static_cast<float>(width), h = static_cast<float>(height);
    const int   last_x = static_cast<int>(width) - 1, last_y = static_cast<int>(height) - 1;
    const int   x0 = std::clamp(static_cast<int>(std::floor((lo.x * 0.5f + 0.5f) * w)), 0, last_x);
    const int   y0 = std::clamp(static_cast<int>(std::floor((lo.y * 0.5f + 0.5f) * h)), 0, last_y);
    const int   x1 = std::clamp(static_cast<int>(std::floor((hi.x * 0.5f + 0.5f) * w)), 0, last_x);
    const int   y1 = std::clamp(static_cast<int>(std::floor((hi.y * 0.5f + 0.5f) * h)), 0, last_y);
    float region = 1.0f;   // the furthest that was seen where the box is
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) region = std::min(region, furthest[static_cast<size_t>(y) * width + static_cast<size_t>(x)]);
    // Behind it by a thousandth of the distance, for the rounding: a box's own
    // front must not hide it.
    return nearest < region * (1.0f - 1e-3f) ? HzbVerdict::Hidden : HzbVerdict::Visible;
}

}  // namespace gws::renderer::gpu
