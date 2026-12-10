#pragma once
// ============================================================================
// foliage_render -- FoliageComponent instances into the frame's draw list.
//
// Placement lives in scene/foliage.h. This turns the instances that can be
// seen into DrawItems: whole culling cells are dropped first, by distance and
// against the camera frustum (grown by a margin, so a tree just off screen
// still casts its shadow on screen), and only then are trees visited. The
// G-buffer pass groups identical mesh + material draws into instanced draws,
// so a forest costs a handful of draw calls, not one per tree.
//
// Conifer and Broadleaf trees are grown (scene/tree_mesh.h): a trunk, limbs,
// branches, twigs and leaves, three variants of each so a forest is not one
// tree copied, drawn full near, lighter at middle distance and as the simple
// crown-on-a-trunk far away. The other built-in kinds are a few unit
// primitives placed inside a 1-tall frame standing on its base. All are
// coloured with the layer's two colours (leaves, bark). A Model layer draws
// the model file's own meshes and materials (an imported tree).
// ============================================================================

#include "foliage.h"
#include "tree_mesh.h"
#include "material_cache.h"
#include "material_asset_cache.h"
#include "primitive_meshes.h"
#include "scene.h"
#include "scene_render_bridge.h"

#include "vulkan/vulkan_render_graph.h"
#include "vulkan/culling.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace schizo::editor {

/// A cone, base radius 0.5 at y = -0.5, apex at y = +0.5 (the primitives' frame).
inline void gen_cone(std::vector<gws::renderer::gpu::SceneVertex>& v, std::vector<uint32_t>& idx, int segments = 12) {
    const float pi = 3.14159265358979323846f;
    const float slope = 0.5f / 1.0f;   // radius over height
    for (int s = 0; s < segments; ++s) {
        const float a0 = s * 2.0f * pi / segments, a1 = (s + 1) * 2.0f * pi / segments, am = (a0 + a1) * 0.5f;
        auto nrm = [&](float a) { return glm::normalize(glm::vec3(std::cos(a), slope, std::sin(a))); };
        const uint32_t b = static_cast<uint32_t>(v.size());
        const glm::vec4 t(1, 0, 0, 1);
        v.push_back({glm::vec3(0.0f, 0.5f, 0.0f), nrm(am), {0.5f, 1.0f}, t});
        v.push_back({glm::vec3(std::cos(a1) * 0.5f, -0.5f, std::sin(a1) * 0.5f), nrm(a1), {1.0f, 0.0f}, t});
        v.push_back({glm::vec3(std::cos(a0) * 0.5f, -0.5f, std::sin(a0) * 0.5f), nrm(a0), {0.0f, 0.0f}, t});
        idx.insert(idx.end(), {b, b + 1, b + 2});
    }
    const uint32_t c = static_cast<uint32_t>(v.size());
    v.push_back({glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(0, -1, 0), {0.5f, 0.5f}, glm::vec4(1, 0, 0, 1)});
    for (int s = 0; s <= segments; ++s) {
        const float a = s * 2.0f * pi / segments;
        v.push_back({glm::vec3(std::cos(a) * 0.5f, -0.5f, std::sin(a) * 0.5f), glm::vec3(0, -1, 0), {0, 0}, glm::vec4(1, 0, 0, 1)});
    }
    for (int s = 0; s < segments; ++s) idx.insert(idx.end(), {c, c + 1 + static_cast<uint32_t>(s), c + 2 + static_cast<uint32_t>(s)});
}

/// A tuft of grass: five blades, each a narrow upright quad tapering to a
/// point, fanned round the centre. Drawn double-sided. Normals lean up, so a
/// meadow is lit like the ground it grows on rather than like walls.
inline void gen_grass_tuft(std::vector<gws::renderer::gpu::SceneVertex>& v, std::vector<uint32_t>& idx) {
    const float pi = 3.14159265358979323846f;
    for (int b = 0; b < 5; ++b) {
        const float a = b * pi / 5.0f + 0.3f * (b % 2);
        const glm::vec3 dir(std::cos(a), 0.0f, std::sin(a));
        const glm::vec3 lean = glm::vec3(std::sin(a * 3.0f), 0.0f, std::cos(a * 2.0f)) * 0.18f;   // blades bend apart
        const glm::vec3 n = glm::normalize(glm::vec3(-dir.z, 0.0f, dir.x) * 0.35f + glm::vec3(0, 1, 0));
        const float w = 0.06f;
        const uint32_t i = static_cast<uint32_t>(v.size());
        const glm::vec4 t(dir, 1.0f);
        v.push_back({dir * -w + glm::vec3(0, -0.5f, 0), n, {0, 0}, t});
        v.push_back({dir * w + glm::vec3(0, -0.5f, 0), n, {1, 0}, t});
        v.push_back({dir * (w * 0.5f) + lean * 0.5f + glm::vec3(0, 0.0f, 0), n, {0.75f, 0.5f}, t});
        v.push_back({dir * (-w * 0.5f) + lean * 0.5f + glm::vec3(0, 0.0f, 0), n, {0.25f, 0.5f}, t});
        v.push_back({lean + glm::vec3(0, 0.5f, 0), n, {0.5f, 1}, t});
        idx.insert(idx.end(), {i, i + 1, i + 2, i, i + 2, i + 3, i + 3, i + 2, i + 4});
    }
}

