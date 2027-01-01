#pragma once

// ============================================================================
// An NPC agent and its enemy type (ecs/gameplay_enemy.h).
// ============================================================================
//
// An agent that names a type has only its own values in the scene file. The others are
// the type's: they are put into the agent's fields, so whoever reads the agent finds the
// right number and need not know of types.
//
// Which values are its own is NpcAgentComponent::own, a bit for each entry of
// kEnemyValues and the words behind them. A value that differs from the type's
// without its bit (code has set it) is written like one of its own.

#include "ecs/gameplay_enemy.h"
#include "npc_agent_component.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>

namespace schizo::editor {

struct EnemyValue {
    const char* key;                                  // as in the scene file: NPCAGENT.<key>
    float schizo::scene::NpcAgentComponent::* on;     // the agent's
    float schizo::ecs::EnemyDef::*            of;     // the type's
};
inline constexpr EnemyValue kEnemyValues[] = {
    {"sight_range", &schizo::scene::NpcAgentComponent::sight_range, &schizo::ecs::EnemyDef::sight_range},
    {"sight_fov_deg", &schizo::scene::NpcAgentComponent::sight_fov_deg, &schizo::ecs::EnemyDef::sight_fov},
    {"move_speed", &schizo::scene::NpcAgentComponent::move_speed, &schizo::ecs::EnemyDef::move_speed},
    {"patrol_radius", &schizo::scene::NpcAgentComponent::patrol_radius, &schizo::ecs::EnemyDef::patrol_radius},
    {"attack_range", &schizo::scene::NpcAgentComponent::attack_range, &schizo::ecs::EnemyDef::attack_range},
    {"alert_radius", &schizo::scene::NpcAgentComponent::alert_radius, &schizo::ecs::EnemyDef::alert_radius},
    {"leash_radius", &schizo::scene::NpcAgentComponent::leash_radius, &schizo::ecs::EnemyDef::leash_radius},
    {"keep_distance", &schizo::scene::NpcAgentComponent::keep_distance, &schizo::ecs::EnemyDef::keep_distance},
    {"hearing_range", &schizo::scene::NpcAgentComponent::hearing_range, &schizo::ecs::EnemyDef::hearing_range},
};
struct EnemyWord {
    const char* key;
    std::string schizo::scene::NpcAgentComponent::* on;
    std::string schizo::ecs::EnemyDef::*            of;
};
inline constexpr EnemyWord kEnemyWords[] = {
    {"target_name", &schizo::scene::NpcAgentComponent::target_name, &schizo::ecs::EnemyDef::hunts},
    {"ability", &schizo::scene::NpcAgentComponent::ability, &schizo::ecs::EnemyDef::ability},
    {"behavior", &schizo::scene::NpcAgentComponent::behavior, &schizo::ecs::EnemyDef::behavior},
};
inline constexpr std::size_t kEnemyNumbers  = std::size(kEnemyValues);
inline constexpr std::size_t kEnemyTarget   = kEnemyNumbers;          // the words, behind the numbers
inline constexpr std::size_t kEnemyAbility  = kEnemyNumbers + 1;
inline constexpr std::size_t kEnemyBehavior = kEnemyNumbers + 2;
inline constexpr std::size_t kEnemyAll      = kEnemyNumbers + std::size(kEnemyWords);

inline const char* enemy_value_name(std::size_t i) { return i < kEnemyNumbers ? kEnemyValues[i].key : kEnemyWords[i - kEnemyNumbers].key; }
/// Do two agents have the same one?
inline bool same_enemy_value(const schizo::scene::NpcAgentComponent& a, const schizo::scene::NpcAgentComponent& b, std::size_t i) {
    return i < kEnemyNumbers ? a.*kEnemyValues[i].on == b.*kEnemyValues[i].on : a.*kEnemyWords[i - kEnemyNumbers].on == b.*kEnemyWords[i - kEnemyNumbers].on;
}
/// Where a line `NPCAGENT.<key>` says a value the type has, too; else kEnemyAll.
inline std::size_t enemy_value_at(const std::string& key) {
    std::size_t i = 0;
    while (i < kEnemyAll && key != enemy_value_name(i)) ++i;
    return i;
}
inline constexpr std::uint32_t enemy_bit(std::size_t i) { return std::uint32_t{1} << i; }

/// Is this value of the agent what the type says?
inline bool same_as_type(const schizo::scene::NpcAgentComponent& a, const schizo::ecs::EnemyDef& d, std::size_t i) {
    if (i < kEnemyNumbers) return a.*kEnemyValues[i].on == d.*kEnemyValues[i].of;
    return a.*kEnemyWords[i - kEnemyNumbers].on == d.*kEnemyWords[i - kEnemyNumbers].of;
}
inline void take_from_type(schizo::scene::NpcAgentComponent& a, const schizo::ecs::EnemyDef& d, std::size_t i) {
    if (i < kEnemyNumbers) a.*kEnemyValues[i].on = d.*kEnemyValues[i].of;
    else                   a.*kEnemyWords[i - kEnemyNumbers].on = d.*kEnemyWords[i - kEnemyNumbers].of;
}

/// Its own value: the scene file has a line for it. One that differs from what the agent
/// was given counts, too.
inline bool is_own_value(const schizo::scene::NpcAgentComponent& a, std::size_t i) {
    if (a.type.empty() || (a.own & enemy_bit(i))) return true;
    const schizo::ecs::EnemyDef* d = a.given == schizo::ecs::definitions_version() ? schizo::ecs::find_enemy(a.type) : nullptr;
    return d && !same_as_type(a, *d, i);
}
/// The types have been read anew since it was given its values.
inline bool type_is_newer(const schizo::scene::NpcAgentComponent& a) {
    return !a.type.empty() && a.given != schizo::ecs::definitions_version();
}
/// What is not its own becomes the type's. Without such a type everything stays as it is.
inline void follow_type(schizo::scene::NpcAgentComponent& a) {
    a.given = a.type.empty() ? 0 : schizo::ecs::definitions_version();
    const schizo::ecs::EnemyDef* d = a.type.empty() ? nullptr : schizo::ecs::find_enemy(a.type);
    for (std::size_t i = 0; d && i < kEnemyAll; ++i)
        if (!(a.own & enemy_bit(i))) take_from_type(a, *d, i);
}
/// Gives an agent a type (or none: ""). What somebody has set on it stays its own.
inline void set_enemy_type(schizo::scene::NpcAgentComponent& a, const std::string& type) {
    const schizo::scene::NpcAgentComponent fresh;
    std::uint32_t own = 0;
    for (std::size_t i = 0; i < kEnemyAll; ++i) {
        if (a.type.empty() ? !same_enemy_value(a, fresh, i) : is_own_value(a, i)) own |= enemy_bit(i);
    }
    a.type = type;
    a.own  = type.empty() ? 0 : own;
    follow_type(a);
}
/// After an edit: what is another value now than in `before` is its own from here on.
inline void keep_edited(schizo::scene::NpcAgentComponent& a, const schizo::scene::NpcAgentComponent& before) {
    if (a.type.empty()) return;
    for (std::size_t i = 0; i < kEnemyAll; ++i)
        if (!same_enemy_value(a, before, i)) a.own |= enemy_bit(i);
}
/// Back to what the type says.
inline void drop_own_value(schizo::scene::NpcAgentComponent& a, std::size_t i) {
    a.own &= ~enemy_bit(i);
    if (const schizo::ecs::EnemyDef* d = schizo::ecs::find_enemy(a.type)) take_from_type(a, *d, i);
}

/// The Inspector's fields for it: the type, and which values are the object's own.
/// True when something changed.
bool draw_enemy_type(schizo::scene::NpcAgentComponent& agent);
/// The ability it attacks with, chosen from those there are.
bool draw_agent_ability(schizo::scene::NpcAgentComponent& agent);
/// What it does when, chosen from the project's behaviours.
bool draw_agent_behavior(schizo::scene::NpcAgentComponent& agent);

}  // namespace schizo::editor
