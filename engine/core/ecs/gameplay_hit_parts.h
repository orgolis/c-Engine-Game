#pragma once

// ============================================================================
// PHY-6 · Hit Parts -- a character that is hit in the head, not only hit.
// ============================================================================
//
// Without this component a shot meets a character's hurtbox, one sphere (Combat
// Actor). With it a shot meets its parts: each a ball at a bone, or a capsule from
// one bone to another, with how much of the damage it takes. What goes between arm
// and body misses.
//
// Whoever poses the skeleton says where the parts are (place_hit_parts() in the
// editor). As long as nobody has -- a model still loading, a run without a picture --
// the one sphere counts.

#include "authorable_components.h"
#include "component_serialize.h"
#include "world.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace schizo::ecs {

struct HitPart {
    std::string bone;             // where it is
    std::string to;               // a capsule from `bone` to this one; empty: a ball
    glm::vec3   offset{0.0f};     // metres, along the character's own axes (Y up, Z ahead)
    float       radius = 0.12f;   // metres
    float       damage = 1.0f;    // times this: 2 for a head
    bool operator==(const HitPart&) const = default;
};

struct HitParts {
    std::vector<HitPart> parts;

    // ---- from the posed skeleton, every frame
    struct Placed { glm::vec3 a{0.0f}, b{0.0f}; float radius = 0.0f; };
    std::vector<Placed>  placed;              // as many as `parts`, or none
    glm::vec3            middle{0.0f};        // a sphere round all of them
    float                reach = 0.0f;
    std::vector<HitPart>     suggested;       // for this skeleton (the Inspector's button)
    std::vector<std::string> bones;           // its bones by name

    bool ready() const { return !parts.empty() && placed.size() == parts.size(); }
    void bound() {
        glm::vec3 lo(1e30f), hi(-1e30f);
        for (const Placed& p : placed) {
            lo = glm::min(lo, glm::min(p.a, p.b) - p.radius);
            hi = glm::max(hi, glm::max(p.a, p.b) + p.radius);
        }
        middle = (lo + hi) * 0.5f;
        reach  = placed.empty() ? 0.0f : glm::length(hi - lo) * 0.5f;
    }
};

/// How far along a ray (unit `d`) it enters a capsule; below 0: it does not. From inside: 0.
inline float ray_capsule(const glm::vec3& o, const glm::vec3& d, const glm::vec3& a, const glm::vec3& b, float r) {
    const auto ball = [&](const glm::vec3& c) {
        const glm::vec3 m = o - c;
        const float     k = glm::dot(m, d), q = glm::dot(m, m) - r * r;
        if (q <= 0.0f) return 0.0f;
        const float disc = k * k - q;
        return k > 0.0f || disc < 0.0f ? -1.0f : -k - std::sqrt(disc);
    };
    float best = ball(a);
    const auto nearer = [&](float t) { if (t >= 0.0f && (best < 0.0f || t < best)) best = t; };
    const glm::vec3 ab = b - a;
    const float     len2 = glm::dot(ab, ab);
    if (len2 < 1e-10f) return best;
    nearer(ball(b));
    const glm::vec3 m = o - a;
    const float md = glm::dot(m, ab), nd = glm::dot(d, ab);
    const float c = len2 * (glm::dot(m, m) - r * r) - md * md;
    if (c <= 0.0f && md >= 0.0f && md <= len2) return 0.0f;      // starts within its side
    const float k = len2 - nd * nd, h = len2 * glm::dot(m, d) - nd * md;
    const float disc = h * h - k * c;
    if (k > 1e-10f && disc >= 0.0f) {
        const float t = (-h - std::sqrt(disc)) / k, along = md + t * nd;
        if (t >= 0.0f && along >= 0.0f && along <= len2) nearer(t);
    }
    return best;
}

/// The first part a ray meets within `max_t` (-1: none), and where along it. `wider`: for a ball
/// of that radius instead of a point.
inline int ray_hit_parts(const HitParts& h, const glm::vec3& o, const glm::vec3& d, float max_t, float& t, float wider = 0.0f) {
    const float round = ray_capsule(o, d, h.middle, h.middle, h.reach + wider);
    if (round < 0.0f || round > max_t) return -1;
    int part = -1;
    for (std::size_t i = 0; i < h.placed.size(); ++i) {
        const float at = ray_capsule(o, d, h.placed[i].a, h.placed[i].b, h.placed[i].radius + wider);
        if (at >= 0.0f && at <= max_t && (part < 0 || at < t)) { t = at; part = static_cast<int>(i); }
    }
    return part;
}
/// The first part a ball meets on its way (-1: none). The whole way: a fast one is past a head within a step.
inline int ball_hit_parts(const HitParts& h, const glm::vec3& from, const glm::vec3& to, float radius) {
    const glm::vec3 way = to - from;
    const float     len = glm::length(way);
    float           t = 0.0f;
    return ray_hit_parts(h, from, len > 1e-6f ? way / len : glm::vec3(0.0f, 1.0f, 0.0f), len, t, radius);
}

inline void serialize_hit_parts(const void* obj, std::vector<uint8_t>& out) {
    const auto& h = *static_cast<const HitParts*>(obj);
    detail::put_i32(out, static_cast<int32_t>(h.parts.size()));
    for (const HitPart& p : h.parts) {
        detail::put_str(out, p.bone);
        detail::put_str(out, p.to);
        detail::put_bytes(out, &p.offset, 12);
        detail::put_f32(out, p.radius);
        detail::put_f32(out, p.damage);
    }
}
inline void deserialize_hit_parts(void* obj, const uint8_t* data, size_t n) {
    auto& h = *static_cast<HitParts*>(obj);
    h.parts.clear();
    h.placed.clear();
    const uint8_t *p = data, *e = data + n;
    int32_t count = 0;
    if (!detail::get_i32(p, e, count)) return;
    for (int32_t i = 0; i < count; ++i) {
        HitPart x;
        if (!detail::get_str(p, e, x.bone) || !detail::get_str(p, e, x.to) || !detail::get_bytes(p, e, &x.offset, 12) ||
            !detail::get_f32(p, e, x.radius) || !detail::get_f32(p, e, x.damage))
            return;
        h.parts.push_back(std::move(x));
    }
}

inline void register_hit_parts_component() {
    register_authorable(make_authorable_custom<HitParts>("Hit Parts", &serialize_hit_parts, &deserialize_hit_parts));
}

}  // namespace schizo::ecs
