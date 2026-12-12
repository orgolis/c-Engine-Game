#pragma once

// ============================================================================
// Procedural trees -- a trunk that splits into limbs, branches and twigs,
// with leaves where the twigs end (broadleaf) or whorls of drooping branches
// covered in needle tufts (conifer). And (0.9.4) rocks and bushes.
// ============================================================================
//
// The foliage system's built-in Conifer, Broadleaf, Rock and Bush kinds draw
// these (an imported model is the Model kind). A tree is grown recursively: each
// branch is a tapering tube along a gently bending path; children leave it
// at a golden-angle spread, shorter and thinner; the last level carries the
// leaves. `detail` 0 is the full tree, 1 a lighter one for middle distance.
//
// The tree stands in a 1-tall frame: base at the origin, top full y = 1, so
// the foliage layer's size scales it. Leaves are single-sided quads meant to
// be drawn double-sided; their normals point out of the crown, which lights
// a crown like a canopy rather than like a heap of flat cards.
//
// Pure: no GPU. Checked by tools/terrainbrush_check.

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace schizo::scene {

struct TreeVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
};

struct TreeMeshData {
    std::vector<TreeVertex> bark_vertices, leaf_vertices;
    std::vector<uint32_t>   bark_indices, leaf_indices;
    int branches = 0;                        // tubes grown (trunk included)
    size_t triangles() const { return (bark_indices.size() + leaf_indices.size()) / 3; }
};

namespace tree_detail {

struct Rand {
    uint32_t s;
    float next() { s = s * 1664525u + 1013904223u; return static_cast<float>(s >> 8) / 16777216.0f; }
    float range(float a, float b) { return a + (b - a) * next(); }
};

inline glm::vec3 any_perpendicular(const glm::vec3& d) {
    const glm::vec3 a = std::fabs(d.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
    return glm::normalize(glm::cross(d, a));
}

inline float radius_at(float r0, float r1, float t) { return r0 + (r1 - r0) * std::clamp(t, 0.0f, 1.0f); }

// A tapering tube through `pts`, radius r0 at the first point to r1 at the
// last, its end closed by a low dome (not a tip too thin to see). An open
// end was a hole: the bark is drawn one-sided, so through it the far wall's
// inside was culled and the tube showed what was behind it -- forks looked
// see-through. A tube that starts inside its parent (every branch, every
// limb) or under the ground (the trunk) needs no cap there.
inline void tube(TreeMeshData& m, const std::vector<glm::vec3>& pts, float r0, float r1, int sides,
                 bool cap_start = false) {
    const float pi = 3.14159265358979323846f;
    if (pts.size() < 2 || sides < 3) return;
    const uint32_t base = static_cast<uint32_t>(m.bark_vertices.size());
    const size_t n = pts.size();
    glm::vec3 side = any_perpendicular(glm::normalize(pts[1] - pts[0]));
    // Bark texture (0.9.20): once round the tube, and along it by length over
    // circumference, so its texels stay square on a trunk and on a twig.
    const float around = 2.0f * pi * std::max(0.5f * (r0 + r1), 1e-4f);
    float along_v = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        if (i > 0) along_v += glm::length(pts[i] - pts[i - 1]) / around;
        const glm::vec3 dir = glm::normalize(i + 1 < n ? pts[i + 1] - pts[i] : pts[i] - pts[i - 1]);
        // Carry the frame along the path so the tube does not twist.
        side = glm::normalize(side - dir * glm::dot(side, dir));
        const glm::vec3 up = glm::cross(dir, side);
        const float t = static_cast<float>(i) / static_cast<float>(n - 1);
        const float r = r0 + (r1 - r0) * t;
        for (int s = 0; s <= sides; ++s) {
            const float a = 2.0f * pi * static_cast<float>(s) / static_cast<float>(sides);
            const glm::vec3 nrm = side * std::cos(a) + up * std::sin(a);
            m.bark_vertices.push_back({pts[i] + nrm * r, nrm, glm::vec2(static_cast<float>(s) / sides, along_v)});
        }
    }
    const uint32_t ring = static_cast<uint32_t>(sides + 1);
    for (uint32_t i = 0; i + 1 < n; ++i)
        for (uint32_t s = 0; s < static_cast<uint32_t>(sides); ++s) {
            const uint32_t a = base + i * ring + s, b = a + 1, c = a + ring, d = c + 1;
            // Counter-clockwise seen from outside (cross(b - a, c - a) along the
            // normal): the bark is one-sided, and until 0.9.19 it was wound the
            // other way -- every trunk and branch showed its inside, not its outside.
            m.bark_indices.insert(m.bark_indices.end(), {a, b, c, b, d, c});
        }
    // The caps: the end ring again with normals bent outward, and a tip a
    // little beyond it. Wound like the sides (their front faces out).
    auto cap = [&](size_t i, float r, const glm::vec3& out, bool at_end) {
        const uint32_t c0 = static_cast<uint32_t>(m.bark_vertices.size());
        for (int s = 0; s <= sides; ++s) {
            const TreeVertex v = m.bark_vertices[base + i * ring + static_cast<uint32_t>(s)];
            m.bark_vertices.push_back({v.position, glm::normalize(v.normal + out), v.uv});
        }
        const uint32_t tip = static_cast<uint32_t>(m.bark_vertices.size());
        m.bark_vertices.push_back({pts[i] + out * (r * 0.6f), out, glm::vec2(0.5f, at_end ? along_v : 0.0f)});
        for (uint32_t s = 0; s < static_cast<uint32_t>(sides); ++s) {
            if (at_end) m.bark_indices.insert(m.bark_indices.end(), {c0 + s, c0 + s + 1, tip});
            else        m.bark_indices.insert(m.bark_indices.end(), {c0 + s, tip, c0 + s + 1});
        }
    };
    if (cap_start) cap(0, r0, -glm::normalize(pts[1] - pts[0]), false);
    if (r1 >= 0.0025f) cap(n - 1, r1, glm::normalize(pts[n - 1] - pts[n - 2]), true);
    ++m.branches;
}

// One leaf (or needle tuft, when long and thin): a quad at `p` facing `face`,
// lit with `light_n` (out of the crown).
inline void leaf(TreeMeshData& m, const glm::vec3& p, const glm::vec3& face, const glm::vec3& along, float w, float h,
                 const glm::vec3& light_n) {
    const glm::vec3 a = glm::normalize(along - face * glm::dot(along, face));
    const glm::vec3 b = glm::normalize(glm::cross(face, a));
    const uint32_t i = static_cast<uint32_t>(m.leaf_vertices.size());
    m.leaf_vertices.push_back({p - b * (w * 0.5f), light_n, {0, 0}});
    m.leaf_vertices.push_back({p + b * (w * 0.5f), light_n, {1, 0}});
    m.leaf_vertices.push_back({p + b * (w * 0.5f) + a * h, light_n, {1, 1}});
    m.leaf_vertices.push_back({p - b * (w * 0.5f) + a * h, light_n, {0, 1}});
    m.leaf_indices.insert(m.leaf_indices.end(), {i, i + 1, i + 2, i, i + 2, i + 3});
}

// A path from `start` along `dir` for `length`, bending towards `bend` (unit
// per length; up for broadleaf limbs, down for conifer branches).
inline std::vector<glm::vec3> path(const glm::vec3& start, glm::vec3 dir, float length, const glm::vec3& bend, int segments,
                                   Rand& rnd, float wobble) {
    std::vector<glm::vec3> p{start};
    glm::vec3 at = start;
    const float step = length / static_cast<float>(segments);
    for (int i = 0; i < segments; ++i) {
        dir = glm::normalize(dir + bend * step + glm::vec3(rnd.range(-1, 1), rnd.range(-1, 1), rnd.range(-1, 1)) * wobble * step);
        at += dir * step;
        p.push_back(at);
    }
    return p;
}

// A direction `angle` away from `d`, turned `azimuth` around it.
inline glm::vec3 spread(const glm::vec3& d, float angle, float azimuth) {
    const glm::vec3 side = any_perpendicular(d);
    const glm::vec3 off = glm::angleAxis(azimuth, d) * side;
    return glm::normalize(d * std::cos(angle) + off * std::sin(angle));
}

inline glm::vec3 point_on(const std::vector<glm::vec3>& p, float t) {
    const float f = std::clamp(t, 0.0f, 1.0f) * static_cast<float>(p.size() - 1);
    const size_t i = std::min(static_cast<size_t>(f), p.size() - 2);
    return glm::mix(p[i], p[i + 1], f - static_cast<float>(i));
}

}  // namespace tree_detail

