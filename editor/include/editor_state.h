#pragma once

// ============================================================================
// EditorState: what the editor's windows share. There is one, in main().
// ============================================================================

#include <vulkan/vulkan.h>

#include "ai/navmesh.h"
#include "anim_graph.h"
#include "asset_browser_panel.h"
#include "asset_import_dialog.h"
#include "asset_inspector.h"
#include "assets/asset_watcher.h"
#include "command_palette.h"
#include "console_panel.h"
#include "document_bar.h"
#include "ecs/gameplay_camera.h"
#include "edit_coalescer.h"
#include "editor_extensions.h"
#include "editor_scene.h"
#include "field_edits.h"
#include "game_export.h"
#include "items_panel.h"
#include "jobs/task_runner.h"
#include "level_tools.h"
#include "locomotion_clip.h"
#include "material_graph.h"
#include "melee_play.h"
#include "nav_bake.h"
#include "nav_cut.h"
#include "net_session.h"
#include "node_canvas.h"
#include "npc_agents.h"
#include "object_clipboard.h"
#include "online_game.h"
#include "open_project.h"
#include "particle_emitter_cache.h"
#include "play_effects.h"
#include "play_contacts.h"
#include "goods_screens.h"
#include "play_social.h"
#include "play_building.h"
#include "play_vehicles.h"
#include "play_map.h"
#include "play_cameras.h"
#include "play_joints.h"
#include "play_sequences.h"
#include "play_movers.h"
#include "play_loop.h"
#include "play_mode_changes.h"
#include "player_abilities.h"
#include "player_weapon.h"
#include "project.h"
#include "scene_playback_manager.h"
#include "script_api_editor.h"
#include "script_system.h"
#include "sequence.h"
#include "shader_compile_service.h"
#include "snapping.h"
#include "terminal_panel.h"
#include "terrain_component.h"
#include "timeline_panel.h"
#include "ui_designer.h"
#include "transform_gizmo.h"
#include "selection.h"
#include "group_drag.h"
#include "undo_redo_manager.h"
#include "unsaved_question.h"
#include "vfx_stack_panel.h"
#include "viewport_camera.h"
#include "vulkan/shader_hot_reload.h"
#include "water_settle.h"
#include "world_streaming.h"

#include <imgui.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

struct GLFWwindow;
enum class TerrainTool : int;             // terrain_brushes.h
namespace gws::audio { class AudioEngine; }
namespace schizo::editor { class EcsSceneBridge; class MaterialAssetCache; class AssetMeshCache; }


struct EditorState {
    schizo::editor::EditorScene* editor_scene = nullptr;

    bool show_scene_hierarchy = true;
    bool show_inspector = true;
    bool show_asset_browser = true;
    bool show_logic_script = false;  // .lgraph logic script editor
    bool logic_break_active = false;       // a logic script is stopped at a breakpoint
    bool logic_break_paused_play = false;  // ... and that is what paused the game
    bool show_viewport = true;
    // F11 (or the Full screen button): the game view fills the screen -- the
    // window full screen on its monitor, the Viewport over everything, no
    // panels, no toolbar. F11 again puts it back where it was docked.
    bool         game_fullscreen    = false;
    bool         fullscreen_redock  = false;   // dock the Viewport back next frame
    unsigned int viewport_dock_id   = 0;       // where it was docked
    int          saved_window[4]    = {0, 0, 0, 0};
    const char*  saved_ini_filename = nullptr; // no layout saved while full screen
    bool         request_fullscreen_toggle = false;
    // True when the Viewport panel is on screen THIS frame: open, not
    // collapsed, not a background tab. Set by ShowViewport (which runs before
    // the frame is recorded); the 3D frame is skipped when nothing shows it.
    bool viewport_drawn = true;
    bool show_demo_window = false;
    bool show_post_processing = true;   // closable Post-Processing dock panel
    bool focus_post_processing = false; // ...to the front: the graphics settings are its first part
    bool show_terminal = true;          // embedded OS shell terminal panel
    bool show_output = true;            // editor log output console panel
    bool show_audio_mixer = false;      // Audio Mixer panel (Phase 4.9)

