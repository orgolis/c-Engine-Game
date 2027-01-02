// ============================================================
// Editor ScriptApi implementation — see script_api_editor.h
// ============================================================

#include "enemy_types.h"
#include "ecs/gameplay_behavior.h"
#include "script_api_editor.h"
#include "asset_path_util.h"     // utf8_path

#include "ability_objects.h"
#include "play_map.h"
#include "play_building.h"
#include "play_save.h"           // play_message
#include "play_ui.h"             // the project's UI documents in Play
#include "play_wind.h"           // Play's wind and foliage pushers (0.9.13)
#include "object_properties.h"
#include "play_settings.h"       // controls and settings
#include "ecs/gameplay_ability_cast.h"   // learn_skill, set_skill_tree
#include "ecs/gameplay_perks.h"         // statuses and perks by id (0.8.68)
#include "ecs/gameplay_melee.h"
#include "ecs/gameplay_gear_actions.h"
#include "biome_water.h"
#include "command_palette.h"
#include "editor_extensions.h"
#include "ecs/gameplay_contacts.h"
#include "play_sequences.h"
#include "scene_playback_manager.h"
#include "ecs_bridge.h"

#include "scene.h"
#include "entity.h"
#include "transform.h"
#include "entity_factory.h"
#include "mesh_component.h"
#include "mesh_renderer_component.h"
#include "collider_component.h"
#include "audio_components.h"
#include "script_component.h"       // Stage 12 script params (get_param_*)
#include "physics/jolt_physics.h"   // Stage 4 — Jolt-backed PhysicsWorld

// Gameplay ECS (G0–G4) — scripts drive these via the ECS bridge.
#include "ecs/world.h"
#include "ecs/gameplay_attributes.h"
#include "ecs/gameplay_tags.h"
#include "ecs/gameplay_effects.h"
#include "ecs/gameplay_damage.h"
#include "ecs/gameplay_abilities.h"
#include "ecs/gameplay_state_machine.h"
#include "ecs/gameplay_progression.h"
#include "ecs/gameplay_skills.h"
#include "ecs/gameplay_social.h"
#include "ecs/gameplay_items.h"
#include "ecs/gameplay_inventory.h"
#include "ecs/gameplay_interaction.h"
#include "ecs/gameplay_weapons.h"
#include "ecs/gameplay_vehicles.h"
#include "ecs/gameplay_survival.h"
#include "ecs/gameplay_events.h"        // GameplayEvent (emit_event)

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <glm/gtc/quaternion.hpp>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <cstdint>

