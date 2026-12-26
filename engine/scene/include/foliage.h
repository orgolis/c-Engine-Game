#pragma once
// ============================================================================
// foliage -- trees, bushes, grass and rocks scattered over a terrain.
//
// A FoliageComponent sits on the same entity as a TerrainComponent and holds
// layers. A layer says WHAT (a built-in shape or a model file, its colours, a
// size range) and WHERE: how many per 100 m^2, a placement rule (height,
// slope, noise -- the same rule a texture layer uses), optionally only where a
// texture layer is painted, and a density mask that can be painted with a
// brush (more here, none there).
//
// Placement is deterministic: a jittered grid, each cell keeping its one
// candidate with a probability equal to the density there. The same settings
// and the same ground give the same forest, so nothing about instances is
// saved -- only the settings and the mask -- and a re-sculpted hill grows its
// trees back in the same places.
//
// Instances are kept in square cells (kFoliageCell world units), each with a
// bounding box, so the renderer can drop whole cells that are off screen or
// too far away before it looks at a single tree. The editor keeps only those around the
// camera, and places them beside the picture: foliage_regions.h.
//
// Checked by tools/terrainbrush_check.
// ============================================================================

#include "terrain_brush.h"
#include "terrain_component.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <tuple>
#include <functional>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace schizo::scene {

enum class FoliageKind : int { Conifer = 0, Broadleaf = 1, Bush = 2, Grass = 3, Rock = 4, Model = 5 };
inline const char* const kFoliageKindNames[] = {"Conifer tree", "Broadleaf tree", "Bush", "Grass", "Rock", "Model file"};
inline constexpr int kFoliageKindCount = 6;

inline constexpr float kFoliageCell = 32.0f;    // world units per culling cell
inline constexpr int   kFoliageMaskRes = 128;   // density mask texels per side, unless a layer has more
inline constexpr int   kFoliageMaskResMost = 2048;
/// The most plants of one layer on one terrain (100 bytes each). Where more would grow they
/// are thinned out evenly (FoliageScatter::kept).
inline constexpr size_t kFoliageMost = 1000000;

struct FoliageLayer {
    std::string name = "Trees";
    FoliageKind kind = FoliageKind::Conifer;
    std::string model_path;                            // kind Model
    /// A .mat for the layer's surface (0.9.4): a rock's stone, the leaves of a tree or
    /// a bush, grass blades. Empty: the layer's colours (a trunk always takes color_b).
    std::string material_path;
    /// A .mat for a tree's or bush's wood (0.9.20): bark with its own textures.
    /// Empty: the flat Bark colour (color_b).
    std::string bark_material_path;
    glm::vec3   color_a = glm::vec3(0.18f, 0.38f, 0.16f);   // leaves / blades / stone
    glm::vec3   color_b = glm::vec3(0.35f, 0.24f, 0.14f);   // trunk
    float       density = 2.0f;                        // instances per 100 m^2 where everything allows it
    float       min_scale = 0.8f, max_scale = 1.3f;
    float       size = 6.0f;                           // height of a scale-1 instance, world units
    bool        align_to_slope = false;                // grass and rocks lean with the ground; trees grow up
    float       sink = 0.1f;                           // how far below the ground the base goes (as part of size)
    TerrainLayerRule rule;                             // where it grows; disabled = everywhere
    int         on_texture_layer = -1;                 // -1: anywhere; else only where that splat layer shows
    float       min_texture_weight = 0.5f;
    float       draw_distance = 300.0f;
    uint32_t    seed = 1;
    bool        casts_shadow = true;
    int         solid = -1;                            // in Play: -1 by kind (trees, rocks, models), 0 no, 1 yes
    // Growth pattern and shape (0.9.18). All default to the even, upright spread before them.
    /// -1..1. Above 0 the layer gathers into groves with open ground between them
    /// (1: none grows in the gaps, the groves twice as thick); below 0 it grows in
    /// those gaps instead. Layers with the same clump_seed share one pattern, so a
    /// meadow layer at -0.8 fills the clearings of a forest layer at 0.8.
    float       clump = 0.0f;
    float       clump_size = 40.0f;                    // world units across a grove
    uint32_t    clump_seed = 0;                        // 0: the layer's own seed
    /// How the groves grow: the deeper inside one, the larger (and the smaller at
    /// its edge) -- 0 leaves size to chance alone, 1 sets it all by the place.
    float       clump_scale = 0.5f;
    float       lean = 0.0f;                           // degrees: the most an instance tilts from its up
    float       width = 1.0f;                          // breadth against height (1: as the shape was made)
    float       width_jitter = 0.0f;                   // 0..1: each instance's breadth varies this much either way
    /// The crown of a tree layer (0.9.19; trees only, see TreeShape in tree_mesh.h):
    /// branch angle x (< 1 columnar, > 1 spreading), droop 0..1 (1 weeping), and
    /// how high the crown starts x. Defaults: the kind's own shape.
    float       branch_spread = 1.0f;
    float       branch_droop = 0.0f;
    float       crown_start = 1.0f;
    float       leafiness = 1.0f;   // 0.9.20: leaves per twig and their size, x (0.5..2)
    std::vector<uint8_t> mask;                         // mask_res()^2, 255 = full density; empty = all full

