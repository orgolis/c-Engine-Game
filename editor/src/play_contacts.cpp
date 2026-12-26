#include "play_contacts.h"

#include "ecs/gameplay_contacts.h"
#include "ecs/gameplay_events.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "physics/jolt_physics.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_playback_manager.h"

#include <cstdint>
#include <memory>
#include <utility>

namespace schizo::editor {

void PlayContacts::frame(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play) {
    GWS_PROFILE_ZONE("contacts");
    auto* physics = play.GetPhysicsWorld();
    if (!physics) return;
    auto& w = bridge.world();
    w.each<ecs::ContactEvents>([&](ecs::Entity e, ecs::ContactEvents&) {
        if (const auto object = bridge.object_of(static_cast<uint32_t>(e))) physics->watch_contacts(play.BodyForEntity(object->GetId()));
    });

    const auto gameplay = [&](const scene::Entity* object) {
        const uint32_t id = object ? bridge.ecs_entity_id(object->GetTransform()) : kNoEcsEntity;
        return id == kNoEcsEntity ? ecs::Entity(ecs::null_entity) : static_cast<ecs::Entity>(id);
    };
    const auto of_body = [&](uint32_t body) {
        const uint32_t object = play.EntityForBody(body);
        const auto found = object && scene ? scene->GetEntityById(object) : nullptr;
        return gameplay(found.get());
    };
    // `self` hears that `other` met it; the normal goes from `other` to `self`.
    const auto tell = [&](uint32_t self_body, uint32_t other_body, ecs::Entity other, const physics::Contact& c, const glm::vec3& normal) {
        const ecs::Entity self = of_body(self_body);
        if (self == ecs::null_entity) return;
        const auto* asks = w.try_get<ecs::ContactEvents>(self);
        if (!asks) return;
        const std::pair<uint32_t, uint32_t> pair{static_cast<uint32_t>(self), other_body};
        if (c.begin && c.speed < asks->least_speed) { quiet_.insert(pair); return; }
        if (!c.begin && quiet_.erase(pair)) return;
        ecs::GameplayEvent ev;
        ev.name = c.begin ? "contact.begin" : "contact.end";
        ev.instigator = other;
        ev.target = self;
        ev.value = c.speed;
        ev.segment = {c.point, c.point + normal, true};
        bridge.events().publish(ev);
    };
    for (const physics::Contact& c : physics->take_contacts()) {
        if (c.character != 0xFFFFFFFFu) {
            const bool player = c.character == play.PlayerCharacter();
            tell(c.a, 0xFFFFFFFFu - c.character, player ? gameplay(play.GetPlayerEntity()) : ecs::Entity(ecs::null_entity), c, -c.normal);
            continue;
        }
        tell(c.a, c.b, of_body(c.b), c, -c.normal);
        tell(c.b, c.a, of_body(c.a), c, c.normal);
    }
}

}  // namespace schizo::editor
