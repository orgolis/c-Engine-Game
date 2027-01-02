#include "editor_commands.h"

#include "edit_commands.h"
#include "editor_scene.h"
#include "account_window.h"
#include "editor_state.h"
#include "nav_bake.h"
#include "open_documents.h"
#include "play_mode.h"
#include "profiler/profiler.h"
#include "scene_playback_manager.h"

#include <spdlog/spdlog.h>

#include <functional>
#include <string>

void SetWorldStreaming(EditorState& st, bool on) {
    const auto scene = st.editor_scene->GetScene();
    st.world_streaming.set_enabled(on);
    if (!on) {
        st.world_streaming.restore_all(scene);
        FollowOriginShift(st, st.world_streaming.bring_home(scene));
    }
    st.set_status(on ? "World streaming on -- cells follow the camera" : "World streaming off -- every object is back");
}

void AddEditorCommands(EditorState& st) {
    GWS_PROFILE_ZONE("commands.register");
    auto& cmds = st.commands;
    const auto playing = [&st] { return st.scene_playback_manager && st.scene_playback_manager->IsPlaying(); };
    const auto window  = [&st, &cmds](const char* title, bool EditorState::* shown) {
        cmds.add(title, "Window", "", [&st, shown] { st.*shown = !(st.*shown); });
    };

    cmds.add("New Scene", "File", "Ctrl+N", [&st] { NewScene(st); });
    cmds.add("Save Scene", "File", "Ctrl+S", [&st] { SaveCurrentScene(st, st.window); });
    cmds.add("Save Scene As...", "File", "Ctrl+Shift+S", [&st] { SaveSceneAs(st, st.window); });
    cmds.add("Open Scene", "File", "Ctrl+O", [&st] { OpenSceneFromDialog(st); });
    AddEditCommands(st);

    cmds.add("Play", "Run", "", [&st, playing] { if (!playing()) BeginPlayMode(st, st.editor_scene->GetScene()); });
    cmds.add("Stop", "Run", "", [&st, playing] { if (playing()) EndPlayMode(st, st.editor_scene->GetScene()); });

    window("Recordings of Play", &EditorState::show_recordings);
    window("Check Project", &EditorState::show_project_check);

    cmds.add("Bake Navmesh", "Tools", "", [&st] {
        st.nav_stats = schizo::editor::bake_navmesh_from_scene(st.editor_scene->GetScene(), st.scene_navmesh);
    });
    cmds.add("Toggle World Streaming", "Tools", "", [&st] { SetWorldStreaming(st, !st.world_streaming.enabled()); });
    cmds.add("Toggle Snapping", "Tools", "hold Ctrl", [&st] { st.snap.enabled = !st.snap.enabled; });
    cmds.add("Toggle Relative Snapping", "Tools", "", [&st] { st.snap.relative = !st.snap.relative; });
    cmds.add("Reload Editor Extensions", "Script", "", [&st] {
        if (st.safe_start) {
            st.set_status("Opened without editor extensions: Tools > Load Scripts and Extensions");
            return;
        }
        st.extensions.reload_all(st.commands, st.extension_api);
        st.set_status(std::to_string(st.extensions.extensions().size()) + " editor extension(s) loaded");
    });

    window("Toggle Scene Hierarchy", &EditorState::show_scene_hierarchy);
    window("Toggle Inspector", &EditorState::show_inspector);
    window("Toggle Asset Browser", &EditorState::show_asset_browser);
    window("Toggle Logic Graph", &EditorState::show_logic_script);
    window("Toggle Audio Mixer", &EditorState::show_audio_mixer);
    window("Toggle Extensions", &EditorState::show_extensions);
    window("Toggle Post-Processing", &EditorState::show_post_processing);
    window("Material Graph", &EditorState::show_material_graph);
    window("Level Tools", &EditorState::show_level_tools);
    window("Timeline", &EditorState::show_timeline);
    window("UI Designer", &EditorState::show_ui_designer);
#ifdef _WIN32      // (elsewhere there is no safe place to keep a sign-in yet: online/account.cpp)
    window("Account and Groups", &EditorState::show_account);
    window("Changes (Git)", &EditorState::show_project_git);
#endif
    window("Animation State Machine", &EditorState::show_anim_graph);
    window("VFX Stack", &EditorState::show_vfx_stack);
    cmds.add("Graphics Settings", "Window", "", [&st] { st.show_post_processing = st.focus_post_processing = true; });
    spdlog::info("[palette] {} commands registered", cmds.size());
}