// ============================================================================
// Tree assemblies (0.9.14; foliage plan phase 2a). A tree is a skeleton (one
// bone per trunk, limb and branch), its wood (one mesh per detail, each vertex
// tied to the bone it grew on), and placements of small shared parts -- twigs
// with their leaves, needle sprays -- each on a bone. The parts are the same
// meshes for every tree of a kind, so the GPU draws them once per part for
// all trees (vulkan_gpu_instances.h, Bucket::repeat), and many tree shapes
// cost hardly more memory than a few. Every tree of a kind places each part
// the same number of times, at the same place in its list (placements are
// sorted by part): one draw per part covers every variant.
//
// generate_*_tree bakes an assembly into one mesh (the classic draw path and
// the checks use that). The bones are at rest; wind on them is phase 2b.
// ============================================================================

/// Bumped whenever a change to the growers changes what a seed grows: baked
/// data kept per tree (foliage_voxels.h's cache) is keyed by it.
inline constexpr uint32_t kTreeGrowerVersion = 2;   // 2 (0.9.19): bark wound outward

struct TreeBone {
    int       parent = -1;
    glm::vec3 base{0.0f}, tip{0.0f};   // at rest, tree space
    float     radius = 0.0f;           // at the base
    int       group = 0;               // stiffness: 0 trunk, 1 limb, 2 branch
};

struct TreePlacement {
    uint32_t  part = 0;
    uint32_t  bone = 0;
    glm::mat4 transform{1.0f};   // part space to tree space (rotation, uniform scale, offset)
};

struct TreeAssembly {
    std::vector<TreeBone>      bones;
    TreeMeshData               wood[2];         // per detail: bark only
    std::vector<uint32_t>      wood_bone[2];    // per wood vertex
    std::vector<TreePlacement> placements[2];   // per detail, sorted by part
};

