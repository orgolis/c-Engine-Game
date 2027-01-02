#include "component_inspector.h"
#include "number_field.h"

#include "asset_browser_panel.h"
#include "definition_form.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "ecs/world.h"
#include "ecs/gameplay_movement.h"
#include "ecs/gameplay_camera.h"
#include "ecs/gameplay_ability_cast.h"
#include "ecs/gameplay_melee.h"        // Melee Fighter
#include "ecs/authorable_components.h"
#include "ecs/gameplay_attributes.h"   // custom drawer for the data-driven AttributeSet
#include "ecs/gameplay_tags.h"         // custom drawer for data-driven GameplayTags
#include "ecs/gameplay_effects.h"      // read-only active-effects view
#include "ecs/gameplay_abilities.h"    // read-only abilities/cooldown view
#include "ecs/gameplay_triggers.h"     // custom drawer for Trigger Volume
#include "ecs/gameplay_state_machine.h" // custom drawer for State Machine
#include "ecs/gameplay_combat.h"        // custom drawer for Combat Actor
#include "ecs/gameplay_progression.h"   // G3 drawers: Derived Stats / Regen / Progression
#include "ecs/gameplay_skills.h"        // G3 drawers: Skill Tree / Unlocked Skills
#include "ecs/gameplay_items.h"         // G4 item registry (names/kinds)
#include "ecs/gameplay_inventory.h"     // G4 drawers: Inventory / Equipment
#include "ecs/gameplay_economy.h"       // G5 drawers: Vendor / Harvest Node
#include "ecs/gameplay_map.h"
#include "ecs/gameplay_camera_areas.h"
#include "collider_component.h"
#include "play_joints.h"
#include "scene.h"
#include "ecs/gameplay_joints.h"
#include "ecs/gameplay_movers.h"
#include "ecs/gameplay_hit_parts.h"
#include "ecs/gameplay_interaction.h"   // G7 drawers: Interactable / Pickup
#include "ecs/gameplay_quests.h"        // G6 drawer: Quest Log
#include "ecs/gameplay_npc.h"           // G8 drawers: Faction / Aggro / Spawner
#include "ecs/gameplay_savegame.h"      // G9 drawers: World Flags / Save Id
#include "ecs/gameplay_weapons.h"       // G12 drawer: Weapon
#include "ecs/gameplay_loadout.h"       // drawer: Weapon Loadout (weapon slots)
#include "ecs/gameplay_vehicles.h"      // G13 drawers: Vehicle / Race Progress
#include "ecs/gameplay_building.h"      // G14 drawers: Extractor / Machine / Generator / Conveyor
#include "ecs/gameplay_life.h"          // drawer: Mortal
#include "ecs/gameplay_perks.h"         // drawer: Perks
#include "ecs/gameplay_survival.h"      // G15 drawers: Needs / Sanity / Flashlight / Fear Source
#include "ecs/gameplay_stealth.h"       // G16 drawers: Vision Cone / Awareness / Stealth / Hearing
#include "reflection/reflection.h"

#include <imgui.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace schizo::editor {
namespace {

// Field type ids, resolved once, to dispatch the right ImGui widget.
const auto TID_FLOAT = gws::reflect::type_id_of<float>();
const auto TID_I32   = gws::reflect::type_id_of<int32_t>();
const auto TID_U32   = gws::reflect::type_id_of<uint32_t>();
const auto TID_U64   = gws::reflect::type_id_of<uint64_t>();
const auto TID_BOOL  = gws::reflect::type_id_of<bool>();
const auto TID_VEC3  = gws::reflect::type_id_of<glm::vec3>();
const auto TID_VEC4  = gws::reflect::type_id_of<glm::vec4>();
const auto TID_QUAT  = gws::reflect::type_id_of<glm::quat>();

// Render one reflected field with a type-appropriate widget. Returns true if edited.
bool draw_field(const gws::reflect::FieldInfo& f, void* p) {
    if (f.attr.editor_hidden) return false;
    const char* label = f.name;

    if (f.type_id == TID_FLOAT) {
        float* v = static_cast<float*>(p);
        if (f.attr.has_range) return schizo::editor::field::Number(label, v, f.attr.range_min, f.attr.range_max);
        return ImGui::DragFloat(label, v, 0.1f);
    }
    if (f.type_id == TID_I32) return ImGui::DragInt(label, static_cast<int*>(p));
    if (f.type_id == TID_U32) {
        int t = static_cast<int>(*static_cast<uint32_t*>(p));
        if (ImGui::DragInt(label, &t, 1.0f, 0, 0)) {
            *static_cast<uint32_t*>(p) = static_cast<uint32_t>(t < 0 ? 0 : t);
            return true;
        }
        return false;
    }
    if (f.type_id == TID_U64) {   // ids: show read-only
        ImGui::Text("%s: %llu", label, static_cast<unsigned long long>(*static_cast<uint64_t*>(p)));
        return false;
    }
    if (f.type_id == TID_BOOL) return ImGui::Checkbox(label, static_cast<bool*>(p));
    if (f.type_id == TID_VEC3) return ImGui::DragFloat3(label, glm::value_ptr(*static_cast<glm::vec3*>(p)), 0.1f);
    if (f.type_id == TID_VEC4) return ImGui::DragFloat4(label, glm::value_ptr(*static_cast<glm::vec4*>(p)), 0.1f);
    if (f.type_id == TID_QUAT) return ImGui::DragFloat4(label, glm::value_ptr(*static_cast<glm::quat*>(p)), 0.05f);

    ImGui::TextDisabled("%s: (unsupported field type)", label);
    return false;
}

// Custom inspector for the data-driven AttributeSet: define ANY attributes per
// game (Health, Stamina, Sanity, Heat…). Each row is editable; add/remove freely.
bool draw_attribute_set(void* comp) {
    auto& s = *static_cast<ecs::AttributeSet*>(comp);
    bool changed = false;
    int remove_idx = -1;
    for (size_t i = 0; i < s.attributes.size(); ++i) {
        auto& a = s.attributes[i];
        ImGui::PushID(static_cast<int>(i));
        char buf[64]; std::snprintf(buf, sizeof(buf), "%s", a.name.c_str());
        if (ImGui::InputText("name", buf, sizeof(buf))) { a.name = buf; changed = true; }
        if (schizo::editor::field::Number("current", &a.current, a.min, a.max)) changed = true;
        if (ImGui::DragFloat("base", &a.base, 0.5f)) changed = true;
        if (ImGui::DragFloat("min", &a.min, 0.5f))   changed = true;
        if (ImGui::DragFloat("max", &a.max, 0.5f))   changed = true;
        if (ImGui::SmallButton("Remove attribute")) remove_idx = static_cast<int>(i);
        ImGui::Separator();
        ImGui::PopID();
    }
    if (remove_idx >= 0) { s.attributes.erase(s.attributes.begin() + remove_idx); changed = true; }

    static char new_name[64] = "Health";
    ImGui::SetNextItemWidth(160);
    ImGui::InputText("##newattr", new_name, sizeof(new_name));
    ImGui::SameLine();
    if (ImGui::SmallButton("Add attribute") && new_name[0]) {
        s.define(new_name, 100.0f, 0.0f, 100.0f);
        changed = true;
    }
    return changed;
}

// Custom inspector for data-driven GameplayTags: add/remove any hierarchical tag.
bool draw_gameplay_tags(void* comp) {
    auto& g = *static_cast<ecs::GameplayTags*>(comp);
    bool changed = false;
    int remove_idx = -1;
    for (size_t i = 0; i < g.tags.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::BulletText("%s", g.tags[i].c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove_idx = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove_idx >= 0) { g.tags.erase(g.tags.begin() + remove_idx); changed = true; }

    static char new_tag[96] = "state.stunned";
    ImGui::SetNextItemWidth(200);
    ImGui::InputText("##newtag", new_tag, sizeof(new_tag));
    ImGui::SameLine();
    if (ImGui::SmallButton("Add tag") && new_tag[0]) { g.add(new_tag); changed = true; }
    return changed;
}

// Custom inspector for the data-driven TriggerVolume: shape + size + the event
// names it publishes on enter/exit (any game gives those events meaning).
bool draw_trigger_volume(void* comp) {
    auto& v = *static_cast<ecs::TriggerVolume*>(comp);
    bool changed = false;

    int shape = static_cast<int>(v.shape);
    if (ImGui::RadioButton("Box", &shape, 0)) changed = true;      // radios, not a combo
    ImGui::SameLine();
    if (ImGui::RadioButton("Sphere", &shape, 1)) changed = true;
    v.shape = static_cast<uint32_t>(shape);

    if (v.shape == 1) {
        if (ImGui::DragFloat("radius", &v.radius, 0.1f, 0.0f, 0.0f)) changed = true;
    } else {
        if (ImGui::DragFloat3("half extents", glm::value_ptr(v.half_extents), 0.1f)) changed = true;
    }

    char enter[96]; std::snprintf(enter, sizeof(enter), "%s", v.enter_event.c_str());
    if (ImGui::InputText("enter event", enter, sizeof(enter))) { v.enter_event = enter; changed = true; }
    char exit[96]; std::snprintf(exit, sizeof(exit), "%s", v.exit_event.c_str());
    if (ImGui::InputText("exit event", exit, sizeof(exit))) { v.exit_event = exit; changed = true; }

    if (ImGui::Checkbox("fire enter once", &v.once)) changed = true;
    ImGui::TextDisabled("currently inside: %d", static_cast<int>(v.inside.size()));
    return changed;
}

// A button for something only the running game can finish: an attack goes through its
// frames, an effect runs out, a state changes over time. While editing it is grey.
bool play_button(const char* label, bool playing) {
    ImGui::BeginDisabled(!playing);
    const bool pressed = ImGui::SmallButton(label);
    ImGui::EndDisabled();
    if (!playing && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Only while the game runs: press Play (F5) first");
    return pressed;
}

// Inspector for the data-driven StateMachine (G1): current state + structure,
// plus a manual event-send box to drive/tune transitions live in Play.
bool draw_state_machine(ecs::World& w, ecs::Entity e, void* comp, bool playing) {
    auto& sm = *static_cast<ecs::StateMachine*>(comp);
    bool changed = false;

    ImGui::Text("Current: %s", sm.current.empty() ? "(not started)" : sm.current.c_str());
    ImGui::SameLine(); ImGui::TextDisabled("(%.1fs in state)", sm.time_in_state);

    if (ImGui::TreeNode("States")) {
        for (const auto& s : sm.states) {
            std::string tags;
            for (const auto& t : s.tags) { tags += t; tags += ' '; }
            ImGui::BulletText("%s  [%s]%s", s.name.c_str(), tags.c_str(),
                              s.duration > 0.0f ? "  (timed)" : "");
        }
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Transitions")) {
        for (const auto& t : sm.transitions)
            ImGui::BulletText("%s --%s--> %s", t.from.empty() ? "*" : t.from.c_str(),
                              t.on_event.c_str(), t.to.c_str());
        ImGui::TreePop();
    }

    static char ev[64] = "hit";
    ImGui::SetNextItemWidth(160);
    ImGui::InputText("##smevent", ev, sizeof(ev));
    ImGui::SameLine();
    if (play_button("Send event", playing) && ev[0])
        if (ecs::send_state_event(w, e, sm, ev)) changed = true;
    return changed;
}

// Inspector for the G2 CombatActor: authored config + live attack state + a
// "test attack" button to start a default light attack (drives combat live).
bool draw_combat_actor(void* comp, bool playing) {
    auto& a = *static_cast<ecs::CombatActor*>(comp);
    bool changed = false;

    if (ImGui::DragFloat("max poise", &a.max_poise, 1.0f, 0.0f, 0.0f))   changed = true;
    if (ImGui::DragFloat("hurt radius", &a.hurt_radius, 0.05f, 0.0f, 0.0f)) changed = true;
    if (ImGui::DragFloat("hurt height", &a.hurt_height, 0.05f, 0.0f, 0.0f)) changed = true;
    char dt[48]; std::snprintf(dt, sizeof(dt), "%s", a.damage_type.c_str());
    if (ImGui::InputText("damage type", dt, sizeof(dt))) { a.damage_type = dt; changed = true; }

    const char* st = "Idle";
    switch (a.state) {
        case ecs::CombatState::Startup:  st = "Startup";  break;
        case ecs::CombatState::Active:   st = "Active";   break;
        case ecs::CombatState::Recovery: st = "Recovery"; break;
        case ecs::CombatState::Hitstun:  st = "Hitstun";  break;
        default: break;
    }
    ImGui::Text("state: %s  frame: %d  poise: %.0f", st, a.frame, a.poise);
    if (a.iframe_left > 0) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.4f,0.8f,1,1), "[i-frames]"); }
    if (a.parry_left  > 0) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1,0.9f,0.3f,1), "[parry]"); }

    if (play_button("Test attack", playing)) {
        ecs::AttackFrameData atk;   // default light attack
        if (ecs::combat_start_attack(a, atk)) changed = true;
    }
    return changed;
}

