#pragma once

// ============================================================================
// GAM-8 · Camera Area -- a place where another camera takes over.
// ============================================================================
//
// The component stands on an object and is a box round it. While the player is in
// it, the camera is not the one on the player (gameplay_camera.h) but this one:
//
//   fixed    stands at an object of the scene and looks the way that looks, or
//            turns after the player
//   above    over the player, looking down: 90 degrees straight, 35 an isometric game
//   side     beside the player, always from the same side
//   rail     runs along a curve through points, as far along as the player is
//
// Where boxes overlap the higher `priority` counts, and of two alike the one that
// was entered last. Going from one camera to the next takes `blend` seconds; 0 cuts.
//
// This is where the camera goes, and nothing else. What it takes from the scene and
// who moves the camera there: editor/src/play_cameras.cpp. Everything here is a
// difference to something in the scene, so moving the whole world changes nothing.

#include "authorable_components.h"
#include "component_serialize.h"
#include "world.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace schizo::ecs {

struct CameraArea {
    enum Kind : uint32_t { Fixed = 0, Above = 1, Side = 2, Rail = 3 };
    uint32_t  kind = Fixed;
    glm::vec3 size{10.0f, 4.0f, 10.0f};   // metres, along the object's own axes; the object is in the middle
    int32_t   priority = 0;
    float     blend = 0.8f;               // seconds to get there
    float     fov = 0.0f;                 // degrees; 0: the player's camera's own

    std::string object;                   // fixed: the object it stands at ("": this one). rail: the one whose children are its points
    bool      follows = true;             // fixed and rail: it turns after the player. Off: it looks the way the object (the curve) goes

    float     distance = 14.0f;           // above, side: metres from the player
    float     height = 1.0f;              // what it looks at, above the player's middle
    float     yaw = 0.0f;                 // above, side: degrees, 0 looks along the object's -Z
    float     pitch = 55.0f;              // above, side: degrees down
    float     ahead = 0.0f;               // rail: metres further along the curve than the player (negative: behind)
    float     lag = 0.15f;                // seconds it lags behind
    bool      walls = true;               // above, side: in front of a wall that stands between

    // ---- while playing
    bool      inside = false;
    uint64_t  since = 0;                  // entered as the n-th
};

/// Where a camera stands and how it looks: -Z ahead, +Y up.
struct CameraShot {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    float     fov = 0.0f;                 // degrees; 0: as it is
};

inline glm::quat camera_looking(const glm::vec3& along) {
    const float l = glm::length(along);
    if (l < 1e-5f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    const glm::vec3 d = along / l;
    const float yaw = std::fabs(d.x) + std::fabs(d.z) > 1e-5f ? std::atan2(-d.x, -d.z) : 0.0f;
    return glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f)) * glm::angleAxis(std::asin(std::clamp(d.y, -1.0f, 1.0f)), glm::vec3(1.0f, 0.0f, 0.0f));
}
/// Yaw and pitch in degrees; pitch counts downwards.
inline glm::quat camera_turned(float yaw, float pitch_down) {
    return glm::angleAxis(glm::radians(yaw), glm::vec3(0.0f, 1.0f, 0.0f)) * glm::angleAxis(-glm::radians(pitch_down), glm::vec3(1.0f, 0.0f, 0.0f));
}

inline bool in_camera_area(const CameraArea& a, const glm::vec3& centre, const glm::quat& turned, const glm::vec3& p, float more = 0.0f) {
    const glm::vec3 d = glm::abs(glm::inverse(turned) * (p - centre));
    return d.x <= a.size.x * 0.5f + more && d.y <= a.size.y * 0.5f + more && d.z <= a.size.z * 0.5f + more;
}

// ---- a curve through points ----------------------------------------------------

