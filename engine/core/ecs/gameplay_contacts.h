#pragma once

// ============================================================================
// G0 · Contact Events -- an object that is told what it touches.
// ============================================================================
//
// With this component an object's collider reports each thing it meets and parts
// from, as gameplay events about the object (target):
//
//   contact.begin   instigator: the other object (none for one without gameplay),
//                   value: how fast they came together, in m/s; the segment starts
//                   where they met and goes one metre along the surface's normal,
//                   from the other thing towards this one
//   contact.end     they parted
//
// The other thing may be anything solid: a crate, the ground, the player. A script
// with an On Contact node asks for them on its own. Without either an object costs
// the physics nothing.

#include "authorable_components.h"
#include "components.h"

namespace schizo::ecs {

struct ContactEvents {
    float least_speed = 0.0f;   // m/s: what comes together slower is not told, nor its end
};

inline void register_contact_component() { register_authorable(make_authorable<ContactEvents>("Contact Events")); }

}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::ContactEvents)
    GWS_REFLECT_FIELD(least_speed)
GWS_REFLECT_END()
