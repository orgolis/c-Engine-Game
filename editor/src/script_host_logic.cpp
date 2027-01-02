// ============================================================
// script_host_logic.cpp -- logic graphs as a script backend
// ============================================================
//
// A fourth ScriptHost next to Python, C++ and C#. A ".lgraph" file on an
// entity's Script component is a visual script (vscript/io.h text): it is
// compiled when the entity is first seen in Play mode, "Begin Play" fires
// once, "Tick" every frame, and the file hot-reloads like any other script.
//
// Every entry of the ScriptApi table is registered as a node here, so what a
// Python script can call, a graph can call. An engine capability added to
// ScriptApi needs one more node in register_engine_logic_nodes(), or a line with
// the reason in script_functions_without_node(): script_check fails without.

#include "script_system.h"
#include "entity.h"
#include "scene.h"
#include "logic_debug.h"
#include "logic_nodes.h"

#include "vscript/watch.h"
#include "vscript/io.h"
#include "vscript/link.h"
#include "vscript/macro.h"
#include "vscript/program.h"
#include "vscript/vm.h"

#include "playtest/chance.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace {

using namespace schizo::vs;

using Shared = LogicApiSlot;

glm::vec3 v3(const float f[3]) { return glm::vec3(f[0], f[1], f[2]); }

/// What inputs of a node hold when nothing is wired or typed, where 0 or an
/// empty text would make the node do nothing. A name or a type the node does
/// not have is a mistake in this file: it stops the program at its start.
NodeDef& start_with(NodeDef& d, std::initializer_list<std::pair<const char*, Value>> values) {
    for (const auto& [name, value] : values) {
        const auto pin = std::find_if(d.pins.begin(), d.pins.end(), [&, n = name](const PinDef& p) { return p.input && p.name == n; });
        if (pin == d.pins.end() || !(pin->type == value.type)) throw std::logic_error(d.id + " has no such input: " + name);
        pin->def = value;
    }
    return d;
}

}  // namespace

