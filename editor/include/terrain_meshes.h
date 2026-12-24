#pragma once

// ============================================================================
// The meshes of a terrain's ground, made again where it has changed.
// ============================================================================

#include "jobs/job_system.h"
#include "primitive_meshes.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "terrain_component.h"
#include "vulkan/vulkan_scene_mesh.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>
#include <spdlog/spdlog.h>

namespace schizo::editor {

/// Cells per side of one terrain CHUNK. Terrains are meshed as a grid of
/// chunk meshes so a sculpt edit only rebuilds the chunks it touched — the
/// key to scaling terrains up (a 1024² terrain is 256 chunks; a brush stroke
/// touches a handful). Also gives per-chunk frustum culling for free.
inline constexpr int kTerrainChunkCells = 64;

/// Build ONE chunk of a terrain heightmap as a GPU mesh. The chunk covers
/// cells [cx0, cx0+cells) x [cz0, cz0+cells); vertices are world-local to the
/// terrain entity (same space as the old full-terrain mesh). Cells flagged as
/// HOLES are skipped (carved out of the surface — caves go through here).
/// Returns nullptr when every cell in the chunk is a hole.
/// The FARTHEST a chunk's next coarser tier may switch in, in multiples of its own
/// world size: 3.0 (0.9.5; was 2.0) means a 128 m chunk drops to half density at
/// 384 m at the latest, quarter at 768 m. Since 0.9.38 this is only the cap: each
/// tier switches in where its measured error on screen falls under half a pixel
/// (primitive_lod's bound: 1440 px tall, 45 degree FOV), counted from the chunk's
/// nearest point -- so a flat or gentle chunk goes coarse much sooner, and a rough
/// one keeps exactly the distances it had. The rule used to be distance alone:
/// from 170 m up with Detail distance x2.5, 1.19 M of the shadow pass's 1.25 M
/// triangles were terrain at full density, flat ground included. The player's
/// detail distance still scales both (Mesh::set_lod_distance_scale); the skirts
/// hide the seams.
inline constexpr float kTerrainLodDistanceFactor = 3.0f;

/// Most LOD tiers a chunk may have, counting full density as tier 0. Four tiers
/// takes a 64-cell chunk down to 8 cells a side, which is already 64x fewer
/// triangles; past that the saving is rounding error and the popping is not.
inline constexpr int kTerrainMaxLods = 4;

/// Build ONE chunk of a terrain heightmap as a GPU mesh, with LOD tiers.
///
/// WHY TIERS COST ALMOST NOTHING HERE. A `MeshLod` is an index RANGE into the
/// mesh's shared buffers, and a terrain chunk is a regular grid — so a
/// half-density tier is just an index list that visits every second vertex of
/// the SAME vertex buffer. No decimation, no meshoptimizer, no extra vertices:
/// coarser tiers add index data only. That is why terrain LOD is cheap here and
/// would not be for an arbitrary mesh.
///
/// Terrain previously had exactly one tier, so a chunk four kilometres away drew
/// all 8192 of its triangles. `Mesh::select_lod` and the shadow pass's
/// `base_lod + 1` were both already implemented and simply had nothing to pick
/// from.
///
/// CRACKS, AND WHY SKIRTS. Neighbouring chunks at different tiers disagree along
/// their shared edge, leaving pinholes you can see the sky through. The two
/// standard fixes are stitching the coarse edge (index gymnastics at every
/// boundary, times four neighbours, times every tier combination) and skirts —
/// a vertical apron hanging under the chunk rim, which covers any gap without
/// knowing anything about the neighbour. Skirts win here on simplicity alone:
/// the apron is hidden by the terrain itself from every angle that matters.
///
/// The apron drops by the chunk's own height range, so it cannot be shorter than
/// the worst disagreement possible within the chunk.
///
/// Cells flagged as HOLES are skipped; at a coarse tier a merged quad is skipped
/// if ANY cell it covers is a hole, so caves never seal over with distance.
/// Returns nullptr when every cell in the chunk is a hole.
/// One chunk's geometry, built on the CPU (any thread: it only reads the
/// terrain) -- uploaded by upload_terrain_chunk on the render thread.
struct TerrainChunkGeometry {
    std::vector<gws::renderer::gpu::SceneVertex> verts;
    std::vector<uint32_t>                        idx;
    std::vector<gws::renderer::gpu::MeshLod>     lods;   // empty: every cell a hole
};

inline TerrainChunkGeometry build_terrain_chunk_geometry(
    const schizo::scene::TerrainComponent* tc, int cx0, int cz0, int cells)
{
    using namespace gws::renderer::gpu;
    TerrainChunkGeometry out;
    const int   res   = tc->GetResolution();
    const float half  = tc->GetSize() * 0.5f;
    const float cell  = tc->CellSize();
    const float scale = tc->GetHeightScale();
    const int   cx1   = std::min(cx0 + cells, res);   // exclusive cell bounds
    const int   cz1   = std::min(cz0 + cells, res);
    const int   ncx   = cx1 - cx0;                    // cells in this chunk (x)
    const int   ncz   = cz1 - cz0;
    const int   nx    = ncx + 1;                      // verts per side (x)
    const int   nz    = ncz + 1;
    if (ncx <= 0 || ncz <= 0) return out;

    // ---- Grid vertices (shared by every tier) ------------------------------
    std::vector<SceneVertex>& verts = out.verts;
    // Room for the skirts too, and for every tier's indices (each a quarter of
    // the one before, plus its skirt): no regrowing copies of either.
    verts.reserve(static_cast<size_t>(nx) * nz + 2u * static_cast<size_t>(nx + nz));
    verts.resize(static_cast<size_t>(nx) * nz);
    out.idx.reserve(static_cast<size_t>(ncx) * ncz * 6u * 4u / 3u + 48u * static_cast<size_t>(ncx + ncz));
    float h_min = 1e30f, h_max = -1e30f;
    for (int z = 0; z < nz; ++z) {
        for (int x = 0; x < nx; ++x) {
            const int gx = cx0 + x, gz = cz0 + z;     // global grid coords
            const float hl = tc->HeightAt(gx - 1, gz) * scale;
            const float hr = tc->HeightAt(gx + 1, gz) * scale;
            const float hd = tc->HeightAt(gx, gz - 1) * scale;
            const float hu = tc->HeightAt(gx, gz + 1) * scale;
            const float h  = tc->HeightAt(gx, gz) * scale;
            h_min = std::min(h_min, h);
            h_max = std::max(h_max, h);
            SceneVertex v{};
            v.position = glm::vec3(-half + gx * cell, h, -half + gz * cell);
            v.normal   = glm::normalize(glm::vec3(hl - hr, 2.0f * cell, hd - hu));
            v.uv       = glm::vec2(static_cast<float>(gx) / res,
                                   static_cast<float>(gz) / res);
            v.tangent  = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
            verts[static_cast<size_t>(z) * nx + x] = v;
        }
    }

    auto grid_at = [nx](int x, int z) -> uint32_t {
        return static_cast<uint32_t>(z) * nx + x;
    };
    auto cell_is_hole = [&](int lx, int lz) {
        return tc->HasHole(cx0 + lx, cz0 + lz);
    };

    // ---- Skirt vertices: one dropped copy per PERIMETER grid vertex --------
    // Indexed by the same (x,z), so a coarse tier that visits every s-th rim
    // vertex automatically visits every s-th skirt vertex.
    const float skirt_drop = (h_max - h_min) + cell;
    std::unordered_map<uint32_t, uint32_t> skirt_of;   // grid index -> skirt index
    auto skirt_for = [&](int x, int z) -> uint32_t {
        const uint32_t g = grid_at(x, z);
        auto it = skirt_of.find(g);
        if (it != skirt_of.end()) return it->second;
        SceneVertex v = verts[g];
        v.position.y -= skirt_drop;
        verts.push_back(v);
        const uint32_t s_idx = static_cast<uint32_t>(verts.size() - 1);
        skirt_of.emplace(g, s_idx);
        return s_idx;
    };

    // ---- Tiers -------------------------------------------------------------
    std::vector<uint32_t>& idx = out.idx;
    std::vector<MeshLod>   lods;
    const float chunk_world = static_cast<float>(std::max(ncx, ncz)) * cell;
    // Half the chunk box's diagonal, its height range included (thresholds are
    // measured from the box's centre).
    const float chunk_radius = 0.5f * std::sqrt(static_cast<float>(ncx * ncx + ncz * ncz) * cell * cell +
                                                (h_max - h_min) * (h_max - h_min));
    bool has_hole = false;
    for (int z = 0; z < ncz && !has_hole; ++z)
        for (int x = 0; x < ncx && !has_hole; ++x)
            if (cell_is_hole(x, z)) has_hole = true;

    for (int lod = 0; lod < kTerrainMaxLods; ++lod) {
        const int step = 1 << lod;
        // Only emit a tier that divides the chunk evenly. Edge chunks can be an
        // awkward size (a 650-cell terrain ends in a 10-cell chunk), and a
        // partial quad at the rim would leave a real gap rather than a seam a
        // skirt can hide.
        if (step > 1 && (ncx % step != 0 || ncz % step != 0)) break;
        if (ncx / step < 1 || ncz / step < 1) break;

        const uint32_t first_index = static_cast<uint32_t>(idx.size());
        // The tier's error: the farthest any full-density vertex lies from this
        // tier's surface (on the triangle it is drawn with, the same diagonal).
        // Tier vertices are full-density vertices, so checking those is exact up
        // to where the two meshes' edges cross.
        float tier_err = 0.0f;

        for (int z = 0; z < ncz; z += step) {
            for (int x = 0; x < ncx; x += step) {
                // A merged quad is skipped if ANY cell under it is carved.
                bool holed = false;
                for (int dz = 0; dz < step && !holed; ++dz)
                    for (int dx = 0; dx < step && !holed; ++dx)
                        if (cell_is_hole(x + dx, z + dz)) holed = true;
                if (holed) continue;

                const uint32_t i0 = grid_at(x,        z);
                const uint32_t i1 = grid_at(x + step, z);
                const uint32_t i2 = grid_at(x,        z + step);
                const uint32_t i3 = grid_at(x + step, z + step);
                // CCW from +Y (same winding convention as gen_plane). Split
                // along the diagonal whose ends differ least in height (0.9.26):
                // one fixed diagonal made a steep bank running the other way
                // a row of alternating facets -- a sawtooth wall, and a
                // stepped line where a flat water surface cut through it.
                const float d03 = std::abs(verts[i0].position.y - verts[i3].position.y);
                const float d12 = std::abs(verts[i1].position.y - verts[i2].position.y);
                if (d12 < d03) idx.insert(idx.end(), {i0, i2, i1, i1, i2, i3});
                else           idx.insert(idx.end(), {i0, i3, i1, i0, i2, i3});
                if (step > 1) {
                    const float h0 = verts[i0].position.y, h1 = verts[i1].position.y;
                    const float h2 = verts[i2].position.y, h3 = verts[i3].position.y;
                    const float inv = 1.0f / static_cast<float>(step);
                    for (int dz = 0; dz <= step; ++dz)
                        for (int dx = 0; dx <= step; ++dx) {
                            const float u = dx * inv, v = dz * inv;   // u along x (i0->i1), v along z (i0->i2)
                            float h;
                            if (d12 < d03)   // triangles i0 i2 i1 (u + v <= 1) and i1 i2 i3
                                h = (u + v <= 1.0f) ? h0 + u * (h1 - h0) + v * (h2 - h0)
                                                    : h3 + (1.0f - u) * (h2 - h3) + (1.0f - v) * (h1 - h3);
                            else             // triangles i0 i3 i1 (u >= v) and i0 i2 i3
                                h = (u >= v) ? h0 + u * (h1 - h0) + v * (h3 - h1)
                                             : h0 + v * (h2 - h0) + u * (h3 - h2);
                            tier_err = std::max(tier_err, std::abs(h - verts[grid_at(x + dx, z + dz)].position.y));
                        }
                }
            }
        }

        // Skirt ring for this tier. Each rim segment becomes a quad joining two
        // rim vertices to their dropped copies. Winding matches the surface so
        // the same back-face culling decision applies.
        auto skirt_edge = [&](int ax, int az, int bx, int bz) {
            const uint32_t a  = grid_at(ax, az);
            const uint32_t b  = grid_at(bx, bz);
            const uint32_t as = skirt_for(ax, az);
            const uint32_t bs = skirt_for(bx, bz);
            idx.insert(idx.end(), {a, as, b, b, as, bs});
        };
        for (int x = 0; x < ncx; x += step) {          // z = 0 edge
            if (!cell_is_hole(x, 0)) skirt_edge(x + step, 0, x, 0);
        }
        for (int x = 0; x < ncx; x += step) {          // z = ncz edge
            if (!cell_is_hole(x, ncz - 1)) skirt_edge(x, ncz, x + step, ncz);
        }
        for (int z = 0; z < ncz; z += step) {          // x = 0 edge
            if (!cell_is_hole(0, z)) skirt_edge(0, z, 0, z + step);
        }
        for (int z = 0; z < ncz; z += step) {          // x = ncx edge
            if (!cell_is_hole(ncx - 1, z)) skirt_edge(ncx, z + step, ncx, z);
        }

        const uint32_t count = static_cast<uint32_t>(idx.size()) - first_index;
        if (count == 0) {
            if (lod == 0) { out.idx.clear(); return out; }   // fully carved chunk
            break;
        }
        MeshLod tier{};
        tier.index_offset = first_index;
        tier.index_count  = count;
        if (lod == 0) {
            tier.distance_threshold = 0.0f;
        } else {
            // A coarse tier drops a whole quad when any cell under it is a hole:
            // the hole's rim moves sideways by up to (step - 1) cells.
            if (has_hole) tier_err = std::max(tier_err, static_cast<float>(step - 1) * cell);
            // Where that error is under half a pixel, from the chunk's NEAREST
            // point: every caller measures to the chunk's centre, so add the
            // radius. Never later than the distance rule (a rough chunk keeps
            // it), never before the tier above.
            const float by_error = primitive_lod::switch_distance(tier_err) + chunk_radius;
            const float by_size  = chunk_world * kTerrainLodDistanceFactor * static_cast<float>(step);
            tier.distance_threshold = std::max(std::min(by_error, by_size), lods.back().distance_threshold);
        }
        lods.push_back(tier);
    }
    out.lods = std::move(lods);
    return out;
}

/// A chunk's geometry as a GPU mesh (nullptr: every cell a hole).
inline std::unique_ptr<gws::renderer::gpu::Mesh> upload_terrain_chunk(
    const TerrainChunkGeometry& g,
    gws::renderer::gpu::VulkanDevice* device,
    gws::renderer::gpu::MeshUploadBatch* batch,
    bool has_holes)
{
    using namespace gws::renderer::gpu;
    if (g.lods.empty()) return nullptr;
    Submesh sm{};
    sm.material_index = 0;
    sm.lods = g.lods;
    // Geometry is device-local now, so it arrives through a staging copy. The
    // batch matters here more than anywhere else in the engine: a full terrain
    // rebuild creates up to 256 of these, and one queue wait each would be far
    // worse than the bandwidth problem device-local memory was fixing.
    // No meshlet baking: a chunk under a sculpt brush is rebuilt every frame the
    // mouse is held, and baking was the single largest cost in that loop. Terrain
    // already culls per chunk, and a flat 64-cell chunk gains little from
    // per-cluster culling inside it.
    auto mesh = Mesh::create(device, g.verts, g.idx, {sm}, /*extra_vbo_usage=*/0, batch,
                             /*bake_meshlets=*/false);
    // Reuse the double-sided flag to pick the terrain pipeline variant. A
    // heightfield has no overhangs, so a terrain with no holes can only show its
    // back faces to a camera under the surface — rasterising them is pure waste.
    // Holes are the one case where being under the terrain is the point (that is
    // what a cave is), so those keep cull-none.
    if (mesh) mesh->set_double_sided(has_holes);
    // The thresholds are in the terrain's own units (screen error, 0.9.38): a
    // scaled terrain entity has its camera distance divided by the scale.
    if (mesh) mesh->set_lod_error_bounded(true);
    return mesh;
}

inline std::unique_ptr<gws::renderer::gpu::Mesh> build_terrain_chunk_mesh(
    const schizo::scene::TerrainComponent* tc,
    gws::renderer::gpu::VulkanDevice* device,
    int cx0, int cz0, int cells,
    gws::renderer::gpu::MeshUploadBatch* batch = nullptr,
    bool has_holes = true)
{
    return upload_terrain_chunk(build_terrain_chunk_geometry(tc, cx0, cz0, cells), device, batch, has_holes);
}

/// Per-terrain-entity CHUNKED GPU mesh cache. On version change, rebuilds
/// only the chunks intersecting the component's accumulated dirty rect
/// (sculpt brushes report their bounds; Resize/Flatten dirty everything).
class TerrainMeshCache {
public:
    /// Chunk meshes for this terrain (nullptr entries = fully-holed chunks).
    const std::vector<std::unique_ptr<gws::renderer::gpu::Mesh>>& get_or_build(
        uint32_t entity_id,
        schizo::scene::TerrainComponent* tc,
        gws::renderer::gpu::VulkanDevice* device)
    {
        ++frame_;
        collect_retired();

        Entry& e = entries_[entity_id];
        const int res = tc->GetResolution();
        const int chunks = (res + kTerrainChunkCells - 1) / kTerrainChunkCells;

        const bool layout_changed = (e.chunks != chunks);
        if (layout_changed) {
            // Retire, do NOT clear. A resolution change replaces the entire grid
            // — up to hundreds of meshes — and destroying them here freed
            // buffers that in-flight frames were still drawing from. That is the
            // most likely cause of the crash reported when raising resolution to
            // 800 on a terrain that was fine at 650: more chunks in flight, more
            // chance the free lands under a frame that is still reading them.
            for (auto& m : e.meshes) retire(m);
            e.meshes.clear();
            e.meshes.resize(static_cast<size_t>(chunks) * chunks);
            e.chunks = chunks;
        }
        if (e.version != tc->Version() || layout_changed) {
            GWS_PROFILE_ZONE("terrain.build_chunks");
            int x0, z0, x1, z1;
            const bool have_rect = tc->ConsumeDirtyRect(x0, z0, x1, z1);
            const bool full = layout_changed || !have_rect;
            const int c_x0 = full ? 0 : std::max(0, (x0 - 1) / kTerrainChunkCells);
            const int c_z0 = full ? 0 : std::max(0, (z0 - 1) / kTerrainChunkCells);
            const int c_x1 = full ? chunks - 1
                                  : std::min(chunks - 1, (x1 + 1) / kTerrainChunkCells);
            const int c_z1 = full ? chunks - 1
                                  : std::min(chunks - 1, (z1 + 1) / kTerrainChunkCells);
            // One batch for the whole rebuild: every touched chunk's vertex and
            // index data is staged into a single buffer and copied in one
            // submit. The batch flushes when it leaves this scope, so the
            // meshes are fully uploaded before get_or_build returns them.
            {
                const auto t_begin = std::chrono::steady_clock::now();
                int rebuilt = 0;
                // Computed once per rebuild, not per chunk: AnyHoles walks the
                // whole cell mask.
                const bool has_holes = tc->AnyHoles();
                // The geometry of every touched chunk, on the job workers when
                // there are several (a whole terrain's first build: 129 ms on
                // one thread for 256 chunks); the uploads on this thread.
                const int span_x = c_x1 - c_x0 + 1;
                const size_t n_build = static_cast<size_t>(span_x) * static_cast<size_t>(c_z1 - c_z0 + 1);
                std::vector<TerrainChunkGeometry> geo(n_build);
                auto make = [&](size_t k) {
                    const int cx = c_x0 + static_cast<int>(k % static_cast<size_t>(span_x));
                    const int cz = c_z0 + static_cast<int>(k / static_cast<size_t>(span_x));
                    geo[k] = build_terrain_chunk_geometry(tc, cx * kTerrainChunkCells, cz * kTerrainChunkCells,
                                                          kTerrainChunkCells);
                };
                {
                    GWS_PROFILE_ZONE("terrain.chunk_geometry");
                    auto& js = gws::jobs::JobSystem::instance();
                    if (js.initialized() && n_build >= 4) js.parallel_for(0, n_build, make, 1);
                    else for (size_t k = 0; k < n_build; ++k) make(k);
                }
                GWS_PROFILE_ZONE("terrain.chunk_upload");
                gws::renderer::gpu::MeshUploadBatch batch(device);
                {
                    size_t bytes = 0;
                    for (const auto& g : geo)
                        bytes += g.verts.size() * sizeof(gws::renderer::gpu::SceneVertex) + g.idx.size() * sizeof(uint32_t);
                    batch.reserve(bytes);
                }
                for (size_t k = 0; k < n_build; ++k) {
                    const int cx = c_x0 + static_cast<int>(k % static_cast<size_t>(span_x));
                    const int cz = c_z0 + static_cast<int>(k / static_cast<size_t>(span_x));
                    auto& slot = e.meshes[static_cast<size_t>(cz) * chunks + cx];
                    // Retire the outgoing chunk rather than letting the
                    // assignment destroy it: during a sculpt stroke this
                    // path runs every frame, on geometry the GPU is still
                    // reading from the frames already submitted.
                    retire(slot);
                    slot = upload_terrain_chunk(geo[k], device, &batch, has_holes);
                    ++rebuilt;
                }
                const double build_ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t_begin).count();
                // Report the LOD tiers of one rebuilt chunk. Terrain LOD is the
                // kind of feature that can look implemented while selecting
                // tier 0 forever; the tier list is the evidence that it is not.
                std::string tiers;
                for (const auto& m : e.meshes) {
                    if (!m || m->submeshes().empty()) continue;
                    for (const auto& l : m->submeshes()[0].lods) {
                        if (!tiers.empty()) tiers += ", ";
                        tiers += std::to_string(l.index_count / 3) + " tris @" +
                                 std::to_string(static_cast<int>(l.distance_threshold)) + "m";
                    }
                    break;
                }
                spdlog::debug("[Terrain {}] rebuilt {} of {} chunks in {:.2f} ms "
                              "(chunk rect {},{}..{},{}{}) | LODs: {}",
                              entity_id, rebuilt, chunks * chunks, build_ms,
                              c_x0, c_z0, c_x1, c_z1, full ? ", FULL" : "", tiers);
            }
            e.version = tc->Version();
        }
        return e.meshes;
    }

