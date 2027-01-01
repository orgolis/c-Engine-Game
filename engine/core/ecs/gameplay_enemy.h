#pragma once

// ============================================================================
// Enemy types: what the creatures and soldiers of one kind have in common.
// ============================================================================
//
//   enemy raider
//     name Raider
//     health 120
//     speed 4.2
//     sight 25 110
//     attack raider_shot
//     range 18
//     drops soldier
//   end
//
// An object in a scene names its type (NpcAgentComponent::type). What it says itself
// counts, everything else is as the file says -- so one changed number changes every
// raider, except the one that has its own.
//
// Two halves. What the AI goes by is on the object's NPC agent, and is put there as soon
// as the file or the object changes (editor/include/enemy_types.h). Health, tags, the
// blade and the loot are gameplay components, and give_enemy_body() puts on what an
// object does not have when it comes into the running game (gameplay_enemy_body.h).

#include "definition_text.h"

#include <cstdint>
#include <string>
#include <vector>

namespace schizo::ecs {

/// An attribute it has besides its health: `stat Mana 60`, `stat Armor 20 100`.
struct EnemyStat {
    std::string attribute;
    float       amount = 0.0f;
    float       most = 0.0f;           // it can rise to this; 0: to the amount
    bool operator==(const EnemyStat&) const = default;
};

struct EnemyDef {
    std::string id;
    std::string name;
    std::string about;
    // ---- what the AI goes by: the same as on an NPC agent ----
    std::string hunts = "Player";
    float sight_range = 20.0f, sight_fov = 100.0f;
    float hearing_range = 35.0f;
    float alert_radius = 15.0f;
    float move_speed = 3.5f;
    float patrol_radius = 8.0f;
    float leash_radius = 50.0f;
    float keep_distance = -1.0f;
    std::string ability;
    std::string behavior;              // a tree (gameplay_behavior.h); empty: what every fighter does
    float attack_range = 0.0f;
    // ---- what it is in the running game ----
    float health = 0.0f;               // 0: the object's own
    std::vector<EnemyStat>   stats;
    std::vector<std::string> tags;
    std::string faction;
    float hurt_radius = 0.6f, hurt_height = 1.0f;
    float poise = 100.0f;
    // ---- one that fights hand to hand ----
    std::string wields;                // a weapon with a moveset ...
    std::string moves;                 // ... or a moveset, with
    float       damage = 30.0f;        //     this damage
    std::string damage_type = "physical";
    float       aggression = 0.6f, defense = 0.35f;
    // ---- when it dies ----
    float       corpse_time = 3.0f;
    std::string drops;                 // a loot table
    bool operator==(const EnemyDef&) const = default;
};

inline const def::Fields& enemy_stat_fields() {
    using D = EnemyStat;
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        def::field<&D::attribute>("", "attribute").names("attribute").required(),
        def::field<&D::amount>("", "amount").drag(0.1f).written(),
        def::field<&D::most>("", "at most").must_be().drag(0.1f).zero("the amount"),
    });
    return f;
}
inline const def::Fields& enemy_fields() {
    using D = EnemyDef;
    using def::field;
    static const auto of     = [](const void* p) -> const D& { return *static_cast<const D*>(p); };
    static const auto lives  = [](const void* p) { return of(p).health > 0.0f; };
    static const auto fights = [](const void* p) { return !of(p).wields.empty() || !of(p).moves.empty(); };
    static const auto fists  = [](const void* p) { return of(p).wields.empty() && !of(p).moves.empty(); };
    static const def::Fields f = def::describe<D>("enemy", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::about>("about", "about").text().hint("What it is, in a sentence."),
            field<&D::behavior>("behaves", "behaves like").names("behavior").hint("What it does when. Empty: it patrols, chases what it notices, searches and goes home."),
        }),
        def::under("Senses", {
            field<&D::hunts>("hunts", "hunts").text().or_kept().hint("The name of an object. Player: any player. $hostile: the nearest of another team."),
            field<&D::sight_range>("sight", "sees").unit("m").range(0, 1000).drag(0.2f),
            field<&D::sight_fov>("sight", "... this wide").unit("deg").range(0, 360).drag(1),
            field<&D::hearing_range>("hearing", "hears shots").unit("m").range(0, 1000).drag(0.2f),
            field<&D::alert_radius>("alert", "calls others within").unit("m").range(0, 1000).drag(0.2f),
        }),
        def::under("Movement", {
            field<&D::move_speed>("speed", "speed").unit("m/s").range(0, 100).drag(0.05f),
            field<&D::patrol_radius>("patrol", "patrols within").unit("m").range(0, 1000).drag(0.2f),
            field<&D::leash_radius>("leash", "gives up a chase after").unit("m").range(0, 10000).drag(0.5f),
            field<&D::keep_distance>("keep", "keeps a distance of").unit("m").range(-1, 1000).drag(0.1f).hint("-1: by its attack."),
        }),
        def::under("Attack", {
            field<&D::ability>("attack", "ability").names("ability"),
            field<&D::attack_range>("range", "from").unit("m").range(0, 1000).drag(0.1f).hint("0: it does not attack."),
        }),
        def::under("Body", {
            field<&D::health>("health", "health").range(0, 1000000).drag(1).at_least(0).zero("the object's own"),
            def::list<&D::stats>("stat", "attribute", &enemy_stat_fields).hint("Armor, Damage, MoveSpeed, resist.fire, or the game's own."),
            field<&D::faction>("side", "faction").names("faction").hint("Who is its enemy then comes from there: hunts $hostile."),
            field<&D::tags>("tag", "tag").names("tag").hint("team.enemy: abilities and scores know it as an enemy."),
            field<&D::hurt_radius>("hurt", "can be hit within").unit("m").range(0, 100).drag(0.01f).show_if(lives),
            field<&D::hurt_height>("hurt", "... up to").unit("m").range(0, 100).drag(0.01f).show_if(lives),
            field<&D::poise>("poise", "poise").range(0, 100000).drag(0.5f).show_if(lives).hint("Used up by blows, it staggers."),
        }),
        def::under("Hand to hand", {
            field<&D::wields>("wields", "wields").names("weapon").hint("A weapon with a moveset: its moves, damage and blade."),
            field<&D::moves>("moves", "moves").names("moveset").show_if([](const void* p) { return of(p).wields.empty(); }).hint("Without a weapon."),
            field<&D::damage>("damage", "damage").range(0, 100000).drag(0.5f).show_if(fists),
            field<&D::damage_type>("damage", "damage type").names("damage type").show_if(fists),
            field<&D::aggression>("aggression", "aggression").drag(0.01f).keep_in(0, 1).show_if(fights).hint("How soon it attacks once in reach, and how long its combos run."),
            field<&D::defense>("defense", "defense").drag(0.01f).keep_in(0, 1).show_if(fights).hint("How often it guards or dodges a swing it sees coming."),
        }),
        def::under("When it dies", {
            field<&D::drops>("drops", "drops").names("loot").show_if(lives),
            field<&D::corpse_time>("corpse", "its body stays").unit("s").range(0, 3600).drag(0.05f).at_least(0).show_if(lives),
        }),
    });
    return f;
}
inline std::vector<EnemyDef> parse_enemies_text(const std::string& text) { return def::read_blocks<EnemyDef>(enemy_fields(), text); }

inline std::vector<EnemyDef>& enemy_def_registry() { static std::vector<EnemyDef> r; return r; }
inline const EnemyDef* find_enemy(const std::string& id) {
    for (const EnemyDef& d : enemy_def_registry()) if (d.id == id) return &d;
    return nullptr;
}

}  // namespace schizo::ecs
