#pragma once

// ============================================================================
// Foliage voxels (0.9.14, foliage plan phase 3a) -- a grown tree baked into a
// hierarchy of voxel bricks, for drawing far forests without triangles.
// ============================================================================
//
// A tree's triangles (its assembly at rest, full detail) are sampled into a
// grid of voxels. Level 0 has `res` voxels across the tree's largest side
// (32 by default: a voxel about a leaf across); each level up doubles the
// voxel size, until one 4x4x4 brick holds the whole tree.
//
// Only bricks with something in them are kept. A brick is 4x4x4 voxels: a
// 64-bit mask of the filled ones, the bone it follows, and one packed
// 32-bit voxel per set bit (in bit order):
//   bits  0..11  mean normal, octahedral, 6+6 bits
//   bits 12..18  side opacity: how much of the light crossing the voxel
//                level (along x or z) it stops, 7 bits
//   bits 19..25  top opacity: the same for light crossing it upright (y)
//   bits 26..28  leaf share: 0 all bark .. 7 all leaf (the renderer mixes
//                the layer's bark and leaf materials by it)
//   bits 29..31  normal spread: 0 all facing one way .. 7 scattered
// A ray's opacity is the two mixed by how upright it runs.
//
// Two opacities, because a tree isn't the same from every side: a conifer's
// flat layers of branches stop most of the light from above and little of it
// from the side. Opacity, not a bare filled/empty bit, carries how dense a
// voxel is, so that far crowns neither swell nor thin out as levels coarsen:
// - level 0: opacity = 1 - exp(-A / size^2), A the area its surfaces show
//   along the axis (each triangle's area times |normal . axis|);
// - a coarser voxel first takes what its 2x2x2 children cover along each
//   axis (per column of two, 1 - (1-a)(1-b), the mean of the 4 columns);
//   then each level is fitted -- one exponent for side and one for top,
//   opacity' = 1 - (1-opacity)^k -- so the whole tree, seen along x, z and
//   y, covers what level 0 covers. (Merging columns alone swells a crown:
//   the gaps between leaves line up more than independent voxels would.)
// The mask marks voxels with anything in them, however faint; the renderer
// dithers by opacity.
//
// A brick follows the bone that carries most of what is in it, or, when its
// contents hang on several bones, the bone they all hang from (so a coarse
// brick spanning the crown follows the trunk, not one branch).
//
// Pure: no GPU, no threads, deterministic. Checked by tools/foliage_check.

#include "tree_mesh.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace schizo::scene {

struct FoliageBrick {
    uint16_t x = 0, y = 0, z = 0;   // brick coordinates in its level (voxel / 4)
    uint16_t level = 0;
    uint64_t mask = 0;              // bit x + 4y + 16z: that voxel has something
    uint32_t bone = 0;              // the bone it follows
    uint32_t first = 0;             // its first voxel in FoliageVoxelTree::voxels
};

struct FoliageVoxelTree {
    glm::vec3 origin{0.0f};         // the grid's corner, tree space
    float     voxel = 0.0f;         // level 0 voxel size, tree space
    uint32_t  res = 0;              // level 0 voxels across the largest side
    uint32_t  dims[3] = {0, 0, 0};  // level 0 voxels along x, y, z
    std::vector<uint32_t>     level_first;   // bricks of level L: [level_first[L], level_first[L+1])
    std::vector<FoliageBrick> bricks;
    std::vector<uint32_t>     voxels;

    uint32_t levels() const { return level_first.empty() ? 0u : static_cast<uint32_t>(level_first.size() - 1); }
    float    voxel_size(uint32_t level) const { return voxel * static_cast<float>(1u << level); }
    uint32_t dim(uint32_t level, int axis) const { return std::max(1u, (dims[axis] + (1u << level) - 1u) >> level); }
    size_t   bytes() const { return bricks.size() * sizeof(FoliageBrick) + voxels.size() * sizeof(uint32_t); }
};

/// The bump that tells cached bakes apart (with tree_mesh.h's kTreeGrowerVersion).
inline constexpr uint32_t kFoliageVoxelFormat = 1;

// --- packing -------------------------------------------------------------------