    // Set only when Escape releases play-mode mouse capture. Keeping this
    // separate from the playback manager's generic capture flag means a game
    // can still release the cursor for its own UI without the editor treating
    // the next click as a request to jump back into mouse-look.
    bool play_cursor_released_by_escape = false;
    // An exported game whose project has no pause menu of its own (escape is
    // not "game"): Esc opens the engine's -- Resume / Quit -- never the editor's
    // "click to resume".
    bool game_pause_open = false;

    // Transient status line shown over the viewport (mesh apply/import result etc).
    std::string status_message;
    double      status_message_time = 0.0;   // ImGui::GetTime() when last set
    void set_status(const std::string& m) { status_message = m; status_message_time = ImGui::GetTime(); }
    // The Inspector's "Save the graph it runs": that entity (Play does it), -1 none.
    int64_t save_graph_of = -1;
    // Blasts (an ability with `knockdown`, the knock-near test): where, how far they
    // knock down, how hard, and the frame they went off (seen by the characters for
    // two frames, whichever runs first).
    struct Blast { glm::vec3 at{0.0f}; float reach = 0.0f; float strength = 1.0f; uint64_t frame = 0; };
    std::vector<Blast> blasts;

    // The persistent ECS bridge (set in main). Lets the inspector author gameplay
    // components on an entity's authoritative ECS entity (F1/F2).
    schizo::editor::EcsSceneBridge* ecs_bridge = nullptr;

    // The audio engine (set in main), for the same reason as ecs_bridge. The
    // Inspector needs the mix-bus NAMES to offer a routing dropdown, and the
    // Audio Mixer panel edits the very same table -- there is one bus table in
    // the process, owned by the Mixer, so the panel and the sounds can never
    // disagree about what "SFX" means.
    gws::audio::AudioEngine* audio = nullptr;

    // What the left mouse button does on the terrain that is selected (terrain_brushes.h), and
    // its brushes, for the toolbar over the viewport and for the Inspector.
    TerrainTool terrain_tool{};            // none
    int   terrain_brush_mode     = 0;      // schizo::scene::TerrainBrush
    float terrain_brush_step     = 2.0f;   // Terrace: height of one step
    float terrain_brush_noise    = 4.0f;   // Noise: size of a bump
    float terrain_brush_talus    = 0.8f;   // Erode: the steepest slope that holds
    // Where the stroke began: Flatten goes to that height, Ramp runs from there.
    float terrain_stroke_start_x = 0.0f, terrain_stroke_start_z = 0.0f, terrain_stroke_start_h = 0.0f;
    // Whole-terrain tools.
    float terrain_gen_height     = 30.0f;
    float terrain_gen_feature    = 60.0f;
    int   terrain_gen_seed       = 1;
    char  terrain_heightmap_path[260] = "assets/heightmap.pgm";
    float terrain_import_lo      = 0.0f, terrain_import_hi = 50.0f;
    float terrain_brush_radius   = 6.0f;   // world units
    float terrain_brush_strength = 0.5f;   // per stroke-application
    float terrain_brush_falloff  = 0.6f;   // 0 hard edge .. 1 soft

