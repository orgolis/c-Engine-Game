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
// too far away before it looks at a single tree.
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
#include <string>
#include <vector>

namespace schizo::scene {

enum class FoliageKind : int { Conifer = 0, Broadleaf = 1, Bush = 2, Grass = 3, Rock = 4, Model = 5 };
inline const char* const kFoliageKindNames[] = {"Conifer tree", "Broadleaf tree", "Bush", "Grass", "Rock", "Model file"};
inline constexpr int kFoliageKindCount = 6;

inline constexpr float kFoliageCell = 32.0f;    // world units per culling cell
inline constexpr int   kFoliageMaskRes = 128;   // density mask texels per side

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
    std::vector<uint8_t> mask;                         // kFoliageMaskRes^2, 255 = full density; empty = all full

    bool operator==(const FoliageLayer&) const = default;

    float mask_at(float u, float v) const {            // u, v in 0..1 across the terrain
        if (mask.empty()) return 1.0f;
        const int x = std::clamp(static_cast<int>(u * kFoliageMaskRes), 0, kFoliageMaskRes - 1);
        const int z = std::clamp(static_cast<int>(v * kFoliageMaskRes), 0, kFoliageMaskRes - 1);
        return mask[static_cast<size_t>(z) * kFoliageMaskRes + x] / 255.0f;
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

/// How much of the layer's full density grows at a local position: 0..1.
inline float foliage_density_at(const TerrainComponent& tc, const FoliageLayer& l, float lx, float lz) {
    const float size = tc.GetSize(), half = size * 0.5f;
    const float u = (lx + half) / size, v = (lz + half) / size;
    if (u < 0.0f || v < 0.0f || u > 1.0f || v > 1.0f) return 0.0f;
    float d = l.mask_at(u, v);
    if (d <= 0.0f) return 0.0f;
    // A hole in the terrain has no ground to grow on.
    const int cx = std::clamp(static_cast<int>(u * tc.GetResolution()), 0, tc.GetResolution() - 1);
    const int cz = std::clamp(static_cast<int>(v * tc.GetResolution()), 0, tc.GetResolution() - 1);
    if (tc.HasHole(cx, cz)) return 0.0f;
    if (l.rule.enabled) {
        const float h = tc.SampleHeightLocal(lx, lz);
        const float slope = terrain_slope_degrees(tc, lx, lz);
        d *= std::min(1.0f, terrain_rule_fit(l.rule, h, slope, lx, lz, l.seed * 7919u + 3u) / std::max(1e-3f, l.rule.weight));
    }
    if (l.on_texture_layer >= 0 && l.on_texture_layer < kTerrainLayers) {
        const int   res = tc.SplatResolution();
        const int   sx = std::clamp(static_cast<int>(u * res), 0, res - 1), sz = std::clamp(static_cast<int>(v * res), 0, res - 1);
        const float w = tc.Splat()[(static_cast<size_t>(sz) * res + sx) * kSplatChannels + l.on_texture_layer] / 255.0f;
        // Full where the layer is at least min weight, fading to none below half of it.
        const float lo = l.min_texture_weight * 0.5f;
        d *= std::clamp((w - lo) / std::max(1e-3f, l.min_texture_weight - lo), 0.0f, 1.0f);
    }
    return d;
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

/// Place a layer's instances on a terrain.
inline FoliageScatter scatter_foliage(const TerrainComponent& tc, const FoliageLayer& l, size_t max_instances = 400000) {
    using foliage_detail::rnd;
    FoliageScatter out;
    const float size = tc.GetSize(), half = size * 0.5f;
    if (l.density <= 0.0f || size <= 0.0f) return out;
    // One candidate per grid square of this area holds the asked density. Clumping
    // moves growth from the gaps into the groves, which then hold up to 1 + |clump|
    // times the density: the candidates are that much denser, each kept less often.
    const float clump = std::clamp(l.clump, -1.0f, 1.0f), ca = std::fabs(clump);
    const float spacing = std::sqrt(100.0f / (l.density * (1.0f + ca)));
    const int   steps = std::max(1, static_cast<int>(std::ceil(size / spacing)));
    const int   cells_per_side = std::max(1, static_cast<int>(std::ceil(size / kFoliageCell)));
    out.cells.resize(static_cast<size_t>(cells_per_side) * cells_per_side);
    for (FoliageCell& c : out.cells) {
        c.min = glm::vec3(1e30f);
        c.max = glm::vec3(-1e30f);
    }
    const float top = l.size * std::max(l.min_scale, l.max_scale);
    out.top = top;
    out.reach = top * 0.5f;
    for (int gz = 0; gz < steps && out.count < max_instances; ++gz)
        for (int gx = 0; gx < steps && out.count < max_instances; ++gx) {
            const uint32_t ux = static_cast<uint32_t>(gx), uz = static_cast<uint32_t>(gz);
            const float    lx = -half + (gx + rnd(ux, uz, l.seed, 1)) * spacing;
            const float    lz = -half + (gz + rnd(ux, uz, l.seed, 2)) * spacing;
            if (lx > half || lz > half) continue;
            float keep = foliage_density_at(tc, l, lx, lz);
            float grove = 0.5f;
            if (ca > 0.0f && keep > 0.0f) {
                grove = foliage_grove_at(l, lx, lz);
                if (clump < 0.0f) grove = 1.0f - grove;
                // Averages 1 over the ground (the grove pattern covers about half of it).
                keep *= (1.0f - ca + 2.0f * ca * grove) / (1.0f + ca);
            }
            if (keep <= 0.0f || rnd(ux, uz, l.seed, 3) >= keep) continue;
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
            const int cx = std::clamp(static_cast<int>((lx + half) / kFoliageCell), 0, cells_per_side - 1);
            const int cz = std::clamp(static_cast<int>((lz + half) / kFoliageCell), 0, cells_per_side - 1);
            FoliageCell& c = out.cells[static_cast<size_t>(cz) * cells_per_side + cx];
            const float  r = top * 0.5f;
            c.min = glm::min(c.min, in.pos - glm::vec3(r, 0.0f, r));
            c.max = glm::max(c.max, in.pos + glm::vec3(r, top, r));
            c.items.push_back(in);
            ++out.count;
        }
    out.arrange(cells_per_side);
    return out;
}

/// Paint a layer's density mask with a round brush at a local position:
/// `amount` > 0 grows more, < 0 clears. Returns true when it changed.
inline bool paint_foliage_mask(const TerrainComponent& tc, FoliageLayer& l, float lx, float lz, float radius, float amount,
                               float falloff) {
    if (l.mask.empty()) l.mask.assign(static_cast<size_t>(kFoliageMaskRes) * kFoliageMaskRes, 255);
    const float size = tc.GetSize(), half = size * 0.5f;
    const float cx = (lx + half) / size * kFoliageMaskRes, cz = (lz + half) / size * kFoliageMaskRes;
    const float tr = radius / size * kFoliageMaskRes;
    if (tr <= 0.0f) return false;
    bool changed = false;
    for (int z = std::max(0, static_cast<int>(cz - tr)); z <= std::min(kFoliageMaskRes - 1, static_cast<int>(cz + tr)); ++z)
        for (int x = std::max(0, static_cast<int>(cx - tr)); x <= std::min(kFoliageMaskRes - 1, static_cast<int>(cx + tr)); ++x) {
            const float d = std::sqrt((x + 0.5f - cx) * (x + 0.5f - cx) + (z + 0.5f - cz) * (z + 0.5f - cz)) / tr;
            if (d > 1.0f) continue;
            const float    w = std::pow(1.0f - d, 0.5f + falloff * 2.0f);
            uint8_t&       px = l.mask[static_cast<size_t>(z) * kFoliageMaskRes + x];
            const uint8_t  was = px;
            px = static_cast<uint8_t>(std::clamp(static_cast<float>(px) + amount * w * 255.0f, 0.0f, 255.0f));
            changed = changed || px != was;
        }
    return changed;
}

/// What a FoliageComponent's cached scatter was built from: when any of it
/// changes, the scatter is rebuilt.
struct FoliageStamp {
    uint64_t terrain_version = 0, splat_version = 0, settings = 0;
    bool operator==(const FoliageStamp& o) const {
        return terrain_version == o.terrain_version && splat_version == o.splat_version && settings == o.settings;
    }
};

/// A number no other change to any foliage has had. (Counted by each component for itself, the
/// foliage of another scene could be taken for what the card still has.)
inline uint64_t next_foliage_change() {
    static std::atomic<uint64_t> last{0};
    return ++last;
}

class FoliageComponent final : public Component {
public:
    const std::vector<FoliageLayer>& Layers() const { return layers_; }
    /// For changing the layers. Counts as a change: the scatter is rebuilt.
    std::vector<FoliageLayer>& MutableLayers() { MarkChanged(); settings_ = next_foliage_change(); return layers_; }
    /// After changing a layer through a reference kept from MutableLayers().
    void Touch() { MarkChanged(); settings_ = next_foliage_change(); }
    uint64_t Settings() const { return settings_; }

    /// The scatter of each layer, rebuilt when the terrain or the settings changed.
    const std::vector<FoliageScatter>& Scatter(const TerrainComponent& tc) {
        const FoliageStamp now{tc.Version(), tc.SplatVersion(), settings_};
        if (!(now == built_) || scatter_.size() != layers_.size()) {
            scatter_.clear();
            for (const FoliageLayer& l : layers_) scatter_.push_back(scatter_foliage(tc, l));
            built_ = now;
            scatter_version_ = next_foliage_change();
        }
        return scatter_;
    }
    uint64_t ScatterVersion() const { return scatter_version_; }

private:
    std::vector<FoliageLayer>   layers_;
    uint64_t                    settings_ = next_foliage_change();
    std::vector<FoliageScatter> scatter_;
    FoliageStamp                built_{};
    uint64_t                    scatter_version_ = 0;
};

}  // namespace schizo::scene