// G3 · Progression: level/XP/points + a live "Grant XP" button.
bool draw_progression(ecs::World& w, ecs::Entity e, void* comp) {
    auto& p = *static_cast<ecs::Progression*>(comp);
    bool changed = false;
    ImGui::Text("Level %d   XP %.0f / %.0f   Points %d",
                p.level, p.xp, p.curve.threshold(p.level + 1), p.skill_points);
    if (ImGui::DragInt("points / level", &p.points_per_level, 0.1f, 0, 20)) changed = true;
    ImGui::TextDisabled("curve: %.0f + %.0f*n + %.0f*n^2", p.curve.base, p.curve.linear, p.curve.quadratic);
    if (ImGui::SmallButton("Grant 100 XP")) { ecs::grant_xp(w, e, 100.0f); changed = true; }
    return changed;
}

// G3 · Regeneration: edit per-attribute regen rates.
bool draw_regeneration(void* comp) {
    auto& r = *static_cast<ecs::Regeneration*>(comp);
    bool changed = false;
    int remove = -1;
    for (size_t i = 0; i < r.entries.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        char nm[48]; std::snprintf(nm, sizeof(nm), "%s", r.entries[i].attribute.c_str());
        ImGui::SetNextItemWidth(120);
        if (ImGui::InputText("attr", nm, sizeof(nm))) { r.entries[i].attribute = nm; changed = true; }
        ImGui::SameLine(); ImGui::SetNextItemWidth(90);
        if (ImGui::DragFloat("/s", &r.entries[i].per_second, 0.1f)) changed = true;
        ImGui::SameLine(); if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) { r.entries.erase(r.entries.begin() + remove); changed = true; }
    if (ImGui::SmallButton("Add regen")) { r.entries.push_back({"Health", 1.0f}); changed = true; }
    return changed;
}

// G3 · Derived Stats: read-only formulas + a Recompute button.
bool draw_derived_stats(ecs::World& w, ecs::Entity e, void* comp) {
    const auto& ds = *static_cast<ecs::DerivedStats*>(comp);
    for (const auto& d : ds.stats) {
        std::string f = d.target + (d.set_max ? ".max = " : " = ") + std::to_string(d.base);
        for (const auto& t : d.terms) { f += " + " + std::to_string(t.coeff) + "*" + t.source; }
        ImGui::BulletText("%s", f.c_str());
    }
    if (ImGui::SmallButton("Recompute")) { ecs::recompute_derived(w, e); return true; }
    return false;
}

// G3 · Skill Tree: list nodes with Unlock buttons (spends Progression points).
bool draw_skill_tree(ecs::World& w, ecs::Entity e, void* comp) {
    auto& tree = *static_cast<ecs::SkillTree*>(comp);
    bool changed = false;
    const ecs::UnlockedSkills* un = w.try_get<ecs::UnlockedSkills>(e);
    for (const auto& n : tree.nodes) {
        const bool have = un && ecs::skill_unlocked(*un, n.id);
        ImGui::PushID(n.id.c_str());
        if (have) {
            ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.5f, 1), "[x] %s (%d)", n.name.c_str(), n.cost);
        } else {
            ImGui::Text("[ ] %s (%d)", n.name.c_str(), n.cost);
            ImGui::SameLine();
            const bool ok = ecs::can_unlock(w, e, n.id);
            if (!ok) ImGui::BeginDisabled();
            if (ImGui::SmallButton("Unlock") && ecs::unlock_skill(w, e, n.id)) changed = true;
            if (!ok) ImGui::EndDisabled();
        }
        ImGui::PopID();
    }
    if (ImGui::SmallButton("Respec")) { ecs::respec(w, e); changed = true; }
    return changed;
}

// G4 · Inventory: list stacks (name x qty, weight), use/equip/drop buttons.
bool draw_inventory(ecs::World& w, ecs::Entity e, void* comp, bool playing) {
    auto& inv = *static_cast<ecs::Inventory*>(comp);
    bool changed = false;
    ImGui::Text("%d/%s slots   %.1f%s kg",
                static_cast<int>(inv.items.size()),
                inv.max_slots > 0 ? std::to_string(inv.max_slots).c_str() : "inf.",
                ecs::inventory_weight(inv),
                inv.max_weight > 0.0f ? ("/" + std::to_string(static_cast<int>(inv.max_weight))).c_str() : "");
    int use = -1, drop = -1, equip = -1;
    for (size_t i = 0; i < inv.items.size(); ++i) {
        const ecs::ItemInstance& it = inv.items[i];
        const ecs::ItemDef* d = ecs::find_item(it.def_id);
        ImGui::PushID(static_cast<int>(i));
        ImGui::BulletText("%s x%d%s", d ? d->name.c_str() : it.def_id.c_str(), it.quantity,
                          it.affixes.empty() ? "" : "  (rolled)");
        if (d && d->kind == ecs::ItemKind::Consumable) { ImGui::SameLine(); if (play_button("Use", playing)) use = static_cast<int>(i); }
        if (d && !d->equip_slot.empty()) { ImGui::SameLine(); if (ImGui::SmallButton("Equip")) equip = static_cast<int>(i); }
        ImGui::SameLine(); if (ImGui::SmallButton("Drop")) drop = static_cast<int>(i);
        ImGui::PopID();
    }
    if (equip >= 0) { ecs::equip_item(w, e, inv.items[equip]); ecs::inventory_remove(inv, inv.items[equip].def_id, 1); changed = true; }
    else if (use >= 0)  { ecs::use_item(w, e, inv, static_cast<size_t>(use)); changed = true; }
    else if (drop >= 0) { inv.items.erase(inv.items.begin() + drop); changed = true; }
    return changed;
}

// G4 · Equipment: show each slot + unequip.
bool draw_equipment(ecs::World& w, ecs::Entity e, void* comp) {
    auto& eq = *static_cast<ecs::Equipment*>(comp);
    bool changed = false;
    int unequip = -1;
    for (size_t i = 0; i < eq.slots.size(); ++i) {
        const ecs::ItemDef* d = ecs::find_item(eq.slots[i].item.def_id);
        ImGui::PushID(static_cast<int>(i));
        ImGui::BulletText("%s: %s", eq.slots[i].slot.c_str(), d ? d->name.c_str() : eq.slots[i].item.def_id.c_str());
        ImGui::SameLine(); if (ImGui::SmallButton("Unequip")) unequip = static_cast<int>(i);
        ImGui::PopID();
    }
    if (unequip >= 0) { ecs::unequip_slot(w, e, eq.slots[unequip].slot); changed = true; }
    ImGui::TextDisabled("applied: %d modifiers, %d tags",
                        static_cast<int>(eq.applied.size()), static_cast<int>(eq.applied_tags.size()));
    return changed;
}

// Vendor: a shop file, or its goods listed here.
bool draw_vendor(void* comp) {
    auto& v = *static_cast<ecs::Vendor*>(comp);
    bool changed = definition_combo("shop", "shop", v.shop, project_names(), "(the list below)");
    ImGui::SetItemTooltip("A shop of the project (assets/gameplay/shops). A list of its own counts instead.");
    int remove = -1;
    for (size_t i = 0; i < v.entries.size(); ++i) {
        auto& en = v.entries[i];
        ImGui::PushID(static_cast<int>(i));
        if (definition_combo("item", "item", en.item_id, project_names())) changed = true;
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        if (field::Number("price", &en.price, -1.0f, 1000000.0f, "%.0f")) changed = true;
        ImGui::SetItemTooltip("Below 0: what the item is worth.");
        if (field::Number("how many there are", &en.stock, -1, 100000)) changed = true;
        ImGui::SetItemTooltip("-1: never runs out.");
        ImGui::Separator();
        ImGui::PopID();
    }
    if (remove >= 0) { v.entries.erase(v.entries.begin() + remove); changed = true; }
    if (ImGui::SmallButton("Add an item")) { v.entries.push_back({}); changed = true; }
    if (v.shop.empty() || !v.entries.empty()) {
        if (field::Number("pays for things", &v.sell_ratio, 0.0f, 10.0f, "%.2f")) changed = true;
        ImGui::SetItemTooltip("So much of an item's value: 0.5 is half. 0: it buys nothing.");
        char cur[32]; std::snprintf(cur, sizeof(cur), "%s", v.currency.c_str());
        if (ImGui::InputText("money", cur, sizeof(cur))) { v.currency = cur; changed = true; }
        ImGui::SetItemTooltip("The attribute that is paid with.");
    }
    return changed;
}

// G5 · Harvest Node: what it yields + respawn time (+ live cooldown).
bool draw_harvest_node(void* comp) {
    auto& h = *static_cast<ecs::HarvestNode*>(comp);
    bool changed = false;
    if (definition_combo("item", "item", h.item_id, project_names())) changed = true;
    if (ImGui::DragInt("min qty", &h.min_qty, 0.1f, 0, 999)) changed = true;
    if (ImGui::DragInt("max qty", &h.max_qty, 0.1f, 0, 999)) changed = true;
    if (ImGui::DragFloat("respawn (s)", &h.respawn, 0.1f, 0.0f, 0.0f)) changed = true;
    if (h.cooldown > 0.0f) ImGui::TextDisabled("depleted (%.1fs to respawn)", h.cooldown);
    else                   ImGui::TextDisabled("ready");
    return changed;
}

// G7 · Interactable: prompt / event / range / flags.
bool draw_interactable(void* comp) {
    auto& it = *static_cast<ecs::Interactable*>(comp);
    bool changed = false;
    char pr[96]; std::snprintf(pr, sizeof(pr), "%s", it.prompt.c_str());
    if (ImGui::InputText("prompt", pr, sizeof(pr))) { it.prompt = pr; changed = true; }
    char ev[96]; std::snprintf(ev, sizeof(ev), "%s", it.event.c_str());
    if (ImGui::InputText("event", ev, sizeof(ev))) { it.event = ev; changed = true; }
    if (ImGui::DragFloat("range", &it.range, 0.1f, 0.0f, 0.0f)) changed = true;
    if (ImGui::Checkbox("enabled", &it.enabled)) changed = true;
    ImGui::SameLine();
    if (ImGui::Checkbox("consume on use", &it.consume_on_use)) changed = true;
    return changed;
}

