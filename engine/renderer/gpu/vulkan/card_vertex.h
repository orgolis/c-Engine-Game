/**
 * @file card_vertex.h
 * @brief A vertex as the card keeps it: 28 bytes for the 48 of a SceneVertex.
 *
 * Models are worked on as SceneVertex, with a float for every number. What goes to the card
 * has the normal and the tangent in 4 bytes each: a direction is a point on an
 * octahedron, two numbers instead of three. tools/card_vertex.glsl is the other side of it.
 *
 * Free of Vulkan: modelimport_check goes through it without a card.
 */
#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gws::renderer::gpu {

struct CardVertex {
    glm::vec3 position;
    glm::vec2 uv;
    uint32_t  normal  = 0;   // 16 + 16 bits
    uint32_t  tangent = 0;   // pack_tangent
};
static_assert(sizeof(CardVertex) == 28, "tools/card_vertex.glsl and tools/skinning.comp write and read these bytes");

/// A point of a terrain's ground, 16 bytes. Where it lies on the ground says which part of the
/// terrain's pictures it shows, and its tangent is always the terrain's x axis: neither is kept.
struct GroundVertex {
    glm::vec3 position;
    uint32_t  normal = 0;    // as CardVertex
};
static_assert(sizeof(GroundVertex) == 16, "tools/mesh_by_address.glsl reads these bytes");

/// A direction as a point in -1..1, -1..1. One of no length is the one along z.
inline glm::vec2 octahedron(glm::vec3 d) {
    const float sum = std::abs(d.x) + std::abs(d.y) + std::abs(d.z);
    if (!(sum > 0.0f) || !std::isfinite(sum)) return glm::vec2(0.0f);
    d /= sum;
    if (d.z >= 0.0f) return {d.x, d.y};
    return {(1.0f - std::abs(d.y)) * (d.x >= 0.0f ? 1.0f : -1.0f), (1.0f - std::abs(d.x)) * (d.y >= 0.0f ? 1.0f : -1.0f)};
}

inline glm::vec3 from_octahedron(glm::vec2 p) {
    glm::vec3 d(p, 1.0f - std::abs(p.x) - std::abs(p.y));
    const float under = std::max(-d.z, 0.0f);
    d.x += d.x >= 0.0f ? -under : under;
    d.y += d.y >= 0.0f ? -under : under;
    return glm::normalize(d);
}

inline uint32_t pack_normal(const glm::vec3& n) { return glm::packSnorm2x16(octahedron(n)); }
inline glm::vec3 unpack_normal(uint32_t n) { return from_octahedron(glm::unpackSnorm2x16(n)); }

/// The tangent's direction, and the whole number in its w. That is the hand (-1 or 1) or what
/// the wind does to a plant (2 grass, 3 a tree, 4 leaves). A corner of a tree's wood has 8 and
/// more: 8 + the number of its bone, out of all the bones of a scene's trees.
///   up to 100: bit 31 is 0, the number + 2 in 7 bits, 12 + 12 bits for the direction
///   above:     bit 31 is 1, the number in 17 bits, 7 + 7 bits for the direction
inline uint32_t pack_tangent(const glm::vec4& t) {
    const auto parts = [](float v, float most) { return static_cast<uint32_t>(std::lround((std::clamp(v, -1.0f, 1.0f) * 0.5f + 0.5f) * most)); };
    const glm::vec2 p = octahedron(glm::vec3(t));
    const long w = std::isfinite(t.w) ? std::lround(t.w) : 1;
    // An even number of steps, so that the middle, an axis, is hit exactly.
    if (w <= 100) return static_cast<uint32_t>(std::max(w, -2L) + 2) << 24 | parts(p.x, 4094.0f) << 12 | parts(p.y, 4094.0f);
    return 0x80000000u | static_cast<uint32_t>(std::min(w, 131071L)) << 14 | parts(p.x, 126.0f) << 7 | parts(p.y, 126.0f);
}

inline glm::vec4 unpack_tangent(uint32_t t) {
    const auto whole = [](uint32_t v, float most) { return static_cast<float>(v) / most * 2.0f - 1.0f; };
    if ((t & 0x80000000u) == 0)
        return {from_octahedron({whole(t >> 12 & 4095u, 4094.0f), whole(t & 4095u, 4094.0f)}), static_cast<float>(t >> 24) - 2.0f};
    return {from_octahedron({whole(t >> 7 & 127u, 126.0f), whole(t & 127u, 126.0f)}), static_cast<float>(t >> 14 & 131071u)};
}

/// `Vertex`: position, normal, uv and tangent, as SceneVertex has them.
template <class Vertex>
CardVertex to_card(const Vertex& v) { return {v.position, v.uv, pack_normal(v.normal), pack_tangent(v.tangent)}; }

}  // namespace gws::renderer::gpu
