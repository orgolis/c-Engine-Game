// Project Schizo Editor - Main entry point
// Phase 6: Vulkan renderer backend

#define GLM_ENABLE_EXPERIMENTAL
#define GLFW_INCLUDE_VULKAN
#include <map>
#include <unordered_set>
#include <GLFW/glfw3.h>
#include <utility>   // std::as_const: reads must not stamp the entity
#include <vulkan/vulkan.h>
#include <cstdio>
// gws Vulkan renderer
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_shader_registry.h"   // --startup-probe cost attribution
#include "vulkan/vulkan_swapchain.h"
#include "vulkan/vulkan_g_buffer.h"
#include "vulkan/vulkan_lighting_pass.h"
#include "vulkan/culling.h"   // Frustum::is_sphere_visible — per-light culling
#include "vulkan/draw_order.h"   // front-to-back radix order for draw_sort
#include "vulkan/vulkan_texture.h"  // Texture::create_from_file — spot cookies
#include "vulkan/vulkan_shadow_map.h"
#include "vulkan/vulkan_post_processing.h"
#include "vulkan/vulkan_indirect_draws.h"     // GPU-driven indirect draws (3.2)
#include "vulkan/vulkan_particle_pass.h"
#include "vulkan/vulkan_transparent_pass.h"
#include "vulkan/vulkan_environment_map.h"
#include "vulkan/vulkan_water_pass.h"
#include "vulkan/vulkan_caustics_pass.h"
#include "vulkan/vulkan_froxel_fog_pass.h"
#include "vulkan/vulkan_ddgi_pass.h"
#include "vulkan/vulkan_ssao_pass.h"
#include "vulkan/vulkan_ssr_pass.h"
#include "vulkan/vulkan_volumetric_light_pass.h"
#include "vulkan/vulkan_cloud_pass.h"
#include "vulkan/vulkan_rt_scene.h"
#include "vulkan/vulkan_vxao_pass.h"
#include "vulkan/vulkan_occlusion_culler.h"
#include "vulkan/vulkan_hzb_culler.h"
#include "vulkan/vulkan_render_graph.h"
#include "vulkan/camera_depth.h"
#include "vulkan/vulkan_scene_mesh.h"
#include "vulkan/vulkan_scene_material.h"
#include "vulkan/vulkan_texture_manager.h"  // runtime texture handling (Stage 2)
#include "vulkan/vulkan_bindless_textures.h" // bindless table (material Foundation A)
#include "imported_skinned_actor.h"          // rigged-glTF import → GPU skin (Path B)
#include "skinned_demo.h"                    // Stage 5 skinned-animation test rig
#include "skinned_actor_cache.h"             // per-entity skinned actors (3.8)
#include "nav_bake.h"                        // navmesh from real scene geometry (3.4)
#include "world_streaming.h"                 // streaming + floating origin on the live scene (3.3)
#include "particle_emitter_cache.h"          // particle sim on real entities (3.9)
#include "npc_agents.h"                      // perception -> BT -> navmesh movement (3.5)
#include "locomotion_clip.h"                 // idle/walk from actual motion (3.8)
#include "game_ui_demo.h"                     // runtime game-UI HUD demo (Game-UI pillar)
#include "vulkan/imgui_vulkan.h"

// Engine foundation (Master Plan Stage 0/1): job system, frame allocator,
// reflected ECS components. (Component registration only needs reflection +
// glm; the EnTT World is not pulled into this TU yet — the OOP-scene → ECS
// migration is a separate pass.)
#include "jobs/job_system.h"
#include "tracking_panel.h"
#include "live_panel.h"      // View > Debug switches: the live switches and a before/after split
#include "memory/memory.h"
#include "vulkan/hzb_streak.h"   // HZB hysteresis table
#include "profiler/profiler.h" // scoped CPU zones, per-thread (Stage 0.6)
#include "profiler/trace.h"    // the tracking tool: raw timeline for ui.perfetto.dev
#include "profiler/sampler.h"  // inside a zone, down to the line (D4)
#include "profiler/memwatch.h" // memory over minutes: leaks (D5)
#include "profiler/memtrack.h" // ... and every C++ allocation by zone
#include "profiler/gpumem.h"   // ... and GPU memory and commands (gws_vk_track.h)
#include "profiler/frame_capture.h" // N5: one-frame draw-list snapshot
#include "memory/memory_snapshot.h" // N3: per-tag live bytes + allocator registry
#include "vulkan/shader_hot_reload.h"   // edit a shader in tools/, see it in the running editor
#include "vulkan/gpu_zones.h"        // perf F2: per-pass GPU timestamps for EVERY pass
#include "vulkan/gpu_checkpoints.h"  // GWS_GPU_CHECKPOINTS: which pass a GPU hang was in
#include "render_settings.h"        // perf F1/F7: render scale + quality presets
#include "audio/audio_engine.h"     // Stage 6: miniaudio device + spatial mixer
#include "audio_mixer_panel.h"       // Phase 4.9: mix-bus faders / mute / solo / meters
#include "editor_extensions.h"      // Phase 4.8: user-written editor extensions
#include "doc_io.h"                 // Phase 4.10: the three authoring documents persist
#include "physics/jolt_physics.h"   // Stage 6 step 6: raycast for audio occlusion
#include "net_profiler.h"           // N4: network bandwidth / RTT / loss / rollback
#include "vulkan/gpu_profiler.h"    // N2: per-pass GPU timing
#include "ecs/components.h"
#include "ecs_bridge.h"        // shadow ECS mirror of the scene (Stage 1.4 step 1)
#include "particle_emitter_component.h"
#include "npc_agent_component.h"
#include "scene_component_reflect.h"
#include "snapping.h"
#include "anim_graph.h"                       // state machine document (4.6)
#include "anim_graph_panel.h"                 // and its editor
#include "humanoid_graph.h"                   // the graph a gameplay character runs
#include "anim_graph_build.h"                 // a .animgraph as the graph it runs, and back
#include "items_panel.h"                      // .items files as a form (C1/C3)
#include "sequence.h"                        // the timeline model (4.4)
#include "timeline_panel.h"                   // keyframed sequencer (4.4)
#include "level_tools_panel.h"                // arrays / scatter / splines / greybox (4.7)                         // grid / angle / scale snapping (4.7)
#include "shader_compile_service.h"          // GLSL -> SPIR-V via the bundled compiler
#include "material_graph_panel.h"           // node-based material editor (4.1)
#include "node_canvas.h"                    // generic graph surface (4.1/4.3/4.4/4.6)
#include "vfx_stack_panel.h"                 // VFX module stack editor (4.3)
#include "command_palette.h"                 // Ctrl+P: one entry point for every action (4.2)
#include "component_inspector.h"  // generic reflection-driven ECS component authoring (F2)

// ImGui headers
#include <imgui.h>
#include <imgui_internal.h>   // DockBuilder API (programmatic default dock layout)
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>

// Editor / scene headers
#include "editor_state.h"
#include "editor_windows.h"
#include "undo_commands.h"
#include "autosave.h"
#include "edit_commands.h"
#include "editor_commands.h"
#include "open_project.h"
#include "open_documents.h"
#include "play_mode.h"
#include "water_tools.h"
#include "editor_scene.h"
#include "prefabs.h"            // SaveAsPrefab, FlushPrefabEdits
#include "save_files.h"         // to_utf8: a path from a file dialog
#include "unsaved_question.h"
#include "project.h"            // modular project model (manifest + features)
#include "project_launcher.h"  // first-run project launcher UI
#include "project_paths.h"     // per-project content sandbox (working-dir scoping)
#include "game_export.h"       // Project > Export Game: the exporter, game.ini
#include <stb_image.h>         // an exported game's window icon (decoder linked from the renderer)
#include "gws/platform/file_dialog.h" // project export destination picker
#include "gws/platform/user_dirs.h"   // diagnostics directory
#include "scene.h"
#include "entity_factory.h"
#include "transform_component.h"
#include "light_component.h"
#include "camera_component.h"
#include "viewport_camera.h"
#include "mesh_renderer_component.h"
#include "collider_component.h"
#include "audio_components.h"
#include "asset_browser_panel.h"
#include "asset_inspector.h"
#include "terrain_brush.h"        // what each sculpting brush does to a heightmap
#include "terrain_hydrology.h"    // water let out on a terrain: rivers and lakes
#include "water_shape.h"           // joining water: snap a river end, match its level (W4.1)
#include "water_settle.h"          // Settle water: a shallow-water run baked into the terrains (W4.6)
#include "terrain_stamps.h"       // non-destructive stamps and splines (0.9.24)
#include "foliage.h"              // trees, bushes, grass and rocks scattered over a terrain
#include "foliage_render.h"       // ... and drawn: visible cells only, instanced
#include "biome.h"                // regions by altitude and moisture: ground, foliage, atmosphere
#include "biome_water.h"          // the water a biome map treats as wet
#include "world_preset.h"         // a whole landscape from one choice
#include "player_weapon.h"        // the player's gun in Play: input, recoil, aim, tracers, impacts
#include "melee_play.h"           // blades in Play: movesets on bodies, root motion, hit-stop, lock-on (0.9.1)
#include "play_camera_mode.h"     // which camera the player gets: its rig, its weapon's, a tag's
#include "player_abilities.h"     // the player's abilities in Play: keys 1..8, hotbar (C5)
#include "player_templates.h"     // Create > Player templates (C6)
#include "play_save.h"            // F6 / F9 and scripts save and load in Play (C6)
#include "play_loop.h"            // death, loot, interacting, respawning in Play (D0)
#include "play_ui.h"              // the project's UI documents (.ui) in Play
#include "play_wind.h"            // Play's wind and foliage pushers (0.9.13)
#include "play_settings.h"        // controls (actions) and game settings in Play
#include "ecs/gameplay_movement.h" // the player's moves in Play (C4)
#include "ecs/gameplay_places.h"   // what else has a place in the world when it is moved
#include "ecs/gameplay_camera.h"   // the player's third-person camera rig
#include "ecs/gameplay_tags.h"     // surface.climbable
#include "ecs/gameplay_perks.h"    // statuses, ability zones, perks (0.8.68)
#include "logic_script_panel.h"  // graph editor for .lgraph logic scripts
#include "logic_debug.h"          // a breakpoint in a logic script stops the game
#include "vscript/value.h"       // literals of a logic graph's Inspector fields
#include "logic_graph_panel.h"   // visual node editor for the scene logic graph
#include "material_editor_panel.h"
#include "asset_import_dialog.h"
#include "dropped_files.h"        // files dropped on the window, into assets/models
#include "transform_gizmo.h"
#include "terrain_brushes.h"
#include "terrain_toolbar.h"
#include "viewport_bar.h"
#include "test_input.h"
#include "view_camera.h"
#include "undo_redo_manager.h"
#include "asset_manager.h"
#include "scene_playback_manager.h"
#include "play_mode_changes.h"
#include "jobs/task_runner.h"
#include "primitive_meshes.h"
#include "scene_render_bridge.h"
#include "character_controller_panel.h"
#include "ability_system_panel.h"
#include "network_system_panel.h"
#include "net_session.h"
#include "online_game.h"
#include "script_system.h"       // Stage 12: custom scripts (Python/C++/C#)
#include "ability_objects.h"
#include "script_api_editor.h"
#include "script_component.h"
#include "diagnostics/crash_handler.h"   // crash reports + persistent/ring logging

#ifndef GWS_ENGINE_VERSION
#define GWS_ENGINE_VERSION "dev"
#endif
#include "water_component.h"     // terrain expansion: water surfaces
#include "fog_volume_component.h" // 0.9.3: boxes and spheres of fog
#include "dry_volume_component.h" // W6.2: water stays out (hulls, caves)
#include "terminal_panel.h"
#include "console_panel.h"
#include "editor_audio_driver.h"

#include <spdlog/spdlog.h>
#include <iostream>
#include <functional>
#include <cstdint>
#include <memory>
#include <limits>

#ifdef _WIN32
  // Native file-open / file-save dialogs (Win32 commdlg). Pulled in just for
  // the Save/Open Scene menu items — keep WIN32_LEAN_AND_MEAN so we don't
  // drag the whole Windows kitchen sink into this TU.
  #define WIN32_LEAN_AND_MEAN
  #define NOMINMAX
  #include <windows.h>
  #include <commdlg.h>
  #include <shellapi.h>   // Export Game: Open Folder
  #define GLFW_EXPOSE_NATIVE_WIN32
  #include <GLFW/glfw3native.h>
#elif defined(__linux__)
  #include <unistd.h>
#endif
#include <algorithm>
#include <vector>
#include <filesystem>
#include <fstream>
#include <cctype>
#include <chrono>
#include <atomic>
#include <thread>
#include <cstdio>
#include <cfloat>
#include <cmath>
#include <stdexcept>
#include <system_error>

// GLM headers
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/euler_angles.hpp>
#include <optional>
#include "profiler/live_switches.h"   // debug switches, changeable live

using namespace gws::renderer::gpu;

// ============================================================================
// Global State for GLFW Callbacks
// ============================================================================

static EditorState* g_editor_state = nullptr;

// GLFW drop callback for drag-and-drop file support
// The mouse wheel for the game's controls (Wheel Up / Wheel Down), passed on
// to whoever listened before (ImGui).
static GLFWscrollfun g_prev_scroll_callback = nullptr;
static double        g_wheel_notches = 0.0;   // + up, - down, not yet read by Play
static int           g_test_key_down = 0;     // GWS_TEST_UI press:<action>: its key, held -- for the editor's own key checks too
static void ScrollCallback(GLFWwindow* window, double dx, double dy) {
    g_wheel_notches += dy;
    if (g_prev_scroll_callback) g_prev_scroll_callback(window, dx, dy);
}

static void DropCallback(GLFWwindow* window, int count, const char** paths) {
    if (!g_editor_state) return;

    spdlog::info("Dropped {} files into editor", count);
    for (int i = 0; i < count; ++i) {
        std::string full_path(paths[i]);

        // Extract just the filename for display
        size_t last_slash = full_path.find_last_of("/\\");
        std::string filename = (last_slash != std::string::npos) ? full_path.substr(last_slash + 1) : full_path;

        spdlog::info("  - File {}: {} (full path: {})", i + 1, filename, full_path);
        // Store the full path so asset manager can find the file
        g_editor_state->dropped_files.push_back(full_path);
    }
}

// ============================================================================
// File Dialog Functions
// ============================================================================

// Native Win32 file pickers. Block the calling thread (the editor's main
// loop) for the duration of the dialog, which is the expected behaviour.
// Filter is *.scene; default extension is added when the user types just
// "foo" into the Save dialog.
#ifdef _WIN32
std::string OpenAudioDialogNative() {
    char buf[MAX_PATH * 3] = {0};   // in UTF-8: up to three bytes a character
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = NULL;   // inspector has no window handle; unowned is fine
    ofn.lpstrFile   = buf;
    ofn.nMaxFile    = sizeof(buf);
    ofn.lpstrFilter = "Audio (*.wav;*.mp3;*.flac;*.ogg)\0*.wav;*.mp3;*.flac;*.ogg\0All Files\0*.*\0";
    ofn.lpstrTitle  = "Select Audio Clip";
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&ofn) ? std::string(buf) : std::string();
}

static std::string OpenModelDialogNative(GLFWwindow* window) {
    char buf[MAX_PATH * 3] = {0};   // in UTF-8: up to three bytes a character
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = window ? glfwGetWin32Window(window) : NULL;
    ofn.lpstrFile   = buf;
    ofn.nMaxFile    = sizeof(buf);
    ofn.lpstrFilter = "Rigged Model (*.gltf;*.glb)\0*.gltf;*.glb\0All Files\0*.*\0";
    ofn.lpstrTitle  = "Import Skinned Model";
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&ofn) ? std::string(buf) : std::string();
}
#else
std::string OpenAudioDialogNative() {
    return gws::platform::browse_file("Select Audio Clip");
}
static std::string OpenModelDialogNative(GLFWwindow*) {
    return gws::platform::browse_file("Import Skinned Model");
}
#endif

// Stable content GUID from a path — mirrors schizo::assets::asset_id_from_path
// (FNV-1a 64, low bit forced set) so audio clip GUIDs match the asset system
// without pulling the asset-pipeline header into this TU.
uint64_t AudioGuidFromPath(const std::string& p) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : p) { h ^= c; h *= 1099511628211ull; }
    return h | 1ull;
}

// ============================================================================
// "Keep changes from play?" — shown on Stop when play changed something.
//
// Nothing has been kept at the point this opens: StopPlayback already restored
// the authored scene. Every row is an opt-in re-application, so closing the
// window with Escape or Discard leaves exactly the pre-play state.
// ============================================================================
// ============================================================================
// "This scene changed on disk" — the half of hot reload that must not be automatic.
//
// Every other asset type reloads silently, because the worst case is a texture
// popping. A scene is different: reloading throws away everything unsaved in the
// editor, and the change on disk may be a git pull, a teammate, or an agent.
// Silently reloading would be the single most destructive thing hot reload
// could do, which is why 2.4 left scenes for last rather than treating them
// like meshes.
//
// So the rule is: reload automatically ONLY when there is nothing to lose.
// With unsaved changes, stop and ask — and make "keep mine" the safe default by
// requiring an explicit click to discard.
// ============================================================================
void ShowSceneReloadPrompt(EditorState& editor_state) {
    if (!editor_state.show_scene_reload_prompt) return;

    ImGui::SetNextWindowSize(ImVec2(520, 0), ImGuiCond_Always);
    if (!ImGui::Begin("Scene changed on disk", &editor_state.show_scene_reload_prompt,
                      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    ImGui::TextWrapped("%s was modified outside the editor.",
                       editor_state.editor_scene->GetSceneFilepath().c_str());
    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.92f, 0.72f, 0.35f, 1.0f),
                       "You have unsaved changes. Reloading discards them.");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (ImGui::Button("Keep my version", ImVec2(150, 0))) {
        // Deliberately does nothing to the file. The next save overwrites the
        // on-disk version, which is what "keep mine" has to mean.
        editor_state.show_scene_reload_prompt = false;
        editor_state.scene_changed_on_disk = false;
        editor_state.set_status("Kept the in-editor scene; disk version ignored");
    }
    ImGui::SameLine();
    if (ImGui::Button("Save mine over it", ImVec2(150, 0))) {
        const std::string path = editor_state.editor_scene->GetSceneFilepath();
        if (!path.empty() && SaveSceneTo(editor_state, path)) {
            editor_state.show_scene_reload_prompt = false;
            editor_state.scene_changed_on_disk = false;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Discard mine, reload", ImVec2(160, 0))) {
        const std::string path = editor_state.editor_scene->GetSceneFilepath();
        if (!path.empty() && OpenSceneFile(editor_state, path)) {
            editor_state.selected_entity_id = 0;
            editor_state.set_status("Reloaded scene from disk");
        }
        editor_state.show_scene_reload_prompt = false;
        editor_state.scene_changed_on_disk = false;
    }

    ImGui::End();
}

// ============================================================================
// Screenshot: read the presented swapchain image back and write a .tga.
//
// TGA because it needs no library — 18 bytes of header and raw BGR, which is
// exactly the swapchain's channel order. The point is not image quality; it is
// being able to SEE what the editor put on screen, from a headless run, on
// someone else's machine.
// ============================================================================
// The readback is RECORDED into the final frame's own command buffer, between
// the UI pass and vkEndCommandBuffer, while the swapchain image is still
// acquired. It used to run as a separate submission after the present -- on an
// image no longer owned by the application, which the validation layers flag
// on every screenshot run. (The copy also lacked TRANSFER_SRC on the swapchain,
// which failed first and hid it.)
struct SwapchainCapture {
    VkBuffer       buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint32_t       w = 0, h = 0;
};

static bool record_swapchain_capture(gws::renderer::gpu::VulkanDevice& device,
                                     gws::renderer::gpu::VulkanSwapchain* swapchain,
                                     uint32_t image_index, VkCommandBuffer cmd,
                                     SwapchainCapture& cap) {
    if (swapchain == nullptr || cmd == VK_NULL_HANDLE) return false;
    VkDevice vk = device.get_device();
    cap.w = swapchain->get_width();
    cap.h = swapchain->get_height();
    const VkDeviceSize bytes = VkDeviceSize(cap.w) * cap.h * 4;
    const VkImage src = swapchain->get_image(image_index);

    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(vk, &bi, nullptr, &cap.buf) != VK_SUCCESS) return false;
    VkMemoryRequirements req{}; vkGetBufferMemoryRequirements(vk, cap.buf, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = device.find_memory_type(
        req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &cap.mem) != VK_SUCCESS) {
        vkDestroyBuffer(vk, cap.buf, nullptr); cap.buf = VK_NULL_HANDLE; return false;
    }
    vkBindBufferMemory(vk, cap.buf, cap.mem, 0);

    auto barrier = [&](VkImageLayout from, VkImageLayout to, VkAccessFlags srcA, VkAccessFlags dstA,
                       VkPipelineStageFlags srcS, VkPipelineStageFlags dstS) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = from; b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = src;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.srcAccessMask = srcA; b.dstAccessMask = dstA;
        vkCmdPipelineBarrier(cmd, srcS, dstS, 0, 0, nullptr, 0, nullptr, 1, &b);
    };
    // The UI pass left the image in PRESENT_SRC; read it, then hand it back.
    barrier(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {cap.w, cap.h, 1};
    vkCmdCopyImageToBuffer(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, cap.buf, 1, &region);
    barrier(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_TRANSFER_READ_BIT, 0,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    return true;
}

// Call once the frame that recorded the capture has finished (its fence).
static void write_swapchain_capture(gws::renderer::gpu::VulkanDevice& device,
                                    SwapchainCapture& cap, const std::string& path) {
    VkDevice vk = device.get_device();
    if (cap.buf == VK_NULL_HANDLE) return;
    const uint32_t w = cap.w, h = cap.h;
    const VkDeviceSize bytes = VkDeviceSize(w) * h * 4;
    void* mapped = nullptr;
    if (vkMapMemory(vk, cap.mem, 0, bytes, 0, &mapped) == VK_SUCCESS && mapped) {
        const uint8_t* px = static_cast<const uint8_t*>(mapped);
        // Swapchain is B8G8R8A8, which is already TGA's channel order.
        std::vector<uint8_t> out;
        out.reserve(18 + size_t(w) * h * 3);
        const uint8_t hdr[18] = {0,0,2,0,0,0,0,0,0,0,0,0,
                                 uint8_t(w & 0xFF), uint8_t((w >> 8) & 0xFF),
                                 uint8_t(h & 0xFF), uint8_t((h >> 8) & 0xFF),
                                 24, 0};
        out.insert(out.end(), hdr, hdr + 18);
        // TGA rows run bottom-up.
        double lum_sum = 0.0; uint64_t white_px = 0;
        for (int y = int(h) - 1; y >= 0; --y) {
            const uint8_t* row = px + size_t(y) * w * 4;
            for (uint32_t x = 0; x < w; ++x) {
                const uint8_t b = row[x*4+0], g = row[x*4+1], r = row[x*4+2];
                out.push_back(b); out.push_back(g); out.push_back(r);
                lum_sum += (0.2126*r + 0.7152*g + 0.0722*b);
                if (r > 250 && g > 250 && b > 250) ++white_px;
            }
        }
        vkUnmapMemory(vk, cap.mem);
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(out.data()),
                static_cast<std::streamsize>(out.size()));
        const double total = double(w) * h;
        // The numbers matter as much as the file: they make "the screen is
        // white" a measurement rather than a description.
        spdlog::info("[screenshot] wrote {} ({}x{}) — mean luminance {:.1f}/255, "
                     "pure-white pixels {:.1f}%",
                     path, w, h, lum_sum / total, 100.0 * double(white_px) / total);
    }
    vkFreeMemory(vk, cap.mem, nullptr);
    vkDestroyBuffer(vk, cap.buf, nullptr);
    cap = SwapchainCapture{};
}

// GWS_TEST_SHOTS_ASYNC: a capture read back once its frame's fence has been
// waited on anyway (no stall), kept in memory at half size, and written when
// the run ends -- a sequence of frames with the timing of an ordinary run.
struct HeldShot {
    uint32_t frame = 0, w = 0, h = 0;
    std::vector<uint8_t> bgr;   // top-down rows
};
static void hold_swapchain_capture(gws::renderer::gpu::VulkanDevice& device, SwapchainCapture& cap, uint32_t frame,
                                   std::vector<HeldShot>& held) {
    VkDevice vk = device.get_device();
    if (cap.buf == VK_NULL_HANDLE) return;
    void* mapped = nullptr;
    const VkDeviceSize bytes = VkDeviceSize(cap.w) * cap.h * 4;
    if (vkMapMemory(vk, cap.mem, 0, bytes, 0, &mapped) == VK_SUCCESS && mapped) {
        HeldShot s;
        s.frame = frame;
        s.w = cap.w / 2;
        s.h = cap.h / 2;
        s.bgr.resize(size_t(s.w) * s.h * 3);
        const uint8_t* px = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0; y < s.h; ++y)
            for (uint32_t x = 0; x < s.w; ++x) {
                const uint8_t* p = px + (size_t(y * 2) * cap.w + x * 2) * 4;
                uint8_t* o = &s.bgr[(size_t(y) * s.w + x) * 3];
                o[0] = p[0]; o[1] = p[1]; o[2] = p[2];
            }
        vkUnmapMemory(vk, cap.mem);
        held.push_back(std::move(s));
    }
    vkFreeMemory(vk, cap.mem, nullptr);
    vkDestroyBuffer(vk, cap.buf, nullptr);
    cap = SwapchainCapture{};
}
static void write_held_shots(const std::vector<HeldShot>& held, const std::string& path) {
    for (const HeldShot& s : held) {
        std::string p = path;
        const size_t dot = p.rfind('.');
        p.insert(dot == std::string::npos ? p.size() : dot, "_" + std::to_string(s.frame));
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        const uint8_t hdr[18] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                 uint8_t(s.w & 0xFF), uint8_t((s.w >> 8) & 0xFF),
                                 uint8_t(s.h & 0xFF), uint8_t((s.h >> 8) & 0xFF), 24, 0x20};   // top-down
        f.write(reinterpret_cast<const char*>(hdr), 18);
        f.write(reinterpret_cast<const char*>(s.bgr.data()), static_cast<std::streamsize>(s.bgr.size()));
    }
    if (!held.empty()) spdlog::info("[screenshot] wrote {} held frame(s) ({}x{})", held.size(), held[0].w, held[0].h);
}

// GWS_FLICKER_DIR=<dir>: the flicker recorder. Every frame's picture (half
// size) and its numbers -- the camera, the frame time, what occlusion culling
// and foliage did -- go into a ring of the last 240 frames. F10, and the end of
// the run, write the ring to <dir>/<n>/: what was on screen just before
// someone saw something wrong, at the game's own timing. The copy is read when
// that frame's fence is waited on anyway (nothing waits for it), from
// CPU-cached memory, at half size.
struct FlickerRecorder {
    struct Slot {
        VkBuffer       buf = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        void*          map = nullptr;
        bool           coherent = true;
        VkImage        img = VK_NULL_HANDLE;   // the frame at half size (a GPU blit)
        VkDeviceMemory img_mem = VK_NULL_HANDLE;
        bool           img_fresh = true;       // its layout is still UNDEFINED
        uint32_t       w = 0, h = 0, frame = 0;   // w, h: the half size
        bool           pending = false;
        std::string    line;
    };
    static constexpr size_t kRing = 240;
    std::string dir;
    Slot        slots[4];
    std::vector<HeldShot>    ring;
    std::vector<std::string> lines;
    size_t next = 0, filled = 0;
    int    dumps = 0;
    bool   f10_was = false;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();

    bool enabled() const { return !dir.empty(); }

    bool ensure(gws::renderer::gpu::VulkanDevice& device, Slot& s, uint32_t w, uint32_t h, VkFormat fmt) {
        if (s.buf != VK_NULL_HANDLE && s.w == w && s.h == h) return true;
        free_slot(device, s);
        VkDevice vk = device.get_device();
        {
            VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ii.imageType = VK_IMAGE_TYPE_2D;
            ii.format = fmt;
            ii.extent = {w, h, 1};
            ii.mipLevels = ii.arrayLayers = 1;
            ii.samples = VK_SAMPLE_COUNT_1_BIT;
            ii.tiling = VK_IMAGE_TILING_OPTIMAL;
            ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (vkCreateImage(vk, &ii, nullptr, &s.img) != VK_SUCCESS) { s.img = VK_NULL_HANDLE; return false; }
            VkMemoryRequirements ir{};
            vkGetImageMemoryRequirements(vk, s.img, &ir);
            VkMemoryAllocateInfo ia{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ia.allocationSize = ir.size;
            ia.memoryTypeIndex = device.find_memory_type(ir.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (vkAllocateMemory(vk, &ia, nullptr, &s.img_mem) != VK_SUCCESS) { free_slot(device, s); return false; }
            vkBindImageMemory(vk, s.img, s.img_mem, 0);
            s.img_fresh = true;
        }
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = VkDeviceSize(w) * h * 4;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(vk, &bi, nullptr, &s.buf) != VK_SUCCESS) { s.buf = VK_NULL_HANDLE; return false; }
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(vk, s.buf, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        // Cached memory: the CPU reads it every frame (uncached reads crawl).
        try {
            ai.memoryTypeIndex = device.find_memory_type(req.memoryTypeBits,
                                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            VkPhysicalDeviceMemoryProperties mp{};
            vkGetPhysicalDeviceMemoryProperties(device.get_physical_device(), &mp);
            s.coherent = (mp.memoryTypes[ai.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        } catch (...) {
            ai.memoryTypeIndex = device.find_memory_type(req.memoryTypeBits,
                                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            s.coherent = true;
        }
        if (vkAllocateMemory(vk, &ai, nullptr, &s.mem) != VK_SUCCESS) { free_slot(device, s); return false; }
        vkBindBufferMemory(vk, s.buf, s.mem, 0);
        if (vkMapMemory(vk, s.mem, 0, VK_WHOLE_SIZE, 0, &s.map) != VK_SUCCESS) { free_slot(device, s); return false; }
        s.w = w;
        s.h = h;
        return true;
    }
    void free_slot(gws::renderer::gpu::VulkanDevice& device, Slot& s) {
        VkDevice vk = device.get_device();
        if (s.map) vkUnmapMemory(vk, s.mem);
        if (s.buf) vkDestroyBuffer(vk, s.buf, nullptr);
        if (s.mem) vkFreeMemory(vk, s.mem, nullptr);
        if (s.img) vkDestroyImage(vk, s.img, nullptr);
        if (s.img_mem) vkFreeMemory(vk, s.img_mem, nullptr);
        s = Slot{};
    }
    /// Record this frame's copy (after the UI pass, the image in PRESENT_SRC).
    void record(gws::renderer::gpu::VulkanDevice& device, gws::renderer::gpu::VulkanSwapchain* swapchain,
                uint32_t image_index, VkCommandBuffer cmd, Slot& s, uint32_t frame, std::string line) {
        if (!swapchain) return;
        const uint32_t fw = swapchain->get_width(), fh = swapchain->get_height();
        if (!ensure(device, s, fw / 2, fh / 2, swapchain->get_format())) return;
        const VkImage src = swapchain->get_image(image_index);
        auto barrier_on = [&](VkImage im, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da,
                              VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.oldLayout = from; b.newLayout = to;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = im;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            b.srcAccessMask = sa; b.dstAccessMask = da;
            vkCmdPipelineBarrier(cmd, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
        };
        auto barrier = [&](VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da,
                           VkPipelineStageFlags ss, VkPipelineStageFlags ds) { barrier_on(src, from, to, sa, da, ss, ds); };
        barrier(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        // Half size on the GPU, then a quarter of the bytes over the bus.
        barrier_on(s.img, s.img_fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        s.img_fresh = false;
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32_t>(s.w * 2), static_cast<int32_t>(s.h * 2), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstOffsets[1] = {static_cast<int32_t>(s.w), static_cast<int32_t>(s.h), 1};
        vkCmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                       VK_FILTER_NEAREST);
        barrier_on(s.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {s.w, s.h, 1};
        vkCmdCopyImageToBuffer(cmd, s.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.buf, 1, &region);
        VkBufferMemoryBarrier hb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        hb.buffer = s.buf;
        hb.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hb, 0, nullptr);
        barrier(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_ACCESS_TRANSFER_READ_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        s.frame = frame;
        s.line = std::move(line);
        s.pending = true;
    }
    /// The frame that used this slot has finished (its fence): into the ring.
    void take(gws::renderer::gpu::VulkanDevice& device, Slot& s) {
        if (!s.pending || !s.map) return;
        s.pending = false;
        if (!s.coherent) {
            VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            r.memory = s.mem;
            r.size = VK_WHOLE_SIZE;
            vkInvalidateMappedMemoryRanges(device.get_device(), 1, &r);
        }
        if (ring.size() < kRing) { ring.resize(kRing); lines.resize(kRing); }
        HeldShot& o = ring[next];
        o.frame = s.frame;
        o.w = s.w;
        o.h = s.h;
        o.bgr.resize(size_t(o.w) * o.h * 3);
        const uint8_t* px = static_cast<const uint8_t*>(s.map);
        uint8_t* out = o.bgr.data();
        for (size_t i = 0, n = size_t(o.w) * o.h; i < n; ++i, px += 4, out += 3) { out[0] = px[0]; out[1] = px[1]; out[2] = px[2]; }
        lines[next] = std::move(s.line);
        next = (next + 1) % kRing;
        filled = std::min(filled + 1, kRing);
    }
    /// The ring to <dir>/<n>/ on a thread of its own (the game goes on).
    void dump(const char* why) {
        if (filled == 0) return;
        std::vector<HeldShot> shots;
        std::vector<std::string> ls;
        shots.reserve(filled);
        for (size_t i = 0; i < filled; ++i) {
            const size_t k = (next + kRing - filled + i) % kRing;
            shots.push_back(ring[k]);
            ls.push_back(lines[k]);
        }
        const std::string out = dir + "/" + std::to_string(++dumps);
        std::error_code ec;
        std::filesystem::create_directories(out, ec);
        spdlog::info("[flicker] {}: writing the last {} frame(s) ({} .. {}) to {}", why, shots.size(), shots.front().frame,
                     shots.back().frame, out);
        std::thread([out, shots = std::move(shots), ls = std::move(ls)]() {
            write_held_shots(shots, out + "/f.tga");
            std::ofstream csv(out + "/frames.csv", std::ios::trunc);
            csv << "frame,t_ms,dt_ms,cam_x,cam_y,cam_z,fwd_x,fwd_y,fwd_z,draws,drawn,hzb_off,hzb_partly,hzb_behind,pyramid,"
                   "moved_fast,foliage_instances,foliage_draws,playing\n";
            for (const auto& l : ls) csv << l << "\n";
        }).detach();
    }
};

// Last RESOLVED per-stage GPU times (ms). Captured right after
// resolve_timings() because the graph clears its *_us fields during the next
// execute(), so any later read reports zero.
// GPU identity for crash/hang reports. A graphics freeze that does not say
// which GPU and driver it happened on is hard to act on, and the report is
// written long after this becomes known.
// The effects' off switches, live (View > Debug switches; GWS_NO_FX=1 ... at start).
static bool fx_off(::gws::live::Id id) { return ::gws::live::on(::gws::live::NoFx) || ::gws::live::on(id); }
// Is the volumetric fog running (the Inspector tells a fog volume's author when it is not)?
static bool g_froxel_fog_on = false;
static std::string g_gpu_info;

// ---- frame checkpoints -----------------------------------------------------
// Every profiler zone summed to ~11ms on a 3367ms frame, so the stall lives
// between the zones. Checkpoints bracket the whole loop body and report the
// largest GAP, which localizes a stall no zone covers.
struct FrameCheckpoints {
    struct P { const char* label; std::chrono::steady_clock::time_point t; };
    std::vector<P> pts;
    void reset()               { pts.clear(); }
    void mark(const char* lbl) { pts.push_back({lbl, std::chrono::steady_clock::now()}); }
    double total_ms() const {
        if (pts.size() < 2) return 0.0;
        return std::chrono::duration<double, std::milli>(
                   pts.back().t - pts.front().t).count();
    }
    std::string worst_gap() const {
        if (pts.size() < 2) return "(no checkpoints)";
        size_t worst = 1; double worst_ms = -1.0;
        for (size_t i = 1; i < pts.size(); ++i) {
            const double ms = std::chrono::duration<double, std::milli>(
                                  pts[i].t - pts[i-1].t).count();
            if (ms > worst_ms) { worst_ms = ms; worst = i; }
        }
        char b[256];
        std::snprintf(b, sizeof b, "%s -> %s = %.1f ms",
                      pts[worst-1].label, pts[worst].label, worst_ms);
        return b;
    }
    // Every gap, in order. The profiler's zones cover named work; this covers
    // the frame, so the two together show time that no zone accounts for --
    // at 20k entities that was a quarter of the frame.
    std::string all_gaps() const {
        std::string out;
        char b[160];
        for (size_t i = 1; i < pts.size(); ++i) {
            const double ms = std::chrono::duration<double, std::milli>(
                                  pts[i].t - pts[i-1].t).count();
            std::snprintf(b, sizeof b, "%s%s->%s %.3f", out.empty() ? "" : " | ",
                          pts[i-1].label, pts[i].label, ms);
            out += b;
        }
        return out;
    }
};
static FrameCheckpoints g_cp;

// Foliage benchmark (0.9.13, foliage plan phase 0): CPU time of the foliage
// draw-list build this frame; written with the GPU stage times by
// GWS_TEST_FOLIAGE_STATS.
static double g_foliage_cpu_ms = 0.0;
// The last frame's own work on the main thread: its wall time less what it spent
// waiting -- for the GPU (fence), a swapchain image, and present (vsync). Shown
// by View > Debug switches; meaningful with vsync on too.
static double g_frame_wait_ms = 0.0;
static double g_frame_work_ms = 0.0;
// GWS_TEST_HOTLOOP=1 (automation): a known hot loop, its own function, for
// the sampler (D4) to find down to the line. Not inlined, so it has a name.
__attribute__((noinline)) static double test_hot_loop(int n) {
    volatile double acc = 0.0;
    for (int i = 1; i < n; ++i) acc = acc + std::sqrt(double(i)) * 1.0000001;   // the hot line
    return acc;
}

// Something that happened, as a marker on the trace's timeline (see
// docs/testing/TRACKING.md): a spike then shows what coincided with it -- a scene
// load, Play starting, a reload, a switch flipped, the window minimised.
static void trace_event(const std::string& what) {
    if (gws::trace::enabled()) gws::trace::instant("event", what, 0);
}

struct FrameWait {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~FrameWait() { g_frame_wait_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
};
static double g_gpu_shadow_ms = 0.0, g_gpu_geometry_ms = 0.0, g_gpu_lighting_ms = 0.0,
              g_gpu_transparent_ms = 0.0, g_gpu_post_ms = 0.0;

// ============================================================================
// Background work — visible, and interruptible.
//
// Shows only while something is running, or briefly after a failure. A panel
// that is always on screen showing "0 tasks" is furniture; one that appears
// exactly when the editor is busy is information.
// ============================================================================
void ShowTaskPanel(EditorState& editor_state) {
    if (!editor_state.show_task_panel) return;
    const auto tasks = editor_state.tasks.snapshot();
    if (tasks.empty()) return;

    bool anything_worth_showing = false;
    for (const auto& t : tasks) {
        // Game export owns a dedicated fixed-size progress dialog. Showing the
        // same task here created a second auto-resizing progress window whose
        // changing CMake status text made it grow throughout the build.
        if (t.id == editor_state.game_export_task_id) continue;
        if (t.state == gws::tasks::TaskState::Pending ||
            t.state == gws::tasks::TaskState::Running ||
            t.state == gws::tasks::TaskState::Failed) { anything_worth_showing = true; break; }
    }
    if (!anything_worth_showing) return;

    ImGui::SetNextWindowSize(ImVec2(420, 0), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Background tasks", &editor_state.show_task_panel,
                      ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing)) {
        ImGui::End();
        return;
    }

    for (const auto& t : tasks) {
        using S = gws::tasks::TaskState;
        if (t.id == editor_state.game_export_task_id) continue;
        if (t.state == S::Succeeded || t.state == S::Cancelled) continue;

        ImGui::PushID(static_cast<int>(t.id));
        if (t.state == S::Failed) {
            ImGui::TextColored(ImVec4(0.92f, 0.45f, 0.42f, 1.0f), "%s — failed", t.label.c_str());
            if (!t.error.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("(?)");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", t.error.c_str());
            }
        } else {
            ImGui::TextUnformatted(t.label.c_str());
            // A negative fraction means the task genuinely does not know how far
            // along it is. An indeterminate bar says that; a bar parked at 0
            // would look like nothing is happening.
            if (t.progress < 0.0f) ImGui::ProgressBar(-1.0f * ImGui::GetTime(), ImVec2(-70, 0), "working");
            else                   ImGui::ProgressBar(t.progress, ImVec2(-70, 0));
            ImGui::SameLine();
            if (ImGui::SmallButton("Cancel")) editor_state.tasks.cancel(t.id);
            if (!t.status.empty()) ImGui::TextDisabled("%s", t.status.c_str());
        }
        ImGui::PopID();
    }

    ImGui::End();
}

void ShowPlayChangesDialog(EditorState& editor_state) {
    if (!editor_state.show_play_changes_popup) return;

    auto& report = editor_state.pending_play_changes;
    ImGui::SetNextWindowSize(ImVec2(620, 420), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Changes from play mode", &editor_state.show_play_changes_popup)) {
        ImGui::End();
        return;
    }

    ImGui::TextWrapped(
        "Play mode changed %d value(s). They have already been reverted — tick the ones "
        "to re-apply to the scene.", static_cast<int>(report.changes.size()));

    if (report.entities_spawned || report.entities_destroyed) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.35f, 1.0f),
            "Not tracked: %d entity(s) spawned and %d destroyed during play. "
            "Only value changes on entities that existed before play can be kept.",
            static_cast<int>(report.entities_spawned),
            static_cast<int>(report.entities_destroyed));
    }

    ImGui::Spacing();
    if (ImGui::SmallButton("Select all")) for (auto& c : report.changes) c.keep = true;
    ImGui::SameLine();
    if (ImGui::SmallButton("Select none")) for (auto& c : report.changes) c.keep = false;
    ImGui::Separator();

    const float footer = ImGui::GetFrameHeightWithSpacing() + 8.0f;
    if (ImGui::BeginChild("##play_change_rows", ImVec2(0, -footer))) {
        if (ImGui::BeginTable("##changes", 3,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Keep", ImGuiTableColumnFlags_WidthFixed, 40.0f);
            ImGui::TableSetupColumn("Entity", ImGuiTableColumnFlags_WidthFixed, 160.0f);
            ImGui::TableSetupColumn("What changed");
            ImGui::TableHeadersRow();

            for (size_t i = 0; i < report.changes.size(); ++i) {
                auto& c = report.changes[i];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::PushID(static_cast<int>(i));
                ImGui::Checkbox("##keep", &c.keep);
                ImGui::PopID();
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(c.entity_name.c_str());
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%s — %s", c.component.c_str(), c.summary.c_str());
            }
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();

    int selected = 0;
    for (const auto& c : report.changes) if (c.keep) ++selected;

    ImGui::BeginDisabled(selected == 0);
    if (ImGui::Button(selected ? "Keep selected" : "Keep selected (none)")) {
        auto scene = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr;
        // Capture what these rows are about to overwrite, BEFORE applying --
        // afterwards the authored values are gone. The inverse of an apply is
        // another apply, so undo cannot disagree with redo.
        auto undo_rows = schizo::editor::PlayModeChanges::SnapshotCurrent(
            report.changes, scene, editor_state.ecs_bridge);
        auto redo_rows = report.changes;

        const size_t n = schizo::editor::PlayModeChanges::Apply(
            report.changes, scene, editor_state.ecs_bridge);
        spdlog::info("Kept {} change(s) from play mode", n);

        if (n > 0 && scene) {
            auto* bridge = editor_state.ecs_bridge;
            auto cmd = std::make_unique<schizo::editor::FunctionCommand>(
                [scene, bridge, redo_rows, &editor_state]() {
                    schizo::editor::PlayModeChanges::Apply(redo_rows, scene, bridge);
                    editor_state.editor_scene->MarkModified();
                },
                [scene, bridge, undo_rows, &editor_state]() {
                    schizo::editor::PlayModeChanges::Apply(undo_rows, scene, bridge);
                    editor_state.editor_scene->MarkModified();
                },
                "Keep " + std::to_string(n) + " play-mode change(s)");
            editor_state.undo_redo_manager.PushExecuted(std::move(cmd));   // already applied
            editor_state.editor_scene->MarkModified();
        }

        report = {};
        editor_state.show_play_changes_popup = false;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Discard all")) {
        report = {};
        editor_state.show_play_changes_popup = false;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%d of %d selected", selected, static_cast<int>(report.changes.size()));

    ImGui::End();
}

// ============================================================================
// Dock Layout (Unity-style fixed/tiled workspace)
// ============================================================================

// Bump when the docked-panel set changes so an existing editor.ini layout
// (which predates a new panel) is rebuilt once into the default arrangement.
static constexpr int kEditorDockLayoutVersion = 2;   // 2 = added Output + Terminal

// Build the default docked layout into `dockspace_id`: a Unity-classic
// arrangement — Hierarchy (left), Viewport (center), Inspector (right), and a
// bottom strip with Asset Browser / Performance / Debug / Post-Processing /
// Playback tabbed together. The window names MUST match each panel's exact
// ImGui::Begin() title (including any "##suffix").
static void BuildEditorDockLayout(ImGuiID dockspace_id, ImVec2 size) {
    ImGui::DockBuilderRemoveNode(dockspace_id);                                  // wipe any prior layout
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, size);

    // Split the central node into the four Unity regions. Each split shrinks
    // `center`, which ends up as the middle viewport node.
    ImGuiID center = dockspace_id;
    ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down,  0.26f, nullptr, &center);
    ImGuiID left   = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left,  0.18f, nullptr, &center);
    ImGuiID right  = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.24f, nullptr, &center);

    ImGui::DockBuilderDockWindow("Viewport",             center);
    ImGui::DockBuilderDockWindow("Scene Hierarchy",      left);
    ImGui::DockBuilderDockWindow("Inspector",            right);
    ImGui::DockBuilderDockWindow("Asset Browser##panel", bottom);
    ImGui::DockBuilderDockWindow("Performance",          bottom);
    ImGui::DockBuilderDockWindow("Post-Processing",      bottom);
    ImGui::DockBuilderDockWindow("Scene Playback",       bottom);
    ImGui::DockBuilderDockWindow("Output",               bottom);
    ImGui::DockBuilderDockWindow("Terminal",             bottom);

    // The central viewport reads cleaner without a tab bar (it holds only the
    // 3D scene), matching Unity's Scene view.
    if (ImGuiDockNode* c = ImGui::DockBuilderGetNode(center))
        c->LocalFlags |= ImGuiDockNodeFlags_NoTabBar;

    ImGui::DockBuilderFinish(dockspace_id);
}

// ============================================================================
// Menu Functions
// ============================================================================

#if !defined(_WIN32)
// The Linux editor exports through tools/export_game_linux.sh and
// tools/export_game_windows_cross.sh; Windows has its own exporter below.
static std::string ShellQuoteForExport(const std::string& text) {
#if defined(_WIN32)
    std::string quoted = "\"";
    for (const char ch : text) {
        if (ch == '\"') quoted += "\\\"";
        else            quoted += ch;
    }
    quoted += "\"";
    return quoted;
#else
    std::string quoted = "'";
    for (const char ch : text) {
        if (ch == '\'') quoted += "'\\''";
        else            quoted += ch;
    }
    quoted += "'";
    return quoted;
#endif
}

static std::string ExportGameName(const std::string& project_name) {
    std::string sanitized;
    sanitized.reserve(project_name.size());
    for (const char ch : project_name) {
        const bool allowed = std::isalnum(static_cast<unsigned char>(ch)) ||
                             ch == '.' || ch == '_' || ch == '-';
        if (allowed) {
            sanitized += ch;
        } else if (sanitized.empty() || sanitized.back() != '_') {
            sanitized += '_';
        }
    }
    return sanitized.empty() ? "Game" : sanitized;
}

static bool PrepareCurrentSceneForExport(EditorState& editor_state,
                                         std::string& error) {
    namespace fs = std::filesystem;
    const fs::path project_dir = fs::absolute(editor_state.project.project_dir).lexically_normal();
    fs::path scene_path = editor_state.editor_scene->GetSceneFilepath();
    std::error_code ec;
    if (scene_path.empty()) {
        scene_path = editor_state.project.default_scene_path();
        if (fs::exists(scene_path, ec)) {     // the project's scene, and this is another one: not over it
            error = "The open scene has no file yet. Save it first, or open the scene the game starts with.";
            return false;
        }
    }
    scene_path = fs::absolute(scene_path).lexically_normal();

    const fs::path relative_scene = fs::relative(scene_path, project_dir, ec);
    if (ec || relative_scene.empty() ||
        (!relative_scene.empty() && *relative_scene.begin() == "..")) {
        error = "The current scene must be saved inside the project before export.";
        return false;
    }
    if (!editor_state.editor_scene->SaveScene(scene_path.string())) {
        error = "The current scene could not be saved: " + editor_state.editor_scene->SaveError();
        return false;
    }

    // Export what the user is currently looking at, not a stale former entry
    // scene. Persisting the relative path also keeps the project relocatable.
    editor_state.project.default_scene = relative_scene.generic_string();
    const fs::path manifest = project_dir / schizo::project::kManifestFilename;
    if (!schizo::project::ProjectManifest::save(manifest.string(), editor_state.project)) {
        error = "The project manifest could not be updated with the current scene.";
        return false;
    }
    return true;
}

static void StartGameExport(EditorState& editor_state,
                            const std::filesystem::path& destination,
                            GameExportTarget target) {
    namespace fs = std::filesystem;
    const fs::path manifest = fs::path(editor_state.project.project_dir) /
                              schizo::project::kManifestFilename;
    const std::string game_name = ExportGameName(editor_state.project.name);
    std::vector<std::string> commands;
    std::vector<fs::path> package_files;
    std::string platform_name;

    const auto missing_script = [&editor_state](const fs::path& script) {
        editor_state.game_export_succeeded = false;
        editor_state.game_export_result =
            "The exporter is missing from this engine installation:\n" + script.string();
        editor_state.show_game_export_dialog = true;
    };

#if defined(_WIN32)
    if (target != GameExportTarget::Windows) {
        editor_state.game_export_succeeded = false;
        editor_state.game_export_result =
            "Linux export is available from the Linux editor. Windows can export Windows games.";
        editor_state.show_game_export_dialog = true;
        return;
    }
    platform_name = "Windows";
    const fs::path script = schizo::editor::base_dir() / "tools" / "export_game_windows.ps1";
    if (!fs::is_regular_file(script)) { missing_script(script); return; }
    const fs::path output_dir = destination / (game_name + "-windows");
    package_files.push_back(destination / (game_name + "-windows-x86_64.zip"));
    commands.push_back("powershell.exe -NoProfile -ExecutionPolicy Bypass -File " +
                       ShellQuoteForExport(script.string()) + " -ProjectManifest " +
                       ShellQuoteForExport(manifest.string()) + " -OutputDirectory " +
                       ShellQuoteForExport(output_dir.string()) + " 2>&1");
#else
    const bool export_linux = target == GameExportTarget::Linux || target == GameExportTarget::Both;
    const bool export_windows = target == GameExportTarget::Windows || target == GameExportTarget::Both;
    platform_name = target == GameExportTarget::Both ? "Linux + Windows" :
                    (target == GameExportTarget::Windows ? "Windows" : "Linux");
    if (export_linux) {
        const fs::path script = schizo::editor::base_dir() / "tools" / "export_game_linux.sh";
        if (!fs::is_regular_file(script)) { missing_script(script); return; }
        const fs::path output_dir = destination / (game_name + "-linux");
        package_files.push_back(destination / (game_name + "-linux-x86_64.run"));
        commands.push_back(ShellQuoteForExport(script.string()) + " " +
                           ShellQuoteForExport(manifest.string()) + " " +
                           ShellQuoteForExport(output_dir.string()) + " 2>&1");
    }
    if (export_windows) {
        const fs::path script = schizo::editor::base_dir() / "tools" / "export_game_windows_cross.sh";
        if (!fs::is_regular_file(script)) { missing_script(script); return; }
        const fs::path output_dir = destination / (game_name + "-windows");
        package_files.push_back(destination / (game_name + "-windows-x86_64.zip"));
        commands.push_back(ShellQuoteForExport(script.string()) + " " +
                           ShellQuoteForExport(manifest.string()) + " " +
                           ShellQuoteForExport(output_dir.string()) + " 2>&1");
    }
#endif

    for (const fs::path& package : package_files) {
        if (fs::exists(package)) {
            editor_state.game_export_succeeded = false;
            editor_state.game_export_result =
                "Export file already exists. Choose another folder or rename it first:\n" +
                package.string();
            editor_state.show_game_export_dialog = true;
            return;
        }
    }

    editor_state.game_export_running = true;
    editor_state.game_export_succeeded = false;
    editor_state.game_export_platform = platform_name;
    editor_state.game_export_result.clear();
    editor_state.show_game_export_dialog = true;
    editor_state.set_status(std::string(platform_name) + " game export started");

    const uint64_t task_id = editor_state.tasks.submit(
        std::string("Export game for ") + platform_name,
        [commands](gws::tasks::TaskContext& ctx) {
            ctx.set_progress(0.0f, "Starting exporter...");
            for (size_t command_index = 0; command_index < commands.size(); ++command_index) {
            const std::string& command = commands[command_index];
#if defined(_WIN32)
            FILE* pipe = _popen(command.c_str(), "r");
#else
            FILE* pipe = popen(command.c_str(), "r");
#endif
            if (!pipe) throw std::runtime_error("Could not start the game exporter.");

            std::string output;
            float progress = 0.0f;
            int active_step = 1;
            int total_steps = 1;
            char line[1024];
            while (std::fgets(line, sizeof(line), pipe)) {
                output += line;
                if (output.size() > 65536) output.erase(0, output.size() - 65536);

                int step = 0;
                int total = 0;
                if (std::sscanf(line, "[%d/%d]", &step, &total) == 2 && total > 0) {
                    active_step = step;
                    total_steps = total;
                    progress = static_cast<float>(active_step - 1) /
                               static_cast<float>(total_steps);
                } else {
                    int build_percent = 0;
                    if (std::sscanf(line, "[ %d%%]", &build_percent) == 1 &&
                        build_percent >= 0 && build_percent <= 100) {
                        progress = (static_cast<float>(active_step - 1) +
                                    static_cast<float>(build_percent) / 100.0f) /
                                   static_cast<float>(total_steps);
                    }
                }
                std::string status = line;
                while (!status.empty() && (status.back() == '\r' || status.back() == '\n'))
                    status.pop_back();
                if (status.size() > 180) status = status.substr(0, 177) + "...";
                const float combined_progress =
                    (static_cast<float>(command_index) + progress) /
                    static_cast<float>(commands.size());
                ctx.set_progress(combined_progress, std::move(status));
            }
#if defined(_WIN32)
            const int result = _pclose(pipe);
#else
            const int result = pclose(pipe);
#endif
            if (result != 0) {
                constexpr size_t kMaxErrorCharacters = 2400;
                if (output.size() > kMaxErrorCharacters)
                    output = "...\n" + output.substr(output.size() - kMaxErrorCharacters);
                throw std::runtime_error(output.empty() ?
                    "The game exporter failed without producing output." : output);
            }
            }
            ctx.set_progress(1.0f, "Export complete");
        },
        [&editor_state, package_files](const gws::tasks::TaskInfo& info) {
            editor_state.game_export_running = false;
            editor_state.game_export_succeeded =
                info.state == gws::tasks::TaskState::Succeeded;
            if (editor_state.game_export_succeeded) {
                editor_state.game_export_result.clear();
                for (const fs::path& package : package_files) {
                    if (!editor_state.game_export_result.empty())
                        editor_state.game_export_result += "\n";
                    editor_state.game_export_result += package.string();
                }
                editor_state.set_status("Game export completed");
            } else {
                editor_state.game_export_result = info.error.empty()
                    ? "The game export was cancelled."
                    : info.error;
                editor_state.set_status("Game export failed");
            }
        });

    if (task_id == 0) {
        editor_state.game_export_running = false;
        editor_state.game_export_succeeded = false;
        editor_state.game_export_result = "The background export task could not be created.";
    } else {
        editor_state.game_export_task_id = task_id;
    }
}
#endif

// ---- Export Game (Windows) ---------------------------------------------------
//
// One dialog: the game's name, version, start scene, icon, how it starts, what
// is left out -- with what an export would make shown live -- then the export
// in the background (game_export.h does the work), then Play / Open Folder.
#if defined(_WIN32)
namespace {
struct ExportDialogText {
    char title[128]{}, version[32]{}, icon[260]{}, output[520]{}, exclude[4096]{}, include[2048]{};
};
ExportDialogText& export_text() { static ExportDialogText b; return b; }

void export_copy(char* dst, size_t n, const std::string& s) { std::snprintf(dst, n, "%s", s.c_str()); }

std::string export_trim(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

std::vector<std::string> export_lines(const char* text) {
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line))
        if (!export_trim(line).empty()) out.push_back(export_trim(line));
    return out;
}

std::string export_size(uint64_t b) {
    char buf[32];
    if (b >= 1024ull * 1024 * 1024) std::snprintf(buf, sizeof buf, "%.1f GB", b / (1024.0 * 1024 * 1024));
    else if (b >= 1024ull * 1024)   std::snprintf(buf, sizeof buf, "%.1f MB", b / (1024.0 * 1024));
    else                            std::snprintf(buf, sizeof buf, "%.0f KB", b / 1024.0);
    return buf;
}

std::filesystem::path this_program() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf);
}
}  // namespace

static void LoadExportDialog(EditorState& es) {
    namespace gx = schizo::editor::gexport;
    es.export_settings = gx::load_settings(es.project.project_dir);
    if (es.export_settings.start_scene.empty()) es.export_settings.start_scene = es.project.default_scene;
    auto& b = export_text();
    const auto& s = es.export_settings;
    export_copy(b.title, sizeof b.title, s.title.empty() ? es.project.name : s.title);
    export_copy(b.version, sizeof b.version, s.version);
    export_copy(b.icon, sizeof b.icon, s.icon);
    export_copy(b.output, sizeof b.output, s.output_dir);
    std::string ex, in;
    for (const auto& e : s.exclude) ex += e + "\n";
    for (const auto& i : s.include) in += i + "\n";
    export_copy(b.exclude, sizeof b.exclude, ex);
    export_copy(b.include, sizeof b.include, in);
    es.export_plan_dirty = true;
    es.export_plan_changed_at = -1.0;
    es.export_settings_changed = false;
    es.export_save_scene = true;
}

static void ExportSettingsFromText(EditorState& es) {
    auto& s = es.export_settings;
    const auto& b = export_text();
    s.title = export_trim(b.title);
    s.version = export_trim(b.version);
    s.icon = export_trim(b.icon);
    s.output_dir = export_trim(b.output);
    s.exclude = export_lines(b.exclude);
    s.include = export_lines(b.include);
}

static void StartWindowsGameExport(EditorState& es) {
    namespace gx = schizo::editor::gexport;
    gx::Request rq;
    rq.project_dir = std::filesystem::absolute(es.project.project_dir);
    rq.project_name = es.project.name;
    rq.default_scene = es.project.default_scene;
    rq.engine_version = GWS_ENGINE_VERSION;
    rq.settings = es.export_settings;
    rq.runtime_exe = this_program();
    rq.engine_root = schizo::editor::base_dir();
    rq.build_native = [](const std::string& rel, const std::filesystem::path& out, std::string& err) {
        return schizo::editor::export_cpp_script(rel, out.string(), err);
    };
    rq.build_csharp = [](const std::string& rel, const std::filesystem::path& out, std::string& err) {
        return schizo::editor::export_cs_script(rel, out.string(), err);
    };
    auto result = std::make_shared<gx::Result>();
    es.game_export_running = true;
    es.game_export_succeeded = false;
    es.game_export_platform = "Windows";
    es.game_export_result.clear();
    es.game_export_warnings.clear();
    es.game_export_folder.clear();
    es.game_export_exe.clear();
    es.show_game_export_dialog = true;
    es.set_status("Exporting the game...");
    const uint64_t task_id = es.tasks.submit(
        "Export game",
        [rq, result](gws::tasks::TaskContext& ctx) {
            gx::Request r = rq;
            r.progress = [&ctx](float f, const std::string& what) { ctx.set_progress(f, what); };
            *result = gx::run(r);
            if (!result->ok) throw std::runtime_error(result->message);
        },
        [&es, result](const gws::tasks::TaskInfo& info) {
            es.game_export_running = false;
            es.game_export_succeeded = info.state == gws::tasks::TaskState::Succeeded;
            es.game_export_result = es.game_export_succeeded ? result->message
                                    : (info.error.empty() ? std::string("The export was cancelled.") : info.error);
            es.game_export_warnings = result->warnings;
            es.game_export_folder = result->folder;
            es.game_export_exe = result->exe;
            es.set_status(es.game_export_succeeded ? "Game exported" : "Game export failed");
            spdlog::info("[export] {}", es.game_export_succeeded ? "done: " + result->folder.string() : "failed: " + es.game_export_result);
        });
    if (task_id == 0) {
        es.game_export_running = false;
        es.game_export_result = "The background export task could not be created.";
    } else {
        es.game_export_task_id = task_id;
    }
}

static void ShowWindowsExportDialog(EditorState& es) {
    namespace gx = schizo::editor::gexport;
    namespace fs = std::filesystem;
    if (es.show_game_export_options) {
        es.show_game_export_options = false;
        LoadExportDialog(es);
        ImGui::OpenPopup("Export Game##settings");
    }
    ImGui::SetNextWindowSize(ImVec2(820.0f, 0.0f), ImGuiCond_Always);   // height: what it holds
    if (!ImGui::BeginPopupModal("Export Game##settings", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize)) return;
    auto& b = export_text();
    auto& s = es.export_settings;
    const fs::path proj = es.project.project_dir;
    bool changed = false;
    const float label_w = 140.0f;
    auto label = [&](const char* text) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(text);
        ImGui::SameLine(label_w);
    };

    ImGui::Text("Export %s as a Windows game", es.project.name.c_str());
    ImGui::TextDisabled("A folder players run, and a .zip to share. Settings are kept in config/export.ini.");
    ImGui::Separator();
    ImGui::Spacing();

    label("Title");
    ImGui::SetNextItemWidth(360.0f);
    changed |= ImGui::InputText("##title", b.title, sizeof b.title);
    ImGui::SameLine();
    ImGui::TextUnformatted("Version");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    changed |= ImGui::InputText("##version", b.version, sizeof b.version);

    label("Start scene");
    ImGui::SetNextItemWidth(460.0f);
    if (ImGui::BeginCombo("##start", s.start_scene.c_str())) {
        for (const auto& f : es.export_plan.files) {
            if (f.size() < 6 || f.compare(f.size() - 6, 6, ".scene") != 0) continue;
            if (ImGui::Selectable(f.c_str(), f == s.start_scene)) { s.start_scene = f; changed = true; }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("the game starts here");

    label("Icon");
    ImGui::SetNextItemWidth(460.0f);
    changed |= ImGui::InputTextWithHint("##icon", "an image in the project, e.g. config/icon.png", b.icon, sizeof b.icon);
    ImGui::SameLine();
    if (ImGui::Button("Choose...##icon")) {
        const std::string picked = gws::platform::browse_file("Choose the game's icon (a .png)");
        if (!picked.empty()) {
            std::error_code ec;
            fs::path rel = fs::relative(fs::path(picked), proj, ec);
            if (ec || rel.empty() || *rel.begin() == "..") {
                // From outside the project: copied in, so it travels with it.
                const fs::path dst = proj / "config" / ("icon" + fs::path(picked).extension().string());
                fs::create_directories(dst.parent_path(), ec);
                fs::copy_file(picked, dst, fs::copy_options::overwrite_existing, ec);
                rel = fs::relative(dst, proj, ec);
                es.set_status("Copied the icon into the project: " + rel.generic_string());
            }
            export_copy(b.icon, sizeof b.icon, rel.generic_string());
            changed = true;
        }
    }

    ImGui::SetCursorPosX(label_w);
    changed |= ImGui::Checkbox("Start in full screen (players switch with F11 or Alt+Enter)", &s.fullscreen);
    ImGui::SetCursorPosX(label_w);
    changed |= ImGui::Checkbox("Also make a .zip to share", &s.make_zip);
    const bool unsaved = es.editor_scene && es.editor_scene->HasUnsavedChanges();
    if (unsaved) {
        ImGui::SetCursorPosX(label_w);
        ImGui::Checkbox("Save the open scene first (it has unsaved changes)", &es.export_save_scene);
    }

    ImGui::Spacing();
    ImGui::BeginGroup();
    ImGui::TextUnformatted("Leave out (patterns, one a line)");
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        std::string tip = "Always left out:\n";
        int col = 0;
        for (const auto& d : gx::default_excludes()) { tip += d + (++col % 6 == 0 ? "\n" : "   "); }
        tip += "\n\n*.ext anywhere; name/ a folder; a path with / from the project root.";
        ImGui::SetTooltip("%s", tip.c_str());
    }
    changed |= ImGui::InputTextMultiline("##exclude", b.exclude, sizeof b.exclude, ImVec2(390.0f, 64.0f));
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextUnformatted("Keep anyway (patterns)");
    changed |= ImGui::InputTextMultiline("##include", b.include, sizeof b.include, ImVec2(-1.0f, 64.0f));
    ImGui::EndGroup();

    if (changed) {
        ExportSettingsFromText(es);
        es.export_plan_dirty = true;
        es.export_settings_changed = true;
        es.export_plan_changed_at = ImGui::GetTime();
    }
    if (es.export_plan_dirty && ImGui::GetTime() - es.export_plan_changed_at > 0.35) {
        ExportSettingsFromText(es);
        es.export_plan = gx::make_plan(proj, es.project.name, es.project.default_scene, s);
        es.export_plan_dirty = false;
    }
    const gx::Plan& p = es.export_plan;

    ImGui::Spacing();
    ImGui::BeginChild("##export_plan", ImVec2(0.0f, 210.0f), true);
    if (es.export_plan_dirty) {
        ImGui::TextDisabled("Looking at the project...");
    } else {
        ImGui::Text("Goes in: %zu project files, %s", p.files.size(), export_size(p.bytes).c_str());
        if (!p.native_scripts.empty() || !p.csharp_scripts.empty()) {
            std::string what;
            auto part = [&](size_t n, const char* lang) {
                if (n == 0) return;
                if (!what.empty()) what += " and ";
                what += std::to_string(n) + " " + lang + (n == 1 ? " script" : " scripts");
            };
            part(p.native_scripts.size(), "C++");
            part(p.csharp_scripts.size(), "C#");
            ImGui::Text("Built for the game now: %s (players need no compiler)", what.c_str());
        }
        if (!p.left_out.empty()) {
            ImGui::TextDisabled("Left out:");
            if (ImGui::BeginTable("##left_out", 3, ImGuiTableFlags_SizingFixedFit)) {
                ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthFixed, 260.0f);
                ImGui::TableSetupColumn("size", ImGuiTableColumnFlags_WidthFixed, 90.0f);
                ImGui::TableSetupColumn("files", ImGuiTableColumnFlags_WidthFixed, 90.0f);
                int shown = 0;
                for (const auto& lo : p.left_out) {
                    if (++shown > 6) break;
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("   %s", lo.what.c_str());
                    ImGui::TableNextColumn();
                    const std::string sz = export_size(lo.bytes);
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 80.0f - ImGui::CalcTextSize(sz.c_str()).x);
                    ImGui::TextDisabled("%s", sz.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%d file%s", lo.files, lo.files == 1 ? "" : "s");
                }
                ImGui::EndTable();
            }
            if (p.left_out.size() > 6) ImGui::TextDisabled("   ... and %zu more", p.left_out.size() - 6);
        }
        for (const auto& w : p.warnings) ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f), "%s", w.c_str());
        for (const auto& e : p.errors) ImGui::TextColored(ImVec4(0.95f, 0.42f, 0.38f, 1.0f), "%s", e.c_str());
    }
    ImGui::EndChild();

    ImGui::Spacing();
    label("Export to");
    ImGui::SetNextItemWidth(560.0f);
    if (ImGui::InputTextWithHint("##out", "a folder outside the project", b.output, sizeof b.output)) {
        ExportSettingsFromText(es);
        es.export_plan_dirty = true;
        es.export_settings_changed = true;
        es.export_plan_changed_at = ImGui::GetTime();
    }
    ImGui::SameLine();
    // GWS_TEST_EXPORT_PICK=<frame>[,<frame>]: this button pressed at those frames (tests).
    static const std::vector<int> pick_frames = [] {
        std::vector<int> v;
        if (const char* e = std::getenv("GWS_TEST_EXPORT_PICK")) {
            std::stringstream ss(e);
            std::string tok;
            while (std::getline(ss, tok, ',')) v.push_back(std::atoi(tok.c_str()));
        }
        return v;
    }();
    const bool test_pick = std::find(pick_frames.begin(), pick_frames.end(), ImGui::GetFrameCount()) != pick_frames.end();
    if (ImGui::Button("Choose...##out") || test_pick) {
        const std::string picked = gws::platform::browse_folder("Choose where to export the game");
        spdlog::info("[export] folder picker returned '{}'", picked);
        if (!picked.empty()) {
            export_copy(b.output, sizeof b.output, picked);
            ExportSettingsFromText(es);
            es.export_plan_dirty = true;
            es.export_settings_changed = true;
            es.export_plan_changed_at = -1.0;
        }
    }
    if (!p.folder.empty()) {
        std::error_code ec;
        ImGui::SetCursorPosX(label_w);
        const std::string makes = "Makes the folder \"" + p.folder.filename().string() + "\"" +
                                  (p.archive.empty() ? std::string() : " and " + p.archive.filename().string());
        ImGui::TextDisabled("%s", makes.c_str());
        if (fs::exists(p.folder / gx::kMarkerFile, ec)) {
            ImGui::SetCursorPosX(label_w);
            ImGui::TextDisabled("(the earlier export there is replaced)");
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    const bool can_export = !es.export_plan_dirty && p.errors.empty() && !s.output_dir.empty() && !es.game_export_running;
    ImGui::BeginDisabled(!can_export);
    if (ImGui::Button("Export", ImVec2(130.0f, 0.0f))) {
        gx::save_settings(proj, s);
        // Not saved: no export either, it would be the scene as it was before.
        const std::string sp = es.editor_scene->GetSceneFilepath();
        if (!unsaved || !es.export_save_scene || sp.empty() || SaveSceneTo(es, sp))
            StartWindowsGameExport(es);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Close", ImVec2(110.0f, 0.0f))) {
        if (es.export_settings_changed) gx::save_settings(proj, s);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
#endif

// `--project <manifest> --export-game <folder>`: the export with the
// project's saved settings, no window -- for scripts and checks. Exit 0 when
// the game was made.
static int RunHeadlessExport(const std::string& manifest, const std::string& out_dir) {
    namespace gx = schizo::editor::gexport;
    namespace fs = std::filesystem;
#if defined(_WIN32)
    std::error_code ec;
    const fs::path out = fs::absolute(out_dir, ec);
    schizo::project::ProjectManifest pm;
    if (!schizo::project::ProjectManifest::load(manifest, pm)) {
        std::fprintf(stderr, "[export] cannot read %s\n", manifest.c_str());
        return 2;
    }
    fs::current_path(pm.project_dir, ec);   // scripts build from the project, as in the editor
    gx::Request rq;
    rq.project_dir = fs::absolute(pm.project_dir);
    rq.project_name = pm.name;
    rq.default_scene = pm.default_scene;
    rq.engine_version = GWS_ENGINE_VERSION;
    rq.settings = gx::load_settings(pm.project_dir);
    rq.settings.output_dir = out.string();
    rq.runtime_exe = this_program();
    rq.engine_root = schizo::editor::base_dir();
    rq.build_native = [](const std::string& rel, const fs::path& o, std::string& err) {
        return schizo::editor::export_cpp_script(rel, o.string(), err);
    };
    rq.build_csharp = [](const std::string& rel, const fs::path& o, std::string& err) {
        return schizo::editor::export_cs_script(rel, o.string(), err);
    };
    int last = -1;
    rq.progress = [&last](float f, const std::string& what) {
        const int pct = static_cast<int>(f * 100.0f);
        if (pct == last) return;
        last = pct;
        std::printf("[export] %3d%%  %s\n", pct, what.c_str());
        std::fflush(stdout);
    };
    const gx::Result r = gx::run(rq);
    for (const auto& w : r.warnings) std::printf("[export] warning: %s\n", w.c_str());
    std::printf("%s\n", r.message.c_str());
    std::fflush(stdout);
    return r.ok ? 0 : 1;
#else
    (void)manifest; (void)out_dir;
    std::fprintf(stderr, "[export] the Windows exporter runs on Windows; on Linux use tools/export_game_linux.sh\n");
    return 2;
#endif
}

void ShowMainMenuBar(EditorState& editor_state, GLFWwindow* glfw_window) {
    if (ImGui::BeginMainMenuBar()) {
        // Product identity anchors the otherwise tool-heavy menu row. Keeping it
        // in the native menu bar costs no viewport space and makes multiple game
        // editor windows immediately distinguishable from generic debug tools.
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.16f, 0.78f, 0.91f, 1.0f));
        ImGui::TextUnformatted("WORLD SHAPER");
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 16.0f);

        // File menu
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("New Scene", "Ctrl+N")) NewScene(editor_state);
            if (ImGui::MenuItem("Open Scene", "Ctrl+O")) OpenSceneFromDialog(editor_state);
            if (ImGui::MenuItem("Save Scene", "Ctrl+S")) SaveCurrentScene(editor_state, glfw_window);
            if (ImGui::MenuItem("Save As...", "Ctrl+Shift+S")) SaveSceneAs(editor_state, glfw_window);
            schizo::editor::autosave().menu();
            ImGui::Separator();
            // Import a rigged character (.gltf/.glb) → GPU-skinned actor.
            // Gated by the Animation feature (modular project system).
            if (editor_state.feature_on(schizo::project::Feature::Animation) &&
                ImGui::MenuItem("Import Skinned Model (.glb/.gltf)...")) {
                std::string path = OpenModelDialogNative(glfw_window);
                if (!path.empty()) editor_state.pending_skinned_import = path;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Exit", "Alt+F4")) glfwSetWindowShouldClose(glfw_window, GLFW_TRUE);
            ImGui::EndMenu();
        }

        // Project menu — the current project + its modular feature set.
        if (ImGui::BeginMenu("Project")) {
            if (editor_state.project_loaded) {
                ImGui::MenuItem(("Current: " + editor_state.project.name).c_str(),
                                nullptr, false, false);
                ImGui::Separator();
            }
            if (ImGui::MenuItem("Project Settings (Features)...", nullptr, false,
                                editor_state.project_loaded)) {
                editor_state.show_project_settings = true;
            }
            const bool playing = editor_state.scene_playback_manager &&
                                 editor_state.scene_playback_manager->IsPlaying();
            const bool can_export = editor_state.project_loaded &&
                                    !editor_state.game_export_running && !playing;
            if (ImGui::MenuItem(editor_state.game_export_running
                                    ? "Exporting Game..."
                                    : "Export Game...",
                                nullptr, false, can_export)) {
                editor_state.show_game_export_options = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                if (!editor_state.project_loaded)
                    ImGui::SetTooltip("Open a project before exporting.");
                else if (playing)
                    ImGui::SetTooltip("Stop Play Mode before exporting.");
                else if (editor_state.game_export_running)
                    ImGui::SetTooltip("The game export is already running.");
                else
                    ImGui::SetTooltip("Save the current scene and choose an export folder.");
            }
            if (ImGui::MenuItem("Close Project (back to Launcher)", nullptr, false,
                                editor_state.project_loaded && !editor_state.game_export_running))
                CloseProject(editor_state);
            ImGui::EndMenu();
        }

        // Edit menu
        if (ImGui::BeginMenu("Edit")) {
            ShowEditMenu(editor_state);
            ImGui::EndMenu();
        }

        // View menu
        if (ImGui::BeginMenu("View")) {
            ImGui::MenuItem("Scene Hierarchy", nullptr, &editor_state.show_scene_hierarchy);
            ImGui::MenuItem("Inspector", nullptr, &editor_state.show_inspector);
            ImGui::MenuItem("Asset Browser", nullptr, &editor_state.show_asset_browser);
            ImGui::MenuItem("Logic Graph", nullptr, &editor_state.show_logic_graph);
            ImGui::MenuItem("Logic Script Editor", nullptr, &editor_state.show_logic_script);
            ImGui::MenuItem("Viewport", nullptr, &editor_state.show_viewport);
            ImGui::Separator();
            ImGui::MenuItem("Playback Controls", nullptr, &editor_state.show_playback_controls);
            ImGui::MenuItem("Material Graph", nullptr, &editor_state.show_material_graph);
            ImGui::MenuItem("Level Tools", nullptr, &editor_state.show_level_tools);
            ImGui::MenuItem("Timeline", nullptr, &editor_state.show_timeline);
            ImGui::MenuItem("Animation State Machine", nullptr, &editor_state.show_anim_graph);
            ImGui::MenuItem("VFX Stack", nullptr, &editor_state.show_vfx_stack);
            ImGui::MenuItem("Items and Weapons", nullptr, &editor_state.show_items);
            ImGui::MenuItem("Performance (Stage 14)", nullptr, &editor_state.show_performance);
            ImGui::MenuItem("Tracking (timeline, compare)", nullptr, &editor_state.show_tracking);
            ImGui::MenuItem("Shaders (hot reload)", nullptr, &editor_state.show_shaders);
            ImGui::MenuItem("Debug switches", nullptr, &editor_state.show_live);
            // A scenario (scenario_run) renders a view the same way every time;
            // this is the view's line for its file, from where the camera is now.
            if (ImGui::MenuItem("Copy camera for a scenario")) {
                const glm::vec3 p = editor_state.viewport_camera.GetPosition();
                const glm::vec3 t = p + editor_state.viewport_camera.GetForward() * 10.0f;
                char line[200];
                std::snprintf(line, sizeof line, "camera = %.2f,%.2f,%.2f, %.2f,%.2f,%.2f", p.x, p.y, p.z, t.x, t.y, t.z);
                ImGui::SetClipboardText(line);
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Puts \"camera = eye, target\" for a .scenario file on the clipboard\n"
                                  "(<project>/scenarios/*.scenario, run with scenario_run).");
            ImGui::MenuItem("Audio Mixer", nullptr, &editor_state.show_audio_mixer);
            ImGui::MenuItem("Extensions", nullptr, &editor_state.show_extensions);
            ImGui::MenuItem("Post-Processing", nullptr, &editor_state.show_post_processing);
            ImGui::MenuItem("Output (Log)", nullptr, &editor_state.show_output);
            ImGui::MenuItem("Terminal", nullptr, &editor_state.show_terminal);
            if (editor_state.feature_on(schizo::project::Feature::Networking))
                ImGui::MenuItem("Multiplayer (Network)", nullptr, &editor_state.show_network_window);
            ImGui::Separator();
            if (ImGui::MenuItem("Reset Layout")) {
                // Rebuild the default Unity-style dock arrangement next frame.
                editor_state.request_reset_layout = true;
                // Re-open every dockable panel so the rebuilt layout is fully
                // populated (a closed panel wouldn't claim its dock slot).
                editor_state.show_scene_hierarchy = true;
                editor_state.show_inspector       = true;
                editor_state.show_asset_browser   = true;
                editor_state.show_viewport        = true;
                editor_state.show_playback_controls = true;
                editor_state.show_performance     = true;
                editor_state.show_post_processing = true;
                editor_state.show_terminal        = true;
                editor_state.show_output          = true;
                spdlog::info("Reset editor dock layout to default");
            }
            ImGui::EndMenu();
        }

        ShowCameraMenu(editor_state);

        // Tools menu
        if (ImGui::BeginMenu("Tools")) {
            if (editor_state.safe_start) {
                const bool playing = editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying();
                if (ImGui::MenuItem("Load Scripts and Extensions", nullptr, false, !playing)) LoadScriptsAndExtensions(editor_state);
                ImGui::Separator();
            }
            // World streaming (3.3). A toggle rather than always-on: it puts
            // objects away, and hiding parts of the scene someone is editing
            // would be a bug.
            {
                bool streaming = editor_state.world_streaming.enabled();
                if (ImGui::MenuItem("World Streaming", nullptr, &streaming)) {
                    SetWorldStreaming(editor_state, streaming);
                }
                if (editor_state.world_streaming.enabled()) {
                    const auto& ws = editor_state.world_streaming;
                    ImGui::MenuItem(("  cells: " + std::to_string(ws.loaded_cells()) +
                                     " loaded, " + std::to_string(ws.streamed_out()) +
                                     " entities streamed out").c_str(), nullptr, false, false);
                    ImGui::MenuItem(("  rebases: " + std::to_string(ws.rebase_count())).c_str(),
                                    nullptr, false, false);
                }
            }

            // Snapping (4.7). In the Tools menu AND on Ctrl, because a step
            // size is a setting but "snap this one drag" is a reflex.
            ImGui::Separator();
            ImGui::MenuItem("Snapping", "hold Ctrl", &editor_state.snap.enabled);
            if (editor_state.snap.enabled) {
                ImGui::SetNextItemWidth(110);
                ImGui::DragFloat("  grid",    &editor_state.snap.translate,  0.05f, 0.01f, 100.0f);
                ImGui::SetNextItemWidth(110);
                ImGui::DragFloat("  degrees", &editor_state.snap.rotate_deg, 1.0f,  1.0f,  90.0f);
                ImGui::SetNextItemWidth(110);
                ImGui::DragFloat("  scale",   &editor_state.snap.scale,      0.01f, 0.01f, 10.0f);
                ImGui::MenuItem("  relative to drag start", nullptr, &editor_state.snap.relative);
                if (editor_state.snap.relative)
                    ImGui::MenuItem("  (keeps off-grid layouts put)", nullptr, false, false);
            }
            ImGui::Separator();

            if (editor_state.feature_on(schizo::project::Feature::AI) &&
                ImGui::MenuItem("Bake Navmesh")) {
                auto nav_scene = editor_state.editor_scene->GetScene();
                editor_state.nav_stats = schizo::editor::bake_navmesh_from_scene(
                    nav_scene, editor_state.scene_navmesh);
                const auto& ns = editor_state.nav_stats;
                if (ns.ok) {
                    editor_state.set_status(
                        "Navmesh: " + std::to_string(ns.triangles) + " tris from " +
                        std::to_string(ns.terrains) + " terrain(s), " +
                        std::to_string(ns.boxes) + " box collider(s)" +
                        (ns.skipped_shapes ? " — " + std::to_string(ns.skipped_shapes) +
                                             " unsupported shape(s) skipped" : ""));
                } else {
                    // Say WHY rather than just failing: an empty navmesh and a
                    // scene with no walkable geometry look identical to a user.
                    editor_state.set_status(
                        "Navmesh: nothing walkable found — add a terrain or a box collider");
                }
            }
            if (editor_state.npc_agents.agent_count() > 0) {
                ImGui::MenuItem(("  agents: " + std::to_string(editor_state.npc_agents.agent_count()) +
                                 ", " + std::to_string(editor_state.npc_agents.chasing()) +
                                 " chasing").c_str(), nullptr, false, false);
            }

            const bool playing_now = editor_state.scene_playback_manager &&
                                     editor_state.scene_playback_manager->IsPlaying();
            const char* play_label = playing_now ? "Stop (F5)" : "Play (F5)";
            if (ImGui::MenuItem(play_label)) TogglePlay(editor_state);

            // F5: item-definition data files (.items) in assets/gameplay/.
            ImGui::Separator();
            if (editor_state.ecs_bridge && ImGui::MenuItem("Reload Item Defs (.items)")) {
                const int n = editor_state.ecs_bridge->load_gameplay_data("assets/gameplay");
                editor_state.set_status("Reloaded " + std::to_string(n) + " item def(s) from assets/gameplay/");
            }
            if (editor_state.ecs_bridge && ImGui::MenuItem("Create example .items")) {
                std::error_code ec; std::filesystem::create_directories("assets/gameplay", ec);
                if (editor_state.ecs_bridge->create_example_items("assets/gameplay/example.items")) {
                    const int n = editor_state.ecs_bridge->load_gameplay_data("assets/gameplay");
                    editor_state.set_status("Wrote assets/gameplay/example.items — loaded " + std::to_string(n) + " item def(s)");
                } else {
                    editor_state.set_status("Could not write assets/gameplay/example.items");
                }
            }
            ImGui::EndMenu();
        }

        // Help menu
        if (ImGui::BeginMenu("Help")) {
            if (ImGui::MenuItem("Show Demo Window")) {
                editor_state.show_demo_window = !editor_state.show_demo_window;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("About...")) {
                spdlog::info("About");
            }
            ImGui::EndMenu();
        }

        if (ShowViewportTools(editor_state)) TogglePlay(editor_state);

        // Persistent context at the far right: project/scene and play state are
        // the two things a user most needs to confirm before editing.  This used
        // to be scattered across panel content (or missing entirely), which made
        // similarly named scenes in two editor windows easy to confuse.
        if (ImGui::GetContentRegionAvail().x > 260.0f) {
            const bool playing = editor_state.scene_playback_manager &&
                                 editor_state.scene_playback_manager->IsPlaying();
            const bool paused  = playing && editor_state.scene_playback_manager->IsPaused();
            char mode[64] = "EDIT";
            if (playing) std::snprintf(mode, sizeof mode, "%s %.1f s", paused ? "PAUSED" : "PLAY",
                                       editor_state.scene_playback_manager->GetPlaybackTime());
            if (editor_state.safe_start) std::strcat(mode, "   NO SCRIPTS");
            const ImVec4 mode_color = playing
                ? (paused ? ImVec4(0.98f, 0.70f, 0.25f, 1.0f)
                          : ImVec4(0.30f, 0.86f, 0.54f, 1.0f))
                : ImVec4(0.52f, 0.59f, 0.67f, 1.0f);

            std::string context = editor_state.project_loaded
                ? editor_state.project.name : std::string("No project");
            if (editor_state.editor_scene) {
                const std::string& scene_path = editor_state.editor_scene->GetSceneFilepath();
                if (!scene_path.empty())
                    context += "  /  " + std::filesystem::path(scene_path).filename().string();
                if (editor_state.editor_scene->HasUnsavedChanges()) context += "  *";
            }

            const float total_w = ImGui::CalcTextSize(mode).x +
                                  ImGui::CalcTextSize(context.c_str()).x + 28.0f;
            const float right_x = ImGui::GetWindowWidth() - total_w - 12.0f;
            if (right_x > ImGui::GetCursorPosX() + 12.0f)
                ImGui::SetCursorPosX(right_x);
            ImGui::TextColored(mode_color, "%s", mode);
            if (editor_state.safe_start && ImGui::IsItemHovered())
                ImGui::SetTooltip("This project was opened without its scripts and editor extensions.\n"
                                  "Tools > Load Scripts and Extensions brings them back.");
            ImGui::SameLine(0.0f, 12.0f);
            if (editor_state.editor_scene && editor_state.editor_scene->HasUnsavedChanges())
                ImGui::TextColored(ImVec4(0.98f, 0.70f, 0.25f, 1.0f), "%s", context.c_str());
            else
                ImGui::TextDisabled("%s", context.c_str());
        }

        ImGui::EndMainMenuBar();
    }

#if defined(_WIN32)
    ShowWindowsExportDialog(editor_state);
#else
    if (editor_state.show_game_export_options) {
        ImGui::OpenPopup("Export Game - Choose Target");
        editor_state.show_game_export_options = false;
    }
    ImGui::SetNextWindowSize(ImVec2(620.0f, 320.0f), ImGuiCond_Always);
    if (ImGui::BeginPopupModal("Export Game - Choose Target", nullptr,
                              ImGuiWindowFlags_NoResize)) {
        ImGui::TextUnformatted("Which game files do you want to create?");
        ImGui::Dummy(ImVec2(0.0f, 8.0f));
        int selected = static_cast<int>(editor_state.game_export_target);
        ImGui::RadioButton("Linux (.run)", &selected,
                           static_cast<int>(GameExportTarget::Linux));
        ImGui::RadioButton("Windows (.zip)", &selected,
                           static_cast<int>(GameExportTarget::Windows));
        ImGui::RadioButton("Linux + Windows", &selected,
                           static_cast<int>(GameExportTarget::Both));
#if defined(_WIN32)
        if (selected != static_cast<int>(GameExportTarget::Windows)) {
            selected = static_cast<int>(GameExportTarget::Windows);
            ImGui::TextDisabled("The Windows editor exports Windows games.");
        }
#else
        ImGui::TextDisabled("The first Windows export downloads the portable compiler once.");
#endif
        editor_state.game_export_target = static_cast<GameExportTarget>(selected);
        ImGui::Dummy(ImVec2(0.0f, 10.0f));
        if (ImGui::Button("Choose Location...", ImVec2(170.0f, 0.0f))) {
            const std::string picked = gws::platform::browse_folder(
                "Choose where to export the game");
            if (!picked.empty()) {
                std::string error;
                if (!PrepareCurrentSceneForExport(editor_state, error)) {
                    editor_state.game_export_succeeded = false;
                    editor_state.game_export_result = std::move(error);
                    editor_state.game_export_platform.clear();
                    editor_state.show_game_export_dialog = true;
                } else {
                    StartGameExport(editor_state, picked, editor_state.game_export_target);
                }
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100.0f, 0.0f))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
#endif

    if (editor_state.show_game_export_dialog) {
        ImGui::OpenPopup("Export Game");
        editor_state.show_game_export_dialog = false;
    }
    ImGui::SetNextWindowSize(ImVec2(720.0f, 400.0f), ImGuiCond_Always);
    if (ImGui::BeginPopupModal("Export Game", nullptr, ImGuiWindowFlags_NoResize)) {
        if (editor_state.game_export_running) {
            gws::tasks::TaskInfo export_task;
            bool task_found = false;
            for (const auto& task : editor_state.tasks.snapshot()) {
                if (task.id == editor_state.game_export_task_id) {
                    export_task = task;
                    task_found = true;
                    break;
                }
            }
            const float progress = task_found ? export_task.progress : 0.0f;
            const int percent = static_cast<int>(std::clamp(progress, 0.0f, 1.0f) * 100.0f);
            const std::string heading = "Building " + editor_state.game_export_platform + " game";
            ImGui::TextUnformatted(heading.c_str());
            ImGui::Dummy(ImVec2(0.0f, 8.0f));
            const std::string overlay = std::to_string(percent) + "%";
            ImGui::ProgressBar(std::clamp(progress, 0.0f, 1.0f),
                               ImVec2(-1.0f, 24.0f), overlay.c_str());
            ImGui::Dummy(ImVec2(0.0f, 8.0f));
            if (task_found && !export_task.status.empty())
                ImGui::TextWrapped("%s", export_task.status.c_str());
            else
                ImGui::TextDisabled("Preparing export...");
            ImGui::TextDisabled("Keep the editor open until the export is complete.");
        } else if (editor_state.game_export_succeeded) {
            ImGui::TextColored(ImVec4(0.30f, 0.86f, 0.55f, 1.0f),
                               "Export completed successfully");
            ImGui::ProgressBar(1.0f, ImVec2(-1.0f, 24.0f), "100%");
            ImGui::TextUnformatted("Exported package:");
        } else {
            ImGui::TextColored(ImVec4(0.95f, 0.42f, 0.38f, 1.0f),
                               "Export failed");
            ImGui::ProgressBar(0.0f, ImVec2(-1.0f, 24.0f), "Failed");
        }
        if (!editor_state.game_export_running) {
            ImGui::BeginChild("##game_export_result", ImVec2(0.0f, -42.0f), true);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextWrapped("%s", editor_state.game_export_result.c_str());
            for (const auto& w : editor_state.game_export_warnings)
                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f), "%s", w.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndChild();
            ImGui::Separator();
#if defined(_WIN32)
            if (editor_state.game_export_succeeded && !editor_state.game_export_exe.empty()) {
                if (ImGui::Button("Play", ImVec2(110.0f, 0.0f))) {
                    // The exported program itself, from its folder, as a player starts it.
                    STARTUPINFOW si{};
                    si.cb = sizeof si;
                    PROCESS_INFORMATION pi{};
                    std::wstring cmd = L"\"" + editor_state.game_export_exe.wstring() + L"\"";
                    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                                       editor_state.game_export_folder.wstring().c_str(), &si, &pi)) {
                        CloseHandle(pi.hProcess);
                        CloseHandle(pi.hThread);
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("Open Folder", ImVec2(130.0f, 0.0f)))
                    ShellExecuteW(nullptr, L"open", editor_state.game_export_folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                ImGui::SameLine();
            }
#endif
            if (ImGui::Button("OK", ImVec2(110.0f, 0.0f))) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

// The entity under a viewport point, or null. Same ray and same AABB test the
// click path uses, so a drop and a click at the same pixel resolve to the same
// object -- if they used different tests, aiming a drag would be guesswork.
//
// Coordinates are pixels relative to the rendered image, not to the window.
std::shared_ptr<schizo::scene::Entity> PickEntityAt(
        const std::shared_ptr<schizo::scene::Scene>& scene,
        const schizo::editor::ViewportCamera& camera,
        float x, float y, float width, float height) {
    if (!scene || width <= 0.0f || height <= 0.0f) return nullptr;
    if (x < 0.0f || y < 0.0f || x >= width || y >= height) return nullptr;

    auto [ray_origin, ray_direction] = camera.GetPickingRay(x, y, width, height);

    std::shared_ptr<schizo::scene::Entity> closest;
    float closest_distance = std::numeric_limits<float>::max();
    for (const auto& entity : scene->GetEntities()) {
        if (!entity) continue;
        auto transform = entity->GetTransform();
        if (!transform) continue;
        const glm::vec3 pos   = transform->GetWorldPosition();
        const glm::vec3 scale = transform->GetLocalScale() * 0.5f;
        const float distance = schizo::editor::ViewportCamera::RayAABBIntersection(
            ray_origin, ray_direction, pos - scale, pos + scale);
        if (distance > 0.0f && distance < closest_distance) {
            closest_distance = distance;
            closest = entity;
        }
    }
    return closest;
}

// ---- Viewport navigation helpers (0.9.26) ----------------------------------
// Where a ray meets the ground: any terrain, else the y = 0 plane. Returns the
// distance along the ray, or -1. Steps grow with distance (a far hit needs no
// centimetre accuracy) and the last step is refined, so a ray of 25 km costs some
// thousand height samples.
static float NavGroundHit(const std::shared_ptr<schizo::scene::Scene>& scene,
                          const glm::vec3& ro, const glm::vec3& rd, float max_t) {
    float best = -1.0f;
    if (scene) {
        for (const auto& e : scene->GetEntities()) {
            auto tc = e ? e->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
            if (!tc || !e->GetTransform()) continue;
            const glm::vec3 base = e->GetTransform()->GetWorldPosition();
            const float half = tc->GetSize() * 0.5f;
            const float cell = std::max(0.1f, tc->CellSize());
            const float lim = best > 0.0f ? best : max_t;
            auto below = [&](float t) {
                const glm::vec3 lp = ro + rd * t - base;
                if (lp.x < -half || lp.x > half || lp.z < -half || lp.z > half) return false;
                return lp.y <= tc->SampleHeightLocal(lp.x, lp.z);
            };
            float prev = 0.0f;
            for (float t = 0.0f; t < lim;) {
                if (below(t)) {
                    float a = prev, b = t;   // above at a, below at b
                    for (int i = 0; i < 12; ++i) { const float m = 0.5f * (a + b); (below(m) ? b : a) = m; }
                    best = b;
                    break;
                }
                prev = t;
                t += std::max(cell * 0.5f, t * 0.004f);
            }
        }
    }
    if (best < 0.0f && rd.y < -1e-4f) {
        const float t = -ro.y / rd.y;
        if (t > 0.0f && t < max_t) best = t;
    }
    return best;
}

// Height of the camera over the ground below it (terrain or y = 0), at least 0.
static float NavAltitude(const std::shared_ptr<schizo::scene::Scene>& scene, const glm::vec3& p) {
    float ground = 0.0f;
    bool any = false;
    if (scene) {
        for (const auto& e : scene->GetEntities()) {
            auto tc = e ? e->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
            if (!tc || !e->GetTransform()) continue;
            const glm::vec3 lp = p - e->GetTransform()->GetWorldPosition();
            const float half = tc->GetSize() * 0.5f;
            if (lp.x < -half || lp.x > half || lp.z < -half || lp.z > half) continue;
            const float g = e->GetTransform()->GetWorldPosition().y + tc->SampleHeightLocal(lp.x, lp.z);
            ground = any ? std::max(ground, g) : g;
            any = true;
        }
    }
    return std::max(0.0f, p.y - ground);
}

// What could not be opened or saved, until it is dealt with. Closing the scene's window is
// fine, its name keeps the star; a prefab has no other sign, so it has to be
// saved or given up before another one can be edited.
void ShowNotSaved(EditorState& st, GLFWwindow* window) {
    const ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings;
    const auto begin = [&](const char* title, const std::string& file, const std::string& why, bool* open) {
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::Begin(title, open, flags);
        ImGui::Text("%s was not saved.", file.c_str());
        ImGui::TextColored(ImVec4(0.92f, 0.72f, 0.35f, 1.0f), "%s", why.c_str());
        ImGui::Spacing();
        ImGui::TextUnformatted("On the disk everything is as it was before. Your changes are still open here.");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
    };
    if (!st.scene_not_opened.empty()) {
        bool open = true;
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::Begin("The scene is not open", &open, flags);
        ImGui::Text("%s was not opened.", st.scene_not_opened.c_str());
        ImGui::TextColored(ImVec4(0.92f, 0.72f, 0.35f, 1.0f), "%s.", st.scene_not_opened_why.c_str());
        ImGui::Spacing();
        ImGui::TextUnformatted("The file is as it was. What you see here is not what is in it.");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        if (ImGui::Button("Close", ImVec2(120, 0)) || !open) st.scene_not_opened.clear();
        ImGui::End();
    }
    if (st.scene_not_saved_of.lock() != st.editor_scene->GetScene()) st.scene_not_saved.clear();
    if (!st.scene_not_saved.empty()) {
        const std::string file = st.scene_not_saved;
        bool open = true;
        begin("The scene is not saved", file, st.scene_not_saved_why, &open);
        if (ImGui::Button("Try again", ImVec2(120, 0))) SaveSceneTo(st, file);
        ImGui::SameLine();
        if (ImGui::Button("Save As...", ImVec2(120, 0))) SaveSceneAs(st, window);
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(120, 0)) || !open) st.scene_not_saved.clear();
        ImGui::End();
    }
    if (!st.prefab_not_saved_why.empty()) {
        begin("The prefab is not saved", st.prefab_edit_path, st.prefab_not_saved_why, nullptr);
        if (ImGui::Button("Try again##prefab", ImVec2(120, 0))) FlushPrefabEdits(st);
        ImGui::SameLine();
        if (ImGui::Button("Discard the changes", ImVec2(160, 0))) {
            st.prefab_edit_path.clear();   // loaded again when it is selected
            st.prefab_dirty = false;
            st.prefab_not_saved_why.clear();
        }
        ImGui::End();
    }
}

void ShowAssetBrowser(EditorState& editor_state) {
    if (!editor_state.show_asset_browser) return;

    if (!editor_state.asset_browser) {
        ImGui::Begin("Asset Browser", &editor_state.show_asset_browser);
        ImGui::Text("Asset browser not initialized");
        ImGui::End();
        return;
    }

    // The panel opens its own ImGui window ("Asset Browser##panel"); don't
    // wrap it in another Begin/End or two windows render side by side.
    auto scene = editor_state.editor_scene->GetScene();
    editor_state.asset_browser->Render(scene, &editor_state.show_asset_browser);
}

// The game view full screen on the window's monitor, or back as it was.
static void SetGameFullscreen(EditorState& es, GLFWwindow* w, bool on) {
    if (on == es.game_fullscreen || !w) return;
    if (on) {
        glfwGetWindowPos(w, &es.saved_window[0], &es.saved_window[1]);
        glfwGetWindowSize(w, &es.saved_window[2], &es.saved_window[3]);
        // The monitor the window is mostly on.
        int count = 0;
        GLFWmonitor** mons = glfwGetMonitors(&count);
        GLFWmonitor* best = glfwGetPrimaryMonitor();
        const int cx = es.saved_window[0] + es.saved_window[2] / 2, cy = es.saved_window[1] + es.saved_window[3] / 2;
        for (int i = 0; i < count; ++i) {
            int mx = 0, my = 0;
            glfwGetMonitorPos(mons[i], &mx, &my);
            const GLFWvidmode* md = glfwGetVideoMode(mons[i]);
            if (md && cx >= mx && cx < mx + md->width && cy >= my && cy < my + md->height) best = mons[i];
        }
        const GLFWvidmode* mode = best ? glfwGetVideoMode(best) : nullptr;
        if (!mode) return;
        // Nothing of the layout is saved while the Viewport is out of its dock:
        // quitting in full screen leaves the layout as it was.
        es.saved_ini_filename = ImGui::GetIO().IniFilename;
        ImGui::GetIO().IniFilename = nullptr;
        glfwSetWindowMonitor(w, best, 0, 0, mode->width, mode->height, mode->refreshRate);
        es.game_fullscreen = true;
        spdlog::info("[viewport] full screen ({}x{}); F11 to go back", mode->width, mode->height);
    } else {
        glfwSetWindowMonitor(w, nullptr, es.saved_window[0], es.saved_window[1], std::max(640, es.saved_window[2]),
                             std::max(400, es.saved_window[3]), 0);
        es.game_fullscreen = false;
        es.fullscreen_redock = true;
        spdlog::info("[viewport] back in the editor");
    }
}

// An exported game's window icon: icon.png (or .bmp, .jpg, .tga) beside the
// program, as the exporter put it there.
static void SetGameWindowIcon(GLFWwindow* w, const std::filesystem::path& dir) {
    for (const char* name : {"icon.png", "icon.bmp", "icon.jpg", "icon.jpeg", "icon.tga"}) {
        std::ifstream f(dir / name, std::ios::binary);
        if (!f) continue;
        const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        int iw = 0, ih = 0, n = 0;
        stbi_uc* px = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()),
                                            static_cast<int>(bytes.size()), &iw, &ih, &n, 4);
        if (!px) continue;
        GLFWimage img{iw, ih, px};
        glfwSetWindowIcon(w, 1, &img);
        stbi_image_free(px);
        return;
    }
}

// The GPU stopped answering (VK_ERROR_DEVICE_LOST): Windows reset the driver
// after a frame ran too long, or the driver gave up. Nothing drawn after this
// reaches the screen -- the window would stay black for good, so the program
// says what happened (in the log, with the GPU checkpoints when they are on,
// and to the player) and ends. Not a return: the device cannot be used again.
[[noreturn]] static void GpuDeviceLost(const char* where, const std::string& title, bool game) {
    spdlog::critical("[gpu] the GPU device was lost ({}) -- the driver was reset. Last GPU checkpoints: {}", where,
                     gws::gpu_ckpt::report());
    const bool kept = !game && g_editor_state && KeepWorkForNextStart(*g_editor_state);
    spdlog::default_logger()->flush();
#if defined(_WIN32)
    const std::string msg = (game ? title : std::string("The editor")) +
        " has to close: the graphics driver stopped responding and was reset.\n\n" +
        (kept ? schizo::editor::kWorkIsKept + std::string("\n\n") : std::string()) +
        "If this happens again here, turn ray tracing off in the graphics settings" +
        (game ? std::string(".") : std::string(" (Render Settings), and send the log in %LOCALAPPDATA%\\GameWorldshaper\\diagnostics."));
    const int wn = MultiByteToWideChar(CP_UTF8, 0, msg.c_str(), -1, nullptr, 0);
    std::wstring wmsg(static_cast<size_t>(wn > 0 ? wn : 1), L'\0');
    if (wn > 0) MultiByteToWideChar(CP_UTF8, 0, msg.c_str(), -1, wmsg.data(), wn);
    if (!std::getenv("GWS_TEST_ASSUME_FOCUS"))   // never a dialog in an automated run
        MessageBoxW(nullptr, wmsg.c_str(), L"Graphics driver reset", MB_OK | MB_ICONERROR);
#else
    (void)title; (void)kept;
#endif
    std::_Exit(3);
}

// Things to pick up or use, named where they are: a label over each one near
// enough to see (fading out with distance, not through walls), in the
// prompt's colour once it is in reach of E. A Pickup is named by its item.
static void DrawPickupLabels(EditorState& st, ImDrawList* dl, ImVec2 image_min, ImVec2 image_max,
                             bool ui_menu_up, float k) {
    auto* pm = st.scene_playback_manager.get();
    if (ui_menu_up || !pm || !pm->IsPlaying() || !st.ecs_bridge || !st.editor_scene) return;
    if (st.play_loop.hud().player_dead) return;
    auto scene = st.editor_scene->GetScene();
    if (!pm->GetPlaybackCamera() || !scene) return;
    const float vw = image_max.x - image_min.x, vh = image_max.y - image_min.y;
    if (vw < 50.0f || vh < 50.0f) return;
    const schizo::editor::ViewCamera cam = schizo::editor::view_camera(st, vw / vh);
    const glm::vec3 eye = cam.position;
    glm::mat4 proj = cam.proj;
    proj[1][1] *= -1.0f;   // Vulkan's y, as the image is drawn
    const glm::mat4 vp = proj * cam.view;
    if (glm::vec3 lock_at; st.ecs_bridge && st.melee_play.lock_point(st.ecs_bridge->world(), lock_at)) {
        // Melee: what the player is locked on to -- a ring on it.
        const glm::vec4 c = vp * glm::vec4(lock_at, 1.0f);
        if (c.w > 0.05f) {
            const glm::vec3 ndc = glm::vec3(c) / c.w;
            const ImVec2 p(image_min.x + (ndc.x * 0.5f + 0.5f) * vw, image_min.y + (ndc.y * 0.5f + 0.5f) * vh);
            const float r = 7.0f * k;
            dl->AddCircle(p, r + 1.5f, schizo::editor::hud32(0, 0, 0, 150), 20, 3.5f);
            dl->AddCircle(p, r, schizo::editor::hud32(255, 245, 225, 235), 20, 2.0f);
            dl->AddCircleFilled(p, 2.0f * k, schizo::editor::hud32(255, 245, 225, 235));
        }
    }

    auto& bridge = *st.ecs_bridge;
    auto& w = bridge.world();
    auto* phys = pm->GetPhysicsWorld();
    const auto* player = pm->GetPlayerEntity();
    const glm::vec3 me = player ? player->GetTransform()->GetWorldPosition() : eye;
    constexpr float kSee = 14.0f;   // metres: named this far off, fading over the last third
    ImFont* font = ImGui::GetFont();
    const float fs = ImGui::GetFontSize() * 1.05f * k;
    int drawn = 0;
    for (const auto& ent : scene->GetEntities()) {
        if (!ent || !ent->IsActiveInHierarchy()) continue;
        const uint32_t id = bridge.ecs_entity_id(ent->GetTransform());
        if (id == schizo::editor::kNoEcsEntity) continue;
        const auto e = static_cast<schizo::ecs::Entity>(id);
        if (!w.valid(e)) continue;
        const auto* ia = w.try_get<schizo::ecs::Interactable>(e);
        if (!ia || !ia->enabled) continue;
        const glm::vec3 base = ent->GetTransform()->GetWorldPosition();
        const glm::vec3 at = base + glm::vec3(0.0f, 0.75f, 0.0f);
        const float d = glm::length(at - eye);
        if (d > kSee || d < 0.3f) continue;
        const glm::vec4 c = vp * glm::vec4(at, 1.0f);
        if (c.w <= 0.05f) continue;
        const glm::vec3 ndc = glm::vec3(c) / c.w;
        if (std::abs(ndc.x) > 1.05f || std::abs(ndc.y) > 1.05f) continue;
        if (phys) {   // behind a wall, a rock, a hill: not named
            const auto hit = phys->raycast(eye, (at - eye) / d, d);
            if (hit.hit && hit.distance < d - 1.0f) continue;
        }
        std::string name = ia->prompt;
        if (const auto* pk = w.try_get<schizo::ecs::Pickup>(e)) {
            if (!pk->item_id.empty()) name = schizo::ecs::carried_name(pk->item_id);   // an item's or a gun's name
            if (pk->quantity > 1) name += " x" + std::to_string(pk->quantity);
        }
        if (name.empty()) continue;
        const bool reach = glm::length(base - me) <= ia->range;
        const float fade = std::clamp((kSee - d) / (kSee / 3.0f), 0.0f, 1.0f);
        const ImVec2 p(image_min.x + (ndc.x * 0.5f + 0.5f) * vw, image_min.y + (ndc.y * 0.5f + 0.5f) * vh);
        const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, name.c_str());
        const float r = 4.5f * k;
        const ImU32 mark = reach ? schizo::editor::hud32(255, 214, 120, static_cast<int>(255 * fade))
                                 : schizo::editor::hud32(235, 235, 225, static_cast<int>(210 * fade));
        dl->AddQuadFilled(ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y), ImVec2(p.x, p.y + r), ImVec2(p.x - r, p.y), mark);
        const ImVec2 t0(p.x - ts.x * 0.5f, p.y - r - 7.0f * k - ts.y);
        dl->AddRectFilled(ImVec2(t0.x - 6.0f * k, t0.y - 3.0f * k), ImVec2(t0.x + ts.x + 6.0f * k, t0.y + ts.y + 3.0f * k),
                          schizo::editor::hud32(10, 14, 20, static_cast<int>(160 * fade)), 4.0f * k);
        dl->AddText(font, fs, t0, reach ? schizo::editor::hud32(255, 225, 150, static_cast<int>(255 * fade))
                                        : schizo::editor::hud32(240, 240, 232, static_cast<int>(235 * fade)), name.c_str());
        if (++drawn >= 24) break;
    }
}

// The game's HUD over the game view -- the editor's Viewport in Play, or a game
// window (an exported game, a multiplayer window), the same in both: the
// ability bar, the project's UI documents, a script's message, what E would
// do (and the names of things to pick up), the death notice, stamina, being
// hit, low health, the gun's crosshair and ammunition. `hud_dl` is the list it
// draws into and [image_min, image_max] the game view on screen.
// `ui_pointer`: the mouse is the UI documents' (a menu is up and has it).
static void DrawPlayHud(EditorState& editor_state, ImDrawList* hud_dl, ImVec2 image_min, ImVec2 image_max,
                        bool ui_pointer, bool waiting_for_recapture) {
    const bool viewport_playing = editor_state.scene_playback_manager &&
                                  editor_state.scene_playback_manager->IsPlaying();
    if (!viewport_playing) return;
    // Text grows with the view, as the rest of the HUD does (1 at 1080 lines).
    const float hud_k = std::clamp((image_max.y - image_min.y) / 1080.0f, 0.8f, 2.0f);
    // The ability bar: a box per slot (key, name, cooldown sweep) and
    // the cast in progress above it.
    // A modal UI document (a menu) is over the game: the game's own HUD steps back.
    const bool ui_menu_up = viewport_playing && schizo::editor::play_ui().modal();
    if (viewport_playing && !ui_menu_up && editor_state.player_abilities.hud().shown &&
        !schizo::editor::play_ui().binds("player.abilities")) {   // a HUD document shows them itself
        const auto& ah = editor_state.player_abilities.hud();
        ImDrawList* dl = hud_dl;
        const float box = 54.0f, gap = 6.0f;
        const float total = ah.slots.size() * box + (ah.slots.size() - 1) * gap;
        const float x0 = (image_min.x + image_max.x) * 0.5f - total * 0.5f;
        const float y0 = image_max.y - box - 52.0f;
        for (size_t i = 0; i < ah.slots.size(); ++i) {
            const auto& s = ah.slots[i];
            const ImVec2 a(x0 + i * (box + gap), y0), b(a.x + box, a.y + box);
            const bool active = ah.casting == static_cast<int>(i);
            dl->AddRectFilled(a, b, schizo::editor::hud32(12, 16, 24, 190), 5.0f);
            if (s.cooldown > 0.0f && s.cooldown_total > 0.0f) {
                const float f = std::clamp(s.cooldown / s.cooldown_total, 0.0f, 1.0f);
                dl->AddRectFilled(ImVec2(a.x, b.y - box * f), b, schizo::editor::hud32(0, 0, 0, 150), 5.0f);
                char cd[16];
                std::snprintf(cd, sizeof cd, "%.1f", s.cooldown);
                const ImVec2 cs = ImGui::CalcTextSize(cd);
                dl->AddText(ImVec2(a.x + (box - cs.x) * 0.5f, a.y + (box - cs.y) * 0.5f), schizo::editor::hud32(255, 255, 255, 230), cd);
            }
            dl->AddRect(a, b, active ? schizo::editor::hud32(120, 200, 255, 255) : s.ready ? schizo::editor::hud32(160, 170, 190, 200)
                                                                             : schizo::editor::hud32(70, 75, 85, 200),
                        5.0f, 0, active ? 2.5f : 1.0f);
            // The key the slot's action is bound to (as the player has it), small when long.
            const int code = schizo::editor::play_settings().map.key("ability_" + std::to_string(i + 1));
            const std::string key = code ? schizo::input::key_name(code) : std::string("-");
            const float kf = key.size() > 2 ? ImGui::GetFontSize() * 0.75f : ImGui::GetFontSize();
            dl->AddText(ImGui::GetFont(), kf, ImVec2(a.x + 4, a.y + 2), schizo::editor::hud32(200, 210, 230, 220), key.c_str());
            // The whole name, its text made smaller when it would not fit the slot.
            const char* nm = s.name.c_str();
            float fs = ImGui::GetFontSize();
            ImVec2 ns = ImGui::CalcTextSize(nm);
            if (ns.x > box - 6.0f && ns.x > 0.0f) {
                const float k = std::max(0.55f, (box - 6.0f) / ns.x);
                fs *= k;
                ns = ImVec2(ns.x * k, ns.y * k);
            }
            dl->AddText(ImGui::GetFont(), fs, ImVec2(a.x + (box - ns.x) * 0.5f, b.y - ns.y - 3), schizo::editor::hud32(230, 235, 245, 240), nm);
        }
        if (ah.casting >= 0) {
            const float w = 220.0f, h = 8.0f;
            const ImVec2 p0((image_min.x + image_max.x) * 0.5f - w * 0.5f, y0 - 30.0f);
            dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), schizo::editor::hud32(10, 14, 20, 180), 3.0f);
            dl->AddRectFilled(p0, ImVec2(p0.x + w * ah.cast_progress, p0.y + h),
                              ah.channelling ? schizo::editor::hud32(120, 200, 255, 230) : schizo::editor::hud32(240, 200, 90, 230), 3.0f);
            const ImVec2 ts = ImGui::CalcTextSize(ah.cast_name.c_str());
            dl->AddText(ImVec2(p0.x + (w - ts.x) * 0.5f, p0.y - ts.y - 2), schizo::editor::hud32(235, 240, 250, 240), ah.cast_name.c_str());
        }
    }
    if (viewport_playing && editor_state.script_ctx.environment_whiteout > 0.0f)
        hud_dl->AddRectFilled(image_min, image_max,
            IM_COL32(240,245,255,static_cast<int>(255*editor_state.script_ctx.environment_whiteout)));
    // The project's UI documents, over the game view.
    if (viewport_playing && !schizo::editor::play_ui().empty()) {
        auto& ui = schizo::editor::play_ui();
        ui.frame(hud_dl, image_min, image_max, ui_pointer);
    }
    // A script's message (Show Message), across the top of the view --
    // at its bottom while a menu is up, so it does not cover the menu's title.
    if (viewport_playing) {
        const auto& msg = schizo::editor::play_message();
        if (!msg.text.empty() && editor_state.scene_playback_manager->GetPlaybackTime() < msg.until) {
            ImDrawList* dl = hud_dl;
            const float cx = (image_min.x + image_max.x) * 0.5f;
            const float mfs = ImGui::GetFontSize() * 1.35f * hud_k;
            const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(mfs, FLT_MAX, 0.0f, msg.text.c_str());
            const ImVec2 p(cx - ts.x * 0.5f, ui_menu_up ? image_max.y - 18.0f - ts.y : image_min.y + 60.0f);
            dl->AddRectFilled(ImVec2(p.x - 14, p.y - 8), ImVec2(p.x + ts.x + 14, p.y + ts.y + 8), schizo::editor::hud32(10, 14, 20, 190), 6.0f);
            dl->AddText(ImGui::GetFont(), mfs, p, schizo::editor::hud32(255, 245, 210, 255), msg.text.c_str());
        }
    }
    // What E would do, and the death notice.
    if (viewport_playing) {
        const auto& lh = editor_state.play_loop.hud();
        ImDrawList* dl = hud_dl;
        const float cx = (image_min.x + image_max.x) * 0.5f;
        if (!lh.prompt.empty() && !ui_menu_up) {
            const float pfs = ImGui::GetFontSize() * 1.2f * hud_k;
            const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(pfs, FLT_MAX, 0.0f, lh.prompt.c_str());
            const ImVec2 p(cx - ts.x * 0.5f, (image_min.y + image_max.y) * 0.5f + 44.0f * hud_k);
            dl->AddRectFilled(ImVec2(p.x - 12 * hud_k, p.y - 6 * hud_k), ImVec2(p.x + ts.x + 12 * hud_k, p.y + ts.y + 6 * hud_k),
                              schizo::editor::hud32(10, 14, 20, 190), 5.0f * hud_k);
            dl->AddText(ImGui::GetFont(), pfs, p, schizo::editor::hud32(245, 240, 220, 255), lh.prompt.c_str());
        }
        if (lh.player_dead) {
            dl->AddRectFilled(image_min, image_max, schizo::editor::hud32(60, 0, 0, 90));
            const char* msg = "You died";
            const float dfs = ImGui::GetFontSize() * 2.0f * hud_k;
            const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(dfs, FLT_MAX, 0.0f, msg);
            dl->AddText(ImGui::GetFont(), dfs, ImVec2(cx - ts.x * 0.5f, (image_min.y + image_max.y) * 0.5f - ts.y),
                        schizo::editor::hud32(255, 220, 220, 255), msg);
        }
    }
    // Stamina, when the player's Movement limits it and it is not full.
    if (viewport_playing) {
        const auto& ms = editor_state.scene_playback_manager->GetPlayerMovementSettings();
        const auto& mst = editor_state.scene_playback_manager->GetPlayerMovementState();
        if (ms.stamina > 0.0f && mst.stamina >= 0.0f && mst.stamina < ms.stamina - 0.01f) {
            ImDrawList* dl = hud_dl;
            const float w = 180.0f, h = 6.0f, frac = std::clamp(mst.stamina / ms.stamina, 0.0f, 1.0f);
            const ImVec2 p0((image_min.x + image_max.x) * 0.5f - w * 0.5f, image_max.y - 40.0f);
            dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), schizo::editor::hud32(10, 14, 20, 170), 3.0f);
            dl->AddRectFilled(p0, ImVec2(p0.x + w * frac, p0.y + h),
                              frac > 0.25f ? schizo::editor::hud32(120, 220, 140, 230) : schizo::editor::hud32(240, 150, 60, 230), 3.0f);
        }
    }
    // Being hit: a red arc round the crosshair towards where it came
    // from, fading; low health: the screen's edges glow red, pulsing.
    if (viewport_playing && !ui_menu_up) {
        ImDrawList* dl = hud_dl;
        const ImVec2 cc((image_min.x + image_max.x) * 0.5f, (image_min.y + image_max.y) * 0.5f);
        const float k = std::clamp((image_max.y - image_min.y) / 1080.0f, 0.35f, 2.0f);
        auto* pmh = editor_state.scene_playback_manager.get();
        auto* plh = pmh ? pmh->GetPlayerEntity() : nullptr;
        auto* camh = pmh ? pmh->GetPlaybackCamera() : nullptr;
        if (plh && camh && !editor_state.hud_hits.empty()) {
            const glm::vec3 me = plh->GetTransform()->GetWorldPosition();
            glm::vec3 fw = camh->GetTransform()->GetWorldRotation() * glm::vec3(0.0f, 0.0f, -1.0f);
            fw.y = 0.0f;
            if (glm::length(fw) > 1e-4f) {
                fw = glm::normalize(fw);
                const glm::vec3 rt(-fw.z, 0.0f, fw.x);
                for (const auto& hh : editor_state.hud_hits) {
                    glm::vec3 to = hh.from - me;
                    to.y = 0.0f;
                    if (glm::length(to) < 1e-3f) continue;
                    to = glm::normalize(to);
                    const float ang = std::atan2(glm::dot(to, rt), glm::dot(to, fw));   // 0: ahead, +: right
                    const float a = std::clamp(1.0f - hh.age / 1.4f, 0.0f, 1.0f);
                    const float rad = 120.0f * k, half = 0.32f;
                    const int segs = 14;
                    for (int pass = 0; pass < 2; ++pass) {
                        dl->PathClear();
                        for (int i = 0; i <= segs; ++i) {
                            const float t = ang - half + 2.0f * half * static_cast<float>(i) / segs;
                            dl->PathLineTo(ImVec2(cc.x + std::sin(t) * rad, cc.y - std::cos(t) * rad));
                        }
                        dl->PathStroke(pass == 0 ? schizo::editor::hud32(0, 0, 0, static_cast<int>(120 * a)) : schizo::editor::hud32(255, 60, 40, static_cast<int>(235 * a)),
                                       0, (pass == 0 ? 9.0f : 5.0f) * k);
                    }
                }
            }
        }
        if (plh && editor_state.ecs_bridge) {
            auto& hb = *editor_state.ecs_bridge;
            const uint32_t hid = hb.ecs_entity_id(plh->GetTransform());
            const auto* ha = hid != schizo::editor::kNoEcsEntity
                                 ? hb.world().try_get<schizo::ecs::AttributeSet>(static_cast<schizo::ecs::Entity>(hid)) : nullptr;
            const auto* hp = ha ? ha->find("Health") : nullptr;
            if (hp && hp->max > 0.0f && hp->current > 0.0f && hp->current < hp->max * 0.35f) {
                const float sev = 1.0f - hp->current / (hp->max * 0.35f);
                const float pulse = 0.75f + 0.25f * std::sin(static_cast<float>(ImGui::GetTime()) * (4.0f + 4.0f * sev));
                const int al = static_cast<int>(std::clamp(70.0f + 120.0f * sev, 0.0f, 200.0f) * pulse);
                const ImU32 red = schizo::editor::hud32(170, 10, 10, al), none = schizo::editor::hud32(170, 10, 10, 0);
                const float ew = (image_max.x - image_min.x) * 0.16f, eh = (image_max.y - image_min.y) * 0.2f;
                dl->AddRectFilledMultiColor(image_min, ImVec2(image_min.x + ew, image_max.y), red, none, none, red);
                dl->AddRectFilledMultiColor(ImVec2(image_max.x - ew, image_min.y), image_max, none, red, red, none);
                dl->AddRectFilledMultiColor(image_min, ImVec2(image_max.x, image_min.y + eh), red, red, none, none);
                dl->AddRectFilledMultiColor(ImVec2(image_min.x, image_max.y - eh), image_max, none, none, red, red);
            }
        }
    }
    DrawPickupLabels(editor_state, hud_dl, image_min, image_max, ui_menu_up, hud_k);
    if (!ui_menu_up && editor_state.player_weapon.hud().armed && !waiting_for_recapture) {
        // The gun's HUD: a crosshair whose gap is the spread now,
        // a hit marker, and the ammunition.
        const auto& hud = editor_state.player_weapon.hud();
        ImDrawList* dl = hud_dl;
        const ImVec2 c((image_min.x + image_max.x) * 0.5f, (image_min.y + image_max.y) * 0.5f);
        const float  half_h = (image_max.y - image_min.y) * 0.5f;
        const float  tan_half_fov = std::tan(glm::radians(45.0f) * 0.5f) * std::max(0.1f, hud.view_zoom);
        const float  gap = std::clamp(std::tan(glm::radians(hud.spread_deg)) / tan_half_fov * half_h, 3.0f, half_h * 0.5f);
        const float  len = 9.0f;
        const ImU32  col = schizo::editor::hud32(240, 240, 240, 220), shadow = schizo::editor::hud32(0, 0, 0, 160);
        for (int pass = 0; pass < 2; ++pass) {
            const ImU32 k = pass ? col : shadow;
            const float o = pass ? 0.0f : 1.0f, th = pass ? 1.5f : 3.0f;
            dl->AddLine(ImVec2(c.x - gap - len + o, c.y + o), ImVec2(c.x - gap + o, c.y + o), k, th);
            dl->AddLine(ImVec2(c.x + gap + o, c.y + o), ImVec2(c.x + gap + len + o, c.y + o), k, th);
            dl->AddLine(ImVec2(c.x + o, c.y - gap - len + o), ImVec2(c.x + o, c.y - gap + o), k, th);
            dl->AddLine(ImVec2(c.x + o, c.y + gap + o), ImVec2(c.x + o, c.y + gap + len + o), k, th);
        }
        if (hud.hit_marker > 0.0f) {
            const ImU32 hm = schizo::editor::hud32(255, 80, 60, static_cast<int>(255 * std::min(1.0f, hud.hit_marker / 0.15f)));
            dl->AddLine(ImVec2(c.x - 10, c.y - 10), ImVec2(c.x - 5, c.y - 5), hm, 2.0f);
            dl->AddLine(ImVec2(c.x + 10, c.y - 10), ImVec2(c.x + 5, c.y - 5), hm, 2.0f);
            dl->AddLine(ImVec2(c.x - 10, c.y + 10), ImVec2(c.x - 5, c.y + 5), hm, 2.0f);
            dl->AddLine(ImVec2(c.x + 10, c.y + 10), ImVec2(c.x + 5, c.y + 5), hm, 2.0f);
        }
        // The ammunition: the gun's name over the rounds in the magazine
        // (large) and in reserve, a bar of the magazine, the reload's progress
        // -- unless a HUD document shows the rounds itself.
        if (!schizo::editor::play_ui().binds("player.ammo")) {
            const float k = std::clamp((image_max.y - image_min.y) / 1080.0f, 0.35f, 2.0f);
            ImFont* f = ImGui::GetFont();
            const float big = 40.0f * k, small = 17.0f * k;
            char mag[16], res[24];
            std::snprintf(mag, sizeof mag, "%d", hud.ammo);
            std::snprintf(res, sizeof res, "/ %d", hud.reserve);
            const ImVec2 ms = f->CalcTextSizeA(big, FLT_MAX, 0.0f, mag), rs = f->CalcTextSizeA(small * 1.2f, FLT_MAX, 0.0f, res);
            const ImVec2 ns = f->CalcTextSizeA(small, FLT_MAX, 0.0f, hud.name);
            const float pw = std::max(ms.x + rs.x + 10.0f * k, ns.x) + 28.0f * k;
            const float ph = ns.y + ms.y + 22.0f * k;
            const ImVec2 b1(image_max.x - 18.0f * k, image_max.y - 16.0f * k), b0(b1.x - pw, b1.y - ph);
            dl->AddRectFilled(ImVec2(b0.x + 3 * k, b0.y + 4 * k), ImVec2(b1.x + 3 * k, b1.y + 4 * k), schizo::editor::hud32(0, 0, 0, 70), 7.0f * k);
            dl->AddRectFilled(b0, b1, schizo::editor::hud32(9, 13, 19, 200), 7.0f * k);
            dl->AddRect(b0, b1, schizo::editor::hud32(255, 210, 120, 70), 7.0f * k, 0, 1.5f * k);
            const bool low = hud.magazine > 0 && hud.ammo <= std::max(1, hud.magazine / 4);
            const ImU32 mc = hud.ammo <= 0 ? schizo::editor::hud32(255, 90, 70, 255) : low ? schizo::editor::hud32(255, 190, 90, 255) : schizo::editor::hud32(245, 245, 245, 255);
            dl->AddText(f, small, ImVec2(b1.x - 14.0f * k - ns.x, b0.y + 8.0f * k), schizo::editor::hud32(255, 215, 140, 230), hud.name);
            const float ty = b0.y + 8.0f * k + ns.y;
            dl->AddText(f, big, ImVec2(b1.x - 14.0f * k - rs.x - 8.0f * k - ms.x, ty), mc, mag);
            dl->AddText(f, small * 1.2f, ImVec2(b1.x - 14.0f * k - rs.x, ty + ms.y - rs.y - 4.0f * k), schizo::editor::hud32(200, 205, 215, 220), res);
            // The magazine as a thin bar along the bottom, or the reload filling it.
            const ImVec2 r0(b0.x + 12.0f * k, b1.y - 9.0f * k), r1(b1.x - 12.0f * k, b1.y - 6.0f * k);
            dl->AddRectFilled(r0, r1, schizo::editor::hud32(255, 255, 255, 30), 2.0f);
            const float fr = hud.reloading ? hud.reload_progress
                                           : (hud.magazine > 0 ? std::clamp(static_cast<float>(hud.ammo) / static_cast<float>(hud.magazine), 0.0f, 1.0f) : 0.0f);
            if (fr > 0.0f)
                dl->AddRectFilled(r0, ImVec2(r0.x + (r1.x - r0.x) * fr, r1.y),
                                  hud.reloading ? schizo::editor::hud32(120, 200, 255, 230) : low ? schizo::editor::hud32(255, 170, 80, 230) : schizo::editor::hud32(255, 220, 150, 210), 2.0f);
            if (hud.reloading) {
                const char* rl = "RELOADING";
                const ImVec2 rls = f->CalcTextSizeA(small, FLT_MAX, 0.0f, rl);
                const ImVec2 cc((image_min.x + image_max.x) * 0.5f, (image_min.y + image_max.y) * 0.5f);
                dl->AddText(f, small, ImVec2(cc.x - rls.x * 0.5f, cc.y + 34.0f * k), schizo::editor::hud32(150, 210, 255, 230), rl);
            }
        }
    }
}

void ShowViewport(EditorState& editor_state) {
    if (!editor_state.show_viewport) {
        editor_state.viewport_input_focused = false;
        editor_state.viewport_drawn = false;
        return;
    }

    // Begin() returns false when the window is collapsed or docked behind
    // another tab: then nothing displays the 3D image this frame (F8).
    // Full screen: the Viewport out of its dock, over the whole window, no
    // frame. Back: docked again where it was.
    const bool game_fs = editor_state.game_fullscreen;
    // (No scroll bar: a terrain's tools on the picture brought one up, and the picture changed its size.)
    ImGuiWindowFlags vflags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    if (game_fs) {
        const ImGuiViewport* mv = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(mv->Pos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(mv->Size, ImGuiCond_Always);
        ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
        vflags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    } else if (editor_state.fullscreen_redock && editor_state.viewport_dock_id != 0) {
        ImGui::SetNextWindowDockID(editor_state.viewport_dock_id, ImGuiCond_Always);
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));   // the picture has all of it: viewport_bar.h has the tools
    editor_state.viewport_drawn =
        ImGui::Begin("Viewport", &editor_state.show_viewport, vflags);  // docked window = child; End() must always run
    ImGui::PopStyleVar();
    if (game_fs) {
        ImGui::PopStyleVar();
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    } else {
        if (ImGui::GetWindowDockID() != 0) editor_state.viewport_dock_id = ImGui::GetWindowDockID();
        if (editor_state.fullscreen_redock) {
            editor_state.fullscreen_redock = false;
            ImGui::GetIO().IniFilename = editor_state.saved_ini_filename;   // the layout is saved again
        }
    }
    {
        // While Play holds the mouse, the game view keeps focus whatever ImGui
        // thinks: ImGui is told to ignore the mouse then, but still treats a
        // click as one on "no window" and drops focus -- which released the
        // mouse on every left-click shot.
        const bool play_holds_mouse = editor_state.scene_playback_manager &&
                                      editor_state.scene_playback_manager->IsPlaying() &&
                                      editor_state.scene_playback_manager->IsCursorCaptured();
        if (editor_state.viewport_takes_keys > 0 && --editor_state.viewport_takes_keys == 0) ImGui::SetWindowFocus();
        editor_state.viewport_imgui_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (play_holds_mouse && !editor_state.viewport_imgui_focused) {
            ImGui::SetWindowFocus();
            if (std::getenv("GWS_TEST_UI")) spdlog::info("[test] ui: ImGui dropped the game view's focus (a click) -- Play keeps it");
        }
        editor_state.viewport_input_focused = editor_state.viewport_imgui_focused || play_holds_mouse;
        auto scene = editor_state.editor_scene->GetScene();

        const bool viewport_playing = editor_state.scene_playback_manager &&
                                      editor_state.scene_playback_manager->IsPlaying();

        // Prepare view and projection matrices
        ImVec2 viewport_size = ImGui::GetContentRegionAvail();
        float aspect = viewport_size.x > 0 ? viewport_size.x / viewport_size.y : 1.0f;
        if (viewport_size.x > 50.0f && viewport_size.y > 50.0f)
        {
            editor_state.viewport_panel_size = {viewport_size.x, viewport_size.y};
            editor_state.viewport_panel_size_valid = true;
        }

        const schizo::editor::ViewCamera seen = schizo::editor::view_camera(editor_state, aspect);
        const glm::mat4 view_matrix = seen.view, proj_matrix = seen.proj;

        // Display deferred pipeline output as viewport background
        ImVec2 image_min(0, 0), image_max(0, 0);
        bool image_drawn = false;
        if (viewport_size.x > 50.0f && viewport_size.y > 50.0f) {
            if (editor_state.viewport_texture_id != VK_NULL_HANDLE) {
                ImGui::Image((ImTextureID)(void*)editor_state.viewport_texture_id, viewport_size);
                image_min = ImGui::GetItemRectMin();
                image_max = ImGui::GetItemRectMax();
                // View > Debug switches: the kept picture left of its divider.
                schizo::editor::live_panel().draw_viewport_overlay(ImGui::GetWindowDrawList(), image_min, image_max,
                                                                   ImGui::IsItemHovered());
                image_drawn = true;
                editor_state.viewport_image_min = glm::vec2(image_min.x, image_min.y);
                editor_state.viewport_image_max = glm::vec2(image_max.x, image_max.y);

                // Escape deliberately releases mouse-look without ending play.
                // A click on the running image is the explicit way back in.
                // The game's HUD -- what a game window draws too (DrawPlayHud).
                const bool ui_menu_up = viewport_playing && schizo::editor::play_ui().modal();
                // (Not while a menu of the game's is up: its buttons get the clicks, and
                // "click to resume" is not drawn over them.)
                const bool waiting_for_recapture =
                    viewport_playing && editor_state.play_cursor_released_by_escape &&
                    !editor_state.scene_playback_manager->IsCursorCaptured() && !ui_menu_up;
                const bool ui_pointer = ui_menu_up && !editor_state.scene_playback_manager->IsCursorCaptured() &&
                                        ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
                DrawPlayHud(editor_state, ImGui::GetWindowDrawList(), image_min, image_max, ui_pointer, waiting_for_recapture);
                if (waiting_for_recapture && ImGui::IsItemHovered() &&
                    ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    editor_state.scene_playback_manager->SetCursorCaptured(true);
                    editor_state.play_cursor_released_by_escape = false;
                    editor_state.set_status("Play input captured — Esc releases the mouse");
                    spdlog::info("Viewport click — recaptured play-mode cursor");
                } else if (waiting_for_recapture) {
                    const char* hint = "Click viewport to resume input";
                    const ImVec2 text_size = ImGui::CalcTextSize(hint);
                    const ImVec2 center((image_min.x + image_max.x) * 0.5f,
                                        (image_min.y + image_max.y) * 0.5f);
                    const ImVec2 box_min(center.x - text_size.x * 0.5f - 14.0f,
                                         center.y - text_size.y * 0.5f - 9.0f);
                    const ImVec2 box_max(center.x + text_size.x * 0.5f + 14.0f,
                                         center.y + text_size.y * 0.5f + 9.0f);
                    ImDrawList* draw_list = ImGui::GetWindowDrawList();
                    draw_list->AddRectFilled(box_min, box_max, IM_COL32(12, 18, 28, 220), 6.0f);
                    draw_list->AddRect(box_min, box_max, IM_COL32(76, 168, 255, 230), 6.0f);
                    draw_list->AddText(ImVec2(center.x - text_size.x * 0.5f,
                                              center.y - text_size.y * 0.5f),
                                       IM_COL32(235, 244, 255, 255), hint);
                }
            } else {
                ImGui::TextDisabled("Vulkan viewport initializing...");
                ImGui::Text("Scene: %zu entities", scene ? scene->GetEntityCount() : 0);
            }
        }

        // ----------------------------------------------------------------
        // Gizmo overlay — draw colored axis lines on top of the viewport
        // image for the selected entity using ImGui's draw list. Picking
        // (later in this function) uses the same world-space axes.
        // ----------------------------------------------------------------
        bool gizmo_scene_playing = editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying();
        if (image_drawn && editor_state.show_gizmo &&
            scene && editor_state.selected_entity_id != 0 && !gizmo_scene_playing)
        {
            auto sel = scene->GetEntityById(editor_state.selected_entity_id);
            if (sel) {
                glm::vec3 origin_w = sel->GetTransform()->GetWorldPosition();
                const float gizmo_size = 3.5f;

                auto to_screen = [&](glm::vec3 w) -> ImVec2 {
                    // Match the renderer: GL-style projection, Vulkan Y-flip
                    // applied here so the overlay aligns with the rendered image.
                    glm::mat4 p = proj_matrix;
                    p[1][1] *= -1.0f;
                    glm::vec4 c = p * view_matrix * glm::vec4(w, 1.0f);
                    if (c.w <= 0.0f) return ImVec2(-1e9f, -1e9f); // behind cam
                    glm::vec3 ndc = glm::vec3(c) / c.w;
                    return ImVec2(
                        image_min.x + (ndc.x * 0.5f + 0.5f) * viewport_size.x,
                        image_min.y + (ndc.y * 0.5f + 0.5f) * viewport_size.y);
                };

                auto mode = editor_state.transform_gizmo.GetMode();

                // Scale gizmo follows the entity's local axes; translate and
                // rotate stay world-aligned (matches the picking math).
                glm::vec3 ax_x(1, 0, 0), ax_y(0, 1, 0), ax_z(0, 0, 1);
                if (mode == schizo::editor::GizmoMode::Scale) {
                    glm::quat rot = sel->GetTransform()->GetWorldRotation();
                    ax_x = rot * ax_x;
                    ax_y = rot * ax_y;
                    ax_z = rot * ax_z;
                }

                ImVec2 o  = to_screen(origin_w);
                ImVec2 ex = to_screen(origin_w + ax_x * gizmo_size);
                ImVec2 ey = to_screen(origin_w + ax_y * gizmo_size);
                ImVec2 ez = to_screen(origin_w + ax_z * gizmo_size);

                auto* dl = ImGui::GetWindowDrawList();
                // Strictly clip the gizmo to the rendered viewport image so it
                // never bleeds onto adjacent panels (Inspector, Hierarchy, etc.)
                // or the viewport's own toolbar/text area above the image.
                dl->PushClipRect(image_min, image_max, true);

                ImU32 col_x = IM_COL32(230, 60, 60, 255);
                ImU32 col_y = IM_COL32(60, 230, 60, 255);
                ImU32 col_z = IM_COL32(60, 110, 230, 255);
                ImU32 col_hover = IM_COL32(255, 230, 80, 255);
                if (editor_state.gizmo_axis == 'x') col_x = col_hover;
                if (editor_state.gizmo_axis == 'y') col_y = col_hover;
                if (editor_state.gizmo_axis == 'z') col_z = col_hover;

                if (mode == schizo::editor::GizmoMode::Translate ||
                    mode == schizo::editor::GizmoMode::None)
                {
                    // Lines + arrowheads for translate.
                    dl->AddLine(o, ex, col_x, 3.0f);
                    dl->AddLine(o, ey, col_y, 3.0f);
                    dl->AddLine(o, ez, col_z, 3.0f);
                    auto tip = [&](ImVec2 p, ImU32 col) {
                        dl->AddCircleFilled(p, 5.0f, col);
                    };
                    tip(ex, col_x); tip(ey, col_y); tip(ez, col_z);
                } else if (mode == schizo::editor::GizmoMode::Scale) {
                    // Lines with cubes at the tips for scale.
                    dl->AddLine(o, ex, col_x, 3.0f);
                    dl->AddLine(o, ey, col_y, 3.0f);
                    dl->AddLine(o, ez, col_z, 3.0f);
                    auto box = [&](ImVec2 p, ImU32 col) {
                        dl->AddRectFilled(ImVec2(p.x - 5, p.y - 5),
                                          ImVec2(p.x + 5, p.y + 5), col);
                    };
                    box(ex, col_x); box(ey, col_y); box(ez, col_z);
                } else if (mode == schizo::editor::GizmoMode::Rotate) {
                    // Three orthogonal rings projected to screen — sample the
                    // ring on each axis-plane and draw a polyline.
                    auto ring = [&](glm::vec3 a, glm::vec3 b, ImU32 col) {
                        const int N = 48;
                        ImVec2 prev{};
                        bool prev_valid = false;
                        for (int i = 0; i <= N; ++i) {
                            float t = (float)i / N * 6.2831853f;
                            glm::vec3 p = origin_w + (a * std::cos(t) + b * std::sin(t))
                                          * gizmo_size;
                            ImVec2 s = to_screen(p);
                            if (prev_valid) dl->AddLine(prev, s, col, 2.0f);
                            prev = s; prev_valid = true;
                        }
                    };
                    ring(glm::vec3(0,1,0), glm::vec3(0,0,1), col_x); // YZ plane (rotate around X)
                    ring(glm::vec3(1,0,0), glm::vec3(0,0,1), col_y); // XZ plane (rotate around Y)
                    ring(glm::vec3(1,0,0), glm::vec3(0,1,0), col_z); // XY plane (rotate around Z)
                }
                dl->AddCircleFilled(o, 4.0f, IM_COL32(220, 220, 220, 255));

                dl->PopClipRect();
            }
        }

        // The tools for a terrain (terrain_brushes.h): their buttons are there whether or not the
        // mouse is here.
        const ViewportPicture picture{image_min, viewport_size, view_matrix, proj_matrix};
        const bool tool_ui_hot = !viewport_playing && image_drawn && ShowTerrainToolbar(editor_state, picture);   // the mouse is on them, not on the ground
        const TerrainTool terrain_tool = ToolInHand(editor_state);
        schizo::editor::TerrainGpuCache::terrain_overlay().x =
            !viewport_playing && (terrain_tool == TerrainTool::Sculpt || terrain_tool == TerrainTool::Paint) ? static_cast<float>(editor_state.terrain_overlay_bits) : 0.0f;

        // GWS_TEST_VIEWPORT_HOVER: the viewport's mouse-over work runs without
        // a mouse on it (screenshots of handles drawn there).
        static const bool test_vp_hover = std::getenv("GWS_TEST_VIEWPORT_HOVER") != nullptr;
        if ((ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) || test_vp_hover) &&
            !schizo::editor::live_panel().blocks_viewport_input()) {   // not while the compare divider is dragged
            ImGuiIO& io = ImGui::GetIO();

            if (image_drawn && !tool_ui_hot) UseTerrainBrush(editor_state, picture);

            // ---- Water tool (0.9.25): draw a river, fill a lake, or follow downhill ----
            if (terrain_tool == TerrainTool::Water && image_drawn) {
                auto sel = scene->GetEntityById(editor_state.selected_entity_id);
                auto tc  = sel ? sel->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                if (tc) {
                    const uint32_t tid = sel->GetId();
                    const glm::vec3 base = sel->GetTransform()->GetWorldPosition();
                    const float half = tc->GetSize() * 0.5f;
                    if (editor_state.water_draw_terrain != tid) {   // another terrain: start over
                        editor_state.water_draw_pts.clear();
                        editor_state.water_draw_terrain = tid;
                    }
                    auto& pts = editor_state.water_draw_pts;
                    // The ground under a viewport point (terrain-local x, z).
                    auto pick = [&](float vx, float vy, glm::vec2& out) {
                        if (vx < 0 || vy < 0 || vx >= viewport_size.x || vy >= viewport_size.y) return false;
                        auto [ro, rd] = editor_state.viewport_camera.GetPickingRay(vx, vy, viewport_size.x, viewport_size.y);
                        const float step = std::max(0.2f, tc->CellSize() * 0.5f);
                        const float maxT = tc->GetSize() * 4.0f + 200.0f;
                        for (float rt = 0.0f; rt < maxT; rt += step) {
                            const glm::vec3 lp = (ro + rd * rt) - base;
                            if (lp.x < -half || lp.x > half || lp.z < -half || lp.z > half) continue;
                            if (lp.y <= tc->SampleHeightLocal(lp.x, lp.z)) { out = glm::vec2(lp.x, lp.z); return true; }
                        }
                        return false;
                    };
                    const float vx = io.MousePos.x - image_min.x, vy = io.MousePos.y - image_min.y;
                    glm::vec2 at(0.0f);
                    bool over = ImGui::IsWindowHovered() && !tool_ui_hot && pick(vx, vy, at);
                    bool clicked = over && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
                    // GWS_TEST_WATER_CLICKS="x,z;x,z;...;F": terrain-local clicks, one
                    // every 5 frames from frame 60 (F = Finish), to test the tool.
                    {
                        static std::vector<std::string> test_clicks = [] {
                            std::vector<std::string> v;
                            if (const char* e = std::getenv("GWS_TEST_WATER_CLICKS")) {
                                std::stringstream ss(e);
                                for (std::string t; std::getline(ss, t, ';');) v.push_back(t);
                            }
                            return v;
                        }();
                        static size_t next_click = 0;
                        static int test_frame = 0;
                        if (!test_clicks.empty()) ++test_frame;
                        if (next_click < test_clicks.size() && test_frame >= 60 + static_cast<int>(next_click) * 5 &&
                            test_frame % 5 == 0) {
                            const std::string& t = test_clicks[next_click++];
                            float cx = 0, cz = 0;
                            if (t == "F") editor_state.water_draw_finish = true;
                            else if (std::sscanf(t.c_str(), "%f,%f", &cx, &cz) == 2) {
                                at = glm::vec2(cx, cz); over = true; clicked = true;
                                spdlog::info("[test] water click at {:.1f}, {:.1f} (mode {})", cx, cz, editor_state.water_mode);
                            }
                        }
                    }
                    const int mode = editor_state.water_mode;
                    const float width = editor_state.terrain_river_width, depth = editor_state.terrain_river_depth;
                    const bool carve = editor_state.terrain_river_carve;

                    // Screen position of a terrain-local point.
                    glm::mat4 pj = editor_state.viewport_camera.GetProjectionMatrix(viewport_size.x / std::max(1.0f, viewport_size.y));
                    pj[1][1] *= -1.0f;
                    const glm::mat4 vp = pj * editor_state.viewport_camera.GetViewMatrix();
                    auto to_scr = [&](const glm::vec2& l, ImVec2& s) {
                        const glm::vec4 c = vp * glm::vec4(base + glm::vec3(l.x, tc->SampleHeightLocal(l.x, l.y) + 0.3f, l.y), 1.0f);
                        if (c.w <= 0.01f) return false;
                        s = ImVec2(image_min.x + (c.x / c.w * 0.5f + 0.5f) * viewport_size.x,
                                   image_min.y + (c.y / c.w * 0.5f + 0.5f) * viewport_size.y);
                        return true;
                    };
                    ImDrawList* wdl = ImGui::GetWindowDrawList();
                    wdl->PushClipRect(image_min, ImVec2(image_min.x + viewport_size.x, image_min.y + viewport_size.y), true);

                    // ---- What the water does (W4.5) ----
                    auto to_scr_w = [&](const glm::vec3& w, ImVec2& sc) {
                        const glm::vec4 c = vp * glm::vec4(w, 1.0f);
                        if (c.w <= 0.01f) return false;
                        sc = ImVec2(image_min.x + (c.x / c.w * 0.5f + 0.5f) * viewport_size.x,
                                    image_min.y + (c.y / c.w * 0.5f + 0.5f) * viewport_size.y);
                        return sc.x > image_min.x - 40.0f && sc.y > image_min.y - 40.0f &&
                               sc.x < image_min.x + viewport_size.x + 40.0f && sc.y < image_min.y + viewport_size.y + 40.0f;
                    };
                    if (const auto field = editor_state.water_field; editor_state.water_show_flow && field && !field->empty()) {
                        // Arrows along the current, about 30 px apart where the view looks.
                        const glm::vec3 cam = editor_state.viewport_camera.GetPosition();
                        glm::vec2 mid(0.0f);
                        float dist = std::max(10.0f, cam.y - base.y);
                        if (pick(viewport_size.x * 0.5f, viewport_size.y * 0.5f, mid))
                            dist = glm::length(cam - (base + glm::vec3(mid.x, tc->SampleHeightLocal(mid.x, mid.y), mid.y)));
                        const float px = 2.0f * std::tan(glm::radians(editor_state.viewport_camera.GetFovDegrees()) * 0.5f) * dist /
                                         std::max(1.0f, viewport_size.y);   // metres per pixel there
                        const glm::vec2 tx = field->texel();
                        const float spacing = std::max(tx.x, px * 30.0f);
                        const int k = std::max(1, static_cast<int>(std::lround(spacing / tx.x)));
                        constexpr int N = schizo::scene::water::WaterField::kSize;
                        int drawn = 0;
                        for (int z = k / 2; z < N && drawn < 6000; z += k)
                            for (int x = k / 2; x < N && drawn < 6000; x += k) {
                                const size_t i = static_cast<size_t>(z) * N + x;
                                if (field->level[i] <= -1e29f) continue;
                                const glm::vec2 v = field->flow[i];
                                const float sp = glm::length(v);
                                const glm::vec2 c = field->origin + (glm::vec2(x, z) + 0.5f) * tx;
                                const glm::vec3 at3(c.x, field->level[i] + 0.05f, c.y);
                                ImVec2 a0;
                                if (!to_scr_w(at3, a0)) continue;
                                ++drawn;
                                if (sp < 0.02f) {   // still: a dot
                                    wdl->AddCircleFilled(a0, 1.5f, IM_COL32(200, 225, 255, 110), 6);
                                    continue;
                                }
                                const float len = spacing * (0.3f + 0.6f * std::min(1.0f, sp / 2.0f));
                                const glm::vec2 d = v / sp;
                                ImVec2 a1;
                                if (!to_scr_w(at3 + glm::vec3(d.x, 0.0f, d.y) * len, a1)) continue;
                                const float u = std::min(1.0f, sp / 2.5f);
                                const ImU32 col = IM_COL32(static_cast<int>(160 + 95 * u), static_cast<int>(225 - 70 * u),
                                                           static_cast<int>(255 - 200 * u), 230);
                                const ImVec2 sd(a1.x - a0.x, a1.y - a0.y);
                                const float sl = std::sqrt(sd.x * sd.x + sd.y * sd.y);
                                if (sl < 2.0f) continue;
                                const ImVec2 n(sd.x / sl, sd.y / sl), o(-n.y, n.x);
                                const float hl = std::min(7.0f, sl * 0.45f);
                                wdl->AddLine(a0, a1, IM_COL32(0, 0, 0, 120), 3.0f);
                                wdl->AddLine(a0, a1, col, 1.5f);
                                wdl->AddTriangleFilled(a1, ImVec2(a1.x - n.x * hl + o.x * hl * 0.5f, a1.y - n.y * hl + o.y * hl * 0.5f),
                                                       ImVec2(a1.x - n.x * hl - o.x * hl * 0.5f, a1.y - n.y * hl - o.y * hl * 0.5f), col);
                            }
                    }
                    if (editor_state.water_show_joins) {
                        // Where each river comes from and runs into (refreshed every half second).
                        struct JoinMark { glm::vec3 p; std::string text; bool joined; };
                        static std::vector<JoinMark> marks;
                        static int marks_age = 1 << 20;
                        if (++marks_age > 30) {
                            marks_age = 0;
                            marks.clear();
                            const SnapWater w = CollectSnapWater(scene);
                            for (size_t r = 0; r < w.rivers.size(); ++r) {
                                const auto& path = w.rivers[r].path;
                                if (path.size() < 2) continue;
                                std::vector<schizo::scene::water::RiverIn> others;
                                for (size_t j = 0; j < w.rivers.size(); ++j)
                                    if (j != r) others.push_back(w.rivers[j]);
                                for (const bool front : {true, false}) {
                                    const glm::vec4 q = front ? path.front() : path.back();
                                    const auto hit = schizo::scene::water::snap_to_water(w.set, others, glm::vec2(q.x, q.z),
                                                                                         1.0f + q.w * 0.5f, 0.0f);
                                    std::string t = w.river_names[r] + (front ? (hit.hit ? ": from " + w.name(hit) : ": starts here")
                                                                              : (hit.hit ? ": into " + w.name(hit) : ": ends here"));
                                    marks.push_back({glm::vec3(q.x, q.y + 0.1f, q.z), std::move(t), hit.hit});
                                }
                            }
                        }
                        for (const JoinMark& m : marks) {
                            ImVec2 sc;
                            if (!to_scr_w(m.p, sc)) continue;
                            const ImU32 col = m.joined ? IM_COL32(150, 235, 255, 255) : IM_COL32(215, 215, 215, 220);
                            wdl->AddCircle(sc, 8.0f, IM_COL32(0, 0, 0, 150), 20, 3.5f);
                            wdl->AddCircle(sc, 8.0f, col, 20, 2.0f);
                            const ImVec2 ts = ImGui::CalcTextSize(m.text.c_str());
                            const ImVec2 p0(sc.x + 11.0f, sc.y - ts.y * 0.5f);
                            wdl->AddRectFilled(ImVec2(p0.x - 4.0f, p0.y - 2.0f), ImVec2(p0.x + ts.x + 4.0f, p0.y + ts.y + 2.0f),
                                               IM_COL32(0, 0, 0, 160), 3.0f);
                            wdl->AddText(p0, col, m.text.c_str());
                        }
                    }

                    if (mode == 0) {
                        // Click to place points; double-click, Enter or Finish lets the water in.
                        bool finish = editor_state.water_draw_finish;
                        editor_state.water_draw_finish = false;
                        auto& snap_lv = editor_state.water_draw_snap_level;
                        auto& snap_nm = editor_state.water_draw_snap_name;
                        const float nan = std::numeric_limits<float>::quiet_NaN();
                        auto& snap_pt = editor_state.water_draw_snap_pt;
                        snap_lv.resize(pts.size(), nan);   // points dropped elsewhere (Undo point, Esc, ...)
                        snap_nm.resize(pts.size());
                        snap_pt.resize(pts.size());
                        // Near water (W4.1): an end placed there goes into it, and
                        // the river meets it at its level -- the first point when
                        // placed, the last one on Finish (a point in between stays
                        // where clicked). Ctrl places it as clicked.
                        schizo::scene::water::SnapHit snap;
                        SnapWater sw;
                        if (over && !io.KeyCtrl) {
                            sw = CollectSnapWater(scene);
                            const float reach = 3.0f;
                            const float into = std::min(2.5f, 0.5f + width * 0.5f);
                            snap = schizo::scene::water::snap_to_water(sw.set, sw.rivers, glm::vec2(base.x + at.x, base.z + at.y),
                                                                       reach, into, std::max(0.2f, tc->CellSize() * 0.5f));
                        }
                        if (clicked) {
                            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) finish = true;
                            else {
                                const glm::vec2 into_pt = snap.hit ? glm::vec2(snap.point.x - base.x, snap.point.y - base.z) : at;
                                const glm::vec2 put = pts.empty() ? into_pt : at;
                                if (pts.empty() || glm::length(pts.back() - put) > tc->CellSize()) {
                                    pts.push_back(put);
                                    snap_lv.push_back(snap.hit ? snap.level : nan);
                                    snap_nm.push_back(snap.hit ? sw.name(snap) : std::string());
                                    snap_pt.push_back(into_pt);
                                    if (snap.hit)
                                        spdlog::info("[water] point {} by {} (level {:.2f}, {:.1f} m from it)", pts.size(),
                                                     snap_nm.back(), snap.level, snap.gap);
                                }
                            }
                        }
                        if (!pts.empty() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !io.WantTextInput) {
                            if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) finish = true;
                            if (ImGui::IsKeyPressed(ImGuiKey_Backspace)) { pts.pop_back(); snap_lv.pop_back(); snap_nm.pop_back(); snap_pt.pop_back(); }
                        }
                        if (finish && pts.size() >= 2) {
                            // Ends in water count at its level (terrain-local) -- for
                            // which way it runs, and to meet that water.
                            if (!std::isnan(snap_lv.back())) pts.back() = snap_pt.back();   // the last point goes in
                            float lf = std::isnan(snap_lv.front()) ? nan : snap_lv.front() - base.y;
                            float lb = std::isnan(snap_lv.back()) ? nan : snap_lv.back() - base.y;
                            std::string nf = snap_nm.front(), nb = snap_nm.back();
                            bool rev = false;
                            schizo::scene::WaterRun run = schizo::scene::water_run_along(*tc, pts, lf, lb, &rev);
                            if (rev) { std::swap(lf, lb); std::swap(nf, nb); }
                            const std::string name = "River " + std::to_string(++editor_state.terrain_river_count);
                            MakeWaterFromRun(editor_state, scene, tid, std::move(run), name, carve, width, depth, "Draw a river",
                                             lf, lb);
                            std::string msg = name + ": drawn through " + std::to_string(pts.size()) + " points";
                            if (!nf.empty()) msg += ", out of " + nf;
                            if (!nb.empty()) msg += ", into " + nb;
                            editor_state.set_status(msg);
                            spdlog::info("[water] {}", msg);
                            pts.clear();
                            snap_lv.clear();
                            snap_nm.clear();
                            snap_pt.clear();
                        } else if (finish) {
                            editor_state.set_status("A river needs at least two points");
                        }
                        // The line so far, and where the next point would go.
                        const ImU32 line = IM_COL32(90, 190, 255, 235), shade = IM_COL32(0, 0, 0, 150);
                        ImVec2 prev; bool have_prev = false;
                        for (size_t i = 0; i < pts.size(); ++i) {
                            ImVec2 s;
                            if (!to_scr(pts[i], s)) { have_prev = false; continue; }
                            if (have_prev) {
                                wdl->AddLine(prev, s, shade, 5.0f);
                                wdl->AddLine(prev, s, line, 3.0f);
                            }
                            wdl->AddCircleFilled(s, 5.0f, shade);
                            wdl->AddCircleFilled(s, 4.0f, i == 0 ? IM_COL32(255, 255, 255, 255) : line);
                            prev = s; have_prev = true;
                        }
                        // Points placed in water: a ring and the water's name.
                        auto join_label = [&](const ImVec2& at_s, const std::string& txt) {
                            const ImVec2 ts = ImGui::CalcTextSize(txt.c_str());
                            const ImVec2 p0(at_s.x + 10.0f, at_s.y - ts.y - 8.0f);
                            wdl->AddRectFilled(ImVec2(p0.x - 4.0f, p0.y - 2.0f), ImVec2(p0.x + ts.x + 4.0f, p0.y + ts.y + 2.0f),
                                               IM_COL32(0, 0, 0, 170), 3.0f);
                            wdl->AddText(p0, IM_COL32(150, 235, 255, 255), txt.c_str());
                        };
                        for (size_t i = 0; i < pts.size(); ++i) {
                            ImVec2 s, s_in;
                            if (i < snap_nm.size() && !snap_nm[i].empty() && (i == 0 || i + 1 == pts.size()) && to_scr(pts[i], s) &&
                                to_scr(snap_pt[i], s_in)) {
                                if (i > 0) wdl->AddLine(s, s_in, IM_COL32(150, 235, 255, 160), 1.5f);
                                wdl->AddCircle(s_in, 9.0f, IM_COL32(150, 235, 255, 255), 20, 2.0f);
                                join_label(s_in, (i == 0 && pts.size() > 1 ? "from " : "joins ") + snap_nm[i] +
                                                     (i > 0 ? "  (if the river ends here)" : ""));
                            }
                        }
                        ImVec2 m;
                        if (over && to_scr(at, m)) {
                            ImVec2 sm = m;
                            if (snap.hit) to_scr(glm::vec2(snap.point.x - base.x, snap.point.y - base.z), sm);
                            if (have_prev) wdl->AddLine(prev, sm, IM_COL32(90, 190, 255, 120), 2.0f);
                            wdl->AddCircle(m, 4.0f, IM_COL32(90, 190, 255, 200), 16, 2.0f);
                            if (snap.hit) {
                                wdl->AddLine(m, sm, IM_COL32(150, 235, 255, 160), 1.5f);
                                wdl->AddCircle(sm, 9.0f, IM_COL32(150, 235, 255, 255), 20, 2.0f);
                                join_label(sm, pts.empty() ? "from " + sw.name(snap) + "  (Ctrl: as clicked)"
                                                          : "joins " + sw.name(snap) + " if the river ends here  (Ctrl: as clicked)");
                            }
                        }
                    } else if (mode == 1 && clicked) {
                        // A lake: up to where the hollow spills, or a set depth above the ground clicked.
                        const float ground = tc->SampleHeightLocal(at.x, at.y);
                        float level = editor_state.water_lake_to_rim
                                          ? schizo::scene::lake_rim_level(*tc, at.x, at.y, ground + 200.0f, 400000)
                                          : ground + editor_state.water_lake_depth;
                        bool rim_none = editor_state.water_lake_to_rim && level <= ground + 0.05f;
                        if (rim_none) level = ground + editor_state.water_lake_depth;   // not a hollow: a pond on the slope
                        bool spilled = false;
                        schizo::scene::WaterRun run;
                        run.lakes.push_back(schizo::scene::lake_at(*tc, at.x, at.y, level, &spilled, 400000));
                        if (run.lakes.back().cells < 8) {
                            editor_state.set_status("No room for a lake there: the water would run off");
                        } else {
                            const std::string name = "Lake " + std::to_string(++editor_state.terrain_river_count);
                            const uint32_t made = MakeWaterFromRun(editor_state, scene, tid, std::move(run), name, false,
                                                                   width, depth, "Fill a lake");
                            // The Level slider moves the lake just made.
                            editor_state.water_lake_entity = 0;
                            if (auto pe = FindEntityById(scene, made))
                                for (const auto& ch : pe->GetChildren())
                                    if (ch && ch->GetComponent<schizo::scene::WaterComponent>()) { editor_state.water_lake_entity = ch->GetId(); break; }
                            editor_state.water_lake_terrain = tid;
                            editor_state.water_lake_seed    = at;
                            editor_state.water_lake_level   = level;
                            char msg[160];
                            std::snprintf(msg, sizeof msg, "%s: %.1f m deep%s", name.c_str(), level - ground,
                                          rim_none ? " (no hollow here: a pond at the set depth)"
                                                   : spilled ? " (reaches the edge)" : "");
                            editor_state.set_status(msg);
                        }
                    } else if (mode == 2 && clicked) {
                        // The old way: the water finds its own path downhill.
                        schizo::scene::HydrologySettings hs;
                        hs.has_sea = tc->IsWaterEnabled();
                        hs.sea_level = tc->GetWaterLevel();
                        schizo::scene::WaterRun run = schizo::scene::trace_water(*tc, at.x, at.y, hs);
                        const std::string name = "River " + std::to_string(++editor_state.terrain_river_count);
                        char msg[200];
                        std::snprintf(msg, sizeof msg, "%s: %d points, %d lake%s, %s", name.c_str(),
                                      static_cast<int>(run.river.size()), static_cast<int>(run.lakes.size()),
                                      run.lakes.size() == 1 ? "" : "s",
                                      run.reached_sea ? "reaches the sea" : run.reached_edge ? "runs off the edge" : "ends in a lake");
                        MakeWaterFromRun(editor_state, scene, tid, std::move(run), name, carve, width, depth,
                                         "Let water out on the terrain");
                        editor_state.set_status(msg);
                    }
                    // The Level slider let go: the move becomes one undo step.
                    if (editor_state.water_lake_level_commit) {
                        editor_state.water_lake_level_commit = false;
                        const float from = editor_state.water_lake_level_before, to = editor_state.water_lake_level;
                        const uint32_t lid = editor_state.water_lake_entity;
                        const glm::vec2 seed = editor_state.water_lake_seed;
                        if (lid && from != to) {
                            auto set_level = [scene, tid, lid, seed, &editor_state](float lv) {
                                auto te = FindEntityById(scene, tid);
                                auto t2 = te ? te->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                                auto we = FindEntityById(scene, lid);
                                if (!t2 || !we) return;
                                const auto lk = schizo::scene::lake_at(*t2, seed.x, seed.y, lv, nullptr, 400000);
                                if (ApplyLakeShape(*we, *t2, te->GetTransform()->GetWorldPosition(), lk)) {
                                    if (editor_state.water_lake_entity == lid) editor_state.water_lake_level = lv;
                                    editor_state.editor_scene->MarkModified();
                                }
                            };
                            editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                                [set_level, to] { set_level(to); }, [set_level, from] { set_level(from); }, "Change the lake's level"));
                            editor_state.editor_scene->MarkModified();
                        }
                    }
                    wdl->PopClipRect();
                }
            }

            // ---- A selected terrain's stamps and splines: handles to drag (0.9.24) ----
            bool stack_took_click = false;
            if (!viewport_playing && scene && image_drawn && editor_state.selected_entity_id != 0 && !tool_ui_hot &&
                editor_state.stack_handles && terrain_tool == TerrainTool::None) {
                auto tsel = scene->GetEntityById(editor_state.selected_entity_id);
                auto stc  = tsel ? tsel->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                if (stc && stc->HasStack()) {
                    const glm::vec3 tb = tsel->GetTransform()->GetWorldPosition();
                    glm::mat4 pj = editor_state.viewport_camera.GetProjectionMatrix(viewport_size.x / std::max(viewport_size.y, 1.0f));
                    pj[1][1] *= -1.0f;
                    const glm::mat4 vp = pj * editor_state.viewport_camera.GetViewMatrix();
                    auto ground_at = [&](float lx, float lz) { return stc->SampleHeightLocal(lx, lz); };   // metres
                    auto to_screen = [&](float lx, float lz, ImVec2& out) {
                        const glm::vec4 c = vp * glm::vec4(tb + glm::vec3(lx, ground_at(lx, lz) + 0.3f, lz), 1.0f);
                        if (c.w <= 0.05f) return false;
                        const glm::vec3 nd = glm::vec3(c) / c.w;
                        out = ImVec2(image_min.x + (nd.x * 0.5f + 0.5f) * viewport_size.x,
                                     image_min.y + (nd.y * 0.5f + 0.5f) * viewport_size.y);
                        return true;
                    };
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    // Read through const access: the mutable accessors stamp the
                    // entity as changed, and this runs every frame it is selected.
                    // Every edit below is followed by MarkStackDirty(), which stamps it.
                    const schizo::scene::TerrainComponent& cstc = *stc;
                    auto& stamps  = const_cast<std::vector<schizo::scene::TerrainStamp>&>(cstc.Stamps());
                    auto& splines = const_cast<std::vector<schizo::scene::TerrainSpline>&>(cstc.Splines());
                    // Hover: the nearest handle under the mouse (kind 0 stamp, 1 spline point).
                    int hk = -1, hi = -1, hp = -1;
                    float best = 11.0f * 11.0f;
                    auto consider = [&](const ImVec2& sp, int k, int i, int q) {
                        const float dx = sp.x - io.MousePos.x, dy = sp.y - io.MousePos.y;
                        if (dx * dx + dy * dy < best) { best = dx * dx + dy * dy; hk = k; hi = i; hp = q; }
                    };
                    for (int i = 0; i < static_cast<int>(stamps.size()); ++i) {
                        const auto& st = stamps[static_cast<size_t>(i)];
                        const bool chosen = editor_state.stack_sel_stamp == i;
                        const float reach = st.radius;
                        const float a = st.rotation * 0.017453292f;
                        ImVec2 prev; bool had = false;
                        for (int k = 0; k <= 40; ++k) {   // its footprint
                            const float t = k / 40.0f * 6.2831853f;
                            const float u = std::cos(t) * reach * std::max(0.05f, st.stretch), v = std::sin(t) * reach;
                            const float lx = st.x + u * std::cos(a) - v * std::sin(a);
                            const float lz = st.z + u * std::sin(a) + v * std::cos(a);
                            ImVec2 sp;
                            const bool ok = to_screen(lx, lz, sp);
                            if (ok && had)
                                dl->AddLine(prev, sp, chosen ? schizo::editor::hud32(255, 210, 80, 220)
                                                             : schizo::editor::hud32(255, 160, 90, st.enabled ? 170 : 70), chosen ? 2.0f : 1.5f);
                            prev = sp; had = ok;
                        }
                        ImVec2 c;
                        if (to_screen(st.x, st.z, c)) {
                            dl->AddRectFilled(ImVec2(c.x - 6, c.y - 6), ImVec2(c.x + 6, c.y + 6), schizo::editor::hud32(0, 0, 0, 140));
                            dl->AddRectFilled(ImVec2(c.x - 4.5f, c.y - 4.5f), ImVec2(c.x + 4.5f, c.y + 4.5f),
                                              chosen ? schizo::editor::hud32(255, 210, 80, 255) : schizo::editor::hud32(255, 235, 215, 235));
                            consider(c, 0, i, -1);
                        }
                    }
                    for (int i = 0; i < static_cast<int>(splines.size()); ++i) {
                        const auto& sp = splines[static_cast<size_t>(i)];
                        const bool chosen = editor_state.stack_sel_spline == i;
                        const ImU32 col = sp.kind == schizo::scene::TerrainSpline::Road ? schizo::editor::hud32(230, 200, 140, sp.enabled ? 210 : 80)
                                                                                        : schizo::editor::hud32(150, 230, 140, sp.enabled ? 210 : 80);
                        for (size_t q = 0; q + 1 < sp.points.size(); ++q) {   // the path, in short steps over the ground
                            const glm::vec4 p0 = sp.points[q], p1 = sp.points[q + 1];
                            const int steps = 12;
                            ImVec2 prev; bool had = false;
                            for (int k = 0; k <= steps; ++k) {
                                const float t = k / static_cast<float>(steps);
                                ImVec2 s2;
                                const bool ok = to_screen(p0.x + (p1.x - p0.x) * t, p0.y + (p1.y - p0.y) * t, s2);
                                if (ok && had) dl->AddLine(prev, s2, col, chosen ? 3.0f : 2.0f);
                                prev = s2; had = ok;
                            }
                        }
                        for (size_t q = 0; q < sp.points.size(); ++q) {
                            ImVec2 c;
                            if (!to_screen(sp.points[q].x, sp.points[q].y, c)) continue;
                            const bool pt_chosen = chosen && editor_state.stack_sel_point == static_cast<int>(q);
                            dl->AddCircleFilled(c, 6.0f, schizo::editor::hud32(0, 0, 0, 140), 16);
                            dl->AddCircleFilled(c, 4.5f, pt_chosen ? schizo::editor::hud32(255, 210, 80, 255) : col, 16);
                            consider(c, 1, i, static_cast<int>(q));
                        }
                    }
                    const float mvx = io.MousePos.x - image_min.x, mvy = io.MousePos.y - image_min.y;
                    const bool in_view = mvx >= 0 && mvy >= 0 && mvx < viewport_size.x && mvy < viewport_size.y;
                    // Where the mouse ray meets the level of the handle when the drag began
                    // (not the ground, which moves with what is being dragged).
                    auto ray_at_level = [&](float level, glm::vec2& out) {
                        auto [ro, rd] = editor_state.viewport_camera.GetPickingRay(mvx, mvy, viewport_size.x, viewport_size.y);
                        if (std::abs(rd.y) < 1e-4f) return false;
                        const float t = (tb.y + level - ro.y) / rd.y;
                        if (t <= 0.0f) return false;
                        const glm::vec3 w = ro + rd * t - tb;
                        out = glm::vec2(w.x, w.z);
                        return true;
                    };
                    if (!editor_state.stack_dragging && hk >= 0 && in_view && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        stack_took_click = true;
                        if (hk == 1 && io.KeyAlt) {   // Alt+click: remove a spline point
                            auto bs = stamps; auto bp = splines;
                            auto& pts = splines[static_cast<size_t>(hi)].points;
                            if (pts.size() > 2) {
                                pts.erase(pts.begin() + hp);
                                stc->MarkStackDirty();
                                schizo::scene::rebuild_terrain_stack(*stc);
                                PushTerrainStackCommand(editor_state, scene, tsel->GetId(), std::move(bs), std::move(bp), "Remove a spline point");
                            }
                        } else {
                            editor_state.stack_dragging = true;
                            editor_state.stack_before_stamps = stamps;
                            editor_state.stack_before_splines = splines;
                            editor_state.stack_sel_stamp  = hk == 0 ? hi : -1;
                            editor_state.stack_sel_spline = hk == 1 ? hi : -1;
                            editor_state.stack_sel_point  = hp;
                            const glm::vec2 at = hk == 0 ? glm::vec2(stamps[static_cast<size_t>(hi)].x, stamps[static_cast<size_t>(hi)].z)
                                                         : glm::vec2(splines[static_cast<size_t>(hi)].points[static_cast<size_t>(hp)].x,
                                                                     splines[static_cast<size_t>(hi)].points[static_cast<size_t>(hp)].y);
                            editor_state.stack_drag_from = glm::vec2(at.x, ground_at(at.x, at.y));   // x, level
                        }
                    } else if (!editor_state.stack_dragging && hk < 0 && in_view && io.KeyCtrl &&
                               ImGui::IsMouseClicked(ImGuiMouseButton_Left) && editor_state.stack_sel_spline >= 0 &&
                               editor_state.stack_sel_spline < static_cast<int>(splines.size())) {
                        // Ctrl+click: a new point on the chosen spline, in its nearest gap.
                        auto& sp = splines[static_cast<size_t>(editor_state.stack_sel_spline)];
                        glm::vec2 at;
                        if (sp.points.size() >= 2 && ray_at_level(ground_at(sp.points[0].x, sp.points[0].y), at)) {
                            stack_took_click = true;
                            auto bs = stamps; auto bp = splines;
                            size_t seg = 0; float bd = 1e30f;
                            for (size_t q = 0; q + 1 < sp.points.size(); ++q) {
                                const glm::vec2 a(sp.points[q].x, sp.points[q].y), b(sp.points[q + 1].x, sp.points[q + 1].y);
                                const glm::vec2 ab = b - a;
                                const float t = std::clamp(glm::dot(at - a, ab) / std::max(glm::dot(ab, ab), 1e-6f), 0.0f, 1.0f);
                                const float d = glm::length(at - (a + ab * t));
                                if (d < bd) { bd = d; seg = q; }
                            }
                            // Past either end: extend the path instead.
                            const glm::vec2 f(sp.points.front().x, sp.points.front().y), l(sp.points.back().x, sp.points.back().y);
                            glm::vec4 np = (sp.points[seg] + sp.points[seg + 1]) * 0.5f;
                            np.x = at.x; np.y = at.y;
                            if (glm::length(at - l) < bd * 0.8f) { np = sp.points.back(); np.x = at.x; np.y = at.y; sp.points.push_back(np); }
                            else if (glm::length(at - f) < bd * 0.8f) { np = sp.points.front(); np.x = at.x; np.y = at.y; sp.points.insert(sp.points.begin(), np); }
                            else sp.points.insert(sp.points.begin() + static_cast<std::ptrdiff_t>(seg + 1), np);
                            stc->MarkStackDirty();
                            schizo::scene::rebuild_terrain_stack(*stc);
                            PushTerrainStackCommand(editor_state, scene, tsel->GetId(), std::move(bs), std::move(bp), "Add a spline point");
                        }
                    }
                    if (editor_state.stack_dragging) {
                        stack_took_click = true;
                        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                            glm::vec2 at;
                            if (in_view && ray_at_level(editor_state.stack_drag_from.y, at)) {
                                const int si = editor_state.stack_sel_stamp, li = editor_state.stack_sel_spline, pi = editor_state.stack_sel_point;
                                if (si >= 0 && si < static_cast<int>(stamps.size())) {
                                    stamps[static_cast<size_t>(si)].x = at.x;
                                    stamps[static_cast<size_t>(si)].z = at.y;
                                } else if (li >= 0 && li < static_cast<int>(splines.size()) && pi >= 0 &&
                                           pi < static_cast<int>(splines[static_cast<size_t>(li)].points.size())) {
                                    auto& pt = splines[static_cast<size_t>(li)].points[static_cast<size_t>(pi)];
                                    pt.x = at.x;
                                    pt.y = at.y;
                                }
                                stc->MarkStackDirty();
                                schizo::scene::rebuild_terrain_stack(*stc);
                                editor_state.editor_scene->MarkModified();
                            }
                        } else {
                            editor_state.stack_dragging = false;
                            PushTerrainStackCommand(editor_state, scene, tsel->GetId(), editor_state.stack_before_stamps,
                                                    editor_state.stack_before_splines,
                                                    editor_state.stack_sel_stamp >= 0 ? "Move a stamp" : "Move a spline point");
                        }
                    }
                    if (hk >= 0 && !editor_state.stack_dragging)
                        ImGui::SetTooltip(hk == 0 ? "%s: drag to move it" : "%s: drag the point; Alt+click removes it, Ctrl+click adds one",
                                          hk == 0 ? stamps[static_cast<size_t>(hi)].name.c_str() : splines[static_cast<size_t>(hi)].name.c_str());
                } else if (editor_state.stack_dragging) {
                    editor_state.stack_dragging = false;
                }
            }

            // ---- A selected river's path: handles to drag (0.9.22) ----
            bool river_took_click = false;
            if (!viewport_playing && scene && image_drawn && editor_state.selected_entity_id != 0 && !tool_ui_hot &&
                terrain_tool == TerrainTool::None) {
                auto rsel = scene->GetEntityById(editor_state.selected_entity_id);
                auto rwc  = rsel ? rsel->GetComponent<schizo::scene::WaterComponent>() : nullptr;
                if (rwc && rwc->IsRiver()) {
                    const glm::vec3 rbase = rsel->GetTransform()->GetWorldPosition();
                    const std::vector<glm::vec4>& rp = editor_state.river_dragging ? editor_state.river_path_before : rwc->GetPath();
                    glm::mat4 rpj = editor_state.viewport_camera.GetProjectionMatrix(viewport_size.x / std::max(viewport_size.y, 1.0f));
                    rpj[1][1] *= -1.0f;
                    const glm::mat4 rvp = rpj * editor_state.viewport_camera.GetViewMatrix();
                    auto rscreen = [&](const glm::vec4& q, ImVec2& out) {
                        const glm::vec4 c = rvp * glm::vec4(rbase + glm::vec3(q.x, q.z, q.y), 1.0f);
                        if (c.w <= 0.05f) return false;
                        const glm::vec3 nd = glm::vec3(c) / c.w;
                        out = ImVec2(image_min.x + (nd.x * 0.5f + 0.5f) * viewport_size.x,
                                     image_min.y + (nd.y * 0.5f + 0.5f) * viewport_size.y);
                        return true;
                    };
                    std::vector<float> along(rp.size(), 0.0f);
                    for (size_t i = 1; i < rp.size(); ++i)
                        along[i] = along[i - 1] + glm::length(glm::vec2(rp[i].x - rp[i - 1].x, rp[i].y - rp[i - 1].y));
                    const float spacing = along.back() / static_cast<float>(std::max<size_t>(1, rp.size() - 1));
                    const int   every   = std::max(1, static_cast<int>(std::lround(12.0f / std::max(spacing, 0.1f))));
                    const float reach   = every * spacing * 1.5f;   // how far along a drag pulls the path
                    auto is_handle = [&](size_t i) { return i % static_cast<size_t>(every) == 0 || i + 1 == rp.size(); };
                    ImDrawList* rdl = ImGui::GetWindowDrawList();
                    const std::vector<glm::vec4>& shown = rwc->GetPath();
                    ImVec2 prev; bool had = false;
                    for (const glm::vec4& q : shown) {
                        ImVec2 sp;
                        const bool ok = rscreen(q, sp);
                        if (ok && had) rdl->AddLine(prev, sp, schizo::editor::hud32(90, 190, 255, 200), 2.0f);
                        prev = sp; had = ok;
                    }
                    int hover = -1; float best = 10.0f * 10.0f;
                    for (size_t i = 0; i < shown.size(); ++i) {
                        if (!is_handle(i)) continue;
                        ImVec2 sp;
                        if (!rscreen(shown[i], sp)) continue;
                        const float dx = sp.x - io.MousePos.x, dy = sp.y - io.MousePos.y;
                        if (dx * dx + dy * dy < best) { best = dx * dx + dy * dy; hover = static_cast<int>(i); }
                        const bool chosen = static_cast<int>(i) == editor_state.river_edit_point;
                        rdl->AddCircleFilled(sp, 6.0f, schizo::editor::hud32(0, 0, 0, 140), 16);
                        rdl->AddCircleFilled(sp, 4.5f, chosen ? schizo::editor::hud32(255, 210, 80, 255)
                                                               : schizo::editor::hud32(235, 245, 255, 235), 16);
                    }
                    const float mvx = io.MousePos.x - image_min.x, mvy = io.MousePos.y - image_min.y;
                    const bool in_view = mvx >= 0 && mvy >= 0 && mvx < viewport_size.x && mvy < viewport_size.y;
                    // Shift+click the ground (W4.2): the river goes on to there from
                    // its nearer end; near water, that end joins it (Ctrl: as clicked).
                    if (!editor_state.river_dragging && hover < 0 && in_view && io.KeyShift &&
                        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        river_took_click = true;
                        std::shared_ptr<schizo::scene::Entity> xte;
                        for (const auto& te : scene->EntitiesWithAny<schizo::scene::TerrainComponent>())
                            if (te && te->IsActiveInHierarchy()) { xte = te; break; }
                        auto xtc = xte ? xte->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                        if (xtc) {
                            const glm::vec3 tb = xte->GetTransform()->GetWorldPosition();
                            const float half = xtc->GetSize() * 0.5f, step = std::max(0.2f, xtc->CellSize() * 0.5f);
                            auto [ro, rd] = editor_state.viewport_camera.GetPickingRay(mvx, mvy, viewport_size.x, viewport_size.y);
                            bool hit = false;
                            glm::vec3 target(0.0f);
                            for (float t = 0.0f; t < xtc->GetSize() * 4.0f + 200.0f && !hit; t += step) {
                                const glm::vec3 lp = ro + rd * t - tb;
                                if (lp.x < -half || lp.x > half || lp.z < -half || lp.z > half) continue;
                                if (lp.y <= xtc->SampleHeightLocal(lp.x, lp.z)) { hit = true; target = ro + rd * t; }
                            }
                            if (hit) {
                                namespace swn = schizo::scene::water;
                                const std::vector<glm::vec4> before = rwc->GetPath();
                                glm::vec2 to(target.x - rbase.x, target.z - rbase.z);
                                const bool at_start = glm::length(to - glm::vec2(before.front().x, before.front().y)) <
                                                      glm::length(to - glm::vec2(before.back().x, before.back().y));
                                const float nan = std::numeric_limits<float>::quiet_NaN();
                                float snap_lv = nan;
                                std::string snap_nm;
                                if (!io.KeyCtrl) {
                                    const SnapWater sw = CollectSnapWater(scene, rsel->GetId());
                                    const float wdt = (at_start ? before.front().w : before.back().w) * 2.0f;
                                    const auto sh = swn::snap_to_water(sw.set, sw.rivers, glm::vec2(target.x, target.z), 3.0f,
                                                                       std::min(2.5f, 0.5f + wdt * 0.5f), step);
                                    if (sh.hit) {
                                        to = glm::vec2(sh.point.x - rbase.x, sh.point.y - rbase.z);
                                        snap_lv = sh.level - rbase.y;
                                        snap_nm = sw.name(sh);
                                    }
                                }
                                const float depth = editor_state.terrain_river_depth;
                                auto ground = [&](const glm::vec2& q) {
                                    const float lx = q.x + rbase.x - tb.x, lz = q.y + rbase.z - tb.z;
                                    if (lx < -half || lz < -half || lx > half || lz > half) return nan;
                                    return xtc->SampleHeightLocal(lx, lz) + tb.y - rbase.y;
                                };
                                std::vector<glm::vec4> np = swn::extend_river(before, to, at_start, std::max(spacing, 0.5f), ground,
                                                                              0.3f * depth);
                                if (!snap_nm.empty()) swn::match_river_ends(np, at_start ? snap_lv : nan, at_start ? nan : snap_lv);
                                const size_t added = np.size() - before.size();
                                const std::vector<float> h_before = editor_state.river_carve_on_edit ? xtc->Heights() : std::vector<float>{};
                                if (editor_state.river_carve_on_edit && added > 0) {
                                    std::vector<glm::vec4> cut;
                                    const size_t a0 = at_start ? 0 : before.size(), a1 = at_start ? added : np.size();
                                    for (size_t i = a0; i < a1; ++i)
                                        cut.push_back(glm::vec4(rbase.x + np[i].x - tb.x, rbase.z + np[i].y - tb.z,
                                                                rbase.y + np[i].z - tb.y, np[i].w));
                                    schizo::scene::carve_path(*xtc, cut, 0.7f * depth, 0.3f * depth,
                                                              schizo::scene::river_bed_from_int(rwc->GetRiverBed()));
                                }
                                const std::vector<float> h_after = h_before.empty() ? std::vector<float>{} : xtc->Heights();
                                rwc->SetPath(np);
                                const uint32_t rid = rsel->GetId(), tid = xte->GetId();
                                auto apply = [scene, rid, tid, &editor_state](const std::vector<glm::vec4>& path, const std::vector<float>& h) {
                                    if (auto e = FindEntityById(scene, rid))
                                        if (auto w = e->GetComponent<schizo::scene::WaterComponent>()) w->SetPath(path);
                                    if (!h.empty())
                                        if (auto e = FindEntityById(scene, tid))
                                            if (auto t = e->GetComponent<schizo::scene::TerrainComponent>(); t && t->Heights().size() == h.size()) {
                                                t->MutableHeights() = h;
                                                t->MarkAllDirty();
                                            }
                                    editor_state.editor_scene->MarkModified();
                                };
                                editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                                    [apply, np, h_after] { apply(np, h_after); }, [apply, before, h_before] { apply(before, h_before); },
                                    "Extend a river"));
                                editor_state.editor_scene->MarkModified();
                                editor_state.set_status(std::string("The river goes on from its ") + (at_start ? "start" : "end") +
                                                        (snap_nm.empty() ? std::string() : (at_start ? ", out of " : ", into ") + snap_nm));
                                spdlog::info("[water] extended by {} points{}{}", added, snap_nm.empty() ? "" : " into ", snap_nm);
                            }
                        }
                    }
                    if (!editor_state.river_dragging && hover >= 0 && in_view && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                        editor_state.river_dragging   = true;
                        editor_state.river_edit_point = hover;
                        editor_state.river_path_before = rwc->GetPath();
                        editor_state.river_drag_from  = glm::vec2(rp[static_cast<size_t>(hover)].x, rp[static_cast<size_t>(hover)].y);
                        editor_state.river_drag_terrain = 0;
                        editor_state.river_heights_before.clear();
                        for (const auto& te : scene->EntitiesWithAny<schizo::scene::TerrainComponent>())
                            if (te && te->IsActiveInHierarchy()) {
                                editor_state.river_drag_terrain = te->GetId();
                                if (editor_state.river_carve_on_edit)
                                    editor_state.river_heights_before = te->GetComponent<schizo::scene::TerrainComponent>()->Heights();
                                break;
                            }
                    }
                    if (editor_state.river_dragging) {
                        river_took_click = true;
                        auto rte = editor_state.river_drag_terrain ? scene->GetEntityById(editor_state.river_drag_terrain) : nullptr;
                        auto rtc = rte ? rte->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                        const glm::vec3 tbase = rte ? rte->GetTransform()->GetWorldPosition() : glm::vec3(0.0f);
                        const std::vector<glm::vec4>& before = editor_state.river_path_before;
                        const size_t ci = static_cast<size_t>(std::clamp(editor_state.river_edit_point, 0, static_cast<int>(before.size()) - 1));
                        auto weight = [&](size_t i) {
                            const float d = std::abs(along[i] - along[ci]) / std::max(reach, 0.1f);
                            return d >= 1.0f ? 0.0f : (1.0f - d * d) * (1.0f - d * d);
                        };
                        if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && in_view) {
                            glm::vec3 target;
                            bool hit = false;
                            auto [ro, rd] = editor_state.viewport_camera.GetPickingRay(mvx, mvy, viewport_size.x, viewport_size.y);
                            if (rtc) {   // onto the ground
                                const float half = rtc->GetSize() * 0.5f, step = std::max(0.2f, rtc->CellSize() * 0.5f);
                                for (float t = 0.0f; t < rtc->GetSize() * 4.0f + 200.0f && !hit; t += step) {
                                    const glm::vec3 lp = ro + rd * t - tbase;
                                    if (lp.x < -half || lp.x > half || lp.z < -half || lp.z > half) continue;
                                    if (lp.y <= rtc->SampleHeightLocal(lp.x, lp.z)) { hit = true; target = ro + rd * t; }
                                }
                            } else if (std::abs(rd.y) > 1e-4f) {   // onto the water's own level
                                const float t = (rbase.y + before[ci].z - ro.y) / rd.y;
                                if (t > 0.0f) { hit = true; target = ro + rd * t; }
                            }
                            // An end dragged near water joins it (W4.1); Ctrl: as dragged.
                            editor_state.river_drag_snap_level = std::numeric_limits<float>::quiet_NaN();
                            editor_state.river_drag_snap_name.clear();
                            editor_state.river_drag_snap_still = editor_state.river_drag_snap_river = -1;
                            const bool end_handle = ci == 0 || ci + 1 == before.size();
                            if (hit && end_handle && !io.KeyCtrl) {
                                const SnapWater sw = CollectSnapWater(scene, rsel->GetId());
                                const float wdt = before[ci].w * 2.0f;
                                const auto sh = schizo::scene::water::snap_to_water(
                                    sw.set, sw.rivers, glm::vec2(target.x, target.z), 3.0f,
                                    std::min(2.5f, 0.5f + wdt * 0.5f), rtc ? std::max(0.2f, rtc->CellSize() * 0.5f) : 0.25f);
                                if (sh.hit) {
                                    target.x = sh.point.x;
                                    target.z = sh.point.y;
                                    editor_state.river_drag_snap_level = sh.level;
                                    editor_state.river_drag_snap_name  = sw.name(sh);
                                    editor_state.river_drag_snap_still = sh.still;
                                    editor_state.river_drag_snap_river = sh.river;
                                    ImVec2 sp;
                                    if (rscreen(glm::vec4(target.x - rbase.x, target.z - rbase.z, sh.level - rbase.y, 0.0f), sp)) {
                                        rdl->AddCircle(sp, 9.0f, schizo::editor::hud32(150, 235, 255, 255), 20, 2.0f);
                                        ImGui::SetTooltip("%s %s  (Ctrl: as dragged)", ci == 0 ? "from" : "joins",
                                                          editor_state.river_drag_snap_name.c_str());
                                    }
                                }
                            }
                            if (hit) {
                                const glm::vec2 delta = glm::vec2(target.x - rbase.x, target.z - rbase.z) - editor_state.river_drag_from;
                                std::vector<glm::vec4> np = before;
                                for (size_t i = 0; i < np.size(); ++i) {
                                    const float w = weight(i);
                                    np[i].x += delta.x * w;
                                    np[i].y += delta.y * w;
                                }
                                rwc->SetPath(std::move(np));
                                editor_state.editor_scene->MarkModified();
                            }
                        } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                            // Released: the level follows the ground it moved onto
                            // (never rising downstream), and the bed is cut there.
                            editor_state.river_dragging = false;
                            std::vector<glm::vec4> np = rwc->GetPath();
                            const float depth = editor_state.terrain_river_depth;
                            std::vector<glm::vec4> cut;
                            std::vector<float> ground(np.size(), std::numeric_limits<float>::quiet_NaN()), moved(np.size(), 0.0f);
                            for (size_t i = 0; i < np.size() && i < before.size(); ++i) {
                                moved[i] = weight(i);
                                if (!rtc) continue;
                                const glm::vec3 wp = rbase + glm::vec3(np[i].x, np[i].z, np[i].y);
                                ground[i] = rtc->SampleHeightLocal(wp.x - tbase.x, wp.z - tbase.z) + tbase.y - rbase.y;
                            }
                            // An end let go in water meets it at its level (W4.1); the
                            // points in that water are not sunk to its floor.
                            const float nan = std::numeric_limits<float>::quiet_NaN();
                            float sl = nan, el = nan;
                            schizo::scene::water::InWater in_s, in_e;
                            if (!std::isnan(editor_state.river_drag_snap_level)) {
                                const SnapWater sw = CollectSnapWater(scene, rsel->GetId());
                                auto in = InSnapWater(sw, editor_state.river_drag_snap_still, editor_state.river_drag_snap_river,
                                                      glm::vec2(rbase.x, rbase.z));
                                const float lv = editor_state.river_drag_snap_level - rbase.y;
                                if (ci == 0) { sl = lv; in_s = in; } else { el = lv; in_e = in; }
                                editor_state.set_status(std::string(ci == 0 ? "The river now comes out of " : "The river now joins ") +
                                                        editor_state.river_drag_snap_name);
                                editor_state.river_drag_snap_level = nan;
                            }
                            schizo::scene::water::settle_river_levels(np, ground, moved, 0.3f * depth, sl, in_s, el, in_e);
                            for (size_t i = 0; i < np.size() && i < before.size(); ++i)
                                if (weight(i) > 0.0f)
                                    cut.push_back(glm::vec4(rbase.x + np[i].x - tbase.x, rbase.z + np[i].y - tbase.z,
                                                            rbase.y + np[i].z - tbase.y, np[i].w));
                            rwc->SetPath(np);
                            if (rtc && editor_state.river_carve_on_edit && !editor_state.river_heights_before.empty())
                                schizo::scene::carve_path(*rtc, cut, 0.7f * depth, 0.3f * depth,
                                                          schizo::scene::river_bed_from_int(rwc->GetRiverBed()));
                            const uint32_t rid = rsel->GetId(), tid = editor_state.river_drag_terrain;
                            const std::vector<float> h_before = editor_state.river_heights_before;
                            const std::vector<float> h_after  = rtc && !h_before.empty() ? rtc->Heights() : std::vector<float>{};
                            auto apply = [scene, rid, tid, &editor_state](const std::vector<glm::vec4>& path, const std::vector<float>& h) {
                                if (auto e = FindEntityById(scene, rid))
                                    if (auto w = e->GetComponent<schizo::scene::WaterComponent>()) w->SetPath(path);
                                if (!h.empty())
                                    if (auto e = FindEntityById(scene, tid))
                                        if (auto t = e->GetComponent<schizo::scene::TerrainComponent>(); t && t->Heights().size() == h.size()) {
                                            t->MutableHeights() = h;
                                            t->MarkAllDirty();
                                        }
                                editor_state.editor_scene->MarkModified();
                            };
                            editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                                [apply, np, h_after] { apply(np, h_after); },
                                [apply, before, h_before] { apply(before, h_before); },
                                "Move a river"));
                            editor_state.river_heights_before.clear();
                            editor_state.river_heights_before.shrink_to_fit();
                            editor_state.editor_scene->MarkModified();
                        }
                    }
                    if (hover >= 0 && !editor_state.river_dragging)
                        ImGui::SetTooltip("Drag to move the river here%s\nShift+click the ground: the river goes on to there",
                                          editor_state.river_carve_on_edit ? " (its bed is cut on release)" : "");
                }
            }

            // Handle entity selection through picking and gizmo interaction
            // (not with a terrain's tool in hand: the click is for the ground).
            if (!viewport_playing &&
                terrain_tool == TerrainTool::None && !river_took_click && !stack_took_click && !tool_ui_hot &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Left) && scene && image_drawn) {
                ImVec2 mouse_pos = io.MousePos;
                // Use the image's actual rect (captured immediately after
                // ImGui::Image), not GetCursorScreenPos, which points BELOW
                // the image and made all picking math off by image height.
                float viewport_x = mouse_pos.x - image_min.x;
                float viewport_y = mouse_pos.y - image_min.y;

                // Clamp to viewport bounds
                viewport_x = std::max(0.0f, std::min(viewport_x, viewport_size.x));
                viewport_y = std::max(0.0f, std::min(viewport_y, viewport_size.y));

                if (viewport_x >= 0 && viewport_y >= 0 && viewport_x < viewport_size.x && viewport_y < viewport_size.y) {
                    // Get picking ray
                    auto [ray_origin, ray_direction] = editor_state.viewport_camera.GetPickingRay(
                        viewport_x, viewport_y, viewport_size.x, viewport_size.y
                    );

                    // First check if gizmo is visible and try to hit an axis (only in edit mode, not during play)
                    bool play_mode_check = editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying();
                    if (editor_state.show_gizmo && editor_state.selected_entity_id != 0 && !play_mode_check) {
                        auto selected_entity = scene->GetEntityById(editor_state.selected_entity_id);
                        if (selected_entity) {
                            auto selected_transform = selected_entity->GetTransform();
                            auto selected_pos = selected_transform->GetWorldPosition();
                            const float gizmo_render_scale = 3.5f;  // Matches rendering scale
                            const float gizmo_axis_length = 1.0f;   // Base axis length in mesh
                            const float gizmo_size = gizmo_render_scale * gizmo_axis_length;  // Actual visible size

                            // These must be the same axes that the overlay draws.
                            // Scale is local-axis based; translate/rotate are world based.
                            glm::vec3 x_axis(1.0f, 0.0f, 0.0f);
                            glm::vec3 y_axis(0.0f, 1.0f, 0.0f);
                            glm::vec3 z_axis(0.0f, 0.0f, 1.0f);
                            if (editor_state.transform_gizmo.GetMode() ==
                                schizo::editor::GizmoMode::Scale) {
                                const glm::quat rotation = selected_transform->GetWorldRotation();
                                x_axis = rotation * x_axis;
                                y_axis = rotation * y_axis;
                                z_axis = rotation * z_axis;
                            }

                            // Check intersection with X axis (red)
                            glm::vec3 x_start = selected_pos;
                            glm::vec3 x_end = selected_pos + x_axis * gizmo_size;
                            float x_dist = schizo::editor::ViewportCamera::RayLineDistanceSq(
                                ray_origin, ray_direction, x_start, x_end
                            );

                            // Check intersection with Y axis (green)
                            glm::vec3 y_start = selected_pos;
                            glm::vec3 y_end = selected_pos + y_axis * gizmo_size;
                            float y_dist = schizo::editor::ViewportCamera::RayLineDistanceSq(
                                ray_origin, ray_direction, y_start, y_end
                            );

                            // Check intersection with Z axis (blue)
                            glm::vec3 z_start = selected_pos;
                            glm::vec3 z_end = selected_pos + z_axis * gizmo_size;
                            float z_dist = schizo::editor::ViewportCamera::RayLineDistanceSq(
                                ray_origin, ray_direction, z_start, z_end
                            );

                            // Determine which axis was hit (closest)
                            // Select the closest axis within threshold
                            float hit_threshold = 2.0f;  // Generous hit zone
                            float min_dist = std::min({x_dist, y_dist, z_dist});

                            if (min_dist < hit_threshold) {
                                editor_state.gizmo_dragging = true;
                                editor_state.gizmo_drag_start = glm::vec2(mouse_pos.x, mouse_pos.y);
                                editor_state.gizmo_drag_offset = glm::vec3(0.0f);
                                // Remember where this drag started, for undo.
                                editor_state.gizmo_undo_entity = 0;
                                if (auto gsc = editor_state.editor_scene->GetScene()) {
                                    if (auto ge = FindEntityById(gsc, editor_state.selected_entity_id)) {
                                        if (auto* gt = ge->GetTransform()) {
                                            editor_state.gizmo_undo_entity   = editor_state.selected_entity_id;
                                            editor_state.gizmo_undo_position = gt->GetLocalPosition();
                                            editor_state.gizmo_undo_rotation = gt->GetLocalRotation();
                                            editor_state.gizmo_undo_scale    = gt->GetLocalScale();
                                            editor_state.gizmo_undo_moved    = editor_state.moved_by(gsc);
                                        }
                                    }
                                }

                                // Select the closest axis
                                if (x_dist == min_dist) {
                                    editor_state.gizmo_axis = 'x';
                                    spdlog::info("Gizmo X-axis grabbed (dist: {:.3f})", x_dist);
                                } else if (y_dist == min_dist) {
                                    editor_state.gizmo_axis = 'y';
                                    spdlog::info("Gizmo Y-axis grabbed (dist: {:.3f})", y_dist);
                                } else {
                                    editor_state.gizmo_axis = 'z';
                                    spdlog::info("Gizmo Z-axis grabbed (dist: {:.3f})", z_dist);
                                }
                            } else {
                                // No gizmo hit, select entity normally
                                // Shared with the viewport's drag-and-drop target, so a drop and a
                                // click at the same pixel always resolve to the same object.
                                auto picked = PickEntityAt(scene, editor_state.viewport_camera,
                                                           viewport_x, viewport_y,
                                                           viewport_size.x, viewport_size.y);
                                const uint32_t closest_entity_id = picked ? picked->GetId() : 0;

                                if (closest_entity_id != 0) {
                                    editor_state.selected_entity_id = closest_entity_id;
                                    spdlog::info("Entity selected via picking: ID {}", closest_entity_id);
                                    gws::diag::breadcrumb("viewport click -> selected entity " +
                                                          std::to_string(closest_entity_id));
                                }
                            }
                        }
                    } else {
                        // No gizmo visible or no selection, do normal entity picking
                        // Shared with the viewport's drag-and-drop target, so a drop and a
                        // click at the same pixel always resolve to the same object.
                        auto picked = PickEntityAt(scene, editor_state.viewport_camera,
                                                   viewport_x, viewport_y,
                                                   viewport_size.x, viewport_size.y);
                        const uint32_t closest_entity_id = picked ? picked->GetId() : 0;

                        if (closest_entity_id != 0) {
                            editor_state.selected_entity_id = closest_entity_id;
                            spdlog::info("Entity selected via picking: ID {}", closest_entity_id);
                                    gws::diag::breadcrumb("viewport click -> selected entity " +
                                                          std::to_string(closest_entity_id));
                        }
                    }
                }
            }

            // Handle gizmo dragging
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && editor_state.gizmo_dragging && scene) {
                ImVec2 current_mouse = io.MousePos;
                glm::vec2 current_mouse_glm(current_mouse.x, current_mouse.y);

                auto selected_entity = scene->GetEntityById(editor_state.selected_entity_id);
                if (selected_entity) {
                    auto selected_transform = selected_entity->GetTransform();

                    // Determine axis from gizmo_axis character
                    schizo::editor::GizmoAxis axis = schizo::editor::GizmoAxis::None;
                    if (editor_state.gizmo_axis == 'x') {
                        axis = schizo::editor::GizmoAxis::X;
                    } else if (editor_state.gizmo_axis == 'y') {
                        axis = schizo::editor::GizmoAxis::Y;
                    } else if (editor_state.gizmo_axis == 'z') {
                        axis = schizo::editor::GizmoAxis::Z;
                    }

                    // Begin drag on first frame
                    if (!editor_state.transform_gizmo.IsDragging()) {
                        const glm::vec3 selected_world_position =
                            selected_transform->GetWorldPosition();
                        glm::vec3 positive_world_axis(1.0f, 0.0f, 0.0f);
                        if (axis == schizo::editor::GizmoAxis::Y)
                            positive_world_axis = glm::vec3(0.0f, 1.0f, 0.0f);
                        else if (axis == schizo::editor::GizmoAxis::Z)
                            positive_world_axis = glm::vec3(0.0f, 0.0f, 1.0f);

                        if (editor_state.transform_gizmo.GetMode() ==
                            schizo::editor::GizmoMode::Scale) {
                            positive_world_axis =
                                selected_transform->GetWorldRotation() * positive_world_axis;
                        }

                        auto project_to_viewport = [&](const glm::vec3& world) {
                            glm::mat4 projection = proj_matrix;
                            projection[1][1] *= -1.0f;
                            glm::vec4 clip = projection * view_matrix * glm::vec4(world, 1.0f);
                            if (std::abs(clip.w) < 0.0001f) return glm::vec2(0.0f);
                            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
                            return glm::vec2((ndc.x * 0.5f + 0.5f) * viewport_size.x,
                                             (ndc.y * 0.5f + 0.5f) * viewport_size.y);
                        };
                        const glm::vec2 positive_axis_on_screen =
                            project_to_viewport(selected_world_position +
                                                positive_world_axis * 3.5f) -
                            project_to_viewport(selected_world_position);

                        editor_state.transform_gizmo.BeginDrag(
                            axis, editor_state.gizmo_drag_start, positive_axis_on_screen);
                        editor_state.gizmo_drag_origin =
                            selected_transform->GetWorldPosition();
                    }

                    // Get mode-specific updates
                    auto gmode = editor_state.transform_gizmo.GetMode();
                    if (gmode == schizo::editor::GizmoMode::Translate) {
                        // Translate gizmo axes are world-aligned, so update a
                        // world position even when the entity has a parent.
                        glm::vec3 current_pos = selected_transform->GetWorldPosition();
                        glm::vec3 new_pos = editor_state.transform_gizmo.UpdateDrag(current_mouse_glm, current_pos);

                        // Snapping (4.7). Ctrl enables it for this drag even
                        // when the toggle is off -- holding a key beats a mode
                        // you can forget you are in.
                        const bool snap_now =
                            editor_state.snap.enabled || ImGui::GetIO().KeyCtrl;
                        if (snap_now) {
                            const float step = editor_state.snap.translate;
                            new_pos = editor_state.snap.relative
                                ? schizo::editor::snap_position_relative(
                                      new_pos, editor_state.gizmo_drag_origin, step)
                                : schizo::editor::snap_position(new_pos, step);
                        }
                        selected_transform->SetWorldPosition(new_pos);
                    } else if (gmode == schizo::editor::GizmoMode::Rotate) {
                        // Mouse delta along its dominant axis drives a
                        // rotation around the selected gizmo axis. ~0.5°/pixel.
                        glm::vec2 delta = current_mouse_glm - editor_state.gizmo_drag_start;
                        editor_state.gizmo_drag_start = current_mouse_glm;
                        float scalar = (editor_state.gizmo_axis == 'y') ? -delta.y : delta.x;
                        float angle  = glm::radians(scalar * 0.5f);
                        glm::vec3 axis(0.0f);
                        if (editor_state.gizmo_axis == 'x') axis = glm::vec3(1, 0, 0);
                        if (editor_state.gizmo_axis == 'y') axis = glm::vec3(0, 1, 0);
                        if (editor_state.gizmo_axis == 'z') axis = glm::vec3(0, 0, 1);
                        if (axis != glm::vec3(0.0f) && std::abs(angle) > 1e-6f) {
                            glm::quat q = glm::angleAxis(angle, axis);
                            glm::quat out = q * selected_transform->GetWorldRotation();
                            if (editor_state.snap.enabled || ImGui::GetIO().KeyCtrl)
                                out = schizo::editor::snap_rotation(
                                    out, editor_state.snap.rotate_deg);
                            selected_transform->SetWorldRotation(out);
                        }
                    } else if (gmode == schizo::editor::GizmoMode::Scale) {
                        glm::vec3 current_scale = selected_transform->GetLocalScale();
                        glm::vec3 new_scale = editor_state.transform_gizmo.UpdateDrag(current_mouse_glm, current_scale);
                        if (editor_state.snap.enabled || ImGui::GetIO().KeyCtrl)
                            new_scale = schizo::editor::snap_scale(
                                new_scale, editor_state.snap.scale);
                        // Ensure scale doesn't go below minimum
                        new_scale = glm::max(new_scale, glm::vec3(0.01f));
                        selected_transform->SetLocalScale(new_scale);
                    }

                    editor_state.editor_scene->MarkModified();
                }
            } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                FinishGizmoDrag(editor_state);
            }

            // ---- Viewport navigation (0.9.26) ----------------------------------
            // Every move is in metres and scales with how far away the ground
            // under the cursor is, so the same gesture is fine on a table and
            // across a 2 km map. Keys (WASD/arrows, Q/E) are handled with the
            // other keys further down; F frames the selection.
            //   Middle drag        look around
            //   Alt + middle drag  orbit round the point under the cursor
            //   Right drag         grab the ground and drag it
            //   Scroll             move toward / away from the point under the cursor
            //   Right + scroll     change the fly speed
            const bool nav_locked = (editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying()) ||
                                    editor_state.gizmo_dragging;
            auto& vcam = editor_state.viewport_camera;
            // The ray under the cursor and the distance to what it meets (ground
            // or a fallback guessed from the camera's height).
            auto cursor_probe = [&](glm::vec3& ro, glm::vec3& rd) -> float {
                const float vx = std::clamp(io.MousePos.x - image_min.x, 0.0f, std::max(1.0f, viewport_size.x - 1.0f));
                const float vy = std::clamp(io.MousePos.y - image_min.y, 0.0f, std::max(1.0f, viewport_size.y - 1.0f));
                auto [o, d] = vcam.GetPickingRay(vx, vy, viewport_size.x, viewport_size.y);
                ro = o; rd = d;
                const float t = NavGroundHit(scene, ro, rd, vcam.GetViewDistance());
                if (t > 0.0f) return t;
                return std::clamp(NavAltitude(scene, ro) * 2.0f, 10.0f, 600.0f);
            };

            if (!nav_locked && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
                editor_state.nav_orbiting = io.KeyAlt;
                if (io.KeyAlt) {
                    glm::vec3 ro, rd;
                    const float t = cursor_probe(ro, rd);
                    editor_state.nav_pivot = ro + rd * t;
                }
                editor_state.last_mouse_pos = glm::vec2(io.MousePos.x, io.MousePos.y);
            }
            if (ImGui::IsMouseDown(ImGuiMouseButton_Middle) && !nav_locked) {
                const glm::vec2 cur(io.MousePos.x, io.MousePos.y);
                if (editor_state.viewport_camera_rotating) {
                    const glm::vec2 d = cur - editor_state.last_mouse_pos;
                    if (editor_state.nav_orbiting) vcam.Orbit(editor_state.nav_pivot, d.x, -d.y);
                    else                           vcam.Rotate(d.x, -d.y);
                }
                editor_state.viewport_camera_rotating = true;
                editor_state.last_mouse_pos = cur;
            } else {
                editor_state.viewport_camera_rotating = false;
                editor_state.nav_orbiting = false;
            }

            // Right drag: the point grabbed stays under the cursor.
            if (!nav_locked && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                glm::vec3 ro, rd;
                editor_state.nav_pan_dist = std::min(1500.0f, cursor_probe(ro, rd));
                editor_state.nav_panning = true;
            }
            if (ImGui::IsMouseDown(ImGuiMouseButton_Right) && editor_state.nav_panning && !nav_locked) {
                const float dx = io.MousePos.x - io.MousePosPrev.x;
                const float dy = io.MousePos.y - io.MousePosPrev.y;
                if (dx != 0.0f || dy != 0.0f)
                    vcam.PanPixels(dx, dy, viewport_size.y, editor_state.nav_pan_dist);
            } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
                editor_state.nav_panning = false;
            }

            if (io.MouseWheel != 0.0f && !nav_locked) {
                if (ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
                    vcam.SetFlySpeed(vcam.GetFlySpeed() * std::pow(1.25f, io.MouseWheel));
                    editor_state.nav_speed_note = 1.5f;
                } else {
                    // A fifth of the way to the point per notch: quick from far
                    // away, careful up close, and never through the ground.
                    glm::vec3 ro, rd;
                    const float dist = cursor_probe(ro, rd);
                    const float notches = std::clamp(io.MouseWheel, -4.0f, 4.0f) * (io.KeyShift ? 2.5f : 1.0f);
                    float step = dist * 0.2f * notches;
                    if (step > 0.0f) step = std::min(step, std::max(0.0f, dist - 0.3f));
                    // Out no further than the view reaches.
                    else step = std::max(step, -std::max(0.0f, vcam.GetReach() - dist));
                    vcam.Translate(rd * step);
                }
            }
            if (editor_state.nav_speed_note > 0.0f) {
                char note[64];
                std::snprintf(note, sizeof note, "Fly speed %.1f m/s", vcam.GetFlySpeed());
                const ImVec2 ts = ImGui::CalcTextSize(note);
                const ImVec2 at(image_min.x + (viewport_size.x - ts.x) * 0.5f, image_min.y + viewport_size.y - ts.y - 24.0f);
                ImDrawList* ndl = ImGui::GetWindowDrawList();
                ndl->AddRectFilled(ImVec2(at.x - 8, at.y - 4), ImVec2(at.x + ts.x + 8, at.y + ts.y + 4), IM_COL32(10, 12, 16, 200), 4.0f);
                ndl->AddText(at, IM_COL32(240, 240, 240, 255), note);
            }

            // Gizmo drag handling

            // DROP TARGET - the viewport applies an asset to the object UNDER
            // THE CURSOR, not to the current selection. A drag is aimed with the
            // mouse; applying it to whatever happened to be selected is the one
            // behaviour that guarantees the wrong object gets the texture.
            //
            // Missing everything is a legitimate outcome: dropping an .hdr on
            // empty sky sets the scene sky, which is exactly right.
            if (ImGui::BeginDragDropTarget()) {
                if (const std::string dropped = accept_any_asset_payload(); !dropped.empty() && scene) {
                    // image_min, not GetCursorScreenPos -- the same anchor the
                    // click path uses. GetCursorScreenPos points BELOW the image
                    // and once made every pick off by the image height.
                    const ImVec2 m = ImGui::GetMousePos();
                    apply_asset_drop(editor_state,
                                     PickEntityAt(scene, editor_state.viewport_camera,
                                                  m.x - image_min.x, m.y - image_min.y,
                                                  viewport_size.x, viewport_size.y),
                                     dropped);
                }
                ImGui::EndDragDropTarget();
            }
        }
        ImGui::End();
    }
}

// ============================================================================
// Scene Playback Controls
// ============================================================================

void ShowPlaybackControls(EditorState& editor_state) {
    if (!editor_state.show_playback_controls) return;

    // Playback controls in toolbar style
    ImGui::SetNextWindowPos(ImVec2(10, 40), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(400, 80), ImGuiCond_FirstUseEver);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
    ImGui::Begin("Scene Playback", &editor_state.show_playback_controls, flags);  // docked window = child; End() must always run
    {
        ImGui::TextUnformatted("Scene Playback Controls:");
        ImGui::Separator();

        auto scene = editor_state.editor_scene->GetScene();
        bool can_play = scene && !editor_state.scene_playback_manager->IsPlaying();

        // Play button
        ImGui::BeginDisabled(!can_play);
        if (ImGui::Button("Play (F5)##playback", ImVec2(80, 0))) {
            BeginPlayMode(editor_state, scene);
        }
        ImGui::EndDisabled();

        ImGui::SameLine();

        // Pause button
        ImGui::BeginDisabled(!editor_state.scene_playback_manager->IsPlaying());
        if (ImGui::Button("Pause##playback", ImVec2(80, 0))) {
            bool is_paused = editor_state.scene_playback_manager->IsPaused();
            editor_state.scene_playback_manager->SetPaused(!is_paused);
            spdlog::info(is_paused ? "Resumed playback" : "Paused playback");
        }
        ImGui::EndDisabled();

        ImGui::SameLine();

        // Stop button
        ImGui::BeginDisabled(!editor_state.scene_playback_manager->IsPlaying());
        if (ImGui::Button("Stop##playback", ImVec2(80, 0))) {
            EndPlayMode(editor_state, scene);
        }
        ImGui::EndDisabled();

        // Status display
        ImGui::Spacing();
        if (editor_state.scene_playback_manager->IsPlaying()) {
            ImGui::TextColored(ImVec4(0, 1, 0, 1), "Status: Playing");
        } else if (editor_state.scene_playback_manager->IsPaused()) {
            ImGui::TextColored(ImVec4(1, 1, 0, 1), "Status: Paused");
        } else {
            ImGui::TextColored(ImVec4(0.5f, 0.5f, 0.5f, 1), "Status: Stopped");
        }

        ImGui::End();
    }
}

// ============================================================================
// Performance Overlay (Master Plan Stage 14 — Pillar N: one profiler overlay)
// ============================================================================
//
// A single window surfacing every hot path the engine exposes, replacing the
// older Phase-6 CPU/GPU panels that read a now-superseded profiler:
//   N1 CPU    — canonical gws::profile::Profiler per-tag zones (the same ones
//               the spdlog frame report prints), sorted + colored by tag.
//   N2 GPU    — engine::vulkan::GPUProfiler per-pass timestamp timings.
//   N3 Memory — gws::memory per-tag live/peak + any registered allocators.
//   N4 Net    — engine::network::NetProfiler view (offline until a transport
//               is live in the session; lights up in Stage 7 integration).

// Fed by the networking layer when a session is live (Stage 7 integration);
// stays zero in a plain editor session, so the Net section reads "offline".
engine::network::NetProfiler g_editor_net_profiler;

static ImU32 PerfTagColor(const char* tag) {
    // Stable pastel hue derived from the tag so each subsystem keeps its color.
    uint32_t h = 2166136261u;
    for (const char* c = tag; *c; ++c) h = (h ^ static_cast<uint8_t>(*c)) * 16777619u;
    float r, g, b;
    ImGui::ColorConvertHSVtoRGB((h % 360) / 360.0f, 0.55f, 0.85f, r, g, b);
    return ImGui::GetColorU32(ImVec4(r, g, b, 1.0f));
}

static void PerfFmtBytes(char* buf, size_t n, uint64_t bytes) {
    const char* unit[] = {"B", "KB", "MB", "GB"};
    double v = static_cast<double>(bytes);
    int i = 0;
    while (v >= 1024.0 && i < 3) { v /= 1024.0; ++i; }
    std::snprintf(buf, n, "%.1f %s", v, unit[i]);
}

// Spawn a local multiplayer test session (Unreal-style "Play as N clients"):
// save the current scene to a shared file, become the host, and launch
// `n_clients` extra editor processes that auto-load that scene and join. All
// instances loading the same file keeps the scene-order NetIds aligned.
static void LaunchMultiplayerSession(EditorState& editor_state, int n_clients, uint16_t port) {
#ifdef _WIN32
    // Save the current scene to an ABSOLUTE path in the host's working directory
    // so every spawned client loads the exact same file (a relative path would
    // depend on each process's CWD and could silently miss / fall back to the
    // default scene — which is what made clients "load a different scene").
    char cwd[MAX_PATH] = {0};
    GetCurrentDirectoryA(MAX_PATH, cwd);
    const std::string shared_scene = std::string(cwd) + "\\__mp_session.scene";
    if (!editor_state.editor_scene->SaveCopy(shared_scene)) {
        editor_state.set_status("Not started: " + editor_state.editor_scene->SaveError());
        return;
    }
    spdlog::info("[net] launcher: shared scene saved to {}", shared_scene);

    if (!editor_state.net_session.active())
        editor_state.net_session.host(port);
    editor_state.show_network_window = true;

    char exe[MAX_PATH] = {0};
    if (GetModuleFileNameA(nullptr, exe, MAX_PATH) == 0) {
        spdlog::error("[net] launcher: GetModuleFileName failed");
        return;
    }
    for (int i = 0; i < n_clients; ++i) {
        // Quote both the exe and the scene path (both may contain spaces).
        // --net-game: spawned clients are game windows (viewport-only), not
        // full editor instances.
        std::string cmd = std::string("\"") + exe + "\" --net-join 127.0.0.1:" +
                          std::to_string(port) + " --scene \"" + shared_scene +
                          "\" --net-game";
        std::vector<char> mut(cmd.begin(), cmd.end());
        mut.push_back('\0');
        STARTUPINFOA si; ZeroMemory(&si, sizeof si); si.cb = sizeof si;
        PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof pi);
        // lpCurrentDirectory = the host's CWD, so children resolve relative
        // asset paths (../../assets/...) exactly like the host does.
        if (CreateProcessA(nullptr, mut.data(), nullptr, nullptr, FALSE, 0,
                           nullptr, cwd, &si, &pi)) {
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            spdlog::info("[net] launched client {} -> 127.0.0.1:{}", i + 1, port);
        } else {
            spdlog::error("[net] launcher: CreateProcess failed (err {})",
                          static_cast<unsigned long>(GetLastError()));
        }
    }
#else
    const std::filesystem::path shared_scene =
        std::filesystem::current_path() / "__mp_session.scene";
    if (!editor_state.editor_scene->SaveCopy(shared_scene.string())) {
        editor_state.set_status("Not started: " + editor_state.editor_scene->SaveError());
        return;
    }
    if (!editor_state.net_session.active()) editor_state.net_session.host(port);
    editor_state.show_network_window = true;

    const std::filesystem::path executable = schizo::editor::executable_dir() / "editor";
    const std::string endpoint = "127.0.0.1:" + std::to_string(port);
    for (int i = 0; i < n_clients; ++i) {
        const pid_t child = fork();
        if (child == 0) {
            execl(executable.c_str(), executable.c_str(), "--net-join", endpoint.c_str(),
                  "--scene", shared_scene.c_str(), "--net-game",
                  static_cast<char*>(nullptr));
            _exit(127);
        }
        if (child > 0)
            spdlog::info("[net] launched Linux client {} -> {}", i + 1, endpoint);
        else
            spdlog::error("[net] launcher: fork failed");
    }
#endif
}

// ── Multiplayer / Network panel (Stage 7) ──────────────────────────────────
// Host / Join / Disconnect + live session status. Docked window, so End() must
// run unconditionally (docked windows are child windows internally).
void ShowNetworkPanel(EditorState& editor_state) {
    if (!editor_state.show_network_window) return;
    ImGui::Begin("Multiplayer", &editor_state.show_network_window);
    {
        auto& net = editor_state.net_session;
        const auto& st = net.status();

        auto role_name = [](schizo::editor::NetRole r) {
            switch (r) {
                case schizo::editor::NetRole::Host:   return "Host (server)";
                case schizo::editor::NetRole::Client: return "Client";
                default:                              return "Offline";
            }
        };
        auto fmt_bytes = [](uint64_t b) {
            static char buf[32];
            const char* u[] = {"B", "KB", "MB", "GB"};
            double v = static_cast<double>(b); int i = 0;
            while (v >= 1024.0 && i < 3) { v /= 1024.0; ++i; }
            std::snprintf(buf, sizeof buf, "%.1f %s", v, u[i]);
            return buf;
        };

        if (!net.active()) {
            ImGui::TextDisabled("Not connected.");
            ImGui::Separator();
            ImGui::TextUnformatted("Host a session:");
            ImGui::SetNextItemWidth(90);
            ImGui::InputText("Port##host", editor_state.net_host_port,
                             sizeof editor_state.net_host_port,
                             ImGuiInputTextFlags_CharsDecimal);
            ImGui::SameLine();
            if (ImGui::Button("Host")) {
                const int port = std::atoi(editor_state.net_host_port);
                if (port > 0 && port < 65536)
                    net.host(static_cast<uint16_t>(port));
            }

            ImGui::Separator();
            ImGui::TextUnformatted("Join a session:");
            ImGui::SetNextItemWidth(160);
            ImGui::InputText("IP##join", editor_state.net_join_ip,
                             sizeof editor_state.net_join_ip);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(90);
            ImGui::InputText("Port##join", editor_state.net_join_port,
                             sizeof editor_state.net_join_port,
                             ImGuiInputTextFlags_CharsDecimal);
            ImGui::SameLine();
            if (ImGui::Button("Join")) {
                const int port = std::atoi(editor_state.net_join_port);
                if (port > 0 && port < 65536)
                    net.join(editor_state.net_join_ip, static_cast<uint16_t>(port));
            }
            ImGui::TextDisabled("Both instances must load the same scene.\n"
                                "The host's moving objects replicate to clients.");

            ImGui::Separator();
            ImGui::TextUnformatted("Local test (in-editor PIE):");
            ImGui::SetNextItemWidth(120);
            ImGui::InputInt("Clients", &editor_state.net_launch_clients);
            editor_state.net_launch_clients =
                std::max(1, std::min(editor_state.net_launch_clients, 7));
            ImGui::SameLine();
            if (ImGui::Button("Host + Launch")) {
                const int port = std::atoi(editor_state.net_host_port);
                if (port > 0 && port < 65536)
                    LaunchMultiplayerSession(editor_state,
                                             editor_state.net_launch_clients,
                                             static_cast<uint16_t>(port));
            }
            ImGui::TextDisabled("Saves the scene, hosts here, and spawns N client\n"
                                "windows that auto-join. Move each with Arrow keys.");
        } else {
            const bool ok = st.connected;
            const ImVec4 green(0.4f, 0.9f, 0.4f, 1.0f), amber(0.9f, 0.7f, 0.3f, 1.0f);
            ImGui::Text("Role:      %s", role_name(st.role));
            ImGui::Text("Endpoint:  %s", st.endpoint.c_str());
            if (st.role == schizo::editor::NetRole::Host) {
                if (ok) ImGui::TextColored(green, "%zu client(s) connected", st.peer_count);
                else    ImGui::TextColored(amber, "%s", "waiting for clients...");
            } else {
                ImGui::TextColored(ok ? green : amber, "%s", ok ? "connected" : "connecting...");
            }
            ImGui::Separator();
            ImGui::Text("Tick:       %llu", static_cast<unsigned long long>(st.tick));
            ImGui::Text("Peers:      %zu", st.peer_count);
            ImGui::Text("Replicated: %zu entities", st.replicated);
            ImGui::Text("Avatars:    %zu players", st.avatars);
            ImGui::Text("My avatar:  %llu", static_cast<unsigned long long>(st.my_avatar));
            ImGui::Text("Sent:       %s", fmt_bytes(st.bytes_sent));
            ImGui::Text("Received:   %s", fmt_bytes(st.bytes_recv));
            ImGui::Separator();
            ImGui::TextDisabled("Move your player with the Arrow keys.\n"
                                "Each player is a coloured '[net] Player N' cube.");
            if (ImGui::Button("Disconnect")) net.shutdown();
        }
    }
    ImGui::End();
}

// View > Shaders: shader hot reload -- where the sources are, the last
// reload, and a compile error in full (the running shader is kept).
void ShowShadersWindow(EditorState& editor_state) {
    ImGui::SetNextWindowSize(ImVec2(620, 380), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Shaders", &editor_state.show_shaders)) { ImGui::End(); return; }
    if (!gws::shaderhot::active()) {
        ImGui::TextWrapped("Hot reload is off: it needs the GLSL sources (a source checkout, tools/*.frag ...) "
                           "and glslangValidator (the Vulkan SDK). GWS_SHADER_SOURCE names the folder.");
        ImGui::End();
        return;
    }
    const gws::shaderhot::Status st = gws::shaderhot::status();
    ImGui::TextWrapped("Save a shader in %s and it runs here: %zu shaders, %zu files watched, "
                       "%zu pipelines that can be remade.", st.source_dir.c_str(), st.shaders, st.files, st.pipelines);
    ImGui::TextDisabled("Changes to bindings, push constants or inputs still need a rebuild. "
                        "To ship an edit, run tools/regen_spirv.py.");
    if (st.replaced_shaders)
        ImGui::Text("Running recompiled: %zu shader(s), %zu pipeline(s) remade.", st.replaced_shaders, st.remade);
    if (gws::shaderhot::busy()) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.9f, 0.8f, 0.3f, 1), "compiling..."); }
    if (ImGui::Button("Recompile all")) gws::shaderhot::reload_all();
    ImGui::SameLine();
    ImGui::BeginDisabled(st.replaced_shaders == 0);
    if (ImGui::Button("Back to the shipped shaders")) gws::shaderhot::revert_all();
    ImGui::EndDisabled();
    ImGui::Separator();
    const auto& r = editor_state.shader_report;
    if (editor_state.shader_report_time < 0.0) {
        ImGui::TextDisabled("Nothing reloaded yet.");
    } else {
        std::string files;
        for (const auto& f : r.sources) files += (files.empty() ? "" : ", ") + f;
        ImGui::Text("Last: %s -- %.0f s ago", files.c_str(), ImGui::GetTime() - editor_state.shader_report_time);
        ImGui::Text("%zu shader(s) compiled in %.0f ms, %d pipeline(s) remade in %.0f ms",
                    r.shaders.size() - static_cast<size_t>(r.failed), r.compile_ms, r.pipelines, r.apply_ms);
        if (r.pipelines_failed)
            ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%d pipeline(s) could not be remade (the old ones run)", r.pipelines_failed);
        if (r.pipelines_stale)
            ImGui::TextDisabled("%d pipeline(s) not remade: their render pass or layout is gone since; "
                                "they get the new code when their pass makes them again.", r.pipelines_stale);
        if (r.failed) {
            ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%d shader(s) did not compile -- the running code is kept:", r.failed);
            ImGui::InputTextMultiline("##shader_errors", const_cast<char*>(r.errors.c_str()), r.errors.size() + 1,
                                      ImVec2(-1, -1), ImGuiInputTextFlags_ReadOnly);
        }
    }
    ImGui::End();
}

void ShowPerformanceOverlay(EditorState& editor_state) {
    if (!editor_state.show_performance) return;

    ImGui::SetNextWindowPos(ImVec2(1090, 40), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(410, 580), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Performance", &editor_state.show_performance)) { ImGui::End(); return; }

    // ---- Frame header + rolling history (last completed frame's stats) ----
    auto& cpu = gws::profile::Profiler::instance();
    const double frame_ms = cpu.last_frame_ns() / 1.0e6;
    static float hist[120] = {};
    static int   hist_i = 0;
    hist[hist_i] = static_cast<float>(frame_ms);
    hist_i = (hist_i + 1) % IM_ARRAYSIZE(hist);
    char overlay[64];
    std::snprintf(overlay, sizeof overlay, "%.2f ms  (%.0f FPS)",
                  frame_ms, frame_ms > 0.0 ? 1000.0 / frame_ms : 0.0);
    ImGui::PlotLines("##frame", hist, IM_ARRAYSIZE(hist), hist_i, overlay, 0.0f, 33.0f, ImVec2(0.0f, 45.0f));
    // ---- Trace (the tracking tool, trace.h): the raw timeline of the last frames ----
    {
        bool rec = gws::trace::enabled();
        if (ImGui::Checkbox("Record trace", &rec)) gws::trace::set_enabled(rec);
        ImGui::SameLine();
        ImGui::BeginDisabled(!rec);
        if (ImGui::Button("Save trace")) {
            std::string dir = gws::platform::user_dir(gws::platform::UserDir::Diagnostics).string();
            if (dir.empty()) dir = "diagnostics";
            char name[64];
            std::snprintf(name, sizeof name, "/traces/trace_%lld.json",
                          static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::system_clock::now().time_since_epoch()).count()));
            gws::trace::request_write(dir + name);
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("The last frames' zones on every thread, the GPU's, counters and warnings,\n"
                              "as Chrome trace JSON: open it in ui.perfetto.dev.");
        ImGui::SameLine();
        if (ImGui::Button("Tracking...")) editor_state.show_tracking = true;
        ImGui::SetItemTooltip("The timeline, each zone's cost, memory over time, the issues found,\n"
                              "and two captures compared zone by zone.");
        if (rec)
            ImGui::TextDisabled("%zu / %zu frames, one zone %.0f ns", gws::trace::frames_recorded(),
                                gws::trace::capacity(), gws::trace::zone_cost_ns());
        const std::string last = gws::trace::last_written();
        if (!last.empty()) ImGui::TextWrapped("Saved: %s", last.c_str());
    }
    // ---- Memory (memtrack.h): every C++ allocation, by the zone that made it ----
    if (gws::mem::active() && ImGui::CollapsingHeader("Memory (CPU)")) {
        const gws::mem::FrameMem m = gws::mem::last_frame();
        constexpr double MB = 1024.0 * 1024.0;
        ImGui::Text("Heap %.1f MB in %lld blocks (peak %.1f MB)", double(m.live_bytes) / MB,
                    static_cast<long long>(m.live_count), double(m.peak_bytes) / MB);
        ImGui::Text("This frame: %lld allocations (%.1f KB), %lld frees", static_cast<long long>(m.allocs),
                    double(m.alloc_bytes) / 1024.0, static_cast<long long>(m.frees));
        if (m.process_private)
            ImGui::Text("Process %.1f MB private, %.1f MB in RAM; not seen here %.1f MB", double(m.process_private) / MB,
                        double(m.process_working_set) / MB, double(m.untracked) / MB);
        ImGui::SetItemTooltip("Not seen here: memory C libraries, the graphics driver and the OS took without\n"
                              "operator new (the process's private bytes less the tracked heap).");
        static bool by_frame = false;
        ImGui::Checkbox("Sort by this frame's allocations", &by_frame);
        auto zs = gws::mem::zones();
        if (by_frame)
            std::sort(zs.begin(), zs.end(), [](const auto& a, const auto& b) { return a.frame_alloc_bytes > b.frame_alloc_bytes; });
        if (ImGui::BeginTable("##memzones", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Zone");
            ImGui::TableSetupColumn("Live MB");
            ImGui::TableSetupColumn("Blocks");
            ImGui::TableSetupColumn("Allocs/frame");
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < zs.size() && i < 20; ++i) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(zs[i].zone);
                ImGui::TableNextColumn(); ImGui::Text("%.2f", double(zs[i].live_bytes) / MB);
                ImGui::TableNextColumn(); ImGui::Text("%lld", static_cast<long long>(zs[i].live_count));
                ImGui::TableNextColumn(); ImGui::Text("%lld", static_cast<long long>(zs[i].frame_allocs));
            }
            ImGui::EndTable();
        }
    }
    // ---- GPU memory and commands (gpumem.h, gws_vk_track.h) ----
    if (gws::gpumem::active() && ImGui::CollapsingHeader("Memory and commands (GPU)")) {
        const gws::gpumem::FrameGpu g = gws::gpumem::last_frame();
        constexpr double MB = 1024.0 * 1024.0;
        ImGui::Text("Device memory %.1f MB in %lld allocations (%.1f MB on the GPU's own heaps; peak %.1f MB)",
                    double(g.live_bytes) / MB, static_cast<long long>(g.live_count),
                    double(g.live_device_local) / MB, double(g.peak_bytes) / MB);
        if (g.vma_blocks)
            ImGui::Text("VMA: %.1f MB used of %.1f MB in its blocks", double(g.vma_used) / MB, double(g.vma_blocks) / MB);
        if (g.budget_known) {
            ImGui::Text("Driver: %.1f MB used of a %.1f MB budget; not seen here %.1f MB",
                        double(g.usage_device_local) / MB, double(g.budget_device_local) / MB, double(g.untracked) / MB);
            ImGui::SetItemTooltip("The driver's own count for this process on the GPU's heaps (VK_EXT_memory_budget),\n"
                                  "less what the engine allocated: the swapchain, driver internals.");
        }
        const gws::gpumem::CmdFrame& c = g.cmd;
        ImGui::Text("This frame: %llu draws (%llu indexed, %llu indirect), %llu dispatches",
                    static_cast<unsigned long long>(c.draws + c.draws_indexed + c.draws_indirect),
                    static_cast<unsigned long long>(c.draws_indexed), static_cast<unsigned long long>(c.draws_indirect),
                    static_cast<unsigned long long>(c.dispatches));
        ImGui::Text("  %llu copies (%.1f KB of buffers), %llu clears, %llu barriers (%llu items)",
                    static_cast<unsigned long long>(c.copies), double(c.copy_bytes) / 1024.0,
                    static_cast<unsigned long long>(c.clears), static_cast<unsigned long long>(c.barriers),
                    static_cast<unsigned long long>(c.barrier_items));
        ImGui::Text("  %llu render passes, %llu pipeline binds, %llu descriptor binds, %llu push constants",
                    static_cast<unsigned long long>(c.render_passes), static_cast<unsigned long long>(c.pipeline_binds),
                    static_cast<unsigned long long>(c.descriptor_binds), static_cast<unsigned long long>(c.push_constants));
        auto sites = gws::gpumem::sites();
        std::sort(sites.begin(), sites.end(), [](const auto& a, const auto& b) { return a.live_bytes > b.live_bytes; });
        if (ImGui::BeginTable("##gpumemsites", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Allocated at");
            ImGui::TableSetupColumn("Live MB");
            ImGui::TableSetupColumn("Allocations");
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < sites.size() && i < 20; ++i) {
                if (sites[i].live_count <= 0) break;
                const char* site = sites[i].site;
                for (const char* q = site; *q; ++q)
                    if (*q == '/' || *q == '\\') site = q + 1;
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(site);
                ImGui::TableNextColumn(); ImGui::Text("%.2f", double(sites[i].live_bytes) / MB);
                ImGui::TableNextColumn(); ImGui::Text("%lld", static_cast<long long>(sites[i].live_count));
            }
            ImGui::EndTable();
        }
    }
    ImGui::Separator();

    // ---- N1 CPU (canonical scoped-zone profiler) ----
    if (ImGui::CollapsingHeader("CPU (N1)", ImGuiTreeNodeFlags_DefaultOpen)) {
        std::vector<std::pair<std::string, gws::profile::Profiler::TagStat>>
            rows(cpu.last_frame().begin(), cpu.last_frame().end());
        std::sort(rows.begin(), rows.end(),
                  [](const auto& a, const auto& b) { return a.second.total_ns > b.second.total_ns; });
        const double denom = frame_ms > 0.0 ? frame_ms : 1.0;
        if (rows.empty()) ImGui::TextDisabled("no zones this frame");
        for (const auto& [tag, s] : rows) {
            const double ms = s.total_ns / 1.0e6;
            char lbl[96];
            std::snprintf(lbl, sizeof lbl, "%s  %.2fms x%u", tag.c_str(), ms, s.calls);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, PerfTagColor(tag.c_str()));
            ImGui::ProgressBar(static_cast<float>(ms / denom), ImVec2(-FLT_MIN, 0.0f), lbl);
            ImGui::PopStyleColor();
        }
    }

    // ---- N2 GPU (per-pass timestamps) ----
    if (ImGui::CollapsingHeader("GPU (N2)", ImGuiTreeNodeFlags_DefaultOpen)) {
        auto& gpu = engine::vulkan::GPUProfiler::instance();
        const auto& passes = gpu.get_all_timings();
        const float gpu_total = gpu.get_total_gpu_time_ms();
        ImGui::Text("total %.2f ms   load %.0f%%", gpu_total, gpu.get_gpu_load_percent());
        ImGui::SameLine();
        // Reading a live overlay off a screen and retyping it is how a
        // performance report gets rounded, reordered and half-remembered. One
        // button puts the exact numbers somewhere they can be pasted, and the
        // log line means a report can be reconstructed after the fact.
        if (ImGui::SmallButton("Copy breakdown")) {
            std::vector<const engine::vulkan::GPUProfiler::PassTiming*> sorted;
            for (const auto& [n, t] : passes) sorted.push_back(&t);
            std::sort(sorted.begin(), sorted.end(),
                      [](const auto* a2, const auto* b2) { return a2->duration_ms > b2->duration_ms; });
            std::string rep = "GPU breakdown - total " +
                              std::to_string(gpu_total) + " ms\n";
            for (const auto* t : sorted) {
                char row[160];
                std::snprintf(row, sizeof row, "  %-18s %7.3f ms  %5.1f%%\n",
                              t->name.c_str(), t->duration_ms,
                              gpu_total > 0.0f ? 100.0f * t->duration_ms / gpu_total : 0.0f);
                rep += row;
            }
            ImGui::SetClipboardText(rep.c_str());
            spdlog::info("[perf] {}", rep);
            editor_state.set_status("GPU breakdown copied to the clipboard");
        }
        if (passes.empty()) {
            ImGui::TextDisabled("no GPU timings (timestamps disabled?)");
        } else {
            std::vector<const engine::vulkan::GPUProfiler::PassTiming*> ps;
            for (const auto& [name, p] : passes) ps.push_back(&p);
            std::sort(ps.begin(), ps.end(),
                      [](const auto* a, const auto* b) { return a->duration_ms > b->duration_ms; });
            const float gdenom = gpu_total > 0.0f ? gpu_total : 1.0f;
            for (const auto* p : ps) {
                char lbl[96];
                std::snprintf(lbl, sizeof lbl, "%s  %.2fms", p->name.c_str(), p->duration_ms);
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, PerfTagColor(p->name.c_str()));
                ImGui::ProgressBar(p->duration_ms / gdenom, ImVec2(-FLT_MIN, 0.0f), lbl);
                ImGui::PopStyleColor();
            }
        }
    }

    // ---- N3 Memory (per-tag attribution + registered allocators) ----
    if (ImGui::CollapsingHeader("Memory (N3)", ImGuiTreeNodeFlags_DefaultOpen)) {
        const gws::memory::MemorySnapshot snap = gws::memory::snapshot_memory();
        char tb[32];
        PerfFmtBytes(tb, sizeof tb, snap.total_live_bytes);
        ImGui::Text("live %s in %zu allocs", tb, snap.total_live_count);
        bool any = false;
        for (const auto& u : snap.tags) {
            if (u.stats.live_bytes == 0 && u.stats.peak_bytes == 0) continue;
            any = true;
            char lb[32], pb[32];
            PerfFmtBytes(lb, sizeof lb, u.stats.live_bytes);
            PerfFmtBytes(pb, sizeof pb, u.stats.peak_bytes);
            ImGui::BulletText("%-9s %s  (peak %s, x%zu)", u.name, lb, pb, u.stats.live_count);
        }
        if (!any) {
#if GWS_MEMORY_TRACKING
            ImGui::TextDisabled("per-tag tracking on; nothing routed through allocate_tracked yet");
#else
            ImGui::TextDisabled("per-tag tracking compiled out (release build)");
#endif
        }

        auto allocs = gws::memory::AllocatorRegistry::instance().snapshot();
        if (!allocs.empty()) {
            ImGui::Separator();
            ImGui::TextDisabled("allocators (used / reserved, frag):");
            for (const auto& [name, st] : allocs) {
                const float occ = st.total_reserved
                    ? static_cast<float>(st.total_allocated) / static_cast<float>(st.total_reserved) : 0.0f;
                char ub[32], rb[32];
                PerfFmtBytes(ub, sizeof ub, st.total_allocated);
                PerfFmtBytes(rb, sizeof rb, st.total_reserved);
                char lbl[112];
                std::snprintf(lbl, sizeof lbl, "%s  %s/%s  frag %zu%%", name.c_str(), ub, rb, st.fragmentation);
                ImGui::ProgressBar(occ, ImVec2(-FLT_MIN, 0.0f), lbl);
            }
        }
    }

    // ---- N4 Network (bandwidth / RTT / loss / rollback) ----
    if (ImGui::CollapsingHeader("Network (N4)", ImGuiTreeNodeFlags_DefaultOpen)) {
        const engine::network::NetProfileView& v = g_editor_net_profiler.view();
        if (v.peers == 0 && v.total_bytes_sent == 0 && v.total_bytes_recv == 0) {
            ImGui::TextDisabled("offline — no active transport in this session");
        } else {
            ImGui::Text("peers %zu   RTT %u ms   loss %.1f%%", v.peers, v.rtt_ms, v.packet_loss * 100.0f);
            ImGui::Text("up %.1f kbit/s   down %.1f kbit/s",
                        v.send_bps * 8.0 / 1000.0, v.recv_bps * 8.0 / 1000.0);
            ImGui::Text("rollback last %zu (max %zu)", v.rollback_last, v.rollback_max);
        }
    }

    // ---- N5 Frame capture (one-frame draw/dispatch-list snapshot) ----
    if (ImGui::CollapsingHeader("Frame Capture (N5)", ImGuiTreeNodeFlags_DefaultOpen)) {
        auto& fc = gws::profile::FrameCapture::instance();
        if (ImGui::Button(fc.armed() ? "Arming... (next frame)" : "Capture Next Frame"))
            fc.arm();
        if (fc.has_capture()) {
            const gws::profile::CapturedFrame& cap = fc.last();
            ImGui::SameLine();
            if (ImGui::Button("Save .txt")) {
                const std::string txt = fc.to_text();
                if (std::FILE* f = std::fopen("frame_capture.txt", "wb")) {
                    std::fwrite(txt.data(), 1, txt.size(), f);
                    std::fclose(f);
                    spdlog::info("[frame-capture] wrote frame_capture.txt ({} bytes)", txt.size());
                }
            }
            ImGui::Text("frame #%llu  -  %zu draws, %llu tris",
                        static_cast<unsigned long long>(cap.frame_index), cap.draw_count(),
                        static_cast<unsigned long long>(cap.total_triangles()));
            ImGui::BeginChild("##capture_list", ImVec2(0.0f, 160.0f), true);
            for (const gws::profile::CapturedDraw& d : cap.draws) {
                ImGui::Text("%-11s %-16s sm%u  v%u i%u%s",
                            d.pass.c_str(), d.label.c_str(), d.submesh,
                            d.vertices, d.indices, d.blend ? " [blend]" : "");
            }
            ImGui::EndChild();
        } else {
            ImGui::TextDisabled("no capture yet - click Capture Next Frame");
        }
    }

    ImGui::End();
}

// ============================================================================
// Blit post-processing output to swapchain, leaving swapchain in
// TRANSFER_DST_OPTIMAL so the ImGui render pass can take it from there.
// ============================================================================

static void blit_to_swapchain(VkCommandBuffer cmd,
                               VkImage src_image,
                               VkExtent2D src_extent,
                               VkImage swapchain_image,
                               VkExtent2D dst_extent) {
    VkImageMemoryBarrier src_to_transfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    src_to_transfer.oldLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    src_to_transfer.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    src_to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    src_to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    src_to_transfer.image               = src_image;
    src_to_transfer.srcAccessMask       = VK_ACCESS_SHADER_READ_BIT;
    src_to_transfer.dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
    src_to_transfer.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    VkImageMemoryBarrier dst_to_transfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    dst_to_transfer.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
    dst_to_transfer.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    dst_to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    dst_to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    dst_to_transfer.image               = swapchain_image;
    dst_to_transfer.srcAccessMask       = 0;
    dst_to_transfer.dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    dst_to_transfer.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    VkImageMemoryBarrier pre_barriers[] = {src_to_transfer, dst_to_transfer};
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 2, pre_barriers);

    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[0]  = {0, 0, 0};
    blit.srcOffsets[1]  = {(int32_t)src_extent.width, (int32_t)src_extent.height, 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[0]  = {0, 0, 0};
    blit.dstOffsets[1]  = {(int32_t)dst_extent.width, (int32_t)dst_extent.height, 1};
    vkCmdBlitImage(cmd,
                   src_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   swapchain_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &blit, VK_FILTER_LINEAR);

    // Restore post-processing output to SHADER_READ_ONLY for ImGui::Image display.
    // Swapchain stays in TRANSFER_DST_OPTIMAL — the ImGui render pass transitions it.
    VkImageMemoryBarrier src_restore{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    src_restore.oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    src_restore.newLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    src_restore.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    src_restore.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    src_restore.image               = src_image;
    src_restore.srcAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
    src_restore.dstAccessMask       = VK_ACCESS_SHADER_READ_BIT;
    src_restore.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &src_restore);
}

// ============================================================================
// main()
// ============================================================================

int main(int argc, char** argv) {
    // --- Multiplayer CLI (Stage 7 PIE launcher) -------------------------------
    // Spawned client/host instances use these to auto-connect + load the shared
    // scene on startup, so the "Play Multiplayer" launcher can bring up a whole
    // session with no manual clicking:
    //   --net-host <port>       host a session on <port>
    //   --net-join <ip:port>    join a session
    //   --scene <path>          load this scene before connecting; with
    //                           --project: this one instead of its default scene
    //   --net-game              game window: viewport-only fullscreen UI (no
    //                           editor panels) — used for spawned client windows
    //   --game                  exported single-player runtime: load the project,
    //                           start its default scene and show only the game
    //   --project <path>        open this project (its manifest) directly,
    //                           bypassing the in-editor launcher (the Hub uses
    //                           this to open a project in its bound engine).
    std::string startup_scene;
    std::string startup_join_ip;
    std::string startup_project;
    uint16_t    startup_join_port = 0;
    uint16_t    startup_host_port = 0;
    bool        startup_safe      = false;   // --safe-start: without the project's scripts and editor extensions
    bool        game_window_mode  = false;
    bool        standalone_game_mode = false;
    std::string export_game_dir;                 // --export-game <folder>: export, no window
    bool        startup_probe     = false;   // --startup-probe: time init, then exit
    int         frame_limit       = 0;       // --frames N: render N frames, then exit
    bool        probe_inner_loop  = false;   // --probe-inner-loop: time the budgeted rows
    bool        probe_indirect    = false;   // --probe-indirect: compare indirect vs direct draws (3.2)
    bool        probe_shadergraph = false;   // --probe-shadergraph: compile + build a graph pipeline (4.1)
    // --log-debug: raise the log level so the per-frame profiler breakdown is
    // actually readable. The profiler has always emitted it at debug level and
    // the level was hardcoded to info, so the one built-in answer to "what is
    // making this frame slow" could not be obtained without editing and
    // rebuilding the editor. That is exactly the shape of a measurement that
    // never gets taken.
    bool        log_debug         = false;
    // --stress-draw-all: disable CPU frustum culling. Not a feature — a
    // BENCHMARK control. With culling on, a headless --frames run measures
    // whatever the default camera happens to point at, which for a large
    // terrain is mostly empty space; two builds can then differ by more than
    // the change under test. Turning culling off makes every chunk draw every
    // frame, which is both reproducible and the honest worst case: what the
    // user sees when actually looking at their terrain.
    bool        stress_draw_all   = false;
    // --stress-terrain-edit: sculpt the selected terrain a little EVERY frame,
    // reproducing what a held mouse button does. Editing is a completely
    // different cost profile from idling — it rebuilds chunk meshes inside the
    // frame — and it was the half no headless measurement could reach, which is
    // how "editing drops 120 fps to 28" stayed invisible to the harness.
    bool        stress_edit       = false;
    // --screenshot <path>: write what was actually PRESENTED to a .tga after the
    // last frame. The editor could measure its own frame times and count its own
    // draws, but it had no way to answer "what is on the screen" — so a report of
    // a white window could not be told apart from a report of a hang, and both
    // were guessed at instead of looked at.
    std::string screenshot_path;
    // --select <entity-id>: select an entity at startup. The Inspector only
    // does its real work when something IS selected, so without this the
    // expensive case cannot be measured headlessly at all.
    uint32_t    startup_select = 0;
    // --stress-viewport-click: drive the mouse onto the viewport and click, from
    // a headless run. The viewport's interaction paths (hover, brush preview,
    // picking) only execute when ImGui reports the mouse over the image, so
    // without synthetic input the whole "it lags when I click in the viewport"
    // case is unreachable to measurement.
    bool        stress_click = false;
    // --stress-play: enter play mode a few frames in, then sweep the play
    // camera's yaw. The reported freeze happens in PLAY mode while the camera
    // turns away from its start angle -- and play mode had NO headless entry
    // point at all, so that entire path was unreachable to measurement.
    bool        stress_play = false;
    bool        stress_ssr_toggle = false;
    // --stress-entities N: add N primitive entities to the loaded scene, in
    // memory only. Every CPU system that walks the scene -- ECS sync,
    // transform propagation, draw building, culling, sorting, command
    // recording -- costs microseconds on a 30-draw test project, which says
    // nothing about how it scales. This is the scene that question needs.
    // Nothing saves on exit, so the user's scene file is never touched.
    int         stress_entities = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--net-host" && i + 1 < argc) {
            startup_host_port = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (a == "--net-join" && i + 1 < argc) {
            const std::string hp = argv[++i];
            const size_t colon = hp.find(':');
            if (colon != std::string::npos) {
                startup_join_ip   = hp.substr(0, colon);
                startup_join_port = static_cast<uint16_t>(std::atoi(hp.c_str() + colon + 1));
            }
        } else if (a == "--scene" && i + 1 < argc) {
            startup_scene = argv[++i];
        } else if (a == "--project" && i + 1 < argc) {
            startup_project = argv[++i];
        } else if (a == "--safe-start") {
            startup_safe = true;
        } else if (a == "--net-game") {
            game_window_mode = true;
        } else if (a == "--export-game" && i + 1 < argc) {
            // With --project: export that project as a game into the folder,
            // with its saved export settings, and exit (no window).
            export_game_dir = argv[++i];
        } else if (a == "--game") {
            game_window_mode = true;
            standalone_game_mode = true;
        } else if (a == "--frames" && i + 1 < argc) {
            // Render N frames and exit. Unlike --startup-probe this actually
            // DRAWS, so it exercises the paths that only run once something is
            // on screen — asset loading, the async OBJ path, the draw
            // collector. That makes it the smoke test a GPU-equipped machine
            // can run non-interactively, instead of "it opened and looked
            // fine".
            frame_limit = std::atoi(argv[++i]);
        } else if (a == "--probe-inner-loop") {
            // Measure the inner-loop rows that need a live editor: entering
            // play, and an asset becoming drawable. These were listed as
            // UNMEASURED for the whole of Phase 2 because nothing could drive
            // the editor -- which made the phase's own exit criterion
            // unverifiable. See tools/innerloop_check.
            probe_inner_loop = true;
        } else if (a == "--probe-indirect") {
            probe_indirect = true;
        } else if (a == "--probe-shadergraph") {
            probe_shadergraph = true;
        } else if (a == "--log-debug") {
            log_debug = true;
        } else if (a == "--stress-draw-all") {
            stress_draw_all = true;
        } else if (a == "--stress-terrain-edit") {
            stress_edit = true;
        } else if (a == "--screenshot" && i + 1 < argc) {
            screenshot_path = argv[++i];
        } else if (a == "--select" && i + 1 < argc) {
            startup_select = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (a == "--stress-play") {
            stress_play = true;
        } else if (a == "--stress-entities" && i + 1 < argc) {
            stress_entities = std::max(0, std::atoi(argv[++i]));
        } else if (a == "--stress-ssr-toggle") {
            // Flip ray-traced reflections on and off repeatedly while
            // rendering. set_use_rt() destroys and rebuilds the compute
            // pipeline and descriptor set of a pass that other frames may
            // still be reading, and a mistake there does not misdraw -- it
            // hangs the GPU. That made it exactly the kind of path worth
            // being able to exercise without a human clicking a checkbox.
            stress_ssr_toggle = true;
        } else if (a == "--stress-viewport-click") {
            stress_click = true;
        } else if (a == "--startup-probe") {
            // Initialise everything, report how long it took, then exit without
            // entering the main loop. This is what makes "editor cold start" —
            // a budgeted inner-loop row — measurable at all; without it the
            // number can only be eyeballed with a stopwatch.
            startup_probe = true;
        }
    }

    // A packaged Windows build is normally launched by double-clicking
    // MyGame.exe, so there is no explicit --game/--project pair to identify it
    // as a game. The marker makes that intent explicit and keeps an ordinary
    // editor launch unchanged (while still allowing diagnostic args such as
    // --frames 1).
    if (!standalone_game_mode && startup_project.empty()) {
        const std::filesystem::path package_root = schizo::editor::executable_dir();
        const std::filesystem::path packaged_manifest =
            package_root / "project" / schizo::project::kManifestFilename;
        std::error_code package_ec;
        if (std::filesystem::exists(package_root / "game-export.marker", package_ec) &&
            std::filesystem::is_regular_file(packaged_manifest, package_ec)) {
            startup_project = packaged_manifest.string();
            game_window_mode = true;
            standalone_game_mode = true;
        }
    }

    if (standalone_game_mode && startup_project.empty()) {
        std::cerr << "--game requires --project <project.schizo>\n";
        return 2;
    }

    // With --project, a relative --scene is a file of that project.
    if (!startup_project.empty() && !startup_scene.empty() && std::filesystem::path(startup_scene).is_relative())
        startup_scene = (std::filesystem::path(startup_project).parent_path() / startup_scene).string();

    const auto gws_startup_t0 = std::chrono::steady_clock::now();

    try {
        spdlog::set_level(log_debug ? spdlog::level::debug : spdlog::level::info);
        // Flush every info+ line immediately so logs survive a hard kill / crash
        // and show up live when stdout is redirected to a file (otherwise the C
        // runtime fully-buffers a redirected stream and the tail is lost).
        spdlog::flush_on(spdlog::level::info);

        // ---- Diagnostics: persistent logging + crash handler (install EARLY) ----
        // Reports/dumps/logs go to %LOCALAPPDATA%/GameWorldshaper/diagnostics
        // (~/.local/state/gameworldshaper/diagnostics on Linux) so they survive
        // the process and are easy to find (and send) after a crash. `gws crash`
        // reads the same directory through the same function.
        std::string diag_dir =
            gws::platform::user_dir(gws::platform::UserDir::Diagnostics).string();
        if (diag_dir.empty()) diag_dir = "diagnostics";
        gws::diag::init_logging(diag_dir, "editor");
        gws::trace::init_from_env();   // GWS_TRACE / GWS_TRACE_SPIKES: the tracking tool
        gws::sampler::set_target_this_thread();   // the sampler stops this thread (the main loop's) to read it
        // The spike catcher (docs/testing/TRACKING.md): on in the editor unless
        // GWS_NO_SPIKE_CATCHER; a game build only with GWS_TRACE_SPIKES.
        if (!standalone_game_mode && !::gws::live::on(::gws::live::NoSpikeCatcher))
            gws::trace::set_spike_catcher(gws::trace::spike_dir().empty()   // GWS_TRACE_SPIKES keeps its own
                                              ? (std::filesystem::path(diag_dir) / "spikes").string() : std::string(), true);
        // The editor's start is a frame of its own in the trace ("startup", ended
        // just before the loop), each step of it a zone: what the first second
        // goes on is measured like any frame.
        GWS_PROFILE_FRAME_BEGIN();
        std::optional<gws::profile::ScopedZone> startup_step;
        auto startup_phase = [&startup_step](const char* name) {
            startup_step.reset();
            gws::profile::set_phase(name);   // memory made outside zones is charged to it
            startup_step.emplace(name);
        };
        startup_phase("startup");
        {
            // Copies of what is not saved (autosave.h): in the editor somebody works with. Not in
            // a game, and not in a run that nobody watches, but for one that is about them.
            schizo::editor::autosave().on = std::getenv("GWS_TEST_AUTOSAVE") ||
                (!game_window_mode && frame_limit == 0 && !startup_probe && !probe_inner_loop && !probe_indirect && !probe_shadergraph);
            gws::diag::CrashConfig cc;
            cc.app_name    = "editor";
            cc.version     = GWS_ENGINE_VERSION;
            cc.report_dir  = diag_dir;
            cc.show_dialog = frame_limit == 0;       // nobody is there to close it
            cc.on_crash    = [] { return schizo::editor::autosave().crashed() ? schizo::editor::kWorkIsKept : nullptr; };
            cc.context_provider = [sp = startup_project, ss = startup_scene]() {
                std::string s;
                s += std::string("project: ") + (sp.empty() ? "(none / launcher)" : sp) + "\n";
                if (!ss.empty()) s += "scene(arg): " + ss + "\n";
                if (!g_gpu_info.empty()) s += g_gpu_info;
                return s;
            };
            // A freeze names what it was doing (docs/testing/TRACKING.md).
            cc.hang_provider = []() {
                std::string s = gws::profile::Profiler::instance().open_zones_report();
                if (s.empty()) s = "(no zone open on any thread)\n";
                if (const std::string ev = gws::trace::recent_events_report(8); !ev.empty())
                    s += "last events:\n" + ev;
                return s;
            };
            gws::diag::install_crash_handler(cc);
            // Seconds before a stalled frame is treated as a hang. Override
            // with GWS_HANG_SECONDS to catch shorter stalls.
            // Not for --export-game: no frames tick while it exports, and a
            // script build takes longer than the watchdog waits.
            if (export_game_dir.empty()) {
                const char* hs = std::getenv("GWS_HANG_SECONDS");
                const double secs = (hs != nullptr) ? std::atof(hs) : 0.0;
                gws::diag::install_hang_watchdog(secs > 0.0 ? secs : 5.0);
            }
        }

        // Mirror all default-logger output into the in-editor "Output" panel.
        // Installed here (before the heavy init logging) so startup lines are
        // captured too. Lives in console_panel.cpp.
        schizo::editor::install_console_log_sink();
        spdlog::info("=== Project Schizo Editor (Vulkan) v{} ===", GWS_ENGINE_VERSION);

        // Lock the engine content base BEFORE any asset load (self-heals the CWD
        // to a dir containing assets/, so bundled defaults resolve no matter how
        // the editor was launched — repo root, Hub with the exe dir, or install).
        schizo::editor::init_base_dir();

        if (!export_game_dir.empty()) {
            if (startup_project.empty()) {
                std::fprintf(stderr, "--export-game needs --project <project.schizo>\n");
                return 2;
            }
            return RunHeadlessExport(startup_project, export_game_dir);
        }

        // An exported game (game-export.marker beside the program): its title,
        // and the player's own folders -- graphics settings and saves per player
        // and game, never in the game's folder (it may be read-only) and never
        // the editor's -- and its scripts as built at export.
        schizo::editor::gexport::GameInfo game_info;
        bool exported_game = false;
        if (standalone_game_mode) {
            namespace gx = schizo::editor::gexport;
            namespace fs = std::filesystem;
            const fs::path pkg = schizo::editor::executable_dir();
            std::error_code gec;
            exported_game = fs::is_regular_file(pkg / gx::kMarkerFile, gec);
            {
                std::ifstream gi(pkg / gx::kGameInfoFile, std::ios::binary);
                std::stringstream gss;
                gss << gi.rdbuf();
                game_info = gx::game_info_from_text(gss.str());
            }
            schizo::project::ProjectManifest gm;
            schizo::project::ProjectManifest::load(startup_project, gm);
            if (game_info.project_name.empty()) game_info.project_name = gm.name;
            if (game_info.title.empty()) game_info.title = gm.name;
            if (exported_game) {
                const fs::path user = schizo::editor::PlaySettings::user_game_dir(game_info.project_name);
                schizo::editor::set_render_settings_file(user / "render_settings.txt");
                schizo::editor::play_save_dir_override() = (user / "saves").string();
                auto& pb = schizo::editor::prebuilt_scripts();
                pb.dir = (fs::absolute(startup_project).parent_path() / gx::kPrebuiltDir).string();
                const fs::path inst = fs::temp_directory_path(gec) /
                                      ("gws-" + gx::prebuilt_key(game_info.project_name) + "-scripts");
                // Copies left by games that ended; a running game's are locked and stay.
                std::vector<fs::path> old;
                for (fs::directory_iterator it(inst, gec), end; !gec && it != end; it.increment(gec)) old.push_back(it->path());
                for (const auto& o : old) { std::error_code rec; fs::remove_all(o, rec); }
                pb.instance_dir = inst.string();
                spdlog::info("[game] '{}' {} -- this player's settings and saves in {}",
                             game_info.title, game_info.version, user.string());
            }
        }

        // ----------------------------------------------------------------
        // GLFW + window (Vulkan, no OpenGL context)
        // ----------------------------------------------------------------
        if (![] { GWS_PROFILE_ZONE("glfw.init"); return glfwInit(); }()) {
            spdlog::error("glfwInit failed");
            return 1;
        }
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_RESIZABLE,  GLFW_TRUE);
        // A --frames run is a measurement or a smoke test: it renders N frames
        // and exits. It used to open in front of whatever the person at the
        // machine was doing and take keyboard focus -- and a window that gets
        // minimised or clicked mid-run changes the run (minimised, the editor
        // sleeps; clicked, the camera moves). Shown without focus, it stays
        // out of the way. Same size, so measurements are unaffected.
        if (frame_limit > 0) {
            glfwWindowHint(GLFW_FOCUSED,       GLFW_FALSE);
            glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
            glfwWindowHint(GLFW_VISIBLE,       GLFW_FALSE);   // shown once it is off-screen (below)
        }

        // Per-machine graphics settings (performance audit F1/F7). Loaded before
        // the window so the render scale is known when the targets are sized.
        // A missing file is the first launch, not an error: pick a preset from
        // the device rather than making someone find the settings menu to get a
        // usable first run.
        schizo::editor::RenderSettings render_settings;
        // GWS_RENDER_SETTINGS_FILE=<file> (scenario_run): read the settings from
        // this file, not the machine's, so a scenario renders with the settings
        // its baseline did. A file that is not there yet gets the machine's
        // settings written to it (below). The run never saves to either.
        const char* const rs_file = std::getenv("GWS_RENDER_SETTINGS_FILE");
        const bool rs_seed = rs_file && *rs_file && !std::filesystem::exists(rs_file);
        if (rs_file && *rs_file && !rs_seed) schizo::editor::set_render_settings_file(rs_file);
        const bool had_settings = schizo::editor::load_render_settings(render_settings);
        schizo::editor::autosave().minutes = render_settings.autosave_minutes;

        // First launch: decide the preset HERE, before anything below reads
        // render_settings -- not after device.initialize(), which the code
        // used to do. Two settings this struct carries can only take effect
        // if they are correct before something else runs on their current
        // (default) value:
        //   - render_scale sizes the offscreen targets a few lines down;
        //     deciding it later meant the chosen scale "applied next launch",
        //     a limitation that was at least documented.
        //   - ray_tracing is read into RenderConfig and handed to
        //     device.initialize() below, which enables (or does not enable)
        //     the ray-tracing device extension ONCE, at logical-device
        //     creation. That decision cannot be revisited afterward without
        //     recreating the device: a pipeline rebuilt later with a
        //     different setting changes the shadow RAY COUNT (a push
        //     constant) but not which shader variant was compiled in, since
        //     has_ray_tracing() still reports whatever initialize() baked
        //     in. This half was NOT documented, and was not caught until a
        //     real first-launch measurement showed a brand-new install
        //     running 4+ RT shadow rays at ~4.4ms despite correctly writing
        //     "ray tracing off" to the settings file it saved for next time.
        //     Every new user's first session -- the one forming their first
        //     impression -- paid a cost the engine had already decided,
        //     elsewhere in the same function, that their hardware shouldn't.
        //
        // probe_best_physical_device() exists because this decision needs a
        // physical device's properties before a real one exists: creating
        // the actual VulkanDevice this early would mean initializing it
        // twice, once to ask and once for real.
        if (!had_settings) {
            bool integrated = false;
            uint64_t vram = 0;
            if (gws::renderer::gpu::probe_best_physical_device(integrated, vram)) {
                const auto picked = schizo::editor::preset_for_device(integrated, vram);
                render_settings.apply_preset(picked);
                schizo::editor::save_render_settings(render_settings);
                spdlog::info("[perf] first launch ({}, {:.1f} GB device-local) -> preset {}",
                             integrated ? "integrated" : "discrete",
                             static_cast<double>(vram) / (1024.0 * 1024.0 * 1024.0),
                             schizo::editor::quality_preset_name(picked));
            } else {
                // No Vulkan device at all -- device.initialize() below will
                // fail and report it properly. Leave render_settings at its
                // struct defaults (High) rather than guess; there is nothing
                // here to make a decision from.
                spdlog::warn("[perf] first launch: no Vulkan device found while probing for a "
                             "quality preset; falling back to default settings");
            }
        }

        // GWS_RENDER_SETTINGS_OVERRIDE="FROXEL=1;DDGI=1" (automation): the
        // settings-file syntax, ';'-separated, applied over the loaded settings
        // for this process only. Saving is blocked while it is active, so an
        // override can never end up in the user's per-machine file -- which is
        // how a test run can exercise an effect the user has switched off.
        if (rs_file && *rs_file) {
            if (rs_seed) {
                schizo::editor::set_render_settings_file(rs_file);
                schizo::editor::save_render_settings(render_settings);
            }
            schizo::editor::block_render_settings_saves();
            spdlog::info("[perf] render settings from {}{}", rs_file, rs_seed ? " (written from this machine's)" : "");
        }
        if (const char* ov = std::getenv("GWS_RENDER_SETTINGS_OVERRIDE"); ov && *ov) {
            std::string text = schizo::editor::render_settings_to_text(render_settings);
            text += "\n";
            for (const char* c = ov; *c; ++c) text += (*c == ';') ? '\n' : *c;
            schizo::editor::render_settings_from_text(text, render_settings);
            schizo::editor::block_render_settings_saves();
            spdlog::info("[perf] GWS_RENDER_SETTINGS_OVERRIDE='{}' (this run only; saving disabled)", ov);
        }

        // The window used to be created at a hardcoded 1920x1080 -- larger than
        // the whole display on a 1366x768 laptop, which then rendered more
        // pixels than it could ever show. Fit it to the monitor's WORK area
        // (excludes the taskbar) so a small screen gets a window it can hold.
        uint32_t win_w = 1920, win_h = 1080;
        if (GLFWmonitor* mon = glfwGetPrimaryMonitor()) {
            int wx = 0, wy = 0, ww = 0, wh = 0;
            glfwGetMonitorWorkarea(mon, &wx, &wy, &ww, &wh);
            if (ww > 0 && wh > 0) {
                win_w = static_cast<uint32_t>(std::min<int>(static_cast<int>(win_w), ww));
                win_h = static_cast<uint32_t>(std::min<int>(static_cast<int>(win_h), wh));
            }
        }

        GLFWwindow* glfw_window = [&] { GWS_PROFILE_ZONE("glfw.create_window"); return glfwCreateWindow(static_cast<int>(win_w),
                                                    static_cast<int>(win_h),
                                                    "Project Schizo - Editor",
                                                    nullptr, nullptr); }();
        if (!glfw_window) {
            spdlog::error("glfwCreateWindow failed");
            glfwTerminate();
            return 1;
        }
        if (exported_game) {
            glfwSetWindowTitle(glfw_window, game_info.title.c_str());
            SetGameWindowIcon(glfw_window, schizo::editor::executable_dir());
        }
        // ...and off-screen. Not focusing it was not enough: it still opened on
        // top of the desktop, and a window someone minimises mid-run stalls the
        // run (a minimised window has no framebuffer, so the editor sleeps).
        // Placed left of EVERY monitor (left of the primary one can be a second
        // monitor, and a real mouse there reached the run) it is still a real, restored
        // window with its full-size framebuffer -- it renders, presents and
        // screenshots exactly as before -- but nobody has to look at it.
        if (frame_limit > 0) {
            int desktop_left = 0, monitor_count = 0;
            GLFWmonitor** monitors = glfwGetMonitors(&monitor_count);
            for (int i = 0; i < monitor_count; ++i) {
                int mx = 0, my = 0;
                glfwGetMonitorPos(monitors[i], &mx, &my);
                desktop_left = std::min(desktop_left, mx);
            }
            const int off_x = desktop_left - static_cast<int>(win_w) - 64;
            glfwSetWindowPos(glfw_window, off_x, 32);
#ifdef _WIN32
            // And never activatable. Off-screen was not enough either: when
            // another window closes, Windows hands focus to the next window in
            // line -- which could be this one -- and then whatever the person
            // types drives the editor camera and the dock tabs mid-run (seen:
            // different draw counts, a different tab in the screenshot). With
            // WS_EX_NOACTIVATE it never becomes the foreground window, so it
            // never receives their input.
            if (HWND hwnd = glfwGetWin32Window(glfw_window)) {
                SetWindowLongPtrW(hwnd, GWL_EXSTYLE,
                                  GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | WS_EX_NOACTIVATE);
            }
#endif
            glfwShowWindow(glfw_window);
            spdlog::info("[frames] window placed off-screen (and unfocusable) at x {} for the "
                         "{}-frame run", off_x, frame_limit);
        }

        // Size the offscreen 3D targets from the REAL framebuffer, not a
        // constant. This is the audit's largest single waste: every
        // resolution-dependent cost in the frame -- G-buffer fill, SSAO, SSR,
        // clouds, volumetric light, the whole post chain -- was being paid at
        // 1920x1080 regardless of what the window or the display could show.
        int fbw = 0, fbh = 0;
        glfwGetFramebufferSize(glfw_window, &fbw, &fbh);
        if (fbw <= 0 || fbh <= 0) { fbw = static_cast<int>(win_w); fbh = static_cast<int>(win_h); }

        const float rscale = std::getenv("GWS_TEST_RENDER_SCALE") ? std::clamp(std::strtof(std::getenv("GWS_TEST_RENDER_SCALE"),nullptr),.25f,1.f) : render_settings.render_scale;
        // At least 2 so a degenerate scale can never produce a zero-sized image.
        const uint32_t kW = static_cast<uint32_t>(std::max(2.0f, fbw * rscale));
        const uint32_t kH = static_cast<uint32_t>(std::max(2.0f, fbh * rscale));

        spdlog::info("GLFW window created ({}x{}), framebuffer {}x{}", win_w, win_h, fbw, fbh);
        spdlog::info("[perf] render targets {}x{} (scale {:.2f}) -- was a hardcoded 1920x1080",
                     kW, kH, rscale);

        // ----------------------------------------------------------------
        // Vulkan device + surface + swapchain
        // ----------------------------------------------------------------
        startup_phase("startup.device");
        VulkanDevice device;
        RenderConfig render_cfg{};
        // Measured on an RTX 3060 with 18 draws: the lighting pass costs 10-12 ms
        // because its ray-query variant casts per-pixel shadow rays. The device
        // must be told before it enables the extension, and the lighting pass
        // picks its shader variant from has_ray_tracing() at pipeline creation --
        // so this necessarily applies at startup.
        render_cfg.enable_ray_tracing = render_settings.ray_tracing;
        // GWS_VSYNC=0/1 overrides the saved setting for this process only
        // (measurement runs): it never reaches render_settings, so nothing
        // saves it into the user's per-machine file. Automation used to edit
        // that file around each run, which raced any editor the user had open.
        bool vsync = render_settings.vsync;
        if (const char* v = std::getenv("GWS_VSYNC"); v != nullptr && (v[0] == '0' || v[0] == '1')) {
            vsync = (v[0] == '1');
            spdlog::info("[perf] GWS_VSYNC={} (overrides render_settings for this run)", v[0]);
        }
        render_cfg.enable_vsync = vsync;
        // The swapchain picks its present mode from this; set it before the
        // device creates one.
        gws::renderer::gpu::VulkanSwapchain::set_vsync(vsync);
        render_cfg.window_width      = kW;
        render_cfg.window_height     = kH;
        // Validation layers intercept EVERY Vulkan call. Shipping with them on
        // taxed every user of every release -- and they showed up in the middle
        // of a user's hang stack, between the loader and the driver, which is
        // how this was noticed. Debug builds keep them; release builds opt in
        // with GWS_VALIDATION=1.
#if defined(NDEBUG)
        render_cfg.enable_validation = std::getenv("GWS_VALIDATION") != nullptr;
#else
        render_cfg.enable_validation = std::getenv("GWS_NO_VALIDATION") == nullptr;
#endif
        spdlog::info("[vk] validation layers {}",
                     render_cfg.enable_validation ? "ON" : "off");
        render_cfg.app_name          = "ProjectSchizoEditor";
        // Shader hot reload: on when the GLSL sources are at hand (a source
        // checkout above the editor). Before the device and the passes, so
        // every pipeline they make is remembered and can be remade.
        if (!game_window_mode) { GWS_PROFILE_ZONE("shader_hot.start"); gws::shaderhot::start(schizo::editor::executable_dir().string()); }
        device.initialize(render_cfg);
        {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(device.get_physical_device(), &props);
            char b[512];
            std::snprintf(b, sizeof b,
                          "gpu:     %s\ndriver:  %u.%u.%u (raw 0x%08X), Vulkan API %u.%u.%u\n",
                          props.deviceName,
                          VK_VERSION_MAJOR(props.driverVersion),
                          VK_VERSION_MINOR(props.driverVersion),
                          VK_VERSION_PATCH(props.driverVersion),
                          props.driverVersion,
                          VK_VERSION_MAJOR(props.apiVersion),
                          VK_VERSION_MINOR(props.apiVersion),
                          VK_VERSION_PATCH(props.apiVersion));
            g_gpu_info = b;
            spdlog::info("[diag] {}", g_gpu_info);
        }
        spdlog::info("VulkanDevice initialized: {}", device.get_device_name());
        startup_phase("startup.renderer");

        VkSurfaceKHR surface = VK_NULL_HANDLE;
        if (glfwCreateWindowSurface(device.get_vk_instance(), glfw_window,
                                    nullptr, &surface) != VK_SUCCESS) {
            spdlog::error("glfwCreateWindowSurface failed");
            device.shutdown();
            glfwDestroyWindow(glfw_window);
            glfwTerminate();
            return 1;
        }
        if (!device.attach_surface(surface) ||
            !device.create_window_swapchain(kW, kH)) {
            spdlog::error("Surface / swapchain setup failed");
            device.shutdown();
            glfwDestroyWindow(glfw_window);
            glfwTerminate();
            return 1;
        }
        auto* swapchain = device.get_swapchain();
        spdlog::info("Swapchain: {}x{} ({} images)",
                     swapchain->get_width(), swapchain->get_height(),
                     swapchain->get_image_count());

        // ----------------------------------------------------------------
        // Material descriptor infra (layout + pool shared by GBuffer pipeline
        // and all Material instances created in the editor session).
        // ----------------------------------------------------------------
        VkDescriptorSetLayout mat_layout =
            Material::create_descriptor_set_layout(device.get_device());
        // 64 sets was enough only because every entity shared one material by
        // accident; a scene with per-material imported models, .mat assets and
        // terrain runs it dry, and exhaustion shows up as objects rendering
        // untextured with a single line in the log. Content-keyed caching keeps
        // the real count well under this — the headroom is so the failure mode
        // stays impossible rather than merely unlikely.
        VkDescriptorPool mat_pool =
            Material::create_descriptor_pool(device.get_device(), 512);

        // Terrain has its own layout and pool: fourteen bindings where the scene
        // material has six. Sharing one layout would make every ordinary
        // material carry eight sampler descriptors it never uses, and sharing
        // one pool would make a single terrain cost as much budget as thirteen
        // objects. 32 is generous — one terrain material per terrain ENTITY, and
        // a scene with more than a handful of terrains has other problems.
        VkDescriptorSetLayout terrain_mat_layout =
            gws::renderer::gpu::TerrainMaterial::create_descriptor_set_layout(device.get_device());
        VkDescriptorPool terrain_mat_pool =
            gws::renderer::gpu::TerrainMaterial::create_descriptor_pool(device.get_device(), 32);

        // ----------------------------------------------------------------
        // Runtime texture handling (Master Plan Stage 2). Owns the shared
        // SamplerCache + engine-wide default textures, deduplicates textures by
        // content-addressed AssetId, consumes cooked `.ctex` (BC) when present,
        // and hot-reloads changed source images in place. Declared after the
        // device so it is destroyed *before* it (its defaults/samplers free via
        // the still-live device). Textures loaded through it get generated mips,
        // anisotropic + per-asset samplers, and correct per-slot sRGB.
        // ----------------------------------------------------------------
        // Held by pointer so it can be released BEFORE device.shutdown().
        // As a stack object it was destroyed after the device, and its sampler
        // cache then called vkDestroySampler on a dead handle -- a warning on
        // this driver, undefined behaviour in general. The reference keeps
        // every existing use site unchanged.
        // Bindless texture table (material architecture, Foundation A). Null
        // on a device without descriptor indexing, which every consumer must
        // treat as "use the bound path" rather than as an error.
        auto bindless_textures =
            gws::renderer::gpu::VulkanBindlessTextures::create(&device);

        auto texture_manager_holder = [&] { GWS_PROFILE_ZONE("texture_manager.create"); return std::make_unique<TextureManager>(&device); }();
        TextureManager& texture_manager = *texture_manager_holder;
        {
            const char* cdirs[] = { "cooked", "bin/cooked", "../cooked", "assets/cooked" };
            for (const char* d : cdirs) {
                std::error_code cec;
                if (std::filesystem::is_directory(d, cec)) { texture_manager.set_cooked_root(d); break; }
            }
        }
        // Flag set by the reload listener when any texture hot-reloaded this
        // poll; the loop then re-writes affected material descriptor sets (a
        // reload rebuilds the texture's VkImageView, so a material referencing
        // it must rewrite or it samples a destroyed view).
        // UI images (item icons): a project path -> a texture ImGui can draw, loaded once and kept.
        struct UiImage { std::unique_ptr<gws::renderer::gpu::Texture> tex; VkDescriptorSet ds = VK_NULL_HANDLE; };
        auto ui_images = std::make_shared<std::unordered_map<std::string, UiImage>>();
        schizo::editor::PlayUi::image_source() = [ui_images, &device](const std::string& rel) -> void* {
            auto it = ui_images->find(rel);
            if (it == ui_images->end()) {
                UiImage img;
                const auto full = (schizo::editor::project_root() / rel).string();
                std::error_code fec;
                if (std::filesystem::is_regular_file(full, fec)) {
                    img.tex = gws::renderer::gpu::Texture::create_from_file(&device, full, true);
                    if (img.tex) img.ds = ImGui_ImplVulkan_AddTexture(img.tex->view(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                    if (!img.tex) spdlog::warn("[ui] could not load image '{}'", rel);
                } else spdlog::warn("[ui] no image '{}'", rel);
                it = ui_images->emplace(rel, std::move(img)).first;
            }
            return it->second.ds ? reinterpret_cast<void*>(it->second.ds) : nullptr;
        };
        bool textures_reloaded = false;
        texture_manager.add_reload_listener(
            [&textures_reloaded](uint64_t id, gws::renderer::gpu::Texture* t) {
                textures_reloaded = true;
                spdlog::info("Editor: texture {:016x} hot-reloaded (gen {})",
                             id, t ? t->generation() : 0u);
                char b[64];
                std::snprintf(b, sizeof b, "texture %016llx reloaded", static_cast<unsigned long long>(id));
                trace_event(b);
            });

        // ----------------------------------------------------------------
        // Deferred pipeline
        // ----------------------------------------------------------------
        GBufferConfig g_cfg{};
        g_cfg.width              = kW;
        g_cfg.height             = kH;
        g_cfg.material_set_layout = mat_layout;
        g_cfg.terrain_set_layout  = terrain_mat_layout;
        auto g_buffer = VulkanGBuffer::create(&device, g_cfg);

        // How much of the ambient term comes from image-based sky lighting
        // rather than the flat constant. Matches the renderer's own default;
        // named here because the Ambient slider has to scale both halves
        // together or 0 is not actually 0.
        constexpr float kIblShareOfAmbient = 0.4f;
        LightingConfig l_cfg{};
        l_cfg.ambient_color   = glm::vec3(0.3f);
        // Was 1.0, which handed every surface 0.3 x albedo of light with no
        // light source in the scene -- nothing could ever look dark. The
        // Ambient / sky light slider drives this now, and 0 means 0.
        l_cfg.global_ambient  = 0.25f;
        auto lighting = VulkanLightingPass::create(&device, l_cfg, g_buffer.get());
        // Scene LightComponents are synced into the lighting pass each
        // frame in the render loop below. If the scene contains no
        // Directional LightComponent, that sync injects a default sun so
        // an empty scene isn't pitch black.

        ShadowMapConfig s_cfg{};
        // 2048² is the sweet spot for a single cascade on a desktop GPU:
        // crisp without dominating frame time. Drop to 1024 on lower-end
        // hardware if needed.
        // 4096 on a ray-tracing GPU (0.9.19): there the map spans up to 320 m for
        // foliage shadows (see the shadow box below) and 2048 got too coarse.
        s_cfg.width = s_cfg.height = device.has_ray_tracing() ? 4096u : 2048u;
        s_cfg.cascade_count = 1;
        // Bind the material descriptor set in the shadow caster pipeline so
        // Cutout/Blend objects can do alpha-tested shadow casting (sampling
        // the albedo + reading the per-material cutoff from emissive.a).
        s_cfg.material_set_layout = mat_layout;
        auto shadow_map = VulkanShadowMap::create(&device, s_cfg);
        // Bind the shadow map view + sampler to the deferred lighting pass.
        // Static binding — the shadow_map's image identity doesn't change
        // across frames; only the depth contents do (rewritten each frame
        // by the Shadow stage).
        if (shadow_map && lighting) {
            lighting->set_directional_shadow_map(shadow_map->get_shadow_view(),
                                                  shadow_map->get_shadow_sampler());
        }

        PostProcessingConfig pp_cfg{};
        pp_cfg.width  = kW;
        pp_cfg.height = kH;
        // The window's swapchain is sRGB when the device offers it, and then the
        // hardware encodes what is written: the tone map must hand over LINEAR
        // colour. It used to encode with gamma 2.2 as well, so every frame was
        // encoded twice -- blacks grey, colours washed out, everything milky.
        {
            const VkFormat pf = swapchain ? swapchain->get_format() : VK_FORMAT_UNDEFINED;
            const bool srgb = pf == VK_FORMAT_B8G8R8A8_SRGB || pf == VK_FORMAT_R8G8B8A8_SRGB ||
                              pf == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
            pp_cfg.tone_mapping.gamma = srgb ? 1.0f : 2.2f;
            schizo::editor::ui_output_srgb() = srgb;
            spdlog::info("[display] swapchain {} -> tone map gamma {}", srgb ? "sRGB (encodes on write)" : "UNORM",
                         pp_cfg.tone_mapping.gamma);
        }
        pp_cfg.bloom.enabled        = true;
        pp_cfg.taa.enabled          = false;
        pp_cfg.tone_mapping.enabled = true;
        auto post_processing = VulkanPostProcessing::create(&device, pp_cfg);
        // Give auto-exposure the G-Buffer depth so it can exclude sky
        // pixels from metering — must be set before set_input_image (which
        // lazily initialises auto-exposure).
        post_processing->set_scene_depth(g_buffer->get_depth_view());
        post_processing->set_input_image(lighting->get_output_view());

        // Forward transparent pass — runs after lighting, reuses the HDR colour
        // image as its render target and the G-Buffer depth as a read-only
        // depth attachment. AlphaMode::Blend entities are routed through this
        // pass via the editor's draw-list filter.
        auto transparent = VulkanTransparentPass::create(
            &device,
            lighting->get_output_view(),
            VK_FORMAT_R16G16B16A16_SFLOAT,
            g_buffer->get_depth_view(),
            VK_FORMAT_D32_SFLOAT,
            kW, kH,
            mat_layout);
        // A transmissive surface (0.9.3) refracts a copy of the lit scene.
        if (transparent) transparent->set_scene_source(lighting->get_output_image());

        // Particle billboards (3.9). AFTER the transparent composite, never
        // between Lighting and Transparent: the transparent pass is WBOIT and
        // owns its own accumulation targets, and this engine has a recorded
        // instance of a pass inserted there breaking it.
        auto particles_pass = VulkanParticlePass::create(
            &device,
            lighting->get_output_view(),
            VK_FORMAT_R16G16B16A16_SFLOAT,
            g_buffer->get_depth_view(),
            VK_FORMAT_D32_SFLOAT,
            kW, kH);
        if (!particles_pass)
            spdlog::warn("[Particles] GPU pass unavailable — emitters will simulate but not draw");

        // Indirect draw arguments (3.2).
        auto indirect_draws = VulkanIndirectDrawBuffer::create(&device);
        if (!indirect_draws)
            spdlog::warn("[Indirect] buffer unavailable — falling back to direct draws");

        // Environment cubemap. Looks for an HDR equirectangular file under
        // assets/skies/*.hdr; falls back to a procedural gradient cubemap
        // when no asset is present. Same data path either way — the sky
        // pass and (future) IBL precompute sample this cubemap.
        std::unique_ptr<VulkanEnvironmentMap> env_map;
        // Scene-relative sky path currently baked into env_map. The frame loop
        // compares this to the active scene's GetSkyHdr() and live-reloads on a
        // change (covers both editing the field AND switching scenes).
        std::string applied_sky_hdr;
        // --project: opened below, when the editor is ready for it. But an editor may have gone
        // down with it: then the launcher asks first, and nothing of the project is read before.
        std::optional<schizo::project::ProjectManifest> startup_manifest;
        std::optional<WaitingProject>                   startup_question;
        if (!startup_project.empty()) {
            schizo::project::ProjectManifest pm;
            if (schizo::project::ProjectManifest::load(startup_project, pm)) {
                startup_question = AskFirst(pm, startup_scene, startup_safe);
                startup_manifest = std::move(pm);
            } else {
                spdlog::error("[project] --project load failed: {}", startup_project);
            }
        }
        {
            namespace fs = std::filesystem;
            std::error_code ec;
            fs::path hdr_path;

            // Scene-bound sky: prefer the STARTUP scene's SKY_HDR (peeked from the
            // .scene header) so a project/scene opens with its own declared sky.
            auto peek_scene_sky = [](const std::string& scene_file) -> std::string {
                std::ifstream f(scene_file);
                std::string line;
                while (std::getline(f, line)) {
                    if (line.compare(0, 8, "SKY_HDR=") == 0) return line.substr(8);
                    if (line.compare(0, 13, "ENTITY_COUNT=") == 0) break;   // end of header
                }
                return {};
            };
            if (!startup_question) {
                std::string scene_path = startup_scene;
                if (scene_path.empty() && startup_manifest) scene_path = startup_manifest->default_scene_path();
                if (!scene_path.empty()) {
                    std::string sky = peek_scene_sky(scene_path);
                    applied_sky_hdr = sky;   // seed so frame 1 doesn't redundantly reload
                    if (!sky.empty()) {
                        fs::path p(sky);
                        if (p.is_relative() && !startup_project.empty())
                            p = fs::path(startup_project).parent_path() / p;
                        if (fs::exists(p, ec)) hdr_path = p;
                    }
                }
            }

            // Fallback: first assets/skies/*.hdr in the working dir.
            if (hdr_path.empty()) {
                const fs::path skies_dir = "assets/skies";
                if (fs::exists(skies_dir, ec) && fs::is_directory(skies_dir, ec))
                    for (const auto& entry : fs::directory_iterator(skies_dir, ec)) {
                        const auto ext = entry.path().extension().string();
                        if (ext == ".hdr" || ext == ".HDR") { hdr_path = entry.path(); break; }
                    }
            }

            if (!hdr_path.empty()) {
                env_map = VulkanEnvironmentMap::create_from_hdr(
                    &device, hdr_path.string(), 512);
            }
            if (!env_map) {
                env_map = VulkanEnvironmentMap::create_procedural(&device, 256);
            }
            if (env_map) {
                // One-shot bake of irradiance + prefiltered specular +
                // BRDF LUT. The textures live for the editor session and
                // are sampled by the deferred lighting shader (and, later,
                // the forward transparent shader).
                env_map->bake_ibl();
            }
        }

        // SSAO compute pass. Reads the G-Buffer (position, normal, depth)
        // and writes a per-pixel occlusion image consumed by the lighting
        // pass. Dispatched between Geometry and Lighting in the frame
        // loop below.
        auto ssao = VulkanSsaoPass::create(&device, g_buffer.get(), kW, kH,
                                           /*use_rt=*/device.has_ray_tracing());
        if (ssao) {
            lighting->set_ssao_texture(ssao->get_output_view(),
                                       ssao->get_output_sampler());
        }

        // Voxel-cone-traced AO — the world-space, non-RT member of the AO
        // suite. Built unconditionally so the technique selector can switch
        // to it; only runs when VXAO is the active technique.
        auto vxao = VulkanVxaoPass::create(&device, g_buffer.get(), kW, kH);

        // What the lighting reads as its ambient occlusion: the active technique's image,
        // or -- with AO off -- its own white 1x1 (no occlusion). It read the SSAO image
        // with AO off too: one nothing had written (stale AO from before it was switched
        // off, or an image never initialised when it started off).
        auto hand_on_ao = [&]() {
            if (!ssao) return;
            if (!ssao->is_enabled())
                lighting->set_ssao_texture(VK_NULL_HANDLE, VK_NULL_HANDLE);
            else if (ssao->technique() == gws::renderer::gpu::AoTechnique::VXAO && vxao)
                lighting->set_ssao_texture(vxao->get_output_view(), vxao->get_output_sampler());
            else
                lighting->set_ssao_texture(ssao->get_output_view(), ssao->get_output_sampler());
        };

        // Switch the AO technique and point the lighting pass at the matching
        // occlusion texture (VXAO has its own; the rest share the SSAO pass's).
        // False -- and nothing changed -- if this device cannot run it.
        auto apply_ao_technique = [&](int t) -> bool {
            if (!ssao || t < 0 || t > 5) return false;
            const auto tech = static_cast<gws::renderer::gpu::AoTechnique>(t);
            if (tech == gws::renderer::gpu::AoTechnique::RT && !ssao->rt_available()) return false;
            if (tech == gws::renderer::gpu::AoTechnique::VXAO && !vxao) return false;
            ssao->set_technique(tech);   // waits for device idle
            hand_on_ao();
            return true;
        };
        // The technique chosen last time (render_settings), or GWS_AO_TECHNIQUE
        // =0..5 for this process only -- automation, never saved.
        {
            int want = render_settings.ao_technique;
            if (const char* v = std::getenv("GWS_AO_TECHNIQUE"); v && v[0] >= '0' && v[0] <= '5') {
                want = v[0] - '0';
                spdlog::info("[perf] GWS_AO_TECHNIQUE={} (overrides render_settings for this run)", want);
            }
            if (want != 3 && !apply_ao_technique(want)) {
                spdlog::warn("AO technique {} is not available on this device; using GTAO", want);
                apply_ao_technique(3);
            }
        }

        // SSR — runs after Lighting (needs lit HDR) and before Transparent
        // (so transparent fragments composite over reflections). The env
        // cubemap is sampled on a ray miss so SSR is the single source of
        // specular reflection (object on-screen, sky elsewhere).
        auto ssr = (env_map)
            ? VulkanSsrPass::create(
                  &device, g_buffer.get(),
                  lighting->get_output_view(),
                  VK_FORMAT_R16G16B16A16_SFLOAT,
                  env_map->get_view(), env_map->get_sampler(),
                  // SSR is the ONLY screen-space effect here running at full
                  // resolution -- volumetrics and clouds both run at 960x540 --
                  // and it is the only one tracing two rays per pixel. At 1080p
                  // that is ~2.1M invocations and ~4M rays every frame.
                  // GWS_SSR_HALF=1 halves it, to test whether the multi-second
                  // stall scales with per-pixel ray count.
                  (std::getenv("GWS_SSR_HALF") != nullptr) ? kW / 2 : kW,
                  (std::getenv("GWS_SSR_HALF") != nullptr) ? kH / 2 : kH,
                  // RAY-TRACED SSR IS OFF BY DEFAULT (GWS_SSR_RT=1 opts in).
                  //
                  // History, so nobody re-opens this the same wrong way twice:
                  //
                  //   v0.6.15 (3b55989) defaulted it off -- a symptom-level
                  //   workaround for a 3-4s stall bisected to this path.
                  //   v0.6.16 (7139740) fixed a REAL bug here (shaderInt64 was
                  //   never requested, so the SPIR-V Int64 capability these
                  //   shaders need was undefined behaviour) and v0.6.17
                  //   (d2f628e) turned the default back on believing that was
                  //   the cause. IT WAS NOT. The freeze returned immediately:
                  //     [frame-gap] frame 3754.1 ms
                  //         worst: pre_fence_wait -> post_fence = 3751.4 ms
                  //   That "verification" was worthless because the
                  //   --stress-play scene (5 draw items, 1-2 visible) never
                  //   reproduced the stall even BEFORE the fix. No failing
                  //   baseline means a passing run proves nothing.
                  //
                  // What the v0.6.17 field log adds, and where to look next:
                  // after the stall every GPU stage timestamp reads 0.00 for
                  // the rest of the session and the frame rate jumps to
                  // 400-600 fps with nothing drawing correctly. That is a GPU
                  // RESET (Windows TDR), not a slow frame -- so the ray-query
                  // path is FAULTING, not merely expensive. Prime suspect is
                  // the raw buffer_reference vertex/index fetch in
                  // ssr_rt.comp (vbo_addr/ibo_addr out of the instance SSBO):
                  // a bad device address there is an MMU fault, which is a
                  // hang, which is a TDR, which is this. Reproduce with a real
                  // project + play mode, confirm the fault, THEN re-enable.
                  /*use_rt=*/device.has_ray_tracing() &&
                             std::getenv("GWS_SSR_RT") != nullptr)
            : nullptr;

        // Volumetric sun lighting / light shafts — ray-marches the sun's
        // shadow map for single-scattered in-scattering, additively
        // composited into the HDR. Runs after Lighting + SSR, before
        // Transparent (it is an HDR effect, drawn before tone-mapping).
        // Dramatic shafts need a shadow-casting directional light + occluders;
        // without a shadow map it degrades to a soft sun-ward haze.
        auto volumetric_light = (shadow_map)
            ? VulkanVolumetricLightPass::create(
                  &device, g_buffer.get(),
                  lighting->get_output_view(),
                  VK_FORMAT_R16G16B16A16_SFLOAT,
                  shadow_map->get_shadow_view(),
                  shadow_map->get_shadow_sampler(),
                  kW, kH)
            : nullptr;

        // Froxel volumetric fog (Stage 3.3) — 3D froxel grid: per-froxel
        // scatter (height fog + sun + local lights), front-to-back integrate,
        // composite into HDR. Reads the SAME light buffer the deferred pass
        // uses so point/spot lights scatter in the fog. Off by default (a
        // heavy always-on effect); toggle in the Post-Processing panel.
        auto froxel_fog = (shadow_map)
            ? VulkanFroxelFogPass::create(
                  &device, g_buffer.get(),
                  lighting->get_output_view(),
                  VK_FORMAT_R16G16B16A16_SFLOAT,
                  shadow_map->get_shadow_view(),
                  shadow_map->get_shadow_sampler(),
                  lighting->get_light_buffer(),
                  kW, kH)
            : nullptr;
        if (froxel_fog) froxel_fog->set_enabled(false);  // opt-in (heavy; Post-Processing panel)
        // Glass and the other transparent surfaces are drawn after the fog: they fog themselves.
        if (froxel_fog && transparent)
            transparent->set_fog(froxel_fog->integrated_view(), froxel_fog->volume_sampler());

        // DDGI — dynamic diffuse GI via irradiance probes (Master Plan §3.2).
        // Probe rays trace the same TLAS the RT effects use; hits are re-shaded
        // from the RT instance SSBO; the composite adds probe irradiance onto
        // the lit HDR. Requires hardware RT (create returns nullptr without it).
        // Off by default — toggle in the Post-Processing panel.
        auto ddgi = (env_map && device.has_ray_tracing())
            ? VulkanDdgiPass::create(
                  &device, g_buffer.get(),
                  lighting->get_output_view(),
                  VK_FORMAT_R16G16B16A16_SFLOAT,
                  env_map->get_view(), env_map->get_sampler(),
                  kW, kH)
            : nullptr;
        // DDGI grid auto-fit: the default probe grid only covers a ~30-unit box
        // at the origin, so any scene that's bigger or offset gets no coverage
        // and GI looks flat/wrong. We refit the grid to the scene's world AABB
        // (computed from the opaque draw list each frame) whenever the user
        // enables DDGI or presses "Fit to scene". These persist across frames.
        bool      ddgi_autofit_pending = true;   // fit once as soon as draws exist

        // Stage 5 skinned-animation TEST RIG — a procedural boxy biped that
        // exercises the whole animation stack (state machine → root motion →
        // foot IK → GPU compute skinning → G-buffer draw). Off by default;
        // toggle in the Post-Processing panel ("Animation Demo").
        auto anim_demo = schizo::editor::SkinnedAnimDemo::create(
            &device, mat_layout, mat_pool, &texture_manager, glm::vec3(0.0f, 0.0f, 0.0f));
        if (anim_demo) anim_demo->set_enabled(false);

        // Path B: a rigged character imported from a real .gltf/.glb at runtime
        // (File > Import Skinned Model). Driven through the same skin path as the
        // procedural demo above. Null until the user imports one.
        std::unique_ptr<schizo::editor::ImportedSkinnedActor> imported_actor;

        // Runtime game-UI HUD demo (gws_ui framework, ImGui-rasterised). Off by
        // default; toggle in the Post-Processing panel.
        schizo::editor::GameUiDemo game_ui;

        // Volumetric clouds — full pipeline (noise bake → raymarch → temporal
        // resolve → composite). Runs after Lighting/SSR, before the light
        // shafts (clouds are distant sky; shafts scatter in front of them).
        auto clouds = VulkanCloudPass::create(
            &device, g_buffer.get(),
            lighting->get_output_view(),
            VK_FORMAT_R16G16B16A16_SFLOAT,
            kW, kH);

        // Feed the cloud shadow map to the deferred lighting pass (clouds
        // darken the ground) and the light-shaft pass (god rays through gaps).
        if (clouds) {
            lighting->set_cloud_shadow(clouds->get_shadow_view(),
                                       clouds->get_shadow_sampler());
            if (volumetric_light)
                volumetric_light->set_cloud_shadow(clouds->get_shadow_view(),
                                                   clouds->get_shadow_sampler());
            if (froxel_fog)   // 0.9.3: the fog lies in the clouds' shadow too
                froxel_fog->set_cloud_shadow(clouds->get_shadow_view(),
                                             clouds->get_shadow_sampler());
            if (ssr)
                ssr->set_cloud_sky(clouds->get_cloud_sky_view(),
                                   clouds->get_cloud_sky_sampler());
        }

        // ----------------------------------------------------------------
        // Apply the graphics settings (performance audit F3/F4/F6)
        // ----------------------------------------------------------------
        // Every expensive effect defaulted to ON in its own header, and the
        // only way to turn them all off was GWS_NO_FX -- an environment
        // variable, and so unreachable for anyone launching from the Hub. One
        // place now decides, from a setting a person can change.
        // Caustics (0.9.3): the sun through glass and water, focused and coloured. Its
        // maps are the size the quality setting asks for; remade when that changes.
        std::unique_ptr<VulkanCausticsPass> caustics;
        int caustics_quality = -1;
        // Who reads the caustics: the lighting, the light shafts and the fog.
        auto hand_on_caustics = [&]() {
            if (caustics)
                lighting->set_caustics(caustics->caustic_view(), caustics->caster_depth_view(),
                                       caustics->receiver_depth_view(), caustics->screen_view(),
                                       caustics->caster_tint_view(), caustics->sampler(),
                                       caustics->ubo(), caustics->ubo_size());
            else
                lighting->set_caustics(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                       VK_NULL_HANDLE, VK_NULL_HANDLE, 0);
            if (caustics && volumetric_light)
                volumetric_light->set_caustics(caustics->caustic_view(), caustics->caster_depth_view(),
                                               caustics->receiver_depth_view(), caustics->screen_view(),
                                               caustics->caster_tint_view(), caustics->sampler(),
                                               caustics->ubo(), caustics->ubo_size());
            if (caustics && froxel_fog)
                froxel_fog->set_caustics(caustics->caustic_view(), caustics->caster_depth_view(),
                                         caustics->receiver_depth_view(), caustics->screen_view(),
                                         caustics->caster_tint_view(), caustics->sampler(),
                                         caustics->ubo(), caustics->ubo_size());
        };
        auto make_caustics = [&](int quality) {
            // GWS_CAUSTICS=0..3 for this process only -- automation (A/B shots), never saved.
            if (const char* v = std::getenv("GWS_CAUSTICS"); v && v[0] >= '0' && v[0] <= '3') quality = v[0] - '0';
            quality = std::clamp(quality, 0, 3);
            if (quality == caustics_quality) return;
            vkDeviceWaitIdle(device.get_device());
            caustics.reset();
            caustics_quality = quality;
            // Off is a pass too, at 64 texels and never fitted: its block says "off" and
            // every reader (lighting, light shafts, fog) always has its images to bind.
            static constexpr uint32_t kCausticSize[4] = {64, 512, 1024, 2048};
            if (shadow_map)
                caustics = VulkanCausticsPass::create(&device, kCausticSize[quality], mat_layout);
            if (caustics) caustics->set_screen(g_buffer->get_depth_view(), g_buffer->get_width(), g_buffer->get_height());
            hand_on_caustics();
        };

        auto apply_render_settings = [&](const schizo::editor::RenderSettings& rs) {
            make_caustics(rs.caustics);
            // 0.9.5: how far shadows and detail reach.
            lighting->set_shadow_distance(rs.shadow_distance);
            gws::renderer::gpu::Mesh::set_lod_distance_scale(rs.detail_distance);
            if (volumetric_light) volumetric_light->mutable_config().max_distance = 80.0f * rs.detail_distance;
            if (ssao && ssao->is_enabled() != rs.ssao) {
                vkDeviceWaitIdle(device.get_device());   // the lighting's set may be in flight
                ssao->set_enabled(rs.ssao);
                hand_on_ao();
            }
            if (ssr)              ssr->set_enabled(rs.ssr);
            if (clouds)           clouds->set_enabled(rs.clouds);
            if (volumetric_light) volumetric_light->set_enabled(rs.volumetric);
            if (froxel_fog)       froxel_fog->set_enabled(rs.froxel);
            if (ddgi)             ddgi->set_enabled(rs.ddgi);
            if (lighting)         lighting->set_shadow_ray_count(rs.shadow_rays);
            // GWS_VOL_TUNE="density,anisotropy,intensity" (automation: tuning the light shafts).
            if (const char* vt = std::getenv("GWS_VOL_TUNE"); vt && volumetric_light) {
                auto& vc = volumetric_light->mutable_config();
                std::sscanf(vt, "%f,%f,%f", &vc.density, &vc.anisotropy, &vc.intensity);
                spdlog::info("[test] light shafts: density {} anisotropy {} intensity {}", vc.density, vc.anisotropy, vc.intensity);
            }
        };

        // The first-launch DECISION (which preset, from which device) was
        // made earlier, right after load_render_settings() -- before
        // anything below here existed, so it could still reach the render
        // targets' size and the device's ray-tracing extension. This just
        // applies whatever render_settings now holds, same as any other
        // launch.
        apply_render_settings(render_settings);
        spdlog::info("[perf] preset {} - ssao {} ssr {} clouds {} volumetric {} froxel {} ddgi {}",
                     schizo::editor::quality_preset_name(render_settings.preset),
                     render_settings.ssao, render_settings.ssr, render_settings.clouds,
                     render_settings.volumetric, render_settings.froxel, render_settings.ddgi);

        // Water surfaces (terrain expansion) — renders WaterComponent rects
        // into the HDR target between SSR and the atmospheric composites.
        auto water_pass = env_map
            ? VulkanWaterPass::create(
                  &device, g_buffer.get(),
                  lighting->get_output_view(),
                  VK_FORMAT_R16G16B16A16_SFLOAT,
                  env_map->get_view(), env_map->get_sampler(),
                  kW, kH)
            : nullptr;
        if (water_pass) water_pass->set_scene_image(lighting->get_output_image());   // refraction, reflection
        if (water_pass && shadow_map) water_pass->set_sun_shadow(shadow_map->get_shadow_view());   // shafts under the water

        // Hand the IBL textures + env cubemap to the deferred lighting
        // pass. Lighting now samples envCubemap directly at empty-depth
        // pixels (the sky branch is folded into the lighting shader), so
        // the separate sky pass is no longer used.
        if (env_map) {
            lighting->set_env_cubemap(env_map->get_view(), env_map->get_sampler());
            if (env_map->ibl_ready()) {
                lighting->set_ibl_textures(
                    env_map->get_irradiance_view(),  env_map->get_sampler(),
                    env_map->get_prefiltered_view(), env_map->get_sampler(),
                    env_map->get_brdf_lut_view(),    env_map->get_brdf_lut_sampler(),
                    env_map->get_prefilter_mips());
            }
        }

        // Phase 1 RT scaffold: enable the toggle on the lighting pass only
        // when the device actually supports the four KHR extensions and the
        // rayQuery + accelerationStructure features. The shader path that
        // reads this flag lands in Phase 3 (RT shadows). Until then the
        // toggle is purely informational.
        std::unique_ptr<VulkanRtScene> rt_scene;
        if (device.has_ray_tracing()) {
            lighting->set_rt_enabled(true);
            lighting->set_rt_ao_enabled(true); // Phase 4: RT AO replaces SSAO
            rt_scene = VulkanRtScene::create(&device);
            spdlog::info("Ray tracing toggle ON (shadows + AO); RT scene {}",
                         rt_scene ? "created" : "creation failed");
        } else {
            spdlog::info("Ray tracing not available on this GPU — raster path only");
        }

        // (Sky is rendered inline inside the deferred lighting pass — see
        // lighting_pass.frag's sky branch. No separate sky stage.)

        if (transparent) {
            // Wire the transparent pass to the same dynamic light SSBO and
            // shadow textures the deferred lighting pass uses, so blend-mode
            // surfaces receive the same lighting (PBR + multi-light + PCF
            // shadows) as opaque ones.
            transparent->set_ambient(l_cfg.ambient_color, l_cfg.global_ambient);
            transparent->set_lighting_resources(
                lighting->get_light_buffer(),
                lighting->get_max_lights(),
                lighting->get_effective_directional_shadow_view(),
                lighting->get_effective_directional_shadow_sampler(),
                lighting->get_effective_directional_shadow_layout(),
                lighting->get_effective_point_shadow_view(),
                lighting->get_effective_point_shadow_sampler());

            // Same IBL data the deferred lighting samples — keeps the
            // blend-mode and opaque ambient terms consistent.
            if (env_map && env_map->ibl_ready()) {
                transparent->set_ibl_textures(
                    env_map->get_irradiance_view(),  env_map->get_sampler(),
                    env_map->get_prefiltered_view(), env_map->get_sampler(),
                    env_map->get_brdf_lut_view(),    env_map->get_brdf_lut_sampler(),
                    env_map->get_prefilter_mips());
            }
        }

        // ---- Live sky hot-swap ----------------------------------------------
        // Rebuilds env_map's contents in place from a scene-relative HDR path
        // (empty = procedural) and re-binds the passes that sample IBL. The base
        // cubemap view handle is preserved by reload(), so SSR/DDGI/water — which
        // captured it at create() and have no setter — pick up the new sky with
        // no rebind. Called from the frame loop when the scene's sky changes.
        auto apply_sky = [&](const std::string& scene_rel) {
            if (!env_map) return;
            namespace fs = std::filesystem;
            std::error_code ec;
            // Resolve the scene-relative path: CWD is the project root (project
            // sandbox chdir), so a project-relative path resolves directly; fall
            // back to <project-dir>/rel, else procedural.
            std::string resolved;
            if (!scene_rel.empty()) {
                fs::path p(scene_rel);
                if (fs::exists(p, ec)) {
                    resolved = p.string();
                } else if (!startup_project.empty()) {
                    fs::path pp = fs::path(startup_project).parent_path() / scene_rel;
                    if (fs::exists(pp, ec)) resolved = pp.string();
                }
                if (resolved.empty())
                    spdlog::warn("[sky] '{}' not found on disk — using procedural sky", scene_rel);
            }
            env_map->reload(resolved);   // waits for device idle internally
            // ORDER MATTERS: reload() DESTROYED + recreated the IBL images, so the
            // lighting pass still holds the OLD (freed) IBL view handles. Every
            // setter below re-runs update_descriptor_set(), which rewrites the
            // WHOLE descriptor set (env + IBL) — so the IBL views must be refreshed
            // to the new handles FIRST. Otherwise the very first setter records a
            // freed VkImageView via vkUpdateDescriptorSets and the driver faults
            // (this was the scene-switch crash). The base cubemap view handle is
            // PRESERVED by reload(), so it stays valid the whole time.
            if (env_map->ibl_ready()) {
                lighting->set_ibl_textures(
                    env_map->get_irradiance_view(),  env_map->get_sampler(),
                    env_map->get_prefiltered_view(), env_map->get_sampler(),
                    env_map->get_brdf_lut_view(),    env_map->get_brdf_lut_sampler(),
                    env_map->get_prefilter_mips());
                if (transparent)
                    transparent->set_ibl_textures(
                        env_map->get_irradiance_view(),  env_map->get_sampler(),
                        env_map->get_prefiltered_view(), env_map->get_sampler(),
                        env_map->get_brdf_lut_view(),    env_map->get_brdf_lut_sampler(),
                        env_map->get_prefilter_mips());
            }
            lighting->set_env_cubemap(env_map->get_view(), env_map->get_sampler());
            applied_sky_hdr = scene_rel;
            spdlog::info("[sky] live-reloaded: '{}'", scene_rel.empty() ? "(procedural)" : scene_rel);
        };

        if (!g_buffer || !lighting || !shadow_map || !post_processing || !transparent) {
            spdlog::error("Deferred pipeline component construction failed");
            device.shutdown();
            glfwDestroyWindow(glfw_window);
            glfwTerminate();
            return 1;
        }

        // Occlusion-query culler stays unwired (per-query design hangs the
        // editor — see feedback_culling_traps memory).
        std::unique_ptr<VulkanOcclusionCuller> occlusion_culler; // intentionally null

        // HZB occlusion culler. The original "HZB false culls" we chased
        // earlier turned out to be a cocktail of other bugs (cube LEFT-face
        // winding, degenerate-AABB plane culling, OBJ winding + back-face
        // cull mismatch) — all since fixed. Re-enabling HZB now that the
        // rendering pipeline is consistent.
        VulkanHzbCuller::Config hzb_cfg{};
        hzb_cfg.depth_format = VK_FORMAT_D32_SFLOAT;
        hzb_cfg.depth_width  = kW;
        hzb_cfg.depth_height = kH;
        hzb_cfg.max_draws    = 4096;   // initial capacity only: every draw is tested
        hzb_cfg.readback_mip = 4;
        // GWS_NO_HZB=1 disables HZB occlusion culling at runtime. It does a
        // GPU->CPU readback every frame, which is the kind of thing that can
        // serialise the pipeline -- so it needs to be switchable without a
        // rebuild in order to be bisected against.
        std::unique_ptr<VulkanHzbCuller> hzb_culler;
        if (std::getenv("GWS_NO_HZB") == nullptr) {
            hzb_culler = VulkanHzbCuller::create(&device, hzb_cfg);
        } else {
            spdlog::warn("[cull] HZB occlusion culling DISABLED (GWS_NO_HZB)");
        }
        if (hzb_culler) {
            hzb_culler->set_depth_view(g_buffer->get_depth_view());
        }

        RenderGraphConfig graph_cfg{};
        graph_cfg.device           = &device;
        graph_cfg.g_buffer         = g_buffer.get();
        graph_cfg.lighting         = lighting.get();
        graph_cfg.shadow_map       = shadow_map.get();
        graph_cfg.post_processing  = post_processing.get();
        graph_cfg.transparent      = transparent.get();
        graph_cfg.occlusion_culler = nullptr;   // per-draw occlusion queries (hang hazard) stay OFF
        // HZB occlusion culling ENABLED (Stage 3.C). The prior disable was
        // because build_and_readback() was never called, so the CPU HZB held
        // garbage and dropped visible objects. With the pyramid now built each
        // frame (after Geometry), the AABB-vs-HZB test is conservative (samples
        // the FURthest depth over the footprint, treats near-plane straddles as
        // visible) with one frame of latency — standard, accepted popping.
        graph_cfg.hzb_culler       = hzb_culler.get();
        graph_cfg.width            = kW;
        graph_cfg.height           = kH;
        auto graph = VulkanRenderGraph::create(graph_cfg);
        if (!graph) {
            spdlog::error("VulkanRenderGraph::create failed");
            device.shutdown();
            glfwDestroyWindow(glfw_window);
            glfwTerminate();
            return 1;
        }
        // CPU-side frustum culling: skip draws whose AABB is outside the view
        // frustum. Default-off on the graph for backwards-compat, but for a
        // real editor session we want it on — it dramatically improves perf
        // on scenes with many off-screen objects.
        graph->set_frustum_culling_enabled(!stress_draw_all);
        if (stress_draw_all)
            spdlog::warn("--stress-draw-all: frustum culling OFF (benchmark mode)");
        spdlog::info("Deferred pipeline + render graph ready (frustum culling ON)");
        startup_phase("startup.meshes");

        // ----------------------------------------------------------------
        // Primitive mesh cache (one GPU mesh per MeshType; reused by every
        // entity that selects that primitive via MeshRendererComponent).
        // ----------------------------------------------------------------
        schizo::editor::PrimitiveMeshCache prim_cache;
        { GWS_PROFILE_ZONE("primitive_meshes.init"); prim_cache.initialize(&device); }
        schizo::editor::FoliageRenderer foliage_renderer;
        { GWS_PROFILE_ZONE("foliage.init"); foliage_renderer.initialize(&device); }
        // GPU-culled foliage (0.9.14): FOLIAGE_PATH=gpu, or GWS_FOLIAGE_GPU=1/0.
        std::unique_ptr<gws::renderer::gpu::GpuInstances> gpu_instances;
        bool gpu_foliage_frame = false;   // this frame's foliage went to gpu_instances
        gws::renderer::gpu::GpuInstances::Occlusion gpu_occlusion;   // this frame's HZB for the GPU cull (depth null: none)
        // Far grown trees as voxel bricks (0.9.15, GPU path): GWS_FOLIAGE_FAR=voxel/crown.
        if (const char* e = std::getenv("GWS_FOLIAGE_FAR")) foliage_renderer.voxel_far = std::string(e) != "crown";
        // GWS_FOLIAGE_VOXEL_PX / _VOXEL_START / _NEAR_PX: live switches, applied every frame
        // over these defaults (View > Debug switches).
        const float foliage_voxel_px_default    = foliage_renderer.voxel_switch_px;
        const float foliage_voxel_start_default = foliage_renderer.voxel_start_scale;
        const float foliage_near_px_default     = foliage_renderer.near_detail_px;
        {
            bool want = render_settings.foliage_gpu;
            if (const char* e = std::getenv("GWS_FOLIAGE_GPU")) want = e[0] == '1';
            if (want) {
                GWS_PROFILE_ZONE("foliage.gpu_instances");
                gpu_instances = gws::renderer::gpu::GpuInstances::create(&device);
                if (!gpu_instances || !g_buffer || !g_buffer->enable_gpu_instances(gpu_instances->draw_set_layout()) ||
                    (shadow_map && !shadow_map->enable_gpu_instances(gpu_instances->draw_set_layout()))) {
                    spdlog::warn("GPU foliage could not be set up; drawing foliage as draw items");
                    gpu_instances.reset();
                } else {
                    spdlog::info("Foliage: GPU-culled instances");
                }
            }
        }
        float     biome_fog_scale = 1.0f, biome_fog_weight = 0.0f;   // this frame's biome atmosphere (see foliage_draws)
        std::vector<glm::vec4> foliage_pushers;   // this frame's grass pushers in Play (xyz feet, w radius; 0.9.13)
        glm::vec3 biome_fog_color(0.0f);
        spdlog::info("Primitive meshes initialized (cube/plane/sphere/cylinder/capsule/pyramid)");
        startup_phase("startup.ui");

        // Material assets (.mat) — path → MaterialDesc, hot-reloaded when the
        // file changes on disk (edited here, in a text editor, or by another
        // copy of the editor).
        schizo::editor::MaterialAssetCache material_assets;

        // GPU materials, keyed by CONTENT rather than by entity. Fifty crates
        // sharing one material used to burn fifty descriptor sets holding
        // identical data against a pool of 64; now they share one set.
        schizo::editor::MaterialGpuCache mat_cache;

        // glTF asset cache. Lazily loads .gltf/.glb files referenced via
        // entity MeshComponent::mesh_path (set by drag-drop in the inspector).
        schizo::editor::AssetMeshCache asset_cache;

        // Per-entity skinned characters (SkinnedMeshComponent). Keyed by entity
        // so two characters animate independently; see skinned_actor_cache.h.
        schizo::editor::SkinnedActorCache skinned_actors;
        // What each gameplay-driven character is doing (for its clips).
        struct CharAnim {
            enum : int { Idle, Walk, Run, Crouch, CrouchWalk, Aim, Fire, Reload, Hit, Death, Draw,
                         WalkBack, StrafeLeft, StrafeRight, Jump, Fall, Land, Melee, MeleeIdle,
                         RunBack, StrafeRunLeft, StrafeRunRight, GetUpFaceUp, GetUpFaceDown, kStates };
            int  clip[kStates];
            CharAnim() { for (int& c : clip) c = -1; }
            // Which way the legs go (0 ahead, 1 back, 2 left, 3 right: kept until
            // clearly another), and the air: up or down, for how long, how fast it fell.
            int   dir = 0;
            bool  airborne = false, jumped = false;
            float air_time = 0.0f, fall_speed = 0.0f, land_left = 0.0f;
            std::string resolved_from, upper_from;
            const void* resolved_actor = nullptr;
            uint32_t shots = 0;
            bool fired_now = false, reload_now = false, reloading = false, staggered = false, dead = false;
            float pending = 0.0f;   // seconds not yet advanced (animation level of detail)
            bool look_resolved = false;   // its spine-to-head chain looked for (look_at)
            // Its velocity smoothed by a spring, and the spring's rate: the
            // acceleration it leans into (lean_into).
            glm::vec3 vel_s{0.0f}, acc_s{0.0f};
            bool vel_known = false;
            // The support hand on a held gun: the left arm's bones (-2: not looked
            // for yet), and how much the hand is on the gun (eased).
            int arm_l[3] = {-2, -1, -1};
            float support_w = 0.0f;
            bool hands_busy = false;   // reloading, a blade, dead: the clip's hands
            // Limp: its ragdoll (in the physics world of that serial), how long it
            // has lain still; frozen: the physics let go, the pose kept.
            // Locomotion warps this frame (stride, turn) along the clip's way.
            bool warp = false;
            glm::vec2 warp_dir{0.0f, 1.0f};
            float warp_stride = 1.0f, warp_turn = 0.0f;
            // Its animation graph (built from its Clips; rebuilt when they or its model change).
            schizo::editor::GameplayParams gp;
            std::string graph_from;
            const void* graph_actor = nullptr;
            std::string graph_said;   // (GWS_TEST_LOG_ANIM: the states last logged)
            bool graph_saved = false;
            // Knocked down (a blast): lying as a ragdoll, then getting up (a montage).
            bool knocked = false, getting_up = false;
            float knock_t = 0.0f, getup_left = 0.0f;
            glm::vec3 blast_at{0.0f};
            float blast_strength = 0.0f;
            bool blast_near = false;
            uint32_t ragdoll = 0;
            uint64_t ragdoll_world = 0;
            float ragdoll_still = 0.0f;
            bool limp = false, ragdoll_failed = false;
        };
        std::unordered_map<uint32_t, CharAnim> char_anim;
        // The gun seen in first person, one actor per model file.
        struct ViewModel {
            std::unique_ptr<schizo::editor::ImportedSkinnedActor> actor;
            bool tried = false;
            int  idle = -1, fire = -1, reload = -1, draw = -1;
        };
        std::unordered_map<std::string, ViewModel> viewmodels;
        // The weapon in the player's hand seen from outside (a third-person camera), one
        // actor per model file.
        std::unordered_map<std::string, std::unique_ptr<schizo::editor::ImportedSkinnedActor>> held_models;
        std::unordered_set<std::string> held_tried;
        struct {
            std::string weapon;
            bool reloading = false;
            float kick = 0.0f, bob = 0.0f, aim = 0.0f, pull = 0.0f;
            // The gun's life in the hands: time, the look it trails, a sprint, a crouch,
            // and the spring a jump or a landing sets going.
            float t = 0.0f, sprint = 0.0f, crouch = 0.0f, spring = 0.0f, spring_v = 0.0f, air_vy = 0.0f, air = 0.0f;
            glm::vec3 sway{0.0f};   // x offset (m), yaw and pitch (degrees)
        } vm_state;
        const schizo::editor::ImportedSkinnedActor* vm_drawn = nullptr;   // the first-person gun this frame (GWS_TEST_LOG_MOTION)
        // The gun is placed before Play moves the player this frame; it is put
        // back in front of the camera as drawn once it has moved (vm_local:
        // where it is held, in the camera's space).
        schizo::editor::ImportedSkinnedActor* vm_follow = nullptr;
        glm::mat4 vm_local(1.0f);
        // The player's own arms holding the gun in first person: a second copy
        // of the player's model, fixed to the eye, its head folded away, its
        // arms bent so its hands hold the gun where its third-person hands would.
        struct FpBody {
            std::unique_ptr<schizo::editor::ImportedSkinnedActor> actor;
            std::string path, clip_key;
            bool tried = false;
            int  aim = -1, fire = -1, reload = -1;
            int  head = -1, hand_r = -1, fore_r = -1, upper_r = -1, hand_l = -1, fore_l = -1, upper_l = -1;
        } fp_body;
        std::string fp_src_path, fp_src_clips;                 // the player's model this frame
        const schizo::ecs::WeaponDef* fp_def = nullptr;        // the gun it holds this frame (null: no arms)
        // Per frame: actors drawn only into shadows (the player's own model in
        // first person), drawn without a shadow (the first-person gun), and
        // drawn though they are no scene entity's (the first-person gun).
        std::unordered_set<const schizo::editor::ImportedSkinnedActor*> fp_hidden_actors, no_shadow_actors;
        // The first-person gun and arms: drawn without near-plane clipping.
        std::unordered_set<const schizo::editor::ImportedSkinnedActor*> view_actors;
        std::vector<schizo::editor::ImportedSkinnedActor*> extra_skinned;

        // Per-terrain-entity GPU mesh cache. Rebuilds a terrain's grid mesh
        // only when its heightmap version changes (each sculpt edit).
        schizo::editor::TerrainMeshCache terrain_cache;
        // Per-terrain-entity splat material cache (splatmap + 4 tiling layers).
        // Rebuilds when the splatmap / layer paths / tiling change.
        schizo::editor::TerrainGpuCache terrain_gpu_cache;

        // ---- HZB occlusion-cull state (persists across frames) ----
        // The CPU pyramid is one frame old, so the AABB test must use the
        // view-proj of the frame that BUILT it — testing with the current
        // camera against last frame's depth falsely culled anything newly
        // revealed by camera motion (the "objects vanish while moving" bug).
        // One pyramid per frame in flight (VulkanHzbCuller's readback slots):
        // each kept with the camera of the frame that built it. A frame tests
        // the newest pyramid that is FINISHED on the GPU, with that pyramid's
        // camera. (One shared buffer used to be read while the last frame was
        // still writing it, and tested with a camera it was not built from.)
        struct HzbSlot {
            glm::mat4 vp{1.0f};
            glm::vec3 pos{0.0f};
            glm::vec3 fwd{0.0f, 0.0f, -1.0f};
            bool      valid = false;
        };
        std::array<HzbSlot, VulkanHzbCuller::kReadbackSlots> hzb_slots{};
        auto hzb_invalidate = [&hzb_slots] { for (auto& s : hzb_slots) s.valid = false; };
        // Occlusion hysteresis: a draw must test occluded on TWO consecutive
        // frames before it's actually dropped (one grace frame absorbs
        // readback latency + test jitter). Keyed by mesh+submesh+position.
        // Two flat hash tables (hzb_streak.h), last frame's and this frame's,
        // swapped each frame; both keep their storage, so a steady scene
        // allocates nothing. Before: an unordered_map rebuilt every frame (a
        // node allocation per occluded draw), then a vector std::sort-ed every
        // frame -- ~1 ms once every draw was tested and ~17k came out occluded.
        gws::renderer::gpu::HzbStreakTable hzb_occluded_streak, hzb_next_streak;

        // ----------------------------------------------------------------
        // ImGui render pass: clears swapchain to dark gray, presents as PRESENT_SRC.
        // The 3D scene is displayed inside the viewport via ImGui::Image(), not as
        // a swapchain blit — so we start from UNDEFINED and clear each frame.
        // ----------------------------------------------------------------
        VkAttachmentDescription imgui_color_attachment{};
        imgui_color_attachment.format         = swapchain->get_format();
        imgui_color_attachment.samples        = VK_SAMPLE_COUNT_1_BIT;
        imgui_color_attachment.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
        imgui_color_attachment.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
        imgui_color_attachment.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        imgui_color_attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        imgui_color_attachment.initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
        imgui_color_attachment.finalLayout    = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

        VkAttachmentReference imgui_color_ref{};
        imgui_color_ref.attachment = 0;
        imgui_color_ref.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        VkSubpassDescription imgui_subpass{};
        imgui_subpass.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
        imgui_subpass.colorAttachmentCount = 1;
        imgui_subpass.pColorAttachments    = &imgui_color_ref;

        VkSubpassDependency imgui_dep{};
        imgui_dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
        imgui_dep.dstSubpass    = 0;
        imgui_dep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        imgui_dep.srcAccessMask = 0;
        imgui_dep.dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        imgui_dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo imgui_rp_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        imgui_rp_info.attachmentCount = 1;
        imgui_rp_info.pAttachments    = &imgui_color_attachment;
        imgui_rp_info.subpassCount    = 1;
        imgui_rp_info.pSubpasses      = &imgui_subpass;
        imgui_rp_info.dependencyCount = 1;
        imgui_rp_info.pDependencies   = &imgui_dep;

        VkRenderPass imgui_render_pass = VK_NULL_HANDLE;
        if (vkCreateRenderPass(device.get_device(), &imgui_rp_info, nullptr,
                               &imgui_render_pass) != VK_SUCCESS) {
            spdlog::error("Failed to create ImGui render pass");
            device.shutdown();
            glfwDestroyWindow(glfw_window);
            glfwTerminate();
            return 1;
        }

        // One framebuffer per swapchain image
        std::vector<VkFramebuffer> imgui_framebuffers(swapchain->get_image_count());
        for (uint32_t i = 0; i < swapchain->get_image_count(); ++i) {
            VkImageView views[] = { swapchain->get_image_view(i) };
            VkFramebufferCreateInfo fb_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fb_info.renderPass      = imgui_render_pass;
            fb_info.attachmentCount = 1;
            fb_info.pAttachments    = views;
            fb_info.width           = swapchain->get_width();
            fb_info.height          = swapchain->get_height();
            fb_info.layers          = 1;
            vkCreateFramebuffer(device.get_device(), &fb_info, nullptr,
                                &imgui_framebuffers[i]);
        }
        spdlog::info("ImGui render pass + framebuffers created");

        // ----------------------------------------------------------------
        // ImGuiVulkan (owns ImGui context, GLFW + Vulkan backends)
        // ----------------------------------------------------------------
        auto imgui = ImGuiVulkan::create(&device, graph.get(), glfw_window,
                                         kW, kH, imgui_render_pass);
        if (!imgui) {
            spdlog::error("ImGuiVulkan::create failed");
            device.shutdown();
            glfwDestroyWindow(glfw_window);
            glfwTerminate();
            return 1;
        }
        // Game windows never touch editor.ini (they draw no docked layout and
        // must not clobber the editor's persisted one).
        ImGui::GetIO().IniFilename = game_window_mode ? nullptr : "editor.ini";
        // A --frames run is automation (smoke tests, measurements): it reads the
        // user's layout, so the viewport is the size they actually work at, but
        // never writes it back. It used to save editor.ini on every exit --
        // into the project folder of whoever ran a benchmark against it.
        if (frame_limit > 0) LeaveClipboardAlone();
        if (frame_limit > 0 && !game_window_mode) {
            // GWS_EDITOR_INI=<file> (scenario_run): the layout from this copy,
            // so a panel the user moves since does not change the viewport a
            // scenario's baseline was taken at. A copy not there yet is made
            // from the project's editor.ini first.
            if (const char* ini = std::getenv("GWS_EDITOR_INI"); ini && *ini) {
                std::error_code iec;
                if (!std::filesystem::exists(ini) && std::filesystem::exists("editor.ini"))
                    std::filesystem::copy_file("editor.ini", ini, iec);
                ImGui::LoadIniSettingsFromDisk(ini);
                spdlog::info("[perf] layout from {}", ini);
            } else {
                ImGui::LoadIniSettingsFromDisk("editor.ini");
            }
            ImGui::GetIO().IniFilename = nullptr;
        }
        spdlog::info("ImGuiVulkan initialized");
        startup_phase("startup.editor");

        // ----------------------------------------------------------------
        // Per-frame synchronisation (double-buffered)
        // ----------------------------------------------------------------
        constexpr uint32_t kMaxFrames = 2;
        static const bool shots_async = std::getenv("GWS_TEST_SHOTS_ASYNC") != nullptr;
        SwapchainCapture async_caps[kMaxFrames] = {};
        uint32_t         async_cap_frame[kMaxFrames] = {};
        std::vector<HeldShot> held_shots;
        FlickerRecorder flicker;
        if (const char* fd = std::getenv("GWS_FLICKER_DIR"); fd && *fd) {
            flicker.dir = fd;
            spdlog::info("[flicker] recording the last {} frames; F10 writes them to {}", FlickerRecorder::kRing, flicker.dir);
        }
        struct { float cam[6] = {}; uint32_t draws = 0, drawn = 0, why[4] = {}; int pyramid = -1; bool fast = false; } rec_now;
        VkCommandBuffer frame_cmds[kMaxFrames]    = {};
        VkSemaphore     acquire_sems[kMaxFrames]  = {};
        VkFence         frame_fences[kMaxFrames]  = {};
        // The semaphore a submit signals and the present waits on is per
        // SWAPCHAIN IMAGE, not per frame in flight. A frame's fence proves its
        // submit finished, not that the presentation engine has consumed the
        // present's wait -- so a per-frame semaphore could be signalled again
        // while that wait was still pending (VUID-vkQueueSubmit-
        // pSignalSemaphores-00067, reported on every run). An image cannot be
        // acquired again until its previous present is done, which covers it.
        // Grown, never shrunk, when a recreated swapchain has more images, so
        // no semaphore a present might still wait on is ever destroyed early.
        std::vector<VkSemaphore> present_sems;
        auto ensure_present_sems = [&](uint32_t image_count) {
            VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            while (present_sems.size() < image_count) {
                VkSemaphore sem = VK_NULL_HANDLE;
                vkCreateSemaphore(device.get_device(), &ci, nullptr, &sem);
                present_sems.push_back(sem);
            }
        };
        ensure_present_sems(swapchain->get_image_count());

        VkCommandBufferAllocateInfo cmd_alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cmd_alloc.commandPool        = device.get_command_pool();
        cmd_alloc.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmd_alloc.commandBufferCount = kMaxFrames;
        vkAllocateCommandBuffers(device.get_device(), &cmd_alloc, frame_cmds);

        VkSemaphoreCreateInfo sem_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkFenceCreateInfo     fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (uint32_t i = 0; i < kMaxFrames; ++i) {
            vkCreateSemaphore(device.get_device(), &sem_info, nullptr, &acquire_sems[i]);
            vkCreateFence(device.get_device(), &fence_info, nullptr, &frame_fences[i]);
        }
        uint32_t current_frame = 0;
        // GWS_TEST_GPU_SPAN=<file>: two timestamps a frame -- the first and the last
        // command of its command buffer -- written per frame with the CPU's own
        // times: when the GPU starts and ends each frame, and the gaps between.
        static const char* gpu_span_path = std::getenv("GWS_TEST_GPU_SPAN");
        VkQueryPool span_pool = VK_NULL_HANDLE;
        uint64_t    span_frame[kMaxFrames] = {};
        double      span_submit_ms[kMaxFrames] = {};
        uint32_t    span_skinned[kMaxFrames] = {};
        double      span_period_ns = 1.0;
        std::ofstream span_csv;
        if (gpu_span_path) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType  = VK_QUERY_TYPE_TIMESTAMP;
            qi.queryCount = kMaxFrames * 6;
            vkCreateQueryPool(device.get_device(), &qi, nullptr, &span_pool);
            VkPhysicalDeviceProperties pp{};
            vkGetPhysicalDeviceProperties(device.get_physical_device(), &pp);
            span_period_ns = pp.limits.timestampPeriod;
            span_csv.open(gpu_span_path, std::ios::trunc);
            span_csv << "frame,submit_cpu_ms,gpu_start_ms,gpu_end_ms,gpu_scene_start_ms,gpu_scene_end_ms,gpu_first_skin_ms,gpu_all_skin_ms,skinned\n";
        }

        // ----------------------------------------------------------------
        // Viewport texture — register post-processing output with ImGui
        // CRITICAL FIX #6: Validate post-processing before using its output
        // ----------------------------------------------------------------
        VkDescriptorSet viewport_ds = VK_NULL_HANDLE;
        if (post_processing) {
            viewport_ds = ImGui_ImplVulkan_AddTexture(
                post_processing->get_output_image(),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        } else {
            spdlog::warn("Post-processing not initialized - viewport texture will be null");
        }

        // ----------------------------------------------------------------
        // Editor scene + UI state
        // ----------------------------------------------------------------
        schizo::editor::EditorScene editor_scene;
        EditorState editor_state;
        editor_state.viewport_camera.SetViewDistance(render_settings.editor_view_distance);
        editor_state.editor_scene       = &editor_scene;
        editor_state.viewport_texture_id = viewport_ds;
        editor_state.window             = glfw_window;
        editor_state.is_game            = game_window_mode;
        schizo::editor::live_panel().init(&device);

        // ----------------------------------------------------------------
        // Scene render size follows the Viewport panel (F1)
        // ----------------------------------------------------------------
        // The 3D targets were sized to the whole window, and ImGui::Image()
        // shrank the result into the docked Viewport panel -- on the default
        // layout ~3.7x the pixels that panel shows, every one of them paid
        // for by every screen-sized pass (MyGame GPU 5.2 -> 2.2 ms at the
        // panel's size). Every size-dependent pass resizes IN PLACE, so the
        // pointers the render graph and the editor hold stay valid; only image
        // views change, and they are handed on here. GWS_NO_VIEWPORT_RESIZE=1
        // keeps the old window-sized targets (A/B).
        uint32_t scene_w = kW, scene_h = kH;
        auto resize_scene = [&](uint32_t w, uint32_t h) {
            const auto t0 = std::chrono::steady_clock::now();
            { GWS_PROFILE_ZONE("resize.wait_idle"); vkDeviceWaitIdle(device.get_device()); }
            schizo::editor::live_panel().on_resize();  // its before picture no longer fits
            { GWS_PROFILE_ZONE("resize.graph"); graph->resize(w, h); }   // G-buffer, lighting, post-processing
            { GWS_PROFILE_ZONE("resize.ssao"); if (ssao) ssao->resize(w, h); }
            { GWS_PROFILE_ZONE("resize.vxao"); if (vxao) vxao->resize(w, h); }
            const VkImageView hdr   = lighting->get_output_view();
            const VkImageView depth = g_buffer->get_depth_view();
            if (transparent) {
                transparent->resize(hdr, depth, w, h);
                transparent->set_scene_source(lighting->get_output_image());
            }
            std::optional<gws::profile::ScopedZone> rz(std::in_place, "resize.passes");
            if (particles_pass)   particles_pass->resize(hdr, depth, w, h);
            if (ssr) {
                const bool half = std::getenv("GWS_SSR_HALF") != nullptr;
                ssr->resize(hdr, half ? w / 2 : w, half ? h / 2 : h);
            }
            if (volumetric_light) volumetric_light->resize(hdr, w, h);
            if (froxel_fog)       froxel_fog->resize(hdr, w, h);
            if (ddgi)             ddgi->resize(hdr, w, h);
            if (clouds)           clouds->resize(hdr, w, h);
            if (water_pass) {     water_pass->resize(hdr, w, h);
                                  water_pass->set_scene_image(lighting->get_output_image()); }
            if (hzb_culler)       hzb_culler->resize(depth, w, h);
            hzb_invalidate();                          // no pyramid at this size yet

            // Hand the new views on.
            rz.reset();
            hand_on_ao();
            // The caustics' screen buffer follows the size -- remade only now, after the SSAO
            // hand-over (whose descriptor rewrite still names the old one), and told to the
            // lighting at once.
            if (caustics) caustics->set_screen(depth, w, h);
            hand_on_caustics();
            post_processing->set_scene_depth(depth);
            post_processing->set_input_image(hdr);
            if (clouds && ssr)
                ssr->set_cloud_sky(clouds->get_cloud_sky_view(), clouds->get_cloud_sky_sampler());
            g_buffer->set_graph_pipeline(editor_state.material_pipeline);   // kept across the rebuild

            if (viewport_ds != VK_NULL_HANDLE) ImGui_ImplVulkan_RemoveTexture(viewport_ds);
            viewport_ds = ImGui_ImplVulkan_AddTexture(post_processing->get_output_image(),
                                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            editor_state.viewport_texture_id = viewport_ds;

            spdlog::info("[perf] scene targets {}x{} -> {}x{} (follows the Viewport panel; {:.0f} ms)",
                         scene_w, scene_h, w, h,
                         std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - t0).count());
            scene_w = w; scene_h = h;
        };
        static const bool no_viewport_resize = std::getenv("GWS_NO_VIEWPORT_RESIZE") != nullptr;
        // GWS_TEST_RESIZE="WxH@F[,WxH@F...]" (automation): force those sizes at
        // those frames, instead of following the panel.
        std::vector<std::pair<int, glm::uvec2>> test_resizes;
        if (const char* tr = std::getenv("GWS_TEST_RESIZE")) {
            std::string spec(tr);
            size_t pos = 0;
            while (pos < spec.size()) {
                const size_t end = spec.find(',', pos);
                const std::string item = spec.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
                unsigned tw = 0, th = 0; int tf = 0;
                if (std::sscanf(item.c_str(), "%ux%u@%d", &tw, &th, &tf) == 3 && tw >= 16 && th >= 16)
                    test_resizes.push_back({tf, glm::uvec2(tw, th)});
                if (end == std::string::npos) break;
                pos = end + 1;
            }
        }
        uint32_t pending_w = 0, pending_h = 0;
        int      pending_frames = 0;

        // Recent-projects list for the launcher (from the user config dir).
        schizo::project::ProjectsRegistry projects_registry;
        projects_registry.load();

        g_editor_state = &editor_state;
        editor_state.undo_redo_manager.SetOpenEdits([&editor_state] { FinishEdits(editor_state); },
                                                    [&editor_state] { DropEdits(editor_state); });
        glfwSetDropCallback(glfw_window, DropCallback);
        g_prev_scroll_callback = glfwSetScrollCallback(glfw_window, ScrollCallback);
        // A --frames run takes no real mouse: whoever is using the computer would
        // change the run. Its own clicks go to ImGui directly (AddMousePosEvent),
        // so they still arrive; what polls GLFW checks ignore_real_mouse.
        const bool ignore_real_mouse = frame_limit > 0;
        if (ignore_real_mouse) {
            glfwSetCursorPosCallback(glfw_window, nullptr);
            // ImGui polls the real cursor itself while the window has the focus and
            // no mouse is "in" it: tell it the mouse is in, then that it is nowhere.
            if (auto enter = glfwSetCursorEnterCallback(glfw_window, nullptr)) enter(glfw_window, GLFW_TRUE);
            ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            glfwSetMouseButtonCallback(glfw_window, nullptr);
            glfwSetScrollCallback(glfw_window, nullptr);
            glfwSetDropCallback(glfw_window, nullptr);
        }
        editor_state.script_ctx.ignore_real_mouse = ignore_real_mouse;

        // One-time dock-layout migration. editor.ini persists the dock layout,
        // but a layout saved before a panel existed (e.g. Terminal / Output)
        // won't place that panel — it floats. Bump kDockLayoutVersion whenever
        // the docked-panel set changes: on a version mismatch we force one
        // rebuild of the default arrangement, which ImGui then persists so
        // later launches restore it (with the user's splitter sizes).
        {
            int saved = 0;
            if (std::ifstream vf{"editor_layout.version"}) vf >> saved;
            // Only REQUEST the rebuild here. The version stamp is written after
            // the rebuilt layout is actually persisted (in the dockspace block),
            // so a crash before that re-triggers the migration next launch
            // rather than stranding new panels as floating windows.
            if (saved != kEditorDockLayoutVersion)
                editor_state.request_reset_layout = true;
        }

        // The inspector's material panel edits .mat assets through this cache;
        // main() owns it (it also drives the reload poll and the GPU cache built
        // from it), so the panel borrows rather than owns.
        editor_state.material_assets = &material_assets;

        editor_state.asset_browser  = std::make_unique<schizo::editor::AssetBrowserPanel>();
        // Double-clicking a .scene in the browser loads it.
        editor_state.asset_browser->on_open_scene =
            [&editor_state](const std::string& p) { OpenScene(editor_state, p); };
        editor_state.asset_browser->on_moved =
            [&editor_state](const std::filesystem::path& from, const std::filesystem::path& to) { FollowMovedFile(editor_state, from, to); };
        // Double-clicking a document opens it in its editor. False: it has none here, and
        // the system opens it.
        editor_state.asset_browser->on_open_document =
            [&editor_state](const schizo::editor::AssetEntry& e) { return OpenDocument(editor_state, e.abs_path, e.rel_path); };

        // Dragging a hierarchy entity onto the browser saves it, and every
        // descendant, as a .prefab. The browser hands over the destination
        // folder and knows nothing else about it: resolving an id to an entity
        // is the scene's business, not a file panel's.
        editor_state.asset_browser->on_drop_entity =
            [&editor_state](uint32_t entity_id, const std::string& dest_dir) -> std::string {
                const auto scn = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr;
                return scn ? SaveAsPrefab(editor_state, scn->GetEntityById(entity_id), dest_dir) : std::string();
            };

        // Clicking an asset shows it in the Inspector, and drops the entity
        // selection so the two cannot both claim the panel.
        editor_state.asset_browser->on_select_asset =
            [&editor_state](const schizo::editor::AssetEntry& e) {
                editor_state.asset_inspector.Select(e.abs_path, e.rel_path, e.type);
                editor_state.selected_entity_id  = 0;
                editor_state.prev_selected_entity = 0;
            };
        editor_state.material_editor = std::make_unique<schizo::editor::MaterialEditorPanel>();
        editor_state.asset_import_dialog = std::make_unique<schizo::editor::AssetImportDialog>();
        editor_state.scene_playback_manager = std::make_unique<schizo::editor::ScenePlaybackManager>();
        // Play floats and swims on the waves as drawn (W5.2).
        if (water_pass)
            editor_state.scene_playback_manager->SetWaveOffset(
                [wp = water_pass.get()](const glm::vec2& p) { return wp->surface_offset(p); });
        editor_state.character_panel = std::make_unique<schizo::editor::CharacterControllerPanel>();
        editor_state.ability_panel   = std::make_unique<schizo::editor::AbilitySystemPanel>();
        editor_state.network_panel   = std::make_unique<schizo::editor::NetworkSystemPanel>();
        // .vfx hot reload (4.3): the emitter cache registers a watch per asset
        // and drains settled edits at the top of its own update().
        editor_state.particles.set_watcher(&editor_state.vfx_watcher);
        spdlog::info("Editor state and panels initialized");
        startup_phase("startup.scene");

        // Custom scripts (Stage 12): register language backends + bind the
        // engine API table (entity/transform, input, spawn, physics, render,
        // audio) that every backend marshals onto.
        {
        GWS_PROFILE_ZONE("scripts.register_hosts");
        editor_state.script_system.register_host(".py",
            schizo::editor::make_python_host());
        if (auto cpp_host = schizo::editor::make_cpp_host()) {
            editor_state.script_system.register_host(".cpp", std::move(cpp_host));
            editor_state.script_system.register_host(".cc",
                schizo::editor::make_cpp_host());
        }
        if (auto cs_host = schizo::editor::make_cs_host())
            editor_state.script_system.register_host(".cs", std::move(cs_host));
        // Logic graphs: a ".lgraph" visual script on a Script component runs
        // through the same lifecycle as the text backends.
        editor_state.script_system.register_host(".lgraph",
            schizo::editor::make_logic_host());
        schizo::editor::bind_editor_script_api(editor_state.script_api,
                                               &editor_state.script_ctx);
        spdlog::info("[script] backends registered: .py (Python/pocketpy), "
                     ".cpp/.cc (native C++ via g++), .cs (C#/.NET), "
                     ".lgraph (Logic Graph)");
        }

        // Editor extensions (Phase 4.8): the same three backends, separate
        // instances -- a VM shared with gameplay scripts would let one clobber
        // the other's globals.
        {
        GWS_PROFILE_ZONE("extensions.register_hosts");
        editor_state.extensions.register_host(".py", schizo::editor::make_python_host());
        if (auto ext_cpp = schizo::editor::make_cpp_host())
            editor_state.extensions.register_host(".cpp", std::move(ext_cpp));
        if (auto ext_cs = schizo::editor::make_cs_host())
            editor_state.extensions.register_host(".cs", std::move(ext_cs));
        }
        {
            auto& ectx      = editor_state.extension_ctx;
            ectx.commands   = &editor_state.commands;
            ectx.extensions = &editor_state.extensions;
            // Selection and status as callables, so this header never has to
            // know what EditorState is.
            ectx.get_selection = [&editor_state] { return editor_state.selected_entity_id; };
            ectx.set_selection = [&editor_state](uint32_t e) {
                editor_state.selected_entity_id = e;
            };
            ectx.set_status = [&editor_state](const std::string& m) {
                editor_state.set_status(m);
            };
            schizo::editor::bind_editor_script_api(editor_state.extension_api, &ectx);
        }

        // ----------------------------------------------------------------
        // Populate default base scene — light + ground only. The user adds
        // additional entities via the Scene Hierarchy "+ Add Entity" menu.
        // ----------------------------------------------------------------
        {
            GWS_PROFILE_ZONE("scene.default_base");
            auto scene = editor_scene.GetScene();
            if (scene && !standalone_game_mode) {   // a game opens its own scene at once
                schizo::scene::EntityFactory::CreateDirectionalLight(scene);

                // Ground already gets a static box collider from CreatePlane.
                schizo::scene::EntityFactory::CreatePlane(scene, "Ground", 10.0f, 10.0f,
                    glm::vec4(0.45f, 0.45f, 0.45f, 1.0f));

                // Two cubes — CreateCube already gives them a Box collider; flag
                // it DYNAMIC so they fall + land on the ground when you press
                // Play (Stage-4 Jolt physics demo).
                auto make_dynamic = [](const std::shared_ptr<schizo::scene::Entity>& e) {
                    if (auto col = e->GetComponent<schizo::scene::ColliderComponent>()) {
                        col->SetDynamic(true);
                        col->SetMass(1.0f);
                    }
                };
                auto parent_cube = schizo::scene::EntityFactory::CreateCube(scene);
                parent_cube->SetName("Parent_Cube");
                parent_cube->GetTransform()->SetLocalPosition(glm::vec3(0.0f, 4.0f, 0.0f));
                make_dynamic(parent_cube);

                auto child_cube = schizo::scene::EntityFactory::CreateCube(scene);
                child_cube->SetName("Falling_Cube");
                child_cube->GetTransform()->SetLocalPosition(glm::vec3(0.6f, 7.0f, 0.3f));
                make_dynamic(child_cube);

                // A dynamic CUSTOM-MESH collider (uses the convex-hull path —
                // Jolt triangle meshes are static-only). Falls + lands like the
                // cubes when you press Play.
                auto mesh_cube = scene->CreateEntity("MeshCube");
                mesh_cube->GetTransform()->SetLocalPosition(glm::vec3(2.5f, 5.5f, -1.0f));
                mesh_cube->SetMesh("../../assets/test_cooked/cube3d.obj");  // visual + collider source
                {
                    auto col = mesh_cube->AddComponent<schizo::scene::ColliderComponent>(
                        schizo::scene::ColliderShape::Mesh);
                    col->SetDynamic(true);
                    col->SetMass(1.0f);
                }

                // A small water pool off to the side (terrain expansion demo).
                if (auto water = scene->CreateEntity("Water Pool")) {
                    water->GetTransform()->SetLocalPosition(glm::vec3(12.0f, 0.35f, 0.0f));
                    if (auto wc = water->AddComponent<schizo::scene::WaterComponent>())
                        wc->SetSize(glm::vec2(14.0f, 10.0f));
                }

                // Stage 4: a "Player" (capsule collider + cameras) so Play works
                // out of the box — it becomes a Jolt CharacterVirtual.
                schizo::scene::EntityFactory::CreatePlayer(scene, "Player",
                    glm::vec3(-2.5f, 1.0f, 0.0f));

                spdlog::info("Default scene: {} entities (player + 2 dynamic cubes + ground)",
                             scene->GetEntityCount());

                // One-time headless self-check of the MIGRATED play-mode physics:
                // run the play manager (which builds a Jolt world from the scene's
                // colliders + a CharacterVirtual player) and confirm a dynamic
                // cube actually falls. StopPlayback restores the scene so the user
                // presses Play on a clean state.
                // GWS_SELF_CHECKS=1 only (0.9.36): it built and stepped a physics
                // world in every start, for a scene the project's replaces.
                if (editor_state.scene_playback_manager && ::gws::live::on(::gws::live::SelfChecks)) {
                    GWS_PROFILE_ZONE("self_check.physics");
                    const float cy0 = parent_cube->GetTransform()->GetWorldPosition().y;
                    const float my0 = mesh_cube->GetTransform()->GetWorldPosition().y;
                    if (editor_state.scene_playback_manager->StartPlayback(scene)) {
                        for (int i = 0; i < 90; ++i)
                            editor_state.scene_playback_manager->Update(1.0f / 60.0f);
                        const float cy1 = parent_cube->GetTransform()->GetWorldPosition().y;
                        const float my1 = mesh_cube->GetTransform()->GetWorldPosition().y;
                        spdlog::info("Stage 4 play-mode physics (Jolt) self-check: box y {:.2f}->{:.2f} ({}), "
                                     "MESH-collider y {:.2f}->{:.2f} ({})",
                                     cy0, cy1, (cy1 < cy0 - 1.0f) ? "fell OK" : "CHECK",
                                     my0, my1, (my1 < my0 - 1.0f) ? "fell OK (convex hull)" : "CHECK");
                        editor_state.scene_playback_manager->StopPlayback();
                    }
                }

                // ----------------------------------------------------------------
                // Stage 2 cook->runtime loop — live verification on real cooked
                // content. Find a cooked scene bundle next to the editor, load it
                // via mmap (NO source .obj/.gltf parse), log what came through,
                // and drop one entity into the scene so it renders in the
                // viewport (proves "cooked scene loads via mmap with no runtime
                // parse"; the precomputed LOD chain becomes the runtime LODs).
                // ----------------------------------------------------------------
                {
                    namespace fs = std::filesystem;
                    std::string pak_path;
                    uintmax_t   best_size = 0;
                    const char* dirs[] = { "cooked", "bin/cooked", "../cooked", "assets/cooked" };
                    for (const char* d : dirs) {
                        std::error_code ec;
                        if (!fs::is_directory(d, ec)) continue;
                        for (const auto& e : fs::directory_iterator(d, ec)) {
                            if (!e.is_regular_file()) continue;
                            const std::string p = e.path().string();
                            if (p.size() < 4 || p.substr(p.size() - 4) != ".pak") continue;
                            if (p.find(".tex.pak") != std::string::npos) continue;  // textures
                            const uintmax_t sz = fs::file_size(e.path(), ec);
                            if (pak_path.empty() || sz < best_size) { pak_path = p; best_size = sz; }
                        }
                        if (!pak_path.empty()) break;
                    }

                    if (pak_path.empty()) {
                        spdlog::info("Stage 2 cook->runtime: no cooked .pak found "
                                     "(run tools/assetcook) — skipping live load");
                    } else {
                        schizo::editor::CookedSceneStats st;
                        if (schizo::editor::inspect_cooked_pak(pak_path, st)) {
                            spdlog::info("Stage 2 cook->runtime OK: '{}' mmap-loaded with NO source "
                                         "parse -> {} mesh(es), {} material(s), {} node(s), {} verts; "
                                         "first mesh: LOD0 {} idx, {} LOD tiers, {} meshlets; "
                                         "albedo tex linked {}/{} resolved-by-GUID",
                                         pak_path, st.mesh_count, st.material_count, st.node_count,
                                         st.total_vertices, st.lod0_indices, st.lod_tiers, st.meshlets,
                                         st.resolved_textures, st.linked_textures);

                            // Spawn a visible entity referencing the bundle. The
                            // AssetMeshCache loads the .pak through the same path
                            // as any mesh, so this renders without special-casing.
                            auto ent = scene->CreateEntity("CookedMesh (Stage 2 .pak)");
                            ent->SetMesh(pak_path);
                            const glm::vec3 ext    = st.bounds_max - st.bounds_min;
                            const glm::vec3 center = 0.5f * (st.bounds_min + st.bounds_max);
                            const float maxext = std::max({ ext.x, ext.y, ext.z, 1e-3f });
                            const float s = (maxext > 6.0f) ? (4.0f / maxext) : 1.0f;
                            ent->GetTransform()->SetLocalScale(glm::vec3(s));
                            ent->GetTransform()->SetLocalPosition(
                                glm::vec3(-4.0f, 1.0f, 0.0f) - center * s);
                            spdlog::info("Stage 2 cook->runtime: spawned '{}' from cooked bundle "
                                         "(scale {:.3f}) — visible in viewport at x=-4", ent->GetName(), s);
                        } else {
                            spdlog::warn("Stage 2 cook->runtime: '{}' is not a loadable scene bundle",
                                         pak_path);
                        }
                    }
                }

                // ----------------------------------------------------------------
                // Stage 2.3 stream-ready check: if a cooked virtual texture (.vt)
                // exists, memory-map it and page ONE tile zero-copy — proving the
                // tiled, page-aligned format streams with no parse (the Stage-8
                // virtual-texture streamer builds on exactly this).
                // ----------------------------------------------------------------
                {
                    namespace fs = std::filesystem;
                    std::string vt_path;
                    const char* vdirs[] = { "cooked", "bin/cooked", "../cooked", "assets/cooked" };
                    for (const char* d : vdirs) {
                        std::error_code ec;
                        if (!fs::is_directory(d, ec)) continue;
                        for (const auto& e : fs::directory_iterator(d, ec)) {
                            if (!e.is_regular_file()) continue;
                            const std::string p = e.path().string();
                            if (p.size() >= 3 && p.substr(p.size() - 3) == ".vt") { vt_path = p; break; }
                        }
                        if (!vt_path.empty()) break;
                    }
                    if (!vt_path.empty()) {
                        schizo::assets::MappedFile vf;
                        schizo::assets::CookedVTView vv;
                        if (vf.open(vt_path) && vv.open(vf.data(), vf.size())) {
                            uint32_t tsz = 0;
                            const uint8_t* tile0 = vv.tile(0, 0, 0, tsz);
                            const bool aligned = tile0 &&
                                (vv.tiles[0].offset % vv.header->page_align == 0);
                            spdlog::info("Stage 2.3 virtual texture: mmap'd '{}' -> {}x{}, {} mips, "
                                         "{} {}-px tiles; paged tile(0,0,0) = {} B zero-copy, "
                                         "page-aligned {}",
                                         vt_path, vv.header->width, vv.header->height,
                                         vv.header->mip_count, vv.header->tile_count,
                                         vv.header->tile_texels, tsz, aligned ? "OK" : "FAIL");
                        }
                    }
                }
            }
        }

        // ----------------------------------------------------------------
        // Engine foundation online (Master Plan Stage 0/1)
        // ----------------------------------------------------------------
        // Work-stealing job system (idle workers park, so no CPU spin).
        { GWS_PROFILE_ZONE("jobs.init"); gws::jobs::JobSystem::instance().init(); }
        const unsigned kJobWorkers = gws::jobs::JobSystem::instance().worker_count();
        // Register the core POD components with reflection (so they're
        // serialisable / inspectable as the ECS migration proceeds).
        { GWS_PROFILE_ZONE("ecs.register_components"); schizo::ecs::register_core_components(); }
        // Per-frame transient allocator: double-buffered, one arena PER
        // worker (lock-free). reset() at the top of every frame.
        gws::memory::FrameAllocator frame_allocator(8u * 1024u * 1024u, kJobWorkers);
        // Surface the frame allocator in the Stage 14 memory profiler (N3): a
        // linear arena, so used/reserved occupancy with zero fragmentation.
        gws::memory::ScopedAllocatorProbe frame_alloc_probe(
            "frame (transient)", [&frame_allocator]() {
                gws::memory::AllocationStats st;
                st.total_allocated = frame_allocator.total_used();
                st.total_reserved  = static_cast<size_t>(frame_allocator.current().capacity()) *
                                     frame_allocator.worker_count();
                st.peak_used       = st.total_allocated;
                st.allocation_count = 0;
                st.fragmentation    = 0;  // bump allocator — no external fragmentation
                return st;
            });
        spdlog::info("Engine foundation online: {} job workers, frame allocator {} MiB x2 per worker",
                     kJobWorkers, 8);

        // ----------------------------------------------------------------
        // Stage 6 audio: open the playback device. Per-entity AudioSource /
        // AudioListener components are driven each frame by EditorAudioDriver;
        // the listener defaults to the editor camera when no AudioListener
        // entity is active.
        // ----------------------------------------------------------------
        // Per-pass GPU timestamps (performance audit F2). The render graph times
        // its five render-pass stages; every compute pass dispatched BETWEEN them
        // -- SSAO, SSR, DDGI, clouds, volumetric light, froxel fog, water -- was
        // timed by nothing at all, and the profiler total was the sum of only what
        // it had been handed. One name-keyed system now covers the whole frame.
        engine::vulkan::GpuZones gpu_zones;
        {
            GWS_PROFILE_ZONE("gpu_zones.init");
            gpu_zones.init(device.get_physical_device(), device.get_device(),
                           device.get_graphics_queue_family());
            gpu_zones.enable_calibration(device.get_device(), device.has_calibrated_timestamps());
            gpu_zones.enable_stats(device.get_device(), device.has_pipeline_statistics());
        }
        uint64_t gpu_frame = 0;   // ring index for the timestamp pool

        gws::audio::AudioEngine audio;
        if (![&] { GWS_PROFILE_ZONE("audio.init"); return audio.init(); }())
            spdlog::warn("[audio] no playback device available — audio disabled");

        // Drives every entity's AudioSource/AudioListener component from the OOP
        // scene each frame (clip decode-on-first-play + per-entity voice map).
        schizo::editor::EditorAudioDriver audio_driver(audio);

        // The Inspector needs the bus names to offer routing, so it gets the
        // engine the same way it gets the ECS bridge.
        editor_state.audio = &audio;

        if (::gws::live::on(::gws::live::SelfChecks)) {
            // One-time live self-check that the parallel path works end-to-end
            // in the real build (not just standalone tests). GWS_SELF_CHECKS=1.
            GWS_PROFILE_ZONE("self_check.parallel_for");
            constexpr size_t kSelfCheckN = 100000;
            std::atomic<long long> sum{0};
            gws::jobs::JobSystem::instance().parallel_for(0, kSelfCheckN, [&](size_t i) {
                sum.fetch_add(static_cast<long long>(i), std::memory_order_relaxed);
            });
            const long long expected =
                static_cast<long long>(kSelfCheckN - 1) * kSelfCheckN / 2;
            spdlog::info("parallel_for self-check: sum={} expected={} -> {}",
                         sum.load(), expected, sum.load() == expected ? "OK" : "FAIL");
        }

        // First OOP->ECS migration step (Stage 1.4): a non-authoritative shadow
        // world, refreshed from the scene each frame, that runs the
        // transform -> LocalToWorld system on the job system. Rendering still
        // reads the OOP scene, so this can't change what's drawn — it proves
        // the ECS data path runs live on real scene data.
        schizo::editor::EcsSceneBridge ecs_bridge;
        editor_state.ecs_bridge = &ecs_bridge;   // inspector authors gameplay components on it
        editor_scene.SetEcsBridge(&ecs_bridge);  // scene save/load persist the .gameplay sidecar (F3)
        { GWS_PROFILE_ZONE("ecs.seed_demo_content"); ecs_bridge.seed_demo_content(); }   // so Inventory/Equipment have real items to test with
        {   // F5: load any author-written .items data files into the item catalog
            const int n = ecs_bridge.load_gameplay_data("assets/gameplay");
            if (n > 0) spdlog::info("Loaded {} item def(s) from assets/gameplay/*.items", n);
        }
        bool ecs_shadow_logged = false;
        bool ecs_persist_logged = false;
        bool ecs_snapshot_logged = false;

        AddEditorCommands(editor_state);

        // ----------------------------------------------------------------
        // Multiplayer startup (PIE launcher): a spawned instance loads the
        // shared scene and auto-hosts/joins so a whole session comes up with no
        // clicking. Applied after full init, before the loop.
        // ----------------------------------------------------------------
        if (!startup_scene.empty() && startup_project.empty()) {   // (with a project: below, once its folder is known)
            OpenSceneFile(editor_state, startup_scene);
            spdlog::info("[net] startup loaded shared scene: {}", startup_scene);
        }
        if (startup_host_port != 0) {
            editor_state.net_session.host(startup_host_port);
            editor_state.show_network_window = true;
        } else if (startup_join_port != 0 && !startup_join_ip.empty()) {
            editor_state.net_session.join(startup_join_ip, startup_join_port);
            editor_state.show_network_window = true;
        }

        // --project <path>: the Hub opens a project directly in its bound engine
        // version, and there is no launcher -- unless there is something to ask first.
        if (startup_question) {
            editor_state.waiting_project = std::move(startup_question);
        } else if (startup_manifest) {
            HowToOpen how;
            how.scene           = startup_scene;
            how.without_scripts = startup_safe;
            OpenProject(editor_state, *startup_manifest, how);
        }

        // Exported games reuse the proven renderer/playback path but skip every
        // editor surface. The manifest selects the default scene above; starting
        // playback here makes the packaged executable immediately playable.
        if (standalone_game_mode) {
            if (!editor_state.project_loaded)
                throw std::runtime_error("standalone game could not load project manifest");
            auto game_scene = editor_state.editor_scene->GetScene();
            if (!game_scene ||
                !editor_state.scene_playback_manager->StartPlayback(game_scene)) {
                throw std::runtime_error(
                    "standalone game could not start playback (is there a Player and Camera?)");
            }
            glfwSetWindowTitle(glfw_window, (game_info.title.empty() ? editor_state.project.name : game_info.title).c_str());
            spdlog::info("[game] started exported project '{}' with scene '{}'",
                         editor_state.project.name,
                         editor_state.editor_scene->GetSceneFilepath());
            // Full screen as the player last left it, else as the export said.
            // (Not in a --frames run: that window is a measurement, off-screen.)
            if (exported_game && frame_limit == 0) {
                const int remembered = schizo::editor::play_settings().fullscreen;
                if (remembered == 1 || (remembered < 0 && game_info.fullscreen))
                    SetGameFullscreen(editor_state, glfw_window, true);
            }
        }

        // Net-spawned / game-window instances skip the launcher and run with
        // every feature on (they load the shared scene above or from CLI args).
        // A normal launch starts in the launcher (in_launcher defaults true).
        if (!editor_state.waiting_project && (game_window_mode || !startup_scene.empty() ||
                                              startup_host_port != 0 || startup_join_port != 0)) {
            editor_state.in_launcher = false;
        }

        if (stress_entities > 0) {
            if (auto sc = editor_scene.GetScene()) {
                const auto t0 = std::chrono::steady_clock::now();
                // A grid in front of the default camera (at z=5 looking down
                // -z), wide enough that frustum culling rejects a real share.
                // One in four is parented to the previous entity so transform
                // propagation sees hierarchies, not only roots. Rotation and
                // scale vary by index so nothing is a degenerate special case.
                const int side = static_cast<int>(std::ceil(std::sqrt(double(stress_entities))));
                std::shared_ptr<schizo::scene::Entity> prev;
                for (int n = 0; n < stress_entities; ++n) {
                    const int gx = n % side, gz = n / side;
                    const float s = 0.4f + 0.05f * float(n % 7);
                    auto e = (n % 3 == 0)
                        ? schizo::scene::EntityFactory::CreateSphere(sc, "Stress", s)
                        : schizo::scene::EntityFactory::CreateCube(sc, "Stress", s);
                    if (!e) break;
                    auto* t = e->GetTransform();
                    const glm::vec3 pos(2.5f * float(gx - side / 2), 0.5f + float(n % 5),
                                        -2.5f * float(gz));
                    if (n % 4 == 3 && prev) {
                        prev->AddChild(e);
                        t->SetLocalPosition(glm::vec3(0.0f, 1.2f, 0.0f));
                    } else {
                        t->SetLocalPosition(pos);
                    }
                    t->SetLocalRotation(glm::quat(glm::vec3(0.0f, 0.37f * float(n), 0.0f)));
                    prev = e;
                }
                const double ms = std::chrono::duration<double, std::milli>(
                                      std::chrono::steady_clock::now() - t0).count();
                spdlog::warn("[stress] added {} entities to the scene in memory ({:.1f} ms) "
                             "-- not saved; scene now has {}",
                             stress_entities, ms, sc->GetEntityCount());
            }
        }
        if (startup_select != 0) {
            editor_state.selected_entity_id = startup_select;
            spdlog::info("[select] entity {} selected at startup", startup_select);
        }

        // Shader compiler for material graphs (4.1). Looked for beside the
        // executable first -- that is the copy shipped with the editor -- so a
        // user without the Vulkan SDK still gets working material graphs.
        {
            GWS_PROFILE_ZONE("material_graph.find_compiler");
            // The EXECUTABLE's directory, not the working directory. The two
            // differ -- the editor changes its cwd during startup -- and using
            // cwd found the Vulkan SDK's copy instead of the one shipped
            // beside editor.exe. On a user's machine, where there is no SDK,
            // that would have found nothing at all: material graphs would have
            // silently degraded to uncompilable for exactly the people the
            // bundling exists to serve.
            std::string exe_dir = schizo::editor::executable_dir().string();
            if (exe_dir.empty()) {
                std::error_code ec;
                exe_dir = std::filesystem::current_path(ec).string();
            }
            editor_state.shader_compiler.init(exe_dir);

            // --probe-shadergraph: take the default graph all the way to a
            // VkPipeline and report as JSON. The whole chain -- generate,
            // compile, module, pipeline -- in one run, because each link
            // working proves nothing about the next one.
            if (probe_shadergraph) {
                const auto gen = editor_state.material_graph.generate();
                const auto res = gen.ok
                    ? editor_state.shader_compiler.compile_material(gen.glsl)
                    : schizo::editor::ShaderCompileResult{};
                VkPipeline p = VK_NULL_HANDLE;
                if (res.ok && g_buffer)
                    p = g_buffer->create_material_graph_pipeline(
                        res.spirv.data(), res.spirv.size() * sizeof(uint32_t));

                std::printf("{\"generated\":%s,\"compiled\":%s,\"spirv_bytes\":%zu,"
                            "\"pipeline\":%s,\"compiler\":\"%s\"}\n",
                            gen.ok ? "true" : "false",
                            res.ok ? "true" : "false",
                            res.spirv.size() * sizeof(uint32_t),
                            p != VK_NULL_HANDLE ? "true" : "false",
                            editor_state.shader_compiler.available() ? "found" : "missing");
                std::fflush(stdout);
                if (p != VK_NULL_HANDLE)
                    vkDestroyPipeline(device.get_device(), p, nullptr);
            }
        }

        // ----------------------------------------------------------------
        // Main loop
        // ----------------------------------------------------------------
        // Background workers for import/copy/cook. Started here so they exist
        // for the whole loop and are joined in the shutdown block below.
        { GWS_PROFILE_ZONE("tasks.start"); editor_state.tasks.start(); }
        // Parse OBJ meshes on a worker; the GPU upload still happens on this
        // thread when the parse completes. Opt-in, so the cache stays fully
        // synchronous for headless tools that have no runner.
        asset_cache.set_task_runner(&editor_state.tasks);
        spdlog::info("Entering editor loop...");
        startup_step.reset();
        gws::trace::label_next_frame("startup");
        GWS_PROFILE_FRAME_END();
        gws::profile::set_phase("frame (outside zones)");
        int frame_count = 0;

        // Persistent state for the play-mode cursor pipeline. We mirror the
        // playback manager's IsCursorCaptured() flag onto GLFW (hide/lock the
        // cursor) and onto ImGui (NoMouse = ignore mouse on panels) so the
        // player can't accidentally hover or click editor UI while playing.
        bool prev_cursor_captured = false;
        bool prev_left_mouse_down = false;
        double last_cursor_x = 0.0;
        double last_cursor_y = 0.0;
        bool cursor_delta_primed = false;

        // Variable timestep clock. Previously the loop passed a constant
        // 0.016 to Update() and Step(), so anything above 60 fps real played
        // back proportionally faster (e.g. at 144 fps, sim runs 2.4× too
        // fast). Cap dt to keep one stutter frame from launching dynamic
        // bodies through static colliders.
        double last_frame_wall = glfwGetTime();
        constexpr float kMaxFrameDt = 1.0f / 20.0f;  // 50 ms ceiling

        // Recreate the swapchain (and the ImGui framebuffers that wrap its
        // image views) to match the current window framebuffer size. Required
        // whenever the OS window is resized or maximized — otherwise the
        // swapchain goes OUT_OF_DATE, acquire_next_image() returns ~0u, and
        // indexing imgui_framebuffers[~0u] crashes. Safe to call any time; it
        // waits for the GPU to go idle first. The 3D scene's offscreen targets
        // are sized to the Viewport panel (not the window) so they don't need
        // recreation here — ImGui::Image() rescales them.
        auto recreate_swapchain_resources = [&]() {
            int fbw = 0, fbh = 0;
            glfwGetFramebufferSize(glfw_window, &fbw, &fbh);
            if (fbw == 0 || fbh == 0) return;  // minimized — caller skips the frame
            vkDeviceWaitIdle(device.get_device());
            trace_event("swapchain recreated " + std::to_string(fbw) + "x" + std::to_string(fbh));
            for (VkFramebuffer fb : imgui_framebuffers)
                if (fb) vkDestroyFramebuffer(device.get_device(), fb, nullptr);
            swapchain->recreate(static_cast<uint32_t>(fbw),
                                static_cast<uint32_t>(fbh));
            ensure_present_sems(swapchain->get_image_count());
            imgui_framebuffers.assign(swapchain->get_image_count(), VK_NULL_HANDLE);
            for (uint32_t i = 0; i < swapchain->get_image_count(); ++i) {
                VkImageView views[] = { swapchain->get_image_view(i) };
                VkFramebufferCreateInfo fb_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
                fb_info.renderPass      = imgui_render_pass;
                fb_info.attachmentCount = 1;
                fb_info.pAttachments    = views;
                fb_info.width           = swapchain->get_width();
                fb_info.height          = swapchain->get_height();
                fb_info.layers          = 1;
                vkCreateFramebuffer(device.get_device(), &fb_info, nullptr,
                                    &imgui_framebuffers[i]);
            }
            spdlog::info("Swapchain recreated: {}x{}",
                         swapchain->get_width(), swapchain->get_height());
        };

        // Spot-light cookie texture (loaded on demand, cached by path). One
        // shared cookie slot — multiple cookie-spots use the last one bound.
        std::unique_ptr<gws::renderer::gpu::Texture> cookie_tex;
        std::string cookie_path_loaded;

        // --startup-probe: everything above is initialisation. Report the cost
        // and leave without rendering a frame, so cold start is a number rather
        // than an impression. See tools/innerloop_check.
        if (startup_probe) {
            const double ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - gws_startup_t0).count();
            // Attribute the cost: how much of cold start is runtime GLSL
            // compilation? This is the number that decides whether converting
            // the 17 compile_glsl sites to precompiled SPIR-V is worth doing
            // (issue #16) — rather than assuming it from another engine's
            // documented problem, which is how that claim got overstated.
            const double gms = gws::renderer::gpu::gws_runtime_glsl_ms();
            std::printf("{\"startup_ms\":%.1f,\"runtime_glsl_ms\":%.1f,\"runtime_glsl_count\":%d,\"glsl_share_pct\":%.1f}\n",
                        ms, gms, gws::renderer::gpu::gws_runtime_glsl_count(),
                        ms > 0.0 ? (gms / ms * 100.0) : 0.0);
            spdlog::info("[startup-probe] initialised in {:.1f} ms; exiting without entering the main loop", ms);
            return 0;
        }

        // --probe-inner-loop: drive the two budgeted rows that need a live
        // editor, report them, and leave. Deliberately placed AFTER the task
        // runner is started, so the asset row measures the path the editor
        // really uses (parse on a worker, upload here) rather than a
        // synchronous shortcut that would flatter the number.
        if (probe_inner_loop) {
            using clock = std::chrono::steady_clock;
            auto ms_since = [](clock::time_point t) {
                return std::chrono::duration<double, std::milli>(clock::now() - t).count();
            };

            double play_ms = -1.0, asset_ms = -1.0, gltf_ms = -1.0;

            // ---- play-mode entry -------------------------------------------
            if (auto pscene = editor_state.editor_scene->GetScene()) {
                const auto t0 = clock::now();
                if (editor_state.scene_playback_manager->StartPlayback(pscene)) {
                    play_ms = ms_since(t0);          // StartPlayback returns once playable
                    editor_state.scene_playback_manager->StopPlayback();
                } else {
                    spdlog::warn("[probe] play-mode entry not measured: playback would not start");
                }
            }

            // ---- asset to viewport -----------------------------------------
            // From "ask for this mesh" to "it has draw items", including the
            // worker hop. Cache is cleared first or this would time a hit.
            {
                const std::string mesh = "assets/test_cooked/cube3d.obj";
                asset_cache.clear();
        skinned_actors.clear();      // skinned meshes + materials
                asset_cache.set_task_runner(&editor_state.tasks);
                const auto t0 = clock::now();
                const gws::renderer::gpu::Scene* loaded = nullptr;
                for (int i = 0; i < 20000 && !loaded; ++i) {
                    editor_state.tasks.poll();
                    loaded = asset_cache.get_or_load(mesh, &device, mat_layout,
                                                     mat_pool, &texture_manager);
                    if (!loaded) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (loaded && !loaded->draw_items.empty()) asset_ms = ms_since(t0);
                else spdlog::warn("[probe] asset-to-viewport not measured: '{}' did not load", mesh);
            }

            // Same again for glTF. Both formats parse on a worker now, and they
            // take different code paths, so measuring only OBJ would leave the
            // one most real assets use unverified.
            {
                const std::string gmesh = "assets/models/test_rig.gltf";
                const auto t0 = clock::now();
                const gws::renderer::gpu::Scene* loaded = nullptr;
                for (int i = 0; i < 20000 && !loaded; ++i) {
                    editor_state.tasks.poll();
                    loaded = asset_cache.get_or_load(gmesh, &device, mat_layout,
                                                     mat_pool, &texture_manager);
                    if (!loaded) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (loaded && !loaded->draw_items.empty()) gltf_ms = ms_since(t0);
                else spdlog::warn("[probe] gltf load not measured: '{}' did not load", gmesh);
            }

            std::printf("{\"play_mode_entry_ms\":%.1f,\"asset_to_viewport_ms\":%.1f,"
                        "\"gltf_to_viewport_ms\":%.1f}\n",
                        play_ms, asset_ms, gltf_ms);
            editor_state.tasks.stop();
            return 0;
        }

        // The window's X, File > Exit, the launcher's Quit: the editor asks first
        // when something is not saved, and stays when the answer is Cancel.
        const auto closing = [&] {
            if (!glfwWindowShouldClose(glfw_window)) return false;
            if (game_window_mode || editor_state.close_editor || UnsavedOf(editor_state, true).empty()) return true;
            glfwSetWindowShouldClose(glfw_window, GLFW_FALSE);
            if (glfwGetWindowAttrib(glfw_window, GLFW_ICONIFIED) == GLFW_TRUE) glfwRestoreWindow(glfw_window);
            LeaveScene(editor_state, true, "The editor is about to close.", [&] {
                editor_state.close_editor = true;
                glfwSetWindowShouldClose(glfw_window, GLFW_TRUE);
            });
            return false;
        };
        while (!closing()) {
            { GWS_PROFILE_ZONE("poll_events"); glfwPollEvents(); }
            // F11 (not while typing), or the Full screen button: the game view
            // full screen and back.
            {
                static bool f11_was = false;
                const bool f11 = glfwGetKey(glfw_window, GLFW_KEY_F11) == GLFW_PRESS;
                // (Not while a logic script is stopped at a breakpoint: there F11 is Step Into.)
                if (f11 && !f11_was && !ImGui::GetIO().WantTextInput && !editor_state.logic_break_active &&
                    glfwGetKey(glfw_window, GLFW_KEY_LEFT_SHIFT) != GLFW_PRESS && glfwGetKey(glfw_window, GLFW_KEY_RIGHT_SHIFT) != GLFW_PRESS)
                    editor_state.request_fullscreen_toggle = true;
                f11_was = f11;
                // A game also takes Alt+Enter, as players expect.
                static bool alt_enter_was = false;
                const bool alt_enter = game_window_mode && glfwGetKey(glfw_window, GLFW_KEY_ENTER) == GLFW_PRESS &&
                                       (glfwGetKey(glfw_window, GLFW_KEY_LEFT_ALT) == GLFW_PRESS ||
                                        glfwGetKey(glfw_window, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS);
                if (alt_enter && !alt_enter_was) editor_state.request_fullscreen_toggle = true;
                alt_enter_was = alt_enter;
                // GWS_TEST_FULLSCREEN=<frame>[,<frame>]: toggle at those frames (tests).
                static const std::vector<int> fs_test = [] {
                    std::vector<int> v;
                    if (const char* e = std::getenv("GWS_TEST_FULLSCREEN")) {
                        std::stringstream ss(e);
                        std::string tok;
                        while (std::getline(ss, tok, ',')) v.push_back(std::atoi(tok.c_str()));
                    }
                    return v;
                }();
                if (std::find(fs_test.begin(), fs_test.end(), static_cast<int>(frame_count)) != fs_test.end())
                    editor_state.request_fullscreen_toggle = true;
                // GWS_TEST_EXPORT_DIALOG=<frame>: Project > Export Game opens at that frame (screenshots).
                static const int export_dialog_frame = [] {
                    const char* e = std::getenv("GWS_TEST_EXPORT_DIALOG");
                    return e ? std::atoi(e) : -1;
                }();
                if (static_cast<int>(frame_count) == export_dialog_frame && editor_state.project_loaded)
                    editor_state.show_game_export_options = true;
#if defined(_WIN32)
                // GWS_TEST_EXPORT_RUN=<frame>: what the dialog's Export button does,
                // with the project's saved settings (the task, its progress, the result).
                static const int export_run_frame = [] {
                    const char* e = std::getenv("GWS_TEST_EXPORT_RUN");
                    return e ? std::atoi(e) : -1;
                }();
                if (static_cast<int>(frame_count) == export_run_frame && editor_state.project_loaded) {
                    LoadExportDialog(editor_state);
                    ExportSettingsFromText(editor_state);
                    StartWindowsGameExport(editor_state);
                }
#endif
                if (editor_state.request_fullscreen_toggle) {
                    editor_state.request_fullscreen_toggle = false;
                    SetGameFullscreen(editor_state, glfw_window, !editor_state.game_fullscreen);
                    if (exported_game) {   // the player's choice, for next time
                        auto& ps = schizo::editor::play_settings();
                        ps.fullscreen = editor_state.game_fullscreen ? 1 : 0;
                        ps.save();
                    }
                }
            }

            // Scene targets follow the Viewport panel (F1). Only once its size
            // has held for a few frames and moved by more than a few pixels:
            // a rebuild idles the device, and dragging a splitter must not
            // trigger one per frame.
            {
                uint32_t want_w = 0, want_h = 0;
                for (const auto& tr : test_resizes)
                    if (tr.first == frame_count) { want_w = tr.second.x; want_h = tr.second.y; }
                if (want_w == 0 && test_resizes.empty() && !no_viewport_resize &&
                    editor_state.viewport_panel_size_valid) {
                    const ImVec2 fbs = ImGui::GetIO().DisplayFramebufferScale;
                    const float scale = render_settings.render_scale;
                    const float pw = editor_state.viewport_panel_size.x * (fbs.x > 0.0f ? fbs.x : 1.0f) * scale;
                    const float ph = editor_state.viewport_panel_size.y * (fbs.y > 0.0f ? fbs.y : 1.0f) * scale;
                    const uint32_t dw = static_cast<uint32_t>(std::clamp(pw + 0.5f, 64.0f, 8192.0f));
                    const uint32_t dh = static_cast<uint32_t>(std::clamp(ph + 0.5f, 64.0f, 8192.0f));
                    const bool differs = std::abs(static_cast<int>(dw) - static_cast<int>(scene_w)) > 8 ||
                                         std::abs(static_cast<int>(dh) - static_cast<int>(scene_h)) > 8;
                    if (differs) {
                        if (dw == pending_w && dh == pending_h) ++pending_frames;
                        else { pending_w = dw; pending_h = dh; pending_frames = 0; }
                        if (pending_frames >= 6) { want_w = dw; want_h = dh; }
                    } else {
                        pending_frames = 0;
                    }
                }
                if (want_w != 0 && (want_w != scene_w || want_h != scene_h)) {
                    GWS_PROFILE_ZONE("viewport_resize");   // the scene targets remade (the device idled)
                    resize_scene(want_w, want_h);
                    pending_frames = 0;
                }
            }

            // Poll source-image hot reload ~once/second (not every frame — it
            // stats watched files). Reloads changed textures in place and fires
            // the reload listener registered above. If anything reloaded,
            // re-write the descriptor sets of cached glTF-scene materials (their
            // texture views were rebuilt) — the GPU is already idle from the
            // reload's wait_idle, but wait again to be safe across frames.
            // Every frame now: the shared AssetWatcher throttles its own scans,
            // so the old 60-frame gate only added up to a second of latency on
            // top of the settle window.
            { GWS_PROFILE_ZONE("texture_hot_reload"); texture_manager.poll_hot_reload(); }
            if (textures_reloaded) {
                GWS_PROFILE_ZONE("texture_reload_apply");
                device.wait_idle();
                asset_cache.rewrite_all_materials();
                terrain_gpu_cache.rewrite_all_materials();   // terrain layer textures too
                mat_cache.rewrite_all_materials();           // .mat + inline entity materials
                textures_reloaded = false;
            }

            // Deliver finished background work on this thread, where touching
            // the scene and the GPU is legal.
            editor_state.tasks.poll();

            // World streaming + floating origin, driven by the camera the picture is
            // taken with (3.3). The rebase shift comes back out because this owns the
            // camera: applying it to entities but not the camera would make the
            // world appear to teleport.
            if (editor_state.world_streaming.enabled()) {
                GWS_PROFILE_ZONE("world_streaming");
                const auto* pm = editor_state.scene_playback_manager.get();
                const bool playing = pm && pm->IsPlaying();
                glm::vec3 eye = editor_state.viewport_camera.GetPosition();
                if (playing)
                    if (auto* cam = editor_state.scene_playback_manager->GetPlaybackCamera(); cam && cam->GetTransform())
                        eye = cam->GetTransform()->GetWorldPosition();
                FollowOriginShift(editor_state, editor_state.world_streaming.update(editor_state.editor_scene->GetScene(), eye, playing));
            }
            // Also from a Stop, or from switching streaming off, in the last frame.
            const glm::vec3 origin_shift_this_frame = std::exchange(editor_state.origin_shift, glm::vec3(0.0f));
            if (origin_shift_this_frame != glm::vec3(0.0f)) {
                // The imported preview actor is not a scene entity, so the rebase
                // loop never reaches it -- it would sit at the old origin while the
                // level moved out from under it.
                if (imported_actor)
                    imported_actor->set_world_pos(imported_actor->world_pos() + origin_shift_this_frame);
                if (anim_demo) anim_demo->apply_origin_shift(origin_shift_this_frame);
            }
            // Replication is absolute and every peer rebases on its own camera, so
            // two clients streaming different parts of the map do not share a
            // coordinate frame. Set every frame rather than on change: joining
            // mid-session has to pick up the offset that already accumulated.
            editor_state.net_session.set_origin_offset(editor_state.world_streaming.total_shift());

            // Another scene is open for editing: the undo history and the selection
            // were the last one's. (Where an online game travels to is not edited.)
            if (!editor_state.play_origin) {
                const auto now = editor_state.editor_scene->GetScene();
                if (editor_state.edited_scene.lock() != now) {
                    editor_state.edited_scene = now;
                    editor_state.undo_redo_manager.Clear();
                    if (now && !now->GetEntityById(editor_state.selected_entity_id)) editor_state.selected_entity_id = 0;
                }
            }

            // Scene-file watch. Re-seeded whenever the open file changes OR the
            // scene was saved -- without the second case the editor's own save
            // would look like an external edit: it would prompt about itself, or
            // load the scene anew and lose the selection.
            {
                GWS_PROFILE_ZONE("scene_file_watch");
                const std::string& spath = editor_state.editor_scene->GetSceneFilepath();
                const unsigned saves = editor_state.editor_scene->SaveCount();
                if (spath != editor_state.watched_scene_path || saves != editor_state.watched_save_count) {
                    editor_state.scene_watcher.clear();
                    editor_state.watched_scene_path = spath;
                    editor_state.watched_save_count = saves;
                    editor_state.scene_changed_on_disk = false;
                    if (!spath.empty()) {
                        editor_state.scene_watcher.watch(spath, [&editor_state](const std::string&) {
                            editor_state.scene_changed_on_disk = true;
                        });
                    }
                }
                using namespace std::chrono;
                const double now_s =
                    duration<double>(steady_clock::now().time_since_epoch()).count();
                editor_state.scene_watcher.poll(now_s);
                editor_state.vfx_watcher.poll(now_s);   // .vfx hot reload (4.3)

                // (Not under a running game: it is looked at when Play has stopped.)
                if (editor_state.scene_changed_on_disk && !editor_state.scene_playback_manager->IsPlaying()) {
                    if (!editor_state.editor_scene->HasUnsavedChanges()) {
                        // Nothing to lose -- reload silently, which is what you
                        // want after a git pull.
                        const std::string path = editor_state.editor_scene->GetSceneFilepath();
                        if (!path.empty() && OpenSceneFile(editor_state, path)) {
                            editor_state.selected_entity_id = 0;
                            editor_state.set_status("Scene changed on disk — reloaded");
                            spdlog::info("[scene] '{}' changed on disk; reloaded (no unsaved changes)", path);
                        }
                        editor_state.scene_changed_on_disk = false;
                        editor_state.watched_scene_path.clear();   // force a re-seed
                    } else if (!editor_state.show_scene_reload_prompt) {
                        // There IS something to lose. Ask.
                        editor_state.show_scene_reload_prompt = true;
                        spdlog::warn("[scene] '{}' changed on disk and there are unsaved changes",
                                     editor_state.editor_scene->GetSceneFilepath());
                    }
                }
            }

            // Mesh hot reload: drop cache entries whose source file changed;
            // the next draw rebuilds them through the ordinary load path. Save
            // from Blender over a model the scene uses and the viewport follows.
            { GWS_PROFILE_ZONE("asset_hot_reload"); asset_cache.poll_reload([&device]{ device.wait_idle(); }); }

            // Live sky hot-swap: rebuild the environment map in place when the
            // active scene's sky HDR changes (Inspector edit OR scene switch).
            // Compared against the scene's stored string, so a missing file that
            // falls back to procedural isn't retried every frame.
            if (editor_state.editor_scene) {
                if (auto sky_scene = editor_state.editor_scene->GetScene()) {
                    if (sky_scene->GetSkyHdr() != applied_sky_hdr) {
                        GWS_PROFILE_ZONE("sky_rebuild");
                        apply_sky(sky_scene->GetSkyHdr());
                    }
                }
            }

            // Match the swapchain to the window before doing any per-frame work.
            // Done here (before begin_frame / the ImGui frame) so a resize never
            // leaves a half-built frame. Minimized (0-size) → skip the frame.
            {
                int fbw = 0, fbh = 0;
                glfwGetFramebufferSize(glfw_window, &fbw, &fbh);
                if (fbw == 0 || fbh == 0) {
                    gws::diag::hang_waiting_for_events(true);   // (the watchdog: idle, not a hang)
                    glfwWaitEvents();   // sleep until restored (no busy spin)
                    gws::diag::hang_waiting_for_events(false);
                    continue;
                }
                if (static_cast<uint32_t>(fbw) != swapchain->get_width() ||
                    static_cast<uint32_t>(fbh) != swapchain->get_height()) {
                    recreate_swapchain_resources();
                }
            }

            // Recycle the per-frame transient allocator (double-buffered, so
            // last frame's results survive into this frame's first reads).
            frame_allocator.begin_frame();
            GWS_PROFILE_FRAME_BEGIN();
            // Tell the watchdog this frame started. If the next one never
            // does, it writes a hang report from outside this thread -- the
            // only way a freeze leaves any evidence, since nothing crashes.
            gws::diag::hang_heartbeat();
            g_cp.reset();
            g_cp.mark("frame_begin");

            // Frame pacing (vsync). Left alone, a loop that runs ahead of the
            // display is held back by the fence and the swapchain in uneven
            // pairs -- 23, 4, 22, 4 ms at 75 Hz, 13.3 on average -- and the
            // simulation, which advances by the time between frames, judders
            // while the screen still refreshes evenly. Waiting until the frame
            // before last is on screen starts every frame one refresh after the
            // one before. Low latency waits for the last frame instead: one
            // frame less delay, but a frame that misses its refresh costs two.
            // Before the time is read, so delta_time is the paced interval;
            // FrameWait keeps the wait out of the frame's work.
            const int frame_pacing = ::gws::live::int_or(::gws::live::FramePacing, 0);  // 0 steady, 1 off, 2 low latency
            const bool paced = frame_pacing != 1 && swapchain && swapchain->pacing_available();
            // For the frame verdicts (capture.h diagnose): a wait with the GPU
            // idle is the display with vsync, something outside without it.
            gws::trace::counter("frame.vsync", gws::renderer::gpu::VulkanSwapchain::vsync() ? 1.0 : 0.0);
            if (paced) {
                GWS_PROFILE_ZONE("wait_for_display");
                FrameWait fw_;
                swapchain->wait_presented(frame_pacing == 2 ? 0 : 1, 100'000'000ull);
            }

            {
                // The spike catcher follows its switch; a spike saved says so
                // in the status bar (its cause and its file).
                static int was_catch = -1;
                const int want_catch = !standalone_game_mode && !::gws::live::on(::gws::live::NoSpikeCatcher) ? 1 : 0;
                if (was_catch >= 0 && want_catch != was_catch) gws::trace::set_spike_catcher("", want_catch != 0);
                was_catch = want_catch;
                for (const std::string& n : gws::trace::take_spike_notices()) editor_state.set_status("Spike saved: " + n);
                // GWS_TEST_SPIKE=<frame>,<ms> (automation): that frame works
                // <ms> longer inside the zone "test_spike" -- a spike of known
                // cause, for the catcher and the verdicts to find.
                static const std::pair<long, int> test_spike = [] {
                    const char* v = std::getenv("GWS_TEST_SPIKE");
                    if (!v) return std::pair<long, int>{-1, 0};
                    const char* c = std::strchr(v, ',');
                    return std::pair<long, int>{std::atol(v), c ? std::atoi(c + 1) : 30};
                }();
                if (test_spike.first >= 0 && static_cast<long>(frame_count) == test_spike.first) {
                    GWS_PROFILE_ZONE("test_spike");
                    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(test_spike.second);
                    while (std::chrono::steady_clock::now() < until) {}   // busy: CPU work, not a sleep
                }
                // GWS_TEST_HOTLOOP=1: ~2 ms a frame in the zone "test_hot";
                // GWS_TEST_SAMPLE=<frame>,<seconds>,<zone>: sample from that
                // frame, the result in the log ([sampler]).
                static const bool test_hot = std::getenv("GWS_TEST_HOTLOOP") != nullptr;
                if (test_hot) { GWS_PROFILE_ZONE("test_hot"); test_hot_loop(400000); }
                static bool test_sampling = false;
                if (const char* v = std::getenv("GWS_TEST_SAMPLE"); v && !test_sampling &&
                    static_cast<long>(frame_count) == std::atol(v)) {
                    const char* c1 = std::strchr(v, ',');
                    const char* c2 = c1 ? std::strchr(c1 + 1, ',') : nullptr;
                    const double secs = c1 ? std::atof(c1 + 1) : 2.0;
                    test_sampling = gws::sampler::start(c2 ? c2 + 1 : "", secs > 0 ? secs : 2.0);
                    spdlog::info("[sampler] test run started: {}", test_sampling ? "yes" : "no");
                }
                if (test_sampling) {
                    gws::sampler::Result sr;
                    if (gws::sampler::take_result(sr)) {
                        spdlog::info("[sampler] {}", gws::sampler::format(sr, 12));
                        test_sampling = false;
                    }
                }
                // GWS_TEST_HANG=<frame>,<ms> (automation): that frame stays in
                // "test_hang > test_hang_inner" for <ms> -- a freeze for the hang
                // report to name (with GWS_HANG_SECONDS under <ms>).
                static const std::pair<long, int> test_hang = [] {
                    const char* v = std::getenv("GWS_TEST_HANG");
                    if (!v) return std::pair<long, int>{-1, 0};
                    const char* c = std::strchr(v, ',');
                    return std::pair<long, int>{std::atol(v), c ? std::atoi(c + 1) : 6000};
                }();
                if (test_hang.first >= 0 && static_cast<long>(frame_count) == test_hang.first) {
                    trace_event("test hang begins");
                    {
                        GWS_PROFILE_ZONE("test_hang");
                        {
                            GWS_PROFILE_ZONE("test_hang_inner");
                            std::this_thread::sleep_for(std::chrono::milliseconds(test_hang.second));
                        }
                    }
                }
                // Memory over minutes (memwatch.h): a sample a second; what
                // rises steadily for minutes is reported in the log and the trace.
                if (editor_state.editor_scene)
                    if (const auto sc = editor_state.editor_scene->GetScene())
                        gws::memwatch::set_count("entities", static_cast<double>(sc->GetEntities().size()));
                gws::memwatch::tick();
                // Play's colliders, ready before Play: once what they are made
                // of has stood still for a second (0.2 s after loading), a background task builds them
                // (GWS_NO_PLAY_PREPARE=1: Play builds them, as before).
                static const bool no_prepare = std::getenv("GWS_NO_PLAY_PREPARE") != nullptr;
                if (!no_prepare && frame_count % 15 == 0 && editor_state.editor_scene && editor_state.scene_playback_manager &&
                    !editor_state.scene_playback_manager->IsPlaying()) {
                    static uint64_t seen = 0, prepared = 0;
                    static std::chrono::steady_clock::time_point since;
                    static bool preparing = false;
                    if (const auto sc = editor_state.editor_scene->GetScene(); sc && !preparing) {
                        GWS_PROFILE_ZONE("play.prepare");
                        using PM = schizo::editor::ScenePlaybackManager;
                        const uint64_t sig = PM::PhysicsPrepareSignature(*sc);
                        const auto t_now = std::chrono::steady_clock::now();
                        if (sig != seen) { seen = sig; since = t_now; }
                        else if (sig != prepared && t_now - since > (prepared ? std::chrono::milliseconds(1000) : std::chrono::milliseconds(200))) {
                            prepared = sig;
                            if (auto work = editor_state.scene_playback_manager->PreparePhysics(sc)) {
                                preparing = true;
                                editor_state.tasks.submit("Preparing Play",
                                    [work = std::move(work)](gws::tasks::TaskContext&) { work(); },
                                    [&editor_state](const gws::tasks::TaskInfo&) {
                                        preparing = false;
                                        if (editor_state.scene_playback_manager) editor_state.scene_playback_manager->MergePreparedColliders();
                                    });
                            }
                        }
                    }
                }
                // GWS_TEST_LEAK=<KB> (automation): each frame keeps <KB> more in
                // the zone "test_leak" -- a leak of known size, for memwatch to find.
                // GWS_TEST_SITES=<frame>,<seconds>,<zone>: record where that zone
                // allocates from that frame, the result in the log ([memwatch] sites).
                static const long test_leak_kb = [] { const char* v = std::getenv("GWS_TEST_LEAK"); return v ? std::atol(v) : 0L; }();
                if (test_leak_kb > 0) {
                    GWS_PROFILE_ZONE("test_leak");
                    static std::vector<std::unique_ptr<char[]>> kept;
                    kept.emplace_back(new char[static_cast<size_t>(test_leak_kb) * 1024]);
                }
                static bool test_sites = false;
                if (const char* v = std::getenv("GWS_TEST_SITES"); v && !test_sites &&
                    static_cast<long>(frame_count) == std::atol(v)) {
                    const char* c1 = std::strchr(v, ',');
                    const char* c2 = c1 ? std::strchr(c1 + 1, ',') : nullptr;
                    const double secs = c1 ? std::atof(c1 + 1) : 2.0;
                    test_sites = gws::memwatch::find_alloc_sites(c2 ? c2 + 1 : "", secs > 0 ? secs : 2.0, 4);
                    spdlog::info("[memwatch] test sites started: {}", test_sites ? "yes" : "no");
                }
                if (test_sites) {
                    gws::memwatch::Sites ms;
                    if (gws::memwatch::take_alloc_sites(ms)) {
                        spdlog::info("[memwatch] sites: {}", gws::memwatch::format_sites(ms, 8));
                        test_sites = false;
                    }
                }
            }
            if (gws::trace::enabled()) {
                // Transitions seen once a frame, so every path that causes
                // them is covered: Play started or stopped, another scene,
                // the window minimised or out of focus, a debug switch flipped.
                static int was_playing = -1, was_iconified = -1, was_focused = -1;
                static const void* was_scene = nullptr;
                static uint32_t was_gen = 0;
                static float was_value[::gws::live::kCount] = {};
                static bool was_set[::gws::live::kCount] = {};
                const int playing = editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying() ? 1 : 0;
                if (was_playing >= 0 && playing != was_playing) trace_event(playing ? "Play started" : "Play stopped");
                was_playing = playing;
                const auto scene_now = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr;
                if (scene_now.get() != was_scene) {
                    if (scene_now)
                        trace_event("scene: " + scene_now->GetName() + " (" + std::to_string(scene_now->GetEntities().size()) + " entities)");
                    was_scene = scene_now.get();
                }
                const int iconified = glfwGetWindowAttrib(glfw_window, GLFW_ICONIFIED);
                const int focused = glfwGetWindowAttrib(glfw_window, GLFW_FOCUSED);
                if (was_iconified >= 0 && iconified != was_iconified) trace_event(iconified ? "window minimised" : "window restored");
                if (was_focused >= 0 && focused != was_focused) trace_event(focused ? "window focused" : "window lost focus");
                was_iconified = iconified; was_focused = focused;
                if (const uint32_t gen = ::gws::live::generation(); gen != was_gen) {
                    for (int i = 0; i < ::gws::live::kCount; ++i) {
                        const auto id = static_cast<::gws::live::Id>(i);
                        const bool st = ::gws::live::on(id);
                        const float v = ::gws::live::value(id);
                        if (was_gen != 0 && (st != was_set[i] || (st && v != was_value[i]))) {
                            char b[160];
                            std::snprintf(b, sizeof b, "switch %s %s", ::gws::live::info(id).env,
                                          st ? ("= " + std::to_string(v)).c_str() : "off");
                            trace_event(b);
                        }
                        was_set[i] = st; was_value[i] = v;
                    }
                    was_gen = gen;
                }
            }

            double now_wall = glfwGetTime();
            g_frame_work_ms = std::max(0.0, (now_wall - last_frame_wall) * 1000.0 - g_frame_wait_ms);
            g_frame_wait_ms = 0.0;
            float delta_time = static_cast<float>(now_wall - last_frame_wall);
            last_frame_wall = now_wall;
            if (delta_time > kMaxFrameDt) delta_time = kMaxFrameDt;
            if (delta_time < 0.0f) delta_time = 0.0f;
            // Vsync without VK_KHR_present_wait: the frames still start unevenly,
            // so the simulation steps by the mean of the last four intervals,
            // which is the refresh interval give or take.
            if (frame_pacing != 1 && !paced && gws::renderer::gpu::VulkanSwapchain::vsync()) {
                static float dt_hist[4] = {};
                static int dt_n = 0, dt_k = 0;
                dt_hist[dt_k] = delta_time;
                dt_k = (dt_k + 1) & 3;
                dt_n = std::min(dt_n + 1, 4);
                float sum = 0.0f;
                for (int i = 0; i < dt_n; ++i) sum += dt_hist[i];
                delta_time = sum / static_cast<float>(dt_n);
            }
            // GWS_FIXED_DT=<seconds>: every frame advances simulation time by
            // exactly this much, however long it took. For measurement only.
            // Without it, two builds that run at different speeds reach frame N
            // at different simulated times, so anything animated differs and a
            // screenshot A/B cannot tell "the change altered the image" from
            // "the change made the frame faster". With it, frame N is the same
            // simulated instant in both, and an exact pixel match means
            // identical rendering. Wall-clock fps in the [health] line is
            // meaningless while it is set.
            static const float g_fixed_dt = [] {
                const char* v = std::getenv("GWS_FIXED_DT");
                const float f = v ? static_cast<float>(std::atof(v)) : 0.0f;
                if (f > 0.0f)
                    spdlog::warn("[measure] GWS_FIXED_DT={} s: simulation time is fixed per "
                                 "frame; [health] fps does not reflect wall time", f);
                return f;
            }();
            if (g_fixed_dt > 0.0f) delta_time = g_fixed_dt;

            // The time that passes in the world. None in Pause (the editor's, or the
            // pause menu of a game): the characters, particles, water and wind stand
            // still with the game. While editing it passes, as a preview of them.
            const auto* play_now = editor_state.scene_playback_manager.get();
            const bool world_stands = play_now && play_now->IsPlaying() && (play_now->IsPaused() || play_now->IsGamePaused());
            const float world_dt = world_stands ? 0.0f : delta_time;

            if(auto path=editor_state.online_game.take_travel();!path.empty()){
                auto old=editor_state.editor_scene->GetScene();
                editor_state.world_streaming.restore_all(old);
                FollowOriginShift(editor_state, editor_state.world_streaming.bring_home(old));
                schizo::editor::clear_ability_objects(old, ecs_bridge, *editor_state.scene_playback_manager);
                editor_state.scene_playback_manager->StopPlayback();editor_state.play_loop.end();
                editor_state.script_system.clear();schizo::editor::play_ui().reset();editor_state.play_effects.clear();
                editor_state.scene_navmesh=schizo::ai::NavMesh{};editor_state.script_ctx.environment_darkness=editor_state.script_ctx.environment_whiteout=0;
                editor_state.script_ctx.feed_incoming.clear();editor_state.script_ctx.feed_current.clear();
                if (!game_window_mode && !editor_state.play_origin) {
                    if (!editor_state.play_gameplay_snapshot.empty())
                        ecs_bridge.save_logic(editor_state.play_gameplay_snapshot + ".logic");
                    editor_state.play_origin.emplace(std::move(*editor_state.editor_scene));
                    editor_state.editor_scene->SetEcsBridge(&ecs_bridge);
                }
                if(editor_state.editor_scene->LoadScene(path)){
                    auto scene=editor_state.editor_scene->GetScene();editor_state.scene_playback_manager->SetNetClientMode(editor_state.online_game.client());
                    if(!editor_state.online_game.client())schizo::editor::bake_navmesh_for_play(scene,editor_state.scene_navmesh,editor_state.nav_stats);
                    editor_state.scene_playback_manager->StartPlayback(scene);editor_state.net_autoplay_started=false;editor_state.net_autoplay_failed=false;
                    editor_state.online_game.scene_ready(scene,path,*editor_state.scene_playback_manager,ecs_bridge,editor_state.net_session);
                    spdlog::info("[online] scene travel completed: {}",path);trace_event("scene travel: "+path);
                }else {
                    spdlog::error("[online] could not load scene {}",path);
                    EndPlayMode(editor_state,old);
                }
            }
            editor_state.script_system.network_client=editor_state.online_game.client();
            editor_state.play_loop.network_client=editor_state.online_game.client();
            editor_state.play_loop.managed_players=editor_state.online_game.active();
            editor_state.play_loop.network_interact=[&](uint32_t target){return editor_state.online_game.interact(target);};
            editor_state.player_weapon.network_input=[&](const std::string& id,const glm::vec3& o,const glm::vec3& d,uint32_t f){editor_state.online_game.weapon(id,o,d,f);};
            editor_state.player_abilities.network_input=[&](const std::string& id,int slot,const glm::vec3& o,const glm::vec3& d,bool held,bool moving){editor_state.online_game.ability(id,slot,o,d,held,moving);};
            editor_state.play_effects.network_gun=[&](const schizo::ecs::WeaponDef& d,const glm::vec3& o,const glm::vec3& aim,const std::vector<schizo::ecs::ShotTrace>& shots){editor_state.online_game.combat_visual(6,d.id,o,shots.empty()?o+aim*d.range:shots.front().end,shots.empty()?0.f:float(int(shots.front().hit)));};
            editor_state.play_effects.network_ability=[&](int type,const std::string& id,const glm::vec3& a,const glm::vec3& b,float value){editor_state.online_game.combat_visual(type,id,a,b,value);};

            // Tick the skinned-animation test rig (CPU: state machine + root
            // motion + foot IK). Done early so the pose is current for both the
            // skinning dispatch and the DrawItem appended below.
            if (anim_demo && anim_demo->enabled()) anim_demo->advance(world_dt);

            // Consume a requested rigged-model import (device + pools in scope).
            if (!editor_state.pending_skinned_import.empty()) {
                // Import onto an ENTITY rather than into a global. Before 3.8
                // this replaced a single unique_ptr, so the editor could show
                // exactly one character and you could not place it with the
                // gizmo. Now it becomes a SkinnedMeshComponent, which means it
                // has a Transform, saves with the scene, and can coexist with
                // other characters.
                const std::string rig = editor_state.pending_skinned_import;
                editor_state.pending_skinned_import.clear();

                if (auto sc = editor_state.editor_scene->GetScene()) {
                    // Assign to the selection when there is one; otherwise make
                    // an entity for it, so the import is never silently lost.
                    const auto rig_on = [&](const std::shared_ptr<schizo::scene::Entity>& target) {
                        auto* smc = target->GetSkinnedMeshComponent();
                        smc->gltf_path  = rig;
                        smc->clip_index = 0;
                        smc->playing    = true;
                        smc->speed      = 1.0f;
                        editor_state.editor_scene->MarkModified();
                        editor_state.set_status("Rigged character on '" + target->GetName() + "'");
                        spdlog::info("[skinned] '{}' assigned to entity '{}'", rig, target->GetName());
                    };
                    const std::string name = schizo::editor::utf8_path(rig).stem().string();
                    if (auto selected = FindEntityById(sc, editor_state.selected_entity_id)) rig_on(selected);
                    else AddObjects(editor_state, sc, "Create " + name, [&] { rig_on(sc->CreateEntity(name)); });
                }
            }
            if (imported_actor) imported_actor->advance(world_dt);

            // NPC agents (3.5) — the consumer that makes the baked navmesh and
            // the rigged characters observable. Play-mode only: an agent that
            // patrols while you are editing would move things under the gizmo.
            if (editor_state.scene_playback_manager &&
                editor_state.scene_playback_manager->IsPlaying() && !editor_state.scene_playback_manager->IsPaused() &&
                !editor_state.scene_playback_manager->IsGamePaused() && !editor_state.online_game.client()) {
                // The physics world: line of sight, trees and rocks in the way, the ground.
                const schizo::ecs::WorldRayFn npc_world =
                    schizo::editor::physics_world_ray(editor_state.scene_playback_manager->GetPhysicsWorld());
                { GWS_PROFILE_ZONE("npc_agents");
                editor_state.npc_agents.update(editor_state.editor_scene->GetScene(),
                                               editor_state.scene_navmesh, delta_time,
                                               editor_state.ecs_bridge, &npc_world, &editor_state.play_effects,
                                               [&](schizo::ecs::Entity e) { return schizo::editor::ability_object_ray(e, ecs_bridge, *editor_state.scene_playback_manager); }); }
                for (const auto& from : editor_state.npc_agents.attack_sources())
                    editor_state.hud_hits.push_back({from, 0.0f});
                // Automated runs: what the creatures are doing, once a second.
                if (std::getenv("GWS_TEST_PLAY")) {
                    static int npc_frames = 0;
                    static size_t npc_attacks = 0;
                    npc_attacks += editor_state.npc_agents.attacks_this_frame();
                    if (++npc_frames % 60 == 0) {
                        float hp = -1.0f;
                        if (auto* pl = editor_state.scene_playback_manager->GetPlayerEntity())
                            if (const uint32_t pid = editor_state.ecs_bridge->ecs_entity_id(pl->GetTransform()); pid != schizo::editor::kNoEcsEntity)
                                if (const auto* pa = editor_state.ecs_bridge->world().try_get<schizo::ecs::AttributeSet>(static_cast<schizo::ecs::Entity>(pid)))
                                    hp = pa->get("Health");
                        spdlog::info("[test] agents: {} of {} after the player, {} closing in, {} attacks so far; player health {:.0f}; effect particles {}",
                                     editor_state.npc_agents.alerted(), editor_state.npc_agents.agent_count(),
                                     editor_state.npc_agents.chasing(), npc_attacks, hp, editor_state.play_effects.alive());
                    }
                }
            }

            // Particle emitters (3.9). Fed the rebase shift because particles
            // hold WORLD-space positions: without it an emitter walks away from
            // its own smoke the first time the floating origin moves.
            { GWS_PROFILE_ZONE("particles_update");
            editor_state.particles.update(
                editor_state.editor_scene->GetScene(), world_dt,
                editor_state.viewport_camera.GetPosition(), glm::vec3(0.0f, 1.0f, 0.0f),
                origin_shift_this_frame); }
            // Deliberately NOT cleared here: the skinned-character tick below
            // also needs it, and the declaration at the top of the loop body
            // already resets it every frame. Clearing here made the rebase
            // invisible to locomotion, which is the one place it matters most.

            // Per-entity skinned characters: build on demand, pose, and place
            // from the entity's Transform. Done before the command buffer opens
            // so record_skin below has an up-to-date pose.
            //
            // Two passes: characters first, then what they hold (an entity
            // attached to its parent's bone is drawn where that bone is, so its
            // parent must be posed first). A character driven by gameplay picks
            // its clips from what it is doing -- moving, crouched, aiming,
            // firing, reloading, hit, dead -- and what it holds fires and
            // reloads with it. In Play, the gun in the player's hands is drawn
            // in first person too (its model from the weapon's `model`).
            fp_hidden_actors.clear();
            no_shadow_actors.clear();
            view_actors.clear();
            extra_skinned.clear();
            fp_src_path.clear();
            fp_src_clips.clear();
            fp_def = nullptr;
            if (auto sk_scene = editor_state.editor_scene->GetScene()) {
                GWS_PROFILE_ZONE("characters");
                const bool sk_playing = editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying();
                auto* sk_pm = editor_state.scene_playback_manager.get();
                const schizo::scene::Entity* sk_player = sk_playing ? sk_pm->GetPlayerEntity() : nullptr;
                // First person: the player has no third-person camera rig.
                bool sk_first_person = true;
                if (sk_player) {
                    const uint32_t pid = ecs_bridge.ecs_entity_id(sk_player->GetTransform());
                    if (pid != schizo::editor::kNoEcsEntity) {
                        static schizo::ecs::CameraRig sk_rig_scratch;
                        if (const auto* rig = schizo::editor::play_camera_rig(ecs_bridge.world(), static_cast<schizo::ecs::Entity>(pid),
                                                                              editor_state.player_weapon.hud().weapon_id, sk_rig_scratch))
                            sk_first_person = !rig->third_person;
                    }
                }
                // GWS_TEST_PLAY_CAMERA: the game drawn from a fixed camera outside the
                // player -- the player's own body is seen there, animated.
                if (static const bool outside = std::getenv("GWS_TEST_PLAY_CAMERA") != nullptr; outside) sk_first_person = false;
                auto is_player_part = [&](const schizo::scene::Entity* e) {
                    for (const schizo::scene::Entity* q = e; q && sk_player; q = q->GetParent().get())
                        if (q == sk_player) return true;
                    return false;
                };
                const auto& pw_hud = editor_state.player_weapon.hud();

                // ---- what a gameplay-driven character is doing -------------------
                auto resolve = [](CharAnim& ca, schizo::editor::ImportedSkinnedActor& a, const std::string& clips) {
                    if (ca.resolved_from == clips && ca.resolved_actor == &a) return;
                    ca.resolved_from = clips;
                    ca.resolved_actor = &a;
                    for (int& c : ca.clip) c = -1;
                    static const char* states[CharAnim::kStates] = {"idle", "walk", "run", "crouch", "crouch_walk", "aim",
                                                                    "fire", "reload", "hit", "death", "draw",
                                                                    "walk_back", "strafe_left", "strafe_right", "jump", "fall",
                                                                    "land", "melee", "aim_melee",
                                                                    "run_back", "strafe_run_left", "strafe_run_right",
                                                                    "getup_face_up", "getup_face_down"};
                    size_t at = 0;
                    while (at < clips.size()) {
                        const size_t endp = clips.find(',', at);
                        const std::string item = clips.substr(at, endp == std::string::npos ? std::string::npos : endp - at);
                        const size_t eq = item.find('=');
                        if (eq != std::string::npos)
                            for (int s = 0; s < CharAnim::kStates; ++s)
                                if (item.substr(0, eq) == states[s]) ca.clip[s] = a.find_clip(item.substr(eq + 1));
                        if (endp == std::string::npos) break;
                        at = endp + 1;
                    }
                };

                // Animation level of detail on the CPU (Play): the same schedule as the
                // GPU skinning -- a character near or in view within 70 m is posed every
                // frame, farther ones every 2nd or 4th, ones well out of view every 8th,
                // each turn with the time it skipped: posing scales with how many
                // are near, not with how many there are. GWS_NO_ANIM_LOD: all.
                const bool no_anim_lod_cpu = ::gws::live::on(::gws::live::NoAnimLod);
                glm::vec3 alod_eye(0.0f), alod_fwd(0.0f, 0.0f, -1.0f);
                bool alod_on = false;
                if (!no_anim_lod_cpu && sk_playing)
                    if (auto* lc = sk_pm->GetPlaybackCamera(); lc && lc->GetTransform()) {
                        alod_eye = lc->GetTransform()->GetWorldPosition();
                        alod_fwd = lc->GetTransform()->GetWorldRotation() * glm::vec3(0.0f, 0.0f, -1.0f);
                        alod_on = true;
                    }
                // Seconds to advance this actor now, or < 0: not this frame.
                auto anim_dt = [&](uint32_t id, const schizo::editor::ImportedSkinnedActor& a, const glm::vec3& at, bool always) {
                    CharAnim& c = char_anim[id];
                    c.pending += delta_time;
                    bool now = always || !alod_on || !a.skinned_once() || a.has_events();   // events are gameplay: never late
                    if (!now) {
                        const glm::vec3 d = at - alod_eye;
                        const float dist = glm::length(d);
                        const bool ahead = glm::dot(d, alod_fwd) > dist * 0.34f;
                        const uint32_t every = dist < 30.0f ? 1u : !ahead ? 8u : dist < 70.0f ? 1u : dist < 140.0f ? 2u : 4u;
                        now = (static_cast<uint32_t>(frame_count) + id) % every == 0;
                    }
                    if (!now) return -1.0f;
                    const float out = std::min(c.pending, 0.5f);
                    c.pending = 0.0f;
                    return out;
                };
                // A clip's events (its `.events` file), on the gameplay event bus as
                // anim.<name>: the entity is the instigator, the clip the param.
                // GWS_TEST_BLAST_NEAR=<play frame>[,reach]: at that frame of Play a blast goes
                // off 2.5 m from the NPC agent nearest the player (toward the player), knocking
                // down whoever is within `reach` m (5) -- no damage (a test of knockdowns).
                // GWS_TEST_KILL_NEAR=<play frame>[,radius]: at that frame of Play every NPC
                // agent within `radius` m (30) of the player loses all its health -- it dies
                // as if shot (a test of how bodies fall). Never saved.
                editor_state.blasts.erase(std::remove_if(editor_state.blasts.begin(), editor_state.blasts.end(),
                                                         [&](const auto& b) { return b.frame + 2 < static_cast<uint64_t>(frame_count); }),
                                          editor_state.blasts.end());
                if (static const char* blast_near = std::getenv("GWS_TEST_BLAST_NEAR"); blast_near && sk_playing && sk_player) {
                    static int blast_at = -1, blast_frames = 0;
                    static float blast_reach = 5.0f;
                    static bool blast_parsed = false, blasted = false;
                    if (!blast_parsed) { blast_parsed = true; std::sscanf(blast_near, "%d,%f", &blast_at, &blast_reach); }
                    if (!blasted && ++blast_frames >= blast_at) {
                        blasted = true;
                        const glm::vec3 me = sk_player->GetTransform()->GetWorldPosition();
                        const schizo::scene::Entity* nearest = nullptr;
                        float best = 1e9f;
                        for (const auto& e : sk_scene->GetEntities()) {
                            if (!e) continue;
                            const auto* ag = std::as_const(*e).GetNpcAgentComponent();
                            if (!ag || !ag->enabled) continue;
                            const float d = glm::distance(e->GetTransform()->GetWorldPosition(), me);
                            if (d < best) { best = d; nearest = e.get(); }
                        }
                        if (nearest) {
                            const glm::vec3 at = nearest->GetTransform()->GetWorldPosition();
                            glm::vec3 to_me = me - at;
                            to_me.y = 0.0f;
                            const glm::vec3 blast = at + (glm::length(to_me) > 1e-3f ? glm::normalize(to_me) * 2.5f : glm::vec3(2.5f, 0.0f, 0.0f));
                            editor_state.blasts.push_back({blast, blast_reach, 1.0f, static_cast<uint64_t>(frame_count)});
                            spdlog::info("[test] blast near: at {:.1f} {:.1f} {:.1f}, {:.0f} m from '{}' (reach {:.0f} m)", blast.x, blast.y, blast.z, 2.5f,
                                         nearest->GetName(), blast_reach);
                        }
                    }
                }
                if (static const char* kill_near = std::getenv("GWS_TEST_KILL_NEAR"); kill_near && sk_playing && sk_player) {
                    static int kill_at = -1, play_frames = 0;
                    static float kill_radius = 30.0f;
                    static bool kill_parsed = false, killed = false;
                    if (!kill_parsed) { kill_parsed = true; std::sscanf(kill_near, "%d,%f", &kill_at, &kill_radius); }
                    if (!killed && ++play_frames >= kill_at) {
                        killed = true;
                        const glm::vec3 me = sk_player->GetTransform()->GetWorldPosition();
                        int n = 0;
                        for (const auto& e : sk_scene->GetEntities()) {
                            if (!e) continue;
                            const auto* ag = std::as_const(*e).GetNpcAgentComponent();
                            if (!ag || !ag->enabled || glm::distance(e->GetTransform()->GetWorldPosition(), me) > kill_radius) continue;
                            const uint32_t eid = ecs_bridge.ecs_entity_id(e->GetTransform());
                            const auto ee = static_cast<schizo::ecs::Entity>(eid);
                            if (eid == schizo::editor::kNoEcsEntity || !ecs_bridge.world().valid(ee)) continue;
                            if (auto* attrs = ecs_bridge.world().try_get<schizo::ecs::AttributeSet>(ee)) { attrs->set("Health", 0.0f); ++n; }
                        }
                        spdlog::info("[test] kill near: {} agents within {:.0f} m of the player", n, kill_radius);
                    }
                }
                // Posing runs as jobs: each character's clips, blending and look touch
                // only its own actor (and read the shared clips), so a pass queues
                // them and poses them all at once on the job system; what they
                // publish (clip events) goes out afterwards, in queue order, on this
                // thread. Held things (pass 1) read their holder's bones, so a pass
                // is finished before the next begins.
                struct PoseJob {
                    std::shared_ptr<schizo::scene::Entity> who;
                    schizo::editor::ImportedSkinnedActor* actor = nullptr;
                    float step = 0.0f;
                    bool look = false;
                    glm::vec3 look_point{0.0f};
                    float look_weight = 0.0f, look_aim = 0.0f, look_dt = 0.0f;
                    bool feet = false, lean = false;
                    float feet_weight = 0.0f;
                    glm::vec3 accel{0.0f};
                    bool warp = false;
                    glm::vec2 warp_dir{0.0f, 1.0f};
                    float warp_stride = 1.0f, warp_turn = 0.0f;
                };
                // The ground under feet: static bodies only (terrain, buildings), never a
                // character. Jolt's queries are safe from the posing jobs (nothing steps now).
                auto* feet_pw = sk_pm ? sk_pm->GetPhysicsWorld() : nullptr;
                const schizo::editor::ImportedSkinnedActor::GroundFn feet_ground =
                    [feet_pw](const glm::vec3& from, const glm::vec3& down, float reach, glm::vec3& hit, glm::vec3& normal) {
                        if (!feet_pw) return false;
                        const auto h = feet_pw->raycast_static(from, down, reach);
                        if (!h.hit) return false;
                        hit = h.position;
                        normal = h.normal;
                        return true;
                    };
                // GWS_NO_FOOT_IK=1 / GWS_NO_FOOT_LOCK=1 / GWS_NO_LEAN=1: without (to compare).
                const bool no_foot_ik = ::gws::live::on(::gws::live::NoFootIk);
                const bool no_foot_lock = ::gws::live::on(::gws::live::NoFootLock);
                const bool no_springs = ::gws::live::on(::gws::live::NoSprings);
                const bool no_lean = ::gws::live::on(::gws::live::NoLean);
                std::vector<PoseJob> pose_jobs;
                // Melee fighters' bodies: their blades and root motion read once they are posed.
                struct MeleeBody { schizo::ecs::Entity e; schizo::editor::ImportedSkinnedActor* actor; uint32_t who; bool player; };
                std::vector<MeleeBody> melee_after;
                schizo::editor::ImportedSkinnedActor* player_body = nullptr;   // (the weapon in its hand, seen from outside)
                auto advance_clip = [&](const std::shared_ptr<schizo::scene::Entity>& who,
                                        schizo::editor::ImportedSkinnedActor& a, float step) -> PoseJob& {
                    pose_jobs.push_back(PoseJob{who, &a, step});
                    return pose_jobs.back();
                };
                auto publish_clip_events = [&](const std::shared_ptr<schizo::scene::Entity>& who,
                                               schizo::editor::ImportedSkinnedActor& a) {
                    if (!a.has_events()) return;
                    for (auto& fe : a.take_events()) {
                        schizo::ecs::GameplayEvent ev;
                        ev.name = "anim." + fe.name;
                        ev.param = fe.param.empty() ? fe.clip : fe.clip + "|" + fe.param;
                        ev.value = fe.time;
                        const uint32_t eid = ecs_bridge.ecs_entity_id(who->GetTransform());
                        if (eid != schizo::editor::kNoEcsEntity) ev.instigator = static_cast<schizo::ecs::Entity>(eid);
                        ecs_bridge.events().publish(ev);
                        const bool log_events = ::gws::live::on(::gws::live::LogAnimEvents);
                        if (log_events) spdlog::info("[test] anim event {} ({} at {:.2f} s) on '{}'", ev.name, fe.clip, fe.time, who->GetName());
                    }
                };
                // GWS_ANIM_SERIAL=1: pose on this thread (to compare).
                const bool anim_serial = ::gws::live::on(::gws::live::AnimSerial);
                auto flush_poses = [&]() {
                    if (pose_jobs.empty()) return;
                    auto pose_one = [&](size_t i) {
                        PoseJob& j = pose_jobs[i];
                        // In the order of a frame's pose: the clips, then the feet on the
                        // ground, then the body's lean, then where it looks and aims.
                        j.actor->advance(j.step);
                        if (j.warp) j.actor->warp_locomotion(j.warp_dir, j.warp_stride, j.warp_turn, j.look_dt);
                        if (j.feet) j.actor->place_feet(feet_ground, j.feet_weight, j.look_dt, !no_foot_lock);
                        if (j.lean) j.actor->lean_into(j.accel, 0.5f, j.look_dt);
                        if (j.look) j.actor->look_at(j.look_point, j.look_weight, j.look_aim, j.look_dt);
                        if (!no_springs && j.actor->has_springs()) j.actor->update_springs(j.look_dt);
                    };
                    if (anim_serial || pose_jobs.size() < 3) {
                        for (size_t i = 0; i < pose_jobs.size(); ++i) pose_one(i);
                    } else {
                        gws::jobs::JobSystem::instance().parallel_for(0, pose_jobs.size(), pose_one, 1);
                    }
                    for (PoseJob& j : pose_jobs) publish_clip_events(j.who, *j.actor);
                    pose_jobs.clear();
                };
                for (int sk_pass = 0; sk_pass < 2; ++sk_pass) {
                for (const auto& ent : sk_scene->GetEntities()) {
                    if (!ent) continue;
                    const auto* smc = std::as_const(*ent).GetSkinnedMeshComponent();
                    if (!smc || !smc->active()) continue;
                    const bool attached = !smc->attach_bone.empty() && ent->GetParent();
                    if ((sk_pass == 0) == attached) continue;
                    if (sk_playing && !ent->IsActiveInHierarchy()) continue;
                    auto* actor = skinned_actors.get_or_create(
                        ent->GetId(), smc->gltf_path, &device,
                        mat_layout, mat_pool, &texture_manager);
                    if (!actor) continue;
                    auto* sk_tf = ent->GetTransform();
                    if (!sk_tf) continue;

                    CharAnim& ca = char_anim[ent->GetId()];
                    const bool is_player = is_player_part(ent.get());
                    if (is_player && !attached && fp_src_path.empty()) { fp_src_path = smc->gltf_path; fp_src_clips = smc->clips; }
                    if (is_player && !attached && !player_body && smc->drive_from_gameplay) player_body = actor;

                    if (attached) {
                        // Held: drawn at the parent's bone.
                        auto* parent_actor = skinned_actors.get_or_create(
                            ent->GetParent()->GetId(), std::as_const(*ent->GetParent()).GetSkinnedMeshComponent()->gltf_path,
                            &device, mat_layout, mat_pool, &texture_manager);
                        glm::mat4 at = sk_tf->GetWorldMatrix();
                        if (parent_actor) {
                            const int bone = parent_actor->find_bone(smc->attach_bone);
                            const glm::vec3 r = glm::radians(smc->attach_rot);
                            const glm::mat4 off = glm::translate(glm::mat4(1.0f), smc->attach_pos) *
                                                  glm::mat4_cast(glm::quat(r));
                            at = parent_actor->bone_world(bone) * off * glm::scale(glm::mat4(1.0f), sk_tf->GetLocalScale());
                        }
                        if (world_stands && actor->skinned_once()) {   // it keeps the pose it had
                            actor->set_model(at);
                            if (is_player && sk_first_person) fp_hidden_actors.insert(actor);
                            continue;
                        }
                        // Fires and reloads with its holder.
                        if (smc->drive_from_gameplay) {
                            resolve(ca, *actor, smc->clips);
                            const CharAnim& holder = char_anim[ent->GetParent()->GetId()];
                            if (holder.fired_now && ca.clip[CharAnim::Fire] >= 0)
                                actor->play(ca.clip[CharAnim::Fire], false, 0.0f, 1.0f, true);
                            else if (holder.reload_now && ca.clip[CharAnim::Reload] >= 0)
                                actor->play(ca.clip[CharAnim::Reload], false, 0.05f, 1.0f, true);
                            else if ((actor->finished() || actor->clip_index() == static_cast<size_t>(std::max(ca.clip[CharAnim::Idle], 0))) &&
                                     ca.clip[CharAnim::Idle] >= 0)
                                actor->play(ca.clip[CharAnim::Idle], true, 0.1f);
                        }
                        if (!smc->playing) actor->refresh_pose();
                        else if (const float adt = anim_dt(ent->GetId(), *actor, glm::vec3(at[3]), is_player); adt >= 0.0f)
                            advance_clip(ent, *actor, adt * smc->speed);
                        actor->set_model(at);
                        if (is_player && sk_first_person && sk_playing) fp_hidden_actors.insert(actor);
                        continue;
                    }

                    // Choose the clip from how fast the entity is ACTUALLY
                    // moving, when asked to. This is what makes an NPC agent
                    // walking a navmesh path play its walk cycle without either
                    // system knowing the other exists.
                    int want_clip = smc->clip_index;
                    auto& loco = editor_state.locomotion[ent->GetId()];
                    // A rebase teleports the entity; without this it reads
                    // as an enormous one-frame speed and snaps every
                    // character into its run cycle.
                    if (origin_shift_this_frame != glm::vec3(0.0f))
                        schizo::editor::locomotion_apply_origin_shift(loco, origin_shift_this_frame);
                    if (world_stands && actor->skinned_once()) {
                        actor->set_model(sk_tf->GetWorldMatrix());
                        if (is_player && sk_first_person && smc->drive_from_gameplay) fp_hidden_actors.insert(actor);
                        continue;
                    }
                    const bool mv = schizo::editor::locomotion_wants_move(
                        loco, sk_tf->GetWorldPosition(), delta_time, smc->move_threshold);
                    if (smc->drive_from_motion) want_clip = mv ? smc->move_clip : smc->idle_clip;

                    if (smc->drive_from_gameplay && sk_playing) {
                        // ---- a character in Play: its clips from what it does ----
                        resolve(ca, *actor, smc->clips);
                        if (!smc->upper_body.empty() && ca.upper_from != smc->upper_body) {
                            actor->set_upper_body(smc->upper_body);
                            ca.upper_from = smc->upper_body;
                        }
                        // Whose doing it reads: the player (for its model, a
                        // child of the player), else the NPC agent it is or
                        // belongs to (a body under an agent).
                        const schizo::scene::Entity* who = ent.get();
                        bool network_fighter=false;
                        if (is_player) who = sk_player;
                        else
                            for (const schizo::scene::Entity* q = ent.get(); q; q = q->GetParent().get()) {
                                auto id=ecs_bridge.ecs_entity_id(q->GetTransform());auto e=static_cast<schizo::ecs::Entity>(id);
                                if(id!=schizo::editor::kNoEcsEntity&&ecs_bridge.world().valid(e))if(auto* tags=ecs_bridge.world().try_get<schizo::ecs::GameplayTags>(e);tags&&tags->has("network.fighter")){who=q;network_fighter=true;break;}
                                if (const auto* qa = std::as_const(*q).GetNpcAgentComponent(); qa && qa->enabled) { who = q; break; }
                            }
                        const bool dead = schizo::editor::EditorNpcAgents::dead(ecs_bridge, who->GetTransform());
                        // Melee (0.9.1): whose fighter this body shows (its moves play on it).
                        schizo::ecs::Entity melee_e = schizo::ecs::null_entity;
                        if (const uint32_t mid = ecs_bridge.ecs_entity_id(who->GetTransform()); mid != schizo::editor::kNoEcsEntity)
                            melee_e = static_cast<schizo::ecs::Entity>(mid);
                        const bool melee_fighter = editor_state.melee_play.fighting(ecs_bridge.world(), melee_e);
                        bool aiming = false, staggered = false;
                        uint32_t shots = ca.shots;
                        bool reloading = false, crouched = false, melee = false;
                        float speed = loco.speed;
                        glm::vec3 hvel = loco.velocity;
                        float vy = loco.vy;
                        bool grounded = loco.grounded;
                        uint32_t move_events = 0;
                        glm::vec3 look_point(0.0f);
                        float look_weight = 0.0f;
                        if (is_player) {
                            aiming = pw_hud.armed;                       // a gun in hand: held up
                            if (pw_hud.fired) ++shots;
                            reloading = pw_hud.reloading;
                            const auto& mst = sk_pm->GetPlayerMovementState();
                            crouched = mst.crouched;
                            speed = glm::length(glm::vec2(mst.velocity.x, mst.velocity.z));
                            hvel = glm::vec3(mst.velocity.x, 0.0f, mst.velocity.z);
                            vy = mst.velocity.y;
                            grounded = mst.grounded || mst.mode == schizo::ecs::MoveMode::Climb ||
                                       mst.mode == schizo::ecs::MoveMode::Swim || mst.mode == schizo::ecs::MoveMode::Mantle;
                            move_events = mst.events;
                            if (const auto* wd = schizo::ecs::find_weapon(pw_hud.weapon_id)) melee = wd->melee;
                        } else {
                            const auto ai = editor_state.npc_agents.anim_of(who->GetId());
                            aiming = ai.aiming;
                            shots = ai.shots;
                            staggered = ai.staggered;
                            look_point = ai.look;
                            look_weight = ai.look_weight;
                            // Online, a client runs no AI: the host sends what each NPC looks at,
                            // whether it aims and when it flinches (its graph poses it from that).
                            if (const auto* ra = editor_state.online_game.remote_anim(who->GetId())) {
                                look_point = ra->look;
                                look_weight = ra->look_weight;
                                aiming = aiming || (ra->flags & 1u);
                                staggered = (ra->flags & 2u) != 0;
                            } else if (!editor_state.online_game.client()) {
                                editor_state.online_game.actor_anim(who->GetId(), look_point, look_weight, (aiming ? 1u : 0u) | (staggered ? 2u : 0u));
                            }
                            if(network_fighter||editor_state.online_game.client()){
                                auto id=ecs_bridge.ecs_entity_id(who->GetTransform());auto e=static_cast<schizo::ecs::Entity>(id);
                                if(id!=schizo::editor::kNoEcsEntity&&ecs_bridge.world().valid(e))if(auto* ws=ecs_bridge.world().try_get<schizo::ecs::WeaponState>(e)){aiming=!ws->weapon_id.empty();shots=uint32_t(ws->rounds_fired);reloading=ws->reloading>0;
                                    if(const auto* wd=schizo::ecs::find_weapon(ws->weapon_id))melee=wd->melee;}
                            }
                        }
                        ca.fired_now = shots != ca.shots;
                        ca.shots = shots;
                        ca.reload_now = reloading && !ca.reloading;
                        ca.reloading = reloading;
                        ca.hands_busy = reloading || melee || dead;
                        const bool hit_now = staggered && !ca.staggered;
                        ca.staggered = staggered;
                        // A hit knocks the upper body away from what it fights (else back),
                        // over and above the hit clip; the lean's spring brings it back.
                        if (hit_now && !dead) {
                            glm::vec3 away = sk_tf->GetWorldPosition() - look_point;
                            if (look_weight <= 0.0f || glm::length(glm::vec2(away.x, away.z)) < 1e-3f) away = -(sk_tf->GetWorldRotation() * glm::vec3(0.0f, 0.0f, 1.0f));
                            actor->set_model(sk_tf->GetWorldMatrix());
                            actor->flinch(away);
                        }
                        const int* C = ca.clip;
                        auto clip_or = [&](int a, int b) { return a >= 0 ? a : b; };
                        const bool upper = !smc->upper_body.empty();
                        const bool anim_legacy = ::gws::live::on(::gws::live::AnimLegacy);
                        const bool no_loco_warp_g = ::gws::live::on(::gws::live::NoLocoWarp);
                        if (!anim_legacy) {
                            // ---- its animation graph -----------------------------------------
                            // Its own .animgraph (Graph), else the humanoid graph built from its
                            // Clips (editor/include/humanoid_graph.h). Gameplay sets the
                            // parameters it has (by name); the graph chooses; shots, swings,
                            // reloads and hits are montages on its "upper" slot.
                            const std::string graph_key = smc->clips + "|" + smc->upper_body + "|" + smc->graph;
                            if (ca.graph_from != graph_key || ca.graph_actor != actor || !actor->has_graph()) {
                                auto measured = [&](int clip, glm::vec2 fallback) {
                                    const auto& li = actor->loco_info(clip);
                                    return li.valid ? li.dir * li.speed : fallback;
                                };
                                std::shared_ptr<const schizo::renderer::animgraph::GraphDef> def;
                                if (!smc->graph.empty()) {
                                    schizo::editor::AnimGraph doc;
                                    if (schizo::editor::load_anim_graph(schizo::editor::resolve_asset_path(smc->graph), doc)) {
                                        auto built = schizo::editor::build_runtime_graph(doc, [&](const std::string& n) { return actor->find_clip(n); }, measured);
                                        for (const auto& p : built.problems) spdlog::warn("[anim] graph '{}': {}", smc->graph, p);
                                        def = built.def;
                                    } else {
                                        spdlog::warn("[anim] graph '{}' could not be read: the built-in humanoid graph instead", smc->graph);
                                    }
                                }
                                if (!def) {
                                    schizo::editor::HumanoidClips hc;
                                    hc.idle = C[CharAnim::Idle]; hc.walk = C[CharAnim::Walk]; hc.run = C[CharAnim::Run];
                                    hc.crouch = C[CharAnim::Crouch]; hc.crouch_walk = C[CharAnim::CrouchWalk]; hc.aim = C[CharAnim::Aim];
                                    hc.walk_back = C[CharAnim::WalkBack]; hc.strafe_left = C[CharAnim::StrafeLeft]; hc.strafe_right = C[CharAnim::StrafeRight];
                                    hc.jump = C[CharAnim::Jump]; hc.fall = C[CharAnim::Fall]; hc.land = C[CharAnim::Land];
                                    hc.melee_idle = C[CharAnim::MeleeIdle]; hc.run_back = C[CharAnim::RunBack];
                                    hc.strafe_run_left = C[CharAnim::StrafeRunLeft]; hc.strafe_run_right = C[CharAnim::StrafeRunRight];
                                    hc.death = C[CharAnim::Death];
                                    def = schizo::editor::build_humanoid_graph(hc, measured, smc->upper_body).def;
                                }
                                actor->set_graph(def);
                                ca.gp = schizo::editor::GameplayParams::find(*def);
                                ca.graph_from = graph_key;
                                ca.graph_actor = actor;
                            }
                            auto& g = actor->graph();
                            const auto& gdef = g.def();
                            const auto& gp = ca.gp;
                            // The Inspector's "Save the graph it runs": as a document in the project.
                            // GWS_TEST_SAVE_GRAPH=<entity name>: the same, once, for that entity (a test).
                            static const char* save_graph_env = std::getenv("GWS_TEST_SAVE_GRAPH");
                            const bool save_for_test = save_graph_env && !ca.graph_saved && ent->GetName() == save_graph_env;
                            if (editor_state.save_graph_of == static_cast<int64_t>(ent->GetId()) || save_for_test) {
                                editor_state.save_graph_of = -1;
                                ca.graph_saved = true;
                                const auto doc = schizo::editor::document_from_graph(gdef, [&](int c) { return c >= 0 ? actor->clip_name(static_cast<size_t>(c)) : std::string(); });
                                std::error_code ec;
                                std::filesystem::create_directories(schizo::editor::project_root() / "assets" / "animgraphs", ec);
                                const std::string rel = "assets/animgraphs/" + std::filesystem::path(smc->gltf_path).stem().string() + ".animgraph";
                                const bool ok = schizo::editor::save_anim_graph((schizo::editor::project_root() / rel).string(), doc);
                                editor_state.set_status(ok ? "Saved its graph as " + rel + " -- set it as Graph to use it, open it to edit it"
                                                           : "Could not save " + rel);
                                spdlog::info("[anim] {} '{}': its graph as {}", ok ? "saved" : "could not save", ent->GetName(), rel);
                            }
                            const float sdt = static_cast<float>(delta_time);
                            const bool moving = speed > std::max(0.25f, smc->move_threshold);
                            // The air: up (a jump) or falling, and the landing after a drop.
                            const bool jumped_now = (move_events & schizo::ecs::kMoveJumped) || (move_events & schizo::ecs::kMoveAirJumped) ||
                                                    (!is_player && !grounded && !ca.airborne && vy > 2.5f);
                            if (!grounded) {
                                ca.air_time += sdt;
                                if (jumped_now) { ca.jumped = true; ca.air_time = std::max(ca.air_time, 0.2f); }
                                if (ca.air_time > 0.15f) ca.airborne = true;
                                ca.fall_speed = std::max(ca.fall_speed, -vy);
                            } else {
                                const bool landed = ca.airborne;
                                if (landed && ca.fall_speed > 4.0f) ca.land_left = std::clamp(ca.fall_speed / 14.0f, 0.25f, 0.6f);
                                if (landed && ca.fall_speed > 2.0f) actor->pelvis_impulse(std::min(ca.fall_speed * 0.5f, 3.5f));
                                ca.airborne = ca.jumped = false;
                                ca.air_time = ca.fall_speed = 0.0f;
                            }
                            ca.land_left = std::max(0.0f, ca.land_left - sdt);
                            // Its velocity in the model (+Z ahead, +X its left), and where that falls
                            // in the locomotion space (slower than a walk: out to the walk, its clips
                            // slowed; a way it has no clips for: the nearest, legs turned).
                            glm::vec3 vm = glm::inverse(sk_tf->GetWorldRotation()) * hvel;
                            const glm::vec2 vel(vm.x, vm.z);
                            float slow = 1.0f, turn = 0.0f;
                            const auto& base_states = gdef.layers[0].states;
                            const glm::vec2 q = gp.loco_state >= 0 ? schizo::editor::loco_query(base_states[static_cast<size_t>(gp.loco_state)].space, vel, &slow, &turn) : vel;
                            g.set(gp.vx, q.x);
                            g.set(gp.vz, q.y);
                            g.set(gp.speed, speed);
                            g.set_bool(gp.moving, moving);
                            g.set_bool(gp.airborne, ca.airborne);
                            g.set_bool(gp.jumped, ca.jumped);
                            g.set_bool(gp.landing, ca.land_left > 0.0f && !moving);
                            g.set_bool(gp.crouched, crouched);
                            g.set_bool(gp.dead, dead);
                            g.set_bool(gp.aiming, aiming);
                            g.set_bool(gp.melee, melee);
                            // Rate and stride share what the playing state's clips (blended where
                            // the velocity falls) cannot cover: the rate into the state's rate
                            // parameter, the stride and the legs' turn into the warps. Without
                            // moving: back to 1. GWS_NO_LOCO_WARP=1: rate alone.
                            ca.warp = false;
                            {
                                using schizo::renderer::animgraph::NodeKind;
                                const int st = g.state(0);
                                const auto& sd = base_states[static_cast<size_t>(std::max(0, st))];
                                float rate = 1.0f;
                                auto split = [&](float ratio, bool sideways, float& stride_out) {
                                    stride_out = no_loco_warp_g ? 1.0f : std::clamp(std::sqrt(ratio), 0.8f, sideways ? 1.15f : 1.3f);
                                    rate = std::clamp(ratio / stride_out, 0.5f, 2.5f);
                                };
                                const bool on_feet = moving && grounded && !ca.airborne && !dead;
                                if (on_feet && st == gp.loco_state && sd.kind == NodeKind::Blend2D) {
                                    std::vector<schizo::renderer::animgraph::BlendWeight> w;
                                    float over = 1.0f;
                                    sd.space.weights(q, sd.radial, w, &over);
                                    glm::vec2 vb(0.0f);
                                    for (const auto& x : w) vb += sd.space.samples[static_cast<size_t>(x.sample)].at * x.w;
                                    if (glm::length(vb) > 0.05f) {
                                        const glm::vec2 dir = glm::normalize(vb);
                                        float stride = 1.0f;
                                        split(speed / glm::length(vb), std::abs(dir.x) > 0.7f, stride);
                                        ca.warp = !no_loco_warp_g;
                                        ca.warp_dir = dir;
                                        ca.warp_stride = stride;
                                        ca.warp_turn = turn;
                                    }
                                    if (const bool log_warp = ::gws::live::on(::gws::live::LogAnim); log_warp && is_player && frame_count % 20 == 0) {
                                        std::string ws;
                                        for (const auto& x : w) {
                                            const int cl = sd.space.samples[static_cast<size_t>(x.sample)].clip;
                                            ws += fmt::format(" {}={:.2f}", cl >= 0 ? actor->clip_name(static_cast<size_t>(cl)) : std::string("middle"), x.w);
                                        }
                                        spdlog::info("[test] warp: player at {:.2f} m/s (in the model toward {:.2f}, {:.2f}), blended{} ({:.2f} m/s): stride x{:.2f}, rate x{:.2f}, legs turned {:.1f} degrees",
                                                     speed, vel.x, vel.y, ws, glm::length(vb), ca.warp_stride, rate, glm::degrees(turn));
                                    }
                                } else if (on_feet && sd.kind == NodeKind::Clip && sd.loop && sd.clip >= 0) {
                                    // A locomotion clip of its own (a crouch walk): its measured speed and way.
                                    const auto& li = actor->loco_info(sd.clip);
                                    if (li.valid && li.speed > 0.1f) {
                                        float stride = 1.0f;
                                        split(speed / li.speed, std::abs(li.dir.x) > 0.7f, stride);
                                        ca.warp = !no_loco_warp_g;
                                        ca.warp_dir = li.dir;
                                        ca.warp_stride = stride;
                                        ca.warp_turn = 0.0f;
                                        if (glm::length(vel) > 0.2f) {
                                            const glm::vec2 v = glm::normalize(vel);
                                            ca.warp_turn = std::clamp(std::atan2(li.dir.y * v.x - li.dir.x * v.y, glm::dot(li.dir, v)), glm::radians(-50.0f), glm::radians(50.0f));
                                        }
                                    }
                                }
                                if (sd.rate_param >= 0) g.set(sd.rate_param, rate);
                            }
                            // The arms: a shot (or a swing), a reload, a hit -- one-shots on the upper slot.
                            const char* arms_slot = gdef.slot("upper") >= 0 ? "upper" : "full";
                            const bool melee_body = editor_state.melee_play.drive_body(ecs_bridge.world(), melee_e, *actor, ent->GetId(), dead);
                            if (dead) {
                                if (!ca.dead) actor->stop_montage(arms_slot, 0.1f);
                            } else if (melee_body) {
                                // its moves play on it (melee_play.h): no shots, swings or flinches of its own
                            } else {
                                int arms = -1;
                                if (ca.fired_now && melee && C[CharAnim::Melee] >= 0) arms = C[CharAnim::Melee];
                                else if (ca.fired_now && C[CharAnim::Fire] >= 0) arms = C[CharAnim::Fire];
                                else if (ca.reload_now && C[CharAnim::Reload] >= 0) arms = C[CharAnim::Reload];
                                else if (hit_now && C[CharAnim::Hit] >= 0) arms = C[CharAnim::Hit];
                                if (arms >= 0) actor->play_montage(arms, arms_slot, 1.0f, 0.06f, 0.2f);
                            }
                            ca.dead = dead;
                            // GWS_TEST_LOG_ANIM=1: the player's graph, when its states change.
                            if (const bool log_graph = ::gws::live::on(::gws::live::LogAnim); log_graph && is_player) {
                                std::string said;
                                for (size_t l = 0; l < gdef.layers.size(); ++l) said += (l ? " / " : "") + g.state_name(static_cast<int>(l));
                                if (said != ca.graph_said) {
                                    spdlog::info("[test] graph: player {} (speed {:.1f}{}{}{})", said, speed, crouched ? ", crouched" : "",
                                                 ca.airborne ? ", in the air" : "", aiming ? ", aiming" : "");
                                    ca.graph_said = said;
                                }
                            }
                        } else if (dead) {
                            if (!ca.dead && C[CharAnim::Death] >= 0) actor->play(C[CharAnim::Death], false, 0.12f);
                            actor->play_upper(-1, false, 0.1f);
                            ca.dead = true;
                        } else {
                            ca.dead = false;
                            // The legs: standing, walking or running (crouched or not), the
                            // way it moves relative to where it faces (the model's +Z) --
                            // ahead, back, or sideways; in the air jumping, then falling,
                            // and landing after a drop.
                            const bool moving = speed > std::max(0.25f, smc->move_threshold);
                            const float sdt = static_cast<float>(delta_time);
                            if (moving && glm::length(hvel) > 0.2f) {
                                glm::vec3 fwd = sk_tf->GetWorldRotation() * glm::vec3(0.0f, 0.0f, 1.0f);
                                fwd.y = 0.0f;
                                if (glm::length(fwd) > 1e-3f) {
                                    fwd = glm::normalize(fwd);
                                    const glm::vec3 right = glm::cross(fwd, glm::vec3(0.0f, 1.0f, 0.0f));
                                    const glm::vec3 v = glm::normalize(hvel);
                                    const float along = glm::dot(v, fwd), across = glm::dot(v, right);
                                    // Kept until another way is clearly meant (no flicker on diagonals).
                                    const int want = along < -0.45f ? 1 : across > 0.75f ? 3 : across < -0.75f ? 2 : along > 0.3f ? 0 : ca.dir;
                                    ca.dir = want;
                                    // GWS_TEST_LOG_ANIM=1: the player's body -- the way it goes relative to where it faces.
                                    if (const bool log_anim = ::gws::live::on(::gws::live::LogAnim); log_anim && is_player && frame_count % 20 == 0)
                                        spdlog::info("[test] anim: player speed {:.1f} along {:.2f} across {:.2f} -> way {} (0 ahead 1 back 2 left 3 right)",
                                                     speed, along, across, ca.dir);
                                }
                            } else {
                                ca.dir = 0;
                            }
                            // The air.
                            const bool jumped_now = (move_events & schizo::ecs::kMoveJumped) || (move_events & schizo::ecs::kMoveAirJumped) ||
                                                    (!is_player && !grounded && !ca.airborne && vy > 2.5f);
                            if (!grounded) {
                                ca.air_time += sdt;
                                if (jumped_now) { ca.jumped = true; ca.air_time = std::max(ca.air_time, 0.2f); }
                                if (ca.air_time > 0.15f) ca.airborne = true;
                                ca.fall_speed = std::max(ca.fall_speed, -vy);
                            } else {
                                const bool landed = ca.airborne;
                                if (landed && ca.fall_speed > 4.0f && C[CharAnim::Land] >= 0)
                                    ca.land_left = std::clamp(ca.fall_speed / 14.0f, 0.25f, 0.6f);
                                // The legs take the landing: the pelvis dips with the fall and springs back.
                                if (landed && ca.fall_speed > 2.0f) actor->pelvis_impulse(std::min(ca.fall_speed * 0.5f, 3.5f));
                                ca.airborne = ca.jumped = false;
                                ca.air_time = ca.fall_speed = 0.0f;
                            }
                            ca.land_left = std::max(0.0f, ca.land_left - sdt);
                            int legs = C[CharAnim::Idle];
                            float rate = 1.0f;
                            bool legs_loop = true;
                            if (ca.airborne && (C[CharAnim::Fall] >= 0 || C[CharAnim::Jump] >= 0)) {
                                // Up (a jump): its clip once; then the fall loop.
                                const bool rising = ca.jumped && C[CharAnim::Jump] >= 0 &&
                                                    !(static_cast<int>(actor->clip_index()) == C[CharAnim::Jump] && actor->finished());
                                if (rising || C[CharAnim::Fall] < 0) { legs = C[CharAnim::Jump]; legs_loop = false; }
                                else legs = C[CharAnim::Fall];
                            } else if (ca.land_left > 0.0f && !moving) {
                                legs = C[CharAnim::Land];
                                legs_loop = false;
                            } else if (crouched) {
                                legs = moving ? clip_or(C[CharAnim::CrouchWalk], C[CharAnim::Walk]) : clip_or(C[CharAnim::Crouch], C[CharAnim::Idle]);
                                if (moving) rate = std::clamp(speed / 1.2f, 0.6f, 1.6f);
                            } else if (moving && ca.dir == 1 && C[CharAnim::WalkBack] >= 0) {
                                // Back: a backpedal above the run speed (when it has one).
                                const bool run_way = speed > smc->run_speed && C[CharAnim::RunBack] >= 0;
                                legs = run_way ? C[CharAnim::RunBack] : C[CharAnim::WalkBack];
                                rate = std::clamp(speed / (run_way ? 2.6f : 1.4f), 0.6f, 2.0f);
                            } else if (moving && ca.dir >= 2 && C[ca.dir == 2 ? CharAnim::StrafeLeft : CharAnim::StrafeRight] >= 0) {
                                // Sideways: a side run above the run speed (when it has one).
                                const int run_side = C[ca.dir == 2 ? CharAnim::StrafeRunLeft : CharAnim::StrafeRunRight];
                                const bool run_way = speed > smc->run_speed && run_side >= 0;
                                legs = run_way ? run_side : C[ca.dir == 2 ? CharAnim::StrafeLeft : CharAnim::StrafeRight];
                                rate = std::clamp(speed / (run_way ? 2.6f : 1.6f), 0.6f, 2.0f);
                            } else if (moving && speed > smc->run_speed && C[CharAnim::Run] >= 0) {
                                legs = C[CharAnim::Run];
                                rate = std::clamp(speed / 4.5f, 0.7f, 1.6f);
                            } else if (moving) {
                                legs = clip_or(C[CharAnim::Walk], C[CharAnim::Idle]);
                                rate = std::clamp(speed / 1.6f, 0.6f, 1.8f);
                            }
                            // Locomotion measured: the clip's own speed against how fast it really
                            // goes, split evenly between a longer (or shorter) stride (0.8 to 1.3) and
                            // a quicker (or slower) cadence -- a little of each looks natural where a
                            // lot of either does not -- and the legs turned toward where it really
                            // goes (up to 50 degrees off the clip's way). GWS_NO_LOCO_WARP=1: off.
                            const bool no_loco_warp = ::gws::live::on(::gws::live::NoLocoWarp);
                            const bool loco_clip = legs_loop && legs >= 0 && legs != C[CharAnim::Idle] && legs != C[CharAnim::Crouch] && legs != C[CharAnim::Fall];
                            ca.warp = false;
                            if (!no_loco_warp && loco_clip && moving && grounded && !ca.airborne) {
                                const auto& li = actor->loco_info(legs);
                                if (li.valid && li.speed > 0.1f) {
                                    const float ratio = speed / li.speed;
                                    ca.warp = true;
                                    ca.warp_dir = li.dir;
                                    // (Sideways a long stride splays the legs: a side step takes more cadence.)
                                    ca.warp_stride = std::clamp(std::sqrt(ratio), 0.8f, std::abs(li.dir.x) > 0.7f ? 1.15f : 1.3f);
                                    rate = std::clamp(ratio / ca.warp_stride, 0.5f, 2.5f);

                                    glm::vec3 v = glm::inverse(sk_tf->GetWorldRotation()) * hvel;
                                    v.y = 0.0f;
                                    ca.warp_turn = 0.0f;
                                    if (glm::length(v) > 0.2f) {
                                        v = glm::normalize(v);
                                        ca.warp_turn = std::clamp(std::atan2(li.dir.y * v.x - li.dir.x * v.z, li.dir.x * v.x + li.dir.y * v.z),
                                                                  glm::radians(-50.0f), glm::radians(50.0f));
                                    }
                                    if (const bool log_warp = ::gws::live::on(::gws::live::LogAnim); log_warp && is_player && frame_count % 20 == 0)
                                        spdlog::info("[test] warp: player at {:.2f} m/s (in the model toward {:.2f}, {:.2f}), its clip made for {:.2f} toward {:.2f}, {:.2f}: stride x{:.2f}, rate x{:.2f}, legs turned {:.1f} degrees",
                                                     speed, v.x, v.z, li.speed, li.dir.x, li.dir.y, ca.warp_stride, rate, glm::degrees(ca.warp_turn));
                                }
                            }
                            // A switch between locomotion clips goes on in step (the same foot's step).
                            const int playing_now = static_cast<int>(actor->clip_index());
                            const bool was_loco = playing_now != C[CharAnim::Idle] && playing_now != C[CharAnim::Crouch] && playing_now != C[CharAnim::Fall] &&
                                                  playing_now != C[CharAnim::Jump] && playing_now != C[CharAnim::Land];
                            const bool in_step = loco_clip && was_loco && playing_now != legs;
                            // The arms: fire (or swing a blade), reload, hit, or aim while there is a target.
                            int arms = -1;
                            bool arms_loop = true, arms_restart = false;
                            if (ca.fired_now && melee && C[CharAnim::Melee] >= 0) { arms = C[CharAnim::Melee]; arms_loop = false; arms_restart = true; }
                            else if (ca.fired_now && C[CharAnim::Fire] >= 0) { arms = C[CharAnim::Fire]; arms_loop = false; arms_restart = true; }
                            else if (ca.reload_now && C[CharAnim::Reload] >= 0) { arms = C[CharAnim::Reload]; arms_loop = false; arms_restart = true; }
                            else if (hit_now && C[CharAnim::Hit] >= 0) { arms = C[CharAnim::Hit]; arms_loop = false; arms_restart = true; }
                            const int ready = melee ? C[CharAnim::MeleeIdle] : C[CharAnim::Aim];   // what "held up" looks like
                            if (upper) {
                                if (in_step) actor->play_synced(legs, 0.2f, rate);
                                else actor->play(legs >= 0 ? legs : 0, legs_loop, legs_loop ? 0.2f : 0.1f, rate);
                                if (arms >= 0) actor->play_upper(arms, arms_loop, 0.06f, arms_restart);
                                else if (!actor->upper_finished() && actor->upper_clip() >= 0 &&
                                         (actor->upper_clip() == C[CharAnim::Fire] || actor->upper_clip() == C[CharAnim::Reload] ||
                                          actor->upper_clip() == C[CharAnim::Hit] || actor->upper_clip() == C[CharAnim::Melee])) {
                                    // let it finish
                                } else if (aiming && ready >= 0) actor->play_upper(ready, true, 0.15f);
                                else actor->play_upper(-1, false, 0.2f);
                            } else {
                                const int busy = static_cast<int>(actor->clip_index());
                                const bool once_playing = !actor->finished() &&
                                    (busy == C[CharAnim::Fire] || busy == C[CharAnim::Reload] || busy == C[CharAnim::Hit] ||
                                     busy == C[CharAnim::Melee]);
                                if (arms >= 0) actor->play(arms, false, 0.06f, 1.0f, true);
                                else if (once_playing) { /* let it finish */ }
                                else if (aiming && !moving && !ca.airborne && ready >= 0) actor->play(ready, true, 0.15f);
                                else if (legs >= 0 && in_step) actor->play_synced(legs, 0.2f, rate);
                                else if (legs >= 0) actor->play(legs, legs_loop, legs_loop ? 0.2f : 0.1f, rate);
                            }
                        }
                        actor->set_model(sk_tf->GetWorldMatrix());
                        // ---- limp: a dead character's ragdoll poses it --------------------
                        // At the moment it dies its bones become bodies where the pose has
                        // them, moving as it moved, pushed away from what it fought; they
                        // fall and settle on the world. Lying still 3 s, the physics lets go
                        // and the pose stays. Alive again (a respawn): its clips again.
                        // GWS_NO_RAGDOLL=1: the death clip instead.
                        {
                            const bool no_ragdoll = ::gws::live::on(::gws::live::NoRagdoll);
                            const bool no_knockdown = ::gws::live::on(::gws::live::NoKnockdown);
                            const uint64_t serial = feet_pw ? feet_pw->instance_serial() : 0;
                            if (ca.ragdoll_world != serial) { ca.ragdoll = 0; ca.limp = false; ca.ragdoll_failed = false; ca.ragdoll_world = serial; ca.knocked = false; }
                            // A blast this frame within its reach: dead, it is thrown away from it;
                            // alive (an NPC), it is knocked down -- a ragdoll until it gets up.
                            ca.blast_near = false;
                            if (!is_player)
                                for (const auto& b : editor_state.blasts) {
                                    const float d = glm::length(sk_tf->GetWorldPosition() - b.at);
                                    if (d < b.reach) {
                                        ca.blast_near = true;
                                        ca.blast_at = b.at;
                                        ca.blast_strength = std::clamp(1.0f - d / b.reach, 0.15f, 1.0f) * b.strength;
                                    }
                                }
                            const bool knock_now = ca.blast_near && !dead && !ca.knocked && !ca.getting_up && !no_knockdown && !no_ragdoll &&
                                                   !is_player && feet_pw && actor->has_ragdoll_rig() && !network_fighter;
                            if (knock_now) {
                                ca.knocked = true;
                                ca.knock_t = 0.0f;
                                ca.limp = false;
                                ca.ragdoll_failed = false;
                                if (const bool log_knock = ::gws::live::on(::gws::live::LogAnim); log_knock)
                                    spdlog::info("[test] knockdown: '{}' thrown by a blast {:.1f} m away", who->GetName(), glm::length(sk_tf->GetWorldPosition() - ca.blast_at));
                            }
                            if (ca.knocked || ca.getting_up) editor_state.npc_agents.knock_down(who->GetId(), 0.5f);   // (it lies, then gets up: no AI)
                            if (!dead && !ca.knocked) {
                                if (ca.ragdoll && feet_pw) feet_pw->remove_ragdoll(ca.ragdoll);
                                ca.ragdoll = 0;
                                ca.limp = ca.ragdoll_failed = false;
                                ca.ragdoll_still = 0.0f;
                            } else if (!ca.limp && !ca.ragdoll_failed && !no_ragdoll && !is_player && feet_pw && actor->has_ragdoll_rig()) {
                                if (dead) ca.knocked = ca.getting_up = false;   // (dead now: it stays down)
                                std::vector<schizo::physics::RagdollPart> parts;
                                for (const auto& st : actor->ragdoll_start()) {
                                    schizo::physics::RagdollPart rp;
                                    rp.parent = st.parent; rp.joint = st.joint; rp.rotation = st.rotation; rp.tip = st.tip;
                                    rp.radius = st.radius; rp.mass = st.mass; rp.hinge = st.hinge; rp.hinge_axis = st.hinge_axis;
                                    rp.hinge_min = st.hinge_min; rp.hinge_max = st.hinge_max; rp.cone = st.cone; rp.twist = st.twist;
                                    parts.push_back(rp);
                                }
                                ca.ragdoll = feet_pw->add_ragdoll(parts, hvel + glm::vec3(0.0f, vy, 0.0f));
                                if (!ca.ragdoll) ca.ragdoll_failed = true;
                                else {
                                    ca.limp = true;
                                    ca.ragdoll_still = 0.0f;
                                    // The blow that killed it: away from what it fought (else back), a little up.
                                    glm::vec3 away = sk_tf->GetWorldPosition() - look_point;
                                    away.y = 0.0f;
                                    if (look_weight <= 0.0f || glm::length(away) < 1e-3f) {
                                        away = -(sk_tf->GetWorldRotation() * glm::vec3(0.0f, 0.0f, 1.0f));
                                        away.y = 0.0f;
                                    }
                                    if (ca.blast_near) {
                                        // A blast: away from it and up, the harder the nearer, on the chest and the hips.
                                        glm::vec3 from = sk_tf->GetWorldPosition() - ca.blast_at;
                                        from.y = 0.0f;
                                        if (glm::length(from) < 1e-3f) from = -(sk_tf->GetWorldRotation() * glm::vec3(0.0f, 0.0f, 1.0f));
                                        from = glm::normalize(glm::vec3(from.x, 0.0f, from.z));
                                        const glm::vec3 push = from * (18.0f + 34.0f * ca.blast_strength) + glm::vec3(0.0f, 8.0f + 10.0f * ca.blast_strength, 0.0f);
                                        if (actor->ragdoll_rig().chest >= 0) feet_pw->ragdoll_impulse(ca.ragdoll, actor->ragdoll_rig().chest, push);
                                        feet_pw->ragdoll_impulse(ca.ragdoll, 0, push * 0.8f);
                                    } else if (glm::length(away) > 1e-3f && actor->ragdoll_rig().chest >= 0) {
                                        feet_pw->ragdoll_impulse(ca.ragdoll, actor->ragdoll_rig().chest, glm::normalize(away) * 28.0f + glm::vec3(0.0f, 6.0f, 0.0f));
                                    }
                                }
                            }
                            if (ca.limp && ca.ragdoll && feet_pw) {
                                static thread_local std::vector<glm::vec3> rag_pos;
                                static thread_local std::vector<glm::quat> rag_rot;
                                if (feet_pw->ragdoll_pose(ca.ragdoll, rag_pos, rag_rot)) actor->apply_ragdoll(rag_pos, rag_rot);
                                ca.ragdoll_still = feet_pw->ragdoll_asleep(ca.ragdoll) ? ca.ragdoll_still + static_cast<float>(delta_time) : 0.0f;
                                if (!ca.knocked && ca.ragdoll_still > 3.0f) { feet_pw->remove_ragdoll(ca.ragdoll); ca.ragdoll = 0; }   // frozen
                                // Knocked down and come to rest (or long enough): it gets up from where it
                                // lies -- on its back or face down, the clip for that, its body moved there.
                                if (ca.knocked) ca.knock_t += static_cast<float>(delta_time);
                                if (ca.knocked && !dead && ((ca.knock_t > 1.3f && ca.ragdoll_still > 0.25f) || ca.knock_t > 3.5f)) {
                                    const int b_pelvis = actor->find_bone("pelvis"), b_head = actor->find_bone("head");
                                    const int b_hl = actor->find_bone("thigh.L"), b_hr = actor->find_bone("thigh.R");
                                    auto wpos = [&](int b) { return glm::vec3(actor->bone_world(b)[3]); };
                                    auto who_ent = editor_state.script_ctx.scene ? editor_state.script_ctx.scene->GetEntityById(who->GetId()) : nullptr;
                                    if (b_pelvis >= 0 && b_head >= 0 && b_hl >= 0 && b_hr >= 0 && who_ent) {
                                        actor->set_model(sk_tf->GetWorldMatrix());
                                        const glm::vec3 pelvis = wpos(b_pelvis), head = wpos(b_head);
                                        const glm::vec3 front = glm::cross(wpos(b_hl) - wpos(b_hr), head - pelvis);
                                        const bool face_up = front.y > 0.0f;
                                        glm::vec3 head_dir = head - pelvis;
                                        head_dir.y = 0.0f;
                                        head_dir = glm::length(head_dir) > 1e-3f ? glm::normalize(head_dir) : glm::vec3(0.0f, 0.0f, 1.0f);
                                        // The clip starts lying with its head behind (face up) or ahead (face
                                        // down) of where it stands: the body turned so, and moved so its hips
                                        // land where the ragdoll's are.
                                        const glm::vec3 fwd = face_up ? -head_dir : head_dir;
                                        const float hips_off = face_up ? -1.15f : 1.11f;   // the clip's hips from its feet, along its forward
                                        auto* wt = who_ent->GetTransform();
                                        const glm::vec3 body_off = sk_tf->GetWorldPosition() - wt->GetWorldPosition();
                                        glm::vec3 to = pelvis - fwd * hips_off - glm::vec3(body_off.x, 0.0f, body_off.z);
                                        to.y = wt->GetWorldPosition().y;
                                        wt->SetWorldPosition(to);
                                        wt->SetWorldRotation(glm::angleAxis(std::atan2(fwd.x, fwd.z), glm::vec3(0.0f, 1.0f, 0.0f)));
                                        // Its ragdoll's pose, as seen from the body where it is now: the get-up
                                        // clip comes in from that (inertialized), not from a jump.
                                        actor->set_model(sk_tf->GetWorldMatrix());
                                        static thread_local std::vector<glm::vec3> up_pos;
                                        static thread_local std::vector<glm::quat> up_rot;
                                        if (feet_pw->ragdoll_pose(ca.ragdoll, up_pos, up_rot)) actor->apply_ragdoll(up_pos, up_rot);
                                        actor->capture_shown_pose();
                                        const int clip = C[face_up ? CharAnim::GetUpFaceUp : CharAnim::GetUpFaceDown];
                                        if (clip >= 0) {
                                            actor->play_montage(clip, "full", 1.0f, 0.4f, 0.35f);
                                            ca.getting_up = true;
                                            ca.getup_left = actor->clip_duration(static_cast<size_t>(clip));
                                        }
                                        if (const bool log_knock = ::gws::live::on(::gws::live::LogAnim); log_knock)
                                            spdlog::info("[test] knockdown: '{}' gets up {} after {:.1f} s", who->GetName(), face_up ? "from its back" : "face down", ca.knock_t);
                                    }
                                    feet_pw->remove_ragdoll(ca.ragdoll);
                                    ca.ragdoll = 0;
                                    ca.limp = false;
                                    ca.knocked = false;
                                    ca.knock_t = 0.0f;
                                }
                            }
                            if (ca.getting_up) {
                                ca.getup_left -= static_cast<float>(delta_time);
                                if (ca.getup_left <= 0.0f || dead) ca.getting_up = false;
                            }
                        }
                        // Its acceleration, from its velocity through a spring (a frame's jitter is no lean).
                        {
                            const float sdt = static_cast<float>(delta_time);
                            if (!ca.vel_known) { ca.vel_s = hvel; ca.acc_s = glm::vec3(0.0f); ca.vel_known = true; }
                            glm::vec3 off = ca.vel_s - hvel;
                            schizo::editor::anim::decay(off, ca.acc_s, 0.1f, sdt);
                            ca.vel_s = hvel + off;
                        }
                        if (melee_fighter && !dead) melee_after.push_back({melee_e, actor, who->GetId(), is_player});
                        if (const float adt = ca.limp ? -1.0f : anim_dt(ent->GetId(), *actor, sk_tf->GetWorldPosition(), is_player); adt >= 0.0f) {
                            // (held still a moment by a blade's hit: hit-stop)
                            PoseJob& job = advance_clip(ent, *actor, adt * smc->speed * (melee_fighter ? editor_state.melee_play.time_scale(melee_e) : 1.0f));
                            job.look_dt = adt;
                            if (actor->has_feet()) {
                                if (is_player) actor->set_report_feet(true);
                                job.feet = true;
                                job.feet_weight = (!no_foot_ik && grounded && !ca.airborne && !dead) ? 1.0f : 0.0f;
                            }
                            job.lean = !no_lean && !dead;
                            job.accel = ca.acc_s;
                            if (actor->has_feet()) {
                                job.warp = true;   // (also to ease back when it stops)
                                job.warp_dir = ca.warp ? ca.warp_dir : glm::vec2(0.0f, 1.0f);
                                job.warp_stride = ca.warp ? ca.warp_stride : 1.0f;
                                job.warp_turn = ca.warp ? ca.warp_turn : 0.0f;
                            }
                            // An aim offset: the spine, chest and head turn to what it looks at
                            // (a rifle held at the chest points there); a spring settles it.
                            if (!ca.look_resolved) {
                                ca.look_resolved = true;
                                actor->set_look_chain(smc->upper_body.empty() ? "spine" : smc->upper_body, "head");
                            }
                            if (actor->has_look_chain() && !is_player) {
                                job.look = true;
                                job.look_point = look_point;
                                job.look_weight = dead ? 0.0f : look_weight;
                                job.look_aim = aiming ? 1.0f : 0.0f;
                                job.look_dt = adt;
                                // GWS_TEST_LOG_ANIM=1: what an agent looks at, now and then.
                                if (const bool log_look = ::gws::live::on(::gws::live::LogAnim); log_look && look_weight > 0.0f && frame_count % 60 == 0)
                                    spdlog::info("[test] look: '{}' at {:.1f} {:.1f} {:.1f} weight {:.1f}{} (it is at {:.1f} {:.1f} {:.1f})", who->GetName(), look_point.x,
                                                 look_point.y, look_point.z, look_weight, aiming ? " aiming" : "", sk_tf->GetWorldPosition().x,
                                                 sk_tf->GetWorldPosition().y, sk_tf->GetWorldPosition().z);
                            }
                        }
                        actor->set_model(sk_tf->GetWorldMatrix());
                        if (is_player && sk_first_person) fp_hidden_actors.insert(actor);
                        continue;
                    }

                    // The player's model plays the clip for its move (jump, slide,
                    // climb...) when it has a Move Animation, on it or on the player.
                    if (sk_playing && is_player) {
                        auto& w = ecs_bridge.world();
                        auto find_ma = [&](const schizo::scene::Entity* e) -> const schizo::ecs::MoveAnimation* {
                            const uint32_t id = ecs_bridge.ecs_entity_id(e->GetTransform());
                            const auto ee = static_cast<schizo::ecs::Entity>(id);
                            return id != schizo::editor::kNoEcsEntity && w.valid(ee) ? w.try_get<schizo::ecs::MoveAnimation>(ee) : nullptr;
                        };
                        const schizo::ecs::MoveAnimation* ma = find_ma(ent.get());
                        if (!ma) ma = find_ma(sk_player);
                        if (ma) {
                            const auto& st = sk_pm->GetPlayerMovementState();
                            const bool moving = glm::length(glm::vec2(st.velocity.x, st.velocity.z)) > smc->move_threshold;
                            want_clip = schizo::ecs::move_animation_clip(*ma, st, moving, want_clip);
                        }
                    }
                    if (static_cast<size_t>(want_clip) != actor->clip_index())
                        actor->set_clip(static_cast<size_t>(want_clip));
                    if (!smc->playing) actor->refresh_pose();   // hold the pose, not bind pose
                    else if (const float adt = anim_dt(ent->GetId(), *actor, sk_tf->GetWorldPosition(), is_player); adt >= 0.0f)
                        advance_clip(ent, *actor, adt * smc->speed);
                    actor->set_model(sk_tf->GetWorldMatrix());
                }
                flush_poses();
                }

                // ---- melee: what the posed bodies did (0.9.1) ----------------------
                // Each fighter's blade where its hand holds it now, and its root motion: the
                // player's goes to its movement (as it steps), an NPC's moves it here (not
                // through walls); an NPC turns as its move says (the player in its step).
                for (const auto& mb : melee_after) {
                    auto& mw = ecs_bridge.world();
                    editor_state.melee_play.after_pose(mw, mb.e, *mb.actor);
                    if (mb.player) continue;
                    auto who_ent = sk_scene->GetEntityById(mb.who);
                    auto* wt = who_ent ? who_ent->GetTransform() : nullptr;
                    if (!wt) continue;
                    glm::vec3 d = editor_state.melee_play.take_root_motion(mb.e);
                    d.y = 0.0f;
                    if (const float dlen = glm::length(d); dlen > 1e-5f) {
                        if (feet_pw) {
                            const glm::vec3 from = wt->GetWorldPosition() + glm::vec3(0.0f, 0.6f, 0.0f);
                            const auto h = feet_pw->raycast_static(from, d / dlen, dlen + 0.35f);
                            if (h.hit && std::fabs(h.normal.y) < 0.7f) d *= std::max(0.0f, h.distance - 0.35f) / dlen;
                        }
                        wt->SetLocalPosition(wt->GetLocalPosition() + d);
                    }
                    const glm::vec3 nf = wt->GetWorldRotation() * glm::vec3(0.0f, 0.0f, 1.0f);
                    const float turn = editor_state.melee_play.turn_of(mw, mb.e, nf, static_cast<float>(delta_time), true);
                    if (std::fabs(turn) > 1e-5f) wt->SetWorldRotation(glm::angleAxis(turn, glm::vec3(0.0f, 1.0f, 0.0f)) * wt->GetWorldRotation());
                }

                // ---- the support hand on the gun (third person) ---------------------
                // A gun held at a character's right hand that has a `support_grip` bone:
                // the left arm is bent so the hand is on it (two-bone IK, the elbow keeping
                // its way, the hand its turn), whatever the aim, a lean or the clip did to
                // the arms. Eased out while the clip needs the hands (a reload, a blade, a
                // death). GWS_NO_SUPPORT_HAND=1: the clip's hand (to compare).
                const bool no_support_hand = ::gws::live::on(::gws::live::NoSupportHand);
                if (sk_playing && !world_stands)
                    for (const auto& gun_ent : sk_scene->GetEntities()) {
                        if (!gun_ent || !gun_ent->GetParent()) continue;
                        const auto* gsmc = std::as_const(*gun_ent).GetSkinnedMeshComponent();
                        if (!gsmc || !gsmc->active() || gsmc->attach_bone.empty()) continue;
                        const auto holder_ent = gun_ent->GetParent();
                        const auto* hsmc = std::as_const(*holder_ent).GetSkinnedMeshComponent();
                        if (!hsmc || !hsmc->drive_from_gameplay) continue;
                        auto* gun = skinned_actors.find(gun_ent->GetId());
                        auto* holder = skinned_actors.find(holder_ent->GetId());
                        if (!gun || !holder) continue;
                        const int grip = gun->find_bone("support_grip");
                        if (grip < 0) continue;
                        CharAnim& hc = char_anim[holder_ent->GetId()];
                        if (hc.arm_l[0] == -2) {   // the left arm, by its hand's name (hand.L, LeftHand...)
                            hc.arm_l[0] = -1;
                            for (int b = 0, n = holder->bone_count(); b < n; ++b) {
                                std::string nm = holder->bone_name(b);
                                for (char& c : nm) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                                const bool left = nm.find("left") != std::string::npos || (nm.size() > 2 && (nm.compare(nm.size() - 2, 2, ".l") == 0 || nm.compare(nm.size() - 2, 2, "_l") == 0));
                                if (!left || nm.find("hand") == std::string::npos || nm.find("ik") != std::string::npos) continue;
                                const int fore = holder->bone_parent(b), upper = fore >= 0 ? holder->bone_parent(fore) : -1;
                                if (upper < 0) continue;
                                hc.arm_l[0] = upper; hc.arm_l[1] = fore; hc.arm_l[2] = b;
                                break;
                            }
                        }
                        if (hc.arm_l[0] < 0) continue;
                        const float want = (no_support_hand || hc.hands_busy) ? 0.0f : 1.0f;
                        hc.support_w += (want - hc.support_w) * std::clamp(static_cast<float>(delta_time) * 10.0f, 0.0f, 1.0f);
                        const glm::mat4 hand = holder->bone_world(hc.arm_l[2]);
                        const glm::vec3 hand_p(hand[3]), grip_p(gun->bone_world(grip)[3]);
                        // GWS_TEST_LOG_ANIM=1: how far the clip had the hand from the grip.
                        if (const bool log_hand = ::gws::live::on(::gws::live::LogAnim); log_hand && frame_count % 120 == 0)
                            spdlog::info("[test] support hand: '{}' {:.3f} m from its gun's grip as the clip has it (on it: {:.2f})",
                                         holder_ent->GetName(), glm::distance(hand_p, grip_p), hc.support_w);
                        if (hc.support_w < 1e-3f) continue;
                        const glm::vec3 shoulder(holder->bone_world(hc.arm_l[0])[3]), elbow(holder->bone_world(hc.arm_l[1])[3]);
                        schizo::editor::ImportedSkinnedActor::ArmTarget arm;
                        arm.upper = hc.arm_l[0]; arm.fore = hc.arm_l[1]; arm.hand = hc.arm_l[2];
                        arm.target = hand;
                        arm.target[3] = glm::vec4(glm::mix(hand_p, grip_p, hc.support_w), 1.0f);
                        arm.pole = elbow - (shoulder + hand_p) * 0.5f;
                        holder->pose_first_person({}, &arm, 1);
                    }

                // ---- an agent with a gun fires from its muzzle --------------------
                editor_state.npc_agents.muzzle_of = [&skinned_actors, sk_scene](uint32_t id, glm::vec3& out) {
                    auto e = sk_scene->GetEntityById(id);
                    if (!e) return false;
                    // A held thing with a "muzzle" bone anywhere under the agent
                    // (its body's hands).
                    std::vector<schizo::scene::Entity*> todo{e.get()};
                    for (size_t qi = 0; qi < todo.size() && qi < 64; ++qi)
                        for (const auto& child : todo[qi]->GetChildren()) {
                            if (!child) continue;
                            todo.push_back(child.get());
                            const auto* csmc = std::as_const(*child).GetSkinnedMeshComponent();
                            if (!csmc || !csmc->active() || csmc->attach_bone.empty()) continue;
                            auto* ga = skinned_actors.find(child->GetId());
                            if (!ga) continue;
                            const int mb = ga->find_bone("muzzle");
                            if (mb < 0) continue;
                            out = glm::vec3(ga->bone_world(mb)[3]);
                            return true;
                        }
                    return false;
                };

                // ---- the weapon in the player's hand, seen from outside (0.9.1) -------
                // With a third-person camera the weapon in hand (its `model`) is drawn at the
                // body's grip bone, held as its `grip` says -- where a blade's edge is swung.
                if (const schizo::ecs::WeaponDef* hwd = (sk_playing && !sk_first_person && player_body && !pw_hud.weapon_id.empty())
                                                            ? schizo::ecs::find_weapon(pw_hud.weapon_id) : nullptr;
                    hwd && !hwd->model.empty()) {
                    auto& held = held_models[hwd->model];
                    if (!held && held_tried.insert(hwd->model).second) {
                        std::string err;
                        held = schizo::editor::ImportedSkinnedActor::create(&device, mat_layout, mat_pool, &texture_manager, hwd->model,
                                                                            glm::vec3(0.0f), &err);
                        if (!held) spdlog::error("[held] '{}' failed to load: {}", hwd->model, err);
                    }
                    const int gb = player_body->find_bone(hwd->grip_bone.empty() ? std::string("weapon_socket") : hwd->grip_bone);
                    if (held && gb >= 0) {
                        held->set_model(player_body->bone_world(gb) * glm::translate(glm::mat4(1.0f), hwd->grip_pos) *
                                        glm::mat4_cast(glm::quat(glm::radians(hwd->grip_rot))));
                        held->refresh_pose();
                        extra_skinned.push_back(held.get());
                    }
                }

                // ---- the gun in the player's hands, in first person ---------------
                editor_state.player_weapon.clear_view_muzzle();
                vm_drawn = nullptr;
                vm_follow = nullptr;
                const schizo::ecs::WeaponDef* vwd = (sk_playing && sk_first_person && (pw_hud.armed || editor_state.melee_play.player_drawn()) &&
                                                     !pw_hud.weapon_id.empty())
                                                        ? schizo::ecs::find_weapon(pw_hud.weapon_id) : nullptr;
                const auto* vcam = sk_playing ? sk_pm->GetPlaybackCamera() : nullptr;
                if (vwd && !vwd->model.empty() && vcam && vcam->GetTransform()) {
                    auto& slot = viewmodels[vwd->model];
                    if (!slot.tried) {
                        slot.tried = true;
                        std::string err;
                        slot.actor = schizo::editor::ImportedSkinnedActor::create(&device, mat_layout, mat_pool, &texture_manager,
                                                                                  vwd->model, glm::vec3(0.0f), &err);
                        if (!slot.actor) spdlog::error("[viewmodel] '{}' failed to load: {}", vwd->model, err);
                        else {
                            slot.idle = slot.actor->find_clip("Idle");
                            slot.fire = slot.actor->find_clip("Fire");
                            slot.reload = slot.actor->find_clip("Reload");
                            slot.draw = slot.actor->find_clip("Draw");
                        }
                    }
                    if (auto* va = slot.actor.get()) {
                        const bool fp_reload_start = pw_hud.reloading && !vm_state.reloading;
                        // Drawn when switched to; fires, reloads; idle between.
                        if (vm_state.weapon != pw_hud.weapon_id) {
                            vm_state.weapon = pw_hud.weapon_id;
                            if (slot.draw >= 0) va->play(slot.draw, false, 0.0f, 1.0f, true);
                            vm_state.kick = 0.0f;
                        }
                        if (pw_hud.fired) {
                            if (slot.fire >= 0) va->play(slot.fire, false, 0.0f, 1.0f, true);
                            vm_state.kick = 1.0f;
                        } else if (pw_hud.reloading && !vm_state.reloading && slot.reload >= 0) {
                            va->play(slot.reload, false, 0.05f, 1.0f, true);
                        } else if (va->finished() && slot.idle >= 0) {
                            va->play(slot.idle, true, 0.1f);
                        }
                        vm_state.reloading = pw_hud.reloading;
                        vm_state.kick = std::max(0.0f, vm_state.kick - world_dt * 9.0f);
                        // Held in front of the eye, and alive: a walk's bob and roll,
                        // breathing when still, the gun trailing the look, lowered and
                        // turned for a sprint, dipped in a crouch, rising with a jump
                        // and bouncing on landing; the kick of a shot. Aiming down the
                        // sights steadies most of it.
                        const auto& mst = sk_pm->GetPlayerMovementState();
                        const float spd = glm::length(glm::vec2(mst.velocity.x, mst.velocity.z));
                        const float vdt = world_dt;
                        vm_state.t += vdt;
                        vm_state.bob += vdt * (2.0f + spd * 1.6f);
                        const float bob_amt = std::min(spd / 5.0f, 1.0f) * (mst.grounded ? 1.0f : 0.15f);
                        const float aim_in = pw_hud.aiming ? 1.0f : 0.0f;
                        vm_state.aim += (aim_in - vm_state.aim) * std::min(1.0f, vdt * 12.0f);
                        const float steady = 1.0f - 0.75f * vm_state.aim;
                        const float sb = std::sin(vm_state.bob), cb = std::abs(std::cos(vm_state.bob));
                        glm::vec3 bob(sb * 0.011f * bob_amt, (cb - 0.3f) * 0.014f * bob_amt, 0.0f);
                        float roll_deg = sb * 1.6f * bob_amt, pitch_deg = (cb - 0.5f) * 1.2f * bob_amt;
                        // Breathing, standing still.
                        const float still = 1.0f - std::min(spd / 1.5f, 1.0f);
                        bob.y += std::sin(vm_state.t * 1.7f) * 0.0022f * still;
                        bob.x += std::sin(vm_state.t * 0.9f) * 0.0012f * still;
                        pitch_deg += std::sin(vm_state.t * 1.7f + 0.6f) * 0.35f * still;
                        // The look it trails (last frame's mouse; the cursor is the game's only then).
                        const bool look_live = sk_pm->IsCursorCaptured();
                        const float mdx = look_live ? editor_state.script_ctx.mouse_dx : 0.0f;
                        const float mdy = look_live ? editor_state.script_ctx.mouse_dy : 0.0f;
                        const glm::vec3 sway_to(std::clamp(-mdx * 0.00022f, -0.012f, 0.012f),
                                                std::clamp(mdx * 0.05f, -3.5f, 3.5f), std::clamp(mdy * 0.04f, -2.5f, 2.5f));
                        vm_state.sway += (sway_to - vm_state.sway) * std::min(1.0f, vdt * 9.0f);
                        // A sprint lowers and cants it; a crouch dips it.
                        const bool sprinting = mst.sprinting && mst.grounded && spd > 0.5f && !pw_hud.aiming && !pw_hud.reloading;
                        vm_state.sprint += ((sprinting ? 1.0f : 0.0f) - vm_state.sprint) * std::min(1.0f, vdt * 8.0f);
                        vm_state.crouch += ((mst.crouched ? 1.0f : 0.0f) - vm_state.crouch) * std::min(1.0f, vdt * 8.0f);
                        // Jumping and landing: a spring (about 2 Hz, a little bounce).
                        if (!mst.grounded) vm_state.air_vy = std::min(vm_state.air_vy, mst.velocity.y);
                        if (mst.events & schizo::ecs::kMoveJumped) vm_state.spring_v -= 0.12f;
                        if (mst.events & schizo::ecs::kMoveLanded) {
                            vm_state.spring_v -= std::clamp(-vm_state.air_vy * 0.025f, 0.05f, 0.45f);
                            vm_state.air_vy = 0.0f;
                        }
                        vm_state.spring_v += (-160.0f * vm_state.spring - 14.0f * vm_state.spring_v) * vdt;
                        vm_state.spring += vm_state.spring_v * vdt;
                        vm_state.spring = std::clamp(vm_state.spring, -0.06f, 0.06f);
                        vm_state.air += ((mst.grounded ? 0.0f : std::clamp(-mst.velocity.y * 0.0016f, -0.012f, 0.012f)) - vm_state.air) *
                                        std::min(1.0f, vdt * 10.0f);
                        bob += glm::vec3(vm_state.sway.x, vm_state.spring + vm_state.air, 0.0f);
                        bob *= steady;
                        bob += glm::vec3(0.0f, -0.035f, 0.03f) * vm_state.sprint + glm::vec3(0.004f, -0.014f, 0.0f) * vm_state.crouch;
                        const float life_yaw = vm_state.sway.y * steady + 24.0f * vm_state.sprint;
                        const float life_pitch = (pitch_deg + vm_state.sway.z) * steady - 12.0f * vm_state.sprint;
                        const float life_roll = roll_deg * steady + 14.0f * vm_state.sprint + 3.0f * vm_state.crouch;
                        glm::vec3 off = vwd->view_offset;
                        off.x *= 1.0f - vm_state.aim * 0.9f;   // aiming: the gun comes to the middle
                        off.y += vm_state.aim * 0.05f;
                        const glm::vec3 kick(0.0f, 0.004f * vm_state.kick, -0.045f * vm_state.kick);
                        const glm::mat4 cam_world = vcam->GetTransform()->GetWorldMatrix();
                        // Something solid right ahead (a trunk, a rock, a wall): the gun
                        // comes back and points down instead of going through it.
                        float obstruct = 0.0f;
                        if (auto* vpw = sk_pm->GetPhysicsWorld()) {
                            const glm::vec3 vfwd = glm::normalize(-glm::vec3(cam_world[2]));
                            const auto vh = vpw->raycast(glm::vec3(cam_world[3]), vfwd, 1.1f);
                            if (vh.hit) obstruct = std::clamp((1.1f - vh.distance) / 0.6f, 0.0f, 1.0f);
                        }
                        vm_state.pull += (obstruct - vm_state.pull) * std::min(1.0f, world_dt * 10.0f);
                        // A melee weapon is not aimed down: it stays where it is held.
                        if (vwd->melee) vm_state.aim = 0.0f;
                        const bool log_pull = ::gws::live::on(::gws::live::LogPull);
                        if (log_pull && obstruct > 0.0f) spdlog::info("[test] gun: something {:.2f} m ahead, pulled back {:.2f}", 1.1f - obstruct * 0.6f, vm_state.pull);
                        off.z -= 0.25f * vm_state.pull;
                        off.y -= 0.08f * vm_state.pull;
                        // The model faces +Z; the eye looks down -Z. Its `view` angles
                        // turn it in toward the crosshair, tip and roll it (fading
                        // while aiming down the sights).
                        const glm::vec3 va_deg = vwd->view_angles * (1.0f - vm_state.aim);
                        vm_local = glm::translate(glm::mat4(1.0f), glm::vec3(off.x, off.y, -off.z) + bob + kick) *
                                   glm::rotate(glm::mat4(1.0f), glm::radians(va_deg.x + life_yaw), glm::vec3(0, 1, 0)) *
                                   glm::rotate(glm::mat4(1.0f), glm::radians(3.5f * vm_state.kick - 38.0f * vm_state.pull + va_deg.y + life_pitch),
                                               glm::vec3(1, 0, 0)) *
                                   glm::rotate(glm::mat4(1.0f), glm::radians(va_deg.z + life_roll), glm::vec3(0, 0, 1)) *
                                   glm::rotate(glm::mat4(1.0f), glm::radians(180.0f), glm::vec3(0, 1, 0));
                        const glm::mat4 vm = cam_world * vm_local;
                        va->advance(world_dt);
                        va->set_model(vm);
                        const int mb = va->find_bone("muzzle");
                        if (mb >= 0) editor_state.player_weapon.set_view_muzzle(glm::vec3(va->bone_world(mb)[3]));
                        const bool no_vm = ::gws::live::on(::gws::live::NoViewmodel);   // A/B: the frame without it
                        if (!no_vm) extra_skinned.push_back(va);
                        no_shadow_actors.insert(va);
                        view_actors.insert(va);
                        vm_drawn = va;
                        vm_follow = va;
                        // The arms: the player's model, posed by its clips for this gun
                        // (<state>_<weapon id>, then <state>_<hold>, then <state>).
                        const bool no_arms = ::gws::live::on(::gws::live::NoArms);   // A/B: the gun alone
                        if (!no_arms && !fp_src_path.empty()) {
                            if (fp_body.path != fp_src_path) { fp_body.actor.reset(); fp_body = FpBody{}; fp_body.path = fp_src_path; }
                            if (!fp_body.tried) {
                                fp_body.tried = true;
                                std::string ferr;
                                fp_body.actor = schizo::editor::ImportedSkinnedActor::create(&device, mat_layout, mat_pool, &texture_manager,
                                                                                             fp_body.path, glm::vec3(0.0f), &ferr);
                                if (!fp_body.actor) spdlog::error("[fp-arms] '{}' failed to load: {}", fp_body.path, ferr);
                                else {
                                    auto* fa = fp_body.actor.get();
                                    auto mirror = [](std::string n) {
                                        for (auto [a, b] : {std::pair<const char*, const char*>{".R", ".L"}, {"_R", "_L"}, {"Right", "Left"},
                                                            {"right", "left"}, {"_r", "_l"}})
                                            if (const size_t at = n.rfind(a); at != std::string::npos) return n.replace(at, std::strlen(a), b);
                                        return n;
                                    };
                                    const auto& bones_r = fa;   // (names through find_bone)
                                    fp_body.hand_r = bones_r->find_bone("hand.R");
                                    if (fp_body.hand_r < 0) fp_body.hand_r = fa->find_bone("RightHand");
                                    fp_body.fore_r = fp_body.hand_r >= 0 ? fa->bone_parent(fp_body.hand_r) : -1;
                                    fp_body.upper_r = fp_body.fore_r >= 0 ? fa->bone_parent(fp_body.fore_r) : -1;
                                    if (fp_body.hand_r >= 0) fp_body.hand_l = fa->find_bone(mirror(fa->bone_name(fp_body.hand_r)));
                                    fp_body.fore_l = fp_body.hand_l >= 0 ? fa->bone_parent(fp_body.hand_l) : -1;
                                    fp_body.upper_l = fp_body.fore_l >= 0 ? fa->bone_parent(fp_body.fore_l) : -1;
                                    fp_body.head = fa->find_bone("head");
                                    if (fp_body.head < 0) fp_body.head = fa->find_bone("Head");
                                    spdlog::info("[fp-arms] '{}': right arm {}/{}/{}, left {}/{}/{}, head {}", fp_body.path, fp_body.upper_r,
                                                 fp_body.fore_r, fp_body.hand_r, fp_body.upper_l, fp_body.fore_l, fp_body.hand_l, fp_body.head);
                                }
                            }
                            if (auto* fa = fp_body.actor.get(); fa && fp_body.hand_r >= 0 && fp_body.upper_r >= 0) {
                                const std::string hold = vwd->hold.empty() ? std::string("rifle") : vwd->hold;
                                const std::string key = vwd->id + "|" + hold;
                                auto clip_named = [](const std::string& clips, const std::string& state) {
                                    size_t at = 0;
                                    while (at < clips.size()) {
                                        const size_t endp = clips.find(',', at);
                                        const std::string item = clips.substr(at, endp == std::string::npos ? std::string::npos : endp - at);
                                        const size_t eq = item.find('=');
                                        if (eq != std::string::npos && item.substr(0, eq) == state) return item.substr(eq + 1);
                                        if (endp == std::string::npos) break;
                                        at = endp + 1;
                                    }
                                    return std::string();
                                };
                                auto pick = [&](const std::string& state, const char* last) {
                                    for (const std::string& k : {state + "_" + vwd->id, state + "_" + hold, std::string(last)}) {
                                        const std::string n = clip_named(fp_src_clips, k);
                                        if (!n.empty())
                                            if (const int c = fa->find_clip(n); c >= 0) return c;
                                    }
                                    return -1;
                                };
                                if (fp_body.clip_key != key) {
                                    fp_body.clip_key = key;
                                    fp_body.aim = pick("aim", hold == "melee" ? "idle" : "aim");
                                    fp_body.fire = pick("fire", hold == "melee" ? "" : "fire");
                                    fp_body.reload = pick("reload", "reload");
                                    if (fp_body.aim >= 0) fa->play(fp_body.aim, true, 0.0f);
                                }
                                if (pw_hud.fired && fp_body.fire >= 0) fa->play(fp_body.fire, false, 0.02f, 1.0f, true);
                                else if (fp_reload_start && fp_body.reload >= 0) fa->play(fp_body.reload, false, 0.1f, 1.0f, true);
                                else if (fa->finished() && fp_body.aim >= 0) fa->play(fp_body.aim, true, 0.15f);
                                fa->advance(world_dt);
                                fp_def = vwd;
                                if (!no_vm) extra_skinned.push_back(fa);
                                no_shadow_actors.insert(fa);
                                view_actors.insert(fa);
                            }
                        }
                    }
                } else {
                    vm_state.weapon.clear();
                }

                // Release actors whose entity is gone or no longer skinned.
                // One id lookup per actor. This scanned the whole scene once PER
                // ACTOR -- actors x entities a frame, a quadratic waiting for the
                // first scene with a few skinned characters in it.
                skinned_actors.prune([&sk_scene](uint32_t id) {
                    if (auto e = sk_scene->GetEntityById(id)) {
                        const auto* c = std::as_const(*e).GetSkinnedMeshComponent();
                        return c && c->active();
                    }
                    return false;
                });
            }

            // Feed dt to the post-processing chain so auto-exposure can
            // do frame-rate-independent smoothing.
            if (post_processing) {
                post_processing->set_delta_time(delta_time);
            }

            g_cp.mark("pre_input");
            // Key input
            // GWS_TEST_NAV=<key>,<from>,<until>: hold a camera key (W, F, ...;
            // "WHEEL+" / "WHEEL-" scroll a notch a frame instead) over those
            // frames, logging where the editor camera ends up.
            static int test_nav_key = 0;
            {
                struct TestNav { int key = 0; bool wheel = false; float wdir = 0.0f; int from = 0, until = -1; };
                static const TestNav tn = [] {
                    TestNav r;
                    if (const char* e = std::getenv("GWS_TEST_NAV")) {
                        char name[16] = {};
                        if (std::sscanf(e, "%15[^,],%d,%d", name, &r.from, &r.until) == 3) {
                            const std::string n(name);
                            if (n == "WHEEL+" || n == "WHEEL-") { r.wheel = true; r.wdir = n == "WHEEL+" ? 1.0f : -1.0f; }
                            else if (n.size() == 1) r.key = GLFW_KEY_A + (std::toupper(n[0]) - 'A');
                        }
                    }
                    return r;
                }();
                const bool on = frame_count >= tn.from && frame_count <= tn.until;
                test_nav_key = on ? tn.key : 0;
                if (on && tn.key) editor_state.viewport_input_focused = true;   // as a click on the view would
                if (on && tn.wheel) ImGui::GetIO().AddMouseWheelEvent(0.0f, tn.wdir);
                if (tn.until >= 0 && frame_count == tn.until + 2) {
                    const glm::vec3 cp = editor_state.viewport_camera.GetPosition();
                    spdlog::info("[test] nav: camera at ({:.2f}, {:.2f}, {:.2f}) yaw {:.1f} pitch {:.1f} speed {:.1f}",
                                 cp.x, cp.y, cp.z, editor_state.viewport_camera.GetYaw(),
                                 editor_state.viewport_camera.GetPitch(), editor_state.viewport_camera.GetFlySpeed());
                }
            }
            auto key = [&](int k) { return glfwGetKey(glfw_window, k) == GLFW_PRESS || (g_test_key_down != 0 && k == g_test_key_down) ||
                                           (test_nav_key != 0 && k == test_nav_key); };
            // GWS_TEST_ASSUME_FOCUS=1: automated runs behave as if the window had
            // the OS focus (it does not, and taking it would take the desktop's).
            static const bool assume_focus = std::getenv("GWS_TEST_ASSUME_FOCUS") != nullptr;
            const bool app_has_input_focus = assume_focus ||
                glfwGetWindowAttrib(glfw_window, GLFW_FOCUSED) == GLFW_TRUE;
            const bool scene_has_input_focus = app_has_input_focus &&
                (game_window_mode || editor_state.viewport_input_focused);
            const bool terminal_has_input_focus =
                editor_state.show_terminal && editor_state.terminal &&
                editor_state.terminal->HasInputFocus();
            // While Play has the mouse, keys are the game's: no editor shortcuts.
            const bool play_owns_input = editor_state.scene_playback_manager &&
                                         editor_state.scene_playback_manager->IsPlaying() &&
                                         editor_state.scene_playback_manager->HasInputFocus();
            // The script editor has a Save, an Undo and a Redo of its own on the same keys.
            const ImGuiWindow* keys_go_to = ImGui::GetCurrentContext()->NavWindow;
            const bool script_editor_has_keys = keys_go_to && std::strcmp(keys_go_to->RootWindow->Name, "Logic Script") == 0;
            const bool hierarchy_has_keys = keys_go_to && std::strcmp(keys_go_to->RootWindow->Name, "Scene Hierarchy") == 0;
            const bool save_keys_allowed =
                app_has_input_focus && !terminal_has_input_focus && !script_editor_has_keys && !play_owns_input &&
                !game_window_mode && !editor_state.in_launcher;
            const bool editor_shortcuts_allowed =
                app_has_input_focus && !terminal_has_input_focus && !script_editor_has_keys &&
                !ImGui::GetIO().WantTextInput && !play_owns_input;
            if (editor_state.scene_playback_manager)
                editor_state.scene_playback_manager->SetInputFocused(scene_has_input_focus);

            // ----------------------------------------------------------------
            // Play-mode cursor pipeline. Gated tightly on IsPlaying() so it is
            // a no-op outside play. No ImGui ConfigFlags manipulation here —
            // we only toggle GLFW's cursor mode and feed raw deltas. Editor
            // panels remain hoverable, but the OS cursor is hidden and locked
            // so the player can't move it onto a panel by accident.
            // ----------------------------------------------------------------
            const bool playing = editor_state.scene_playback_manager &&
                                 editor_state.scene_playback_manager->IsPlaying();
            if (playing) {
                const bool want_capture =
                    editor_state.scene_playback_manager->HasInputFocus();
                if (want_capture != prev_cursor_captured) {
                    if (!assume_focus && !ignore_real_mouse)   // never lock the real cursor from an automated run
                        glfwSetInputMode(glfw_window, GLFW_CURSOR,
                                         want_capture ? GLFW_CURSOR_DISABLED
                                                      : GLFW_CURSOR_NORMAL);
                    // While the game has the mouse, the editor's UI gets none of
                    // it: a hidden cursor still moved over the panels and clicked
                    // them, so the editor stayed usable "behind" the game.
                    // (Keys stay on: Play reads them through ImGui.)
                    ImGuiIO& cio = ImGui::GetIO();
                    if (want_capture) cio.ConfigFlags |= ImGuiConfigFlags_NoMouse;
                    else              cio.ConfigFlags &= ~(ImGuiConfigFlags_NoMouse);
                    cursor_delta_primed = false;
                    prev_cursor_captured = want_capture;
                }
                if (want_capture) {
                    double cx = 0.0, cy = 0.0;
                    glfwGetCursorPos(glfw_window, &cx, &cy);
                    // An automated run never reads the real mouse: whoever is using
                    // the computer would turn its camera, and no two runs would match.
                    if (cursor_delta_primed && !assume_focus && !ignore_real_mouse) {
                        editor_state.scene_playback_manager->OnMouseDelta(
                            static_cast<float>(cx - last_cursor_x),
                            static_cast<float>(cy - last_cursor_y));
                    }
                    last_cursor_x = cx;
                    last_cursor_y = cy;
                    cursor_delta_primed = true;
                }
            } else if (prev_cursor_captured) {
                // Exited play mode — restore the OS cursor we hid earlier.
                glfwSetInputMode(glfw_window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
                ImGui::GetIO().ConfigFlags &= ~(ImGuiConfigFlags_NoMouse);
                prev_cursor_captured = false;
                cursor_delta_primed = false;
            }

            // Escape has exactly one play-mode responsibility: release a
            // captured cursor. It never stops playback and never closes either
            // the editor or a standalone game window. The user can re-enter by
            // clicking the running viewport (or anywhere in a game window).
            {
                static bool prev_esc = false, prev_sf1 = false;
                const bool cur_esc = key(GLFW_KEY_ESCAPE);
                const bool cur_sf1 = key(GLFW_KEY_F1) && (key(GLFW_KEY_LEFT_SHIFT) || key(GLFW_KEY_RIGHT_SHIFT));
                // Esc frees the mouse unless the project gives Esc to the game
                // (its pause menu); Shift+F1 always does. An exported game is
                // never the editor: there Esc is only ever the game's -- its own
                // pause menu (escape = game), else the engine's (Resume / Quit).
                bool free_now = false;
                if (standalone_game_mode) {
                    if (cur_esc && !prev_esc && playing && editor_state.project.escape != "game" &&
                        (editor_state.game_pause_open ||
                         (!schizo::editor::play_ui().modal() && !editor_state.online_game.input_blocked())))
                        editor_state.game_pause_open = !editor_state.game_pause_open;
                } else {
                    free_now = (cur_esc && !prev_esc && editor_state.project.escape != "game") ||
                               (cur_sf1 && !prev_sf1);
                }
                prev_sf1 = cur_sf1;
                if (free_now && playing &&
                    editor_state.scene_playback_manager->IsCursorCaptured()) {
                    editor_state.scene_playback_manager->SetCursorCaptured(false);
                    editor_state.play_cursor_released_by_escape = true;
                    editor_state.set_status("Play input released — click the viewport to resume");
                    spdlog::info("ESC — released play-mode cursor");
                }
                prev_esc = cur_esc;
            }

            // Standalone game windows do not render ShowViewport, so their
            // equivalent re-entry gesture is a click anywhere in the window.
            {
                const bool left_mouse_down = !ignore_real_mouse &&
                    glfwGetMouseButton(glfw_window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
                if (game_window_mode && left_mouse_down && !prev_left_mouse_down && playing &&
                    editor_state.play_cursor_released_by_escape) {
                    editor_state.scene_playback_manager->SetCursorCaptured(true);
                    editor_state.play_cursor_released_by_escape = false;
                    spdlog::info("Game-window click — recaptured play-mode cursor");
                }
                prev_left_mouse_down = left_mouse_down;
            }
            if (!game_window_mode) {
            EditKeys(editor_state, editor_shortcuts_allowed, scene_has_input_focus || hierarchy_has_keys);
            // Also from inside a text field: leaving it makes it hand over what
            // was typed, and the save comes after that, when every panel is drawn.
            if (save_keys_allowed) {
                using Key = EditorState::FileKey;
                const Key k = ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S) ? Key::Save
                            : ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S) ? Key::SaveAs
                            : ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_N) ? Key::New
                            : ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_O) ? Key::Open : Key::None;
                if (k != Key::None) {
                    ImGui::ClearActiveID();
                    editor_state.file_key = k;
                }
            }
            // --stress-ssr-toggle: flip reflection modes every 30 frames.
            if (stress_ssr_toggle && ssr && ssr->rt_available() &&
                frame_count > 60 && (frame_count % 30) == 0) {
                const bool want = !ssr->uses_rt();
                ssr->set_use_rt(want);
                spdlog::info("[stress-ssr] frame {} -> {}", frame_count,
                             want ? "ray-traced" : "screen-space");
            }

            // --stress-play: start playback once, then rotate the play camera
            // continuously so new geometry keeps entering the frustum.
            if (stress_play && editor_state.scene_playback_manager) {
                if (frame_count == 120 && !editor_state.scene_playback_manager->IsPlaying()) {
                    if (auto sc = editor_state.editor_scene->GetScene()) {
                        if (editor_state.scene_playback_manager->StartPlayback(sc))
                            spdlog::info("[stress-play] entered play mode");
                    }
                }
                if (frame_count > 130 && editor_state.scene_playback_manager->IsPlaying()) {
                    if (auto sc = editor_state.editor_scene->GetScene()) {
                        for (const auto& ent : sc->GetEntities()) {
                            if (!ent) continue;
                            const std::string nm = ent->GetName();
                            if (nm != "FirstPersonCamera" && nm != "ThirdPersonCamera") continue;
                            auto tr = ent->GetTransform();
                            // Rotation is a quaternion here; compose a small
                            // yaw step rather than nudging Euler components.
                            const glm::quat yaw =
                                glm::angleAxis(glm::radians(2.0f), glm::vec3(0, 1, 0));
                            tr->SetLocalRotation(yaw * tr->GetLocalRotation());
                            break;
                        }
                    }
                }
            }

            // F5 is the only keyboard shortcut that toggles play/stop.
            // Edge-detected so a held key fires once.
            {
                static bool prev_f5 = false;
                bool cur_f5 = key(GLFW_KEY_F5);
                if (cur_f5 && !prev_f5) TogglePlay(editor_state);
                prev_f5 = cur_f5;
            }
            } // !game_window_mode (editor hotkeys)

            // Free-fly camera (WASD / arrows, E or Space up, Q down) -- only in
            // edit view. In Play mode (incl. a multiplayer session) WASD drives
            // the first-person character. Metres per second, faster the higher
            // the camera is (crossing a map from 200 m up should not take as
            // long as walking it), Shift x4; Right + scroll sets the base speed.
            // Ctrl is left alone so Ctrl+S, Ctrl+D... do not also move.
            const bool playing_now_cam = editor_state.scene_playback_manager &&
                                         editor_state.scene_playback_manager->IsPlaying();
            {
                const float ndt = std::clamp(static_cast<float>(delta_time), 0.0f, 0.1f);
                auto& vcam = editor_state.viewport_camera;
                vcam.Update(ndt);
                if (editor_state.nav_speed_note > 0.0f) editor_state.nav_speed_note -= ndt;
                const bool ctrl_down = key(GLFW_KEY_LEFT_CONTROL) || key(GLFW_KEY_RIGHT_CONTROL);
                if (!playing_now_cam && scene_has_input_focus && !ctrl_down &&
                    !ImGui::GetIO().WantTextInput && !terminal_has_input_focus) {
                    const float f = (key(GLFW_KEY_W) || key(GLFW_KEY_UP)    ? 1.0f : 0.0f) - (key(GLFW_KEY_S) || key(GLFW_KEY_DOWN)  ? 1.0f : 0.0f);
                    const float r = (key(GLFW_KEY_D) || key(GLFW_KEY_RIGHT) ? 1.0f : 0.0f) - (key(GLFW_KEY_A) || key(GLFW_KEY_LEFT)  ? 1.0f : 0.0f);
                    const float u = (key(GLFW_KEY_E) || key(GLFW_KEY_SPACE) ? 1.0f : 0.0f) - (key(GLFW_KEY_Q) ? 1.0f : 0.0f);
                    if (f != 0.0f || r != 0.0f || u != 0.0f) {
                        const float alt = NavAltitude(editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr,
                                                      vcam.GetPosition());
                        const bool shift = key(GLFW_KEY_LEFT_SHIFT) || key(GLFW_KEY_RIGHT_SHIFT);
                        const float spd = vcam.GetFlySpeed() * std::clamp(alt / 15.0f, 1.0f, 20.0f) * (shift ? 4.0f : 1.0f);
                        glm::vec3 d = vcam.GetForward() * f + vcam.GetRight() * r + glm::vec3(0.0f, 1.0f, 0.0f) * u;
                        if (glm::length(d) > 1e-4f) vcam.Translate(glm::normalize(d) * spd * ndt);
                    }
                }
                // F: frame the selection (a terrain is framed whole).
                static bool prev_f = false;
                const bool cur_f = key(GLFW_KEY_F);
                if (cur_f && !prev_f && !playing_now_cam && scene_has_input_focus && !ctrl_down &&
                    !ImGui::GetIO().WantTextInput && !terminal_has_input_focus &&
                    editor_state.selected_entity_id != 0 && editor_state.editor_scene) {
                    auto fsc = editor_state.editor_scene->GetScene();
                    auto fe = fsc ? fsc->GetEntityById(editor_state.selected_entity_id) : nullptr;
                    if (fe && fe->GetTransform()) {
                        glm::vec3 c = fe->GetTransform()->GetWorldPosition();
                        float radius = std::max(1.0f, glm::length(fe->GetTransform()->GetLocalScale()) * 0.5f);
                        float fit = 0.9f;
                        if (auto ftc = fe->GetComponent<schizo::scene::TerrainComponent>()) {
                            radius = ftc->GetSize() * 0.5f;
                            c.y += ftc->SampleHeightLocal(0.0f, 0.0f);
                            fit = 0.6f;   // flat and seen from above: it may fill the view
                        }
                        // Keep the current view direction, unless it looks up.
                        glm::vec3 dir = vcam.GetForward();
                        if (dir.y > -0.2f) dir = glm::normalize(glm::vec3(dir.x, -0.45f, dir.z));
                        const float dist = std::min(vcam.GetReach(), radius / std::sin(glm::radians(vcam.GetFovDegrees()) * 0.5f) * fit);
                        vcam.FlyTo(c - dir * dist, c);
                    }
                }
                prev_f = cur_f;
            }

            // Multiplayer: entering a session auto-starts Play mode so each
            // instance is a real first-person character (once; if the scene has
            // no 'Player' entity it falls back to the edit view). Leaving the
            // session stops the play we started.
            if (editor_state.net_session.active() && editor_state.scene_playback_manager) {
                if (!editor_state.scene_playback_manager->IsPlaying() &&
                    !editor_state.net_autoplay_started &&
                    !editor_state.net_autoplay_failed) {
                    auto scn = editor_state.editor_scene->GetScene();
                    // Clients don't simulate props locally — their dynamic
                    // colliders become kinematic bodies that follow the host's
                    // replicated transforms (so collisions match what's drawn).
                    editor_state.scene_playback_manager->SetNetClientMode(
                        editor_state.net_session.role() == schizo::editor::NetRole::Client);
                    editor_state.undo_redo_manager.FinishOpenEdits();
                    if (scn && editor_state.scene_playback_manager->StartPlayback(scn)) {
                        editor_state.net_autoplay_started = true;
                        editor_state.undo_redo_manager.BeginPlay();
                        spdlog::info("[net] entered Play mode for the multiplayer session");
                    } else {
                        editor_state.net_autoplay_failed = true;
                        spdlog::warn("[net] no 'Player' entity — session stays in edit view");
                    }
                }
            } else if (editor_state.net_autoplay_started &&
                       editor_state.scene_playback_manager) {
                editor_state.undo_redo_manager.FinishOpenEdits();
                editor_state.scene_playback_manager->StopPlayback();
                editor_state.undo_redo_manager.EndPlay();
                editor_state.scene_playback_manager->SetNetClientMode(false);
                editor_state.net_autoplay_started = false;
                editor_state.net_autoplay_failed  = false;
            }

            // GWS_TEST_LOG_PLAYER=1: in Play, the player's position every second.
            if (std::getenv("GWS_TEST_LOG_PLAYER") && editor_state.scene_playback_manager &&
                editor_state.scene_playback_manager->IsPlaying()) {
                static int lp = 0;
                if (++lp % 60 == 0)
                    if (auto* pl = editor_state.scene_playback_manager->GetPlayerEntity()) {
                        const glm::vec3 pp = pl->GetTransform()->GetWorldPosition();
                        const float wl = editor_state.scene_playback_manager->WaterLevelAt(pp);
                        spdlog::info("[test] player at ({:.3f}, {:.3f}, {:.3f}) after {} play frames, water there {:.3f}",
                                     pp.x, pp.y, pp.z, lp, wl > -1e9f ? wl : -9999.0f);
                    }
            }
            // GWS_TEST_CAMERA=x,y,z,tx,ty,tz: the editor camera at x,y,z looking
            // at tx,ty,tz (screenshots of a place in a scene).
            {
                static bool cam_done = false;
                if (!cam_done && frame_count > 2) {
                    cam_done = true;
                    if (const char* tc = std::getenv("GWS_TEST_CAMERA")) {
                        float v[6] = {};
                        if (std::sscanf(tc, "%f,%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6)
                            editor_state.viewport_camera.FollowTarget(glm::vec3(v[3], v[4], v[5]),
                                                                      glm::vec3(v[0] - v[3], v[1] - v[4], v[2] - v[5]));
                    }
                }
                // GWS_TEST_CAMERA_PAN=<yaw>[,<right>,<up>,<forward>]: a steady move, the last
                // three in metres a frame (tests for flicker record it with GWS_TEST_SHOTS).
                static const glm::vec4 test_pan = [] {
                    glm::vec4 v(0.0f);
                    if (const char* e = std::getenv("GWS_TEST_CAMERA_PAN")) std::sscanf(e, "%f,%f,%f,%f", &v.x, &v.y, &v.z, &v.w);
                    return v;
                }();
                if (test_pan != glm::vec4(0.0f) && cam_done) {
                    auto& cam = editor_state.viewport_camera;
                    cam.Rotate(test_pan.x, 0.0f);
                    cam.Translate(cam.GetRight() * test_pan.y + cam.GetUp() * test_pan.z + cam.GetForward() * test_pan.w);
                }
            }
            // GWS_TEST_TEMPLATE=<0..4> (with GWS_TEST_PLAY): give the scene's
            // Player that template before Play starts.
            {
                static const char* const tt = std::getenv("GWS_TEST_TEMPLATE");
                static bool tt_done = tt == nullptr;
                if (!tt_done && frame_count > 2)
                    if (auto sc = editor_state.editor_scene->GetScene())
                        if (auto pl = sc->GetEntityByName("Player")) {
                            const auto pt = static_cast<schizo::editor::PlayerTemplate>(std::clamp(std::atoi(tt), 0, 4));
                            tt_done = schizo::editor::apply_player_template(ecs_bridge, pl->GetTransform(), pt);
                            if (tt_done) spdlog::info("Player template '{}' applied to '{}'",
                                                      schizo::editor::player_template_name(pt), pl->GetName());
                        }
            }
            // The project's UI documents: live values, clicks to the scripts, the
            // pause they ask for, the mouse while a modal one is shown, quitting.
            if (editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying()) {
                auto& pm = *editor_state.scene_playback_manager;
                auto& ui = schizo::editor::play_ui();
                // Shots, beams and landings that meet water splash it and ring it.
                if (!editor_state.play_effects.water_crossing) {
                    auto* pmp = editor_state.scene_playback_manager.get();
                    editor_state.play_effects.water_crossing = [pmp](const glm::vec3& a, const glm::vec3& b, glm::vec3& at) {
                        return pmp && pmp->IsPlaying() && pmp->WaterCrossing(a, b, at);
                    };
                    auto* wpp = water_pass.get();
                    editor_state.play_effects.on_ripple = [wpp](const glm::vec3& at, float s) {
                        if (wpp && !::gws::live::on(::gws::live::NoRipples)) wpp->add_ripple(at, s);   // A/B, live
                    };
                }
                // The controls, once a frame, by action.
                auto& ps = schizo::editor::play_settings();
                static int test_press_key = 0, test_press_frames = 0;   // GWS_TEST_UI press:<action>
                static std::vector<int> test_press_more;                // press:<action>+<action>: held together
                // The wheel: each notch one press (down a frame, up a frame), only while the game has the mouse.
                static int  wheel_up_left = 0, wheel_down_left = 0;
                static bool wheel_up_now = false, wheel_down_now = false;
                {
                    const int steps = static_cast<int>(g_wheel_notches);
                    g_wheel_notches -= steps;
                    if (!pm.IsCursorCaptured()) { g_wheel_notches = 0.0; wheel_up_left = wheel_down_left = 0; }
                    else if (steps > 0) wheel_up_left = std::min(4, wheel_up_left + steps);
                    else if (steps < 0) wheel_down_left = std::min(4, wheel_down_left - steps);
                    wheel_up_now = !wheel_up_now && wheel_up_left > 0;
                    if (wheel_up_now) --wheel_up_left;
                    wheel_down_now = !wheel_down_now && wheel_down_left > 0;
                    if (wheel_down_now) --wheel_down_left;
                }
                bool player_stunned = false;
                if (auto* player = pm.GetPlayerEntity(); player && editor_state.ecs_bridge) {
                    const auto id = editor_state.ecs_bridge->ecs_entity_id(player->GetTransform());
                    if (id != schizo::editor::kNoEcsEntity)
                        if (auto* tags = editor_state.ecs_bridge->world().try_get<schizo::ecs::GameplayTags>(static_cast<schizo::ecs::Entity>(id)))
                            player_stunned = tags->has("status.stunned");
                }
                auto key_held = [&](int code) {
                    if (player_stunned) return false;
                    if (test_press_frames > 0 && (code == test_press_key ||
                                                  std::find(test_press_more.begin(), test_press_more.end(), code) != test_press_more.end()))
                        return true;
                    if (code == schizo::input::kMouseWheelUp) return wheel_up_now;
                    if (code == schizo::input::kMouseWheelDown) return wheel_down_now;
                    if (code >= schizo::input::kMouseButton)
                        return !ignore_real_mouse &&
                               glfwGetMouseButton(glfw_window, code - schizo::input::kMouseButton) == GLFW_PRESS;
                    return code > 0 && glfwGetKey(glfw_window, code) == GLFW_PRESS;
                };
                // The key that just ended a rebinding is not the game's until it is let go.
                if (ps.swallowed_key && !key_held(ps.swallowed_key)) ps.swallowed_key = 0;
                ps.states.update(ps.map, [&](int code) { return code != ps.swallowed_key && key_held(code); });
                editor_state.script_ctx.simulated_key = test_press_frames > 0 ? test_press_key : 0;
                g_test_key_down = test_press_frames > 0 ? test_press_key : 0;   // (seen by the editor's own Esc too, as a real key is)
                if (test_press_frames > 0) --test_press_frames;
                pm.SetActions(&ps.states);
                pm.SetLook(ps.map.mouse_sensitivity, ps.map.invert_y);
                // Rebind Action: the next key or mouse button pressed (Esc cancels).
                {
                    static std::vector<int> held_at_start;
                    static std::string waiting_for;
                    if (ps.rebinding != waiting_for) {
                        waiting_for = ps.rebinding;
                        held_at_start.clear();
                        if (!waiting_for.empty())
                            for (int c = 32; c <= schizo::input::kMouseWheelDown; ++c) {
                                if (c == 349) c = schizo::input::kMouseButton;
                                if (key_held(c)) held_at_start.push_back(c);
                            }
                    }
                    if (!waiting_for.empty()) {
                        held_at_start.erase(std::remove_if(held_at_start.begin(), held_at_start.end(),
                                                           [&](int c) { return !key_held(c); }), held_at_start.end());
                        int got = 0;
                        for (int c = 32; c <= schizo::input::kMouseWheelDown && !got; ++c) {
                            if (c == 349) c = schizo::input::kMouseButton;
                            if (schizo::input::key_name(c) == "None") continue;
                            if (key_held(c) && std::find(held_at_start.begin(), held_at_start.end(), c) == held_at_start.end()) got = c;
                        }
                        if (got) {
                            if (got != 256) {   // Esc cancels
                                ps.map.set(waiting_for, got);
                                ps.save();
                            }
                            schizo::ecs::GameplayEvent ev;
                            ev.name = "input.rebound";
                            ev.param = waiting_for;
                            ecs_bridge.events().publish(ev);
                            spdlog::info("[controls] {} -> {}", waiting_for, got == 256 ? std::string("(cancelled)") : schizo::input::key_name(got));
                            ps.rebinding.clear();
                            ps.swallowed_key = got;
                            waiting_for.clear();
                        }
                    }
                }
                ui.refresh([&](const std::string& src) {
                    schizo::ui::UiValue v;
                    if (src.rfind("key.", 0) == 0) {
                        const std::string a = src.substr(4);
                        v.found = true;
                        v.text = ps.rebinding == a ? "press a key..." : schizo::input::key_name(ps.map.key(a));
                        return v;
                    }
                    if (src.rfind("setting.", 0) == 0) {
                        v.text = ps.get(src.substr(8));
                        v.found = !v.text.empty();
                        return v;
                    }
                    if (src.rfind("skill.", 0) == 0) {
                        // skill.<id>: "Learned" / "Learn (N)" / "Locked"; skill.<id>.can: 1 when it can be learned now.
                        std::string id = src.substr(6);
                        const bool can_q = id.size() > 4 && id.compare(id.size() - 4, 4, ".can") == 0;
                        if (can_q) id = id.substr(0, id.size() - 4);
                        auto* pl = pm.GetPlayerEntity();
                        const uint32_t pid = pl ? ecs_bridge.ecs_entity_id(pl->GetTransform()) : schizo::editor::kNoEcsEntity;
                        const auto pe = static_cast<schizo::ecs::Entity>(pid);
                        if (pid == schizo::editor::kNoEcsEntity || !ecs_bridge.world().valid(pe)) return v;
                        const int state = schizo::ecs::skill_state(ecs_bridge.world(), pe, id);
                        v.found = true;
                        v.value = can_q ? (state == 1 ? 1 : 0) : state;
                        if (!can_q) {
                            // "Learn (N pt)" once what it needs is learned (greyed by .can until the points
                            // are there); "Locked" before.
                            int cost = 1;
                            bool needs_met = true;
                            auto& sw = ecs_bridge.world();
                            const auto* got = sw.try_get<schizo::ecs::UnlockedSkills>(pe);
                            if (const auto* t = sw.try_get<schizo::ecs::SkillTree>(pe))
                                if (const auto* n = schizo::ecs::find_node(*t, id)) {
                                    cost = n->cost;
                                    for (const auto& r : n->prerequisites)
                                        if (!got || !schizo::ecs::skill_unlocked(*got, r)) needs_met = false;
                                }
                            v.text = state == 2 ? "Learned" : (state == 1 || needs_met) ? "Learn (" + std::to_string(cost) + " pt)" : "Locked";
                        }
                        return v;
                    }
                    if (src == "time") { v.found = true; v.value = pm.GetPlaybackTime(); return v; }
                    if (src.rfind("flag.", 0) == 0) { v.found = true; v.value = ecs_bridge.world_flag(src.substr(5)); return v; }
                    // The game's data by id (0.8.68): ability.<id>.name / .about / .cooldown,
                    // perk.<id>.name / .about, status.<id>.name / .about.
                    if (src.rfind("ability.", 0) == 0 || src.rfind("perk.", 0) == 0 || src.rfind("status.", 0) == 0) {
                        const size_t a = src.find('.'), b = src.rfind('.');
                        if (b == a) return v;
                        const std::string kind = src.substr(0, a), id = src.substr(a + 1, b - a - 1), what = src.substr(b + 1);
                        std::string name, about;
                        float cooldown = -1.0f;
                        if (kind == "ability") {
                            if (const auto* d = schizo::ecs::find_ability_def(id)) { name = d->name; about = d->about; cooldown = d->cooldown; }
                        } else if (kind == "perk") {
                            if (const auto* d = schizo::ecs::find_perk_def(id)) { name = d->name; about = d->about; }
                        } else if (const auto* d = schizo::ecs::find_status_def(id)) { name = d->name; about = d->about; }
                        if (name.empty() && cooldown < 0.0f) return v;
                        v.found = true;
                        if (what == "name") v.text = name;
                        else if (what == "about") v.text = about.empty() ? std::string(" ") : about;
                        else if (what == "cooldown" && cooldown >= 0.0f) v.value = cooldown;
                        else v.found = false;
                        return v;
                    }
                    if (src.rfind("player.", 0) != 0) return v;
                    auto* pl = pm.GetPlayerEntity();
                    const uint32_t pid = pl ? ecs_bridge.ecs_entity_id(pl->GetTransform()) : schizo::editor::kNoEcsEntity;
                    const auto pe = static_cast<schizo::ecs::Entity>(pid);
                    if (pid == schizo::editor::kNoEcsEntity || !ecs_bridge.world().valid(pe)) return v;
                    auto& w = ecs_bridge.world();
                    const std::string what = src.substr(7);
                    if (what == "reload") {
                        // The reload's progress: a bar (seconds done of the whole); 0 when not reloading.
                        const auto* ws = w.try_get<schizo::ecs::WeaponState>(pe);
                        const auto* d = ws ? schizo::ecs::find_weapon(ws->weapon_id) : nullptr;
                        v.found = true;
                        v.max = d ? d->reload_time : 1.0f;
                        v.value = ws && ws->reloading > 0.0f ? std::max(0.0, v.max - ws->reloading) : 0.0;
                        return v;
                    }
                    if (what == "ammo" || what == "reserve" || what == "weapon") {
                        const auto* ws = w.try_get<schizo::ecs::WeaponState>(pe);
                        if (!ws) return v;
                        v.found = true;
                        const auto* wdm = schizo::ecs::find_weapon(ws->weapon_id);
                        if ((what == "ammo" || what == "reserve") && wdm && wdm->melee) { v.text = "-"; return v; }   // a blade: no rounds
                        if (what == "ammo") v.value = ws->ammo_in_mag;
                        else if (what == "reserve") v.value = ws->reserve;
                        else { const auto* d = schizo::ecs::find_weapon(ws->weapon_id); v.text = d ? d->name : ws->weapon_id; if (v.text.empty()) v.text = "-"; }
                        if (const auto* d = schizo::ecs::find_weapon(ws->weapon_id)) v.max = d->mag_size;
                        return v;
                    }
                    if (what == "level" || what == "xp" || what == "skill_points") {
                        const auto* pr = w.try_get<schizo::ecs::Progression>(pe);
                        if (!pr) return v;
                        v.found = true;
                        if (what == "level") v.value = pr->level;
                        else if (what == "skill_points") v.value = pr->skill_points;
                        else { v.value = pr->xp; v.max = pr->curve.threshold(pr->level + 1); }
                        return v;
                    }
                    if (what == "weapon_slots" || what.rfind("weapon_slot.", 0) == 0) {
                        // weapon_slots: how many guns can be carried; weapon_slot.<n>: the gun
                        // in slot n, from 1 ("-" empty; value 1 carried, 2 in hand).
                        v.found = true;
                        const auto* l = schizo::ecs::ensure_loadout(w, pe);
                        if (what == "weapon_slots") {
                            v.value = l ? (l->max_slots > 0 ? l->max_slots : static_cast<int>(l->slots.size())) : 0;
                            return v;
                        }
                        const int n = std::atoi(what.c_str() + 12) - 1;
                        v.text = "-";
                        if (l && schizo::ecs::slot_filled(*l, n)) {
                            v.text = schizo::ecs::carried_name(l->slots[static_cast<size_t>(n)].weapon_id);
                            v.value = n == l->current ? 2 : 1;
                        }
                        return v;
                    }
                    if (what.rfind("item.", 0) == 0) {
                        // item.<id>: how many the bag holds.
                        v.found = true;
                        if (const auto* inv = w.try_get<schizo::ecs::Inventory>(pe)) v.value = schizo::ecs::inventory_count(*inv, what.substr(5));
                        return v;
                    }
                    if (what.rfind("bonus.", 0) == 0) {
                        v.found = true;
                        v.value = schizo::ecs::bonus_stat(w.try_get<schizo::ecs::AttributeSet>(pe), what.substr(6).c_str());
                        return v;
                    }
                    if (what.rfind("roll.", 0) == 0) {
                        v.found = true;
                        const auto* eq = w.try_get<schizo::ecs::Equipment>(pe);
                        if (const auto* it = eq ? schizo::ecs::equipped_in(*eq, what.substr(5)) : nullptr)
                            v.text = schizo::ecs::item_roll_summary(*it);
                        if (v.text.empty()) v.text = " ";
                        return v;
                    }
                    if (what.rfind("equipped.", 0) == 0) {
                        // equipped.<slot>: the name of what is worn there ("-" none; value 1 when worn).
                        v.found = true;
                        v.text = "-";
                        const auto* eq = w.try_get<schizo::ecs::Equipment>(pe);
                        if (const auto* it = eq ? schizo::ecs::equipped_in(*eq, what.substr(9)) : nullptr) {
                            const auto* d = schizo::ecs::find_item(it->def_id);
                            v.text = d ? d->name : it->def_id;
                            v.value = 1;
                        }
                        return v;
                    }
                    if (what.rfind("ability.", 0) == 0) {
                        // ability.<n>: the name on the bar's slot n (from 1), its cooldown left of its whole.
                        const int slot = std::atoi(what.c_str() + 8) - 1;
                        const auto* bar = w.try_get<schizo::ecs::AbilityBar>(pe);
                        v.found = true;
                        v.text = "-";
                        if (!bar || slot < 0 || slot >= static_cast<int>(bar->slots.size())) return v;
                        const auto* d = schizo::ecs::find_ability_def(bar->slots[static_cast<size_t>(slot)]);
                        v.text = d ? d->name : bar->slots[static_cast<size_t>(slot)];
                        if (static_cast<size_t>(slot) < bar->cooldown.size()) v.value = bar->cooldown[static_cast<size_t>(slot)];
                        const auto* attrs = w.try_get<schizo::ecs::AttributeSet>(pe);
                        const float rate = schizo::ecs::recharge_rate(attrs, d);
                        v.value /= rate;
                        v.max = d ? d->cooldown * (1.0f - std::clamp(schizo::ecs::bonus_stat(attrs, "CooldownReduction"), 0.0f, 75.0f) / 100.0f) / rate : 0.0;
                        return v;
                    }
                    if (const auto* a = w.try_get<schizo::ecs::AttributeSet>(pe))
                        if (const auto* at = a->find(what)) { v.found = true; v.value = at->current; v.max = at->max; return v; }
                    // A bonus stat not raised yet (MoveSpeed, Damage...): 0, not unknown.
                    if (schizo::ecs::is_bonus_stat(what)) v.found = true;
                    return v;
                }, [&](const std::string& src) {
                    // A slots grid bound to the player's inventory.
                    std::vector<schizo::ui::UiSlot> out;
                    if (src != "player.inventory" && src != "player.weapons" && src != "player.abilities" &&
                        src != "player.known_abilities" && src != "player.statuses" && src.rfind("player.equipped.", 0) != 0)
                        return out;
                    auto* pl = pm.GetPlayerEntity();
                    const uint32_t pid = pl ? ecs_bridge.ecs_entity_id(pl->GetTransform()) : schizo::editor::kNoEcsEntity;
                    const auto pe = static_cast<schizo::ecs::Entity>(pid);
                    if (pid == schizo::editor::kNoEcsEntity || !ecs_bridge.world().valid(pe)) return out;
                    auto& gw = ecs_bridge.world();
                    if (src.rfind("player.equipped.", 0) == 0) {
                        // One cell: what is worn in that slot (its name, rarity and icon; empty when none).
                        schizo::ui::UiSlot s;
                        const auto* eq = gw.try_get<schizo::ecs::Equipment>(pe);
                        if (const auto* it = eq ? schizo::ecs::equipped_in(*eq, src.substr(16)) : nullptr) {
                            const auto* d = schizo::ecs::find_item(it->def_id);
                            s.name = d ? d->name : it->def_id;
                            s.tier = it->rarity;
                            if (d) { s.icon = d->icon; s.info = d->description; }
                            s.stats = schizo::ecs::item_roll_summary(*it);
                        }
                        out.push_back(std::move(s));
                        return out;
                    }
                    if (src == "player.abilities" || src == "player.known_abilities") {
                        const auto* bar = gw.try_get<schizo::ecs::AbilityBar>(pe);
                        if (!bar) return out;
                        auto ability_info = [&](const schizo::ecs::AbilityDef* d) {
                            if (!d) return std::string();
                            char meta[128];
                            const float cd = d->cooldown * (1.0f - std::clamp(schizo::ecs::bonus_stat(gw.try_get<schizo::ecs::AttributeSet>(pe), "CooldownReduction"), 0.0f, 75.0f) / 100.0f) / schizo::ecs::recharge_rate(gw.try_get<schizo::ecs::AttributeSet>(pe), d);
                            if (!d->cost_attribute.empty() && d->cost > 0)
                                std::snprintf(meta, sizeof meta, "   |   %.0f %s   |   %.1fs cooldown", d->cost, d->cost_attribute.c_str(), cd);
                            else std::snprintf(meta, sizeof meta, "   |   Free   |   %.1fs cooldown", cd);
                            return d->about + meta;
                        };
                        if (src == "player.abilities") {
                            // The slots: each its key in the corner, the ability, its cooldown
                            // darkening the cell from the top and the seconds left over it.
                            const float cdr = std::clamp(schizo::ecs::bonus_stat(gw.try_get<schizo::ecs::AttributeSet>(pe), "CooldownReduction"), 0.0f, 75.0f);
                            const int n = schizo::ecs::ability_slot_count(*bar);
                            for (int i = 0; i < n; ++i) {
                                schizo::ui::UiSlot s;
                                const int code = ps.map.key("ability_" + std::to_string(i + 1));
                                s.corner = code ? schizo::input::key_name(code) : std::string("-");
                                if (i < static_cast<int>(bar->slots.size()) && !bar->slots[static_cast<size_t>(i)].empty()) {
                                    const auto* d = schizo::ecs::find_ability_def(bar->slots[static_cast<size_t>(i)]);
                                    s.name = d ? d->name : bar->slots[static_cast<size_t>(i)];
                                    if (d) s.info = ability_info(d);
                                    const float cd = static_cast<size_t>(i) < bar->cooldown.size() ? bar->cooldown[static_cast<size_t>(i)] : 0.0f;
                                    const float total = d ? d->cooldown * (1.0f - cdr / 100.0f) : 0.0f;
                                    if (cd > 0.0f && total > 0.0f) {
                                        s.shade = std::clamp(cd / total, 0.0f, 1.0f);
                                        char b[16];
                                        const float seconds = cd / schizo::ecs::recharge_rate(gw.try_get<schizo::ecs::AttributeSet>(pe), d);
                                        std::snprintf(b, sizeof b, seconds >= 10.0f ? "%.0f" : "%.1f", seconds);
                                        s.overlay = b;
                                    }
                                    else if (d && !schizo::ecs::ability_detail::affordable(gw, pe, *d)) {
                                        s.shade = 0.65f;
                                        s.overlay = "LOW " + d->cost_attribute;
                                    }
                                    s.marked = bar->casting == i;
                                }
                                out.push_back(std::move(s));
                            }
                            return out;
                        }
                        // Every ability it knows: which slot it is in, if any.
                        for (const auto& id : schizo::ecs::known_abilities(*bar)) {
                            const auto* d = schizo::ecs::find_ability_def(id);
                            schizo::ui::UiSlot s;
                            s.name = d ? d->name : id;
                            if (d) s.info = ability_info(d);
                            for (size_t k = 0; k < bar->slots.size(); ++k)
                                if (bar->slots[k] == id) { s.detail = "slot " + std::to_string(k + 1); s.marked = true; }
                            out.push_back(std::move(s));
                        }
                        return out;
                    }
                    if (src == "player.statuses") {
                        // The statuses on the player (0.8.68): each its name, its stacks, its
                        // time running out darkening the cell, the seconds left over it.
                        if (const auto* st = gw.try_get<schizo::ecs::Statuses>(pe))
                            for (const auto& si : st->list) {
                                const auto* d = schizo::ecs::find_status_def(si.id);
                                if (!d || si.stacks <= 0) continue;
                                schizo::ui::UiSlot s;
                                s.name = d->name;
                                s.count = d->max_stacks > 1 ? si.stacks : 0;
                                s.info = d->about;
                                if (d->duration > 0.0f) {
                                    s.shade = std::clamp(1.0f - si.remaining / d->duration, 0.0f, 1.0f);
                                    char b[16];
                                    std::snprintf(b, sizeof b, si.remaining >= 10.0f ? "%.0f" : "%.1f", std::max(0.0f, si.remaining));
                                    s.overlay = b;
                                }
                                out.push_back(std::move(s));
                            }
                        return out;
                    }
                    if (src == "player.weapons") {
                        // The weapon slots: the gun in each (empty ones empty) with the rounds
                        // in its magazine; the one in hand marked.
                        const auto* l = schizo::ecs::ensure_loadout(gw, pe);
                        const auto* ws = gw.try_get<schizo::ecs::WeaponState>(pe);
                        if (l)
                            for (size_t i = 0; i < l->slots.size(); ++i) {
                                schizo::ui::UiSlot s;
                                if (!l->slots[i].weapon_id.empty()) {
                                    const bool held = static_cast<int>(i) == l->current;
                                    const auto* d = schizo::ecs::find_weapon(l->slots[i].weapon_id);
                                    s = {d ? d->name : l->slots[i].weapon_id, held && ws ? ws->ammo_in_mag : l->slots[i].ammo_in_mag,
                                         held ? "in hand" : ""};
                                    if (d) {
                                        auto card=*d;schizo::ecs::WeaponState view;schizo::ecs::restore_sockets(view,l->slots[i].item);
                                        schizo::ecs::socket_ratings(card,view.sockets);d=&card;
                                        s.info = schizo::ecs::weapon_summary(*d);
                                        s.stats = schizo::ecs::weapon_units(*d, gw.try_get<schizo::ecs::AttributeSet>(pe));
                                    }
                                    s.marked = held;
                                    if (const auto* idef = schizo::ecs::find_item(l->slots[i].item.def_id.empty() ? l->slots[i].weapon_id : l->slots[i].item.def_id)) s.icon = idef->icon;
                                    if (s.icon.empty() && d) s.icon = d->icon;
                                    s.tier = l->slots[i].item.def_id.empty() ? (schizo::ecs::find_item(l->slots[i].weapon_id) ? schizo::ecs::find_item(l->slots[i].weapon_id)->rarity : -1) : l->slots[i].item.rarity;
                                }
                                // The slot's key in the corner, when it has one.
                                if (const int code = ps.map.key("weapon_" + std::to_string(i + 1))) s.corner = schizo::input::key_name(code);
                                out.push_back(std::move(s));
                            }
                        return out;
                    }
                    if (const auto* inv = gw.try_get<schizo::ecs::Inventory>(pe))
                        for (const auto& it : inv->items) {
                            const auto* d = schizo::ecs::find_item(it.def_id);
                            schizo::ui::UiSlot s{d ? d->name : it.def_id, it.quantity, d ? schizo::ecs::item_kind_name(d->kind) : ""};
                            s.tier = it.rarity;
                            if (d) s.icon = d->icon;
                            if (d) {
                                s.info = d->description;
                                s.stats = schizo::ecs::item_roll_summary(it);
                                if(auto* gun=schizo::ecs::find_weapon(it.def_id)){
                                    auto card=*gun;schizo::ecs::WeaponState view;schizo::ecs::restore_sockets(view,it);
                                    schizo::ecs::socket_ratings(card,view.sockets);s.stats=schizo::ecs::weapon_summary(card);
                                }
                            }
                            else if (const auto* wd = schizo::ecs::find_weapon(it.def_id)) {
                                // A gun in the bag (every weapon slot was full): Use puts it in a slot.
                                s.name = wd->name;
                                s.icon = wd->icon;
                                s.detail = "gun";
                                s.info = schizo::ecs::weapon_summary(*wd);
                                s.stats = schizo::ecs::weapon_units(*wd, gw.try_get<schizo::ecs::AttributeSet>(pe));
                            }
                            out.push_back(std::move(s));
                        }
                    return out;
                }, [&](const std::string& tree_id) {
                    // A drawn skill tree: the tree's skills (the player's own tree when it
                    // is this one), each with its state for the player.
                    std::vector<schizo::ui::UiTreeNode> out;
                    auto* pl = pm.GetPlayerEntity();
                    const uint32_t pid = pl ? ecs_bridge.ecs_entity_id(pl->GetTransform()) : schizo::editor::kNoEcsEntity;
                    const auto pe = static_cast<schizo::ecs::Entity>(pid);
                    auto& tw = ecs_bridge.world();
                    const bool have = pid != schizo::editor::kNoEcsEntity && tw.valid(pe);
                    const auto* own = have ? tw.try_get<schizo::ecs::SkillTree>(pe) : nullptr;
                    static std::string cached_id;
                    static schizo::ecs::SkillTree cached;
                    const schizo::ecs::SkillTree* tree = own && own->id == tree_id ? own : nullptr;
                    if (!tree) {
                        if (cached_id != tree_id) { cached = schizo::ecs::skill_tree_named(tree_id); cached_id = tree_id; }
                        tree = &cached;
                    }
                    out.reserve(tree->nodes.size());
                    for (const auto& n : tree->nodes) {
                        schizo::ui::UiTreeNode u;
                        u.id = n.id;
                        u.name = n.name;
                        u.about = n.about;
                        u.cost = n.cost;
                        u.col = n.col;
                        u.row = n.row;
                        u.state = have ? schizo::ecs::skill_state(tw, pe, n.id) : 0;
                        for (const auto& r : n.prerequisites)
                            for (size_t k = 0; k < tree->nodes.size(); ++k)
                                if (tree->nodes[k].id == r) u.needs.push_back(static_cast<int>(k));
                        out.push_back(std::move(u));
                    }
                    return out;
                });
                // GWS_TEST_UI=click:<id>@<frame>,show:<file>@<frame>,... : click a
                // button or show a document at a Play frame (menus seen without a person).
                if (const char* tu = std::getenv("GWS_TEST_UI")) {
                    static int ui_frames = 0, mouse_up_at = -1, report_at = -1;
                    static ImGuiKey test_key_up = ImGuiKey_None;   // key:<name>, released a frame later
                    ++ui_frames;
                    if (test_key_up != ImGuiKey_None) { ImGui::GetIO().AddKeyEvent(test_key_up, false); test_key_up = ImGuiKey_None; }
                    if (ui_frames == mouse_up_at) ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                    if (ui_frames == report_at || ui_frames == mouse_up_at - 1) {
                        const ImGuiContext& g = *ImGui::GetCurrentContext();
                        spdlog::info("[test] ui: {} the click -- mouse held by Play {}, game view focused {} (ImGui's own: {}); ImGui: no-mouse {}, under the mouse '{}', focused '{}', active id {}",
                                     ui_frames == report_at ? "after" : "during", pm.IsCursorCaptured(), editor_state.viewport_input_focused,
                                     editor_state.viewport_imgui_focused, (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_NoMouse) != 0,
                                     g.HoveredWindow ? g.HoveredWindow->Name : "-", g.NavWindow ? g.NavWindow->Name : "-", g.ActiveId);
                    }
                    std::stringstream tss(tu);
                    std::string item;
                    while (std::getline(tss, item, ',')) {
                        const size_t at = item.rfind('@'), colon = item.find(':');
                        if (at == std::string::npos || colon == std::string::npos || std::atoi(item.c_str() + at + 1) != ui_frames) continue;
                        const std::string what = item.substr(0, colon), arg = item.substr(colon + 1, at - colon - 1);
                        if (what == "click") {
                            // click:<button>, or click:<grid>.<cell> (picks the cell too)
                            schizo::ecs::GameplayEvent ev; ev.name = "ui.click"; ev.param = arg; ev.value = -1.0f;
                            const size_t dot = arg.rfind('.');
                            if (dot != std::string::npos && ui.pick(arg.substr(0, dot), std::atoi(arg.c_str() + dot + 1))) {
                                ev.param = arg.substr(0, dot);
                                ev.value = static_cast<float>(std::atoi(arg.c_str() + dot + 1));
                            }
                            ecs_bridge.events().publish(ev);
                        } else if (what == "press") {
                            // press:<action>[~<frames>] -- its key held for a few frames, as the
                            // player would (or for that many: walking about)
                            const size_t tl = arg.find('~');
                            std::string acts = arg.substr(0, tl);
                            test_press_more.clear();
                            for (size_t plus; (plus = acts.rfind('+')) != std::string::npos; acts.resize(plus))
                                test_press_more.push_back(ps.map.key(acts.substr(plus + 1)));
                            test_press_key = acts=="Escape" ? GLFW_KEY_ESCAPE : ps.map.key(acts);
                            test_press_frames = tl == std::string::npos ? 4 : std::max(1, std::atoi(arg.c_str() + tl + 1));
                            spdlog::info("[test] ui: press {} (key {}) -- mouse held by Play {}, menu has input {}, game view focused {}",
                                         arg, test_press_key, pm.IsCursorCaptured(), pm.UiHasInput(), editor_state.viewport_input_focused);
                        } else if (what == "type") {
                            // type:<text> -- typed into whatever has the keyboard (a code field)
                            for (char c : arg) ImGui::GetIO().AddInputCharacter(static_cast<unsigned char>(c));
                        } else if (what == "key") {
                            // key:Enter / key:Escape / key:Backspace -- pressed for one frame
                            const ImGuiKey k = arg == "Enter" ? ImGuiKey_Enter : arg == "Escape" ? ImGuiKey_Escape
                                             : arg == "Backspace" ? ImGuiKey_Backspace : ImGuiKey_None;
                            if (k != ImGuiKey_None) { ImGui::GetIO().AddKeyEvent(k, true); test_key_up = k; }
                        } else if (what == "event") {
                            // event:<name>=<param> on the gameplay bus, about the player (a creature's death...)
                            schizo::ecs::GameplayEvent ev;
                            const size_t eq = arg.find('=');
                            ev.name = arg.substr(0, eq);
                            if (eq != std::string::npos) ev.param = arg.substr(eq + 1);
                            ecs_bridge.events().publish(ev);
                        } else if (what == "turn") {
                            // turn:<dx>/<dy> -- a mouse movement in pixels (negative dy looks up)
                            const size_t comma = arg.find('/');
                            const float tdx = static_cast<float>(std::atof(arg.c_str()));
                            const float tdy = comma == std::string::npos ? 0.0f : static_cast<float>(std::atof(arg.c_str() + comma + 1));
                            pm.OnMouseDelta(tdx, tdy);
                        } else if (what == "fx") {
                            // fx:<effect>[~<metres>[~ground]] -- that effect, in front of the camera
                            // (default 5 m), facing it: an effect seen at a known moment; `ground`:
                            // set down on the ground there, as a blast that landed.
                            if (auto* pc2 = pm.GetPlaybackCamera()) {
                                const size_t tl = arg.find('~');
                                const std::string name = arg.substr(0, tl);
                                const float fx_dist = tl == std::string::npos ? 5.0f : static_cast<float>(std::atof(arg.c_str() + tl + 1));
                                const bool on_ground = arg.find("~ground") != std::string::npos;
                                if (const auto* d = schizo::vfx::find_effect(name)) {
                                    const glm::vec3 cp = pc2->GetTransform()->GetWorldPosition();
                                    const glm::vec3 cf = pc2->GetTransform()->GetWorldRotation() * glm::vec3(0.0f, 0.0f, -1.0f);
                                    schizo::vfx::EffectSpawn at;
                                    at.pos = cp + cf * fx_dist;
                                    at.dir = cf;
                                    at.normal = -cf;
                                    at.reach = 40.0f;
                                    if (on_ground)
                                        if (auto* gpw = pm.GetPhysicsWorld()) {
                                            const auto gh = gpw->raycast(at.pos + glm::vec3(0.0f, 20.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 60.0f);
                                            if (gh.hit) { at.pos.y += 20.0f - gh.distance; at.normal = glm::vec3(0.0f, 1.0f, 0.0f); }
                                        }
                                    editor_state.play_effects.particles().burst(*d, at);
                                }
                            }
                        } else if (what == "check") {
                            spdlog::info("[test] document {} shown={} captured={} paused={}",arg,ui.shown(arg),pm.IsCursorCaptured(),pm.IsGamePaused());
                        } else if (what == "show") {
                            ui.show(arg);
                        } else if (what == "point") {
                            // point:<element id> -- the mouse onto the middle of a shown menu element
                            // (then mouse:left clicks it, as a person would).
                            ImVec2 at;
                            if (ui.element_center(arg, at)) {
                                ImGui::GetIO().AddMousePosEvent(at.x, at.y);
                                spdlog::info("[test] ui: the mouse onto '{}' at {:.0f}, {:.0f}", arg, at.x, at.y);
                            } else {
                                spdlog::info("[test] ui: no shown element '{}' to point at", arg);
                            }
                        } else if (what == "mouse") {
                            // A real left click as the window delivers it (a shot); up two frames later.
                            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                            mouse_up_at = ui_frames + 2;
                            report_at = ui_frames + 10;
                            spdlog::info("[test] ui: before the click -- mouse held by Play {}, game view focused {} (ImGui's own: {})",
                                         pm.IsCursorCaptured(), editor_state.viewport_input_focused, editor_state.viewport_imgui_focused);
                        }
                        spdlog::info("[test] ui: {} {} (play frame {})", what, arg, ui_frames);
                    }
                }
                for (const auto& [id, cell] : ui.take_clicks()) {
                    schizo::ecs::GameplayEvent ev;
                    ev.name = "ui.click";
                    ev.param = id;
                    ev.value = static_cast<float>(cell);   // a grid's cell (-1 for a button)
                    ecs_bridge.events().publish(ev);
                }
                pm.SetGamePaused((ui.pauses() || editor_state.game_pause_open) &&
                                 !editor_state.online_game.networked() && !editor_state.online_game.in_menu());
                // A modal document frees the mouse for its buttons; when the last
                // one goes, the game takes the mouse back. (So does an exported
                // game's own pause menu.)
                static bool released_for_ui = false;
                const bool modal = ui.modal() || editor_state.online_game.input_blocked() || editor_state.game_pause_open;
                if (modal && pm.IsCursorCaptured()) { pm.SetCursorCaptured(false); released_for_ui = true; }
                if (!modal && released_for_ui) {
                    released_for_ui = false;
                    if (!editor_state.play_cursor_released_by_escape) pm.SetCursorCaptured(true);
                }
                static const bool ui_assume_focus = std::getenv("GWS_TEST_ASSUME_FOCUS") != nullptr;   // automated runs
                const bool app_focused = ui_assume_focus || glfwGetWindowAttrib(glfw_window, GLFW_FOCUSED) == GLFW_TRUE;
                pm.SetUiHasInput((modal || editor_state.online_game.input_blocked()) && app_focused && (game_window_mode || editor_state.viewport_input_focused));
                if (ui.quit_requested) {
                    ui.quit_requested = false;
                    if (game_window_mode) glfwSetWindowShouldClose(glfw_window, GLFW_TRUE);
                    else if (auto qs = editor_state.editor_scene->GetScene()) EndPlayMode(editor_state, qs);
                }
            }

            // Graphics settings from a game's settings menu (Set Setting): the
            // machine's render settings, as the editor's panel changes them.
            {
                auto& ps = schizo::editor::play_settings();
                using QP = schizo::editor::QualityPreset;
                for (const auto& [name, value] : ps.graphics_requests) {
                    const bool on = value == "On";
                    if (name == "fullscreen") {
                        SetGameFullscreen(editor_state, glfw_window, on);
                        if (exported_game) { ps.fullscreen = on ? 1 : 0; ps.save(); }
                        spdlog::info("[settings] fullscreen = {}", value);
                        continue;
                    }
                    if (name == "quality") render_settings.apply_preset(schizo::editor::quality_preset_from_name(value));
                    else if (name == "ambient_occlusion") render_settings.ssao = on;
                    else if (name == "reflections") render_settings.ssr = on;
                    else if (name == "clouds") render_settings.clouds = on;
                    else if (name == "volumetric") render_settings.volumetric = on;
                    else if (name == "shadow_quality") render_settings.shadow_rays = value == "Low" ? 1 : value == "Medium" ? 2 : value == "High" ? 4 : 8;
                    else if (name == "render_scale") render_settings.render_scale = static_cast<float>(std::atof(value.c_str())) / 100.0f;
                    else if (name == "vsync") render_settings.vsync = on;
                    if (name != "quality") render_settings.preset = render_settings.detect_preset();
                    render_settings.sanitize();
                    apply_render_settings(render_settings);
                    schizo::editor::save_render_settings(render_settings);
                    spdlog::info("[settings] {} = {}", name, value);
                }
                ps.graphics_requests.clear();
                const auto& rs = render_settings;
                auto onoff = [](bool b) { return std::string(b ? "On" : "Off"); };
                const QP qp = rs.preset == QP::Custom ? QP::High : rs.preset;
                ps.graphics["quality"] = rs.preset == QP::Custom ? "Custom" : schizo::editor::quality_preset_name(qp);
                ps.graphics["ambient_occlusion"] = onoff(rs.ssao);
                ps.graphics["reflections"] = onoff(rs.ssr);
                ps.graphics["clouds"] = onoff(rs.clouds);
                ps.graphics["volumetric"] = onoff(rs.volumetric);
                ps.graphics["shadow_quality"] = rs.shadow_rays <= 1 ? "Low" : rs.shadow_rays <= 2 ? "Medium" : rs.shadow_rays <= 4 ? "High" : "Ultra";
                {
                    const int pct = static_cast<int>(rs.render_scale * 100.0f + 0.5f);
                    ps.graphics["render_scale"] = std::to_string(pct == 66 ? 67 : pct) + "%";
                }
                ps.graphics["vsync"] = onoff(rs.vsync);
                ps.graphics["fullscreen"] = onoff(editor_state.game_fullscreen);
            }

            // GWS_TEST_WALK=<turn rad/s> (automation, with a scenario's play = N):
            // the player moves on its own -- sprinting forward, turning slowly
            // through a wide circle (0.05 rad/s when no number is given), a
            // jump every 4 s -- so a run crosses the map in Play: streaming,
            // physics, foliage, water and the play camera under load.
            if (static const char* test_walk = std::getenv("GWS_TEST_WALK"); test_walk &&
                editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying()) {
                static schizo::ecs::MoveInput wmi;
                static double walk_t = 0.0;
                static const float turn = std::atof(test_walk) > 0.0 ? static_cast<float>(std::atof(test_walk)) : 0.05f;
                walk_t += std::min(0.1, static_cast<double>(delta_time));
                const float a = static_cast<float>(walk_t) * turn;
                // The movement takes its forward from the player's facing, so
                // the turn is in the stick: a direction going round the circle.
                wmi.move = glm::vec2(std::sin(a), std::cos(a));
                wmi.sprint = true;
                wmi.jump_pressed = wmi.jump_held = std::fmod(walk_t, 4.0) < 0.05;
                editor_state.scene_playback_manager->SetScriptedMoveInput(&wmi);
                static double walk_log = 0.0;
                if (walk_t - walk_log >= 5.0) {
                    walk_log = walk_t;
                    if (auto* pl = editor_state.scene_playback_manager->GetPlayerEntity(); pl && pl->GetTransform()) {
                        const glm::vec3 p = pl->GetTransform()->GetWorldPosition();
                        spdlog::info("[test] walk {:.0f} s: player at ({:.1f}, {:.1f}, {:.1f})", walk_t, p.x, p.y, p.z);
                        trace_event("walk " + std::to_string(static_cast<int>(walk_t)) + " s");
                    }
                }
            }

            // F6 saves the game in Play, F9 loads it (slot "quick").
            if (editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying()) {
                auto& pm = *editor_state.scene_playback_manager;
                static bool prev_f6 = false, prev_f9 = false;
                const auto& pst = schizo::editor::play_settings().states;
                const bool f6 = pm.HasInputFocus() && pst.down("quick_save");
                const bool f9 = pm.HasInputFocus() && pst.down("quick_load");
                // GWS_TEST_SAVE=1 (with GWS_TEST_PLAY): save after 1 s, walk on,
                // load after 2 s -- the log says where the player was each time.
                static const bool test_save = std::getenv("GWS_TEST_SAVE") != nullptr;
                bool do_save = f6 && !prev_f6, do_load = f9 && !prev_f9;
                if (test_save) {
                    static int sv_frames = 0;
                    ++sv_frames;
                    auto* pl = pm.GetPlayerEntity();
                    if (sv_frames == 60) {
                        ecs_bridge.set_world_flag("test.saved", 7);
                        do_save = true;
                    }
                    if (sv_frames > 60 && sv_frames < 120) {
                        schizo::ecs::MoveInput mi; mi.move.y = 1.0f;
                        pm.SetScriptedMoveInput(&mi);
                    } else {
                        pm.SetScriptedMoveInput(nullptr);
                    }
                    if (sv_frames == 120) {
                        ecs_bridge.set_world_flag("test.saved", 99);
                        if (pl) spdlog::info("[test] save: before the load the player is at ({:.2f}, {:.2f}, {:.2f}), flag {}",
                                             pl->GetTransform()->GetWorldPosition().x, pl->GetTransform()->GetWorldPosition().y,
                                             pl->GetTransform()->GetWorldPosition().z, ecs_bridge.world_flag("test.saved"));
                        do_load = true;
                    }
                    if (sv_frames == 121 && pl)
                        spdlog::info("[test] save: after the load the player is at ({:.2f}, {:.2f}, {:.2f}), flag {}",
                                     pl->GetTransform()->GetWorldPosition().x, pl->GetTransform()->GetWorldPosition().y,
                                     pl->GetTransform()->GetWorldPosition().z, ecs_bridge.world_flag("test.saved"));
                }
                if (do_save) {
                    std::string where;
                    const bool ok = schizo::editor::save_play("quick", pm, ecs_bridge, &where);
                    editor_state.set_status(ok ? "Saved (" + where + ")" : std::string("Could not save"));
                    if (auto* pl = pm.GetPlayerEntity(); ok && pl)
                        spdlog::info("Saved the game to {} at ({:.2f}, {:.2f}, {:.2f})", where, pl->GetTransform()->GetWorldPosition().x,
                                     pl->GetTransform()->GetWorldPosition().y, pl->GetTransform()->GetWorldPosition().z);
                }
                if (do_load) {
                    std::string where;
                    const bool ok = schizo::editor::load_play("quick", pm, ecs_bridge, &where);
                    editor_state.set_status(ok ? "Loaded (" + where + ")" : std::string("No save to load"));
                    if (ok) spdlog::info("Loaded the game from {}", where);
                    else    spdlog::info("Could not load {}", schizo::editor::play_save_path("quick"));
                }
                prev_f6 = f6;
                prev_f9 = f9;
            }

            // The player's moves: the settings are its Movement component
            // (defaults without one); surfaces tagged surface.climbable can be
            // climbed.
            if (editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying()) {
                auto& pm = *editor_state.scene_playback_manager;
                schizo::ecs::MovementSettings ms;
                if (auto* pl = pm.GetPlayerEntity()) {
                    const uint32_t pid = ecs_bridge.ecs_entity_id(pl->GetTransform());
                    const auto pe = static_cast<schizo::ecs::Entity>(pid);
                    if (pid != schizo::editor::kNoEcsEntity && ecs_bridge.world().valid(pe))
                        if (auto* mv = ecs_bridge.world().try_get<schizo::ecs::Movement>(pe)) ms = mv->settings;
                }
                static bool climb_query_set = false;
                if (!climb_query_set) {
                    climb_query_set = true;
                    pm.SetClimbableQuery([&ecs_bridge, &editor_state](uint32_t eid) {
                        auto sc = editor_state.editor_scene->GetScene();
                        auto ent = sc ? sc->GetEntityById(eid) : nullptr;
                        if (!ent) return false;
                        const uint32_t id = ecs_bridge.ecs_entity_id(ent->GetTransform());
                        const auto e = static_cast<schizo::ecs::Entity>(id);
                        if (id == schizo::editor::kNoEcsEntity || !ecs_bridge.world().valid(e)) return false;
                        const auto* tags = ecs_bridge.world().try_get<schizo::ecs::GameplayTags>(e);
                        return tags && tags->has("surface.climbable");
                    });
                }
                // GWS_TEST_MOVES=1 (with GWS_TEST_PLAY): a ledge out of jump reach and a
                // scripted run at it -- sprint, slide, dash, jumps, then a
                // mantle onto it -- each change of move logged.
                static const bool test_moves = std::getenv("GWS_TEST_MOVES") != nullptr;
                if (test_moves) {
                    namespace ecs = schizo::ecs;
                    static bool built = false;
                    static float ground_y = 0.0f, stand_y = 0.0f, slide_low = 1e9f, top_y = -1e9f;
                    static ecs::MoveMode last = ecs::MoveMode::Walk;
                    static uint32_t seen = 0;
                    auto* pl = pm.GetPlayerEntity();
                    auto* pw = pm.GetPhysicsWorld();
                    const float tp = pm.GetPlaybackTime();
                    if (pl && pw) {
                        const glm::vec3 c = pl->GetTransform()->GetWorldPosition();
                        const glm::vec3 f = glm::normalize(glm::vec3(pl->GetTransform()->GetForward().x, 0.0f,
                                                                     pl->GetTransform()->GetForward().z));
                        static bool measured = false;
                        if (!measured && tp > 0.45f) {
                            measured = true;
                            const auto g = pw->raycast(c, glm::vec3(0.0f, -1.0f, 0.0f), 50.0f);
                            ground_y = g.hit ? g.position.y : c.y - 0.9f;
                            stand_y = c.y;
                        }
                        if (!built && tp >= 2.6f) {
                            // Turn round (the way back is known to be open) and
                            // put a 1.4 m ledge 3 m ahead.
                            built = true;
                            pl->GetTransform()->Rotate(glm::vec3(0.0f, 1.0f, 0.0f), glm::pi<float>());
                            const glm::vec3 fb = -f;
                            schizo::physics::BodyDesc d;
                            d.shape = schizo::physics::ShapeType::Box;
                            d.half_extents = glm::vec3(4.0f, 1.15f, 2.0f);
                            d.position = glm::vec3(c.x, ground_y + 0.65f, c.z) + fb * 5.0f;
                            d.rotation = glm::quatLookAt(fb, glm::vec3(0.0f, 1.0f, 0.0f));
                            d.motion = schizo::physics::MotionType::Static;
                            pw->add_body(d);
                            spdlog::info("[test] moves: turned round; a ledge 1.80 m high 3 m ahead (ground y {:.2f})", ground_y);
                        }
                        ecs::MoveInput in;
                        if (tp > 0.5f && tp < 1.3f)       { in.move.y = 1.0f; in.sprint = true; }
                        else if (tp >= 1.3f && tp < 1.9f) { in.move.y = 1.0f; in.sprint = true; in.crouch = true; }
                        else if (tp >= 1.9f && tp < 2.1f) { in.move.y = 1.0f; }
                        else if (tp >= 2.1f && tp < 2.6f) { in.move.y = 1.0f; in.dash_pressed = tp < 2.13f; }
                        else if (tp >= 2.6f && tp < 9.0f && !(seen & (1u << int(ecs::MoveMode::Mantle)))) {
                            in.move.y = 1.0f;
                            static float next_jump = 2.6f;
                            if (tp >= next_jump) { in.jump_pressed = true; next_jump = tp + 0.35f; }
                            in.jump_held = in.jump_pressed;
                        }
                        pm.SetScriptedMoveInput(&in);
                        static float next_dbg = 2.6f;
                        if (std::getenv("GWS_TEST_MOVES_DEBUG") && tp >= next_dbg) {
                            next_dbg = tp + 0.25f;
                            const glm::vec3 feet(c.x, ground_y, c.z);
                            const auto w = pw->raycast(feet + glm::vec3(0.0f, 0.35f, 0.0f), f, 1.0f);
                            spdlog::info("[test] moves dbg t={:.2f} c=({:.2f},{:.2f},{:.2f}) f=({:.2f},{:.2f}) wall hit={} d={:.2f} n=({:.2f},{:.2f},{:.2f})",
                                         tp, c.x, c.y, c.z, f.x, f.z, w.hit, w.distance, w.normal.x, w.normal.y, w.normal.z);
                        }
                        const auto& st = pm.GetPlayerMovementState();
                        seen |= 1u << int(st.mode);
                        if (st.mode == ecs::MoveMode::Slide) slide_low = std::min(slide_low, c.y);
                        if (st.mode != last) {
                            spdlog::info("[test] moves: {} -> {} at {:.2f}s, centre y {:.2f}, speed {:.1f}",
                                         ecs::move_mode_name(last), ecs::move_mode_name(st.mode), tp, c.y,
                                         glm::length(glm::vec3(st.velocity.x, 0.0f, st.velocity.z)));
                            last = st.mode;
                        }
                        if (seen & (1u << int(ecs::MoveMode::Mantle))) top_y = std::max(top_y, c.y);
                        static bool reported = false;
                        if (!reported && tp > 9.5f) {
                            reported = true;
                            std::string modes;
                            for (int k = 0; k <= int(ecs::MoveMode::Swim); ++k)
                                if (seen & (1u << k)) { modes += ' '; modes += ecs::move_mode_name(ecs::MoveMode(k)); }
                            spdlog::info("[test] moves: seen{}; slide lowered the centre {:.2f} m; after the mantle the "
                                         "centre is {:.2f} m above where it stood", modes,
                                         slide_low < 1e8f ? stand_y - slide_low : 0.0f, top_y > -1e8f ? top_y - stand_y : 0.0f);
                        }
                    }
                }
                pm.SetPlayerMovementSettings(ms);
                // The player's camera: its Camera Rig, unless what it holds or a tag asks
                // for another (play_camera_mode.h).
                const schizo::ecs::CameraRig* rig = nullptr;
                if (auto* pl = pm.GetPlayerEntity()) {
                    const uint32_t pid = ecs_bridge.ecs_entity_id(pl->GetTransform());
                    const auto pe = static_cast<schizo::ecs::Entity>(pid);
                    if (pid != schizo::editor::kNoEcsEntity && ecs_bridge.world().valid(pe)) {
                        rig = schizo::editor::play_camera_rig(ecs_bridge.world(), pe, editor_state.player_weapon.hud().weapon_id,
                                                              editor_state.play_rig_scratch);
                        // Melee: a move's root motion carries the player (the controls do not), a
                        // drawn blade's dash key is its dodge, a lock-on turns it and the camera.
                        auto& mp = editor_state.melee_play;
                        auto& mw = ecs_bridge.world();
                        pm.SetMeleeDrawn(mp.player_drawn());
                        const bool in_move = mp.player_in_move(mw);
                        pm.SetMeleeMove(in_move, mp.take_player_root_motion());
                        glm::vec3 lock_at(0.0f);
                        if (mp.lock_point(mw, lock_at)) {
                            pm.SetCameraLook(true, lock_at);
                            if (!in_move) pm.SetFaceOverride(true, lock_at - pl->GetTransform()->GetWorldPosition(), 540.0f);
                        } else {
                            pm.SetCameraLook(false);
                        }
                    }
                }
                // GWS_TEST_RIG=1 (with GWS_TEST_PLAY): a third-person rig on the
                // player, aiming for a while -- for a screenshot.
                static const bool test_rig = std::getenv("GWS_TEST_RIG") != nullptr;
                static schizo::ecs::CameraRig test_rig_c;
                if (test_rig && !rig) rig = &test_rig_c;
                const bool rig_aim = editor_state.player_weapon.hud().aiming ||
                                     (test_rig && std::getenv("GWS_TEST_RIG_AIM") != nullptr);
                pm.SetCameraRig(rig, rig_aim);
            }

            if (editor_state.scene_playback_manager &&
                editor_state.scene_playback_manager->IsPlaying())
                { GWS_PROFILE_ZONE("playback_update");
                  editor_state.scene_playback_manager->Update(delta_time); }
            else {
                // In edit mode, still need to update the scene so transforms are recalculated
                // This ensures the hierarchy MarkDirty cascade works in the editor
                auto scene = editor_state.editor_scene->GetScene();
                if (scene) {
                    GWS_PROFILE_ZONE("scene_update");
                    scene->Update(delta_time);
                }
            }
            // The player's gun: left mouse fires, right aims, R reloads, while
            // the play input is captured. Fired from the play camera.
            {
                GWS_PROFILE_ZONE("play_weapons");
                auto& pm = *editor_state.scene_playback_manager;
                static bool prev_lmb = false, prev_r = false;
                const bool  focus = pm.IsPlaying() && pm.HasInputFocus();
                const auto& acts = schizo::editor::play_settings().states;
                const bool  lmb = focus && acts.down("fire");
                const bool  rmb = focus && acts.down("aim");
                const bool  rk = focus && acts.down("reload");
                schizo::editor::PlayerWeapon::Input in;
                in.fire_pressed = lmb && !prev_lmb;
                in.fire_held = lmb;
                in.aim_held = rmb;
                in.reload_pressed = rk && !prev_r;
                if (focus) {
                    in.cycle = acts.pressed("next_weapon") ? 1 : acts.pressed("prev_weapon") ? -1 : 0;
                    in.last = acts.pressed("last_weapon");
                    for (int i = 1; i <= 4; ++i)
                        if (acts.pressed("weapon_" + std::to_string(i))) in.select = i - 1;
                }
                prev_lmb = lmb;
                prev_r = rk;
                // GWS_TEST_GUN=1 (with GWS_TEST_PLAY): arm the player with a
                // test rifle, hold the trigger in short bursts and raise the
                // sights halfway through -- the gun seen without a person.
                static const bool test_gun = std::getenv("GWS_TEST_GUN") != nullptr;
                if (test_gun && pm.IsPlaying()) {
                    static int gun_frames = 0;
                    // GWS_TEST_GUN=<weapon id> arms a weapon the project defines
                    // instead (its own model, so its first-person view).
                    static const std::string gun_id = [] {
                        const std::string v = std::getenv("GWS_TEST_GUN");
                        return (v.empty() || v == "1") ? std::string("test_rifle") : v;
                    }();
                    if (gun_frames++ == 0) {
                        if (gun_id == "test_rifle") schizo::ecs::register_items_text(
                            "weapon test_rifle\n  name Test Rifle\n  fire auto\n  damage 20\n  rpm 600\n  magazine 60\n"
                            "  spread 0.6\n  bloom 0.3 4\n  recoil 0.25 0.2\n  aim 0.7 0.3\n  range 200\n  tracer 2\n"
                            "  impact 0.25\n  flash\nend\n");
                        if (auto* pl = pm.GetPlayerEntity()) {
                            const uint32_t pid = ecs_bridge.ecs_entity_id(pl->GetTransform());
                            const auto pe = static_cast<schizo::ecs::Entity>(pid);
                            if (pid != schizo::editor::kNoEcsEntity && ecs_bridge.world().valid(pe)) {
                                schizo::ecs::WeaponState tw; tw.weapon_id = gun_id; tw.ammo_in_mag = 60; tw.reserve = 120;
                                ecs_bridge.world().add<schizo::ecs::WeaponState>(pe, tw);
                                spdlog::info("[test] gun: armed the player");
                            } else {
                                spdlog::warn("[test] gun: the player has no gameplay entity");
                            }
                        }
                    }
                    in.fire_held = (gun_frames / 20) % 2 == 0;
                    in.fire_pressed = gun_frames % 20 == 1;
                    in.aim_held = gun_frames > 120;
                }
                // Abilities: keys 1..8 cast what is on the player's Ability Bar.
                schizo::editor::PlayerAbilities::Input ain;
                {
                    static bool prev_keys[8] = {};
                    for (int k = 0; k < 8; ++k) {
                        const bool down = focus && acts.down("ability_" + std::to_string(k + 1));
                        ain.held[k] = down;
                        if (down && !prev_keys[k] && ain.pressed < 0) ain.pressed = k;
                        prev_keys[k] = down;
                    }
                }
                // GWS_TEST_ABILITIES=1 (with GWS_TEST_PLAY): give the player a bar
                // of test abilities and cast them in turn -- the bar and its
                // effects seen without a person.
                static const bool test_abil = std::getenv("GWS_TEST_ABILITIES") != nullptr;
                if (test_abil && pm.IsPlaying()) {
                    static int ab_frames = 0;
                    if (ab_frames++ == 0) {
                        schizo::ecs::register_items_text(
                            "ability t_bolt\n  name Bolt\n  cooldown 3\n  cast 0.3\n  target aimed\n  damage 20\n  vfx bolt\nend\n"
                            "ability t_nova\n  name Nova\n  cooldown 6\n  target area\n  radius 4\n  damage 10\nend\n"
                            "ability t_beam\n  name Beam\n  cooldown 2\n  channel 2 0.25\n  target aimed\n  damage 3\nend\n"
                            "ability t_mend\n  name Mend\n  cooldown 10\n  cast 2\n  still\n  target self\nend\n");
                        if (auto* pl = pm.GetPlayerEntity()) {
                            const uint32_t pid = ecs_bridge.ecs_entity_id(pl->GetTransform());
                            const auto pe = static_cast<schizo::ecs::Entity>(pid);
                            if (pid != schizo::editor::kNoEcsEntity && ecs_bridge.world().valid(pe)) {
                                schizo::ecs::AbilityBar tb;
                                tb.slots = {"t_bolt", "t_nova", "t_beam", "t_mend"};
                                ecs_bridge.world().add<schizo::ecs::AbilityBar>(pe, tb);
                                spdlog::info("[test] abilities: the player has a bar of four");
                            }
                        }
                    }
                    static int ab_seen = 0;
                    if (ab_frames == 20)  ain.pressed = 0;            // Bolt (0.3 s cast)
                    if (ab_frames == 60)  ain.pressed = 1;            // Nova
                    if (ab_frames >= 90 && ab_frames < 200) { ain.held[2] = true; if (ab_frames == 90) ain.pressed = 2; }   // Beam
                    if (ab_frames == 210) ain.pressed = 3;            // Mend: still casting at the screenshot
                    const auto& ah = editor_state.player_abilities.hud();
                    if (ab_frames % 10 == 0)
                        spdlog::info("[test] abilities: frame {} effects {}", ab_frames, editor_state.shot_effects.count());
                    if (ah.casting >= 0 && ab_seen != ah.casting + 1) {
                        ab_seen = ah.casting + 1;
                        spdlog::info("[test] abilities: casting {} ({})", ah.cast_name, ah.channelling ? "channel" : "wind-up");
                    }
                }
                // GWS_TEST_LIFE=1 (with GWS_TEST_PLAY and GWS_TEST_TEMPLATE=3): an
                // enemy 6 m ahead is shot dead, drops a potion, its body goes;
                // the player walks to the potion and takes it with E; then Stop,
                // and everything Play changed must be back.
                static const bool test_life = std::getenv("GWS_TEST_LIFE") != nullptr;
                bool life_e = false;
                if (test_life) {
                    static int lf = 0;           // frames since the hook started
                    static uint32_t foe_id = 0, loot_seen = 0;
                    static bool foe_ready = false, logged_dead = false, took = false, stopped = false;
                    auto sc = editor_state.editor_scene->GetScene();
                    ++lf;
                    auto foe_ecs = [&]() -> schizo::ecs::Entity {
                        auto fe = sc ? sc->GetEntityById(foe_id) : nullptr;
                        const uint32_t id = fe ? ecs_bridge.ecs_entity_id(fe->GetTransform()) : schizo::editor::kNoEcsEntity;
                        return id == schizo::editor::kNoEcsEntity ? schizo::ecs::null_entity : static_cast<schizo::ecs::Entity>(id);
                    };
                    if (foe_id == 0 && sc && !pm.IsPlaying()) {
                        if (auto pl = sc->GetEntityByName("Player")) {
                            const auto* ptf = pl->GetTransform();
                            glm::vec3 f = ptf->GetForward(); f.y = 0.0f; f = glm::normalize(f);
                            auto foe = schizo::scene::EntityFactory::CreateCapsule(sc, "TestFoe", 0.4f, 1.8f, glm::vec4(0.3f, 0.6f, 0.25f, 1.0f));
                            if (foe) {
                                foe->GetTransform()->SetWorldPosition(ptf->GetWorldPosition() + f * 6.0f);
                                foe_id = foe->GetId();
                                spdlog::info("[test] life: an enemy 6 m ahead");
                            }
                        }
                    }
                    if (foe_id && !foe_ready) {
                        const auto fe = foe_ecs();
                        if (fe != schizo::ecs::null_entity && ecs_bridge.world().valid(fe)) {
                            auto& w = ecs_bridge.world();
                            schizo::ecs::AttributeSet a; a.define("Health", 30, 0, 30);
                            w.add<schizo::ecs::AttributeSet>(fe, a);
                            schizo::ecs::CombatActor ca; ca.hurt_height = 0.6f; ca.hurt_radius = 0.6f;
                            w.add<schizo::ecs::CombatActor>(fe, ca);
                            schizo::ecs::Mortal m; m.corpse_time = 2.0f;
                            m.loot.push_back({"health_potion", 1.0f, 1.0f, 1, 1, 0});
                            w.add<schizo::ecs::Mortal>(fe, m);
                            foe_ready = true;
                        }
                    }
                    if (pm.IsPlaying() && foe_ready) {
                        static int pf = 0;
                        ++pf;
                        auto& w = ecs_bridge.world();
                        const auto fe = foe_ecs();
                        const bool dead = fe != schizo::ecs::null_entity && schizo::ecs::is_dead(w, fe);
                        // Before Play the player had not landed: stand the enemy
                        // on the player's ground once it has (and drop the body
                        // physics built where it floated).
                        if (pf == 25) {
                            if (auto fe0 = sc->GetEntityById(foe_id); fe0 && pm.GetPlayerEntity()) {
                                glm::vec3 p = fe0->GetTransform()->GetWorldPosition();
                                p.y = pm.GetPlayerEntity()->GetTransform()->GetWorldPosition().y;
                                fe0->GetTransform()->SetWorldPosition(p);
                                pm.RemoveBodyForEntity(foe_id);
                            }
                        }
                        if (pf > 30 && !dead) { in.fire_held = true; in.fire_pressed = pf == 31; }
                        if (dead && !logged_dead) {
                            logged_dead = true;
                            spdlog::info("[test] life: the enemy died at play frame {}", pf);
                        }
                        auto fent = sc->GetEntityById(foe_id);
                        static bool logged_gone = false;
                        if (logged_dead && fent && !fent->IsActiveInHierarchy() && !logged_gone) {
                            logged_gone = true;
                            spdlog::info("[test] life: its body is gone at play frame {}", pf);
                        }
                        uint32_t loot = 0;
                        for (const auto& e : sc->GetEntities()) if (e && e->GetName().rfind("loot_", 0) == 0) ++loot;
                        if (loot != loot_seen) { loot_seen = loot; spdlog::info("[test] life: {} loot on the ground", loot); }
                        const auto& lh = editor_state.play_loop.hud();
                        if (logged_gone && !took) {
                            schizo::ecs::MoveInput mi; mi.move.y = lh.prompt.empty() ? 1.0f : 0.0f;
                            pm.SetScriptedMoveInput(&mi);
                            if (!lh.prompt.empty()) {
                                spdlog::info("[test] life: prompt \"{}\"", lh.prompt);
                                life_e = true;
                                took = true;
                            }
                        } else {
                            pm.SetScriptedMoveInput(nullptr);
                        }
                        if (took && !stopped) {
                            static int after = 0;
                            ++after;
                            if (after == 5) {
                                if (auto* pl = pm.GetPlayerEntity()) {
                                    const uint32_t pid = ecs_bridge.ecs_entity_id(pl->GetTransform());
                                    if (auto* inv = w.try_get<schizo::ecs::Inventory>(static_cast<schizo::ecs::Entity>(pid)))
                                        spdlog::info("[test] life: the player carries {} potion(s); {} loot left visible",
                                                     schizo::ecs::inventory_count(*inv, "health_potion"),
                                                     [&] { int n = 0; for (const auto& e : sc->GetEntities())
                                                               if (e && e->IsActiveInHierarchy() && e->GetName().rfind("loot_", 0) == 0) ++n; return n; }());
                                }
                            }
                            // Then the player dies: the notice, and back at the start.
                            if (after == 10)
                                if (auto* pl = pm.GetPlayerEntity()) {
                                    const auto pe = static_cast<schizo::ecs::Entity>(ecs_bridge.ecs_entity_id(pl->GetTransform()));
                                    if (auto* pa = w.try_get<schizo::ecs::AttributeSet>(pe)) pa->set("Health", 0.0f);
                                    spdlog::info("[test] life: the player's health is 0 at ({:.2f}, {:.2f}, {:.2f})",
                                                 pl->GetTransform()->GetWorldPosition().x, pl->GetTransform()->GetWorldPosition().y,
                                                 pl->GetTransform()->GetWorldPosition().z);
                                }
                            if (after == 30) spdlog::info("[test] life: 'You died' showing: {}", editor_state.play_loop.hud().player_dead);
                            if (after == 260) {
                                if (auto* pl = pm.GetPlayerEntity()) {
                                    const auto pe = static_cast<schizo::ecs::Entity>(ecs_bridge.ecs_entity_id(pl->GetTransform()));
                                    const auto* pa = w.try_get<schizo::ecs::AttributeSet>(pe);
                                    spdlog::info("[test] life: respawned at ({:.2f}, {:.2f}, {:.2f}) with health {}, notice {}",
                                                 pl->GetTransform()->GetWorldPosition().x, pl->GetTransform()->GetWorldPosition().y,
                                                 pl->GetTransform()->GetWorldPosition().z, pa ? pa->get("Health") : -1.0f,
                                                 editor_state.play_loop.hud().player_dead);
                                }
                                stopped = true;
                                EndPlayMode(editor_state, sc);
                                size_t loot_after = 0;
                                for (const auto& e : sc->GetEntities()) if (e && e->GetName().rfind("loot_", 0) == 0) ++loot_after;
                                auto fe2 = sc->GetEntityById(foe_id);
                                const auto fid = fe2 ? ecs_bridge.ecs_entity_id(fe2->GetTransform()) : schizo::editor::kNoEcsEntity;
                                const auto* fa = fid != schizo::editor::kNoEcsEntity
                                                     ? ecs_bridge.world().try_get<schizo::ecs::AttributeSet>(static_cast<schizo::ecs::Entity>(fid)) : nullptr;
                                spdlog::info("[test] life: after Stop -- enemy {}, health {}, loot objects {}",
                                             fe2 && fe2->IsActiveInHierarchy() ? "back" : "missing", fa ? fa->get("Health") : -1.0f, loot_after);
                            }
                        }
                    }
                }
                if (pm.IsPlaying() && !pm.IsPaused() && !pm.IsGamePaused()) {
                    static bool prev_e = false;
                    const bool ek = (focus && acts.down("interact")) || life_e;
                    editor_state.play_loop.update(delta_time, pm, ecs_bridge, editor_state.editor_scene->GetScene(), ek && !prev_e);
                    prev_e = ek;
                    if (auto* pc = pm.GetPlaybackCamera()) {
                        editor_state.online_game.test_aim();
                        if(std::getenv("GWS_ONLINE_TEST_FIRE")&&editor_state.online_game.active()){in.fire_held=true;in.fire_pressed=false;}
                        const auto* ct = pc->GetTransform();
                        editor_state.player_weapon.update(delta_time, pm, ecs_bridge, ct->GetWorldPosition(),
                                                          ct->GetWorldRotation() * glm::vec3(0.0f, 0.0f, -1.0f), in,
                                                          editor_state.shot_effects, &editor_state.play_effects);
                        editor_state.player_abilities.update(delta_time, pm, ecs_bridge, ct->GetWorldPosition(),
                                                             ct->GetWorldRotation() * glm::vec3(0.0f, 0.0f, -1.0f), ain,
                                                             editor_state.shot_effects, &editor_state.play_effects);
                        // Blades (0.9.1): the player's presses with a moveset weapon drawn, every
                        // fighter's frame (NPCs' presses from their AI), the player's turn, and what
                        // the blades did -- sparks, blood, a shake, where a hit came from.
                        if (auto* mpl = pm.GetPlayerEntity()) {
                            auto& mw = ecs_bridge.world();
                            auto& mp = editor_state.melee_play;
                            const uint32_t mpid = ecs_bridge.ecs_entity_id(mpl->GetTransform());
                            const auto mpe = mpid != schizo::editor::kNoEcsEntity ? static_cast<schizo::ecs::Entity>(mpid) : schizo::ecs::null_entity;
                            // (An online client swings the single networked way: its hits are the host's.)
                            editor_state.player_weapon.use_movesets = !editor_state.online_game.client();
                            const bool drawn = mp.arm_player(mw, mpe, editor_state.player_weapon.use_movesets
                                                                          ? editor_state.player_weapon.hud().weapon_id : std::string());
                            mp.update_lock(mw, drawn && focus && acts.pressed("lock_on"), ct->GetWorldPosition(),
                                           ct->GetWorldRotation() * glm::vec3(0.0f, 0.0f, -1.0f));
                            const auto& mst = pm.GetPlayerMovementState();
                            const schizo::ecs::MeleeInput pin = mp.player_input(focus && drawn ? &acts : nullptr, pm.GetMoveIntent(), mst.sprinting, !mst.grounded);
                            mp.step(mw, &ecs_bridge.events(), static_cast<float>(delta_time), pin,
                                    [&](schizo::ecs::Entity e) { return editor_state.npc_agents.melee_input(e); });
                            if (drawn) {
                                const float turn = mp.turn_of(mw, mpe, mpl->GetTransform()->GetForward(), static_cast<float>(delta_time), pm.OrbitActive());
                                if (std::fabs(turn) > 1e-5f) mpl->GetTransform()->Rotate(glm::vec3(0.0f, 1.0f, 0.0f), turn);
                            }
                            static const bool log_melee = std::getenv("GWS_TEST_PLAY") != nullptr;
                            // Automated runs: the player's blade and camera, twice a second.
                            if (static int melee_frames = 0; log_melee && ++melee_frames % 30 == 0) {
                                const auto* mf = mw.valid(mpe) ? mw.try_get<schizo::ecs::MeleeFighter>(mpe) : nullptr;
                                const glm::vec3 pp = mpl->GetTransform()->GetWorldPosition(), cp = ct->GetWorldPosition();
                                const glm::vec3 pf = mpl->GetTransform()->GetForward(), cf = ct->GetWorldRotation() * glm::vec3(0.0f, 0.0f, -1.0f);
                                spdlog::info("[test] melee: player at ({:.1f}, {:.1f}, {:.1f}) facing ({:.2f}, {:.2f}), camera {:.1f} m off looking ({:.2f}, {:.2f}, {:.2f}); "
                                             "drawn {} orbit {} locked {} move {} act {} clip '{}' t {:.2f} stamina {:.0f} health {:.0f}",
                                             pp.x, pp.y, pp.z, pf.x, pf.z, glm::length(cp - pp), cf.x, cf.y, cf.z, drawn, pm.OrbitActive(),
                                             mp.lock_target() != schizo::ecs::null_entity ? static_cast<int>(static_cast<uint32_t>(mp.lock_target())) : -1,
                                             mp.player_in_move(mw), mf ? static_cast<int>(mf->act) : -1, mf ? mf->clip : std::string("-"), mf ? mf->t : 0.0f,
                                             [&] { const auto* a = mw.try_get<schizo::ecs::AttributeSet>(mpe); return a ? a->get("Stamina", -1.0f) : -1.0f; }(),
                                             [&] { const auto* a = mw.try_get<schizo::ecs::AttributeSet>(mpe); return a ? a->get("Health", -1.0f) : -1.0f; }());
                            }
                            for (const auto& h : mp.take_feedback()) {
                                using K = schizo::ecs::MeleeHitInfo::Kind;
                                static const char* kind_names[] = {"hit", "riposte", "blocked", "guard broken", "parried", "dodged"};
                                if (log_melee)
                                    spdlog::info("[test] melee: {} -> {}: {} ({:.0f} damage, poise {:.0f}) at ({:.2f}, {:.2f}, {:.2f})",
                                                 static_cast<uint32_t>(h.attacker), static_cast<uint32_t>(h.target), kind_names[static_cast<int>(h.kind)],
                                                 h.dealt, h.poise, h.at.x, h.at.y, h.at.z);
                                if (h.kind == K::Dodged) continue;
                                const auto* at_t = mw.valid(h.attacker) ? mw.try_get<schizo::ecs::Transform>(h.attacker) : nullptr;
                                const auto* tg_t = mw.valid(h.target) ? mw.try_get<schizo::ecs::Transform>(h.target) : nullptr;
                                glm::vec3 dir = at_t && tg_t ? tg_t->position - at_t->position : glm::vec3(0.0f, 0.0f, 1.0f);
                                dir.y = 0.0f;
                                dir = (glm::length(dir) > 1e-4f ? glm::normalize(dir) : glm::vec3(0.0f, 0.0f, 1.0f)) + glm::vec3(0.0f, 0.35f, 0.0f);
                                const char* fx = h.kind == K::Riposte ? "riposte" : h.kind == K::Parried ? "parry"
                                               : (h.kind == K::Blocked || h.kind == K::GuardBroken) ? "block" : "hit";
                                editor_state.play_effects.melee(fx, mp.weapon_of(mw, h.attacker), h.at, h.kind == K::Parried ? -dir : dir);
                                if (h.attacker == mpe || h.target == mpe) {
                                    const float shake = h.kind == K::Riposte ? 0.6f : h.kind == K::GuardBroken ? 0.45f : h.kind == K::Parried ? 0.35f
                                                      : h.kind == K::Blocked ? 0.15f : (h.poise >= 40.0f ? 0.4f : 0.25f);
                                    schizo::editor::add_camera_shake(h.target == mpe ? shake * 1.2f : shake);
                                }
                                if (h.target == mpe && at_t && h.kind != K::Parried) editor_state.hud_hits.push_back({at_t->position, 0.0f});
                            }
                        }
                        // The player's movement bonuses (MoveSpeed, ExtraJumps: passives, buffs).
                        if (auto* mpl = pm.GetPlayerEntity()) {
                            const uint32_t mid = ecs_bridge.ecs_entity_id(mpl->GetTransform());
                            const auto* ma = mid != schizo::editor::kNoEcsEntity
                                                 ? ecs_bridge.world().try_get<schizo::ecs::AttributeSet>(static_cast<schizo::ecs::Entity>(mid)) : nullptr;
                            pm.SetMoveBonus(schizo::ecs::bonus_stat(ma, "MoveSpeed"),
                                            static_cast<int>(std::lround(schizo::ecs::bonus_stat(ma, "ExtraJumps"))), schizo::ecs::bonus_stat(ma, "WalkSpeed"));
                        }
                        // Gunfire carries: creatures within their hearing come to look.
                        if (editor_state.player_weapon.hud().fired)
                            if (auto* pl = pm.GetPlayerEntity()) editor_state.npc_agents.notify_noise(pl->GetTransform()->GetWorldPosition());
                    }
                    // Abilities in flight (a firebolt, a spit, a grenade): move them,
                    // take effect where they land, and show their trails and hits.
                    {
                        auto& gw = ecs_bridge.world();
                        const schizo::ecs::WorldRayFn shot_world = schizo::editor::physics_world_ray(pm.GetPhysicsWorld());
                        std::vector<schizo::ecs::AbilityImpact> impacts;
                        std::vector<schizo::ecs::AbilityFlight> flights;
                        schizo::ecs::tick_ability_shots(gw, delta_time, &shot_world, &ecs_bridge.events(), &impacts, &flights,
                            [&](schizo::ecs::Entity e) { return schizo::editor::ability_object_ray(e, ecs_bridge, pm); });
                        const auto ability_scene = editor_state.editor_scene->GetScene();
                        if (!editor_state.online_game.client() && schizo::editor::tick_ability_objects(ability_scene, ecs_bridge, pm, delta_time)
                            && editor_state.scene_navmesh.empty())
                            editor_state.nav_stats = schizo::editor::bake_navmesh_from_scene(ability_scene, editor_state.scene_navmesh);
                        for (const auto& fl : flights)
                            if (const auto* d = schizo::ecs::find_ability_def(fl.id))
                                editor_state.play_effects.ability_flight(*d, fl.from, fl.to, delta_time);
                        auto* pl = pm.GetPlayerEntity();
                        const uint32_t pid = pl ? ecs_bridge.ecs_entity_id(pl->GetTransform()) : schizo::editor::kNoEcsEntity;
                        for (const auto& im : impacts) {
                            if (const auto* d = schizo::ecs::find_ability_def(im.id)) {
                                editor_state.play_effects.ability_impact(*d, im);
                                // A blast: whoever it leaves standing within its reach goes down.
                                if (d->knockdown > 0.0f)
                                    editor_state.blasts.push_back({im.point, d->knockdown, 1.0f, static_cast<uint64_t>(frame_count)});
                            }
                            if (std::getenv("GWS_TEST_PLAY"))
                                spdlog::info("[test] abilities: {} landed at ({:.1f}, {:.1f}, {:.1f}){}, reached {}; effect particles {}", im.id,
                                             im.point.x, im.point.y, im.point.z, im.on_actor ? " on someone" : "", im.targets,
                                             editor_state.play_effects.alive());
                            // A creature's spit that reached the player: where it came from, for the HUD.
                            if (im.targets > 0 && pid != schizo::editor::kNoEcsEntity &&
                                im.caster != static_cast<schizo::ecs::Entity>(pid) && gw.valid(im.caster))
                                if (const auto* ct2 = gw.try_get<schizo::ecs::Transform>(im.caster))
                                    editor_state.hud_hits.push_back({ct2->position, 0.0f});
                        }
                    }
                    // Statuses on characters (their look), the zones abilities left, and
                    // what statuses and perks set off since the last frame (0.8.68).
                    {
                        auto& gw = ecs_bridge.world();
                        gw.each<schizo::ecs::Statuses>([&](schizo::ecs::Entity e, schizo::ecs::Statuses& st) {
                            for (const auto& s : st.list)
                                if (s.stacks > 0)
                                    if (const auto* d = schizo::ecs::find_status_def(s.id); d && !d->vfx.empty())
                                        editor_state.play_effects.status_on(d->vfx, schizo::ecs::status_point(gw, e), delta_time);
                        });
                        static float zone_clock = 0.0f;
                        zone_clock += delta_time;
                        const bool zone_pulse = zone_clock >= 0.6f;
                        if (zone_pulse) zone_clock = 0.0f;
                        gw.each<schizo::ecs::AbilityZones>([&](schizo::ecs::Entity, schizo::ecs::AbilityZones& z) {
                            for (const auto& zn : z.zones)
                                if (const auto* d = schizo::ecs::find_ability_def(zn.id)) editor_state.play_effects.zone(*d, zn.pos, delta_time, zone_pulse);
                        });
                        auto& vis = schizo::ecs::action_visuals(gw);
                        for (const auto& b : vis.bursts)
                            if (const auto* d = schizo::ecs::find_ability_def(b.ability)) editor_state.play_effects.burst(*d, b.at);
                        for (const auto& c : vis.chains) editor_state.play_effects.chain(c.type, c.from, c.to);
                        if (std::getenv("GWS_TEST_PLAY") && (!vis.bursts.empty() || !vis.chains.empty()))
                            spdlog::info("[test] statuses: {} burst(s), {} chain(s) shown", vis.bursts.size(), vis.chains.size());
                        vis = schizo::ecs::ActionVisuals{};   // shown once
                        // Explosions (0.8.70): what has a body thrown (or pulled), people near
                        // the centre knocked down, the player thrown unless it set it off, the
                        // camera shaken by how near it is, a script's blast shown.
                        {
                            auto& xs = schizo::ecs::explosions(gw).list;
                            auto* xpm = editor_state.scene_playback_manager.get();
                            auto* xcam = xpm ? xpm->GetPlaybackCamera() : nullptr;
                            auto* xpl = xpm ? xpm->GetPlayerEntity() : nullptr;
                            const uint32_t xpid = xpl ? ecs_bridge.ecs_entity_id(xpl->GetTransform()) : schizo::editor::kNoEcsEntity;
                            for (const auto& x : xs) {
                                const int moved = xpm ? xpm->PushBodies(x.at, x.radius, x.force) : 0;
                                bool thrown = false;
                                if (x.force > 0.0f) {
                                    const float knock = x.radius * std::clamp(x.force / 20.0f, 0.0f, 1.0f);
                                    if (knock > 0.5f)
                                        editor_state.blasts.push_back({x.at, knock, std::clamp(x.force / 12.0f, 0.5f, 2.0f), static_cast<uint64_t>(frame_count)});
                                    if (xpl && xpid != schizo::editor::kNoEcsEntity && x.by != static_cast<schizo::ecs::Entity>(xpid)) {
                                        const glm::vec3 off = xpl->GetTransform()->GetWorldPosition() - x.at;
                                        const float d = glm::length(off);
                                        if (d < x.radius) {
                                            const glm::vec3 dir = glm::normalize((d > 1e-3f ? off / d : glm::vec3(0.0f)) + glm::vec3(0.0f, 0.6f, 0.0f));
                                            xpm->LaunchPlayer(xpm->GetPlayerMovementState().velocity + dir * (x.force * 0.7f * (1.0f - d / x.radius)));
                                            thrown = true;
                                        }
                                    }
                                }
                                if (x.shake > 0.0f && xcam) {
                                    const float d = glm::length(xcam->GetTransform()->GetWorldPosition() - x.at);
                                    const float felt = x.radius * 4.0f + 10.0f;   // full within it, nothing past this
                                    schizo::editor::add_camera_shake(x.shake * (1.0f - std::clamp((d - x.radius) / (felt - x.radius), 0.0f, 1.0f)));
                                }
                                if (!x.effect.empty())
                                    if (const auto* xfx = schizo::vfx::find_effect_of({x.effect, "explosion"})) {
                                        schizo::vfx::EffectSpawn xs_at;
                                        xs_at.pos = x.at;
                                        xs_at.dir = xs_at.normal = glm::vec3(0.0f, 1.0f, 0.0f);
                                        xs_at.scale = std::max(0.3f, x.radius / 3.0f);
                                        editor_state.play_effects.particles().burst(*xfx, xs_at);
                                    }
                                if (std::getenv("GWS_TEST_PLAY"))
                                    spdlog::info("[test] explosion at ({:.1f}, {:.1f}, {:.1f}) radius {:.1f} force {:.1f}: {} bodies thrown{}, shake now {:.2f}",
                                                 x.at.x, x.at.y, x.at.z, x.radius, x.force, moved, thrown ? ", the player thrown" : "",
                                                 schizo::editor::play_camera_shake());
                            }
                            xs.clear();
                            float& shake = schizo::editor::play_camera_shake();
                            shake = std::max(0.0f, shake - delta_time * 1.4f);
                        }
                        // Test runs: the statuses alive by id (once a second) and the
                        // player's bar and perks when they change.
                        static const bool test_log = std::getenv("GWS_TEST_PLAY") != nullptr;
                        if (test_log) {
                            static float since = 0.0f;
                            since += delta_time;
                            if (since >= 1.0f) {
                                since = 0.0f;
                                std::map<std::string, std::pair<int, int>> alive;   // id -> (bearers, stacks)
                                gw.each<schizo::ecs::Statuses>([&](schizo::ecs::Entity, schizo::ecs::Statuses& st) {
                                    for (const auto& s : st.list)
                                        if (s.stacks > 0) { ++alive[s.id].first; alive[s.id].second += s.stacks; }
                                });
                                std::string line;
                                for (const auto& [id, n] : alive)
                                    line += (line.empty() ? "" : ", ") + id + " on " + std::to_string(n.first) + " (" + std::to_string(n.second) + " stacks)";
                                if (!line.empty()) spdlog::info("[test] statuses alive: {}", line);
                            }
                            if (auto* tp = pm.GetPlayerEntity()) {
                                const uint32_t tid = ecs_bridge.ecs_entity_id(tp->GetTransform());
                                const auto te = static_cast<schizo::ecs::Entity>(tid);
                                if (tid != schizo::editor::kNoEcsEntity && gw.valid(te)) {
                                    std::string sig;
                                    if (const auto* bar = gw.try_get<schizo::ecs::AbilityBar>(te))
                                        for (const auto& id : bar->slots) sig += (sig.empty() ? "bar [" : ", ") + (id.empty() ? std::string("-") : id);
                                    sig += "]  perks [";
                                    if (const auto* pk = gw.try_get<schizo::ecs::Perks>(te))
                                        for (size_t i = 0; i < pk->ids.size(); ++i) sig += (i ? ", " : "") + pk->ids[i];
                                    sig += "]";
                                    static std::string last;
                                    if (sig != last) { last = sig; spdlog::info("[test] powers: {}", sig); }
                                }
                            }
                        }
                    }
                    editor_state.shot_effects.update(delta_time);
                    // Particles with `collide` meet the level: the static world, ray by ray.
                    if (auto* fx_world = pm.GetPhysicsWorld()) {
                        editor_state.play_effects.particles().set_scene(
                            [fx_world](const glm::vec3& a, const glm::vec3& b, glm::vec3& hit, glm::vec3& n) {
                                const glm::vec3 d = b - a;
                                const float len = glm::length(d);
                                if (len < 1e-5f) return false;
                                const auto r = fx_world->raycast_static(a, d / len, len);
                                if (!r.hit) return false;
                                hit = r.position;
                                n = r.normal;
                                return true;
                            });
                    } else {
                        editor_state.play_effects.particles().set_scene(nullptr);
                    }
                    editor_state.play_effects.update(delta_time);
                    // Characters in water: rings where they wade, a splash going in.
                    if (pm.HasWater()) {
                        struct Wader { glm::vec3 last{0.0f}; float since = 0.0f; bool in = false; float vy = 0.0f; };
                        static std::unordered_map<uint32_t, Wader> waders;
                        auto wade = [&](uint32_t id, const glm::vec3& centre, float half_height) {
                            Wader& w = waders[id];
                            const glm::vec3 feet = centre - glm::vec3(0.0f, half_height, 0.0f);
                            const float lvl = pm.WaterLevelAt(feet);
                            const bool in = lvl > feet.y + 0.03f && lvl < centre.y + half_height + 0.3f;
                            const float moved = glm::length(glm::vec2(centre.x - w.last.x, centre.z - w.last.z));
                            const float vy = delta_time > 0.0f ? (centre.y - w.last.y) / delta_time : 0.0f;
                            w.since += delta_time;
                            if (in && !w.in && vy < -2.5f) editor_state.play_effects.splash(glm::vec3(feet.x, lvl, feet.z), 1.0f);
                            else if (in && (moved > 0.9f || (w.since > 0.45f && moved > 0.15f)))
                                editor_state.play_effects.on_ripple
                                    ? editor_state.play_effects.on_ripple(glm::vec3(centre.x, lvl, centre.z), std::clamp(moved * 0.6f, 0.25f, 0.7f))
                                    : void();
                            if (!in || moved > 0.9f || (w.since > 0.45f && moved > 0.15f)) { w.last = centre; w.since = 0.0f; }
                            w.in = in;
                            w.vy = vy;
                        };
                        if (auto* wpl = pm.GetPlayerEntity()) wade(wpl->GetId(), wpl->GetTransform()->GetWorldPosition(), 0.95f);
                        if (auto wsc = editor_state.editor_scene->GetScene())
                            for (const auto& we : wsc->GetEntities())
                                if (we && we->IsActiveInHierarchy())
                                    if (const auto* na = std::as_const(*we).GetNpcAgentComponent(); na && na->enabled)
                                        wade(we->GetId(), we->GetTransform()->GetWorldPosition(), 0.9f);
                    }
                    // Foliage pushers (0.9.13): characters bend the grass they walk through,
                    // and scripts' pushes (blasts, landings) fade out over their seconds.
                    {
                        auto& pw = schizo::editor::play_wind();
                        pw.update(delta_time);
                        std::vector<glm::vec4>& fp = foliage_pushers;
                        fp.clear();
                        glm::vec3 ref(0.0f);
                        if (auto* fpl = pm.GetPlayerEntity()) {
                            ref = fpl->GetTransform()->GetWorldPosition();
                            fp.emplace_back(ref - glm::vec3(0.0f, 0.95f, 0.0f), 0.8f);
                        }
                        for (const auto& p : pw.pushes)
                            fp.emplace_back(p.pos, p.radius * std::min(1.0f, p.left / std::max(1e-3f, p.total) * 2.0f));
                        if (auto fsc = editor_state.editor_scene->GetScene())
                            for (const auto& fe : fsc->GetEntities())
                                if (fe && fe->IsActiveInHierarchy())
                                    if (const auto* na = std::as_const(*fe).GetNpcAgentComponent(); na && na->enabled)
                                        fp.emplace_back(fe->GetTransform()->GetWorldPosition() - glm::vec3(0.0f, 0.9f, 0.0f), 0.7f);
                        // The nearest to the player first, when there are more than the shader takes.
                        if (fp.size() > 1)
                            std::sort(fp.begin() + 1, fp.end(), [&](const glm::vec4& a, const glm::vec4& b) {
                                return glm::distance(glm::vec3(a), ref) < glm::distance(glm::vec3(b), ref);
                            });
                    }
                    for (auto& h : editor_state.hud_hits) h.age += delta_time;
                    editor_state.hud_hits.erase(std::remove_if(editor_state.hud_hits.begin(), editor_state.hud_hits.end(),
                                                               [](const auto& h) { return h.age > 1.4f; }),
                                                editor_state.hud_hits.end());
                } else if (!pm.IsPlaying()) {
                    foliage_pushers.clear();
                    schizo::editor::play_wind().reset();
                    if (editor_state.shot_effects.count()) editor_state.shot_effects.clear();
                    if (editor_state.play_effects.alive()) editor_state.play_effects.clear();
                    editor_state.hud_hits.clear();
                }
            }

            g_cp.mark("pre_scripts");
            // Custom scripts (Stage 12): refresh the API context and drive every
            // ScriptComponent. Runs right after the physics/scene update (so
            // scripts see settled transforms) and before net replication (so a
            // host script's changes replicate the same frame).
            {
                GWS_PROFILE_ZONE("scripts");
                const bool script_play = editor_state.scene_playback_manager &&
                                         editor_state.scene_playback_manager->IsPlaying();
                if (!script_play) editor_state.script_play_time = 0.0;
                else if (!editor_state.scene_playback_manager->IsPaused())
                    editor_state.script_play_time += delta_time;   // script time stands still while paused

                auto& ctx    = editor_state.script_ctx;
                ctx.scene    = editor_state.editor_scene->GetScene();
                ctx.playback = editor_state.scene_playback_manager.get();
                ctx.window   = glfw_window;
                ctx.bridge   = editor_state.ecs_bridge;   // gameplay ECS (G0–G4) for scripts
                ctx.dt       = ctx.playback && ctx.playback->IsGamePaused() ? 0.f : delta_time;                // for continuous calls (e.g. drive)
                if ((!script_play || !editor_state.scene_playback_manager->IsPaused()) && !editor_state.online_game.client()) {
                    ctx.environment_darkness = 0.0f;
                    ctx.environment_whiteout = 0.0f;
                }
                ctx.spawn_effect = [&](const char* name, const float* p, const float* d, float scale, float reach) {
                    if (!std::isfinite(scale) || !std::isfinite(reach)) return false;
                    for (int i=0;i<3;++i) if (!std::isfinite(p[i]) || !std::isfinite(d[i])) return false;
                    const auto* effect = schizo::vfx::find_effect(name);
                    if (!effect) return false;
                    schizo::vfx::EffectSpawn at;
                    at.pos = glm::vec3(p[0],p[1],p[2]);
                    at.dir = glm::length(glm::vec3(d[0],d[1],d[2])) > 0.0001f ? glm::normalize(glm::vec3(d[0],d[1],d[2])) : glm::vec3(0,1,0);
                    at.normal = glm::vec3(0,1,0);
                    at.scale = std::clamp(scale, 0.01f, 30.0f);
                    at.reach = std::clamp(reach, 0.0f, 500.0f);
                    editor_state.play_effects.particles().burst(*effect, at);
                    editor_state.online_game.effect(name,at.pos,at.dir,scale,reach);
                    return true;
                };
                ctx.viewer_effect = [&](unsigned viewer,const char* name,const float* p,const float* d,float scale,float reach) {
                    auto* local=editor_state.scene_playback_manager->GetPlayerEntity();
                    glm::vec3 at(p[0],p[1],p[2]),dir(d[0],d[1],d[2]);
                    if (!local || local->GetId()!=viewer) {editor_state.online_game.viewer_effect(viewer,name,at,dir,scale,reach);return;}
                    if(auto* def=schizo::vfx::find_effect(name)) {
                        schizo::vfx::EffectSpawn fx;fx.pos=at;fx.dir=dir;fx.scale=scale;fx.reach=reach;
                        editor_state.play_effects.particles().burst(*def,fx);
                    }
                };
                ctx.set_bone_rotation = [&](uint32_t id, const std::string& bone, const float* r) {
                    editor_state.online_game.bone(id,bone,glm::vec3(r[0],r[1],r[2]));
                    auto* actor = skinned_actors.find(id);
                    return actor && std::isfinite(r[0]) && std::isfinite(r[1]) && std::isfinite(r[2]) &&
                           actor->set_bone_rotation(bone, glm::vec3(r[0],r[1],r[2]));
                };
                ctx.play_animation = [&](uint32_t id, const std::string& clip, bool loop, float speed, float blend, bool restart) {
                    auto e = editor_state.script_ctx.scene->GetEntityById(id);
                    auto* a = skinned_actors.find(id);
                    if (!e || !a || !std::isfinite(speed) || speed <= 0.0f || !std::isfinite(blend)) return false;
                    auto* smc = e->GetSkinnedMeshComponent();
                    const int index = a->find_clip(clip);
                    if (!smc || index < 0) return false;
                    editor_state.scene_playback_manager->KeepForStop(e);
                    smc->drive_from_motion = false;
                    smc->drive_from_gameplay = false;
                    smc->clip_index = index;
                    smc->playing = true;
                    if (a->has_graph()) a->set_graph(nullptr);   // a script plays it now (not its graph)
                    a->play(index, loop, std::max(0.0f, blend), speed, restart);
                    editor_state.online_game.animation(id,clip,loop,speed,blend,restart);
                    return true;
                };
                ctx.play_montage = [&](uint32_t id, const std::string& clip, const std::string& slot, float rate, float blend_in, float blend_out) {
                    auto* a = skinned_actors.find(id);
                    if (!a || !std::isfinite(rate) || !std::isfinite(blend_in) || !std::isfinite(blend_out)) return false;
                    const int index = a->find_clip(clip);
                    if (index < 0) return false;
                    a->play_montage(index, slot.empty() ? "upper" : slot, rate > 0.0f ? rate : 1.0f, std::max(0.0f, blend_in), std::max(0.0f, blend_out));
                    editor_state.online_game.montage(id, clip, slot.empty() ? "upper" : slot, rate > 0.0f ? rate : 1.0f, std::max(0.0f, blend_in), std::max(0.0f, blend_out));
                    return true;
                };
                ctx.stop_montage = [&](uint32_t id, const std::string& slot, float blend_out) {
                    auto* a = skinned_actors.find(id);
                    if (!a || !a->has_graph()) return false;
                    a->stop_montage(slot.empty() ? "upper" : slot, std::isfinite(blend_out) ? blend_out : -1.0f);
                    return true;
                };
                ctx.set_anim_param = [&](uint32_t id, const std::string& name, float value) {
                    auto* a = skinned_actors.find(id);
                    if (!a || !a->has_graph() || !std::isfinite(value)) return false;
                    const int p = a->graph().def().param(name);
                    if (p < 0) return false;
                    if (a->graph().def().params[static_cast<size_t>(p)].type == schizo::renderer::animgraph::ParamType::Trigger) {
                        if (value > 0.0f) a->graph().trigger(p);
                    } else {
                        a->graph().set(p, value);
                    }
                    editor_state.online_game.anim_param(id, name, value);
                    return true;
                };
                ctx.anim_state = [&](uint32_t id, int layer, std::string& out) {
                    auto* a = skinned_actors.find(id);
                    if (!a || !a->has_graph()) return -1;
                    out = a->graph().state_name(layer);
                    return a->graph().state(layer);
                };
                ctx.bone_point = [&](uint32_t id, const std::string& bone, const float* p, float* out) {
                    auto e = editor_state.script_ctx.scene->GetEntityById(id);
                    auto* a = skinned_actors.find(id);
                    if (!e || !a) return false;
                    const int index = a->find_bone(bone);
                    if (index < 0) return false;
                    a->set_model(e->GetTransform()->GetWorldMatrix());
                    const glm::vec3 w(a->bone_skin(index) * glm::vec4(p[0], p[1], p[2], 1.0f));
                    out[0] = w.x; out[1] = w.y; out[2] = w.z;
                    return std::isfinite(w.x) && std::isfinite(w.y) && std::isfinite(w.z);
                };
                ctx.bone_position = [&](uint32_t id, const std::string& bone, float* out) {
                    auto e = editor_state.script_ctx.scene->GetEntityById(id);
                    auto* a = skinned_actors.find(id);
                    if (!e || !a) return false;
                    const int index = a->find_bone(bone);
                    if (index < 0) return false;
                    a->set_model(e->GetTransform()->GetWorldMatrix());
                    const glm::vec3 p(a->bone_world(index)[3]);
                    out[0] = p.x; out[1] = p.y; out[2] = p.z;
                    return true;
                };
                ++ctx.frame;                              // one event-feed page per frame
                ctx.network_ui=[&](int action,const std::string& file,const std::string& id,const std::string& text){editor_state.online_game.ui_message(action,file,id,text);};
                ctx.network_gear=[&](unsigned actor,const std::string& cmd,int index,const std::string& arg){return editor_state.online_game.gear(actor,cmd,index,arg);};
                ctx.network_rating=[&](unsigned actor,const std::string& weapon,const std::string& label,int points,float seconds){
                    editor_state.online_game.weapon_rating(actor,weapon,label,points,seconds);
                };
                ctx.network_force=[&](uint32_t id,const float* v,int kind){return editor_state.online_game.force_player(id,v,kind);};
                ctx.network_xp=[&](uint32_t id,float amount){editor_state.online_game.share_xp(id,amount);};
                ctx.network_active=editor_state.online_game.active();
                // Cursor delta for scripts (independent of the play-mode
                // capture pipeline, which only tracks while captured).
                {
                    static double last_sx = 0.0, last_sy = 0.0;
                    static bool   primed  = false;
                    double sx = 0.0, sy = 0.0;
                    if (!ignore_real_mouse) glfwGetCursorPos(glfw_window, &sx, &sy);
                    ctx.mouse_dx = primed ? static_cast<float>(sx - last_sx) : 0.0f;
                    ctx.mouse_dy = primed ? static_cast<float>(sy - last_sy) : 0.0f;
                    last_sx = sx; last_sy = sy; primed = true;
                }
                editor_state.script_api.dt   = ctx.dt;
                editor_state.script_api.time = editor_state.script_play_time;
                // A paused game does not run its scripts. (Still called when
                // Play has ended, which is what releases them.)
                const bool script_paused = script_play &&
                                           editor_state.scene_playback_manager->IsPaused();
                if (!script_paused)
                    editor_state.script_system.update(ctx.scene, script_play && !editor_state.safe_start,
                                                      ctx.dt, editor_state.script_api);

                // A logic script stopped at a breakpoint stops the game with it
                // and lets go of the mouse; continuing the script continues the
                // game. Only a pause this code made is undone by it.
                if (auto* ldbg = schizo::editor::logic_debugger()) {
                    auto&      pm = *editor_state.scene_playback_manager;
                    const bool stopped = ldbg->paused();
                    if (stopped && !editor_state.logic_break_active) {
                        editor_state.logic_break_active = true;
                        editor_state.show_logic_script  = true;
                        if (script_play && !pm.IsPaused()) {
                            pm.SetPaused(true);
                            editor_state.logic_break_paused_play = true;
                        }
                        if (pm.IsCursorCaptured()) {
                            pm.SetCursorCaptured(false);
                            editor_state.play_cursor_released_by_escape = true;
                        }
                        editor_state.set_status("Stopped at a breakpoint in a logic script");
                    } else if (!stopped && editor_state.logic_break_active) {
                        editor_state.logic_break_active = false;
                        if (editor_state.logic_break_paused_play && pm.IsPlaying()) pm.SetPaused(false);
                        editor_state.logic_break_paused_play = false;
                    }
                }

                // Editor extensions run in EDIT mode, so their ctx is refreshed
                // every frame regardless of play state.
                auto& ectx    = editor_state.extension_ctx;
                ectx.scene    = ctx.scene;
                ectx.playback = ctx.playback;
                ectx.window   = ctx.window;
                ectx.bridge   = ctx.bridge;
                ectx.dt       = ctx.playback && ctx.playback->IsGamePaused() ? 0.f : delta_time;
                editor_state.extension_api.dt   = delta_time;
                editor_state.extension_api.time = editor_state.script_play_time;
                editor_state.extensions.poll(editor_state.commands,
                                             editor_state.extension_api, delta_time);
            }

            // Multiplayer: report this instance's player (entity id + position;
            // the play character if playing, else the camera) and pump the
            // session. The id lets replication skip the local player. Runs after
            // the play Update so the reported position is this frame's, and so
            // host-authoritative prop transforms overwrite the local sim.
            if (editor_state.net_session.active()) {
                glm::vec3 my_pos = editor_state.viewport_camera.GetPosition();
                uint32_t  my_id  = 0;
                float     my_yaw = 0.0f;
                if (editor_state.scene_playback_manager &&
                    editor_state.scene_playback_manager->IsPlaying()) {
                    if (auto* pl = editor_state.scene_playback_manager->GetPlayerEntity()) {
                        my_pos = pl->GetTransform()->GetWorldPosition();
                        my_id  = pl->GetId();
                        // The way the player faces (its +Z about +Y), for the others' view of it.
                        const glm::vec3 fz = pl->GetTransform()->GetWorldRotation() * glm::vec3(0.0f, 0.0f, 1.0f);
                        my_yaw = std::atan2(fz.x, fz.z);
                    }
                }
                editor_state.net_session.set_local_player(my_id, my_pos, my_yaw);
            }
            { GWS_PROFILE_ZONE("net_tick");
            editor_state.net_session.tick_frame(
                editor_state.editor_scene->GetScene(), delta_time);
            if(editor_state.scene_playback_manager)
                editor_state.online_game.update(delta_time,editor_state.editor_scene->GetScene(),editor_state.editor_scene->GetSceneFilepath(),*editor_state.scene_playback_manager,ecs_bridge,editor_state.net_session,editor_state.script_ctx,editor_state.play_effects);
            }

            // Host: ghost kinematic capsules for remote players, so clients
            // physically push dynamic props in the authoritative simulation
            // (results replicate back to everyone next snapshot).
            if ((editor_state.net_session.role() == schizo::editor::NetRole::Host || editor_state.online_game.active()) &&
                editor_state.scene_playback_manager &&
                editor_state.scene_playback_manager->IsPlaying()) {
                std::vector<glm::vec3> remote_players;
                editor_state.net_session.remote_player_positions(remote_players);
                editor_state.scene_playback_manager->SyncRemotePlayerBodies(
                    remote_players, delta_time);
            }

            // Game windows exist only for their session: once the host is gone
            // (was connected, now isn't), close instead of idling at a dead
            // "connecting..." screen — stale windows from a previous session
            // otherwise pile up next to the new one.
            if (game_window_mode && !standalone_game_mode) {
                static bool ever_connected = false;
                if (editor_state.net_session.status().connected) {
                    ever_connected = true;
                } else if (ever_connected) {
                    spdlog::info("[net] host disconnected — closing game window");
                    glfwSetWindowShouldClose(glfw_window, GLFW_TRUE);
                }
            }

            // ------------------------------------------------------------
            // Build ImGui frame (no GPU commands yet)
            // ------------------------------------------------------------
            PressTestKeys(editor_state, glfw_window, frame_count);
            { GWS_PROFILE_ZONE("imgui_begin"); imgui->begin_frame(); }

            if (stress_click) {
                // Park the cursor in the middle of the viewport image and press
                // the left button every 20th frame, holding it for one frame.
                ImGuiIO& sio = ImGui::GetIO();
                const ImVec2 c(editor_state.viewport_image_min.x + editor_state.viewport_panel_size.x * 0.5f,
                               editor_state.viewport_image_min.y + editor_state.viewport_panel_size.y * 0.5f);
                if (editor_state.viewport_panel_size.x > 1.0f) {
                    sio.MousePos = c;
                    const bool down = (frame_count % 20) == 0;
                    sio.MouseDown[0] = down;
                }
            }

            // Runtime game-UI HUD (gws_ui) — drawn to ImGui's foreground list
            // so it overlays the viewport. No-op unless enabled in the panel.
            { GWS_PROFILE_ZONE("game_ui"); game_ui.update_and_render(delta_time); }

            // ------------------------------------------------------------
            // Game-window mode (--net-game, spawned multiplayer clients):
            // no menu bar, no dockspace, no panels — just the rendered game
            // stretched over the whole window (the offscreen scene render
            // runs every frame regardless of which panels are drawn).
            // ------------------------------------------------------------
            if (game_window_mode) {
                ImGuiIO& gio = ImGui::GetIO();
                // ShowViewport is skipped, so feed the camera aspect manually
                // (the projection reads viewport_panel_size each frame).
                editor_state.viewport_panel_size = { gio.DisplaySize.x, gio.DisplaySize.y };
                editor_state.viewport_panel_size_valid = true;
                if (editor_state.viewport_texture_id != VK_NULL_HANDLE)
                    ImGui::GetBackgroundDrawList()->AddImage(
                        (ImTextureID)(void*)editor_state.viewport_texture_id,
                        ImVec2(0.0f, 0.0f), gio.DisplaySize);
                // The game's whole HUD, as the editor's Viewport draws it in Play
                // (an exported game showed only its UI documents: no prompt
                // for what E picks up, no crosshair, no "Game saved").
                if (auto* gpm = editor_state.scene_playback_manager.get()) {
                    const bool gwait = editor_state.play_cursor_released_by_escape && !gpm->IsCursorCaptured();
                    DrawPlayHud(editor_state, ImGui::GetBackgroundDrawList(), ImVec2(0.0f, 0.0f), gio.DisplaySize,
                                schizo::editor::play_ui().modal() && !gpm->IsCursorCaptured(), gwait);
                }
                // Multiplayer session HUD. A standalone export stays clean and
                // only shows help after Escape releases its input focus.
                if (!standalone_game_mode) {
                    const auto& nst = editor_state.net_session.status();
                    ImGui::SetNextWindowPos(ImVec2(8.0f, 8.0f), ImGuiCond_Always);
                    ImGui::SetNextWindowBgAlpha(0.45f);
                    ImGui::Begin("##net_hud", nullptr,
                                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs);
                    ImGui::Text("MULTIPLAYER  %s  |  players: %zu  |  ESC releases mouse",
                                nst.connected ? "connected" : "connecting...",
                                nst.avatars + 1);
                    if (editor_state.play_cursor_released_by_escape)
                        ImGui::TextUnformatted("Click anywhere to resume input");
                    ImGui::End();
                } else if (editor_state.game_pause_open) {
                    // The engine's pause menu for a game that has none of its own.
                    const float k = std::clamp(gio.DisplaySize.y / 1080.0f, 0.8f, 2.0f);
                    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0.0f, 0.0f), gio.DisplaySize, IM_COL32(0, 0, 0, 140));
                    ImGui::SetNextWindowPos(ImVec2(gio.DisplaySize.x * 0.5f, gio.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
                    ImGui::SetNextWindowBgAlpha(0.92f);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28.0f * k, 22.0f * k));
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f * k, 12.0f * k));
                    ImGui::Begin("##game_pause", nullptr,
                                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
                    ImGui::SetWindowFontScale(1.5f * k);
                    ImGui::TextUnformatted("Paused");
                    ImGui::SetWindowFontScale(1.2f * k);
                    const ImVec2 bs(260.0f * k, 0.0f);
                    if (ImGui::Button("Resume", bs)) editor_state.game_pause_open = false;
                    if (ImGui::Button("Quit game", bs)) glfwSetWindowShouldClose(glfw_window, GLFW_TRUE);
                    ImGui::SetWindowFontScale(1.0f);
                    ImGui::End();
                    ImGui::PopStyleVar(2);
                } else if (editor_state.play_cursor_released_by_escape) {
                    const char* hint = "Click to resume input";
                    const ImVec2 text_size = ImGui::CalcTextSize(hint);
                    const ImVec2 center(gio.DisplaySize.x * 0.5f, gio.DisplaySize.y * 0.5f);
                    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
                    ImGui::SetNextWindowBgAlpha(0.82f);
                    ImGui::Begin("##game_input_hint", nullptr,
                                 ImGuiWindowFlags_NoDecoration |
                                 ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoInputs);
                    ImGui::Dummy(ImVec2(text_size.x, 0.0f));
                    ImGui::TextUnformatted(hint);
                    ImGui::End();
                }
            } else if (editor_state.in_launcher) {
                // --------------------------------------------------------
                // Project launcher — shown before any project is open. It
                // draws over the whole window; the editor menu/dockspace/
                // panels are skipped until a project is chosen or created.
                // --------------------------------------------------------
                schizo::project::ProjectManifest chosen;
                bool launcher_quit = false;
                if (schizo::project::draw_launcher(projects_registry, chosen, startup_safe, launcher_quit))
                    OpenProjectOrAsk(editor_state, chosen, std::exchange(startup_safe, false));   // for this time only
                AskAboutProject(editor_state);
                if (launcher_quit)
                    glfwSetWindowShouldClose(glfw_window, GLFW_TRUE);
            } else {
            // Keep the OS title useful in the taskbar/window switcher as well as
            // inside the editor. Update only when it changes to avoid needless
            // platform calls on every rendered frame.
            {
                std::string scene_name = "Untitled";
                if (editor_state.editor_scene) {
                    const std::string& scene_path = editor_state.editor_scene->GetSceneFilepath();
                    if (!scene_path.empty())
                        scene_name = std::filesystem::path(scene_path).filename().string();
                    if (editor_state.editor_scene->HasUnsavedChanges()) scene_name += " *";
                }
                const std::string project_name = editor_state.project_loaded
                    ? editor_state.project.name : std::string("No project");
                const std::string window_title = project_name + " / " + scene_name +
                                                 " - World Shaper";
                static std::string previous_window_title;
                if (window_title != previous_window_title) {
                    glfwSetWindowTitle(glfw_window, window_title.c_str());
                    previous_window_title = window_title;
                }
            }
            // ------------------------------------------------------------
            // Unity-style docked workspace. The main menu bar is emitted
            // first so it reserves the top strip (reducing the viewport work
            // area); the dockspace then fills the rest of the window. Every
            // panel docks into this one space and tiles it — no free-floating
            // overlap. The dockspace is LOCKED (NoUndocking | NoDockingSplit)
            // so the user can only resize splitters or close panels; closing
            // a panel makes its neighbours expand to refill the window.
            // ------------------------------------------------------------
            if (!editor_state.game_fullscreen) { GWS_PROFILE_ZONE("ui_menubar"); ShowMainMenuBar(editor_state, glfw_window); }
            // The view distance of the Camera menu and the minutes of File > Autosave, kept once
            // the mouse is let go.
            if (const float reach = editor_state.viewport_camera.GetViewDistance(); !ImGui::IsAnyItemActive() &&
                (reach != render_settings.editor_view_distance || schizo::editor::autosave().minutes != render_settings.autosave_minutes)) {
                render_settings.editor_view_distance = reach;
                render_settings.autosave_minutes     = schizo::editor::autosave().minutes;
                schizo::editor::save_render_settings(render_settings);
            }
            ViewportToolKeys(editor_state);
            {
                GWS_PROFILE_ZONE("ui_dockspace");
                ImGuiID dockspace_id = ImGui::GetID("EditorDockSpace");
                // Build the default layout on first run (no saved dock data in
                // editor.ini yet) or when the user picks Window > Reset Layout.
                // Checked BEFORE submitting the dockspace, because submitting
                // creates an (empty) node and would defeat the null check.
                if (editor_state.request_reset_layout ||
                    ImGui::DockBuilderGetNode(dockspace_id) == nullptr) {
                    BuildEditorDockLayout(dockspace_id,
                                          ImGui::GetMainViewport()->WorkSize);
                    editor_state.request_reset_layout = false;
                    // Persist the rebuilt layout NOW, then stamp the version, so
                    // the two are committed together — a crash before this point
                    // re-triggers the migration instead of leaving the version
                    // bumped but the new panels unsaved (floating) next launch.
                    if (ImGui::GetIO().IniFilename != nullptr) {   // null: a --frames run
                        ImGui::SaveIniSettingsToDisk(ImGui::GetIO().IniFilename);
                        std::ofstream("editor_layout.version") << kEditorDockLayoutVersion;
                    }
                }
                ImGui::DockSpaceOverViewport(
                    dockspace_id, ImGui::GetMainViewport(),
                    ImGuiDockNodeFlags_NoUndocking | ImGuiDockNodeFlags_NoDockingSplit);
            }

            // Files dropped on the window (DropCallback): into assets/models.
            schizo::editor::copy_dropped_files(editor_state.dropped_files, editor_state.tasks, [&editor_state] {
                if (editor_state.asset_browser) editor_state.asset_browser->RefreshAssets();
            });

            // (ShowMainMenuBar is emitted above, before the dockspace.)
            { GWS_PROFILE_ZONE("ui_dialogs");
            ShowNotSaved(editor_state, glfw_window);
            ShowRenameDialog(editor_state);
            ShowPlayChangesDialog(editor_state);
            ShowTaskPanel(editor_state);
            ShowSceneReloadPrompt(editor_state);
            if (editor_state.show_demo_window)
                ImGui::ShowDemoWindow(&editor_state.show_demo_window); }
            // Per-panel zones. Without these the editor's own UI is a blind
            // spot in its profiler: a panel that costs 30 ms shows up only as
            // frame time nobody can attribute, which is exactly the position
            // "it lags when I click an object" left us in.
            // GWS_TEST_HIDE_VIEWPORT=N (automation): the Viewport panel is closed
            // for frames [0, N) and reopened at N, which drives F8's skip path
            // and the first rendered frame after it.
            static const long test_hide_vp = [] {
                const char* v = std::getenv("GWS_TEST_HIDE_VIEWPORT");
                return v ? std::strtol(v, nullptr, 10) : 0L;
            }();
            if (test_hide_vp > 0 && frame_count <= test_hide_vp)
                editor_state.show_viewport = frame_count >= test_hide_vp;
            { GWS_PROFILE_ZONE("ui_viewport");    ShowViewport(editor_state); }
            { GWS_PROFILE_ZONE("ui_hierarchy");   ShowSceneHierarchy(editor_state); }
            { GWS_PROFILE_ZONE("ui_inspector");   ShowInspector(editor_state);
              EndEditFrame(editor_state); }
            { GWS_PROFILE_ZONE("ui_assetbrowser"); ShowAssetBrowser(editor_state); }
            { GWS_PROFILE_ZONE("ui_playback");    ShowPlaybackControls(editor_state); }
            if (editor_state.show_audio_mixer) {
                GWS_PROFILE_ZONE("ui_audiomixer");
                schizo::editor::ShowAudioMixer(&editor_state.show_audio_mixer, audio);
            }
            if (editor_state.show_extensions) {
                GWS_PROFILE_ZONE("ui_extensions");
                schizo::editor::ShowExtensionsPanel(&editor_state.show_extensions,
                                                    editor_state.extensions,
                                                    editor_state.commands,
                                                    editor_state.extension_api);
            }
            { GWS_PROFILE_ZONE("ui_performance"); ShowPerformanceOverlay(editor_state); }
            if (static bool test_open = std::getenv("GWS_TEST_TRACKING") != nullptr; test_open) {
                editor_state.show_tracking = true;   // automation: the Tracking window open
                test_open = false;
            }
            if (editor_state.show_tracking) {
                GWS_PROFILE_ZONE("ui_tracking");
                static const std::string captures_dir = [] {
                    std::string d = gws::platform::user_dir(gws::platform::UserDir::Diagnostics).string();
                    return (d.empty() ? std::string("diagnostics") : d) + "/traces";
                }();
                schizo::editor::ShowTrackingWindow(&editor_state.show_tracking, captures_dir);
            }
            if (editor_state.show_shaders) ShowShadersWindow(editor_state);
            // Every frame, open or not: flips waiting for their before picture go through here.
            schizo::editor::live_panel().test_step(frame_count, &editor_state.show_live);
            schizo::editor::live_panel().draw(&editor_state.show_live, static_cast<float>(g_frame_work_ms),
                                              engine::vulkan::GPUProfiler::instance().get_total_gpu_time_ms());
            if (editor_state.show_vfx_stack) {
                GWS_PROFILE_ZONE("ui_vfxstack");
                editor_state.vfx_stack.draw(&editor_state.show_vfx_stack);
            }

            // Transient status toast (mesh apply/import result, etc.), top-center.
            if (!editor_state.status_message.empty()) {
                const double age = ImGui::GetTime() - editor_state.status_message_time;
                if (age > 5.0) {
                    editor_state.status_message.clear();
                } else {
                    const float alpha = age < 4.0 ? 1.0f : static_cast<float>(1.0 - (age - 4.0));
                    const ImGuiViewport* vp = ImGui::GetMainViewport();
                    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f,
                                                   vp->WorkPos.y + 42.0f),
                                            ImGuiCond_Always, ImVec2(0.5f, 0.0f));
                    ImGui::SetNextWindowBgAlpha(0.85f * alpha);
                    const ImGuiWindowFlags f = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                               ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
                    if (ImGui::Begin("##status_toast", nullptr, f)) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, alpha));
                        ImGui::TextUnformatted(editor_state.status_message.c_str());
                        ImGui::PopStyleColor();
                    }
                    ImGui::End();
                }
            }

            // Feature-gated panels: only shown if the project enables the system.
            if (editor_state.feature_on(schizo::project::Feature::Networking)) {
                GWS_PROFILE_ZONE("ui_network");
                ShowNetworkPanel(editor_state);
            }
            // Project Settings — add/remove features on the open project. Saving
            // the manifest persists the change for next launch.
            if (editor_state.show_project_settings) {
                if (schizo::project::draw_feature_settings(editor_state.features,
                                                           &editor_state.show_project_settings)) {
                    editor_state.project.features = editor_state.features;
                    if (!editor_state.project.project_dir.empty()) {
                        const std::string mp =
                            (std::filesystem::path(editor_state.project.project_dir) /
                             schizo::project::kManifestFilename).string();
                        schizo::project::ProjectManifest::save(mp, editor_state.project);
                    }
                }
            }
            // "Output" — the editor's own log output mirrored into a panel.
            if (editor_state.show_output) {
                GWS_PROFILE_ZONE("ui_output");
                if (!editor_state.console)
                    editor_state.console =
                        std::make_unique<schizo::editor::ConsolePanel>();
                editor_state.console->Render(&editor_state.show_output);
            }
            // Embedded OS shell terminal — created on first show so the shell
            // isn't spawned until the panel is opened; kept alive across hides.
            if (editor_state.show_terminal) {
                GWS_PROFILE_ZONE("ui_terminal");
                if (!editor_state.terminal)
                    editor_state.terminal =
                        std::make_unique<schizo::editor::TerminalPanel>();
                editor_state.terminal->Render(&editor_state.show_terminal);
            }
            if (editor_state.asset_import_dialog &&
                editor_state.asset_import_dialog->IsOpen())
                editor_state.asset_import_dialog->RenderDialog();

            { GWS_PROFILE_ZONE("ui_documents_dirty"); CompareDocuments(editor_state); }

            // Animation state machine (4.6). GWS_TEST_ANIMGRAPH=<file.animgraph>: open
            // it at start, its first blend state selected -- for a screenshot.
            if (static const char* test_graph = std::getenv("GWS_TEST_ANIMGRAPH"); test_graph) {
                static bool test_graph_done = false;
                if (!test_graph_done) {
                    test_graph_done = true;
                    if (schizo::editor::load_anim_graph(test_graph, editor_state.anim_graph)) {
                        editor_state.show_anim_graph = true;
                        for (const auto& st : editor_state.anim_graph.states())
                            if (st.kind == schizo::editor::AnimGraphStateKind::Blend2D) { editor_state.anim_canvas.select_node(st.id); break; }
                    }
                }
            }
            if (editor_state.show_anim_graph) {
                GWS_PROFILE_ZONE("ui_anim_graph");
                bool changed = false;
                schizo::editor::draw_anim_graph_panel(
                    editor_state.show_anim_graph, editor_state.anim_graph,
                    editor_state.anim_canvas, changed, &editor_state.anim_graph_doc);
            }

            // Items and weapons (.items files as a form).
            {
                // GWS_TEST_ITEMS=<file.items>: open it in the Items editor at
                // start -- for a screenshot.
                static bool test_items_done = false;
                if (!test_items_done) {
                    test_items_done = true;
                    if (const char* ti = std::getenv("GWS_TEST_ITEMS")) {
                        if (schizo::editor::load_items_doc(ti, editor_state.items_panel.doc)) {
                            editor_state.items_doc.path = ti;
                            editor_state.items_doc.saved_text = schizo::ecs::items_doc_to_text(editor_state.items_panel.doc);
                            editor_state.show_items = true;
                            const char* sel = std::getenv("GWS_TEST_ITEMS_SELECT");
                            editor_state.items_panel.selected = sel ? std::atoi(sel) : 0;
                        }
                    }
                }
                if (editor_state.show_items)
                    schizo::editor::draw_items_panel(editor_state.show_items, editor_state.items_panel,
                                                     &editor_state.items_doc);
            }

            // Timeline (4.4).
            if (editor_state.show_timeline) {
                GWS_PROFILE_ZONE("ui_timeline");
                schizo::editor::draw_timeline_panel(
                    editor_state.show_timeline,
                    editor_state.sequence,
                    editor_state.timeline,
                    editor_state.editor_scene->GetScene(),
                    editor_state.selected_entity_id,
                    delta_time,
                    &editor_state.sequence_doc);
            }

            SaveRequestedDocuments(editor_state);

            // Level tools (4.7).
            if (editor_state.show_level_tools) {
                GWS_PROFILE_ZONE("ui_level_tools");
                const auto sc = editor_state.editor_scene->GetScene();
                schizo::editor::draw_level_tools_panel(
                    editor_state.show_level_tools, sc, editor_state.selected_entity_id, editor_state.snap, editor_state.level_spline,
                    editor_state.ecs_bridge, [&](const std::string& what, const std::function<void()>& make, bool select) {
                        AddObjects(editor_state, sc, what, make, select);
                    });
            }

            // Material graph (4.1).
            if (editor_state.show_material_graph) {
                GWS_PROFILE_ZONE("ui_material_graph");
                schizo::editor::draw_material_graph_panel(
                    editor_state.show_material_graph,
                    editor_state.material_graph,
                    editor_state.material_canvas,
                    editor_state.material_glsl,
                    editor_state.material_graph_dirty,
                    editor_state.material_preview,
                    editor_state.material_compile_status,
                    &editor_state.material_graph_doc);

                // Compile only when the graph actually changed. The service
                // also hashes the source, so a dirty flag raised by a node
                // MOVE costs a hash rather than a process launch.
                if (editor_state.material_graph_dirty &&
                    !editor_state.material_glsl.empty()) {
                    editor_state.material_graph_dirty = false;
                    const auto res = editor_state.shader_compiler.compile_material(
                        editor_state.material_glsl);
                    if (res.ok) {
                        editor_state.material_compile_status =
                            "compiled: " + std::to_string(res.spirv.size() * 4) + " bytes of SPIR-V" +
                            (res.from_cache ? " (cached)" : "");
                        spdlog::info("[shadergraph] {}", editor_state.material_compile_status);

                        // Rebuild the pipeline. vkDeviceWaitIdle first: the old
                        // pipeline may still be referenced by frames in flight,
                        // and destroying one that is in use is undefined
                        // behaviour rather than an error. This happens on save,
                        // not per frame, so the stall costs nothing anyone
                        // notices.
                        if (g_buffer) {
                            vkDeviceWaitIdle(device.get_device());
                            if (editor_state.material_pipeline != VK_NULL_HANDLE) {
                                vkDestroyPipeline(device.get_device(),
                                                  editor_state.material_pipeline, nullptr);
                                editor_state.material_pipeline = VK_NULL_HANDLE;
                            }
                            editor_state.material_pipeline =
                                g_buffer->create_material_graph_pipeline(
                                    res.spirv.data(), res.spirv.size() * sizeof(uint32_t));
                            g_buffer->set_graph_pipeline(editor_state.material_pipeline);
                            if (editor_state.material_pipeline == VK_NULL_HANDLE)
                                editor_state.material_compile_status +=
                                    " — but the pipeline could not be built";
                        }
                    } else if (res.compiler_missing) {
                        editor_state.material_compile_status =
                            "no shader compiler available — the graph is editable but cannot be compiled";
                    } else {
                        editor_state.material_compile_status = res.error;
                        spdlog::warn("[shadergraph] compile failed: {}", res.error);
                    }
                }
            }

            // Command palette (4.2). Ctrl+P opens it. Drawn last among the
            // panels so it sits above them, and checked with the Ctrl modifier
            // rather than a raw key so it cannot fire while someone is typing
            // a name into a text field.
            if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_P, false))
                schizo::editor::open_command_palette(editor_state.show_command_palette);
            if (editor_state.show_command_palette) {
                schizo::editor::draw_command_palette(
                    editor_state.show_command_palette,
                    editor_state.commands,
                    editor_state.editor_scene->GetScene(),
                    [&editor_state](uint32_t id) { editor_state.selected_entity_id = id; });
            }

            // Post-processing controls — inline here because post_processing
            // lives in main()'s scope (the free Show* helpers only get
            // EditorState). Toggles + live sliders for every effect.
            if (post_processing && editor_state.show_post_processing) {
                GWS_PROFILE_ZONE("ui_post_processing");
                if (std::exchange(editor_state.focus_post_processing, false)) ImGui::SetNextWindowFocus();
                ImGui::Begin("Post-Processing", &editor_state.show_post_processing);  // docked window = child; End() must always run

                // ---- Quality (performance audit F3/F4/F6/F7) ----------------
                // First thing in the panel, because on weak hardware it is the
                // only control that matters. Before this, turning the expensive
                // passes off meant setting GWS_NO_FX -- an environment variable,
                // unreachable from a Hub-launched editor.
                {
                    using schizo::editor::QualityPreset;
                    using schizo::editor::quality_preset_name;

                    ImGui::TextUnformatted("Quality");
                    ImGui::SetNextItemWidth(160);
                    const QualityPreset cur = render_settings.preset;
                    if (ImGui::BeginCombo("Preset", quality_preset_name(cur))) {
                        for (QualityPreset p : {QualityPreset::Low, QualityPreset::Medium,
                                                QualityPreset::High, QualityPreset::Custom}) {
                            const bool sel = (p == cur);
                            if (ImGui::Selectable(quality_preset_name(p), sel) && p != cur) {
                                render_settings.apply_preset(p);
                                apply_render_settings(render_settings);
                                schizo::editor::save_render_settings(render_settings);
                                editor_state.set_status(
                                    std::string("Quality: ") + quality_preset_name(p) +
                                    " (render scale applies on restart)");
                            }
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip(
                            "Low disables SSAO, SSR, clouds and volumetric light. A pass that "
                            "does not run costs nothing; one at lower quality still pays its "
                            "full-screen bandwidth.");

                    ImGui::SetNextItemWidth(160);
                    float rs = render_settings.render_scale;
                    if (ImGui::SliderFloat("Render scale", &rs,
                                           schizo::editor::RenderSettings::kMinScale,
                                           schizo::editor::RenderSettings::kMaxScale, "%.2f")) {
                        render_settings.render_scale = rs;
                        render_settings.preset = render_settings.detect_preset();
                    }
                    // Saved on gesture end, not per frame: a slider held for two
                    // seconds would otherwise rewrite the file 120 times.
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        render_settings.sanitize();
                        schizo::editor::save_render_settings(render_settings);
                        editor_state.set_status("Render scale saved - restart to apply");
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("(restart)");
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip(
                            "Render targets are created at startup, so a new scale takes "
                            "effect on the next launch.");
                    // Caustics (0.9.3): the sun through glass and water, and off mirrors.
                    {
                        ImGui::SetNextItemWidth(160);
                        int q = render_settings.caustics;
                        const char* names[] = {"Off", "Low", "Medium", "High"};
                        if (ImGui::Combo("Caustics", &q, names, 4) && q != render_settings.caustics) {
                            render_settings.caustics = q;
                            render_settings.preset = render_settings.detect_preset();
                            apply_render_settings(render_settings);
                            schizo::editor::save_render_settings(render_settings);
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip(
                                "Light focused or thrown by glass, water, gems and mirrors (a material with\n"
                                "Transmission, or Caustics On): bright lines on a pool's floor, the coloured\n"
                                "light of stained glass, the light water reflects under a bridge. Off: glass\n"
                                "casts a plain shadow. Low / Medium / High: 512 / 1024 / 2048 texels across\n"
                                "the casters within 16 / 24 / 36 m. Costs only where something throws them.");
                    }
                    // 0.9.5: how far shadows and detail reach.
                    {
                        ImGui::SetNextItemWidth(160);
                        float sd = render_settings.shadow_distance;
                        if (ImGui::SliderFloat("Shadow distance", &sd, 20.0f, 1000.0f, "%.0f m", ImGuiSliderFlags_Logarithmic))
                            render_settings.shadow_distance = sd;
                        if (ImGui::IsItemDeactivatedAfterEdit()) {
                            render_settings.preset = render_settings.detect_preset();
                            apply_render_settings(render_settings);
                            schizo::editor::save_render_settings(render_settings);
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("How far from the camera the sun's shadow reaches. It fades over the last\n"
                                              "15%; beyond, the ground is lit and no shadow ray is traced (ray-traced\n"
                                              "shadows are most of a frame's cost). Low / Medium / High: 60 / 120 / 250 m.\n"
                                              "Without ray tracing the shadow map itself covers about 30 m.");
                        ImGui::SetNextItemWidth(160);
                        float dd = render_settings.detail_distance;
                        if (ImGui::SliderFloat("Detail distance", &dd, 0.5f, 4.0f, "x%.2f"))
                            render_settings.detail_distance = dd;
                        if (ImGui::IsItemDeactivatedAfterEdit()) {
                            render_settings.preset = render_settings.detect_preset();
                            apply_render_settings(render_settings);
                            schizo::editor::save_render_settings(render_settings);
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("How far detail reaches, times what was authored: where meshes and the\n"
                                              "terrain switch to lighter versions, how far trees, grass and rocks are\n"
                                              "drawn, how far the light shafts reach. Low / Medium / High: x0.75 / 1 / 1.5.");
                    }
                    bool fg_on = render_settings.foliage_gpu;
                    if (ImGui::Checkbox("GPU foliage", &fg_on)) {
                        render_settings.foliage_gpu = fg_on;
                        schizo::editor::save_render_settings(render_settings);
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Trees, grass, rocks and bushes culled and picked on the GPU (0.9.14):\n"
                                          "far less CPU time in dense foliage. Takes effect on the next start.\n"
                                          "Model layers are drawn as before either way.");
                    bool vs_on = render_settings.vsync;
                    if (ImGui::Checkbox("VSync", &vs_on)) {
                        render_settings.vsync = vs_on;
                        render_settings.preset = render_settings.detect_preset();
                        schizo::editor::save_render_settings(render_settings);
                        editor_state.set_status("VSync saved - restart to apply");
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip(
                            "Off uncaps the frame rate. Mainly a measurement tool: with vsync on, "
                            "the CPU's fence wait absorbs both 'the GPU is busy' and 'the frame is "
                            "waiting for the monitor', so a 12-14 ms wait cannot tell you which. "
                            "Turn it off to find out. Applies on restart.");
                    ImGui::SameLine();
                    bool rt_on = render_settings.ray_tracing;
                    if (ImGui::Checkbox("Ray tracing", &rt_on)) {
                        render_settings.ray_tracing = rt_on;
                        render_settings.preset = render_settings.detect_preset();
                        schizo::editor::save_render_settings(render_settings);
                        editor_state.set_status("Ray tracing saved - restart to apply");
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip(
                            "The lighting pass casts per-pixel ray-query shadow rays when this "
                            "is on. Measured at 10-12 ms on an RTX 3060 with a near-empty scene "
                            "- by far the most expensive thing in the frame. Applies on restart.");
                    ImGui::SameLine();
                    ImGui::TextDisabled(device.has_ray_tracing() ? "(active)" : "(inactive)");
                    ImGui::TextDisabled("3D renders at %ux%u", scene_w, scene_h);
                    ImGui::Separator();
                }
                {
                    bool bloom = post_processing->is_effect_enabled(
                        gws::renderer::gpu::PostProcessEffect::Bloom);
                    if (ImGui::Checkbox("Bloom", &bloom))
                        post_processing->set_effect_enabled(
                            gws::renderer::gpu::PostProcessEffect::Bloom, bloom);

                    bool fxaa = post_processing->is_fxaa_enabled();
                    if (ImGui::Checkbox("FXAA (anti-aliasing)", &fxaa))
                        post_processing->set_fxaa_enabled(fxaa);

                    bool ae = post_processing->is_auto_exposure_enabled();
                    if (ImGui::Checkbox("Auto-exposure", &ae))
                        post_processing->set_auto_exposure_enabled(ae);

                    // Reflections. The ray-traced toggle used to be an
                    // environment variable read once at startup, which made it
                    // unreachable from a Hub-launched editor -- i.e. for every
                    // user who is not building from source.
                    if (ssr) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Reflections");
                        bool ssr_on = ssr->is_enabled();
                        if (ImGui::Checkbox("Enabled##ssr", &ssr_on))
                            ssr->set_enabled(ssr_on);
                        bool ssr_rt = ssr->uses_rt();
                        ImGui::BeginDisabled(!ssr->rt_available());
                        if (ImGui::Checkbox("Ray-traced##ssr", &ssr_rt))
                            ssr->set_use_rt(ssr_rt);   // waits for device idle
                        ImGui::EndDisabled();

                        // (0.9.2: the "tint by surface colour" switch is gone. The
                        // reflection passes weigh what they find exactly as the
                        // lighting pass weighs the image light (pbr_brdf.glsl), and
                        // there a metal's F0 IS its base colour -- gold reflects gold
                        // whatever a switch says.)
                        ImGui::TextDisabled("Reflections are weighted by the surface (metals in their own colour).");
                        if (!ssr->rt_available()) {
                            ImGui::TextDisabled("(RT unavailable on this GPU)");
                        } else if (ssr_rt) {
                            ImGui::TextDisabled("Reflects off-screen geometry.");
                        } else {
                            ImGui::TextDisabled("Screen-space only: cannot reflect\n"
                                                "what is off-screen or behind you.");
                        }
                    }

                    // Ambient-occlusion technique selector.
                    if (ssao) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Ambient Occlusion");
                        const char* ao_items[] = { "SSAO", "HBAO", "HDAO",
                                                   "GTAO", "VXAO", "RT" };
                        int cur = static_cast<int>(ssao->technique());
                        if (ImGui::Combo("Technique##ao", &cur, ao_items, 6) &&
                            apply_ao_technique(cur)) {
                            render_settings.ao_technique = cur;   // remembered next launch
                            schizo::editor::save_render_settings(render_settings);
                        }
                        if (!ssao->rt_available())
                            ImGui::TextDisabled("(RT unavailable on this GPU)");
                    }

                    // Volumetric sun lighting / light shafts (god rays).
                    if (volumetric_light && !fx_off(::gws::live::NoVolumetric)) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Volumetric Light (god rays)");
                        bool vol = volumetric_light->is_enabled();
                        if (ImGui::Checkbox("Enable##vol", &vol))
                            volumetric_light->set_enabled(vol);
                        if (vol) {
                            auto& vc = volumetric_light->mutable_config();
                            ImGui::SliderFloat("  Intensity##vol",   &vc.intensity,    0.0f, 5.0f);
                            ImGui::SliderFloat("  Density##vol",      &vc.density,      0.0f, 0.2f, "%.3f");
                            ImGui::SliderFloat("  Anisotropy##vol",   &vc.anisotropy,   0.0f, 0.95f);
                            ImGui::SliderFloat("  Max distance##vol", &vc.max_distance, 10.0f, 300.0f);
                            ImGui::SliderInt  ("  Steps##vol",        &vc.num_steps,    8, 128);
                            if (auto vs = editor_state.editor_scene->GetScene(); vs && vs->GetAtmosphere().fog)
                                ImGui::TextDisabled("  this scene's fog sets the air (density, glow)");
                        }
                    }

                    // Froxel volumetric fog (Stage 3.3).
                    if (froxel_fog) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Volumetric Fog");
                        bool fon = froxel_fog->is_enabled();
                        if (ImGui::Checkbox("Allowed##fog", &fon))
                            froxel_fog->set_enabled(fon);
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("Volumetric fog where the scene has it: its Atmosphere (Inspector >\n"
                                              "Scene Environment, nothing selected) and its fog volumes. A scene\n"
                                              "without fog costs nothing.");
                        if (fon) {
                            auto& fc = froxel_fog->mutable_config();
                            ImGui::Checkbox("  Temporal##fog", &fc.temporal);
                            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Blend with the last frames: smooth fog, no slices (a flashing light lags a little)");
                            ImGui::TextDisabled(g_froxel_fog_on ? "  running: this scene has fog" : "  idle: this scene has no fog");
                        }
                    }

                    // Animation test rig (Stage 5) — procedural skinned biped.
                    if (anim_demo) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Animation Demo (skinned)");
                        bool aon = anim_demo->enabled();
                        if (ImGui::Checkbox("Enable##animdemo", &aon))
                            anim_demo->set_enabled(aon);
                        ImGui::TextDisabled("  boxy biped @ origin: state machine +");
                        ImGui::TextDisabled("  root motion + foot IK + GPU skinning");
                    }

                    // Runtime game-UI HUD (gws_ui framework).
                    {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Game UI HUD (gws_ui)");
                        bool uon = game_ui.enabled();
                        if (ImGui::Checkbox("Enable##gameui", &uon))
                            game_ui.set_enabled(uon);
                        ImGui::TextDisabled("  anchored HUD: health/XP/ability bars,");
                        ImGui::TextDisabled("  resolution-scaled, over the viewport");
                    }

                    // Shadow shaping. Both of these exist because a shadow was
                    // a binary stencil: hard at the edge and pure black in the
                    // middle, with nothing in between. Softness gives the edge a
                    // gradient; persistence stops the middle being a void.
                    {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Shadows");
                        // Ray-traced shadows were switched on at startup for any
                        // GPU that could do them and had NO control anywhere -- not
                        // a checkbox, not even an environment variable. They take a
                        // completely different path from shadow maps rather than
                        // blending with them (directionalShadow returns early), so
                        // with no way to switch you also had no way to tell which
                        // path an artefact belonged to.
                        bool rts = lighting->is_rt_enabled();
                        ImGui::BeginDisabled(!device.has_ray_tracing());
                        if (ImGui::Checkbox("Ray-traced shadows##rtsh", &rts))
                            lighting->set_rt_enabled(rts);
                        ImGui::EndDisabled();
                        if (!device.has_ray_tracing())
                            ImGui::TextDisabled("  (no ray tracing on this GPU)");
                        else
                            ImGui::TextDisabled(rts
                                ? "  Ray-queried against real geometry."
                                : "  One shadow map with PCF.");
                        float soft = lighting->shadow_softness();
                        if (ImGui::SliderFloat("Light scattering##shadow", &soft, 0.0f, 1.0f))
                            lighting->set_shadow_softness(soft);
                        ImGui::TextDisabled("  How far light spreads into shadow:");
                        ImGui::TextDisabled("  0 is a hard edge, higher softens it.");
                        // The most expensive number in the renderer. Eight rays
                        // per pixel PER LIGHT at 1080p is ~16.6M ray traversals
                        // a frame, and the lighting pass measured 10-12 ms on an
                        // RTX 3060 with an 18-draw scene. Softness 0 already
                        // takes the 1-ray path; this makes the middle reachable.
                        int rays = lighting->shadow_ray_count();
                        if (ImGui::SliderInt("Shadow rays##shadow", &rays, 1, 8)) {
                            lighting->set_shadow_ray_count(rays);
                            render_settings.shadow_rays = rays;
                        }
                        if (ImGui::IsItemDeactivatedAfterEdit())
                            schizo::editor::save_render_settings(render_settings);
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip(
                                "Rays per pixel for ray-traced soft shadows, per light. "
                                "This is the single most expensive number in the renderer: "
                                "at 8 the lighting pass measured 10-12 ms on an RTX 3060 with "
                                "a near-empty scene. 1 gives a hard edge and costs an eighth.");
                        ImGui::TextDisabled("  Cost is linear in this: 4 halves the shadow cost.");
                        float persist = lighting->shadow_persistence();
                        if (ImGui::SliderFloat("Light persistence##shadow", &persist, 0.0f, 0.5f))
                            lighting->set_shadow_persistence(persist);
                        ImGui::TextDisabled("  Light still reaching a shadow's core:");
                        ImGui::TextDisabled("  0 is pure black, which reads flat.");
                    }

                    // Ambient / sky light -- the floor under everything.
                    //
                    // 0 here means ZERO. It could not before: global_ambient was
                    // 1.0 against a 0.3 ambient colour, so every surface received
                    // 0.3 x albedo for free, and a further slice of the ambient
                    // term came from IBL whose intensity (0.4) had no UI at all.
                    // Turning "ambient" down therefore never reached darkness --
                    // the sky half kept shining.
                    //
                    // One control drives both halves, so the two cannot disagree.
                    {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Ambient / sky light");
                        float amb = l_cfg.global_ambient;
                        if (ImGui::SliderFloat("Strength##ambient", &amb, 0.0f, 1.0f)) {
                            l_cfg.global_ambient = amb;
                            lighting->set_ambient_light(amb);
                            // IBL is the sky half of the same term. Scaled by the
                            // same slider so 0 silences it too -- otherwise the
                            // slider bottoms out at "still lit by the sky".
                            lighting->set_ibl_intensity(amb * kIblShareOfAmbient);
                            // SSR and clouds re-read l_cfg every frame; the
                            // transparent pass is handed its ambient ONCE at
                            // startup, so without this push glass keeps the old
                            // value while everything else goes dark -- which reads
                            // as a bug in transparency rather than in ambient.
                            if (transparent)
                                transparent->set_ambient(l_cfg.ambient_color, amb);
                        }
                        if (amb <= 0.0f)
                            ImGui::TextDisabled("  0 — no ambient, no sky light:\n"
                                                "  surfaces with no light on them are black.");
                    }

                    // DDGI probe-grid global illumination (Master Plan §3.2).
                    if (ddgi) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Global Illumination (DDGI)");
                        // One control, not a checkbox AND a slider that both mean
                        // "off". Intensity 0 IS off, and the pass is skipped at 0
                        // rather than multiplied by zero -- otherwise a scene with GI
                        // dialled out still pays for 864 probe traces every frame.
                        auto& gc = ddgi->mutable_config();
                        float gi_strength = ddgi->is_enabled() ? gc.intensity : 0.0f;
                        if (ImGui::SliderFloat("Intensity##ddgi", &gi_strength, 0.0f, 4.0f)) {
                            const bool want_on = gi_strength > 0.0f;
                            if (want_on != ddgi->is_enabled()) {
                                ddgi->set_enabled(want_on);
                                if (want_on) ddgi_autofit_pending = true;  // fit on enable
                            }
                            if (want_on) gc.intensity = gi_strength;
                        }
                        if (!ddgi->is_enabled())
                            ImGui::TextDisabled("  off — drag above 0 to enable");
                        if (ddgi->is_enabled()) {
                            if (ImGui::Button("Fit grid to scene##ddgi"))
                                ddgi_autofit_pending = true;
                            ImGui::SameLine();
                            ImGui::TextDisabled("(auto on enable)");
                            ImGui::SliderFloat ("  Hysteresis##ddgi",  &gc.hysteresis,  0.5f, 0.995f, "%.3f");
                            ImGui::SliderFloat ("  Normal bias##ddgi", &gc.normal_bias, 0.0f, 1.0f);
                            ImGui::DragFloat3  ("  Grid origin##ddgi", &gc.origin.x,    0.5f);
                            ImGui::DragFloat3  ("  Probe spacing##ddgi", &gc.spacing.x, 0.1f, 0.5f, 10.0f);
                            ImGui::TextDisabled("  %u probes (%dx%dx%d, fixed at startup)",
                                                ddgi->probe_count(), gc.counts.x,
                                                gc.counts.y, gc.counts.z);
                        }
                    }

                    // Volumetric clouds.
                    if (clouds && !fx_off(::gws::live::NoClouds)) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Volumetric Clouds");
                        bool con = clouds->is_enabled();
                        if (ImGui::Checkbox("Enable##cloud", &con))
                            clouds->set_enabled(con);
                        if (con) {
                            auto& cc = clouds->mutable_config();
                            ImGui::SliderFloat("  Coverage##cloud",   &cc.coverage,    0.0f, 1.0f);
                            ImGui::SliderFloat("  Cloud size##cloud",  &cc.shape_scale, 0.0004f, 0.0040f, "%.4f");
                            ImGui::SliderFloat("  Wispiness##cloud",   &cc.detail_strength, 0.0f, 1.0f);
                            ImGui::SliderFloat("  Brightness##cloud",  &cc.brightness,  0.5f, 6.0f);
                            ImGui::SliderFloat("  Density##cloud",     &cc.density,     0.1f, 4.0f);
                            ImGui::SliderFloat("  Extinction##cloud",  &cc.extinction,  0.01f, 0.4f, "%.3f");
                            ImGui::SliderFloat("  Wind speed##cloud",  &cc.wind_speed,  0.0f, 40.0f);
                            ImGui::SliderInt  ("  March steps##cloud", &cc.march_steps, 16, 128);
                            ImGui::SliderInt  ("  Light steps##cloud", &cc.light_steps, 2, 12);
                            ImGui::SliderFloat("  Bottom alt##cloud",  &cc.cloud_bottom, 100.0f, 2000.0f);
                            ImGui::SliderFloat("  Top alt##cloud",     &cc.cloud_top,    200.0f, 4000.0f);
                            ImGui::SliderFloat("  Sky flatness##cloud", &cc.earth_radius, 10000.0f, 200000.0f, "%.0f");
                            ImGui::SliderFloat("  Max distance##cloud", &cc.max_march, 500.0f, 12000.0f, "%.0f");
                            // Render-resolution scale (recreates the cloud buffers).
                            const char* res_items[] = { "Quarter", "Half", "Full" };
                            const float res_scales[] = { 0.25f, 0.5f, 1.0f };
                            int res_cur = (cc.resolution_scale <= 0.3f) ? 0
                                        : (cc.resolution_scale >= 0.9f ? 2 : 1);
                            if (ImGui::Combo("  Resolution##cloud", &res_cur, res_items, 3)) {
                                cc.resolution_scale = res_scales[res_cur];
                                clouds->rebuild_targets();
                            }
                            ImGui::Checkbox   ("  Temporal accumulation##cloud", &cc.temporal);
                        }
                    }

                    ImGui::Separator();
                    ImGui::TextUnformatted("Color FX");

                    bool chroma = post_processing->is_chromatic_enabled();
                    if (ImGui::Checkbox("Chromatic aberration", &chroma))
                        post_processing->set_chromatic(
                            chroma, post_processing->chromatic_intensity_ref());
                    if (chroma)
                        ImGui::SliderFloat("  Chroma amount",
                            &post_processing->chromatic_intensity_ref(), 0.0f, 0.05f, "%.4f");

                    bool vig = post_processing->is_vignette_enabled();
                    if (ImGui::Checkbox("Vignette", &vig))
                        post_processing->set_vignette(
                            vig, post_processing->vignette_intensity_ref(),
                            post_processing->vignette_radius_ref());
                    if (vig) {
                        ImGui::SliderFloat("  Vignette strength",
                            &post_processing->vignette_intensity_ref(), 0.0f, 1.0f);
                        ImGui::SliderFloat("  Vignette radius",
                            &post_processing->vignette_radius_ref(), 0.2f, 1.2f);
                    }

                    bool grain = post_processing->is_film_grain_enabled();
                    if (ImGui::Checkbox("Film grain", &grain))
                        post_processing->set_film_grain(
                            grain, post_processing->film_grain_intensity_ref());
                    if (grain)
                        ImGui::SliderFloat("  Grain amount",
                            &post_processing->film_grain_intensity_ref(), 0.0f, 0.3f);

                    bool sharpen = post_processing->is_sharpen_enabled();
                    if (ImGui::Checkbox("Sharpen", &sharpen))
                        post_processing->set_sharpen(sharpen);
                    if (sharpen)
                        ImGui::SliderFloat("  Sharpen amount",
                            &post_processing->sharpen_intensity_ref(), 0.0f, 2.0f);

                    bool lens = post_processing->is_lens_distortion_enabled();
                    if (ImGui::Checkbox("Lens distortion", &lens))
                        post_processing->set_lens_distortion(lens);
                    if (lens)
                        ImGui::SliderFloat("  Distort (barrel/pincushion)",
                            &post_processing->lens_distortion_ref(), -0.5f, 0.5f);

                    ImGui::Separator();
                    ImGui::TextUnformatted("Color Grade");
                    bool grade = post_processing->is_color_grade_enabled();
                    if (ImGui::Checkbox("Enable grading", &grade))
                        post_processing->set_color_grade(grade);
                    if (grade) {
                        ImGui::SliderFloat("  Temperature", &post_processing->cg_temperature_ref(), -1.0f, 1.0f);
                        ImGui::SliderFloat("  Tint",        &post_processing->cg_tint_ref(),        -1.0f, 1.0f);
                        ImGui::SliderFloat("  Saturation",  &post_processing->cg_saturation_ref(),   0.0f, 2.0f);
                        ImGui::SliderFloat("  Contrast",    &post_processing->cg_contrast_ref(),     0.5f, 2.0f);
                        ImGui::SliderFloat("  Brightness",  &post_processing->cg_brightness_ref(),   0.5f, 2.0f);
                    }

                    ImGui::Separator();
                    ImGui::TextUnformatted("Stylized");
                    bool poster = post_processing->is_posterize_enabled();
                    if (ImGui::Checkbox("Posterize", &poster))
                        post_processing->set_posterize(poster);
                    if (poster)
                        ImGui::SliderFloat("  Levels",
                            &post_processing->posterize_levels_ref(), 2.0f, 32.0f);

                    bool pix = post_processing->is_pixelate_enabled();
                    if (ImGui::Checkbox("Pixelate", &pix))
                        post_processing->set_pixelate(pix);
                    if (pix)
                        ImGui::SliderFloat("  Block size (px)",
                            &post_processing->pixelate_size_ref(), 1.0f, 32.0f);

                    bool scan = post_processing->is_scanlines_enabled();
                    if (ImGui::Checkbox("Scanlines (CRT)", &scan))
                        post_processing->set_scanlines(scan);
                    if (scan)
                        ImGui::SliderFloat("  Scanline strength",
                            &post_processing->scanline_intensity_ref(), 0.0f, 1.0f);
                }

                // Individual effect toggles live further down this panel and
                // write straight to the passes. Rather than intercept each one,
                // read the live state back: any hand toggle lands here, moves
                // the preset to Custom, and persists. Saved only on an actual
                // change, so this is not a file write every frame.
                {
                    schizo::editor::RenderSettings live = render_settings;
                    if (ssao)             live.ssao       = ssao->is_enabled();
                    if (ssr)              live.ssr        = ssr->is_enabled();
                    if (clouds)           live.clouds     = clouds->is_enabled();
                    if (volumetric_light) live.volumetric = volumetric_light->is_enabled();
                    if (froxel_fog)       live.froxel     = froxel_fog->is_enabled();
                    if (ddgi)             live.ddgi       = ddgi->is_enabled();
                    live.preset = live.detect_preset();

                    if (live.ssao != render_settings.ssao || live.ssr != render_settings.ssr ||
                        live.clouds != render_settings.clouds ||
                        live.volumetric != render_settings.volumetric ||
                        live.froxel != render_settings.froxel ||
                        live.ddgi != render_settings.ddgi ||
                        live.preset != render_settings.preset) {
                        render_settings = live;
                        schizo::editor::save_render_settings(render_settings);
                    }
                }
                ImGui::End();
            }
            } // end of editor UI (skipped entirely in game-window mode)
            if (editor_state.scene_playback_manager) { GWS_PROFILE_ZONE("ui_online"); editor_state.online_game.draw_ui(*editor_state.scene_playback_manager, editor_state.net_session); }

            // ------------------------------------------------------------
            // GPU frame
            // ------------------------------------------------------------
            g_cp.mark("pre_fence_wait");
            // The frame's real blocking point. If the CPU is ahead of the GPU,
            // or the presentation engine is pacing us, the wait shows up HERE —
            // and until this was measured, the difference between "the renderer
            // is slow" and "we are waiting for vsync" was unknowable.
            //
            // One zone per operation, deliberately. This was a single
            // "wait_prev_frame_fence" zone wrapped around all four, so the
            // fence wait was also credited with the occlusion resolve, the
            // timestamp resolve and the HZB readback — and all three READ GPU
            // results, which is exactly the kind of thing that blocks. A zone
            // reporting 28 ms under a name meaning "we waited for the GPU"
            // while silently containing three other GPU reads cannot tell
            // "the GPU was busy" apart from "we stalled reading its answers",
            // and that is the only question worth asking here. Same defect as
            // the four scope bugs in F12, one layer in.
            { GWS_PROFILE_ZONE("wait_prev_frame_fence");
            FrameWait fw_;
            if (vkWaitForFences(device.get_device(), 1, &frame_fences[current_frame],
                                VK_TRUE, UINT64_MAX) == VK_ERROR_DEVICE_LOST)
                GpuDeviceLost("waiting for a frame", game_info.title, standalone_game_mode);
            }
            if (async_caps[current_frame].buf != VK_NULL_HANDLE)
                hold_swapchain_capture(device, async_caps[current_frame], async_cap_frame[current_frame], held_shots);
            // Shader hot reload: a saved shader, compiled, swapped in here --
            // before this frame records anything (it waits for the GPU).
            if (gws::shaderhot::active()) {
                GWS_PROFILE_ZONE("shader_hot_reload");
                // GWS_TEST_SHADER_RELOAD=<frame> (automation): recompile every
                // shader at that frame -- every pipeline remade from its copy,
                // which must then draw exactly as before.
                static const int test_reload = [] {
                    const char* e = std::getenv("GWS_TEST_SHADER_RELOAD");
                    return e ? std::atoi(e) : -1;
                }();
                if (test_reload >= 0 && static_cast<int>(frame_count) == test_reload) gws::shaderhot::reload_all();
                gws::shaderhot::Report rep;
                if (gws::shaderhot::update(device.get_device(), rep)) {
                    char msg[256];
                    if (rep.failed)
                        std::snprintf(msg, sizeof msg, "Shader error in %s -- the running shader is kept (View > Shaders)",
                                      rep.sources.empty() ? "?" : rep.sources.front().c_str());
                    else
                        std::snprintf(msg, sizeof msg, "Shaders reloaded: %s (%zu shader(s), %d pipeline(s), %.0f ms)",
                                      rep.sources.empty() ? "" : rep.sources.front().c_str(), rep.shaders.size(),
                                      rep.pipelines, rep.compile_ms + rep.apply_ms);
                    editor_state.set_status(msg);
                    trace_event(msg);
                    if (rep.failed) editor_state.show_shaders = true;
                    editor_state.shader_report = std::move(rep);
                    editor_state.shader_report_time = ImGui::GetTime();
                }
            }
            if (flicker.enabled()) {
                flicker.take(device, flicker.slots[current_frame]);
                const bool f10 = glfwGetKey(glfw_window, GLFW_KEY_F10) == GLFW_PRESS;
                if (f10 && !flicker.f10_was) flicker.dump("F10");
                flicker.f10_was = f10;
            }
            // The previous frame's occlusion queries are guaranteed available
            // after its fence. Pull the results into the culler so this
            // frame can skip occluded draws.
            g_cp.mark("post_fence");
            { GWS_PROFILE_ZONE("resolve_occlusion_queries");
            if (graph) graph->resolve_occlusion_queries();
            }
            // Same fence guarantees the GPU finished the previous frame's
            // timestamp writes — pull per-pass GPU timings into the profiler
            // the Stage 14 Performance overlay reads (N2). Only feeds when the
            // device supports timestamps; otherwise the GPU section stays empty.
            g_cp.mark("post_occl_resolve");
            {
            // Reset the frame accumulator BEFORE either producer reports.
            //
            // Two of them now feed one frame: the render graph resolves its five
            // render-pass stages here, and GpuZones reports every compute pass
            // dispatched between them at end_frame() further down. Resetting between
            // the two would discard whichever reported first -- which is the same
            // class of bug this item exists to fix, merely inverted.
            GWS_PROFILE_ZONE("resolve_gpu_timings");
            engine::vulkan::GPUProfiler::instance().begin_gpu_frame();
            if (graph && graph->resolve_timings()) {
                // The stages onto the trace's GPU timeline too (their own track).
                if (gws::trace::enabled()) {
                    std::vector<gws::trace::GpuEvent> st;
                    for (const auto& t : graph->take_stage_ticks()) {
                        gws::trace::GpuEvent e{t.name, t.begin, t.end, 2};
                        e.has_stats = t.has_stats;
                        for (int k = 0; k < gws::trace::kGpuStatCount; ++k) e.stats[k] = t.stats[k];
                        st.push_back(std::move(e));
                    }
                    gpu_zones.trace_ticks(std::move(st), 2);
                } else {
                    (void)graph->take_stage_ticks();
                }
                graph->update_gpu_profiler();
                {
                    const auto& rs = graph->get_stats();
                    g_gpu_shadow_ms      = rs.shadow_us / 1000.0;
                    g_gpu_geometry_ms    = rs.geometry_us / 1000.0;
                    g_gpu_lighting_ms    = rs.lighting_us / 1000.0;
                    g_gpu_transparent_ms = rs.transparent_us / 1000.0;
                    g_gpu_post_ms        = rs.post_process_us / 1000.0;
                    // Name the pass when the GPU itself is what stalled. A
                    // multi-second wait_prev_frame_fence says only "the GPU was
                    // busy"; this says which stage was busy.
                    const double worst = std::max({g_gpu_shadow_ms, g_gpu_geometry_ms,
                                                   g_gpu_lighting_ms, g_gpu_transparent_ms,
                                                   g_gpu_post_ms});
                    if (worst >= 100.0)
                        spdlog::warn("[gpu-stall] shadow {:.1f} geo {:.1f} light {:.1f} "
                                     "transp {:.1f} post {:.1f} ms | {}",
                                     g_gpu_shadow_ms, g_gpu_geometry_ms, g_gpu_lighting_ms,
                                     g_gpu_transparent_ms, g_gpu_post_ms,
                                     gws::diag::memory_summary());
                }
                // Per-stage GPU time has been resolved every frame since the
                // Stage-14 work and printed nowhere, so "which pass is slow"
                // had no answer outside the overlay. At debug level it does.
                //
                // The line itself now lives after gpu_zones.end_frame(), below.
                // These five render-graph stages are NOT the frame's GPU work:
                // SSAO, SSR, HZB, DDGI, Water, Clouds, VolumetricLight and
                // FroxelFog are dispatched as compute and timed separately by
                // GpuZones, which reports later in the frame. Printing the five
                // here described itself as the GPU breakdown while silently
                // omitting every compute pass -- so a headless run, a CI run,
                // and anyone reading editor.log all measured a fraction and
                // called it the total. That is finding F2 again, one layer out:
                // the overlay was fixed, the log was not.
            }
            }
            g_cp.mark("post_timings");
            // The HZB readback is pulled where it is tested (the draw-list
            // build): the newest FINISHED frame's slot, with its camera.

            g_cp.mark("post_hzb_readback");
            // Scoped deliberately. GWS_PROFILE_ZONE declares a local whose
            // lifetime IS the measurement, so a bare one at the top level of
            // this loop body runs to the end of the frame and reports the rest
            // of the frame under its own name. This one read 11.6 ms of a
            // 13.1 ms frame while the acquire itself costs almost nothing.
            uint32_t image_index = UINT32_MAX;
            {
            GWS_PROFILE_ZONE("acquire_swapchain_image");
            FrameWait fw_;
            image_index = swapchain->acquire_next_image(
                acquire_sems[current_frame]);
            if (image_index == UINT32_MAX) {
                // Swapchain went out of date between the top-of-loop size check
                // and here (mid-drag resize / SUBOPTIMAL surface). Recreate and
                // re-acquire once; if still bad, discard this already-built
                // ImGui frame cleanly (balance NewFrame + profiler) and skip.
                recreate_swapchain_resources();
                image_index = swapchain->acquire_next_image(acquire_sems[current_frame]);
                if (image_index == UINT32_MAX) {
                    ImGui::EndFrame();
                    GWS_PROFILE_FRAME_END();
                    continue;
                }
            }
            }   // end acquire_swapchain_image zone
            vkResetFences(device.get_device(), 1, &frame_fences[current_frame]);
            gpu_foliage_frame = false;
            gpu_occlusion = {};

            VkCommandBuffer cmd = frame_cmds[current_frame];
            vkResetCommandBuffer(cmd, 0);

            VkCommandBufferBeginInfo begin_info{
                VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(cmd, &begin_info);
            if (span_pool) {
                uint64_t ts[6] = {};
                if (span_frame[current_frame] &&
                    vkGetQueryPoolResults(device.get_device(), span_pool, current_frame * 6, 6, sizeof ts, ts, sizeof(uint64_t),
                                          VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                    // GPU ticks and CPU time share no clock: both are written, the
                    // analysis compares GPU to GPU (busy, gaps) and CPU to CPU.
                    char sl[200];
                    std::snprintf(sl, sizeof sl, "%llu,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%u\n", static_cast<unsigned long long>(span_frame[current_frame]),
                                  span_submit_ms[current_frame], ts[0] * span_period_ns / 1e6, ts[1] * span_period_ns / 1e6,
                                  ts[2] * span_period_ns / 1e6, ts[3] * span_period_ns / 1e6, ts[4] * span_period_ns / 1e6,
                                  ts[5] * span_period_ns / 1e6, span_skinned[current_frame]);
                    span_csv << sl;
                }
                vkCmdResetQueryPool(cmd, span_pool, current_frame * 6, 6);
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, span_pool, current_frame * 6);
            }

            g_cp.mark("pre_skinning");
            // The first-person gun in front of the camera as it is drawn this frame
            // (Play has moved the player since it was placed: a frame behind, it
            // shook while moving -- 14 mm a frame at a run, its bob is 10).
            if (const bool vm_lag = ::gws::live::on(::gws::live::VmLag); vm_follow && !vm_lag &&
                editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying())
                if (auto* fcam = editor_state.scene_playback_manager->GetPlaybackCamera(); fcam && fcam->GetTransform()) {
                    const glm::mat4 fcw = fcam->GetTransform()->GetWorldMatrix();
                    vm_follow->set_model(fcw * vm_local);
                    if (const int mb = vm_follow->find_bone("muzzle"); mb >= 0)
                        editor_state.player_weapon.set_view_muzzle(glm::vec3(vm_follow->bone_world(mb)[3]));
                    // The arms: the body fixed to the eye (facing where the camera
                    // looks), its hands on the gun -- the right where it holds the gun
                    // (the gun's `grip`), the left where its clip has it relative to
                    // the gun (on a rifle: at the gun's support grip).
                    if (auto* fa = fp_body.actor.get(); fa && fp_def) {
                        const auto* fd = fp_def;
                        fa->set_model(glm::mat4(1.0f));
                        const glm::vec3 head = fp_body.head >= 0 ? glm::vec3(fa->bone_world(fp_body.head)[3]) : glm::vec3(0.0f, 1.6f, 0.0f);
                        // The eye a little behind the head (it is folded away): the
                        // shoulders come forward, so the hands reach a rifle's front
                        // grip as they do when it is shouldered. The model faces +Z.
                        static const glm::vec3 eye_off = [] {
                            glm::vec3 v(0.0f, 0.06f, -0.08f);
                            if (const char* e = std::getenv("GWS_TEST_FP_EYE")) std::sscanf(e, "%f,%f,%f", &v.x, &v.y, &v.z);
                            return v;
                        }();
                        const glm::vec3 eye = head + eye_off;
                        // A long gun is held bladed: the body turned so the left
                        // shoulder comes forward (a pistol: nearly square).
                        static const float blade_rifle = [] { const char* e = std::getenv("GWS_TEST_FP_BLADE"); return e ? static_cast<float>(std::atof(e)) : 30.0f; }();
                        const bool long_gun = fp_def->hold.empty() || fp_def->hold == "rifle";
                        const float blade = long_gun ? blade_rifle : fp_def->hold == "pistol" ? 8.0f : 0.0f;
                        fa->set_model(fcw * glm::rotate(glm::mat4(1.0f), glm::radians(-blade), glm::vec3(0, 1, 0)) *
                                      glm::rotate(glm::mat4(1.0f), glm::radians(180.0f), glm::vec3(0, 1, 0)) *
                                      glm::translate(glm::mat4(1.0f), -eye));
                        // The gun as drawn: its `weapon` bone's movement (a kick, a reload's
                        // tilt, a sword's swing) carries the hands with it.
                        const int gwb = vm_follow->find_bone("weapon");
                        const glm::mat4 gun = gwb >= 0 ? vm_follow->bone_skin(gwb) : vm_follow->model();
                        // The gun's root relative to the bone holding it.
                        const int gb = fa->find_bone(fd->grip_bone.empty() ? std::string("weapon_socket") : fd->grip_bone);
                        const glm::mat4 grip = glm::translate(glm::mat4(1.0f), fd->grip_pos) *
                                               glm::mat4_cast(glm::quat(glm::radians(fd->grip_rot)));
                        // Where that bone sits on the hand, as the model has it.
                        const glm::mat4 bone_in_hand = gb >= 0 ? glm::inverse(fa->bone_world(fp_body.hand_r)) * fa->bone_world(gb) : glm::mat4(1.0f);
                        const glm::mat4 hand_r = gun * glm::inverse(grip) * glm::inverse(bone_in_hand);
                        // The left hand: where the clip holds it relative to a gun in the right hand.
                        const glm::mat4 gun_in_clip = fa->bone_world(fp_body.hand_r) * bone_in_hand * grip;
                        glm::mat4 hand_l = gun * glm::inverse(gun_in_clip) * (fp_body.hand_l >= 0 ? fa->bone_world(fp_body.hand_l) : glm::mat4(1.0f));
                        const bool rifle = fd->hold.empty() || fd->hold == "rifle";
                        // GWS_TEST_FP_SUPPORT=1: the wrist at the gun's support grip, not where the clip holds it.
                        static const bool to_support = std::getenv("GWS_TEST_FP_SUPPORT") != nullptr;
                        if (rifle && to_support)
                            if (const int sg = vm_follow->find_bone("support_grip"); sg >= 0) hand_l[3] = glm::vec4(glm::vec3(vm_follow->bone_world(sg)[3]), 1.0f);
                        const glm::mat3 cr(fcw);
                        schizo::editor::ImportedSkinnedActor::ArmTarget arms[2];
                        arms[0].upper = fp_body.upper_r; arms[0].fore = fp_body.fore_r; arms[0].hand = fp_body.hand_r;
                        arms[0].target = hand_r;
                        arms[0].pole = cr * glm::normalize(glm::vec3(0.5f, -1.0f, 0.25f));
                        int n_arms = 1;
                        if (fd->hold != "melee" && fp_body.hand_l >= 0 && fp_body.upper_l >= 0) {
                            arms[1].upper = fp_body.upper_l; arms[1].fore = fp_body.fore_l; arms[1].hand = fp_body.hand_l;
                            arms[1].target = hand_l;
                            arms[1].pole = cr * glm::normalize(glm::vec3(-0.5f, -1.0f, 0.25f));
                            n_arms = 2;
                        }
                        fa->pose_first_person({fp_body.head}, arms, n_arms);
                        // GWS_TEST_LOG_ARMS=1: the arms in the eye's space (x right, y up, -z ahead), once a second.
                        if (const bool log_arms = ::gws::live::on(::gws::live::LogArms); log_arms && frame_count % 60 == 0) {
                            const glm::mat4 ie = glm::inverse(fcw);
                            auto at = [&](const glm::vec3& w) { return glm::vec3(ie * glm::vec4(w, 1.0f)); };
                            const glm::vec3 sh = at(glm::vec3(fa->bone_world(fp_body.upper_r)[3]));
                            const glm::vec3 tr = at(glm::vec3(hand_r[3])), hr = at(glm::vec3(fa->bone_world(fp_body.hand_r)[3]));
                            const glm::vec3 tl = at(glm::vec3(hand_l[3])), hl = at(glm::vec3(fp_body.hand_l >= 0 ? fa->bone_world(fp_body.hand_l)[3] : glm::vec4(0.0f)));
                            const glm::vec3 gp = at(glm::vec3(gun[3]));
                            spdlog::info("[test] arms: gun ({:.2f},{:.2f},{:.2f}) shoulder R ({:.2f},{:.2f},{:.2f}) hand R target ({:.2f},{:.2f},{:.2f}) "
                                         "at ({:.2f},{:.2f},{:.2f}) | hand L target ({:.2f},{:.2f},{:.2f}) at ({:.2f},{:.2f},{:.2f}) | eye model ({:.2f},{:.2f},{:.2f})",
                                         gp.x, gp.y, gp.z, sh.x, sh.y, sh.z, tr.x, tr.y, tr.z, hr.x, hr.y, hr.z, tl.x, tl.y, tl.z, hl.x, hl.y, hl.z,
                                         eye.x, eye.y, eye.z);
                        }
                    }
                }
            // Record the skinned-rig compute skinning FIRST, so its output
            // vertex buffer is ready before the RT-BLAS build, shadow pass, and
            // geometry pass all read it this frame.
            if (anim_demo && anim_demo->enabled()) anim_demo->record_skin(cmd);
            if (imported_actor) imported_actor->record_skin(cmd);
            // Skinning dispatch for every per-entity character, before the
            // shadow/geometry passes read the skinned vertex buffers.
            //
            // The skinned component is a plain struct embedded in every Entity
            // (no component-set signal to index it by), so finding the few
            // characters means looking at every entity. That look is read-only
            // and goes wide; only the hits do the (not thread-safe) actor-cache
            // work, in scene order. The actors found here are reused by the
            // draw-list step below, which used to scan the whole scene a second
            // time to find the same ones.
            static std::vector<schizo::editor::ImportedSkinnedActor*> frame_skinned;
            frame_skinned.clear();
            if (auto sk_scene2 = editor_state.editor_scene->GetScene()) {
                GWS_PROFILE_ZONE("skinning_scan");
                const auto& sk_ents = sk_scene2->GetEntities();
                static std::vector<uint8_t> is_skinned;
                is_skinned.resize(sk_ents.size());
                auto probe = [&](size_t i) {
                    const auto& ent = sk_ents[i];
                    const auto* smc = ent ? std::as_const(*ent).GetSkinnedMeshComponent() : nullptr;
                    is_skinned[i] = (smc && smc->active()) ? 1u : 0u;
                };
                auto& sk_js = gws::jobs::JobSystem::instance();
                if (sk_js.initialized() && sk_ents.size() >= 2048)
                    sk_js.parallel_for(0, sk_ents.size(), [&probe](size_t i) { probe(i); });
                else
                    for (size_t i = 0; i < sk_ents.size(); ++i) probe(i);
                // Animation level of detail (Play): a character near the camera or in
                // view within 70 m is skinned every frame; farther ones every 2nd or
                // 4th frame, ones well out of view every 8th -- drawn meanwhile with
                // the pose they have. 24 characters skinned every frame were 1.5 ms of
                // GPU time; more enemies would have made it more. GWS_NO_ANIM_LOD: all.
                const bool no_anim_lod = ::gws::live::on(::gws::live::NoAnimLod);
                glm::vec3 lod_eye(0.0f), lod_fwd(0.0f, 0.0f, -1.0f);
                bool lod_on = false;
                if (!no_anim_lod && editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying())
                    if (auto* lc = editor_state.scene_playback_manager->GetPlaybackCamera(); lc && lc->GetTransform()) {
                        lod_eye = lc->GetTransform()->GetWorldPosition();
                        lod_fwd = lc->GetTransform()->GetWorldRotation() * glm::vec3(0.0f, 0.0f, -1.0f);
                        lod_on = true;
                    }
                auto skin_now = [&](const schizo::editor::ImportedSkinnedActor& a, uint32_t id) {
                    if (!lod_on || !a.skinned_once()) return true;
                    const glm::vec3 d = glm::vec3(a.model()[3]) - lod_eye;
                    const float dist = glm::length(d);
                    if (dist < 30.0f) return true;                          // near: its shadow may be in view
                    const bool ahead = glm::dot(d, lod_fwd) > dist * 0.34f;  // within ~70 degrees of the view
                    const uint32_t every = !ahead ? 8u : dist < 70.0f ? 1u : dist < 140.0f ? 2u : 4u;
                    return (static_cast<uint32_t>(frame_count) + id) % every == 0;
                };
                for (size_t i = 0; i < sk_ents.size(); ++i) {
                    if (!is_skinned[i]) continue;
                    const auto& ent = sk_ents[i];
                    if (editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying() &&
                        !ent->IsActiveInHierarchy())
                        continue;   // a removed body in Play
                    if (auto* a = skinned_actors.get_or_create(
                            ent->GetId(), std::as_const(*ent).GetSkinnedMeshComponent()->gltf_path, &device,
                            mat_layout, mat_pool, &texture_manager)) {
                        if (skin_now(*a, ent->GetId())) a->record_skin(cmd);
                        if (span_pool && frame_skinned.empty())
                            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, span_pool, current_frame * 6 + 4);
                        frame_skinned.push_back(a);
                    }
                }
                for (auto* a : extra_skinned) {
                    a->record_skin(cmd);
                    frame_skinned.push_back(a);
                }
                if (span_pool) {
                    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, span_pool, current_frame * 6 + 5);
                    span_skinned[current_frame] = static_cast<uint32_t>(frame_skinned.size());
                }
            }

            // Camera from viewport — use the actual panel aspect ratio
            CameraData cam{};
            float vp_w = editor_state.viewport_panel_size.x;
            float vp_h = editor_state.viewport_panel_size.y;
            float aspect = (vp_h > 0.0f) ? vp_w / vp_h
                                          : static_cast<float>(scene_w) / static_cast<float>(scene_h);

            {
                GWS_PROFILE_ZONE("play_camera");
                const schizo::editor::ViewCamera seen = schizo::editor::view_camera(editor_state, aspect);
                cam.position = seen.position;
                cam.view = seen.view;
                cam.proj = seen.proj;
            }
            cam.proj[1][1] *= -1.0f;  // GL → Vulkan Y flip
            cam.proj = gws::renderer::gpu::camera_depth(cam.proj);   // from here on 1 is near, 0 is far
            graph->set_camera(cam);
            // GWS_TEST_LOG_MOTION=<file.csv>: in Play, a line a frame -- the frame's
            // time, the camera drawn from, the player, and where the first-person
            // gun is drawn in that camera's space (it should stay put but for its bob).
            if (static const char* mlog = std::getenv("GWS_TEST_LOG_MOTION"); mlog && editor_state.scene_playback_manager &&
                editor_state.scene_playback_manager->IsPlaying()) {
                static std::ofstream mcsv(mlog, std::ios::trunc);
                static bool mhead = false;
                if (!mhead) { mcsv << "frame,dt_ms,cam_x,cam_y,cam_z,player_x,player_y,player_z,gun_vx,gun_vy,gun_vz\n"; mhead = true; }
                glm::vec3 pp(0.0f);
                if (auto* mpl = editor_state.scene_playback_manager->GetPlayerEntity()) pp = mpl->GetTransform()->GetWorldPosition();
                glm::vec3 gv(0.0f);
                if (vm_drawn) gv = glm::vec3(cam.view * glm::vec4(glm::vec3(vm_drawn->model()[3]), 1.0f));
                char line[256];
                std::snprintf(line, sizeof line, "%llu,%.3f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.5f,%.5f,%.5f\n",
                              static_cast<unsigned long long>(frame_count), delta_time * 1000.0f, cam.position.x, cam.position.y,
                              cam.position.z, pp.x, pp.y, pp.z, gv.x, gv.y, gv.z);
                mcsv << line;
                mcsv.flush();
            }
            // Auto-exposure meters the scene, not what is held 1.5 m from
            // the eye (the first-person gun): the stored depth of that point.
            if (post_processing) {
                const glm::vec4 near_clip = cam.proj * glm::vec4(0.0f, 0.0f, -1.5f, 1.0f);
                post_processing->set_meter_near_depth(near_clip.w > 0.0f ? std::min(1.0f, near_clip.z / near_clip.w) : 1.0f);
            }
            // The lighting pass now needs view+proj so the in-shader sky
            // branch can reconstruct world-space view rays at empty pixels.
            lighting->set_view_projection(cam.view, cam.proj);
            lighting->set_camera_position(cam.position);

            // Sync scene LightComponents into the lighting pass. Clear the
            // existing list and rebuild it from whatever LightComponents
            // are currently attached to active entities. If no Directional
            // LightComponent is present, inject a default sun so empty
            // scenes aren't pitch black.
            //
            // For the (first) shadow-casting directional light we also
            // build a light-space view-projection matrix so:
            //   1) the Shadow stage renders casters from the sun's POV,
            //   2) the lighting shader can project worldPos to light space
            //      and PCF-sample the shadow map.
            // Scene-bounds approximation: an ortho box of ±kShadowExtent
            // around the world origin, depth [0, kShadowFar]. Good enough
            // for now; cascades / per-frame fitting come later.
            glm::mat4 shadow_view_proj{1.0f};
            // The same light space, in parts: the caustics (0.9.3) fit their box in it.
            glm::mat4 shadow_light_view{1.0f};
            float     shadow_half_extent = 30.0f, shadow_near_z = 0.1f, shadow_far_z = 150.0f;
            glm::vec3 shadow_light_dir{0.3f, -1.0f, 0.2f};
            bool      shadow_active = false;
            // Primary directional light captured for the RT reflection
            // re-shade (sun direction + colour×intensity). Defaults match
            // the fallback sun injected when the scene has no directional.
            glm::vec3 sun_dir_for_rt{0.3f, -1.0f, 0.2f};
            glm::vec3 sun_color_for_rt{1.0f, 0.95f, 0.85f};
            sun_color_for_rt *= 1.5f;
            {
                GWS_PROFILE_ZONE("lights_setup");
                // Camera-anchored ortho frustum. The shadow box follows
                // the camera around so shadows exist where the player is
                // looking, not just near the world origin. Anchor point
                // is the camera position; eye is offset by -sun_dir
                // along the depth axis.
                //
                // Under ray tracing the map only carries what the rays cannot see
                // (GPU-instanced foliage, 0.9.18), so it covers far more ground
                // (0.9.19): half of the shadow distance, up to 160 m, and centred
                // ahead of the camera, where the view goes. Its texels are coarser,
                // which suits trees; contact shadows keep the grass near the camera.
                const bool  wide_map = lighting->is_rt_enabled() && gpu_instances != nullptr &&
                                       render_settings.foliage_gpu;
                const float kShadowExtent = wide_map
                    ? std::clamp(render_settings.shadow_distance * 0.5f, 30.0f, 160.0f) : 30.0f;
                constexpr float kShadowNear   = 0.1f;
                const float kShadowFar    = std::max(150.0f, kShadowExtent * 3.0f);
                lighting->set_sun_shadow_depth(kShadowFar - kShadowNear);
                // Small plants cast only near the camera in the wide map: a clump of
                // grass 40 m off throws a shadow too small to see (0.9.19).
                if (gpu_instances) gpu_instances->set_shadow_reach(wide_map ? 25.0f : 0.0f, 30.0f);
                glm::vec3 anchor = cam.position;
                if (wide_map) {
                    const glm::mat3 r(cam.view);
                    glm::vec3 fwd(-r[0][2], 0.0f, -r[2][2]);   // the view direction, flat
                    if (glm::dot(fwd, fwd) > 1e-6f) anchor += glm::normalize(fwd) * (kShadowExtent * 0.6f);
                }

                lighting->clear_lights();
                bool has_directional = false;
                // Per-light frustum culling: a local light whose influence
                // sphere (position, range) can't reach anything the camera sees
                // is skipped, so we don't burn one of the 128 light slots on it.
                // Directional lights are infinite, so they're never culled.
                const gws::renderer::gpu::Frustum light_frustum =
                    gws::renderer::gpu::Frustum::from_matrix(cam.proj * cam.view);
                uint32_t lights_total = 0, lights_culled = 0;
                // Only the entities that have a light -- not the whole scene,
                // which at 20k entities cost ~1.8 ms a frame to find two.
                const auto& scene_entities =
                    editor_scene.GetScene()->EntitiesWithAny<schizo::scene::LightComponent>();
                for (const auto& entity : scene_entities) {
                    if (!entity || !entity->IsActiveInHierarchy()) continue;
                    auto lc = entity->GetComponent<schizo::scene::LightComponent>();
                    if (!lc || !lc->IsEnabled()) continue;
                    ++lights_total;
                    if (lc->GetType() != schizo::scene::LightType::Directional &&
                        !light_frustum.is_sphere_visible(lc->GetPosition(), lc->GetRange())) {
                        ++lights_culled;
                        continue;
                    }
                    const glm::vec3 color = lc->GetColor();
                    const float     intensity = lc->GetIntensity();
                    const bool      shadow = lc->GetCastShadow();
                    switch (lc->GetType()) {
                        case schizo::scene::LightType::Directional: {
                            const glm::vec3 dir = lc->GetDirection();
                            // First directional drives the RT reflection sun.
                            if (!has_directional) {
                                sun_dir_for_rt   = dir;
                                sun_color_for_rt = color * intensity;
                            }
                            glm::mat4 light_vp{1.0f};
                            if (shadow && !shadow_active) {
                                const glm::vec3 nd = glm::normalize(
                                    glm::length(dir) > 0.0f ? dir : glm::vec3(0,-1,0));
                                const glm::vec3 light_pos =
                                    anchor - nd * (kShadowFar * 0.5f);
                                const glm::vec3 up =
                                    (std::abs(nd.y) > 0.99f)
                                        ? glm::vec3(0.0f, 0.0f, 1.0f)
                                        : glm::vec3(0.0f, 1.0f, 0.0f);
                                glm::mat4 light_view =
                                    glm::lookAt(light_pos, anchor, up);
                                // Whole texels in light space: a box that slides with the
                                // camera by part-texels makes every shadow edge crawl.
                                {
                                    const float texel = 2.0f * kShadowExtent /
                                        static_cast<float>(shadow_map ? shadow_map->get_width() : 2048u);
                                    const glm::vec4 o = light_view * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
                                    const float sx = o.x - std::floor(o.x / texel) * texel;
                                    const float sy = o.y - std::floor(o.y / texel) * texel;
                                    light_view = glm::translate(glm::mat4(1.0f), glm::vec3(-sx, -sy, 0.0f)) * light_view;
                                }
                                const glm::mat4 light_proj =
                                    glm::orthoZO(-kShadowExtent, kShadowExtent,
                                                  -kShadowExtent, kShadowExtent,
                                                  kShadowNear, kShadowFar);
                                light_vp = light_proj * light_view;
                                shadow_view_proj = light_vp;
                                shadow_light_dir = nd;
                                shadow_light_view = light_view;
                                shadow_half_extent = kShadowExtent;
                                shadow_near_z = kShadowNear;
                                shadow_far_z = kShadowFar;
                                shadow_active = true;
                            }
                            lighting->add_directional_light(dir, color, intensity,
                                                            shadow, light_vp);
                            has_directional = true;
                            break;
                        }
                        case schizo::scene::LightType::Point: {
                            lighting->add_point_light(lc->GetPosition(), color, intensity,
                                                      lc->GetRange(), shadow);
                            break;
                        }
                        case schizo::scene::LightType::Spot: {
                            const glm::vec2 angles_deg = lc->GetSpotAngles(); // (inner, outer)
                            const float outer_cos = glm::cos(glm::radians(angles_deg.y));
                            const float inner_cos = glm::cos(glm::radians(angles_deg.x));
                            // Cookie/gobo: load (cached by path), bind, and build
                            // the projection matrix the shader samples it through.
                            glm::mat4 cookie_vp(1.0f);
                            bool      has_cookie = false;
                            const std::string& ck = lc->GetCookiePath();
                            if (!ck.empty()) {
                                if (ck != cookie_path_loaded) {
                                    cookie_tex = gws::renderer::gpu::Texture::create_from_file(
                                        &device, ck, /*srgb=*/true);
                                    cookie_path_loaded = ck;
                                    if (cookie_tex) {
                                        lighting->set_cookie(cookie_tex->view(), cookie_tex->sampler());
                                        if (froxel_fog)   // the cone in the fog carries the gobo too
                                            froxel_fog->set_cookie(cookie_tex->view(), cookie_tex->sampler());
                                    } else
                                        spdlog::warn("[cookie] failed to load: {}", ck);
                                }
                                if (cookie_tex) {
                                    const glm::vec3 pos = lc->GetPosition();
                                    const glm::vec3 dir = glm::normalize(
                                        glm::length(lc->GetDirection()) > 0.0f
                                            ? lc->GetDirection() : glm::vec3(0, -1, 0));
                                    const glm::vec3 up = (std::abs(dir.y) > 0.99f)
                                        ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
                                    const float fov = glm::radians(
                                        glm::clamp(angles_deg.y * 2.0f, 5.0f, 170.0f));
                                    const float rng = std::max(lc->GetRange(), 0.5f);
                                    cookie_vp = glm::perspective(fov, 1.0f, 0.05f, rng) *
                                                glm::lookAt(pos, pos + dir, up);
                                    has_cookie = true;
                                }
                            }
                            lighting->add_spot_light(lc->GetPosition(), lc->GetDirection(),
                                                     color, intensity, lc->GetRange(),
                                                     outer_cos, inner_cos, shadow,
                                                     cookie_vp, has_cookie);
                            break;
                        }
                        case schizo::scene::LightType::Area: {
                            // Rect lies in the entity's local XY plane; -Y so the
                            // emitting normal points along the entity's forward (-Z).
                            const glm::quat rot = lc->GetRotation();
                            const glm::vec2 sz  = lc->GetAreaSize();
                            const glm::vec3 right = rot * glm::vec3(sz.x * 0.5f, 0.0f, 0.0f);
                            const glm::vec3 up    = rot * glm::vec3(0.0f, -sz.y * 0.5f, 0.0f);
                            lighting->add_area_light(lc->GetPosition(), right, up, color,
                                                     intensity, lc->GetRange(),
                                                     lc->IsTwoSided());
                            break;
                        }
                        default: break;
                    }
                }
                if (!has_directional) {
                    // Default sun — only injected when the scene has none.
                    // Place a Directional LightComponent on an entity (with
                    // GetCastShadow=true) to drive actual shadows.
                    lighting->add_directional_light(glm::vec3(0.3f, -1.0f, 0.2f),
                                                    glm::vec3(1.0f, 0.95f, 0.85f),
                                                    1.5f, /*shadow=*/false);
                }
                // Effects that light their surroundings (muzzle flashes, blasts, fireballs).
                if (editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying())
                    for (const auto& el : editor_state.play_effects.lights())
                        if (el.intensity > 0.01f && light_frustum.is_sphere_visible(el.pos, el.range))
                            lighting->add_point_light(el.pos, el.color, el.intensity, el.range, false);
                // GWS_TEST_RT_AUDIT=1: the lights this frame lights with, and how many
                // cast a shadow (each a ray or more per lit pixel with ray tracing).
                if (static const bool light_audit = std::getenv("GWS_TEST_RT_AUDIT") != nullptr; light_audit) {
                    static uint32_t last_n = UINT32_MAX, last_casters = UINT32_MAX;
                    uint32_t casters = 0, points = 0;
                    float far_range = 0.0f;
                    for (uint32_t li = 0; li < lighting->get_light_count(); ++li) {
                        const auto& L = lighting->get_light(li);
                        casters += L.casts_shadow ? 1u : 0u;
                        if (L.position.w == 1.0f) { ++points; far_range = std::max(far_range, L.color_radius.w); }
                    }
                    if (lighting->get_light_count() != last_n || casters != last_casters) {
                        last_n = lighting->get_light_count();
                        last_casters = casters;
                        spdlog::info("[test] rt-audit: frame {} {} lights ({} point, {} casting shadows; widest point light {:.1f} m)",
                                     frame_count, last_n, points, casters, far_range);
                    }
                }
                if (lights_culled > 0) {
                    static int light_cull_log = 0;
                    if ((light_cull_log++ % 240) == 0)
                        spdlog::debug("light cull: {}/{} local lights skipped (off-screen)",
                                      lights_culled, lights_total);
                }
            }

            // Build per-frame draw list from the editor scene's entities.
            // Entities with a MeshRendererComponent become DrawItems; others
            // (lights, empty parents) are skipped.
            { GWS_PROFILE_ZONE("terrain_prune"); terrain_cache.prune(editor_scene.GetScene());
            terrain_gpu_cache.prune(editor_scene.GetScene()); }

            // Materials edited on disk. A save that rewrites identical bytes
            // reports 0 and rebuilds nothing; a real edit invalidates the GPU
            // materials built from the old content, which the frame sweep below
            // then reclaims.
            { GWS_PROFILE_ZONE("material_reload"); material_assets.poll_reload(); }

            // CRITICAL FIX #5: Validate render graph before setting draw items
            if (!graph) {
                spdlog::error("Render graph is null - skipping frame");
                device.wait_idle();
                continue;
            }

            // Persistent across frames, cleared by build_draw_items. As locals
            // they were rebuilt from zero capacity every frame: at 20k
            // entities that is 2 MB of ~104-byte items regrown through ~15
            // reallocations, each a fresh large allocation touching new pages
            // -- 2.7 ms a frame spent appending to a vector.
            static std::vector<gws::renderer::gpu::DrawItem> opaque_draws, transparent_draws;
            // Run the ECS transform system FIRST so its world matrices are
            // ready, then feed them to the draw-list builder (authoritative:
            // build_draw_items reads ECS LocalToWorld, OOP matrix is fallback).
            //
            // GWS_TEST_SHAKE=N (automation): every frame, N random entities are
            // moved, recoloured, (de)activated or re-parented before the sync --
            // the inputs the change-driven mirror and draw records must notice.
            // Run with GWS_ECS_VERIFY_ALL=1 GWS_DRAW_VERIFY=1: any stale matrix
            // or draw record is reported.
            // GWS_TEST_PLAY=N (automation): enter play mode at frame N, exactly as
            // F5 does -- physics, the player controller and scripts then mutate
            // the scene every frame, which is what the verifiers need to see.
            static const int test_play_at = [] {
                const char* v = std::getenv("GWS_TEST_PLAY");
                return v ? std::atoi(v) : -1;
            }();
            if (test_play_at >= 0 && frame_count == test_play_at && editor_state.scene_playback_manager &&
                !editor_state.scene_playback_manager->IsPlaying()) {
                if (auto ps = editor_state.editor_scene->GetScene()) BeginPlayMode(editor_state, ps);
            }
            // GWS_TEST_REPLAY=<stop frame>,<play frame>: Stop, then Play again.
            static const auto test_replay = [] {
                std::pair<int, int> r{-1, -1};
                if (const char* v = std::getenv("GWS_TEST_REPLAY")) std::sscanf(v, "%d,%d", &r.first, &r.second);
                return r;
            }();
            if (test_replay.first >= 0 && editor_state.scene_playback_manager) {
                const bool on = editor_state.scene_playback_manager->IsPlaying();
                if (frame_count == test_replay.first && on) EndPlayMode(editor_state, editor_state.editor_scene->GetScene());
                if (frame_count == test_replay.second && !on)
                    if (auto ps = editor_state.editor_scene->GetScene()) BeginPlayMode(editor_state, ps);
            }
            static const int test_shake = [] {
                const char* v = std::getenv("GWS_TEST_SHAKE");
                return v ? std::atoi(v) : 0;
            }();
            if (test_shake > 0) {
                if (auto shs = editor_state.editor_scene->GetScene()) {
                    static uint32_t rs = 12345u;
                    auto rnd = [] { rs = rs * 1664525u + 1013904223u; return rs >> 8; };
                    const auto& se = shs->GetEntities();
                    for (int k = 0; k < test_shake && !se.empty(); ++k) {
                        const auto& e = se[rnd() % se.size()];
                        if (!e) continue;
                        auto* tf = e->GetTransform();
                        switch (rnd() % 8) {
                        case 0: case 1: case 2:
                            tf->SetLocalPosition(tf->GetLocalPosition() +
                                glm::vec3(float(rnd() % 100) * 0.01f - 0.5f, 0.0f,
                                          float(rnd() % 100) * 0.01f - 0.5f));
                            break;
                        case 3:
                            tf->SetLocalRotation(glm::angleAxis(float(rnd() % 628) * 0.01f,
                                                                glm::vec3(0.0f, 1.0f, 0.0f)));
                            break;
                        case 4:
                            if (auto mrc = e->GetComponent<schizo::scene::MeshRendererComponent>())
                                mrc->SetColor(glm::vec4(float(rnd() % 100) * 0.01f, 0.5f, 0.5f, 1.0f));
                            break;
                        case 5:
                            // Also every 10th frame only: it changes the active
                            // list, which takes the full (non-incremental) paths.
                            // GWS_TEST_SHAKE_LIST=1: every frame (spawn-heavy scenes).
                            static const bool shake_list = std::getenv("GWS_TEST_SHAKE_LIST") != nullptr;
                            if (shake_list || frame_count % 10 == 0) e->SetActive(!e->IsActive());
                            break;
                        default: {
                            // Re-parent under another entity (never into its own subtree).
                            // Only every 10th frame: a re-parent invalidates every
                            // draw record, so the other frames exercise reuse.
                            if (frame_count % 10 != 0) break;
                            const auto& p = se[rnd() % se.size()];
                            bool cycle = !p || p == e;
                            for (auto* t = p ? p->GetTransform() : nullptr; t && !cycle; t = t->GetParent())
                                cycle = (t == tf);
                            if (!cycle && (rnd() % 2)) e->SetParent(p);
                            else                        e->SetParent(nullptr);
                            break;
                        }
                        }
                    }
                }
            }
            g_cp.mark("pre_ecs");
            { GWS_PROFILE_ZONE("ecs_sync");
              ecs_bridge.sync_and_run(editor_scene.GetScene()); }
            { GWS_PROFILE_ZONE("gameplay_tick");   // G0: effects/abilities/triggers/timers/events
              const auto* pm = editor_state.scene_playback_manager.get();
              ecs_bridge.update_gameplay(pm && pm->IsPlaying(), pm && (pm->IsPaused() || pm->IsGamePaused()), delta_time); }

            // Scene logic graph: start/stop with Play, and feed key presses to
            // On Key nodes while playing. An online game that goes on to its next
            // scene has that scene's graph: it starts when it is not running.
            {
                const bool logic_playing = editor_state.scene_playback_manager &&
                                           editor_state.scene_playback_manager->IsPlaying();
                if (logic_playing && !ecs_bridge.logic_running()) ecs_bridge.start_logic();
                if (!logic_playing && ecs_bridge.logic_running()) ecs_bridge.stop_logic();
                if (logic_playing && !editor_state.scene_playback_manager->IsPaused()) {
                    ecs_bridge.logic_tick(delta_time);   // On Tick / On Flag
                    static bool logic_prev_key[128] = {false};
                    const bool logic_input_focused =
                        editor_state.scene_playback_manager->HasInputFocus();
                    for (int k = 32; k < 97; ++k) {   // space..'`' (letters/digits/common)
                        // Treat focus loss like releasing every gameplay key.
                        // This stops held-key actions immediately and prevents
                        // any new OnKey event until the scene is clicked again.
                        const bool down = logic_input_focused &&
                                          glfwGetKey(glfw_window, k) == GLFW_PRESS;
                        if (down && !logic_prev_key[k]) ecs_bridge.logic_on_key(k);      // On Key
                        if (!down && logic_prev_key[k]) ecs_bridge.logic_on_key_up(k);   // On Key Up
                        logic_prev_key[k] = down;
                    }
                }
            }

            // Draw the gameplay UI (HUD + inventory/character/quest windows) for any
            // entity a script opened via "ui.*" intent tags. Scripts can't draw ImGui,
            // so they set the intent tags and the engine renders it here.
            schizo::editor::draw_gameplay_ui(ecs_bridge, editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying(),
                                             editor_state.viewport_image_min.x + 14.0f, editor_state.viewport_image_min.y + 14.0f);
            {
                // GWS_TEST_LOGIC_SCRIPT=<file>: open that logic script in the
                // editor panel at start-up, for screenshots and automation.
                static bool logic_script_env_done = false;
                if (!logic_script_env_done) {
                    logic_script_env_done = true;
                    // The graph editor's debugger names objects through the scene.
                    schizo::editor::set_logic_entity_namer([&editor_state](uint32_t id) {
                        auto sc = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr;
                        auto en = sc ? sc->GetEntityById(id) : nullptr;
                        return en ? en->GetName() : std::string();
                    });
                    if (const char* ls = std::getenv("GWS_TEST_LOGIC_SCRIPT")) {
                        schizo::editor::open_logic_script(ls, &editor_state.show_logic_script);
                        // GWS_TEST_LOGIC_BREAK=<node id>: a breakpoint on that
                        // node of its first graph.
                        if (const char* lb = std::getenv("GWS_TEST_LOGIC_BREAK"))
                            schizo::editor::add_logic_script_breakpoint(ls, 0, std::atoi(lb));
                    }
                    // GWS_TEST_WORLD=<preset index>: build that world preset (seed 7)
                    // beside whatever the scene has, and look at it from above.
                    if (const char* tw = std::getenv("GWS_TEST_WORLD")) {
                        if (auto ts = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr) {
                            const auto presets = schizo::scene::world_presets();
                            const auto& wp = presets[static_cast<size_t>(std::clamp(std::atoi(tw), 0, static_cast<int>(presets.size()) - 1))];
                            const schizo::scene::BuiltWorld bw = schizo::scene::build_world(*ts, wp, 7u,
                                (std::filesystem::temp_directory_path() / "gws_test_world").generic_string());
                            if (bw.terrain) {
                                bw.terrain->GetTransform()->SetWorldPosition(glm::vec3(0.0f, -0.5f, -wp.size * 0.5f - 40.0f));
                                // An overview -- unless GWS_TEST_CAMERA names the view (the world
                                // is built a few frames in, after that camera was set).
                                float v[6] = {};
                                const char* tc = std::getenv("GWS_TEST_CAMERA");
                                if (tc && std::sscanf(tc, "%f,%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6)
                                    editor_state.viewport_camera.FollowTarget(glm::vec3(v[3], v[4], v[5]),
                                                                              glm::vec3(v[0] - v[3], v[1] - v[4], v[2] - v[5]));
                                else
                                    editor_state.viewport_camera.FollowTarget(bw.terrain->GetTransform()->GetWorldPosition() + glm::vec3(0, wp.height * 0.3f, 0),
                                                                              glm::vec3(wp.size * 0.1f, wp.size * 0.42f, wp.size * 0.5f));
                            }
                            spdlog::info("[test] world '{}': {} rivers, {} lakes, {} objects", wp.name, bw.rivers, bw.lakes, bw.made.size());
                        }
                    }
                    // GWS_TEST_SELECT=<entity id>: that object selected, to look at
                    // its Inspector.
                    if (const char* sel = std::getenv("GWS_TEST_SELECT"))
                        editor_state.selected_entity_id = static_cast<decltype(editor_state.selected_entity_id)>(std::atoll(sel));
                    // GWS_TEST_TERRAIN_STACK=1: the first terrain selected, given a
                    // mountain, a crater and a road (0.9.24), the panel open.
                    if (std::getenv("GWS_TEST_TERRAIN_STACK"))
                        if (auto ts = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr)
                            for (const auto& te : ts->GetEntities())
                                if (auto ttc = te ? te->GetComponent<schizo::scene::TerrainComponent>() : nullptr) {
                                    editor_state.selected_entity_id = te->GetId();
                                    const float q = ttc->GetSize() * 0.25f;
                                    schizo::scene::TerrainStamp m;
                                    m.shape = schizo::scene::TerrainStamp::Mountain; m.x = -q * 0.5f; m.z = -q * 0.3f;
                                    m.radius = q * 0.8f; m.height = q * 0.35f; m.name = "Mountain";
                                    schizo::scene::TerrainStamp c;
                                    c.shape = schizo::scene::TerrainStamp::Crater; c.x = q * 0.9f; c.z = q * 0.2f;
                                    c.radius = q * 0.35f; c.height = q * 0.08f; c.name = "Crater";
                                    ttc->MutableStamps() = {m, c};
                                    schizo::scene::TerrainSpline r;
                                    r.kind = schizo::scene::TerrainSpline::Road; r.paint_layer = 1; r.name = "Road";
                                    r.points = {glm::vec4(-q * 1.6f, q * 0.9f, ttc->SampleHeightLocal(-q * 1.6f, q * 0.9f), 2.5f),
                                                glm::vec4(0.0f, q * 0.6f, ttc->SampleHeightLocal(0, q * 0.6f), 2.5f),
                                                glm::vec4(q * 1.5f, q * 1.1f, ttc->SampleHeightLocal(q * 1.5f, q * 1.1f), 2.5f)};
                                    ttc->MutableSplines() = {r};
                                    ttc->MarkStackDirty();
                                    schizo::scene::rebuild_terrain_stack(*ttc);
                                    editor_state.test_open_stack_panel = true;
                                    break;
                                }
                    // GWS_TEST_TERRAIN_TOOL=sculpt|paint|water|foliage|biome: the first terrain
                    // selected with that tool on, to look at the viewport toolbar.
                    if (const char* tt = std::getenv("GWS_TEST_TERRAIN_TOOL"))
                        if (auto ts = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr)
                            for (const auto& te : ts->GetEntities())
                                if (te && te->GetComponent<schizo::scene::TerrainComponent>()) {
                                    editor_state.selected_entity_id   = te->GetId();
                                    const std::string tool = tt;
                                    editor_state.terrain_tool = tool == "sculpt" ? TerrainTool::Sculpt : tool == "paint" ? TerrainTool::Paint
                                                              : tool == "water" ? TerrainTool::Water : tool == "foliage" ? TerrainTool::Foliage
                                                              : tool == "biome" ? TerrainTool::Biome : TerrainTool::None;
                                    if (const char* wm = std::getenv("GWS_TEST_WATER_MODE")) editor_state.water_mode = std::atoi(wm);
                                    if (const char* ov = std::getenv("GWS_TEST_TERRAIN_OVERLAY"))   // 1 slope, 2 lines, 3 both
                                        editor_state.terrain_overlay_bits = std::atoi(ov);
                                    break;
                                }
                    // GWS_TEST_TERRAIN_GEN=<seed>: generated, eroded hills on the
                    // scene's first terrain, to look at the whole-terrain tools.
                    if (const char* tg = std::getenv("GWS_TEST_TERRAIN_GEN")) {
                        if (auto ts = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr)
                            for (const auto& te : ts->GetEntities())
                                if (auto tcomp = te ? te->GetComponent<schizo::scene::TerrainComponent>() : nullptr) {
                                    schizo::scene::generate_terrain_noise(*tcomp, 35.0f, tcomp->GetSize() * 0.25f,
                                                                          static_cast<uint32_t>(std::atoi(tg)));
                                    schizo::scene::erode_terrain(*tcomp, 40, 0.9f);
                                    // GWS_TEST_FOLIAGE=1: a forest, a meadow and rocks on them.
                                    if (std::getenv("GWS_TEST_FOLIAGE")) {
                                        auto fol = te->GetComponent<schizo::scene::FoliageComponent>();
                                        if (!fol) fol = te->AddComponent<schizo::scene::FoliageComponent>();
                                        auto& ls = fol->MutableLayers();
                                        schizo::scene::FoliageLayer trees;
                                        trees.density = 1.5f;
                                        trees.rule.enabled = true;
                                        trees.rule.max_slope = 28.0f;
                                        trees.rule.noise = 0.6f;
                                        trees.rule.noise_scale = 40.0f;
                                        ls.push_back(trees);
                                        schizo::scene::FoliageLayer broad = trees;
                                        broad.kind = schizo::scene::FoliageKind::Broadleaf;
                                        broad.color_a = glm::vec3(0.26f, 0.42f, 0.14f);
                                        broad.seed = 5;
                                        broad.density = 0.8f;
                                        ls.push_back(broad);
                                        schizo::scene::FoliageLayer grass;
                                        grass.kind = schizo::scene::FoliageKind::Grass;
                                        grass.size = 0.7f; grass.density = 80.0f; grass.draw_distance = 80.0f;
                                        grass.align_to_slope = true; grass.color_a = glm::vec3(0.27f, 0.45f, 0.15f); grass.seed = 9;
                                        ls.push_back(grass);
                                        schizo::scene::FoliageLayer rocks;
                                        rocks.kind = schizo::scene::FoliageKind::Rock;
                                        rocks.size = 1.2f; rocks.density = 0.6f; rocks.sink = 0.3f; rocks.align_to_slope = true;
                                        rocks.color_a = glm::vec3(0.45f, 0.43f, 0.40f); rocks.seed = 13;
                                        ls.push_back(rocks);
                                        // GWS_TEST_FOLIAGE=dense: 100,000 conifers over the whole
                                        // terrain, nothing else, seen from above -- the budget test.
                                        if (std::string(std::getenv("GWS_TEST_FOLIAGE")) == "dense") {
                                            ls.clear();
                                            schizo::scene::FoliageLayer many;
                                            many.density = 100000.0f * 100.0f / (tcomp->GetSize() * tcomp->GetSize());
                                            many.draw_distance = 2000.0f;
                                            ls.push_back(many);
                                            spdlog::info("[test] dense foliage: {:.2f} per 100 m2 over {:.0f} m", many.density, tcomp->GetSize());
                                        }
                                        // GWS_TEST_FOLIAGE_DENSITY=<x>: every layer's density times x
                                        // (the foliage benchmark's sparse / normal / 5x runs).
                                        if (const char* fd = std::getenv("GWS_TEST_FOLIAGE_DENSITY"))
                                            for (auto& l : ls) l.density *= std::max(0.01f, static_cast<float>(std::atof(fd)));
                                        // GWS_TEST_TREE_SHAPE=<angle>,<droop>,<crown start>: every tree
                                        // layer's crown (0.9.19), for the crown shape views.
                                        if (const char* ts = std::getenv("GWS_TEST_TREE_SHAPE")) {
                                            float sp = 1.0f, dr = 0.0f, cs = 1.0f, lf = 1.0f;
                                            std::sscanf(ts, "%f,%f,%f,%f", &sp, &dr, &cs, &lf);
                                            for (auto& l : ls) { l.branch_spread = sp; l.branch_droop = dr; l.crown_start = cs; l.leafiness = lf; }
                                        }
                                        // GWS_TEST_FOLIAGE=near: look from just above the ground.
                                        // GWS_TEST_FOLIAGE=overview: 20 m above the forest, looking down
                                        // across it; =eye: just over the canopy, a long level sightline -- the
                                        // views that show the far-tree switch (0.9.17).
                                        const std::string fmode = std::getenv("GWS_TEST_FOLIAGE");
                                        if (fmode == "overview" || fmode == "eye") {
                                            const glm::vec3 tb = te->GetTransform()->GetWorldPosition();
                                            const bool over = fmode == "overview";
                                            const glm::vec2 e(-90.0f, 80.0f), t(over ? -10.0f : 60.0f, over ? 0.0f : -60.0f);
                                            // eye: just over the canopy (3 m put it inside a crown), level.
                                            const float ey = tcomp->SampleHeightLocal(e.x, e.y) + (over ? 20.0f : 12.0f);
                                            const glm::vec3 eye = tb + glm::vec3(e.x, ey, e.y);
                                            const glm::vec3 at = over ? tb + glm::vec3(t.x, tcomp->SampleHeightLocal(t.x, t.y) + 3.0f, t.y)
                                                                      : eye + glm::vec3(150.0f, -6.0f, -140.0f);
                                            editor_state.viewport_camera.FollowTarget(at, eye - at);
                                        }
                                        if (std::string(std::getenv("GWS_TEST_FOLIAGE")) == "near") {
                                            const glm::vec3 tb = te->GetTransform()->GetWorldPosition();
                                            const float gy = tcomp->SampleHeightLocal(-40.0f, 30.0f);
                                            editor_state.viewport_camera.FollowTarget(tb + glm::vec3(-10.0f, gy + 1.0f, 0.0f),
                                                                                      glm::vec3(-30.0f, 4.0f, 30.0f));
                                        }
                                    }
                                    // GWS_TEST_BIOMES=1: four biomes on the hills, applied.
                                    if (std::getenv("GWS_TEST_BIOMES")) {
                                        auto bcm = te->GetComponent<schizo::scene::BiomeComponent>();
                                        if (!bcm) bcm = te->AddComponent<schizo::scene::BiomeComponent>();
                                        namespace sc = schizo::scene;
                                        sc::Biome low;   low.name = "Lowland";  low.max_height = 12.0f; low.ground_layer = 1;
                                        low.color = glm::vec3(0.55f, 0.80f, 0.35f);
                                        sc::Biome forest; forest.name = "Forest"; forest.min_height = 8.0f; forest.max_height = 26.0f; forest.ground_layer = 2;
                                        forest.color = glm::vec3(0.15f, 0.45f, 0.15f);
                                        sc::Biome high;  high.name = "Highland"; high.min_height = 24.0f; high.ground_layer = 3;
                                        high.color = glm::vec3(0.75f, 0.75f, 0.80f);
                                        low.foliage = {0.15f, 0.3f, 1.0f, 0.5f};
                                        forest.foliage = {1.0f, 1.0f, 0.3f, 0.3f};
                                        high.foliage = {0.05f, 0.0f, 0.1f, 1.0f};
                                        bcm->MutableBiomes() = {low, forest, high};
                                        uint64_t wk = 0;
                                        const auto wr = schizo::editor::biome_water_for(*ts, *te, wk);
                                        auto fol = te->GetComponent<schizo::scene::FoliageComponent>();
                                        // Plain colours per layer, so the biomes read in a screenshot:
                                        // lowland green, forest dark green, highland grey-white.
                                        const glm::vec4 layer_col[3] = {glm::vec4(0.35f, 0.55f, 0.20f, 1), glm::vec4(0.12f, 0.28f, 0.10f, 1),
                                                                        glm::vec4(0.72f, 0.72f, 0.74f, 1)};
                                        for (int li = 0; li < 3; ++li) {
                                            gws::assets::MaterialDesc md;
                                            md.name = "test_biome_layer" + std::to_string(li + 1);
                                            md.base_color = layer_col[li];
                                            md.roughness = 0.9f;
                                            const std::string mp = (std::filesystem::temp_directory_path() / (md.name + ".mat")).generic_string();
                                            if (gws::assets::save_material(mp, md)) tcomp->SetLayerMaterial(li + 1, mp);
                                        }
                                        const std::vector<float>& bmap = bcm->Map(*tcomp, wr, wk);
                                        sc::apply_biomes(*tcomp, bcm->Biomes(), bmap, fol.get());
                                        int share[3] = {0, 0, 0}, none = 0;
                                        const float th = tcomp->GetSize() * 0.5f;
                                        for (int bz = 0; bz < 64; ++bz)
                                            for (int bx = 0; bx < 64; ++bx) {
                                                const int d = bcm->DominantAt(*tcomp, -th + (bx + 0.5f) / 64.0f * 2.0f * th,
                                                                              -th + (bz + 0.5f) / 64.0f * 2.0f * th);
                                                if (d >= 0 && d < 3) ++share[d]; else ++none;
                                            }
                                        spdlog::info("[test] biomes: lowland {}, forest {}, highland {}, none {} (of 4096 spots)",
                                                     share[0], share[1], share[2], none);
                                    }
                                    // GWS_TEST_TERRAIN_RIVER=1: let water out at the highest
                                    // point, carve it, show it, and look at it from above.
                                    if (std::getenv("GWS_TEST_TERRAIN_RIVER")) {
                                        const glm::vec3 tb = te->GetTransform()->GetWorldPosition();
                                        const int tn = tcomp->VertsPerSide();
                                        size_t top = 0;
                                        for (size_t hi = 0; hi < tcomp->Heights().size(); ++hi)
                                            if (tcomp->Heights()[hi] > tcomp->Heights()[top]) top = hi;
                                        const float th = tcomp->GetSize() * 0.5f;
                                        const float sx = -th + static_cast<float>(top % tn) * tcomp->CellSize();
                                        const float sz = -th + static_cast<float>(top / tn) * tcomp->CellSize();
                                        schizo::scene::WaterRun trun = schizo::scene::trace_water(*tcomp, sx, sz);
                                        schizo::scene::carve_river(*tcomp, trun, 2.5f, 1.5f);
                                        int wi = 0;
                                        for (const auto& s : schizo::scene::river_surfaces(trun, 2.5f, 1.0f, 0.6f, 240)) {
                                            auto w = ts->CreateEntity("TestRiver " + std::to_string(++wi));
                                            w->GetTransform()->SetWorldPosition(tb + glm::vec3(s.x, s.level, s.z));
                                            if (auto wc = w->AddComponent<schizo::scene::WaterComponent>()) {
                                                wc->SetSize(glm::vec2(s.size_x, s.size_z));
                                                wc->SetWaveHeight(0.02f);
                                                wc->SetClarity(1.5f);
                                            }
                                        }
                                        spdlog::info("[test] river: {} points, {} lakes, {} surfaces, edge={} ", trun.river.size(),
                                                     trun.lakes.size(), wi, trun.reached_edge);
                                        const glm::vec3 mid = tb + glm::vec3(0.0f, 10.0f, 0.0f);
                                        editor_state.viewport_camera.FollowTarget(mid, glm::vec3(tcomp->GetSize() * 0.15f, tcomp->GetSize() * 0.55f, tcomp->GetSize() * 0.45f));
                                    }
                                    break;
                                }
                    }
                    // GWS_TEST_TERRAIN_LAYERS8=1 (0.9.23): every terrain gets
                    // eight plain-coloured layers and a band of each across it, so a
                    // screenshot shows whether layers 4-7 (the second splat) render.
                    // Bands left to right: grey, red, green, blue | yellow, magenta,
                    // cyan, white.
                    if (std::getenv("GWS_TEST_TERRAIN_LAYERS8")) {
                        if (auto ts = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr)
                            for (const auto& te : ts->GetEntities())
                                if (auto tcomp = te ? te->GetComponent<schizo::scene::TerrainComponent>() : nullptr) {
                                    const glm::vec4 col[schizo::scene::kTerrainLayers] = {
                                        glm::vec4(0.4f, 0.4f, 0.4f, 1), glm::vec4(0.8f, 0.1f, 0.1f, 1),
                                        glm::vec4(0.1f, 0.7f, 0.1f, 1), glm::vec4(0.1f, 0.2f, 0.8f, 1),
                                        glm::vec4(0.9f, 0.85f, 0.1f, 1), glm::vec4(0.8f, 0.1f, 0.8f, 1),
                                        glm::vec4(0.1f, 0.8f, 0.8f, 1), glm::vec4(0.95f, 0.95f, 0.95f, 1)};
                                    for (int li = 0; li < schizo::scene::kTerrainLayers; ++li) {
                                        gws::assets::MaterialDesc md;
                                        md.name = "test_layers8_" + std::to_string(li);
                                        md.base_color = col[li];
                                        md.roughness = 0.9f;
                                        const std::string mp = (std::filesystem::temp_directory_path() / (md.name + ".mat")).generic_string();
                                        if (gws::assets::save_material(mp, md)) tcomp->SetLayerMaterial(li, mp);
                                    }
                                    const float sz = tcomp->GetSize(), half = sz * 0.5f, band = sz / schizo::scene::kTerrainLayers;
                                    for (int li = 0; li < schizo::scene::kTerrainLayers; ++li)
                                        for (float z = -half; z <= half; z += band * 0.25f)
                                            tcomp->PaintSplatLocal(-half + (li + 0.5f) * band, z, band * 0.5f, li, 1.0f, 0.0f);
                                    tcomp->MarkSplatDirty();
                                    spdlog::info("[test] eight layers painted on '{}', upper layers used: {}", te->GetName(), tcomp->UsesUpperLayers());
                                }
                    }
                    // GWS_TEST_SCRIPT_ENTITY=<file>: an object with that script,
                    // selected, so the Inspector's Script section is on screen.
                    if (const char* se = std::getenv("GWS_TEST_SCRIPT_ENTITY")) {
                        if (auto ts = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr) {
                            auto te = ts->CreateEntity("ScriptTest");
                            te->AddComponent<schizo::scene::ScriptComponent>(std::string(se));
                            editor_state.selected_entity_id = te->GetId();
                        }
                    }
                }
            }
            if (editor_state.show_logic_script)
                schizo::editor::draw_logic_script_panel(&editor_state.show_logic_script);
            if (editor_state.show_logic_graph)
                schizo::editor::draw_logic_graph_panel(
                    ecs_bridge, &editor_state.show_logic_graph,
                    &editor_state.logic_edits,
                    [&editor_state, &ecs_bridge](const schizo::editor::CoalescedEdit& e) {
                        PushLogicGraphCommand(editor_state, &ecs_bridge, e);
                    });

            switch (std::exchange(editor_state.file_key, EditorState::FileKey::None)) {
                case EditorState::FileKey::Save:   SaveCurrentScene(editor_state, glfw_window); break;
                case EditorState::FileKey::SaveAs: SaveSceneAs(editor_state, glfw_window); break;
                case EditorState::FileKey::New:    NewScene(editor_state); break;
                case EditorState::FileKey::Open:   OpenSceneFromDialog(editor_state); break;
                case EditorState::FileKey::None:   break;
            }
            editor_state.unsaved_question.frame();   // last: it may put another scene in this one's place
            AutosaveFrame(editor_state);

            // Synthetic sculpt for --stress-terrain-edit. Mirrors what the real
            // brush does: touch a small patch of heights, then report the rect
            // so only those chunks rebuild. Deliberately placed right before
            // build_draw_items, exactly where a real stroke lands.
            if (stress_edit) {
                GWS_PROFILE_ZONE("stress_terrain_edit");
                if (frame_count % 120 == 0)
                    gws::diag::breadcrumb("stress terrain edit frame " +
                                          std::to_string(frame_count));
                if (auto sc = editor_scene.GetScene()) {
                    for (const auto& ent : sc->GetEntities()) {
                        if (!ent) continue;
                        auto tc = ent->GetComponent<schizo::scene::TerrainComponent>();
                        if (!tc) continue;
                        const int n  = tc->VertsPerSide();
                        const int cx = n / 2, cz = n / 2, rc = 6;
                        auto& H = tc->MutableHeights();
                        const float amp = 0.01f * static_cast<float>((frame_count % 20) + 1);
                        for (int iz = cz - rc; iz <= cz + rc; ++iz)
                            for (int ix = cx - rc; ix <= cx + rc; ++ix)
                                if (ix >= 0 && iz >= 0 && ix < n && iz < n)
                                    H[static_cast<size_t>(iz) * n + ix] = amp;
                        tc->MarkDirtyRect(cx - rc, cz - rc, cx + rc, cz + rc);
                        break;
                    }
                }
            }

            g_cp.mark("pre_build");
            // F8: nothing shows the 3D image this frame (Viewport panel closed,
            // collapsed or behind another tab, and not game-window mode), so
            // the scene is not rendered at all: no draw lists, no culling, no
            // GPU passes. Simulation, scripts, audio and the UI all still run.
            // It used to render the whole frame for nobody.
            const bool render_scene = editor_state.viewport_drawn || game_window_mode;
            if (!render_scene) {
                opaque_draws.clear();
                transparent_draws.clear();
            } else
            { GWS_PROFILE_ZONE("build_draw_items");
              schizo::editor::build_draw_items(
                  editor_scene.GetScene(), prim_cache, mat_cache, asset_cache,
                  terrain_cache, terrain_gpu_cache, &device, mat_layout, mat_pool,
                  opaque_draws, transparent_draws, &texture_manager, &ecs_bridge,
                  &material_assets, terrain_mat_layout, terrain_mat_pool); }
            if (render_scene) {
                // Biome atmosphere: blend each biome's ambient light and fog in
                // by how much of it is under the camera. Fog is changed only
                // around its own pass (below) and put back after, so the
                // Post-Processing settings stay what the user set.
                {
                    float     amb_scale = 1.0f, fog_scale = 1.0f, fog_w = 0.0f;
                    glm::vec3 fog_col(0.0f);
                    if (auto bscene = editor_scene.GetScene()) {
                        for (const auto& te : bscene->EntitiesWithAny<schizo::scene::BiomeComponent>()) {
                            auto bc = te ? te->GetComponent<schizo::scene::BiomeComponent>() : nullptr;
                            auto tc = te ? te->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                            if (!bc || !tc || !te->IsActiveInHierarchy()) continue;
                            const glm::vec3 l = cam.position - te->GetTransform()->GetWorldPosition();
                            const float half = tc->GetSize() * 0.5f;
                            if (std::fabs(l.x) > half || std::fabs(l.z) > half) continue;
                            uint64_t wk = 0;
                            const auto wr = schizo::editor::biome_water_for(*bscene, *te, wk);
                            bc->Map(*tc, wr, wk);
                            const std::vector<float> w = bc->WeightsAt(*tc, l.x, l.z);
                            float a = 0.0f, f = 0.0f;
                            for (size_t b = 0; b < w.size(); ++b) {
                                const auto& bi = bc->Biomes()[b];
                                if (!bi.atmosphere) { a += w[b]; f += w[b]; continue; }
                                a += w[b] * bi.ambient_scale;
                                f += w[b] * bi.fog_scale;
                                fog_col += w[b] * bi.fog_color;
                                fog_w += w[b];
                            }
                            float claimed = 0.0f;
                            for (float x : w) claimed += x;
                            amb_scale = a + (1.0f - claimed);
                            fog_scale = f + (1.0f - claimed);
                            break;
                        }
                    }
                    static float applied_ambient = -1.0f;
                    const float want = l_cfg.global_ambient * amb_scale;
                    if (std::fabs(want - applied_ambient) > 1e-4f) {
                        lighting->set_ambient_light(want);
                        lighting->set_ibl_intensity(want * kIblShareOfAmbient);
                        applied_ambient = want;
                    }
                    biome_fog_scale = fog_scale;
                    biome_fog_weight = fog_w;
                    biome_fog_color = fog_w > 0.0f ? fog_col / fog_w : glm::vec3(0.0f);
                }

                // "biome.enter": the player walked into another biome (Play only).
                if (editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying()) {
                    if (auto* pl = editor_state.scene_playback_manager->GetPlayerEntity()) {
                        char  bname[64] = {};
                        float bw = 0.0f;
                        const int now = editor_state.script_api.biome_at
                                            ? editor_state.script_api.biome_at(editor_state.script_api.ctx, pl->GetId(), bname, sizeof bname, &bw)
                                            : -1;
                        if (now != editor_state.biome_last_seen) {
                            if (now >= 0 && editor_state.biome_last_seen != -2) {
                                schizo::ecs::GameplayEvent ev;
                                ev.name = "biome.enter";
                                ev.param = bname;
                                ev.value = static_cast<float>(now);
                                ecs_bridge.events().publish(ev);
                            }
                            editor_state.biome_last_seen = now;
                        }
                    }
                } else {
                    editor_state.biome_last_seen = -2;
                }

                { GWS_PROFILE_ZONE("foliage_draws");
                  const auto fol_t0 = std::chrono::steady_clock::now();
                  foliage_renderer.distance_scale = render_settings.detail_distance;   // 0.9.5
                  foliage_renderer.voxel_switch_px   = ::gws::live::float_or(::gws::live::FoliageVoxelPx, foliage_voxel_px_default);
                  foliage_renderer.voxel_start_scale = ::gws::live::float_or(::gws::live::FoliageVoxelStart, foliage_voxel_start_default);
                  foliage_renderer.near_detail_px    = ::gws::live::float_or(::gws::live::FoliageNearPx, foliage_near_px_default);
                  if (gpu_instances) gpu_instances->begin_frame(current_frame);
                  foliage_renderer.set_gpu(gpu_instances.get());
                  gpu_foliage_frame = gpu_instances != nullptr;
                  foliage_renderer.append(editor_scene.GetScene(), cam, prim_cache, mat_cache, asset_cache, &device,
                                          mat_layout, mat_pool, &texture_manager, opaque_draws,
                                          editor_state.material_assets);
                  g_foliage_cpu_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - fol_t0).count(); }
                if (editor_state.shot_effects.count())
                    editor_state.shot_effects.append(prim_cache, mat_cache, &device, mat_layout, mat_pool, &texture_manager, opaque_draws);
                static int foliage_log = 0;
                if (foliage_renderer.stats().instances && ++foliage_log % 120 == 0)
                    spdlog::debug("[foliage] {} cells, {} instances, {} draw items", foliage_renderer.stats().cells_seen,
                                  foliage_renderer.stats().instances, foliage_renderer.stats().draws);
            }

            // Reclaim GPU materials nothing has referenced for a while. No
            // device idle: the grace period is an order of magnitude longer than
            // frames-in-flight, which is the same guarantee at none of the cost.
            mat_cache.end_frame();

            // Material-graph preview (4.1). Terrain is excluded: it has its own
            // splat pipeline and a graph shader has nothing to say about it.
            if (editor_state.material_preview &&
                editor_state.material_pipeline != VK_NULL_HANDLE)
                for (auto& d : opaque_draws)
                    if (!d.is_terrain) d.use_graph_material = true;

            // Add the skinned test rig to the opaque list (drawn + shadowed).
            // Its vertex buffer was already skinned above; the bind-pose bounds
            // are conservative for culling.
            if (anim_demo && anim_demo->enabled())
                opaque_draws.push_back(anim_demo->draw_item());
            // Per-entity skinned characters join the lists like any other draw, so
            // they get culling, shadows and the G-buffer for free.
            // The actors were found (and skinned) by the scan before recording.
            static std::vector<gws::renderer::gpu::DrawItem> shadow_only_draws;
            shadow_only_draws.clear();
            if (imported_actor)
                imported_actor->add_draws({}, opaque_draws, transparent_draws, shadow_only_draws);
            const bool keep_near_clip = ::gws::live::on(::gws::live::KeepNearClip);   // A/B
            for (auto* a : frame_skinned)
                a->add_draws({.only_shadow = fp_hidden_actors.count(a) != 0,
                              .no_shadow   = no_shadow_actors.count(a) != 0,
                              .near_eye    = view_actors.count(a) != 0 && !keep_near_clip},
                             opaque_draws, transparent_draws, shadow_only_draws);

            // DDGI grid auto-fit: enclose the scene's world AABB (from the
            // opaque draw list) with the fixed probe grid so probes actually
            // cover the geometry. Runs on first enable / "Fit to scene". A
            // grid that doesn't fit is the #1 reason DDGI looks flat or wrong.
            if (ddgi && ddgi_autofit_pending && !opaque_draws.empty()) {
                glm::vec3 mn( std::numeric_limits<float>::infinity());
                glm::vec3 mx(-std::numeric_limits<float>::infinity());
                for (const auto& d : opaque_draws) {
                    if (!d.mesh) continue;
                    const auto& lb = d.mesh->bounding_box();
                    for (int c = 0; c < 8; ++c) {
                        const glm::vec4 corner((c & 1) ? lb.max.x : lb.min.x,
                                               (c & 2) ? lb.max.y : lb.min.y,
                                               (c & 4) ? lb.max.z : lb.min.z, 1.0f);
                        const glm::vec3 w = glm::vec3(d.model * corner);
                        mn = glm::min(mn, w);
                        mx = glm::max(mx, w);
                    }
                }
                if (mn.x <= mx.x) {
                    auto& gc = ddgi->mutable_config();
                    const glm::vec3 pad = (mx - mn) * 0.06f + glm::vec3(0.75f);
                    const glm::vec3 lo  = mn - pad, hi = mx + pad;
                    const glm::vec3 ext = glm::max(hi - lo, glm::vec3(1.0f));
                    const glm::vec3 div =
                        glm::max(glm::vec3(gc.counts) - glm::vec3(1.0f), glm::vec3(1.0f));
                    gc.origin       = lo;
                    gc.spacing      = ext / div;
                    gc.max_ray_dist = glm::length(ext) * 1.1f;  // reach across the scene
                    ddgi_autofit_pending = false;
                    spdlog::info("DDGI: grid fit to AABB ({:.1f},{:.1f},{:.1f})..({:.1f},{:.1f},{:.1f}), "
                                 "spacing ({:.2f},{:.2f},{:.2f})",
                                 lo.x, lo.y, lo.z, hi.x, hi.y, hi.z,
                                 gc.spacing.x, gc.spacing.y, gc.spacing.z);
                }
            }

            if (!ecs_shadow_logged && ecs_bridge.entity_count() > 0) {
                spdlog::info("ECS shadow live: {} entities synced, {} LocalToWorld "
                             "computed (parallel TRS + hierarchy), {}/{} matrices "
                             "match OOP world -> {}",
                             ecs_bridge.entity_count(), ecs_bridge.matrices_written(),
                             ecs_bridge.full_verified(), ecs_bridge.full_checked(),
                             (ecs_bridge.full_verified() == ecs_bridge.full_checked())
                                 ? "OK" : "MISMATCH");
                ecs_shadow_logged = true;
            }
            if (!ecs_persist_logged && ecs_bridge.reused() > 0) {
                spdlog::info("ECS persistent handles: {} reused, {} created, {} "
                             "destroyed this frame -> stable identity across frames",
                             ecs_bridge.reused(), ecs_bridge.created(),
                             ecs_bridge.destroyed());
                ecs_persist_logged = true;
            }
            // GWS_SELF_CHECKS=1 only (0.9.36): with its 100,000-entity benchmark
            // it was ~20 ms of every start's first frame.
            if (!ecs_snapshot_logged && ecs_bridge.entity_count() > 0 && ::gws::live::on(::gws::live::SelfChecks)) {
                GWS_PROFILE_ZONE("self_check.ecs");
                size_t snap_bytes = 0, reloaded = 0;
                const bool snap_ok = ecs_bridge.snapshot_selfcheck(snap_bytes, reloaded);
                spdlog::info("ECS snapshot self-check: {} entities -> {} bytes -> "
                             "reloaded {} -> {}",
                             ecs_bridge.entity_count(), snap_bytes, reloaded,
                             snap_ok ? "OK" : "FAIL");

                // Stage 1.4 draw submission: real scene drawables from the ECS,
                // plus the 100k single-parallel-pass acceptance benchmark.
                double scene_ms = 0.0, bench_ms = 0.0;
                const size_t scene_draws = ecs_bridge.collect_scene_draws(scene_ms);
                const size_t bench_draws =
                    schizo::editor::EcsSceneBridge::draw_benchmark(100000, bench_ms);
#ifdef NDEBUG
                const char* bench_verdict =
                    (bench_draws == 100000 && bench_ms < 16.0) ? "OK" : "SLOW";
#else
                const char* bench_verdict =
                    (bench_draws == 100000) ? "OK (unoptimized build; ~3.7ms at -O2)"
                                            : "FAIL";
#endif
                spdlog::info("ECS draw submission: scene {} draws ({:.3f} ms); "
                             "benchmark {} entities -> {} draws in one parallel "
                             "pass ({:.3f} ms) -> {}",
                             scene_draws, scene_ms, 100000, bench_draws, bench_ms,
                             bench_verdict);
                ecs_snapshot_logged = true;
            }

            // (WBOIT is order-independent — no need to back-to-front sort the
            // transparent list. The depth-weighted compositing in the shader
            // handles inter-fragment ordering even for intersecting meshes.)

            // Front-to-back sort of the opaque list (early-z: near objects
            // fill the depth buffer first, so far fragments fail the depth
            // test before shading — big win on overdraw-heavy scenes). Ties
            // broken by material so identical materials draw back-to-back
            // and the descriptor rebind count drops. The WBOIT transparent
            // list is order-independent — left untouched.
            //
            // After the swap below, build_order_draws holds the same draws in
            // the order they were built -- stable from frame to frame, where
            // the sorted order changes whenever the camera moves. The RT scene
            // takes that one, so an unchanged scene lets it skip its rebuild.
            static std::vector<gws::renderer::gpu::DrawItem> build_order_draws;
            {
                GWS_PROFILE_ZONE("draw_sort");
                const size_t n = opaque_draws.size();
                // Scratch persists, like the draw lists: these were three more
                // scene-sized allocations a frame, and the swap below handed
                // opaque_draws a brand-new 2 MB buffer every frame -- so making
                // the list itself persistent would have saved nothing. With
                // `sorted` persistent too, the swap trades two long-lived
                // buffers and nothing is allocated in steady state.
                static std::vector<float>    depth_key;
                static std::vector<uint64_t> tie_key;
                static std::vector<uint32_t> order;
                static gws::renderer::gpu::DrawOrderScratch order_scratch;
                std::vector<gws::renderer::gpu::DrawItem>& sorted = build_order_draws;
                depth_key.resize(n);
                tie_key.resize(n);
                // Depths on the job system above a few thousand draws: each is
                // two matrix-vector products on a draw whose mesh may not be
                // in cache. The order itself is a radix sort (draw_order.h),
                // which replaced a std::sort comparing floats through an index
                // -- same order, ties still broken by material.
                auto depth_of = [&](size_t i) {
                    const auto& d = opaque_draws[i];
                    const glm::vec3 c = d.mesh
                        ? glm::vec3(d.model * glm::vec4(d.mesh->bounding_box().center(), 1.0f))
                        : glm::vec3(d.model[3]);
                    depth_key[i] = -(cam.view * glm::vec4(c, 1.0f)).z;  // + = in front
                    tie_key[i]   = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(d.material));
                };
                std::optional<gws::profile::ScopedZone> lap_; lap_.emplace("sort.depth");
                auto& sort_js = gws::jobs::JobSystem::instance();
                if (sort_js.initialized() && n >= 2048)
                    sort_js.parallel_for(0, n, [&depth_of](size_t i) { depth_of(i); });
                else
                    for (size_t i = 0; i < n; ++i) depth_of(i);
                lap_.reset(); lap_.emplace("sort.radix");
                gws::renderer::gpu::front_to_back_order(depth_key.data(), tie_key.data(), n,
                                                        order, order_scratch);
                lap_.reset(); lap_.emplace("sort.gather");
                // The gather writes each slot exactly once from a distinct
                // source, so it goes wide too: a random-access copy of the
                // whole list (~1.9 MB at 20k) was 0.3-0.5 ms on one thread.
                sorted.resize(n);   // persistent: no construction in steady state
                if (sort_js.initialized() && n >= 2048)
                    sort_js.parallel_for(0, n, [&](size_t k) { sorted[k] = opaque_draws[order[k]]; });
                else
                    for (size_t k = 0; k < n; ++k) sorted[k] = opaque_draws[order[k]];
                opaque_draws.swap(sorted);
            }

            // HZB occlusion test for the opaque draw list — projects each
            // entity's world-space AABB into NDC and compares against the
            // CPU-side HZB from the previous frame. Filtering happens HERE
            // (indices line up with opaque_draws) — the render graph no
            // longer applies was_visible() itself, because it frustum-culls
            // its copy first and the shifted indices read the wrong draw's
            // visibility (the old "random objects disappear" bug).
            // Persistent, like the other per-frame draw lists (see opaque_draws).
            static std::vector<gws::renderer::gpu::DrawItem> geometry_draws;
            geometry_draws.clear();
            bool hzb_did_filter = false;
            if (hzb_culler) {
                GWS_PROFILE_ZONE("hzb_cull");
                // Per-draw world-space AABB build — embarrassingly parallel
                // (each task writes only its own index), so it runs on the
                // job system. The scratch arrays come from the per-frame
                // FrameAllocator (transient, reset next frame) — this is the
                // first real allocation served by it live, alongside the
                // first per-frame parallel workload.
                std::optional<gws::profile::ScopedZone> lap_; lap_.emplace("hzb.aabb");
                const size_t draw_n = opaque_draws.size();
                glm::vec3* aabb_mins = draw_n ? frame_allocator.alloc_array<glm::vec3>(draw_n) : nullptr;
                glm::vec3* aabb_maxs = draw_n ? frame_allocator.alloc_array<glm::vec3>(draw_n) : nullptr;
                if (draw_n && aabb_mins && aabb_maxs)
                gws::jobs::JobSystem::instance().parallel_for(0, draw_n, [&](size_t i) {
                    const auto& d = opaque_draws[i];
                    if (!d.mesh) {
                        aabb_mins[i] = glm::vec3(0.0f);
                        aabb_maxs[i] = glm::vec3(0.0f);
                        return;
                    }
                    const auto& local = d.mesh->bounding_box();
                    glm::vec3 wmin( std::numeric_limits<float>::infinity());
                    glm::vec3 wmax(-std::numeric_limits<float>::infinity());
                    for (int c = 0; c < 8; ++c) {
                        glm::vec4 corner(
                            (c & 1) ? local.max.x : local.min.x,
                            (c & 2) ? local.max.y : local.min.y,
                            (c & 4) ? local.max.z : local.min.z,
                            1.0f);
                        glm::vec3 w = glm::vec3(d.model * corner);
                        wmin = glm::min(wmin, w);
                        wmax = glm::max(wmax, w);
                    }
                    aabb_mins[i] = wmin;
                    aabb_maxs[i] = wmax;
                });
                // Which pyramid: last frame's if the GPU has finished it, else
                // the one before (finished: its fence was waited on at the top
                // of this frame -- its slot is this frame's, rewritten only
                // after this read).
                constexpr uint32_t kSlots = VulkanHzbCuller::kReadbackSlots;
                const uint32_t slot_now  = current_frame % kSlots;
                const uint32_t slot_last = ((current_frame + kMaxFrames - 1) % kMaxFrames) % kSlots;
                int use_slot = -1;
                if (hzb_slots[slot_last].valid &&
                    vkGetFenceStatus(device.get_device(), frame_fences[(current_frame + kMaxFrames - 1) % kMaxFrames]) == VK_SUCCESS)
                    use_slot = static_cast<int>(slot_last);
                else if (hzb_slots[slot_now].valid)
                    use_slot = static_cast<int>(slot_now);
                if (use_slot >= 0) hzb_culler->pull_readback(static_cast<uint32_t>(use_slot));
                // GWS_CULL_LOG: the boxes a frame culled, tested once its own
                // pyramid is read back (the same slot) against its OWN depth with
                // its own camera. One that tests visible there was culled though
                // nothing hid it: a draw missing from a frame it should have
                // been in -- the flicker a player sees.
                static std::vector<glm::vec3> fc_min[kSlots], fc_max[kSlots];
                static std::vector<uint8_t> fc_why[kSlots];
                static int fc_false = -1, fc_total = 0;
                static int fc_false_why[4] = {0, 0, 0, 0};
                fc_false = -1;
                fc_total = 0;
                for (int& v : fc_false_why) v = 0;
                if (::gws::live::on(::gws::live::CullLog) && use_slot >= 0) {
                    auto& mn = fc_min[use_slot];
                    auto& mx = fc_max[use_slot];
                    fc_total = static_cast<int>(mn.size());
                    if (!mn.empty()) {
                        hzb_culler->test_visibility(mn.data(), mx.data(), mn.size(), hzb_slots[static_cast<size_t>(use_slot)].vp,
                                                    &hzb_slots[static_cast<size_t>(use_slot)].vp);
                        fc_false = static_cast<int>(hzb_culler->get_visible_count());
                        for (size_t j = 0; j < mn.size(); ++j)
                            if (hzb_culler->was_visible(static_cast<uint32_t>(j))) ++fc_false_why[fc_why[use_slot][j] & 3];
                    } else fc_false = 0;
                    mn.clear();
                    mx.clear();
                    fc_why[use_slot].clear();
                }
                const HzbSlot* hs = use_slot >= 0 ? &hzb_slots[static_cast<size_t>(use_slot)] : nullptr;
                // Camera-motion gate: the pyramid is a frame or two old, so on
                // a cut or fast pan/rotation the test would falsely cull
                // objects the old depth never saw. Skip occlusion those
                // frames (frustum culling still applies).
                const glm::vec3 view_fwd = glm::normalize(
                    glm::vec3(-cam.view[0][2], -cam.view[1][2], -cam.view[2][2]));
                std::function<uint8_t(size_t)> hzb_streak_of_last = [](size_t) { return uint8_t(0); };
                const bool camera_moved_fast = hs != nullptr &&
                    (glm::length(cam.position - hs->pos) > 1.0f ||
                     glm::dot(view_fwd, hs->fwd) < 0.996f);
                if (hs != nullptr && !camera_moved_fast && hzb_culler->cpu_hzb_valid()) {
                    gpu_occlusion.depth  = hzb_culler->cpu_hzb().data();
                    gpu_occlusion.width  = hzb_culler->readback_width();
                    gpu_occlusion.height = hzb_culler->readback_height();
                    gpu_occlusion.view_proj = hs->vp;
                }

                if (draw_n && aabb_mins && aabb_maxs &&
                    hs != nullptr && !camera_moved_fast) {
                    // Test with the view-proj of the frame that BUILT the
                    // pyramid -- never the current camera.
                    lap_.reset(); lap_.emplace("hzb.test");
                    const glm::mat4 now_vp = cam.proj * cam.view;
                    hzb_culler->test_visibility(aabb_mins, aabb_maxs, draw_n, hs->vp, &now_vp);
                    lap_.reset(); lap_.emplace("hzb.filter");

                    // Filter with 2-frame hysteresis: only drop a draw that
                    // tested occluded two frames running. Keyed by mesh +
                    // submesh + quantized position (primitives SHARE Mesh
                    // objects across entities, so the mesh pointer alone
                    // would alias different instances).
                    auto draw_key = [](const gws::renderer::gpu::DrawItem& d) -> uint64_t {
                        uint64_t h = 1469598103934665603ull;
                        auto mix = [&h](uint64_t v) { h ^= v; h *= 1099511628211ull; };
                        mix(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(d.mesh)));
                        mix(d.submesh_index);
                        const glm::vec3 t = glm::vec3(d.model[3]);
                        mix(static_cast<uint64_t>(static_cast<int64_t>(t.x * 100.0f)));
                        mix(static_cast<uint64_t>(static_cast<int64_t>(t.y * 100.0f)));
                        mix(static_cast<uint64_t>(static_cast<int64_t>(t.z * 100.0f)));
                        return h;
                    };
                    geometry_draws.reserve(draw_n);
                    // Each draw's decision (visible, or its occluded streak and
                    // key) reads only that draw and last frame's streak table,
                    // so it is made in parallel; the order-preserving copy and
                    // the new streak table stay serial.
                    static std::vector<uint8_t>  hzb_streak_of;   // 0 = visible this frame
                    hzb_streak_of_last = [](size_t i) { return i < hzb_streak_of.size() ? hzb_streak_of[i] : uint8_t(0); };
                    static std::vector<uint64_t> hzb_key_of;
                    hzb_streak_of.resize(draw_n);
                    hzb_key_of.resize(draw_n);
                    auto decide = [&](size_t i) {
                        if (hzb_culler->was_visible(static_cast<uint32_t>(i))) {
                            hzb_streak_of[i] = 0;
                            return;
                        }
                        const uint64_t key = draw_key(opaque_draws[i]);
                        const uint8_t prev = hzb_occluded_streak.get(key);   // read-only: safe in parallel
                        hzb_key_of[i]    = key;
                        hzb_streak_of[i] = static_cast<uint8_t>(prev + 1);   // 1..9
                    };
                    auto& hzb_js = gws::jobs::JobSystem::instance();
                    if (hzb_js.initialized() && draw_n >= 2048)
                        hzb_js.parallel_for(0, draw_n, [&decide](size_t i) { decide(i); });
                    else
                        for (size_t i = 0; i < draw_n; ++i) decide(i);
                    // Draws sharing a key get the same streak (same previous
                    // value), so a later put of the same key changes nothing.
                    hzb_next_streak.reset(draw_n - hzb_culler->get_visible_count());
                    for (size_t i = 0; i < draw_n; ++i) {
                        const uint8_t streak = hzb_streak_of[i];
                        if (streak != 0)
                            hzb_next_streak.put(hzb_key_of[i], std::min<uint8_t>(streak, 8));
                        if (streak < 2) geometry_draws.push_back(opaque_draws[i]);
                    }
                    std::swap(hzb_occluded_streak, hzb_next_streak);
                    hzb_did_filter = true;
                } else {
                    // No trustworthy pyramid this frame — everything visible,
                    // and streaks reset so nothing is culled on stale data.
                    hzb_occluded_streak.clear();
                }

                // GWS_CULL_LOG=1: each frame's occlusion decision, one line (what
                // a flicker hunt needs without capturing frames, which waits
                // for the GPU and so hides anything timing-dependent).
                const bool cull_log = ::gws::live::on(::gws::live::CullLog);
                rec_now.draws = static_cast<uint32_t>(draw_n);
                rec_now.drawn = static_cast<uint32_t>(hzb_did_filter ? geometry_draws.size() : draw_n);
                rec_now.pyramid = use_slot;
                rec_now.fast = camera_moved_fast;
                rec_now.cam[0] = cam.position.x; rec_now.cam[1] = cam.position.y; rec_now.cam[2] = cam.position.z;
                rec_now.cam[3] = view_fwd.x; rec_now.cam[4] = view_fwd.y; rec_now.cam[5] = view_fwd.z;
                if (flicker.enabled() && !cull_log) {
                    for (uint32_t& v : rec_now.why) v = 0;
                    if (hzb_did_filter)
                        for (size_t i = 0; i < draw_n; ++i)
                            if (hzb_streak_of_last(i) >= 2) ++rec_now.why[hzb_culler->cull_reason(static_cast<uint32_t>(i)) & 3];
                }
                if (cull_log) {
                    uint32_t why[4] = {0, 0, 0, 0};
                    if (hzb_did_filter)
                        for (size_t i = 0; i < draw_n; ++i)
                            if (hzb_streak_of_last(i) >= 2) {
                                ++why[hzb_culler->cull_reason(static_cast<uint32_t>(i)) & 3];
                                // only the ones in THIS frame's view count (the frustum
                                // test is loose at the corners)
                                fc_min[slot_now].push_back(aabb_mins[i]);
                                fc_max[slot_now].push_back(aabb_maxs[i]);
                                fc_why[slot_now].push_back(hzb_culler->cull_reason(static_cast<uint32_t>(i)));
                            }
                    spdlog::info("[cull] frame {} draws {} drawn {} pyramid {} moved_fast {} filtered {} culled off {} partly {} behind {} "
                                 "| an earlier frame: culled {} of them not hidden {} (off {} partly {} behind {}) | cam {:.4f} {:.4f} {:.4f} fwd {:.5f} {:.5f} {:.5f}",
                                 frame_count, draw_n, hzb_did_filter ? geometry_draws.size() : draw_n, use_slot, camera_moved_fast,
                                 hzb_did_filter, why[1], why[2], why[3], fc_total, fc_false, fc_false_why[1], fc_false_why[2], fc_false_why[3],
                                 cam.position.x, cam.position.y, cam.position.z, view_fwd.x, view_fwd.y, view_fwd.z);
                }

                // This frame's pyramid (built from THIS frame's depth, in the
                // geometry stage) goes to this frame's slot, with this camera.
                hzb_culler->set_write_slot(slot_now);
                hzb_slots[slot_now] = HzbSlot{cam.proj * cam.view, cam.position, view_fwd, true};
            }
            // The filtered list is handed over by swap: nothing reads
            // geometry_draws after this, and copying it into the graph was a
            // second 1.7 MB copy of what had just been built.
            if (hzb_did_filter) graph->swap_draw_items(geometry_draws);
            else                graph->set_draw_items(opaque_draws);

            // Sync the transparent pass's view of the dynamic light list each
            // frame so newly-added lights or removed lights take effect.
            if (transparent) {
                transparent->set_light_count(lighting->get_light_count());
            }

            // Combined caster list for the shadow stage: opaque + transparent.
            // Blend materials cast binarised shadows (cutoff=0.5 in their
            // emissive_factor.a). Cutout materials use their per-material
            // cutoff. Opaque materials' cutoff is 0 → no discard branch.
            // Persistent: a fresh 2 MB list every frame otherwise (see opaque_draws).
            // Filled at the shadow stage below: culled straight from the two
            // lists when light culling runs, instead of concatenating all of
            // them and then compacting.
            static std::vector<gws::renderer::gpu::DrawItem> shadow_draws;
            shadow_draws.clear();
            const auto concat_shadow_draws = [&]() {
                shadow_draws.clear();
                shadow_draws.reserve(opaque_draws.size() + transparent_draws.size());
                shadow_draws.insert(shadow_draws.end(), opaque_draws.begin(), opaque_draws.end());
                shadow_draws.insert(shadow_draws.end(), transparent_draws.begin(), transparent_draws.end());
                shadow_draws.insert(shadow_draws.end(), shadow_only_draws.begin(), shadow_only_draws.end());
            };

            // Stage 6: drive per-entity AudioSource/AudioListener components.
            // The listener defaults to the editor camera (basis from the view
            // matrix rows: right/up/-forward in world) when no AudioListener
            // entity is active.
            if (audio.running()) {
                const glm::mat3 r(cam.view);
                gws::audio::Listener cam_lis;
                cam_lis.position    = cam.position;
                cam_lis.forward     = -glm::vec3(r[0][2], r[1][2], r[2][2]);
                cam_lis.up          =  glm::vec3(r[0][1], r[1][1], r[2][1]);
                cam_lis.master_gain = 1.0f;

                const bool play_mode = editor_state.scene_playback_manager &&
                                       editor_state.scene_playback_manager->IsPlaying();
                auto scene_for_audio = editor_state.editor_scene->GetScene();
                // No occlusion in edit mode (scene colliders aren't in a physics
                // world here). Play-mode scene occlusion is a follow-up.
                audio_driver.update(scene_for_audio.get(), cam_lis, nullptr, delta_time, play_mode);
            }

            // N5 frame capture: when armed (from the Performance overlay),
            // snapshot this frame's per-stage submission lists. One-shot + a
            // single bool test when not armed, so it's free on normal frames.
            {
                auto& fc = gws::profile::FrameCapture::instance();
                if (fc.begin(frame_count)) {
                    const auto cap_list =
                        [&](const char* pass,
                            const std::vector<gws::renderer::gpu::DrawItem>& list) {
                            for (const auto& di : list) {
                                gws::profile::CapturedDraw d;
                                d.pass    = pass;
                                d.submesh = di.submesh_index;
                                d.blend   = di.is_blend;
                                char id[32];
                                std::snprintf(id, sizeof id, "mesh@%p",
                                              static_cast<const void*>(di.mesh));
                                d.label = id;
                                if (di.mesh) {
                                    d.vertices = di.mesh->vertex_count();
                                    const auto& subs = di.mesh->submeshes();
                                    d.indices = (di.submesh_index < subs.size())
                                        ? subs[di.submesh_index].index_count()
                                        : di.mesh->index_count();
                                }
                                fc.add(std::move(d));
                            }
                        };
                    cap_list("Geometry",    opaque_draws);
                    cap_list("Transparent", transparent_draws);
                    concat_shadow_draws();   // the caster list before light culling
                    cap_list("Shadow",      shadow_draws);
                    fc.end();
                    spdlog::info("[frame-capture] frame {} -> {} draws, {} triangles",
                                 frame_count, fc.last().draw_count(), fc.last().total_triangles());
                }
            }

            // Indirect draws (3.2): reset the command list and hand it to the
            // G-Buffer, or clear the hook so it takes the direct path. Set every
            // frame so the toggle takes effect immediately rather than at the
            // next restart -- comparing the two paths is the point.
            const bool no_indirect = ::gws::live::on(::gws::live::NoIndirect);   // A/B: every draw direct
            if (indirect_draws && editor_state.use_indirect_draws && !no_indirect) {
                indirect_draws->begin_frame();
                g_buffer->set_indirect_draws(indirect_draws.get());
            } else {
                g_buffer->set_indirect_draws(nullptr);
            }

            g_cp.mark("pre_record");
            if (span_pool) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, span_pool, current_frame * 6 + 2);
            gpu_zones.begin_frame(cmd, gpu_frame++);
            // The scene's pixels, for the tracking tool's overdraw (pixel shader runs per pixel).
            if (::gws::live::on(::gws::live::GpuStats))
                gws::trace::counter("gpu.scene_pixels", double(scene_w) * double(scene_h));
            // GWS_GPU_FRAME_ZONE=1: one zone round everything below -- the GPU's
            // whole frame, to tell untimed GPU work from the GPU waiting idle.
            const bool frame_zone = ::gws::live::on(::gws::live::GpuFrameZone);
            if (frame_zone) gpu_zones.begin_zone(cmd, "Frame (all)", /*count=*/false);
            graph->begin_frame(cmd);
            // F8: skipped entirely when nothing displays the scene (see
            // render_scene). The occlusion pyramid is then not rebuilt, so the
            // next rendered frame must not test against it.
            if (render_scene) {

                // RT scene update — build BLAS for any newly-seen meshes and
                // rebuild the TLAS with this frame's draw list. Has to happen
                // before any pass that wants to ray-query the TLAS, which
                // (starting in Phase 3) will be the Lighting stage. Phase 2
                // runs this for its own sake — verifies the AS builds work and
                // produces a log line per frame.
                // GWS_TEST_RT_AUDIT=1: what this frame would give the ray-traced
                // scene -- each draw with a non-finite, huge or collapsed transform
                // (a ray walking bounds made from those may not come back), named
                // once. Works with ray tracing off, so a scene that resets the GPU
                // with it on can be looked at safely.
                if (static const bool rt_audit = std::getenv("GWS_TEST_RT_AUDIT") != nullptr; rt_audit) {
                    static std::unordered_set<const void*> named;
                    static size_t last_count = 0;
                    size_t bad = 0, biggest = 0;
                    for (const auto& d : build_order_draws) {
                        if (!d.mesh) continue;
                        biggest = std::max<size_t>(biggest, d.mesh->vertex_count());
                        bool finite = true;
                        float big = 0.0f;
                        for (int c = 0; c < 4; ++c)
                            for (int r = 0; r < 4; ++r) {
                                finite = finite && std::isfinite(d.model[c][r]);
                                big = std::max(big, std::fabs(d.model[c][r]));
                            }
                        const float det = finite ? glm::determinant(glm::mat3(d.model)) : 0.0f;
                        if (finite && big < 1.0e6f && std::fabs(det) > 1.0e-9f) continue;
                        ++bad;
                        if (named.insert(d.mesh).second)
                            spdlog::warn("[test] rt-audit: frame {} draw with a {} transform (translation {:.4g} {:.4g} {:.4g}, "
                                         "det {:.3g}): {} vertices, casts shadow {}", frame_count,
                                         !finite ? "non-finite" : big >= 1.0e6f ? "huge" : "collapsed",
                                         d.model[3][0], d.model[3][1], d.model[3][2], det, d.mesh->vertex_count(), d.casts_shadow);
                    }
                    // The skinned characters' poses: a bone gone to NaN or far away skins
                    // the mesh into garbage the ray-traced scene is then built from.
                    for (auto* sa : frame_skinned) {
                        std::string which;
                        if (sa && !sa->pose_sane(&which)) {
                            static std::unordered_set<const void*> told;
                            if (told.insert(sa).second)
                                spdlog::warn("[test] rt-audit: frame {} '{}' has a bad pose: bone {}", frame_count, sa->name(), which);
                        }
                    }
                    if (build_order_draws.size() != last_count || bad) {
                        if (build_order_draws.size() != last_count)
                            spdlog::info("[test] rt-audit: frame {} {} draws, {} bad, largest mesh {} vertices", frame_count,
                                         build_order_draws.size(), bad, biggest);
                        last_count = build_order_draws.size();
                    }
                }
                if (rt_scene) {
                    // NOTE: meshes are owned by the persistent prim_cache /
                    // asset_cache (NOT the scene), so switching scenes does
                    // NOT invalidate the BLAS cache — the Mesh* keys stay
                    // alive. `ensure_blas` additionally validates each cached
                    // entry by source-VBO handle, so even a reused Mesh*
                    // address rebuilds correctly. We therefore do NOT clear
                    // the RT scene on scene switch (doing so previously left
                    // the lighting descriptor pointing at a destroyed TLAS,
                    // which hung the editor on scene load).
                    { GWS_PROFILE_ZONE("rt_scene_update");
                      engine::vulkan::ScopedGpuZone _gz(&gpu_zones, cmd, "RT.Build");
                      gws::gpu_ckpt::mark(cmd, "rt: acceleration structures");
                      rt_scene->update(cmd, build_order_draws.data(), build_order_draws.size());
                      gws::gpu_ckpt::mark(cmd, "rt: acceleration structures (done)"); }
                    // Re-bind the TLAS handle. rebuild_tlas() always produces
                    // a valid handle (empty TLAS for empty scenes), so this is
                    // never null and the descriptor never dangles.
                    lighting->set_tlas(rt_scene->get_tlas_handle(), rt_scene->get_tlas_generation());
                    if (ssao && ssao->uses_rt())
                        ssao->set_tlas(rt_scene->get_tlas_handle(), rt_scene->get_tlas_generation());
                    if (ssr && ssr->uses_rt()) {
                        ssr->set_tlas(rt_scene->get_tlas_handle(), rt_scene->get_tlas_generation());
                        ssr->set_instance_data_buffer(rt_scene->get_instance_data_buffer());
                        // Must travel WITH the buffer above: it is what stops the
                        // shader dereferencing a stale instance slot, and a stale
                        // device address there faults the GPU rather than shading
                        // something wrong.
                        ssr->set_instance_count(rt_scene->get_record_count());
                        // Feed the RT reflection re-shade the same sun + ambient
                        // the deferred lighting uses, so reflected geometry is
                        // lit consistently with what's directly visible.
                        ssr->set_sun(sun_dir_for_rt, sun_color_for_rt);
                        ssr->set_ambient(l_cfg.ambient_color, l_cfg.global_ambient);
                    }
                    if (ddgi) {
                        ddgi->set_tlas(rt_scene->get_tlas_handle(), rt_scene->get_tlas_generation());
                        ddgi->set_instance_data_buffer(rt_scene->get_instance_data_buffer());
                        // Probe-hit shading uses the same sun + ambient as the
                        // deferred lighting so bounced light matches direct light.
                        ddgi->set_sun(sun_dir_for_rt, sun_color_for_rt);
                        ddgi->mutable_config().ambient =
                            l_cfg.ambient_color * l_cfg.global_ambient;
                    }
                    static int rt_log_throttle = 0;
                    if ((rt_log_throttle++ % 120) == 0) {
                        // debug level: kept out of the default (info) console + the
                        // Output panel so it doesn't spam every frame; raise the log
                        // level to see it.
                        spdlog::debug("RT scene update: {} instances",
                                      rt_scene->get_instance_count());
                    }
                }

                // Shadow stage: render casters from the directional light's
                // POV using the matrix we just built in the scene sync. If no
                // shadow-casting directional light exists we still run the
                // stage so the shadow map clears, but with the camera matrix
                // (acts as a no-op the lighting shader ignores because the
                // sun's `castsShadow` flag will be 0).
                // The shadow stage just needs view+proj that, when multiplied,
                // equal shadow_view_proj. Easiest: pass identity view and
                // shadow_view_proj as proj — the shadow_map's caster shader
                // only uses `proj * view * model`, so the split doesn't matter.
                // The water's surfaces this frame -- collected before the shadow stage, since
                // the caustics (0.9.3) are fitted around them; drawn after SSR as before.
                static float water_time = 0.0f;
                water_time += world_dt;
                if (water_pass && !fx_off(::gws::live::NoWater)) {
                    water_pass->begin_frame();
                    if (auto wscene = editor_state.editor_scene->GetScene()) {
                        // The ground under open water (0.9.27): the sea is water only
                        // where the land is below it.
                        water_pass->set_ground_height(
                            [ws = std::weak_ptr<schizo::scene::Scene>(wscene)](float x, float z, float& h) {
                                auto sc = ws.lock();
                                if (!sc) return false;
                                bool any = false;
                                for (const auto& e : sc->EntitiesWithAny<schizo::scene::TerrainComponent>()) {
                                    auto tc = e ? e->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                                    if (!tc || !e->IsActiveInHierarchy()) continue;
                                    const glm::vec3 o = e->GetTransform()->GetWorldPosition();
                                    const float half = tc->GetSize() * 0.5f;
                                    if (std::abs(x - o.x) > half || std::abs(z - o.z) > half) continue;
                                    const float g = o.y + tc->SampleHeightLocal(x - o.x, z - o.z);
                                    h = any ? std::max(h, g) : g;
                                    any = true;
                                }
                                return any;
                            });
                        // The ground's extent and version: the water field covers it
                        // and is rebuilt when it changes (0.9.28).
                        {
                            glm::vec4 rect(1e30f, 1e30f, -1e30f, -1e30f);
                            uint64_t version = 1469598103934665603ull;
                            for (const auto& e : wscene->EntitiesWithAny<schizo::scene::TerrainComponent>()) {
                                auto tc = e ? e->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                                if (!tc || !e->IsActiveInHierarchy()) continue;
                                const glm::vec3 o = e->GetTransform()->GetWorldPosition();
                                const float half = tc->GetSize() * 0.5f;
                                rect = glm::vec4(std::min(rect.x, o.x - half), std::min(rect.y, o.z - half),
                                                 std::max(rect.z, o.x + half), std::max(rect.w, o.z + half));
                                const float pos[3] = {o.x, o.y, o.z};
                                uint64_t bits[2] = {tc->Version(), 0};
                                std::memcpy(&bits[1], pos, sizeof(float) * 2);
                                version = (version ^ bits[0] ^ (bits[1] * 31u) ^ static_cast<uint64_t>(std::hash<float>{}(pos[2]))) * 1099511628211ull;
                            }
                            if (rect.z > rect.x) water_pass->set_ground_extent(rect, version);
                            const int water_debug = ::gws::live::int_or(::gws::live::WaterDebug, 0);
                            // The editor's depth view (W4.5) when the env does not pick one.
                            water_pass->set_debug_view(water_debug ? water_debug
                                                       : (editor_state.terrain_tool == TerrainTool::Water && editor_state.water_show_depth ? 11 : 0));
                            // Dry volumes (W6.2): the nearest few to the camera.
                            {
                                struct Dry { glm::mat4 to_unit; bool ell; float dist; };
                                std::vector<Dry> dry;
                                for (const auto& e : wscene->EntitiesWithAny<schizo::scene::DryVolumeComponent>()) {
                                    if (!e || !e->IsActiveInHierarchy() || !e->GetTransform()) continue;
                                    const auto dv = e->GetComponent<schizo::scene::DryVolumeComponent>();
                                    const glm::mat4 m = e->GetTransform()->GetWorldMatrix();
                                    const bool ell = dv->GetShape() == schizo::scene::DryVolumeComponent::Shape::Ellipsoid;
                                    const auto d = schizo::scene::water::make_dry_shape(m, dv->GetSize(), ell);
                                    dry.push_back({d.to_unit, ell, glm::length(glm::vec3(m[3]) - cam.position)});
                                }
                                std::sort(dry.begin(), dry.end(), [](const Dry& a, const Dry& b) { return a.dist < b.dist; });
                                std::vector<glm::mat4> mats;
                                std::vector<bool> ells;
                                for (const Dry& d : dry) { mats.push_back(d.to_unit); ells.push_back(d.ell); }
                                water_pass->set_dry_volumes(mats, ells);
                            }
                            // Settle water's current (W4.6), baked into the terrains.
                            {
                                std::vector<std::pair<glm::vec3, std::shared_ptr<schizo::scene::TerrainComponent>>> st;
                                uint64_t sv = 0;
                                for (const auto& e : wscene->EntitiesWithAny<schizo::scene::TerrainComponent>()) {
                                    auto tc = e ? e->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                                    if (!tc || !e->IsActiveInHierarchy() || !tc->HasSettledFlow()) continue;
                                    st.push_back({e->GetTransform()->GetWorldPosition(), tc});
                                    sv = (sv ^ tc->SettledFlowVersion() ^ (static_cast<uint64_t>(e->GetId()) << 40)) * 1099511628211ull;
                                }
                                if (st.empty()) water_pass->set_settled_flow({}, 0);
                                else
                                    water_pass->set_settled_flow([st](const glm::vec2& p, glm::vec2& v) {
                                        for (const auto& [o, tc] : st)
                                            if (tc->SettledFlowAt(p.x - o.x, p.y - o.z, v)) return true;
                                        return false;
                                    }, sv);
                            }
                            editor_state.water_field = water_pass->field();
                            // A Settle water run that has ended (W4.6): bake it.
                            if (auto& job = editor_state.settle_job; job && job->done) {
                                if (job->stop) {
                                    editor_state.set_status("Settle water stopped; nothing changed");
                                } else if (job->scene != wscene.get()) {
                                    editor_state.set_status("Settle water ran on the scene before: nothing changed");
                                } else if (job->result.empty()) {
                                    editor_state.set_status("Settle water: no water that moves");
                                } else {
                                    const int n = BakeSettled(editor_state, wscene, job->result, "Settle water");
                                    char msg[200];
                                    std::snprintf(msg, sizeof(msg), "Water settled: %zu places, up to %.1f m/s (%.1f s)",
                                                  job->result.cells, job->result.max_speed, job->ms / 1000.0);
                                    editor_state.set_status(msg);
                                    std::vector<float> sp;
                                    for (const glm::vec2& v : job->result.flow)
                                        if (!std::isnan(v.x)) sp.push_back(glm::length(v));
                                    std::sort(sp.begin(), sp.end());
                                    auto pct = [&](float q) { return sp.empty() ? 0.0f : sp[static_cast<size_t>(q * (sp.size() - 1))]; };
                                    spdlog::info("[water] settle: {} steps, {} cells, scale {:.2f}, speed median {:.2f} / 95% {:.2f} / max {:.2f} m/s "
                                                 "(drawn: mean {:.2f}, max {:.2f}), {:.0f} ms, baked into {} terrain(s)",
                                                 job->result.steps, job->result.cells, job->result.scale, pct(0.5f), pct(0.95f),
                                                 job->result.max_speed, job->result.drawn_mean, job->result.drawn_max, job->ms, n);
                                }
                                job.reset();
                            }
                        }
                        // Entities with water or terrain only, in scene order -- the
                        // union, so an entity with both still adds its standalone
                        // surface before its terrain water, as the full scan did.
                        for (const auto& went : wscene->EntitiesWithAny<
                                 schizo::scene::WaterComponent, schizo::scene::TerrainComponent>()) {
                            if (!went || !went->IsActiveInHierarchy()) continue;
                            // Standalone water surfaces.
                            if (auto wc = went->GetComponent<schizo::scene::WaterComponent>()) {
                                if (wc->IsRiver()) {
                                    // One continuous ribbon along the river's path (world space).
                                    static std::vector<glm::vec4> wpath;
                                    wpath.clear();
                                    const glm::vec3 wo = went->GetTransform()->GetWorldPosition();
                                    for (const glm::vec4& q : wc->GetPath())
                                        wpath.push_back(glm::vec4(wo.x + q.x, wo.y + q.z, wo.z + q.y, q.w));
                                    water_pass->add_river(wpath, wc->GetDeepColor(), wc->GetShallowColor(),
                                                          wc->GetWaveHeight(), wc->GetWaveSpeed(), wc->GetWaveScale(),
                                                          wc->GetClarity(), wc->GetReflectivity());
                                } else if (wc->HasMask()) {
                                    // A lake with a shape: water over its basin only.
                                    water_pass->add_lake(
                                        went->GetTransform()->GetWorldPosition(),
                                        wc->GetSize(), wc->GetMaskNx(), wc->GetMaskNz(), wc->GetMask(),
                                        wc->GetDeepColor(), wc->GetShallowColor(),
                                        wc->GetWaveHeight(), wc->GetWaveSpeed(), wc->GetWaveScale(),
                                        wc->GetClarity(), wc->GetReflectivity(), wc->GetPriority());
                                } else {
                                    water_pass->add_water(
                                        went->GetTransform()->GetWorldPosition(),
                                        wc->GetSize(), wc->GetDeepColor(), wc->GetShallowColor(),
                                        wc->GetWaveHeight(), wc->GetWaveSpeed(), wc->GetWaveScale(),
                                        wc->GetClarity(), wc->GetReflectivity(), wc->GetPriority());
                                }
                            }
                            // Terrain-integrated water: one surface covering the
                            // terrain rect at origin.y + water level.
                            if (auto twc = went->GetComponent<schizo::scene::TerrainComponent>()) {
                                if (twc->IsWaterEnabled()) {
                                    glm::vec3 base = went->GetTransform()->GetWorldPosition();
                                    base.y += twc->GetWaterLevel();
                                    water_pass->add_water(
                                        base, glm::vec2(twc->GetSize()),
                                        twc->GetWaterDeepColor(), twc->GetWaterShallowColor(),
                                        twc->GetWaterWaveHeight(), twc->GetWaterWaveSpeed(),
                                        twc->GetWaterWaveScale(), twc->GetWaterClarity(),
                                        twc->GetWaterReflectivity(), 0, twc->IsWaterToHorizon());
                                }
                            }
                        }
                    }
                    if (g_buffer) {
                        g_buffer->set_wind_time(water_time);
                        // The wind foliage bends in: the scene's, unless a script has taken it over.
                        const auto& pw = schizo::editor::play_wind();
                        if (pw.overridden) {
                            g_buffer->set_wind(pw.dir, pw.strength, pw.gust);
                        } else if (auto wsc = editor_state.editor_scene->GetScene()) {
                            const auto& a = wsc->GetAtmosphere();
                            const glm::vec2 d(a.wind.x, a.wind.z);
                            g_buffer->set_wind(glm::length(d) > 1e-4f ? glm::normalize(d) : glm::vec2(0.944f, 0.330f),
                                               a.foliage_wind, a.gusts);
                        }
                        g_buffer->set_foliage_pushers(foliage_pushers.data(), foliage_pushers.size());
                        // The GPU foliage path's tree bones bend with the same wind (0.9.14).
                        if (gpu_instances) {
                            glm::vec4 df[gws::renderer::gpu::GpuInstances::kDeformFrame]{};
                            float stiff = 1.0f;
                            glm::vec2 wd(0.944f, 0.330f);
                            float ws = 1.0f, wg = 1.0f;
                            if (auto wsc = editor_state.editor_scene->GetScene()) {
                                const auto& a = wsc->GetAtmosphere();
                                stiff = a.tree_stiffness;
                                const glm::vec2 d(a.wind.x, a.wind.z);
                                if (glm::length(d) > 1e-4f) wd = glm::normalize(d);
                                ws = a.foliage_wind;
                                wg = a.gusts;
                            }
                            if (pw.overridden) { wd = glm::length(pw.dir) > 1e-4f ? glm::normalize(pw.dir) : wd; ws = pw.strength; wg = pw.gust; }
                            const size_t np = std::min<size_t>(foliage_pushers.size(), 16);
                            df[0] = glm::vec4(water_time, std::clamp(stiff, 0.25f, 4.0f), static_cast<float>(np), 0.0f);
                            df[1] = glm::vec4(wd, std::max(0.0f, ws), std::clamp(wg, 0.0f, 1.0f));
                            for (size_t i = 0; i < np; ++i) df[2 + i] = foliage_pushers[i];
                            gpu_instances->set_deform_frame(df, gws::renderer::gpu::GpuInstances::kDeformFrame);
                        }
                    }
                }

                // Caustics (0.9.3): what throws them this frame (a material that does, the
                // water), and the box around it. Fitted before the shadow stage, because what
                // light passes THROUGH is kept out of the shadow map while the caustics give
                // its shadow -- and its light.
                static std::vector<gws::renderer::gpu::DrawItem> caustic_casters;
                static std::vector<gws::renderer::gpu::AABB> caustic_extra;
                caustic_casters.clear();
                caustic_extra.clear();
                bool caustics_on = false;
                if (caustics && shadow_active && caustics_quality > 0 && !::gws::live::on(::gws::live::NoFx)) {
                    for (const auto* list : {&opaque_draws, &transparent_draws})
                        for (const auto& d : *list)
                            if (d.mesh && d.material && d.material->params().casts_caustics())
                                caustic_casters.push_back(d);
                    glm::vec3 wlo, whi;
                    if (water_pass && !fx_off(::gws::live::NoWater) && water_pass->water_bounds(wlo, whi))
                        caustic_extra.emplace_back(wlo, whi);
                    VulkanCausticsPass::SunSpace sun;
                    sun.view = shadow_light_view;
                    sun.view_proj = shadow_view_proj;
                    sun.half_extent = shadow_half_extent;
                    sun.near_z = shadow_near_z;
                    sun.far_z = shadow_far_z;
                    sun.direction = shadow_light_dir;
                    sun.camera = cam.position;
                    sun.camera_view_proj = cam.proj * cam.view;
                    caustics_on = caustics->fit(caustic_casters, caustic_extra, sun);
                }

                // Cull shadow casters against the LIGHT'S frustum — a perf-only
                // filter. Never cull casters with the CAMERA frustum: an object
                // outside the camera view whose shadow falls INTO the view must
                // still render into the shadow map.
                if (shadow_active && graph->is_frustum_culling_enabled()) {
                    GWS_PROFILE_ZONE("shadow_light_cull");
                    gws::renderer::gpu::Frustum light_frustum =
                        gws::renderer::gpu::Frustum::from_matrix(shadow_view_proj);
                    shadow_draws.clear();
                    gws::renderer::gpu::cull_draw_items_frustum_into(
                        opaque_draws.data(), opaque_draws.size(), shadow_draws, light_frustum);
                    gws::renderer::gpu::cull_draw_items_frustum_into(
                        transparent_draws.data(), transparent_draws.size(), shadow_draws, light_frustum);
                    gws::renderer::gpu::cull_draw_items_frustum_into(
                        shadow_only_draws.data(), shadow_only_draws.size(), shadow_draws, light_frustum);
                } else {
                    concat_shadow_draws();
                }

                if (caustics_on)
                    shadow_draws.erase(std::remove_if(shadow_draws.begin(), shadow_draws.end(),
                        [&](const gws::renderer::gpu::DrawItem& d) {
                            return d.material && d.material->params().transmission.x > 0.0f &&
                                   d.material->params().casts_caustics() && caustics->in_box(d);
                        }), shadow_draws.end());

                const glm::mat4 sh_view = glm::mat4(1.0f);
                const glm::mat4 sh_proj = shadow_active
                    ? shadow_view_proj
                    : graph->get_camera().proj;
                if (gpu_foliage_frame) {
                    GWS_PROFILE_ZONE("foliage_gpu_cull");
                    engine::vulkan::ScopedGpuZone _gz(&gpu_zones, cmd, "Foliage.Cull");
                    gpu_instances->record_cull(cmd, graph->get_camera().proj * graph->get_camera().view,
                                               graph->get_camera().position, shadow_active ? &shadow_view_proj : nullptr,
                                               gpu_occlusion.depth ? &gpu_occlusion : nullptr);
                }
                graph->set_geometry_extra(gpu_foliage_frame && gpu_instances->has_draws()
                    ? gws::renderer::gpu::VulkanRenderGraph::StageRecorder([&](VkCommandBuffer c) {
                          g_buffer->draw_gpu_instances(c, *gpu_instances, graph->get_camera().proj * graph->get_camera().view);
                      })
                    : gws::renderer::gpu::VulkanRenderGraph::StageRecorder());
                // GPU-instanced foliage is not in the TLAS; its shadow is in the map.
                if (lighting) lighting->set_shadow_map_with_rt(gpu_foliage_frame && shadow_active &&
                                                               gpu_instances->has_draws());
                g_cp.mark("pre_stages");
                { GWS_PROFILE_ZONE("stage_shadow");
                graph->execute_stage(cmd, RenderGraphStage::Shadow,
                    [&](VkCommandBuffer rec_cmd) {
                        uint32_t calls = 0, tris = 0;
                        shadow_map->draw_items(rec_cmd,
                                               sh_view,
                                               sh_proj,
                                               graph->get_camera().position,
                                               shadow_draws.data(),
                                               shadow_draws.size(),
                                               &calls, &tris);
                        if (gpu_foliage_frame && shadow_active && gpu_instances->has_draws())
                            shadow_map->draw_gpu_instances(rec_cmd, *gpu_instances, sh_proj);
                    }); }
                { GWS_PROFILE_ZONE("stage_geometry");
                  graph->execute_stage(cmd, RenderGraphStage::Geometry,   {}); }
                // The sea's FFT waves (W5.2), once a frame before anything draws the
                // water (the caustics' casters, then the water pass); its own zone.
                if (water_pass && !fx_off(::gws::live::NoWater)) {
                    // A GPU zone per step (0.9.40); the first holds only a skipped run.
                    gpu_zones.begin_zone(cmd, "WaterWaves");
                    // Play floats on the waves as drawn: read them back only then.
                    {
                        const bool rb = editor_state.scene_playback_manager &&
                                        editor_state.scene_playback_manager->IsPlaying();
                        static int was_rb = -1;
                        if (was_rb >= 0 && int(rb) != was_rb) trace_event(rb ? "wave readback on" : "wave readback off");
                        was_rb = int(rb);
                        water_pass->set_wave_readback(rb);
                    }
                    water_pass->update_waves(cmd, water_time, [&](const char* step) {
                        gpu_zones.end_zone(cmd);
                        gpu_zones.begin_zone(cmd, std::string("WaterWaves ") + step);
                    });
                    gpu_zones.end_zone(cmd);
                }
                // Caustics (0.9.3): after the G-buffer (the photons thrown where the sun
                // cannot see walk its depth), before the lighting that reads them.
                if (caustics) {
                    GWS_PROFILE_ZONE("caustics");
                    // A GPU zone per step (0.9.39): the water's caster mesh, then the
                    // pass's own five -- one "Caustics" zone said only that it cost.
                    gpu_zones.begin_zone(cmd, "Caustics water");
                    if (caustics_on && water_pass && !fx_off(::gws::live::NoWater)) {
                        GWS_PROFILE_ZONE("caustics.water_casters");
                        water_pass->prepare_casters(cmd, caustics->caster_view(), caustics->caster_proj(), water_time);
                    }
                    // The photons land on what casts the sun's shadow (glass and water are
                    // already out of that list): the opaque scene.
                    caustics->record(cmd, caustic_casters, shadow_draws,
                                     [&](VkCommandBuffer c) {
                                         if (water_pass && !fx_off(::gws::live::NoWater))
                                             water_pass->record_casters(c, caustics->caster_render_pass());
                                     },
                                     [&](const char* step) {
                                         gpu_zones.end_zone(cmd);
                                         gpu_zones.begin_zone(cmd, std::string("Caustics ") + step);
                                     });
                    gpu_zones.end_zone(cmd);
                }
                // The HZB pyramid is built by the geometry stage itself
                // (VulkanRenderGraph::record_geometry) into this frame's
                // readback slot. It was built a second time here, every frame.
                // SSAO compute dispatch — runs after the G-Buffer is populated
                // and before lighting samples the occlusion texture. Outside
                // the render graph because it's a compute pass and the graph
                // currently only models render-pass stages.
                if (ssao && ssao->is_enabled()) {   // off: the lighting reads its white 1x1
                    if (ssao->technique() == gws::renderer::gpu::AoTechnique::VXAO && vxao) {
                        // VXAO: voxelize this frame's opaque draws, then cone-trace.
                        vxao->voxelize(cmd, opaque_draws.data(), opaque_draws.size(),
                                       cam.position);
                        vxao->compute_ao(cmd, cam.proj * cam.view);
                    } else {
                        // No zone opened here: execute() opens one per dispatch
                        // (AO.<technique> and AO.Blur). A zone here too would nest,
                        // which GpuZones forbids -- it is a flat timeline.
                        ssao->execute(cmd, cam.view, cam.proj, &gpu_zones);
                    }
                }
                // Cloud shadow map — produced before lighting so the deferred
                // shading + light shafts can sample where clouds occlude the sun.
                if (clouds) {
                    clouds->compute_shadow_map(cmd, cam.position);
                    lighting->set_cloud_shadow_params(clouds->get_shadow_params());
                }
                // DDGI probe trace — rays vs this frame's TLAS (built above),
                // recorded before Lighting so the composite right after it adds
                // up-to-date bounce light. The pass itself no-ops until the TLAS
                // + instance buffer are bound and DDGI is enabled in the panel.
                if (ddgi && !fx_off(::gws::live::NoDdgi)) {
                    engine::vulkan::ScopedGpuZone _z(&gpu_zones, cmd, "DDGI.Trace");
                    ddgi->set_view_proj(cam.proj * cam.view);   // composite reads depth (F5)
                    ddgi->execute_trace(cmd);
                }
                lighting->set_encounter_darkness(editor_state.script_ctx.environment_darkness);
                {
                    auto scene = editor_state.editor_scene->GetScene();
                    const float sky = scene ? scene->GetSkyIntensity() : 1.0f;
                    lighting->set_sky_intensity(sky * (1.0f - 0.92f * editor_state.script_ctx.environment_darkness));
                    if (post_processing) post_processing->set_sky_exposure(scene && scene->GetSkyFixedExposure() ? 1.0f : 0.0f);
                    if (const bool log_env = ::gws::live::on(::gws::live::LogEnvironment); log_env && frame_count % 120 == 0)
                        spdlog::info("[encounter] darkness {:.3f}, sky intensity {:.4f}", editor_state.script_ctx.environment_darkness, sky * (1.0f - 0.92f * editor_state.script_ctx.environment_darkness));
                }
                { GWS_PROFILE_ZONE("stage_lighting");
                  graph->execute_stage(cmd, RenderGraphStage::Lighting,   {}); }
                // DDGI composite — adds probe irradiance (indirect diffuse) onto
                // the freshly lit HDR before SSR/clouds/shafts/fog layer over it.
                if (ddgi && !fx_off(::gws::live::NoDdgi)) {
                    engine::vulkan::ScopedGpuZone _z(&gpu_zones, cmd, "DDGI.Composite");
                    ddgi->execute_composite(cmd);
                }
                // SSR — compute reflections + composite into HDR before
                // transparent fragments are drawn. Runs outside the render
                // graph because the graph models only render-pass stages and
                // SSR is a compute + render-pass pair owned by its own class.
                if (ssr && !fx_off(::gws::live::NoSsr)) {
                    ssr->set_cloud_sky_enabled(clouds && clouds->clouds_visible());
                    // The image light the lighting pass gave each surface: the reflection a
                    // ray finds is swapped in for it, with the same weight (0.9.2).
                    if (lighting) {
                        VkImageView pf = VK_NULL_HANDLE, lut = VK_NULL_HANDLE, ao = VK_NULL_HANDLE;
                        VkSampler pfs = VK_NULL_HANDLE, luts = VK_NULL_HANDLE, aos = VK_NULL_HANDLE;
                        float mip = 0.0f, weight = 0.0f;
                        lighting->pbr_inputs(pf, pfs, lut, luts, ao, aos, mip, weight);
                        if (pf && lut) ssr->set_pbr_inputs(pf, pfs, lut, luts, ao, aos, mip, weight);
                    }
                    { engine::vulkan::ScopedGpuZone _z(&gpu_zones, cmd, "SSR");
                    ssr->execute(cmd, cam.view, cam.proj, cam.position); }
                }
                // Water surfaces — collect every active WaterComponent and render
                // them into the HDR target (before clouds/shafts so atmospherics
                // layer on top of the water).
                if (water_pass && !fx_off(::gws::live::NoWater)) {
                    water_pass->set_sun(sun_dir_for_rt, sun_color_for_rt);
                    water_pass->set_sun_shadow_matrix(shadow_view_proj, shadow_active);
                    // A GPU zone per step (0.9.40): the scene copy, the water's depth, the
                    // wet shore, the surfaces, the copy for under the water.
                    gpu_zones.begin_zone(cmd, "Water");
                    water_pass->execute(cmd, cam.view, cam.proj, cam.position, water_time,
                                        [&](const char* step) {
                                            gpu_zones.end_zone(cmd);
                                            gpu_zones.begin_zone(cmd, std::string("Water ") + step);
                                        });
                    gpu_zones.end_zone(cmd);
                }

                // Under the water (W6.1): deep enough that no wave reaches the lens,
                // the air's clouds, shafts and fog show nowhere and are skipped.
                // Nearer the surface they run, and the water pass puts the water
                // back over them below the waterline (execute_under, after the fog).
                const bool eye_under_water = water_pass && !fx_off(::gws::live::NoWater) && water_pass->air_hidden();
                // Volumetric clouds — distant sky layer; composite before the
                // light shafts so shafts scatter in front of the clouds.
                if (clouds && !eye_under_water) {
                    clouds->set_sun(sun_dir_for_rt, sun_color_for_rt * (1.0f - 0.9f * editor_state.script_ctx.environment_darkness));
                    clouds->set_ambient(l_cfg.ambient_color * (1.0f - 0.9f * editor_state.script_ctx.environment_darkness));
                    { engine::vulkan::ScopedGpuZone _z(&gpu_zones, cmd, "Clouds");
                    clouds->execute(cmd, cam.view, cam.proj, cam.position); }
                }
                // The scene's air (0.9.4), read once for the light shafts and the fog.
                schizo::scene::SceneAtmosphere atmosphere;
                if (auto ascene = editor_state.editor_scene->GetScene()) atmosphere = ascene->GetAtmosphere();
                // Volumetric sun lighting / light shafts — feed it the same sun +
                // shadow VP the deferred lighting/shadow stage used, then march.
                if (volumetric_light && !eye_under_water) {
                    volumetric_light->set_sun(sun_dir_for_rt, sun_color_for_rt * (1.0f - 0.9f * editor_state.script_ctx.environment_darkness));
                    volumetric_light->set_shadow_matrix(shadow_view_proj);
                    if (clouds) volumetric_light->set_cloud_shadow_params(clouds->get_shadow_params());
                    // A scene with fog has its shafts in that air: its density and its glow
                    // toward the sun. The pass's own haze (0.03 per metre, a strong forward
                    // glow) stands for scenes without one; with a low sun in view it whites
                    // out half the screen.
                    const auto shafts_user = volumetric_light->config();
                    if (atmosphere.fog) {
                        auto& vc = volumetric_light->mutable_config();
                        vc.density    = atmosphere.density * biome_fog_scale;
                        vc.anisotropy = atmosphere.anisotropy;
                        vc.intensity  = shafts_user.intensity * atmosphere.sun_scatter;
                    }
                    gpu_zones.begin_zone(cmd, "VolumetricLight march");
                    volumetric_light->execute(cmd, cam.view, cam.proj, cam.position, [&] {
                        gpu_zones.end_zone(cmd);
                        gpu_zones.begin_zone(cmd, "VolumetricLight upsample");
                    });
                    gpu_zones.end_zone(cmd);
                    volumetric_light->mutable_config() = shafts_user;
                }
                // Froxel fog — nearest homogeneous medium; composite last (over the
                // shafts/clouds) so it fogs everything already lit this frame.
                // The scene's air (0.9.4): its fog and its fog volumes. The volumetric fog runs
                // where the quality allows it AND the scene has some -- a scene without fog
                // costs nothing and looks as it did.
                editor_state.froxel_fog_allowed = froxel_fog && froxel_fog->is_enabled() && !fx_off(::gws::live::NoFroxel);
                // Fog volumes (FogVolumeComponent): those within the fog's range, the 16
                // nearest the camera.
                static std::vector<FroxelFogVolume> fog_volumes;
                fog_volumes.clear();
                if (editor_state.froxel_fog_allowed) {
                    if (auto fscene = editor_state.editor_scene->GetScene()) {
                        const float range = atmosphere.range;
                        for (const auto& fe : fscene->EntitiesWithAny<schizo::scene::FogVolumeComponent>()) {
                            if (!fe || !fe->IsActiveInHierarchy() || !fe->GetTransform()) continue;
                            const auto fv = fe->GetComponent<schizo::scene::FogVolumeComponent>();
                            if (!fv || (fv->GetDensity() <= 0.0f && glm::length(fv->GetGlow()) <= 0.0f)) continue;
                            const glm::mat4 m = fe->GetTransform()->GetWorldMatrix();
                            FroxelFogVolume v;
                            v.center = glm::vec3(m[3]);
                            v.sphere = fv->GetShape() == schizo::scene::FogVolumeComponent::Shape::Sphere;
                            for (int a = 0; a < 3; ++a) {
                                const glm::vec3 col = glm::vec3(m[a]);
                                const float len = glm::length(col);
                                glm::vec3 unit(0.0f); unit[a] = 1.0f;
                                v.axes[a] = len > 1e-6f ? col / len : unit;
                                v.half_size[a] = std::max(0.025f, 0.5f * fv->GetSize()[a] * len);
                            }
                            const float reach = glm::length(v.half_size);
                            if (glm::length(v.center - cam.position) - reach > range) continue;
                            v.color   = fv->GetColor();
                            v.density = fv->GetDensity();
                            v.glow    = fv->GetGlow();
                            v.edge    = fv->GetEdge();
                            fog_volumes.push_back(v);
                        }
                        if (fog_volumes.size() > 16) {
                            const glm::vec3 cp = cam.position;
                            std::partial_sort(fog_volumes.begin(), fog_volumes.begin() + 16, fog_volumes.end(),
                                [&](const FroxelFogVolume& a, const FroxelFogVolume& b) {
                                    return glm::length(a.center - cp) - glm::length(a.half_size) <
                                           glm::length(b.center - cp) - glm::length(b.half_size);
                                });
                            fog_volumes.resize(16);
                        }
                    }
                }
                const bool fog_was_on = g_froxel_fog_on;
                g_froxel_fog_on = editor_state.froxel_fog_allowed && (atmosphere.fog || !fog_volumes.empty());
                if (froxel_fog && g_froxel_fog_on && !fog_was_on) froxel_fog->reset_history();   // last frame's is not this scene's
                if (transparent) transparent->set_fog_far(g_froxel_fog_on ? atmosphere.range : 0.0f);
                if (g_froxel_fog_on) {
                    froxel_fog->set_sun(sun_dir_for_rt, sun_color_for_rt * (1.0f - 0.9f * editor_state.script_ctx.environment_darkness));
                    froxel_fog->set_shadow_matrix(shadow_view_proj);
                    froxel_fog->set_light_count(lighting->get_light_count());
                    froxel_fog->set_cloud_shadow_params(clouds ? clouds->get_shadow_params() : glm::vec4(0.0f));
                    froxel_fog->set_volumes(fog_volumes);
                    // The scene's fog (none when only its volumes run), then the biome under the
                    // camera thickening or thinning it and tinting it.
                    {
                        const float dark = 1.0f - 0.9f * editor_state.script_ctx.environment_darkness;
                        auto& fcfg = froxel_fog->mutable_config();
                        fcfg.density         = atmosphere.fog ? atmosphere.density * biome_fog_scale : 0.0f;
                        fcfg.height_base     = atmosphere.height_base;
                        fcfg.height_falloff  = atmosphere.height_falloff;
                        fcfg.max_distance    = atmosphere.range;
                        fcfg.anisotropy      = atmosphere.anisotropy;
                        fcfg.sun_intensity   = atmosphere.sun_scatter;
                        fcfg.local_intensity = atmosphere.local_lights;
                        fcfg.albedo          = atmosphere.colour;
                        fcfg.back_scatter    = atmosphere.back_scatter;
                        fcfg.noise           = atmosphere.wisps;
                        fcfg.noise_scale     = atmosphere.wisp_size;
                        fcfg.wind            = atmosphere.wind;
                        fcfg.ambient         = atmosphere.ambient * dark;
                        if (biome_fog_weight > 0.0f)
                            fcfg.ambient = glm::mix(fcfg.ambient, biome_fog_color * dark, std::min(1.0f, biome_fog_weight));
                    }
                    if (eye_under_water) froxel_fog->prime(cmd);   // the transparent pass still reads its volume
                    else { engine::vulkan::ScopedGpuZone _z(&gpu_zones, cmd, "FroxelFog");
                    froxel_fog->execute(cmd, cam.view, cam.proj, cam.position); }
                } else if (froxel_fog) {
                    froxel_fog->prime(cmd);   // the transparent pass still reads its (empty) volume
                }
                if (water_pass && !fx_off(::gws::live::NoWater) && water_pass->camera_depth() > -1e29f) {
                    engine::vulkan::ScopedGpuZone _z(&gpu_zones, cmd, "WaterUnder");
                    water_pass->execute_under(cmd);
                }
                // Transparent stage uses a custom recorder so we can feed it
                // the back-to-front-sorted transparent draw list directly,
                // independent of the graph's stored opaque draw_items_.
                { GWS_PROFILE_ZONE("stage_transparent");
                graph->execute_stage(cmd, RenderGraphStage::Transparent,
                    [&](VkCommandBuffer rec_cmd) {
                        // Only what is in view: one pane of glass there makes the pass copy the
                        // whole picture to look through it.
                        static std::vector<gws::renderer::gpu::DrawItem> in_view;
                        const auto* list = &transparent_draws;
                        if (graph->is_frustum_culling_enabled()) {
                            in_view.clear();
                            gws::renderer::gpu::cull_draw_items_frustum_into(
                                transparent_draws.data(), transparent_draws.size(), in_view,
                                gws::renderer::gpu::Frustum::from_matrix(graph->get_camera().proj * graph->get_camera().view));
                            list = &in_view;
                        }
                        transparent->execute(rec_cmd, *list, graph->get_camera());

                        // Particles last, so they blend over everything that
                        // already resolved. The simulation half has existed for a
                        // while; this is what finally puts it on screen.
                        if (particles_pass) {
                            // The scene's emitters, then Play's effects (muzzles,
                            // tracers, impacts, abilities), farthest first.
                            // The graph's camera, not the viewport camera's
                            // getters: this is the exact view the rest of the
                            // frame was rendered with, so particles cannot end
                            // up projected through a slightly different matrix
                            // than the geometry they sit among.
                            const auto& cam = graph->get_camera();
                            static std::vector<schizo::vfx::BillboardVertex> bb;
                            bb = editor_state.particles.billboards();
                            if (static const char* test_fx = std::getenv("GWS_TEST_EFFECT"); test_fx && *test_fx) {
                                // Test hook: GWS_TEST_EFFECT=<id>[,<id>...] sets those effects off in a
                                // row 7 m in front of the camera, every half second (looking at effects).
                                static int tick = 0;
                                if (tick++ % 30 == 0) {
                                    const glm::mat4 inv = glm::inverse(cam.view);
                                    const glm::vec3 eye(inv[3]), fwd = -glm::normalize(glm::vec3(inv[2])), right = glm::normalize(glm::vec3(inv[0]));
                                    std::vector<std::string> ids;
                                    for (std::string rest = test_fx; !rest.empty();) {
                                        const size_t c = rest.find(',');
                                        ids.push_back(rest.substr(0, c));
                                        rest = c == std::string::npos ? std::string() : rest.substr(c + 1);
                                    }
                                    for (size_t i = 0; i < ids.size(); ++i)
                                        if (const auto* e = schizo::vfx::find_effect(ids[i])) {
                                            schizo::vfx::EffectSpawn at;
                                            at.pos = eye + fwd * 7.0f + right * ((static_cast<float>(i) - 0.5f * static_cast<float>(ids.size() - 1)) * 3.0f) - glm::vec3(0.0f, 1.2f, 0.0f);
                                            at.dir = glm::vec3(0.0f, 1.0f, 0.0f);
                                            editor_state.play_effects.particles().burst(*e, at);
                                        }
                                }
                            }
                            if (editor_state.play_effects.alive()) {
                                const glm::vec3 cam_pos = glm::vec3(glm::inverse(cam.view)[3]);
                                editor_state.play_effects.build(cam_pos, bb);
                            }
                            {   // Covering smoke is lit by the sun (darker at night, in the dark).
                                const float dark = 1.0f - 0.9f * editor_state.script_ctx.environment_darkness;
                                const glm::vec3 amb = l_cfg.ambient_color * dark;
                                const glm::vec3 sc = sun_color_for_rt / std::max(1.0f, std::max(sun_color_for_rt.r, std::max(sun_color_for_rt.g, sun_color_for_rt.b)));
                                particles_pass->set_sun(sun_dir_for_rt, sc * dark,
                                                        std::clamp((amb.r + amb.g + amb.b) / 3.0f * 1.5f + 0.15f, 0.15f, 0.8f));
                            }
                            // The effects' images (flipbooks, ribbon textures): loaded when new ones appear.
                            {
                                static size_t fx_images = 0;
                                const auto& names = schizo::vfx::effect_textures();
                                if (names.size() != fx_images) {
                                    fx_images = names.size();
                                    std::vector<std::filesystem::path> files;
                                    for (const auto& n : names) files.push_back(schizo::editor::project_root() / n);
                                    vkDeviceWaitIdle(device.get_device());
                                    particles_pass->set_images(files);
                                }
                            }
                            if (!bb.empty()) particles_pass->execute(rec_cmd, bb, cam.proj * cam.view, cam.proj);
                        }
                    }); }
                g_cp.mark("pre_post");
                { GWS_PROFILE_ZONE("stage_post");
                  graph->execute_stage(cmd, RenderGraphStage::PostProcess, {}); }
            } else {
                hzb_slots[current_frame % VulkanHzbCuller::kReadbackSlots].valid = false;   // no pyramid built this frame
            }
            graph->end_frame(cmd);
            if (frame_zone) gpu_zones.end_zone(cmd);
            gpu_zones.end_frame(device.get_device());
            if (span_pool) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, span_pool, current_frame * 6 + 3);
            engine::vulkan::GPUProfiler::instance().end_gpu_frame();

            // The honest GPU breakdown: every pass GPUProfiler knows about,
            // which is the five render-graph stages PLUS the compute zones
            // GpuZones just reported. Printed here, after end_frame(), because
            // this is the first point in the frame where that table is whole.
            //
            // Sorted and totalled rather than a fixed field list, so a pass
            // added later shows up without anyone remembering to add it to a
            // format string -- which is exactly how the compute passes went
            // unprinted in the first place.
            if (log_debug && (frame_count % 60) == 0) {
                auto& prof = engine::vulkan::GPUProfiler::instance();
                std::vector<const engine::vulkan::GPUProfiler::PassTiming*> ps;
                for (const auto& [name, p] : prof.get_all_timings()) ps.push_back(&p);
                std::sort(ps.begin(), ps.end(), [](const auto* a, const auto* b) {
                    return a->duration_ms > b->duration_ms;
                });
                std::string line;
                for (const auto* p : ps) {
                    if (p->duration_ms < 0.005f) continue;   // noise, not a pass
                    char b[64];
                    std::snprintf(b, sizeof b, " | %s %.2fms", p->name.c_str(), p->duration_ms);
                    line += b;
                }
                spdlog::debug("[gpu] total {:.2f}ms ({} passes){}",
                              prof.get_total_gpu_time_ms(), ps.size(), line);
            }

            // View > Debug switches: the before picture, if one was asked for.
            if (render_scene && post_processing)
                schizo::editor::live_panel().record(cmd, post_processing->get_output_vk_image(),
                                                    post_processing->output_width(), post_processing->output_height());

            // ImGui render pass — clears swapchain to dark gray, then draws UI on top.
            // The 3D scene is shown inside the Viewport panel via ImGui::Image().
            VkClearValue imgui_clear{};
            imgui_clear.color = {0.1f, 0.1f, 0.1f, 1.0f};
            VkRenderPassBeginInfo rp_begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            rp_begin.renderPass        = imgui_render_pass;
            rp_begin.framebuffer       = imgui_framebuffers[image_index];
            rp_begin.renderArea.offset = {0, 0};
            rp_begin.renderArea.extent = {swapchain->get_width(),
                                          swapchain->get_height()};
            rp_begin.clearValueCount   = 1;
            rp_begin.pClearValues      = &imgui_clear;
            vkCmdBeginRenderPass(cmd, &rp_begin, VK_SUBPASS_CONTENTS_INLINE);
            { GWS_PROFILE_ZONE("imgui_render");
              // After gpu_zones.end_frame(): still this frame's ring (read back later).
              engine::vulkan::ScopedGpuZone _gz(&gpu_zones, cmd, "ImGui");
              imgui->end_frame(cmd); }  // ImGui::Render + RenderDrawData
            vkCmdEndRenderPass(cmd);

            // The last frame of a --frames run records the screenshot readback
            // here, while it still owns the swapchain image.
            SwapchainCapture capture{};
            const bool last_frame = frame_limit > 0 && frame_count + 1 >= frame_limit;
            // GWS_TEST_SHOTS=<frame>,<frame>,...: with --screenshot, also write
            // these frames, as <path>_<frame>.tga -- a sequence from one run
            // (flicker, popping: what changes from frame to frame). Each one
            // waits for its frame, so space them out by a few frames.
            static const std::vector<uint32_t> test_shots = [] {
                std::vector<uint32_t> v;
                if (const char* s = std::getenv("GWS_TEST_SHOTS")) {
                    std::stringstream ss(s);
                    std::string tok;
                    while (std::getline(ss, tok, ',')) if (!tok.empty()) v.push_back(static_cast<uint32_t>(std::atoi(tok.c_str())));
                }
                return v;
            }();
            const bool shot_now = !last_frame &&
                std::find(test_shots.begin(), test_shots.end(), static_cast<uint32_t>(frame_count + 1)) != test_shots.end();
            // GWS_TEST_FOLIAGE_STATS=<csv>: one line a frame -- foliage CPU ms,
            // G-buffer and shadow GPU ms, instances and draws -- the foliage
            // benchmark every phase of the foliage plan is measured against.
            if (static FILE* fstats = [] {
                    const char* f = std::getenv("GWS_TEST_FOLIAGE_STATS");
                    FILE* h = f ? std::fopen(f, "w") : nullptr;
                    if (h) std::fprintf(h, "frame,dt_ms,foliage_cpu_ms,gbuffer_gpu_ms,shadow_gpu_ms,instances,draws,over_budget\n");
                    return h;
                }(); fstats) {
                std::fprintf(fstats, "%u,%.3f,%.3f,%.3f,%.3f,%zu,%zu,%d\n", static_cast<unsigned>(frame_count + 1),
                             delta_time * 1000.0f, g_foliage_cpu_ms, g_gpu_geometry_ms, g_gpu_shadow_ms,
                             foliage_renderer.stats().instances, foliage_renderer.stats().draws,
                             foliage_renderer.stats().over_budget ? 1 : 0);
                if (last_frame) std::fflush(fstats);
            }
            if (flicker.enabled()) {
                const double t_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - flicker.t0).count();
                char line[512];
                std::snprintf(line, sizeof line, "%u,%.1f,%.2f,%.3f,%.3f,%.3f,%.4f,%.4f,%.4f,%u,%u,%u,%u,%u,%d,%d,%zu,%zu,%d",
                              static_cast<unsigned>(frame_count + 1), t_ms, delta_time * 1000.0f, rec_now.cam[0], rec_now.cam[1],
                              rec_now.cam[2], rec_now.cam[3], rec_now.cam[4], rec_now.cam[5], rec_now.draws, rec_now.drawn,
                              rec_now.why[1], rec_now.why[2], rec_now.why[3], rec_now.pyramid, rec_now.fast ? 1 : 0,
                              foliage_renderer.stats().instances, foliage_renderer.stats().draws,
                              (editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying()) ? 1 : 0);
                flicker.record(device, swapchain, image_index, cmd, flicker.slots[current_frame], static_cast<uint32_t>(frame_count + 1), line);
            }
            if (shot_now && shots_async && !screenshot_path.empty() &&
                record_swapchain_capture(device, swapchain, image_index, cmd, async_caps[current_frame]))
                async_cap_frame[current_frame] = frame_count + 1;
            const bool capturing = (last_frame || (shot_now && !shots_async)) && !screenshot_path.empty() &&
                                   record_swapchain_capture(device, swapchain, image_index, cmd, capture);
            if (span_pool) {
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, span_pool, current_frame * 6 + 1);
                span_frame[current_frame] = static_cast<uint64_t>(frame_count) + 1;
                span_submit_ms[current_frame] = glfwGetTime() * 1000.0;
            }
            vkEndCommandBuffer(cmd);

            VkPipelineStageFlags wait_stage =
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit_info.waitSemaphoreCount   = 1;
            submit_info.pWaitSemaphores      = &acquire_sems[current_frame];
            submit_info.pWaitDstStageMask    = &wait_stage;
            submit_info.commandBufferCount   = 1;
            submit_info.pCommandBuffers      = &cmd;
            submit_info.signalSemaphoreCount = 1;
            submit_info.pSignalSemaphores    = &present_sems[image_index];
            { GWS_PROFILE_ZONE("queue_submit");
              if (vkQueueSubmit(device.get_graphics_queue(), 1, &submit_info,
                                frame_fences[current_frame]) == VK_ERROR_DEVICE_LOST)
                  GpuDeviceLost("submitting a frame", game_info.title, standalone_game_mode); }

            g_cp.mark("pre_present");
            { GWS_PROFILE_ZONE("present");
              FrameWait fw_;
              swapchain->present_image(image_index, present_sems[image_index]); }
            current_frame = (current_frame + 1) % kMaxFrames;
            ++frame_count;

            // ---- 3.2 acceptance: the SAME scene down both paths -------------
            //
            // Two halves of one run rather than two runs, so the scene, the
            // camera and the visibility set are identical and the only variable
            // is which path recorded the draws. Across separate runs any
            // difference could just be a different camera position.
            //
            // The claim being tested is not "indirect draws are used" -- that is
            // trivially true once the code exists -- but "the same triangles are
            // drawn in fewer submissions". Triangles equal, calls lower.
            if (probe_indirect) {
                static uint32_t ind_calls = 0, ind_tris = 0;
                static uint32_t dir_calls = 0, dir_tris = 0;
                constexpr uint32_t kWarm = 20, kHalf = 60;

                const auto& gs = graph->get_stats();
                if (frame_count > kWarm && frame_count <= kWarm + kHalf) {
                    ind_calls = gs.geometry_draw_calls;
                    ind_tris  = gs.geometry_triangles;
                } else if (frame_count == kWarm + kHalf + 1) {
                    editor_state.use_indirect_draws = false;   // flip mid-run
                } else if (frame_count > kWarm + kHalf + 1 &&
                           frame_count <= kWarm + 2 * kHalf) {
                    dir_calls = gs.geometry_draw_calls;
                    dir_tris  = gs.geometry_triangles;
                } else if (frame_count > kWarm + 2 * kHalf) {
                    const bool same_tris = (ind_tris == dir_tris);
                    const bool fewer     = (ind_calls < dir_calls);
                    std::printf(
                        "{\"indirect_draw_calls\":%u,\"direct_draw_calls\":%u,"
                        "\"indirect_triangles\":%u,\"direct_triangles\":%u,"
                        "\"same_triangles\":%s,\"fewer_calls\":%s,"
                        "\"multi_draw\":%s}\n",
                        ind_calls, dir_calls, ind_tris, dir_tris,
                        same_tris ? "true" : "false",
                        fewer ? "true" : "false",
                        device.multi_draw_indirect_enabled() ? "true" : "false");
                    std::fflush(stdout);
                    spdlog::info("[indirect] {} calls / {} tris  vs  direct {} calls / {} tris",
                                 ind_calls, ind_tris, dir_calls, dir_tris);
                    break;
                }
            }

            if (capturing) {
                vkWaitForFences(device.get_device(), 1, &frame_fences[(current_frame + kMaxFrames - 1) % kMaxFrames],
                                VK_TRUE, UINT64_MAX);
                std::string shot_path = screenshot_path;
                if (!last_frame) {
                    const size_t dot = shot_path.rfind('.');
                    shot_path.insert(dot == std::string::npos ? shot_path.size() : dot, "_" + std::to_string(frame_count));
                }
                write_swapchain_capture(device, capture, shot_path);
                // Beside it, <shot>.rect: where the viewport's image sits in it,
                // in pixels (x y w h) -- scenario_run compares that part only,
                // not the panels, menus and timings around it.
                if (std::ofstream rect(shot_path + ".rect"); rect) {
                    const ImVec2 fbs = ImGui::GetIO().DisplayFramebufferScale;
                    const float sx = fbs.x > 0.0f ? fbs.x : 1.0f, sy = fbs.y > 0.0f ? fbs.y : 1.0f;
                    rect << static_cast<int>(editor_state.viewport_image_min.x * sx + 0.5f) << ' '
                         << static_cast<int>(editor_state.viewport_image_min.y * sy + 0.5f) << ' '
                         << static_cast<int>((editor_state.viewport_image_max.x - editor_state.viewport_image_min.x) * sx + 0.5f) << ' '
                         << static_cast<int>((editor_state.viewport_image_max.y - editor_state.viewport_image_min.y) * sy + 0.5f) << '\n';
                }
            }
            if (frame_limit > 0 && frame_count >= frame_limit) {
                if (shots_async) {
                    device.wait_idle();
                    for (uint32_t i = 0; i < kMaxFrames; ++i)
                        if (async_caps[i].buf != VK_NULL_HANDLE)
                            hold_swapchain_capture(device, async_caps[i], async_cap_frame[i], held_shots);
                    std::sort(held_shots.begin(), held_shots.end(),
                              [](const HeldShot& a, const HeldShot& b) { return a.frame < b.frame; });
                    write_held_shots(held_shots, screenshot_path);
                }
                spdlog::info("[frames] rendered {} frame(s); exiting as requested", frame_count);
                device.log_memory_stats();
                break;
            }

            // Collect this frame's CPU zones and report a breakdown
            // periodically (the full flame-graph UI is Stage 14).
            GWS_PROFILE_FRAME_END();
            // Feed the diagnostics ring: a freeze report then shows whether the
            // frames leading into it were already degrading or were fine right
            // up to the stall.
            g_cp.mark("frame_end");
            // GWS_TEST_LOG_GAPS=<file>: every frame's checkpoint gaps (where a frame's time goes).
            if (static const char* glog = std::getenv("GWS_TEST_LOG_GAPS"); glog) {
                static std::ofstream gl(glog, std::ios::trunc);
                gl << frame_count << " " << g_cp.all_gaps() << "\n";
            }
            // NOT delta_time: it is clamped to 50ms upstream (that clamp is why
            // the health line reads "20.0 fps" during a multi-second stall), so
            // a threshold on it can never fire. Measure the checkpoints' own span.
            if (g_cp.total_ms() >= 100.0)
                spdlog::warn("[frame-gap] frame {:.1f} ms | worst: {}",
                             g_cp.total_ms(), g_cp.worst_gap());

            if (delta_time * 1000.0f >= 100.0f)
                spdlog::warn("[frame-gap] worst: {}", g_cp.worst_gap());
            gws::diag::record_frame_ms(double(delta_time) * 1000.0);
            // Periodic health line, so editor.log carries a timeline even when
            // nothing goes wrong -- "it was fine until here" needs a "here".
            {
                static double last_health_wall = 0.0;
                // GWS_HEALTH_PERIOD=<s>: more often (measuring); every 5 s otherwise.
                static const double health_period = [] {
                    const char* e = std::getenv("GWS_HEALTH_PERIOD");
                    const double v = e ? std::atof(e) : 0.0;
                    return v > 0.0 ? v : 5.0;
                }();
                if (now_wall - last_health_wall >= health_period) {
                    last_health_wall = now_wall;
                    const auto& gs = graph->get_stats();
                    MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);
                    GlobalMemoryStatusEx(&ms);
                    // `gpu total` is GPUProfiler's whole table; the five named
                    // stages after it are a SUBSET of that total, not a
                    // decomposition of it. Without the total, this line read as
                    // a complete GPU accounting while omitting every compute
                    // pass, so a frame could show 0.5 ms of named stages and
                    // spend 8 ms in SSR.
                    // Total and breakdown are read from ONE GPUProfiler
                    // snapshot. They used to come from two places — the total
                    // from GPUProfiler here, the five named stages from
                    // g_gpu_*_ms resolved earlier in the frame — so the parts
                    // could exceed the whole and routinely did (a 9.60 ms
                    // "light" inside a 2.94 ms total). A breakdown that
                    // contradicts its own total teaches people to ignore the
                    // line, which is how the compute passes went unnoticed.
                    auto& gprof = engine::vulkan::GPUProfiler::instance();
                    std::vector<const engine::vulkan::GPUProfiler::PassTiming*> top;
                    for (const auto& [n, p] : gprof.get_all_timings()) top.push_back(&p);
                    std::sort(top.begin(), top.end(), [](const auto* a, const auto* b) {
                        return a->duration_ms > b->duration_ms;
                    });
                    std::string worst;
                    const size_t gpu_listed = ::gws::live::on(::gws::live::HealthAllGpu) ? 64 : 3;   // every timed pass
                    for (size_t i = 0; i < top.size() && i < gpu_listed; ++i) {
                        if (top[i]->duration_ms < 0.005f) break;
                        char b[64];
                        std::snprintf(b, sizeof b, " %s %.2f", top[i]->name.c_str(),
                                      top[i]->duration_ms);
                        worst += b;
                    }
                    spdlog::info("[health] frame {} | {:.1f} fps ({:.2f} ms) | draws {} tris {} "
                                 "| cull {}/{} vis | gpu total {:.2f} ms, worst:{} | {}",
                                 frame_count, delta_time > 0.0f ? 1.0f / delta_time : 0.0f,
                                 double(delta_time) * 1000.0,
                                 gs.geometry_draw_calls, gs.geometry_triangles,
                                 gs.frustum_visible_items, gs.frustum_input_items,
                                 gprof.get_total_gpu_time_ms(),
                                 worst.empty() ? std::string(" (none)") : worst,
                                 gws::diag::memory_summary());
                }
            }
#if GWS_PROFILE_ENABLED
            // debug level: per-frame profiler breakdown stays out of the
            // default console + Output panel (the Performance overlay shows
            // live timings); raise the log level to see it here.
            if (frame_count % (log_debug ? 60 : 240) == 0) {
                spdlog::debug("[profiler] {}",
                              gws::profile::Profiler::instance().format_report());
                spdlog::debug("[frame-cp] {}", g_cp.all_gaps());
            }
#endif
        }

        spdlog::info("Editor closed after {} frames", frame_count);
        gws::profile::set_phase("teardown");
        // GWS_TRACE's file. A long ring (GWS_TRACE_FRAMES) takes seconds to
        // write: the main thread is busy on purpose, not frozen -- no hang report.
        gws::diag::hang_waiting_for_events(true);
        gws::trace::shutdown();
        gws::diag::hang_waiting_for_events(false);

        // ----------------------------------------------------------------
        // Cleanup
        // ----------------------------------------------------------------
        schizo::editor::autosave().end();   // closed, not gone down: what is not saved was given up
        // Panels that own OS resources/threads go first: the ConPTY terminal
        // joins its reader thread + kills the shell child.
        spdlog::info("[exit] panels (terminal/console)...");
        editor_state.terminal.reset();
        editor_state.console.reset();

        // Stop the job workers before tearing down (joins all threads).
        spdlog::info("[exit] audio.shutdown...");
        audio.shutdown();   // stop + join the audio thread before teardown
        spdlog::info("[exit] jobs.shutdown...");
        gws::jobs::JobSystem::instance().shutdown();
        spdlog::info("[exit] device.wait_idle...");
        device.wait_idle();
        spdlog::info("[exit] imgui/render teardown...");

        if (viewport_ds != VK_NULL_HANDLE)
            ImGui_ImplVulkan_RemoveTexture(viewport_ds);
        schizo::editor::live_panel().shutdown();

        imgui.reset();  // ImGui::DestroyContext + backends shutdown

        for (auto fb : imgui_framebuffers)
            vkDestroyFramebuffer(device.get_device(), fb, nullptr);
        vkDestroyRenderPass(device.get_device(), imgui_render_pass, nullptr);

        for (uint32_t i = 0; i < kMaxFrames; ++i) {
            vkDestroyFence(device.get_device(), frame_fences[i], nullptr);
            vkDestroySemaphore(device.get_device(), acquire_sems[i], nullptr);
        }
        for (VkSemaphore sem : present_sems)
            vkDestroySemaphore(device.get_device(), sem, nullptr);
        vkFreeCommandBuffers(device.get_device(), device.get_command_pool(),
                             kMaxFrames, frame_cmds);

        // Skinned test rig — its Material returns a set to mat_pool, so free it
        // before the pool/layout below (and before the device).
        anim_demo.reset();
        imported_actor.reset();   // returns its Material's set to mat_pool before free

        // Join background workers BEFORE tearing down anything they might
        // touch. stop() cancels outstanding work and deliberately does not run
        // completion callbacks — those expect a live scene and a live device.
        editor_state.tasks.stop();

        // Scene geometry — caches must release their meshes + materials
        // before the descriptor pool / layout are destroyed.
        mat_cache.clear();
        material_assets.clear();
        asset_cache.clear();
        terrain_cache.clear();        // terrain chunk meshes (GPU buffers)
        terrain_gpu_cache.clear();    // splat materials + textures
        prim_cache.cube.reset();
        prim_cache.plane.reset();
        prim_cache.sphere.reset();
        prim_cache.cylinder.reset();
        prim_cache.capsule.reset();
        prim_cache.pyramid.reset();
        foliage_renderer.set_gpu(nullptr);
        if (graph) graph->set_geometry_extra({});
        gpu_instances.reset();
        foliage_renderer.release();
        // Rigged characters: the first-person guns, every actor, then the files
        // and textures they shared -- all before the pools and the device.
        if (flicker.enabled()) {
            device.wait_idle();
            for (auto& s : flicker.slots) flicker.take(device, s);
            flicker.dump("the run ended");
            std::this_thread::sleep_for(std::chrono::seconds(6));   // let the writer finish
            for (auto& s : flicker.slots) flicker.free_slot(device, s);
        }
        viewmodels.clear();
        held_models.clear();
        fp_body.actor.reset();
        skinned_actors.clear();
        schizo::editor::clear_skinned_asset_cache();
        vkDestroyDescriptorPool(device.get_device(), terrain_mat_pool, nullptr);
        vkDestroyDescriptorSetLayout(device.get_device(), terrain_mat_layout, nullptr);
        vkDestroyDescriptorPool(device.get_device(), mat_pool, nullptr);
        vkDestroyDescriptorSetLayout(device.get_device(), mat_layout, nullptr);

        // EVERY Vulkan-resource object must be destroyed BEFORE the device.
        // These are locals declared after `device`, so without explicit resets
        // their destructors would run AFTER device.shutdown() — the long-
        // standing exit crash (vkDestroyPipeline on a dead device inside
        // VulkanHzbCuller::destroy, and silently-invalid teardown for the
        // other passes).
        spdlog::info("[exit] releasing render passes...");
        hzb_culler.reset();
        occlusion_culler.reset();
        rt_scene.reset();
        caustics.reset();
        if (editor_state.scene_playback_manager) editor_state.scene_playback_manager->SetWaveOffset({});
        water_pass.reset();
        froxel_fog.reset();
        ddgi.reset();
        clouds.reset();
        volumetric_light.reset();
        ssr.reset();
        vxao.reset();
        ssao.reset();
        env_map.reset();
        transparent.reset();
        // Both hold host-visible mappings. They must be released BEFORE
        // device.shutdown(), or their destructors call vkUnmapMemory on a dead
        // device -- which is what this explicit list exists to prevent, and
        // what I broke by adding them and not adding them here.
        if (editor_state.material_pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device.get_device(), editor_state.material_pipeline, nullptr);
            editor_state.material_pipeline = VK_NULL_HANDLE;
        }
        schizo::editor::PlayUi::image_source() = nullptr;   // UI icons: their GPU images go before the device
        ui_images->clear();
        texture_manager_holder.reset();
        particles_pass.reset();
        indirect_draws.reset();
        graph.reset();
        post_processing.reset();
        shadow_map.reset();
        lighting.reset();
        g_buffer.reset();

        // Before device.shutdown(), not at function scope. A unique_ptr declared
        // in main outlives the explicit shutdown, so its destructor calls
        // vkDestroyDescriptorPool on a dead device -- the loader reports
        // "Invalid device" and the process exits non-zero after an otherwise
        // clean run. The same trap model_check documents for loaded scenes.
        bindless_textures.reset();
        spdlog::info("[exit] device.shutdown...");
        gpu_zones.shutdown(device.get_device());
        device.shutdown();
        spdlog::info("[exit] glfw teardown...");
        glfwDestroyWindow(glfw_window);
        glfwTerminate();
        // What teardown did not free (main's own locals aside): leaks by the zone
        // that made them (memtrack.h; GWS_MEMTRACK=0 turns the counting off).
        if (gws::mem::active()) spdlog::info("[mem] after teardown: {}", gws::mem::live_report());
        if (const std::string g = gws::memwatch::growth_report(); !g.empty())
            spdlog::warn("[memwatch] still growing at exit:\n{}", g);
        spdlog::info("[exit] clean — running remaining destructors");

        return 0;
    }
    catch (const std::exception& e) {
        spdlog::error("Exception: {}", e.what());
        std::cerr << "ERROR: " << e.what() << std::endl;
        // Caught here, so it never reached std::terminate — write a report anyway
        // (stack from this point + recent log) so it's diagnosable.
        gws::diag::write_report(std::string("caught std::exception: ") + e.what());
        return 1;
    }
}