/// A clump of grass: `blades` curved, tapering blades of different heights
/// spread over a small patch (radius 0.5 of the 1-tall frame, base at 0), each in three
/// segments that bend outward. Normals lean up and, at the base, outward and
/// down -- the base sits in the clump's shade and the tips catch the light,
/// a gradient with no texture. Deterministic: the same clump every time.
inline void gen_grass_clump(std::vector<gws::renderer::gpu::SceneVertex>& v, std::vector<uint32_t>& idx, int blades) {
    const float pi = 3.14159265358979323846f;
    uint32_t s = 2463534242u;
    auto rnd = [&s]() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return static_cast<float>(s & 0xFFFFFF) / 16777215.0f; };
    for (int b = 0; b < blades; ++b) {
        // Where it grows and which way it leans: golden-angle spread.
        const float ang = static_cast<float>(b) * 2.39996323f + rnd() * 0.6f;
        const float rad = 0.5f * std::sqrt((static_cast<float>(b) + 0.5f) / static_cast<float>(blades));
        const glm::vec3 root(std::cos(ang) * rad, 0.0f, std::sin(ang) * rad);   // the instance's base
        const glm::vec3 out = glm::normalize(glm::vec3(std::cos(ang), 0.0f, std::sin(ang)));
        const float facing = ang + pi * 0.5f + (rnd() - 0.5f) * 1.2f;   // which way the blade's face turns
        const glm::vec3 across(std::cos(facing), 0.0f, std::sin(facing));
        const float height = 0.55f + rnd() * 0.45f;
        const float width  = 0.030f + rnd() * 0.022f;
        const float bend   = 0.10f + rnd() * 0.22f;
        const glm::vec3 face_n = glm::normalize(glm::cross(across, glm::vec3(0, 1, 0)));
        const uint32_t base = static_cast<uint32_t>(v.size());
        const float ts[4] = {0.0f, 0.38f, 0.72f, 1.0f};
        for (int k = 0; k < 4; ++k) {
            const float tt = ts[k];
            const glm::vec3 c = root + glm::vec3(0.0f, height * tt, 0.0f) + out * (bend * tt * tt) * height;
            const float w = width * (1.0f - tt * 0.85f);
            // Shade: the base faces out and a little down, the tip faces up.
            const glm::vec3 n = glm::normalize(face_n * 0.45f + glm::vec3(0.0f, 0.2f + tt * 0.6f, 0.0f) + out * (0.55f - tt * 0.35f));
            const glm::vec4 tan(across, 2.0f);   // w 2: sways in the wind (gbuffer_scene_instanced.vert)
            if (k < 3) {
                v.push_back({c - across * w, n, {0.0f, tt}, tan});
                v.push_back({c + across * w, n, {1.0f, tt}, tan});
            } else {
                v.push_back({c, n, {0.5f, 1.0f}, tan});
            }
        }
        // Two quads and the tip.
        idx.insert(idx.end(), {base + 0, base + 1, base + 3, base + 0, base + 3, base + 2,
                               base + 2, base + 3, base + 5, base + 2, base + 5, base + 4,
                               base + 4, base + 5, base + 6});
    }
}