namespace schizo::editor {

namespace {
int copy_out(const std::string& s, char* out, int size);

inline EditorScriptCtx* C(void* ctx) { return static_cast<EditorScriptCtx*>(ctx); }

std::shared_ptr<schizo::scene::Entity> ent_of(void* ctx, uint32_t e) {
    auto* c = C(ctx);
    return (c->scene && e) ? c->scene->GetEntityById(e) : nullptr;
}

// An extension changes this object now (EditorScriptCtx::before_change); in a game it is nothing.
void changes(void* ctx, uint32_t e) {
    if (auto* c = C(ctx); c->before_change) c->before_change(e);
}

// ---- logging ----
void api_log(void*, const char* msg) { spdlog::info("[script] {}", msg); }

// ---- entities / transforms ----
uint32_t api_find(void* ctx, const char* name) {
    auto* c = C(ctx);
    if (!c->scene || !name) return 0;
    auto e = c->scene->GetEntityByName(name);
    return e ? e->GetId() : 0;
}
bool api_get_pos(void* ctx, uint32_t e, float out[3]) {
    auto ent = ent_of(ctx, e);
    if (!ent) return false;
    const glm::vec3 p = ent->GetTransform()->GetWorldPosition();
    out[0] = p.x; out[1] = p.y; out[2] = p.z;
    return true;
}
void api_set_pos(void* ctx, uint32_t e, const float p[3]) {
    auto* c = C(ctx);
    if(c->network_force&&c->network_force(e,p,2))return;
    if (c->playback && c->playback->IsPlaying())
        if (auto* player = c->playback->GetPlayerEntity(); player && player->GetId() == e) {
            c->playback->TeleportPlayer(glm::vec3(p[0],p[1],p[2]), player->GetTransform()->GetWorldRotation());
            return;
        }
    if (auto ent = ent_of(ctx, e)) {
        changes(ctx, e);
        ent->GetTransform()->SetWorldPosition(glm::vec3(p[0], p[1], p[2]));
        if (c->playback) c->playback->CarryObject(*ent);
    }
}
bool api_get_rot(void* ctx, uint32_t e, float out[3]) {
    auto ent = ent_of(ctx, e);
    if (!ent) return false;
    const glm::vec3 r = glm::degrees(glm::eulerAngles(ent->GetTransform()->GetWorldRotation()));
    out[0] = r.x; out[1] = r.y; out[2] = r.z;
    return true;
}
void api_set_rot(void* ctx, uint32_t e, const float deg[3]) {
    if (auto ent = ent_of(ctx, e)) {
        changes(ctx, e);
        ent->GetTransform()->SetWorldRotation(
            glm::quat(glm::radians(glm::vec3(deg[0], deg[1], deg[2]))));
        if (auto* c = C(ctx); c->playback) c->playback->CarryObject(*ent);
    }
}
bool api_get_scale(void* ctx, uint32_t e, float out[3]) {
    auto ent = ent_of(ctx, e);
    if (!ent) return false;
    const glm::vec3 s = ent->GetTransform()->GetLocalScale();
    out[0] = s.x; out[1] = s.y; out[2] = s.z;
    return true;
}
void api_set_scale(void* ctx, uint32_t e, const float s[3]) {
    if (auto ent = ent_of(ctx, e)) {
        changes(ctx, e);
        ent->GetTransform()->SetLocalScale(glm::vec3(s[0], s[1], s[2]));
    }
}

// ---- input ----
bool accepts_gameplay_input(const EditorScriptCtx* c, bool movement_or_combat = true) {
    if (!c || (!c->window && !c->test_holds)) return false;
    if (movement_or_combat && c->playback && c->bridge)
        if (auto* player = c->playback->GetPlayerEntity()) {
            const auto id = c->bridge->ecs_entity_id(player->GetTransform());
            if (id != kNoEcsEntity)
                if (auto* tags = c->bridge->world().try_get<schizo::ecs::GameplayTags>(static_cast<schizo::ecs::Entity>(id));
                    tags && tags->has("status.stunned")) return false;
        }
    // Editor extensions may use input outside Play mode. During Play, however,
    // cursor capture is the single source of truth for gameplay focus: Escape
    // releases it and every script sees neutral input until the scene is clicked.
    return !c->playback || !c->playback->IsPlaying() ||
           c->playback->IsCursorCaptured() || c->playback->UiHasInput();
}

bool api_key_down(void* ctx, int key) {
    auto* c = C(ctx);
    // A key that just ended a rebinding (Esc cancelling it) is not the game's yet.
    if (key == schizo::editor::play_settings().swallowed_key) return false;
    if (!accepts_gameplay_input(c, key != GLFW_KEY_ESCAPE)) return false;
    // The backend queues press/release separately even for a tap completed
    // between polls. Every listening script sees the same menu press.
    const bool menu_press = key == GLFW_KEY_ESCAPE && play_input().is(schizo::playtest::TapeFrame::EscapeTapped,
                            ImGui::GetCurrentContext() && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    return menu_press || (key == GLFW_KEY_ESCAPE && c->pad_escape) || key == c->simulated_key ||
           (c->test_holds && c->test_holds(key)) || play_input().down(key);
}
bool api_mouse_down(void* ctx, int button) {
    auto* c = C(ctx);
    if (!accepts_gameplay_input(c)) return false;
    return (c->test_holds && c->test_holds(schizo::input::kMouseButton + button)) ||
           play_input().down(schizo::input::kMouseButton + button);
}
void api_mouse_delta(void* ctx, float out[2]) {
    auto* c = C(ctx);
    if (!accepts_gameplay_input(c)) {
        out[0] = 0.0f;
        out[1] = 0.0f;
        return;
    }
    out[0] = c->mouse_dx; out[1] = c->mouse_dy;
}

// ---- spawn / destroy ----
uint32_t spawn(void* ctx, int shape, const float pos[3], float size,
                   const float rgba[4], int dynamic) {
    auto* c = C(ctx);
    if (!c->scene) return 0;
    static std::atomic<uint32_t> counter{0};
    const std::string name = "script_" + std::string(shape == 1 ? "sphere_" : "cube_") +
                             std::to_string(counter++);
    const glm::vec4 col(rgba[0], rgba[1], rgba[2], rgba[3]);
    std::shared_ptr<schizo::scene::Entity> ent;
    if (shape == 1)
        ent = schizo::scene::EntityFactory::CreateSphere(c->scene, name, size * 0.5f, col);
    else
        ent = schizo::scene::EntityFactory::CreateCube(c->scene, name, size, col);
    if (!ent) return 0;
    ent->GetTransform()->SetWorldPosition(glm::vec3(pos[0], pos[1], pos[2]));
    if (dynamic) {
        auto colc = ent->GetComponent<schizo::scene::ColliderComponent>();
        if (!colc)
            colc = ent->AddComponent<schizo::scene::ColliderComponent>(
                shape == 1 ? schizo::scene::ColliderShape::Sphere
                           : schizo::scene::ColliderShape::Box);
        if (colc) {
            colc->SetDynamic(true);
            colc->SetMass(1.0f);
            if (shape == 1) colc->SetRadius(size * 0.5f);
            else            colc->SetHalfExtents(glm::vec3(size * 0.5f));
        }
        // Live body when spawned during play (the world was built at play start).
        if (c->playback && c->playback->IsPlaying())
            c->playback->AddRuntimeBody(ent);
    }
    return ent->GetId();
}
uint32_t api_spawn(void* ctx, int shape, const float pos[3], float size, const float rgba[4], int dynamic) {
    uint32_t made = 0;
    const auto make = [&] { made = spawn(ctx, shape, pos, size, rgba, dynamic); };
    if (auto* c = C(ctx); c->make_objects) c->make_objects(make);
    else make();
    return made;
}
uint32_t api_spawn_prefab(void* ctx, const char* prefab, const float pos[3], float yaw) {
    auto* c = C(ctx);
    if (prefab && pos && std::isfinite(yaw) && c->place_prefab && !(c->playback && c->playback->IsPlaying()))
        return c->place_prefab(prefab, glm::vec3(pos[0], pos[1], pos[2]), glm::angleAxis(glm::radians(yaw), glm::vec3(0, 1, 0)));
    if (!prefab || !pos || !c->bridge || !c->playback || !std::isfinite(yaw)) return 0;
    const auto root = schizo::editor::place_prefab(c->scene, *c->bridge, *c->playback, prefab, glm::vec3(pos[0], pos[1], pos[2]),
                                                   glm::angleAxis(glm::radians(yaw), glm::vec3(0, 1, 0)));
    return root ? root->GetId() : 0;
}
void api_destroy(void* ctx, uint32_t e) {
    auto* c = C(ctx);
    auto ent = ent_of(ctx, e);
    if (!ent) return;
    if (c->remove_object && !(c->playback && c->playback->IsPlaying())) { c->remove_object(e); return; }
    for (const auto& o : c->scene->RemoveEntities({ent}).objects)
        if (c->playback) c->playback->RemoveBodyForEntity(o.entity->GetId());
}

// ---- physics ----
void api_set_velocity(void* ctx, uint32_t e, const float v[3]) {
    auto* c = C(ctx);
    if(c->network_force&&c->network_force(e,v,0))return;
    if (!c->playback) return;
    if (auto* player = c->playback->GetPlayerEntity(); player && player->GetId() == e) {
        c->playback->LaunchPlayer(glm::vec3(v[0], v[1], v[2]));
        return;
    }
    auto* pw = c->playback->GetPhysicsWorld();
    const uint32_t body = c->playback->BodyForEntity(e);
    if (pw && body != 0xFFFFFFFFu)
        pw->set_linear_velocity(body, glm::vec3(v[0], v[1], v[2]));
}
void api_add_impulse(void* ctx, uint32_t e, const float i[3]) {
    auto* c = C(ctx);
    if(c->network_force&&c->network_force(e,i,1))return;
    if (!c->playback) return;
    if (auto* player = c->playback->GetPlayerEntity(); player && player->GetId() == e) {
        c->playback->LaunchPlayer(c->playback->GetPlayerMovementState().velocity + glm::vec3(i[0], i[1], i[2]));
        return;
    }
    auto* pw = c->playback->GetPhysicsWorld();
    const uint32_t body = c->playback->BodyForEntity(e);
    if (pw && body != 0xFFFFFFFFu)
        pw->add_impulse(body, glm::vec3(i[0], i[1], i[2]));
}
bool api_raycast(void* ctx, const float origin[3], const float dir[3], float max_dist,
                 float out_pos[3], uint32_t* out_entity) {
    auto* c = C(ctx);
    if (!c->playback) return false;
    auto* pw = c->playback->GetPhysicsWorld();
    if (!pw) return false;
    const auto hit = pw->raycast(glm::vec3(origin[0], origin[1], origin[2]),
                                 glm::vec3(dir[0], dir[1], dir[2]), max_dist);
    if (!hit.hit) return false;
    out_pos[0] = hit.position.x; out_pos[1] = hit.position.y; out_pos[2] = hit.position.z;
    if (out_entity) *out_entity = c->playback->EntityForBody(hit.body);
    return true;
}

// ---- rendering ----
void api_set_color(void* ctx, uint32_t e, const float rgba[4]) {
    if (auto ent = ent_of(ctx, e))
        if (auto mr = ent->GetComponent<schizo::scene::MeshRendererComponent>()) {
            changes(ctx, e);
            if (auto* play = C(ctx)->playback) play->KeepForStop(ent);
            mr->SetColor(glm::vec4(rgba[0], rgba[1], rgba[2], rgba[3]));
        }
}
void api_set_emissive(void* ctx, uint32_t e, const float rgb[3], float intensity) {
    if (auto ent = ent_of(ctx, e))
        if (auto mr = ent->GetComponent<schizo::scene::MeshRendererComponent>()) {
            changes(ctx, e);
            if (auto* play = C(ctx)->playback) play->KeepForStop(ent);
            mr->SetEmissive(glm::vec3(rgb[0], rgb[1], rgb[2]));
            mr->SetEmissiveIntensity(intensity);
        }
}

// ---- audio ----
void api_audio_play(void* ctx, uint32_t e) {
    if (auto ent = ent_of(ctx, e))
        if (auto src = ent->GetComponent<schizo::scene::AudioSourceComponent>())
            src->SetPlaying(true);
}
void api_audio_stop(void* ctx, uint32_t e) {
    if (auto ent = ent_of(ctx, e))
        if (auto src = ent->GetComponent<schizo::scene::AudioSourceComponent>())
            src->SetPlaying(false);
}

// ---- gameplay (G0–G4): map a scene id -> its ECS entity via the bridge ----
namespace ecs = schizo::ecs;

// Resolve a script entity id to (world, ecs entity). Returns false if unmapped.
bool gp_entity(void* ctx, uint32_t e, ecs::World*& w, ecs::Entity& out) {
    auto* c = C(ctx);
    if (!c->bridge || !c->scene || !e) return false;
    auto ent = c->scene->GetEntityById(e);
    if (!ent) return false;
    const uint32_t id = c->bridge->ecs_entity_id(ent->GetTransform());
    if (id == kNoEcsEntity) return false;
    w = &c->bridge->world();
    out = static_cast<ecs::Entity>(id);
    return true;
}

float api_get_attribute(void* ctx, uint32_t e, const char* name) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !name) return 0.0f;
    auto* a = w->try_get<ecs::AttributeSet>(ent);
    if (a && std::strcmp(name, "MaxHealth") == 0 && !a->find(name))
        if (const auto* health = a->find("Health")) return health->max;
    return a ? a->get(name) : 0.0f;
}
void api_set_attribute(void* ctx, uint32_t e, const char* name, float value) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !name) return;
    if (auto* a = w->try_get<ecs::AttributeSet>(ent)) a->set(name, value);
}
void api_adjust_attribute(void* ctx, uint32_t e, const char* name, float delta) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !name) return;
    if (auto* a = w->try_get<ecs::AttributeSet>(ent)) a->adjust(name, delta);
}
bool api_has_tag(void* ctx, uint32_t e, const char* tag) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !tag) return false;
    auto* g = w->try_get<ecs::GameplayTags>(ent);
    return g && g->has(tag);
}
void api_add_tag(void* ctx, uint32_t e, const char* tag) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !tag) return;
    if (!w->has<ecs::GameplayTags>(ent)) w->add<ecs::GameplayTags>(ent, ecs::GameplayTags{});
    w->get<ecs::GameplayTags>(ent).add(tag);
}
void api_remove_tag(void* ctx, uint32_t e, const char* tag) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !tag) return;
    if (auto* g = w->try_get<ecs::GameplayTags>(ent)) g->remove_exact(tag);
}
float api_apply_damage(void* ctx, uint32_t e, float amount, const char* type) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return 0.0f;
    return ecs::apply_damage(*w, ent, ecs::DamageInfo{amount, type ? type : ""});
}
void api_apply_heal(void* ctx, uint32_t e, const char* attribute, float amount) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return;
    ecs::apply_effect(*w, ent, ecs::make_instant("Heal", attribute ? attribute : "Health", amount));
}
bool api_activate_ability(void* ctx, uint32_t e, int index, uint32_t target) {
    ecs::World* w; ecs::Entity caster;
    if (!gp_entity(ctx, e, w, caster) || index < 0) return false;
    ecs::Entity tgt = ecs::null_entity;
    if (target) { ecs::World* tw; ecs::Entity te; if (gp_entity(ctx, target, tw, te) && tw == w) tgt = te; }
    return ecs::try_activate_ability(*w, caster, static_cast<size_t>(index), tgt);
}
void api_grant_xp(void* ctx, uint32_t e, float amount) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return;
    ecs::grant_xp(*w, ent, amount, &C(ctx)->bridge->events());
    if(C(ctx)->network_xp)C(ctx)->network_xp(e,amount);
}
int api_get_level(void* ctx, uint32_t e) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return 0;
    auto* p = w->try_get<ecs::Progression>(ent);
    return p ? p->level : 0;
}
bool api_unlock_skill(void* ctx, uint32_t e, const char* node_id) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !node_id) return false;
    return ecs::learn_skill(*w, ent, node_id, &C(ctx)->bridge->events());   // its abilities onto the bar too
}
bool api_send_state_event(void* ctx, uint32_t e, const char* event) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !event) return false;
    auto* sm = w->try_get<ecs::StateMachine>(ent);
    return sm && ecs::send_state_event(*w, ent, *sm, event, &C(ctx)->bridge->events());
}
bool api_in_state(void* ctx, uint32_t e, const char* state) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !state) return false;
    auto* sm = w->try_get<ecs::StateMachine>(ent);
    return sm && sm->current == state;
}
int api_add_item(void* ctx, uint32_t e, const char* def_id, int qty) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !def_id) return qty;
    if (!w->has<ecs::Inventory>(ent)) w->add<ecs::Inventory>(ent, ecs::Inventory{});
    return ecs::inventory_add(w->get<ecs::Inventory>(ent), ecs::ItemInstance{def_id, qty, 0, {}});
}
int api_item_count(void* ctx, uint32_t e, const char* def_id) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !def_id) return 0;
    auto* inv = w->try_get<ecs::Inventory>(ent);
    return inv ? ecs::inventory_count(*inv, def_id) : 0;
}
bool api_equip_item(void* ctx, uint32_t e, const char* def_id) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !def_id) return false;
    // From the bag (what was worn goes back into it); without a bag, it is simply put on.
    if (w->has<ecs::Inventory>(ent)) return ecs::equip_from_inventory(*w, ent, def_id, &C(ctx)->bridge->events());
    return ecs::equip_item(*w, ent, ecs::ItemInstance{def_id, 1, 0, {}}, &C(ctx)->bridge->events());
}
bool api_use_item_at(void* ctx, uint32_t e, int index) {
    ecs::World* w; ecs::Entity ent;
    if (index < 0 || !gp_entity(ctx, e, w, ent)) return false;
    auto* inv = w->try_get<ecs::Inventory>(ent);
    if(inv && index<int(inv->items.size()) && ecs::find_weapon(inv->items[index].def_id) && C(ctx)->network_gear && C(ctx)->network_gear(e,"equip_weapon",index,""))return true;
    return inv && ecs::use_item(*w, ent, *inv, static_cast<size_t>(index), &C(ctx)->bridge->events());
}
bool api_use_item(void* ctx, uint32_t e, const char* def_id) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent) || !def_id) return false;
    auto* inv = w->try_get<ecs::Inventory>(ent);
    if (!inv) return false;
    for (size_t i = 0; i < inv->items.size(); ++i)
        if (inv->items[i].def_id == def_id)
            return ecs::use_item(*w, ent, *inv, i, &C(ctx)->bridge->events());
    return false;
}
bool api_start_quest(void* ctx, uint32_t e, const char* quest) {
    ecs::World* w; ecs::Entity ent;
    return quest && gp_entity(ctx, e, w, ent) && ecs::start_quest(*w, ent, quest, &C(ctx)->bridge->events());
}
bool api_drop_quest(void* ctx, uint32_t e, const char* quest) {
    ecs::World* w; ecs::Entity ent;
    return quest && gp_entity(ctx, e, w, ent) && ecs::drop_quest(*w, ent, quest, &C(ctx)->bridge->events());
}
int api_quest_state(void* ctx, uint32_t e, const char* quest) {
    ecs::World* w; ecs::Entity ent;
    const auto* log = quest && gp_entity(ctx, e, w, ent) ? w->try_get<ecs::QuestLog>(ent) : nullptr;
    return !log ? 0 : ecs::find_progress(*log, quest) ? 1 : ecs::quest_done(*log, quest) ? 2 : 0;
}
bool api_craft_item(void* ctx, uint32_t e, const char* recipe) {
    ecs::World* w; ecs::Entity ent;
    return recipe && gp_entity(ctx, e, w, ent) && ecs::craft(*w, ent, recipe, &C(ctx)->bridge->events());
}
bool api_trade(void* ctx, uint32_t e, uint32_t vendor, const char* item, int count) {
    ecs::World* w; ecs::Entity ent, shop;
    if (!item || !gp_entity(ctx, vendor, w, shop) || !gp_entity(ctx, e, w, ent)) return false;
    return count < 0 ? ecs::vendor_sell(*w, shop, ent, item, -count, &C(ctx)->bridge->events())
                     : ecs::vendor_buy(*w, shop, ent, item, count, &C(ctx)->bridge->events());
}
float api_money(void* ctx, uint32_t e, const char* currency) {
    ecs::World* w; ecs::Entity ent;
    return gp_entity(ctx, e, w, ent) ? ecs::wallet_balance(*w, ent, currency && *currency ? currency : "Gold") : 0.0f;
}
bool api_change_money(void* ctx, uint32_t e, float amount, const char* currency) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return false;
    const std::string cur = currency && *currency ? currency : "Gold";
    if (amount < 0.0f) return ecs::wallet_spend(*w, ent, -amount, cur);
    ecs::wallet_add(*w, ent, amount, cur);
    return true;
}
bool api_deal_with(void* ctx, uint32_t e, uint32_t other) {
    ecs::World* w; ecs::Entity ent, to = ecs::null_entity;
    if (!gp_entity(ctx, e, w, ent)) return false;
    if (other != 0 && (!gp_entity(ctx, other, w, to) || !ecs::can_deal_with(*w, to))) return false;
    ecs::deal_with(*w, ent, to);
    return true;
}
uint32_t api_build(void* ctx, uint32_t e, const char* building, const float pos[3], float yaw) {
    auto* c = C(ctx);
    ecs::World* w; ecs::Entity ent;
    if (!building || !pos || !c->playback || !std::isfinite(yaw) || !gp_entity(ctx, e, w, ent)) return 0;
    const auto made = schizo::editor::build_at({c->scene, *c->bridge, *c->playback, c->lay_down}, ent, building, {pos[0], pos[1], pos[2]}, yaw);
    return made ? made->GetId() : 0;
}
bool api_take_down(void* ctx, uint32_t e, uint32_t building) {
    auto* c = C(ctx);
    ecs::World* w; ecs::Entity ent;
    return c->playback && gp_entity(ctx, e, w, ent) && schizo::editor::take_down({c->scene, *c->bridge, *c->playback, c->lay_down}, ent, ent_of(ctx, building));
}
bool api_enter_vehicle(void* ctx, uint32_t e, uint32_t vehicle) {
    ecs::World* w; ecs::Entity ent, to;
    if (!gp_entity(ctx, e, w, ent)) return false;
    if (vehicle == 0) { const bool sat = ecs::vehicle_of(*w, ent) != ecs::null_entity; ecs::leave_vehicle(*w, ent, &C(ctx)->bridge->events()); return sat; }
    return gp_entity(ctx, vehicle, w, to) && ecs::enter_vehicle(*w, ent, to, &C(ctx)->bridge->events());
}
float api_vehicle_speed(void* ctx, uint32_t e) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return 0.0f;
    if (const auto in = ecs::vehicle_of(*w, ent); in != ecs::null_entity) ent = in;
    const auto* v = w->try_get<ecs::Vehicle>(ent);
    return v ? v->speed : 0.0f;
}
bool api_start_race(void* ctx, uint32_t e, const char* track) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return false;
    if (!track || !*track) { const auto* p = w->try_get<ecs::RaceProgress>(ent); const bool was = p && ecs::racing(*p); ecs::stop_race(*w, ent, &C(ctx)->bridge->events()); return was; }
    return ecs::start_race(*w, ent, track, &C(ctx)->bridge->events());
}
int api_race_state(void* ctx, uint32_t e, int* lap, int* gate, float* time, float* best_lap) {
    ecs::World* w; ecs::Entity ent;
    const auto* p = gp_entity(ctx, e, w, ent) ? w->try_get<ecs::RaceProgress>(ent) : nullptr;
    const auto* t = p ? ecs::find_track(p->track_id) : nullptr;
    if (lap) *lap = t ? std::min(p->lap + 1, t->laps) : 0;
    if (gate) *gate = t ? p->next_checkpoint + 1 : 0;
    if (time) *time = t ? p->time : 0.0f;
    if (best_lap) *best_lap = t ? p->best_lap : 0.0f;
    return !t ? 0 : p->finished ? 2 : 1;
}
int api_standing(void* ctx, uint32_t e, uint32_t other) {
    ecs::World* w; ecs::Entity a, b;
    return gp_entity(ctx, e, w, a) && gp_entity(ctx, other, w, b) ? static_cast<int>(ecs::standing(*w, a, b)) : 1;
}
bool api_set_faction(void* ctx, uint32_t e, const char* faction) {
    ecs::World* w; ecs::Entity ent;
    if (!faction || !gp_entity(ctx, e, w, ent)) return false;
    if (!*faction) w->remove<ecs::Faction>(ent);
    else w->add<ecs::Faction>(ent, ecs::Faction{faction});
    ecs::clear_threat(*w, ent);
    return true;
}
bool api_set_factions(void*, const char* a, const char* b, int standing) {
    if (!a || !b || !*a || !*b || standing < 0 || standing > 2) return false;
    ecs::set_faction_standing(a, b, static_cast<ecs::Standing>(standing));
    return true;
}
float api_reputation(void* ctx, uint32_t e, const char* faction) {
    ecs::World* w; ecs::Entity ent;
    return faction && gp_entity(ctx, e, w, ent) ? ecs::reputation(*w, ent, faction) : 0.0f;
}
void api_change_reputation(void* ctx, uint32_t e, const char* faction, float points) {
    ecs::World* w; ecs::Entity ent;
    if (faction && *faction && std::isfinite(points) && gp_entity(ctx, e, w, ent)) ecs::adjust_reputation(*w, ent, faction, points);
}
int api_submit_score(void* ctx, const char* board, uint32_t e, float value) {
    auto& s = C(ctx)->bridge->social();
    ecs::World* w; ecs::Entity ent;
    std::string name;
    if (const auto who = gp_entity(ctx, e, w, ent) ? ecs::player_of(s, ent) : 0) name = ecs::player_name(s, who);
    else if (const auto o = ent_of(ctx, e)) name = ecs::clean_words(o->GetName(), 24);
    return board ? ecs::submit_score(s, board, name, value) : 0;
}
bool api_get_score(void* ctx, const char* board, int place, char* name, int size, float* value) {
    const auto* b = board ? ecs::scores_of(C(ctx)->bridge->social(), board) : nullptr;
    const bool there = b && place >= 1 && place <= static_cast<int>(b->scores.size());
    copy_out(there ? b->scores[static_cast<std::size_t>(place - 1)].name.c_str() : "", name, size);
    if (value) *value = there ? b->scores[static_cast<std::size_t>(place - 1)].value : 0.0f;
    return there;
}
void api_chat_message(void* ctx, uint32_t to, const char* text) {
    auto& s = C(ctx)->bridge->social();
    std::vector<ecs::PlayerId> all;
    ecs::World* w; ecs::Entity ent;
    if (to) { if (const auto who = gp_entity(ctx, to, w, ent) ? ecs::player_of(s, ent) : 0) all.push_back(who); else return; }
    else for (const auto& p : s.players) all.push_back(p.id);
    if (text && *text) ecs::game_says(s, std::move(all), std::string(text).substr(0, 300));
}
bool api_player_name(void* ctx, uint32_t e, char* out, int size) {
    auto& s = C(ctx)->bridge->social();
    ecs::World* w; ecs::Entity ent;
    const auto who = gp_entity(ctx, e, w, ent) ? ecs::player_of(s, ent) : 0;
    copy_out(who ? ecs::player_name(s, who).c_str() : "", out, size);
    return who != 0;
}
bool api_social(void* ctx, uint32_t e, const char* what, const char* arg) {
    auto& s = C(ctx)->bridge->social();
    ecs::World* w; ecs::Entity ent, other;
    if (!what || !gp_entity(ctx, e, w, ent)) return false;
    const std::string word = what;
    std::string said = arg ? arg : "";
    // The other player is an entity for a script, a number for the rules.
    if (word == "trade" || word.rfind("party_", 0) == 0 || (word.rfind("guild_", 0) == 0 && word != "guild_found"))
        said = std::to_string(gp_entity(ctx, static_cast<uint32_t>(std::strtoul(said.c_str(), nullptr, 10)), w, other) ? ecs::player_of(s, other) : 0);
    return ecs::social_do(*w, s, ecs::player_of(s, ent), word, said, &C(ctx)->bridge->events());
}
bool api_ui_text(void*, const char* path, const char* id, char* out, int size) {
    const std::string t = path && id ? schizo::editor::play_ui().text_of(path, id) : std::string();
    copy_out(!t.empty() ? t.c_str() : path && id && schizo::editor::play_ui().shown(path) ? schizo::editor::play_ui().entered().c_str() : "", out, size);
    return !t.empty();
}
bool api_play_cutscene(void* ctx, const char* path) { return path && C(ctx)->cutscene && C(ctx)->cutscene->start(path); }
void api_skip_cutscene(void* ctx) { if (C(ctx)->cutscene) C(ctx)->cutscene->skip(); }
bool api_cutscene_plays(void* ctx) { return C(ctx)->cutscene && C(ctx)->cutscene->running(); }
bool api_start_talk(void* ctx, uint32_t e, uint32_t other, const char* dialogue) {
    ecs::World *w, *w2; ecs::Entity ent, with = ecs::null_entity;
    if (!gp_entity(ctx, e, w, ent)) return false;
    if (other && !gp_entity(ctx, other, w2, with)) return false;
    return ecs::start_talk(*w, ent, with, dialogue ? dialogue : "", &C(ctx)->bridge->events());
}
void api_end_talk(void* ctx, uint32_t e) {
    ecs::World* w; ecs::Entity ent;
    if (gp_entity(ctx, e, w, ent)) ecs::end_talk(*w, ent, &C(ctx)->bridge->events());
}
bool api_talk_line(void* ctx, uint32_t e, char* out, int size) {
    ecs::World* w; ecs::Entity ent;
    const auto* t = gp_entity(ctx, e, w, ent) ? w->try_get<ecs::Talking>(ent) : nullptr;
    copy_out(t ? (t->dialogue + "." + t->line).c_str() : "", out, size);
    return t != nullptr;
}
bool api_map_marker(void* ctx, uint32_t e, const char* name, const char* icon, float r, float g, float b) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return false;
    ecs::MapMarker m;
    if (const auto* has = w->try_get<ecs::MapMarker>(ent)) m = *has;
    m.name = name ? name : "";
    m.icon = icon ? icon : "";
    m.r = r; m.g = g; m.b = b;
    w->add<ecs::MapMarker>(ent, m);
    return true;
}
void api_map_unmark(void* ctx, uint32_t e) {
    ecs::World* w; ecs::Entity ent;
    if (gp_entity(ctx, e, w, ent)) w->remove<ecs::MapMarker>(ent);
}
void api_show_notice(void*, const char* text, const char* icon) {
    if (text && *text) asked_notices().push_back({text, icon ? icon : ""});
}
bool api_agent_behave(void* ctx, uint32_t e, const char* behavior) {
    const auto ent = ent_of(ctx, e);
    if (!ent || !behavior || (*behavior && !ecs::find_behavior(behavior))) return false;
    auto* agent = ent->GetNpcAgentComponent();
    if (!agent || !agent->enabled) return false;
    const auto before = *agent;
    agent->behavior = behavior;
    keep_edited(*agent, before);
    return true;
}
int api_agent_step(void* ctx, uint32_t e, char* out, int size) {
    return copy_out(C(ctx)->agent_step ? C(ctx)->agent_step(e) : std::string(), out, size);
}
bool api_interact(void* ctx, uint32_t e) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return false;
    return ecs::try_interact(*w, ent, &C(ctx)->bridge->events());
}
bool api_fire_weapon(void* ctx, uint32_t e) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return false;
    if (auto* tags = w->try_get<ecs::GameplayTags>(ent); tags && tags->has("status.stunned")) return false;
    auto* ws = w->try_get<ecs::WeaponState>(ent);
    auto* tf = w->try_get<ecs::Transform>(ent);
    if (!ws || !tf) return false;
    const glm::vec3 fwd = glm::normalize(tf->rotation * glm::vec3(0.0f, 0.0f, 1.0f));   // Transform forward (+Z)
    const glm::vec3 origin = tf->position + glm::vec3(0.0f, 1.0f, 0.0f);                // ~eye height
    return ecs::fire_weapon(*w, ent, origin, fwd, *ws, &C(ctx)->bridge->events(),
                            static_cast<uint64_t>(ws->ammo_in_mag) + 1u);
}
bool api_reload_weapon(void* ctx, uint32_t e) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return false;
    auto* ws = w->try_get<ecs::WeaponState>(ent);
    if (!ws) return false;
    const float before = ws->reloading;
    ecs::reload_weapon(*ws);
    return ws->reloading > 0.0f && before <= 0.0f;
}
void api_drive(void* ctx, uint32_t e, float throttle, float steer, int brake, int boost) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return;
    // Where the ground is still to come it waits, as everything that moves does.
    if (const auto ent_at = ent_of(ctx, e); ent_at && ent_at->GetTransform() && C(ctx)->playback &&
        !C(ctx)->playback->PlaceReady(ent_at->GetTransform()->GetWorldPosition(), 4.0f)) return;
    ecs::VehicleInput in;
    in.throttle = throttle; in.steer = steer; in.brake = brake != 0; in.boost = boost != 0;
    // An object of the scene has walls and ground (play_vehicles.h moves it); without one it just goes.
    if (auto* v = w->try_get<ecs::Vehicle>(ent); v && ent_of(ctx, e) && C(ctx)->playback) { v->asked = in; v->asked_for = 0.25f; }
    else ecs::drive_vehicle(*w, ent, in, C(ctx)->dt);
}
bool api_toggle_flashlight(void* ctx, uint32_t e) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return false;
    return ecs::toggle_flashlight(*w, ent);
}

