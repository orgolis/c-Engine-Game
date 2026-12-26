#include "play_movers.h"

#include "ecs/gameplay_combat.h"
#include "ecs/gameplay_events.h"
#include "ecs/gameplay_interaction.h"
#include "ecs/gameplay_life.h"
#include "ecs/gameplay_movers.h"
#include "ecs/gameplay_triggers.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "physics/jolt_physics.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "transform.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace {
constexpr const char* kUsed = "mover.use";       // what the use key says to one without an Interactable of its own

/// Where everybody is who can open a door or stand on a lift: the player, the players of an
/// online game, NPCs, and whatever a trigger volume would notice.
std::vector<glm::vec3> everybody(EcsSceneBridge& bridge, const ScenePlaybackManager& play) {
    std::vector<glm::vec3> out;
    auto& w = bridge.world();
    const auto* player = play.GetPlayerEntity();
    if (player) out.push_back(player->GetTransform()->GetWorldPosition());
    std::vector<uint32_t> ids;
    for (const auto e : w.view<ecs::CombatActor>()) ids.push_back(static_cast<uint32_t>(e));
    for (const auto e : w.view<ecs::TriggerActor>()) if (w.get<ecs::TriggerActor>(e).enabled) ids.push_back(static_cast<uint32_t>(e));
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    for (const uint32_t id : ids) {
        const auto object = bridge.object_of(id);
        if (!object || object.get() == player || !object->IsActiveInHierarchy()) continue;
        const auto* mortal = w.try_get<ecs::Mortal>(static_cast<ecs::Entity>(id));
        if (mortal && mortal->dead) continue;
        out.push_back(object->GetTransform()->GetWorldPosition());
    }
    return out;
}
}  // namespace

void PlayMovers::frame(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play, float dt) {
    GWS_PROFILE_ZONE("movers");
    if (listens_ != &bridge) {
        listens_ = &bridge;
        bridge.events().subscribe("*", [this, &bridge](const ecs::GameplayEvent& ev) {
            if (!bridge.world().registry().view<ecs::Mover>().empty())
                heard_.push_back({ev.name, static_cast<uint32_t>(ev.target), static_cast<uint32_t>(ev.instigator)});
        });
    }
    if (!scene || !play.IsPlaying() || play.IsPaused() || play.IsGamePaused() || dt <= 0.0f) return;
    auto& w = bridge.world();
    std::vector<Heard> heard = std::exchange(heard_, {});
    if (w.registry().view<ecs::Mover>().empty() || play.IsNetClientMode()) return;

    // In the order of the scene's objects: the same in every run.
    std::vector<std::pair<uint32_t, ecs::Entity>> all;
    bool asks_who = false;
    for (const auto e : w.view<ecs::Mover>()) {
        const auto object = bridge.object_of(static_cast<uint32_t>(e));
        if (!object || !object->IsActiveInHierarchy() || object.get() == play.GetPlayerEntity()) continue;
        all.emplace_back(object->GetId(), e);
        const uint32_t start = w.get<ecs::Mover>(e).start;
        asks_who = asks_who || start == ecs::Mover::SomeoneNear || start == ecs::Mover::SteppedOn;
    }
    std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const std::vector<glm::vec3> who = asks_who ? everybody(bridge, play) : std::vector<glm::vec3>{};

    for (const auto& [id, e] : all) {
        const auto object = scene->GetEntityById(id);
        if (!object) continue;
        auto* t = object->GetTransform();
        // (Adding one can move the Movers in memory: before anything holds one.)
        if (const auto& m = w.get<ecs::Mover>(e); m.start == ecs::Mover::Used && !w.has<ecs::Interactable>(e)) {
            ecs::Interactable use;
            use.prompt = m.prompt;
            use.event  = kUsed;
            use.range  = m.range;
            w.add<ecs::Interactable>(e, use);
        }
        auto& m = w.get<ecs::Mover>(e);
        const glm::vec3 scale = t->GetLocalScale();
        // The first frame, or somebody else has put it somewhere: that is its way from now on.
        if (!m.known || t->GetLocalPosition() != m.last_position || t->GetLocalRotation() != m.last_rotation)
            ecs::mover_stands(m, scale, t->GetLocalPosition(), t->GetLocalRotation());

        ecs::MoverInput in;
        const auto* use = w.try_get<ecs::Interactable>(e);
        for (const Heard& h : heard) {
            const bool used = m.start == ecs::Mover::Used && use && h.target == static_cast<uint32_t>(e) && h.name == use->event;
            if (!used && (m.event.empty() || h.name != m.event)) continue;
            in.set_off = !in.set_off;
            m.by = h.by;
        }
        if (m.start == ecs::Mover::SomeoneNear) {
            // From its closed place: a sliding door that has gone aside is still this door.
            const auto parent = object->GetParent();
            const glm::vec3 at = parent ? glm::vec3(parent->GetTransform()->GetWorldMatrix() * glm::vec4(m.closed_position, 1.0f)) : m.closed_position;
            in.someone = std::any_of(who.begin(), who.end(), [&](const glm::vec3& p) { return glm::distance(p, at) <= m.range; });
        } else if (m.start == ecs::Mover::SteppedOn) {
            glm::vec3 lo, hi;
            auto* physics = play.GetPhysicsWorld();
            if (physics && physics->body_box(play.BodyForEntity(id), lo, hi))
                in.someone = std::any_of(who.begin(), who.end(), [&](const glm::vec3& p) {      // (somebody's place is at the feet, or in the middle)
                    return p.x >= lo.x && p.x <= hi.x && p.z >= lo.z && p.z <= hi.z && p.y >= hi.y - 0.3f && p.y <= hi.y + 2.0f;
                });
        }

        const bool starts_open = m.open && m.at == 0.0f && !in.set_off && m.waited == 0.0f && !m.someone && !in.someone && m.start != ecs::Mover::Always;
        ecs::MoverStep step;
        if (starts_open && !m.begun) { m.at = 1.0f; step.moved = true; }
        else step = ecs::step_mover(m, in, dt);
        m.begun = true;
        if (step.moved) {
            glm::vec3 position;
            glm::quat rotation;
            ecs::mover_place(m, scale, position, rotation);
            t->SetLocalPosition(position);
            t->SetLocalRotation(rotation);
            m.last_position = t->GetLocalPosition();
            m.last_rotation = t->GetLocalRotation();
            play.CarryObject(*object);
        }
        if (step.opened || step.closed) {
            ecs::GameplayEvent ev;
            ev.name       = step.opened ? m.opened_event : m.closed_event;
            ev.instigator = static_cast<ecs::Entity>(m.by);
            ev.target     = e;
            ev.value      = step.opened ? 1.0f : 0.0f;
            if (!ev.name.empty()) bridge.events().publish(ev);
        }
    }
}

}  // namespace schizo::editor
