#include "items_panel.h"
#include "items_templates.h"
#include "ecs/gameplay_definition_files.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace schizo::editor {

namespace ecs = schizo::ecs;

bool load_items_doc(const std::string& path, ecs::ItemsDoc& out) {
    std::string text;
    if (!ecs::read_definition_file(ecs::path_of(path), text)) return false;
    out = ecs::parse_items_doc(text);
    return true;
}

namespace {

// A text field on a std::string.
bool input_str(const char* label, std::string& s, const char* hint = nullptr) {
    char buf[256];
    std::snprintf(buf, sizeof buf, "%s", s.c_str());
    const bool changed = hint ? ImGui::InputTextWithHint(label, hint, buf, sizeof buf)
                              : ImGui::InputText(label, buf, sizeof buf);
    if (changed) s = buf;
    return changed;
}

// Ids are single words: spaces become underscores.
bool input_id(const char* label, std::string& s) {
    if (!input_str(label, s)) return false;
    for (char& c : s) if (std::isspace(static_cast<unsigned char>(c))) c = '_';
    return true;
}

// A multi-line text field on a std::string (it grows as it is typed into).
bool input_multiline(const char* label, std::string& s, const ImVec2& size) {
    auto grow = [](ImGuiInputTextCallbackData* data) -> int {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
            auto* str = static_cast<std::string*>(data->UserData);
            str->resize(static_cast<size_t>(data->BufTextLen));
            data->Buf = str->data();
        }
        return 0;
    };
    return ImGui::InputTextMultiline(label, s.data(), s.capacity() + 1, size, ImGuiInputTextFlags_CallbackResize, grow, &s);
}

/// The kind of block a kept entry is (its first word): skill, status, perk, effect.
std::string block_kind(const ecs::ItemsDoc::Entry& e) {
    std::istringstream ls(e.text);
    std::string k;
    ls >> k;
    return k;
}

/// What the engine reads from a kept block, in a line or two (or what is wrong).
std::string block_summary(const std::string& kind, const std::string& text) {
    std::string out;
    if (kind == "status") {
        const auto v = ecs::parse_statuses_text(text);
        if (v.empty()) return "It does not read as a status (it needs `status <id>` ... `end`).";
        const auto& d = v[0];
        char dur[32], b[256];
        if (d.duration > 0.0f) std::snprintf(dur, sizeof dur, "%.1f s", d.duration);
        else std::snprintf(dur, sizeof dur, "until cleared");
        std::snprintf(b, sizeof b, "%s: up to %d stack%s, %s, %zu bonus(es), %zu tag(s), %zu moment(s)%s%s.", d.name.c_str(),
                      d.max_stacks, d.max_stacks == 1 ? "" : "s", dur, d.mods.size(), d.tags.size(), d.triggers.size(),
                      d.tick_period > 0.0f ? ", ticks" : "", d.shield > 0.0f ? ", a shield" : "");
        out = b;
        for (const auto& t : d.triggers) {
            const char* w = t.when == ecs::StatusTrigger::When::Stacks ? "at stacks" : t.when == ecs::StatusTrigger::When::Hurt ? "when hit"
                          : t.when == ecs::StatusTrigger::When::Death ? "on death" : "when it ends";
            out += std::string("\n  ") + w + ": " + ecs::trigger_action_text(t.action);
        }
    } else if (kind == "perk") {
        const auto v = ecs::parse_perks_text(text);
        if (v.empty()) return "It does not read as a perk (it needs `perk <id>` ... `end`).";
        const auto& d = v[0];
        out = d.name + ": " + std::to_string(d.mods.size()) + " bonus(es), " + std::to_string(d.tags.size()) + " tag(s)";
        for (const auto& t : d.triggers) {
            out += "\n  when " + t.event;
            for (const auto& f : t.filters) out += " " + f;
            if (!t.if_kind.empty()) out += ", if " + t.if_kind + " " + (t.if_what.empty() ? std::to_string(t.if_value) : t.if_what);
            out += ":";
            for (const auto& a : t.actions) out += " [" + ecs::trigger_action_text(a) + "]";
            if (t.actions.empty()) out += " (no `do` line: it does nothing)";
        }
    }
    return out;
}

std::string unique_id(const ecs::ItemsDoc& d, const std::string& base) {
    auto taken = [&](const std::string& id) {
        for (const auto& e : d.entries) if (e.id() == id) return true;
        return false;
    };
    if (!taken(base)) return base;
    for (int i = 2;; ++i) {
        const std::string id = base + "_" + std::to_string(i);
        if (!taken(id)) return id;
    }
}

/// Give an entry another id. (A kept block has it in its text.)
void set_id(ecs::ItemsDoc::Entry& e, const std::string& id) {
    e.id_ref() = id;
    if (e.kind != ecs::ItemsDoc::Kind::Text) return;
    const size_t end = std::min(e.text.find('\n'), e.text.size());
    std::istringstream first(e.text.substr(0, end));
    std::string kind, old, rest;
    first >> kind >> old;
    std::getline(first, rest);
    e.text = kind + " " + id + rest + e.text.substr(end);
}