namespace tree_detail {

constexpr float kGolden = 2.39996323f;

// A frame at `at` whose +Y is `y`, turned `azimuth` around it, scaled `s`.
inline glm::mat4 place(const glm::vec3& at, glm::vec3 y, float azimuth, float s) {
    y = glm::normalize(y);
    const glm::vec3 x = glm::angleAxis(azimuth, y) * any_perpendicular(y);
    const glm::vec3 z = glm::cross(x, y);
    glm::mat4 m(1.0f);
    m[0] = glm::vec4(x * s, 0.0f);
    m[1] = glm::vec4(y * s, 0.0f);
    m[2] = glm::vec4(z * s, 0.0f);
    m[3] = glm::vec4(at, 1.0f);
    return m;
}

// The path with about half its points (ends kept): the lighter detail's wood.
inline std::vector<glm::vec3> thinned(const std::vector<glm::vec3>& p) {
    if (p.size() <= 3) return p;
    std::vector<glm::vec3> q;
    for (size_t i = 0; i + 1 < p.size(); i += 2) q.push_back(p[i]);
    q.push_back(p.back());
    return q;
}

// Grows a bone and its wood in both details.
struct Grower {
    TreeAssembly& a;
    uint32_t bone(int parent, const std::vector<glm::vec3>& p, float r, int group) {
        a.bones.push_back({parent, p.front(), p.back(), r, group});
        return static_cast<uint32_t>(a.bones.size() - 1);
    }
    void wood(int detail, uint32_t b, const std::vector<glm::vec3>& p, float r0, float r1, int sides) {
        tube(a.wood[detail], detail == 0 ? p : thinned(p), r0, r1, sides);
        a.wood_bone[detail].resize(a.wood[detail].bark_vertices.size(), b);
    }
};

inline void sort_placements(TreeAssembly& a) {
    for (auto& p : a.placements)
        std::stable_sort(p.begin(), p.end(), [](const TreePlacement& x, const TreePlacement& y) { return x.part < y.part; });
}

// Broadleaf part sizes: a twig this long (tree units) carries the near
// detail's leaves; a branch part is this long, and placements scale it to
// the branch they stand for.
constexpr float kTwigLength = 0.075f;
constexpr float kBranchLength = 0.18f;

}  // namespace tree_detail

/// The parts every broadleaf tree places, per detail: 4 whole branches,
/// each with its leaves -- near, 3 twigs along it and 1 at its end, each with
/// a cluster; middle, a large cluster at its end and a smaller one half way.
/// A part grows along +Y from its origin (kBranchLength long); its leaves are
/// lit as if +Y were out of the crown (placements point it about that way).
/// Whole branches, not single twigs: a quarter of the instances to draw.
inline std::vector<TreeMeshData> broadleaf_parts(int detail, float leaves = 1.0f) {
    using namespace tree_detail;
    std::vector<TreeMeshData> parts;
    // `leaves` (0.9.20): x leaves per cluster, a little larger too; 1 grows as before.
    const float grow = 0.8f + 0.2f * leaves;
    auto cluster = [leaves, grow](TreeMeshData& m, Rand& rnd, const glm::vec3& at, float radius, int count, float size) {
        count = std::max(1, static_cast<int>(std::lround(static_cast<float>(count) * leaves)));
        size *= grow;
        radius *= 0.9f + 0.1f * leaves;
        for (int k = 0; k < count; ++k) {
            const glm::vec3 off = glm::vec3(rnd.range(-1, 1), rnd.range(-0.7f, 1), rnd.range(-1, 1)) * radius;
            const glm::vec3 p = at + off;
            const glm::vec3 out = glm::normalize(glm::vec3(0, 1, 0) + off / radius * 0.6f);
            const glm::vec3 face = glm::normalize(out + glm::vec3(rnd.range(-0.6f, 0.6f), rnd.range(-0.3f, 0.6f), rnd.range(-0.6f, 0.6f)));
            const glm::vec3 along = glm::normalize(glm::vec3(rnd.range(-1, 1), rnd.range(-0.2f, 1), rnd.range(-1, 1)));
            leaf(m, p, face, along, size * rnd.range(0.7f, 1.1f), size * rnd.range(0.9f, 1.3f), out);
        }
    };
    const bool full = detail == 0;
    for (uint32_t k = 0; k < 4; ++k) {
        TreeMeshData m;
        Rand rnd{(full ? 0x51ED270Bu : 0x2545F491u) + k * 7919u};
        const glm::vec3 bend(rnd.range(-0.3f, 0.3f), 0.0f, rnd.range(-0.3f, 0.3f));
        const auto br = path(glm::vec3(0.0f), glm::vec3(0, 1, 0), kBranchLength, bend, 3, rnd, 0.6f);
        tube(m, full ? br : thinned(br), 0.008f, 0.0035f, full ? 4 : 3);
        if (full) {
            float az = rnd.range(0.0f, 6.28f);
            for (int t = 0; t < 4; ++t, az += kGolden) {
                const float tt = t < 3 ? rnd.range(0.4f, 0.95f) : 1.0f;
                const glm::vec3 at = point_on(br, tt);
                const glm::vec3 td = t < 3 ? spread(glm::vec3(0, 1, 0), rnd.range(0.5f, 1.0f), az) : glm::vec3(0, 1, 0);
                const auto twig = path(at, td, kTwigLength, glm::vec3(0.0f), 2, rnd, 0.6f);
                tube(m, twig, 0.0034f, 0.0017f, 3);
                cluster(m, rnd, twig.back(), 0.055f, 14, 0.045f);
            }
        } else {
            cluster(m, rnd, br.back(), 0.075f, 9, 0.085f);
            cluster(m, rnd, point_on(br, 0.5f), 0.06f, 5, 0.08f);
        }
        parts.push_back(std::move(m));
    }
    return parts;
}