inline uint32_t foliage_voxel_pack(glm::vec3 n, float side, float top, float leaf, float spread) {
    const float l = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z);
    glm::vec2 o = l > 1e-8f ? glm::vec2(n.x, n.y) / l : glm::vec2(0.0f);
    if (l > 1e-8f && n.z < 0.0f) {
        const glm::vec2 a(std::fabs(o.y), std::fabs(o.x));
        o = glm::vec2((1.0f - a.x) * (o.x >= 0.0f ? 1.0f : -1.0f), (1.0f - a.y) * (o.y >= 0.0f ? 1.0f : -1.0f));
    }
    auto q = [](float v, float top_value) {
        return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * top_value));
    };
    return q(o.x * 0.5f + 0.5f, 63.0f) | (q(o.y * 0.5f + 0.5f, 63.0f) << 6) | (q(side, 127.0f) << 12) |
           (q(top, 127.0f) << 19) | (q(leaf, 7.0f) << 26) | (q(spread, 7.0f) << 29);
}
inline float foliage_voxel_side(uint32_t v) { return static_cast<float>((v >> 12) & 127u) / 127.0f; }
inline float foliage_voxel_top(uint32_t v) { return static_cast<float>((v >> 19) & 127u) / 127.0f; }
inline float foliage_voxel_leaf(uint32_t v) { return static_cast<float>((v >> 26) & 7u) / 7.0f; }
inline float foliage_voxel_spread(uint32_t v) { return static_cast<float>(v >> 29) / 7.0f; }
/// What a ray stops in the voxel: side and top mixed by how upright it runs.
inline float foliage_voxel_opacity(uint32_t v, glm::vec3 dir) {
    const float l = glm::length(dir);
    const float up = l > 1e-8f ? std::fabs(dir.y) / l : 0.0f;
    return foliage_voxel_side(v) + (foliage_voxel_top(v) - foliage_voxel_side(v)) * up * up;
}
inline glm::vec3 foliage_voxel_normal(uint32_t v) {
    glm::vec2 o(static_cast<float>(v & 63u) / 63.0f * 2.0f - 1.0f, static_cast<float>((v >> 6) & 63u) / 63.0f * 2.0f - 1.0f);
    glm::vec3 n(o.x, o.y, 1.0f - std::fabs(o.x) - std::fabs(o.y));
    if (n.z < 0.0f) {
        const glm::vec2 a(std::fabs(n.y), std::fabs(n.x));
        n.x = (1.0f - a.x) * (o.x >= 0.0f ? 1.0f : -1.0f);
        n.y = (1.0f - a.y) * (o.y >= 0.0f ? 1.0f : -1.0f);
    }
    const float l = glm::length(n);
    return l > 1e-8f ? n / l : glm::vec3(0.0f, 1.0f, 0.0f);
}

/// A voxel's packed value, or 0 when the brick lacks it.
inline uint32_t foliage_brick_voxel(const FoliageVoxelTree& t, const FoliageBrick& b, uint32_t bit) {
    if (!((b.mask >> bit) & 1u)) return 0u;
    const uint64_t below = bit == 0 ? 0ull : (b.mask & ((1ull << bit) - 1ull));
    uint32_t n = 0;
    for (uint64_t m = below; m; m &= m - 1ull) ++n;
    return t.voxels[b.first + n];
}

// --- baking --------------------------------------------------------------------