// Hit Parts: what a shot can meet, bone by bone.
bool draw_hit_parts(void* comp) {
    auto& h = *static_cast<ecs::HitParts*>(comp);
    bool changed = false;
    if (h.suggested.empty()) ImGui::TextDisabled(h.bones.empty() ? "Needs a character model on this object." : "Not a person's skeleton: add its parts by hand.");
    else if (ImGui::Button(h.parts.empty() ? "Head, body, arms and legs" : "Start again with head, body, arms and legs")) { h.parts = h.suggested; changed = true; }
    const auto bone = [&](const char* label, std::string& name, bool may_be_none) {
        if (!ImGui::BeginCombo(label, name.empty() ? "(none)" : name.c_str())) return;
        if (may_be_none && ImGui::Selectable("(none)", name.empty())) { name.clear(); changed = true; }
        for (const auto& b : h.bones) if (ImGui::Selectable(b.c_str(), b == name)) { name = b; changed = true; }
        ImGui::EndCombo();
    };
    int gone = -1;
    for (size_t i = 0; i < h.parts.size(); ++i) {
        ecs::HitPart& p = h.parts[i];
        ImGui::PushID(static_cast<int>(i));
        char title[160];
        std::snprintf(title, sizeof(title), "%s   x%.2g###part", p.bone.empty() ? "(no bone)" : p.bone.c_str(), static_cast<double>(p.damage));
        const bool open = ImGui::TreeNode(title);
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 8.0f);
        if (ImGui::SmallButton("x")) gone = static_cast<int>(i);
        if (open) {
            bone("bone", p.bone, false);
            bone("to", p.to, true);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("With a second bone it reaches from one to the other: an upper arm from shoulder to elbow.");
            if (ImGui::DragFloat3("offset (m)", &p.offset.x, 0.005f)) changed = true;
            if (ImGui::DragFloat("radius (m)", &p.radius, 0.005f, 0.0f, 100.0f)) changed = true;
            if (ImGui::DragFloat("damage x", &p.damage, 0.05f, 0.0f, 100.0f)) changed = true;
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (gone >= 0) { h.parts.erase(h.parts.begin() + gone); changed = true; }
    if (ImGui::Button("+ Part")) { h.parts.push_back({h.bones.empty() ? std::string() : h.bones.front()}); changed = true; }
    ImGui::SameLine();
    ImGui::TextDisabled("View > Show > Colliders draws them");
    return changed;
}

// Mover: a door, a lift, a lever. One like it to begin with, then its settings.
bool draw_mover(void* comp, bool playing) {
    using ecs::Mover;
    auto& m = *static_cast<Mover*>(comp);
    bool changed = false;
    static constexpr std::pair<const char*, ecs::MoverKind> kKinds[] = {
        {"Swinging door", ecs::MoverKind::SwingDoor}, {"Sliding door", ecs::MoverKind::SlidingDoor},
        {"Automatic door", ecs::MoverKind::AutomaticDoor}, {"Lift", ecs::MoverKind::Lift},
        {"Lever", ecs::MoverKind::Lever}, {"Platform (to and fro)", ecs::MoverKind::Platform}};
    if (ImGui::BeginCombo("make it a", "...")) {
        for (const auto& [name, kind] : kKinds)
            if (ImGui::Selectable(name)) { m = ecs::mover_like(kind); changed = true; }
        ImGui::EndCombo();
    }
    if (ImGui::DragFloat3("moves (m)", &m.move.x, 0.05f)) changed = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The way from closed to open, along its own axes.\nWhere it stands in the scene is closed.");
    if (ImGui::DragFloat3("turns (deg)", &m.turn.x, 1.0f)) changed = true;
    if (m.turn != glm::vec3(0.0f)) {
        if (ImGui::DragFloat3("hinge", &m.hinge.x, 0.01f)) changed = true;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("What it turns about, in the measure of its model: -0.5 is the left edge of a cube.\n0 for a door model whose origin is at its hinges.");
    }
    if (ImGui::DragFloat("takes (s)", &m.seconds, 0.05f, 0.0f, 600.0f)) changed = true;
    static const char* const kStarts[] = {"the use key", "someone near", "someone on it", "only an event", "nothing: always moving"};
    int start = static_cast<int>(std::min<uint32_t>(m.start, 4u));
    if (ImGui::Combo("set off by", &start, kStarts, 5)) { m.start = static_cast<uint32_t>(start); changed = true; }
    if (m.start == Mover::Used || m.start == Mover::SomeoneNear)
        if (ImGui::DragFloat("reach (m)", &m.range, 0.1f, 0.0f, 1000.0f)) changed = true;
    const auto text = [&](const char* label, std::string& s, const char* hint, const char* tip) {
        char buf[96]; std::snprintf(buf, sizeof(buf), "%s", s.c_str());
        if (ImGui::InputTextWithHint(label, hint, buf, sizeof(buf))) { s = buf; changed = true; }
        if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    };
    if (m.start == Mover::Used) text("prompt", m.prompt, "Open", nullptr);
    if (ImGui::DragFloat(m.start == Mover::Always ? "waits (s)" : "goes back after (s)", &m.back_after, 0.1f, 0.0f, 3600.0f)) changed = true;
    if (m.start != Mover::Always && m.start != Mover::SomeoneNear && ImGui::IsItemHovered()) ImGui::SetTooltip("0: it stays open until it is set off again.");
    text("also set off by event", m.event, "none", "The name of a gameplay event: what a lever says, a trigger volume, a script.");
    text("says when open", m.opened_event, "nothing", "The event it sends when it is there. Another Mover can wait for it.");
    text("says when closed", m.closed_event, "nothing", nullptr);
    if (playing) ImGui::ProgressBar(m.at, ImVec2(-1.0f, 0.0f), m.open ? "open" : "closed");
    else if (ImGui::Checkbox("open at the start", &m.open)) changed = true;
    return changed;
}

// G7 · Pickup: which item + how many the interactor receives.
bool draw_pickup(void* comp) {
    auto& p = *static_cast<ecs::Pickup*>(comp);
    bool changed = false;
    char id[64]; std::snprintf(id, sizeof(id), "%s", p.item_id.c_str());
    if (ImGui::InputText("item id", id, sizeof(id))) { p.item_id = id; changed = true; }
    if (ImGui::DragInt("quantity", &p.quantity, 0.1f, 1, 999)) changed = true;
    return changed;
}

// G6 · Quest Log: read-only journal (active quests + stage/objective counts).
bool draw_quest_log(void* comp) {
    const auto& log = *static_cast<ecs::QuestLog*>(comp);
    if (log.active.empty() && log.completed.empty()) { ImGui::TextDisabled("(no quests)"); return false; }
    for (const auto& q : log.active) {
        const ecs::QuestDef* d = ecs::find_quest(q.quest_id);
        ImGui::BulletText("%s  (step %d of %d)", d ? d->name.c_str() : q.quest_id.c_str(), q.stage + 1, d ? static_cast<int>(d->steps().size()) : 0);
        if (d) {
            const auto goals = d->goals_of(q.stage);
            for (size_t i = 0; i < goals.size() && i < q.counts.size(); ++i)
                ImGui::Text("    - %s  %d/%d", goals[i]->text.c_str(), q.counts[i], goals[i]->count);
        }
    }
    for (const auto& c : log.completed) ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.5f, 1), "  [done] %s", c.c_str());
    return false;
}
// G8 · Faction: which faction this entity belongs to.
bool draw_faction(void* comp) {
    const bool changed = definition_combo("faction", "faction", static_cast<ecs::Faction*>(comp)->faction, project_names());
    ImGui::SetItemTooltip("Who is a friend and who an enemy then comes from the faction's file, and for the player from the reputation.");
    return changed;
}
// G8 · Aggro: whom it is angry with.
bool draw_aggro(void* comp) {
    auto& a = *static_cast<ecs::Aggro*>(comp);
    bool changed = field::Number("forgets beyond (m)", &a.leash, 0.0f, 10000.0f, "%.0f");
    if (field::Number("calms by, a second", &a.calms, 0.0f, 10000.0f, "%.1f")) changed = true;
    ImGui::SetItemTooltip("Each point of damage is a point of anger. 0: it never forgets.");
    if (!a.table.empty()) ImGui::TextDisabled("angry with %d", static_cast<int>(a.table.size()));
    return changed;
}
// G8 · Spawner: what/how-many/how-often + live count.
bool draw_spawner(void* comp) {
    auto& s = *static_cast<ecs::Spawner*>(comp);
    bool changed = false;
    char id[256]; std::snprintf(id, sizeof(id), "%s", s.spawn_id.c_str());
    if (ImGui::InputTextWithHint("prefab", "assets/prefabs/wolf.prefab", id, sizeof(id))) { s.spawn_id = id; changed = true; }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(AssetBrowserPanel::kPayloadPrefab))
            if (const char* path = static_cast<const char*>(pl->Data); path && path[0]) { s.spawn_id = path; changed = true; }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("What it places. Drop a prefab from the Asset Browser here.\nAny other name is only sent as the event spawn.request, for a script of the game.");
    if (ImGui::DragInt("max alive", &s.max_alive, 0.1f, 0, 999)) changed = true;
    if (ImGui::DragFloat("interval (s)", &s.interval, 0.1f, 0.0f, 0.0f)) changed = true;
    if (ImGui::DragFloat("radius", &s.radius, 0.1f, 0.0f, 0.0f)) changed = true;
    ImGui::TextDisabled("alive: %d", s.alive);
    return changed;
}
// G9 · World Flags: key -> int store (chests opened, bosses killed, …).
bool draw_world_flags(void* comp) {
    auto& wf = *static_cast<ecs::WorldFlags*>(comp);
    bool changed = false;
    int remove = -1;
    for (size_t i = 0; i < wf.flags.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        char k[64]; std::snprintf(k, sizeof(k), "%s", wf.flags[i].first.c_str());
        ImGui::SetNextItemWidth(160);
        if (ImGui::InputText("key", k, sizeof(k))) { wf.flags[i].first = k; changed = true; }
        ImGui::SameLine(); ImGui::SetNextItemWidth(80);
        if (ImGui::DragInt("val", &wf.flags[i].second)) changed = true;
        ImGui::SameLine(); if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) { wf.flags.erase(wf.flags.begin() + remove); changed = true; }
    if (ImGui::SmallButton("Add flag")) { wf.flags.push_back({"flag", 1}); changed = true; }
    return changed;
}

// G12 · Weapon: equipped weapon + ammo, with a picker from the weapon registry.
bool draw_weapon(void* comp) {
    auto& ws = *static_cast<ecs::WeaponState*>(comp);
    bool changed = false;
    const ecs::WeaponDef* cur = ecs::find_weapon(ws.weapon_id);
    if (ImGui::BeginCombo("weapon", cur ? cur->name.c_str() : ws.weapon_id.c_str())) {
        for (const auto& d : ecs::weapon_registry())
            if (ImGui::Selectable(d.name.c_str(), d.id == ws.weapon_id)) {
                ws.weapon_id = d.id; ws.ammo_in_mag = d.mag_size; changed = true;
            }
        ImGui::EndCombo();
    }
    if (ImGui::DragInt("ammo in mag", &ws.ammo_in_mag, 0.2f, 0, 999)) changed = true;
    if (ImGui::DragInt("reserve", &ws.reserve, 0.2f, 0, 9999)) changed = true;
    if (cur) ImGui::TextDisabled("%.0f dmg %s  |  %.0f rpm  |  mag %d%s",
                                 cur->damage, cur->damage_type.c_str(), cur->rpm, cur->mag_size,
                                 cur->projectile_speed > 0 ? "  (projectile)" : "  (hitscan)");
    if (ws.reloading > 0.0f) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "reloading %.1fs", ws.reloading);
    else if (ws.cooldown > 0.0f) ImGui::TextDisabled("cooldown %.2fs", ws.cooldown);
    return changed;
}

// Weapon Loadout: how many guns can be carried, and the gun in each slot.
bool draw_weapon_loadout(void* comp) {
    auto& l = *static_cast<ecs::WeaponLoadout*>(comp);
    bool changed = false;
    if (ImGui::DragInt("weapon slots", &l.max_slots, 0.05f, 0, 9)) {
        l.max_slots = std::max(0, l.max_slots);
        if (l.max_slots > 0 && static_cast<int>(l.slots.size()) < l.max_slots) l.slots.resize(static_cast<size_t>(l.max_slots));
        changed = true;
    }
    ImGui::TextDisabled(l.max_slots > 0 ? "guns beyond these go into the bag" : "0: any number of guns");
    for (size_t i = 0; i < l.slots.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        auto& s = l.slots[i];
        const ecs::WeaponDef* cur = ecs::find_weapon(s.weapon_id);
        char label[32];
        std::snprintf(label, sizeof label, "slot %d%s", static_cast<int>(i) + 1, static_cast<int>(i) == l.current ? " (in hand)" : "");
        if (ImGui::BeginCombo(label, cur ? cur->name.c_str() : (s.weapon_id.empty() ? "(empty)" : s.weapon_id.c_str()))) {
            if (ImGui::Selectable("(empty)", s.weapon_id.empty())) { s = ecs::LoadoutSlot{}; changed = true; }
            for (const auto& d : ecs::weapon_registry())
                if (ImGui::Selectable(d.name.c_str(), d.id == s.weapon_id)) { s.weapon_id = d.id; s.ammo_in_mag = d.mag_size; changed = true; }
            ImGui::EndCombo();
        }
        ImGui::PopID();
    }
    if (l.max_slots <= 0 && ImGui::SmallButton("+ slot")) { l.slots.push_back({}); changed = true; }
    return changed;
}

// Movement (C4): how the player moves in Play, grouped by move. Each move
// that a game may not want can be turned off.
bool draw_movement(void* comp) {
    auto& s = static_cast<ecs::Movement*>(comp)->settings;
    bool changed = false;
    auto f = [&](const char* label, float* v, float speed, float lo, float hi, const char* fmt = "%.2f") {
        if (ImGui::DragFloat(label, v, speed, lo, hi, fmt)) changed = true;
    };
    auto b = [&](const char* label, bool* v) { if (ImGui::Checkbox(label, v)) changed = true; };
    if (ImGui::TreeNodeEx("Ground##mv", ImGuiTreeNodeFlags_DefaultOpen)) {
        f("walk speed", &s.walk_speed, 0.05f, 0.0f, 50.0f);
        f("sprint speed", &s.sprint_speed, 0.05f, 0.0f, 50.0f);
        f("crouch speed", &s.crouch_speed, 0.05f, 0.0f, 50.0f);
        f("acceleration", &s.accel, 0.5f, 0.0f, 500.0f, "%.0f");
        f("deceleration", &s.decel, 0.5f, 0.0f, 500.0f, "%.0f");
        f("air steering", &s.air_accel, 0.25f, 0.0f, 200.0f, "%.1f");
        f("crouch height", &s.crouch_height, 0.01f, 0.3f, 1.0f);
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("Jump##mv", ImGuiTreeNodeFlags_DefaultOpen)) {
        f("jump height", &s.jump_height, 0.01f, 0.0f, 20.0f);
        f("gravity", &s.gravity, 0.1f, 0.1f, 100.0f, "%.1f");
        if (ImGui::DragInt("air jumps", &s.air_jumps, 0.05f, 0, 5)) changed = true;
        ImGui::SetItemTooltip("1 = double jump");
        f("coyote time", &s.coyote_time, 0.005f, 0.0f, 1.0f, "%.3f s");
        f("jump buffer", &s.jump_buffer, 0.005f, 0.0f, 1.0f, "%.3f s");
        f("max fall speed", &s.max_fall_speed, 0.5f, 1.0f, 200.0f, "%.0f");
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Slide##mv")) {
        b("slide (crouch while running)", &s.slide);
        f("min speed", &s.slide_min_speed, 0.05f, 0.0f, 50.0f);
        f("boost", &s.slide_boost, 0.05f, 0.0f, 50.0f);
        f("friction", &s.slide_friction, 0.05f, 0.0f, 100.0f);
        f("max time (flat)", &s.slide_max_time, 0.01f, 0.0f, 10.0f, "%.2f s");
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Dash##mv")) {
        b("dash (V)", &s.dash);
        b("in the air (once per jump)", &s.dash_in_air);
        f("speed##dash", &s.dash_speed, 0.1f, 0.0f, 100.0f, "%.1f");
        f("time##dash", &s.dash_time, 0.005f, 0.0f, 2.0f, "%.3f s");
        f("cooldown##dash", &s.dash_cooldown, 0.01f, 0.0f, 30.0f, "%.2f s");
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Mantle##mv")) {
        b("mantle onto ledges", &s.mantle);
        f("lowest ledge", &s.mantle_min, 0.01f, 0.1f, 5.0f, "%.2f m");
        f("highest ledge", &s.mantle_max, 0.01f, 0.1f, 5.0f, "%.2f m");
        f("reach", &s.mantle_reach, 0.01f, 0.1f, 3.0f, "%.2f m");
        f("time##mantle", &s.mantle_time, 0.01f, 0.05f, 3.0f, "%.2f s");
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Glide##mv")) {
        b("glide (hold jump while falling)", &s.glide);
        f("fall speed##glide", &s.glide_fall_speed, 0.05f, 0.0f, 50.0f);
        f("speed##glide", &s.glide_speed, 0.05f, 0.0f, 100.0f);
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Wall run##mv")) {
        b("wall run (sprint-jump along a wall)", &s.wall_run);
        f("min speed##wr", &s.wall_run_min_speed, 0.05f, 0.0f, 50.0f);
        f("time##wr", &s.wall_run_time, 0.01f, 0.0f, 10.0f, "%.2f s");
        f("gravity share", &s.wall_run_gravity, 0.005f, 0.0f, 1.0f);
        f("jump-off speed", &s.wall_jump_speed, 0.05f, 0.0f, 50.0f);
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Climb and swim##mv")) {
        b("climb surfaces tagged surface.climbable", &s.climb);
        f("climb speed", &s.climb_speed, 0.05f, 0.0f, 20.0f);
        f("swim speed", &s.swim_speed, 0.05f, 0.0f, 20.0f);
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Stamina##mv")) {
        f("stamina (0 = unlimited)", &s.stamina, 1.0f, 0.0f, 10000.0f, "%.0f");
        f("sprint cost /s", &s.sprint_cost, 0.25f, 0.0f, 1000.0f, "%.1f");
        f("dash cost", &s.dash_cost, 0.25f, 0.0f, 1000.0f, "%.1f");
        f("regen /s", &s.stamina_regen, 0.25f, 0.0f, 1000.0f, "%.1f");
        f("regen delay", &s.stamina_delay, 0.01f, 0.0f, 10.0f, "%.2f s");
        ImGui::TreePop();
    }
    if (s.mantle_max < s.mantle_min) { s.mantle_max = s.mantle_min; changed = true; }
    return changed;
}

