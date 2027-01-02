#pragma once
// ============================================================================
// foliage_render -- FoliageComponent instances into the frame's draw list.
//
// Placement lives in scene/foliage.h. What cannot be seen is left out first, in
// stretches as large as possible (FoliageScatter::Node): too far, beside the picture
// (with a margin, so a tree just off screen still casts its shadow on screen), or
// behind what an earlier frame showed (HzbView) with its shadow. What is left goes to
// the card, which asks for each plant (GpuInstances), or becomes DrawItems. The
// G-buffer pass groups identical mesh + material draws into instanced draws,
// so a forest costs a handful of draw calls, not one per tree.
//
// What a layer looks like -- its materials, meshes and levels of detail -- is worked out
// when something about it changes, not every frame (Look).
//
// Conifer and Broadleaf trees are grown (scene/tree_mesh.h): a trunk, limbs,
// branches, twigs and leaves, three variants of each so a forest is not one
// tree copied, drawn full near, lighter at middle distance and as the simple
// crown-on-a-trunk far away. The other built-in kinds are a few unit
// primitives placed inside a 1-tall frame standing on its base. All are
// coloured with the layer's two colours (leaves, bark). A Model layer draws
// the model file's own meshes and materials (an imported tree).
// ============================================================================

#include "jobs/background_for.h"
#include "jobs/job_system.h"
#include "jobs/task_runner.h"
#include <functional>
#include "foliage.h"
#include "foliage_regions.h"
#include "tree_mesh.h"
#include "foliage_voxels.h"
#include "tree_files.h"
#include "material_cache.h"
#include "material_asset_cache.h"
#include "primitive_meshes.h"
#include "scene.h"
#include "scene_render_bridge.h"

#include "vulkan/vulkan_render_graph.h"
#include "vulkan/culling.h"
#include "vulkan/vulkan_gpu_instances.h"
#include "vulkan/hzb_view.h"
#include "vulkan/vulkan_upload_batch.h"

