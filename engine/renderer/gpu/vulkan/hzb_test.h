/**
 * @file hzb_test.h
 * @brief Is a box hidden behind what an earlier frame showed?
 *
 * The test VulkanHzbCuller makes for every draw, without Vulkan, so that
 * cameradepth_check can ask it. The depths are the camera's (camera_depth.h):
 * nearer is greater. tools/gpu_instances_cull.comp asks the same for every plant.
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

/// Where the camera is now, seen from where it saw that frame.
///
/// Turning on the spot uncovers nothing: what lay behind a thing still does. Moving does.
/// The line from the new place to a box passes the thing that hid it a little further
/// over, the more the nearer the thing is. If that one ends before there, the box shows.
/// So a box counts as hidden only when everything between it and that place is in front
/// of it as well.
struct HzbMoved {
    glm::vec3 by{0.0f};             ///< metres to the right, up and ahead
    float     a = 0.0f, b = 0.0f;   ///< of that frame's projection: a depth d is b / (d + a) metres away
    glm::vec2 lens{0.0f};           ///< its scale across and up
    bool      any = false;

    /// How far over the line to a box at `x` or `y` (-1 .. 1) passes a thing at that depth, in
    /// the same measure. Nearer than 1.5 m is mostly what the player holds, and that comes
    /// along: it counts as that far away.
    float over_x(float x, float depth) const { return (lens.x * by.x - x * by.z) / away(depth); }
    float over_y(float y, float depth) const { return (lens.y * by.y - y * by.z) / away(depth); }
    float away(float depth) const { return std::max(b / std::max(depth + a, 1e-12f), 1.5f); }
};

/// `view`, `proj`: that frame's; `eye`: where the camera is now. Without perspective nothing shifts.
inline HzbMoved hzb_moved(const glm::mat4& view, const glm::mat4& proj, const glm::vec3& eye) {
    HzbMoved m;
    if (std::abs(proj[2][3] + 1.0f) > 1e-4f) return m;
    const glm::vec3 to(view * glm::vec4(eye, 1.0f));
    m.by   = glm::vec3(to.x, to.y, -to.z);
    m.a    = proj[2][2];
    m.b    = proj[3][2];
    m.lens = glm::vec2(proj[0][0], proj[1][1]);
    m.any  = glm::dot(m.by, m.by) > 1e-6f;   // (a millimetre is a hand's tremor)
    return m;
}

/// `furthest`: width * height depths, each the furthest of its part of the screen;
/// `view_proj`: the matrix of the frame they are from.
inline HzbVerdict hzb_test_box(const float* furthest, uint32_t width, uint32_t height,
                               const glm::mat4& view_proj, const glm::vec3& mn, const glm::vec3& mx,
                               const HzbMoved& moved = {}) {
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
    const auto seen = [&](int x, int y) { return furthest[static_cast<size_t>(y) * width + static_cast<size_t>(x)]; };
    // Behind all that was seen from one corner to the other? By a thousandth of the
    // distance, for the rounding: a box's own front must not hide it.
    const auto behind = [&](int from_x, int from_y, int to_x, int to_y) {
        for (int y = from_y; y <= to_y; ++y)
            for (int x = from_x; x <= to_x; ++x)
                if (!(nearest < seen(x, y) * (1.0f - 1e-3f))) return false;
        return true;
    };
    if (!behind(x0, y0, x1, y1)) return HzbVerdict::Visible;
    if (!moved.any) return HzbVerdict::Hidden;

    // And behind all that the lines to it pass, on the side where they do.
    float left = lo.x, right = hi.x, low = lo.y, high = hi.y;
    for (int y = y0; y <= y1; ++y) {
        left  = std::min(left, lo.x + moved.over_x(lo.x, seen(x0, y)));
        right = std::max(right, hi.x + moved.over_x(hi.x, seen(x1, y)));
    }
    for (int x = x0; x <= x1; ++x) {
        low  = std::min(low, lo.y + moved.over_y(lo.y, seen(x, y0)));
        high = std::max(high, hi.y + moved.over_y(hi.y, seen(x, y1)));
    }
    if (left < -1.0f || right > 1.0f || low < -1.0f || high > 1.0f) return HzbVerdict::Visible;   // beside that picture nothing is known
    const int fx = std::max(static_cast<int>(std::floor((left * 0.5f + 0.5f) * w)), 0), fy = std::max(static_cast<int>(std::floor((low * 0.5f + 0.5f) * h)), 0);
    const int tx = std::min(static_cast<int>(std::floor((right * 0.5f + 0.5f) * w)), last_x), ty = std::min(static_cast<int>(std::floor((high * 0.5f + 0.5f) * h)), last_y);
    return behind(fx, fy, tx, ty) ? HzbVerdict::Hidden : HzbVerdict::Visible;
}

}  // namespace gws::renderer::gpu