    bool operator==(const FoliageLayer&) const = default;

    /// Texels a side of the mask, and of the one a layer without any would get.
    int mask_res() const {
        return mask.empty() ? kFoliageMaskRes : static_cast<int>(std::sqrt(static_cast<double>(mask.size())) + 0.5);
    }
    /// Whether that many bytes are a mask.
    static bool is_mask(size_t bytes) {
        const auto side = static_cast<size_t>(std::sqrt(static_cast<double>(bytes)) + 0.5);
        return side >= 1 && side <= static_cast<size_t>(kFoliageMaskResMost) && side * side == bytes;
    }
    float mask_at(float u, float v) const {            // u, v in 0..1 across the terrain
        if (mask.empty()) return 1.0f;
        const int n = mask_res();
        const int x = std::clamp(static_cast<int>(u * n), 0, n - 1);
        const int z = std::clamp(static_cast<int>(v * n), 0, n - 1);
        return mask[static_cast<size_t>(z) * n + x] / 255.0f;
    }
    /// The mask with another number of texels a side: the same picture, finer or coarser.
    void set_mask_res(int res) {
        res = std::clamp(res, 1, kFoliageMaskResMost);
        const int was = mask_res();
        if (mask.empty()) mask.assign(static_cast<size_t>(was) * was, 255);
        if (res == was) return;
        std::vector<uint8_t> to(static_cast<size_t>(res) * res);
        for (int z = 0; z < res; ++z)
            for (int x = 0; x < res; ++x) {
                const int x0 = x * was / res, x1 = std::max(x0 + 1, (x + 1) * was / res);
                const int z0 = z * was / res, z1 = std::max(z0 + 1, (z + 1) * was / res);
                uint32_t sum = 0;
                for (int j = z0; j < z1; ++j)
                    for (int i = x0; i < x1; ++i) sum += mask[static_cast<size_t>(j) * was + i];
                const uint32_t n = static_cast<uint32_t>((x1 - x0) * (z1 - z0));
                to[static_cast<size_t>(z) * res + x] = static_cast<uint8_t>((sum + n / 2) / n);
            }
        mask = std::move(to);
    }
    /// Whether the other's plants stand in the same places: all that decides it but the mask.
    bool grows_like(const FoliageLayer& o) const {
        const auto of = [](const FoliageLayer& l) {
            return std::tie(l.density, l.min_scale, l.max_scale, l.size, l.align_to_slope, l.sink, l.rule, l.on_texture_layer, l.min_texture_weight,
                            l.seed, l.clump, l.clump_size, l.clump_seed, l.clump_scale, l.lean, l.width, l.width_jitter);
        };
        return of(*this) == of(o);
    }
};

struct FoliageInstance {
    glm::vec3 pos;      // local to the terrain, base of the instance
    glm::vec3 up;       // the direction it grows (world up, or the ground normal)
    float     yaw = 0.0f;
    float     scale = 1.0f;
    float     width = 1.0f;      // breadth against height (0.9.18)
    glm::mat4 local{1.0f};   // foliage_matrix(), worked out once when it is placed
};

struct FoliageCell {
    glm::vec3 min, max;                   // local bounds of everything in it
    std::vector<FoliageInstance> items;
};

/// Whether a layer's instances are solid in Play -- they stop the player, rounds,
/// thrown things and creatures: as set on the layer, or by kind (trees, rocks and
/// model files are; grass and bushes are not).
inline bool foliage_solid(const FoliageLayer& l) {
    if (l.solid >= 0) return l.solid != 0;
    return l.kind != FoliageKind::Grass && l.kind != FoliageKind::Bush;
}

/// The solid part of one instance, local to the terrain: an upright capsule
/// for a trunk (`height` is its straight part), a sphere for a rock or a bush.
/// Sized to the shapes the renderer draws, a little generous on thin trunks.
struct FoliageCollider {
    bool      sphere = false;
    glm::vec3 center{0.0f};
    float     radius = 0.2f;
    float     height = 0.0f;
};

/// The instances of one layer, in culling cells: rows of `side`, from the lowest x and z on.
struct FoliageScatter {
    std::vector<FoliageCell> cells;
    size_t count = 0;
    float  kept = 1.0f;     // the share that is left where more than kFoliageMost would grow

    /// A square of the ground with something on it. A map of 16 km has 262,144 cells to a layer,
    /// most of them empty, bare or out of sight: asked from the largest square down, all of what
    /// lies under one that cannot be seen is left out with it.
    struct Node {
        glm::vec3 min, max;                 // around the boxes of its cells
        uint32_t  next = 0;                 // the node after it and all under it
        uint32_t  first = 0, count = 0;     // its cells in `full`; a count of 0: there are nodes under it
        uint32_t  plants = 0;
    };
    std::vector<Node>     nodes;            // each before those under it
    std::vector<uint32_t> full;             // the cells that hold something, neighbours together
    float reach = 0.0f, top = 0.0f;         // a cell's box holds that much around and above each plant's foot

