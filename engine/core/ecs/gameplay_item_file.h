#pragma once

// ============================================================================
// F5 · Item-definition data files — author items as DATA, not code.
// ============================================================================
//
// One thing is one block of text, `item <id>` to `end`. A file of its own holds
// one of them (`potion_hp.item`, `rifle.weapon`), an older `.items` file any
// number of any kind: the blocks read the same. This file says which fields an
// item, a weapon and a skill have; the readers, the writers and the form in the
// editor follow from that (definition_text.h). Which kinds of files there are, and
// how a project's are found and registered, is gameplay_definitions.h (included at
// the end).
//
//   # comments start with '#'
//   item potion_hp
//     name Health Potion
//     kind consumable          # misc|weapon|armor|consumable|material|currency
//     rarity 0
//     max_stack 10
//     weight 0.1
//     on_use Health 40         # apply an instant effect (attribute, amount) on use
//     about Restores 40 health # a line for the player (inventory screens)
//     casts frag               # used: this ability goes off from the view (grenades)
//   end
//
//   item sword_iron
//     name Iron Sword
//     kind weapon
//     slot weapon              # equip slot ("" = not equippable)
//     weight 3
//     mod AttackPower 12       # equipped modifier (attribute, amount)
//     tag weapon.sword         # granted while equipped
//     affix AttackPower 3 5 of Might   # rollable affix: attribute min max name...
//     set guardian             # set id (for set bonuses)
//   end

