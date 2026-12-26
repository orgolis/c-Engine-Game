#pragma once

// ============================================================================
// The body that a collider makes, in numbers: its shape, its size and its place. Play makes
// the bodies from it (scene_playback_manager.cpp), and View > Show draws them from it
// (debug_shapes.h), so what is seen is what collides.
// ============================================================================

#include "collider_component.h"
#include "physics/jolt_physics.h"      // free of Jolt
#include "transform.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>

namespace schizo::editor {

/// How large an object is along its axes, negative where it is mirrored: GetWorldScale() has no
/// signs, and a mirrored house was solid where the other half of it would be.
inline glm::vec3 mirrored_size(const schizo::scene::Transform& at) {
    const glm::mat3 is(at.GetWorldMatrix()), turned = glm::mat3_cast(at.GetWorldRotation());
    return {glm::dot(is[0], turned[0]), glm::dot(is[1], turned[1]), glm::dot(is[2], turned[2])};
}

/// False: its shape is a mesh. The caller has the triangles, and places them at `d` in
/// mirrored_size().
inline bool collider_body(const schizo::scene::ColliderComponent& c, const schizo::scene::Transform& at, bool net_client,
                          schizo::physics::BodyDesc& d) {
    using schizo::physics::ShapeType;
    using schizo::physics::MotionType;
    const glm::vec3 world_scale = at.GetWorldScale();
    d.position    = at.GetWorldPosition() + c.GetOffset();
    d.rotation    = at.GetWorldRotation();
    d.friction    = c.GetFriction();
    d.restitution = c.GetBounce();
    d.sensor      = c.IsTrigger();
    // Net clients don't simulate props: theirs go where the host's are, and the local player
    // still runs into them.
    d.motion      = !c.IsSimulated() ? MotionType::Static : net_client ? MotionType::Kinematic : MotionType::Dynamic;
    d.mass        = c.IsSimulated() ? c.GetMass() : 0.0f;
    switch (c.GetShape()) {
        case schizo::scene::ColliderShape::Box:
            d.shape = ShapeType::Box;
            d.half_extents = c.GetHalfExtents() * world_scale;
            return true;
        case schizo::scene::ColliderShape::Sphere:
            d.shape = ShapeType::Sphere;
            d.radius = c.GetRadius() * std::max({world_scale.x, world_scale.y, world_scale.z});
            return true;
        case schizo::scene::ColliderShape::Capsule:
            d.shape  = ShapeType::Capsule;
            d.radius = c.GetRadius() * std::max(world_scale.x, world_scale.z);
            d.height = c.GetHeight() * world_scale.y;   // full cylinder span
            return true;
        case schizo::scene::ColliderShape::Cylinder:
            d.shape  = ShapeType::Cylinder;
            d.radius = c.GetRadius() * std::max(world_scale.x, world_scale.z);
            d.height = c.GetHeight() * world_scale.y;
            return true;
        case schizo::scene::ColliderShape::Plane:
            // Jolt has no infinite plane body: a large, thin box (the authored normal is
            // assumed +Y for ground).
            d.shape = ShapeType::Box;
            d.half_extents = glm::vec3(500.0f, 0.05f, 500.0f);
            return true;
        default:
            return false;
    }
}

/// The player is no body but a character: an upright capsule, whatever its collider's shape.
inline schizo::physics::CharacterDesc player_capsule(const schizo::scene::ColliderComponent& c, const schizo::scene::Transform& at) {
    const glm::vec3 world_scale = at.GetWorldScale();
    schizo::physics::CharacterDesc d;
    d.radius = c.GetRadius() * std::max(world_scale.x, world_scale.z);
    d.height = c.GetShape() == schizo::scene::ColliderShape::Box ? c.GetHalfExtents().y * 2.0f * world_scale.y
                                                                : c.GetHeight() * world_scale.y;
    if (d.height < 0.1f) d.height = 1.2f;
    d.position = at.GetWorldPosition() + c.GetOffset();
    return d;
}

}  // namespace schizo::editor