    /// So many plants go to the card in one piece (GpuInstances::kBlock), however far apart they stand.
    static constexpr uint32_t kTogether = 256;

    /// Calls `visit` for each lowest node, unless `keep` said no to it or to one above it.
    template <class Keep, class Visit>
    void each(Keep&& keep, Visit&& visit) const {
        for (uint32_t i = 0; i < nodes.size();) {
            const Node& n = nodes[i];
            if (!keep(n)) { i = n.next; continue; }
            if (n.count) visit(n);
            ++i;
        }
    }

    /// Makes the tree from the cells: rows of `side`.
    void arrange(int side) {
        nodes.clear();
        full.clear();
        std::vector<std::pair<uint32_t, uint32_t>> order;   // where it is, x and z a bit of each in turn; the cell
        const auto spread = [](uint32_t v) {
            uint32_t r = 0;
            for (uint32_t b = 0; b < 16; ++b) r |= ((v >> b) & 1u) << (2 * b);
            return r;
        };
        for (size_t i = 0; i < cells.size(); ++i)
            if (!cells[i].items.empty())
                order.push_back({spread(static_cast<uint32_t>(i % static_cast<size_t>(side))) |
                                 spread(static_cast<uint32_t>(i / static_cast<size_t>(side))) << 1, static_cast<uint32_t>(i)});
        std::sort(order.begin(), order.end());
        full.reserve(order.size());
        for (const auto& o : order) full.push_back(o.second);
        const auto make = [&](auto& self, uint32_t from, uint32_t to, int bits) -> void {   // of `full`; the lowest `bits` tell them apart
            uint32_t plants = 0;
            for (uint32_t i = from; i < to; ++i) plants += static_cast<uint32_t>(cells[full[i]].items.size());
            const uint32_t at = static_cast<uint32_t>(nodes.size());
            nodes.push_back({glm::vec3(1e30f), glm::vec3(-1e30f), 0, 0, 0, plants});
            const bool last = to - from == 1 || plants <= kTogether;
            for (uint32_t i = from; i < to; ++i) {
                nodes[at].min = glm::min(nodes[at].min, cells[full[i]].min);
                nodes[at].max = glm::max(nodes[at].max, cells[full[i]].max);
            }
            if (last) {
                nodes[at].first = from;
                nodes[at].count = to - from;
            } else {
                while ((order[from].first >> (bits - 2)) == (order[to - 1].first >> (bits - 2))) bits -= 2;   // all in one quarter
                for (uint32_t i = from; i < to;) {
                    uint32_t j = i;
                    while (j < to && (order[j].first >> (bits - 2)) == (order[i].first >> (bits - 2))) ++j;
                    self(self, i, j, bits - 2);
                    i = j;
                }
            }
            nodes[at].next = static_cast<uint32_t>(nodes.size());
        };
        if (!full.empty()) make(make, 0, static_cast<uint32_t>(full.size()), 32);
    }
};

/// The model matrix of an instance, in the terrain's local space, for a
/// shape of height 1 standing on its base at the origin.
inline glm::mat4 foliage_matrix(const FoliageInstance& in, float size) {
    const glm::vec3 up = in.up;
    // A frame around `up` turned by the yaw.
    glm::vec3 side = std::fabs(up.y) < 0.99f ? glm::normalize(glm::cross(up, glm::vec3(0, 1, 0))) : glm::vec3(1, 0, 0);
    glm::vec3 fwd = glm::normalize(glm::cross(side, up));
    const float c = std::cos(in.yaw), s = std::sin(in.yaw);
    const glm::vec3 x = side * c + fwd * s, z = glm::cross(x, up);
    const float k = size * in.scale, kw = k * in.width;
    glm::mat4 m(1.0f);
    m[0] = glm::vec4(x * kw, 0.0f);
    m[1] = glm::vec4(up * k, 0.0f);
    m[2] = glm::vec4(z * kw, 0.0f);
    m[3] = glm::vec4(in.pos, 1.0f);
    return m;
}

namespace foliage_detail {
inline float rnd(uint32_t a, uint32_t b, uint32_t seed, uint32_t salt) {
    uint32_t h = a * 0x8DA6B343u ^ b * 0xD8163841u ^ seed * 0xCB1AB31Fu ^ salt * 0x165667B1u;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return static_cast<float>(h & 0xFFFFFFu) / static_cast<float>(0x1000000);   // 0 .. <1
}
}  // namespace foliage_detail

/// How strong a texture layer is in one dot of the paint.
inline uint8_t foliage_paint_at(const TerrainComponent& tc, int x, int z, int layer) {
    return tc.Splat()[(static_cast<size_t>(z) * tc.SplatResolution() + x) * kSplatChannels + layer];
}

