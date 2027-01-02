#include "play_mode.h"

#include "ability_objects.h"
#include "autosave.h"
#include "ecs/gameplay_places.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "open_documents.h"
#include "play_record.h"
#include "play_save.h"
#include "play_settings.h"
#include "play_step.h"
#include "play_test_host.h"
#include "play_ui.h"
#include "play_wind.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_change.h"
#include "scene_playback_manager.h"

#include <spdlog/spdlog.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

void FollowOriginShift(EditorState& st, const glm::vec3& shift) {
    if (shift == glm::vec3(0.0f)) return;
    st.viewport_camera.SetPosition(st.viewport_camera.GetPosition() + shift);
    // The baked navmesh and everything the agents remember about it. Without this
    // an agent walks toward where its goal used to be, over geometry that is no
    // longer under it.
    st.scene_navmesh.translate(shift);
    st.npc_agents.apply_origin_shift(shift);
    if (st.scene_playback_manager) st.scene_playback_manager->ApplyOriginShift(shift);
    if (st.ecs_bridge) schizo::ecs::move_gameplay_places(st.ecs_bridge->world(), shift);
    st.play_changes.ApplyOriginShift(st.editor_scene->GetScene(), shift);
    st.player_weapon.apply_shift(shift);
    st.play_effects.apply_shift(shift);
    st.shot_effects.apply_shift(shift);
    schizo::editor::play_wind().apply_shift(shift);
    for (auto& blast : st.blasts) blast.at += shift;
    for (auto& hit : st.hud_hits) hit.from += shift;
    st.origin_shift += shift;
}

void BeginPlayMode(EditorState& st, const std::shared_ptr<schizo::scene::Scene>& edited) {
    GWS_PROFILE_ZONE("play.begin");
    if (!st.scene_playback_manager || !edited) return;
    if (schizo::editor::play_record().begins_later(st)) return;      // one that is recorded: with the next frame
    auto scene = edited;
    st.undo_redo_manager.FinishOpenEdits();       // a step from before Play, and Stop goes back to after it
    schizo::editor::autosave().before_play([&st] { return UnsavedOf(st, true); });
    st.play_cursor_released_by_escape = false;
    st.game_pause_open = false;
    st.play_contacts.reset();
    st.play_movers.reset();
    st.play_cameras.reset();
    st.play_sequences.reset();
    st.play_joints.reset();
    st.goods_screens.reset();
    st.social_screens.reset();
    st.build_mode.reset(nullptr);
    st.driving.reset();
    st.play_map.reset();
    // Nobody remembers the Play before this one (Stop and Play can be in the same frame).
    st.npc_agents.clear();
    st.melee_play.reset();
    st.locomotion.clear();
    st.player_weapon = {};
    st.shot_effects.clear();
    st.play_effects.clear();
    st.hud_hits.clear();
    st.blasts.clear();
    schizo::editor::play_wind().reset();
    schizo::editor::play_ui().reset();
    st.scene_playback_manager->SetGamePaused(false);
    st.scene_playback_manager->SetUiHasInput(false);
    // Only what is on gets a body, and the player may start far from this camera.
    st.world_streaming.restore_all(scene);
    { GWS_PROFILE_ZONE("play.capture");
      st.play_changes.Capture(scene, st.ecs_bridge); }    // baseline BEFORE play mutates anything
    st.play_gameplay_snapshot.clear();
    st.play_scene_changed = false;
    if (st.ecs_bridge) {
        std::error_code ec;
        const auto snap = std::filesystem::temp_directory_path(ec) / ("gws_play_" + std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()) + ".gameplay");
        {
            GWS_PROFILE_ZONE("play.gameplay_snapshot");
            if (!ec && st.ecs_bridge->save_gameplay(scene, snap.string(), /*for_play=*/true)) st.play_gameplay_snapshot = snap.string();
        }
    }
    scene = schizo::editor::play_record().begin(st, scene);       // a recording may have been made with another one
    const bool started = schizo::editor::StartPlayWorld(scene, st.ecs_bridge, *st.scene_playback_manager, st.scene_navmesh, st.nav_stats);
    if (!started) {
        // Said where the person is looking: with only the log, Play just did nothing.
        const bool no_player = !scene->GetEntityByName("Player");
        const char* why = no_player
            ? "Can't play: this scene has no entity named \"Player\". Add one in the Hierarchy: + Add Entity > Player"
            : "Can't play: the player or its camera could not be set up (see the log)";
        spdlog::warn("Failed to start scene playback -- {}", why);
        st.set_status(why);
        schizo::editor::play_test().problem(why);
        schizo::editor::play_record().end(st);
        if (st.play_origin) { *st.editor_scene = std::move(*st.play_origin); st.play_origin.reset(); }
        st.play_changes.Clear();
        return;
    }
    if (st.ecs_bridge) schizo::editor::play_test().begin(schizo::editor::play_settings().map, *st.ecs_bridge);
    st.undo_redo_manager.BeginPlay();
    if (const size_t n = st.scene_playback_manager->WithoutCollision())
        st.set_status("Playing, but " + std::to_string(n) + (n == 1 ? " object has" : " objects have") + " no collision: the log says why");
    else st.set_status(st.safe_start ? "Playing without scripts -- Tools > Load Scripts and Extensions brings them back"
                  : st.project.escape == "game" ? "Playing -- Esc is the game's; Shift+F1 frees the mouse for the editor"
                                                : "Playing -- Esc or Shift+F1 frees the mouse for the editor");
}

