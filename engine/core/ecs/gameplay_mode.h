#pragma once

// ============================================================================
// Game modes: the rules of one way to play online, written once.
// ============================================================================
//
//   gamemode duel
//     name PvP Duel
//     scene scenes/duel_arena.scene
//     players 2
//     rounds 3
//     health 150
//   end
//
// config/multiplayer.ini says which modes the menu has, by number. One that names a type
// (`mode.2.type=duel`) has its rules from here; a line of its own in the config counts
// before them, and a mode without a type is as the config says (docs/systems/ONLINE_PLAY.md).

#include "definition_text.h"

#include <glm/vec3.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <vector>

namespace schizo::ecs {

struct GameModeDef {
    std::string id;
    std::string name;
    std::string scene;
    std::string objective;
    int   players = 2;
    glm::vec3 guest_offset = glm::vec3(0.0f);
    // ---- those who fall ----
    float respawn_seconds = 0.0f, wipe_seconds = 0.0f;
    // ---- a duel ----
    int   rounds_to_win = 0;
    float arena_radius = 0.0f;
    int   health = 0, skill_points = 0;
    // ---- one that can be won ----
    std::string victory_flag, victory_text;
    bool operator==(const GameModeDef&) const = default;
};

inline const def::Fields& game_mode_fields() {
    using D = GameModeDef;
    using def::field;
    static const auto duel = [](const void* p) { return static_cast<const D*>(p)->rounds_to_win > 0; };
    static const auto together = [](const void* p) { return static_cast<const D*>(p)->rounds_to_win <= 0; };
    static const auto won  = [](const void* p) { return together(p) && !static_cast<const D*>(p)->victory_flag.empty(); };
    static const def::Fields f = def::describe<D>("gamemode", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text().hint("Shown to the players."),
            field<&D::scene>("scene", "scene").text().names("scene"),
            field<&D::objective>("objective", "objective").text().hint("Shown on the HUD."),
            field<&D::players>("players", "players").drag(0.05f).keep_in(2, 32),
            field<&D::guest_offset>("guest_offset", "a guest appears at").unit("m").drag(0.05f).all_three().hint("Seen from where the host appears."),
        }),
        def::under("Those who fall", {
            field<&D::respawn_seconds>("respawn", "come back after").unit("s").range(0, 3600).drag(0.1f).zero("never").show_if(together),
            field<&D::wipe_seconds>("wipe", "all down: back after").unit("s").range(0, 3600).drag(0.1f).zero("never").show_if(together),
        }),
        def::under("A duel", {
            field<&D::rounds_to_win>("rounds", "rounds to win").range(0, 100).drag(0.05f).zero("no duel").hint("Players fight each other, in rounds."),
            field<&D::arena_radius>("arena", "arena reaches").unit("m").range(0, 10000).drag(0.5f).zero("everywhere").show_if(duel).hint("Outside it the round is lost."),
            field<&D::health>("health", "health").range(0, 1000000).drag(1).zero("the player's own").show_if(duel),
            field<&D::skill_points>("skill_points", "skill points").range(0, 1000).drag(0.1f).show_if(duel),
        }),
        def::under("Winning", {
            field<&D::victory_flag>("victory", "won with the flag").names("world flag").show_if(together).hint("A flag of the world that a script or a graph sets."),
            field<&D::victory_text>("victory_text", "then it says").text().show_if(won),
        }),
    });
    return f;
}
inline std::vector<GameModeDef> parse_game_modes_text(const std::string& text) { return def::read_blocks<GameModeDef>(game_mode_fields(), text); }

inline std::vector<GameModeDef>& game_mode_registry() { static std::vector<GameModeDef> r; return r; }
inline const GameModeDef* find_game_mode(const std::string& id) {
    for (const GameModeDef& d : game_mode_registry()) if (d.id == id) return &d;
    return nullptr;
}

/// The rules of one mode of config/multiplayer.ini. `line`: what the config says after
/// `mode.<n>.<word>=`, null where it says nothing -- then the mode's type counts.
template <class Line> GameModeDef game_mode_of(const Line& line) {
    GameModeDef m;
    if (const std::string* type = line("type"))
        if (const GameModeDef* d = find_game_mode(*type)) m = *d;
    const auto text   = [&](const char* word, std::string& v) { if (const std::string* s = line(word)) v = *s; };
    const auto number = [&](const char* word, auto& v) { if (const std::string* s = line(word)) v = static_cast<std::decay_t<decltype(v)>>(std::atoi(s->c_str())); };
    text("scene", m.scene);
    text("title", m.name);
    text("objective", m.objective);
    text("victory_flag", m.victory_flag);
    text("victory_text", m.victory_text);
    number("players", m.players);
    number("rounds_to_win", m.rounds_to_win);
    number("health", m.health);
    number("skill_points", m.skill_points);
    number("arena_radius", m.arena_radius);
    number("respawn_seconds", m.respawn_seconds);
    number("wipe_seconds", m.wipe_seconds);
    if (const std::string* s = line("guest_offset")) std::sscanf(s->c_str(), "%f,%f,%f", &m.guest_offset.x, &m.guest_offset.y, &m.guest_offset.z);
    m.players = std::clamp(m.players, 2, 32);
    return m;
}

}  // namespace schizo::ecs