/// A Catmull-Rom curve: it goes through every one of its points. `at` counts points:
/// 1.5 is halfway from the second to the third.
inline glm::vec3 curve_point(const std::vector<glm::vec3>& p, float at) {
    if (p.empty()) return glm::vec3(0.0f);
    const float last = static_cast<float>(p.size() - 1);
    at = std::clamp(at, 0.0f, last);
    const std::size_t i = std::min(static_cast<std::size_t>(at), p.size() - 1), j = std::min(i + 1, p.size() - 1);
    const glm::vec3 &b = p[i], &c = p[j];
    const glm::vec3 a = i > 0 ? p[i - 1] : b + (b - c), d = j + 1 < p.size() ? p[j + 1] : c + (c - b);
    const float t = at - static_cast<float>(i), t2 = t * t, t3 = t2 * t;
    return 0.5f * ((2.0f * b) + (c - a) * t + (2.0f * a - 5.0f * b + 4.0f * c - d) * t2 + (3.0f * b - a - 3.0f * c + d) * t3);
}
inline glm::vec3 curve_direction(const std::vector<glm::vec3>& p, float at) {
    const float last = p.empty() ? 0.0f : static_cast<float>(p.size() - 1);
    const glm::vec3 d = curve_point(p, std::min(at + 0.01f, last)) - curve_point(p, std::max(at - 0.01f, 0.0f));
    const float l = glm::length(d);
    return l > 1e-6f ? d / l : glm::vec3(0.0f, 0.0f, -1.0f);
}
/// The place on the curve nearest to `q`.
inline float curve_nearest(const std::vector<glm::vec3>& p, const glm::vec3& q) {
    if (p.size() < 2) return 0.0f;
    constexpr int kParts = 12;            // looks a piece, then closer in round the best one
    const auto away = [&](float at) { const glm::vec3 d = curve_point(p, at) - q; return glm::dot(d, d); };
    const int   n = static_cast<int>(p.size() - 1) * kParts;
    float best = 0.0f, nearest = std::numeric_limits<float>::max();
    for (int i = 0; i <= n; ++i) {
        const float at = static_cast<float>(i) / kParts, d = away(at);
        if (d < nearest) { nearest = d; best = at; }
    }
    for (float step = 0.5f / kParts; step > 1e-4f; step *= 0.5f)
        for (const float at : {best - step, best + step})
            if (at >= 0.0f && at <= static_cast<float>(p.size() - 1))
                if (const float d = away(at); d < nearest) { nearest = d; best = at; }
    return best;
}
/// `metres` further along from `at` (negative: back), no further than an end.
inline float curve_further(const std::vector<glm::vec3>& p, float at, float metres) {
    if (p.size() < 2 || metres == 0.0f) return at;
    const float end = metres > 0.0f ? static_cast<float>(p.size() - 1) : 0.0f, way = metres > 0.0f ? 0.05f : -0.05f;
    float left = std::fabs(metres);
    glm::vec3 from = curve_point(p, at);
    while (at != end) {
        const float next = way > 0.0f ? std::min(at + way, end) : std::max(at + way, end);
        const glm::vec3 to = curve_point(p, next);
        const float l = glm::distance(from, to);
        if (l >= left) return at + (next - at) * (l > 1e-6f ? left / l : 1.0f);
        left -= l;
        from = to;
        at = next;
    }
    return at;
}

// ---- where it goes -------------------------------------------------------------

/// What an area has to know of the scene this frame.
struct CameraAreaScene {
    glm::vec3 player{0.0f};               // its middle
    glm::quat turned{1.0f, 0.0f, 0.0f, 0.0f};    // the area's object
    CameraShot stand;                     // fixed: the object it stands at
    std::vector<glm::vec3> rail;          // rail: its points
};

/// Where this area's camera belongs. `ray` as for the Camera Rig: how far to a wall, < 0 none.
template <class Ray>
CameraShot camera_area_shot(const CameraArea& a, const CameraAreaScene& s, const Ray& ray) {
    CameraShot out = s.stand;
    out.fov = a.fov > 0.0f ? a.fov : s.stand.fov;
    const glm::vec3 look_at = s.player + glm::vec3(0.0f, a.height, 0.0f);
    if (a.kind == CameraArea::Above || a.kind == CameraArea::Side) {
        // The object's turn about the vertical only: a tilted area still looks level.
        const glm::vec3 f = s.turned * glm::vec3(0.0f, 0.0f, -1.0f);
        const float own = std::fabs(f.x) + std::fabs(f.z) > 1e-5f ? glm::degrees(std::atan2(-f.x, -f.z)) : 0.0f;
        out.rotation = camera_turned(own + a.yaw, a.pitch);
        const glm::vec3 back = out.rotation * glm::vec3(0.0f, 0.0f, 1.0f);
        float far = a.distance;
        if (a.walls) if (const float hit = ray(look_at, back, a.distance + 0.25f); hit >= 0.0f) far = std::clamp(hit - 0.25f, std::min(1.0f, a.distance), a.distance);
        out.position = look_at + back * far;
        return out;
    }
    if (a.kind == CameraArea::Rail && s.rail.size() >= 2) {
        const float at = curve_further(s.rail, curve_nearest(s.rail, s.player), a.ahead);
        out.position = curve_point(s.rail, at);
        out.rotation = camera_looking(curve_direction(s.rail, at));
    }
    if (a.follows) out.rotation = camera_looking(look_at - out.position);
    return out;
}