/// How a tree's crown is shaped (0.9.19), on top of what its kind grows. The
/// defaults grow the trees exactly as before. Every tree of one kind and one
/// shape places each part equally often (the GPU path relies on it); trees of
/// different shapes are built and baked apart.
struct TreeShape {
    float spread = 1.0f;   // the angle of limbs and branches from the trunk, x: < 1 upright and narrow, > 1 wide
    float droop  = 0.0f;   // 0..1: limbs and branches bend down (1: weeping)
    float trunk  = 1.0f;   // how high the crown starts, x (bare trunk below it)
    float leaves = 1.0f;   // 0.9.20: leaves per twig (and a little their size), x: 0.5 sparse .. 2 lush
    bool is_default() const { return spread == 1.0f && droop == 0.0f && trunk == 1.0f && leaves == 1.0f; }
    /// The shape rounded the way it is built: two shapes with one key grow alike.
    TreeShape quantized() const {
        auto q = [](float v, float step) { return std::round(v / step) * step; };
        return {std::clamp(q(spread, 0.05f), 0.2f, 2.0f), std::clamp(q(droop, 0.05f), 0.0f, 1.0f),
                std::clamp(q(trunk, 0.05f), 0.3f, 2.5f), std::clamp(q(leaves, 0.05f), 0.5f, 2.0f)};
    }
    uint32_t key() const {   // 0 for the default shape
        if (is_default()) return 0u;
        const TreeShape r = quantized();
        return 1u + static_cast<uint32_t>(std::lround(r.spread * 20.0f)) * 10000u +
               static_cast<uint32_t>(std::lround(r.droop * 20.0f)) * 100u + static_cast<uint32_t>(std::lround(r.trunk * 20.0f)) +
               static_cast<uint32_t>(std::lround(r.leaves * 20.0f)) * 1000000u;
    }
};

/// A broadleaf tree's skeleton, wood and part placements: the trunk splits
/// into 5 limbs, each with 4 branches; the wood is trunk and limbs, every
/// branch is a placed part (its j-th branch on a limb is part j, in both
/// details), scaled to the branch's length.
inline TreeAssembly broadleaf_assembly(uint32_t seed, const TreeShape& shape = {}) {
    const TreeShape sh = shape.is_default() ? shape : shape.quantized();
    using namespace tree_detail;
    TreeAssembly a;
    Grower g{a};
    Rand rnd{seed * 747796405u + 2891336453u};
    const glm::vec3 crown_centre(0.0f, 0.68f, 0.0f);
    auto out_of_crown = [&](const glm::vec3& p) { return glm::normalize(p - crown_centre + glm::vec3(0, 0.15f, 0)); };
    // Trunk: up to where it splits, leaning a little.
    const glm::vec3 lean(rnd.range(-0.08f, 0.08f), 1.0f, rnd.range(-0.08f, 0.08f));
    const float split = std::clamp(rnd.range(0.36f, 0.46f) * sh.trunk, 0.12f, 0.8f);
    const auto trunk = path(glm::vec3(0.0f), glm::normalize(lean), split, glm::vec3(0.0f), 5, rnd, 0.25f);
    const float r_trunk = 0.034f;
    const uint32_t tb = g.bone(-1, trunk, r_trunk, 0);
    g.wood(0, tb, trunk, r_trunk, r_trunk * 0.72f, 7);
    g.wood(1, tb, trunk, r_trunk, r_trunk * 0.72f, 5);
    const glm::vec3 top = trunk.back();
    const glm::vec3 trunk_dir = glm::normalize(trunk.back() - trunk[trunk.size() - 2]);

    float az = rnd.range(0.0f, 6.28f);
    for (int i = 0; i < 5; ++i, az += kGolden) {
        const glm::vec3 d = spread(glm::vec3(0, 1, 0), std::min(rnd.range(0.55f, 0.95f) * sh.spread, 1.75f), az);
        // A weeping crown reaches further: its limbs hang back down.
        const float len = rnd.range(0.30f, 0.40f) * (1.0f + 0.35f * sh.droop);
        // Each limb starts a little down inside the trunk (on its axis, and
        // narrower than it), so the fork is solid.
        const float lr0 = r_trunk * 0.62f, lr1 = r_trunk * 0.3f;
        const auto limb = path(top - trunk_dir * lr0, d, len, glm::vec3(0, 0.9f - 1.8f * sh.droop, 0), 4, rnd, 0.5f);
        const uint32_t lb = g.bone(static_cast<int>(tb), limb, lr0, 1);
        g.wood(0, lb, limb, lr0, lr1, 5);
        g.wood(1, lb, limb, lr0, lr1, 4);
        float az2 = rnd.range(0.0f, 6.28f);
        for (int j = 0; j < 4; ++j, az2 += kGolden) {
            const float t = rnd.range(0.35f, 0.95f);
            const glm::vec3 at = point_on(limb, t);
            const glm::vec3 pd = glm::normalize(limb.back() - limb.front());
            const glm::vec3 bd = spread(pd, std::min(rnd.range(0.5f, 0.9f) * sh.spread, 1.6f), az2);
            const float blen = len * rnd.range(0.45f, 0.6f);
            const auto br = path(at, bd, blen, glm::vec3(0, 0.6f - 5.0f * sh.droop, 0), 3, rnd, 0.6f);
            const uint32_t bb = g.bone(static_cast<int>(lb), br, std::min(r_trunk * 0.3f, radius_at(lr0, lr1, t) * 0.85f), 2);
            // Leaning a little out of the crown, where its leaves face.
            const glm::vec3 y = glm::normalize(glm::normalize(br.back() - br.front()) * 2.0f + out_of_crown(br.back()));
            const glm::mat4 m = place(at, y, rnd.range(0.0f, 6.28f), blen / kBranchLength);
            a.placements[0].push_back({static_cast<uint32_t>(j), bb, m});
            a.placements[1].push_back({static_cast<uint32_t>(j), bb, m});
        }
    }
    sort_placements(a);
    return a;
}