    float terrain_river_width    = 3.0f;
    float terrain_river_depth    = 1.5f;
    int   terrain_river_bed      = 0;      // W6.3: the bed's shape across (RiverBed)
    bool  terrain_river_carve    = true;
    int   terrain_river_count    = 0;      // for naming them
    // Water tool (0.9.25): 0 draw a river point by point, 1 a lake to a chosen
    // level, 2 follow the water downhill from a click (the old way).
    int   water_mode             = 0;
    std::vector<glm::vec2> water_draw_pts;   // the river being drawn (terrain-local x, z)
    uint32_t water_draw_terrain  = 0;
    float water_lake_depth       = 3.0f;     // the level above the ground clicked
    bool  water_lake_to_rim      = true;     // ...or up to where the hollow would spill
    uint32_t water_lake_entity   = 0;        // the last lake made: its Level slider moves it
    uint32_t water_lake_terrain  = 0;
    glm::vec2 water_lake_seed    = glm::vec2(0.0f);
    float water_lake_level       = 0.0f;
    float water_lake_level_before = 0.0f;
    bool  water_draw_finish      = false;   // the toolbar's Finish, done in the viewport code
    bool  water_lake_level_commit = false;  // the level slider let go: one undo step
    // Ends placed in water (W4.1): per drawn point, the level of the water it
    // was snapped into (world; NaN: on land) and that water's name.
    std::vector<float>       water_draw_snap_level;
    std::vector<std::string> water_draw_snap_name;
    std::vector<glm::vec2>   water_draw_snap_pt;   // ...and where it went in (terrain-local); only the ends use it
    float river_drag_snap_level  = std::numeric_limits<float>::quiet_NaN();   // an end handle dragged into water
    std::string river_drag_snap_name;
    int   river_drag_snap_still  = -1, river_drag_snap_river = -1;   // which (CollectSnapWater order)
    // The water as the renderer last built it, for what is drawn over it and for Settle water.
    std::shared_ptr<const schizo::scene::water::WaterField> water_field;
    // Water tool overlays (W4.5): current arrows, depth colours, where rivers join.
    bool  water_show_flow  = false;
    bool  water_show_depth = false;
    bool  water_show_joins = true;
    // Settle water (W4.6): a run in the background, baked when it ends.
    struct SettleJob {
        std::atomic<float> progress{0.0f};
        std::atomic<bool>  stop{false}, done{false};
        schizo::scene::water::SettledFlow result;
        double ms = 0.0;
        const void* scene = nullptr;   // the scene it ran on: another one loaded since gets nothing
        bool by_itself = false;
    };
    bool     settle_keep = true;       // again by itself after a change
    std::shared_ptr<const schizo::scene::water::WaterField> settle_seen;   // the field looked at last
    const void* settle_scene = nullptr;
    uint64_t settle_shape = 0, settle_done = 0;    // what its water and ground come to: now, and when it ran
    double   settle_since = 0.0;                   // when that last changed
    std::shared_ptr<SettleJob> settle_job;
    // Editing a river's path in the viewport (0.9.22): round handles on the
    // selected river; a drag moves the path around the handle with a soft
    // falloff, and on release the bed is cut along where it moved.
    int   river_edit_point       = -1;     // the handle chosen (path index)
    bool  river_dragging         = false;
    bool  river_carve_on_edit    = true;
    uint32_t river_drag_terrain  = 0;
    glm::vec2 river_drag_from    = glm::vec2(0.0f);
    std::vector<glm::vec4> river_path_before;
    std::vector<float>     river_heights_before;
    // Terrain stamps and splines (terrain_stamp_tools.h): the one chosen, and a drag of its
    // handle in the viewport.
    int   stack_sel_stamp        = -1;
    int   stack_sel_spline       = -1;
    int   stack_sel_point        = -1;
    bool  stack_handles          = true;    // show them in the viewport while the terrain is selected
    bool  stack_dragging         = false;
    glm::vec2 stack_drag_from{0.0f}, stack_drag_place{0.0f};   // where the mouse and the handle were when it began...
    float stack_drag_level       = 0.0f;                       // ...and how high
    int   terrain_paint_layer    = 0;      // active layer 0..7 (0..3 before 0.9.23)
    int   biome_paint_index      = 0;
    int   biome_last_seen        = -2;     // the player's biome last frame ("biome.enter")
    int   foliage_paint_layer    = 0;
    float foliage_paint_strength = 0.5f;
    float foliage_brush_radius   = 20.0f;   // its own: trees are metres apart, a sculpting size grows none
    float terrain_paint_strength = 0.5f;   // 0..1 per stroke-application
    int   terrain_overlay_bits = 0;        // 0.9.23: 1 slope colours, 2 height lines (while sculpting/painting)

    // When true, the Unity-style dock layout is rebuilt to its default
    // arrangement on the next frame (set by Window > Reset Layout). Also
    // triggers the first-run build when no saved dock layout exists.
    bool request_reset_layout = false;

    // Scene/Entity data
    schizo::editor::Selection selected_entity_id;   // reads as the main one's ID, 0 = no selection (selection.h)
    schizo::editor::ObjectClipboard clipboard;   // what Copy took, for Paste (undo_commands.h)