void EndPlayMode(EditorState& st, const std::shared_ptr<schizo::scene::Scene>& scene) {
    GWS_PROFILE_ZONE("play.end");
    if (!st.scene_playback_manager) return;
    schizo::editor::play_test().end();
    st.undo_redo_manager.FinishOpenEdits();       // while the snapshot can say what of it Stop takes back
    st.online_game.end_play();
    schizo::editor::scene_change().end();
    st.play_cursor_released_by_escape = false;
    st.game_pause_open = false;
    // The world goes back to where it is in the file: what is kept of Play, and the
    // camera the editing goes on with, belong there.
    FollowOriginShift(st, st.world_streaming.bring_home(scene));
    // Diff BEFORE stopping: StopPlayback restores the authored transforms, so
    // after it runs the play-end values are gone.
    if (!st.play_origin && st.play_changes.has_baseline() && scene)
        st.pending_play_changes = st.play_changes.Diff(scene, st.ecs_bridge);
    else
        st.pending_play_changes = {};

    if (st.ecs_bridge) schizo::editor::clear_ability_objects(scene, *st.ecs_bridge, *st.scene_playback_manager);
    st.scene_playback_manager->StopPlayback();
    schizo::editor::play_ui().reset();
    st.melee_play.reset();
    st.scene_playback_manager->SetGamePaused(false);
    st.scene_playback_manager->SetUiHasInput(false);
    st.play_loop.end();
    st.nav_cutter.reset();
    auto authored = scene;
    if (st.play_origin) {
        st.script_system.clear();
        *st.editor_scene = std::move(*st.play_origin);
        st.play_origin.reset();
        authored = st.editor_scene->GetScene();
        spdlog::info("Stop: returned to edited scene {}",st.editor_scene->GetSceneFilepath());
        st.scene_navmesh = schizo::ai::NavMesh{};
    }
    st.scene_playback_manager->SetNetClientMode(false);
    if (st.ecs_bridge) st.ecs_bridge->clear_play();
    // The objects are back since StopPlayback; now what their gameplay components were.
    if (authored && st.ecs_bridge && !st.play_gameplay_snapshot.empty())
        st.ecs_bridge->load_gameplay(authored, st.play_gameplay_snapshot);
    if (!st.play_gameplay_snapshot.empty()) {
        std::error_code ignored;
        std::filesystem::remove(st.play_gameplay_snapshot, ignored);
    }
    st.play_gameplay_snapshot.clear();
    st.undo_redo_manager.EndPlay();
    schizo::editor::play_record().end(st);
    if (authored && !authored->GetEntityById(st.selected_entity_id)) st.selected_entity_id = 0;   // only Play had it
    st.play_changes.Clear();
    st.show_play_changes_popup = !st.pending_play_changes.empty();
}

void TogglePlay(EditorState& st) {
    GWS_PROFILE_ZONE("play_mode_toggle");   // its own: it builds the physics world
    if (!st.scene_playback_manager) return;
    const auto scene = st.editor_scene->GetScene();
    if (st.scene_playback_manager->IsPlaying()) EndPlayMode(st, scene);
    else                                        BeginPlayMode(st, scene);
}
