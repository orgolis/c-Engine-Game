/**
 * @file culling.cpp
 * @brief Frustum culling implementation.
 */

#include "culling.h"
#include "vulkan_render_graph.h"
#include "vulkan_scene_mesh.h"

#include <spdlog/spdlog.h>
#include <algorithm>
#include <cstdint>
#include "jobs/job_system.h"

namespace gws::renderer::gpu {

// Helper: extract frustum plane from VP matrix row.
// Standard extraction: multiply VP by plane normals to get plane equations.
static Plane extract_plane_from_matrix(const glm::mat4& vp, int plane_index) {
    // Vulkan/OpenGL frustum extraction:
    // LEFT:   (1, 3) - (0, 3)
    // RIGHT:  (1, 3) + (0, 3)
    // TOP:    (1, 3) + (1, 3)
    // BOTTOM: (1, 3) - (1, 3)
    // z >= 0: (2, 3)            the far plane of the camera's depth (camera_depth.h),
    // z <= w: (3, 3) - (2, 3)   and its near plane; in the shadow map the other way round

    glm::vec4 row0 = glm::row(vp, 0);
    glm::vec4 row1 = glm::row(vp, 1);
    glm::vec4 row2 = glm::row(vp, 2);
    glm::vec4 row3 = glm::row(vp, 3);

    glm::vec4 plane_vec;
    switch (plane_index) {
        case 0: // LEFT
            plane_vec = row3 + row0;
            break;
        case 1: // RIGHT
            plane_vec = row3 - row0;
            break;
        case 2: // TOP
            plane_vec = row3 - row1;
            break;
        case 3: // BOTTOM
            plane_vec = row3 + row1;
            break;
        case 4: // z >= 0
            plane_vec = row2;
            break;
        case 5: // z <= w
            plane_vec = row3 - row2;
            break;
        default:
            plane_vec = glm::vec4(0.0f);
    }

    // Plane equation: n·x + d = 0. The extracted vector is (n.x, n.y, n.z, d).
    glm::vec3 normal(plane_vec);
    float offset = plane_vec.w;

    // Normalize the plane so the normal has unit length. A far plane at infinity
    // has no normal (0, 0, 0, d > 0): it stays as it is, which keeps everything.
    // (Plane's constructor would divide by its length, and make it NaN.)
    float len = glm::length(normal);
    if (len > 1e-20f) {
        normal /= len;
        offset /= len;
    }
    Plane plane;
    plane.normal = normal;
    plane.offset = offset;
    return plane;
}

Frustum Frustum::from_matrix(const glm::mat4& vp) {
    Frustum f;
    for (int i = 0; i < plane_count; ++i) {
        f.planes_[i] = extract_plane_from_matrix(vp, i);
    }
    return f;
}

bool Frustum::is_visible(const AABB& box) const {
    if (box.is_degenerate()) return false;

    // Test AABB against each frustum plane. The AABB is visible if it's on
    // the positive side (or straddling) at least one plane. A small world-
    // space slack keeps boxes that graze a plane (numerical boundary) from
    // flickering between visible/culled across frames — a borderline object
    // must be CLEARLY outside before it's dropped.
    constexpr float kSlack = 0.05f;   // world units
    for (int i = 0; i < plane_count; ++i) {
        float dist = planes_[i].distance_to_aabb(box);
        if (dist < -kSlack) {
            // Box is entirely on the negative side of this plane → culled.
            return false;
        }
    }
    return true;
}

bool Frustum::is_sphere_visible(const glm::vec3& center, float radius) const {
    for (int i = 0; i < plane_count; ++i) {
        float dist = planes_[i].distance_to_point(center);
        if (dist < -radius) {
            // Sphere center + radius is outside this plane → culled.
            return false;
        }
    }
    return true;
}

namespace {

// Per item, a bounding-SPHERE test runs first — one matrix*vec4 + six dot
// products. Only when the sphere straddles a plane does the exact 8-corner
// AABB transform + test run. Fully-outside and fully-inside items (the vast
// majority) never pay the corner transform.
bool frustum_keeps(const DrawItem& item, const Frustum& frustum) {
    if (!item.mesh) return false;

    const AABB& local = item.mesh->bounding_box();

    // World-space bounding sphere: transformed center + radius scaled by the
    // largest column length (max scale factor) of the model matrix.
    const glm::vec3 center = glm::vec3(item.model * glm::vec4(local.center(), 1.0f));
    const float sx = glm::length(glm::vec3(item.model[0]));
    const float sy = glm::length(glm::vec3(item.model[1]));
    const float sz = glm::length(glm::vec3(item.model[2]));
    const float radius = local.bounding_radius() * std::max(sx, std::max(sy, sz));

    bool fully_inside = true;
    for (int i = 0; i < Frustum::plane_count; ++i) {
        const float dist = frustum.planes()[i].distance_to_point(center);
        if (dist < -radius) return false;          // sphere fully outside
        if (dist < radius)  fully_inside = false;  // straddles this plane
    }
    if (fully_inside) return true;                 // sphere fully inside

    // Borderline: exact (conservative) AABB test.
    return frustum.is_visible(local.transform(item.model));
}

// The TEST is embarrassingly parallel; the COMPACTION is not, because the
// output order has to stay stable (draw order affects both batching and
// blended geometry). So: evaluate the mask across workers, then compact in one
// serial pass.
//
// Only above a threshold. Below it the job-system fan-out costs more than the
// work it distributes, and a "parallel" version that is slower on the scenes
// people actually have would be a regression dressed as an optimisation.
// kParallelCullMin was picked by measuring both paths (see
// tools/cullbench_check).
constexpr size_t kParallelCullMin = 2048;

// visible[i] = frustum_keeps(in[i]). Returns false (mask untouched) below the
// parallel threshold — the caller then tests inline, which is cheaper than
// writing and re-reading a mask.
bool parallel_mask(const DrawItem* in, size_t n, const Frustum& frustum,
                   std::vector<uint8_t>& visible) {
    if (n < kParallelCullMin) return false;
    auto& js = gws::jobs::JobSystem::instance();
    if (!js.initialized()) return false;
    visible.resize(n);
    js.parallel_for(0, n, [&](size_t i) { visible[i] = frustum_keeps(in[i], frustum) ? 1u : 0u; });
    return true;
}

thread_local std::vector<uint8_t> t_visible;   // reused mask (no per-frame allocation)

} // namespace

void cull_draw_items_frustum(std::vector<DrawItem>& items,
                              const Frustum& frustum,
                              CullingStats* stats) {
    CullingStats temp_stats{};
    if (!stats) stats = &temp_stats;
    stats->input_items = static_cast<uint32_t>(items.size());

    // Single-pass stable compaction (the old erase-in-loop was O(n²)).
    const bool masked = parallel_mask(items.data(), items.size(), frustum, t_visible);
    size_t out = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        if (masked ? t_visible[i] != 0 : frustum_keeps(items[i], frustum)) {
            if (out != i) items[out] = items[i];
            ++out;
        } else {
            stats->culled_frustum++;
        }
    }
    items.resize(out);
    stats->output_items = static_cast<uint32_t>(items.size());
}

void cull_draw_items_frustum_into(const DrawItem* in, size_t count,
                                  std::vector<DrawItem>& out,
                                  const Frustum& frustum,
                                  CullingStats* stats) {
    CullingStats temp_stats{};
    if (!stats) stats = &temp_stats;
    stats->input_items = static_cast<uint32_t>(count);

    // Copying the whole list and then compacting it in place moved every item
    // twice (0.23 ms copy + the compaction at 20k draws); only the survivors
    // are copied here, once.
    const size_t before = out.size();
    out.reserve(before + count);
    const bool masked = parallel_mask(in, count, frustum, t_visible);
    for (size_t i = 0; i < count; ++i) {
        if (masked ? t_visible[i] != 0 : frustum_keeps(in[i], frustum)) out.push_back(in[i]);
    }
    const size_t kept = out.size() - before;
    stats->output_items   = static_cast<uint32_t>(kept);
    stats->culled_frustum = static_cast<uint32_t>(count - kept);
}

} // namespace gws::renderer::gpu