// ---- script public parameters (Stage 12 script fields) ----
// Resolve entity `e`'s ScriptComponent authored override for `name` (nullptr if
// absent). Values are string-typed and parsed by the caller.
const std::string* param_of(void* ctx, uint32_t e, const char* name) {
    if (!name) return nullptr;
    auto ent = ent_of(ctx, e);
    if (!ent) return nullptr;
    auto sc = ent->GetComponent<schizo::scene::ScriptComponent>();
    return sc ? sc->FindParam(name) : nullptr;
}
float api_get_param_float(void* ctx, uint32_t e, const char* name, float def) {
    const std::string* v = param_of(ctx, e, name);
    return v ? static_cast<float>(std::atof(v->c_str())) : def;
}
int api_get_param_int(void* ctx, uint32_t e, const char* name, int def) {
    const std::string* v = param_of(ctx, e, name);
    return v ? std::atoi(v->c_str()) : def;
}
bool api_get_param_bool(void* ctx, uint32_t e, const char* name, int def) {
    const std::string* v = param_of(ctx, e, name);
    if (!v) return def != 0;
    return (*v == "1" || *v == "true" || *v == "True");
}
int api_get_param_string(void* ctx, uint32_t e, const char* name,
                         char* out, int out_size, const char* def) {
    if (!out || out_size <= 0) return 0;
    const std::string* v = param_of(ctx, e, name);
    const std::string s  = v ? *v : (def ? std::string(def) : std::string());
    const int n = std::min(static_cast<int>(s.size()), out_size - 1);
    std::memcpy(out, s.data(), static_cast<size_t>(n));
    out[n] = '\0';
    return n;
}