// Ability Bar (C5): which ability is on which key (1..8) in Play.
bool draw_ability_bar(void* comp) {
    auto& b = *static_cast<ecs::AbilityBar*>(comp);
    bool changed = false;
    int remove = -1;
    for (size_t i = 0; i < b.slots.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const ecs::AbilityDef* d = ecs::find_ability_def(b.slots[i]);
        char label[16];
        std::snprintf(label, sizeof label, "key %d", static_cast<int>(i) + 1);
        if (ImGui::BeginCombo(label, d ? d->name.c_str() : (b.slots[i].empty() ? "(empty)" : b.slots[i].c_str()))) {
            for (const auto& a : ecs::ability_def_registry())
                if (ImGui::Selectable(a.name.c_str(), a.id == b.slots[i])) { b.slots[i] = a.id; changed = true; }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        if (i < b.cooldown.size() && b.cooldown[i] > 0.0f) {
            ImGui::SameLine();
            if (ecs::ability_charges(d) > 1)
                ImGui::TextDisabled("%d of %d, %.1fs", ecs::ability_charges_left(b, static_cast<int>(i)), ecs::ability_charges(d), b.cooldown[i]);
            else ImGui::TextDisabled("%.1fs", b.cooldown[i]);
        }
        ImGui::PopID();
    }
    if (remove >= 0) { b.slots.erase(b.slots.begin() + remove); changed = true; }
    if (b.slots.size() < 8 && ImGui::SmallButton("Add slot")) {
        b.slots.push_back(ecs::ability_def_registry().empty() ? std::string() : ecs::ability_def_registry().front().id);
        changed = true;
    }
    if (ecs::ability_def_registry().empty())
        ImGui::TextDisabled("No abilities yet: the Asset Browser's New > Gameplay makes one.");
    return changed;
}

// Something the project defines (an item, a perk), by name. What it does not define any more
// stays as it is, in orange.
template <typename Def, typename Skip>
bool pick(const char* label, const std::vector<Def>& all, std::string& id, Skip skip) {
    const auto it = std::find_if(all.begin(), all.end(), [&](const Def& d) { return d.id == id; });
    const bool known = it != all.end();
    bool changed = false;
    if (!known) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.6f, 0.3f, 1));
    const bool open = ImGui::BeginCombo(label, id.empty() ? "(choose)" : known ? it->name.c_str() : id.c_str());
    if (!known) ImGui::PopStyleColor();
    if (open) {
        for (const Def& d : all) {
            if (skip(d.id)) continue;
            ImGui::PushID(d.id.c_str());
            if (ImGui::Selectable(d.name.empty() ? d.id.c_str() : d.name.c_str(), d.id == id)) { id = d.id; changed = true; }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (!known && !id.empty()) ImGui::SetItemTooltip("Nothing in the project's assets/gameplay is called \"%s\".", id.c_str());
    return changed;
}

// Mortal: which attribute is its life, and what happens when that is used up.
bool draw_mortal(ecs::World& w, ecs::Entity e, void* comp) {
    auto& m = *static_cast<ecs::Mortal*>(comp);
    bool changed = false;
    ecs::AttributeSet* attrs = w.try_get<ecs::AttributeSet>(e);
    if (ImGui::BeginCombo("life", m.health.c_str())) {
        if (attrs)
            for (const auto& a : attrs->attributes)
                if (ImGui::Selectable(a.name.c_str(), a.name == m.health)) { m.health = a.name; changed = true; }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("The attribute that is its life. At 0 it dies.");
    if (!attrs || !attrs->find(m.health))
        ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "It cannot die: no attribute \"%s\" in its Attributes.", m.health.c_str());
    if (ImGui::Checkbox("comes back", &m.respawns)) changed = true;
    ImGui::SetItemTooltip("On: alive again after a moment, with full health, as the player is.\n"
                          "Off: its body is taken away.");
    if (!m.respawns) {
        if (ImGui::DragFloat("body stays", &m.corpse_time, 0.05f, 0.0f, 3600.0f, "%.1f s", ImGuiSliderFlags_AlwaysClamp)) changed = true;
    }
    if (m.dead) ImGui::TextDisabled("dead for %.1f s", m.dead_time);

    ImGui::SeparatorText("What it drops");
    if (definition_combo("loot table", "loot", m.table, project_names(), "(the list below)")) changed = true;
    ImGui::SetItemTooltip("A loot table of the project (assets/gameplay/loot). A list of its own counts instead.");
    int remove = -1;
    for (size_t i = 0; i < m.loot.size(); ++i) {
        ecs::DropEntry& d = m.loot[i];
        ImGui::PushID(static_cast<int>(i));
        if (pick("item", ecs::item_registry(), d.item_id, [](const std::string&) { return false; })) changed = true;
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        if (ImGui::DragIntRange2("how many", &d.min_qty, &d.max_qty, 0.05f, 1, 9999, "%d", "to %d", ImGuiSliderFlags_AlwaysClamp)) changed = true;
        if (ImGui::DragFloat("weight", &d.weight, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) changed = true;
        ImGui::SetItemTooltip("Each roll picks one line of this list. Twice the weight, picked twice as often.");
        float percent = d.chance * 100.0f;
        if (schizo::editor::field::Number("chance", &percent, 0.0f, 100.0f, "%.0f %%")) { d.chance = percent / 100.0f; changed = true; }
        ImGui::SetItemTooltip("When this line is picked: how often there is something in it.");
        ImGui::Separator();
        ImGui::PopID();
    }
    if (remove >= 0) { m.loot.erase(m.loot.begin() + remove); changed = true; }
    if (ImGui::SmallButton("Add item")) {
        ecs::DropEntry d;
        if (!ecs::item_registry().empty()) d.item_id = ecs::item_registry().front().id;
        m.loot.push_back(std::move(d));
        changed = true;
    }
    if (!m.loot.empty() && ImGui::DragInt("rolls", &m.loot_rolls, 0.05f, 0, 100, "%d", ImGuiSliderFlags_AlwaysClamp)) changed = true;
    return changed;
}

// Perks: the lasting rules it has from the start (gameplay_perks.h).
bool draw_perks(void* comp) {
    auto& p = *static_cast<ecs::Perks*>(comp);
    const auto& all = ecs::perk_def_registry();
    const auto carried = [&](const std::string& id) { return std::find(p.ids.begin(), p.ids.end(), id) != p.ids.end(); };
    bool changed = false;
    int remove = -1;
    for (size_t i = 0; i < p.ids.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        if (pick("##perk", all, p.ids[i], [&](const std::string& id) { return id != p.ids[i] && carried(id); })) changed = true;
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        if (const ecs::PerkDef* d = ecs::find_perk_def(p.ids[i]); d && !d->about.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", d->about.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
    }
    if (remove >= 0) { p.ids.erase(p.ids.begin() + remove); changed = true; }
    const auto next = std::find_if(all.begin(), all.end(), [&](const ecs::PerkDef& d) { return !carried(d.id); });
    ImGui::BeginDisabled(next == all.end());
    if (ImGui::SmallButton("Add perk")) { p.ids.push_back(next->id); changed = true; }
    ImGui::EndDisabled();
    if (all.empty()) ImGui::TextDisabled("No perks yet: the Asset Browser's New > Gameplay makes one.");
    return changed;
}

// Joint (PHY-2): what holds two objects together.
bool draw_joint(void* comp, EcsSceneBridge& bridge, const schizo::scene::Entity& own, bool playing) {
    using ecs::ObjectJoint;
    auto& j = *static_cast<ObjectJoint*>(comp);
    bool changed = false;
    const auto f = [&](const char* label, float* v, float speed, float lo, float hi, const char* fmt, const char* tip = nullptr) {
        if (ImGui::DragFloat(label, v, speed, lo, hi, fmt)) changed = true;
        if (tip) ImGui::SetItemTooltip("%s", tip);
    };
    static const char* const kKinds[] = {"fixed", "hinge", "slider", "spring", "ball"};
    int kind = static_cast<int>(std::min<uint32_t>(j.kind, 4u));
    if (ImGui::Combo("joint", &kind, kKinds, 5)) {
        // What is usual for it, as long as nobody has chosen something else.
        if (kind == ObjectJoint::Slider && j.least == -90.0f && j.most == 90.0f) { j.least = 0.0f; j.most = 1.0f; }
        if (kind == ObjectJoint::Hinge && j.least == 0.0f && j.most == 1.0f) { j.least = -90.0f; j.most = 90.0f; }
        j.kind = static_cast<uint32_t>(kind);
        changed = true;
    }

    // The other one: dropped here from the Hierarchy, or by its name.
    const auto scene = bridge.scene();
    const auto set = [&](const std::shared_ptr<schizo::scene::Entity>& e) {
        j.other = e ? e->EnsurePermanentId() : 0;
        j.other_name = e ? e->GetName() : std::string();
        changed = true;
    };
    const auto other = scene ? joint_partner(j, *scene, own) : nullptr;
    char name[128];
    std::snprintf(name, sizeof name, "%s", other ? other->GetName().c_str() : j.other_name.c_str());
    if (ImGui::InputTextWithHint("joined to", "the world", name, sizeof name, ImGuiInputTextFlags_EnterReturnsTrue) || ImGui::IsItemDeactivatedAfterEdit()) {
        auto e = scene && name[0] ? scene->GetEntityByName(name) : nullptr;
        set(e.get() == &own ? nullptr : e);
        if (!e) j.other_name = name;
    }
    ImGui::SetItemTooltip("Drag an object here from the Hierarchy, or type its name. Empty: the world, where it stands.");
    if (ImGui::BeginDragDropTarget()) {
        if (const auto* p = ImGui::AcceptDragDropPayload("ENTITY_NODE"); p && scene)
            if (const auto e = scene->GetEntityById(*static_cast<const uint32_t*>(p->Data)); e && e.get() != &own) set(e);
        ImGui::EndDragDropTarget();
    }
    if (!other && !j.other_name.empty()) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "No such object in this scene.");
    const auto body = own.GetComponent<schizo::scene::ColliderComponent>();
    const auto its = other ? std::as_const(*other).GetComponent<schizo::scene::ColliderComponent>() : nullptr;
    if (!body || (other && !its)) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Both objects need a Collider.");
    else if (!body->IsSimulated() && !(its && its->IsSimulated())) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Make the Collider dynamic, or nothing moves.");

    if (ImGui::DragFloat3("point", &j.point.x, 0.01f)) changed = true;
    ImGui::SetItemTooltip("Where on this object, in its own measure: 0.5, 0, 0 is the middle of a cube's side.\nView > Show > Colliders draws it.");
    if (j.kind == ObjectJoint::Hinge || j.kind == ObjectJoint::Slider) {
        const bool turns = j.kind == ObjectJoint::Hinge;
        int axis = j.axis == glm::vec3(1, 0, 0) ? 0 : j.axis == glm::vec3(0, 1, 0) ? 1 : j.axis == glm::vec3(0, 0, 1) ? 2 : 3;
        if (ImGui::Combo(turns ? "turns about" : "goes along", &axis, "its X\0its Y\0its Z\0another\0")) {
            j.axis = axis == 0 ? glm::vec3(1, 0, 0) : axis == 1 ? glm::vec3(0, 1, 0) : axis == 2 ? glm::vec3(0, 0, 1) : glm::normalize(glm::vec3(1, 1, 0));
            changed = true;
        }
        if (axis == 3 && ImGui::DragFloat3("axis", &j.axis.x, 0.01f)) changed = true;
        if (ImGui::Checkbox("limits", &j.limited)) changed = true;
        if (j.limited) {
            f("from", &j.least, turns ? 1.0f : 0.02f, turns ? -180.0f : -1000.0f, 0.0f, turns ? "%.0f deg" : "%.2f m", "Measured from how it stands at the start.");
            f("to", &j.most, turns ? 1.0f : 0.02f, 0.0f, turns ? 180.0f : 1000.0f, turns ? "%.0f deg" : "%.2f m");
        }
        f("motor", &j.motor_force, 1.0f, 0.0f, 1.0e7f, j.motor_force > 0.0f ? (turns ? "%.0f Nm" : "%.0f N") : "none", "How strong it is. None: only what pushes it moves it.");
        if (j.motor_force > 0.0f) f("speed", &j.motor_speed, turns ? 1.0f : 0.02f, -36000.0f, 36000.0f, turns ? "%.0f deg/s" : "%.2f m/s");
        f("friction", &j.brake, 0.1f, 0.0f, 1.0e6f, turns ? "%.1f Nm" : "%.1f N", "What slows it where no motor drives it.");
    }
    if (j.kind == ObjectJoint::Spring) {
        if (ImGui::DragFloat3(other || !j.other_name.empty() ? "point on the other" : "place in the world", &j.other_point.x, 0.01f)) changed = true;
        f("length", &j.length, 0.01f, 0.0f, 10000.0f, j.length > 0.0f ? "%.2f m" : "as it is");
        f("swings", &j.swings, 0.05f, 0.0f, 60.0f, j.swings > 0.0f ? "%.1f a second" : "a rod", "More is stiffer.");
        f("damping", &j.damping, 0.01f, 0.0f, 10.0f, "%.2f", "0: swings on for ever. 1: comes to rest at once.");
    }
    f("breaks at", &j.holds, 10.0f, 0.0f, 1.0e8f, j.holds > 0.0f ? "%.0f N" : "never", "An object of 100 kg at rest pulls with 981 N. Event: joint.break.");
    if (ImGui::Checkbox("the two collide", &j.collide)) changed = true;
    if (playing) {
        if (j.broken) ImGui::TextDisabled("broken");
        else ImGui::TextDisabled("now: %.2f %s, %.0f N", j.at, j.kind == ObjectJoint::Hinge ? "deg" : "m", j.force);
    }
    return changed;
}

// Camera Area (GAM-8): while the player is in this box, another camera has the picture.
bool draw_camera_area(void* comp) {
    using ecs::CameraArea;
    auto& a = *static_cast<CameraArea*>(comp);
    bool changed = false;
    const auto f = [&](const char* label, float* v, float speed, float lo, float hi, const char* fmt) {
        if (ImGui::DragFloat(label, v, speed, lo, hi, fmt)) changed = true;
    };
    static const char* const kKinds[] = {"fixed", "from above", "from the side", "on a rail"};
    int kind = static_cast<int>(std::min<uint32_t>(a.kind, 3u));
    if (ImGui::Combo("camera", &kind, kKinds, 4)) {
        a.kind = static_cast<uint32_t>(kind);
        // What is usual for it, as long as nobody has chosen something else.
        if (a.kind == CameraArea::Side && a.pitch == 55.0f) a.pitch = 8.0f;
        if (a.kind == CameraArea::Above && a.pitch == 8.0f) a.pitch = 55.0f;
        changed = true;
    }
    if (ImGui::DragFloat3("area (m)", &a.size.x, 0.1f, 0.1f, 100000.0f)) changed = true;
    ImGui::SetItemTooltip("A box round this object, along its axes. The player in it has this camera.");
    if (a.kind == CameraArea::Fixed || a.kind == CameraArea::Rail) {
        char buf[128];
        std::snprintf(buf, sizeof buf, "%s", a.object.c_str());
        const bool rail = a.kind == CameraArea::Rail;
        if (ImGui::InputTextWithHint(rail ? "points below" : "stands at", rail ? "this object" : "its first child", buf, sizeof buf)) { a.object = buf; changed = true; }
        ImGui::SetItemTooltip(rail ? "The name of the object whose children are the points of the curve, in their order.\nEmpty: the children of this one."
                                   : "The name of the object the camera stands at and looks like (-Z ahead).\nA Camera component on it gives its field of view. Empty: the first child of this one.");
        if (ImGui::Checkbox("turns after the player", &a.follows)) changed = true;
        if (rail) { f("ahead", &a.ahead, 0.1f, -1000.0f, 1000.0f, "%.1f m"); ImGui::SetItemTooltip("So far along the curve in front of the player; negative: behind."); }
    } else {
        f("distance", &a.distance, 0.1f, 0.5f, 1000.0f, "%.1f m");
        f("down", &a.pitch, 0.5f, -89.0f, 90.0f, "%.0f deg");
        ImGui::SetItemTooltip("90: straight down. 35 with 'turned' at 45 and a narrow field of view: an isometric game.");
        f("turned", &a.yaw, 1.0f, -360.0f, 360.0f, "%.0f deg");
        if (ImGui::Checkbox("in front of walls", &a.walls)) changed = true;
    }
    f("looks above", &a.height, 0.02f, -20.0f, 20.0f, "%.2f m");
    f("lags behind", &a.lag, 0.01f, 0.0f, 5.0f, "%.2f s");
    f("field of view", &a.fov, 0.5f, 0.0f, 150.0f, a.fov > 0.0f ? "%.0f deg" : "as it is");
    f("change takes", &a.blend, 0.05f, 0.0f, 30.0f, a.blend > 0.0f ? "%.2f s" : "a cut");
    if (ImGui::DragInt("priority", &a.priority, 0.1f)) changed = true;
    ImGui::SetItemTooltip("Where two areas overlap: the higher one.");
    return changed;
}

// Camera Rig (C4): a third-person camera for the player.
bool draw_camera_rig(void* comp) {
    auto& r = *static_cast<ecs::CameraRig*>(comp);
    bool changed = false;
    auto f = [&](const char* label, float* v, float speed, float lo, float hi, const char* fmt = "%.2f") {
        if (ImGui::DragFloat(label, v, speed, lo, hi, fmt)) changed = true;
    };
    if (ImGui::Checkbox("third person", &r.third_person)) changed = true;
    ImGui::SetItemTooltip("Off: the player's camera is used as placed (first person).");
    f("distance", &r.distance, 0.02f, 0.0f, 50.0f, "%.2f m");
    f("pivot height", &r.height, 0.01f, -5.0f, 5.0f, "%.2f m");
    ImGui::SetItemTooltip("Above the middle of the player's capsule.");
    f("shoulder", &r.shoulder, 0.01f, -5.0f, 5.0f, "%.2f m");
    ImGui::SetItemTooltip("To the right; negative is the left shoulder.");
    f("aim distance", &r.aim_distance, 0.02f, 0.0f, 50.0f, "%.2f m");
    f("aim shoulder", &r.aim_shoulder, 0.01f, -5.0f, 5.0f, "%.2f m");
    f("aim time", &r.aim_time, 0.005f, 0.0f, 2.0f, "%.3f s");
    f("wall clearance", &r.collision_radius, 0.01f, 0.0f, 2.0f, "%.2f m");
    f("closest", &r.min_distance, 0.01f, 0.0f, 10.0f, "%.2f m");
    f("return speed", &r.return_speed, 0.05f, 0.1f, 100.0f, "%.1f m/s");
    if (ImGui::Checkbox("orbit", &r.orbit)) changed = true;
    ImGui::SetItemTooltip("The mouse turns the camera round the player, not the player; the player turns toward\n"
                          "where it goes (locked on: toward its target). A held weapon or a tag can ask for it too.");
    if (r.orbit) f("turn rate", &r.turn_rate, 5.0f, 30.0f, 3600.0f, "%.0f deg/s");
    return changed;
}

// Melee Fighter (0.9.1): moves from a moveset (gameplay_melee.h).
bool draw_melee_fighter(void* comp) {
    auto& m = *static_cast<ecs::MeleeFighter*>(comp);
    bool changed = false;
    auto text = [&](const char* label, std::string& s) {
        char buf[128];
        std::snprintf(buf, sizeof buf, "%s", s.c_str());
        if (ImGui::InputText(label, buf, sizeof buf)) { s = buf; changed = true; }
    };
    const ecs::WeaponDef* wd = m.weapon.empty() ? nullptr : ecs::find_weapon(m.weapon);
    if (ImGui::BeginCombo("weapon", wd ? wd->name.c_str() : (m.weapon.empty() ? "(none: its own moveset)" : m.weapon.c_str()))) {
        if (ImGui::Selectable("(none: its own moveset)", m.weapon.empty())) { m.weapon.clear(); changed = true; }
        for (const auto& d : ecs::weapon_registry())
            if (!d.moveset.empty() && ImGui::Selectable(d.name.c_str(), d.id == m.weapon)) { m.weapon = d.id; changed = true; }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("A weapon with a moveset (an NPC's): its moves, damage and blade. The player's\n"
                          "comes from the weapon in its hand instead.");
    if (!wd) {
        text("moveset", m.moveset);
        if (!m.moveset.empty() && !ecs::find_moveset(m.moveset)) ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "no moveset '%s' in the project's assets/gameplay", m.moveset.c_str());
        if (ImGui::DragFloat("damage", &m.damage, 0.5f, 0.0f, 100000.0f, "%.1f")) changed = true;
        text("damage type", m.damage_type);
    }
    if (ImGui::DragFloat("blade radius", &m.blade_radius, 0.005f, 0.0f, 2.0f, "%.3f m")) changed = true;
    ImGui::SeparatorText("as an NPC");
    if (schizo::editor::field::Number("aggression", &m.aggression, 0.0f, 1.0f, "%.2f")) changed = true;
    ImGui::SetItemTooltip("How soon it attacks once in reach, and how long its combos run.");
    if (schizo::editor::field::Number("defense", &m.defense, 0.0f, 1.0f, "%.2f")) changed = true;
    ImGui::SetItemTooltip("How often it guards or dodges a swing it sees coming.");
    if (const ecs::MovesetDef* ms = ecs::find_moveset(wd ? wd->moveset : m.moveset))
        ImGui::TextDisabled("%s: %d moves%s", ms->name.empty() ? ms->id.c_str() : ms->name.c_str(), static_cast<int>(ms->moves.size()),
                            m.act == ecs::MeleeFighter::Act::Move ? " (in a move)" : "");
    return changed;
}

// Move Animation (C4): the clip of the player's rigged model for each move.
bool draw_move_animation(void* comp) {
    auto& a = *static_cast<ecs::MoveAnimation*>(comp);
    bool changed = false;
    ImGui::TextDisabled("Clip numbers of the rigged model; -1 = its own idle / move clip.");
    auto c = [&](const char* label, int* v) { if (ImGui::DragInt(label, v, 0.05f, -1, 255)) changed = true; };
    c("sprint", &a.sprint);
    c("crouch", &a.crouch);
    c("crouch walk", &a.crouch_move);
    c("jump / fall", &a.air);
    c("slide", &a.slide);
    c("dash", &a.dash);
    c("mantle", &a.mantle);
    c("glide", &a.glide);
    c("wall run", &a.wall_run);
    c("climb", &a.climb);
    c("swim", &a.swim);
    return changed;
}

// GAM-7 · the map, its markers, what the player is told.
bool draw_picture_path(const char* label, std::string& path, const char* tip) {
    char b[260]; std::snprintf(b, sizeof b, "%s", path.c_str());
    const bool changed = ImGui::InputText(label, b, sizeof b);
    if (changed) path = b;
    ImGui::SetItemTooltip("%s", tip);
    return changed;
}
bool draw_world_map(void* comp) {
    auto& m = *static_cast<ecs::WorldMap*>(comp);
    bool changed = draw_picture_path("picture", m.picture, "A picture of the project, north up: assets/map.png. Empty: drawn from what stands in the scene.");
    if (field::Number("width (m)", &m.width, 0.0f, 100000.0f, "%.0f")) changed = true;
    ImGui::SetItemTooltip("Metres the map covers from west to east, this object in its middle. 0: the whole scene.");
    if (field::Number("depth (m)", &m.depth, 0.0f, 100000.0f, "%.0f")) changed = true;
    if (field::Number("drawn from (m)", &m.from_height, 0.0f, 5000.0f, "%.1f")) changed = true;
    ImGui::SetItemTooltip("Under a roof: how far above this object the map looks down from. 0: from above everything.");
    if (ImGui::Checkbox("minimap", &m.minimap)) changed = true;
    if (field::Number("minimap range (m)", &m.range, 1.0f, 100000.0f, "%.0f")) changed = true;
    ImGui::SetItemTooltip("From the middle of the minimap to its edge.");
    return changed;
}
bool draw_map_marker(void* comp) {
    auto& m = *static_cast<ecs::MapMarker*>(comp);
    char name[128]; std::snprintf(name, sizeof name, "%s", m.name.c_str());
    bool changed = ImGui::InputText("name", name, sizeof name);
    if (changed) m.name = name;
    if (draw_picture_path("icon", m.icon, "A picture of the project: assets/icons/mill.png. Empty: a dot in this colour.")) changed = true;
    float c[3] = {m.r, m.g, m.b};
    if (ImGui::ColorEdit3("color", c)) { m.r = c[0]; m.g = c[1]; m.b = c[2]; changed = true; }
    if (ImGui::Checkbox("on the edge when far away", &m.at_edge)) changed = true;
    if (field::Number("only within (m)", &m.within, 0.0f, 100000.0f, "%.0f")) changed = true;
    ImGui::SetItemTooltip("On the map only when the player is this near. 0: always.");
    return changed;
}
bool draw_game_hud(void* comp) {
    auto& h = *static_cast<ecs::GameHud*>(comp);
    bool changed = ImGui::Combo("damage numbers", &h.damage_numbers, "none\0the player's own hits\0everybody's\0");
    if (ImGui::Checkbox("notices", &h.notices)) changed = true;
    ImGui::SetItemTooltip("At the side of the view: what came into the bag, a new level, Show Notice.");
    if (ImGui::Checkbox("compare items", &h.compare)) changed = true;
    ImGui::SetItemTooltip("The card of an item says what changes when it takes the place of what is worn.");
    return changed;
}

// G13 · Vehicle: which one it is, and how it goes now.
bool draw_vehicle(void* comp) {
    auto& v = *static_cast<ecs::Vehicle*>(comp);
    bool changed = definition_combo("vehicle", "vehicle", v.vehicle_id, project_names());
    ImGui::SetItemTooltip("How it drives is said by its file (assets/gameplay/vehicles). Its front is its blue arrow. It needs a collider.");
    if (v.speed != 0.0f) ImGui::TextDisabled("%.0f km/h, boost %.0f", v.speed * 3.6f, v.boost);
    return changed;
}
// G13 · Race Progress: where somebody is in a race. The game keeps it.
bool draw_race_progress(void* comp) {
    const auto& p = *static_cast<ecs::RaceProgress*>(comp);
    const ecs::RaceTrack* t = ecs::find_track(p.track_id);
    if (!t) ImGui::TextDisabled("in no race");
    else ImGui::Text("%s: lap %d of %d, %.1f s%s", t->name.empty() ? t->id.c_str() : t->name.c_str(), std::min(p.lap + 1, t->laps), t->laps, p.time, p.finished ? ", finished" : "");
    for (const auto& r : p.records) ImGui::TextDisabled("%s: best lap %.2f s, best race %.2f s", r.track.c_str(), r.lap, r.whole);
    return false;
}
bool draw_race_gate(void* comp) {
    auto& g = *static_cast<ecs::RaceGate*>(comp);
    bool changed = definition_combo("track", "race_track", g.track, project_names());
    if (field::Number("number", &g.number, 1, 10000)) changed = true;
    ImGui::SetItemTooltip("The order they are driven through. Number 1 is start and finish: who drives through it begins the race.");
    if (field::Number("radius (m)", &g.radius, 0.5f, 1000.0f, "%.1f")) changed = true;
    return changed;
}

// G14 · building components (Extractor / Machine / Generator / Conveyor).
bool draw_extractor(void* comp) {
    auto& x = *static_cast<ecs::Extractor*>(comp);
    bool changed = definition_combo("digs up", "item", x.item_id, project_names());
    if (field::Number("a second", &x.rate, 0.0f, 1000.0f, "%.2f")) changed = true;
    return changed;
}
bool draw_machine(void* comp) {
    auto& m = *static_cast<ecs::Machine*>(comp);
    bool changed = definition_combo("recipe", "recipe", m.recipe_id, project_names());
    ImGui::SetItemTooltip("What it uses comes out of its own store, and what it makes goes there. `time` in the recipe says how long it takes.");
    if (field::Number("needs power", &m.power_use, 0, 100000)) changed = true;
    ImGui::SetItemTooltip("All Machines together may need as much as all Generators give. Else every one stands still.");
    const ecs::RecipeDef* r = ecs::find_recipe(m.recipe_id);
    if (m.crafting && r) ImGui::TextDisabled("at work: %.0f %%", 100.0f * m.progress / std::max(0.05f, r->time));
    return changed;
}
bool draw_generator(void* comp) {
    return field::Number("gives power", &static_cast<ecs::Generator*>(comp)->power, 0, 1000000);
}
bool draw_conveyor(void* comp) {
    auto& c = *static_cast<ecs::Conveyor*>(comp);
    bool changed = definition_combo("only this", "item", c.item_id, project_names(), "(whatever is wanted)");
    if (field::Number("a second", &c.rate, 0.0f, 1000.0f, "%.2f")) changed = true;
    if (field::Number("length (m)", &c.length, 0.1f, 1000.0f, "%.2f")) changed = true;
    ImGui::TextDisabled("Takes from what stands behind it, gives to what stands in front (its blue arrow).");
    return changed;
}
bool draw_storage(void* comp) {
    const bool changed = field::Number("places", &static_cast<ecs::Storage*>(comp)->slots, 1, 1000);
    ImGui::SetItemTooltip("How many different stacks it holds. The player opens it by using it.");
    return changed;
}

// G15 · survival/horror components.
bool draw_needs(void* comp) {
    auto& n = *static_cast<ecs::Needs*>(comp);
    bool changed = false;
    int remove = -1;
    for (size_t i = 0; i < n.needs.size(); ++i) {
        auto& nd = n.needs[i];
        ImGui::PushID(static_cast<int>(i));
        char a[48]; std::snprintf(a, sizeof(a), "%s", nd.attribute.c_str());
        ImGui::SetNextItemWidth(110);
        if (ImGui::InputText("attr", a, sizeof(a))) { nd.attribute = a; changed = true; }
        ImGui::SameLine(); ImGui::SetNextItemWidth(70);
        if (ImGui::DragFloat("drain/s", &nd.rate, 0.05f)) changed = true;
        ImGui::SameLine(); ImGui::SetNextItemWidth(70);
        if (ImGui::DragFloat("crit", &nd.critical, 0.5f)) changed = true;
        ImGui::SameLine(); if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) { n.needs.erase(n.needs.begin() + remove); changed = true; }
    if (ImGui::SmallButton("Add need")) { n.needs.push_back({"Hunger", 1.0f, 15.0f, "need.critical", false}); changed = true; }
    return changed;
}
bool draw_sanity(void* comp) {
    auto& s = *static_cast<ecs::Sanity*>(comp);
    bool changed = false;
    if (schizo::editor::field::Number("sanity", &s.value, 0.0f, s.max)) changed = true;
    if (ImGui::DragFloat("max", &s.max, 1.0f, 1.0f, 0.0f)) changed = true;
    if (ImGui::DragFloat("dark drain/s", &s.dark_drain, 0.1f)) changed = true;
    if (ImGui::DragFloat("light regen/s", &s.light_regen, 0.1f)) changed = true;
    if (s.low) ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "LOW SANITY");
    return changed;
}
bool draw_flashlight(void* comp) {
    auto& f = *static_cast<ecs::Flashlight*>(comp);
    bool changed = false;
    if (ImGui::Checkbox("on", &f.on)) changed = true;
    ImGui::SameLine(); ImGui::TextDisabled("battery %.0f/%.0f", f.battery, f.max_battery);
    if (ImGui::DragFloat("max battery", &f.max_battery, 1.0f, 0.0f, 0.0f)) changed = true;
    if (ImGui::DragFloat("drain/s", &f.drain, 0.1f)) changed = true;
    if (ImGui::DragFloat("radius", &f.radius, 0.1f)) changed = true;
    return changed;
}
bool draw_fearsource(void* comp) {
    auto& f = *static_cast<ecs::FearSource*>(comp);
    bool changed = false;
    if (ImGui::DragFloat("radius", &f.radius, 0.1f)) changed = true;
    if (ImGui::DragFloat("sanity drain/s", &f.drain, 0.5f)) changed = true;
    return changed;
}

// G16 · stealth components.
bool draw_vision_cone(void* comp) {
    auto& v = *static_cast<ecs::VisionCone*>(comp);
    bool changed = false;
    if (ImGui::DragFloat("FOV (deg)", &v.fov_deg, 1.0f, 1.0f, 360.0f)) changed = true;
    if (ImGui::DragFloat("range", &v.range, 0.2f, 0.0f, 0.0f)) changed = true;
    return changed;
}
bool draw_awareness(void* comp) {
    auto& a = *static_cast<ecs::Awareness*>(comp);
    bool changed = false;
    const char* st = a.state == ecs::Alertness::Alert ? "ALERT"
                   : (a.state == ecs::Alertness::Suspicious ? "suspicious" : "unaware");
    ImGui::Text("state: %s   meter %.0f%%", st, a.level * 100.0f);
    if (a.target != 0xFFFFFFFFu) { ImGui::SameLine(); ImGui::TextDisabled("(target %u)", a.target); }
    if (ImGui::DragFloat("rise/s", &a.rise, 0.05f)) changed = true;
    if (ImGui::DragFloat("decay/s", &a.decay, 0.05f)) changed = true;
    return changed;
}
bool draw_stealth(void* comp) {
    auto& s = *static_cast<ecs::Stealth*>(comp);
    if (schizo::editor::field::Number("detectability", &s.detectability, 0.0f, 2.0f)) return true;
    ImGui::TextDisabled("< 1 = stealthier (crouch / cover)");
    return false;
}


// ---- undo: an object's components as bytes ------------------------------------
struct ComponentState {
    std::string          name;
    bool                 present = false;   // false: the object does not have it
    std::vector<uint8_t> bytes;
};
void put_state(std::vector<uint8_t>& out, const ComponentState& c) {
    ecs::detail::put_str(out, c.name);
    ecs::detail::put_i32(out, c.present ? 1 : 0);
    ecs::detail::put_i32(out, static_cast<int32_t>(c.bytes.size()));
    ecs::detail::put_bytes(out, c.bytes.data(), c.bytes.size());
}
std::vector<ComponentState> get_states(const std::vector<uint8_t>& in) {
    std::vector<ComponentState> out;
    const uint8_t* p = in.data();
    const uint8_t* e = p + in.size();
    while (p < e) {
        ComponentState c;
        int32_t present = 0, n = 0;
        if (!ecs::detail::get_str(p, e, c.name) || !ecs::detail::get_i32(p, e, present) ||
            !ecs::detail::get_i32(p, e, n) || n < 0 || n > e - p) break;
        c.present = present != 0;
        c.bytes.assign(p, p + n);
        p += n;
        out.push_back(std::move(c));
    }
    return out;
}
// Every authorable component the object has.
std::vector<uint8_t> object_state(ecs::World& w, ecs::Entity e) {
    std::vector<uint8_t> out;
    for (const auto& ct : ecs::authorable_components())
        if (ct.has(w, e))
            if (const void* c = ct.get(w, e)) put_state(out, {ct.name, true, ecs::serialize_authorable(ct, c)});
    return out;
}

}  // namespace

