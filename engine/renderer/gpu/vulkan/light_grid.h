/**
 * @file light_grid.h
 * @brief Which lights can reach a place in the view: the grid of cells, without the card.
 *
 * The view is cut into cells: kX * kY on the screen, kZ along the way ahead, each a third
 * longer than the one before. light_cells.comp gives every cell one bit for each light that
 * reaches into it, and a pixel only goes through the lights of its cell (light_list.glsl,
 * which finds the cell the same way as cell_of() here). The lights keep their order, so the
 * picture is the one that going through all of them gives.
 */
#pragma once

#include "vulkan_lighting_pass.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gws::renderer::gpu {

/// A point or spot light has fallen to about a hundredth at its range, and ends at this many
/// times of it (light_window() in light_list.glsl). An area light ends at its range.
inline constexpr float kLightReach = 2.0f;

/// The head of the light buffer (std430; LightList in light_list.glsl).
struct LightGrid {
    static constexpr uint32_t kX = 20, kY = 12, kZ = 24;
    static constexpr uint32_t kCells = kX * kY * kZ;
    static constexpr float    kNearest = 0.5f, kFarthest = 800.0f;   // the first cell ends, the last one begins

    glm::vec4  eye{0.0f};                       // xyz, w = lights
    glm::vec4  right{0.0f}, up{0.0f}, ahead{0.0f};
    glm::vec4  lens{1.0f, 1.0f, 0.0f, 0.0f};    // the projection's [0][0] [1][1] [2][0] [2][1]
    glm::vec4  lens_shift{0.0f, 0.0f, 0.0f, 1.0f};   // [3][0] [3][1] [2][3] [3][3]
    glm::uvec4 cells{1u, 1u, 1u, 1u};           // x, y, z, words of bits a cell
    glm::vec4  depth{kNearest, 0.0f, 0.0f, 0.0f};    // y = cells for each doubling of the distance

    /// One cell that holds every light.
    static LightGrid whole(uint32_t lights) {
        LightGrid g;
        g.eye.w   = static_cast<float>(lights);
        g.cells.w = std::max((lights + 31u) / 32u, 1u);
        return g;
    }

    /// `view` does not scale; `proj` as camera_depth() makes it, shifted by an upscaler or not.
    static LightGrid of(const glm::mat4& view, const glm::mat4& proj, const glm::vec3& eye, uint32_t lights) {
        LightGrid g = whole(lights);
        g.eye   = glm::vec4(eye, g.eye.w);
        g.right = glm::vec4(view[0][0], view[1][0], view[2][0], 0.0f);
        g.up    = glm::vec4(view[0][1], view[1][1], view[2][1], 0.0f);
        g.ahead = -glm::vec4(view[0][2], view[1][2], view[2][2], 0.0f);
        g.lens  = {proj[0][0], proj[1][1], proj[2][0], proj[2][1]};
        g.lens_shift = {proj[3][0], proj[3][1], proj[2][3], proj[3][3]};
        g.cells = {kX, kY, kZ, g.cells.w};
        g.depth.y = static_cast<float>(kZ - 2) / std::log2(kFarthest / kNearest);
        return g;
    }

    /// Right, up and ahead of the eye.
    glm::vec3 in_view(const glm::vec3& place) const {
        const glm::vec3 d = place - glm::vec3(eye);
        return {glm::dot(d, glm::vec3(right)), glm::dot(d, glm::vec3(up)), glm::dot(d, glm::vec3(ahead))};
    }

    uint32_t cell_of(const glm::vec3& place) const {
        const glm::vec3 v = in_view(place);
        const float w = lens_shift.w - lens_shift.z * v.z;
        const glm::vec2 on = (glm::vec2(lens.x * v.x - lens.z * v.z, lens.y * v.y - lens.w * v.z) + glm::vec2(lens_shift)) / w * 0.5f + 0.5f;
        const auto pick = [](float at, uint32_t n) { return static_cast<uint32_t>(std::clamp(at, 0.0f, static_cast<float>(n) - 1.0f)); };
        const float z = v.z < depth.x ? 0.0f : 1.0f + std::log2(v.z / depth.x) * depth.y;
        return (pick(z, cells.z) * cells.y + pick(on.y * float(cells.y), cells.y)) * cells.x + pick(on.x * float(cells.x), cells.x);
    }

    struct Box { glm::vec3 low, high; };
    /// All of a cell, seen from the eye (light_cells.comp has the same).
    Box box(uint32_t cell) const {
        const uint32_t x = cell % cells.x, y = (cell / cells.x) % cells.y, z = cell / (cells.x * cells.y);
        const float front = z == 0 ? 0.0f : depth.x * std::exp2(static_cast<float>(z - 1) / depth.y);
        const float back  = z + 1 == cells.z ? 1e7f : depth.x * std::exp2(static_cast<float>(z) / depth.y);
        Box b{{1e30f, 1e30f, front}, {-1e30f, -1e30f, back}};
        for (uint32_t i = 0; i < 8; ++i) {
            const float far_off = (i & 4) ? back : front;
            const float w = lens_shift.w - lens_shift.z * far_off;
            const glm::vec2 on = glm::vec2(float(x + (i & 1)) / float(cells.x), float(y + ((i >> 1) & 1)) / float(cells.y)) * 2.0f - 1.0f;
            const glm::vec2 at = (on * w - glm::vec2(lens_shift) + glm::vec2(lens.z, lens.w) * far_off) / glm::vec2(lens.x, lens.y);
            b.low  = glm::min(b.low, glm::vec3(at, front));
            b.high = glm::max(b.high, glm::vec3(at, back));
        }
        return b;
    }
};
static_assert(sizeof(LightGrid) == 128, "LightList in light_list.glsl begins with this");

/// Everything a light can reach: xyz = the middle in the world, w = how far, less than 0: everywhere.
inline glm::vec4 light_ball(const Light& l) {
    const float range = l.color_radius.w;
    const glm::vec3 at(l.position);
    if (l.position.w == 0.0f || !(range > 0.0f)) return {at, -1.0f};
    if (l.position.w == 3.0f) return {at, range};
    const float reach = range * kLightReach;
    if (l.position.w != 2.0f || l.attenuation.w <= 0.0f) return {at, reach};
    // A cone fits into a smaller ball: through its tip and its rim, or round its rim.
    const float c = std::min(l.attenuation.w, 1.0f);
    if (c > 0.70710678f) return {at + glm::vec3(l.direction) * (reach * 0.5f / c), reach * 0.5f / c};
    return {at + glm::vec3(l.direction) * (reach * c), reach * std::sqrt(1.0f - c * c)};
}

/// The same as in_view() sees it, with a little room for rounding.
inline glm::vec4 seen_ball(const LightGrid& grid, const glm::vec4& ball) {
    return ball.w < 0.0f ? glm::vec4(0.0f, 0.0f, 0.0f, -1.0f) : glm::vec4(grid.in_view(glm::vec3(ball)), ball.w * 1.001f + 0.001f);
}

inline bool ball_meets(const glm::vec4& seen, const LightGrid::Box& box) {
    if (seen.w < 0.0f) return true;
    const glm::vec3 d = glm::clamp(glm::vec3(seen), box.low, box.high) - glm::vec3(seen);
    return glm::dot(d, d) <= seen.w * seen.w;
}

}  // namespace gws::renderer::gpu