// ---- world flags + events (bridge scripts <-> the scene logic graph) ----
int api_get_flag(void* ctx, const char* key) {
    auto* c = C(ctx);
    return (c->bridge && key) ? c->bridge->world_flag(key) : 0;
}
void api_set_flag(void* ctx, const char* key, int value) {
    auto* c = C(ctx);
    if (c->bridge && key) c->bridge->set_world_flag(key, value);
}
void api_emit_event(void* ctx, const char* name) {
    auto* c = C(ctx);
    if (c->bridge && name) { ecs::GameplayEvent ev; ev.name = name; c->bridge->events().publish(ev); }
}

// ---- biomes ----
int api_biome_at(void* ctx, uint32_t e, char* name_out, int name_size, float* weight) {
    auto* c = C(ctx);
    if (name_out && name_size > 0) name_out[0] = 0;
    if (weight) *weight = 0.0f;
    auto ent = ent_of(ctx, e);
    if (!ent || !c->scene) return -1;
    const glm::vec3 p = ent->GetTransform()->GetWorldPosition();
    for (const auto& te : c->scene->EntitiesWithAny<schizo::scene::BiomeComponent>()) {
        auto bc = te ? te->GetComponent<schizo::scene::BiomeComponent>() : nullptr;
        auto tc = te ? te->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
        if (!bc || !tc || !te->IsActiveInHierarchy()) continue;
        const glm::vec3 l = p - te->GetTransform()->GetWorldPosition();
        const float     half = tc->GetSize() * 0.5f;
        if (std::fabs(l.x) > half || std::fabs(l.z) > half) continue;
        uint64_t key = 0;
        const auto water = schizo::editor::biome_water_for(*c->scene, *te, key);
        bc->Map(*tc, water, key);
        float w = 0.0f;
        const int b = bc->DominantAt(*tc, l.x, l.z, &w);
        if (b < 0) return -1;
        if (name_out && name_size > 0) std::snprintf(name_out, static_cast<size_t>(name_size), "%s", bc->Biomes()[static_cast<size_t>(b)].name.c_str());
        if (weight) *weight = w;
        return b;
    }
    return -1;
}

// ---- saving in Play ----
bool api_save_game(void* ctx, const char* slot) {
    auto* c = C(ctx);
    return !c->network_active && c->save_game && c->save_game(slot && *slot ? slot : "quick");
}
bool api_load_game(void* ctx, const char* slot) {
    auto* c = C(ctx);
    return !c->network_active && c->load_game && c->load_game(slot && *slot ? slot : "quick");
}

bool api_open_scene(void* ctx, const char* scene, const char* beside) {
    auto* c = C(ctx);
    if (!scene || c->network_active || !c->open_scene || !c->playback || !c->playback->IsPlaying()) return false;
    return c->open_scene(scene, beside ? beside : "");
}

void api_show_message(void* ctx, const char* text, float seconds) {
    auto* c = C(ctx);
    auto& m = schizo::editor::play_message();
    m.text = text ? text : "";
    m.until = (c->playback ? c->playback->GetPlaybackTime() : 0.0) + std::max(0.5f, seconds);
}

// ---- UI documents, pause, quit ----
bool api_ui_show(void* ctx, const char* path) {
    if (!path || !*path) return false;
    std::string err;
    const bool ok = schizo::editor::play_ui().show(path, &err);
    if(ok&&C(ctx)->network_ui)C(ctx)->network_ui(1,path,"","");
    if (!err.empty()) spdlog::warn("[ui] {}", err);
    (void)ctx;
    return ok;
}
void api_ui_hide(void* ctx, const char* path) { if (path) {schizo::editor::play_ui().hide(path);if(C(ctx)->network_ui)C(ctx)->network_ui(2,path,"","");} }
bool api_ui_set_text(void* ctx, const char* path, const char* id, const char* text) {
    if(path&&id&&C(ctx)->network_ui)C(ctx)->network_ui(3,path,id,text?text:"");
    return path && id && schizo::editor::play_ui().set_text(path, id, text ? text : "");
}
bool api_ui_shown(void*, const char* path) { return path && schizo::editor::play_ui().shown(path); }
void api_set_game_paused(void*, bool paused) { schizo::editor::play_ui().script_pause = paused; }
void api_quit_game(void*) { schizo::editor::play_ui().quit_requested = true; }

// ---- controls and settings ----
int copy_out(const std::string& s, char* out, int size) {
    if (out && size > 0) std::snprintf(out, static_cast<size_t>(size), "%s", s.c_str());
    return static_cast<int>(s.size());
}
bool api_action_down(void* ctx, const char* action) {
    return action && accepts_gameplay_input(C(ctx)) && schizo::editor::play_settings().states.down(action);
}
void api_rebind_action(void*, const char* action) { if (action) schizo::editor::play_settings().rebinding = action; }
void api_reset_controls(void*) { schizo::editor::play_settings().reset_controls(); }
int api_key_for_action(void*, const char* action, char* out, int size) {
    auto& ps = schizo::editor::play_settings();
    const std::string a = action ? action : "";
    const std::string name = ps.button_name(a);
    return copy_out(ps.rebinding == a ? std::string("press a key...") : name.empty() ? std::string("None") : name, out, size);
}
bool api_set_setting(void*, const char* name, const char* value) {
    return name && value && schizo::editor::play_settings().set(name, value);
}
int api_get_setting(void*, const char* name, char* out, int size) {
    // A capability query through the stable, older ABI prefix lets a newer
    // native script refuse an older runtime before reading appended pointers.
    if (name && std::strcmp(name, "engine.skeletal_animation_api") == 0)
        return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.encounter_api") == 0)
        return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.combat_api") == 0)
        return copy_out("1", out, size);
    // 0.8.57: clip events (anim.<name> on the gameplay events) and transitions
    // that carry the motion through (inertialization).
    if (name && std::strcmp(name, "engine.animation_events") == 0)
        return copy_out("1", out, size);
    // 0.8.61: animation graphs (states, blend spaces, layers), montages, parameters.
    if (name && std::strcmp(name, "engine.animation_graph") == 0)
        return copy_out("1", out, size);
    // 0.8.68: statuses, perks, abilities by id.
    if (name && std::strcmp(name, "engine.statuses_perks") == 0)
        return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.extended_combat_events") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.spatial_combat_events") == 0) return copy_out("1", out, size);
    // 0.8.70: explode, shake_camera.
    if (name && std::strcmp(name, "engine.place_ready") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.explosions") == 0)
        return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.spawn_prefab") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.open_scene") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.contacts") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.properties") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.goods") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.building") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.vehicles") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.factions") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.social") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.dialogue") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.map") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.behavior") == 0) return copy_out("1", out, size);
    if (name && std::strcmp(name, "engine.cutscene") == 0) return copy_out("1", out, size);
    return copy_out(name ? schizo::editor::play_settings().get(name) : std::string(), out, size);
}
int api_next_setting(void*, const char* name, char* out, int size) {
    return copy_out(name ? schizo::editor::play_settings().next(name) : std::string(), out, size);
}