/// A conifer's crown as ONE mesh: two cones stacked, drawn straight in the
/// tree's own frame (base at y = 0, top at y = 1) so it needs no placement.
inline void gen_conifer_crown(std::vector<gws::renderer::gpu::SceneVertex>& v, std::vector<uint32_t>& idx) {
    auto stack = [&](float y0, float y1, float w) {
        std::vector<gws::renderer::gpu::SceneVertex> cv;
        std::vector<uint32_t>                        ci;
        gen_cone(cv, ci, 10);
        const uint32_t base = static_cast<uint32_t>(v.size());
        const float    h = y1 - y0;
        for (auto x : cv) {
            x.position = glm::vec3(x.position.x * w, (x.position.y + 0.5f) * h + y0, x.position.z * w);
            x.normal = glm::normalize(glm::vec3(x.normal.x / w, x.normal.y / h, x.normal.z / w));
            v.push_back(x);
        }
        for (uint32_t i : ci) idx.push_back(base + i);
    };
    stack(0.15f, 0.65f, 0.5f);
    stack(0.42f, 1.0f, 0.34f);
}

class FoliageRenderer {
public:
    void initialize(gws::renderer::gpu::VulkanDevice* device) {
        using namespace gws::renderer::gpu;
        auto build = [&](void (*gen)(std::vector<SceneVertex>&, std::vector<uint32_t>&)) {
            std::vector<SceneVertex> v;
            std::vector<uint32_t>    i;
            gen(v, i);
            Submesh sm;
            sm.material_index = 0;
            sm.lods.push_back({0, static_cast<uint32_t>(i.size()), 0.0f});
            return Mesh::create(device, v, i, {sm});
        };
        cone_ = build([](std::vector<SceneVertex>& v, std::vector<uint32_t>& i) { gen_cone(v, i); });
        crown_ = build(gen_conifer_crown);
        tuft_ = build(gen_grass_tuft);
        if (tuft_) tuft_->set_double_sided(true);
        // Grass: a full clump near, a lighter one farther out.
        clump_ = build([](std::vector<SceneVertex>& v, std::vector<uint32_t>& i) { gen_grass_clump(v, i, 16); });
        clump_far_ = build([](std::vector<SceneVertex>& v, std::vector<uint32_t>& i) { gen_grass_clump(v, i, 6); });
        if (clump_) clump_->set_double_sided(true);
        if (clump_far_) clump_far_->set_double_sided(true);
        // Grown trees: [kind][variant][detail], bark and leaves.
        // `wind`: the tangent.w code the instanced vertex stage sways it by (1 still,
        // 3 wood leaning with the wind, 4 leaves leaning and fluttering).
        auto upload = [&](const std::vector<schizo::scene::TreeVertex>& tv, const std::vector<uint32_t>& ti, float wind = 1.0f) {
            std::vector<SceneVertex> v;
            v.reserve(tv.size());
            for (const auto& x : tv) {
                const glm::vec3 a = std::fabs(x.normal.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
                v.push_back({x.position, x.normal, x.uv, glm::vec4(glm::normalize(glm::cross(a, x.normal)), wind)});
            }
            std::vector<uint32_t> i = ti;
            Submesh sm;
            sm.material_index = 0;
            sm.lods.push_back({0, static_cast<uint32_t>(i.size()), 0.0f});
            return v.empty() ? std::unique_ptr<Mesh>() : Mesh::create(device, v, i, {sm});
        };
        for (int kind = 0; kind < 2; ++kind)
            for (int var = 0; var < kTreeVariants; ++var)
                for (int det = 0; det < 2; ++det) {
                    const uint32_t seed = 101u + static_cast<uint32_t>(var) * 7919u;
                    const schizo::scene::TreeMeshData td = kind == 0 ? schizo::scene::generate_conifer_tree(seed, det)
                                                                     : schizo::scene::generate_broadleaf_tree(seed, det);
                    TreeMeshes& tm = trees_[kind][var][det];
                    tm.bark = upload(td.bark_vertices, td.bark_indices, 3.0f);
                    tm.leaves = upload(td.leaf_vertices, td.leaf_indices, 4.0f);
                    if (tm.leaves) tm.leaves->set_double_sided(true);
                }
        // Rocks (faceted, cut) and bushes (stems under a dome of leaves), near and far.
        for (int var = 0; var < kShapeVariants; ++var)
            for (int det = 0; det < 2; ++det) {
                const uint32_t seed = 31u + static_cast<uint32_t>(var) * 104729u;
                const schizo::scene::TreeMeshData rd = schizo::scene::generate_rock(seed, det);
                rocks_[var][det].bark = upload(rd.bark_vertices, rd.bark_indices);
                const schizo::scene::TreeMeshData bd = schizo::scene::generate_bush(seed, det);
                bushes_[var][det].bark = upload(bd.bark_vertices, bd.bark_indices, 3.0f);
                bushes_[var][det].leaves = upload(bd.leaf_vertices, bd.leaf_indices, 4.0f);
                if (bushes_[var][det].leaves) bushes_[var][det].leaves->set_double_sided(true);
            }
    }

    /// Free the GPU meshes. Before the device goes: the renderer outlives it.
    void release() {
        cone_.reset();
        crown_.reset();
        tuft_.reset();
        clump_.reset();
        clump_far_.reset();
        for (auto& k : trees_)
            for (auto& v : k)
                for (auto& d : v) { d.bark.reset(); d.leaves.reset(); }
        for (auto* set : {&rocks_, &bushes_})
            for (auto& v : *set)
                for (auto& d : v) { d.bark.reset(); d.leaves.reset(); }
    }

    struct Stats {
        size_t cells_seen = 0, instances = 0, draws = 0;
        bool   over_budget = false;   // the nearest `budget` instances were drawn, the rest not
    };
    /// At most this many instances a frame, nearest cells first. Each is a
    /// draw item through the general culling and sorting path, so the frame
    /// cost grows with it; a GPU-instanced foliage pass is what lifts this.
    size_t budget = 40000;
    /// Every layer's draw distance times this (0.9.5): the player's detail distance. The
    /// budget above grows with it (the area seen grows with its square; capped at 2.5x).
    float distance_scale = 1.0f;
    const Stats& stats() const { return stats_; }

    /// Append the visible foliage of every active FoliageComponent in `scene`.
    void append(const std::shared_ptr<schizo::scene::Scene>& scene, const gws::renderer::gpu::CameraData& cam,
                const PrimitiveMeshCache& prims, MaterialGpuCache& mats, AssetMeshCache& assets,
                gws::renderer::gpu::VulkanDevice* device, VkDescriptorSetLayout mat_layout, VkDescriptorPool mat_pool,
                gws::renderer::gpu::TextureManager* textures, std::vector<gws::renderer::gpu::DrawItem>& out,
                MaterialAssetCache* mat_assets = nullptr) {
        using namespace schizo::scene;
        using gws::renderer::gpu::AABB;
        stats_ = Stats{};
        if (!scene || !cone_ || !crown_) return;
        const gws::renderer::gpu::Frustum frustum = gws::renderer::gpu::Frustum::from_matrix(cam.proj * cam.view);
        for (const auto& ent : scene->EntitiesWithAny<FoliageComponent>()) {
            if (!ent || !ent->IsActiveInHierarchy()) continue;
            auto fc = ent->GetComponent<FoliageComponent>();
            auto tc = ent->GetComponent<TerrainComponent>();
            if (!fc || !tc || fc->Layers().empty()) continue;
            const std::vector<FoliageScatter>& sc = fc->Scatter(*tc);
            const glm::mat4 world = ent->GetTransform()->GetWorldMatrix();
            const glm::vec3 origin = glm::vec3(world[3]);
            for (size_t li = 0; li < fc->Layers().size() && li < sc.size(); ++li) {
                const FoliageLayer& l = fc->Layers()[li];
                const std::vector<Part> parts = parts_of(l, prims, mats, device, mat_layout, mat_pool, textures);
                // A grown tree's materials: leaves and bark in the layer's colours.
                const int tree_kind = l.kind == FoliageKind::Conifer ? 0 : l.kind == FoliageKind::Broadleaf ? 1 : -1;
                const bool rock = l.kind == FoliageKind::Rock, bush = l.kind == FoliageKind::Bush;
                // The layer's own material for its surface, when it names one (0.9.4).
                const gws::assets::MaterialDesc* surface =
                    mat_assets && !l.material_path.empty() ? mat_assets->get(l.material_path) : nullptr;
                gws::renderer::gpu::Material* leaf_mat = nullptr;
                gws::renderer::gpu::Material* bark_mat = nullptr;
                gws::renderer::gpu::Material* rock_mat = nullptr;
                if (rock) {
                    gws::assets::MaterialDesc rdsc;
                    rdsc.name = "foliage";
                    rdsc.base_color = glm::vec4(l.color_a, 1.0f);
                    rdsc.roughness = 0.9f;
                    rdsc.reflectance = 0.5f;
                    rock_mat = mats.get_or_create(surface ? *surface : rdsc, device, mat_layout, mat_pool, textures);
                }
                if (tree_kind >= 0 || bush) {
                    gws::assets::MaterialDesc ld;
                    ld.name = "foliage";
                    ld.base_color = glm::vec4(l.color_a, 1.0f);
                    ld.roughness = 0.8f;
                    // Leaves are cards whose normals lean up for even light: little of their
                    // sheen survives the leaves around them (pbr_brdf.glsl's F90 fades with it).
                    ld.reflectance = 0.25f;
                    static const bool no_fade = std::getenv("GWS_TEST_NO_NEAR_FADE") != nullptr;   // A/B
                    // Walked through: not a wall of leaves in the eye, nor through the gun. A
                    // bush is lower and smaller: it goes when the camera is in it.
                    ld.near_fade = no_fade ? 0.0f : bush ? 1.1f : 2.0f;
                    if (surface) {
                        const float fade = ld.near_fade;
                        ld = *surface;
                        if (ld.near_fade <= 0.0f) ld.near_fade = fade;   // still walked through
                    }
                    leaf_mat = mats.get_or_create(ld, device, mat_layout, mat_pool, textures);
                    gws::assets::MaterialDesc bd;
                    bd.name = "foliage";
                    bd.base_color = glm::vec4(l.color_b, 1.0f);
                    bd.roughness = 0.92f;
                    bd.reflectance = 0.3f;
                    // Bark stays: a trunk is solid, the camera never gets inside it.
                    bark_mat = mats.get_or_create(bd, device, mat_layout, mat_pool, textures);
                }
                // Grass: three tints of the layer's colour, one per clump by
                // a hash, so a meadow is not one flat green.
                gws::renderer::gpu::Material* grass_mat[3] = {nullptr, nullptr, nullptr};
                if (l.kind == FoliageKind::Grass && clump_ && clump_far_) {
                    const glm::vec3 tint[3] = {glm::vec3(0.88f), glm::vec3(0.98f, 0.95f, 0.76f), glm::vec3(0.76f, 0.88f, 0.82f)};
                    for (int gi = 0; gi < 3; ++gi) {
                        gws::assets::MaterialDesc gd;
                        gd.name = "foliage";
                        gd.base_color = glm::vec4(glm::min(l.color_a * tint[gi], glm::vec3(1.0f)), 1.0f);
                        gd.roughness = 0.95f;   // no sheen: blades are matte --
                        gd.reflectance = 0.0f;  // and their normals lean up: no grazing mirror either
                        gd.occlusion = 0.55f;   // a clump shades itself: less sky in it
                        grass_mat[gi] = mats.get_or_create(surface ? *surface : gd, device, mat_layout, mat_pool, textures);
                    }
                }
                const gws::renderer::gpu::Scene* model = nullptr;
                if (l.kind == FoliageKind::Model) {
                    if (l.model_path.empty()) continue;
                    model = assets.get_or_load(l.model_path, device, mat_layout, mat_pool, textures);
                    if (!model || model->draw_items.empty()) continue;
                } else if (parts.empty()) {
                    continue;
                }
                const float draw_distance = l.draw_distance * distance_scale;
                const float far2 = draw_distance * draw_distance;
                const float margin = l.size * 2.0f + 20.0f;   // keep trees whose shadow may reach the screen
                // The cells that can be seen, nearest first, so a budget cuts the far ones.
                visible_.clear();
                for (size_t ci = 0; ci < sc[li].cells.size(); ++ci) {
                    const FoliageCell& cell = sc[li].cells[ci];
                    if (cell.items.empty()) continue;
                    const glm::vec3 mn = cell.min + origin, mx = cell.max + origin;
                    const glm::vec3 d = glm::clamp(cam.position, mn, mx) - cam.position;
                    const float     dist2 = glm::dot(d, d);
                    if (dist2 > far2) continue;
                    if (!frustum.is_visible(AABB(mn - glm::vec3(margin), mx + glm::vec3(margin)))) continue;
                    visible_.push_back({dist2, static_cast<uint32_t>(ci)});
                }
                std::sort(visible_.begin(), visible_.end());
                for (const auto& vc : visible_) {
                    if (stats_.instances >= static_cast<size_t>(static_cast<float>(budget) *
                                                                 std::min(2.5f, distance_scale * distance_scale))) {
                        stats_.over_budget = true;
                        break;
                    }
                    const FoliageCell& cell = sc[li].cells[vc.second];
                    ++stats_.cells_seen;
                    for (const FoliageInstance& in : cell.items) {
                        const glm::vec3 p = in.pos + origin;
                        const glm::vec3 dp = p - cam.position;
                        const float     dist2 = glm::dot(dp, dp);
                        if (dist2 > far2) continue;
                        // Thin out toward the draw distance instead of a hard
                        // edge: past 60% of it, a tree is kept with falling odds.
                        const float f = std::sqrt(dist2) / draw_distance;
                        if (f > 0.6f) {
                            const float keep = 1.0f - (f - 0.6f) / 0.4f;
                            const float r = std::fmod(std::fabs(in.yaw) * 97.13f, 1.0f);   // stable per tree
                            if (r > keep) continue;
                        }
                        ++stats_.instances;
                        const glm::mat4 m = world * in.local;
                        if (model) {
                            for (const auto& src : model->draw_items) {
                                gws::renderer::gpu::DrawItem di = src;
                                di.model = m * src.model;
                                di.is_blend = false;
                                di.casts_shadow = l.casts_shadow;
                                out.push_back(di);
                                ++stats_.draws;
                            }
                        } else if (rock && rock_mat) {
                            const int var = static_cast<int>(std::fmod(std::fabs(in.yaw) * 53.17f, 1.0f) * kShapeVariants) % kShapeVariants;
                            gws::renderer::gpu::DrawItem di;
                            // Detail by how big it looks: full while it is over ~5% of the view's
                            // height (a pebble only a few metres off, a boulder to ~60 m).
                            const bool big = l.size * in.scale > 0.05f * std::sqrt(dist2);
                            di.mesh = rocks_[var][big ? 0 : 1].bark.get();
                            di.material = rock_mat;
                            di.model = m;
                            di.casts_shadow = l.casts_shadow;
                            if (di.mesh) { out.push_back(di); ++stats_.draws; }
                        } else if (bush && leaf_mat && bark_mat) {
                            const int var = static_cast<int>(std::fmod(std::fabs(in.yaw) * 53.17f, 1.0f) * kShapeVariants) % kShapeVariants;
                            const bool big = l.size * in.scale > 0.05f * std::sqrt(dist2);   // as a rock's
                            const TreeMeshes& bm = bushes_[var][big ? 0 : 1];
                            for (int pi = 0; pi < 2; ++pi) {
                                gws::renderer::gpu::Mesh* mesh = pi == 0 ? bm.bark.get() : bm.leaves.get();
                                if (!mesh || (pi == 0 && !big)) continue;   // stems: only where they show
                                gws::renderer::gpu::DrawItem di;
                                di.mesh = mesh;
                                di.material = pi == 0 ? bark_mat : leaf_mat;
                                di.model = m;
                                di.casts_shadow = l.casts_shadow;
                                out.push_back(di);
                                ++stats_.draws;
                            }
                        } else if (tree_kind >= 0 && f < kTreeMiddle && leaf_mat && bark_mat) {
                            // A grown tree near or at middle distance.
                            const int var = static_cast<int>(std::fmod(std::fabs(in.yaw) * 53.17f, 1.0f) * kTreeVariants) % kTreeVariants;
                            const TreeMeshes& tm = trees_[tree_kind][var][f < kTreeNear ? 0 : 1];
                            for (int pi = 0; pi < 2; ++pi) {
                                gws::renderer::gpu::Mesh* mesh = pi == 0 ? tm.bark.get() : tm.leaves.get();
                                if (!mesh) continue;
                                gws::renderer::gpu::DrawItem di;
                                di.mesh = mesh;
                                di.material = pi == 0 ? bark_mat : leaf_mat;
                                di.model = m;
                                di.casts_shadow = l.casts_shadow;
                                out.push_back(di);
                                ++stats_.draws;
                            }
                        } else if (grass_mat[0] && grass_mat[1] && grass_mat[2]) {
                            const uint32_t gh = static_cast<uint32_t>(std::fabs(in.yaw) * 7919.0f);
                            gws::renderer::gpu::DrawItem di;
                            di.mesh = f < 0.45f ? clump_.get() : clump_far_.get();
                            di.material = grass_mat[gh % 3];
                            di.model = m;
                            di.casts_shadow = l.casts_shadow && f < 0.3f;   // far grass: a shadow nobody sees
                            out.push_back(di);
                            ++stats_.draws;
                        } else {
                            for (const Part& part : parts) {
                                if (part.detail && f > 0.3f) continue;
                                gws::renderer::gpu::DrawItem di;
                                di.mesh = part.mesh;
                                di.material = part.material;
                                di.model = m * part.local;
                                di.casts_shadow = l.casts_shadow;
                                out.push_back(di);
                                ++stats_.draws;
                            }
                        }
                    }
                }
            }
        }
    }

private:
    struct Part {
        gws::renderer::gpu::Mesh*     mesh = nullptr;
        gws::renderer::gpu::Material* material = nullptr;
        glm::mat4                     local{1.0f};
        bool                          detail = false;   // a trunk: drawn only near, where it is more than a few pixels
    };

    /// A unit primitive (radius 0.5, height 1, centred) placed so it spans
    /// heights `y0`..`y1` of the 1-tall frame with the given width.
    static glm::mat4 place(float y0, float y1, float width_x, float width_z) {
        glm::mat4 m = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, (y0 + y1) * 0.5f, 0.0f));
        return glm::scale(m, glm::vec3(width_x, y1 - y0, width_z));
    }

    std::vector<Part> parts_of(const schizo::scene::FoliageLayer& l, const PrimitiveMeshCache& prims, MaterialGpuCache& mats,
                               gws::renderer::gpu::VulkanDevice* device, VkDescriptorSetLayout mat_layout, VkDescriptorPool mat_pool,
                               gws::renderer::gpu::TextureManager* textures) {
        using schizo::scene::FoliageKind;
        auto mat = [&](const glm::vec3& c, float rough, float reflectance = 0.25f) {
            gws::assets::MaterialDesc d;
            d.name = "foliage";
            d.base_color = glm::vec4(c, 1.0f);
            d.roughness = rough;
            d.reflectance = reflectance;   // crowns, needles, blades: cards, mostly occluded (see the leaves above)
            return mats.get_or_create(d, device, mat_layout, mat_pool, textures);
        };
        std::vector<Part> p;
        switch (l.kind) {
            case FoliageKind::Conifer:
                p.push_back({crown_.get(), mat(l.color_a, 0.85f), glm::mat4(1.0f), false});
                p.push_back({prims.cylinder.get(), mat(l.color_b, 0.9f), place(0.0f, 0.3f, 0.07f, 0.07f), true});
                break;
            case FoliageKind::Broadleaf:
                p.push_back({prims.sphere.get(), mat(l.color_a, 0.85f), place(0.35f, 1.0f, 0.75f, 0.7f), false});
                p.push_back({prims.cylinder.get(), mat(l.color_b, 0.9f), place(0.0f, 0.5f, 0.09f, 0.09f), true});
                break;
            case FoliageKind::Bush:
                p.push_back({prims.sphere.get(), mat(l.color_a, 0.9f), place(0.0f, 1.0f, 1.4f, 1.2f)});
                break;
            case FoliageKind::Grass:
                p.push_back({tuft_.get(), mat(l.color_a, 0.8f), place(0.0f, 1.0f, 1.0f, 1.0f)});
                break;
            case FoliageKind::Rock:
                p.push_back({prims.sphere.get(), mat(l.color_a, 0.95f, 0.5f), place(0.0f, 1.0f, 1.6f, 1.3f)});   // a rock: solid
                break;
            case FoliageKind::Model: break;
        }
        p.erase(std::remove_if(p.begin(), p.end(), [](const Part& x) { return !x.mesh || !x.material; }), p.end());
        return p;
    }

    std::unique_ptr<gws::renderer::gpu::Mesh> cone_, crown_, tuft_, clump_, clump_far_;
    // Grown trees. Near: under kTreeNear of the draw distance; middle: under
    // kTreeMiddle; beyond that the simple crown-on-a-trunk.
    static constexpr int   kTreeVariants = 3;
    static constexpr float kTreeNear = 0.40f, kTreeMiddle = 0.90f;
    struct TreeMeshes { std::unique_ptr<gws::renderer::gpu::Mesh> bark, leaves; };
    TreeMeshes trees_[2][kTreeVariants][2];
    // Rocks and bushes (0.9.4): [variant][near, far]; a rock's body is in `bark`.
    static constexpr int kShapeVariants = 4;
    TreeMeshes rocks_[kShapeVariants][2], bushes_[kShapeVariants][2];
    std::vector<std::pair<float, uint32_t>>   visible_;   // (distance squared, cell) this frame
    Stats stats_;
};

}  // namespace schizo::editor
