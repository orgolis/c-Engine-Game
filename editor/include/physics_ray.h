#pragma once

#include "ecs/gameplay_weapons.h"
#include "physics/jolt_physics.h"

#include <glm/glm.hpp>

namespace schizo::editor {

/// Level geometry as a gameplay ray (rounds and abilities stop at walls).
inline schizo::ecs::WorldRayFn physics_world_ray(schizo::physics::PhysicsWorld* pw) {
    return [pw](const glm::vec3& o, const glm::vec3& d, float max_t, float& t, glm::vec3& n) {
        if (!pw) return false;
        const auto hit = pw->raycast(o, d, max_t);
        if (!hit.hit) return false;
        t = hit.distance;
        n = glm::dot(hit.normal, d) < 0.0f ? hit.normal : -hit.normal;
        return true;
    };
}

}  // namespace schizo::editor