namespace tree_detail {

// Conifer branches come in 4 reach classes (by whorl height), 2 shapes each;
// part c * 2 + s. Part 8 is the leader's sprays at the top.
constexpr int   kConiferWhorls = 11;
constexpr int   kConiferPerWhorl = 7;
constexpr int   kConiferClasses = 4;
constexpr float kConiferElevation = 1.375f;   // from straight up: a little above horizontal

inline int   conifer_class(int whorl) { return std::min(kConiferClasses - 1, whorl * kConiferClasses / kConiferWhorls); }
inline float conifer_height(float whorl) { return 0.16f + 0.8f * whorl / static_cast<float>(kConiferWhorls); }
inline float conifer_reach(float h) { return 0.05f + 0.38f * std::pow(std::max(0.0f, 1.0f - h), 0.9f); }
inline float conifer_class_height(int c) {
    float sum = 0.0f;
    int n = 0;
    for (int w = 0; w < kConiferWhorls; ++w)
        if (conifer_class(w) == c) { sum += conifer_height(static_cast<float>(w)); ++n; }
    return n ? sum / static_cast<float>(n) : 0.5f;
}

}  // namespace tree_detail

/// The parts every conifer places, per detail: 8 needle-covered branches (4
/// reach classes, 2 shapes each) growing along +Z from the trunk's axis, and
/// the leader's sprays. Near: many fine sprays; middle: fewer, wider ones,
/// so the crown still reads as full.
inline std::vector<TreeMeshData> conifer_parts(int detail, float leaves = 1.0f) {
    using namespace tree_detail;
    const bool full = detail == 0;
    const float grow = 0.8f + 0.2f * leaves;   // 0.9.20: lusher sprays
    std::vector<TreeMeshData> parts;
    const glm::vec3 d0(0.0f, std::cos(kConiferElevation), std::sin(kConiferElevation));
    for (int c = 0; c < kConiferClasses; ++c)
        for (uint32_t s = 0; s < 2; ++s) {
            TreeMeshData m;
            Rand rnd{0x9E3779B1u + static_cast<uint32_t>(c) * 7919u + s * 104729u};
            const float h = conifer_class_height(c);
            const float br0 = std::min(0.008f * (1.0f - h * 0.5f), radius_at(0.026f, 0.003f, h) * 0.85f);
            const auto br = path(glm::vec3(0.0f), d0, conifer_reach(h), glm::vec3(0, -0.9f, 0), full ? 3 : 2, rnd, 0.3f);
            tube(m, br, br0, std::min(0.002f, br0 * 0.6f), full ? 4 : 3);
            // Needle sprays along it: narrow strips fanned out on both sides
            // and a little up, like a fir's flat sprays.
            const int tufts = std::max(2, static_cast<int>(std::lround((full ? 7.0f : 4.0f) * leaves)));
            const int per_side = std::max(1, static_cast<int>(std::lround((full ? 3.0f : 1.0f) * std::sqrt(leaves))));
            const glm::vec3 bd = glm::normalize(br.back() - br.front());
            const glm::vec3 across = glm::normalize(glm::cross(bd, glm::vec3(0, 1, 0)));
            for (int k = 0; k < tufts; ++k) {
                const float t = (static_cast<float>(k) + 0.5f) / static_cast<float>(tufts);
                const glm::vec3 p = point_on(br, t);
                const glm::vec3 out = glm::normalize(glm::vec3(p.x, 0.35f, p.z) + glm::vec3(0, 0.2f, 0));
                const float sz = (full ? 0.04f : 0.075f) * (1.2f - h * 0.6f) * (1.1f - 0.4f * t) * grow;
                for (int side = -1; side <= 1; side += 2)
                    for (int q = 0; q < per_side; ++q) {
                        const float fan = 0.25f + 0.3f * static_cast<float>(q) + rnd.range(-0.1f, 0.1f);
                        const glm::vec3 dir = glm::normalize(bd * (1.0f - fan) + across * (static_cast<float>(side) * fan) +
                                                             glm::vec3(0, rnd.range(-0.15f, 0.1f), 0));
                        const glm::vec3 face = glm::normalize(glm::vec3(0, 1, 0) + across * (static_cast<float>(side) * 0.35f));
                        leaf(m, p, face, dir, sz * (full ? 0.55f : 1.0f), sz * 2.6f, out);
                    }
            }
            parts.push_back(std::move(m));
        }
    // The leader: small sprays round the very top (placed at the trunk's tip).
    TreeMeshData lead;
    for (int k = 0; k < 5; ++k) {
        const glm::vec3 d = spread(glm::vec3(0, 1, 0), 0.6f, static_cast<float>(k) * kGolden);
        leaf(lead, glm::vec3(0, -0.07f, 0), glm::normalize(glm::vec3(d.x, 0.4f, d.z)), d, 0.018f, 0.06f,
             glm::normalize(glm::vec3(d.x, 0.6f, d.z)));
    }
    parts.push_back(std::move(lead));
    return parts;
}