    // Asset selection. An entity and an asset are ONE selection between them,
    // the way Unity treats them: picking either replaces the other, so the
    // Inspector never has to guess which the user meant.
    //
    // Entity selection is assigned from ten different places (hierarchy,
    // viewport picking, the palette, undo, ...). Rather than route all ten
    // through a setter, the change is DETECTED here once per frame -- which
    // also catches any site added later without anyone remembering this rule.
    schizo::editor::AssetInspector asset_inspector;
    uint32_t prev_selected_entity = 0;

    // ---- Prefab editing -------------------------------------------------
    // A prefab selected in the browser is inspected as the OBJECT it is, not as
    // a file: it is loaded into a scene of its own and the ordinary entity
    // inspector runs against that. Nothing about the inspector needed changing
    // -- it wants a scene and an entity id, and this supplies different ones.
    //
    // The staging scene is deliberately NOT the live scene. Instantiating into
    // the real scene to edit would put an object in the level that the user did
    // not place and has to remember to remove.
    std::shared_ptr<schizo::scene::Scene> prefab_stage;
    std::shared_ptr<schizo::editor::EcsSceneBridge> prefab_bridge;   // its objects' gameplay components
    std::string prefab_edit_path;    // which .prefab the stage holds
    std::pair<std::uintmax_t, std::filesystem::file_time_type> prefab_file;   // the size and time that it had then
    uint32_t    prefab_root_id = 0;
    uint32_t    prefab_selected_id = 0;  // which staged entity the inspector shows
    bool        prefab_dirty   = false;

    /// Who has the gameplay components of a scene's objects: of the open one, or of the stage.
    schizo::editor::EcsSceneBridge* bridge_of(const std::shared_ptr<schizo::scene::Scene>& scene) const {
        return scene && scene == prefab_stage ? prefab_bridge.get() : ecs_bridge;
    }
    /// What World Streaming has moved a scene by. The stage stays put.
    glm::vec3 moved_by(const std::shared_ptr<schizo::scene::Scene>& scene) const {
        return scene && scene == prefab_stage ? glm::vec3(0.0f) : world_streaming.total_shift();
    }

    // Command palette (4.2). The registry is rebuilt once at startup; it
    // holds no scene state, so it does not need refreshing per frame.
    // Gizmo snapping (4.7). Off by default; Ctrl enables it for the
    // duration of a drag, which is the convention every DCC uses and
    // avoids a mode the user can forget they are in.
    // GPU-driven indirect draws (3.2). On by default -- a path nobody runs is
    // the pattern this phase kept finding -- but toggleable, because the
    // acceptance criterion is a COMPARISON against the direct path and that
    // needs both available in the same build.
    bool use_indirect_draws = true;

    // Material graph (4.1). One graph and one canvas for now; a project-wide
    // material library is the next step, not this one.
    gws::shadergraph::MaterialGraph material_graph;
    schizo::editor::NodeCanvas      material_canvas;
    std::string                     material_glsl;
    bool                            material_graph_dirty = false;
    bool                            show_material_graph = false;
    schizo::editor::ShaderCompileService shader_compiler;
    std::string                     material_compile_status;
    // The compiled graph pipeline, and whether the selected object is shown with it.
    VkPipeline                      material_pipeline = VK_NULL_HANDLE;
    bool                            material_preview  = false;

    schizo::editor::SnapSettings snap;
    // Level tools (4.7). The spline lives here rather than in the panel so it
    // survives the window being closed -- losing a hand-placed path because a
    // panel was toggled would be its own small betrayal.
    schizo::editor::Spline level_spline;
    bool show_level_tools = false;

    // Timeline (4.4). The sequence and transport live here so closing the panel
    // does not discard an authored cutscene.
    schizo::editor::Sequence      sequence;
    schizo::editor::TimelineState timeline;
    bool show_timeline = false;

    // Animation state machine (4.6). Its own canvas so panning the state graph
    // does not move the material graph.
    schizo::editor::AnimGraph   anim_graph;
    schizo::editor::NodeCanvas  anim_canvas;
    bool show_anim_graph = false;
    bool show_ui_designer = false;
    schizo::editor::UiDesignerState ui_designer;
    bool show_items = false;
    schizo::editor::ItemsPanelState items_panel;

