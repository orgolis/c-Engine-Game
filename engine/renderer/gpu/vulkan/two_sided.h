#pragma once

// ============================================================================
// Surfaces with two sides
// ============================================================================
//
// A material can say that both of its sides are seen: a leaf, a flag, a sheet of
// paper (glTF's doubleSided, "Two sides" in a material). Its backs are then drawn
// as well, and lit as what they are: the side that is turned to the eye.
//
// Blender writes doubleSided for nearly every material, closed bodies too, and no
// one ever sees the backs of those: the front of the same body is before them. To
// draw them would cost their triangles for nothing. So when a model is read, its
// closed parts are found (mark_closed_parts), and draw_sides() has them drawn as
// ever. No device is needed for any of it: tools/model_check tests it.

#include "vulkan_scene_material.h"   // MaterialUniforms
#include "vulkan_scene_mesh.h"       // Submesh

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <vector>

namespace gws::renderer::gpu {

/// Something behind this surface can be seen through it, so its own backs can be too:
/// it has holes cut out of it, is blended, lets light through or fades near the eye.
inline bool see_through(const MaterialUniforms& m) {
    return m.emissive_factor.a > 0.0f || m.base_color_factor.a < 1.0f || m.parallax.y > 0.0f || m.transmission.x > 0.0f;
}

/// Which sides of a draw's triangles are drawn.
enum class DrawSides : uint8_t {
    Front,        // the backs are left out
    Both,         // both, lit as they are: a mesh whose corners run either way
    BothTurned,   // both, the normal of a back turned round
    BothMirrored, // the same, of a mirrored object: what the card takes for a front is a back
};

/// Whether the card takes this draw's backs for its fronts: the object is mirrored, and
/// its corners were not turned round for it when the model was read.
inline bool shown_mirrored(const Submesh& part, const glm::mat4& model) {
    return (glm::determinant(glm::mat3(model)) < 0.0f) != part.corners_turned;
}

/// `mesh_both`: Mesh::is_double_sided(). A closed part's backs would only be seen from
/// inside it. Those of a mirrored object are drawn: the card would leave out the wrong ones.
inline DrawSides draw_sides(bool mesh_both, const MaterialUniforms& material, const Submesh& part, const glm::mat4& model) {
    if (mesh_both) return DrawSides::Both;
    if (!material.two_sided()) return DrawSides::Front;
    if (shown_mirrored(part, model)) return DrawSides::BothMirrored;
    return part.closed && !see_through(material) ? DrawSides::Front : DrawSides::BothTurned;
}

/// The same for rays and planted models, which leave nothing out.
inline bool shows_backs(const MaterialUniforms& material, const Submesh& part) {
    return material.two_sided() && (!part.closed || see_through(material));
}

namespace two_sided_detail {

/// Numbers for things that are the same, in the order they turn up.
template <class Key, class Hash>
class Numbers {
public:
    explicit Numbers(size_t most) {
        size_t n = 16;
        while (n < most * 2) n *= 2;
        slots_.assign(n, UINT32_MAX);
        keys_.reserve(most);
    }
    uint32_t of(const Key& k) {
        size_t at = Hash{}(k) & (slots_.size() - 1);
        while (slots_[at] != UINT32_MAX && !(keys_[slots_[at]] == k)) at = (at + 1) & (slots_.size() - 1);
        if (slots_[at] == UINT32_MAX) {
            slots_[at] = static_cast<uint32_t>(keys_.size());
            keys_.push_back(k);
        }
        return slots_[at];
    }
    size_t size() const { return keys_.size(); }

private:
    std::vector<uint32_t> slots_;
    std::vector<Key>      keys_;
};

inline uint64_t mixed(uint64_t h) {
    h ^= h >> 33; h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ull;
    return h ^ (h >> 33);
}

struct Place {
    uint32_t x = 0, y = 0, z = 0;
    uint64_t bones = 0;
    bool operator==(const Place& o) const { return x == o.x && y == o.y && z == o.z && bones == o.bones; }
};
template <class V>
Place place_of(const V& v) {
    const glm::vec3 p = v.position + 0.0f;   // -0 is 0
    uint32_t        n[3];
    std::memcpy(n, &p, sizeof n);
    Place out{n[0], n[1], n[2]};
    // With bones: two corners that follow different ones part when it moves.
    if constexpr (requires { v.joints; v.weights; }) {
        uint32_t w[4];
        std::memcpy(w, &v.weights, sizeof w);
        for (int k = 0; k < 4; ++k)
            if (w[k] != 0) out.bones += mixed((uint64_t{static_cast<uint32_t>(v.joints[k])} << 32) | w[k]);
    }
    return out;
}
struct PlaceHash {
    size_t operator()(const Place& p) const { return static_cast<size_t>(mixed(mixed(((uint64_t{p.x} << 32) | p.y) + p.bones) + p.z)); }
};
struct EdgeHash {
    size_t operator()(uint64_t e) const { return static_cast<size_t>(mixed(e)); }
};

}  // namespace two_sided_detail

/// Sets Submesh::closed for every part whose triangles all belong to closed bodies: each
/// edge is run along as often one way as the other, and the body's triangles face outward.
/// Corners at the same place count as one, whatever their normals and pictures' places. A
/// body may be made of several parts. One that is inside out is not closed: its author saw
/// it, because both sides were drawn, and must go on seeing it.
/// `open[i]`: part i can be seen through, so no body it belongs to hides its backs.
/// Works on the first tier of detail; the time is that of a few passes over the triangles.
template <class V>
void mark_closed_parts(const std::vector<V>& vertices, const std::vector<uint32_t>& indices, std::vector<Submesh>& parts,
                       const std::vector<bool>& open) {
    using namespace two_sided_detail;
    size_t corners = 0;
    for (Submesh& part : parts) {
        part.closed = false;
        if (size_t{part.index_offset()} + part.index_count() > indices.size()) return;
        corners += part.index_count();
    }

    // One number for each place that is used.
    std::vector<uint32_t> place(vertices.size(), UINT32_MAX);
    std::vector<uint32_t> at;   // a vertex there
    {
        Numbers<Place, PlaceHash> places(std::min(vertices.size(), corners));
        for (const Submesh& part : parts)
            for (uint32_t i = 0; i < part.index_count(); ++i) {
                const uint32_t v = indices[part.index_offset() + i];
                if (v >= vertices.size()) return;
                if (place[v] != UINT32_MAX) continue;
                place[v] = places.of(place_of(vertices[v]));
                if (place[v] == at.size()) at.push_back(v);
            }
    }

    // Bodies: what hangs together by a corner.
    std::vector<uint32_t> up(at.size());
    std::iota(up.begin(), up.end(), 0u);
    const auto body_of = [&up](uint32_t p) {
        while (up[p] != p) p = up[p] = up[up[p]];
        return p;
    };
    const auto each_triangle = [&](auto&& f) {
        for (size_t s = 0; s < parts.size(); ++s)
            for (uint32_t i = 0; i + 2 < parts[s].index_count(); i += 3) {
                const uint32_t* c = &indices[parts[s].index_offset() + i];
                const uint32_t  a = place[c[0]], b = place[c[1]], d = place[c[2]];
                if (a != b && b != d && d != a) f(s, a, b, d);   // one without a size has no sides
            }
    };
    // Each edge once, by its lower corner first: how often it is run along that way less how
    // often the other way.
    Numbers<uint64_t, EdgeHash> edges(corners);
    std::vector<int32_t>  ways;
    std::vector<uint32_t> edge_at;   // one of its corners
    const auto run = [&](uint32_t from, uint32_t to) {
        const uint32_t e = edges.of((uint64_t{std::min(from, to)} << 32) | std::max(from, to));
        if (e == ways.size()) { ways.push_back(0); edge_at.push_back(from); }
        ways[e] += from < to ? 1 : -1;
    };
    each_triangle([&](size_t, uint32_t a, uint32_t b, uint32_t d) {
        up[body_of(b)] = body_of(a);
        up[body_of(d)] = body_of(a);
        run(a, b); run(b, d); run(d, a);
    });

    std::vector<uint8_t> bad(at.size(), 0);   // by body
    for (size_t e = 0; e < ways.size(); ++e)
        if (ways[e] != 0) bad[body_of(edge_at[e])] = 1;
    // Facing outward: what the triangles hold, seen from a corner of the body, is not less than nothing.
    std::vector<double> holds(at.size(), 0.0), size(at.size(), 0.0);
    each_triangle([&](size_t s, uint32_t a, uint32_t b, uint32_t d) {
        const uint32_t body = body_of(a);
        if (s < open.size() && open[s]) bad[body] = 1;
        const glm::dvec3 o(vertices[at[body]].position);
        const double v = glm::dot(glm::dvec3(vertices[at[a]].position) - o,
                                  glm::cross(glm::dvec3(vertices[at[b]].position) - o, glm::dvec3(vertices[at[d]].position) - o));
        holds[body] += v;
        size[body] += std::abs(v);
    });
    std::vector<uint8_t> some(parts.size(), 0), broken(parts.size(), 0);
    each_triangle([&](size_t s, uint32_t a, uint32_t, uint32_t) {
        const uint32_t body = body_of(a);
        some[s] = 1;
        if (bad[body] || holds[body] < -1e-7 * size[body]) broken[s] = 1;
    });
    for (size_t s = 0; s < parts.size(); ++s) parts[s].closed = some[s] && !broken[s];
}

}  // namespace gws::renderer::gpu
