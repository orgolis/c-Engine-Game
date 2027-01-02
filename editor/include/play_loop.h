#pragma once

// ============================================================================
// The game loop's glue in Play (D0): death, loot on the ground, interacting,
// and the player coming back.
// ============================================================================
//
//   - ecs::tick_life decides who died; here the dead get their consequences:
//     loot becomes pickups on the ground (small glowing spheres), a body is
//     hidden after its corpse time, the player respawns -- in the game as it was
//     saved last, or without a save where Play started.
//   - E interacts with the nearest interactable in range (a pickup goes into
//     the inventory); the HUD shows what E would do. A used-up pickup
//     disappears.
//   - Stop puts back what Play hid. (Entities Play created, and the gameplay
//     components Play changed, are put back by Begin/EndPlayMode in main.)

#include "ecs/gameplay_vehicles.h"
#include "ecs/gameplay_interaction.h"
#include "ecs/gameplay_items.h"
#include "ecs/gameplay_life.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "entity_factory.h"
#include "play_goods.h"
#include "play_save.h"
#include "play_settings.h"
#include "scene.h"
#include "scene_playback_manager.h"

#include <glm/glm.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::editor {

class PlayGameLoop {
public:
    bool network_client=false;
    bool managed_players=false;
    std::function<bool(uint32_t)> network_interact;
    std::function<bool()> load_last_save;            // false: nothing was saved or loaded in this game
    struct Hud {
        std::string prompt;          // "E  Pick up Health Potion", empty when nothing is in reach
        bool        player_dead = false;
    };
    const Hud& hud() const { return hud_; }

    void update(float dt, ScenePlaybackManager& play, EcsSceneBridge& bridge,
                const std::shared_ptr<schizo::scene::Scene>& scene, bool interact_pressed) {
        namespace ecs = schizo::ecs;
        hud_.prompt.clear();
        if (!scene || !play.IsPlaying() || play.IsPaused()) return;
        ecs::World& w = bridge.world();
        auto* player = play.GetPlayerEntity();
        const uint32_t pid = player ? bridge.ecs_entity_id(player->GetTransform()) : kNoEcsEntity;
        const ecs::Entity pe = static_cast<ecs::Entity>(pid);
        const bool have_player = pid != kNoEcsEntity && w.valid(pe);
        if (have_player && !start_known_) {
            if (!network_client) ecs::initialize_item_rolls(w, pe);
            if (playtest::Chance::same_each_time() || !ecs::project_stats().items.empty()) rng_ = ecs::Rng(ecs::chance_seed());
            start_known_ = true;
            start_pos_ = player->GetTransform()->GetWorldPosition();
            start_rot_ = player->GetTransform()->GetWorldRotation();
        }

        // Loot spawned last frame gets its gameplay side once the bridge has it.
        for (size_t i = 0; i < pending_loot_.size();) {
            auto ent = scene->GetEntityById(pending_loot_[i].first);
            const uint32_t id = ent ? bridge.ecs_entity_id(ent->GetTransform()) : kNoEcsEntity;
            if (!ent) { pending_loot_.erase(pending_loot_.begin() + i); continue; }
            if (id == kNoEcsEntity || !w.valid(static_cast<ecs::Entity>(id))) { ++i; continue; }
            const auto le = static_cast<ecs::Entity>(id);
            const ecs::ItemInstance& it = pending_loot_[i].second;
            const ecs::ItemDef* d = ecs::find_item(it.def_id);
            ecs::Interactable ia;
            ia.prompt = ui::engine_says("engine.pick_up", {(d ? d->name : it.def_id) + (it.quantity > 1 ? " x" + std::to_string(it.quantity) : "")});
            ia.event = "pickup.loot";
            ia.range = 1.8f;
            ia.consume_on_use = true;
            w.add<ecs::Interactable>(le, ia);
            w.add<ecs::Pickup>(le, ecs::Pickup{it.def_id, it.quantity, it.rarity, it.affixes});
            pending_loot_.erase(pending_loot_.begin() + i);
        }

        // Life and death.
        std::vector<ecs::LifeEvent> events;
        if(!network_client)ecs::tick_life(w, dt, &bridge.events(), rng_, events);
        if(managed_players&&have_player)hud_.player_dead=false; // the room HUD explains raid/duel respawns
        for (const auto& ev : events) {
            auto ent = bridge.object_of(static_cast<uint32_t>(ev.entity));
            const bool is_player = have_player && ev.entity == pe;
            switch (ev.kind) {
                case ecs::LifeEvent::Kind::Died:
                    if (is_player) { hud_.player_dead = true; break; }
                    if (ent) drop_loot(scene, ent->GetTransform()->GetWorldPosition(), ev.loot);
                    break;
                case ecs::LifeEvent::Kind::Removed:
                    if (ent && ent->IsActive()) take_away(ent, play, *scene);
                    break;
                case ecs::LifeEvent::Kind::Respawn:
                    if (is_player) {
                        hud_.player_dead = false;
                        if (!load_last_save || !load_last_save()) play.TeleportPlayer(start_pos_ + play.OriginShift(), start_rot_);
                        // A save made while hurt still comes back alive.
                        if (auto* m = w.try_get<ecs::Mortal>(pe))
                            if (auto* a = w.try_get<ecs::AttributeSet>(pe)) {
                                const auto* h = a->find(m->health);
                                if (h && h->current <= 0.0f) ecs::revive(w, pe, *m, *a);
                            }
                    }
                    break;
            }
        }

        // Interacting: of what is in reach of the player, the thing looked at; what lies
        // beside or behind counts as several times as far away. Who drives uses nothing (E gets them out).
        if (have_player && !hud_.player_dead && !w.has<ecs::Driving>(pe)) {
            const glm::vec3 at = player->GetTransform()->GetWorldPosition();
            const bool sees = play.GetPlaybackCamera() != nullptr;
            const auto aim = play.GetAim();
            const glm::vec3 eye = sees ? aim.from : at, ahead = sees ? aim.along : glm::vec3(0.0f);
            goods_can_be_used(w);
            ecs::Entity best = ecs::null_entity;
            float best_far = 0.0f;
            w.each<ecs::Interactable>([&](ecs::Entity e, ecs::Interactable& it) {
                if (!it.enabled || e == pe) return;
                if (const auto* h = w.try_get<ecs::HarvestNode>(e); h && h->cooldown > 0.0f) return;   // nothing there yet
                auto ent = bridge.object_of(static_cast<uint32_t>(e));
                if (!ent || !ent->IsActiveInHierarchy()) return;
                const glm::vec3 place = ent->GetTransform()->GetWorldPosition(), seen = place - eye;
                const float away = glm::distance(place, at), from_eye = glm::length(seen);
                if (away > it.range) return;
                const float far_off = away * (1.2f - (from_eye > 1e-3f ? glm::dot(seen / from_eye, ahead) : 1.0f));
                if (best == ecs::null_entity || far_off < best_far) { best = e; best_far = far_off; }
            });
            if (best != ecs::null_entity) {
                hud_.prompt = play_settings().button_name("interact") + "  " + game_texts().prompt(w.get<ecs::Interactable>(best).prompt);
                const bool asked = interact_pressed && network_interact && network_interact(static_cast<uint32_t>(best));
                // (A guest's own screen opens here; what is bought there the host does.)
                if (asked && ecs::can_deal_with(w, best) && !w.has<ecs::Talker>(best)) ecs::deal_with(w, pe, best);
                if (interact_pressed && !asked && ecs::interact(w, pe, best, &bridge.events())) {
                    const auto* it = w.try_get<ecs::Interactable>(best);
                    if (it && !it->enabled)
                        if (auto ent = bridge.object_of(static_cast<uint32_t>(best)); ent && ent->IsActive()) take_away(ent, play, *scene);
                }
            }
        }
    }

