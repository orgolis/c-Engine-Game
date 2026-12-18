// water_lod.h -- open water as a quadtree of morphing grids (W5.1, 0.9.31).
//
// CDLOD (Strugar 2009): the water's extent is tiled by square nodes; a node
// near the camera splits into four, down to the finest level. Every node is
// the same grid of `cells` x `cells` quads, so a finer node has smaller quads.
// Level L is drawn out to `range(L)` from the camera; over the last quarter
// of that its vertices slide onto the next level's grid (every other vertex
// onto its even neighbour), so where a level-L node meets a level-L+1 node
// their shared edge has the same vertices and there is no crack.
//
// A node too far for its children is drawn whole; a node with some children
// near is split, and its far children are drawn as quarter nodes of its own
// level (half the cells). Dry nodes (the field says no water) and nodes off
// screen are skipped.
//
// Plain data, no GPU: water.vert has the same morph (`lod_vertex`), and
// terrainbrush_check tests the joins.
#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

namespace schizo::scene::water {

struct LodParams {
    int   cells = 32;          // quads per node side (even, and cells/2 even)
    float cell0 = 0.5f;        // quad size at the finest level (m)
    int   levels = 10;         // finest 0 .. coarsest levels-1
    float morph_from = 0.70f;  // a level starts sliding onto the next at this share of its range
    float node0() const { return cells * cell0; }
    /// How far from the camera level L is drawn. Three node diagonals of the
    /// finest level, doubling: far enough that two levels never meet a third.
    float range(int level) const { return 3.0f * 1.41421356f * node0() * static_cast<float>(1 << level); }
};

struct LodNode {
    glm::vec2 origin{0.0f};   // world xz corner
    float     cell = 1.0f;    // quad size
    int       cells = 32;     // quads per side
    int       level = 0;
    float     morph_start = 0.0f, morph_end = 1.0f;   // distances: no slide before, all slid after
    float size() const { return cell * static_cast<float>(cells); }
};

/// The distance from p to a box (xz lo..hi, at height y +- half).
inline float lod_box_distance(const glm::vec3& p, const glm::vec2& lo, const glm::vec2& hi, float y, float half) {
    const glm::vec3 q(std::clamp(p.x, lo.x, hi.x), std::clamp(p.y, y - half, y + half), std::clamp(p.z, lo.y, hi.y));
    return glm::length(p - q);
}

/// The vertex at grid position (gx, gz) of a node, slid toward the next
/// level's grid by the camera's distance (the same as water.vert).
inline glm::vec2 lod_vertex(const LodNode& n, int gx, int gz, const glm::vec3& cam, float level_y) {
    const glm::vec2 xz = n.origin + glm::vec2(gx, gz) * n.cell;
    const float d = glm::length(cam - glm::vec3(xz.x, level_y, xz.y));
    const float k = std::clamp((d - n.morph_start) / std::max(n.morph_end - n.morph_start, 1e-4f), 0.0f, 1.0f);
    // Odd grid positions slide onto the even one before them.
    const glm::vec2 odd(static_cast<float>(gx & 1), static_cast<float>(gz & 1));
    return n.origin + (glm::vec2(gx, gz) - odd * k) * n.cell;
}

/// The nodes to draw over xz lo..hi (world) for a camera, the water at
/// `level_y` moving up and down by `amp`. `wet(lo, hi)`: any water there
/// (empty: all of it); `seen(lo, hi)`: in view (empty: all).
inline std::vector<LodNode> select_water_lod(const LodParams& prm, const glm::vec2& lo, const glm::vec2& hi,
                                             const glm::vec3& cam, float level_y, float amp,
                                             const std::function<bool(const glm::vec2&, const glm::vec2&)>& wet = {},
                                             const std::function<bool(const glm::vec2&, const glm::vec2&)>& seen = {},
                                             size_t max_nodes = 4096) {
    std::vector<LodNode> out;
    if (hi.x <= lo.x || hi.y <= lo.y) return out;
    const int top = std::max(0, prm.levels - 1);
    const float root = prm.node0() * static_cast<float>(1 << top);
    auto add = [&](const glm::vec2& o, float cell, int cells, int level) {
        const float r = prm.range(level);
        out.push_back({o, cell, cells, level, r * prm.morph_from, r});
    };
    auto keep = [&](const glm::vec2& a, const glm::vec2& b) {
        if (b.x <= lo.x || b.y <= lo.y || a.x >= hi.x || a.y >= hi.y) return false;   // off the water's extent
        const glm::vec2 ca = glm::max(a, lo), cb = glm::min(b, hi);
        if (wet && !wet(ca, cb)) return false;
        if (seen && !seen(ca, cb)) return false;
        return true;
    };
    std::function<void(const glm::vec2&, int)> visit = [&](const glm::vec2& o, int level) {
        if (out.size() >= max_nodes) return;
        const float size = prm.node0() * static_cast<float>(1 << level);
        const glm::vec2 b = o + glm::vec2(size);
        if (!keep(o, b)) return;
        const float cell = size / static_cast<float>(prm.cells);
        if (level == 0 || lod_box_distance(cam, o, b, level_y, amp) > prm.range(level - 1)) {
            add(o, cell, prm.cells, level);
            return;
        }
        const float half = size * 0.5f;
        for (int q = 0; q < 4; ++q) {
            const glm::vec2 co = o + glm::vec2(static_cast<float>(q & 1), static_cast<float>(q >> 1)) * half;
            const glm::vec2 cb = co + glm::vec2(half);
            if (lod_box_distance(cam, co, cb, level_y, amp) <= prm.range(level - 1)) visit(co, level - 1);
            else if (keep(co, cb)) add(co, cell, prm.cells / 2, level);   // this level, a quarter of it
        }
    };
    // Roots on a world-aligned lattice of the coarsest size, so nothing swims
    // as the camera moves.
    const int x0 = static_cast<int>(std::floor(lo.x / root)), x1 = static_cast<int>(std::ceil(hi.x / root));
    const int z0 = static_cast<int>(std::floor(lo.y / root)), z1 = static_cast<int>(std::ceil(hi.y / root));
    for (int z = z0; z < z1; ++z)
        for (int x = x0; x < x1; ++x) visit(glm::vec2(x, z) * root, top);
    return out;
}

}  // namespace schizo::scene::water
