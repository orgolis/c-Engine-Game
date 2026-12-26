#pragma once

// ============================================================================
// From one scene into another while the game runs (Open Scene), and into a saved game.
// ============================================================================
//
// A script asks (open_scene); the change comes between two frames, once the picture
// that covers it has been on screen. The player's gameplay components (health,
// inventory, quests ...) and the world flags come along. Everything else is what the
// new scene says.
//
//   ask      a script: where to, and beside which object the player appears
//   covered  the loading picture is drawn, the new scene's C++ scripts are built
//   carried  the scene is there, the player has their things; the picture stays until
//            what is near has been loaded
//
// A saved game (world_save.h) comes the same way: its scene starts from the beginning, its
// scripts begin, and then what was saved is put on top.

#include <imgui.h>

#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>

#include "ecs/gameplay_savegame.h"

struct EditorState;                       // editor_state.h

namespace schizo::editor {

class PlayUi;                             // play_ui.h

/// The file a script means: "level2", "level2.scene" and "scenes/level2.scene" are the same.
/// Empty when there is no such scene in the project.
std::string scene_file_named(const std::string& name);

/// Builds the C++ scripts a scene file names, so that they are there when it begins.
/// Takes seconds: for a thread of its own. What is wrong, or nothing.
std::string prepare_scene_scripts(const std::string& scene_file);

class SceneChange {
public:
    SceneChange();
    ~SceneChange();
    /// False when the project has no such scene. Once there, the game saves itself (kAutosaveSlot). The last one asked for counts.
    bool ask(const std::string& scene, const std::string& beside);

    /// Saves the game that runs, or loads one: false when that cannot be. Loading is done
    /// some frames later.
    bool save(EditorState& st, const std::string& slot, std::string* where = nullptr);
    bool load(const std::string& slot, std::string* where = nullptr);
    /// The save that was written or loaded last since Play began; false: there is none.
    bool load_last() { return !last_slot_.empty() && load(last_slot_); }

    /// Something is on its way. The game stands still behind the loading picture, except
    /// while the scripts of a saved game's scene begin.
    bool covering() const { return stage_ != Stage::None && stage_ != Stage::Beginning; }
    bool busy() const { return stage_ != Stage::None; }
    void forget();
    void end() { forget(); last_slot_.clear(); }      // Stop
    /// The loading picture over the game's view: the project's ui/loading.ui, or without one
    /// the scene's name on a dark ground.
    void draw(ImDrawList* out, ImVec2 view_min, ImVec2 view_max);

    /// Each frame, before the game's own work. `near_loaded`: nothing that is near is still
    /// being read. Does the change when its moment has come.
    void frame(EditorState& st, float dt, bool near_loaded);

private:
    enum class Stage : uint8_t { None, Covering, Waiting, Beginning, Loading, Lifting };
    Stage                    stage_ = Stage::None;
    std::string              file_, beside_, title_, last_slot_;
    std::optional<ecs::PlaySave> loading_;      // the saved game that is on its way
    bool                     came_from_save_ = false;
    int                      frames_ = 0;       // that its scripts have had
    float                    cover_ = 0.0f, waited_ = 0.0f;
    std::future<std::string> scripts_;
    std::unique_ptr<PlayUi>  picture_;
};
SceneChange& scene_change();

}  // namespace schizo::editor

/// The scene that plays begins again. False when it cannot; Play has ended then.
bool RestartPlayScene(EditorState& st);

/// The scene that plays goes and `file` plays instead: for Open Scene, and where an online
/// game travels to. In the editor Stop comes back to the scene that was open. False when it
/// cannot be read; Play has ended then.
bool ChangePlayScene(EditorState& st, const std::string& file, bool as_guest);