std::string keep_changed_components(CoalescedEdit& edit) {
    const auto before = get_states(edit.before), after = get_states(edit.after);
    auto in = [](const std::vector<ComponentState>& v, const std::string& name) -> const ComponentState* {
        const auto it = std::find_if(v.begin(), v.end(), [&](const ComponentState& c) { return c.name == name; });
        return it == v.end() ? nullptr : &*it;
    };
    std::vector<uint8_t> b, a;
    std::string verb, names;
    auto differs = [&](const std::string& name, const ComponentState* was, const ComponentState* is) {
        put_state(b, was ? *was : ComponentState{name, false, {}});
        put_state(a, is ? *is : ComponentState{name, false, {}});
        const std::string v = !was ? "Add " : !is ? "Remove " : "Edit ";
        verb = verb.empty() || verb == v ? v : "Edit ";
        names += (names.empty() ? "" : ", ") + name;
    };
    for (const auto& c : before)
        if (const auto* now = in(after, c.name); !now || now->bytes != c.bytes) differs(c.name, &c, now);
    for (const auto& c : after)
        if (!in(before, c.name)) differs(c.name, nullptr, &c);
    edit.before = std::move(b);
    edit.after  = std::move(a);
    return verb + names;
}

std::vector<uint8_t> component_state(EcsSceneBridge& bridge, const schizo::scene::Entity& object) {
    const auto at = bridge.components_of(object);
    return at ? object_state(*at.world, static_cast<ecs::Entity>(at.entity)) : std::vector<uint8_t>{};
}

