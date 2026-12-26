#pragma once

// ============================================================================
// A saved game holds the world, not only the player (GAM-6).
// ============================================================================
//
// What it keeps is the difference to the scene's file, by permanent ID: what was moved,
// hung under something else, switched on or off, destroyed, what its gameplay components
// have become, what its script keeps, the prefabs that were placed and the loot that lies
// about. So a scene that has been worked on since then still gets its changes.
//
// Loading starts the scene anew and puts the difference on top: nothing of the game that
// was running can be left over. scene_change.h does that, behind its loading picture.
//
// Not in it: shapes a script made itself (its on_start runs again), how fast something was
// moving, and what only passes: effects, statuses, shots in flight.
//
// Files go to saves/<slot>.sav under the project; their form is ecs::PlaySave.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "ecs/gameplay_items.h"
#include "ecs/gameplay_savegame.h"

namespace schizo::scene { class Entity; class Scene; }

namespace schizo::editor {

class EcsSceneBridge;
class ScenePlaybackManager;

/// The slot a game's last state goes to on its own, each time a scene has been entered.
inline constexpr const char* kAutosaveSlot = "autosave";

/// The world as it stands now. `scene_file` is the scene's, empty when it has none yet;
/// `script` says what the script of an object keeps (ScriptSystem::saved).
schizo::ecs::PlaySave save_world(ScenePlaybackManager& play, EcsSceneBridge& bridge,
                                 const std::shared_ptr<schizo::scene::Scene>& scene, const std::string& scene_file,
                                 const std::function<std::string(uint32_t)>& script);

struct LoadedWorld {
    std::unordered_map<uint32_t, std::string> scripts;     // what the scripts of these objects kept
    struct Loot { glm::vec3 position{0.0f}; schizo::ecs::ItemInstance item; };
    std::vector<Loot> loot;
    std::size_t missing = 0;                               // objects the scene does not have any more
};
/// Puts `save` on top of a scene that has just begun to play, its scripts included.
LoadedWorld load_world(const schizo::ecs::PlaySave& save, ScenePlaybackManager& play, EcsSceneBridge& bridge,
                       const std::shared_ptr<schizo::scene::Scene>& scene);

/// What an entity's gameplay components are once effects and statuses have ended: these take
/// their bonus along when they go, and nobody would after loading.
void without_what_passes(schizo::ecs::World& world, schizo::ecs::Entity entity, schizo::ecs::Prefab& captured);

bool write_play_save(const std::string& slot, const schizo::ecs::PlaySave& save, std::string* where = nullptr);
bool read_play_save(const std::string& slot, schizo::ecs::PlaySave& save, std::string* where = nullptr);

}  // namespace schizo::editor