// ---- skill trees and inventory screens ----
bool api_set_skill_tree(void* ctx, uint32_t e, const char* tree) {
    ecs::World* w; ecs::Entity ent;
    return tree && gp_entity(ctx, e, w, ent) && ecs::set_skill_tree(*w, ent, tree);
}
void api_add_skill_points(void* ctx, uint32_t e, int points) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return;
    if (!w->has<ecs::Progression>(ent)) w->add<ecs::Progression>(ent, ecs::Progression{});
    w->get<ecs::Progression>(ent).skill_points = std::max(0, w->get<ecs::Progression>(ent).skill_points + points);
}
int api_skill_state(void* ctx, uint32_t e, const char* skill) {
    ecs::World* w; ecs::Entity ent;
    return skill && gp_entity(ctx, e, w, ent) ? ecs::skill_state(*w, ent, skill) : 0;
}
int api_skill_points(void* ctx, uint32_t e) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return 0;
    const auto* p = w->try_get<ecs::Progression>(ent);
    return p ? p->skill_points : 0;
}
int api_ui_selected(void*, const char* path, const char* id) {
    return path && id ? schizo::editor::play_ui().selected(path, id) : -1;
}
bool api_give_weapon(void* ctx, uint32_t e, const char* weapon) {
    ecs::World* w; ecs::Entity ent;
    // Carried when a slot is free, else into the bag.
    return weapon && gp_entity(ctx, e, w, ent) &&
           ecs::receive_weapon(*w, ent, weapon, &C(ctx)->bridge->events(), false) != ecs::GunReceived::None;
}
bool api_stow_weapon(void* ctx, uint32_t e, int index) {
    ecs::World* w; ecs::Entity ent;
    if(C(ctx)->network_gear && C(ctx)->network_gear(e,"stow",index,""))return true;
    return gp_entity(ctx, e, w, ent) && ecs::stow_weapon(*w, ent, index, &C(ctx)->bridge->events());
}
bool api_equip_weapon(void* ctx, uint32_t e, const char* weapon, int slot) {
    ecs::World* w; ecs::Entity ent;
    return weapon && gp_entity(ctx, e, w, ent) &&
           ecs::equip_weapon_from_inventory(*w, ent, weapon, slot, &C(ctx)->bridge->events());
}
void api_set_weapon_slots(void* ctx, uint32_t e, int count) {
    ecs::World* w; ecs::Entity ent;
    if (gp_entity(ctx, e, w, ent)) ecs::set_weapon_slots(*w, ent, count);
}
// ---- statuses, perks, abilities by id (0.8.68) ----
int api_apply_status(void* ctx, uint32_t e, const char* status, int stacks, uint32_t by) {
    ecs::World* w; ecs::Entity ent;
    if (!status || !gp_entity(ctx, e, w, ent)) return 0;
    ecs::World* bw; ecs::Entity bent = ecs::null_entity;
    if (by && !gp_entity(ctx, by, bw, bent)) bent = ecs::null_entity;
    return ecs::apply_status(*w, ent, status, stacks, bent, &C(ctx)->bridge->events());
}
int api_status_stacks(void* ctx, uint32_t e, const char* status) {
    ecs::World* w; ecs::Entity ent;
    return status && gp_entity(ctx, e, w, ent) ? ecs::status_stacks(*w, ent, status) : 0;
}
bool api_clear_status(void* ctx, uint32_t e, const char* status) {
    ecs::World* w; ecs::Entity ent;
    return status && gp_entity(ctx, e, w, ent) && ecs::clear_status(*w, ent, status);
}
bool api_add_perk(void* ctx, uint32_t e, const char* perk) {
    ecs::World* w; ecs::Entity ent;
    if (!perk || !gp_entity(ctx, e, w, ent) || !ecs::add_perk(*w, ent, perk)) return false;
    ecs::sync_perks(*w, ent);   // its bonuses at once, for whatever reads them next
    return true;
}
bool api_remove_perk(void* ctx, uint32_t e, const char* perk) {
    ecs::World* w; ecs::Entity ent;
    if (!perk || !gp_entity(ctx, e, w, ent) || !ecs::remove_perk(*w, ent, perk)) return false;
    ecs::sync_perks(*w, ent);
    return true;
}
bool api_has_perk(void* ctx, uint32_t e, const char* perk) {
    ecs::World* w; ecs::Entity ent;
    return perk && gp_entity(ctx, e, w, ent) && ecs::has_perk(*w, ent, perk);
}
bool api_equip_ability_id(void* ctx, uint32_t e, const char* ability, int slot) {
    ecs::World* w; ecs::Entity ent;
    if (!ability || !gp_entity(ctx, e, w, ent)) return false;
    if (!*ability) return ecs::clear_ability_slot(*w, ent, slot);   // "": the slot emptied
    if (!ecs::find_ability_def(ability)) return false;
    if (!w->has<ecs::AbilityBar>(ent)) w->add<ecs::AbilityBar>(ent, ecs::AbilityBar{});
    auto& known = w->get<ecs::AbilityBar>(ent).known;
    if (std::find(known.begin(), known.end(), ability) == known.end()) known.push_back(ability);
    return ecs::equip_ability(*w, ent, ability, slot);
}
// ---- explosions (0.8.70) ----
int api_explode(void* ctx, const float pos[3], float radius, float damage, float force, const char* effect, uint32_t by) {
    auto* c = C(ctx);
    if (!pos || !c->bridge) return 0;
    ecs::World* bw = nullptr; ecs::Entity bent = ecs::null_entity;
    if (by && !gp_entity(ctx, by, bw, bent)) bent = ecs::null_entity;
    return ecs::explode(c->bridge->world(), glm::vec3(pos[0], pos[1], pos[2]), radius, damage, force, effect ? effect : "", bent,
                        &c->bridge->events());
}
void api_shake_camera(void*, float strength) { schizo::editor::add_camera_shake(strength); }

int api_ability_in_slot(void* ctx, uint32_t e, int slot, char* out, int out_size) {
    if (out && out_size > 0) out[0] = 0;
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return 0;
    const auto* bar = w->try_get<ecs::AbilityBar>(ent);
    if (!bar || slot < 0 || slot >= static_cast<int>(bar->slots.size())) return 0;
    return copy_out(bar->slots[static_cast<size_t>(slot)], out, out_size);
}
bool api_equip_ability(void* ctx, uint32_t e, int known_index, int slot) {
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return false;
    const auto* bar = w->try_get<ecs::AbilityBar>(ent);
    if (!bar) return false;
    const std::vector<std::string> known = ecs::known_abilities(*bar);
    if (known_index < 0 || known_index >= static_cast<int>(known.size())) return false;
    return ecs::equip_ability(*w, ent, known[static_cast<size_t>(known_index)], slot);
}
bool api_weapon_in_slot(void* ctx, uint32_t e, int index, char* id_out, int id_size, char* name_out, int name_size) {
    if (id_out && id_size > 0) id_out[0] = 0;
    if (name_out && name_size > 0) name_out[0] = 0;
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return false;
    const ecs::WeaponLoadout* l = ecs::ensure_loadout(*w, ent);
    if (!l || !ecs::slot_filled(*l, index)) return false;
    const std::string& id = l->slots[static_cast<size_t>(index)].weapon_id;
    copy_out(id, id_out, id_size);
    copy_out(ecs::carried_name(id), name_out, name_size);
    return true;
}
bool api_select_weapon(void* ctx, uint32_t e, int index) {
    ecs::World* w; ecs::Entity ent;
    return gp_entity(ctx, e, w, ent) && ecs::select_weapon(*w, ent, index, &C(ctx)->bridge->events());
}
int api_current_weapon(void* ctx, uint32_t e, char* id_out, int id_size) {
    if (id_out && id_size > 0) id_out[0] = 0;
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return -1;
    const auto* ws = w->try_get<ecs::WeaponState>(ent);
    if (!ws || ws->weapon_id.empty()) return -1;
    copy_out(ws->weapon_id, id_out, id_size);
    const ecs::WeaponLoadout* l = ecs::ensure_loadout(*w, ent);
    return l ? l->current : 0;
}
bool api_unequip_item(void* ctx, uint32_t e, const char* slot) {
    ecs::World* w; ecs::Entity ent;
    return slot && gp_entity(ctx, e, w, ent) && ecs::unequip_to_inventory(*w, ent, slot, &C(ctx)->bridge->events());
}
bool api_equipped_item(void* ctx, uint32_t e, const char* slot, char* id_out, int id_size, char* name_out, int name_size) {
    if (id_out && id_size > 0) id_out[0] = 0;
    if (name_out && name_size > 0) name_out[0] = 0;
    ecs::World* w; ecs::Entity ent;
    if (!slot || !gp_entity(ctx, e, w, ent)) return false;
    const auto* eq = w->try_get<ecs::Equipment>(ent);
    const ecs::ItemInstance* it = eq ? ecs::equipped_in(*eq, slot) : nullptr;
    if (!it) return false;
    const auto* d = ecs::find_item(it->def_id);
    copy_out(it->def_id, id_out, id_size);
    copy_out(d ? d->name : it->def_id, name_out, name_size);
    return true;
}
bool api_item_in_slot(void* ctx, uint32_t e, int index, char* id_out, int id_size, char* name_out, int name_size, int* count) {
    if (id_out && id_size > 0) id_out[0] = 0;
    if (name_out && name_size > 0) name_out[0] = 0;
    if (count) *count = 0;
    ecs::World* w; ecs::Entity ent;
    if (!gp_entity(ctx, e, w, ent)) return false;
    const auto* inv = w->try_get<ecs::Inventory>(ent);
    if (!inv || index < 0 || index >= static_cast<int>(inv->items.size())) return false;
    const auto& it = inv->items[static_cast<size_t>(index)];
    copy_out(it.def_id, id_out, id_size);
    copy_out(ecs::carried_name(it.def_id), name_out, name_size);   // an item's or a gun's name
    if (count) *count = it.quantity;
    return true;
}