    schizo::editor::CommandRegistry commands;
    bool show_command_palette = false;

    // Viewport camera + input state
    schizo::editor::ViewportCamera viewport_camera;
    bool viewport_camera_rotating = false;
    glm::vec2 last_mouse_pos = glm::vec2(0.0f);
    // Viewport navigation (0.9.26): what a drag holds on to.
    bool nav_orbiting = false;          // Alt + middle drag turns round nav_pivot
    glm::vec3 nav_pivot = glm::vec3(0.0f);
    float nav_pan_dist = 10.0f;         // right drag: depth of the grabbed point
    bool nav_panning = false;
    float nav_speed_note = 0.0f;        // seconds left showing "Fly speed" in the viewport

    // Actual viewport panel size (updated each frame by ShowViewport)
    glm::vec2 viewport_panel_size = glm::vec2(1920.0f, 1080.0f);
    bool      viewport_panel_size_valid = false;   // set once the panel (or game window) reported a real size
    // Keyboard/mouse movement belongs exclusively to the scene viewport. This
    // prevents typing in Terminal or editing another panel from moving things.
    bool viewport_input_focused = false;
    bool viewport_imgui_focused = false;   // ImGui's own view (before Play's hold on the mouse)
    // Screen-space top-left of the rendered viewport image, so synthetic input
    // (--stress-viewport-click) can aim at it.
    glm::vec2 viewport_image_min  = glm::vec2(0.0f);
    glm::vec2 viewport_image_max  = glm::vec2(0.0f);   // and bottom-right (screenshots crop to it)

    // Does the player's quality allow volumetric fog (the scene decides whether there is
    // fog to show)? The Inspector tells a fog volume's author when it does not.
    bool froxel_fog_allowed = false;

    // A save that did not work, shown in a window until it is dealt with: the
    // work is not on the disk. See SaveSceneTo and FlushPrefabEdits.
    std::string scene_not_saved, scene_not_saved_why;     // the file, and the reason
    std::weak_ptr<schizo::scene::Scene> scene_not_saved_of;   // of this scene: never "Try again" with another one
    std::string prefab_not_saved_why;
    std::string scene_not_opened, scene_not_opened_why;   // the file, and the reason, until somebody has read it
    enum class FileKey { None, Save, SaveAs, New, Open } file_key = FileKey::None;    // Ctrl+S and the like, done at the end of the frame

    // Whatever takes the open scene away goes through this, and asks when
    // something in it is not saved. See LeaveScene.
    schizo::editor::UnsavedQuestion unsaved_question;
    bool        close_editor = false;                     // asked, and answered
    GLFWwindow* window = nullptr;                         // for file dialogs
    std::weak_ptr<schizo::scene::Scene> edited_scene;     // whose undo history and selection these are

    // Rename dialog state
    bool show_rename_dialog = false;
    uint32_t rename_entity_id = 0;
    char rename_buffer[256] = "";

    // Viewport texture (Vulkan post-processing output displayed in ImGui)
    VkDescriptorSet viewport_texture_id = VK_NULL_HANDLE;

    // Transform Gizmo
    schizo::editor::TransformGizmo transform_gizmo;
    bool show_gizmo = true;

    // Asset Browser
    std::unique_ptr<schizo::editor::AssetBrowserPanel> asset_browser;

    // Embedded OS shell terminal (ConPTY). Lazily created on first render so a
    // shell isn't spawned until the panel is actually shown.
    std::unique_ptr<schizo::editor::TerminalPanel> terminal;

    // "Output" log console (mirrors the editor's own spdlog output). Lazy —
    // the capture sink runs from startup regardless, so no logs are missed.
    std::unique_ptr<schizo::editor::ConsolePanel> console;

    // .mat assets, owned by main() (it also drives the per-frame reload poll and
    // the GPU cache built from these). Borrowed here so the inspector can edit a
    // material without main() having to thread it through every panel call.
    schizo::editor::MaterialAssetCache* material_assets = nullptr;