namespace foliage_voxel_detail {

struct Cell {
    float     bark = 0.0f, leaf = 0.0f;   // surface area in it
    glm::vec3 shown{0.0f};                // area it shows along x, y, z
    glm::vec3 normal{0.0f};               // area-weighted
    float     side = 0.0f, top = 0.0f;    // opacity
    bool      any = false;
};

struct Grid {
    uint32_t d[3] = {1, 1, 1};
    std::vector<Cell> cells;
    Cell&       at(uint32_t x, uint32_t y, uint32_t z) { return cells[(static_cast<size_t>(z) * d[1] + y) * d[0] + x]; }
    const Cell& at(uint32_t x, uint32_t y, uint32_t z) const { return cells[(static_cast<size_t>(z) * d[1] + y) * d[0] + x]; }
};

/// What the grid covers seen along an axis (in voxels of its own size), each
/// opacity first raised as 1 - (1-o)^k.
inline float projected(const Grid& g, int axis, float k) {
    const int u = (axis + 1) % 3, w = (axis + 2) % 3;
    float sum = 0.0f;
    for (uint32_t a = 0; a < g.d[u]; ++a)
        for (uint32_t b = 0; b < g.d[w]; ++b) {
            float through = 1.0f;
            for (uint32_t c = 0; c < g.d[axis]; ++c) {
                uint32_t p[3];
                p[axis] = c; p[u] = a; p[w] = b;
                const Cell& cell = g.at(p[0], p[1], p[2]);
                const float o = axis == 1 ? cell.top : cell.side;
                if (o > 0.0f) through *= std::pow(1.0f - std::min(o, 0.999999f), k);
            }
            sum += 1.0f - through;
        }
    return sum;
}

/// The exponent that makes the grid's coverage along `axes` come to `want`.
inline float fit(const Grid& g, const int* axes, int n, float want) {
    auto cover = [&](float k) {
        float s = 0.0f;
        for (int i = 0; i < n; ++i) s += projected(g, axes[i], k);
        return s;
    };
    float lo = 1.0f / 64.0f, hi = 4.0f;
    if (cover(hi) <= want) return hi;
    if (cover(lo) >= want) return lo;
    for (int it = 0; it < 24; ++it) {
        const float mid = std::sqrt(lo * hi);
        (cover(mid) < want ? lo : hi) = mid;
    }
    return std::sqrt(lo * hi);
}

inline uint32_t common_ancestor(const std::vector<TreeBone>& bones, uint32_t a, uint32_t b) {
    auto depth = [&](uint32_t x) {
        int d = 0;
        for (int p = bones[x].parent; p >= 0; p = bones[p].parent) ++d;
        return d;
    };
    int da = depth(a), db = depth(b);
    while (da > db) { a = static_cast<uint32_t>(bones[a].parent); --da; }
    while (db > da) { b = static_cast<uint32_t>(bones[b].parent); --db; }
    while (a != b) { a = static_cast<uint32_t>(bones[a].parent); b = static_cast<uint32_t>(bones[b].parent); }
    return a;
}

}  // namespace foliage_voxel_detail