// ---- gameplay event feed ----
// ECS entity -> scene id.
uint32_t scene_id_of(EditorScriptCtx* c, ecs::Entity e) {
    if (!c->scene || !c->bridge || e == ecs::null_entity) return 0;
    const auto object = c->bridge->object_of(static_cast<uint32_t>(e));
    return object ? object->GetId() : 0;
}
void feed_refresh(EditorScriptCtx* c) {
    if (c->bridge && c->bridge != c->feed_bridge) {
        // The bridge keeps its subscribers for its whole life, so once is enough.
        c->feed_bridge = c->bridge;
        c->feed_incoming.clear();
        c->bridge->events().subscribe("*", [c](const ecs::GameplayEvent& ev) {
            EditorScriptCtx::FeedEvent f;
            f.name = ev.name;
            f.param = ev.param;
            f.prior_statuses=ev.prior_statuses;
            f.value = ev.value;
            f.has_segment = ev.segment.valid;
            if (f.has_segment) for (int axis = 0; axis < 3; ++axis) {
                f.start[axis] = ev.segment.start[axis];
                f.end[axis] = ev.segment.end[axis];
            }
            f.instigator = scene_id_of(c, ev.instigator);
            f.target = scene_id_of(c, ev.target);
            c->feed_incoming.push_back(std::move(f));
        });
    }
    if (c->feed_frame != c->frame) {
        c->feed_frame = c->frame;
        c->feed_current = std::move(c->feed_incoming);
        c->feed_incoming.clear();
    }
}
int api_event_count(void* ctx) {
    auto* c = C(ctx);
    feed_refresh(c);
    return static_cast<int>(c->feed_current.size());
}
bool api_event_get(void* ctx, int index, char* name_out, int name_size, uint32_t* instigator,
                   uint32_t* target, float* value, char* param_out, int param_size) {
    auto* c = C(ctx);
    feed_refresh(c);
    if (index < 0 || index >= static_cast<int>(c->feed_current.size())) return false;
    const auto& f = c->feed_current[static_cast<size_t>(index)];
    if (name_out && name_size > 0) std::snprintf(name_out, static_cast<size_t>(name_size), "%s", f.name.c_str());
    if (param_out && param_size > 0) std::snprintf(param_out, static_cast<size_t>(param_size), "%s", f.param.c_str());
    if (instigator) *instigator = f.instigator;
    if (target) *target = f.target;
    if (value) *value = f.value;
    return true;
}

bool api_watch_contacts(void* ctx, uint32_t id, bool on) {
    ecs::World* w; ecs::Entity e;
    if (!gp_entity(ctx, id, w, e)) return false;
    if (on && !w->has<ecs::ContactEvents>(e)) w->add<ecs::ContactEvents>(e, ecs::ContactEvents{});
    if (!on && w->has<ecs::ContactEvents>(e)) w->remove<ecs::ContactEvents>(e);
    return true;
}
int api_get_property(void* ctx, uint32_t id, const char* property, float out[4], char* text, int text_size) {
    const auto object = ent_of(ctx, id);
    if (!object || !property) return 0;
    ecs::World* w = nullptr; ecs::Entity e{};
    gp_entity(ctx, id, w, e);
    schizo::editor::PropertyValue v;
    if (!schizo::editor::get_property(*object, w, static_cast<unsigned>(e), property, v)) return 0;
    if (out) std::copy_n(v.v, 4, out);
    if (text && text_size > 0) copy_out(v.text, text, text_size);
    return static_cast<int>(v.kind);
}
bool api_set_property(void* ctx, uint32_t id, const char* property, const float value[4], const char* text) {
    using Kind = schizo::editor::PropertyKind;
    const auto object = ent_of(ctx, id);
    if (!object || !property) return false;
    schizo::editor::PropertyValue v;
    v.kind = schizo::editor::property_kind(property);
    if (v.kind == Kind::None || (v.kind == Kind::Text ? !text : !value)) return false;
    if (value) std::copy_n(value, 4, v.v);
    if (text) v.text = text;
    changes(ctx, id);
    ecs::World* w = nullptr; ecs::Entity e{};
    gp_entity(ctx, id, w, e);
    return schizo::editor::set_property(*object, w, static_cast<unsigned>(e), property, v);
}
bool api_event_segment(void* ctx, int i, float start[3], float end[3]) {
    auto* c = C(ctx);
    feed_refresh(c);
    if (!start || !end || i < 0 || size_t(i) >= c->feed_current.size()) return false;
    const auto& f = c->feed_current[i];
    if (!f.has_segment) return false;
    std::copy_n(f.start, 3, start);
    std::copy_n(f.end, 3, end);
    return true;
}
unsigned api_combat_owner(void* ctx, unsigned id) {
    ecs::World* w; ecs::Entity e;
    if (!gp_entity(ctx, id, w, e)) return 0;
    auto owner = ecs::damage_owner(*w, e);
    return owner == e ? id : scene_id_of(C(ctx), owner);
}
int api_nearby_combatants(void* ctx, unsigned caster, const float center[3], float radius, bool allies, unsigned* out, int capacity) {
    ecs::World* w; ecs::Entity by;
    if (!center || radius < 0 || !out || capacity <= 0 || !gp_entity(ctx, caster, w, by)) return 0;
    const glm::vec3 point(center[0], center[1], center[2]);
    std::vector<ecs::Entity> hits;
    w->each<ecs::Transform>([&](ecs::Entity e, ecs::Transform& tx) {
        if (!ecs::ability_detail::in_area(*w,e,tx,point,radius)) return;
        const auto owner = ecs::damage_owner(*w,e);
        if (owner == ecs::null_entity) return;
        const auto* a = w->try_get<ecs::AttributeSet>(owner);
        if (!a || a->get("Health") <= 0) return;
        const bool friendly = ecs::on_side_of(*w, by, owner);
        if (friendly == allies && std::find(hits.begin(), hits.end(), owner) == hits.end()) hits.push_back(owner);
    });
    int count = 0;
    for (auto e : hits) {
        if (count == capacity) break;
        if (const unsigned id = scene_id_of(C(ctx),e)) out[count++] = id;
    }
    return count;
}
float api_apply_ability_hit(void* ctx, unsigned caster, unsigned target, const char* ability, float scale) {
    ecs::World *w, *tw; ecs::Entity by, to;
    const auto* d = ability ? ecs::find_ability_def(ability) : nullptr;
    if (!d || !std::isfinite(scale) || scale < 0 || !gp_entity(ctx,caster,w,by) || !gp_entity(ctx,target,tw,to)) return 0;
    if (const auto* p = w->registry().ctx().find<ecs::DamageAuthority>(); p && !p->authoritative) return 0;
    const float damage = ecs::ability_hit_damage(w->try_get<ecs::AttributeSet>(by), *d);
    return ecs::ability_detail::affect(*w,by,*d,to,damage * scale,&C(ctx)->bridge->events());
}
void api_report_shot_paths(void* ctx, bool enabled) {
    if (auto* bridge = C(ctx)->bridge) bridge->world().registry().ctx().emplace<ecs::ReportShotPaths>().enabled = enabled;
}
float api_status_shield(void* ctx, unsigned bearer, const char* id) {
    ecs::World* w; ecs::Entity e;
    if (id && gp_entity(ctx,bearer,w,e))
        if (auto* s = w->try_get<ecs::Statuses>(e))
            for (const auto& entry : s->list) if (entry.id == id) return entry.shield_left;
    return 0;
}

int api_status_info(void* ctx,unsigned who,const char* id,unsigned* source,float* time) {
    ecs::World* w; ecs::Entity e;
    if (gp_entity(ctx,who,w,e) && id) if (auto* list=w->try_get<ecs::Statuses>(e))
        for (auto& s:list->list) if (s.id==id) {
            if(source)*source=scene_id_of(C(ctx),s.by);
            if(time)*time=s.remaining;
            return s.stacks;
        }
    return 0;
}
void api_edit_status(void* ctx,unsigned who,const char* id,int delta,float seconds,float delay) {
    ecs::World* w; ecs::Entity e;
    if (!id || !gp_entity(ctx,who,w,e)) return;
    auto* def=ecs::find_status_def(id);
    auto* list=w->try_get<ecs::Statuses>(e);
    if (!list || !def) return;
    for(auto& s:list->list) if(s.id==id) {
        if(s.stacks+delta<=0) {ecs::clear_status(*w,e,id); return;}
        if(delta) {s.stacks=std::clamp(s.stacks+delta,1,def->max_stacks);ecs::status_detail::set_bonuses(*w,e,s,*def);}
        s.remaining=std::max(0.f,s.remaining+seconds);s.decay_timer-=delay;return;
    }
}
float api_attribute_max(void* ctx,unsigned who,const char* key) {
    ecs::World* w; ecs::Entity e;
    if(key && gp_entity(ctx,who,w,e)) if(auto* a=w->try_get<ecs::AttributeSet>(e))
        if(auto* attr=a->find(key))return attr->max;
    return 0;
}
void api_recharge_energy(void* ctx,unsigned who,const char* label,float value) {
    ecs::World* w; ecs::Entity e;
    if(label && gp_entity(ctx,who,w,e))ecs::perk_detail::recharge(*w,e,label,value);
}
float api_held_weapon_value(void* ctx,unsigned who,const char* key) {
    ecs::World* w; ecs::Entity e;
    if(key && gp_entity(ctx,who,w,e)) if(auto* hand=w->try_get<ecs::WeaponState>(e))
        if(auto* d=ecs::find_weapon(hand->weapon_id)) {
            if(!std::strcmp(key,"damage"))return d->damage;
            if(!std::strcmp(key,"melee"))return d->melee;
        }
    return 0;
}
void api_modify_weapon_rating(void* ctx,unsigned who,const char* label,int points,float seconds) {
    ecs::World* w; ecs::Entity e;
    if(!label || !gp_entity(ctx,who,w,e))return;
    auto* hand=w->try_get<ecs::WeaponState>(e);
    auto* def=hand?ecs::find_weapon(hand->weapon_id):nullptr;
    if(!def)return;
    if(C(ctx)->network_rating)C(ctx)->network_rating(who,hand->weapon_id,label,points,seconds);
    ecs::modify_held_rating(*w,e,label,points,seconds);
}
void api_damage_poise(void* ctx,unsigned who,unsigned by,float amount) {
    ecs::World *w,*other; ecs::Entity e,source;
    if(!gp_entity(ctx,who,w,e)||!gp_entity(ctx,by,other,source))return;
    if(auto* ca=w->try_get<ecs::CombatActor>(e)) {
        ca->poise-=amount;
        if(auto* f=w->try_get<ecs::MeleeFighter>(e))f->since_poise_hit=0;
        if(ca->poise<=0) {ca->poise=ca->max_poise;ecs::melee_react(*w,e,"stagger",&C(ctx)->bridge->events(),source);}
    }
}
bool api_ability_label(void*,const char* id,const char* label) {
    auto* def=id?ecs::find_ability_def(id):nullptr;
    return def && label && def->has_label(label);
}
unsigned api_camera_target(void* ctx,unsigned who,float range) {
    ecs::World* w;ecs::Entity e;
    auto* c=C(ctx);
    if(!gp_entity(ctx,who,w,e)||!c->playback)return 0;
    auto* cam=c->playback->GetPlaybackCamera();if(!cam)return 0;
    const auto aim=c->playback->GetAim();
    auto p=aim.from,d=aim.along;
    float hit[3];unsigned part=0;
    if(api_raycast(ctx,&p.x,&d.x,range,hit,&part) && api_combat_owner(ctx,part)!=who)
        range=glm::distance(p,glm::vec3(hit[0],hit[1],hit[2]))+.12f;
    float distance=range;
    auto target=ecs::ability_detail::target_along(*w,e,p,d,range,distance);
    return target==ecs::null_entity?api_combat_owner(ctx,part):scene_id_of(c,ecs::damage_owner(*w,target));
}
void api_viewer_effect(void* ctx,unsigned id,const char* name,const float* p,const float* d,float scale,float reach) {
    auto* c=C(ctx); if(name&&p&&d&&c->viewer_effect)c->viewer_effect(id,name,p,d,scale,reach);
}
// ---- spatial helpers ----
float api_distance(void* ctx, uint32_t a, uint32_t b) {
    auto ea = ent_of(ctx, a), eb = ent_of(ctx, b);
    if (!ea || !eb) return -1.0f;
    return glm::distance(ea->GetTransform()->GetWorldPosition(),
                         eb->GetTransform()->GetWorldPosition());
}
void api_translate(void* ctx, uint32_t e, const float d[3]) {
    if (auto ent = ent_of(ctx, e)) {
        changes(ctx, e);
        auto* t = ent->GetTransform();
        t->SetWorldPosition(t->GetWorldPosition() + glm::vec3(d[0], d[1], d[2]));
    }
}
bool api_get_forward(void* ctx, uint32_t e, float out[3]) {
    auto ent = ent_of(ctx, e);
    if (!ent) return false;
    const glm::vec3 f = glm::normalize(ent->GetTransform()->GetWorldRotation() * glm::vec3(0, 0, -1));
    out[0] = f.x; out[1] = f.y; out[2] = f.z;
    return true;
}

}  // namespace