    // Asset Import Dialog
    std::unique_ptr<schizo::editor::AssetImportDialog> asset_import_dialog;

    // Gizmo dragging state
    bool gizmo_dragging = false;
    // Transform captured when a gizmo drag begins, so the whole drag becomes ONE
    // undo entry rather than one per mouse-move frame (same rule as inspector
    // fields — see edit_coalescer.h).
    uint32_t  gizmo_undo_entity = 0;
    glm::vec3 gizmo_undo_position{0.0f};
    glm::quat gizmo_undo_rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 gizmo_undo_scale{1.0f};
    glm::vec3 gizmo_undo_moved{0.0f};     // what World Streaming had moved the world by then
    schizo::editor::GroupDrag group_drag; // the others that are selected go with it
    char gizmo_axis = 0;  // 0=none, 'x', 'y', 'z'
    glm::vec2 gizmo_drag_start = glm::vec2(0.0f);
    // Where the selection stood when the drag began. Relative snapping
    // measures from here, so a layout that was never on the grid keeps
    // its position and only its SPACING becomes exact.
    glm::vec3 gizmo_drag_origin = glm::vec3(0.0f);
    glm::vec3 gizmo_drag_offset = glm::vec3(0.0f);

    // Undo/Redo
    schizo::editor::UndoRedoManager undo_redo_manager;

    // Drag and drop
    std::vector<std::string> dropped_files;

    // Scene Playback System
    std::unique_ptr<schizo::editor::ScenePlaybackManager> scene_playback_manager;
    bool show_playback_controls = true;
    bool show_performance = true;   // Stage 14 unified profiler overlay
    bool show_shaders = false;      // shader hot reload: what reloaded, compile errors
    bool show_live = false;         // View > Debug switches (live_panel.h)
    gws::shaderhot::Report shader_report;   // the last reload
    double shader_report_time = -1.0;
    bool show_tracking = false;     // the tracking tool: timeline, issues, captures compared (T5)

    // Multiplayer (Stage 7): live host/join session on the verified net stack.
    // Ticked every frame; replicates scene transforms host->clients.
    schizo::editor::NetSession net_session;
    schizo::editor::OnlineGame online_game;
    bool show_network_window = false;
    char net_host_port[16] = "7777";
    char net_join_ip[64]   = "127.0.0.1";
    char net_join_port[16] = "7777";
    int  net_launch_clients = 1;   // PIE launcher: how many client processes to spawn
    bool net_autoplay_started = false;  // did the session auto-enter Play mode?
    bool net_autoplay_failed  = false;  // tried but no 'Player' entity (edit-view fallback)

    // Custom scripts (Stage 12). One persistent ScriptApi table — backends
    // capture its address, so it must live as long as the editor; the ctx
    // pointers + dt/time are refreshed every frame.
    schizo::editor::ScriptSystem    script_system;
    schizo::editor::PlayerWeapon    player_weapon;   // the player's gun in Play (C3)
    schizo::editor::MeleePlay       melee_play;      // blades in Play (0.9.1)
    schizo::ecs::CameraRig          play_rig_scratch;   // the camera a weapon or a tag asked for
    schizo::editor::PlayerAbilities player_abilities; // the player's ability bar in Play (C5)
    schizo::editor::PlayContacts    play_contacts;    // what touches what, as gameplay events
    schizo::editor::GoodsScreens    goods_screens;    // shops, stations, the journal
    schizo::editor::SocialScreens  social_screens;   // the other players, chat, trade, leaderboards
    schizo::editor::BuildMode       build_mode;       // the player places a building
    schizo::editor::VehicleDriving  driving;          // vehicles, the driver's seat, races
    schizo::editor::PlayMap         play_map;         // the map, damage numbers, notices
    schizo::editor::PlayMovers      play_movers;      // doors, lifts, levers
    schizo::editor::PlayCameras     play_cameras;     // areas with a camera of their own
    schizo::editor::PlaySequences   play_sequences;   // cutscenes
    schizo::editor::PlayJoints      play_joints;      // hinges, sliders, springs
    schizo::editor::PlayGameLoop    play_loop;        // death, loot, E to interact, respawn (D0)
    schizo::editor::ShotEffects     shot_effects;    // impact marks
    schizo::editor::PlayEffects     play_effects;    // particles: muzzles, tracers, impacts, abilities, attacks
    struct HudHit { glm::vec3 from; float age; };
    std::vector<HudHit>             hud_hits;        // where the player was hit from (the HUD's arcs)
    schizo::editor::EditorScriptCtx script_ctx;
    schizo::editor::ScriptApi       script_api;