/// How much of the layer's full density grows at a local position: 0..1. When it is not more
/// than `least` the answer may be 0: most candidates are out by the mask or the paint alone,
/// without a look at the ground. `Ground`: a TerrainComponent, or a copy of some of it
/// (FoliageGround in foliage_regions.h).
template <class Ground>
float foliage_density_at(const Ground& tc, const FoliageLayer& l, float lx, float lz, float least = 0.0f) {
    const float size = tc.GetSize(), half = size * 0.5f;
    const float u = (lx + half) / size, v = (lz + half) / size;
    if (u < 0.0f || v < 0.0f || u > 1.0f || v > 1.0f) return 0.0f;
    float d = l.mask_at(u, v);
    if (d <= least) return 0.0f;
    float painted = 1.0f;
    if (l.on_texture_layer >= 0 && l.on_texture_layer < kTerrainLayers) {
        const int   res = tc.SplatResolution();
        const int   sx = std::clamp(static_cast<int>(u * res), 0, res - 1), sz = std::clamp(static_cast<int>(v * res), 0, res - 1);
        const float w = foliage_paint_at(tc, sx, sz, l.on_texture_layer) / 255.0f;
        // Full where the layer is at least min weight, fading to none below half of it.
        const float lo = l.min_texture_weight * 0.5f;
        painted = std::clamp((w - lo) / std::max(1e-3f, l.min_texture_weight - lo), 0.0f, 1.0f);
        if (painted <= least) return 0.0f;
    }
    // A hole in the terrain has no ground to grow on.
    const int cx = std::clamp(static_cast<int>(u * tc.GetResolution()), 0, tc.GetResolution() - 1);
    const int cz = std::clamp(static_cast<int>(v * tc.GetResolution()), 0, tc.GetResolution() - 1);
    if (tc.HasHole(cx, cz)) return 0.0f;
    if (l.rule.enabled) {
        const float h = tc.SampleHeightLocal(lx, lz);
        const float slope = terrain_slope_degrees(tc, lx, lz);
        d *= std::min(1.0f, terrain_rule_fit(l.rule, h, slope, lx, lz, l.seed * 7919u + 3u) / std::max(1e-3f, l.rule.weight));
    }
    return d * painted;
}