#include "gws/platform/user_dirs.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <thread>
#include <tuple>
#include <vector>
#include "profiler/live_switches.h"   // debug switches, changeable live
#include "profiler/profiler.h"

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
        layers_.clear();
        UploadBatch batch(device);      // one upload for all of them
        auto build = [&](void (*gen)(std::vector<SceneVertex>&, std::vector<uint32_t>&)) {
            std::vector<SceneVertex> v;
            std::vector<uint32_t>    i;
            gen(v, i);
            Submesh sm;
            sm.material_index = 0;
            sm.lods.push_back({0, static_cast<uint32_t>(i.size()), 0.0f});
            return Mesh::create(device, v, i, {sm}, 0, &batch);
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
        // Far trees as voxel bricks (0.9.15): each brick is drawn as this box.
        voxel_cube_ = build([](std::vector<SceneVertex>& v, std::vector<uint32_t>& i) {
            for (int c = 0; c < 8; ++c)
                v.push_back({glm::vec3(c & 1, (c >> 1) & 1, (c >> 2) & 1), glm::vec3(0, 1, 0), glm::vec2(0), glm::vec4(1, 0, 0, 1)});
            const uint32_t f[6][4] = {{0, 2, 6, 4}, {1, 5, 7, 3}, {0, 4, 5, 1}, {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 6, 7, 5}};
            for (const auto& q : f) i.insert(i.end(), {q[0], q[1], q[2], q[0], q[2], q[3]});
        });
        device_ = device;
        tree_placements_.clear();
        tree_place_data_.clear();
        tree_bones_.clear();
        tree_ends_ = {};
        voxel_records_.assign(2, 0u);   // record 0: an empty brick (the padding placements')
        tree_sets_.clear();
        // Sets 0 and 1: each kind's own shape -- grown the first time a layer asks
        // for one (tree_shape).
        for (int kind = 0; kind < 2; ++kind) {
            auto ts = std::make_unique<TreeSet>();
            ts->kind = kind;
            tree_sets_.push_back(std::move(ts));
        }
        ++tree_placements_version_;
        auto upload = [&](const std::vector<schizo::scene::TreeVertex>& tv, const std::vector<uint32_t>& ti, float wind = 1.0f) {
            return upload_tree_mesh(device, tv, ti, wind, nullptr, &batch);
        };
        // Rocks (faceted, cut) and bushes (stems under a dome of leaves), near and far.
        GWS_PROFILE_ZONE("foliage.rocks_bushes");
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
        batch.flush();
    }

    /// A grower's mesh as a scene mesh. `wind`: the tangent.w code the instanced vertex
    /// stage sways it by (1 still, 3 wood leaning with the wind, 4 leaves leaning and
    /// fluttering). `codes`, when given, is one code per vertex instead (8 + bone:
    /// tree wood bent by its bone on the GPU path, 0.9.14). With a `batch` it can be drawn
    /// once that is uploaded; from any thread.
    static std::unique_ptr<gws::renderer::gpu::Mesh> upload_tree_mesh(gws::renderer::gpu::VulkanDevice* device,
                                                                      const std::vector<schizo::scene::TreeVertex>& tv,
                                                                      const std::vector<uint32_t>& ti, float wind = 1.0f,
                                                                      const std::vector<float>* codes = nullptr,
                                                                      gws::renderer::gpu::UploadBatch* batch = nullptr) {
        using namespace gws::renderer::gpu;
            // Tangents along the texture's u (0.9.20), so a bark normal map lights
            // the right way: summed per triangle from its positions and UVs.
            std::vector<glm::vec3> tan(tv.size(), glm::vec3(0.0f));
            for (size_t t = 0; t + 2 < ti.size(); t += 3) {
                const uint32_t i0 = ti[t], i1 = ti[t + 1], i2 = ti[t + 2];
                if (i0 >= tv.size() || i1 >= tv.size() || i2 >= tv.size()) continue;
                const glm::vec3 e1 = tv[i1].position - tv[i0].position, e2 = tv[i2].position - tv[i0].position;
                const glm::vec2 d1 = tv[i1].uv - tv[i0].uv, d2 = tv[i2].uv - tv[i0].uv;
                const float det = d1.x * d2.y - d2.x * d1.y;
                if (std::fabs(det) < 1e-12f) continue;
                const glm::vec3 tu = (e1 * d2.y - e2 * d1.y) / det;
                tan[i0] += tu; tan[i1] += tu; tan[i2] += tu;
            }
            std::vector<SceneVertex> v;
            v.reserve(tv.size());
            for (size_t k = 0; k < tv.size(); ++k) {
                const auto& x = tv[k];
                glm::vec3 tg = tan[k] - x.normal * glm::dot(tan[k], x.normal);
                if (glm::dot(tg, tg) < 1e-12f) {
                    const glm::vec3 a = std::fabs(x.normal.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
                    tg = glm::cross(a, x.normal);
                }
                const float w = codes && k < codes->size() ? (*codes)[k] : wind;
                v.push_back({x.position, x.normal, x.uv, glm::vec4(glm::normalize(tg), w)});
            }
            std::vector<uint32_t> i = ti;
            Submesh sm;
            sm.material_index = 0;
            sm.lods.push_back({0, static_cast<uint32_t>(i.size()), 0.0f});
            return v.empty() ? std::unique_ptr<Mesh>() : Mesh::create(device, v, i, {sm}, 0, batch);
    }

   private:
    struct TreeSet;
    struct Growing;

   public:
    /// Puts the grown trees of a set together (0.9.19), on the thread that has grown them: its
    /// classic meshes and its GPU parts are made by now; its wood, bones, placements and voxel
    /// bricks follow. Those go behind the ones of the sets before it, which end at `made.from`.
    static void assemble(Growing& made, gws::renderer::gpu::VulkanDevice* device) {
        using namespace gws::renderer::gpu;
        GWS_PROFILE_ZONE("foliage.assemble_trees");
        const std::vector<schizo::scene::FoliageVoxelTree>& vox = made.grown.voxels;
        // The GPU path's trees (0.9.14, foliage plan 2a): per kind, shared parts
        // (twigs with leaves, needle branches) placed on each variant's bones,
        // and one small wood mesh per variant -- many shapes for little memory.
        // Far trees are voxels (0.9.15, foliage plan 3b), of two bakes per variant
        // whose levels interleave (GrownTrees): step s is bake s & 1, level s >> 1.
        {
            GpuTreeKind& g = made.gpu;
            // Per level: the most bricks any variant has (each variant's list is
            // padded to it, so one bucket per level serves them all).
            g.vox_levels = kVoxelLevels;
            for (uint32_t L = 0; L < kVoxelLevels; ++L) {
                g.vox_count[L] = 0;
                g.vox_size[L] = 0.0f;
                for (int var = 0; var < kGpuTreeVariants; ++var) {
                    const auto& vt = vox[var * 2 + (L & 1)];
                    const uint32_t lv = L >> 1;
                    if (lv < vt.levels()) {
                        g.vox_count[L] = std::max(g.vox_count[L], vt.level_first[lv + 1] - vt.level_first[lv]);
                        g.vox_size[L] = std::max(g.vox_size[L], vt.voxel_size(lv));
                    }
                }
                // Steps stop at the first gap or where the size stops growing.
                if (!g.vox_count[L] || (L > 0 && g.vox_size[L] <= g.vox_size[L - 1])) { g.vox_levels = L; break; }
            }
            for (int det = 0; det < 2; ++det) {
                g.parts[det] = std::move(made.parts[det]);
                g.part_lo[det].clear();
                g.part_hi[det].clear();
                for (const auto& pd : made.grown.parts[det]) {
                    glm::vec3 lo(1e30f), hi(-1e30f);
                    for (const auto* vs : {&pd.bark_vertices, &pd.leaf_vertices})
                        for (const auto& x : *vs) { lo = glm::min(lo, x.position); hi = glm::max(hi, x.position); }
                    g.part_lo[det].push_back(lo);
                    g.part_hi[det].push_back(hi);
                }
            }
            for (int var = 0; var < kGpuTreeVariants; ++var) {
                const schizo::scene::TreeAssembly& a = made.grown.trees[static_cast<size_t>(var)];
                g.first_placement[var] = made.from.placements + static_cast<uint32_t>(made.add.placements.size());
                // Its bones, for the GPU path's bending (0.9.14): 3 vec4 each.
                const uint32_t bone0 = made.from.bones + static_cast<uint32_t>(made.add.bones.size() / 3);
                for (size_t b = 0; b < a.bones.size(); ++b) {
                    const auto& bn = a.bones[b];
                    const uint32_t parent = bn.parent < 0 ? ~0u : bone0 + static_cast<uint32_t>(bn.parent);
                    float pf;
                    std::memcpy(&pf, &parent, sizeof pf);
                    const uint32_t h = (bone0 + static_cast<uint32_t>(b)) * 2654435761u;
                    made.add.bones.push_back(glm::vec4(bn.base, pf));
                    made.add.bones.push_back(glm::vec4(bn.tip, static_cast<float>(bn.group)));
                    made.add.bones.push_back(glm::vec4(static_cast<float>(h >> 8) / 16777216.0f, 0.0f, 0.0f, 0.0f));
                }
                glm::vec3 lo(1e30f), hi(-1e30f);
                for (int det = 0; det < 2; ++det) {
                    std::vector<float> codes(a.wood[det].bark_vertices.size(), 3.0f);
                    for (size_t k = 0; k < codes.size() && k < a.wood_bone[det].size(); ++k)
                        codes[k] = 8.0f + static_cast<float>(bone0 + a.wood_bone[det][k]);
                    g.wood[var][det] = upload_tree_mesh(device, a.wood[det].bark_vertices, a.wood[det].bark_indices, 3.0f, &codes, &made.batch);
                    for (const auto& x : a.wood[det].bark_vertices) { lo = glm::min(lo, x.position); hi = glm::max(hi, x.position); }
                    if (var == 0) {
                        // Every variant places each part as often, in the same order.
                        g.count[det].assign(g.parts[det].size(), 0);
                        g.offset[det].assign(g.parts[det].size(), 0);
                        for (const auto& pl : a.placements[det])
                            if (pl.part < g.count[det].size()) ++g.count[det][pl.part];
                        uint32_t o = det == 0 ? 0u : static_cast<uint32_t>(a.placements[0].size());
                        for (size_t k = 0; k < g.count[det].size(); ++k) { g.offset[det][k] = o; o += g.count[det][k]; }
                    }
                    for (const auto& pl : a.placements[det]) {
                        made.add.placements.push_back(pl.transform);
                        {
                            const uint32_t bb = bone0 + pl.bone;
                            float bf;
                            std::memcpy(&bf, &bb, sizeof bf);
                            made.add.place_data.push_back(glm::vec4(bf, pl.bone < a.bones.size() ? 1.0f : 0.0f, 0.0f, 0.0f));
                        }
                        if (pl.part >= g.part_lo[det].size()) continue;
                        const glm::vec3 plo = g.part_lo[det][pl.part], phi = g.part_hi[det][pl.part];
                        for (int c = 0; c < 8; ++c) {
                            const glm::vec3 q((c & 1) ? phi.x : plo.x, (c & 2) ? phi.y : plo.y, (c & 4) ? phi.z : plo.z);
                            const glm::vec3 w = glm::vec3(pl.transform * glm::vec4(q, 1.0f));
                            lo = glm::min(lo, w);
                            hi = glm::max(hi, w);
                        }
                    }
                }
                g.lo[var] = lo;
                g.hi[var] = hi;
                // Its voxel bricks, level by level, each level padded to the kind's most.
                {
                    uint32_t o = made.from.placements + static_cast<uint32_t>(made.add.placements.size()) - g.first_placement[var];
                    for (uint32_t L = 0; L < g.vox_levels; ++L) {
                        const schizo::scene::FoliageVoxelTree& vt = vox[var * 2 + (L & 1)];
                        const uint32_t lv = L >> 1;
                        if (var == 0) g.vox_offset[L] = o;
                        const float bs = (lv < vt.levels() ? vt.voxel_size(lv) : 0.0f) * 4.0f;
                        const uint32_t n = lv < vt.levels() ? vt.level_first[lv + 1] - vt.level_first[lv] : 0u;
                        for (uint32_t k = 0; k < g.vox_count[L]; ++k) {
                            glm::vec4 data(0.0f, 0.0f, 0.0f, static_cast<float>(L));   // padding: record 0, empty
                            if (k < n) {
                                const schizo::scene::FoliageBrick& b = vt.bricks[vt.level_first[lv] + k];
                                const glm::vec3 at = vt.origin + glm::vec3(b.x, b.y, b.z) * bs;
                                made.add.placements.push_back(glm::scale(glm::translate(glm::mat4(1.0f), at), glm::vec3(bs)));
                                const uint32_t first = made.from.records + static_cast<uint32_t>(made.add.records.size());
                                made.add.records.push_back(static_cast<uint32_t>(b.mask));
                                made.add.records.push_back(static_cast<uint32_t>(b.mask >> 32));
                                uint32_t nv = 0;
                                for (uint64_t m = b.mask; m; m &= m - 1ull) ++nv;
                                made.add.records.insert(made.add.records.end(), vt.voxels.begin() + b.first, vt.voxels.begin() + b.first + nv);
                                const uint32_t bb = bone0 + b.bone;
                                std::memcpy(&data.x, &bb, 4);
                                data.y = b.bone < a.bones.size() ? 1.0f : 0.0f;
                                std::memcpy(&data.z, &first, 4);
                            } else {
                                made.add.placements.push_back(glm::mat4(0.0f));
                            }
                            made.add.place_data.push_back(data);
                        }
                        o += g.vox_count[L];
                    }
                }
            }
        }
    }

    /// The trees of a set join the others.
    void install(TreeSet& ts, Growing& made) {
        GWS_PROFILE_ZONE("foliage.install_trees");
        for (int v = 0; v < kTreeVariants; ++v)
            for (int d = 0; d < 2; ++d) ts.classic[v][d] = std::move(made.classic[v][d]);
        ts.gpu = std::move(made.gpu);
        const auto append = [](auto& to, const auto& what) { to.insert(to.end(), what.begin(), what.end()); };
        append(tree_placements_, made.add.placements);
        append(tree_place_data_, made.add.place_data);
        append(tree_bones_, made.add.bones);
        append(voxel_records_, made.add.records);
        made.add = {};
    }

    /// The tree set for a kind in a shape: found, or asked for now (the first time a
    /// layer wants it; `built` says whether it is there). Past kMaxTreeSets shapes, the kind's own shape.
    int tree_shape(int kind, const schizo::scene::TreeShape& asked) {
        const schizo::scene::TreeShape shape = asked.quantized();
        const uint32_t key = shape.key();
        for (size_t i = 0; i < tree_sets_.size(); ++i)
            if (tree_sets_[i]->kind == kind && tree_sets_[i]->key == key) return grow(static_cast<int>(i));
        if (!device_ || tree_sets_.size() >= kMaxTreeSets) {
            if (!tree_set_cap_warned_) {
                spdlog::warn("[foliage] more than {} tree shapes in use; further ones grow in their kind's own shape",
                             kMaxTreeSets);
                tree_set_cap_warned_ = true;
            }
            return grow(kind);
        }
        auto ts = std::make_unique<TreeSet>();
        ts->kind = kind;
        ts->shape = shape;
        ts->key = key;
        tree_sets_.push_back(std::move(ts));
        return grow(static_cast<int>(tree_sets_.size() - 1));
    }

    /// Set `i`. If nobody has asked for it yet it is grown now, on a thread beside the picture:
    /// one after the other, so their order is that in which they were asked for.
    int grow(int i) {
        TreeSet& ts = *tree_sets_[static_cast<size_t>(i)];
        if (ts.asked || !device_) return i;
        ts.asked = true;
        const auto job = std::make_shared<Growing>(device_);
        const bool at_once = ::gws::live::on(::gws::live::LoadAtOnce);
        schizo::scene::TreeFiles files;
        if (const auto cache = gws::platform::user_dir(gws::platform::UserDir::Cache); !at_once && !cache.empty()) files.folder = cache / "trees";
        ++growing_;
        grower_.start(1);
        grower_.submit("Growing trees", [job, files, kind = ts.kind, shape = ts.shape, device = device_, ends = &tree_ends_](gws::tasks::TaskContext& task) {
            gws::tasks::give_way();
            job->grow(kind, shape, files, device, [&task] { return task.cancelled(); });
            if (task.cancelled()) return;
            job->from = *ends;
            assemble(*job, device);
            *ends = {job->from.placements + static_cast<uint32_t>(job->add.placements.size()), job->from.bones + static_cast<uint32_t>(job->add.bones.size() / 3),
                     job->from.records + static_cast<uint32_t>(job->add.records.size())};
        }, [this, i, job](const gws::tasks::TaskInfo& info) {
            --growing_;
            if (info.state != gws::tasks::TaskState::Succeeded) {
                spdlog::error("[foliage] tree shape {} could not be grown: {}", i, info.error);
                return;
            }
            TreeSet& set = *tree_sets_[static_cast<size_t>(i)];
            const auto t0 = std::chrono::steady_clock::now();
            install(set, *job);
            set.built = true;
            uploads_.push_back(job);
            ++tree_placements_version_;
            tell(i, *job, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        });
        while (at_once && growing_ > 0) {      // the old way: the picture waits for them
            grower_.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return i;
    }

    /// Trees that a layer has asked for are still being grown.
    bool growing_trees() const { return growing_ > 0; }

    void tell(int i, const Growing& job, double install_ms) const {
        const TreeSet& ts = *tree_sets_[static_cast<size_t>(i)];
        {   // Triangles a tree of this set draws, per detail (the LOD cost).
            auto tris = [](const gws::renderer::gpu::Mesh* m) {
                size_t n = 0;
                if (m) for (const auto& sm : m->submeshes()) n += sm.lods.empty() ? 0 : sm.lods[0].index_count / 3;
                return n;
            };
            const GpuTreeKind& g = ts.gpu;
            size_t t[2] = {};
            for (int d = 0; d < 2; ++d) {
                t[d] = tris(g.wood[0][d].get());
                for (size_t k = 0; k < g.parts[d].size(); ++k)
                    t[d] += (tris(g.parts[d][k].bark.get()) + tris(g.parts[d][k].leaves.get())) * g.count[d][k] / kGpuTreeVariants;
            }
            spdlog::info("[foliage] tree shape {}: near {} triangles, middle {}, voxel levels {} (voxel {:.4f})",
                         i, t[0], t[1], g.vox_levels, g.vox_size[0]);
        }
        spdlog::info("[foliage] tree shape {} ({} spread {:.2f} droop {:.2f} crown {:.2f} leaves {:.2f}) {} in {:.0f} ms beside the picture, {:.1f} ms in it",
                     i, ts.kind == 0 ? "conifer" : "broadleaf", ts.shape.spread, ts.shape.droop, ts.shape.trunk, ts.shape.leaves,
                     job.grown.from_file ? "read" : "grown", job.ms, install_ms);
    }

    /// Free the GPU meshes. Before the device goes: the renderer outlives it.
    void release() {
        placer_.stop();
        grower_.stop();
        growing_ = placing_ = 0;
        uploads_.clear();
        staged_.clear();
        cone_.reset();
        crown_.reset();
        tuft_.reset();
        clump_.reset();
        clump_far_.reset();
        voxel_cube_.reset();   // missed before 0.9.29: freed after the device, a crash on every exit
        for (auto* set : {&rocks_, &bushes_})
            for (auto& v : *set)
                for (auto& d : v) { d.bark.reset(); d.leaves.reset(); }
        // GPU-path tree parts and wood: before the device goes.
        tree_sets_.clear();   // every set's meshes: before the device goes
        device_ = nullptr;
        gpu_buckets_.clear();
        gpu_part_buckets_.clear();
        layers_.clear();
    }

    struct Stats {
        size_t cells_seen = 0, instances = 0, draws = 0;
        size_t hidden = 0;          // plants near enough and in the picture, but behind something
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

    /// Draw through GPU-culled instances (0.9.14) instead of draw items: the
    /// foliage stays on the GPU cell by cell and the GPU picks what is seen,
    /// its detail and its shadow. Null: the draw-item path. Model layers
    /// always take the draw-item path.
    void set_gpu(gws::renderer::gpu::GpuInstances* gpu) {
        if (gpu != gpu_) layers_.clear();
        if (gpu_ && gpu != gpu_) gpu_->clear();
        gpu_ = gpu;
    }

    /// By what a stretch of plants counts as hidden. A shadow can show where the plant that
    /// throws it does not: then both have to be hidden.
    struct Hiding {
        const gws::renderer::gpu::HzbView* earlier = nullptr;   // null: nothing is
        glm::vec3 light{0.0f};          // the way the sun's light goes; zero: there are no shadows
        glm::vec2 shadow_reach{0.0f};   // as given to GpuInstances::set_shadow_reach
    };
    Hiding hiding;

    /// How many tree shapes the GPU path draws per kind (the draw-item path: kTreeVariants).
    static constexpr int kGpuTreeVariants = schizo::scene::GrownTrees::kTrees;
    static constexpr uint32_t kVoxelLevels = 16;   // steps: two bakes' levels interleaved

    /// Far trees drawn as voxel bricks (0.9.15, FOLIAGE_FAR=voxel) instead of
    /// the crown-on-a-trunk mesh. The GPU path only.
    bool voxel_far = true;
    /// Where trees turn to voxels: the level-0 voxel this many pixels across
    /// (at 1080 lines, 60 degrees); each coarser level takes over where the one
    /// before is under a pixel.
    float voxel_switch_px = 4.0f;   // 0.9.21: was 1 (a quarter of the far trees' cost; coarser bricks only at the horizon)
    // Triangle trees reach this many times past where a level-0 voxel would be
    // voxel_switch_px wide; the voxel step there is the one of that size
    // (0.9.17, GWS_FOLIAGE_VOXEL_START).
    float voxel_start_scale = 1.5f;
    /// A tree keeps its full detail while it is at least this many pixels tall
    /// (at 1080 lines over 45 degrees), then takes its middle detail (0.9.21).
    /// Before, the full detail held to 40% of the draw distance -- 300 m at a
    /// 2.5x detail distance, every leaf of trees 40 pixels tall.
    float near_detail_px = 300.0f;   // 2 doubled the G-buffer cost at 5x density

    /// Append the visible foliage of every active FoliageComponent in `scene`. `slot`: the
    /// frame-in-flight index, whose last use has finished (GpuInstances::begin_frame). `cmd`: the
    /// commands of this frame, not within a render pass: new meshes go to the card with them
    /// (without, there is a wait for the card).
    void append(const std::shared_ptr<schizo::scene::Scene>& scene, const gws::renderer::gpu::CameraData& cam,
                const PrimitiveMeshCache& prims, MaterialGpuCache& mats, AssetMeshCache& assets,
                gws::renderer::gpu::VulkanDevice* device, gws::renderer::gpu::MaterialPool* mat_pool,
                gws::renderer::gpu::TextureManager* textures, std::vector<gws::renderer::gpu::DrawItem>& out,
                MaterialAssetCache* mat_assets, uint32_t slot, VkCommandBuffer cmd = VK_NULL_HANDLE) {
        using namespace schizo::scene;
        using gws::renderer::gpu::AABB;
        stats_ = Stats{};
        loading_ = loading_near_ = false;
        placer_.poll();      // plants that are there now
        if (!scene || !cone_ || !crown_) {
            layers_.clear();
            if (gpu_) gpu_->begin_frame(slot);
            return;
        }
        prepare(*scene, prims, mats, mat_assets, mat_pool, textures, slot);
        upload(cmd);
        const gws::renderer::gpu::Frustum frustum = gws::renderer::gpu::Frustum::from_matrix(cam.proj * cam.view);
        for (size_t at = 0; at < layers_.size();) {
            const std::shared_ptr<FoliageComponent> fc = layers_[at].component;
            const std::shared_ptr<TerrainComponent> tc = layers_[at].terrain;
            const glm::mat4 world = layers_[at].entity->GetTransform()->GetWorldMatrix();
            const glm::vec3 origin = glm::vec3(world[3]);
            find_plants(fc, *tc, cam.position - origin, -glm::vec3(cam.view[0][2], cam.view[1][2], cam.view[2][2]));
            for (; at < layers_.size() && layers_[at].component == fc; ++at) {
                const size_t li = layers_[at].index;
                Look&        k = layers_[at].look;
                if (!k.drawn || k.waiting) continue;
                pieces_of(*fc, li);
                if (pieces_.empty()) continue;
                const FoliageLayer& l = fc->Layers()[li];
                const gws::renderer::gpu::Scene* model = nullptr;
                if (l.kind == FoliageKind::Model) {
                    if (l.model_path.empty()) continue;
                    model = assets.get_or_load(l.model_path, device, mat_pool, textures);
                    if (!model || model->draw_items.empty()) continue;
                    if (k.model != model) { k.model = model; measure(l, k); }
                } else if (k.parts.empty()) {
                    continue;
                }
                const float draw_distance = l.draw_distance * distance_scale;
                const float far2 = draw_distance * draw_distance;
                const float margin = l.size * 2.0f + 20.0f;   // keep trees whose shadow may reach the screen
                const auto near_and_ahead = [&](const glm::vec3& lo, const glm::vec3& hi, float& dist2) {
                    const glm::vec3 mn = lo + origin, mx = hi + origin;
                    const glm::vec3 d = glm::clamp(cam.position, mn, mx) - cam.position;
                    dist2 = glm::dot(d, d);
                    return dist2 <= far2 && frustum.is_visible(AABB(mn - glm::vec3(margin), mx + glm::vec3(margin)));
                };
                const auto keep_of = [&](const FoliageScatter& s) {
                    return [&](const FoliageScatter::Node& n) {
                        float dist2 = 0.0f;
                        if (!near_and_ahead(n.min, n.max, dist2)) return false;
                        if (!hidden(l, k, s, n, origin, cam.position)) return true;
                        stats_.hidden += n.plants;
                        return false;
                    };
                };
                if (k.on_card) {
                    for (const auto& [s, version] : pieces_) to_card(k, *s, version, world, keep_of(*s));
                    continue;
                }
                // The cells that can be seen, nearest first, so a budget cuts the far ones.
                visible_.clear();
                const float half = tc->GetSize() * 0.5f;
                for (const auto& piece : pieces_)
                    piece.first->each(keep_of(*piece.first), [&](const FoliageScatter::Node& n) {
                        for (uint32_t i = n.first; i < n.first + n.count; ++i) {
                            const FoliageCell& cell = piece.first->cells[piece.first->full[i]];
                            float dist2 = 0.0f;
                            if (!near_and_ahead(cell.min, cell.max, dist2)) continue;
                            // As near as another: the same order, whatever pieces they come in.
                            const glm::vec3& in = cell.items[0].pos;
                            const auto       row = [&](float v) { return static_cast<uint32_t>(std::max(0.0f, (v + half) / kFoliageCell)); };
                            visible_.push_back({dist2, row(in.z) << 16 | row(in.x), &cell});
                        }
                    });
                const std::vector<Part>& parts = k.parts;
                const int  tree_kind = k.tree_kind, tree_set = k.tree_set;
                const bool rock = k.rock, bush = k.bush;
                Material*  leaf_mat = k.leaf_mat;
                Material*  bark_mat = k.bark_mat;
                Material*  rock_mat = k.rock_mat;
                Material* const* grass_mat = k.grass_mat;
                std::sort(visible_.begin(), visible_.end(), [](const Seen& a, const Seen& b) { return std::tie(a.dist2, a.at) < std::tie(b.dist2, b.at); });
                for (const Seen& vc : visible_) {
                    if (stats_.instances >= static_cast<size_t>(static_cast<float>(budget) *
                                                                 std::min(2.5f, distance_scale * distance_scale))) {
                        stats_.over_budget = true;
                        break;
                    }
                    const FoliageCell& cell = *vc.cell;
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
                            const TreeMeshes& tm = tree_sets_[tree_set]->classic[var][f < kTreeNear ? 0 : 1];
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
        if (gpu_) stats_.draws += gpu_->bucket_count();
    }

    /// Of the last append(): something that would be in the picture is not there yet: plants that
    /// are being placed, trees that are being grown, or either on its way to the card.
    bool loading_near() const { return loading_near_ || growing_ > 0 || (gpu_ && gpu_->stats().upload_limited); }
    /// The same, and what is made ready beyond it. (Then the plants are for good what they would be if
    /// the picture had waited.)
    bool loading() const { return loading_near() || loading_; }

private:
    using Material = gws::renderer::gpu::Material;
    using GpuInstances = gws::renderer::gpu::GpuInstances;

    struct Part {
        gws::renderer::gpu::Mesh*     mesh = nullptr;
        gws::renderer::gpu::Material* material = nullptr;
        glm::mat4                     local{1.0f};
        bool                          detail = false;   // a trunk: drawn only near, where it is more than a few pixels
    };

    /// What a layer looks like, worked out when something about it changes.
    struct Look {
        bool              drawn = true;
        bool              waiting = false;                 // its trees are not grown yet
        std::vector<Part> parts;
        int               tree_kind = -1, tree_set = -1;   // a grown tree: 0 conifer, 1 broadleaf; its set
        bool              rock = false, bush = false;
        Material*         leaf_mat = nullptr;
        Material*         bark_mat = nullptr;
        Material*         rock_mat = nullptr;
        Material*         voxel_mat = nullptr;
        Material*         grass_mat[3] = {nullptr, nullptr, nullptr};
        std::vector<std::pair<uint64_t, const Material*>> materials;   // as MaterialGpuCache knows them
        const gws::renderer::gpu::Scene* model = nullptr;
        // On the card (gpu_layer): its prototypes, one after the other.
        bool     on_card = false;
        uint32_t first_proto = 0;
        int      variants = 0;
        // How far one of its plants reaches from its foot, times FoliageScatter::top.
        float side = 1.0f, down = 0.0f, up = 1.0f;
    };
    struct Layer {
        std::shared_ptr<schizo::scene::Entity>            entity;
        std::shared_ptr<schizo::scene::FoliageComponent>  component;
        std::shared_ptr<schizo::scene::TerrainComponent>  terrain;
        size_t   index = 0;
        uint64_t settings = 0, files = 0;   // FoliageComponent::Settings(), and what its material files say
        Look     look;
    };
    /// All else that a Look depends on.
    struct Setting {
        float distance_scale = 0.0f, voxel_switch_px = 0.0f, voxel_start_scale = 0.0f, near_detail_px = 0.0f, mesh_detail = 0.0f;
        bool  voxel_far = false, no_fade = false;
        uint64_t trees = 0;      // tree_placements_version_: another one when a tree set is there
        const void* sphere = nullptr;
        const void* cylinder = nullptr;
        bool operator==(const Setting&) const = default;
    };

    /// What the layer's material files say now; 0 without any.
    static uint64_t files_of(const schizo::scene::FoliageLayer& l, MaterialAssetCache* mat_assets) {
        uint64_t h = 0;
        for (const std::string* path : {&l.material_path, &l.bark_material_path}) {
            h *= 0x100000001B3ull;
            if (!mat_assets || path->empty()) continue;
            const gws::assets::MaterialDesc* d = mat_assets->get(*path);
            h ^= d ? d->content_hash() : 1u;
        }
        return h;
    }

    /// The layers to draw, with their looks: those of the last frame when nothing about any of
    /// them has changed. Begins the card's frame, which keeps what it was told as well then.
    void prepare(schizo::scene::Scene& scene, const PrimitiveMeshCache& prims, MaterialGpuCache& mats, MaterialAssetCache* mat_assets,
                 gws::renderer::gpu::MaterialPool* mat_pool, gws::renderer::gpu::TextureManager* textures, uint32_t slot) {
        using namespace schizo::scene;
        GWS_PROFILE_ZONE("foliage.prepare");
        grower_.poll();      // trees that are there now
        const Setting now{distance_scale, voxel_switch_px, voxel_start_scale, near_detail_px, gws::renderer::gpu::Mesh::lod_distance_scale(),
                          voxel_far, ::gws::live::on(::gws::live::NoNearFade), tree_placements_version_, prims.sphere.get(), prims.cylinder.get()};
        bool   same = now == setting_ && complete_;
        size_t n = 0;
        found_.clear();
        for (const auto& ent : scene.EntitiesWithAny<FoliageComponent>()) {
            if (!ent || !ent->IsActiveInHierarchy()) continue;
            auto fc = ent->GetComponent<FoliageComponent>();
            auto tc = ent->GetComponent<TerrainComponent>();
            if (!fc || !tc) continue;
            for (size_t li = 0; li < fc->Layers().size(); ++li, ++n) {
                Layer x;
                x.entity = ent;
                x.component = fc;
                x.terrain = tc;
                x.index = li;
                x.settings = fc->Settings();
                x.files = files_of(fc->Layers()[li], mat_assets);
                same = same && n < layers_.size() && layers_[n].component == fc && layers_[n].terrain == tc && layers_[n].entity == ent &&
                       layers_[n].index == li && layers_[n].settings == x.settings && layers_[n].files == x.files;
                found_.push_back(std::move(x));
            }
        }
        same = same && n == layers_.size();
        if (same)   // (found: they are kept another while)
            for (const Layer& x : layers_)
                for (const auto& [key, made] : x.look.materials) same = mats.find(key) == made && same;
        if (gpu_) gpu_->begin_frame(slot, same);
        if (!same) {
            GWS_PROFILE_ZONE("foliage.looks");
            gpu_buckets_.clear();
            gpu_part_buckets_.clear();
            layers_.swap(found_);
            setting_ = now;
            complete_ = true;
            for (Layer& x : layers_) {
                const FoliageLayer& l = x.component->Layers()[x.index];
                // GWS_TEST_FOLIAGE_SKIP=<name>,<name>,kind<k>: leave layers out (the
                // foliage cost breakdown); kind<k> skips every layer of FoliageKind k.
                if (static const std::string skip = [] { const char* e = std::getenv("GWS_TEST_FOLIAGE_SKIP"); return e ? "," + std::string(e) + "," : std::string(); }();
                    !skip.empty() && (skip.find("," + l.name + ",") != std::string::npos ||
                                      skip.find(",kind" + std::to_string(static_cast<int>(l.kind)) + ",") != std::string::npos)) {
                    x.look.drawn = false;
                    continue;
                }
                x.look = look_of(l, prims, mats, mat_assets, mat_pool, textures);
                for (const auto& [key, made] : x.look.materials) complete_ = complete_ && made;
                measure(l, x.look);
                if (gpu_ && l.kind != FoliageKind::Model) x.look.on_card = gpu_layer(l, x.look);
            }
        }
        found_.clear();
        if (gpu_ && !tree_placements_.empty()) {
            gpu_->set_placements(tree_placements_, tree_placements_version_, &tree_place_data_);
            gpu_->set_bones(tree_bones_, tree_placements_version_);
            gpu_->set_voxel_records(voxel_records_, tree_placements_version_);
        }
    }

    Look look_of(const schizo::scene::FoliageLayer& l, const PrimitiveMeshCache& prims, MaterialGpuCache& mats, MaterialAssetCache* mat_assets,
                 gws::renderer::gpu::MaterialPool* mat_pool, gws::renderer::gpu::TextureManager* textures) {
        using namespace schizo::scene;
        Look k;
        const auto make = [&](const gws::assets::MaterialDesc& d) {
            Material* made = mats.get_or_create(d, mat_pool, textures);
            k.materials.push_back({d.content_hash(), made});
            return made;
        };
        k.parts = parts_of(l, prims, make);
        // A grown tree's materials: leaves and bark in the layer's colours.
        k.tree_kind = l.kind == FoliageKind::Conifer ? 0 : l.kind == FoliageKind::Broadleaf ? 1 : -1;
        // Its crown's tree set (0.9.19): grown now if no layer used this shape yet.
        k.tree_set = k.tree_kind >= 0
            ? tree_shape(k.tree_kind, TreeShape{l.branch_spread, l.branch_droop, l.crown_start, l.leafiness}) : -1;
        k.waiting = k.tree_set >= 0 && !tree_sets_[static_cast<size_t>(k.tree_set)]->built;
        k.rock = l.kind == FoliageKind::Rock;
        k.bush = l.kind == FoliageKind::Bush;
        // The layer's own material for its surface, when it names one (0.9.4).
        const gws::assets::MaterialDesc* surface =
            mat_assets && !l.material_path.empty() ? mat_assets->get(l.material_path) : nullptr;
        if (k.rock) {
            gws::assets::MaterialDesc rdsc;
            rdsc.name = "foliage";
            rdsc.base_color = glm::vec4(l.color_a, 1.0f);
            rdsc.roughness = 0.9f;
            rdsc.reflectance = 0.5f;
            k.rock_mat = make(surface ? *surface : rdsc);
        }
        if (k.tree_kind >= 0 || k.bush) {
            gws::assets::MaterialDesc ld;
            ld.name = "foliage";
            ld.base_color = glm::vec4(l.color_a, 1.0f);
            ld.roughness = 0.8f;
            // Leaves are cards whose normals lean up for even light: little of their
            // sheen survives the leaves around them (pbr_brdf.glsl's F90 fades with it).
            ld.reflectance = 0.25f;
            const bool no_fade = ::gws::live::on(::gws::live::NoNearFade);   // A/B
            // Walked through: not a wall of leaves in the eye, nor through the gun. A
            // bush is lower and smaller: it goes when the camera is in it.
            ld.near_fade = no_fade ? 0.0f : k.bush ? 1.1f : 2.0f;
            if (surface) {
                const float fade = ld.near_fade;
                ld = *surface;
                if (ld.near_fade <= 0.0f) ld.near_fade = fade;   // still walked through
            }
            k.leaf_mat = make(ld);
            gws::assets::MaterialDesc bd;
            bd.name = "foliage";
            bd.base_color = glm::vec4(l.color_b, 1.0f);
            bd.roughness = 0.92f;
            bd.reflectance = 0.3f;
            // The layer's bark material (0.9.20): textured, PBR wood.
            if (const gws::assets::MaterialDesc* bark_surface =
                    mat_assets && !l.bark_material_path.empty() ? mat_assets->get(l.bark_material_path) : nullptr) {
                bd = *bark_surface;
                bd.near_fade = 0.0f;
            }
            // Bark stays: a trunk is solid, the camera never gets inside it.
            k.bark_mat = make(bd);
            // Far trees as voxels (0.9.15): the leaf material, carrying the
            // bark colour in its sheen (foliage_voxel.frag mixes the two).
            if (k.tree_kind >= 0 && gpu_ && voxel_far) {
                gws::assets::MaterialDesc vd = ld;
                vd.name = "foliage_voxel";
                vd.sheen_color = glm::clamp(glm::vec3(bd.base_color), glm::vec3(0.0f), glm::vec3(1.0f));
                vd.near_fade = 0.0f;
                k.voxel_mat = make(vd);
            }
        }
        // Grass: three tints of the layer's colour, one per clump by
        // a hash, so a meadow is not one flat green.
        if (l.kind == FoliageKind::Grass && clump_ && clump_far_) {
            const glm::vec3 tint[3] = {glm::vec3(0.88f), glm::vec3(0.98f, 0.95f, 0.76f), glm::vec3(0.76f, 0.88f, 0.82f)};
            for (int gi = 0; gi < 3; ++gi) {
                gws::assets::MaterialDesc gd;
                gd.name = "foliage";
                gd.base_color = glm::vec4(glm::min(l.color_a * tint[gi], glm::vec3(1.0f)), 1.0f);
                gd.roughness = 0.95f;   // no sheen: blades are matte --
                gd.reflectance = 0.0f;  // and their normals lean up: no grazing mirror either
                gd.occlusion = 0.55f;   // a clump shades itself: less sky in it
                k.grass_mat[gi] = make(surface ? *surface : gd);
            }
        }
        return k;
    }

    /// How far a plant of this layer reaches from its foot: around, below and above.
    void measure(const schizo::scene::FoliageLayer& l, Look& k) const {
        glm::vec3 lo(1e30f), hi(-1e30f);
        float     around = 0.0f;
        const auto point = [&](const glm::vec3& p) {
            lo = glm::min(lo, p);
            hi = glm::max(hi, p);
            around = std::max(around, std::sqrt(p.x * p.x + p.z * p.z));
        };
        const auto box = [&](const glm::vec3& mn, const glm::vec3& mx, const glm::mat4& m) {
            for (int c = 0; c < 8; ++c)
                point(glm::vec3(m * glm::vec4((c & 1) ? mx.x : mn.x, (c & 2) ? mx.y : mn.y, (c & 4) ? mx.z : mn.z, 1.0f)));
        };
        const auto mesh = [&](const gws::renderer::gpu::Mesh* m, const glm::mat4& at = glm::mat4(1.0f)) {
            if (m) box(m->bounding_box().min, m->bounding_box().max, at);
        };
        for (const Part& p : k.parts) mesh(p.mesh, p.local);
        for (int v = 0; v < kShapeVariants && (k.rock || k.bush); ++v)
            for (const TreeMeshes& t : k.rock ? rocks_[v] : bushes_[v]) { mesh(t.bark.get()); mesh(t.leaves.get()); }
        if (l.kind == schizo::scene::FoliageKind::Grass) { mesh(clump_.get()); mesh(clump_far_.get()); }
        if (k.tree_set >= 0) {
            const TreeSet& set = *tree_sets_[static_cast<size_t>(k.tree_set)];
            for (const auto& v : set.classic)
                for (const TreeMeshes& t : v) { mesh(t.bark.get()); mesh(t.leaves.get()); }
            for (int v = 0; v < kGpuTreeVariants && set.built; ++v) box(set.gpu.lo[v], set.gpu.hi[v], glm::mat4(1.0f));
        }
        if (k.model)
            for (const auto& item : k.model->draw_items) mesh(item.mesh, item.model);
        if (hi.x < lo.x) { lo = glm::vec3(-1.0f, 0.0f, -1.0f); hi = glm::vec3(1.0f); around = 1.5f; }
        const float wide = std::max(0.2f, l.width * (1.0f + std::clamp(l.width_jitter, 0.0f, 0.9f)));
        if (l.lean > 0.0f || l.align_to_slope) {   // it may stand in any direction
            const float all = std::sqrt(around * wide * around * wide + std::max(lo.y * lo.y, hi.y * hi.y));
            k.side = k.down = k.up = all;
        } else {
            k.side = around * wide;
            k.down = std::max(0.0f, -lo.y);
            k.up = std::max(0.0f, hi.y);
        }
        k.side += 0.1f;   // and the wind bends it
    }

    /// Sees to it that the plants around the camera (local: `eye`, looking along `ahead`) are being
    /// placed, on threads beside the picture, and takes those that are done.
    void find_plants(const std::shared_ptr<schizo::scene::FoliageComponent>& of, const schizo::scene::TerrainComponent& tc, const glm::vec3& eye, const glm::vec3& ahead) {
        using namespace schizo::scene;
        FoliageComponent& fc = *of;
        const auto on_all_cores = [](std::size_t n, const std::function<void(std::size_t)>& one) {
            auto& jobs = gws::jobs::JobSystem::instance();
            if (n > 1 && jobs.initialized()) jobs.parallel_for(0, n, [&one](std::size_t i) { one(i); }, 1);
            else for (std::size_t i = 0; i < n; ++i) one(i);
        };
        at_once_ = ::gws::live::on(::gws::live::LoadAtOnce);
        if (at_once_) {      // the old way: all of them, now
            fc.ForgetRegions();
            fc.Scatter(tc, on_all_cores);
            return;
        }
        GWS_PROFILE_ZONE("foliage.regions");
        fc.ForgetScatter();
        FoliageRegions& regions = foliage_regions(fc);
        regions.look(fc, tc, on_all_cores);
        regions.want(eye, ahead, distance_scale);
        const unsigned threads = gws::tasks::background_threads();
        placer_.start(threads);
        // A job needs a copy of its ground, which is made here: only as many as there is time for,
        // and no more than keep the threads busy, so that they follow the camera.
        const auto t0 = std::chrono::steady_clock::now();
        while (placing_ < threads * 2u) {
            const std::shared_ptr<FoliageRegions::Job> job = regions.next(tc);
            if (!job) break;
            ++placing_;
            placer_.submit("Placing plants", [job](gws::tasks::TaskContext& task) {
                gws::tasks::give_way();
                GWS_PROFILE_ZONE("foliage.place_region");
                job->run([&task] { return task.cancelled(); });
            }, [this, job, for_these = regions.weak_from_this(), whose = std::weak_ptr<FoliageComponent>(of)](const gws::tasks::TaskInfo&) {
                --placing_;
                const auto there = for_these.lock();
                const auto component = whose.lock();
                if (there && component) there->put(*component, *job);
            });
            if (!gws::tasks::TaskRunner::waits_for_all() && std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(1)) break;
        }
        loading_near_ = loading_near_ || regions.missing_near();
        loading_ = loading_ || regions.missing();
    }

    /// What there is of a layer's plants: the regions, or all of them in one.
    void pieces_of(schizo::scene::FoliageComponent& fc, size_t layer) {
        using namespace schizo::scene;
        pieces_.clear();
        if (!at_once_) {
            foliage_regions(fc).each(layer, [&](const FoliageScatter& s, uint64_t version) { pieces_.push_back({&s, version}); });
        } else if (const auto& all = fc.Placed(); layer < all.size()) {
            pieces_.push_back({&all[layer], fc.ScatterVersion()});
        }
    }

    /// Whether nothing of these plants shows, nor a shadow one of them throws.
    bool hidden(const schizo::scene::FoliageLayer& l, const Look& k, const schizo::scene::FoliageScatter& sc,
                const schizo::scene::FoliageScatter::Node& n, const glm::vec3& origin, const glm::vec3& eye) const {
        if (!hiding.earlier) return false;
        const float     side = k.side * sc.top, around = side - sc.reach;
        const glm::vec3 mn = n.min + origin - glm::vec3(around, k.down * sc.top + 0.05f, around);
        const glm::vec3 mx = n.max + origin + glm::vec3(around, (k.up - 1.0f) * sc.top + 0.05f, around);
        if (!hiding.earlier->hides(mn, mx)) return false;
        const glm::vec3 d = glm::clamp(eye, mn, mx) - eye;
        const float     dist2 = glm::dot(d, d);
        if (!k.on_card && dist2 < 60.0f * 60.0f) return false;   // rays find these: a mirror may show one that is behind something
        const glm::vec3& light = hiding.light;
        if (!l.casts_shadow || light == glm::vec3(0.0f)) return true;
        if (k.on_card && hiding.shadow_reach.x > 0.0f) {   // a small one's is not drawn further off
            const float size = std::sqrt(side * side + (k.down + k.up) * (k.down + k.up) * sc.top * sc.top);
            const float until = std::max(hiding.shadow_reach.y, size * hiding.shadow_reach.x);
            if (dist2 > until * until) return true;
        }
        // Down to the ground, and thirty metres further into a valley or a street.
        const glm::vec3 way = light * std::min((mx.y - mn.y + 30.0f) / std::max(-light.y, 0.05f), 500.0f);
        return hiding.earlier->hides(glm::min(mn, mn + way), glm::max(mx, mx + way));
    }

    uint32_t gpu_bucket(const gws::renderer::gpu::Mesh* mesh, const Material* mat, const glm::mat4& local) {
        const bool plain = local == glm::mat4(1.0f);
        const auto key = std::make_pair(static_cast<const void*>(mesh), static_cast<const void*>(mat));
        if (plain) {
            auto it = gpu_buckets_.find(key);
            if (it != gpu_buckets_.end()) return it->second;
        }
        GpuInstances::Bucket b;
        b.mesh = mesh;
        b.material = mat;
        b.local = local;
        b.double_sided = mesh->is_double_sided();
        const uint32_t i = gpu_->add_bucket(b);
        if (plain) gpu_buckets_[key] = i;
        return i;
    }

    /// A bucket drawing `mesh` once per placement: `repeat` of them from the
    /// instance's first placement + `offset`. Shared by every tree variant.
    uint32_t gpu_part_bucket(const gws::renderer::gpu::Mesh* mesh, const Material* mat, uint32_t repeat, uint32_t offset,
                             bool voxel = false) {
        const auto key = std::make_tuple(static_cast<const void*>(mesh), static_cast<const void*>(mat), offset);
        auto it = gpu_part_buckets_.find(key);
        if (it != gpu_part_buckets_.end()) return it->second;
        GpuInstances::Bucket b;
        b.mesh = mesh;
        b.material = mat;
        b.double_sided = mesh->is_double_sided();
        b.repeat = repeat;
        b.placement_offset = offset;
        b.voxel = voxel;
        const uint32_t i = gpu_->add_bucket(b);
        gpu_part_buckets_[key] = i;
        return i;
    }

    /// Tells the card what a layer's plants look like: a prototype for each variant. False
    /// when it can't: the layer is then drawn as draw items.
    bool gpu_layer(const schizo::scene::FoliageLayer& l, Look& k) {
        using namespace schizo::scene;
        using gws::renderer::gpu::Mesh;
        const std::vector<Part>& parts = k.parts;
        const int  tree_kind = k.tree_kind, tree_set = k.tree_set;
        const bool rock = k.rock, bush = k.bush;
        Material*  leaf_mat = k.leaf_mat;
        Material*  bark_mat = k.bark_mat;
        Material*  rock_mat = k.rock_mat;
        Material*  voxel_mat = k.voxel_mat;
        Material* const* grass_mat = k.grass_mat;
        const bool grass = l.kind == FoliageKind::Grass;
        const bool ok = rock ? rock_mat != nullptr
                      : bush ? (leaf_mat && bark_mat)
                      : tree_kind >= 0 ? (leaf_mat && bark_mat)
                      : grass ? (grass_mat[0] && grass_mat[1] && grass_mat[2] && clump_ && clump_far_)
                      : false;
        if (!ok) return false;
        if (k.waiting) {      // their places, so the other layers keep theirs, and what is on the card of them
            for (int v = 0; v < kGpuTreeVariants; ++v) {
                const uint32_t id = gpu_->add_prototype({});
                if (v == 0) k.first_proto = id;
            }
            k.variants = kGpuTreeVariants;
            return true;
        }
        const bool  cs = l.casts_shadow;
        const float inf = 1e30f;
        const float big_until = 20.0f * l.size;   // distance / scale below it: l.size * scale > 0.05 * distance
        const int   variants = rock || bush ? kShapeVariants : tree_kind >= 0 ? kGpuTreeVariants : 3;
        uint32_t first_proto = UINT32_MAX;
        for (int v = 0; v < variants; ++v) {
            GpuInstances::Prototype p;
            p.draw_distance = l.draw_distance * distance_scale;
            p.thin_from = 0.6f;
            glm::vec3 lo(1e30f), hi(-1e30f);
            auto lod = [&](float until_f, float until_s, std::initializer_list<std::tuple<const Mesh*, const Material*, bool>> d,
                           const glm::mat4& local = glm::mat4(1.0f)) {
                GpuInstances::Lod L;
                L.until_fraction = until_f;
                L.until_per_scale = until_s;
                for (const auto& [mesh, mat, shadow] : d) {
                    if (!mesh || !mat) continue;
                    L.draws.push_back({gpu_bucket(mesh, mat, local), shadow});
                    const auto& bb = mesh->bounding_box();
                    for (int c = 0; c < 8; ++c) {
                        const glm::vec3 q((c & 1) ? bb.max.x : bb.min.x, (c & 2) ? bb.max.y : bb.min.y, (c & 4) ? bb.max.z : bb.min.z);
                        const glm::vec3 w = glm::vec3(local * glm::vec4(q, 1.0f));
                        lo = glm::min(lo, w);
                        hi = glm::max(hi, w);
                    }
                }
                p.lods.push_back(std::move(L));
            };
            if (rock) {
                lod(inf, big_until, {{rocks_[v][0].bark.get(), rock_mat, cs}});
                lod(inf, inf, {{rocks_[v][1].bark.get(), rock_mat, cs}});
            } else if (bush) {
                lod(inf, big_until, {{bushes_[v][0].bark.get(), bark_mat, cs}, {bushes_[v][0].leaves.get(), leaf_mat, cs}});
                lod(inf, inf, {{bushes_[v][1].leaves.get(), leaf_mat, cs}});
            } else if (tree_kind >= 0) {
                // Near and middle: the variant's wood, then every shared part,
                // one draw each, repeated over the variant's placements.
                const GpuTreeKind& g = tree_sets_[tree_set]->gpu;
                // Voxels from where a level-0 voxel is voxel_switch_px across, at
                // 1080 lines over 45 degrees (the default camera). The cull compares
                // distance / instance scale, and a tree is l.size world units tall at
                // scale 1, so the voxel's local size is scaled by l.size (0.9.17: it
                // was not, and voxels took over l.size times too near, blocky).
                const bool voxels = voxel_mat && voxel_cube_ && g.vox_levels > 0;
                const float kPxPerRadian = 1080.0f / 0.7854f * std::max(l.size, 1e-3f);
                const float vox_from = voxels ? g.vox_size[0] * kPxPerRadian / std::max(voxel_switch_px, 0.25f) *
                                                    std::max(voxel_start_scale, 1.0f) : inf;
                if (static std::set<std::string> told; told.insert(l.name).second)
                    spdlog::info("[foliage] layer '{}': near detail to {:.0f} m, middle to {:.0f} m, voxels from {:.0f} m, draw distance {:.0f} m (at scale 1)",
                                 l.name, std::min({kTreeNear * p.draw_distance, vox_from, kPxPerRadian / std::max(near_detail_px, 1.0f)}), std::min(kTreeMiddle * p.draw_distance, vox_from),
                                 vox_from, p.draw_distance);
                for (int det = 0; det < 2; ++det) {
                    lod(det == 0 ? kTreeNear : kTreeMiddle,
                        det == 0 ? std::min(vox_from, kPxPerRadian / std::max(near_detail_px, 1.0f)) : vox_from, {{g.wood[v][det].get(), bark_mat, cs}});
                    GpuInstances::Lod& L = p.lods.back();
                    // The shadow map takes the middle parts at every distance:
                    // half the placements, and a shadow can't tell.
                    using V = GpuInstances::Lod;
                    auto parts_of = [&](int d, uint8_t views) {
                        for (size_t k = 0; k < g.parts[d].size(); ++k) {
                            if (!g.count[d][k]) continue;
                            const TreeMeshes& pm = g.parts[d][k];
                            if (pm.bark) L.draws.push_back({gpu_part_bucket(pm.bark.get(), bark_mat, g.count[d][k], g.offset[d][k]), views});
                            if (pm.leaves) L.draws.push_back({gpu_part_bucket(pm.leaves.get(), leaf_mat, g.count[d][k], g.offset[d][k]), views});
                        }
                    };
                    if (det == 0) {
                        parts_of(0, V::kCameraOnly);
                        if (cs) parts_of(1, V::kShadowOnly);
                    } else {
                        parts_of(1, cs ? V::kBoth : V::kCameraOnly);
                    }
                }
                lo = glm::min(lo, g.lo[v]);
                hi = glm::max(hi, g.hi[v]);
                if (voxels) {
                    // Far: the bricks of the level whose voxels are about a pixel.
                    // Their shadow is the simple crown (kShadowOnly): walking bricks
                    // in every cascade cost 12x the crown's shadow time at 5x density.
                    std::vector<std::pair<uint32_t, uint8_t>> crown_shadow;
                    if (cs)
                        for (const Part& part : parts) {
                            if (part.detail) continue;
                            lod(inf, inf, {{part.mesh, part.material, true}}, part.local);
                            for (auto e : p.lods.back().draws) { e.second = GpuInstances::Lod::kShadowOnly; crown_shadow.push_back(e); }
                            p.lods.pop_back();
                        }
                    // The stem stays a mesh (0.9.17): a trunk is thinner than its voxels,
                    // and as voxels it broke into dots. The middle wood is a few
                    // hundred triangles; the bricks skip bark voxels.
                    std::vector<std::pair<uint32_t, uint8_t>> stem;
                    if (g.wood[v][1]) {
                        lod(inf, inf, {{g.wood[v][1].get(), bark_mat, false}});
                        for (auto e : p.lods.back().draws) { e.second = GpuInstances::Lod::kCameraOnly; stem.push_back(e); }
                        p.lods.pop_back();
                    }
                    for (uint32_t L = 0; L < g.vox_levels; ++L) {
                        GpuInstances::Lod V;
                        V.until_per_scale = L + 1 < g.vox_levels ? g.vox_size[L + 1] * kPxPerRadian / std::max(voxel_switch_px, 0.25f) : inf;
                        if (V.until_per_scale <= vox_from) continue;   // finer than a pixel where voxels start
                        if (g.vox_count[L])
                            V.draws.push_back({gpu_part_bucket(voxel_cube_.get(), voxel_mat, g.vox_count[L], g.vox_offset[L], true),
                                               GpuInstances::Lod::kCameraOnly});
                        for (const auto& e : stem) V.draws.push_back(e);
                        for (const auto& e : crown_shadow) V.draws.push_back(e);
                        p.lods.push_back(std::move(V));
                    }
                } else {
                // Far: the simple crown (a trunk only where detail shows, never this far).
                GpuInstances::Lod crown;
                for (const Part& part : parts) {
                    if (part.detail) continue;
                    lod(inf, inf, {{part.mesh, part.material, cs}}, part.local);
                    for (auto& e : p.lods.back().draws) crown.draws.push_back(e);
                    p.lods.pop_back();
                }
                p.lods.push_back(std::move(crown));
                }
            } else {
                lod(0.3f, inf, {{clump_.get(), grass_mat[v], cs}});
                lod(0.45f, inf, {{clump_.get(), grass_mat[v], false}});
                lod(inf, inf, {{clump_far_.get(), grass_mat[v], false}});
            }
            if (hi.x < lo.x) { lo = glm::vec3(-0.5f); hi = glm::vec3(0.5f); }
            p.sphere = glm::vec4((lo + hi) * 0.5f, glm::length(hi - lo) * 0.5f);
            p.half_extents = glm::vec4((hi - lo) * 0.5f, 0.0f);
            const uint32_t id = gpu_->add_prototype(p);
            if (first_proto == UINT32_MAX) first_proto = id;
        }

        k.first_proto = first_proto;
        k.variants = variants;
        return true;
    }

    /// The stretches of a layer that `keep` leaves, each resident on the card until its
    /// scatter, place or prototypes change.
    template <class Keep>
    void to_card(const Look& k, const schizo::scene::FoliageScatter& sc, uint64_t plants,
                 const glm::mat4& world, const Keep& keep) {
        using namespace schizo::scene;
        const bool grass = !k.rock && !k.bush && k.tree_kind < 0;
        uint64_t version = plants * 0x9E3779B97F4A7C15ull ^ (static_cast<uint64_t>(k.first_proto) << 32);
        version ^= static_cast<uint64_t>(k.tree_set + 2) * 0xD6E8FEB86659FD93ull;   // its tree set's placements
        {
            const float* w = &world[0][0];
            for (int i = 0; i < 16; ++i) {
                uint32_t u;
                std::memcpy(&u, &w[i], 4);
                version = (version ^ u) * 0x100000001B3ull;
            }
        }
        sc.each(keep, [&](const FoliageScatter::Node& n) {
            if (!gpu_->use(&n, version)) {
                upload_.clear();
                upload_.reserve(n.plants);
                for (uint32_t i = n.first; i < n.first + n.count; ++i)
                    for (const FoliageInstance& in : sc.cells[sc.full[i]].items) {
                        const float ay = std::fabs(in.yaw);
                        const uint32_t v = grass ? static_cast<uint32_t>(ay * 7919.0f) % 3u
                                                 : static_cast<uint32_t>(static_cast<int>(std::fmod(ay * 53.17f, 1.0f) * k.variants) % k.variants);
                        upload_.push_back(gws::renderer::gpu::GpuInstance::make(world * in.local, k.first_proto + v,
                                                                          std::fmod(ay * 97.13f, 1.0f), in.scale,
                                                                          k.tree_kind >= 0 ? tree_sets_[k.tree_set]->gpu.first_placement[v] : 0u));
                    }
                if (!gpu_->add(&n, version, upload_.data(), static_cast<uint32_t>(upload_.size()))) return;
            }
            stats_.cells_seen += n.count;
            stats_.instances += n.plants;
        });
    }

    /// A unit primitive (radius 0.5, height 1, centred) placed so it spans
    /// heights `y0`..`y1` of the 1-tall frame with the given width.
    static glm::mat4 place(float y0, float y1, float width_x, float width_z) {
        glm::mat4 m = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, (y0 + y1) * 0.5f, 0.0f));
        return glm::scale(m, glm::vec3(width_x, y1 - y0, width_z));
    }

    template <class Make>
    std::vector<Part> parts_of(const schizo::scene::FoliageLayer& l, const PrimitiveMeshCache& prims, const Make& make) {
        using schizo::scene::FoliageKind;
        auto mat = [&](const glm::vec3& c, float rough, float reflectance = 0.25f) {
            gws::assets::MaterialDesc d;
            d.name = "foliage";
            d.base_color = glm::vec4(c, 1.0f);
            d.roughness = rough;
            d.reflectance = reflectance;   // crowns, needles, blades: cards, mostly occluded (see the leaves above)
            return make(d);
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
    static constexpr int   kTreeVariants = schizo::scene::GrownTrees::kWhole;
    static constexpr float kTreeNear = 0.40f, kTreeMiddle = 0.90f;
    struct TreeMeshes { std::unique_ptr<gws::renderer::gpu::Mesh> bark, leaves; };
    // Rocks and bushes (0.9.4): [variant][near, far]; a rock's body is in `bark`.
    static constexpr int kShapeVariants = 4;
    TreeMeshes rocks_[kShapeVariants][2], bushes_[kShapeVariants][2];
    struct Seen { float dist2; uint32_t at; const schizo::scene::FoliageCell* cell; };
    std::vector<Seen>                         visible_;   // cells of one layer
    std::vector<std::pair<const schizo::scene::FoliageScatter*, uint64_t>> pieces_;   // of one layer, each with its version
    gws::renderer::gpu::GpuInstances*         gpu_ = nullptr;
    std::map<std::pair<const void*, const void*>, uint32_t> gpu_buckets_;   // (mesh, material) -> bucket
    std::vector<gws::renderer::gpu::GpuInstance> upload_;
    // GPU-path trees: [kind] shared parts per detail, wood per variant.
    struct GpuTreeKind {
        std::vector<TreeMeshes>  parts[2];
        std::vector<glm::vec3>   part_lo[2], part_hi[2];
        std::vector<uint32_t>    count[2], offset[2];          // per part: placements, start in a variant's list
        std::unique_ptr<gws::renderer::gpu::Mesh> wood[kGpuTreeVariants][2];
        uint32_t                 first_placement[kGpuTreeVariants] = {};
        glm::vec3                lo[kGpuTreeVariants], hi[kGpuTreeVariants];
        // Voxel bricks (0.9.15), per level: placements per variant (padded),
        // their start in a variant's list, the voxel size (largest variant's).
        uint32_t                 vox_levels = 0;
        uint32_t                 vox_count[kVoxelLevels] = {}, vox_offset[kVoxelLevels] = {};
        float                    vox_size[kVoxelLevels] = {};
    };
    // A kind grown in one shape (0.9.19): sets 0 and 1 are the conifer's and the
    // broadleaf's own; layers with another crown get theirs when first drawn.
    struct TreeSet {
        int                        kind = 0;
        schizo::scene::TreeShape   shape;
        uint32_t                   key = 0;
        bool                       asked = false;   // grow(): the first time a layer wants it
        bool                       built = false;   // ... and there
        TreeMeshes                 classic[kTreeVariants][2];   // [variant][near, middle]
        GpuTreeKind                gpu;
    };
    /// How far the lists of all sets go.
    struct Ends { uint32_t placements = 0, bones = 0, records = 2; };
    /// Trees that are being grown, off the main thread.
    struct Growing {
        schizo::scene::GrownTrees grown;
        TreeMeshes                classic[kTreeVariants][2];
        std::vector<TreeMeshes>   parts[2];
        GpuTreeKind               gpu;
        Ends                      from;             // where its own part of the lists begins
        struct {
            std::vector<glm::mat4> placements;
            std::vector<glm::vec4> place_data, bones;
            std::vector<uint32_t>  records;
        } add;
        double                    ms = 0.0;
        gws::renderer::gpu::UploadBatch batch;      // (after the meshes: gone before them)

        explicit Growing(gws::renderer::gpu::VulkanDevice* device) : batch(device) {}
        void grow(int kind, const schizo::scene::TreeShape& shape, const schizo::scene::TreeFiles& files,
                  gws::renderer::gpu::VulkanDevice* device, const std::function<bool()>& stopped) {
            GWS_PROFILE_ZONE("foliage.grow_tree_shape");
            const auto t0 = std::chrono::steady_clock::now();
            grown = schizo::scene::grow_trees(kind, shape, files, [&](std::size_t n, const std::function<void(std::size_t)>& one) {
                gws::tasks::background_for(n, one, stopped);
            }, stopped);
            if (stopped()) return;
            const auto both = [&](const schizo::scene::TreeMeshData& m) {
                TreeMeshes t;
                t.bark = upload_tree_mesh(device, m.bark_vertices, m.bark_indices, 3.0f, nullptr, &batch);
                t.leaves = upload_tree_mesh(device, m.leaf_vertices, m.leaf_indices, 4.0f, nullptr, &batch);
                if (t.leaves) t.leaves->set_double_sided(true);
                return t;
            };
            for (int v = 0; v < kTreeVariants; ++v)
                for (int d = 0; d < 2; ++d) classic[v][d] = both(grown.whole[v][d]);
            for (int d = 0; d < 2; ++d)
                for (const schizo::scene::TreeMeshData& m : grown.parts[d]) parts[d].push_back(both(m));
            ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        }
    };
    /// New meshes to the card, with this frame's commands.
    void upload(VkCommandBuffer cmd) {
        ++frame_;
        while (!staged_.empty() && staged_.front().first + 8 < frame_) staged_.pop_front();   // (two frames can be in the making)
        for (const auto& job : uploads_) {
            if (cmd) staged_.push_back({frame_, job->batch.record(cmd)});
            else     job->batch.flush();
        }
        uploads_.clear();
    }
    static constexpr size_t kMaxTreeSets = 32;
    std::vector<std::unique_ptr<TreeSet>> tree_sets_;
    bool tree_set_cap_warned_ = false;
    gws::renderer::gpu::VulkanDevice* device_ = nullptr;
    std::vector<glm::mat4> tree_placements_;
    std::vector<glm::vec4> tree_place_data_;   // per placement {bone (uint bits), has bone, -, -}
    std::vector<glm::vec4> tree_bones_;
    std::vector<uint32_t>  voxel_records_;     // the bricks' records (GpuInstances::set_voxel_records)
    std::unique_ptr<gws::renderer::gpu::Mesh> voxel_cube_;        // every variant's bones, 3 vec4 each (GpuInstances::set_bones)
    uint64_t tree_placements_version_ = 0;
    Ends     tree_ends_;                       // the grower's: it grows one set after the other
    std::map<std::tuple<const void*, const void*, uint32_t>, uint32_t> gpu_part_buckets_;
    std::vector<Layer> layers_, found_;   // of the last frame that changed any; of this one
    Setting            setting_;
    bool               complete_ = false;  // every material could be made
    Stats stats_;
    std::vector<std::shared_ptr<Growing>> uploads_;      // there, but not on the card yet
    std::deque<std::pair<uint64_t, gws::renderer::gpu::UploadBatch::Memory>> staged_;   // what the card may still read; since which frame
    uint64_t   frame_ = 0;
    size_t     growing_ = 0;
    size_t     placing_ = 0;             // jobs that are out
    bool       at_once_ = false;         // LoadAtOnce, in this frame
    bool       loading_near_ = false, loading_ = false;
    gws::tasks::TaskRunner placer_;
    gws::tasks::TaskRunner grower_;      // last: their threads end before anything they use
};

}  // namespace schizo::editor
