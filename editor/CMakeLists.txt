# What the editor and the checks in tools/ share, compiled once: ecs_bridge.cpp
# alone takes three minutes, and a full build compiled it twelve times. Like the
# linker does with any library, a check takes only the parts it calls.
add_library(editor_core STATIC
    src/world_streaming.cpp
    src/ecs_bridge.cpp
    src/scene_file_ops.cpp
    src/scene_serializer.cpp
    src/editor_scene.cpp
    src/old_logic_graph.cpp
    src/edit_coalescer.cpp
    src/field_edits.cpp
    src/object_edits.cpp
    src/edit_together.cpp
    src/project_upgrade.cpp
    src/why_unseen.cpp
    src/scene_words.cpp
    src/prefab_copies.cpp
    src/group_drag.cpp
    src/undo_redo_manager.cpp
    src/water_stamp.cpp
    src/objects_step.cpp
    src/object_properties.cpp
    src/object_copies.cpp
    src/object_clipboard.cpp
    src/viewport_pick.cpp
    src/autosave_folder.cpp
    src/autosave.cpp
    src/project_question.cpp
    src/play_mode_changes.cpp
    src/unsaved_question.cpp
    src/component_inspector.cpp
    src/definition_form.cpp
    src/sequence.cpp
    src/sequence_tracks.cpp
    src/joint_partner.cpp
    src/asset_payload.cpp
    src/doc_io.cpp
    src/anim_graph.cpp
    ../engine/core/shadergraph/material_graph.cpp
    src/curve_editor.cpp
    src/timeline_panel.cpp
    src/document_bar.cpp
    src/play_test_host.cpp)
target_include_directories(editor_core PUBLIC include ../engine/scene/include)
target_link_libraries(editor_core PUBLIC scene gws_vscript gws_playtest gws_ecs gws_reflection gws_jobs gws_logging gws_profiler gws_diagnostics gws_world glm imgui)

# The same for the four script hosts, their parameters and the editor extensions.
add_library(editor_scripting STATIC
    src/script_system.cpp
    src/script_host_python.cpp
    src/script_host_cpp.cpp
    src/script_host_cs.cpp
    src/script_host_logic.cpp
    src/script_params.cpp
    src/project_paths.cpp
    src/editor_extensions.cpp)
target_include_directories(editor_scripting PUBLIC include ${CMAKE_SOURCE_DIR}/third_party/pocketpy)
target_link_libraries(editor_scripting PUBLIC scene gws_vscript gws_logging)

# What of Play needs no window and no renderer: the player and the physics, what
# scripts can call, and the steps of a frame. The headless run links it too
# (tools/headless), so that it plays with the editor's own code.
add_library(editor_play STATIC
    src/play_step.cpp
    src/play_input.cpp
    src/world_sum.cpp
    src/nav_cut.cpp
    src/ability_objects.cpp
    src/scene_playback_manager.cpp
    src/play_colliders.cpp
    src/play_contacts.cpp
    src/play_movers.cpp
    src/play_cameras.cpp
    src/play_sequences.cpp
    src/play_joints.cpp
    src/play_goods.cpp
    src/play_building.cpp
    src/play_social.cpp
    src/play_map.cpp
    src/play_vehicles.cpp
    src/hit_part_places.cpp
    src/collider_mesh.cpp
    src/world_save.cpp
    src/script_api_editor.cpp)
target_include_directories(editor_play PUBLIC
    include
    ../engine/window/include        # GLFW, for the keys of a run that has a window
    ../engine/renderer/include)
target_link_libraries(editor_play PUBLIC editor_core editor_scripting gws_physics character renderer window network
    gws_model_import tinygltf gws_ai gws_ui gws_vfx gws_platform)