bool id_clashes(const ecs::ItemsDoc& d, size_t index) {
    const std::string& id = d.entries[index].id();
    if (id.empty()) return true;
    for (size_t i = 0; i < d.entries.size(); ++i)
        if (i != index && d.entries[i].id() == id) return true;
    return false;
}

void draw_item(ecs::ItemDef& it, const ecs::ItemsDoc& d) {
    (void)d;
    input_id("id", it.id);
    input_str("name", it.name);
    const char* kinds[] = {"misc", "weapon", "armor", "consumable", "material", "currency"};
    const ecs::ItemKind kind_of[] = {ecs::ItemKind::Misc, ecs::ItemKind::Weapon, ecs::ItemKind::Armor,
                                     ecs::ItemKind::Consumable, ecs::ItemKind::Material, ecs::ItemKind::Currency};
    int cur = 0;
    for (int i = 0; i < 6; ++i) if (kind_of[i] == it.kind) cur = i;
    if (ImGui::Combo("kind", &cur, kinds, 6)) it.kind = kind_of[cur];
    ImGui::DragInt("rarity", &it.rarity, 0.05f, 0, 20);
    bool unlimited=it.max_stack==-1;
    if(ImGui::Checkbox("unlimited stack", &unlimited))it.max_stack=unlimited?-1:1;
    if(!unlimited)ImGui::DragInt("max stack", &it.max_stack, 0.2f, 1, 100000);
    ImGui::DragFloat("weight", &it.weight, 0.01f, 0.0f, 10000.0f, "%.2f");
    ImGui::DragFloat("value", &it.value, 0.1f, 0.0f, 1e7f, "%.1f");
    input_str("equip slot", it.equip_slot, "none (weapon, head, chest...)");
    input_str("set", it.set_id, "not part of a set");
    input_str("about", it.description, "a line for the player (inventory screens)");
    input_str("casts", it.cast_ability, "an ability that goes off when used (a grenade)");

    if (ImGui::TreeNodeEx("Bonuses while equipped", ImGuiTreeNodeFlags_DefaultOpen)) {
        int remove = -1;
        for (size_t i = 0; i < it.modifiers.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(140.0f);
            input_str("##attr", it.modifiers[i].attribute, "attribute");
            ImGui::SameLine(); ImGui::SetNextItemWidth(80.0f);
            ImGui::DragFloat("##amt", &it.modifiers[i].amount, 0.1f);
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (remove >= 0) it.modifiers.erase(it.modifiers.begin() + remove);
        if (ImGui::SmallButton("Add bonus")) it.modifiers.push_back({"AttackPower", 1.0f});
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("Tags while equipped", ImGuiTreeNodeFlags_DefaultOpen)) {
        int remove = -1;
        for (size_t i = 0; i < it.granted_tags.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(230.0f);
            input_id("##tag", it.granted_tags[i]);
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (remove >= 0) it.granted_tags.erase(it.granted_tags.begin() + remove);
        if (ImGui::SmallButton("Add tag")) it.granted_tags.push_back("item.tag");
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("When used", ImGuiTreeNodeFlags_DefaultOpen)) {
        int remove = -1;
        for (size_t i = 0; i < it.on_use.size(); ++i) {
            if (it.on_use[i].modifiers.empty()) it.on_use[i].modifiers.push_back({"Health", ecs::EffectOp::Add, 0.0f});
            auto& m = it.on_use[i].modifiers[0];
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(140.0f);
            input_str("##attr", m.attribute, "attribute");
            ImGui::SameLine(); ImGui::SetNextItemWidth(80.0f);
            ImGui::DragFloat("##amt", &m.magnitude, 0.5f);
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (remove >= 0) it.on_use.erase(it.on_use.begin() + remove);
        if (ImGui::SmallButton("Add effect")) it.on_use.push_back(ecs::make_instant("Use", "Health", 25.0f));
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Random bonuses (affixes)")) {
        int remove = -1;
        for (size_t i = 0; i < it.affix_pool.size(); ++i) {
            auto& a = it.affix_pool[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(110.0f);
            input_str("##attr", a.attribute, "attribute");
            ImGui::SameLine(); ImGui::SetNextItemWidth(55.0f);
            ImGui::DragFloat("##min", &a.min_roll, 0.1f);
            ImGui::SameLine(); ImGui::SetNextItemWidth(55.0f);
            ImGui::DragFloat("##max", &a.max_roll, 0.1f);
            ImGui::SameLine(); ImGui::SetNextItemWidth(100.0f);
            input_str("##name", a.name, "name");
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        if (remove >= 0) it.affix_pool.erase(it.affix_pool.begin() + remove);
        if (ImGui::SmallButton("Add affix")) it.affix_pool.push_back({"of Power", "AttackPower", 1.0f, 3.0f});
        ImGui::TreePop();
    }
}

void draw_weapon(ecs::WeaponDef& w, const ecs::ItemsDoc& d) {
    input_id("id", w.id);
    input_str("name", w.name);
    int mode = w.fire_mode == ecs::FireMode::Auto ? 1 : w.fire_mode == ecs::FireMode::Burst ? 2 : 0;
    const char* modes[] = {"single shots", "automatic", "burst"};
    if (ImGui::Combo("fire", &mode, modes, 3))
        w.fire_mode = mode == 1 ? ecs::FireMode::Auto : mode == 2 ? ecs::FireMode::Burst : ecs::FireMode::Semi;
    if (w.fire_mode == ecs::FireMode::Burst) ImGui::DragInt("rounds per burst", &w.burst, 0.05f, 1, 20);

    if (ImGui::TreeNodeEx("Damage and ammunition", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::DragFloat("damage", &w.damage, 0.1f, 0.0f, 100000.0f, "%.1f");
        input_id("damage type", w.damage_type);
        ImGui::DragFloat("rounds per minute", &w.rpm, 1.0f, 1.0f, 6000.0f, "%.0f");
        ImGui::DragInt("magazine", &w.mag_size, 0.2f, 1, 10000);
        ImGui::DragFloat("draw (s)", &w.draw_time, 0.01f, 0.0f, 5.0f, "%.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Seconds from switching to this gun until it fires");
        ImGui::DragInt("pellets", &w.pellets, 0.05f, 1, 64);
        ImGui::SetItemTooltip("More than 1: a shotgun.");
        ImGui::DragFloat("reload", &w.reload_time, 0.01f, 0.0f, 30.0f, "%.2f s");
        ImGui::DragFloat("range", &w.range, 0.5f, 0.1f, 100000.0f, "%.0f m");
        ImGui::DragFloat("projectile speed", &w.projectile_speed, 1.0f, 0.0f, 10000.0f, "%.0f m/s");
        ImGui::SetItemTooltip("0: hits at once (hitscan).");
        // Ammunition: an item in the inventory, picked from the file's and the
        // registered items.
        const char* none = "(own reserve)";
        if (ImGui::BeginCombo("ammunition item", w.ammo_item.empty() ? none : w.ammo_item.c_str())) {
            if (ImGui::Selectable(none, w.ammo_item.empty())) w.ammo_item.clear();
            std::vector<std::string> ids;
            for (const auto& e : d.entries) if (e.kind == ecs::ItemsDoc::Kind::Item && !e.item.id.empty()) ids.push_back(e.item.id);
            for (const auto& it : ecs::item_registry())
                if (std::find(ids.begin(), ids.end(), it.id) == ids.end()) ids.push_back(it.id);
            for (const auto& id : ids)
                if (ImGui::Selectable(id.c_str(), id == w.ammo_item)) w.ammo_item = id;
            ImGui::EndCombo();
        }
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("Accuracy and recoil", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::DragFloat("spread", &w.spread_deg, 0.01f, 0.0f, 45.0f, "%.2f deg");
        ImGui::DragFloat("bloom per shot", &w.spread_bloom, 0.01f, 0.0f, 20.0f, "%.2f deg");
        ImGui::DragFloat("bloom at most", &w.spread_max, 0.05f, 0.0f, 90.0f, "%.1f deg");
        ImGui::DragFloat("bloom recovery", &w.bloom_recovery, 0.05f, 0.0f, 200.0f, "%.1f deg/s");
        ImGui::DragFloat("recoil up", &w.recoil_pitch, 0.01f, 0.0f, 30.0f, "%.2f deg");
        ImGui::DragFloat("recoil sideways", &w.recoil_yaw, 0.01f, 0.0f, 30.0f, "%.2f deg");
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("Aiming", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::DragFloat("view while aiming", &w.ads_fov_scale, 0.01f, 0.1f, 1.0f, "%.2f");
        ImGui::SetItemTooltip("Field of view as a share of normal: 0.5 zooms in twice.");
        ImGui::DragFloat("spread while aiming", &w.ads_spread, 0.01f, 0.0f, 1.0f, "%.2f");
        ImGui::DragFloat("time to aim", &w.ads_time, 0.005f, 0.0f, 2.0f, "%.3f s");
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("Blade (melee)", w.melee || !w.moveset.empty() ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
        ImGui::Checkbox("a blade (melee)", &w.melee);
        ImGui::SetItemTooltip("Swung, not fired: without a moveset, one swing at all in front within its reach and arc.");
        if (w.melee) {
            ImGui::DragFloat("reach", &w.melee_reach, 0.02f, 0.1f, 20.0f, "%.2f m");
            ImGui::DragFloat("arc", &w.melee_arc, 1.0f, 1.0f, 360.0f, "%.0f deg");
        }
        // Its moves: a `moveset` block (this file's or another's).
        std::vector<std::string> sets;
        for (const auto& e : d.entries)
            if (e.kind == ecs::ItemsDoc::Kind::Text)
                for (const auto& m : ecs::parse_movesets_text(e.text)) sets.push_back(m.id);
        for (const auto& m : ecs::moveset_registry())
            if (std::find(sets.begin(), sets.end(), m.id) == sets.end()) sets.push_back(m.id);
        const char* none = "(none: one swing)";
        if (ImGui::BeginCombo("moveset", w.moveset.empty() ? none : w.moveset.c_str())) {
            if (ImGui::Selectable(none, w.moveset.empty())) w.moveset.clear();
            for (const auto& id : sets)
                if (ImGui::Selectable(id.c_str(), id == w.moveset)) w.moveset = id;
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Its moves (a moveset, in a .moveset file: attacks that chain, a charged heavy, a roll,\n"
                              "a guard, a parry, the reactions). Held, fire is the light attack, aim the heavy.");
        if (sets.empty()) ImGui::TextDisabled("No movesets yet: the Asset Browser's New > Gameplay makes one.");
        if (!w.moveset.empty()) {
            ImGui::DragFloat3("edge from (hilt)", &w.blade_hilt.x, 0.005f, -10.0f, 10.0f, "%.3f");
            ImGui::DragFloat3("edge to (tip)", &w.blade_tip.x, 0.005f, -10.0f, 10.0f, "%.3f");
            ImGui::SetItemTooltip("Where its edge runs, in the weapon model's own space: what it sweeps through is hit.");
        }
        int cam = w.camera == "first" ? 1 : w.camera == "third" ? 2 : w.camera == "orbit" ? 3 : 0;
        const char* cams[] = {"as it is (a moveset: orbit)", "first person", "third person (over the shoulder)", "orbit (third person)"};
        if (ImGui::Combo("camera while held", &cam, cams, 4)) w.camera = cam == 1 ? "first" : cam == 2 ? "third" : cam == 3 ? "orbit" : "";
        ImGui::SetItemTooltip("The view while it is in hand. Orbit: the mouse turns the camera round the player, who\n"
                              "turns to where it goes -- the camera of a game fought with a blade.");
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("Effects", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Checkbox("muzzle flash", &w.muzzle_flash);
        ImGui::DragInt("tracer every", &w.tracer_every, 0.05f, 0, 100);
        ImGui::SetItemTooltip("A visible tracer every Nth round; 0 for none.");
        if (w.tracer_every > 0) ImGui::ColorEdit3("tracer colour", &w.tracer_color.x);
        ImGui::DragFloat("impact mark", &w.impact_size, 0.005f, 0.0f, 5.0f, "%.3f m");
        ImGui::TreePop();
    }
    // What it adds up to.
    const float per_s = w.rpm / 60.0f;
    ImGui::TextDisabled("%.0f damage a second, a magazine lasts %.1f s",
                        w.damage * std::max(1, w.pellets) * per_s,
                        per_s > 0.0f ? static_cast<float>(w.mag_size) / per_s : 0.0f);
}

void draw_effects(const char* title, std::vector<ecs::AbilityEffect>& list, const char* add_label) {
    if (!ImGui::TreeNodeEx(title, ImGuiTreeNodeFlags_DefaultOpen)) return;
    int remove = -1;
    for (size_t i = 0; i < list.size(); ++i) {
        auto& e = list[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(120.0f);
        input_str("##attr", e.attribute, "attribute");
        ImGui::SameLine(); ImGui::SetNextItemWidth(70.0f);
        ImGui::DragFloat("##amt", &e.amount, 0.5f);
        ImGui::SameLine(); ImGui::SetNextItemWidth(80.0f);
        ImGui::DragFloat("##dur", &e.duration, 0.05f, 0.0f, 3600.0f, e.duration > 0.0f ? "for %.1f s" : "at once");
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) list.erase(list.begin() + remove);
    if (ImGui::SmallButton(add_label)) list.push_back({"Health", 10.0f, 0.0f});
    ImGui::TreePop();
}

void draw_tag_list(const char* title, std::vector<std::string>& tags) {
    if (!ImGui::TreeNode(title)) return;
    int remove = -1;
    for (size_t i = 0; i < tags.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(230.0f);
        input_id("##tag", tags[i]);
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (remove >= 0) tags.erase(tags.begin() + remove);
    if (ImGui::SmallButton("Add tag")) tags.push_back("state.tag");
    ImGui::TreePop();
}

void draw_ability(ecs::AbilityDef& a) {
    input_id("id", a.id);
    input_str("name", a.name);
    input_str("about", a.about, "what it does, in a sentence");
    ImGui::SetItemTooltip("Shown with it: a HUD slot's or an abilities screen's {grid.info}.");
    int tg = static_cast<int>(a.targeting);
    const char* tgs[] = {"the caster", "the one aimed at", "everyone around the caster", "everyone around the aimed point",
                         "those in front (a cone)"};
    if (ImGui::Combo("reaches", &tg, tgs, 5)) a.targeting = static_cast<ecs::AbilityTargeting>(tg);
    if (a.targeting == ecs::AbilityTargeting::Cone) {
        ImGui::DragFloat("reach", &a.radius, 0.05f, 0.1f, 100.0f, "%.2f m");
        ImGui::DragFloat("angle", &a.angle, 0.5f, 5.0f, 360.0f, "%.0f deg");
    }
    if (a.targeting == ecs::AbilityTargeting::Aimed || a.targeting == ecs::AbilityTargeting::AreaAtAim)
        ImGui::DragFloat("range", &a.range, 0.2f, 0.1f, 10000.0f, "%.1f m");
    if (a.targeting == ecs::AbilityTargeting::AreaAroundSelf || a.targeting == ecs::AbilityTargeting::AreaAtAim)
        ImGui::DragFloat("radius", &a.radius, 0.05f, 0.1f, 1000.0f, "%.2f m");
    if (a.targeting == ecs::AbilityTargeting::Aimed || a.targeting == ecs::AbilityTargeting::AreaAtAim) {
        ImGui::DragFloat("speed", &a.speed, 0.5f, 0.0f, 1000.0f, a.speed > 0.0f ? "%.1f m/s" : "at once");
        ImGui::SetItemTooltip("Above 0: it flies at this speed and takes effect where it lands (a fireball, a spit, a grenade).");
        if (a.speed > 0.0f) {
            ImGui::DragFloat("arc", &a.arc, 0.1f, 0.0f, 100.0f, a.arc > 0.0f ? "falls %.1f m/s2" : "straight");
            ImGui::SetItemTooltip("It falls by this on the way: 9.8 for something thrown.");
        }
    }
    if (ImGui::TreeNode("Physical object")) {
        input_str("scene prefab", a.spawn_prefab, "assets/prefabs/object.prefab");
        if (!a.spawn_prefab.empty()) {
            ImGui::DragFloat("forward offset", &a.spawn_forward, .05f, 0, 0, "%.2f m");
            ImGui::DragFloat("vertical offset", &a.spawn_up, .05f, 0, 0, "%.2f m");
            ImGui::DragFloat("lifetime", &a.spawn_lifetime, .1f, 0, 86400, a.spawn_lifetime > 0 ? "%.1f s" : "until destroyed");
            ImGui::DragInt("active per caster", &a.spawn_limit, 1, 0, 2048, a.spawn_limit > 0 ? "%d" : "unlimited");
            ImGui::DragFloat("object health", &a.spawn_health, 1, 0, 1000000, a.spawn_health > 0 ? "%.0f HP" : "indestructible");
            if (a.spawn_health > 0) {
                ImGui::DragFloat("hurtbox radius", &a.spawn_hurt_radius, .01f, .01f, 100, "%.2f m");
                ImGui::DragFloat("hurtbox center height", &a.spawn_hurt_height, .01f, 0, 0, "%.2f m");
            }
        }
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("Cost and timing", ImGuiTreeNodeFlags_DefaultOpen)) {
        input_id("cost attribute", a.cost_attribute);
        ImGui::DragFloat("cost", &a.cost, 0.2f, 0.0f, 100000.0f, "%.1f");
        ImGui::DragFloat("cooldown", &a.cooldown, 0.05f, 0.0f, 3600.0f, "%.2f s");
        ImGui::DragInt("charges", &a.charges, 0.05f, 1, 99, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Above 1: it can be used this many times in a row, and the cooldown gives back one use after another.");
        ImGui::DragFloat("cast time", &a.cast_time, 0.01f, 0.0f, 60.0f, "%.2f s");
        bool still = !a.cast_while_moving;
        if (ImGui::Checkbox("moving breaks the cast", &still)) a.cast_while_moving = !still;
        ImGui::DragFloat("channel for", &a.channel_time, 0.05f, 0.0f, 600.0f, a.channel_time > 0.0f ? "%.2f s" : "no channel");
        ImGui::SetItemTooltip("Above 0: keeps going off while the key is held, this long at most.");
        if (a.channel_time > 0.0f) ImGui::DragFloat("pulse every", &a.channel_period, 0.01f, 0.02f, 60.0f, "%.2f s");
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("What it does", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::DragFloat("damage", &a.damage, 0.2f, 0.0f, 100000.0f, "%.1f");
        input_id("damage type", a.damage_type);
        if (a.targeting == ecs::AbilityTargeting::AreaAroundSelf || a.targeting == ecs::AbilityTargeting::AreaAtAim) {
            ImGui::DragFloat("damage at its edge", &a.falloff, 0.01f, 0.0f, 1.0f, a.falloff < 1.0f ? "%.2f of it" : "all of it");
            ImGui::SetItemTooltip("An explosion's falloff: the share of its damage that reaches the edge of its area (all of it at the centre).");
        }
        ImGui::DragFloat("force", &a.force, 0.1f, -100.0f, 100.0f, a.force != 0.0f ? "%.1f m/s" : "none");
        ImGui::SetItemTooltip("An explosion: throws what has a body (props, the dead, the player) at this speed at its centre and "
                              "knocks people near it down. Below 0 pulls in (a vortex).");
        ImGui::DragFloat("camera shake", &a.shake, 0.01f, 0.0f, 1.0f, a.shake > 0.0f ? "%.2f" : "none");
        ImGui::SetItemTooltip("Shakes the camera of those near it (0..1).");
        ImGui::TreePop();
    }
    draw_effects("To each one reached", a.target_effects, "Add effect##t");
    draw_effects("To the caster", a.self_effects, "Add effect##s");
    // Statuses (gameplay_status.h): on each one reached, on the caster.
    auto statuses = [](const char* title, std::vector<ecs::AbilityDef::StatusPut>& list, const char* add) {
        if (!ImGui::TreeNodeEx(title, ImGuiTreeNodeFlags_DefaultOpen)) return;
        int remove = -1;
        for (size_t i = 0; i < list.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(180.0f);
            input_id("##status", list[i].id);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(90.0f);
            ImGui::DragInt("stacks", &list[i].stacks, 0.1f, 1, 100);
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
            if (!list[i].id.empty() && !ecs::find_status_def(list[i].id)) ImGui::TextDisabled("  (no status with this id is loaded yet)");
            ImGui::PopID();
        }
        if (remove >= 0) list.erase(list.begin() + remove);
        if (ImGui::SmallButton(add)) list.push_back({"status_id", 1});
        ImGui::TreePop();
    };
    statuses("Statuses on each one reached", a.inflict, "Add status##i");
    statuses("Statuses on the caster", a.self_statuses, "Add status##c");
    if (a.targeting != ecs::AbilityTargeting::Aimed && ImGui::TreeNodeEx("Stays a while (a zone)")) {
        ImGui::DragFloat("stays", &a.zone_time, 0.05f, 0.0f, 600.0f, a.zone_time > 0.0f ? "%.2f s" : "no");
        ImGui::SetItemTooltip("Above 0: its area stays this long and goes off again every pulse (damage, effects, statuses).");
        if (a.zone_time > 0.0f) {
            ImGui::DragFloat("pulse every", &a.zone_period, 0.01f, 0.1f, 60.0f, "%.2f s");
            int zh = static_cast<int>(a.zone_hits);
            const char* zhs[] = {"enemies", "the caster's side", "everyone"};
            if (ImGui::Combo("works on", &zh, zhs, 3)) a.zone_hits = static_cast<ecs::AbilityDef::ZoneHits>(zh);
            if (a.targeting == ecs::AbilityTargeting::Self || a.targeting == ecs::AbilityTargeting::Cone)
                ImGui::DragFloat("zone radius", &a.radius, 0.05f, 0.1f, 1000.0f, "%.2f m");
        }
        ImGui::TreePop();
    }
    draw_tag_list("Labels", a.labels);
    ImGui::SetItemTooltip("Free words the game's own rules look for: a perk's `when hit label <word>`, `recharge <word>`.");
    draw_tag_list("Needs tags", a.require_tags);
    draw_tag_list("Blocked by tags", a.block_tags);
    if (a.targeting == ecs::AbilityTargeting::Aimed || a.targeting == ecs::AbilityTargeting::AreaAtAim)
        ImGui::DragFloat("spread", &a.spread, 0.05f, 0.0f, 45.0f, a.spread > 0.0f ? "%.1f deg" : "dead on");
    if (ImGui::TreeNodeEx("Moves the caster")) {
        int mv = static_cast<int>(a.move);
        const char* mvs[] = {"no", "blink (there at once)", "dash", "leap"};
        if (ImGui::Combo("move", &mv, mvs, 4)) a.move = static_cast<ecs::AbilityDef::Move>(mv);
        if (a.move == ecs::AbilityDef::Move::Blink || a.move == ecs::AbilityDef::Move::Dash)
            ImGui::DragFloat("distance", &a.move_a, 0.1f, 0.0f, 200.0f, "%.1f m");
        if (a.move == ecs::AbilityDef::Move::Leap) {
            ImGui::DragFloat("up", &a.move_a, 0.1f, 0.0f, 100.0f, "%.1f m/s");
            ImGui::DragFloat("forward", &a.move_b, 0.1f, 0.0f, 100.0f, "%.1f m/s");
        }
        ImGui::TreePop();
    }
    input_id("vfx", a.vfx);
    ImGui::SetItemTooltip("Its effects: effect blocks named <vfx>_windup, _cast, _trail, _beam, _hit, _area, _self\n"
                          "(else the built-in ones for its damage type). Also handed out with its events.");
}

/// A new skill for the open tree.
ecs::ItemsDoc::Entry new_part(const ecs::DefinitionType& whole, const ecs::ItemsDoc& d) {
    const auto list = whole.list();
    list->read(d.entries.front().text);
    const std::string text = ecs::new_definition_text(whole, list->size() ? list->id(0) : whole.whole_unnamed);
    ecs::ItemsDoc::Entry e = ecs::parse_items_doc(text).entries.front();
    set_id(e, unique_id(d, std::string("new_") + whole.word));
    return e;
}

/// What an .items file can get.
void draw_add_buttons(ItemsPanelState& st) {
    ecs::ItemsDoc& d = st.doc;
    if (ImGui::Button("+ Item")) {
        ecs::ItemsDoc::Entry e;
        e.item.id = unique_id(d, "new_item");
        e.item.name = "New Item";
        d.entries.push_back(e);
        st.selected = static_cast<int>(d.entries.size()) - 1;
    }
    ImGui::SameLine();
    if (ImGui::Button("+ Weapon")) {
        ecs::ItemsDoc::Entry e;
        e.kind = ecs::ItemsDoc::Kind::Weapon;
        e.weapon.id = unique_id(d, "new_weapon");
        e.weapon.name = "New Weapon";
        d.entries.push_back(e);
        st.selected = static_cast<int>(d.entries.size()) - 1;
    }
    ImGui::SameLine();
    if (ImGui::Button("+ Ability")) {
        ecs::ItemsDoc::Entry e;
        e.kind = ecs::ItemsDoc::Kind::Ability;
        e.ability.id = unique_id(d, "new_ability");
        e.ability.name = "New Ability";
        d.entries.push_back(e);
        st.selected = static_cast<int>(d.entries.size()) - 1;
    }
    if (ImGui::Button("+ From template...")) ImGui::OpenPopup("##templates");
    ImGui::SetItemTooltip("Abilities, statuses and perks to start from: they go into this file to rename and tune.");
    if (ImGui::BeginPopup("##templates")) {
        const char* last_group = "";
        for (const auto& t : items_templates()) {
            if (std::strcmp(last_group, t.group) != 0) {
                if (*last_group) ImGui::Separator();
                ImGui::TextDisabled("%s", t.group);
                last_group = t.group;
            }
            if (ImGui::MenuItem(t.title)) {
                std::string base = t.title;
                std::transform(base.begin(), base.end(), base.begin(), [](unsigned char c) {
                    return static_cast<char>(std::isalnum(c) ? std::tolower(c) : '_');
                });
                const std::string id = unique_id(d, base);
                const ecs::ItemsDoc added = ecs::parse_items_doc(items_template_text(t, id));
                for (const auto& e : added.entries) d.entries.push_back(e);
                st.selected = static_cast<int>(d.entries.size() - added.entries.size());
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", t.about);
        }
        ImGui::EndPopup();
    }
}

/// What is in the file, and the buttons for it. `one`: what a file of its own holds.
void draw_list(ItemsPanelState& st, const ecs::DefinitionType* one) {
    ecs::ItemsDoc& d = st.doc;
    ImGui::BeginChild("##items_list", ImVec2(250.0f, 0.0f), ImGuiChildFlags_Borders);
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##filter", "Filter", st.filter, sizeof st.filter);
    if (one) {
        if (one->whole && !d.entries.empty() && ImGui::Button((std::string("+ ") + one->word).c_str())) {
            d.entries.push_back(new_part(*one, d));
            st.selected = static_cast<int>(d.entries.size()) - 1;
        }
    } else {
        draw_add_buttons(st);
    }
    const bool has_sel = !d.entries.empty();
    ImGui::BeginDisabled(!has_sel);
    if (ImGui::Button("Duplicate") && has_sel) {
        ecs::ItemsDoc::Entry e = d.entries[st.selected];
        set_id(e, unique_id(d, e.id() + "_copy"));
        d.entries.insert(d.entries.begin() + st.selected + 1, e);
        ++st.selected;
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete") && has_sel) {
        d.entries.erase(d.entries.begin() + st.selected);
        st.selected = std::max(0, st.selected - 1);
    }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##up", ImGuiDir_Up) && has_sel && st.selected > 0) {
        std::swap(d.entries[st.selected], d.entries[st.selected - 1]);
        --st.selected;
    }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##down", ImGuiDir_Down) && has_sel && st.selected + 1 < static_cast<int>(d.entries.size())) {
        std::swap(d.entries[st.selected], d.entries[st.selected + 1]);
        ++st.selected;
    }
    ImGui::EndDisabled();
    ImGui::Separator();
    std::string f = st.filter;
    std::transform(f.begin(), f.end(), f.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (size_t i = 0; i < d.entries.size(); ++i) {
        const auto& e = d.entries[i];
        std::string label = (e.name().empty() ? e.id() : e.name());
        if (!f.empty()) {
            std::string hay = label + " " + e.id();
            std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (hay.find(f) == std::string::npos) continue;
        }
        ImGui::PushID(static_cast<int>(i));
        const bool clash = id_clashes(d, i);
        if (clash) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
        const std::string row = std::string(e.is_weapon() ? "[weapon] " : e.is_ability() ? "[ability] "
                                            : e.kind == ecs::ItemsDoc::Kind::Text ? "[" + block_kind(e) + "] " : "") + label;
        if (ImGui::Selectable(row.c_str(), st.selected == static_cast<int>(i))) st.selected = static_cast<int>(i);
        if (clash) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s%s", e.id().c_str(), clash ? "  (id empty or used twice)" : "");
        ImGui::PopID();
    }
    ImGui::EndChild();
}

}  // namespace

void draw_items_panel(bool& open, ItemsPanelState& st, DocumentFile* doc) {
    ImGui::SetNextWindowSize(ImVec2(760.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Items", &open)) { ImGui::End(); return; }
    if (doc) draw_document_bar(*doc, "items file");
    ecs::ItemsDoc& d = st.doc;
    const std::filesystem::path file = doc ? ecs::path_of(doc->path) : std::filesystem::path();
    const ecs::DefinitionType*  one  = ecs::definition_type_of(file);
    if (d.entries.empty()) st.selected = 0;
    else st.selected = std::clamp(st.selected, 0, static_cast<int>(d.entries.size()) - 1);

    if (doc && ecs::is_items_file(file)) {
        ImGui::BeginDisabled(doc->dirty);
        if (ImGui::Button("Split into single files")) st.split_requested = true;
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(doc->dirty ? "Save it first." : "Every item, weapon, ability ... gets a file of its own.\nThis file is kept as .items.bak.");
    }
    if (!one || one->whole || d.entries.size() > 1) {
        draw_list(st, one);
        ImGui::SameLine();
    }

    // ---- the selected one --------------------------------------------------
    ImGui::BeginChild("##items_form", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    if (d.entries.empty()) {
        if (!one) ImGui::TextDisabled("No items or weapons yet. Add one with + Item or + Weapon.");
        else {
            ImGui::TextDisabled("Nothing in this file reads as `%s <id>` ... `end`.", one->word);
            if (ImGui::Button("Write a new one")) d = ecs::parse_items_doc(ecs::new_definition_text(*one, ecs::id_for_file(file)));
        }
    } else {
        auto& e = d.entries[st.selected];
        ImGui::PushID(st.selected);
        ImGui::PushItemWidth(-150.0f);
        if (e.is_weapon())       draw_weapon(e.weapon, d);
        else if (e.is_ability()) draw_ability(e.ability);
        else if (e.kind == ecs::ItemsDoc::Kind::Text) {
            // Kept as written (a skill, a status, a perk, an effect): edited as text here.
            const std::string kind = block_kind(e);
            ImGui::TextWrapped("A %s, kept as written. Its words are in docs/systems/STATUSES_AND_PERKS.md "
                               "(statuses, perks), ABILITIES.md (skills), MELEE.md (movesets) and EFFECTS.md (effects).", kind.c_str());
            if (input_multiline("##text", e.text, ImVec2(-1.0f, ImGui::GetTextLineHeight() * 18.0f))) {
                std::istringstream ls(e.text);
                std::string k;
                ls >> k >> e.text_id;   // its id follows the first line
                if (!e.text.empty() && e.text.back() != '\n') e.text += "\n";
            }
            const std::string summary = block_summary(kind, e.text);
            if (!summary.empty()) {
                ImGui::Separator();
                ImGui::TextDisabled("Reads as:");
                ImGui::TextWrapped("%s", summary.c_str());
            }
        }
        else                     draw_item(e.item, d);
        ImGui::PopItemWidth();
        if (id_clashes(d, static_cast<size_t>(st.selected)))
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "The id is empty or used by another entry in this file.");
        if (one && !one->whole && !e.id().empty()) {
            std::string name = ecs::shown_path(file.filename());
            if (name != ecs::file_name_for_id(e.id()) + one->ending)
                ImGui::TextDisabled("The file stays %s: the id is what counts, not the name of the file.", name.c_str());
            if (d.entries.size() > 1)
                ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.4f, 1.0f), "This file should hold one %s only.", one->word);
        }
        ImGui::PopID();
    }
    ImGui::Separator();
    ImGui::TextDisabled("Saving rewrites the file: the comments at the top stay, %s do not.",
                        one && !one->whole ? "those between the lines of a form" : "comments between entries");
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace schizo::editor
