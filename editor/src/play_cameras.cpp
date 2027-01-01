#include "play_cameras.h"

#include "camera_component.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "physics/jolt_physics.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "transform.h"

#include <cmath>
#include <cstdint>
#include <utility>

namespace schizo::editor {

namespace {
constexpr float kStays = 0.25f;      // metres: that far out of its area the player still counts as in it
constexpr float kJump  = 5.0f;       // metres in one frame: it was put there, nothing lags behind that
}  // namespace

std::shared_ptr<schizo::scene::Entity> camera_area_object(const schizo::ecs::CameraArea& area, schizo::scene::Scene& scene,
                                                          const std::shared_ptr<schizo::scene::Entity>& own) {
    if (!area.object.empty()) if (auto named = scene.GetEntityByName(area.object)) return named;
    if (area.kind == schizo::ecs::CameraArea::Fixed && own && !own->GetChildren().empty() && own->GetChildren().front()) return own->GetChildren().front();
    return own;
}

schizo::ecs::CameraAreaScene camera_area_scene(const schizo::ecs::CameraArea& area, schizo::scene::Scene& scene,
                                               const std::shared_ptr<schizo::scene::Entity>& own, const glm::vec3& player) {
    schizo::ecs::CameraAreaScene out;
    out.player = player;
    if (!own) return out;
    out.turned = own->GetTransform()->GetWorldRotation();
    out.stand = {own->GetTransform()->GetWorldPosition(), out.turned, 0.0f};
    if (area.kind != schizo::ecs::CameraArea::Fixed && area.kind != schizo::ecs::CameraArea::Rail) return out;
    const auto object = camera_area_object(area, scene, own);
    if (!object) return out;
    if (area.kind == schizo::ecs::CameraArea::Rail) {
        for (const auto& point : object->GetChildren())
            if (point && point->IsActive()) out.rail.push_back(point->GetTransform()->GetWorldPosition());
        return out;
    }
    out.stand = {object->GetTransform()->GetWorldPosition(), object->GetTransform()->GetWorldRotation(), 0.0f};
    if (const auto lens = std::as_const(*object).GetComponent<schizo::scene::CameraComponent>()) out.stand.fov = lens->GetFOV();
    return out;
}

void PlayCameras::frame(const std::shared_ptr<schizo::scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play, float dt) {
    GWS_PROFILE_ZONE("camera_areas");
    namespace ecs = schizo::ecs;
    auto& w = bridge.world();
    const auto* player = play.GetPlayerEntity();
    if (!scene || !player || !play.IsPlaying() || w.registry().view<ecs::CameraArea>().empty()) {
        if (active_ != 0xFFFFFFFFu) play.SetAreaCamera(nullptr, 0.0f, 0);
        reset();
        return;
    }
    const glm::vec3 at = player->GetTransform()->GetWorldPosition();

    // Where the player is: the highest priority, then the one entered last.
    ecs::Entity best = ecs::null_entity;
    for (const auto e : w.view<ecs::CameraArea>()) {
        auto& area = w.get<ecs::CameraArea>(e);
        const auto object = bridge.object_of(static_cast<std::uint32_t>(e));
        const bool inside = object && object->IsActiveInHierarchy() &&
                            ecs::in_camera_area(area, object->GetTransform()->GetWorldPosition(), object->GetTransform()->GetWorldRotation(), at, area.inside ? kStays : 0.0f);
        if (inside && !area.inside) area.since = ++entered_;
        area.inside = inside;
        if (!inside) continue;
        const auto* other = best == ecs::null_entity ? nullptr : w.try_get<ecs::CameraArea>(best);
        if (!other || area.priority > other->priority || (area.priority == other->priority && area.since > other->since)) best = e;
    }
    if (best == ecs::null_entity) {
        // The way back takes as long as the way there did.
        const auto was = static_cast<ecs::Entity>(active_);
        const auto* area = active_ != 0xFFFFFFFFu && w.valid(was) ? w.try_get<ecs::CameraArea>(was) : nullptr;
        if (active_ != 0xFFFFFFFFu) play.SetAreaCamera(nullptr, area ? area->blend : 0.0f, 0);
        active_ = 0xFFFFFFFFu;
        known_ = false;
        return;
    }
    const auto& area = w.get<ecs::CameraArea>(best);
    const auto  own = bridge.object_of(static_cast<std::uint32_t>(best));

    // A little behind the player, as a difference: the world may be moved meanwhile.
    const glm::vec3 step = known_ ? at - last_ : glm::vec3(0.0f);
    behind_ = known_ && glm::length(step) < kJump && area.lag > 1e-3f ? (behind_ - step) * std::exp(-dt / area.lag) : glm::vec3(0.0f);
    last_ = at;
    known_ = true;

    auto* physics = play.GetPhysicsWorld();
    const ecs::CameraShot shot = ecs::camera_area_shot(area, camera_area_scene(area, *scene, own, at + behind_), [&](const glm::vec3& from, const glm::vec3& along, float far) {
        if (!physics) return -1.0f;
        const auto hit = physics->raycast(from, along, far);
        return hit.hit ? hit.distance : -1.0f;
    });
    const auto number = static_cast<std::uint32_t>(best);
    play.SetAreaCamera(&shot, area.blend, static_cast<std::uint64_t>(number) + 1u);
    active_ = number;
}

}  // namespace schizo::editor
