#pragma once

// ============================================================================
// What a piece of a terrain looks like (terrain_tree.h): its points and triangles.
//
// `Vertex` needs `position`, `normal`, `uv` and `tangent`, like the renderer's SceneVertex.
// ============================================================================

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "terrain_component.h"
#include "terrain_tree.h"

namespace schizo::scene {

template <class Vertex>
struct TerrainPieceMesh {
    std::vector<Vertex>        verts;
    std::vector<std::uint32_t> idx;        // empty: there is nothing but a hole
};

/// Only reads the ground, so several can be made at the same time.
///
/// Two pieces beside each other may have quads of two sizes. Then their edges do not meet, and one
/// could see through between them. So a skirt hangs from every edge, down to where the other one's
/// can be at the lowest: both go through heights of the ground along that edge. No further, for it
/// is a wall under the ground: a tunnel that crosses the edge would end at it.
///
/// With holes in the ground a quad is left out when at least half of it is one. A smaller one closes,
/// but only as far away as the whole quad is a few pixels.
template <class Vertex>
TerrainPieceMesh<Vertex> terrain_piece_mesh(const TerrainComponent& ground, const TerrainTree& tree, const TerrainPiece& p) {
    TerrainPieceMesh<Vertex> out;
    const int   res = ground.GetResolution(), step = p.step();
    const int   x0 = p.first_x(), z0 = p.first_z(), x1 = std::min(x0 + p.cells(), res), z1 = std::min(z0 + p.cells(), res);
    const int   nx = (x1 - x0 + step - 1) / step, nz = (z1 - z0 + step - 1) / step;       // quads
    const float cell = ground.CellSize(), half = ground.GetSize() * 0.5f, up = ground.GetHeightScale();
    const auto  row = static_cast<std::size_t>(res) + 1;
    const float* heights = ground.Heights().data();
    const auto  at_x = [&](int i) { return std::min(x0 + i * step, x1); };
    const auto  at_z = [&](int k) { return std::min(z0 + k * step, z1); };
    const auto  height = [&](int x, int z) { return heights[static_cast<std::size_t>(z) * row + x] * up; };
    const auto  point = [&](int i, int k) { return static_cast<std::uint32_t>(k * (nx + 1) + i); };

    std::vector<Vertex>& verts = out.verts;
    verts.reserve(static_cast<std::size_t>(nx + 1) * (nz + 1) + 2u * static_cast<std::size_t>(nx + nz + 2));
    verts.resize(static_cast<std::size_t>(nx + 1) * (nz + 1));
    // The light on a point is that of the quads around it, so its slope is measured over their width.
    const int around = std::max(1, step / 2);
    for (int k = 0; k <= nz; ++k) {
        const int z = at_z(k), zb = std::max(z - around, 0), za = std::min(z + around, res);
        for (int i = 0; i <= nx; ++i) {
            const int x = at_x(i), xb = std::max(x - around, 0), xa = std::min(x + around, res);
            Vertex& v = verts[point(i, k)];
            v.position = glm::vec3(static_cast<float>(x) * cell - half, height(x, z), static_cast<float>(z) * cell - half);
            v.normal   = glm::normalize(glm::vec3((height(xb, z) - height(xa, z)) / (static_cast<float>(xa - xb) * cell), 1.0f,
                                                  (height(x, zb) - height(x, za)) / (static_cast<float>(za - zb) * cell)));
            v.uv       = glm::vec2(static_cast<float>(x) / static_cast<float>(res), static_cast<float>(z) / static_cast<float>(res));
            v.tangent  = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        }
    }

    const auto open = [&](int i, int k) {
        const int x = at_x(i), z = at_z(k), xe = at_x(i + 1), ze = at_z(k + 1);
        if (!tree.any_holes() || !tree.holes_around(x, z)) return false;
        int holes = 0;
        for (int cz = z; cz < ze; ++cz) for (int cx = x; cx < xe; ++cx) holes += ground.HasHole(cx, cz) ? 1 : 0;
        return holes * 2 >= (xe - x) * (ze - z);
    };

    std::vector<std::uint32_t>& idx = out.idx;
    idx.reserve(6u * (static_cast<std::size_t>(nx) * nz + 2u * static_cast<std::size_t>(nx + nz)));
    for (int k = 0; k < nz; ++k)
        for (int i = 0; i < nx; ++i) {
            if (open(i, k)) continue;
            const std::uint32_t a = point(i, k), b = point(i + 1, k), c = point(i, k + 1), d = point(i + 1, k + 1);
            // Split between the two corners that differ least in height. With the same way
            // everywhere a steep bank that runs the other way is a row of teeth.
            const auto y = [&](std::uint32_t v) { return verts[v].position.y; };
            if (std::abs(y(b) - y(c)) < std::abs(y(a) - y(d))) idx.insert(idx.end(), {a, c, b, b, c, d});
            else                                               idx.insert(idx.end(), {a, d, b, a, c, d});
        }

    // How far below this piece's edge that of another one can be, for each quad along it. An edge goes
    // from height to height of the ground, straight between; the other one's in steps of its own. That
    // can be any finer one, and a coarser one of up to three levels more: it is as near to the eye as
    // this piece, and from so near no coarser one is drawn (TerrainTree::away). A terrain beside this
    // one may have wider cells, hence one more for the finest.
    std::vector<float> gaps;
    const auto gaps_along = [&](int from, int to, auto&& ground_at) {
        gaps.assign(static_cast<std::size_t>((to - from + step - 1) / step), 0.0f);
        const auto edge = [&](int at, int wide) {
            const int a = at / wide * wide, b = std::min(a + wide, res);
            const float ya = ground_at(a);
            return at == a ? ya : ya + (ground_at(b) - ya) * static_cast<float>(at - a) / static_cast<float>(b - a);
        };
        const int coarsest = std::min(std::max(p.level + 3, 4), TerrainPiece::kLevels - 1);
        for (int at = from; at <= to; ++at) {
            const float own = edge(at, step);
            float gap = 0.0f;
            for (int level = 0; level <= coarsest; ++level) gap = std::max(gap, own - edge(at, 1 << level));
            const int in = at - from, quad = std::min(in / step, static_cast<int>(gaps.size()) - 1);
            gaps[static_cast<std::size_t>(quad)] = std::max(gaps[static_cast<std::size_t>(quad)], gap);
            if (in % step == 0 && quad > 0) gaps[static_cast<std::size_t>(quad) - 1] = std::max(gaps[static_cast<std::size_t>(quad) - 1], gap);
        }
    };
    // Where nothing is to close, still a little: two terrains beside each other seldom fit to the millimetre.
    const float least = std::min(0.05f * cell, 0.25f);

    // One edge: how many quads it has and its points one after the other. `turned`: the other way
    // round, so that the skirt faces outwards.
    const auto skirt = [&](int quads, bool turned, auto&& at, auto&& is_open) {
        int last = -1;                    // the point that the newest one hangs from
        const auto below = [&](int i) {
            if (i != last) {
                Vertex v = verts[at(i)];
                const auto n = static_cast<std::size_t>(i);
                v.position.y -= least + std::max(i > 0 ? gaps[n - 1] : 0.0f, i < quads ? gaps[n] : 0.0f);
                verts.push_back(v);
                last = i;
            }
            return static_cast<std::uint32_t>(verts.size() - 1);
        };
        for (int i = 0; i < quads; ++i) {
            if (is_open(i)) continue;
            std::uint32_t a = at(i), low_a = below(i), b = at(i + 1), low_b = below(i + 1);
            if (turned) { std::swap(a, b); std::swap(low_a, low_b); }
            idx.insert(idx.end(), {a, low_a, b, b, low_a, low_b});
        }
    };
    if (idx.empty()) { verts.clear(); return out; }
    gaps_along(x0, x1, [&](int x) { return height(x, z0); });
    skirt(nx, true,  [&](int i) { return point(i, 0); },  [&](int i) { return open(i, 0); });
    gaps_along(x0, x1, [&](int x) { return height(x, z1); });
    skirt(nx, false, [&](int i) { return point(i, nz); }, [&](int i) { return open(i, nz - 1); });
    gaps_along(z0, z1, [&](int z) { return height(x0, z); });
    skirt(nz, false, [&](int k) { return point(0, k); },  [&](int k) { return open(0, k); });
    gaps_along(z0, z1, [&](int z) { return height(x1, z); });
    skirt(nz, true,  [&](int k) { return point(nx, k); }, [&](int k) { return open(nx - 1, k); });
    return out;
}

}  // namespace schizo::scene
