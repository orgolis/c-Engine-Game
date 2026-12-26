#pragma once

// ============================================================================
// GAM-12 · Mover -- a door, a lift, a lever, a platform, without a logic graph.
// ============================================================================
//
// It has two places: the one it stands at in the scene (closed), and the one that
// `move` and `turn` lead to (open). Something sets it off, it takes `seconds` for
// the way, and says with an event when it is there. The name of that event is what
// another Mover can wait for: that is how a lever opens a gate.
//
// This is the rule alone. What it takes from the scene (who stands near, what was
// used) and what it gives back (the object's place, its body) is play_movers.cpp.

#include "authorable_components.h"
#include "component_serialize.h"
#include "world.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace schizo::ecs {

struct Mover {
    enum Start : uint32_t {
        Used        = 0,    // with the use key; each use sends it the other way
        SomeoneNear = 1,    // open while a character is within `range`
        SteppedOn   = 2,    // each time a character steps onto it
        Event       = 3,    // only by `event`
        Always      = 4,    // to and fro
    };
    // The way from closed to open, along and about the object's own axes.
    glm::vec3 move{0.0f};             // metres
    glm::vec3 turn{0.0f, 90.0f, 0.0f};// degrees
    glm::vec3 hinge{0.0f};            // what it turns about, in the model's own measure: -0.5 is the left edge of a cube
    float     seconds    = 1.0f;
    uint32_t  start      = Used;
    float     range      = 2.5f;      // metres, for Used and SomeoneNear
    float     back_after = 0.0f;      // seconds that it stays open; 0: until it is set off again
    bool      open       = false;     // where it stands, or is on its way to
    std::string prompt = "Open";
    std::string event;                // sets it off as well: any gameplay event of this name
    std::string opened_event = "mover.open", closed_event = "mover.closed";

    float at = 0.0f;                  // how far it is: 0 closed, 1 open. A saved game keeps it

    // ---- while playing
    float     waited  = 0.0f;
    bool      someone = false;        // near it, or on it, in the last frame
    bool      begun   = false;        // it has had its first frame
    bool      known   = false;        // the four below are set
    glm::vec3 closed_position{0.0f}, last_position{0.0f};
    glm::quat closed_rotation{1, 0, 0, 0}, last_rotation{1, 0, 0, 0};
    uint32_t  by = 0xFFFFFFFFu;       // who set it off
};

struct MoverInput {
    bool set_off = false;             // used, or its event was heard
    bool someone = false;             // near it (SomeoneNear) or on it (SteppedOn)
};
struct MoverStep { bool moved = false, opened = false, closed = false; };

/// One frame of one Mover.
inline MoverStep step_mover(Mover& m, const MoverInput& in, float dt) {
    MoverStep out;
    if (in.set_off) { m.open = !m.open; m.waited = 0.0f; }
    if (m.start == Mover::SomeoneNear && in.someone) m.open = true;
    if (m.start == Mover::SteppedOn && in.someone && !m.someone) m.open = !m.open;
    m.someone = in.someone;

    const float to = m.open ? 1.0f : 0.0f;
    if (m.at != to) {
        const float step = m.seconds > 1e-3f ? dt / m.seconds : 1.0f;
        m.at = m.open ? std::min(1.0f, m.at + step) : std::max(0.0f, m.at - step);
        out.moved = true;
        m.waited = 0.0f;
        if (m.at == to) (m.open ? out.opened : out.closed) = true;
        return out;
    }
    // It is there. Does it go back by itself?
    m.waited = in.someone ? 0.0f : m.waited + dt;
    const bool returns = m.start == Mover::Always || (m.open && (m.start == Mover::SomeoneNear || m.back_after > 0.0f));
    if (returns && m.waited >= m.back_after) { m.open = !m.open; m.waited = 0.0f; }
    return out;
}