void register_engine_logic_nodes(schizo::vs::Registry& r, LogicApiSlot* s) {
    using namespace schizo::vs;
    // The lambdas hold `s`, not the table: the table pointer is refreshed every
    // frame, and a missing entry (a test harness fills only some) is a no-op.
#define API (s->api)
    const char* E = "Entity";
    r.pure("entity.find", E, "Find Entity", [s](std::string name) {
        return EntityId{API && API->find_entity ? API->find_entity(API->ctx, name.c_str()) : 0u};
    }, {"Name", "Entity"}).tip("The entity with this name, or none.");
    r.pure("entity.name", E, "Get Name", [s](EntityId e) {
        char name[256] = {};
        if (API && API->entity_name) API->entity_name(API->ctx, e.id, name, sizeof name);
        return std::string(name);
    }, {"Entity", "Name"}).tip("The entity's name (empty when it is gone).");
    r.pure("entity.count", E, "Entity Count", [s]() {
        return int64_t(API && API->entity_count ? API->entity_count(API->ctx) : 0);
    }, {"Count"}).tip("How many entities the scene has. With Entity At in a For Loop: every one of them.");
    r.pure("entity.at", E, "Entity At", [s](int64_t index) {
        return EntityId{API && API->entity_at ? API->entity_at(API->ctx, int(index)) : 0u};
    }, {"Index", "Entity"}).tip("The scene's entity at that place (from 0), or none past the last.");
    r.pure("entity.is_valid", E, "Is Valid", [](EntityId e) { return e.id != 0; }, {"Entity", "Valid"});
    r.pure("entity.get_position", E, "Get Position", [s](EntityId e) {
        float p[3] = {0, 0, 0};
        if (API && API->get_position) API->get_position(API->ctx, e.id, p);
        return v3(p);
    }, {"Entity", "Position"});
    r.fn("entity.set_position", E, "Set Position", [s](EntityId e, glm::vec3 p) {
        if (API && API->set_position) API->set_position(API->ctx, e.id, &p.x);
    }, {"Entity", "Position"});
    r.pure("entity.get_rotation", E, "Get Rotation", [s](EntityId e) {
        float p[3] = {0, 0, 0};
        if (API && API->get_rotation_euler) API->get_rotation_euler(API->ctx, e.id, p);
        return v3(p);
    }, {"Entity", "Degrees"});
    r.fn("entity.set_rotation", E, "Set Rotation", [s](EntityId e, glm::vec3 deg) {
        if (API && API->set_rotation_euler) API->set_rotation_euler(API->ctx, e.id, &deg.x);
    }, {"Entity", "Degrees"});
    r.pure("entity.get_scale", E, "Get Scale", [s](EntityId e) {
        float p[3] = {1, 1, 1};
        if (API && API->get_scale) API->get_scale(API->ctx, e.id, p);
        return v3(p);
    }, {"Entity", "Scale"});
    r.fn("entity.set_scale", E, "Set Scale", [s](EntityId e, glm::vec3 sc) {
        if (API && API->set_scale) API->set_scale(API->ctx, e.id, &sc.x);
    }, {"Entity", "Scale"});
    r.fn("entity.translate", E, "Move By", [s](EntityId e, glm::vec3 d) {
        if (API && API->translate) API->translate(API->ctx, e.id, &d.x);
    }, {"Entity", "Delta"});
    r.pure("entity.forward", E, "Get Forward", [s](EntityId e) {
        float p[3] = {0, 0, -1};
        if (API && API->get_forward) API->get_forward(API->ctx, e.id, p);
        return v3(p);
    }, {"Entity", "Forward"});
    r.pure("entity.distance", E, "Distance Between", [s](EntityId a, EntityId b) {
        return double(API && API->distance ? API->distance(API->ctx, a.id, b.id) : 0.0f);
    }, {"A", "B", "Distance"});
    r.fn("entity.spawn_primitive", E, "Spawn Primitive",
         [s](int64_t shape, glm::vec3 pos, double size, ColorValue color, bool dynamic) {
             return EntityId{API && API->spawn_primitive
                                 ? API->spawn_primitive(API->ctx, int(shape), &pos.x, float(size), &color.rgba.x, dynamic ? 1 : 0)
                                 : 0u};
         }, {"Shape", "Position", "Size", "Color", "Dynamic", "Entity"})
        .tip("Shape: 0 cube, 1 sphere. Dynamic gives it a rigid body.");
    start_with(r.fn("entity.spawn_mesh", E, "Spawn Model", [s](std::string file, glm::vec3 pos, double scale) {
        return EntityId{API && API->spawn_mesh ? API->spawn_mesh(API->ctx, file.c_str(), &pos.x, float(scale)) : 0u};
    }, {"File", "Position", "Scale", "Entity"}).tip("Places a model file of the project in the scene. It has no collision."),
        {{"Scale", Value::number(1.0)}});
    r.fn("entity.spawn_prefab", E, "Spawn Prefab", [s](std::string prefab, glm::vec3 pos, double yaw) {
        return EntityId{API && API->spawn_prefab ? API->spawn_prefab(API->ctx, prefab.c_str(), &pos.x, float(yaw)) : 0u};
    }, {"Prefab", "Position", "Yaw", "Entity"})
        .tip("Places a prefab of the project (assets/prefabs/crate.prefab) with its scripts, its gameplay components and its "
             "collision, turned by Yaw degrees. Entity is its first object, for Destroy Entity. Stop takes it away.");
    r.fn("entity.destroy", E, "Destroy Entity", [s](EntityId e) {
        if (API && API->destroy_entity) API->destroy_entity(API->ctx, e.id);
    }, {"Entity"});
    r.fn("entity.set_color", "Rendering", "Set Color", [s](EntityId e, ColorValue c) {
        if (API && API->set_color) API->set_color(API->ctx, e.id, &c.rgba.x);
    }, {"Entity", "Color"});
    r.fn("entity.set_emissive", "Rendering", "Set Emissive", [s](EntityId e, glm::vec3 rgb, double intensity) {
        if (API && API->set_emissive) API->set_emissive(API->ctx, e.id, &rgb.x, float(intensity));
    }, {"Entity", "Color", "Intensity"});

    const char* I = "Input";
    r.pure("input.key_down", I, "Is Key Down", [s](int64_t key) {
        return API && API->key_down && API->key_down(API->ctx, int(key));
    }, {"Key", "Down"}).tip("Key is a GLFW key code: 32 space, 65 A, 87 W ...");
    r.pure("input.action_down", I, "Is Action Down", [s](std::string action) {
        return API && API->action_down && API->action_down(API->ctx, action.c_str());
    }, {"Action", "Down"}).tip("Whether the key of this action is held: move_forward, jump, fire, interact, ability_1..8, "
                               "or one of the project's own in input.cfg.");
    r.pure("input.mouse_down", I, "Is Mouse Button Down", [s](int64_t button) {
        return API && API->mouse_down && API->mouse_down(API->ctx, int(button));
    }, {"Button", "Down"});
    r.pure("input.mouse_delta", I, "Mouse Delta", [s]() {
        float d[2] = {0, 0};
        if (API && API->mouse_delta) API->mouse_delta(API->ctx, d);
        return glm::vec2(d[0], d[1]);
    }, {"Delta"});

    const char* P = "Physics";
    r.fn("physics.set_velocity", P, "Set Velocity", [s](EntityId e, glm::vec3 v) {
        if (API && API->set_velocity) API->set_velocity(API->ctx, e.id, &v.x);
    }, {"Entity", "Velocity"});
    r.fn("physics.add_impulse", P, "Add Impulse", [s](EntityId e, glm::vec3 v) {
        if (API && API->add_impulse) API->add_impulse(API->ctx, e.id, &v.x);
    }, {"Entity", "Impulse"});
    r.fn("physics.raycast", P, "Raycast", [s](glm::vec3 origin, glm::vec3 dir, double max_dist) {
        float    pos[3] = {0, 0, 0};
        uint32_t hit = 0;
        const bool ok = API && API->raycast && API->raycast(API->ctx, &origin.x, &dir.x, float(max_dist), pos, &hit);
        return std::make_tuple(ok, v3(pos), EntityId{hit});
    }, {"Origin", "Direction", "Max Distance", "Hit", "Position", "Entity"});
    r.pure("physics.place_ready", P, "Place Ready", [s](glm::vec3 pos, double radius) {
        return !API || !API->place_ready || API->place_ready(API->ctx, &pos.x, float(radius));
    }, {"Position", "Radius", "Ready"});

    const char* A = "Audio";
    r.fn("audio.play", A, "Play Audio", [s](EntityId e) { if (API && API->audio_play) API->audio_play(API->ctx, e.id); }, {"Entity"});
    r.fn("audio.stop", A, "Stop Audio", [s](EntityId e) { if (API && API->audio_stop) API->audio_stop(API->ctx, e.id); }, {"Entity"});

    const char* AN = "Animation";
    start_with(r.fn("anim.play", AN, "Play Animation",
                    [s](EntityId e, std::string clip, bool loop, double speed, double blend, bool restart) {
        return API && API->play_animation &&
               API->play_animation(API->ctx, e.id, clip.c_str(), loop, float(speed), float(blend), restart);
    }, {"Entity", "Clip", "Loop", "Speed", "Blend", "Restart", "Done"})
        .tip("Plays a clip of a skinned model by name, over Blend seconds. From then on scripts choose its clips, not its "
             "movement or its graph. Restart off: the clip it already has goes on (or stays at its end)."),
        {{"Speed", Value::number(1.0)}, {"Blend", Value::number(0.2)}});
    start_with(r.fn("anim.play_montage", AN, "Play Montage",
                    [s](EntityId e, std::string clip, std::string slot, double rate, double blend_in, double blend_out) {
        return API && API->play_montage &&
               API->play_montage(API->ctx, e.id, clip.c_str(), slot.c_str(), float(rate), float(blend_in), float(blend_out));
    }, {"Entity", "Clip", "Slot", "Rate", "Blend In", "Blend Out", "Done"})
        .tip("Plays a clip once over what the character's animation graph shows, on a slot: upper, full, or one of its graph's own. "
             "Without a graph the whole body plays it."),
        {{"Slot", Value::string("upper")}, {"Rate", Value::number(1.0)}, {"Blend In", Value::number(0.1)}, {"Blend Out", Value::number(0.2)}});
    start_with(r.fn("anim.stop_montage", AN, "Stop Montage", [s](EntityId e, std::string slot, double blend_out) {
        return API && API->stop_montage && API->stop_montage(API->ctx, e.id, slot.c_str(), float(blend_out));
    }, {"Entity", "Slot", "Blend Out", "Done"}).tip("Ends the montage on that slot before its end."),
        {{"Slot", Value::string("upper")}, {"Blend Out", Value::number(0.2)}});
    r.fn("anim.set_param", AN, "Set Animation Parameter", [s](EntityId e, std::string name, double v) {
        return API && API->set_anim_param && API->set_anim_param(API->ctx, e.id, name.c_str(), float(v));
    }, {"Entity", "Parameter", "Value", "Done"}).tip("Sets a parameter of the character's animation graph by name. A bool is 0 or 1; "
                                                     "a trigger fires when the value is above 0.");
    r.pure("anim.state", AN, "Animation State", [s](EntityId e, int64_t layer) {
        char name[96] = {};
        const int i = API && API->anim_state ? API->anim_state(API->ctx, e.id, int(layer), name, sizeof name) : -1;
        return std::make_tuple(std::string(name), int64_t(i));
    }, {"Entity", "Layer", "State", "Index"}).tip("The state a layer of the character's animation graph is in (Index -1: it has no graph).");
    r.pure("anim.bone_position", AN, "Bone Position", [s](EntityId e, std::string bone) {
        float      p[3] = {0, 0, 0};
        const bool ok = API && API->bone_position && API->bone_position(API->ctx, e.id, bone.c_str(), p);
        return std::make_tuple(ok ? v3(p) : glm::vec3(0.0f), ok);
    }, {"Entity", "Bone", "Position", "Found"}).tip("Where a bone of a skinned model is now, in the world. Found is off when there is no such bone.");
    r.pure("anim.bone_point", AN, "Point on Bone", [s](EntityId e, std::string bone, glm::vec3 point) {
        float      p[3] = {0, 0, 0};
        const bool ok = API && API->bone_point && API->bone_point(API->ctx, e.id, bone.c_str(), &point.x, p);
        return std::make_tuple(ok ? v3(p) : glm::vec3(0.0f), ok);
    }, {"Entity", "Bone", "Model Point", "Position", "Found"})
        .tip("Where a point of the model (in the model's own space, as modelled) is now that this bone carries it, in the world: "
             "a jaw's tip, the middle of a hit region.");
    r.fn("anim.set_bone_rotation", AN, "Set Bone Rotation", [s](EntityId e, std::string bone, glm::vec3 deg) {
        return API && API->set_bone_rotation && API->set_bone_rotation(API->ctx, e.id, bone.c_str(), &deg.x);
    }, {"Entity", "Bone", "Degrees", "Done"}).tip("Turns a bone on top of the animation, about the joint's own axes: a head that follows the player.");

    const char* FX = "Effects";
    start_with(r.fn("effects.show", FX, "Show Effect", [s](std::string effect, glm::vec3 pos, glm::vec3 dir, double scale, double reach) {
        return API && API->spawn_effect &&
               API->spawn_effect(API->ctx, effect.c_str(), &pos.x, &dir.x, float(scale), float(reach));
    }, {"Effect", "Position", "Direction", "Scale", "Reach", "Done"})
        .tip("Shows an effect of the project (an `effect` block) at a place. Reach: how far a beam or a tracer goes, in metres."),
        {{"Direction", Value::vec3({0.0f, 1.0f, 0.0f})}, {"Scale", Value::number(1.0)}, {"Reach", Value::number(10.0)}});
    start_with(r.fn("effects.show_to", FX, "Show Effect to Player",
                    [s](EntityId player, std::string effect, glm::vec3 pos, glm::vec3 dir, double scale, double reach) {
        if (API && API->viewer_effect)
            API->viewer_effect(API->ctx, player.id, effect.c_str(), &pos.x, &dir.x, float(scale), float(reach));
    }, {"Player", "Effect", "Position", "Direction", "Scale", "Reach"}).tip("Like Show Effect, but only this player sees it."),
        {{"Direction", Value::vec3({0.0f, 1.0f, 0.0f})}, {"Scale", Value::number(1.0)}, {"Reach", Value::number(10.0)}});

    const char* G = "Gameplay";
    r.pure("gameplay.get_attribute", G, "Get Attribute", [s](EntityId e, std::string n) {
        return double(API && API->get_attribute ? API->get_attribute(API->ctx, e.id, n.c_str()) : 0.0f);
    }, {"Entity", "Attribute", "Value"});
    r.fn("gameplay.set_attribute", G, "Set Attribute", [s](EntityId e, std::string n, double v) {
        if (API && API->set_attribute) API->set_attribute(API->ctx, e.id, n.c_str(), float(v));
    }, {"Entity", "Attribute", "Value"});
    r.fn("gameplay.adjust_attribute", G, "Adjust Attribute", [s](EntityId e, std::string n, double d) {
        if (API && API->adjust_attribute) API->adjust_attribute(API->ctx, e.id, n.c_str(), float(d));
    }, {"Entity", "Attribute", "Delta"});
    r.pure("gameplay.attribute_max", G, "Get Attribute Maximum", [s](EntityId e, std::string n) {
        return double(API && API->attribute_max ? API->attribute_max(API->ctx, e.id, n.c_str()) : 0.0f);
    }, {"Entity", "Attribute", "Maximum"}).tip("The most an attribute of the entity can be: Health's full value.");
    r.pure("gameplay.has_tag", G, "Has Tag", [s](EntityId e, std::string t) {
        return API && API->has_tag && API->has_tag(API->ctx, e.id, t.c_str());
    }, {"Entity", "Tag", "Result"});
    r.fn("gameplay.add_tag", G, "Add Tag", [s](EntityId e, std::string t) {
        if (API && API->add_tag) API->add_tag(API->ctx, e.id, t.c_str());
    }, {"Entity", "Tag"});
    r.fn("gameplay.remove_tag", G, "Remove Tag", [s](EntityId e, std::string t) {
        if (API && API->remove_tag) API->remove_tag(API->ctx, e.id, t.c_str());
    }, {"Entity", "Tag"});
    r.fn("gameplay.apply_damage", G, "Apply Damage", [s](EntityId e, double amount, std::string type) {
        return double(API && API->apply_damage ? API->apply_damage(API->ctx, e.id, float(amount), type.c_str()) : 0.0f);
    }, {"Target", "Amount", "Type", "Dealt"});
    r.fn("gameplay.apply_heal", G, "Apply Heal", [s](EntityId e, std::string attr, double amount) {
        if (API && API->apply_heal) API->apply_heal(API->ctx, e.id, attr.c_str(), float(amount));
    }, {"Target", "Attribute", "Amount"});
    r.fn("gameplay.activate_ability", G, "Activate Ability", [s](EntityId e, int64_t index, EntityId target) {
        return API && API->activate_ability && API->activate_ability(API->ctx, e.id, int(index), target.id);
    }, {"Entity", "Index", "Target", "Activated"});
    r.fn("gameplay.grant_xp", G, "Grant XP", [s](EntityId e, double amount) {
        if (API && API->grant_xp) API->grant_xp(API->ctx, e.id, float(amount));
    }, {"Entity", "Amount"});
    r.pure("gameplay.get_level", G, "Get Level", [s](EntityId e) {
        return int64_t(API && API->get_level ? API->get_level(API->ctx, e.id) : 0);
    }, {"Entity", "Level"});
    r.fn("gameplay.unlock_skill", G, "Unlock Skill", [s](EntityId e, std::string node) {
        return API && API->unlock_skill && API->unlock_skill(API->ctx, e.id, node.c_str());
    }, {"Entity", "Skill", "Unlocked"}).tip("Learns a skill of the entity's skill tree: spends its points, needs what it "
                                            "requires first, gives its bonuses and tags, and puts its abilities on the Ability Bar.");
    r.fn("gameplay.set_skill_tree", G, "Set Skill Tree", [s](EntityId e, std::string tree) {
        return API && API->set_skill_tree && API->set_skill_tree(API->ctx, e.id, tree.c_str());
    }, {"Entity", "Tree", "Done"}).tip("Gives the entity the skill tree written in the project's data (skill blocks with "
                                       "this tree), with what learning needs: a progression (levels, points).");
    r.fn("gameplay.add_skill_points", G, "Add Skill Points", [s](EntityId e, int64_t points) {
        if (API && API->add_skill_points) API->add_skill_points(API->ctx, e.id, int(points));
    }, {"Entity", "Points"});
    r.pure("gameplay.skill_state", G, "Skill State", [s](EntityId e, std::string skill) {
        const int st = API && API->skill_state ? API->skill_state(API->ctx, e.id, skill.c_str()) : 0;
        return std::make_tuple(st == 2, st == 1);
    }, {"Entity", "Skill", "Learned", "Can Learn"});
    r.fn("gameplay.equip_ability", G, "Equip Ability", [s](EntityId e, int64_t known, int64_t slot) {
        return API && API->equip_ability && API->equip_ability(API->ctx, e.id, int(known), int(slot));
    }, {"Entity", "Known", "Slot", "Equipped"}).tip("Puts one of the abilities the entity knows (its place in the known list -- "
                                                    "a grid bound to player.known_abilities -- from 0) into an ability slot "
                                                    "(from 0). Already in another slot: they change places.");
    // 0.8.68: statuses and perks (.items `status` / `perk` blocks), abilities by id.
    r.fn("gameplay.apply_status", G, "Apply Status", [s](EntityId e, std::string status, int64_t stacks, EntityId by) {
        return int64_t(API && API->apply_status ? API->apply_status(API->ctx, e.id, status.c_str(), int(stacks), by.id) : 0);
    }, {"Entity", "Status", "Stacks", "By", "Now"}).tip("Puts stacks of a status (a `status` block) on the entity; By: who put "
                                                       "it on (0: no one). Now: the stacks it has after (0: refused).");
    r.pure("gameplay.status_stacks", G, "Status Stacks", [s](EntityId e, std::string status) {
        return int64_t(API && API->status_stacks ? API->status_stacks(API->ctx, e.id, status.c_str()) : 0);
    }, {"Entity", "Status", "Stacks"});
    r.pure("gameplay.status_info", G, "Status Details", [s](EntityId e, std::string status) {
        uint32_t  by = 0;
        float     left = 0.0f;
        const int stacks = API && API->status_info ? API->status_info(API->ctx, e.id, status.c_str(), &by, &left) : 0;
        return std::make_tuple(int64_t(stacks), EntityId{by}, double(left));
    }, {"Entity", "Status", "Stacks", "By", "Seconds Left"}).tip("A status the entity has: its stacks (0: it has none), who put it on, "
                                                                 "and how long it lasts.");
    r.pure("gameplay.status_shield", G, "Status Shield", [s](EntityId e, std::string status) {
        return double(API && API->status_shield ? API->status_shield(API->ctx, e.id, status.c_str()) : 0.0f);
    }, {"Entity", "Status", "Shield"}).tip("How much damage the shield of this status still takes.");
    r.fn("gameplay.edit_status", G, "Change Status", [s](EntityId e, std::string status, int64_t stacks, double seconds, double delay) {
        if (API && API->edit_status) API->edit_status(API->ctx, e.id, status.c_str(), int(stacks), float(seconds), float(delay));
    }, {"Entity", "Status", "Add Stacks", "Add Seconds", "Delay Decay"})
        .tip("Changes a status the entity already has: stacks more or fewer (none left: it goes), seconds more or fewer. "
             "Delay Decay: the next stack is lost that many seconds later.");
    r.fn("gameplay.clear_status", G, "Clear Status", [s](EntityId e, std::string status) {
        return API && API->clear_status && API->clear_status(API->ctx, e.id, status.c_str());
    }, {"Entity", "Status", "Had It"});
    r.fn("gameplay.add_perk", G, "Add Perk", [s](EntityId e, std::string perk) {
        return API && API->add_perk && API->add_perk(API->ctx, e.id, perk.c_str());
    }, {"Entity", "Perk", "Added"}).tip("Gives the entity a perk (a `perk` block): its bonuses, tags and rules, until it is taken away.");
    r.fn("gameplay.remove_perk", G, "Remove Perk", [s](EntityId e, std::string perk) {
        return API && API->remove_perk && API->remove_perk(API->ctx, e.id, perk.c_str());
    }, {"Entity", "Perk", "Removed"});
    r.pure("gameplay.has_perk", G, "Has Perk", [s](EntityId e, std::string perk) {
        return API && API->has_perk && API->has_perk(API->ctx, e.id, perk.c_str());
    }, {"Entity", "Perk", "Has It"});
    r.fn("gameplay.equip_ability_id", G, "Equip Ability By Id", [s](EntityId e, std::string ability, int64_t slot) {
        return API && API->equip_ability_id && API->equip_ability_id(API->ctx, e.id, ability.c_str(), int(slot));
    }, {"Entity", "Ability", "Slot", "Equipped"}).tip("Puts an ability (by its id) into an ability slot (from 0); the entity knows "
                                                      "it from then on. Already in another slot: they change places.");
    r.pure("gameplay.ability_label", G, "Ability Has Label", [s](std::string ability, std::string label) {
        return API && API->ability_label && API->ability_label(API->ctx, ability.c_str(), label.c_str());
    }, {"Ability", "Label", "Result"}).tip("Whether an ability (by its id) has this label in the project's data.");
    start_with(r.fn("gameplay.recharge_abilities", G, "Recharge Abilities", [s](EntityId e, std::string label, double percent) {
        if (API && API->recharge_energy) API->recharge_energy(API->ctx, e.id, label.c_str(), float(percent));
    }, {"Entity", "Label", "Percent"}).tip("The abilities on the entity's bar with this label (all: every one) are ready sooner, "
                                           "by this part of their cooldown."),
        {{"Label", Value::string("all")}, {"Percent", Value::number(100.0)}});
    r.pure("gameplay.ability_in_slot", G, "Ability In Slot", [s](EntityId e, int64_t slot) {
        char id[128] = {0};
        if (API && API->ability_in_slot) API->ability_in_slot(API->ctx, e.id, int(slot), id, sizeof id);
        return std::string(id);
    }, {"Entity", "Slot", "Ability"});
    r.fn("gameplay.explode", G, "Explode", [s](glm::vec3 at, double radius, double damage, double force, std::string effect, EntityId by) {
        const float p[3] = {at.x, at.y, at.z};
        return int64_t(API && API->explode ? API->explode(API->ctx, p, float(radius), float(damage), float(force), effect.c_str(), by.id) : 0);
    }, {"Position", "Radius", "Damage", "Force", "Effect", "By", "Hurt"}).tip(
        "An explosion: damage to everyone within the radius (a quarter of it at the edge), things thrown at Force m/s, "
        "people near it knocked down, the camera shaken, Effect shown (empty: the built-in explosion).");
    r.fn("gameplay.shake_camera", G, "Shake Camera", [s](double strength) {
        if (API && API->shake_camera) API->shake_camera(API->ctx, float(strength));
    }, {"Strength"}).tip("Shakes the Play camera (0..1, added to what shakes it now); it settles by itself.");
    r.pure("gameplay.skill_points", G, "Skill Points", [s](EntityId e) {
        return int64_t(API && API->skill_points ? API->skill_points(API->ctx, e.id) : 0);
    }, {"Entity", "Points"});
    r.pure("ui.selected_slot", "UI", "Selected Slot", [s](std::string path, std::string id) {
        return int64_t(API && API->ui_selected ? API->ui_selected(API->ctx, path.c_str(), id.c_str()) : -1);
    }, {"File", "Id", "Index"}).tip("The selected cell of a slots grid in a shown UI document (-1 when none).");
    r.pure("items.in_slot", "Gameplay|Items", "Item In Slot", [s](EntityId e, int64_t index) {
        char id[96] = {}, name[96] = {};
        int count = 0;
        if (API && API->item_in_slot) API->item_in_slot(API->ctx, e.id, int(index), id, sizeof id, name, sizeof name, &count);
        return std::make_tuple(std::string(id), std::string(name), int64_t(count));
    }, {"Entity", "Index", "Item", "Name", "Count"}).tip("What is in the entity's inventory at that place (empty when nothing).");
    r.fn("weapons.give", "Gameplay|Weapons", "Give Weapon", [s](EntityId e, std::string weapon) {
        return API && API->give_weapon && API->give_weapon(API->ctx, e.id, weapon.c_str());
    }, {"Entity", "Weapon", "Given"}).tip("The entity carries this gun from now on (a weapon block's id), with a full "
                                         "magazine, in its first empty weapon slot; an empty hand takes it. With every "
                                         "slot full it goes into the bag. False if it already has it.");
    r.fn("weapons.select", "Gameplay|Weapons", "Select Weapon", [s](EntityId e, int64_t index) {
        return API && API->select_weapon && API->select_weapon(API->ctx, e.id, int(index));
    }, {"Entity", "Index", "Switched"}).tip("Draws the gun in that weapon slot (from 0).");
    r.fn("weapons.stow", "Gameplay|Weapons", "Stow Weapon", [s](EntityId e, int64_t index) {
        return API && API->stow_weapon && API->stow_weapon(API->ctx, e.id, int(index));
    }, {"Entity", "Index", "Stowed"}).tip("Puts the gun in that weapon slot (from 0) into the bag, the rounds in its "
                                         "magazine with it; the slot is then empty. False when the bag has no room.");
    r.fn("weapons.equip", "Gameplay|Weapons", "Equip Weapon", [s](EntityId e, std::string weapon, int64_t slot) {
        return API && API->equip_weapon && API->equip_weapon(API->ctx, e.id, weapon.c_str(), int(slot));
    }, {"Entity", "Weapon", "Slot", "Equipped"}).tip("Takes a gun out of the bag into a weapon slot (from 0; -1: the first "
                                                    "empty one, and with all full the gun in hand's). What was there goes "
                                                    "into the bag. Use Item on a gun does the same with -1.");
    r.fn("weapons.set_slots", "Gameplay|Weapons", "Set Weapon Slots", [s](EntityId e, int64_t count) {
        if (API && API->set_weapon_slots) API->set_weapon_slots(API->ctx, e.id, int(count));
    }, {"Entity", "Count"}).tip("How many guns the entity can carry (0: any number). More are put into the bag.");
    r.pure("weapons.in_slot", "Gameplay|Weapons", "Weapon In Slot", [s](EntityId e, int64_t index) {
        char id[96] = {}, name[96] = {};
        if (API && API->weapon_in_slot) API->weapon_in_slot(API->ctx, e.id, int(index), id, sizeof id, name, sizeof name);
        return std::make_tuple(std::string(id), std::string(name));
    }, {"Entity", "Index", "Weapon", "Name"}).tip("The gun in that weapon slot (from 0); empty when there is none.");
    r.pure("weapons.current", "Gameplay|Weapons", "Current Weapon", [s](EntityId e) {
        char id[96] = {};
        const int i = API && API->current_weapon ? API->current_weapon(API->ctx, e.id, id, sizeof id) : -1;
        return std::make_tuple(std::string(id), int64_t(i));
    }, {"Entity", "Weapon", "Index"});
    r.fn("items.unequip", "Gameplay|Items", "Unequip Item", [s](EntityId e, std::string slot) {
        return API && API->unequip_item && API->unequip_item(API->ctx, e.id, slot.c_str());
    }, {"Entity", "Slot", "Unequipped"}).tip("Takes off what is worn in that slot (head, chest...), into the bag.");
    r.pure("items.equipped", "Gameplay|Items", "Equipped Item", [s](EntityId e, std::string slot) {
        char id[96] = {}, name[96] = {};
        if (API && API->equipped_item) API->equipped_item(API->ctx, e.id, slot.c_str(), id, sizeof id, name, sizeof name);
        return std::make_tuple(std::string(id), std::string(name));
    }, {"Entity", "Slot", "Item", "Name"});
    r.fn("gameplay.send_state_event", G, "Send State Event", [s](EntityId e, std::string ev) {
        return API && API->send_state_event && API->send_state_event(API->ctx, e.id, ev.c_str());
    }, {"Entity", "Event", "Changed"});
    r.pure("gameplay.in_state", G, "Is In State", [s](EntityId e, std::string st) {
        return API && API->in_state && API->in_state(API->ctx, e.id, st.c_str());
    }, {"Entity", "State", "Result"});
    r.fn("gameplay.interact", G, "Interact", [s](EntityId e) {
        return API && API->interact && API->interact(API->ctx, e.id);
    }, {"Entity", "Interacted"});
    r.fn("gameplay.drive", G, "Drive Vehicle", [s](EntityId e, double throttle, double steer, bool brake, bool boost) {
        if (API && API->drive) API->drive(API->ctx, e.id, float(throttle), float(steer), brake ? 1 : 0, boost ? 1 : 0);
    }, {"Vehicle", "Throttle", "Steer", "Brake", "Boost"});
    r.fn("gameplay.toggle_flashlight", G, "Toggle Flashlight", [s](EntityId e) {
        return API && API->toggle_flashlight && API->toggle_flashlight(API->ctx, e.id);
    }, {"Entity", "On"});

    const char* CB = "Gameplay|Combat";
    start_with(r.fn("combat.set_damage_receiver", CB, "Set Damage Receiver", [s](EntityId part, EntityId owner, double multiplier) {
        return API && API->set_damage_receiver && API->set_damage_receiver(API->ctx, part.id, owner.id, float(multiplier));
    }, {"Part", "Owner", "Multiplier", "Done"})
        .tip("Damage to Part goes to Owner's health, times Multiplier: a weak point, or many parts with one health."),
        {{"Multiplier", Value::number(1.0)}});
    r.pure("combat.owner", CB, "Damage Owner", [s](EntityId e) {
        return EntityId{API && API->combat_owner ? API->combat_owner(API->ctx, e.id) : 0u};
    }, {"Entity", "Owner"}).tip("Whose health damage to this entity goes to: its owner's when it is a part, else its own.");
    start_with(r.pure("combat.nearby", CB, "Nearby Combatants", [s](EntityId caster, glm::vec3 center, double radius, bool allies) {
        uint32_t  ids[128] = {};
        const int n = API && API->nearby_combatants
                          ? API->nearby_combatants(API->ctx, caster.id, &center.x, float(radius), allies, ids, int(std::size(ids))) : 0;
        std::vector<EntityId> out;
        for (int i = 0; i < std::min(n, int(std::size(ids))); ++i) out.push_back(EntityId{ids[i]});
        return out;
    }, {"Caster", "Center", "Radius", "Allies", "Entities"})
        .tip("Everyone alive within the radius: Caster's enemies, or with Allies on, Caster and its team. At most 128."),
        {{"Radius", Value::number(5.0)}});
    start_with(r.pure("combat.camera_target", CB, "Camera Target", [s](EntityId player, double range) {
        return EntityId{API && API->camera_target ? API->camera_target(API->ctx, player.id, float(range)) : 0u};
    }, {"Player", "Range", "Entity"}).tip("Whom the Play camera looks at within the range, or none. Player: who is looking."),
        {{"Range", Value::number(50.0)}});
    start_with(r.fn("combat.apply_ability_hit", CB, "Apply Ability Hit", [s](EntityId caster, EntityId target, std::string ability, double scale) {
        return double(API && API->apply_ability_hit
                          ? API->apply_ability_hit(API->ctx, caster.id, target.id, ability.c_str(), float(scale)) : 0.0f);
    }, {"Caster", "Target", "Ability", "Scale", "Dealt"})
        .tip("Target is hit by the ability as if Caster had cast it: its damage times Scale, and what else it does to those it hits."),
        {{"Scale", Value::number(1.0)}});
    r.fn("combat.damage_poise", CB, "Damage Poise", [s](EntityId target, EntityId by, double amount) {
        if (API && API->damage_poise) API->damage_poise(API->ctx, target.id, by.id, float(amount));
    }, {"Target", "By", "Amount"}).tip("Takes poise from Target; with none left it staggers. By (who did it) has to be there.");
    r.pure("combat.melee_attack", CB, "Melee Attack", [s](EntityId e) {
        char       move[96] = {};
        float      hit[2] = {0, 0};
        const bool on = API && API->melee_attack && API->melee_attack(API->ctx, e.id, move, sizeof move, hit) != 0;
        return std::make_tuple(on, std::string(move), double(hit[0]), double(hit[1]));
    }, {"Entity", "Attacking", "Move", "Damage", "Poise"}).tip("The melee move the entity is in the middle of, and what it does when it hits.");
    start_with(r.fn("combat.report_shot_paths", CB, "Report Shot Paths", [s](bool on) {
        if (API && API->report_shot_paths) API->report_shot_paths(API->ctx, on);
    }, {"Enabled"}).tip("From now on every shot of a gun without projectiles is the gameplay event \"weapon.path\". Event Segment says where it went."),
        {{"Enabled", Value::boolean(true)}});
    start_with(r.pure("combat.event_segment", CB, "Event Segment", [s](int64_t event) {
        float      a[3] = {0, 0, 0}, b[3] = {0, 0, 0};
        const bool ok = API && API->event_segment && API->event_segment(API->ctx, int(event), a, b);
        return std::make_tuple(ok ? v3(a) : glm::vec3(0.0f), ok ? v3(b) : glm::vec3(0.0f), ok);
    }, {"Event", "Start", "End", "Found"})
        .tip("Where a gameplay event went from and to (weapon.path, ability.impact). Event: the Index of On Gameplay Event or "
             "On Event About Me, which is good until the end of that frame, so not after a Delay."),
        {{"Event", Value::integer(-1)}});
    start_with(r.pure("combat.event_prior_status", CB, "Event Prior Status", [s](int64_t event, std::string status) {
        return int64_t(API && API->event_prior_status ? API->event_prior_status(API->ctx, int(event), status.c_str()) : 0);
    }, {"Event", "Status", "Stacks"})
        .tip("How many stacks of a status the target had when it was hit, before the hit changed them. Event: the Index of On "
             "Gameplay Event or On Event About Me, which is good until the end of that frame, so not after a Delay."),
        {{"Event", Value::integer(-1)}});

    const char* IT = "Gameplay|Items";
    r.fn("items.add", IT, "Add Item", [s](EntityId e, std::string def, int64_t qty) {
        return int64_t(API && API->add_item ? API->add_item(API->ctx, e.id, def.c_str(), int(qty)) : qty);
    }, {"Entity", "Item", "Quantity", "Leftover"});
    r.pure("items.count", IT, "Item Count", [s](EntityId e, std::string def) {
        return int64_t(API && API->item_count ? API->item_count(API->ctx, e.id, def.c_str()) : 0);
    }, {"Entity", "Item", "Count"});
    r.fn("items.equip", IT, "Equip Item", [s](EntityId e, std::string def) {
        return API && API->equip_item && API->equip_item(API->ctx, e.id, def.c_str());
    }, {"Entity", "Item", "Equipped"});
    r.fn("items.use_at", IT, "Use Inventory Slot", [s](EntityId e, int64_t index) {
        return API && API->use_item_at && API->use_item_at(API->ctx, e.id, int(index));
    }, {"Entity", "Index", "Used"});
    r.fn("items.use", IT, "Use Item", [s](EntityId e, std::string def) {
        return API && API->use_item && API->use_item(API->ctx, e.id, def.c_str());
    }, {"Entity", "Item", "Used"});
    start_with(r.fn("items.gear_action", IT, "Gear Action", [s](EntityId e, std::string action, int64_t index, std::string argument) {
        // Called once whatever comes back: it can install or discard something.
        char text[8192] = {};
        if (API && API->gear_action) API->gear_action(API->ctx, e.id, action.c_str(), int(index), argument.c_str(), text, sizeof text);
        return std::string(text);
    }, {"Entity", "Action", "Index", "Argument", "Result"})
        .tip("Asks about or changes the gear at a place in the bag (from 0), and gives the answer as text. Action: details, about, "
             "tier, entry, mods, mod_effect, set, perks, option, label, capacity, active, focus_info, focus, install, remove, token, discard."),
        {{"Action", Value::string("details")}});
    const char* QU = "Gameplay|Quests";
    r.fn("quests.start", QU, "Start Quest", [s](EntityId e, std::string quest) {
        return API && API->start_quest && API->start_quest(API->ctx, e.id, quest.c_str());
    }, {"Entity", "Quest", "Started"}).tip("Begins a quest of the project (assets/gameplay/quests) by its id. Started is off when it is under way or done, or "
                                           "another one has to be done before. On Gameplay Event quest.start, quest.stage and quest.complete follow, with the id as Param.");
    r.fn("quests.drop", QU, "Give Up Quest", [s](EntityId e, std::string quest) {
        return API && API->drop_quest && API->drop_quest(API->ctx, e.id, quest.c_str());
    }, {"Entity", "Quest", "Done"}).tip("Takes a quest that is under way out of the journal. It can be begun again.");
    r.pure("quests.state", QU, "Quest State", [s](EntityId e, std::string quest) {
        const int state = API && API->quest_state ? API->quest_state(API->ctx, e.id, quest.c_str()) : 0;
        return std::make_tuple(state == 1, state == 2);
    }, {"Entity", "Quest", "Under Way", "Done"});
    const char* TR = "Gameplay|Crafting and Shops";
    r.fn("goods.craft", TR, "Craft", [s](EntityId e, std::string recipe) {
        return API && API->craft_item && API->craft_item(API->ctx, e.id, recipe.c_str());
    }, {"Entity", "Recipe", "Made"}).tip("Makes something by a recipe of the project (assets/gameplay/recipes): what it uses goes, what it makes comes. All or nothing.");
    start_with(r.fn("goods.buy", TR, "Buy", [s](EntityId e, EntityId shop, std::string item, int64_t count) {
        return count > 0 && API && API->trade && API->trade(API->ctx, e.id, shop.id, item.c_str(), int(count));
    }, {"Entity", "Shop", "Item", "Count", "Bought"}).tip("Shop: an object with the Vendor component. Bought is off when it is sold out, too dear, or there is no room in the bag."),
        {{"Count", Value::integer(1)}});
    start_with(r.fn("goods.sell", TR, "Sell", [s](EntityId e, EntityId shop, std::string item, int64_t count) {
        return count > 0 && API && API->trade && API->trade(API->ctx, e.id, shop.id, item.c_str(), -int(count));
    }, {"Entity", "Shop", "Item", "Count", "Sold"}).tip("Shop: an object with the Vendor component. It pays its part of the item's value."),
        {{"Count", Value::integer(1)}});
    start_with(r.pure("goods.money", TR, "Money", [s](EntityId e, std::string currency) {
        return double(API && API->money ? API->money(API->ctx, e.id, currency.c_str()) : 0.0f);
    }, {"Entity", "Currency", "Amount"}), {{"Currency", Value::string("Gold")}});
    start_with(r.fn("goods.change_money", TR, "Change Money", [s](EntityId e, double amount, std::string currency) {
        return API && API->change_money && API->change_money(API->ctx, e.id, float(amount), currency.c_str());
    }, {"Entity", "Amount", "Currency", "Done"}).tip("Gives money, or takes it with an amount below 0. Done is off when there is not enough to take."),
        {{"Currency", Value::string("Gold")}});
    r.fn("goods.open", TR, "Open Shop", [s](EntityId e, EntityId shop) {
        return API && API->deal_with && API->deal_with(API->ctx, e.id, shop.id);
    }, {"Entity", "Shop", "Opened"}).tip("Opens the screen of a shop, a crafting station, a chest or a machine, as using it does. No Shop: closes it.");
    const char* BU = "Gameplay|Building";
    r.fn("building.build", BU, "Build", [s](EntityId e, std::string building, glm::vec3 pos, double yaw) {
        return EntityId{API && API->build ? API->build(API->ctx, e.id, building.c_str(), &pos.x, float(yaw)) : 0u};
    }, {"Entity", "Building", "Position", "Turn", "Built"}).tip("Builds something of the project (assets/gameplay/buildings) as the player would: paid for from the bag of Entity, "
                                                                "within its reach, where there is room. Built is nothing when it could not be. On Gameplay Event building.placed follows.");
    r.fn("building.take_down", BU, "Take Down", [s](EntityId e, EntityId building) {
        return API && API->take_down && API->take_down(API->ctx, e.id, building.id);
    }, {"Entity", "Building", "Done"}).tip("Takes down what was built. Entity gets back the cost, as the building says, and all that lay in it.");
    const char* VE = "Gameplay|Vehicles";
    r.fn("vehicle.enter", VE, "Enter Vehicle", [s](EntityId e, EntityId vehicle) {
        return API && API->enter_vehicle && API->enter_vehicle(API->ctx, e.id, vehicle.id);
    }, {"Entity", "Vehicle", "Done"}).tip("Entity sits down in the vehicle, as using it does. No Vehicle: gets out. Done is false when somebody sits in it.");
    r.pure("vehicle.speed", VE, "Get Vehicle Speed", [s](EntityId e) {
        return double(API && API->vehicle_speed ? API->vehicle_speed(API->ctx, e.id) : 0.0f);
    }, {"Vehicle", "Speed"}).tip("In m/s, below 0 backwards. Vehicle may be its driver as well.");
    r.fn("race.start", VE, "Start Race", [s](EntityId e, std::string track) {
        return API && API->start_race && API->start_race(API->ctx, e.id, track.c_str());
    }, {"Entity", "Track", "Done"}).tip("The clock runs, and the first gate shows. Driving through gate 1 does the same. No Track: gives the race up.");
    r.pure("race.state", VE, "Get Race", [s](EntityId e) {
        int lap = 0, gate = 0; float time = 0.0f, best = 0.0f;
        const int state = API && API->race_state ? API->race_state(API->ctx, e.id, &lap, &gate, &time, &best) : 0;
        return std::make_tuple(state == 1, state == 2, int64_t(lap), int64_t(gate), double(time), double(best));
    }, {"Entity", "Racing", "Finished", "Lap", "Next Gate", "Time", "Best Lap"}).tip("Where Entity is in its race.");
    const char* FA = "Gameplay|Factions";
    r.pure("faction.standing", FA, "Friend or Enemy", [s](EntityId e, EntityId other) {
        const int v = API && API->standing ? API->standing(API->ctx, e.id, other.id) : 1;
        return std::make_tuple(v == 2, v == 0);
    }, {"Entity", "Other", "Friend", "Enemy"}).tip("By team, faction and reputation. Neither: they have nothing to do with each other.");
    r.fn("faction.join", FA, "Set Faction", [s](EntityId e, std::string faction) {
        if (API && API->set_faction) API->set_faction(API->ctx, e.id, faction.c_str());
    }, {"Entity", "Faction"}).tip("Entity belongs to this faction from now on. Empty: to none.");
    r.fn("faction.relation", FA, "Set Faction Standing", [s](std::string a, std::string b, bool friends, bool enemies) {
        if (API && API->set_factions) API->set_factions(API->ctx, a.c_str(), b.c_str(), enemies ? 0 : friends ? 2 : 1);
    }, {"Faction", "Other Faction", "Friends", "Enemies"}).tip("What two factions are to each other until the game ends. Neither: neutral.");
    r.pure("faction.reputation", FA, "Get Reputation", [s](EntityId e, std::string faction) {
        return double(API && API->reputation ? API->reputation(API->ctx, e.id, faction.c_str()) : 0.0f);
    }, {"Entity", "Faction", "Reputation"});
    r.fn("faction.change_reputation", FA, "Change Reputation", [s](EntityId e, std::string faction, double points) {
        if (API && API->change_reputation) API->change_reputation(API->ctx, e.id, faction.c_str(), float(points));
    }, {"Entity", "Faction", "Points"}).tip("What a faction thinks of Entity: from `likes_above` on it is a friend, below `hates_below` an enemy.");
    const char* SO = "Gameplay|Players";
    r.fn("social.submit_score", SO, "Submit Score", [s](std::string board, EntityId e, double value) {
        return int64_t(API && API->submit_score ? API->submit_score(API->ctx, board.c_str(), e.id, float(value)) : 0);
    }, {"Board", "Entity", "Value", "Place"}).tip("A result for a leaderboard, under the player's name (or the object's). Place: from 1; 0 when it is not among the best.");
    r.pure("social.get_score", SO, "Get Score", [s](std::string board, int64_t place) {
        char name[96] = {}; float v = 0.0f;
        const bool there = API && API->get_score && API->get_score(API->ctx, board.c_str(), int(place), name, sizeof name, &v);
        return std::make_tuple(std::string(name), double(v), there);
    }, {"Board", "Place", "Name", "Value", "There"}).tip("Who is at a place of a leaderboard; the first is 1.");
    r.fn("social.chat_message", SO, "Chat Message", [s](EntityId to, std::string text) {
        if (API && API->chat_message) API->chat_message(API->ctx, to.id, text.c_str());
    }, {"To", "Text"}).tip("A line in the chat from the game. To nobody: everybody sees it.");
    r.pure("social.player_name", SO, "Player Name", [s](EntityId e) {
        char name[96] = {};
        const bool is = API && API->player_name && API->player_name(API->ctx, e.id, name, sizeof name);
        return std::make_tuple(std::string(name), is);
    }, {"Entity", "Name", "Is Player"});
    r.fn("social.invite", SO, "Invite Player", [s](EntityId e, EntityId other, std::string to) {
        return bool(API && API->social && API->social(API->ctx, e.id, to == "trade" ? "trade" : to == "guild" ? "guild_invite" : "party_invite", std::to_string(other.id).c_str()));
    }, {"Entity", "Other", "To", "Done"}).tip("Entity asks another player: To is party, guild or trade.");
    r.fn("social.do", SO, "Social Action", [s](EntityId e, std::string what, std::string text) {
        return bool(API && API->social && API->social(API->ctx, e.id, what.c_str(), text.c_str()));
    }, {"Entity", "What", "Text", "Done"}).tip("What a button of the player screen does: say, party_leave, guild_found, guild_leave, accept, decline, trade_agree, trade_close ...");
    const char* CU = "Cutscene";
    r.fn("cutscene.play", CU, "Play Cutscene", [s](std::string file) { return bool(API && API->play_cutscene && API->play_cutscene(API->ctx, file.c_str())); },
         {"File", "Started"}).tip("Plays a .seq file of the project, made in the Timeline. On Gameplay Event: cutscene.begin, cutscene.end, and the events written in it.");
    r.fn("cutscene.skip", CU, "Skip Cutscene", [s] { if (API && API->skip_cutscene) API->skip_cutscene(API->ctx); }, {}).tip("To its end at once.");
    r.pure("cutscene.plays", CU, "Cutscene Plays", [s] { return bool(API && API->cutscene_plays && API->cutscene_plays(API->ctx)); }, {"Plays"});
    const char* DI = "Gameplay|Dialogue";
    r.fn("dialogue.start", DI, "Start Dialogue", [s](EntityId e, EntityId other, std::string dialogue) {
        return bool(API && API->start_talk && API->start_talk(API->ctx, e.id, other.id, dialogue.c_str()));
    }, {"Entity", "With", "Dialogue", "Started"}).tip("Entity begins to talk. No Dialogue: what With has to say (its Talker). On Gameplay Event: talk.line (dialogue.line), talk.answer, talk.end.");
    r.fn("dialogue.end", DI, "End Dialogue", [s](EntityId e) { if (API && API->end_talk) API->end_talk(API->ctx, e.id); }, {"Entity"});
    r.pure("dialogue.line", DI, "Get Dialogue Line", [s](EntityId e) {
        char t[256] = {};
        const bool talks = API && API->talk_line && API->talk_line(API->ctx, e.id, t, sizeof t);
        return std::make_tuple(std::string(t), talks);
    }, {"Entity", "Line", "Talking"}).tip("Where a talk is: the dialogue and the line, farmer.hello.");
    const char* AI = "Gameplay|AI";
    r.fn("agent.behave", AI, "Set Behavior", [s](EntityId e, std::string behavior) {
        return bool(API && API->agent_behave && API->agent_behave(API->ctx, e.id, behavior.c_str()));
    }, {"Agent", "Behavior", "Done"}).tip("From now on the agent does what this behavior of the project says. Empty: what every agent does.");
    r.pure("agent.step", AI, "Behavior Step", [s](EntityId e) {
        char b[128] = {};
        if (API && API->agent_step) API->agent_step(API->ctx, e.id, b, sizeof b);
        return std::string(b);
    }, {"Agent", "Step"}).tip("The name of the step of its behavior the agent is at.");
    const char* MA = "Gameplay|Map";
    r.fn("map.marker", MA, "Set Map Marker", [s](EntityId e, std::string name, std::string icon, glm::vec3 color) {
        return bool(API && API->map_marker && API->map_marker(API->ctx, e.id, name.c_str(), icon.c_str(), color.x, color.y, color.z));
    }, {"Entity", "Name", "Icon", "Color", "Done"}).tip("Shows the object on the map and the minimap. Icon: a picture of the project (assets/icons/mill.png); none: a dot in Color.");
    r.fn("map.unmark", MA, "Remove Map Marker", [s](EntityId e) { if (API && API->map_unmark) API->map_unmark(API->ctx, e.id); }, {"Entity"});
    r.fn("ui.notice", "UI", "Show Notice", [s](std::string text, std::string icon) {
        if (API && API->show_notice) API->show_notice(API->ctx, text.c_str(), icon.c_str());
    }, {"Text", "Icon"}).tip("A line at the side of the view for four seconds, below the ones that are there.");
    r.pure("ui.text", "UI", "Get UI Text", [s](std::string path, std::string id) {
        char t[1024] = {};
        if (API && API->ui_text) API->ui_text(API->ctx, path.c_str(), id.c_str(), t, sizeof t);
        return std::string(t);
    }, {"File", "Id", "Text"}).tip("What stands in a text field or a label of a shown UI document. In On UI Button of a text field: what was entered.");
    start_with(r.pure("weapons.held_value", "Gameplay|Weapons", "Held Weapon Value", [s](EntityId e, std::string key) {
        return double(API && API->held_weapon_value ? API->held_weapon_value(API->ctx, e.id, key.c_str()) : 0.0f);
    }, {"Entity", "Name", "Value"}).tip("A number of the weapon in hand: damage, or melee (1 for a melee weapon). 0 with empty hands."),
        {{"Name", Value::string("damage")}});
    start_with(r.fn("weapons.modify_rating", "Gameplay|Weapons", "Modify Weapon Rating", [s](EntityId e, std::string label, int64_t points, double seconds) {
        if (API && API->modify_weapon_rating) API->modify_weapon_rating(API->ctx, e.id, label.c_str(), int(points), float(seconds));
    }, {"Entity", "Rating", "Points", "Seconds"}).tip("Gives a rating of the weapon in hand (by its label) more or fewer points for some seconds."),
        {{"Seconds", Value::number(5.0)}});
    r.fn("weapons.fire", "Gameplay|Weapons", "Fire Weapon", [s](EntityId e) {
        return API && API->fire_weapon && API->fire_weapon(API->ctx, e.id);
    }, {"Entity", "Fired"});
    r.fn("weapons.reload", "Gameplay|Weapons", "Reload Weapon", [s](EntityId e) {
        return API && API->reload_weapon && API->reload_weapon(API->ctx, e.id);
    }, {"Entity", "Reloading"});

    const char* W = "World";
    r.pure("world.get_flag", W, "Get Flag", [s](std::string key) {
        return int64_t(API && API->get_flag ? API->get_flag(API->ctx, key.c_str()) : 0);
    }, {"Key", "Value"});
    r.fn("world.set_flag", W, "Set Flag", [s](std::string key, int64_t v) {
        if (API && API->set_flag) API->set_flag(API->ctx, key.c_str(), int(v));
    }, {"Key", "Value"});
    r.fn("world.toggle_flag", W, "Toggle Flag", [s](std::string key) {
        if (API && API->get_flag && API->set_flag) API->set_flag(API->ctx, key.c_str(), API->get_flag(API->ctx, key.c_str()) ? 0 : 1);
    }, {"Key"}).tip("A flag that is 0 becomes 1, any other becomes 0.");
    r.fn("world.save_game", W, "Save Game", [s](std::string slot) {
        return API && API->save_game && API->save_game(API->ctx, slot.c_str());
    }, {"Slot", "Saved"}).tip("Saves the game to saves/<slot>.sav: the player, the world flags, what of the scene has been moved, "
                               "switched, changed or destroyed, the prefabs that were placed, and the graphs' variables. Play only.");
    r.fn("world.open_scene", W, "Open Scene", [s](std::string scene, std::string beside) {
        return API && API->open_scene && API->open_scene(API->ctx, scene.c_str(), beside.c_str());
    }, {"Scene", "Beside", "Opened"})
        .tip("The game goes on in another scene of the project (level2, or scenes/level2.scene). The player's health, inventory, "
             "quests and the world flags come along. Beside: the object there at which the player appears; empty: where the scene has them.");
    r.fn("world.load_game", W, "Load Game", [s](std::string slot) {
        return API && API->load_game && API->load_game(API->ctx, slot.c_str());
    }, {"Slot", "Loaded"}).tip("Loads a slot saved with Save Game (or F6, the slot \"quick\"; \"autosave\" is written each time a scene has "
                              "been entered). Its scene starts from the beginning, Begin Play included, and then what was saved is put on top.");
    r.fn("ui.show_message", "UI", "Show Message", [s](std::string text, double seconds) {
        if (API && API->show_message) API->show_message(API->ctx, text.c_str(), float(seconds));
    }, {"Text", "Seconds"}).tip("Shows the text across the game view for that many seconds; a newer message replaces it.");
    const char* U = "UI";
    r.fn("ui.show", U, "Show UI", [s](std::string path) {
        return API && API->ui_show && API->ui_show(API->ctx, path.c_str());
    }, {"File", "Shown"}).tip("Shows a UI document (.ui file in the project) over the game. A modal one frees the mouse for "
                               "its buttons; a pausing one stands the game still while it is shown.");
    r.fn("ui.hide", U, "Hide UI", [s](std::string path) {
        if (API && API->ui_hide) API->ui_hide(API->ctx, path.c_str());
    }, {"File"});
    r.fn("ui.set_text", U, "Set UI Text", [s](std::string path, std::string id, std::string text) {
        return API && API->ui_set_text && API->ui_set_text(API->ctx, path.c_str(), id.c_str(), text.c_str());
    }, {"File", "Id", "Text", "Done"}).tip("Sets the text of a label or button (by its id) in a shown UI document.");
    r.fn("ui.set_color", U, "Set UI Color", [s](std::string path, std::string id, ColorValue c) {
        return API && API->ui_set_color && API->ui_set_color(API->ctx, path.c_str(), id.c_str(), &c.rgba.x);
    }, {"File", "Id", "Color", "Done"}).tip("Colours an element (by its id) of a shown UI document: a label's or button's text, a panel's fill.");
    r.pure("ui.is_shown", U, "Is UI Shown", [s](std::string path) {
        return API && API->ui_shown && API->ui_shown(API->ctx, path.c_str());
    }, {"File", "Shown"});
    r.fn("game.pause", "Game", "Pause Game", [s](bool paused) {
        if (API && API->set_game_paused) API->set_game_paused(API->ctx, paused);
    }, {"Paused"}).tip("The game stands still (no movement, physics, enemies) while scripts and UI go on.");
    const char* ST = "Settings";
    r.fn("settings.set", ST, "Set Setting", [s](std::string name, std::string value) {
        return API && API->set_setting && API->set_setting(API->ctx, name.c_str(), value.c_str());
    }, {"Name", "Value", "Done"}).tip("A game setting by name: quality (Low/Medium/High), ambient_occlusion, reflections, clouds, "
                                     "volumetric (On/Off), shadow_quality (Low..Ultra), render_scale (50%..100%), hold_fps (Off, 30..144), "
                                     "vsync (on restart), fov (Camera or degrees), mouse_sensitivity, invert_y (On/Off), record_play (On/Off), language (a file in texts/), text_size (100%..200%), "
                                     "colors (for colour-blind players), subtitles (On/Off), read_menus (On/Off).");
    r.pure("settings.get", ST, "Get Setting", [s](std::string name) {
        char buf[64] = {};
        if (API && API->get_setting) API->get_setting(API->ctx, name.c_str(), buf, sizeof buf);
        return std::string(buf);
    }, {"Name", "Value"});
    r.fn("settings.next", ST, "Next Setting Value", [s](std::string name) {
        char buf[64] = {};
        if (API && API->next_setting) API->next_setting(API->ctx, name.c_str(), buf, sizeof buf);
        return std::string(buf);
    }, {"Name", "Value"}).tip("Steps a setting to its next choice (wrapping round) -- one button per setting in a menu.");
    r.fn("controls.rebind", ST, "Rebind Action", [s](std::string action) {
        if (API && API->rebind_action) API->rebind_action(API->ctx, action.c_str());
    }, {"Action"}).tip("The next key or mouse button the player presses becomes this action's (Esc cancels). "
                       "On Gameplay Event \"input.rebound\" follows.");
    r.fn("controls.reset", ST, "Reset Controls", [s]() {
        if (API && API->reset_controls) API->reset_controls(API->ctx);
    }, {});
    r.pure("controls.key", ST, "Key For Action", [s](std::string action) {
        char buf[64] = {};
        if (API && API->key_for_action) API->key_for_action(API->ctx, action.c_str(), buf, sizeof buf);
        return std::string(buf);
    }, {"Action", "Key"});
    for (const bool pressed : {true, false}) {
        NodeDef d;
        d.id = pressed ? "event.action_pressed" : "event.action_released";
        d.category = "Events|Input";
        d.title = pressed ? "Action Pressed" : "Action Released";
        d.builtin = Builtin::Event; d.named = true; d.name_label = "Action";
        d.tooltip = "Runs when the key bound to this action goes down (or up): move_forward, jump, fire, interact, "
                    "ability_1..8, or one of the project's own actions in input.cfg. Follows the player's rebinding.";
        d.out("Then", kExec);
        r.add(std::move(d));
    }
    r.fn("game.quit", "Game", "Quit Game", [s]() {
        if (API && API->quit_game) API->quit_game(API->ctx);
    }, {}).tip("Ends Play in the editor; closes an exported game.");
    {
        NodeDef d;
        d.id = "event.ui_button"; d.category = "Events|UI"; d.title = "On UI Button";
        d.builtin = Builtin::Event; d.named = true; d.name_label = "Button";
        d.tooltip = "Runs when a button with this id is clicked in a shown UI document -- or a cell of a slots grid "
                    "with this id (Index is the cell; -1 for a button).";
        d.out("Then", kExec).out("Index", kInt);
        r.add(std::move(d));
    }
    r.fn("world.emit_event", W, "Emit Event", [s](std::string name) {
        if (API && API->emit_event) API->emit_event(API->ctx, name.c_str());
    }, {"Name"}).tip("Publishes a named event on the gameplay bus.");
    r.fn("world.set_environment", W, "Set Environment", [s](double darkness, double whiteout) {
        if (API && API->set_environment) API->set_environment(API->ctx, float(darkness), float(whiteout));
    }, {"Darkness", "Whiteout"}).tip("Darkens the scene or washes it white (0..1), for this frame only: run it from Tick for as long as it should last.");
    start_with(r.fn("world.set_wind", W, "Set Wind", [s](glm::vec3 dir, double strength, double gusts) {
        if (API && API->set_wind) API->set_wind(API->ctx, dir.x, dir.z, float(strength), float(gusts));
    }, {"Direction", "Strength", "Gusts"})
        .tip("The wind in grass and trees: where it blows to, its strength (0 still, 1 a breeze, 3 a storm) and gusts (0..2). "
             "It stays until it is set again; a strength below 0 gives it back to the scene."),
        {{"Direction", Value::vec3({1.0f, 0.0f, 0.0f})}, {"Strength", Value::number(1.0)}, {"Gusts", Value::number(1.0)}});
    start_with(r.fn("world.push_foliage", W, "Push Grass Aside", [s](glm::vec3 pos, double radius, double seconds) {
        if (API && API->foliage_push) API->foliage_push(API->ctx, &pos.x, float(radius), float(seconds));
    }, {"Position", "Radius", "Seconds"}).tip("Bends the grass away from a point, for some seconds: an explosion, a landing ship."),
        {{"Radius", Value::number(3.0)}, {"Seconds", Value::number(1.0)}});
    r.pure("time.delta", "Utilities", "Delta Seconds", [s]() { return double(API ? API->dt : 0.0f); }, {"Seconds"});
    r.pure("time.now", "Utilities", "Game Time", [s]() { return API ? API->time : 0.0; }, {"Seconds"});

    // Events the engine raises. Node::name says which key / which bus event,
    // so one script can have several of each.
    {
        NodeDef d;
        d.id = "event.key_pressed"; d.category = "Events|Input"; d.title = "Key Pressed";
        d.builtin = Builtin::Event; d.named = true; d.name_label = "Key";
        d.tooltip = "Runs once when the key goes down. Key: a letter or digit, Space, Enter, Escape, Shift, Ctrl, Tab, Up, Down, Left, Right, or a GLFW key code.";
        d.out("Then", kExec);
        r.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "event.key_released"; d.category = "Events|Input"; d.title = "Key Released";
        d.builtin = Builtin::Event; d.named = true; d.name_label = "Key";
        d.out("Then", kExec);
        r.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "event.gameplay"; d.category = "Events"; d.title = "On Gameplay Event";
        d.builtin = Builtin::Event; d.named = true; d.name_label = "Event";
        d.tooltip = "Runs when an event with this name is published on the gameplay bus: a trigger volume's enter or exit event, damage, a pickup, or one sent with Emit Event. It arrives the frame after it happened. The name * stands for every event. Index is for Event Segment and Event Prior Status.";
        d.out("Then", kExec).out("Instigator", kEntity).out("Target", kEntity).out("Value", kFloat).out("Param", kString).out("Index", kInt);
        r.add(std::move(d));
    }

    {
        NodeDef d;
        d.id = "event.every"; d.category = "Events"; d.title = "Every N Seconds";
        d.builtin = Builtin::Event; d.named = true; d.name_label = "Seconds";
        d.tooltip = "Runs again and again with this many seconds between: 0.5, 10. At most once a frame.";
        d.out("Then", kExec);
        r.add(std::move(d)).keys("timer interval repeat tick");
    }
    {
        NodeDef d;
        d.id = "event.flag"; d.category = "Events"; d.title = "On Flag";
        d.builtin = Builtin::Event; d.named = true; d.name_label = "Condition";
        d.tooltip = "Runs when this becomes true for a flag: door_open, keys >= 3, alarm == 0. Without a comparison: when the "
                    "flag is no longer 0. It has to be false in between to run again, and what is true when Play starts does not count.";
        d.out("Then", kExec).out("Value", kInt);
        r.add(std::move(d)).keys("set flag changed condition");
    }

    {
        NodeDef d;
        d.id = "event.about_me"; d.category = "Events"; d.title = "On Event About Me";
        d.builtin = Builtin::Event; d.named = true; d.name_label = "Event";
        d.tooltip = "Like On Gameplay Event, but only when this object is the event's target or its instigator: damage dealt to it, an item it picked up, an actor entering it when it is a trigger volume.";
        d.out("Then", kExec).out("Instigator", kEntity).out("Target", kEntity).out("Value", kFloat).out("Param", kString).out("Index", kInt);
        r.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "event.trigger_enter"; d.category = "Events"; d.title = "On Trigger Enter";
        d.builtin = Builtin::Event;
        d.tooltip = "For a script on a trigger volume: runs when an actor enters it. (Listens for the volume's default event, trigger.enter; a volume with its own event names needs On Event About Me.)";
        d.out("Then", kExec).out("Actor", kEntity);
        r.add(std::move(d));
    }
    {
        NodeDef d;
        d.id = "event.trigger_exit"; d.category = "Events"; d.title = "On Trigger Exit";
        d.builtin = Builtin::Event;
        d.tooltip = "For a script on a trigger volume: runs when an actor leaves it.";
        d.out("Then", kExec).out("Actor", kEntity);
        r.add(std::move(d));
    }

    {
        NodeDef d;
        d.id = "event.contact_begin"; d.category = "Events"; d.title = "On Contact";
        d.builtin = Builtin::Event;
        d.tooltip = "Runs when something meets this object's collider: a crate, the ground, the player. Speed is how fast they came "
                    "together, in m/s. Point is where they met, Normal points from the other thing towards this object.";
        d.out("Then", kExec).out("Other", kEntity).out("Speed", kFloat).out("Point", kVec3).out("Normal", kVec3);
        r.add(std::move(d)).keys("collision hit touch bump impact");
    }
    {
        NodeDef d;
        d.id = "event.contact_end"; d.category = "Events"; d.title = "On Contact End";
        d.builtin = Builtin::Event;
        d.tooltip = "Runs when something that met this object's collider parts from it.";
        d.out("Then", kExec).out("Other", kEntity);
        r.add(std::move(d)).keys("collision leave part");
    }
    start_with(r.fn("entity.watch_contacts", E, "Watch Contacts", [s](EntityId e, bool on) {
        return API && API->watch_contacts && API->watch_contacts(API->ctx, e.id, on);
    }, {"Entity", "Enabled", "Found"})
        .tip("From now on the entity's collider reports what it touches, as the gameplay events contact.begin and contact.end about it. "
             "A script with an On Contact node does this for its own object."),
        {{"Enabled", Value::boolean(true)}});

    // Any setting of a component by name. The type of the value is the wildcard: what it is wired to, or
    // what the list in the node's details gives it.
    {
        static const char kLight[] = "Light.Intensity";
        const auto kind_of = [](const Type& t) {   // as get_property numbers them
            return t == kFloat || t == kInt ? 1 : t == kBool ? 2 : t == kVec3 ? 3 : t == kColor ? 4 : 5;
        };
        NodeDef get;
        get.id = "entity.get_property"; get.category = E; get.title = "Get Property"; get.pure = true;
        get.tooltip = "Reads a setting of one of the entity's components: Light.Intensity, Health.current ... Pick it from the list in the details.";
        get.default_any = kFloat;
        get.in("Entity", kEntity).in("Property", kString, Value::string(kLight)).out("Value", kAny).out("Found", kBool);
        NodeDef set;
        set.id = "entity.set_property"; set.category = E; set.title = "Set Property";
        set.tooltip = "Changes a setting of one of the entity's components while the game runs. Pick it from the list in the details.";
        set.default_any = kFloat;
        set.in("In", kExec).in("Entity", kEntity).in("Property", kString, Value::string(kLight)).in("Value", kAny);
        set.out("Then", kExec).out("Done", kBool);
        for (const Type& t : {kFloat, kInt, kBool, kVec3, kColor, kString}) {
            get.overload(t, [s, t, kind = kind_of(t)](Context&, Value* a, Value* o) {
                float v[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                char  text[1024] = {};
                int   is = API && API->get_property ? API->get_property(API->ctx, a[0].u.entity, a[1].str().c_str(), v, text, int(sizeof text)) : 0;
                // A colour is read as a vector too, and the other way round.
                const bool fits = is == kind || (is == 3 && kind == 4) || (is == 4 && kind == 3);
                o[0] = Value::default_of(t);
                if (fits && t == kFloat) o[0] = Value::number(v[0]);
                else if (fits && t == kInt) o[0] = Value::integer(std::llround(v[0]));
                else if (fits && t == kBool) o[0] = Value::boolean(v[0] != 0.0f);
                else if (fits && t == kString) o[0] = Value::string(text);
                else if (fits) std::copy_n(v, 4, o[0].u.v);
                o[1] = Value::boolean(fits);
            });
            set.overload(t, [s, t](Context&, Value* a, Value* o) {
                float v[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                if (t == kFloat) v[0] = float(a[2].u.f);
                else if (t == kInt || t == kBool) v[0] = float(a[2].u.i);
                else if (t == kVec3) std::copy_n(a[2].u.v, 3, v);
                else if (t == kColor) std::copy_n(a[2].u.v, 4, v);
                const std::string text = t == kString ? a[2].str() : std::string();
                o[0] = Value::boolean(API && API->set_property &&
                                      API->set_property(API->ctx, a[0].u.entity, a[1].str().c_str(), t == kString ? nullptr : v,
                                                        t == kString ? text.c_str() : nullptr));
            });
        }
        r.add(std::move(get)).keys("component setting value light colour intensity");
        r.add(std::move(set)).keys("component setting value light colour intensity dim");
    }

    r.pure("world.biome_at", "World", "Biome At", [s](EntityId e) {
        char  name[64] = {};
        float w = 0.0f;
        const int64_t i = API && API->biome_at ? API->biome_at(API->ctx, e.id, name, sizeof name, &w) : -1;
        return std::make_tuple(std::string(name), double(w), i);
    }, {"Entity", "Biome", "Weight", "Index"})
        .tip("The biome an object stands in: its name (empty where none), how much of it is there, and its index. "
             "On Gameplay Event \"biome.enter\" runs when the player walks into another biome.");

    const char* SP = "Script Parameters";
    r.pure("param.float", SP, "Get Float Parameter", [s](EntityId e, std::string n, double def) {
        return double(API && API->get_param_float ? API->get_param_float(API->ctx, e.id, n.c_str(), float(def)) : float(def));
    }, {"Entity", "Name", "Default", "Value"});
    r.pure("param.int", SP, "Get Int Parameter", [s](EntityId e, std::string n, int64_t def) {
        return int64_t(API && API->get_param_int ? API->get_param_int(API->ctx, e.id, n.c_str(), int(def)) : int(def));
    }, {"Entity", "Name", "Default", "Value"});
    r.pure("param.bool", SP, "Get Bool Parameter", [s](EntityId e, std::string n, bool def) {
        return API && API->get_param_bool ? API->get_param_bool(API->ctx, e.id, n.c_str(), def ? 1 : 0) : def;
    }, {"Entity", "Name", "Default", "Value"});
    r.pure("param.string", SP, "Get String Parameter", [s](EntityId e, std::string n, std::string def) {
        if (!API || !API->get_param_string) return def;
        char text[512] = {};
        API->get_param_string(API->ctx, e.id, n.c_str(), text, sizeof text, def.c_str());
        return std::string(text);
    }, {"Entity", "Name", "Default", "Value"}).tip("A text set for the entity's script in the Inspector, or Default when none is.");
#undef API
}

const std::vector<ScriptFunctionWithoutNode>& script_functions_without_node() {
    static const char kEditorOnly[] = "only scripts in editor_scripts/ have it, and a graph runs on an object in Play";
    static const std::vector<ScriptFunctionWithoutNode> list = {
        {"log", "the Print node writes to the same log"},
        {"event_count", "the host reads the events and runs On Gameplay Event for each"},
        {"event_get", "the host reads the events and runs On Gameplay Event for each"},
        {"register_command", kEditorOnly},
        {"run_command", kEditorOnly},
        {"selected_entity", kEditorOnly},
        {"select_entity", kEditorOnly},
        {"set_status", kEditorOnly},
        {"register_panel", kEditorOnly},
        {"register_menu", kEditorOnly},
        {"register_section", kEditorOnly},
        {"register_importer", kEditorOnly},
        {"import_source", kEditorOnly},
        {"read_file", kEditorOnly},
        {"write_file", kEditorOnly},
        {"rename_entity", kEditorOnly},
        {"panel_text", kEditorOnly},
        {"panel_button", kEditorOnly},
        {"panel_checkbox", kEditorOnly},
        {"panel_number", kEditorOnly},
        {"panel_whole", kEditorOnly},
        {"panel_input", kEditorOnly},
        {"panel_color", kEditorOnly},
        {"panel_choice", kEditorOnly},
        {"panel_list", kEditorOnly},
        {"panel_fold", kEditorOnly},
        {"panel_same_line", kEditorOnly},
        {"panel_line", kEditorOnly},
        {"panel_hint", kEditorOnly},
    };
    return list;
}

namespace {

using namespace schizo::vs;

struct LogicRuntime;
LogicRuntime* g_debug_runtime = nullptr;   // what logic_debugger() hands out

/// A script's work for one frame, in steps, so that a frame a breakpoint
/// interrupted can go on from where it stopped.
struct FrameWork {
    virtual ~FrameWork() = default;
    /// Do (the rest of) this frame's work. False when a breakpoint stopped it.
    virtual bool run_frame() = 0;
    /// Start a frame that never began because another script was stopped.
    virtual void begin_frame(float dt) = 0;
};

/// A script file by one spelling, however the caller wrote the path.
std::string path_key(const std::string& path) {
    std::error_code ec;
    const std::filesystem::path c = std::filesystem::weakly_canonical(path, ec);
    return ec ? path : c.generic_string();
}

double wall_seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

/// One registry and one VM for every logic script: programs are small, the
/// VM's stack is not. Also the debugger the graph editor talks to.
struct LogicRuntime : Host, LogicDebugger {
    Registry reg;
    Shared   shared;
    VM       vm{this};
    uint32_t chance = 0;         // in which round of chance it was given its start (playtest/chance.h)
    double   last_tick_time = -1.0;
    std::string last_error;

    // A compiled script, shared by every object that runs that file. It is
    // linked from the file, its parent chain and its libraries: `origins`
    // says which file each of the program's graphs came from, and `deps` is
    // what has to be unchanged for the program to still be right.
    struct Unit {
        Program                  program;
        std::vector<GraphOrigin> origins;   // file = path_key
    };
    struct Dep {
        std::string                     path;
        std::filesystem::file_time_type stamp;
        uintmax_t                       size = 0;
    };
    struct Compiled {
        std::vector<Dep>            deps;   // the file itself first
        std::shared_ptr<const Unit> unit;
    };
    std::unordered_map<std::string, Compiled> programs;   // by path_key

    static bool stamp_of(const std::string& path, Dep& d) {
        std::error_code ec;
        d.path = path;
        d.stamp = std::filesystem::last_write_time(path, ec);
        if (ec) return false;
        d.size = std::filesystem::file_size(path, ec);
        return !ec;
    }
    static bool unchanged(const Compiled& c) {
        if (!c.unit || c.deps.empty()) return false;
        for (const Dep& d : c.deps) {
            Dep now;
            if (!stamp_of(d.path, now) || now.stamp != d.stamp || now.size != d.size) return false;
        }
        return true;
    }

    // Which script is on which entity: for the nodes that reach another
    // entity's script (Send Event to Entity, Get / Set Variable of Entity),
    // and for the debugger.
    struct Live {
        Instance*                   inst = nullptr;
        std::string                 path;      // path_key of the file
        std::shared_ptr<const Unit> unit;
    };
    /// The program's graph that is graph `graph` of file `path`; -1 if none.
    static int program_graph(const Unit& u, const std::string& path, int graph) {
        for (size_t g = 0; g < u.origins.size(); ++g)
            if (u.origins[g].graph == graph && u.origins[g].file == path) return static_cast<int>(g);
        return -1;
    }
    std::unordered_map<uint32_t, Live> live;

    // Breakpoints by script file, kept whether or not anything is running.
    std::unordered_map<std::string, std::vector<std::pair<int, int>>> breakpoints;
    // The frame a breakpoint interrupted: the script whose work was cut short,
    // and the scripts whose turn had not come. Continue finishes it, so a
    // breakpoint costs nobody their Tick.
    FrameWork* interrupted = nullptr;
    struct Waiting {
        FrameWork* work;
        float      dt;
    };
    std::vector<Waiting> waiting;

    void wait_turn(FrameWork* w, float dt) {
        for (const Waiting& x : waiting)
            if (x.work == w) return;
        if (w != interrupted) waiting.push_back(Waiting{w, dt});
    }
    void gone(FrameWork* w) {
        if (interrupted == w) interrupted = nullptr;
        waiting.erase(std::remove_if(waiting.begin(), waiting.end(), [&](const Waiting& x) { return x.work == w; }), waiting.end());
    }
    /// After a run continued and finished: the rest of the interrupted frame.
    void finish_frame() {
        while (vm.state() != RunState::Paused) {
            FrameWork* w = interrupted;
            interrupted = nullptr;
            if (!w) {
                if (waiting.empty()) break;
                w = waiting.front().work;
                w->begin_frame(waiting.front().dt);
                waiting.erase(waiting.begin());
            }
            if (!w->run_frame()) {
                interrupted = w;
                break;
            }
        }
    }
    double trace_until = 0.0;   // tracing stays on until this wall-clock time

    Instance* find_instance(uint32_t entity) override {
        const auto it = live.find(entity);
        return it == live.end() ? nullptr : it->second.inst;
    }
    void all_instances(std::vector<Instance*>& out) override {
        for (const auto& [entity, l] : live) if (l.inst) out.push_back(l.inst);
        std::sort(out.begin(), out.end(), [](const Instance* a, const Instance* b) { return a->self < b->self; });
    }
    const Live* find_live(uint32_t entity) const {
        const auto it = live.find(entity);
        return it == live.end() || !it->second.inst ? nullptr : &it->second;
    }

    LogicRuntime() {
        register_standard_library(reg);
        register_engine_logic_nodes(reg, &shared);
    }
    ~LogicRuntime() override {
        if (g_debug_runtime == this) g_debug_runtime = nullptr;
    }

    /// Put the per-file breakpoints on the programs that are running now.
    void apply_breakpoints() {
        vm.clear_breakpoints();
        for (const auto& [entity, l] : live) {
            // A breakpoint is kept by the file its graph is in, so one in a
            // parent's graph reaches every script that inherits it.
            for (size_t g = 0; g < l.unit->origins.size(); ++g) {
                const auto it = breakpoints.find(l.unit->origins[g].file);
                if (it == breakpoints.end()) continue;
                for (const auto& [graph, node] : it->second)
                    if (graph == l.unit->origins[g].graph) vm.set_breakpoint(&l.unit->program, static_cast<int>(g), node, true);
            }
        }
    }
    /// Once a frame: the trace clock, and switching tracing off when nobody
    /// has asked for it lately.
    void frame() {
        if (!vm.trace) return;
        const double now = wall_seconds();
        vm.trace_time = now;
        if (now > trace_until) {
            vm.trace = false;
            vm.clear_trace();
        }
    }

    // ---- LogicDebugger ---------------------------------------------------
    std::vector<LogicDebugTarget> targets() const override {
        std::vector<LogicDebugTarget> out;
        for (const auto& [entity, l] : live) {
            if (!l.inst) continue;
            std::vector<std::string> files{l.path};
            for (const GraphOrigin& o : l.unit->origins)
                if (std::find(files.begin(), files.end(), o.file) == files.end()) files.push_back(o.file);
            for (const std::string& f : files) out.push_back(LogicDebugTarget{entity, f});
        }
        std::sort(out.begin(), out.end(), [](const LogicDebugTarget& a, const LogicDebugTarget& b) { return a.entity < b.entity; });
        return out;
    }
    void set_breakpoints(const std::string& path, const std::vector<std::pair<int, int>>& graph_node) override {
        const std::string key = path_key(path);
        if (graph_node.empty()) breakpoints.erase(key);
        else breakpoints[key] = graph_node;
        apply_breakpoints();
    }
    void want_tracing() override {
        const double now = wall_seconds();
        trace_until = now + 1.0;
        if (!vm.trace) {
            vm.trace = true;
            vm.trace_time = now;
        }
    }
    bool paused(LogicDebugTarget* where, int* graph, int* node) const override {
        if (vm.state() != RunState::Paused) return false;
        const Instance* pi = vm.paused_instance();
        const Where     w = vm.paused_at();
        const Live*        l = pi ? find_live(pi->self) : nullptr;
        const GraphOrigin* o = l && w.graph >= 0 && w.graph < static_cast<int>(l->unit->origins.size())
                                   ? &l->unit->origins[static_cast<size_t>(w.graph)] : nullptr;
        if (where && pi) {
            where->entity = pi->self;
            where->path = o ? o->file : (l ? l->path : std::string());
        }
        if (graph) *graph = o ? o->graph : w.graph;
        if (node) *node = w.node;
        return true;
    }
    void resume(LogicStep how) override {
        if (vm.state() != RunState::Paused) return;
        vm.trace_time = wall_seconds();
        vm.resume(how == LogicStep::Into ? VM::Step::Into : how == LogicStep::Over ? VM::Step::Over
                  : how == LogicStep::Out ? VM::Step::Out : VM::Step::Continue);
        finish_frame();
    }
    double seconds_since_run(uint32_t entity, const std::string& path, int graph, int node) const override {
        const Live* l = find_live(entity);
        const int   g = l ? program_graph(*l->unit, path, graph) : -1;
        if (g < 0) return -1.0;
        const double t = vm.last_run(*l->inst, g, node);
        return t < 0.0 ? -1.0 : std::max(0.0, wall_seconds() - t);
    }
    bool output_text(uint32_t entity, const std::string& path, int graph, int node, int slot, std::string& text) const override {
        const Live* l = find_live(entity);
        const int   g = l ? program_graph(*l->unit, path, graph) : -1;
        if (g < 0 || slot < 0) return false;
        // (In a macro: the use it is stopped in.)
        const int          use = vm.paused_instance() == l->inst ? vm.paused_at().use : 0;
        const NodeOutputs* o = l->unit->program.find_outputs(g, node, use);
        const Value*       v = o ? vm.frame_register(*l->inst, o->fn, o->base + slot) : nullptr;
        if (!v) return false;
        text = shown_value(l->unit->program, *v);
        return true;
    }
    bool variable_text(uint32_t entity, const std::string& name, std::string& text) const override {
        const Live* l = find_live(entity);
        const Value* v = l ? l->inst->variable(name) : nullptr;
        if (!v) return false;
        text = shown_value(l->unit->program, *v);
        return true;
    }
    std::vector<LogicCall> calls() const override {
        std::vector<LogicCall> out;
        for (const VM::Call& c : vm.calls()) {
            const Live* l = find_live(c.inst->self);
            if (!l || l->inst != c.inst) continue;
            LogicCall one;
            one.entity = c.inst->self;
            one.node   = c.at.node;
            if (c.at.graph >= 0 && c.at.graph < static_cast<int>(l->unit->origins.size())) {
                const GraphOrigin& o = l->unit->origins[static_cast<size_t>(c.at.graph)];
                one.path  = o.file;
                one.graph = o.graph;
                one.name  = l->unit->program.graph_names[static_cast<size_t>(c.at.graph)];
            }
            out.push_back(std::move(one));
        }
        return out;
    }
    bool watch_text(uint32_t entity, int call, const std::string& expression, std::string& text) const override {
        const Live* l = find_live(entity);
        if (!l) { text = "the object does not run it"; return false; }
        const auto  stack = vm.calls();
        const auto* at = call >= 0 && call < static_cast<int>(stack.size()) && stack[static_cast<size_t>(call)].inst == l->inst ? &stack[static_cast<size_t>(call)] : nullptr;
        const auto* fn = at ? &l->unit->program.fns[static_cast<size_t>(at->fn)] : nullptr;
        // A macro has its own local variables, not those of the function it is used in.
        std::vector<std::pair<std::string, int>> own;
        if (fn) for (const auto& [name, reg] : fn->named) {
            if (at->at.use == 0 && name[0] != '#') own.emplace_back(name, reg);
            else if (const std::string n = macro_local_of(at->at.use, name); !n.empty()) own.emplace_back(n, reg);
        }
        WatchNames names;
        for (const VarInfo& v : l->unit->program.vars) names.names.push_back(v.name);
        for (const auto& [name, reg] : own) { (void)reg; names.names.push_back(name); }
        names.value = [&](const std::string& name) -> const Value* {
            for (const auto& [n, reg] : own) if (n == name) return vm.call_register(at->depth, reg);
            return l->inst->variable(name);
        };
        Value v;
        if (!work_out(l->unit->program, expression, names, v, text)) return false;
        text = shown_value(l->unit->program, v);
        return true;
    }

    void print(const Instance&, std::string_view text) override {
        if (shared.api && shared.api->log) shared.api->log(shared.api->ctx, std::string(text).c_str());
    }
    void script_error(const Instance& inst, int graph, int node, std::string_view text) override {
        last_error = std::string(text);
        if (!shared.api || !shared.api->log) return;
        std::string where = inst.program ? inst.program->name : std::string("logic graph");
        if (inst.program && graph >= 0 && graph < static_cast<int>(inst.program->graph_names.size()))
            where += " / " + inst.program->graph_names[static_cast<size_t>(graph)];
        const std::string msg = "[logic] " + where + " node " + std::to_string(node) + ": " + std::string(text);
        shared.api->log(shared.api->ctx, msg.c_str());
    }
};

/// "A", "7", "Space", "Up" or a number -> GLFW key code; -1 when unknown.
int key_code_of(const std::string& s) {
    if (s.size() == 1) {
        const char c = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c;
    }
    static const struct { const char* name; int code; } kNamed[] = {
        {"space", 32}, {"escape", 256}, {"enter", 257}, {"tab", 258}, {"backspace", 259},
        {"right", 262}, {"left", 263}, {"down", 264}, {"up", 265},
        {"shift", 340}, {"ctrl", 341}, {"alt", 342},
    };
    std::string low = s;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const auto& k : kNamed)
        if (low == k.name) return k.code;
    char* end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    return end != s.c_str() && *end == 0 && v > 0 ? static_cast<int>(v) : -1;
}

/// "door_open", "keys >= 3": a flag and what to compare it with.
struct FlagCondition {
    std::string key, op = "!=";
    int         value = 0;

    explicit FlagCondition(const std::string& text) {
        const size_t at = text.find_first_of("=!<>");
        key = text.substr(0, at);
        key.erase(0, std::min(key.find_first_not_of(" \t"), key.size()));
        key.erase(key.find_last_not_of(" \t") + 1);
        if (at == std::string::npos) return;
        const size_t after = std::min(text.find_first_not_of("=!<>", at), text.size());
        op = text.substr(at, after - at);
        value = std::atoi(text.c_str() + after);
    }
    bool holds(int v) const {
        return op == "!=" ? v != value : op == ">" ? v > value : op == "<" ? v < value
             : op == ">=" ? v >= value : op == "<=" ? v <= value : v == value;
    }
};

class LogicInstance final : public ScriptInstance, public FrameWork {
public:
    LogicInstance(std::shared_ptr<LogicRuntime> rt, std::shared_ptr<const LogicRuntime::Unit> unit, std::string path,
                  const ScriptApi* api)
        : rt_(std::move(rt)), unit_(std::move(unit)), program_(&unit_->program), path_(std::move(path)), api_(api) {}
    ~LogicInstance() override {
        if (inst_) {
            rt_->shared.api = api_;
            // A run that is stopped at a breakpoint may be standing in this
            // script: it cannot be finished once the script is gone.
            if (rt_->vm.state() == RunState::Paused) rt_->vm.abort();
            rt_->gone(this);
            if (begun_) rt_->vm.fire(*inst_, "event.end_play");
            rt_->vm.forget(*inst_);
            // Only if the entry is still this script: on a hot reload the new
            // instance may already have taken the entity's slot.
            const auto it = rt_->live.find(inst_->self);
            if (it != rt_->live.end() && it->second.inst == inst_.get()) rt_->live.erase(it);
        }
    }

    bool start(uint32_t entity, std::string&) override {
        rt_->shared.api = api_;
        if (playtest::Chance::same_each_time() && std::exchange(rt_->chance, playtest::Chance::round()) != playtest::Chance::round())
            rt_->vm.seed(playtest::Chance::next());
        inst_ = rt_->vm.instantiate(*program_, entity);
        rt_->live[entity] = LogicRuntime::Live{inst_.get(), path_, unit_};
        rt_->apply_breakpoints();
        apply_inspector_values(entity);
        // Which keys this script listens for, so update() polls only those.
        keys_.clear();
        timers_.clear();
        flags_.clear();
        for (const EventInfo& e : program_->events) {
            if (e.name.rfind("event.every:", 0) == 0) {
                const double seconds = std::atof(e.name.c_str() + 12);
                if (seconds > 0.0) timers_.push_back({e.name, seconds, 0.0});
            }
            if (e.name.rfind("event.flag:", 0) == 0) flags_.push_back({e.name, FlagCondition(e.name.substr(11)), -1});
            for (const bool pressed : {true, false}) {
                const std::string prefix = pressed ? "event.key_pressed:" : "event.key_released:";
                if (e.name.rfind(prefix, 0) != 0) continue;
                const int code = key_code_of(e.name.substr(prefix.size()));
                if (code < 0) continue;
                Key* k = nullptr;
                for (Key& x : keys_) if (x.code == code) k = &x;
                if (!k) { keys_.push_back(Key{}); k = &keys_.back(); k->code = code; }
                (pressed ? k->on_press : k->on_release) = e.name;
            }
            for (const bool pressed : {true, false}) {
                const std::string prefix = pressed ? "event.action_pressed:" : "event.action_released:";
                if (e.name.rfind(prefix, 0) != 0) continue;
                const std::string action = e.name.substr(prefix.size());
                Key* k = nullptr;
                for (Key& x : keys_) if (x.code < 0 && x.action == action) k = &x;
                if (!k) { keys_.push_back(Key{}); k = &keys_.back(); k->code = -1; k->action = action; }
                (pressed ? k->on_press : k->on_release) = e.name;
            }
            if (e.name.rfind("event.gameplay:", 0) == 0 || e.name.rfind("event.about_me:", 0) == 0 ||
                e.name.rfind("event.ui_button:", 0) == 0 ||
                e.name == "event.trigger_enter" || e.name == "event.trigger_exit")
                wants_bus_ = true;
            if (e.name == "event.contact_begin" || e.name == "event.contact_end") wants_bus_ = wants_contacts_ = true;
        }
        return true;
    }
    bool update(uint32_t, float dt, std::string&) override {
        rt_->shared.api = api_;
        VM& vm = rt_->vm;
        // Another script is stopped at a breakpoint: this one takes its turn
        // when that run continues.
        if (vm.state() == RunState::Paused) {
            rt_->wait_turn(this, dt);
            return true;
        }
        // Waits belong to the shared VM: advance them once per frame, not once
        // per script.
        if (api_ && api_->time != rt_->last_tick_time) {
            rt_->last_tick_time = api_->time;
            rt_->frame();
            vm.tick(static_cast<double>(dt));
            if (vm.state() == RunState::Paused) {   // a wait ran into a breakpoint
                rt_->wait_turn(this, dt);
                return true;
            }
        }
        begin_frame(dt);
        if (!run_frame()) rt_->interrupted = this;
        return true;
    }

    void begin_frame(float dt) override {
        phase_ = Phase::BeginPlay;
        key_i_ = 0;
        bus_i_ = 0;
        bus_n_ = -1;
        bus_step_ = 0;
        watch_i_ = 0;
        dt_ = dt;
    }
    /// Begin Play (first frame), key events, gameplay events, timers and flags, Tick: one event
    /// at a time, and a stop between any two of them is picked up again here.
    bool run_frame() override {
        rt_->shared.api = api_;
        VM& vm = rt_->vm;
        for (;;) {
            if (vm.state() == RunState::Paused) return false;
            switch (phase_) {
                case Phase::BeginPlay:
                    // On the first update, not in start(): the script system
                    // starts every script before it updates any, so an event
                    // sent from Begin Play finds the other script there.
                    phase_ = Phase::Keys;
                    if (!begun_) {
                        begun_ = true;
                        if (wants_contacts_ && api_ && api_->watch_contacts) api_->watch_contacts(api_->ctx, inst_->self, true);
                        vm.fire(*inst_, "event.begin_play");
                    }
                    break;
                case Phase::Keys: {
                    if (key_i_ >= keys_.size()) {
                        phase_ = Phase::Bus;
                        break;
                    }
                    Key&       k = keys_[key_i_++];
                    const bool down = k.code >= 0 ? (api_ && api_->key_down && api_->key_down(api_->ctx, k.code))
                                                  : (api_ && api_->action_down && api_->action_down(api_->ctx, k.action.c_str()));
                    const bool was = k.down;
                    k.down = down;
                    if (down && !was && !k.on_press.empty()) vm.fire(*inst_, k.on_press);
                    else if (!down && was && !k.on_release.empty()) vm.fire(*inst_, k.on_release);
                    break;
                }
                case Phase::Bus: {
                    if (!wants_bus_ || !api_ || !api_->event_count || !api_->event_get) {
                        phase_ = Phase::Watch;
                        break;
                    }
                    if (bus_n_ < 0) bus_n_ = api_->event_count(api_->ctx);
                    if (bus_i_ >= bus_n_) {
                        phase_ = Phase::Watch;
                        break;
                    }
                    // One bus event can run up to four of this script's events
                    // (anyone's, about me, trigger, *): one per pass, so a stop in
                    // any of them is picked up at the next.
                    char     name[128] = {}, param[256] = {};
                    uint32_t instigator = 0, target = 0;
                    float    value = 0.0f;
                    const int step = bus_step_++;
                    if (step >= 3) {
                        bus_step_ = 0;
                        ++bus_i_;
                    }
                    const int at = step >= 3 ? bus_i_ - 1 : bus_i_;
                    if (!api_->event_get(api_->ctx, at, name, sizeof name, &instigator, &target, &value, param, sizeof param)) {
                        if (step < 3) {
                            bus_step_ = 0;
                            ++bus_i_;
                        }
                        break;
                    }
                    const Value args[5] = {Value::entity(instigator), Value::entity(target),
                                           Value::number(static_cast<double>(value)), Value::string(param),
                                           Value::integer(at)};
                    const uint32_t self = inst_->self;
                    if (step == 0) {
                        vm.fire(*inst_, std::string("event.gameplay:") + name, args, 5);
                        if (std::string_view(name) == "ui.click") {
                            const Value cell = Value::integer(static_cast<int64_t>(std::lround(value)));
                            vm.fire(*inst_, std::string("event.ui_button:") + param, &cell, 1);
                        }
                    } else if (step == 1) {
                        if (self != 0 && (instigator == self || target == self)) vm.fire(*inst_, std::string("event.about_me:") + name, args, 5);
                    } else if (step == 3) {
                        vm.fire(*inst_, "event.gameplay:*", args, 5);
                    } else if (self != 0 && target == self) {
                        const std::string_view n(name);
                        if (n == "trigger.enter") vm.fire(*inst_, "event.trigger_enter", &args[0], 1);
                        else if (n == "trigger.exit") vm.fire(*inst_, "event.trigger_exit", &args[0], 1);
                        else if (n == "contact.end") vm.fire(*inst_, "event.contact_end", &args[0], 1);
                        else if (n == "contact.begin") {
                            float p[3] = {}, q[3] = {};
                            if (api_->event_segment) api_->event_segment(api_->ctx, at, p, q);
                            const Value met[4] = {args[0], args[2], Value::vec3(v3(p)), Value::vec3(v3(q) - v3(p))};
                            vm.fire(*inst_, "event.contact_begin", met, 4);
                        }
                    }
                    break;
                }
                case Phase::Watch: {   // Every N Seconds, then On Flag
                    const size_t i = watch_i_++;
                    if (i < timers_.size()) {
                        Timer& t = timers_[i];
                        t.passed += static_cast<double>(dt_);
                        if (t.passed < t.seconds) break;
                        t.passed = std::fmod(t.passed, t.seconds);
                        vm.fire(*inst_, t.event);
                    } else if (i - timers_.size() < flags_.size() && api_ && api_->get_flag) {
                        Flag&      f = flags_[i - timers_.size()];
                        const int  v = api_->get_flag(api_->ctx, f.when.key.c_str());
                        const bool now = f.when.holds(v), runs = now && f.was == 0;
                        f.was = now ? 1 : 0;
                        const Value value = Value::integer(v);
                        if (runs) vm.fire(*inst_, f.event, &value, 1);
                    } else {
                        phase_ = Phase::Tick;
                    }
                    break;
                }
                case Phase::Tick: {
                    phase_ = Phase::Done;
                    const Value d = Value::number(static_cast<double>(dt_));
                    vm.fire(*inst_, "event.tick", &d, 1);
                    break;
                }
                case Phase::Done: return true;
            }
        }
    }
    bool invoke(const char* token, std::string& err) override {
        rt_->shared.api = api_;
        if (inst_ && token && rt_->vm.fire(*inst_, token)) return true;
        err = std::string("the logic graph has no event named '") + (token ? token : "") + "'";
        return false;
    }
    /// "<name>\t<type>\t<value>" for each variable. An object is written by its permanent ID.
    std::string saved(uint32_t, scene::Scene& scene) override {
        std::string out;
        if (!inst_) return out;
        // Objects by the id they keep, wherever they stand: in a list, a map, a struct.
        EntityText objects;
        objects.write = [&](uint32_t id) {
            const auto object = scene.GetEntityById(id);
            return std::to_string(object ? object->GetPermanentId() : 0);
        };
        const auto text = [&](const Value& v) { return literal_text(v, &objects); };
        for (size_t i = 0; i < program_->vars.size() && i < inst_->vars.size(); ++i) {
            const VarInfo& v = program_->vars[i];
            if (v.type.kind == Kind::None || v.type.kind == Kind::Any) continue;
            std::string value;
            if (v.type.is_list() && v.type.kind == Kind::Entity) {
                for (const Value& item : inst_->vars[i].items()) value += (value.empty() ? "" : " ") + text(item);
            } else value = text(inst_->vars[i]);
            out += v.name + "\t" + type_name(v.type) + "\t";
            for (const char c : value) out += c == '\\' ? "\\\\" : c == '\n' ? "\\n" : std::string(1, c);
            out += "\n";
        }
        return out;
    }
    void load(uint32_t, const std::string& saved, scene::Scene& scene) override {
        const auto object = [&](const std::string& text) {
            const uint64_t id = std::strtoull(text.c_str(), nullptr, 10);
            const auto     e  = id ? scene.GetEntityByPermanentId(id) : nullptr;
            return Value::entity(e ? e->GetId() : 0u);
        };
        EntityText objects;
        objects.read = [&](std::string_view text) { return object(std::string(text)).as_entity(); };
        std::istringstream in(saved);
        for (std::string line; inst_ && std::getline(in, line);) {
            const size_t name = line.find('\t'), type = name == std::string::npos ? name : line.find('\t', name + 1);
            if (type == std::string::npos) continue;
            const int i = program_->find_variable(line.substr(0, name));
            if (i < 0) continue;
            const Type is = program_->vars[static_cast<size_t>(i)].type;
            if (type_name(is) != line.substr(name + 1, type - name - 1)) continue;     // another kind of variable by now
            std::string value;
            for (size_t c = type + 1; c < line.size(); ++c) {
                if (line[c] == '\\' && c + 1 < line.size()) value += line[++c] == 'n' ? '\n' : line[c];
                else value += line[c];
            }
            Value now;
            if (is.kind == Kind::Entity && is.is_list()) {
                std::vector<Value> items;
                std::istringstream ids(value);
                for (std::string id; ids >> id;) items.push_back(object(id));
                now = Value::array(is.element(), std::move(items));
            } else if (!parse_literal(is, value, now, &objects)) continue;
            inst_->vars[static_cast<size_t>(i)] = std::move(now);
        }
    }

private:
    /// Variables marked "show in Inspector" take the value authored on this
    /// entity's Script component, when there is one. Stored as text: the
    /// graph format's literal, or for an entity reference the object's name.
    void apply_inspector_values(uint32_t entity) {
        if (!api_ || !api_->get_param_string) return;
        static const char kUnset[] = "\x01";
        for (size_t i = 0; i < program_->vars.size(); ++i) {
            const VarInfo& v = program_->vars[i];
            if (!v.exposed || v.type.array) continue;
            char text[512] = {};
            api_->get_param_string(api_->ctx, entity, v.name.c_str(), text, sizeof text, kUnset);
            if (text[0] == kUnset[0]) continue;   // nothing authored: keep the default
            Value val;
            if (v.type.kind == Kind::Entity) {
                val = Value::entity(text[0] && api_->find_entity ? api_->find_entity(api_->ctx, text) : 0u);
            } else if (!parse_literal(v.type, text, val)) {
                continue;
            }
            inst_->vars[i] = std::move(val);
        }
    }

    std::shared_ptr<LogicRuntime>  rt_;
    std::shared_ptr<const LogicRuntime::Unit> unit_;
    const Program*                 program_ = nullptr;   // unit_'s
    std::string                    path_;    // path_key of the file
    const ScriptApi*               api_ = nullptr;
    std::unique_ptr<Instance>     inst_;
    struct Key {
        int         code = 0;            // a key; or -1: `action` (an action of the controls)
        std::string action;
        bool        down = false;
        std::string on_press, on_release;
    };
    std::vector<Key> keys_;
    struct Timer { std::string event; double seconds = 0.0, passed = 0.0; };
    std::vector<Timer> timers_;
    struct Flag { std::string event; FlagCondition when; int was = -1; };   // -1: not looked at yet
    std::vector<Flag> flags_;
    bool             wants_bus_ = false;
    bool             wants_contacts_ = false;   // an On Contact event: its object asks for them
    bool             begun_ = false;
    // Where this frame's work is (run_frame).
    enum class Phase : uint8_t { BeginPlay, Keys, Bus, Watch, Tick, Done };
    Phase  phase_ = Phase::Done;
    size_t key_i_ = 0;
    int    bus_i_ = 0, bus_n_ = -1, bus_step_ = 0;
    size_t watch_i_ = 0;
    float  dt_ = 0.0f;
};

class LogicHost final : public ScriptHost {
public:
    const char* language() const override { return "Logic Graph"; }

    LogicHost() { g_debug_runtime = rt_.get(); }

    std::unique_ptr<ScriptInstance> create(const std::string& source_path, const ScriptApi* api,
                                           std::string& err) override {
        // One compiled program per file, shared by every object that runs it
        // and kept until the file, its parent or one of its libraries changes.
        const std::string       key = path_key(source_path);
        LogicRuntime::Compiled& slot = rt_->programs[key];
        if (LogicRuntime::unchanged(slot)) return std::make_unique<LogicInstance>(rt_, slot.unit, key, api);
        slot = LogicRuntime::Compiled{};

        Script script;
        if (!read_logic_script(source_path, script, &err)) return nullptr;
        if (script.name.empty()) script.name = source_path;
        // The parent chain and the libraries, read from beside the project or
        // beside the file that names them.
        std::vector<std::string> read_paths;
        const ScriptLoader load = [&](const std::string& named, Script& out) {
            const std::string at = resolve_logic_script(named, source_path);
            if (at.empty() || !read_logic_script(at, out, nullptr)) return false;
            read_paths.push_back(at);
            return true;
        };
        Linked linked;
        if (!link(rt_->reg, script, load, linked, &err)) return nullptr;

        auto                        unit = std::make_shared<LogicRuntime::Unit>();
        std::vector<CompileMessage> msgs;
        if (!compile(rt_->reg, linked.script, unit->program, msgs)) {
            // The first error, with where it is: the Inspector shows one line.
            for (const CompileMessage& m : msgs) {
                if (!m.error) continue;
                err = m.text;
                if (m.graph >= 0 && m.graph < static_cast<int>(linked.script.graphs.size())) {
                    const GraphOrigin& o = linked.origins[static_cast<size_t>(m.graph)];
                    err = linked.script.graphs[static_cast<size_t>(m.graph)].name + " node " + std::to_string(m.node) + ": " + err;
                    if (!o.file.empty()) err = "in " + o.file + ": " + err;
                }
                break;
            }
            return nullptr;
        }
        for (const GraphOrigin& o : linked.origins)
            unit->origins.push_back(GraphOrigin{o.file.empty() ? key : path_key(resolve_logic_script(o.file, source_path)), o.graph});
        LogicRuntime::Dep dep;
        bool              stamped = LogicRuntime::stamp_of(source_path, dep);
        slot.deps.push_back(dep);
        for (const std::string& p : read_paths) {
            stamped = LogicRuntime::stamp_of(p, dep) && stamped;
            slot.deps.push_back(dep);
        }
        if (stamped) slot.unit = unit;
        else slot = LogicRuntime::Compiled{};
        return std::make_unique<LogicInstance>(rt_, std::move(unit), key, api);
    }

private:
    std::shared_ptr<LogicRuntime> rt_ = std::make_shared<LogicRuntime>();
};

}  // namespace

std::unique_ptr<ScriptHost> make_logic_host() { return std::make_unique<LogicHost>(); }

std::string logic_script_key(const std::string& path) { return path_key(path); }

std::string resolve_logic_script(const std::string& named, const std::string& from) {
    if (named.empty()) return std::string();
    std::error_code ec;
    if (std::filesystem::exists(named, ec)) return named;
    const std::filesystem::path beside = std::filesystem::path(from).parent_path() / named;
    if (std::filesystem::exists(beside, ec)) return beside.generic_string();
    return std::string();
}

bool read_logic_script(const std::string& path, schizo::vs::Script& out, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (error) *error = "cannot open '" + path + "'";
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return schizo::vs::from_text(ss.str(), out, error);
}

LogicDebugger* logic_debugger() { return g_debug_runtime; }

}  // namespace schizo::editor