/// A conifer's skeleton, wood and placements: a straight, tapering trunk to
/// the top, with 11 whorls of 7 drooping branches that shorten towards the
/// top. The middle detail places 4 of each whorl's 7.
inline TreeAssembly conifer_assembly(uint32_t seed, const TreeShape& shape = {}) {
    const TreeShape sh = shape.is_default() ? shape : shape.quantized();
    // Where the lowest whorl grows, and the pitch of every branch below level.
    const float lowest = std::clamp(0.16f * sh.trunk, 0.05f, 0.6f);
    const float pitch = 0.75f * sh.droop - 0.35f * std::max(0.0f, 1.0f - sh.spread);
    using namespace tree_detail;
    TreeAssembly a;
    Grower g{a};
    Rand rnd{seed * 2246822519u + 3266489917u};
    const auto trunk = path(glm::vec3(0.0f), glm::vec3(0, 1, 0), 1.0f, glm::vec3(0.0f), 7, rnd, 0.04f);
    const uint32_t tb = g.bone(-1, trunk, 0.026f, 0);
    g.wood(0, tb, trunk, 0.026f, 0.003f, 6);
    g.wood(1, tb, trunk, 0.026f, 0.003f, 5);
    float az = rnd.range(0.0f, 6.28f);
    for (int w = 0; w < kConiferWhorls; ++w) {
        const float wf = static_cast<float>(w) + rnd.range(-0.2f, 0.2f);
        const float h = sh.trunk == 1.0f ? conifer_height(wf)
                                         : lowest + (0.96f - lowest) * wf / static_cast<float>(kConiferWhorls);
        const int c = conifer_class(w);
        const float s = std::clamp(conifer_reach(h) * rnd.range(0.85f, 1.1f) / conifer_reach(conifer_class_height(c)), 0.75f, 1.3f) *
                        std::min(sh.spread, 1.6f);
        const glm::vec3 at = point_on(trunk, h);
        for (int b = 0; b < kConiferPerWhorl; ++b, az += kGolden) {
            // The part grows along +Z: turn it to this branch's heading.
            const glm::vec3 z(std::sin(az), 0.0f, std::cos(az));
            const glm::vec3 y(0, 1, 0);
            const glm::vec3 x = glm::cross(y, z);
            glm::mat4 m(1.0f);
            m[0] = glm::vec4(x * s, 0.0f);
            m[1] = glm::vec4(y * s, 0.0f);
            m[2] = glm::vec4(z * s, 0.0f);
            m[3] = glm::vec4(at, 1.0f);
            // Pitched about the branch's own side: down when drooping, up when narrow.
            if (pitch != 0.0f) {
                const float cp = std::cos(pitch), sp = std::sin(pitch);
                const glm::vec4 y1 = m[1] * cp + m[2] * sp, z1 = m[2] * cp - m[1] * sp;
                m[1] = y1;
                m[2] = z1;
            }
            const glm::vec3 tip = glm::vec3(m * glm::vec4(0.0f, std::cos(kConiferElevation), std::sin(kConiferElevation), 0.0f)) *
                                  conifer_reach(h) * std::min(sh.spread, 1.6f) + at;
            const uint32_t bb = g.bone(static_cast<int>(tb), {at, tip}, 0.008f * (1.0f - h * 0.5f), 1);
            const uint32_t part = static_cast<uint32_t>(c * 2 + (b & 1));
            a.placements[0].push_back({part, bb, m});
            if (b < 4) a.placements[1].push_back({part, bb, m});
        }
    }
    glm::mat4 lead(1.0f);
    lead[3] = glm::vec4(trunk.back(), 1.0f);
    for (auto& p : a.placements) p.push_back({static_cast<uint32_t>(kConiferClasses * 2), tb, lead});
    sort_placements(a);
    return a;
}

/// An assembly in one mesh: its wood, then every placed part.
inline TreeMeshData bake_tree(const TreeAssembly& a, const std::vector<TreeMeshData>& parts, int detail) {
    TreeMeshData m = a.wood[detail];
    for (const TreePlacement& pl : a.placements[detail]) {
        if (pl.part >= parts.size()) continue;
        const TreeMeshData& p = parts[pl.part];
        const glm::mat3 r(pl.transform);
        auto add = [&](std::vector<TreeVertex>& vs, std::vector<uint32_t>& is, const std::vector<TreeVertex>& pv,
                       const std::vector<uint32_t>& pi) {
            const uint32_t base = static_cast<uint32_t>(vs.size());
            for (const TreeVertex& v : pv)
                vs.push_back({glm::vec3(pl.transform * glm::vec4(v.position, 1.0f)), glm::normalize(r * v.normal), v.uv});
            for (uint32_t i : pi) is.push_back(base + i);
        };
        add(m.bark_vertices, m.bark_indices, p.bark_vertices, p.bark_indices);
        add(m.leaf_vertices, m.leaf_indices, p.leaf_vertices, p.leaf_indices);
        m.branches += p.branches;
    }
    return m;
}