#include "definition_text.h"
#include "gameplay_items.h"
#include "gameplay_weapons.h"
#include "gameplay_ability_cast.h"
#include "gameplay_perks.h"   // status and perk blocks
#include "gameplay_melee.h"   // moveset blocks
#include "gameplay_skills.h"
#include "vfx/effects.h"   // effect blocks: what guns and abilities look like

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace schizo::ecs {

inline const char* item_kind_name(ItemKind k) {
    switch (k) {
        case ItemKind::Weapon:     return "weapon";
        case ItemKind::Armor:      return "armor";
        case ItemKind::Consumable: return "consumable";
        case ItemKind::Material:   return "material";
        case ItemKind::Currency:   return "currency";
        default:                   return "misc";
    }
}

/// What using an item does: `on_use Health 25`.
inline const def::Fields& on_use_fields() {
    static const def::Fields f = def::describe<EffectModifier>("", std::vector<def::Field>{
        def::field<&EffectModifier::attribute>("", "attribute").names("attribute").required(),
        def::field<&EffectModifier::magnitude>("", "amount").drag(0.5f).written(),
    });
    return f;
}
/// Each is an effect with one modifier; the file and the form are about the modifiers.
inline def::Field on_use_list() {
    using Effects = std::vector<GameplayEffect>;
    def::Field f = def::list<&ItemDef::on_use>("on_use", "when used", &on_use_fields);
    static const auto find = [](const void* v, std::size_t i, std::size_t& effect, std::size_t& modifier) {
        const Effects& all = *static_cast<const Effects*>(v);
        for (effect = 0; effect < all.size(); ++effect) {
            if (i < all[effect].modifiers.size()) break;
            i -= all[effect].modifiers.size();
        }
        modifier = i;
    };
    f.list.size = [](const void* v) {
        std::size_t n = 0;
        for (const GameplayEffect& e : *static_cast<const Effects*>(v)) n += e.modifiers.size();
        return n;
    };
    f.list.at = [](void* v, std::size_t i) -> void* {
        std::size_t e = 0, m = 0;
        find(v, i, e, m);
        return &(*static_cast<Effects*>(v))[e].modifiers[m];
    };
    f.list.insert = [](void* v, std::size_t i) -> void* {
        Effects& all = *static_cast<Effects*>(v);
        std::size_t e = 0, m = 0;
        find(v, i, e, m);
        return &all.insert(all.begin() + static_cast<std::ptrdiff_t>(e), make_instant("Use", "", 0.0f))->modifiers[0];
    };
    f.list.erase = [](void* v, std::size_t i) {
        Effects& all = *static_cast<Effects*>(v);
        std::size_t e = 0, m = 0;
        find(v, i, e, m);
        auto& mods = all[e].modifiers;
        mods.erase(mods.begin() + static_cast<std::ptrdiff_t>(m));
        if (mods.empty()) all.erase(all.begin() + static_cast<std::ptrdiff_t>(e));
    };
    f.list.swap = [](void* v, std::size_t a, std::size_t b) {
        std::size_t ea = 0, ma = 0, eb = 0, mb = 0;
        find(v, a, ea, ma);
        find(v, b, eb, mb);
        Effects& all = *static_cast<Effects*>(v);
        std::swap(all[ea].modifiers[ma], all[eb].modifiers[mb]);
    };
    return f;
}
inline const def::Fields& affix_fields() {
    static const def::Fields f = def::describe<ItemAffix>("", std::vector<def::Field>{
        def::field<&ItemAffix::attribute>("", "attribute").names("attribute"),
        def::field<&ItemAffix::min_roll>("", "from").drag(0.1f).written(),
        def::field<&ItemAffix::max_roll>("", "to").drag(0.1f).written(),
        def::field<&ItemAffix::name>("", "name").text().hint("Behind the item's name: of Might"),
    });
    return f;
}

inline const def::Fields& item_fields() {
    using D = ItemDef;
    using def::field;
    using def::list;
    static const def::Fields f = [] {
        def::Fields d = def::describe<D>("item", {
            def::under(nullptr, {
                field<&D::name>("name", "name").text(),
                field<&D::kind>("kind", "kind").one_of({{"misc", "misc"}, {"weapon", "weapon"}, {"armor", "armor"},
                                                        {"consumable", "consumable"}, {"material", "material"}, {"currency", "currency"}}),
                field<&D::rarity>("rarity", "rarity").range(0, 20),
                field<&D::max_stack>("max_stack", "max stack").range(1, 100000).word_for(-1, "unlimited"),
                field<&D::weight>("weight", "weight").range(0, 10000).drag(0.01f),
                field<&D::value>("value", "value").range(0, 1e7f).drag(0.1f).hint("What it is worth: the base of its price."),
                field<&D::equip_slot>("slot", "equip slot").names("slot", "(not worn)").hint("Where it is worn: weapon, head, chest ..."),
                field<&D::set_id>("set", "set").names("set", "(not part of a set)"),
            }),
            def::under("Tags while equipped", {field<&D::granted_tags>("tag", "tag").names("tag")}),
            def::under("Bonuses while equipped", {list<&D::modifiers>("mod", "bonus", &attribute_amount_fields<ItemModifier>)}),
            def::under("When used", {on_use_list()}),
            def::under(nullptr, {
                field<&D::cast_ability>("casts", "casts").names("ability").hint("An ability that goes off from the view when it is used (a grenade)."),
                field<&D::description>("about", "about").text().hint("A line for the player (inventory screens)."),
                field<&D::icon>("icon", "icon").text().names("image").hint("The picture in inventory cells: assets/icons/potion.png"),
            }),
            def::under("Random bonuses (affixes)", {list<&D::affix_pool>("affix", "affix", &affix_fields)}),
        });
        d.begin = nullptr;   // an item without a name has none
        return d;
    }();
    return f;
}

/// The `item` blocks in a text (forgiving: lines it does not know are left alone).
inline std::vector<ItemDef> parse_items_text(const std::string& text) { return def::read_blocks<ItemDef>(item_fields(), text); }

// Weapon blocks in the same files:
//
//   weapon rifle
//     name Assault Rifle
//     fire auto                # semi | auto | burst
//     damage 22 kinetic
//     rpm 650
//     magazine 30
//     reload 2.1
//     spread 0.6               # degrees, hip fire at rest
//     bloom 0.35 5             # per shot, at most
//     recoil 0.8 0.4           # degrees up, degrees sideways (+/-)
//     aim 0.75 0.3             # field of view while aiming, spread while aiming
//     range 150
//     tracer 3                 # every 3rd round
//     impact 0.12              # mark size where it hits the world
//     flash                    # muzzle flash
//   end
inline const def::Fields& weapon_rating_fields() {
    using R = WeaponRating;
    static const def::Fields f = def::describe<R>("", std::vector<def::Field>{
        def::field<&R::label>("", "label").required().hint("What the game's screens call it."),
        def::field<&R::field>("", "sets").required().one_of({{"damage", "damage"}, {"reload", "reload"}, {"draw", "draw"}, {"aim_time", "time to aim"},
                                                             {"range", "range"}, {"reach", "reach"}, {"recoil", "recoil"}, {"bloom", "bloom"}, {"zoom", "zoom"}}),
        def::field<&R::points>("", "points").required().range(0, 100),
        def::field<&R::at_zero>("", "at 0").required().drag(0.1f).hint("The value with no points ..."),
        def::field<&R::at_max>("", "at 100").required().drag(0.1f).hint("... and with all of them."),
    });
    return f;
}

inline const def::Fields& weapon_fields() {
    using D = WeaponDef;
    using def::field;
    static const auto is_blade = [](const void* p) { return static_cast<const D*>(p)->melee; };
    static const auto gripped = [](const void* p) { return !static_cast<const D*>(p)->grip_bone.empty(); };
    static const def::Fields f = [] {
        def::Fields d = def::describe<D>("weapon", {
            def::under("Ratings", {def::list<&D::ratings>("rated", "rating", &weapon_rating_fields).only_if([](const void* p) {
                const auto& r = *static_cast<const WeaponRating*>(p);
                return r.at_zero >= 0 && r.at_max >= 0 && std::isfinite(r.at_zero) && std::isfinite(r.at_max);
            }).hint("Points from 0 to 100 that set one of the values below.")}),
            def::under(nullptr, {
                field<&D::name>("name", "name").text(),
                field<&D::icon>("icon", "icon").text().names("image").hint("The picture in inventory cells: assets/icons/rifle.png"),
                field<&D::fire_mode>("fire", "fire").one_of({{"semi", "single shots"}, {"auto", "automatic"}, {"burst", "burst"}}).written(),
                field<&D::burst>("burst", "rounds per burst").range(1, 20)
                    .show_if([](const void* p) { return static_cast<const D*>(p)->fire_mode == FireMode::Burst; }),
            }),
            def::under("Damage and ammunition", {
                field<&D::damage>("damage", "damage").range(0, 100000).drag(0.1f).rated("damage").written(),
                field<&D::damage_type>("damage", "damage type").names("damage type"),
                field<&D::rpm>("rpm", "rounds per minute").range(1, 6000).drag(1).written(),
            }),
            def::under("Blade (melee)", {
                field<&D::melee>("melee", "a blade (melee)").then([](void* p) { static_cast<D*>(p)->mag_size = 0; })
                    .hint("Swung, not fired: without a moveset, one swing at all in front within its reach and arc."),
                field<&D::melee_reach>("melee", "reach").unit("m").range(0.1f, 20).drag(0.02f).rated("reach").show_if(is_blade),
                field<&D::melee_arc>("melee", "arc").unit("deg").range(1, 360).drag(1).show_if(is_blade),
                field<&D::moveset>("moveset", "moveset").names("moveset", "(none: one swing)")
                    .hint("Its moves: attacks that chain, a charged heavy, a roll, a guard, a parry, the reactions.\nHeld, fire is the light attack, aim the heavy."),
                field<&D::blade_hilt>("blade", "edge from (hilt)").unit("m").range(-10, 10).drag(0.005f)
                    .hint("Where its edge runs, in the weapon model's own space: what it sweeps through is hit.")
                    .show_if([](const void* p) { return !static_cast<const D*>(p)->moveset.empty(); }),
                field<&D::blade_tip>("blade", "edge to (tip)").unit("m").range(-10, 10).drag(0.005f).written_with_it()
                    .show_if([](const void* p) { return !static_cast<const D*>(p)->moveset.empty(); }),
                field<&D::camera>("camera", "camera while held").one_of({{"", "as it is (a moveset: orbit)"}, {"first", "first person"},
                                                                         {"third", "third person (over the shoulder)"}, {"orbit", "orbit (third person)"}})
                    .hint("Orbit: the mouse turns the camera round the player, who turns to where it goes."),
            }),
            def::under("Damage and ammunition", {
                field<&D::mag_size>("magazine", "magazine").range(0, 10000).written(),       // (behind `melee`, which empties it)
                field<&D::draw_time>("draw", "draw").unit("s").range(0, 5).drag(0.01f).rated("draw").hint("From switching to it until it fires."),
                field<&D::reload_time>("reload", "reload").unit("s").range(0, 30).drag(0.01f).rated("reload"),
                field<&D::pellets>("pellets", "pellets").range(1, 64).hint("More than 1: a shotgun."),
            }),
            def::under("Accuracy and recoil", {
                field<&D::spread_deg>("spread", "spread").unit("deg").range(0, 45).drag(0.01f).written(),
                field<&D::spread_bloom>("bloom", "bloom per shot").unit("deg").range(0, 20).drag(0.01f).rated("bloom"),
                field<&D::spread_max>("bloom", "bloom at most").unit("deg").range(0, 90).drag(0.05f),
                field<&D::bloom_recovery>("bloom", "bloom recovery").unit("deg/s").range(0, 200).drag(0.05f),
                field<&D::recoil_pitch>("recoil", "recoil up").unit("deg").range(0, 30).drag(0.01f).rated("recoil"),
                field<&D::recoil_yaw>("recoil", "recoil sideways").unit("deg").range(0, 30).drag(0.01f),
            }),
            def::under("Aiming", {
                field<&D::ads_fov_scale>("aim", "view while aiming").range(0.1f, 1).drag(0.01f).rated("zoom")
                    .hint("Field of view as a share of normal: 0.5 zooms in twice."),
                field<&D::ads_spread>("aim", "spread while aiming").range(0, 1).drag(0.01f).hint("As a share of the spread from the hip."),
                field<&D::ads_time>("aim", "time to aim").unit("s").range(0, 2).drag(0.005f).rated("aim_time"),
            }),
            def::under("Damage and ammunition", {
                field<&D::range>("range", "range").unit("m").range(0.1f, 100000).drag(0.5f).rated("range"),
                field<&D::projectile_speed>("projectile", "projectile speed").unit("m/s").range(0, 10000).drag(1).zero("hits at once"),
            }),
            def::under("Effects", {
                field<&D::tracer_every>("tracer", "tracer every").range(0, 100).zero("none").hint("A visible tracer every Nth round."),
                field<&D::tracer_color>("tracer", "tracer colour").color().all_three()
                    .show_if([](const void* p) { return static_cast<const D*>(p)->tracer_every > 0; }),
                field<&D::impact_size>("impact", "impact mark").unit("m").range(0, 5).drag(0.005f).zero("none"),
                field<&D::muzzle_flash>("flash", "muzzle flash"),
            }),
            def::under("Damage and ammunition", {
                field<&D::ammo_item>("ammo", "ammunition item").names("item", "(own reserve)")
                    .hint("The reserve is what the inventory has of this item."),
            }),
            def::under("In the hand", {
                field<&D::hold>("hold", "held as").one_of({{"", "rifle (two hands)"}, {"rifle", "rifle"}, {"pistol", "pistol"}, {"melee", "melee"}})
                    .hint("A character's clips for it are <state>_<hold>: aim_pistol=..."),
                field<&D::grip_bone>("grip", "grip bone").names("bone", "(weapon_socket)").hint("The bone of the character that holds it."),
                field<&D::grip_pos>("grip", "grip position").unit("m").drag(0.005f).all_three().show_if(gripped),
                field<&D::grip_rot>("grip", "grip turned").unit("deg").drag(0.5f).all_three().show_if(gripped),
                field<&D::model>("model", "model").names("model").hint("The gun in first person: assets/models/rifle.glb (no spaces in the path)."),
                field<&D::view_offset>("view", "from the eye").unit("m").drag(0.005f).hint("Right, up, forward."),
                field<&D::view_angles>("view", "turned").unit("deg").drag(0.5f).hint("Yaw, pitch, roll."),
            }),
        });
        d.finish = [](void* p) { apply_weapon_ratings(*static_cast<D*>(p)); };
        d.worked_out = [](const void* p, const def::Field& v) {
            if (!v.rated_as) return false;
            for (const WeaponRating& r : static_cast<const D*>(p)->ratings) if (r.field == v.rated_as) return true;
            return false;
        };
        // blade x y z  x y z (hilt, tip), or blade from to (along the model's +Y)
        d.reads = [](void* p, const def::Field& first, std::istringstream& line) {
            if (std::string(first.line) != "blade") return false;
            WeaponDef& w = *static_cast<D*>(p);
            float v[6] = {0, 0, 0, 0, 0, 0};
            int n = 0;
            while (n < 6 && (line >> v[n])) ++n;
            if (n >= 6) { w.blade_hilt = glm::vec3(v[0], v[1], v[2]); w.blade_tip = glm::vec3(v[3], v[4], v[5]); }
            else if (n >= 2) { w.blade_hilt = glm::vec3(0, v[0], 0); w.blade_tip = glm::vec3(0, v[1], 0); }
            return true;
        };
        return d;
    }();
    return f;
}
inline std::vector<WeaponDef> parse_weapons_text(const std::string& text) { return def::read_blocks<WeaponDef>(weapon_fields(), text); }

// Skill blocks: one node of a skill tree each.
//
//   skill hunter_frost
//     name Frost Nova
//     tree hunter              # which tree it belongs to (Set Skill Tree)
//     cost 1                   # skill points
//     requires hunter_fire     # learned first (one line each)
//     unlocks frost_nova       # an ability put on the Ability Bar when learned
//     grant Health 25          # a lasting bonus to an attribute
//     tag perk.frost           # a gameplay tag the player gains
//   end
inline const def::Fields& skill_fields() {
    using D = std::pair<std::string, SkillNode>;    // its tree, and it
    using N = SkillNode;
    using def::field;
    static const def::Fields f = [] {
        def::Fields d = def::describe<D>("skill", {
            def::under(nullptr, {
                field<&D::second, &N::name>("name", "name").text(),
                field<&D::first>("tree", "tree").names("tree", "(default)").hint("The skill tree it belongs to (Set Skill Tree)."),
                field<&D::second, &N::cost>("cost", "cost").unit("points").range(0, 100),
                field<&D::second, &N::prerequisites>("requires", "requires").names("skill").hint("Skills to learn first."),
                field<&D::second, &N::abilities>("unlocks", "unlocks").names("ability").hint("Abilities put on the Ability Bar when it is learned."),
            }),
            def::under("Lasting bonuses", {def::list<&D::second, &N::grants>("grant", "bonus", &attribute_amount_fields<StatGrant>)}),
            def::under("Tags", {field<&D::second, &N::granted_tags>("tag", "tag").names("tag")}),
            def::under(nullptr, {
                field<&D::second, &N::about>("about", "about").text().hint("What it does, in a sentence (the tree's detail)."),
                field<&D::second, &N::col>("pos", "column").drag(0.05f).hint("Its place in a drawn tree; below 0: found from what it requires."),
                field<&D::second, &N::row>("pos", "row").drag(0.05f).must_be(),
            }),
        });
        d.id     = [](void* p) { return &static_cast<D*>(p)->second.id; };
        d.begin  = [](void* p) { auto& n = static_cast<D*>(p)->second; n.name = n.id; };
        d.finish = [](void* p) { if (auto& tree = static_cast<D*>(p)->first; tree.empty()) tree = "default"; };
        return d;
    }();
    return f;
}
inline std::vector<std::pair<std::string, SkillNode>> parse_skills_text(const std::string& text) {
    return def::read_blocks<std::pair<std::string, SkillNode>>(skill_fields(), text);
}

// ---- one of them as a block of its own ------------------------------------------
inline std::string item_def_text(const ItemDef& d)       { return def::block_text(item_fields(), &d); }
inline std::string weapon_def_text(const WeaponDef& d)   { return def::block_text(weapon_fields(), &d); }
inline std::string ability_def_text(const AbilityDef& d) { return def::block_text(ability_fields(), &d); }

// An example of each of the kinds most games begin with.
inline const char* item_file_template() {
    return "# Item definitions (.items). One 'item <id>' block per item; the editor\n"
           "# loads every .items file under the project at startup / on reload.\n"
           "\n"
           "item my_potion\n"
           "  name My Potion\n"
           "  kind consumable\n"
           "  max_stack 10\n"
           "  weight 0.1\n"
           "  on_use Health 25\n"
           "end\n"
           "\n"
           "weapon my_rifle\n"
           "  name My Rifle\n"
           "  fire auto\n"
           "  damage 20 kinetic\n"
           "  rpm 600\n"
           "  magazine 30\n"
           "  spread 0.6\n"
           "  bloom 0.35 5\n"
           "  recoil 0.8 0.4\n"
           "  aim 0.75 0.3\n"
           "  tracer 3\n"
           "  impact 0.12\n"
           "  flash\n"
           "end\n"
           "\n"
           "ability my_firebolt\n"
           "  name Firebolt\n"
           "  cost Mana 15\n"
           "  cooldown 2\n"
           "  cast 0.4\n"
           "  target aimed\n"
           "  range 30\n"
           "  damage 35 fire\n"
           "  vfx firebolt\n"
           "end\n"
           "\n"
           "item my_sword\n"
           "  name My Sword\n"
           "  kind weapon\n"
           "  slot weapon\n"
           "  weight 3\n"
           "  mod AttackPower 10\n"
           "  affix AttackPower 2 4 of Power\n"
           "end\n";
}

}  // namespace schizo::ecs

#include "gameplay_definitions.h"   // the table of file types, and the loader: they need the readers above