/// From one camera to the next. What is kept is the difference to where it has to be, so
/// the goal may move meanwhile, and the world too.
class CameraBlend {
public:
    /// Somebody else has the camera from now on; it stands at `from`.
    void begin(const CameraShot& from, const CameraShot& to, float seconds) {
        away_ = from.position - to.position;
        turn_ = glm::normalize(from.rotation * glm::inverse(to.rotation));
        fov_  = from.fov > 0.0f && to.fov > 0.0f ? from.fov - to.fov : 0.0f;
        left_ = time_ = std::max(0.0f, seconds);
    }
    void cut() { left_ = 0.0f; }
    bool running() const { return left_ > 0.0f; }
    CameraShot step(const CameraShot& to, float dt) {
        left_ = std::max(0.0f, left_ - dt);
        if (left_ <= 0.0f) return to;
        const float t = left_ / time_, k = t * t * (3.0f - 2.0f * t);        // 1 at the beginning, 0 there
        CameraShot out = to;
        out.position += away_ * k;
        out.rotation = glm::normalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), turn_, k) * to.rotation);
        if (to.fov > 0.0f) out.fov += fov_ * k;
        return out;
    }
private:
    glm::vec3 away_{0.0f};
    glm::quat turn_{1.0f, 0.0f, 0.0f, 0.0f};
    float     fov_ = 0.0f, left_ = 0.0f, time_ = 1.0f;
};

// ---- in files ------------------------------------------------------------------

inline void serialize_camera_area(const void* obj, std::vector<uint8_t>& out) {
    const auto& a = *static_cast<const CameraArea*>(obj);
    detail::put_i32(out, 1);
    detail::put_bytes(out, &a.kind, 4);
    detail::put_bytes(out, &a.size, 12);
    detail::put_i32(out, a.priority);
    for (const float v : {a.blend, a.fov, a.distance, a.height, a.yaw, a.pitch, a.ahead, a.lag}) detail::put_f32(out, v);
    detail::put_str(out, a.object);
    const uint8_t flags = static_cast<uint8_t>((a.follows ? 1 : 0) | (a.walls ? 2 : 0));
    detail::put_bytes(out, &flags, 1);
}
inline void deserialize_camera_area(void* obj, const uint8_t* data, size_t n) {
    auto& a = *static_cast<CameraArea*>(obj);
    a = CameraArea{};
    const uint8_t *p = data, *e = data + n;
    int32_t version = 0;
    if (!detail::get_i32(p, e, version) || version < 1) return;
    if (!detail::get_bytes(p, e, &a.kind, 4) || !detail::get_bytes(p, e, &a.size, 12) || !detail::get_i32(p, e, a.priority)) return;
    for (float* v : {&a.blend, &a.fov, &a.distance, &a.height, &a.yaw, &a.pitch, &a.ahead, &a.lag}) if (!detail::get_f32(p, e, *v)) return;
    uint8_t flags = 0;
    if (!detail::get_str(p, e, a.object) || !detail::get_bytes(p, e, &flags, 1)) return;
    a.follows = (flags & 1) != 0;
    a.walls   = (flags & 2) != 0;
    a.kind = std::min(a.kind, static_cast<uint32_t>(CameraArea::Rail));
}
inline void register_camera_area_component() {
    register_authorable(with_names<CameraArea>(make_authorable_custom<CameraArea>("Camera Area", &serialize_camera_area, &deserialize_camera_area)));
}

}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::CameraArea)
    GWS_REFLECT_FIELD(size)
    GWS_REFLECT_FIELD(blend)
    GWS_REFLECT_FIELD(fov)
    GWS_REFLECT_FIELD(distance)
    GWS_REFLECT_FIELD(height)
    GWS_REFLECT_FIELD(yaw)
    GWS_REFLECT_FIELD(pitch)
    GWS_REFLECT_FIELD(ahead)
    GWS_REFLECT_FIELD(lag)
GWS_REFLECT_END()
