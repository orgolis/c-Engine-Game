#include "play_joints.h"

#include "collider_component.h"
#include "ecs/gameplay_events.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "physics/jolt_physics.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "transform.h"

#include <glm/gtc/quaternion.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace schizo::editor {

void PlayJoints::frame(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play) {
    GWS_PROFILE_ZONE("joints");
    namespace ecs = schizo::ecs;
    auto* physics = play.GetPhysicsWorld();
    auto& w = bridge.world();
    if (!scene || !physics || !play.IsPlaying() || play.IsNetClientMode() || w.registry().view<ecs::ObjectJoint>().empty()) return;
    if (world_ != physics->instance_serial()) { reset(); world_ = physics->instance_serial(); }

    const auto entity_of = [&](const scene::Entity* object) {
        const uint32_t id = object ? bridge.ecs_entity_id(object->GetTransform()) : kNoEcsEntity;
        return id == kNoEcsEntity ? ecs::Entity(ecs::null_entity) : static_cast<ecs::Entity>(id);
    };
    for (const auto& [broken, force] : physics->take_broken_joints()) {
        const auto it = std::find_if(made_.begin(), made_.end(), [&, id = broken](const auto& m) { return m.second == id; });
        if (it == made_.end()) continue;
        const auto e = static_cast<ecs::Entity>(it->first);
        made_.erase(it);
        auto* joint = w.valid(e) ? w.try_get<ecs::ObjectJoint>(e) : nullptr;
        if (!joint) continue;
        joint->broken = true;
        joint->force = 0.0f;
        const auto own = bridge.object_of(static_cast<std::uint32_t>(e));
        ecs::GameplayEvent ev;
        ev.name = "joint.break";
        ev.target = e;
        ev.instigator = own ? entity_of(joint_partner(*joint, *scene, *own).get()) : ecs::Entity(ecs::null_entity);
        ev.value = force;
        bridge.events().publish(ev);
    }

    // In the order of the scene's objects: the same in every run.
    std::vector<std::pair<std::uint32_t, ecs::Entity>> all;
    for (const auto e : w.view<ecs::ObjectJoint>())
        if (const auto object = bridge.object_of(static_cast<std::uint32_t>(e)); object && object->IsActiveInHierarchy()) all.emplace_back(object->GetId(), e);
    std::sort(all.begin(), all.end());

    const auto once = [&](std::uint32_t id, const scene::Entity& who, const std::string& what) { if (told_.insert(id).second) spdlog::warn("[joint] '{}' {}", who.GetName(), what); };
    for (const auto& [object_id, e] : all) {
        auto& j = w.get<ecs::ObjectJoint>(e);
        const auto number = static_cast<std::uint32_t>(e);
        const bool turns = j.kind == ecs::ObjectJoint::Hinge;
        const float unit = turns ? glm::radians(1.0f) : 1.0f;
        if (const auto it = made_.find(number); it != made_.end()) {
            if (physics->has_joint(it->second)) {
                physics->drive_joint(it->second, j.motor_speed * unit, j.motor_force);
                const auto now = physics->joint_state(it->second);
                j.at = now.at / unit;
                j.force = now.force;
                continue;
            }
            made_.erase(it);         // one of its bodies went
        }
        if (j.broken) continue;
        const auto own = scene->GetEntityById(object_id);
        const auto other = joint_partner(j, *scene, *own);
        if (!other && (j.other || !j.other_name.empty())) {
            once(number, *own, "is joined to '" + j.other_name + "', which is not in the scene");
            continue;
        }
        physics::JointDesc d;
        d.a = play.BodyForEntity(object_id);
        d.b = other ? play.BodyForEntity(other->GetId()) : physics::kInvalidBody;
        if (d.a == physics::kInvalidBody || (other && d.b == physics::kInvalidBody)) {
            // (In a large world the bodies come one after the other.)
            if (!(own->GetComponent<scene::ColliderComponent>() && (!other || other->GetComponent<scene::ColliderComponent>())))
                once(number, *own, "cannot be joined: both objects need a Collider");
            continue;
        }
        const auto moves = [&](physics::BodyId id) { return id != physics::kInvalidBody && (physics->is_dynamic(id) || physics->held(id)); };
        if (!moves(d.a) && !moves(d.b)) {
            once(number, *own, "is joined, but the physics moves neither of the two: make its Collider dynamic");
            continue;
        }

        // How it stood when they were joined: now, or in the game this one goes on from.
        const auto* t = own->GetTransform();
        const glm::vec3 from = other ? other->GetTransform()->GetWorldPosition() : play.OriginShift();
        const glm::quat seen = other ? other->GetTransform()->GetWorldRotation() : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        if (!j.joined) {
            j.joined = true;
            j.began_at = glm::inverse(seen) * (t->GetWorldPosition() - from);
            j.began_turn = glm::normalize(glm::inverse(seen) * t->GetWorldRotation());
        }
        const glm::vec3 at = from + seen * j.began_at;
        const glm::quat turn = glm::normalize(seen * j.began_turn);
        const auto collider = std::as_const(*own).GetComponent<scene::ColliderComponent>();
        d.begun = true;
        d.began_at = at + (collider ? collider->GetOffset() : glm::vec3(0.0f));
        d.began_turn = turn;
        d.kind = j.kind;
        d.point = at + turn * (t->GetWorldScale() * j.point);
        d.axis = turn * (glm::length(j.axis) > 1e-5f ? glm::normalize(j.axis) : glm::vec3(0.0f, 1.0f, 0.0f));
        d.far_end = other ? from + seen * (other->GetTransform()->GetWorldScale() * j.other_point) : play.OriginShift() + j.other_point;
        d.limited = j.limited;
        d.least = std::min(j.least, 0.0f) * unit;
        d.most = std::max(j.most, 0.0f) * unit;
        d.motor_speed = j.motor_speed * unit;
        d.motor_force = j.motor_force;
        d.brake = j.brake;
        d.length = j.length > 0.0f ? j.length : -1.0f;
        d.swings = j.swings;
        d.damping = j.damping;
        d.holds = j.holds;
        d.collide = j.collide;
        if (const auto made = physics->add_joint(d); made != physics::kNoJoint) made_[number] = made;
    }
    // Whose component or object is gone.
    for (auto it = made_.begin(); it != made_.end();) {
        const auto e = static_cast<ecs::Entity>(it->first);
        if (w.valid(e) && w.has<ecs::ObjectJoint>(e)) { ++it; continue; }
        physics->remove_joint(it->second);
        it = made_.erase(it);
    }
}

}  // namespace schizo::editor