/// The way it has gone, from its closed place: slow at both ends.
struct MoverWay { glm::vec3 position; glm::quat rotation; };
inline MoverWay mover_way(const Mover& m, const glm::vec3& scale, float at) {
    const float     e = at * at * (3.0f - 2.0f * at);
    const glm::quat r(glm::radians(m.turn) * e);
    const glm::vec3 pivot = m.hinge * scale;
    return {m.move * e + pivot - r * pivot, r};
}
inline void mover_place(const Mover& m, const glm::vec3& scale, glm::vec3& position, glm::quat& rotation) {
    const MoverWay w = mover_way(m, scale, m.at);
    position = m.closed_position + m.closed_rotation * w.position;
    rotation = glm::normalize(m.closed_rotation * w.rotation);
}
/// It stands here now, and has gone as far as `at` says: where is its closed place?
inline void mover_stands(Mover& m, const glm::vec3& scale, const glm::vec3& position, const glm::quat& rotation) {
    const MoverWay w = mover_way(m, scale, m.at);
    m.closed_rotation = glm::normalize(rotation * glm::inverse(w.rotation));
    m.closed_position = position - m.closed_rotation * w.position;
    m.last_position = position;
    m.last_rotation = rotation;
    m.known = true;
}

/// Doors, lifts and levers to begin with.
enum class MoverKind { SwingDoor, SlidingDoor, AutomaticDoor, Lift, Lever, Platform };
inline Mover mover_like(MoverKind kind) {
    Mover m;
    m.turn = glm::vec3(0.0f);
    switch (kind) {
        case MoverKind::SwingDoor:     m.turn = {0.0f, 90.0f, 0.0f}; m.hinge = {-0.5f, 0.0f, 0.0f}; break;
        case MoverKind::SlidingDoor:   m.move = {1.2f, 0.0f, 0.0f}; break;
        case MoverKind::AutomaticDoor: m.move = {1.2f, 0.0f, 0.0f}; m.seconds = 0.6f; m.start = Mover::SomeoneNear; m.range = 3.0f; m.back_after = 1.0f; break;
        case MoverKind::Lift:          m.move = {0.0f, 4.0f, 0.0f}; m.seconds = 3.0f; m.start = Mover::SteppedOn; m.back_after = 3.0f; break;
        case MoverKind::Lever:         m.turn = {60.0f, 0.0f, 0.0f}; m.hinge = {0.0f, -0.5f, 0.0f}; m.seconds = 0.4f; m.prompt = "Pull";
                                       m.opened_event = m.closed_event = "lever"; break;
        case MoverKind::Platform:      m.move = {6.0f, 0.0f, 0.0f}; m.seconds = 4.0f; m.start = Mover::Always; m.back_after = 1.0f; break;
    }
    return m;
}

inline void serialize_mover(const void* obj, std::vector<uint8_t>& out) {
    const auto& m = *static_cast<const Mover*>(obj);
    for (const glm::vec3* v : {&m.move, &m.turn, &m.hinge}) detail::put_bytes(out, v, 12);
    detail::put_f32(out, m.seconds);
    detail::put_bytes(out, &m.start, 4);
    detail::put_f32(out, m.range);
    detail::put_f32(out, m.back_after);
    const uint8_t open = m.open ? 1 : 0;
    detail::put_bytes(out, &open, 1);
    for (const std::string* s : {&m.prompt, &m.event, &m.opened_event, &m.closed_event}) detail::put_str(out, *s);
    detail::put_f32(out, m.at);
}
inline void deserialize_mover(void* obj, const uint8_t* data, size_t n) {
    auto& m = *static_cast<Mover*>(obj);
    m = Mover{};
    const uint8_t *p = data, *e = data + n;
    for (glm::vec3* v : {&m.move, &m.turn, &m.hinge}) if (!detail::get_bytes(p, e, v, 12)) return;
    if (!detail::get_f32(p, e, m.seconds) || !detail::get_bytes(p, e, &m.start, 4)) return;
    if (!detail::get_f32(p, e, m.range) || !detail::get_f32(p, e, m.back_after)) return;
    uint8_t open = 0;
    if (!detail::get_bytes(p, e, &open, 1)) return;
    m.open = open != 0;
    for (std::string* s : {&m.prompt, &m.event, &m.opened_event, &m.closed_event}) if (!detail::get_str(p, e, *s)) return;
    detail::get_f32(p, e, m.at);
    m.at = std::clamp(m.at, 0.0f, 1.0f);
}

inline void register_mover_component() {
    register_authorable(with_names<Mover>(make_authorable_custom<Mover>("Mover", &serialize_mover, &deserialize_mover)));
}

}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::Mover)
    GWS_REFLECT_FIELD(open)
    GWS_REFLECT_FIELD(move)
    GWS_REFLECT_FIELD(turn)
    GWS_REFLECT_FIELD(hinge)
    GWS_REFLECT_FIELD(seconds)
    GWS_REFLECT_FIELD(range)
    GWS_REFLECT_FIELD(back_after)
GWS_REFLECT_END()