// ---- editor extensions (Phase 4.8) -----------------------------------------
//
// These are the only entries that act on the EDITOR rather than on the scene's
// contents, which is why they are grouped and why bind_editor_script_api only
// wires them when the ctx was given a command registry.

void api_register_command(void* ctx, const char* title, const char* category, const char* token) {
    auto* c = C(ctx);
    if (!c->commands || !c->extensions) return;
    c->extensions->register_command_from_script(*c->commands, title, category, token);
}

bool api_run_command(void* ctx, const char* title) {
    auto* c = C(ctx);
    if (!c->commands || !title) return false;
    // By title, against the same registry the palette searches -- so a script
    // reaches every built-in command, not a parallel list that would drift.
    return c->commands->run_by_title(title);
}

uint32_t api_selected_entity(void* ctx) {
    auto* c = C(ctx);
    return c->get_selection ? c->get_selection() : 0u;
}

void api_select_entity(void* ctx, uint32_t e) {
    auto* c = C(ctx);
    if (c->set_selection) c->set_selection(e);
}

int api_entity_count(void* ctx) {
    auto* c = C(ctx);
    return c->scene ? static_cast<int>(c->scene->GetEntities().size()) : 0;
}

uint32_t api_entity_at(void* ctx, int index) {
    auto* c = C(ctx);
    if (!c->scene || index < 0) return 0u;
    const auto& all = c->scene->GetEntities();
    if (static_cast<size_t>(index) >= all.size()) return 0u;
    return all[static_cast<size_t>(index)] ? all[static_cast<size_t>(index)]->GetId() : 0u;
}

int api_entity_name(void* ctx, uint32_t e, char* out, int out_size) {
    if (!out || out_size <= 0) return 0;
    out[0] = 0;
    auto* c = C(ctx);
    if (!c->scene) return 0;
    auto ent = c->scene->GetEntityById(e);
    if (!ent) return 0;
    const std::string& n = ent->GetName();
    const int len = std::snprintf(out, static_cast<size_t>(out_size), "%s", n.c_str());
    return len < 0 ? 0 : (len < out_size ? len : out_size - 1);
}

void api_register_panel(void* ctx, const char* title, const char* token) {
    auto* c = C(ctx);
    c->extensions->register_panel(*c->commands, title, token);
}
void api_register_menu(void* ctx, const char* path, const char* token) { C(ctx)->extensions->register_menu(path, token); }
void api_register_section(void* ctx, const char* component, const char* title, const char* token) {
    C(ctx)->extensions->register_section(component, title, token);
}
void api_register_importer(void* ctx, const char* endings, const char* token) { C(ctx)->extensions->register_importer(endings, token); }

int api_import_source(void* ctx, char* out, int size) {
    const std::string& file = C(ctx)->extensions->importing();
    if (out && size > 0) copy_out(file, out, size);
    return static_cast<int>(file.size());
}

// An extension comes with a project, and a project may come from anybody: it reads and writes
// files of the project, and the one file the user has handed to it.
std::filesystem::path file_of_project(const char* path) {
    if (!path || !*path) return {};
    std::error_code no;
    const auto here = std::filesystem::weakly_canonical(std::filesystem::current_path(no), no);
    const auto file = std::filesystem::weakly_canonical(here / utf8_path(path), no);
    const auto from = file.lexically_relative(here);
    return no || from.empty() || *from.begin() == ".." || from == "." ? std::filesystem::path{} : file;
}
int api_read_file(void* ctx, const char* path, char* out, int size) {
    if (!path) return -1;
    const auto file = path == C(ctx)->extensions->importing() ? utf8_path(path) : file_of_project(path);
    std::error_code no;
    if (file.empty() || !std::filesystem::is_regular_file(file, no)) return -1;
    const auto length = std::filesystem::file_size(file, no);
    if (no || length > (std::uintmax_t(1) << 28)) return -1;
    if (!out || size <= 0) return static_cast<int>(length);
    std::ifstream in(file, std::ios::binary);
    in.read(out, size - 1);
    if (in.bad()) return -1;
    out[in.gcount()] = '\0';
    return static_cast<int>(length);
}
bool api_write_file(void*, const char* path, const char* text, int length) {
    const auto file = file_of_project(path);
    if (file.empty() || !text || length < 0) return false;
    std::error_code no;
    std::filesystem::create_directories(file.parent_path(), no);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(text, length);
    out.flush();
    return static_cast<bool>(out);
}
void api_rename_entity(void* ctx, uint32_t e, const char* name) {
    const auto ent = ent_of(ctx, e);
    if (!ent || !name || !*name) return;
    changes(ctx, e);
    ent->SetName(name);
}

void api_set_status(void* ctx, const char* msg) {
    auto* c = C(ctx);
    if (c->set_status && msg) c->set_status(msg);
}