/// Bake a grown tree (its assembly at rest, with the parts of detail 0).
inline FoliageVoxelTree bake_foliage_voxels(const TreeAssembly& a, const std::vector<TreeMeshData>& parts,
                                            uint32_t res = 32) {
    using namespace foliage_voxel_detail;
    FoliageVoxelTree t;
    res = std::max(4u, res);

    // Every triangle at rest, tree space, with its bone and whether it is leaf.
    struct Tri { glm::vec3 p[3], n[3]; uint32_t bone; bool leaf; };
    std::vector<Tri> tris;
    {
        const TreeMeshData& w = a.wood[0];
        for (size_t i = 0; i + 2 < w.bark_indices.size(); i += 3) {
            Tri tr{};
            for (int k = 0; k < 3; ++k) {
                const TreeVertex& v = w.bark_vertices[w.bark_indices[i + k]];
                tr.p[k] = v.position; tr.n[k] = v.normal;
            }
            const uint32_t vi = w.bark_indices[i];
            tr.bone = vi < a.wood_bone[0].size() ? a.wood_bone[0][vi] : 0u;
            tr.leaf = false;
            tris.push_back(tr);
        }
        for (const TreePlacement& pl : a.placements[0]) {
            if (pl.part >= parts.size()) continue;
            const TreeMeshData& p = parts[pl.part];
            const glm::mat3 r(pl.transform);
            auto add = [&](const std::vector<TreeVertex>& vs, const std::vector<uint32_t>& is, bool leaf) {
                for (size_t i = 0; i + 2 < is.size(); i += 3) {
                    Tri tr{};
                    for (int k = 0; k < 3; ++k) {
                        const TreeVertex& v = vs[is[i + k]];
                        tr.p[k] = glm::vec3(pl.transform * glm::vec4(v.position, 1.0f));
                        const glm::vec3 n = r * v.normal;
                        const float l = glm::length(n);
                        tr.n[k] = l > 1e-8f ? n / l : glm::vec3(0.0f, 1.0f, 0.0f);
                    }
                    tr.bone = pl.bone;
                    tr.leaf = leaf;
                    tris.push_back(tr);
                }
            };
            add(p.bark_vertices, p.bark_indices, false);
            add(p.leaf_vertices, p.leaf_indices, true);
        }
    }
    if (tris.empty()) return t;

    // The grid: res voxels across the largest side, a little margin round it.
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const Tri& tr : tris)
        for (const glm::vec3& p : tr.p) { lo = glm::min(lo, p); hi = glm::max(hi, p); }
    const glm::vec3 ext = hi - lo;
    const float largest = std::max(std::max(ext.x, ext.y), std::max(ext.z, 1e-4f));
    t.res = res;
    t.voxel = largest * 1.001f / static_cast<float>(res);
    t.origin = lo - glm::vec3(t.voxel * 0.0005f * static_cast<float>(res));
    for (int k = 0; k < 3; ++k)
        t.dims[k] = std::clamp(static_cast<uint32_t>(std::ceil((ext[k] + t.voxel * 0.001f * static_cast<float>(res)) / t.voxel)),
                               1u, res);
    const uint32_t nx = t.dims[0], ny = t.dims[1], nz = t.dims[2];

    // Level 0: sample each triangle by area (a low-discrepancy pattern, so the
    // bake is the same every time) into the voxel each sample lands in.
    Grid g0;
    g0.d[0] = nx; g0.d[1] = ny; g0.d[2] = nz;
    g0.cells.resize(static_cast<size_t>(nx) * ny * nz);
    std::vector<std::map<uint32_t, float>> bone_area(g0.cells.size());
    const float s0 = t.voxel;
    for (const Tri& tr : tris) {
        const glm::vec3 e1 = tr.p[1] - tr.p[0], e2 = tr.p[2] - tr.p[0];
        const glm::vec3 cr = glm::cross(e1, e2);
        const float area = 0.5f * glm::length(cr);
        if (!(area > 0.0f)) continue;
        const glm::vec3 face = cr / (2.0f * area);
        const int n = std::clamp(static_cast<int>(std::ceil(area / (s0 * s0) * 8.0f)), 1, 4096);
        const float w = area / static_cast<float>(n);
        for (int k = 0; k < n; ++k) {
            float u = std::fmod(0.5f + static_cast<float>(k) * 0.7548776662f, 1.0f);
            float v = std::fmod(0.5f + static_cast<float>(k) * 0.5698402910f, 1.0f);
            if (u + v > 1.0f) { u = 1.0f - u; v = 1.0f - v; }
            const glm::vec3 p = tr.p[0] + u * e1 + v * e2;
            const glm::vec3 nn = tr.n[0] * (1.0f - u - v) + tr.n[1] * u + tr.n[2] * v;
            const glm::vec3 q = (p - t.origin) / s0;
            const uint32_t x = std::min(nx - 1, static_cast<uint32_t>(std::max(0.0f, q.x)));
            const uint32_t y = std::min(ny - 1, static_cast<uint32_t>(std::max(0.0f, q.y)));
            const uint32_t z = std::min(nz - 1, static_cast<uint32_t>(std::max(0.0f, q.z)));
            Cell& c = g0.at(x, y, z);
            (tr.leaf ? c.leaf : c.bark) += w;
            c.normal += nn * w;
            c.shown += glm::abs(face) * w;
            bone_area[(static_cast<size_t>(z) * ny + y) * nx + x][tr.bone] += w;
        }
    }
    for (Cell& c : g0.cells) {
        c.side = 1.0f - std::exp(-0.5f * (c.shown.x + c.shown.z) / (s0 * s0));
        c.top = 1.0f - std::exp(-c.shown.y / (s0 * s0));
        c.any = c.bark + c.leaf > 0.0f;
    }
    // What the tree covers along each axis, in level-0 voxel areas.
    const int side_axes[2] = {0, 2}, top_axes[1] = {1};
    const float want_side = projected(g0, 0, 1.0f) + projected(g0, 2, 1.0f);
    const float want_top = projected(g0, 1, 1.0f);

    // The levels, each from the one below, then fitted.
    std::vector<Grid> lv;
    lv.push_back(std::move(g0));
    for (uint32_t L = 1;; ++L) {
        const Grid& below = lv.back();
        if (std::max(below.d[0], std::max(below.d[1], below.d[2])) <= 4u) break;
        Grid up;
        for (int k = 0; k < 3; ++k) up.d[k] = t.dim(L, k);
        up.cells.resize(static_cast<size_t>(up.d[0]) * up.d[1] * up.d[2]);
        for (uint32_t z = 0; z < up.d[2]; ++z)
            for (uint32_t y = 0; y < up.d[1]; ++y)
                for (uint32_t x = 0; x < up.d[0]; ++x) {
                    Cell& c = up.at(x, y, z);
                    float side[2][2][2] = {}, top[2][2][2] = {};
                    for (int k = 0; k < 8; ++k) {
                        const uint32_t cx = 2 * x + (k & 1), cy = 2 * y + ((k >> 1) & 1), cz = 2 * z + (k >> 2);
                        if (cx >= below.d[0] || cy >= below.d[1] || cz >= below.d[2]) continue;
                        const Cell& ch = below.at(cx, cy, cz);
                        side[k >> 2][(k >> 1) & 1][k & 1] = ch.side;   // [z][y][x]
                        top[k >> 2][(k >> 1) & 1][k & 1] = ch.top;
                        c.bark += ch.bark; c.leaf += ch.leaf; c.normal += ch.normal;
                        c.any = c.any || ch.any;
                    }
                    float sx = 0.0f, sz = 0.0f, ty = 0.0f;
                    for (int i = 0; i < 2; ++i)
                        for (int j = 0; j < 2; ++j) {
                            sz += 1.0f - (1.0f - side[0][i][j]) * (1.0f - side[1][i][j]);   // along z
                            ty += 1.0f - (1.0f - top[i][0][j]) * (1.0f - top[i][1][j]);     // along y
                            sx += 1.0f - (1.0f - side[i][j][0]) * (1.0f - side[i][j][1]);   // along x
                        }
                    c.side = (sx + sz) / 8.0f;
                    c.top = ty / 4.0f;
                }
        // Fit: the coverage, in this level's voxel areas, back to level 0's.
        const float scale = 1.0f / static_cast<float>(1u << (2 * L));
        const float ks = fit(up, side_axes, 2, want_side * scale);
        const float kt = fit(up, top_axes, 1, want_top * scale);
        for (Cell& c : up.cells) {
            c.side = 1.0f - std::pow(1.0f - std::min(c.side, 0.999999f), ks);
            c.top = 1.0f - std::pow(1.0f - std::min(c.top, 0.999999f), kt);
        }
        lv.push_back(std::move(up));
    }

    // Bricks, level by level.
    for (uint32_t L = 0; L < lv.size(); ++L) {
        t.level_first.push_back(static_cast<uint32_t>(t.bricks.size()));
        const Grid& g = lv[L];
        const uint32_t bx = (g.d[0] + 3) / 4, by = (g.d[1] + 3) / 4, bz = (g.d[2] + 3) / 4;
        for (uint32_t z = 0; z < bz; ++z)
            for (uint32_t y = 0; y < by; ++y)
                for (uint32_t x = 0; x < bx; ++x) {
                    FoliageBrick b;
                    b.x = static_cast<uint16_t>(x); b.y = static_cast<uint16_t>(y); b.z = static_cast<uint16_t>(z);
                    b.level = static_cast<uint16_t>(L);
                    b.first = static_cast<uint32_t>(t.voxels.size());
                    for (uint32_t bit = 0; bit < 64; ++bit) {
                        const uint32_t cx = x * 4 + (bit & 3), cy = y * 4 + ((bit >> 2) & 3), cz = z * 4 + (bit >> 4);
                        if (cx >= g.d[0] || cy >= g.d[1] || cz >= g.d[2]) continue;
                        const Cell& c = g.at(cx, cy, cz);
                        if (!c.any) continue;
                        const float area = c.bark + c.leaf;
                        const float nl = glm::length(c.normal);
                        const glm::vec3 n = nl > 1e-12f ? c.normal / nl : glm::vec3(0.0f, 1.0f, 0.0f);
                        const float spread = area > 0.0f ? 1.0f - std::min(1.0f, nl / area) : 1.0f;
                        b.mask |= 1ull << bit;
                        t.voxels.push_back(foliage_voxel_pack(n, c.side, c.top, area > 0.0f ? c.leaf / area : 0.0f, spread));
                    }
                    if (!b.mask) continue;
                    // The bone: by area over the level-0 voxels the brick covers.
                    std::map<uint32_t, float> by_bone;
                    float total = 0.0f;
                    const uint32_t span = 4u << L;
                    for (uint32_t z0 = z * span; z0 < std::min(nz, (z + 1) * span); ++z0)
                        for (uint32_t y0 = y * span; y0 < std::min(ny, (y + 1) * span); ++y0)
                            for (uint32_t x0 = x * span; x0 < std::min(nx, (x + 1) * span); ++x0)
                                for (const auto& [bone, ar] : bone_area[(static_cast<size_t>(z0) * ny + y0) * nx + x0]) {
                                    by_bone[bone] += ar;
                                    total += ar;
                                }
                    uint32_t best = 0;
                    float best_a = -1.0f;
                    for (const auto& [bone, ar] : by_bone)
                        if (ar > best_a) { best_a = ar; best = bone; }
                    uint32_t follow = best;
                    if (best < a.bones.size())
                        for (const auto& [bone, ar] : by_bone)
                            if (bone < a.bones.size() && ar >= 0.1f * total) follow = common_ancestor(a.bones, follow, bone);
                    b.bone = follow;
                    t.bricks.push_back(b);
                }
    }
    t.level_first.push_back(static_cast<uint32_t>(t.bricks.size()));
    return t;
}