std::vector<uint8_t> component_state_for_another(const CoalescedEdit& made, const std::vector<uint8_t>& its, bool& all) {
    const auto before = get_states(made.before), after = get_states(made.after);
    auto states = get_states(its);
    const auto find = [](auto& v, const std::string& name) {
        const auto it = std::find_if(v.begin(), v.end(), [&](const ComponentState& c) { return c.name == name; });
        return it == v.end() ? nullptr : &*it;
    };
    for (const auto& now : after) {
        const ComponentState* was = find(before, now.name);
        ComponentState*       own = find(states, now.name);
        const bool added = now.present && (!was || !was->present);
        if (!now.present) { if (own) *own = now; continue; }
        if (added)        { if (!own) states.push_back(now); continue; }
        const auto* ct = ecs::find_authorable(now.name.c_str());
        if (!own || !ct || was->bytes == now.bytes) continue;
        if (own->bytes == was->bytes) { own->bytes = now.bytes; continue; }
        if (!ct->type) { all = false; continue; }
        // Three of them side by side, in a world that nobody sees.
        ecs::World w;
        void* c[3] = {};
        ecs::Entity e[3];
        for (ecs::Entity& one : e) { one = w.create(); ct->add(w, one); }
        const std::vector<uint8_t>* from[3] = {&was->bytes, &now.bytes, &own->bytes};
        for (int i = 0; i < 3; ++i) {
            c[i] = ct->get(w, e[i]);
            if (c[i]) ecs::deserialize_authorable(*ct, c[i], from[i]->data(), from[i]->size());
        }
        if (!c[0] || !c[1] || !c[2]) { all = false; continue; }
        for (const auto& f : ct->type->fields) {
            const auto at = [&](int i) { return static_cast<char*>(c[i]) + f.offset; };
            if (std::memcmp(at(0), at(1), f.size) != 0) std::memcpy(at(2), at(1), f.size);
        }
        own->bytes = ecs::serialize_authorable(*ct, c[2]);
    }
    std::vector<uint8_t> out;
    for (const auto& s : states) if (s.present) put_state(out, s);
    return out;
}