void bind_editor_script_api(ScriptApi& api, EditorScriptCtx* ctx) {
    api.ctx                = ctx;
    api.play_animation = [](void* p, uint32_t e, const char* clip, bool loop, float speed, float blend, bool restart) {
        auto* c = C(p);
        return clip && c->play_animation && c->play_animation(e, clip, loop, speed, blend, restart);
    };
    api.bone_position = [](void* p, uint32_t e, const char* bone, float out[3]) {
        auto* c = C(p);
        return bone && out && c->bone_position && c->bone_position(e, bone, out);
    };
    api.spawn_effect = [](void* p, const char* name, const float* pos, const float* dir, float scale, float reach) {
        auto* c = C(p);
        return name && pos && dir && c->spawn_effect && c->spawn_effect(name, pos, dir, scale, reach);
    };
    api.set_environment = [](void* p, float darkness, float whiteout) {
        auto* c = C(p);
        c->environment_darkness = std::isfinite(darkness) ? std::clamp(darkness, 0.0f, 1.0f) : 0.0f;
        c->environment_whiteout = std::isfinite(whiteout) ? std::clamp(whiteout, 0.0f, 1.0f) : 0.0f;
    };
    api.set_bone_rotation = [](void* p, uint32_t e, const char* bone, const float* degrees) {
        auto* c = C(p);
        return bone && degrees && c->set_bone_rotation && c->set_bone_rotation(e, bone, degrees);
    };
    api.spawn_mesh = [](void* p, const char* path, const float* pos, float scale) -> uint32_t {
        auto* c = C(p);
        if (!c->scene || !path || !pos || !std::isfinite(scale) || scale <= 0) return 0;
        auto ent = c->scene->CreateEntity("script_visual");
        auto mc = ent->GetMeshComponent();
        mc->mesh_path = path; mc->use_asset_mesh = true;
        ent->GetTransform()->SetWorldPosition(glm::vec3(pos[0],pos[1],pos[2]));
        ent->GetTransform()->SetLocalScale(glm::vec3(scale));
        return ent->GetId();
    };
    api.bone_point = [](void* p, uint32_t e, const char* bone, const float model_point[3], float out[3]) {
        auto* c = static_cast<EditorScriptCtx*>(p);
        return bone && model_point && out && c->bone_point && c->bone_point(e, bone, model_point, out);
    };
    api.play_montage = [](void* p, uint32_t e, const char* clip, const char* slot, float rate, float blend_in, float blend_out) {
        auto* c = static_cast<EditorScriptCtx*>(p);
        return clip && c->play_montage && c->play_montage(e, clip, slot ? slot : "upper", rate, blend_in, blend_out);
    };
    api.stop_montage = [](void* p, uint32_t e, const char* slot, float blend_out) {
        auto* c = static_cast<EditorScriptCtx*>(p);
        return c->stop_montage && c->stop_montage(e, slot ? slot : "upper", blend_out);
    };
    api.set_anim_param = [](void* p, uint32_t e, const char* name, float value) {
        auto* c = static_cast<EditorScriptCtx*>(p);
        return name && c->set_anim_param && c->set_anim_param(e, name, value);
    };
    api.anim_state = [](void* p, uint32_t e, int layer, char* out, int out_size) {
        auto* c = static_cast<EditorScriptCtx*>(p);
        if (!c->anim_state) return -1;
        std::string name;
        const int st = c->anim_state(e, layer, name);
        if (out && out_size > 0) copy_out(name, out, out_size);
        return st;
    };
    api.set_damage_receiver = [](void* p, uint32_t part, uint32_t owner, float multiplier) {
        ecs::World* w; ecs::Entity ent;
        ecs::World* ow; ecs::Entity target;
        if (!gp_entity(p, part, w, ent) || !gp_entity(p, owner, ow, target) || w != ow || ent == target ||
            !std::isfinite(multiplier) || multiplier <= 0 || w->has<ecs::DamageReceiver>(target)) return false;
        if (auto* r = w->try_get<ecs::DamageReceiver>(ent)) *r = {target, multiplier};
        else w->add<ecs::DamageReceiver>(ent, ecs::DamageReceiver{target, multiplier});
        return true;
    };
    api.log                = &api_log;
    api.find_entity        = &api_find;
    api.get_position       = &api_get_pos;
    api.set_position       = &api_set_pos;
    api.get_rotation_euler = &api_get_rot;
    api.set_rotation_euler = &api_set_rot;
    api.get_scale          = &api_get_scale;
    api.set_scale          = &api_set_scale;
    api.key_down           = &api_key_down;
    api.mouse_down         = &api_mouse_down;
    api.mouse_delta        = &api_mouse_delta;
    api.spawn_primitive    = &api_spawn;
    api.spawn_prefab       = &api_spawn_prefab;
    api.open_scene         = &api_open_scene;
    api.watch_contacts     = &api_watch_contacts;
    api.get_property       = &api_get_property;
    api.set_property       = &api_set_property;
    api.destroy_entity     = &api_destroy;
    api.set_velocity       = &api_set_velocity;
    api.add_impulse        = &api_add_impulse;
    api.raycast            = &api_raycast;
    api.set_color          = &api_set_color;
    api.set_emissive       = &api_set_emissive;
    api.audio_play         = &api_audio_play;
    api.audio_stop         = &api_audio_stop;

    // ---- gameplay (G0–G4) ----
    api.get_attribute      = &api_get_attribute;
    api.set_attribute      = &api_set_attribute;
    api.adjust_attribute   = &api_adjust_attribute;
    api.has_tag            = &api_has_tag;
    api.add_tag            = &api_add_tag;
    api.remove_tag         = &api_remove_tag;
    api.apply_damage       = &api_apply_damage;
    api.apply_heal         = &api_apply_heal;
    api.activate_ability   = &api_activate_ability;
    api.grant_xp           = &api_grant_xp;
    api.get_level          = &api_get_level;
    api.unlock_skill       = &api_unlock_skill;
    api.send_state_event   = &api_send_state_event;
    api.in_state           = &api_in_state;
    api.add_item           = &api_add_item;
    api.item_count         = &api_item_count;
    api.start_quest        = &api_start_quest;
    api.drop_quest         = &api_drop_quest;
    api.quest_state        = &api_quest_state;
    api.craft_item         = &api_craft_item;
    api.trade              = &api_trade;
    api.money              = &api_money;
    api.change_money       = &api_change_money;
    api.deal_with          = &api_deal_with;
    api.build              = &api_build;
    api.take_down          = &api_take_down;
    api.enter_vehicle      = &api_enter_vehicle;
    api.vehicle_speed      = &api_vehicle_speed;
    api.start_race         = &api_start_race;
    api.race_state         = &api_race_state;
    api.standing           = &api_standing;
    api.set_faction        = &api_set_faction;
    api.set_factions       = &api_set_factions;
    api.reputation         = &api_reputation;
    api.change_reputation  = &api_change_reputation;
    api.submit_score       = &api_submit_score;
    api.get_score          = &api_get_score;
    api.chat_message       = &api_chat_message;
    api.player_name        = &api_player_name;
    api.social             = &api_social;
    api.ui_text            = &api_ui_text;
    api.start_talk         = &api_start_talk;
    api.end_talk           = &api_end_talk;
    api.play_cutscene      = &api_play_cutscene;
    api.skip_cutscene      = &api_skip_cutscene;
    api.cutscene_plays     = &api_cutscene_plays;
    api.talk_line          = &api_talk_line;
    api.map_marker         = &api_map_marker;
    api.map_unmark         = &api_map_unmark;
    api.show_notice        = &api_show_notice;
    api.agent_behave       = &api_agent_behave;
    api.agent_step         = &api_agent_step;
    api.equip_item         = &api_equip_item;
    api.use_item = &api_use_item;
    api.ui_set_color=[](void*,const char* path,const char* id,const float rgba[4])->bool{
        return path && id && schizo::editor::play_ui().set_color(path,id,rgba);
    };
    api.set_wind=[](void*,float x,float z,float strength,float gusts){
        schizo::editor::play_wind().set(x,z,strength,gusts);
    };
    api.place_ready=[](void* ctx,const float pos[3],float radius){
        const auto* play=C(ctx)->playback;
        return !play || play->PlaceReady({pos[0],pos[1],pos[2]},radius);
    };
    api.foliage_push=[](void*,const float pos[3],float radius,float seconds){
        if(pos) schizo::editor::play_wind().push(glm::vec3(pos[0],pos[1],pos[2]),radius,seconds);
    };
    api.melee_attack=[](void* ctx,unsigned e,char* id,int size,float* out)->int{
        ecs::World* w;ecs::Entity ent;
        if(!gp_entity(ctx,e,w,ent))return 0;
        const ecs::MeleeMove* m=ecs::melee_current_attack(*w,ent);if(!m)return 0;
        if(id && size>0){std::snprintf(id,size_t(size),"%s",m->id.c_str());}
        if(out){out[0]=m->damage;out[1]=m->poise;}
        return 1;
    };
    api.gear_action=[](void* ctx,unsigned e,const char* command,int index,const char* argument,char* buffer,int size){
        ecs::World* w;ecs::Entity ent;
        if(!command || !argument || !buffer || size<=0 || !gp_entity(ctx,e,w,ent))return 0;
        std::string cmd=command,result;
        if(cmd=="discard" && ecs::gear_action(*w,ent,"token",index,"")!=argument)result="Selection changed. Choose the item again.";
        else if((cmd=="install" || cmd=="remove" || cmd=="focus" || cmd=="discard") && C(ctx)->network_gear && C(ctx)->network_gear(e,cmd,index,cmd=="discard"?"":argument))result="Requested from host.";
        else result=ecs::gear_action(*w,ent,cmd,index,argument);
        std::snprintf(buffer,size,"%s",result.c_str());return int(result.size());
    };
    api.use_item_at = &api_use_item_at;
    api.event_segment = &api_event_segment;
    api.combat_owner = &api_combat_owner;
    api.nearby_combatants = &api_nearby_combatants;
    api.apply_ability_hit = &api_apply_ability_hit;
    api.report_shot_paths = &api_report_shot_paths;
    api.event_prior_status=[](void* ctx,int index,const char* id){
        auto* c=C(ctx);feed_refresh(c);
        if(id && index>=0 && size_t(index)<c->feed_current.size())
            for(auto& s:c->feed_current[size_t(index)].prior_statuses)if(s.first==id)return s.second;
        return 0;
    };
    api.status_shield = &api_status_shield;
    api.status_info = &api_status_info;
    api.edit_status = &api_edit_status;
    api.attribute_max = &api_attribute_max;
    api.recharge_energy = &api_recharge_energy;
    api.held_weapon_value = &api_held_weapon_value;
    api.modify_weapon_rating = &api_modify_weapon_rating;
    api.damage_poise = &api_damage_poise;
    api.ability_label = &api_ability_label;
    api.camera_target = &api_camera_target;
    api.viewer_effect = &api_viewer_effect;

    api.interact           = &api_interact;
    api.fire_weapon        = &api_fire_weapon;
    api.reload_weapon      = &api_reload_weapon;
    api.drive              = &api_drive;
    api.toggle_flashlight  = &api_toggle_flashlight;
    api.get_param_float    = &api_get_param_float;
    api.get_param_int      = &api_get_param_int;
    api.get_param_bool     = &api_get_param_bool;
    api.get_param_string   = &api_get_param_string;
    api.get_flag           = &api_get_flag;
    api.set_flag           = &api_set_flag;
    api.emit_event         = &api_emit_event;
    api.event_count        = &api_event_count;
    api.event_get          = &api_event_get;
    api.biome_at           = &api_biome_at;
    api.save_game          = &api_save_game;
    api.load_game          = &api_load_game;
    api.show_message       = &api_show_message;
    api.ui_show            = &api_ui_show;
    api.ui_hide            = &api_ui_hide;
    api.ui_set_text        = &api_ui_set_text;
    api.ui_shown           = &api_ui_shown;
    api.set_game_paused    = &api_set_game_paused;
    api.quit_game          = &api_quit_game;
    api.action_down        = &api_action_down;
    api.rebind_action      = &api_rebind_action;
    api.reset_controls     = &api_reset_controls;
    api.key_for_action     = &api_key_for_action;
    api.set_setting        = &api_set_setting;
    api.get_setting        = &api_get_setting;
    api.next_setting       = &api_next_setting;
    api.set_skill_tree     = &api_set_skill_tree;
    api.add_skill_points   = &api_add_skill_points;
    api.skill_state        = &api_skill_state;
    api.skill_points       = &api_skill_points;
    api.ui_selected        = &api_ui_selected;
    api.item_in_slot       = &api_item_in_slot;
    api.give_weapon        = &api_give_weapon;
    api.select_weapon      = &api_select_weapon;
    api.current_weapon     = &api_current_weapon;
    api.unequip_item       = &api_unequip_item;
    api.equipped_item      = &api_equipped_item;
    api.stow_weapon        = &api_stow_weapon;
    api.equip_weapon       = &api_equip_weapon;
    api.set_weapon_slots   = &api_set_weapon_slots;
    api.weapon_in_slot     = &api_weapon_in_slot;
    api.equip_ability      = &api_equip_ability;
    api.apply_status       = &api_apply_status;
    api.status_stacks      = &api_status_stacks;
    api.clear_status       = &api_clear_status;
    api.add_perk           = &api_add_perk;
    api.remove_perk        = &api_remove_perk;
    api.has_perk           = &api_has_perk;
    api.equip_ability_id   = &api_equip_ability_id;
    api.ability_in_slot    = &api_ability_in_slot;
    api.explode            = &api_explode;
    api.shake_camera       = &api_shake_camera;
    api.distance           = &api_distance;
    api.translate          = &api_translate;
    api.get_forward        = &api_get_forward;

    // Scene discovery is read-only and is also needed by multiplayer gameplay.
    api.entity_count = &api_entity_count;
    api.entity_at = &api_entity_at;
    api.entity_name = &api_entity_name;

    // Editor-extension entries: bound only when this ctx was given a registry,
    // so a gameplay script's table keeps them null and a gameplay script cannot
    // register editor commands even by accident.
    if (ctx->commands && ctx->extensions) {
        api.register_command = &api_register_command;
        api.run_command      = &api_run_command;
        api.selected_entity  = &api_selected_entity;
        api.select_entity    = &api_select_entity;
        api.set_status       = &api_set_status;
        // (The parts of a window are bound where windows are drawn: BindExtensionParts.)
        api.register_panel    = &api_register_panel;
        api.register_menu     = &api_register_menu;
        api.register_section  = &api_register_section;
        api.register_importer = &api_register_importer;
        api.import_source     = &api_import_source;
        api.read_file         = &api_read_file;
        api.write_file        = &api_write_file;
        api.rename_entity     = &api_rename_entity;
    }
}

}  // namespace schizo::editor