// --- cache ---------------------------------------------------------------------

/// The cache file's name for a grown tree: kind ("conifer", "broadleaf"), seed,
/// grower and format versions -- a change to either bakes afresh.
inline std::string foliage_voxel_cache_name(const char* kind, uint32_t seed, uint32_t res) {
    return std::string(kind) + "_" + std::to_string(seed) + "_r" + std::to_string(res) + "_g" +
           std::to_string(kTreeGrowerVersion) + "_f" + std::to_string(kFoliageVoxelFormat) + ".fvox";
}

inline std::vector<uint8_t> save_foliage_voxels(const FoliageVoxelTree& t) {
    std::vector<uint8_t> out;
    auto put = [&](const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        out.insert(out.end(), b, b + n);
    };
    const uint32_t head[4] = {0x56465747u /* "GWFV" */, kFoliageVoxelFormat, t.res, t.levels()};
    put(head, sizeof head);
    put(&t.origin, sizeof t.origin);
    put(&t.voxel, sizeof t.voxel);
    put(t.dims, sizeof t.dims);
    const uint32_t counts[2] = {static_cast<uint32_t>(t.bricks.size()), static_cast<uint32_t>(t.voxels.size())};
    put(counts, sizeof counts);
    put(t.level_first.data(), t.level_first.size() * sizeof(uint32_t));
    put(t.bricks.data(), t.bricks.size() * sizeof(FoliageBrick));
    put(t.voxels.data(), t.voxels.size() * sizeof(uint32_t));
    return out;
}