    void prune(const std::shared_ptr<schizo::scene::Scene>& scene) {
        if (!scene) { entries_.clear(); return; }
        std::unordered_map<uint32_t, Entry> kept;
        for (const auto& ent : scene->GetEntities())
            if (ent) {
                auto it = entries_.find(ent->GetId());
                if (it != entries_.end()) kept.emplace(it->first, std::move(it->second));
            }
        entries_ = std::move(kept);
    }
    /// Drop everything, including anything still retired. Only safe when the
    /// caller has already idled the device (editor shutdown does).
    void clear() { entries_.clear(); retiring_.clear(); }

private:
    struct Entry {
        std::vector<std::unique_ptr<gws::renderer::gpu::Mesh>> meshes;  // chunks*chunks
        int      chunks  = 0;
        uint64_t version = 0;
    };
    std::unordered_map<uint32_t, Entry> entries_;

    /// Chunk meshes waiting to be destroyed, with the frame they were replaced.
    ///
    /// A rebuilt chunk used to be destroyed the instant its replacement was
    /// assigned — freeing GPU buffers that in-flight command buffers were still
    /// reading. That is undefined behaviour, and it happened on EVERY frame of a
    /// sculpt stroke and on every resolution change (where the whole grid is
    /// replaced at once). It usually survived, which is the worst property a bug
    /// of this kind can have.
    ///
    /// Retiring instead of destroying costs a few frames of extra VRAM and makes
    /// the hazard impossible.
    struct Retired {
        std::unique_ptr<gws::renderer::gpu::Mesh> mesh;
        uint64_t frame = 0;
    };
    std::vector<Retired> retiring_;
    uint64_t             frame_ = 0;

    /// Frames a replaced mesh is kept before being freed. Comfortably above the
    /// two or three frames this renderer keeps in flight.
    static constexpr uint64_t kRetireFrames = 8;

    /// Move `slot`'s current mesh onto the retirement list instead of destroying
    /// it, then hand back the empty slot for the new mesh.
    void retire(std::unique_ptr<gws::renderer::gpu::Mesh>& slot) {
        if (slot) retiring_.push_back(Retired{std::move(slot), frame_});
    }

    void collect_retired() {
        if (retiring_.empty()) return;
        const uint64_t cutoff = (frame_ > kRetireFrames) ? frame_ - kRetireFrames : 0;
        retiring_.erase(std::remove_if(retiring_.begin(), retiring_.end(),
                                       [cutoff](const Retired& r) { return r.frame <= cutoff; }),
                        retiring_.end());
    }
};

}  // namespace schizo::editor