    // Editor extensions (Phase 4.8). A SEPARATE ctx + table from the gameplay
    // one above, deliberately: bind_editor_script_api only wires the editor
    // entries when the ctx carries a command registry, so a gameplay script's
    // table leaves register_command and friends null and cannot reach the
    // editor even by accident. Sharing one table would hand every gameplay
    // script the ability to rewrite the command palette.
    schizo::editor::ExtensionSystem extensions;
    schizo::editor::EditorScriptCtx extension_ctx;
    schizo::editor::ScriptApi       extension_api;
    std::function<void(bool keep)>  finish_extension_edits;      // extension_edits.h: with undo
    bool show_extensions = false;
    bool show_project_git = false;   // project_git.h
    schizo::editor::AssetMeshCache* models = nullptr;   // the models the viewport shows; null before there is one
    bool show_project_check = false;   // project_check_panel.h
    bool show_why_unseen = false;   // why_unseen_panel.h
    bool show_recordings = false;   // View > Recordings of Play (play_record.h)
    bool show_account = false;      // View > Account and Groups (account_window.h)

    // The file each authoring document is being edited from (4.10). Before this
    // the three documents existed only in memory: a material graph or a
    // cutscene was lost the moment the editor closed, and nothing in any of the
    // three panels said so.
    schizo::editor::DocumentFile material_graph_doc;
    schizo::editor::DocumentFile anim_graph_doc;
    schizo::editor::DocumentFile items_doc;
    schizo::editor::DocumentFile sequence_doc;
    schizo::editor::DocumentFile ui_designer_doc;
    double script_play_time = 0.0;   // seconds since Play started
    bool   play_scene_changed = false;   // the game has gone on to another scene since

    // ---- Project system (modular features + launcher) ----
    // The launcher shows first; once a project is chosen it loads, `features`
    // is set from its manifest, and the editor proper takes over. Non-launcher
    // runtime modes (net-spawned game windows) default `features` to all-on.
    bool                        in_launcher = true;      // showing the project launcher?
    bool                        is_game = false;         // a game window, and nothing of the editor in it
    bool                        project_loaded = false;
    std::optional<WaitingProject> waiting_project;       // the launcher asks how to open it
    bool                        safe_start = false;      // opened without its scripts and its editor extensions
    int                         viewport_takes_keys = 0; // in so many frames: when every window is there
    schizo::project::ProjectManifest project;
    schizo::project::FeatureSet  features = schizo::project::FeatureSet::all();
    bool                        show_project_settings = false;

    // Game export is dispatched through the background task runner so a
    // release build never freezes the editor. These fields only carry the
    // small amount of state needed by the Project menu and its result dialog.
    bool        game_export_running = false;
    bool        show_game_export_options = false;
    bool        show_game_export_dialog = false;
    bool        game_export_succeeded = false;
    uint64_t    game_export_task_id = 0;
    std::string game_export_platform;
    std::string game_export_result;
    // The Windows exporter's dialog: settings (config/export.ini), what an
    // export would make (refreshed as they change), and the last result.
    schizo::editor::gexport::Settings export_settings;
    schizo::editor::gexport::Plan     export_plan;
    bool        export_plan_dirty = true;
    bool        export_settings_changed = false;
    double      export_plan_changed_at = 0.0;
    bool        export_save_scene = true;
    std::filesystem::path game_export_folder, game_export_exe;
    std::vector<std::string> game_export_warnings;

    bool feature_on(schizo::project::Feature f) const { return features.has(f); }

    // Path B: a requested rigged-model import (path set by the File menu,
    // consumed in the loop where the device + material pool are in scope).
    std::string pending_skinned_import;

