#pragma once

// ============================================================================
// Small things of a game that runs: where its saves go, the message across the
// view, the camera's shaking. Saving itself is in world_save.h.
// ============================================================================

#include "ecs/gameplay_savegame.h"
#include "ecs/gameplay_inventory.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "scene_playback_manager.h"

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <algorithm>
#include <string>

namespace schizo::editor {

/// The message across the game view (Show Message): the text and until when.
struct PlayMessage {
    std::string text;
    double      until = 0.0;   // play time
};
inline PlayMessage& play_message() { static PlayMessage m; return m; }

/// How hard the Play camera shakes now (0..1, "trauma"): explosions and Shake
/// Camera add to it, it settles by itself; the view turns and moves by its square.
inline float& play_camera_shake() { static float t = 0.0f; return t; }
inline void add_camera_shake(float amount) {
    float& t = play_camera_shake();
    t = std::min(1.0f, t + std::max(0.0f, amount));
}

/// Where saves go when not the project's saves/ folder: an exported game sets
/// its per-player folder (<config>/games/<project>/saves).
inline std::string& play_save_dir_override() { static std::string d; return d; }

/// While a recording is played back: its own saves, and never the player's.
inline std::string& play_save_aside() { static std::string d; return d; }

/// saves/<slot>.sav, the slot reduced to letters, digits, '-' and '_'.
inline std::string play_save_path(const std::string& slot) {
    std::string s;
    for (char c : slot)
        s += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
    if (s.empty()) s = "quick";
    // GWS_SAVE_DIR puts saves elsewhere (tests keep them out of the project).
    if (!play_save_aside().empty()) return play_save_aside() + "/" + s + ".sav";
    const char* dir = std::getenv("GWS_SAVE_DIR");
    if (dir && *dir) return std::string(dir) + "/" + s + ".sav";
    if (!play_save_dir_override().empty()) {
        std::error_code ec;
        std::filesystem::create_directories(play_save_dir_override(), ec);
        return play_save_dir_override() + "/" + s + ".sav";
    }
    return "saves/" + s + ".sav";
}

namespace play_save_detail {
// The player's and the world flags' entities carry the engine's own keys.
inline void ensure_keys(ScenePlaybackManager& play, EcsSceneBridge& bridge) {
    namespace ecs = schizo::ecs;
    ecs::World& w = bridge.world();
    const auto flags = static_cast<ecs::Entity>(bridge.world_flags_holder());
    if (w.valid(flags) && !w.has<ecs::SaveId>(flags)) w.add<ecs::SaveId>(flags, ecs::SaveId{ecs::kSaveKeyWorldFlags});
    if (auto* pl = play.GetPlayerEntity()) {
        const uint32_t id = bridge.ecs_entity_id(pl->GetTransform());
        const auto e = static_cast<ecs::Entity>(id);
        if (id != kNoEcsEntity && w.valid(e) && !w.has<ecs::SaveId>(e)) w.add<ecs::SaveId>(e, ecs::SaveId{ecs::kSaveKeyPlayer});
    }
}
}  // namespace play_save_detail

/// Runs `fill`, which writes what the player held into their gameplay components. Attributes the
/// project has got since then stay as they are, and items without rolled values get theirs.
template <class F>
void with_new_attributes(schizo::ecs::World& world, schizo::ecs::Entity player, F&& fill) {
    namespace ecs = schizo::ecs;
    ecs::AttributeSet defaults;
    if (world.valid(player) && !ecs::project_stats().bands.empty())
        if (const auto* attrs = world.try_get<ecs::AttributeSet>(player)) defaults = *attrs;
    fill();
    if (!world.valid(player)) return;
    if (auto* attrs = world.try_get<ecs::AttributeSet>(player))
        for (const auto& a : defaults.attributes)
            if (!attrs->find(a.name)) attrs->define(a.name, a.base, a.min, a.max);
    ecs::initialize_item_rolls(world, player);
}

}  // namespace schizo::editor
