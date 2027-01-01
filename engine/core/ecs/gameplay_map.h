#pragma once

// ============================================================================
// The map, and what the game tells its player: markers, damage numbers, notices,
// how an item compares with the one that is worn.
// ============================================================================
//
// World Map on any object of a scene gives the scene a map: its middle is the object's place.
// Map Marker shows an object on it. Game HUD on the player turns on the numbers over what is
// hit, the notices ("+3 Wood") and the comparison on an item's card. What they look like is
// editor/src/play_map.cpp; the rules here need no picture.

#include "gameplay_attributes.h"
#include "gameplay_inventory.h"
#include "gameplay_loadout.h"
#include "gameplay_progression.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace schizo::ecs {

/// The scene's map.
struct WorldMap {
    std::string picture;            // the project's own (north up); "": drawn from what stands in the scene
    float width = 0.0f, depth = 0.0f;   // metres it covers, x and z; 0: the whole scene
    float from_height = 0.0f;       // drawn from this far above the object (under a roof); 0: from above everything
    float range = 60.0f;            // the minimap: metres from its middle to its edge
    bool  minimap = true;           // the engine's own minimap in the corner
};
/// An object on the map.
struct MapMarker {
    std::string name;               // under it on the big map, a {text.name} too
    std::string icon;               // a picture; "": a dot
    float r = 1.0f, g = 0.8f, b = 0.3f;
    bool  at_edge = true;           // on the minimap's edge when it is further away
    float within = 0.0f;            // only this near to the player; 0: always
};
/// What the game tells this player.
struct GameHud {
    enum Numbers { None = 0, Own = 1, All = 2 };
    int  damage_numbers = Own;      // over what loses health: nobody's, the player's own hits, everybody's
    bool notices = true;            // what came into the bag, a new level
    bool compare = true;            // an item's card says what would change
};

// ---- the map ------------------------------------------------------------------

/// What a map shows: `at` (x, z) in its middle, `range` metres from there to its nearer edge,
/// turned so that `heading` (radians, 0 looks to -z: north) is up.
struct MapView {
    glm::vec2 at{0.0f};
    float range = 60.0f, heading = 0.0f;
};
/// From the world to the map: 1 is the nearer edge, x to the right, y down.
inline glm::vec2 to_map(const MapView& v, glm::vec2 world) {
    const glm::vec2 d = (world - v.at) / std::max(v.range, 0.01f);
    const float c = std::cos(v.heading), s = std::sin(v.heading);
    return {c * d.x + s * d.y, -s * d.x + c * d.y};
}
inline glm::vec2 from_map(const MapView& v, glm::vec2 p) {
    const float c = std::cos(v.heading), s = std::sin(v.heading);
    return v.at + glm::vec2(c * p.x - s * p.y, s * p.x + c * p.y) * v.range;
}
/// Pulls `p` onto a map that reaches to `half` (1 in its shorter direction), or a round one.
/// True: it lay outside.
inline bool pull_onto_map(glm::vec2& p, glm::vec2 half, bool round) {
    const float out = round ? glm::length(p) / std::min(half.x, half.y) : std::max(std::abs(p.x) / half.x, std::abs(p.y) / half.y);
    if (out <= 1.0f) return false;
    p /= out;
    return true;
}
/// Which way somebody looks, for MapView::heading.
inline float map_heading(glm::vec3 forward) {
    return std::abs(forward.x) + std::abs(forward.z) < 1e-5f ? 0.0f : std::atan2(forward.x, -forward.z);
}

// ---- notices --------------------------------------------------------------------

/// Everything a player has, by id: bag, worn, in hand. (So putting something on is no news.)
inline std::map<std::string, int> everything_of(World& w, Entity e) {
    std::map<std::string, int> all;
    const auto add = [&](const ItemInstance& it) { if (!it.def_id.empty()) all[it.def_id] += std::max(1, it.quantity); };
    if (const auto* bag = w.try_get<Inventory>(e)) for (const auto& it : bag->items) add(it);
    if (const auto* worn = w.try_get<Equipment>(e)) for (const auto& s : worn->slots) add(s.item);
    if (const auto* guns = w.try_get<WeaponLoadout>(e))
        for (const auto& s : guns->slots) if (!s.weapon_id.empty()) ++all[s.item.def_id.empty() ? s.weapon_id : s.item.def_id];
    return all;
}
/// What `now` has more of than `before`.
inline std::vector<std::pair<std::string, int>> gained(const std::map<std::string, int>& before, const std::map<std::string, int>& now) {
    std::vector<std::pair<std::string, int>> out;
    for (const auto& [id, n] : now) {
        const auto had = before.find(id);
        const int more = n - (had == before.end() ? 0 : had->second);
        if (more > 0) out.emplace_back(id, more);
    }
    return out;
}