    /// Stop: the next Play starts afresh.
    void end() {
        pending_loot_.clear();
        start_known_ = false;
        hud_ = Hud{};
    }

    /// An item on the ground, to be picked up.
    void lay_down(const std::shared_ptr<schizo::scene::Scene>& scene, const glm::vec3& at, const schizo::ecs::ItemInstance& item) {
        auto ent = schizo::scene::EntityFactory::CreateSphere(scene, "loot_" + item.def_id, 0.18f, glm::vec4(1.0f, 0.82f, 0.25f, 1.0f));
        if (!ent) return;
        ent->GetTransform()->SetWorldPosition(at);
        pending_loot_.push_back({ent->GetId(), item});
    }

private:
    // Switched off until Stop. Nothing below it may stand in the way any more either.
    static void take_away(const std::shared_ptr<schizo::scene::Entity>& ent, ScenePlaybackManager& play, const schizo::scene::Scene& scene) {
        ent->SetActive(false);
        for (const auto& o : scene.WithAllBelow({ent}).objects) play.RemoveBodyForEntity(o.entity->GetId());
    }

    void drop_loot(const std::shared_ptr<schizo::scene::Scene>& scene, const glm::vec3& where,
                   const std::vector<schizo::ecs::ItemInstance>& loot) {
        for (size_t i = 0; i < loot.size(); ++i) {
            const float a = static_cast<float>(i) * 2.399f;   // spread around the body
            lay_down(scene, where + glm::vec3(std::cos(a) * 0.7f, 0.0f, std::sin(a) * 0.7f), loot[i]);
        }
    }

    Hud hud_;
    schizo::ecs::Rng rng_{0x5eed1234u};
    std::vector<std::pair<uint32_t, schizo::ecs::ItemInstance>> pending_loot_;
    bool      start_known_ = false;
    glm::vec3 start_pos_{0.0f};
    glm::quat start_rot_{1.0f, 0.0f, 0.0f, 0.0f};
};

}  // namespace schizo::editor
