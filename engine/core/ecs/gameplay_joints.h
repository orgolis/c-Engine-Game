#pragma once

// ============================================================================
// PHY-2 · Joint -- what holds two objects together while the physics moves them.
// ============================================================================
//
// The component stands on an object that the physics moves (its Collider is
// simulated) and joins it to another object, or to the world where it stands:
//
//   fixed    the two are as one, until it breaks
//   hinge    turns about an axis: a door, a wheel, a flap
//   slider   goes along an axis: a drawer, a piston
//   spring   keeps its two ends so far apart, more or less stiffly
//   ball     hangs on a point and turns any way: a chain, a lamp
//
// What makes the joints of the physics from it: editor/src/play_joints.cpp. Setting
// `motor_speed` and `motor_force` while playing drives it; the events say when one
// breaks ("joint.break").

#include "authorable_components.h"
#include "component_serialize.h"
#include "world.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace schizo::ecs {

struct ObjectJoint {
    enum Kind : uint32_t { Fixed = 0, Hinge = 1, Slider = 2, Spring = 3, Ball = 4 };
    uint32_t    kind = Hinge;
    uint64_t    other = 0;                 // the object it is joined to, by its permanent ID; 0: the world
    std::string other_name;                // and its name: in a copy or a prefab the one beside it is meant
    glm::vec3   point{0.0f};               // where on this object, in its own measure (half a cube's width is 0.5)
    glm::vec3   other_point{0.0f};         // spring: where on the other one
    glm::vec3   axis{0.0f, 1.0f, 0.0f};    // hinge, slider: along this object's own axes
    bool        limited = false;
    float       least = -90.0f, most = 90.0f;   // hinge: degrees. slider: metres. From where it stands at the start
    float       motor_speed = 0.0f;        // degrees or metres a second
    float       motor_force = 0.0f;        // newton metres or newton; 0: nothing drives it
    float       brake = 0.0f;              // the friction in it, the same measure
    float       length = 0.0f;             // spring: metres at rest; 0: as it is at the start
    float       swings = 2.0f;             // spring: a second; 0: a rod
    float       damping = 0.3f;
    float       holds = 0.0f;              // newton until it breaks; 0: for ever
    bool        collide = false;           // the two push each other as well

    // ---- while playing
    float       at = 0.0f;                 // degrees or metres; spring: how long it is
    float       force = 0.0f;              // newton
    bool        broken = false;
    bool        joined = false;            // this is how it stood then, as the other one sees it (or in the world):
    glm::vec3   began_at{0.0f};            //   a saved game goes on from there, not from how the door stands now
    glm::quat   began_turn{1.0f, 0.0f, 0.0f, 0.0f};
};

inline void serialize_object_joint(const void* obj, std::vector<uint8_t>& out) {
    const auto& j = *static_cast<const ObjectJoint*>(obj);
    detail::put_i32(out, 1);
    detail::put_bytes(out, &j.kind, 4);
    detail::put_bytes(out, &j.other, 8);
    detail::put_str(out, j.other_name);
    for (const glm::vec3* v : {&j.point, &j.other_point, &j.axis}) detail::put_bytes(out, v, 12);
    for (const float v : {j.least, j.most, j.motor_speed, j.motor_force, j.brake, j.length, j.swings, j.damping, j.holds}) detail::put_f32(out, v);
    const uint8_t flags = static_cast<uint8_t>((j.limited ? 1 : 0) | (j.collide ? 2 : 0) | (j.broken ? 4 : 0) | (j.joined ? 8 : 0));
    detail::put_bytes(out, &flags, 1);
    if (!j.joined) return;
    detail::put_bytes(out, &j.began_at, 12);
    detail::put_bytes(out, &j.began_turn, 16);
}
inline void deserialize_object_joint(void* obj, const uint8_t* data, size_t n) {
    auto& j = *static_cast<ObjectJoint*>(obj);
    j = ObjectJoint{};
    const uint8_t *p = data, *e = data + n;
    int32_t version = 0;
    if (!detail::get_i32(p, e, version) || version < 1) return;
    if (!detail::get_bytes(p, e, &j.kind, 4) || !detail::get_bytes(p, e, &j.other, 8) || !detail::get_str(p, e, j.other_name)) return;
    for (glm::vec3* v : {&j.point, &j.other_point, &j.axis}) if (!detail::get_bytes(p, e, v, 12)) return;
    for (float* v : {&j.least, &j.most, &j.motor_speed, &j.motor_force, &j.brake, &j.length, &j.swings, &j.damping, &j.holds}) if (!detail::get_f32(p, e, *v)) return;
    uint8_t flags = 0;
    if (!detail::get_bytes(p, e, &flags, 1)) return;
    j.limited = (flags & 1) != 0;
    j.collide = (flags & 2) != 0;
    j.broken  = (flags & 4) != 0;
    j.joined  = (flags & 8) != 0 && detail::get_bytes(p, e, &j.began_at, 12) && detail::get_bytes(p, e, &j.began_turn, 16);
    j.kind = std::min(j.kind, static_cast<uint32_t>(ObjectJoint::Ball));
}
inline void register_joint_component() {
    register_authorable(with_names<ObjectJoint>(make_authorable_custom<ObjectJoint>("Joint", &serialize_object_joint, &deserialize_object_joint)));
}

}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::ObjectJoint)
    GWS_REFLECT_FIELD(limited)
    GWS_REFLECT_FIELD(least)
    GWS_REFLECT_FIELD(most)
    GWS_REFLECT_FIELD(motor_speed)
    GWS_REFLECT_FIELD(motor_force)
    GWS_REFLECT_FIELD(brake)
    GWS_REFLECT_FIELD(length)
    GWS_REFLECT_FIELD(swings)
    GWS_REFLECT_FIELD(damping)
    GWS_REFLECT_FIELD(holds)
    GWS_REFLECT_FIELD(at)
    GWS_REFLECT_FIELD(force)
    GWS_REFLECT_FIELD(broken)
GWS_REFLECT_END()
