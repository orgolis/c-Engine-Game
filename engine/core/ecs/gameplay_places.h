#pragma once

// ============================================================================
// Places in the world that the gameplay rules remember beyond a frame: what is
// flying, what burns on the ground, the ledge somebody is climbing onto. When the
// world is moved under the camera (floating origin), they go along; the objects
// themselves are moved in the scene.
// ============================================================================

#include "gameplay_ability_cast.h"
#include "gameplay_movement.h"
#include "gameplay_status.h"
#include "world.h"

#include <glm/glm.hpp>

namespace schizo::ecs {

inline void move_gameplay_places(World& w, const glm::vec3& by) {
    w.each<AbilityShots>([&](Entity, AbilityShots& s) { for (AbilityShot& shot : s.shots) shot.pos += by; });
    w.each<AbilityZones>([&](Entity, AbilityZones& z) { for (AbilityZone& zone : z.zones) zone.pos += by; });
    w.each<Movement>([&](Entity, Movement& m) {
        m.state.mantle_top += by;
        m.state.mantle_rise += by.y;
        m.state.fall_start_y += by.y;
    });
    for (Explosion& e : explosions(w).list) e.at += by;             // waiting for the host
    for (PendingAction& a : pending_actions(w).list) a.at += by;    // waiting for the rules
}

}  // namespace schizo::ecs