// ---- comparing ------------------------------------------------------------------

struct Difference { std::string what; float by = 0.0f; bool better = true; };

inline void add_difference(std::vector<Difference>& out, const std::string& what, float by, bool more_is_better = true) {
    if (std::abs(by) < 0.005f) return;
    out.push_back({what, by, (by > 0.0f) == more_is_better});
}
/// What changes when `it` is worn in place of `worn` (null: nothing is).
inline std::vector<Difference> compare_items(const ItemInstance& it, const ItemInstance* worn) {
    std::vector<std::pair<std::string, float>> sums;
    const auto add = [&](const ItemInstance& from, float sign) {
        for (const auto& m : item_modifiers(from)) {
            const auto at = std::find_if(sums.begin(), sums.end(), [&](const auto& s) { return s.first == m.attribute; });
            if (at == sums.end()) sums.emplace_back(m.attribute, m.amount * sign); else at->second += m.amount * sign;
        }
    };
    add(it, 1.0f);
    if (worn) add(*worn, -1.0f);
    std::vector<Difference> out;
    for (const auto& [what, by] : sums) add_difference(out, what, by);
    return out;
}
inline std::vector<Difference> compare_weapons(const WeaponDef& it, const WeaponDef& held) {
    std::vector<Difference> out;
    add_difference(out, "Damage", it.damage * static_cast<float>(std::max(1, it.pellets)) - held.damage * static_cast<float>(std::max(1, held.pellets)));
    if (!it.melee && !held.melee) {
        add_difference(out, "RPM", it.rpm - held.rpm);
        add_difference(out, "Magazine", static_cast<float>(it.mag_size - held.mag_size));
        add_difference(out, "Range", it.range - held.range);
    }
    return out;
}
/// "Armor +5   Speed -1", the better ones green and the worse ones red.
inline std::string difference_text(const std::vector<Difference>& all) {
    std::string out;
    for (const auto& d : all) {
        char n[32];
        if (std::abs(d.by - std::round(d.by)) < 0.05f) std::snprintf(n, sizeof n, "%+.0f", d.by);
        else std::snprintf(n, sizeof n, "%+.1f", d.by);
        if (!out.empty()) out += "   ";
        out += d.what + (d.better ? " <c=0.45,0.9,0.5>" : " <c=1,0.45,0.4>") + n + "</>";
    }
    return out;
}
/// The line on the card of something in the player's bag or in a shop ("": it cannot be worn, it is
/// what is worn, or the player's Game HUD does not want it).
inline std::string compare_line(World& w, Entity player, const ItemInstance& it) {
    const auto* hud = w.valid(player) ? w.try_get<GameHud>(player) : nullptr;
    if (!hud || !hud->compare) return {};
    std::vector<Difference> all;
    std::string with;
    if (const auto* gun = find_weapon(it.def_id)) {
        const auto* guns = w.try_get<WeaponLoadout>(player);
        const int at = guns ? guns->current : -1;
        const auto* held = at >= 0 && at < static_cast<int>(guns->slots.size()) ? find_weapon(guns->slots[static_cast<std::size_t>(at)].weapon_id) : nullptr;
        if (!held || held == gun) return {};
        all = compare_weapons(*gun, *held);
        with = held->name;
    } else {
        const auto* d = find_item(it.def_id);
        if (!d || d->equip_slot.empty()) return {};
        const auto* eq = w.try_get<Equipment>(player);
        const auto* worn = eq ? equipped_in(*eq, d->equip_slot) : nullptr;
        all = compare_items(it, worn);
        with = worn ? carried_name(worn->def_id) : std::string();
    }
    if (all.empty()) return {};
    return (with.empty() ? std::string("Worn: ") : "Instead of " + with + ": ") + difference_text(all);
}

// ---- saved ------------------------------------------------------------------------