/// A broadleaf tree in one mesh: the trunk splits into limbs, then branches,
/// then twigs with a cluster of leaves on each.
inline TreeMeshData generate_broadleaf_tree(uint32_t seed, int detail, const TreeShape& shape = {}) {
    const int d = detail == 0 ? 0 : 1;
    return bake_tree(broadleaf_assembly(seed, shape), broadleaf_parts(d, shape.leaves), d);
}

/// A conifer in one mesh.
inline TreeMeshData generate_conifer_tree(uint32_t seed, int detail, const TreeShape& shape = {}) {
    const int d = detail == 0 ? 0 : 1;
    return bake_tree(conifer_assembly(seed, shape), conifer_parts(d, shape.leaves), d);
}

// ============================================================================
// Rocks and bushes (0.9.4) -- the foliage system's Rock and Bush kinds drew a
// unit sphere each: a meadow of green eggs and grey ones.
// ============================================================================

namespace tree_detail {

// An icosahedron's directions, split `levels` times: an even ball of points.
inline void icosphere(int levels, std::vector<glm::vec3>& v, std::vector<uint32_t>& f) {
    const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
    v = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t},
         {0, -1, -t}, {0, 1, -t}, {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    for (auto& p : v) p = glm::normalize(p);
    f = {0, 11, 5, 0, 5, 1, 0, 1, 7, 0, 7, 10, 0, 10, 11, 1, 5, 9, 5, 11, 4, 11, 10, 2, 10, 7, 6, 7, 1, 8,
         3, 9, 4, 3, 4, 2, 3, 2, 6, 3, 6, 8, 3, 8, 9, 4, 9, 5, 2, 4, 11, 6, 2, 10, 8, 6, 7, 9, 8, 1};
    for (int l = 0; l < levels; ++l) {
        std::vector<uint32_t> g;
        std::vector<std::pair<uint64_t, uint32_t>> mids;   // edge -> its midpoint
        auto mid = [&](uint32_t a, uint32_t b) {
            const uint64_t key = (static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
            for (const auto& e : mids) if (e.first == key) return e.second;
            v.push_back(glm::normalize(v[a] + v[b]));
            mids.push_back({key, static_cast<uint32_t>(v.size() - 1)});
            return mids.back().second;
        };
        for (size_t i = 0; i < f.size(); i += 3) {
            const uint32_t a = f[i], b = f[i + 1], c = f[i + 2];
            const uint32_t ab = mid(a, b), bc = mid(b, c), ca = mid(c, a);
            g.insert(g.end(), {a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca});
        }
        f.swap(g);
    }
}

}  // namespace tree_detail

/// A rock: a lumpy ball cut by planes, so it has the flat faces and sharp edges of
/// broken stone, drawn faceted (a normal per face). It fills the frame the old
/// sphere did: about 1.6 wide (x), 1.3 deep (z) and 1 tall, its flat base at the
/// bottom, so the foliage collider (a sphere of 0.55 at 0.45 of the height) still
/// fits it. `detail` 0 near, 1 a lighter one. In `bark_*`; no leaves.
inline TreeMeshData generate_rock(uint32_t seed, int detail) {
    using namespace tree_detail;
    TreeMeshData m;
    Rand rnd{seed * 2654435761u + 374761393u};
    std::vector<glm::vec3> dirs;
    std::vector<uint32_t>  faces;
    icosphere(detail == 0 ? 2 : 1, dirs, faces);   // 320 / 80 faces before the cuts flatten them

    // Lumps (wide swellings and hollows), then the cuts: a flat base and planes all
    // round, each one shearing the ball off where it reaches past it.
    struct Lump { glm::vec3 d; float amp, width; };
    std::vector<Lump> lumps;
    for (int i = 0; i < 4; ++i)
        lumps.push_back({glm::normalize(glm::vec3(rnd.range(-1, 1), rnd.range(-0.3f, 1), rnd.range(-1, 1))),
                         rnd.range(-0.12f, 0.16f), rnd.range(0.25f, 0.55f)});
    struct Cut { glm::vec3 n; float at; };
    std::vector<Cut> cuts{{glm::vec3(0, -1, 0), 0.72f}};
    const int sides = 6 + static_cast<int>(rnd.next() * 4.0f);
    float az = rnd.range(0.0f, 6.28f);
    for (int i = 0; i < sides; ++i, az += 2.39996323f) {
        const float up = rnd.range(-0.25f, 0.85f);   // mostly round the sides and on top
        cuts.push_back({glm::normalize(glm::vec3(std::cos(az), up, std::sin(az))), rnd.range(0.66f, 0.9f)});
    }
    const glm::vec3 squash(rnd.range(0.85f, 1.0f), rnd.range(0.85f, 1.15f), rnd.range(0.85f, 1.0f));
    std::vector<glm::vec3> pos(dirs.size());
    for (size_t i = 0; i < dirs.size(); ++i) {
        const glm::vec3 d = dirs[i];
        float r = 1.0f;
        for (const Lump& l : lumps) r += l.amp * std::exp(-(1.0f - glm::dot(d, l.d)) / l.width);
        for (const Cut& c : cuts) {
            const float k = glm::dot(d, c.n);
            if (k > 1e-3f) r = std::min(r, c.at / k);
        }
        glm::vec3 p = d * r;
        // Into the frame: base at y = 0 (the base cut is at -0.72 of a 0.5 half-height).
        p = glm::vec3(p.x * 0.8f * squash.x, (p.y + 0.72f) * 0.55f * squash.y, p.z * 0.65f * squash.z);
        pos[i] = p;
    }
    // Faceted: three corners of their own per face, its normal on all three; UVs by
    // the face's main axis, at about a texture per unit.
    for (size_t i = 0; i < faces.size(); i += 3) {
        const glm::vec3 a = pos[faces[i]], b = pos[faces[i + 1]], c = pos[faces[i + 2]];
        glm::vec3 n = glm::cross(b - a, c - a);
        const float len = glm::length(n);
        if (len < 1e-9f) continue;   // squeezed flat by a cut
        n /= len;
        const glm::vec3 an = glm::abs(n);
        auto uv = [&](const glm::vec3& p) {
            return an.y >= an.x && an.y >= an.z ? glm::vec2(p.x, p.z) : an.x >= an.z ? glm::vec2(p.z, p.y) : glm::vec2(p.x, p.y);
        };
        const uint32_t base = static_cast<uint32_t>(m.bark_vertices.size());
        m.bark_vertices.push_back({a, n, uv(a)});
        m.bark_vertices.push_back({b, n, uv(b)});
        m.bark_vertices.push_back({c, n, uv(c)});
        m.bark_indices.insert(m.bark_indices.end(), {base, base + 1, base + 2});
    }
    m.branches = 0;
    return m;
}

/// A bush: a few stems from the ground, branching, under a dome of leaves -- in the
/// frame the old sphere had (about 1.4 wide, 1.2 deep, 1 tall). Leaves face out of
/// the dome and are lit as its surface, like a tree's crown. `detail` 0 near, 1 a
/// lighter one with fewer, larger leaves.
inline TreeMeshData generate_bush(uint32_t seed, int detail) {
    using namespace tree_detail;
    TreeMeshData m;
    Rand rnd{seed * 1103515245u + 12345u};
    const bool full = detail == 0;
    const float golden = 2.39996323f;
    const glm::vec3 centre(0.0f, 0.48f, 0.0f);
    const glm::vec3 radii(0.66f * rnd.range(0.9f, 1.05f), 0.47f, 0.57f * rnd.range(0.9f, 1.05f));
    // Stems: out and up from the root, each with a couple of side shoots.
    const int stems = full ? 5 : 3;
    float az = rnd.range(0.0f, 6.28f);
    for (int s = 0; s < stems; ++s, az += golden) {
        const glm::vec3 d = spread(glm::vec3(0, 1, 0), rnd.range(0.35f, 0.75f), az);
        const auto stem = path(glm::vec3(rnd.range(-0.04f, 0.04f), -0.02f, rnd.range(-0.04f, 0.04f)), d,
                               rnd.range(0.55f, 0.75f), glm::vec3(0, 0.4f, 0), full ? 3 : 2, rnd, 0.5f);
        tube(m, stem, 0.024f, 0.006f, full ? 4 : 3);
        if (!full) continue;
        for (int k = 0; k < 2; ++k) {
            const float t = rnd.range(0.4f, 0.8f);
            const auto shoot = path(point_on(stem, t), spread(d, rnd.range(0.5f, 0.9f), rnd.range(0.0f, 6.28f)),
                                    rnd.range(0.2f, 0.3f), glm::vec3(0, 0.3f, 0), 2, rnd, 0.5f);
            tube(m, shoot, 0.01f, 0.004f, 3);
        }
    }
    // Leaves on and just inside the dome; fewer on its underside, none below ground.
    const int leaves = full ? 190 : 70;
    const float size = full ? 0.15f : 0.24f;
    for (int k = 0; k < leaves; ++k) {
        glm::vec3 d(rnd.range(-1, 1), rnd.range(-0.35f, 1), rnd.range(-1, 1));
        if (glm::dot(d, d) < 1e-4f) d = glm::vec3(0, 1, 0);
        d = glm::normalize(d);
        const float shell = rnd.range(0.7f, 1.0f);
        glm::vec3 p = centre + d * radii * shell;
        p.y = std::max(p.y, 0.06f);
        const glm::vec3 out = glm::normalize((p - centre) / radii + glm::vec3(0, 0.15f, 0));
        const glm::vec3 face = glm::normalize(out + glm::vec3(rnd.range(-0.5f, 0.5f), rnd.range(-0.2f, 0.5f), rnd.range(-0.5f, 0.5f)));
        const glm::vec3 along = glm::normalize(glm::vec3(rnd.range(-1, 1), rnd.range(0.2f, 1), rnd.range(-1, 1)));
        // Centred on the point: a card that starts there reaches past the dome.
        leaf(m, p - along * (size * 0.5f), face, along, size * rnd.range(0.75f, 1.1f), size * rnd.range(0.9f, 1.25f), out);
    }
    return m;
}

}  // namespace schizo::scene