std::vector<uint8_t> component_state(const std::vector<std::string>& lines) {
    ecs::World w;
    std::vector<uint8_t> out;
    if (lines.empty()) return out;
    // In the order of the types, as for an object in the world.
    for (const auto& ct : ecs::authorable_components())
        for (const std::string& line : lines) {
            const std::size_t tab = line.find('\t');
            if (tab == std::string::npos || line.compare(0, tab, ct.name) != 0) continue;
            const ecs::Entity e = w.create();
            ct.add(w, e);
            void* comp = ct.get(w, e);
            if (!comp) { put_state(out, {ct.name, true, {}}); continue; }
            const auto bytes = ecs::from_hex(line.substr(tab + 1));
            ecs::deserialize_authorable(ct, comp, bytes.data(), bytes.size());
            put_state(out, {ct.name, true, ecs::serialize_authorable(ct, comp)});
        }
    return out;
}

// A component that is made of fields, twice side by side in a world that nobody sees.
// `each`: one field, in the first and in the second. Returns the second as bytes.
template <class Each>
static std::optional<std::vector<uint8_t>> by_field(const std::string& name, const std::vector<uint8_t>& first, const std::vector<uint8_t>& second, Each&& each) {
    const auto* ct = ecs::find_authorable(name.c_str());
    if (!ct || !ct->type || ct->serialize) return std::nullopt;
    ecs::World w;
    const ecs::Entity a = w.create(), b = w.create();
    ct->add(w, a);
    ct->add(w, b);
    void *pa = ct->get(w, a), *pb = ct->get(w, b);
    if (!pa || !pb) return std::nullopt;
    ecs::deserialize_authorable(*ct, pa, first.data(), first.size());
    ecs::deserialize_authorable(*ct, pb, second.data(), second.size());
    for (const auto& f : ct->type->fields) each(f, static_cast<char*>(pa) + f.offset, static_cast<char*>(pb) + f.offset);
    return ecs::serialize_authorable(*ct, pb);
}

static const ComponentState* state_called(const std::vector<ComponentState>& all, const std::string& name) {
    const auto it = std::find_if(all.begin(), all.end(), [&](const ComponentState& c) { return c.name == name; });
    return it == all.end() ? nullptr : &*it;
}

std::vector<std::string> own_components(const std::vector<uint8_t>& file, const std::vector<uint8_t>& its) {
    std::vector<std::string> own;
    if (file == its) return own;
    const auto there = get_states(file), here = get_states(its);
    for (const auto& c : here) {
        if (c.name == "Save Id") continue;
        const ComponentState* in_file = state_called(there, c.name);
        if (!in_file) { own.push_back("+*" + c.name); continue; }
        if (in_file->bytes == c.bytes) continue;
        const std::size_t before = own.size();
        by_field(c.name, in_file->bytes, c.bytes, [&](const auto& f, const char* a, const char* b) {
            if (std::memcmp(a, b, f.size) != 0) own.push_back("*" + c.name + "#" + f.name);
        });
        if (own.size() == before) own.push_back("*" + c.name);
    }
    for (const auto& c : there)
        if (c.name != "Save Id" && !state_called(here, c.name)) own.push_back("-*" + c.name);
    return own;
}

std::vector<uint8_t> components_to_follow(const std::vector<uint8_t>& file, const std::vector<uint8_t>& its, const std::vector<std::string>& own) {
    std::vector<uint8_t> out;
    if (file == its) return out;
    const auto is_own = [&](const std::string& what) { return std::find(own.begin(), own.end(), what) != own.end(); };
    const auto there = get_states(file), here = get_states(its);
    for (const auto& c : there) {
        if (c.name == "Save Id" || is_own("*" + c.name)) continue;
        const ComponentState* now = state_called(here, c.name);
        if (!now) { if (!is_own("-*" + c.name)) put_state(out, c); continue; }
        if (now->bytes == c.bytes) continue;
        // The file's, with the fields that are its own.
        auto bytes = by_field(c.name, now->bytes, c.bytes, [&](const auto& f, const char* mine, char* to) {
            if (is_own("*" + c.name + "#" + f.name)) std::memcpy(to, mine, f.size);
        });
        ComponentState next{c.name, true, bytes ? std::move(*bytes) : c.bytes};
        if (next.bytes != now->bytes) put_state(out, next);
    }
    for (const auto& c : here)
        if (c.name != "Save Id" && !state_called(there, c.name) && !is_own("+*" + c.name)) put_state(out, {c.name, false, {}});
    return out;
}

bool apply_component_state(EcsSceneBridge& bridge, const schizo::scene::Entity& object,
                           const std::vector<uint8_t>& state) {
    const auto at = bridge.components_of(object, /*make=*/true);
    if (!at) return false;
    ecs::World& w = *at.world;
    const auto  e = static_cast<ecs::Entity>(at.entity);
    for (const auto& c : get_states(state)) {
        const auto* ct = ecs::find_authorable(c.name.c_str());
        if (!ct) continue;
        if (!c.present) { ct->remove(w, e); continue; }
        if (!ct->has(w, e)) ct->add(w, e);
        if (void* comp = ct->get(w, e))
            ecs::deserialize_authorable(*ct, comp, c.bytes.data(), c.bytes.size());
    }
    return true;
}