/// The grove pattern of a layer at a local position: 0 deep in a gap, 1 deep in a
/// grove (layers with one clump_seed share it). Only meaningful when clump != 0.
inline float foliage_grove_at(const FoliageLayer& l, float lx, float lz) {
    const float    sc = std::max(1.0f, l.clump_size);
    const uint32_t seed = (l.clump_seed ? l.clump_seed : l.seed) * 2654435761u + 0x51EDu;
    // Two octaves of distortion keep the groves from lining up with the noise lattice.
    const float wx = lx / sc + 0.6f * terrain_detail::fbm(lz / sc * 0.7f, lx / sc * 0.7f, seed + 7u);
    const float wz = lz / sc + 0.6f * terrain_detail::fbm(lx / sc * 0.7f + 3.1f, lz / sc * 0.7f, seed + 11u);
    const float n = terrain_detail::fbm(wx, wz, seed) * 0.5f + 0.5f;   // about 0.5 +- 0.25
    const float t = std::clamp((n - 0.40f) / 0.20f, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline FoliageCollider foliage_collider(const FoliageLayer& l, const FoliageInstance& in) {
    const float h = l.size * in.scale;   // the instance's height
    FoliageCollider c;
    auto trunk = [&](float radius_share, float min_radius, float straight_share) {
        c.radius = std::max(min_radius, radius_share * h * in.width);
        c.height = straight_share * h;
        c.center = in.pos + in.up * (c.radius + 0.5f * c.height);
    };
    switch (l.kind) {
        case FoliageKind::Conifer:   trunk(0.032f, 0.15f, 0.5f); break;   // tapering to the top
        case FoliageKind::Broadleaf: trunk(0.042f, 0.15f, 0.4f); break;   // up to where it splits
        case FoliageKind::Model:     trunk(0.05f, 0.2f, 0.5f); break;     // unknown shape: a stout post
        case FoliageKind::Rock:                                            // a flattened sphere, 1.6 x 1 x 1.3
            c.sphere = true;
            c.radius = 0.55f * h;
            c.center = in.pos + in.up * (0.45f * h);
            break;
        case FoliageKind::Bush:
        case FoliageKind::Grass:
            c.sphere = true;
            c.radius = 0.5f * h;
            c.center = in.pos + in.up * (0.5f * h);
            break;
    }
    return c;
}

/// Calls one(0) .. one(n - 1), on all cores where the caller has them (TerrainTree::Each is the same).
using FoliageEach = std::function<void(std::size_t n, const std::function<void(std::size_t)>& one)>;

namespace foliage_detail {
/// The squares a layer's plants are placed by, one candidate in each, and the cells they are kept in.
template <class Ground>
struct Growth {
    const Ground&           tc;
    const FoliageLayer&     l;
    float  size, half, clump, ca, spacing, top;
    int    steps, side;       // squares, and cells, along the terrain
    float  kept = 1.0f;       // see FoliageScatter

    Growth(const Ground& t, const FoliageLayer& layer) : tc(t), l(layer), size(t.GetSize()), half(size * 0.5f) {
        // One candidate per grid square of this area holds the asked density. Clumping
        // moves growth from the gaps into the groves, which then hold up to 1 + |clump|
        // times the density: the candidates are that much denser, each kept less often.
        clump   = std::clamp(l.clump, -1.0f, 1.0f);
        ca      = std::fabs(clump);
        spacing = std::sqrt(100.0f / (l.density * (1.0f + ca)));
        steps   = std::max(1, static_cast<int>(std::ceil(size / spacing)));
        side    = std::max(1, static_cast<int>(std::ceil(size / kFoliageCell)));
        top     = l.size * std::max(l.min_scale, l.max_scale);
    }
    int cell_of(float at) const { return std::clamp(static_cast<int>((at + half) / kFoliageCell), 0, side - 1); }

    /// The most the mask has anywhere in a cell.
    float mask_most(int cx, int cz) const {
        if (l.mask.empty()) return 1.0f;
        const int   n = l.mask_res();
        const float texels = static_cast<float>(n) / size * kFoliageCell;
        const auto  first = [&](int c) { return std::clamp(static_cast<int>(static_cast<float>(c) * texels - 0.01f), 0, n - 1); };
        const auto  last  = [&](int c) { return c + 1 >= side ? n - 1 : std::clamp(static_cast<int>(static_cast<float>(c + 1) * texels + 0.01f), 0, n - 1); };
        uint8_t most = 0;
        for (int z = first(cz), z1 = last(cz), x0 = first(cx), x1 = last(cx); z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) most = std::max(most, l.mask[static_cast<size_t>(z) * n + x]);
        return most / 255.0f;
    }

    /// Calls `plant(ux, uz, lx, lz, grove)` for every candidate of a cell that grows, always in the same order.
    template <class Plant>
    void grow(int cx, int cz, Plant&& plant) const {
        const float most = mask_most(cx, cz);
        if (most <= 0.0f) return;
        // The squares that reach into it. (Those that reach into its neighbours as well belong to
        // the cell their plant stands in.)
        const auto first = [&](int c) { return std::max(0, static_cast<int>(static_cast<double>(c) * kFoliageCell / spacing - 1e-2)); };
        const auto last  = [&](int c) { return c + 1 >= side ? steps - 1 : std::min(steps - 1, static_cast<int>(static_cast<double>(c + 1) * kFoliageCell / spacing + 1e-2)); };
        const int  x0 = first(cx), x1 = last(cx);
        for (int gz = first(cz), z1 = last(cz); gz <= z1; ++gz)
            for (int gx = x0; gx <= x1; ++gx) {
                const uint32_t ux = static_cast<uint32_t>(gx), uz = static_cast<uint32_t>(gz);
                // The draw it has to stay under comes first: every reason not to grow only makes that harder.
                const float draw = rnd(ux, uz, l.seed, 3);
                if (draw >= most) continue;
                const float lx = -half + (gx + rnd(ux, uz, l.seed, 1)) * spacing;
                if (lx > half || cell_of(lx) != cx) continue;
                const float lz = -half + (gz + rnd(ux, uz, l.seed, 2)) * spacing;
                if (lz > half || cell_of(lz) != cz) continue;
                float keep = foliage_density_at(tc, l, lx, lz, draw);
                float grove = 0.5f;
                if (ca > 0.0f && keep > draw) {
                    grove = foliage_grove_at(l, lx, lz);
                    if (clump < 0.0f) grove = 1.0f - grove;
                    // Averages 1 over the ground (the grove pattern covers about half of it).
                    keep *= (1.0f - ca + 2.0f * ca * grove) / (1.0f + ca);
                }
                if (keep <= 0.0f || draw >= keep) continue;
                if (kept < 1.0f && rnd(ux, uz, l.seed, 9) >= kept) continue;
                plant(ux, uz, lx, lz, grove);
            }
    }

    /// The plants of one cell, new.
    void fill(FoliageCell& c, int cx, int cz) const {
        c.min = glm::vec3(1e30f);
        c.max = glm::vec3(-1e30f);
        c.items.clear();
        grow(cx, cz, [&](uint32_t ux, uint32_t uz, float lx, float lz, float grove) {
            FoliageInstance in;
            in.yaw = rnd(ux, uz, l.seed, 4) * 6.2831853f;
            float st = rnd(ux, uz, l.seed, 5);
            if (ca > 0.0f && l.clump_scale > 0.0f)   // old in the middle of a grove, young at its edge
                st = st + (std::clamp(grove * 1.15f - 0.075f, 0.0f, 1.0f) - st) * std::clamp(l.clump_scale, 0.0f, 1.0f) * 0.8f;
            in.scale = l.min_scale + (l.max_scale - l.min_scale) * st;
            if (l.width_jitter > 0.0f)
                in.width = std::max(0.2f, l.width * (1.0f + (rnd(ux, uz, l.seed, 6) * 2.0f - 1.0f) * std::min(l.width_jitter, 0.9f)));
            else
                in.width = std::max(0.2f, l.width);
            in.up = glm::vec3(0.0f, 1.0f, 0.0f);
            if (l.align_to_slope) {
                const float e = tc.CellSize();
                const float dx = tc.SampleHeightLocal(lx + e, lz) - tc.SampleHeightLocal(lx - e, lz);
                const float dz = tc.SampleHeightLocal(lx, lz + e) - tc.SampleHeightLocal(lx, lz - e);
                in.up = glm::normalize(glm::vec3(-dx, 2.0f * e, -dz));
            }
            if (l.lean > 0.0f) {
                // Most stand near upright; a few lean far (the square of a uniform draw).
                const float a = rnd(ux, uz, l.seed, 7), az = rnd(ux, uz, l.seed, 8) * 6.2831853f;
                const float tilt = std::min(l.lean, 60.0f) * 0.017453293f * a * a;
                in.up = glm::normalize(in.up * std::cos(tilt) + glm::vec3(std::cos(az), 0.0f, std::sin(az)) * std::sin(tilt));
            }
            in.pos = glm::vec3(lx, tc.SampleHeightLocal(lx, lz) - l.sink * l.size * in.scale, lz);
            in.local = foliage_matrix(in, l.size);
            const float r = top * 0.5f;
            c.min = glm::min(c.min, in.pos - glm::vec3(r, 0.0f, r));
            c.max = glm::max(c.max, in.pos + glm::vec3(r, top, r));
            c.items.push_back(in);
        });
    }
};

/// The plants of these cells, new; the others stay as they are.
template <class Ground>
void fill_cells(const Growth<Ground>& g, FoliageScatter& out, int x0, int z0, int x1, int z1, const FoliageEach& each) {
    std::vector<std::ptrdiff_t> more(static_cast<size_t>(std::max(0, z1 - z0 + 1)));
    const auto row = [&](std::size_t r) {
        const int cz = z0 + static_cast<int>(r);
        for (int cx = x0; cx <= x1; ++cx) {
            FoliageCell& c = out.cells[static_cast<size_t>(cz) * g.side + cx];
            const auto was = static_cast<std::ptrdiff_t>(c.items.size());
            g.fill(c, cx, cz);
            more[r] += static_cast<std::ptrdiff_t>(c.items.size()) - was;
        }
    };
    if (each) each(more.size(), row);
    else      for (std::size_t r = 0; r < more.size(); ++r) row(r);
    for (const std::ptrdiff_t m : more) out.count = static_cast<size_t>(static_cast<std::ptrdiff_t>(out.count) + m);
}
}  // namespace foliage_detail

/// Place a layer's instances on a terrain, all of them. `kept`: the share that is left of them, if it
/// is known (FoliageScatter::kept); below 0 they are counted.
inline FoliageScatter scatter_foliage(const TerrainComponent& tc, const FoliageLayer& l, size_t max_instances = kFoliageMost, const FoliageEach& each = {},
                                      float kept = -1.0f) {
    FoliageScatter out;
    if (l.density <= 0.0f || tc.GetSize() <= 0.0f) return out;
    foliage_detail::Growth g(tc, l);
    // How many would grow. (Only where there could be too many: at full density everywhere.)
    if (kept >= 0.0f) {
        g.kept = kept;
    } else if (static_cast<double>(g.steps) * g.steps > static_cast<double>(max_instances)) {
        std::vector<size_t> grown(static_cast<size_t>(g.side));
        const auto row = [&](std::size_t cz) {
            for (int cx = 0; cx < g.side; ++cx) g.grow(cx, static_cast<int>(cz), [&](uint32_t, uint32_t, float, float, float) { ++grown[cz]; });
        };
        if (each) each(grown.size(), row);
        else      for (std::size_t cz = 0; cz < grown.size(); ++cz) row(cz);
        size_t all = 0;
        for (const size_t n : grown) all += n;
        if (all > max_instances) g.kept = static_cast<float>(static_cast<double>(max_instances) / static_cast<double>(all));
    }
    out.cells.resize(static_cast<size_t>(g.side) * g.side);
    out.top = g.top;
    out.reach = g.top * 0.5f;
    out.kept = g.kept;
    foliage_detail::fill_cells(g, out, 0, 0, g.side - 1, g.side - 1, each);
    out.arrange(g.side);
    return out;
}

/// Only what stands in a rectangle of the ground (local, the last ones included), anew, after a
/// change there. `s` was made from the same layer and a terrain of the same size.
inline void scatter_foliage_again(const TerrainComponent& tc, const FoliageLayer& l, FoliageScatter& s, float x0, float z0, float x1, float z1, const FoliageEach& each = {}) {
    if (s.cells.empty()) return;
    foliage_detail::Growth g(tc, l);
    g.kept = s.kept;
    foliage_detail::fill_cells(g, s, g.cell_of(x0), g.cell_of(z0), g.cell_of(x1), g.cell_of(z1), each);
    s.arrange(g.side);
}

/// Paint a layer's density mask with a round brush at a local position:
/// `amount` > 0 grows more, < 0 clears. Returns true when it changed.
inline bool paint_foliage_mask(const TerrainComponent& tc, FoliageLayer& l, float lx, float lz, float radius, float amount,
                               float falloff) {
    if (l.mask.empty()) l.mask.assign(static_cast<size_t>(kFoliageMaskRes) * kFoliageMaskRes, 255);
    const int   n = l.mask_res();
    const float size = tc.GetSize(), half = size * 0.5f;
    const float cx = (lx + half) / size * n, cz = (lz + half) / size * n;
    const float tr = radius / size * n;
    if (tr <= 0.0f) return false;
    bool changed = false;
    for (int z = std::max(0, static_cast<int>(cz - tr)); z <= std::min(n - 1, static_cast<int>(cz + tr)); ++z)
        for (int x = std::max(0, static_cast<int>(cx - tr)); x <= std::min(n - 1, static_cast<int>(cx + tr)); ++x) {
            const float d = std::sqrt((x + 0.5f - cx) * (x + 0.5f - cx) + (z + 0.5f - cz) * (z + 0.5f - cz)) / tr;
            if (d > 1.0f) continue;
            const float    w = std::pow(1.0f - d, 0.5f + falloff * 2.0f);
            uint8_t&       px = l.mask[static_cast<size_t>(z) * n + x];
            const uint8_t  was = px;
            px = static_cast<uint8_t>(std::clamp(static_cast<float>(px) + amount * w * 255.0f, 0.0f, 255.0f));
            changed = changed || px != was;
        }
    return changed;
}

/// A number no other change to any foliage has had. (Counted by each component for itself, the
/// foliage of another scene could be taken for what the card still has.)
inline uint64_t next_foliage_change() {
    static std::atomic<uint64_t> last{0};
    return ++last;
}

class FoliageRegions;

class FoliageComponent final : public Component {
public:
    FoliageComponent() = default;
    FoliageComponent(const FoliageComponent&) = delete;
    FoliageComponent& operator=(const FoliageComponent&) = delete;

    const std::vector<FoliageLayer>& Layers() const { return layers_; }
    /// For changing the layers. Counts as a change: the scatter is rebuilt.
    std::vector<FoliageLayer>& MutableLayers() { MarkChanged(); settings_ = next_foliage_change(); return layers_; }
    /// After changing a layer through a reference kept from MutableLayers().
    void Touch() { MarkChanged(); settings_ = next_foliage_change(); }
    uint64_t Settings() const { return settings_; }

    /// The scatter of each layer, all of it at once: on a large map that takes seconds and hundreds of
    /// megabytes. What only needs the plants around a place asks foliage_regions.h.
    ///
    /// After a change of the ground, the paint or a mask only what stands there is placed anew, and
    /// only the layers that depend on it.
    const std::vector<FoliageScatter>& Scatter(const TerrainComponent& tc, const FoliageEach& each = {}) {
        const Made now = made_of(tc);
        if (now == made_ && scatter_.size() == layers_.size() && !regions_) return scatter_;
        const Since since(tc, made_, now);
        bool other = now.settings != made_.settings || scatter_.size() != layers_.size();
        scatter_.resize(layers_.size());
        kept_.resize(layers_.size(), -1.0f);
        for (size_t i = 0; i < layers_.size(); ++i) {
            const FoliageLayer& l = layers_[i];
            FoliageScatter&     s = scatter_[i];
            glm::vec4 where;
            bool whole = i >= made_from_.size() || !since.only_at(tc, made_from_[i], l, where);
            const bool some = !whole && where.x <= where.z;
            if (some) {
                scatter_foliage_again(tc, l, s, where.x, where.y, where.z, where.w, each);
                // Thinned out, or it would have to be: how much depends on all of them.
                if (!regions_) whole = s.count > kFoliageMost + kFoliageMost / 8 || (s.kept < 1.0f && s.count < kFoliageMost - kFoliageMost / 8);
            }
            // Where the regions are in use, theirs is the share for everybody.
            const float kept = regions_ ? kept_[i] : -1.0f;
            whole = whole || (kept >= 0.0f && !s.cells.empty() && s.kept != kept);
            if (whole) {
                s = scatter_foliage(tc, l, kFoliageMost, each, kept);
                if (kept < 0.0f) kept_[i] = s.kept;
            }
            other = other || whole || some;
        }
        if (other) scatter_version_ = next_foliage_change();
        made_ = now;
        made_from_ = layers_;
        return scatter_;
    }
    uint64_t ScatterVersion() const { return scatter_version_; }
    /// What Scatter() last gave; nothing when that is not kept.
    const std::vector<FoliageScatter>& Placed() const { return scatter_; }
    /// The memory of Scatter() back. The next call places all of them anew.
    void ForgetScatter() {
        if (scatter_.empty()) return;
        std::vector<FoliageScatter>().swap(scatter_);
        made_from_.clear();
        made_ = {};
    }
    /// And that of the regions (foliage_regions.h).
    void ForgetRegions() {
        regions_.reset();
        kept_.clear();
    }

private:
    friend class FoliageRegions;
    friend FoliageRegions& foliage_regions(FoliageComponent& fc);

    std::vector<FoliageLayer>   layers_;
    uint64_t                    settings_ = next_foliage_change();
    // What the scatter was made from. (`of` is only compared.)
    struct Made {
        const void* of = nullptr;
        uint64_t ground = 0, paint = 0, settings = 0;
        int      res = 0, splat_res = 0;
        float    size = 0.0f, height_scale = 0.0f;
        bool operator==(const Made&) const = default;
    };
    Made made_of(const TerrainComponent& tc) const {
        return {&tc, tc.Version(), tc.SplatVersion(), settings_, tc.GetResolution(), tc.SplatResolution(), tc.GetSize(), tc.GetHeightScale()};
    }
    /// What has happened to a terrain between two of them.
    struct Since {
        bool     same_ground, same_paint;
        CellRect ground, paint;
        Since(const TerrainComponent& tc, const Made& was, const Made& now) {
            same_ground = now.of == was.of && now.res == was.res && now.size == was.size && now.height_scale == was.height_scale &&
                          tc.ChangedSince(was.ground, ground);
            same_paint  = now.splat_res == was.splat_res && tc.SplatChangedSince(was.paint, paint);
        }
        /// The part of the ground outside of which the plants of a layer, which was `was`, stand as they
        /// did: x and z from, x and z to, the first above the last when nothing is any of its
        /// business. False: there is no such part.
        bool only_at(const TerrainComponent& tc, const FoliageLayer& was, const FoliageLayer& l, glm::vec4& where) const {
            const bool on_paint = l.on_texture_layer >= 0 && l.on_texture_layer < kTerrainLayers;
            where = glm::vec4(1e30f, 1e30f, -1e30f, -1e30f);
            if (!same_ground || !l.grows_like(was) || (on_paint && !same_paint)) return false;
            if (!l.mask.empty() && !was.mask.empty() && l.mask.size() != was.mask.size()) return false;
            const float half = tc.GetSize() * 0.5f;
            const auto add = [&](const CellRect& c, float texel, float around) {
                if (c.none()) return;
                where = {std::min(where.x, c.x0 * texel - half - around), std::min(where.y, c.z0 * texel - half - around),
                         std::max(where.z, (c.x1 + 1) * texel - half + around), std::max(where.w, (c.z1 + 1) * texel - half + around)};
            };
            add(ground, tc.CellSize(), 2.0f * tc.CellSize());     // (a slope is asked a cell further on)
            if (on_paint) add(paint, tc.GetSize() / static_cast<float>(tc.SplatResolution()), 0.01f);
            const int n = std::max(l.mask.empty() ? 0 : l.mask_res(), was.mask.empty() ? 0 : was.mask_res());
            if (n > 0) add(differ(l.mask, was.mask, n), tc.GetSize() / static_cast<float>(n), 0.01f);
            return true;
        }
    };
    /// (No mask is one that is full everywhere: the first stroke on a layer is a stroke like any other.)
    static CellRect differ(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int side) {
        const std::vector<uint8_t> full(a.size() == b.size() ? 0 : static_cast<size_t>(side) * side, 255);
        if (!full.empty()) return differ(a.empty() ? full : a, b.empty() ? full : b, side);
        CellRect c;
        for (size_t z = 0, n = static_cast<size_t>(side); (z + 1) * n <= a.size(); ++z) {
            const uint8_t *x = a.data() + z * n, *y = b.data() + z * n;
            if (std::memcmp(x, y, n) == 0) continue;
            size_t from = 0, to = n;
            while (x[from] == y[from]) ++from;
            while (x[to - 1] == y[to - 1]) --to;
            c.add(static_cast<int>(from), static_cast<int>(z), static_cast<int>(to) - 1, static_cast<int>(z));
        }
        return c;
    }
    std::vector<FoliageScatter> scatter_;
    Made                        made_;
    std::vector<FoliageLayer>   made_from_;
    uint64_t                    scatter_version_ = 0;
    std::shared_ptr<FoliageRegions> regions_;
    std::vector<float>          kept_;             // the share of each layer that is left (FoliageScatter::kept); below 0: not counted yet
};

}  // namespace schizo::scene