/// False (and `t` untouched) for anything that isn't a bake of this format.
inline bool load_foliage_voxels(const uint8_t* data, size_t size, FoliageVoxelTree& t) {
    size_t at = 0;
    auto get = [&](void* p, size_t n) {
        if (at + n > size) return false;
        std::memcpy(p, data + at, n);
        at += n;
        return true;
    };
    uint32_t head[4];
    FoliageVoxelTree r;
    uint32_t counts[2];
    if (!get(head, sizeof head) || head[0] != 0x56465747u || head[1] != kFoliageVoxelFormat || head[3] > 16) return false;
    r.res = head[2];
    if (!get(&r.origin, sizeof r.origin) || !get(&r.voxel, sizeof r.voxel) || !get(r.dims, sizeof r.dims) ||
        !get(counts, sizeof counts))
        return false;
    if (counts[0] > (1u << 24) || counts[1] > (1u << 26)) return false;
    r.level_first.resize(head[3] + 1);
    r.bricks.resize(counts[0]);
    r.voxels.resize(counts[1]);
    if (!get(r.level_first.data(), r.level_first.size() * sizeof(uint32_t)) ||
        !get(r.bricks.data(), r.bricks.size() * sizeof(FoliageBrick)) ||
        !get(r.voxels.data(), r.voxels.size() * sizeof(uint32_t)) || at != size)
        return false;
    if (r.level_first.back() != counts[0]) return false;
    for (const FoliageBrick& b : r.bricks)
        if (b.first > counts[1]) return false;
    t = std::move(r);
    return true;
}

}  // namespace schizo::scene