inline void serialize_world_map(const void* obj, std::vector<uint8_t>& out) {
    const auto& m = *static_cast<const WorldMap*>(obj);
    detail::put_str(out, m.picture);
    for (const float v : {m.width, m.depth, m.from_height, m.range}) detail::put_f32(out, v);
    detail::put_i32(out, m.minimap ? 1 : 0);
}
inline void deserialize_world_map(void* obj, const uint8_t* data, size_t n) {
    auto& m = *static_cast<WorldMap*>(obj);
    m = WorldMap{};
    const uint8_t* p = data; const uint8_t* e = data + n;
    int32_t flags = 1;
    if (detail::get_str(p, e, m.picture) && detail::get_f32(p, e, m.width) && detail::get_f32(p, e, m.depth) && detail::get_f32(p, e, m.from_height) &&
        detail::get_f32(p, e, m.range) && detail::get_i32(p, e, flags)) m.minimap = (flags & 1) != 0;
    m.range = std::clamp(m.range, 1.0f, 100000.0f);
}
inline void serialize_map_marker(const void* obj, std::vector<uint8_t>& out) {
    const auto& m = *static_cast<const MapMarker*>(obj);
    detail::put_str(out, m.name); detail::put_str(out, m.icon);
    for (const float v : {m.r, m.g, m.b, m.within}) detail::put_f32(out, v);
    detail::put_i32(out, m.at_edge ? 1 : 0);
}
inline void deserialize_map_marker(void* obj, const uint8_t* data, size_t n) {
    auto& m = *static_cast<MapMarker*>(obj);
    m = MapMarker{};
    const uint8_t* p = data; const uint8_t* e = data + n;
    int32_t flags = 1;
    if (detail::get_str(p, e, m.name) && detail::get_str(p, e, m.icon) && detail::get_f32(p, e, m.r) && detail::get_f32(p, e, m.g) &&
        detail::get_f32(p, e, m.b) && detail::get_f32(p, e, m.within) && detail::get_i32(p, e, flags)) m.at_edge = (flags & 1) != 0;
}
inline void serialize_game_hud(const void* obj, std::vector<uint8_t>& out) {
    const auto& h = *static_cast<const GameHud*>(obj);
    detail::put_i32(out, h.damage_numbers);
    detail::put_i32(out, (h.notices ? 1 : 0) | (h.compare ? 2 : 0));
}
inline void deserialize_game_hud(void* obj, const uint8_t* data, size_t n) {
    auto& h = *static_cast<GameHud*>(obj);
    h = GameHud{};
    const uint8_t* p = data; const uint8_t* e = data + n;
    int32_t numbers = h.damage_numbers, flags = 3;
    if (detail::get_i32(p, e, numbers)) detail::get_i32(p, e, flags);
    h.damage_numbers = std::clamp(numbers, 0, 2);
    h.notices = (flags & 1) != 0;
    h.compare = (flags & 2) != 0;
}
}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::WorldMap)
    GWS_REFLECT_FIELD(width)
    GWS_REFLECT_FIELD(depth)
    GWS_REFLECT_FIELD(from_height)
    GWS_REFLECT_FIELD(range)
    GWS_REFLECT_FIELD(minimap)
GWS_REFLECT_END()
GWS_REFLECT_BEGIN(schizo::ecs::MapMarker)
    GWS_REFLECT_FIELD(name)
    GWS_REFLECT_FIELD(icon)
    GWS_REFLECT_FIELD(r)
    GWS_REFLECT_FIELD(g)
    GWS_REFLECT_FIELD(b)
    GWS_REFLECT_FIELD(at_edge)
    GWS_REFLECT_FIELD(within)
GWS_REFLECT_END()
GWS_REFLECT_BEGIN(schizo::ecs::GameHud)
    GWS_REFLECT_FIELD(damage_numbers)
    GWS_REFLECT_FIELD(notices)
    GWS_REFLECT_FIELD(compare)
GWS_REFLECT_END()

namespace schizo::ecs {
inline void register_map_components() {
    register_authorable(with_names<WorldMap>(make_authorable_custom<WorldMap>("World Map", &serialize_world_map, &deserialize_world_map)));
    register_authorable(with_names<MapMarker>(make_authorable_custom<MapMarker>("Map Marker", &serialize_map_marker, &deserialize_map_marker)));
    register_authorable(with_names<GameHud>(make_authorable_custom<GameHud>("Game HUD", &serialize_game_hud, &deserialize_game_hud)));
}

}  // namespace schizo::ecs
