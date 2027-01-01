#pragma once

// ============================================================================
// An enemy type in the running game: health, tags, blade and loot.
// ============================================================================
//
// The host calls give_enemy_body() once for each object with a type (the editor's bridge:
// EcsSceneBridge::update_gameplay). It runs in Play only, so none of this is ever written
// into a scene: a file changed later counts for every object that has no value of its own.

#include "gameplay_attributes.h"
#include "gameplay_combat.h"
#include "gameplay_enemy.h"
#include "gameplay_life.h"
#include "gameplay_melee.h"
#include "gameplay_factions.h"
#include "gameplay_tags.h"
#include "world.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace schizo::ecs {

/// This one has been given what its type says, and which components it got that way.
struct EnemyBody {
    std::vector<std::string> gave;
    std::vector<std::string> stats, tags;    // added to attributes and tags of its own
};
/// The running game put this component on, because its type has it.
inline bool given_by_type(World& w, Entity e, const std::string& component) {
    const EnemyBody* b = w.try_get<EnemyBody>(e);
    return b && std::find(b->gave.begin(), b->gave.end(), component) != b->gave.end();
}

/// The attributes and the tags without what the type added to them.
inline AttributeSet own_attributes(World& w, Entity e, AttributeSet all) {
    if (const EnemyBody* b = w.try_get<EnemyBody>(e))
        std::erase_if(all.attributes, [&](const Attribute& a) { return std::find(b->stats.begin(), b->stats.end(), a.name) != b->stats.end(); });
    return all;
}
inline GameplayTags own_tags(World& w, Entity e, GameplayTags all) {
    if (const EnemyBody* b = w.try_get<EnemyBody>(e)) for (const std::string& t : b->tags) all.remove_exact(t);
    return all;
}

/// What an object of this type has in the running game, where it does not have it itself:
/// an attribute of its own counts, a Mortal or Melee Fighter of its own counts whole.
/// Once for each; `type` null: there is no such type, and nothing to give.
inline void give_enemy_body(World& w, Entity e, const EnemyDef* type) {
    if (w.has<EnemyBody>(e)) return;
    EnemyBody body;
    const auto give = [&](const char* name, auto component) {
        if (w.has<decltype(component)>(e)) return;
        w.add<decltype(component)>(e, std::move(component));
        body.gave.push_back(name);
    };
    if (type) {
        const EnemyDef& d = *type;
        if (d.health > 0.0f || !d.stats.empty()) {
            give("Attributes", AttributeSet{});
            auto& attrs = w.get<AttributeSet>(e);
            if (d.health > 0.0f && !attrs.find("Health")) {
                attrs.define("Health", d.health, 0.0f, d.health);
                body.stats.push_back("Health");
            }
            for (const EnemyStat& s : d.stats) {
                if (attrs.find(s.attribute)) continue;
                if (is_bonus_stat(s.attribute)) attrs.define(s.attribute, s.amount, -1000.0f, 1000.0f);
                else                            attrs.define(s.attribute, s.amount, std::min(0.0f, s.amount), std::max(s.amount, s.most));
                body.stats.push_back(s.attribute);
            }
        }
        if (!d.tags.empty()) {
            give("Tags", GameplayTags{});
            auto& tags = w.get<GameplayTags>(e);
            const bool has_team = tags.has("team");
            for (const std::string& t : d.tags) {
                if ((has_team && t.rfind("team.", 0) == 0) || tags.has_exact(t)) continue;
                tags.add(t);
                body.tags.push_back(t);
            }
        }
        if (!d.faction.empty()) give("Faction", Faction{d.faction});
        if (d.health > 0.0f) {
            CombatActor actor;
            actor.poise = actor.max_poise = d.poise;
            actor.hurt_radius = d.hurt_radius;
            actor.hurt_height = d.hurt_height;
            give("Combat Actor", std::move(actor));
            Mortal mortal;
            mortal.corpse_time = d.corpse_time;
            mortal.table = d.drops;
            give("Mortal", std::move(mortal));
        }
        if (!d.wields.empty() || !d.moves.empty()) {
            MeleeFighter fighter;
            fighter.weapon = d.wields;
            fighter.moveset = d.moves;
            fighter.damage = d.damage;
            fighter.damage_type = d.damage_type;
            fighter.aggression = d.aggression;
            fighter.defense = d.defense;
            give("Melee Fighter", std::move(fighter));
        }
    }
    w.add<EnemyBody>(e, std::move(body));
}

}  // namespace schizo::ecs