foreach(lib editor_core editor_scripting editor_play)
    target_compile_features(${lib} PUBLIC cxx_std_20)
    if(MSVC)
        target_compile_options(${lib} PRIVATE /W4)
    else()
        target_compile_options(${lib} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

# Editor executable
add_executable(editor)

# Include directories
target_include_directories(editor
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../engine/window/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../engine/scene/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../engine/renderer/include
        ${CMAKE_CURRENT_SOURCE_DIR}/../engine/renderer/gpu
        ${CMAKE_CURRENT_SOURCE_DIR}/../engine/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src        # online/account_page.h
        ${CMAKE_SOURCE_DIR}/third_party        # nlohmann/json.hpp
        ${CMAKE_SOURCE_DIR}/third_party/imgui
        ${CMAKE_SOURCE_DIR}/third_party/imgui/backends
        ${CMAKE_SOURCE_DIR}/third_party/glfw/include
        ${CMAKE_SOURCE_DIR}/third_party/pocketpy   # Python script backend (Stage 12)
        ${CMAKE_SOURCE_DIR}/engine/core/shadergraph  # material graph model (4.1)
)

# Link libraries
target_link_libraries(editor
    PRIVATE
        editor_core        # scenes, gameplay components, the Inspector (above)
        editor_scripting   # the script hosts
        editor_play        # Play without its picture
        engine
        gws_vscript
        scene
        window
        character
        network
        renderer
        gws_platform       # OS integration (dialogs, shell helpers, ...)
        tinygltf           # triangles of a glTF model for its collider (collider_mesh.cpp)
        stb_image          # game export: icons (the decoder is built in the renderer)
        gws_jobs           # work-stealing job system (Stage 0.3)
        gws_profiler       # core CPU profiler - scoped zones (Stage 0.6)
        gws_trace          # the tracking tool: raw timeline, written for ui.perfetto.dev
        gws_memhook        # ... and every C++ allocation counted (memtrack.h)
        gws_ecs            # ECS World + components (Stage 1)
        gws_serialization  # reflection-driven archive (net snapshots, Stage 7)
        gws_asset_pipeline # cooked-asset bundles (Stage 2)
        gws_model_import   # OBJ, FBX and USD files
        gws_physics        # Jolt-backed rigid bodies + character (Stage 4)
        gws_audio          # miniaudio device + spatial voice mixer (Stage 6)
        gws_ai             # navmesh + behavior trees (Stage 9)
        gws_world          # streaming grid + floating origin (Phase 3.3)
        gws_vfx            # CPU particles + billboards (Phase 3.9)
        gws_ui             # runtime game-UI framework (HUD/menus) — Game-UI pillar
        gws_diagnostics    # crash handler + persistent/ring-buffer logging
)

# The memory tracking (gws_memhook) replaces operator new / delete: there must
# be one pair in the process, so the C++ runtime is linked in, not loaded as
# libstdc++-6.dll (whose own delete would free tracked blocks wrongly).
if(MINGW)
    target_link_options(editor PRIVATE -static-libgcc -static-libstdc++)
endif()

# GPU memory and command tracking: the editor's own Vulkan calls (and the
# ImGui Vulkan backend it compiles) counted like the renderer's.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_property(SOURCE src/main.cpp
                        ${CMAKE_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_vulkan.cpp
        TARGET_DIRECTORY editor APPEND PROPERTY COMPILE_OPTIONS
        "-include${CMAKE_SOURCE_DIR}/engine/renderer/gpu/vulkan/gws_vk_track.h")
endif()

# Engine version string, for the crash-report header / diagnostics and the recordings of Play. For
# the files that use it: a new version number does not compile the others again.
set_property(SOURCE src/main.cpp src/play_record.cpp src/export_dialog.cpp TARGET_DIRECTORY editor APPEND PROPERTY COMPILE_DEFINITIONS
    GWS_ENGINE_VERSION="${PROJECT_VERSION}")

# Add source files
target_sources(editor
    PRIVATE
        src/main.cpp
        src/inspector_panel.cpp
        src/scene_look_panel.cpp
        src/hierarchy_panel.cpp
        src/undo_commands.cpp
        src/viewport_selection.cpp
        src/edit_commands.cpp
        src/editor_commands.cpp
        src/open_documents.cpp
        src/enemy_types.cpp
        src/definitions_window.cpp
        src/open_project.cpp
        src/assistant_link.cpp
        src/assistant_scene.cpp
        src/play_controls.cpp
        src/play_mode.cpp
        src/play_record.cpp
        src/scene_change.cpp
        src/asset_drop.cpp
        src/first_person_arms.cpp
        src/dropped_files.cpp
        src/prefabs.cpp
        src/why_unseen_panel.cpp
        src/project_check_panel.cpp
        src/credits_panel.cpp
        src/project_git.cpp
        src/prefab_in_view.cpp
        src/prefab_panel.cpp
        src/scene_draws.cpp
        src/material_pictures.cpp
        src/model_stream.cpp
        src/read_model.cpp
        src/model_memory_ui.cpp
        src/frame_capture.cpp
        src/terrain_brushes.cpp
        src/terrain_materials.cpp
        src/terrain_meshes.cpp
        src/terrain_stamp_tools.cpp
        src/terrain_toolbar.cpp
        src/viewport_bar.cpp
        src/test_input.cpp
        src/view_camera.cpp
        src/photo_mode.cpp
        src/game_fonts.cpp
        src/play_subtitles.cpp
        src/read_aloud.cpp
        src/water_surfaces.cpp
        src/water_tools.cpp
        src/project.cpp
        src/project_launcher.cpp
        src/game_export.cpp
        src/export_dialog.cpp
        src/game_update.cpp
        src/game_update_start.cpp
        src/crash_send.cpp
        src/logic_script_panel.cpp
        src/logic_script_tools.cpp
        src/logic_script_interfaces.cpp
        src/command_palette.cpp
        src/node_canvas.cpp
        src/anim_graph_panel.cpp
        src/items_panel.cpp
        src/ui_designer.cpp
        src/vfx_stack_panel.cpp
        src/level_tools.cpp
        src/level_tools_panel.cpp
        src/audio_mixer_panel.cpp
        src/render_settings.cpp
        src/extensions_panel.cpp
        src/extension_edits.cpp
        src/extension_windows.cpp
        src/account_window.cpp
        src/online/account.cpp
        src/online/repository.cpp
        src/online/account_page.cpp
        src/material_graph_panel.cpp
        src/shader_compile_service.cpp
        src/mesh_generator.cpp
        src/transform_gizmo.cpp
        src/asset_browser_panel.cpp
        src/material_editor_panel.cpp
        src/asset_import_dialog.cpp
        src/net_session.cpp
        src/online_game.cpp
        src/tracking_panel.cpp
        src/performance_panel.cpp
        src/frame_start.cpp
        src/live_panel.cpp
        src/debug_shapes.cpp
        src/debug_view.cpp
        src/picture_motion.cpp
        src/picture_lens.cpp
        src/picture_upscale.cpp
        src/held_rate.cpp
        src/held_share.cpp
        src/console_panel.cpp
        # ImGui core
        ${CMAKE_SOURCE_DIR}/third_party/imgui/imgui.cpp
        ${CMAKE_SOURCE_DIR}/third_party/imgui/imgui_demo.cpp
        ${CMAKE_SOURCE_DIR}/third_party/imgui/imgui_draw.cpp
        ${CMAKE_SOURCE_DIR}/third_party/imgui/imgui_tables.cpp
        ${CMAKE_SOURCE_DIR}/third_party/imgui/imgui_widgets.cpp
        # ImGui backends
        ${CMAKE_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_glfw.cpp
        ${CMAKE_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_vulkan.cpp
)

# Each platform gets its native embedded shell backend: Windows uses ConPTY;
# Linux uses forkpty so the configured interactive shell behaves exactly like
# it does in a normal terminal (prompt, colours, history and line editing).
if(WIN32)
    target_sources(editor PRIVATE src/terminal_panel.cpp)
else()
    target_sources(editor PRIVATE src/terminal_panel_linux.cpp)
endif()

# Compiler flags
if(MSVC)
    target_compile_options(editor PRIVATE /W4)
else()
    target_compile_options(editor PRIVATE -Wall -Wextra -Wpedantic)
endif()

# The editor still contains a couple of Win32 CRT/system calls in main.cpp.
# On Linux, force-include a small compatibility header so those call sites can
# stay unchanged while the rest of the Linux port is brought up incrementally.
if(UNIX AND NOT APPLE)
    target_compile_options(editor PRIVATE
        -include
        ${CMAKE_CURRENT_SOURCE_DIR}/include/linux_compat.h)
endif()

# Native Win32 file dialogs (GetOpenFileName / GetSaveFileName) live in
# comdlg32 — MinGW-w64 doesn't auto-link it, MSVC does. Pull it in
# explicitly on Windows so both toolchains build the editor.
if(WIN32)
    # comdlg32: GetOpenFileName/GetSaveFileName (scene dialogs).
    # shell32 + ole32: other remaining native shell integrations.
    target_link_libraries(editor PRIVATE comdlg32 shell32 ole32 uuid version winhttp ws2_32 bcrypt advapi32 sapi uuid)   # the last four: accounts
elseif(UNIX AND NOT APPLE)
    # forkpty() is provided by libutil on Linux.
    target_link_libraries(editor PRIVATE util)
endif()

# --- Install / packaging: the editor is packaged (component "engine") as the
#     flat engine release the Hub installs. Everything ships under COMPONENT
#     engine so CPack excludes third-party libs' own install() output. ---
# MinGW needs its runtime DLLs next to the executable. Linux links against its
# normal system runtime and must not attempt to copy Windows .dll files.
if(WIN32)
    gws_bundle_runtime(editor "${GWS_ENGINE_DEST}")   # runtime DLLs (COMPONENT engine)
endif()
install(TARGETS editor RUNTIME DESTINATION "${GWS_ENGINE_DEST}" COMPONENT engine)

# Ship the shader compiler beside the editor so material graphs (4.1) can be
# compiled on a machine without the Vulkan SDK.
gws_bundle_shader_compiler(editor "${GWS_ENGINE_DEST}")
# Minimal engine default content. The sky is procedural (no HDR needed) and the
# heavy dev models in assets/models are NOT shipped — projects carry their own.
install(DIRECTORY
            ${CMAKE_SOURCE_DIR}/assets/skies
            ${CMAKE_SOURCE_DIR}/assets/scripts
        DESTINATION "${GWS_ENGINE_DEST}/assets" COMPONENT engine OPTIONAL)
# The licence and the third-party notices travel with every engine package.
install(DIRECTORY "${CMAKE_SOURCE_DIR}/examples/ability-objects"
        DESTINATION "${GWS_ENGINE_DEST}/examples" COMPONENT engine)
# The engine's own licence goes along, and those of the components ask for it;
# before 0.8.6 no package carried either file.
install(FILES ${CMAKE_SOURCE_DIR}/LICENSE ${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
        DESTINATION "${GWS_ENGINE_DEST}" COMPONENT engine)
if(UNIX AND NOT APPLE)
    install(PROGRAMS
            ${CMAKE_SOURCE_DIR}/tools/export_game_windows_cross.sh
            DESTINATION "${GWS_ENGINE_DEST}/tools" COMPONENT engine)
endif()
# Games are exported by the editor itself (editor/src/game_export.cpp; also
# `editor --project <manifest> --export-game <folder>`): no script to ship.

# ---------------------------------------------------------------------------
# Header self-containment. See cmake/HeaderSelfContain.cmake for why a full
# build cannot catch this -- and v0.6.0, which it did not.
#
# Linked against the editor's own dependencies rather than the editor target,
# because an executable cannot be linked against. The EXCLUDE list is existing
# debt made visible: these headers need a companion include they do not name.
# Every NEW header is covered from the moment it is added, which is what this
# is for -- the bug that motivated it was in a brand-new header.
# ---------------------------------------------------------------------------
include("${CMAKE_SOURCE_DIR}/cmake/HeaderSelfContain.cmake")
file(GLOB EDITOR_PUBLIC_HEADERS "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h")
gws_add_header_selfcontain_check(editor_headers_selfcontain
    TARGET  scene
    HEADERS ${EDITOR_PUBLIC_HEADERS}
    EXCLUDE cooked_mesh_loader.h
            imported_skinned_actor.h
            primitive_meshes.h
            scene_render_bridge.h
            skinned_actor_cache.h
            skinned_demo.h)
target_include_directories(editor_headers_selfcontain PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    # The material-graph panel header includes the graph model. Adding the path
    # rather than excluding the header: the header IS self-contained, this
    # target simply could not see one of its dependencies.
    ${CMAKE_SOURCE_DIR}/engine/core/shadergraph
    # foliage_render.h draws model foliage through the asset mesh cache, whose
    # cooked-mesh path names meshoptimizer: the same reason, the same remedy.
    ${CMAKE_SOURCE_DIR}/third_party/meshoptimizer/src
    ${CMAKE_SOURCE_DIR}/engine/core/asset_pipeline/..
    ${CMAKE_SOURCE_DIR}/engine/core/compression/..
    # play_settings.h finds the user's config folder through the platform layer.
    ${CMAKE_SOURCE_DIR}/engine/platform/include)
target_link_libraries(editor_headers_selfcontain PRIVATE
    engine scene window character network renderer
    gws_jobs gws_profiler gws_ecs gws_serialization gws_ai gws_world
    gws_physics gws_reflection gws_logging imgui glm)
