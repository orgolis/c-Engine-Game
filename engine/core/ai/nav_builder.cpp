// ============================================================================
// nav_builder.cpp — walkable-ground collection + navmesh bake. See nav_builder.h.
// ============================================================================

#include "ai/nav_builder.h"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace schizo::ai {

void NavMeshBuilder::set_max_slope_deg(float deg) {
    cos_max_slope_ = std::cos(deg * 3.14159265358979f / 180.0f);
}

bool NavMeshBuilder::walkable(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) const {
    const glm::vec3 n = glm::cross(b - a, c - a);
    const float len = glm::length(n);
    if (len < 1e-8f) return false;                 // degenerate
    const float up = std::abs(n.y) / len;          // |cos(slope)| (winding-agnostic)
    return up >= cos_max_slope_;
}

void NavMeshBuilder::add_triangle(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
    if (!walkable(a, b, c)) return;                // too steep → not walkable
    tris_.push_back(a); tris_.push_back(b); tris_.push_back(c);
}

void NavMeshBuilder::add_indexed(const float* positions, size_t stride_floats,
                                 size_t pos_offset_floats, const uint32_t* indices,
                                 size_t index_count, const glm::mat4& model) {
    if (!positions || !indices) return;
    auto vert = [&](uint32_t i) {
        const float* p = positions + static_cast<size_t>(i) * stride_floats + pos_offset_floats;
        return glm::vec3(model * glm::vec4(p[0], p[1], p[2], 1.0f));
    };
    for (size_t i = 0; i + 2 < index_count; i += 3)
        add_triangle(vert(indices[i]), vert(indices[i + 1]), vert(indices[i + 2]));
}

void NavMeshBuilder::add_indexed(const std::vector<glm::vec3>& positions,
                                 const std::vector<uint32_t>& indices,
                                 const glm::mat4& model) {
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        if (indices[i] >= positions.size() || indices[i + 1] >= positions.size() ||
            indices[i + 2] >= positions.size()) continue;
        add_triangle(glm::vec3(model * glm::vec4(positions[indices[i]], 1.0f)),
                     glm::vec3(model * glm::vec4(positions[indices[i + 1]], 1.0f)),
                     glm::vec3(model * glm::vec4(positions[indices[i + 2]], 1.0f)));
    }
}

void NavMeshBuilder::add_terrain(NavTerrain t) {
    if (!t.ok()) return;
    const bool grid = NavTerrain::stands_upright(t.model);   // else a list of triangles, like any mesh
    const size_t n = static_cast<size_t>(t.res);
    // Two rows of corners in the world at a time.
    std::vector<glm::vec3> row(n + 1), next(n + 1);
    auto place = [&](int z, std::vector<glm::vec3>& out) {
        for (size_t x = 0; x <= n; ++x) out[x] = glm::vec3(t.model * glm::vec4(t.local(static_cast<int>(x), z), 1.0f));
    };
    place(0, next);
    size_t open = 0;
    for (size_t z = 0; z < n; ++z) {
        row.swap(next);
        place(static_cast<int>(z) + 1, next);
        for (size_t x = 0; x < n; ++x) {
            uint8_t& shut = t.closed[z * n + x];
            const glm::vec3 &a = row[x], &b = row[x + 1], &c = next[x], &d = next[x + 1];
            if (!grid) {
                if ((shut & 1u) == 0) add_triangle(a, c, b);
                if ((shut & 2u) == 0) add_triangle(b, c, d);
                continue;
            }
            if ((shut & 1u) == 0) { if (walkable(a, c, b)) ++open; else shut |= 1u; }
            if ((shut & 2u) == 0) { if (walkable(b, c, d)) ++open; else shut |= 2u; }
        }
    }
    if (open == 0) return;
    t.steepest = cos_max_slope_;
    terrain_tris_ += open;
    terrains_.push_back(std::move(t));
}

void NavMeshBuilder::add_floor(const NavFloor& f) {
    if (NavTerrain::stands_upright(f.place) && f.place[1][1] > 0.0f && f.half.x > 0.0f && f.half.z > 0.0f) { floors_.push_back(f); return; }
    const glm::vec3 h = f.half;
    add_indexed({{-h.x, h.y, -h.z}, {h.x, h.y, -h.z}, {h.x, h.y, h.z}, {-h.x, h.y, h.z}}, {0, 2, 1, 0, 3, 2}, f.place);
}

bool NavMeshBuilder::build(NavMesh& out, float weld_eps) const {
    return out.build(tris_, weld_eps, terrains_, floors_);
}

} // namespace schizo::ai