    // Long work that must not freeze the UI. Completion callbacks are delivered
    // on this thread by tasks.poll(), so a handler may touch the scene and the
    // GPU safely. See jobs/task_runner.h.
    gws::tasks::TaskRunner tasks;
    bool show_task_panel = true;

    // Scene-file hot reload. Watches the CURRENT scene file so a change made
    // outside the editor (a git pull, a teammate, an agent) is noticed. It is
    // deliberately NOT a blind reload -- see ShowSceneReloadPrompt.
    // Navmesh baked from the real scene (3.4). Before this the only navmesh
    // in the editor was a synthetic grid generated inside the animation demo.
    // World streaming + floating origin driven by the viewport camera (3.3).
    // Off by default: streaming deactivates entities, and silently hiding parts
    // of the scene you are editing would be a bug, not a feature.
    schizo::editor::EditorWorldStreaming world_streaming;
    bool stream_while_editing = false;       // Tools > World Streaming
    glm::vec3 origin_shift{0.0f};            // the world was moved: for what only the frame loop knows (FollowOriginShift)

    // Particle simulation on emitter entities (3.9). The GPU draw of the
    // billboards it produces is not built yet — see particle_emitter_cache.h.
    schizo::editor::EditorParticleEmitters particles;
    schizo::editor::VfxStackPanel vfx_stack;      // 4.3 module-stack editor
    bool show_vfx_stack = false;

    // NPC agents: perception -> behaviour tree -> movement along the baked
    // navmesh (3.5). Only runs during play, so agents do not wander off while
    // the scene is being edited.
    schizo::editor::EditorNpcAgents npc_agents;
    schizo::editor::NavCutter       nav_cutter;      // the navmesh follows doors, buildings and what is pushed

    // Per-entity locomotion state for motion-driven clip selection. Keyed by
    // entity so a character that stops animating idle does not affect others.
    std::unordered_map<uint32_t, schizo::editor::LocomotionState> locomotion;

    schizo::ai::NavMesh        scene_navmesh;
    schizo::editor::NavBakeStats nav_stats;

    gws::assets::AssetWatcher scene_watcher;
    // A SEPARATE watcher for .vfx assets, deliberately not the scene one:
    // scene_watcher.clear() is called whenever the open file changes or the
    // scene is saved, which would silently drop every .vfx watch and kill hot
    // reload on save -- a failure with no symptom except that edits stop
    // arriving. Polling two watchers costs nothing; each throttles its own scan.
    gws::assets::AssetWatcher vfx_watcher;
    std::string  watched_scene_path;      // what scene_watcher is currently on
    unsigned     watched_save_count = 0;  // and how often the scene had been saved then
    bool         scene_changed_on_disk = false; // set by the watcher callback
    bool         show_scene_reload_prompt = false;

    // What is being changed by hand and is no undo step yet, so that a drag is one step
    // and not one per frame (undo_commands.h, FinishEdits). The gameplay components of the
    // object in the Inspector, all its other settings or those of the scene, and a value
    // that is not in its text (EditValue).
    schizo::editor::EditCoalescer field_edits;
    schizo::editor::FieldGesture  object_edits;
    schizo::editor::Selection edited_together;   // whom an edit in the Inspector is for: who was selected while it was made
    glm::vec3 object_edits_moved{0.0f};   // what World Streaming had moved the world by when it began
    struct ValueEdit {
        uint32_t object = 0, widget = 0;
        std::string what;
        std::function<void()> finish;     // makes the step; none: nothing is going on
    } value_edit;
    uint32_t last_widget = 0;             // the one that has the mouse or the keyboard, or had it last
    // Play-mode change tracking. Play still discards by default; this keeps the
    // diff so the developer can choose what survives instead of losing a tuning
    // pass on Stop. See play_mode_changes.h.
    schizo::editor::PlayModeChanges  play_changes;
    schizo::editor::PlayChangeReport pending_play_changes;
    bool show_play_changes_popup = false;

    // What Stop gives back besides the objects (scene_snapshot.h): the value of
    // every gameplay component (health, ammunition, inventory...), in this file.
    std::string play_gameplay_snapshot;
    std::optional<schizo::editor::EditorScene> play_origin;
};