bool draw_ecs_component_inspector(EcsSceneBridge& bridge, const schizo::scene::Entity& object, bool playing,
                                  EditCoalescer* coalescer,
                                  const std::function<void(const CoalescedEdit&)>& on_edit) {
    const auto at = bridge.components_of(object, /*make=*/true);   // switched off: where they wait
    if (!at) {
        ImGui::TextDisabled("(they appear in a moment)");   // a new object: with the next sync
        return false;
    }
    ecs::World&  w = *at.world;
    ecs::Entity  e = static_cast<ecs::Entity>(at.entity);
    bool changed = false;

    // Snapshot BEFORE the widgets run: ImGui edits in place, so once `changed`
    // is known the original value is gone.
    if (coalescer) coalescer->observe(object_state(w, e));

    for (const auto& ct : ecs::authorable_components()) {
        if (!ct.has(w, e)) continue;   // present-only; add absent ones via the search popup below
        ImGui::PushID(ct.name);
        const bool ct_open = ImGui::CollapsingHeader(ct.name, ImGuiTreeNodeFlags_DefaultOpen);
        if (ImGui::BeginPopupContextItem("##comp_ctx")) {   // Unity-style per-component context menu
            if (ImGui::MenuItem("Remove Component")) {
                ct.remove(w, e);
                changed = true;
            }
            ImGui::EndPopup();
        }
        if (ct_open) {
                if (void* comp = ct.get(w, e)) {
                    if (ct.type) {   // POD component -> generic reflection fields
                        gws::reflect::for_each_field(
                            comp, *ct.type,
                            [&](const gws::reflect::FieldInfo& f, void* fp) {
                                if (draw_field(f, fp)) changed = true;
                            });
                    } else if (std::strcmp(ct.name, "Attributes") == 0) {
                        if (draw_attribute_set(comp)) changed = true;   // data-driven
                    } else if (std::strcmp(ct.name, "Tags") == 0) {
                        if (draw_gameplay_tags(comp)) changed = true;   // data-driven
                    } else if (std::strcmp(ct.name, "Trigger Volume") == 0) {
                        if (draw_trigger_volume(comp)) changed = true;  // data-driven
                    } else if (std::strcmp(ct.name, "Trigger Actor") == 0) {
                        auto& a = *static_cast<ecs::TriggerActor*>(comp);
                        if (ImGui::Checkbox("enabled (triggers volumes)", &a.enabled)) changed = true;
                    } else if (std::strcmp(ct.name, "State Machine") == 0) {
                        if (draw_state_machine(w, e, comp, playing)) changed = true;
                    } else if (std::strcmp(ct.name, "Combat Actor") == 0) {
                        if (draw_combat_actor(comp, playing)) changed = true;
                    } else if (std::strcmp(ct.name, "Progression") == 0) {
                        if (draw_progression(w, e, comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Regeneration") == 0) {
                        if (draw_regeneration(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Derived Stats") == 0) {
                        if (draw_derived_stats(w, e, comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Skill Tree") == 0) {
                        if (draw_skill_tree(w, e, comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Unlocked Skills") == 0) {
                        const auto& un = *static_cast<ecs::UnlockedSkills*>(comp);
                        ImGui::TextDisabled("%d unlocked", static_cast<int>(un.unlocked.size()));
                    } else if (std::strcmp(ct.name, "Inventory") == 0) {
                        if (draw_inventory(w, e, comp, playing)) changed = true;
                    } else if (std::strcmp(ct.name, "Equipment") == 0) {
                        if (draw_equipment(w, e, comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Vendor") == 0) {
                        if (draw_vendor(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Crafting Station") == 0) {
                        auto& s = *static_cast<ecs::CraftingStation*>(comp);
                        char kind[64]; std::snprintf(kind, sizeof kind, "%s", s.kind.c_str());
                        if (ImGui::InputText("kind", kind, sizeof kind)) { s.kind = kind; changed = true; }
                        ImGui::SetItemTooltip("Recipes with `at` and this word are made here: forge, workbench, kitchen.");
                    } else if (std::strcmp(ct.name, "Quest Giver") == 0) {
                        if (definition_combo("quest", "quest", static_cast<ecs::QuestGiver*>(comp)->quest, project_names())) changed = true;
                        ImGui::SetItemTooltip("Begins when the player uses this object, if it can begin.");
                    } else if (std::strcmp(ct.name, "Talker") == 0) {
                        if (definition_combo("dialogue", "dialogue", static_cast<ecs::Talker*>(comp)->dialogue, project_names())) changed = true;
                        ImGui::SetItemTooltip("Begins when the player uses this object.");
                    } else if (std::strcmp(ct.name, "Harvest Node") == 0) {
                        if (draw_harvest_node(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Interactable") == 0) {
                        if (draw_interactable(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Mover") == 0) {
                        if (draw_mover(comp, playing)) changed = true;
                    } else if (std::strcmp(ct.name, "Hit Parts") == 0) {
                        if (draw_hit_parts(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Pickup") == 0) {
                        if (draw_pickup(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Quest Log") == 0) {
                        if (draw_quest_log(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Faction") == 0) {
                        if (draw_faction(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Aggro") == 0) {
                        if (draw_aggro(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Spawner") == 0) {
                        if (draw_spawner(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "World Flags") == 0) {
                        if (draw_world_flags(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Save Id") == 0) {
                        auto& s = *static_cast<ecs::SaveId*>(comp);
                        int v = static_cast<int>(s.value);
                        if (ImGui::DragInt("save key", &v, 1.0f, 0, 0)) { s.value = static_cast<uint64_t>(v < 0 ? 0 : v); changed = true; }
                    } else if (std::strcmp(ct.name, "Weapon") == 0) {
                        if (draw_weapon(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Weapon Loadout") == 0) {
                        if (draw_weapon_loadout(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Movement") == 0) {
                        if (draw_movement(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Ability Bar") == 0) {
                        if (draw_ability_bar(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Joint") == 0) {
                        if (draw_joint(comp, bridge, object, playing)) changed = true;
                    } else if (std::strcmp(ct.name, "Camera Area") == 0) {
                        if (draw_camera_area(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Camera Rig") == 0) {
                        if (draw_camera_rig(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Melee Fighter") == 0) {
                        if (draw_melee_fighter(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Move Animation") == 0) {
                        if (draw_move_animation(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Vehicle") == 0) {
                        if (draw_vehicle(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "World Map") == 0) {
                        if (draw_world_map(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Map Marker") == 0) {
                        if (draw_map_marker(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Game HUD") == 0) {
                        if (draw_game_hud(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Race Gate") == 0) {
                        if (draw_race_gate(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Race Progress") == 0) {
                        if (draw_race_progress(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Mortal") == 0) {
                        if (draw_mortal(w, e, comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Perks") == 0) {
                        if (draw_perks(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Building") == 0) {
                        const auto& b = *static_cast<ecs::Building*>(comp);
                        ImGui::TextDisabled("built by the game: %s", b.def_id.empty() ? "(nothing)" : b.def_id.c_str());
                    } else if (std::strcmp(ct.name, "Extractor") == 0) {
                        if (draw_extractor(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Machine") == 0) {
                        if (draw_machine(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Generator") == 0) {
                        if (draw_generator(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Conveyor") == 0) {
                        if (draw_conveyor(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Storage") == 0) {
                        if (draw_storage(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Needs") == 0) {
                        if (draw_needs(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Sanity") == 0) {
                        if (draw_sanity(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Flashlight") == 0) {
                        if (draw_flashlight(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Fear Source") == 0) {
                        if (draw_fearsource(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Light Source") == 0) {
                        auto& l = *static_cast<ecs::LightSource*>(comp);
                        if (ImGui::DragFloat("radius", &l.radius, 0.1f)) changed = true;
                    } else if (std::strcmp(ct.name, "Vision Cone") == 0) {
                        if (draw_vision_cone(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Awareness") == 0) {
                        if (draw_awareness(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Stealth") == 0) {
                        if (draw_stealth(comp)) changed = true;
                    } else if (std::strcmp(ct.name, "Hearing") == 0) {
                        auto& h = *static_cast<ecs::Hearing*>(comp);
                        if (ImGui::DragFloat("hearing radius", &h.radius, 0.2f)) changed = true;
                    } else {
                        ImGui::TextDisabled("(no inspector for this component)");
                    }
                }
            }
        ImGui::PopID();
    }

    // Unity-style "Add Component" search popup (replaces the per-component Add buttons).
    ImGui::Dummy(ImVec2(0, 4));
    if (ImGui::Button("+ Add Gameplay Component", ImVec2(-1.0f, 0.0f))) ImGui::OpenPopup("##add_component");
    if (ImGui::BeginPopup("##add_component")) {
        static char comp_filter[64] = "";
        ImGui::SetNextItemWidth(220);
        ImGui::InputTextWithHint("##cf", "search components...", comp_filter, sizeof comp_filter);
        ImGui::Separator();
        std::string flt;
        for (const char* p = comp_filter; *p; ++p) flt += static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
        int shown = 0;
        for (const auto& ct : ecs::authorable_components()) {
            if (!ct.offered || ct.has(w, e)) continue;
            std::string low;
            for (const char* p = ct.name; *p; ++p) low += static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
            if (low == "mover") low += " door lift lever elevator platform gate";      // what somebody looks for
            if (!flt.empty() && low.find(flt) == std::string::npos) continue;
            if (ImGui::Selectable(ct.name)) {
                ct.add(w, e);
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ++shown;
        }
        if (shown == 0) ImGui::TextDisabled("(no matching components)");
        ImGui::EndPopup();
    }

    // One undo entry per gesture, not one per frame of a drag: IsAnyItemActive()
    // is the "mouse is still down in a widget" signal that a drag is ongoing.
    // The state after is taken only when there is an edit it could belong to.
    if (coalescer) {
        const bool editing = changed || coalescer->in_progress();
        const auto edit = coalescer->update(object.GetId(), "Gameplay Components",
                                            editing ? object_state(w, e) : std::vector<uint8_t>{},
                                            changed, ImGui::IsAnyItemActive());
        if (edit && on_edit) on_edit(*edit);
    }

    // Read-only view of the entity's abilities + live cooldowns (G0).
    if (w.has<ecs::AbilitySet>(e)) {
        const auto& set = w.get<ecs::AbilitySet>(e);
        if (!set.abilities.empty() && ImGui::CollapsingHeader("Abilities (runtime)")) {
            for (const auto& s : set.abilities) {
                if (s.cooldown_remaining > 0.0f)
                    ImGui::BulletText("%s  (cooldown %.1fs)", s.ability.name.c_str(), s.cooldown_remaining);
                else
                    ImGui::BulletText("%s  (ready)", s.ability.name.c_str());
            }
        }
    }

    // Read-only view of runtime effects currently active on the entity (G0).
    if (w.has<ecs::ActiveEffects>(e)) {
        const auto& ae = w.get<ecs::ActiveEffects>(e);
        if (!ae.effects.empty() && ImGui::CollapsingHeader("Active Effects (runtime)")) {
            for (const auto& fx : ae.effects) {
                if (fx.def.duration_type == ecs::EffectDurationType::Duration)
                    ImGui::BulletText("%s  (%.1fs left)", fx.def.name.c_str(), fx.remaining);
                else
                    ImGui::BulletText("%s", fx.def.name.c_str());
            }
        }
    }
    return changed;
}

bool draw_reflected_fields(void* obj, const gws::reflect::TypeInfo& ti) {
    bool changed = false;
    for (const gws::reflect::FieldInfo& f : ti.fields)
        changed |= draw_field(f, static_cast<char*>(obj) + f.offset);
    return changed;
}

void draw_inventory_ui(EcsSceneBridge& bridge, bool playing) {
    ecs::World& w = bridge.world();
    w.each<ecs::Inventory>([&](ecs::Entity e, ecs::Inventory& inv) {
        auto* tags = w.try_get<ecs::GameplayTags>(e);
        if (!tags || !tags->has("ui.inventory_open")) return;

        char title[64];
        std::snprintf(title, sizeof(title), "Inventory###inv_%u", static_cast<unsigned>(e));
        bool open = true;
        ImGui::SetNextWindowSize(ImVec2(360, 420), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(title, &open)) {
            ImGui::Text("%d/%s slots    %.1f kg",
                        static_cast<int>(inv.items.size()),
                        inv.max_slots > 0 ? std::to_string(inv.max_slots).c_str() : "inf.",
                        ecs::inventory_weight(inv));
            ImGui::Separator();

            int use = -1, drop = -1, equip = -1;
            if (inv.items.empty()) ImGui::TextDisabled("(empty)");
            for (size_t i = 0; i < inv.items.size(); ++i) {
                const ecs::ItemInstance& it = inv.items[i];
                const ecs::ItemDef* d = ecs::find_item(it.def_id);
                ImGui::PushID(static_cast<int>(i));
                ImGui::Text("%s  x%d%s", d ? d->name.c_str() : it.def_id.c_str(), it.quantity,
                            it.affixes.empty() ? "" : "  (rolled)");
                ImGui::SameLine(200.0f);
                if (d && d->kind == ecs::ItemKind::Consumable) { if (play_button("Use", playing)) use = static_cast<int>(i); ImGui::SameLine(); }
                if (d && !d->equip_slot.empty())              { if (ImGui::SmallButton("Equip")) equip = static_cast<int>(i); ImGui::SameLine(); }
                if (ImGui::SmallButton("Drop")) drop = static_cast<int>(i);
                ImGui::PopID();
            }
            if (equip >= 0) { ecs::equip_item(w, e, inv.items[equip], &bridge.events()); ecs::inventory_remove(inv, inv.items[equip].def_id, 1); }
            else if (use >= 0)  ecs::use_item(w, e, inv, static_cast<size_t>(use), &bridge.events());
            else if (drop >= 0) inv.items.erase(inv.items.begin() + drop);

            if (auto* eq = w.try_get<ecs::Equipment>(e); eq && !eq->slots.empty()) {
                ImGui::Separator();
                ImGui::TextUnformatted("Equipped");
                int unequip = -1;
                for (size_t i = 0; i < eq->slots.size(); ++i) {
                    const ecs::ItemDef* d = ecs::find_item(eq->slots[i].item.def_id);
                    ImGui::PushID(1000 + static_cast<int>(i));
                    ImGui::BulletText("%s: %s", eq->slots[i].slot.c_str(),
                                      d ? d->name.c_str() : eq->slots[i].item.def_id.c_str());
                    ImGui::SameLine(); if (ImGui::SmallButton("Unequip")) unequip = static_cast<int>(i);
                    ImGui::PopID();
                }
                if (unequip >= 0) ecs::unequip_slot(w, e, eq->slots[unequip].slot, &bridge.events());
            }

            if (auto* a = w.try_get<ecs::AttributeSet>(e)) {
                ImGui::Separator();
                ImGui::Text("Health %.0f    AttackPower %.0f    Armor %.0f",
                            a->get("Health"), a->get("AttackPower"), a->get("Armor"));
            }
            ImGui::Separator();
            if (ImGui::Button("Close")) open = false;
        }
        ImGui::End();
        if (!open) tags->remove_exact("ui.inventory_open");   // window 'X' or Close button
    });
}

// ---- G11 gameplay UI: HUD overlay + character sheet ----
namespace {

void hud_bar(const char* label, float v, float max, ImU32 col) {
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, col);
    ImGui::ProgressBar(max > 0.0f ? v / max : 0.0f, ImVec2(150, 0), "");
    ImGui::PopStyleColor();
    ImGui::SameLine(); ImGui::Text("%s %.0f/%.0f", label, v, max);
}

}  // namespace

void draw_gameplay_ui(EcsSceneBridge& bridge, bool playing, float hud_x, float hud_y) {
    draw_inventory_ui(bridge, playing);
    ecs::World& w = bridge.world();

    // collect entities by UI-intent tag (gather first, then draw)
    std::vector<ecs::Entity> hud, sheet;
    w.each<ecs::GameplayTags>([&](ecs::Entity e, ecs::GameplayTags& t) {
        if (t.has("ui.hud")) hud.push_back(e);
        if (t.has("ui.character_open")) sheet.push_back(e);
    });

    // --- HUD overlay (top-left, non-interactive) ---
    for (ecs::Entity e : hud) {
        char id[48]; std::snprintf(id, sizeof(id), "HUD###hud_%u", static_cast<unsigned>(e));
        ImGui::SetNextWindowPos(ImVec2(hud_x, hud_y), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.55f);
        if (ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoNav |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoInputs)) {
            if (auto* a = w.try_get<ecs::AttributeSet>(e)) {
                if (auto* h = a->find("Health"))  hud_bar("HP",  h->current, h->max, IM_COL32(200, 60, 60, 255));
                if (auto* s = a->find("Stamina")) hud_bar("SP",  s->current, s->max, IM_COL32(70, 190, 90, 255));
                if (auto* m = a->find("Mana"))    hud_bar("MP",  m->current, m->max, IM_COL32(70, 120, 230, 255));
                if (auto* b = a->find("Boost"))   hud_bar("Boost", b->current, b->max, IM_COL32(230, 200, 60, 255));
            }
            if (auto* s = w.try_get<ecs::Sanity>(e))   hud_bar("Sanity", s->value, s->max, IM_COL32(150, 110, 220, 255));
            if (auto* v = w.try_get<ecs::Vehicle>(e))  hud_bar("Nitro",  v->boost, v->max_boost, IM_COL32(230, 200, 60, 255));
            if (auto* ws = w.try_get<ecs::WeaponState>(e)) {
                const ecs::WeaponDef* d = ecs::find_weapon(ws->weapon_id);
                ImGui::Text("%s  %d / %d%s", d ? d->name.c_str() : ws->weapon_id.c_str(),
                            ws->ammo_in_mag, ws->reserve, ws->reloading > 0 ? "  (reloading)" : "");
            }
        }
        ImGui::End();
    }

    // --- character / stats sheet ---
    for (ecs::Entity e : sheet) {
        char id[48]; std::snprintf(id, sizeof(id), "Character###char_%u", static_cast<unsigned>(e));
        bool open = true;
        ImGui::SetNextWindowSize(ImVec2(320, 400), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(id, &open)) {
            if (auto* p = w.try_get<ecs::Progression>(e))
                ImGui::Text("Level %d   XP %.0f   Points %d", p->level, p->xp, p->skill_points);
            ImGui::Separator();
            if (auto* a = w.try_get<ecs::AttributeSet>(e)) {
                ImGui::TextUnformatted("Attributes");
                for (const auto& at : a->attributes) ImGui::Text("  %s  %.0f / %.0f", at.name.c_str(), at.current, at.max);
            }
            if (auto* eq = w.try_get<ecs::Equipment>(e); eq && !eq->slots.empty()) {
                ImGui::Separator(); ImGui::TextUnformatted("Equipped");
                for (const auto& s : eq->slots) {
                    const ecs::ItemDef* d = ecs::find_item(s.item.def_id);
                    ImGui::BulletText("%s: %s", s.slot.c_str(), d ? d->name.c_str() : s.item.def_id.c_str());
                }
            }
        }
        ImGui::End();
        if (!open) w.get<ecs::GameplayTags>(e).remove_exact("ui.character_open");
    }
}

}  // namespace schizo::editor
