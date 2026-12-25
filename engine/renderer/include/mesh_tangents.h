#pragma once

// ============================================================================
// The tangents of a mesh whose file has none
// ============================================================================
//
// A normal map says which way the surface leans, along the picture's right (the
// tangent) and its up (the bitangent). Each point has to know where those two
// lie on the mesh. Most files leave that out, and with one direction for every
// point the details of the surface are lit from the wrong side.
//
// This follows MikkTSpace, the rule normal maps are baked with: every triangle
// counts at a corner by its angle there, in the plane of that corner's normal.
//
// Where a picture is used twice, once the right way round and once mirrored (the
// two halves of a face), the triangles on both sides of the seam often share
// their points. Such a point becomes two, one for each side: `verts` grows, and
// `idx` names the new ones. `copied` gets the point each of them was made from: for
// what a caller keeps beside the vertices (their colours).
//
// `Vertex` is SceneVertex or SkinnedVertex: position, normal, uv, tangent.

#include <glm/glm.hpp>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gws::renderer {

template <class Vertex>
void generate_tangents(std::vector<Vertex>& verts, std::vector<uint32_t>& idx, std::vector<uint32_t>* copied = nullptr) {
    const size_t points = verts.size();
    std::vector<glm::vec3> sum[2] = {std::vector<glm::vec3>(points, glm::vec3(0.0f)), {}};   // [1]: mirrored
    std::vector<uint8_t> sides(points, 0);           // which of the two a point has (1 | 2)
    std::vector<uint8_t> side_of(idx.size(), 0);     // which one a corner belongs to

    auto unit = [](const glm::vec3& v) {
        const float len = glm::length(v);
        return len > 0.0f ? v / len : v;
    };
    for (size_t i = 0; i + 2 < idx.size(); i += 3) {
        const uint32_t* c = &idx[i];
        if (c[0] >= points || c[1] >= points || c[2] >= points) continue;
        const glm::vec3 e1 = verts[c[1]].position - verts[c[0]].position, e2 = verts[c[2]].position - verts[c[0]].position;
        const glm::vec2 d1 = verts[c[1]].uv - verts[c[0]].uv, d2 = verts[c[2]].uv - verts[c[0]].uv;
        const float det = d1.x * d2.y - d2.x * d1.y;
        if (!(std::abs(det) > FLT_MIN)) continue;    // the picture is a line here: no direction in it
        const float s = det < 0.0f ? -1.0f : 1.0f;
        const glm::vec3 right = unit((e1 * d2.y - e2 * d1.y) * s);
        const glm::vec3 up    = unit((e1 * d2.x - e2 * d1.x) * s);   // up in the picture is where v gets smaller
        for (int k = 0; k < 3; ++k) {
            const glm::vec3 p = verts[c[k]].position, n = unit(verts[c[k]].normal);
            const glm::vec3 t = unit(right - n * glm::dot(n, right));
            glm::vec3 a = verts[c[(k + 1) % 3]].position - p, b = verts[c[(k + 2) % 3]].position - p;
            a = unit(a - n * glm::dot(n, a));
            b = unit(b - n * glm::dot(n, b));
            const float angle = std::acos(std::clamp(glm::dot(a, b), -1.0f, 1.0f));
            if (!(angle >= 0.0f) || !(glm::dot(t, t) > 0.0f)) continue;   // (also when a number is not one)
            const int side = glm::dot(glm::cross(n, t), up) < 0.0f ? 1 : 0;
            if (side == 1 && sum[1].empty()) sum[1].assign(points, glm::vec3(0.0f));
            sum[side][c[k]] += t * angle;
            sides[c[k]] |= static_cast<uint8_t>(1 << side);
            side_of[i + static_cast<size_t>(k)] = static_cast<uint8_t>(side);
        }
    }

    // A point with triangles of both kinds: a second one for the mirrored.
    std::vector<uint32_t> second(sum[1].empty() ? 0 : points, 0);
    for (size_t p = 0; p < second.size(); ++p)
        if (sides[p] == 3) {
            second[p] = static_cast<uint32_t>(verts.size());
            const Vertex copy = verts[p];
            verts.push_back(copy);
            if (copied) copied->push_back(static_cast<uint32_t>(p));
        }
    if (!second.empty())
        for (size_t i = 0; i < idx.size(); ++i)
            if (side_of[i] == 1 && sides[idx[i]] == 3) idx[i] = second[idx[i]];

    auto set = [&](Vertex& v, const glm::vec3& along, float hand) {
        const glm::vec3 n = unit(v.normal);
        glm::vec3 t = unit(along);
        // Nothing to go by, or the directions cancel out: any one across the normal, the
        // same each time.
        if (!(glm::dot(t, t) > 0.5f))
            t = unit(glm::cross(std::abs(n.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f), n));
        if (!(glm::dot(t, t) > 0.5f)) t = glm::vec3(1.0f, 0.0f, 0.0f);   // no normal either
        v.tangent = glm::vec4(t, hand);
    };
    for (size_t p = 0; p < points; ++p) {
        if (sides[p] == 3) set(verts[second[p]], sum[1][p], -1.0f);
        if (sides[p] == 2) set(verts[p], sum[1][p], -1.0f);
        else               set(verts[p], sum[0][p], 1.0f);
    }
}

}  // namespace gws::renderer
