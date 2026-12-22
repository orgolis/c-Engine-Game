#include "profiler/profiler.h"
#include <optional>   // play-start steps as zones (the tracking tool)
#include "scene_playback_manager.h"
#include "character_controller.h"
#include "input_buffer.h"
#include "scene.h"
#include "entity.h"
#include "collider_component.h"
#include "camera_component.h"
#include "mesh_component.h"
#include "assets/mesh_asset.h"       // MeshAsset primitives â€” collider triangles without a disk read
#include "asset_path_util.h"       // resolve_asset_path / utf8_path (shared w/ render loader)
#include "terrain_component.h"
#include "foliage.h"                 // solid trees and rocks in Play
#include "water_component.h"
#include "jobs/job_system.h"        // collider meshes parsed side by side
#include "asset_manager.h"
#include "physics/jolt_physics.h"   // Stage 4 â€” Jolt-backed PhysicsWorld
#include "tinygltf.hpp"
#include <algorithm>
#include <charconv>
#include <cctype>
#include <cfloat>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <entt/entt.hpp>
#include <imgui.h>
#include <spdlog/spdlog.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <cstdint>
#include "profiler/live_switches.h"   // debug switches, changeable live

namespace schizo::editor {

namespace {

// ----------------------------------------------------------------------------
// Triangle loader for Mesh colliders.
// Output: flat 3N-vertex list, every three consecutive vertices form one
// triangle. Coordinates are in the mesh asset's own local space (no node
// hierarchy transforms applied â€” assumes the asset's mesh is already at
// origin, which is the common case for prop / level chunks).
// ----------------------------------------------------------------------------

bool LoadMeshTriangles_OBJ(const std::string& path, std::vector<glm::vec3>& out) {
    // utf8_path: non-ASCII filenames (Cyrillic etc.) fail with a narrow ifstream.
    // The whole file in one read, then parsed in place with from_chars: no
    // stream or string per line (a per-line istringstream made a 30 MB model
    // take 100+ ms, and far longer when several files parse side by side --
    // they all queue on the locale and the heap).
    std::ifstream f(utf8_path(path), std::ios::binary);
    if (!f.is_open()) return false;
    std::string buf;
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    if (size <= 0) return false;
    buf.resize(static_cast<size_t>(size));
    f.seekg(0, std::ios::beg);
    f.read(buf.data(), size);
    buf.resize(static_cast<size_t>(f.gcount()));

    const char* p   = buf.data();
    const char* end = p + buf.size();
    auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    auto skip_blank = [&](const char* q) { while (q < end && blank(*q)) ++q; return q; };
    auto read_float = [&](const char*& q) {
        q = skip_blank(q);
        if (q < end && *q == '+') ++q;
        float v = 0.0f;
        auto r = std::from_chars(q, end, v);
        if (r.ec == std::errc()) q = r.ptr;
        return v;
    };

    std::vector<glm::vec3> positions;
    std::vector<int> verts;
    while (p < end) {
        const char* eol = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end - p)));
        if (!eol) eol = end;
        if (eol - p >= 2 && p[1] == ' ' && (p[0] == 'v' || p[0] == 'f')) {
            const char* q = p + 2;
            if (p[0] == 'v') {
                glm::vec3 v;
                v.x = read_float(q); v.y = read_float(q); v.z = read_float(q);
                positions.push_back(v);
            } else {
                // Face: each "vertex/uv/normal" spec, just the position
                // index, fan-triangulated.
                verts.clear();
                while (true) {
                    while (q < eol && blank(*q)) ++q;
                    if (q >= eol) break;
                    const char* spec_end = q;
                    while (spec_end < eol && !blank(*spec_end)) ++spec_end;
                    int vi = 0;
                    const char* num = (*q == '+') ? q + 1 : q;
                    std::from_chars(num, spec_end, vi);   // stops at the '/' (0 when it is not a number)
                    q = spec_end;
                    if (vi > 0) vi -= 1;
                    else if (vi < 0) vi += static_cast<int>(positions.size());
                    else continue;
                    if (vi < 0 || vi >= static_cast<int>(positions.size())) continue;
                    verts.push_back(vi);
                }
                for (size_t i = 1; i + 1 < verts.size(); ++i) {
                    out.push_back(positions[verts[0]]);
                    out.push_back(positions[verts[i]]);
                    out.push_back(positions[verts[i + 1]]);
                }
            }
        }
        p = eol + 1;
    }
    return !out.empty();
}

bool LoadMeshTriangles_GLTF(const std::string& path, std::vector<glm::vec3>& out) {
    tinygltf::Model model;
    std::string err, warn;
    tinygltf::TinyGLTF loader;
    bool ok = false;

    // Sniff the extension (case-insensitive) to decide which loader to use.
    std::string ext;
    size_t dot = path.find_last_of('.');
    if (dot != std::string::npos) ext = path.substr(dot);
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (ext == ".glb") {
        ok = loader.LoadBinaryFromFile(&model, &err, &warn, path);
    } else {
        ok = loader.LoadASCIIFromFile(&model, &err, &warn, path);
    }
    if (!ok) {
        auto logger = spdlog::get("editor");
        if (logger) logger->warn("MeshCollider load failed for '{}': {}", path, err);
        return false;
    }

    auto fetch_positions = [&](int accessor_idx) -> std::vector<glm::vec3> {
        std::vector<glm::vec3> result;
        if (accessor_idx < 0 ||
            accessor_idx >= static_cast<int>(model.accessors.size())) return result;
        const auto& acc = model.accessors[accessor_idx];
        if (acc.type != "VEC3") return result;
        auto bytes = model.GetAccessorData(accessor_idx);
        if (bytes.size() < acc.count * sizeof(float) * 3) return result;
        const float* fp = reinterpret_cast<const float*>(bytes.data());
        result.reserve(acc.count);
        for (size_t i = 0; i < acc.count; ++i) {
            result.emplace_back(fp[i * 3 + 0], fp[i * 3 + 1], fp[i * 3 + 2]);
        }
        return result;
    };

    auto fetch_indices = [&](int accessor_idx) -> std::vector<uint32_t> {
        std::vector<uint32_t> result;
        if (accessor_idx < 0 ||
            accessor_idx >= static_cast<int>(model.accessors.size())) return result;
        const auto& acc = model.accessors[accessor_idx];
        auto bytes = model.GetAccessorData(accessor_idx);
        result.reserve(acc.count);
        if (acc.componentType == 5121 || acc.componentType == 5120) {
            // UNSIGNED_BYTE / BYTE
            for (size_t i = 0; i < acc.count; ++i) result.push_back(bytes[i]);
        } else if (acc.componentType == 5123 || acc.componentType == 5122) {
            // UNSIGNED_SHORT / SHORT
            const uint16_t* sp = reinterpret_cast<const uint16_t*>(bytes.data());
            for (size_t i = 0; i < acc.count; ++i) result.push_back(sp[i]);
        } else if (acc.componentType == 5125) {
            // UNSIGNED_INT
            const uint32_t* up = reinterpret_cast<const uint32_t*>(bytes.data());
            for (size_t i = 0; i < acc.count; ++i) result.push_back(up[i]);
        }
        return result;
    };

    for (const auto& mesh : model.meshes) {
        for (const auto& prim : mesh.primitives) {
            auto it = prim.attributes.find("POSITION");
            if (it == prim.attributes.end()) continue;
            auto positions = fetch_positions(it->second);
            if (positions.empty()) continue;

            std::vector<uint32_t> indices = fetch_indices(prim.indices);
            if (indices.empty()) {
                // Non-indexed primitive: vertices are already in triangle order.
                for (size_t i = 0; i + 2 < positions.size(); i += 3) {
                    out.push_back(positions[i + 0]);
                    out.push_back(positions[i + 1]);
                    out.push_back(positions[i + 2]);
                }
            } else {
                for (size_t i = 0; i + 2 < indices.size(); i += 3) {
                    if (indices[i] >= positions.size() ||
                        indices[i+1] >= positions.size() ||
                        indices[i+2] >= positions.size()) continue;
                    out.push_back(positions[indices[i + 0]]);
                    out.push_back(positions[indices[i + 1]]);
                    out.push_back(positions[indices[i + 2]]);
                }
            }
        }
    }
    return !out.empty();
}

bool LoadMeshTriangles(const std::string& path, std::vector<glm::vec3>& out) {
    out.clear();
    if (path.empty()) return false;
    // Resolve CWD-independently (the editor runs from build-editor/bin) â€” MUST
    // match the render mesh loader (scene_render_bridge.h) or a model renders
    // while its collider silently fails to load.
    const std::string disk = resolve_asset_path(path);
    std::string ext;
    size_t dot = disk.find_last_of('.');
    if (dot != std::string::npos) ext = disk.substr(dot);
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ext == ".obj")  return LoadMeshTriangles_OBJ(disk, out);
    if (ext == ".gltf" || ext == ".glb") return LoadMeshTriangles_GLTF(disk, out);
    auto logger = spdlog::get("editor");
    if (logger) logger->warn("MeshCollider: unsupported extension '{}' for '{}'", ext, path);
    return false;
}

} // anonymous namespace

// ----------------------------------------------------------------------------
// Collider triangles: two sources, and why the cheap one has to be tried first.
//
// BuildPhysicsWorld used to call LoadMeshTriangles() per mesh collider, which
// re-parses the OBJ off disk with getline + istringstream per line. Measured on
// a real project: Porsche 341 ms, building_04 238 ms, and a tree mesh 5 ms that
// three colliders each paid separately -- 609 ms of synchronous disk parsing in
// the frame that enters play mode.
//
// It was invisible because BeginPlayMode is called from inside ShowViewport, so
// the whole cost was billed to a profile zone named "ui_viewport" and read as a
// UI problem for six releases. The published play_mode_entry metric says 7 ms
// because the headless probe scene has no mesh colliders.
//
// A MeshAsset already in memory is used when there is one (a walk instead of
// a file read). Usually there is none: the renderer parses its models on a
// worker and keeps no CPU copy, so the first Play reads the files -- all of
// them at once on the job workers, with a parser that reads the file in one
// go (building_04 206 -> 5 ms) -- and later Plays reuse those triangles until
// a file changes (BuildPhysicsWorld, collider_meshes_).
//
// The RISK is that the two sources disagree on geometry -- a collider silently
// in the wrong place is far worse than a slow one: the OBJ reader was checked
// against the per-line one it replaced on every model in MyGame (the same
// triangles, bit for bit).
// ----------------------------------------------------------------------------

bool collider_triangles_from_disk(const std::string& path, std::vector<glm::vec3>& out) {
    return LoadMeshTriangles(path, out);
}

bool collider_triangles_from_asset(const schizo::scene::MeshComponent& mc,
                                   std::vector<glm::vec3>& out) {
    out.clear();
    auto asset = mc.GetMeshAsset();
    if (!asset) return false;
    for (const auto& prim : asset->GetPrimitives()) {
        // Indexed triangles only. A primitive with no indices would need its
        // own draw-mode handling, and guessing would fabricate geometry.
        if (prim.indices.size() < 3) continue;
        out.reserve(out.size() + prim.indices.size());
        for (size_t i = 0; i + 2 < prim.indices.size(); i += 3) {
            const uint32_t a = prim.indices[i], b = prim.indices[i + 1], c = prim.indices[i + 2];
            if (a >= prim.vertices.size() || b >= prim.vertices.size() ||
                c >= prim.vertices.size())
                continue;                       // corrupt index: drop the tri, not the mesh
            out.push_back(prim.vertices[a].position);
            out.push_back(prim.vertices[b].position);
            out.push_back(prim.vertices[c].position);
        }
    }
    return !out.empty();
}

ScenePlaybackManager::ScenePlaybackManager() = default;

ScenePlaybackManager::~ScenePlaybackManager() {
    StopPlayback();
}

bool ScenePlaybackManager::StartPlayback(std::shared_ptr<schizo::scene::Scene> scene) {
    if (is_playing_) {
        auto logger = spdlog::get("editor");
        if (logger) logger->warn("Scene already playing");
        return false;
    }

    scene_ = scene;

    // Snapshot BEFORE finding the player. If the user has the player
    // selected and play setup fails, we still want a clean restore path.
    { GWS_PROFILE_ZONE("play.snapshot"); CaptureSceneSnapshot(); }

    // Find and setup player entity
    if (!FindAndSetupPlayer()) {
        auto logger = spdlog::get("editor");
        if (logger) logger->error("Failed to find player entity in scene");
        entity_snapshots_.clear();
        scene_ = nullptr;
        return false;
    }

    // Attach character controller
    if (!AttachCharacterController()) {
        auto logger = spdlog::get("editor");
        if (logger) logger->error("Failed to attach character controller");
        entity_snapshots_.clear();
        scene_ = nullptr;
        player_entity_ = nullptr;
        return false;
    }

    // Resolve the authored camera used for playback. Playback does not choose
    // first-person, third-person, top-down, etc.; that is game code.
    { GWS_PROFILE_ZONE("play.camera"); SetupPlaybackCamera(); }
    if (!playback_camera_) {
        auto logger = spdlog::get("editor");
        if (logger) logger->error("Failed to set up player camera");
        entity_snapshots_.clear();
        scene_ = nullptr;
        player_entity_ = nullptr;
        player_controller_ = nullptr;
        return false;
    }

    // Phase 2: build a fresh PhysicsWorld from any ColliderComponents in the
    // scene. The player entity is deliberately excluded â€” Phase 3 will give
    // it a Kinematic body of its own.
    { GWS_PROFILE_ZONE("play.physics_world"); BuildPhysicsWorld(); }

    is_playing_ = true;
    fp_cam_known_ = rig_was_third_ = orbit_active_ = false;
    face_on_ = look_on_ = false;
    is_paused_ = false;
    is_cursor_captured_ = true;  // Host will hide+lock the OS cursor
    is_input_focused_ = false;   // Host enables this only for the focused scene surface
    mouse_delta_x_ = 0.0f;
    mouse_delta_y_ = 0.0f;
    playback_time_ = 0.0f;
    is_on_ground_ = false;

    if (auto camera_transform = playback_camera_->GetTransform())
        camera_position_ = camera_transform->GetWorldPosition();

    // Initialize controller position from player.
    if (player_entity_) {
        auto player_pos = player_entity_->GetTransform()->GetWorldPosition();
        if (player_controller_) {
            player_controller_->SetPosition(player_pos);
            player_controller_->SetGrounded(player_pos.y <= GROUND_LEVEL);
        }
    }

    auto logger = spdlog::get("editor");
    if (logger) logger->info("Scene playback started with camera: {}",
                             playback_camera_ ? playback_camera_->GetName() : "none");

    return true;
}

void ScenePlaybackManager::StopPlayback() {
    // Tear down the physics world FIRST so the bodies' raw pointers in the
    // world don't outlive the unique_ptrs we own in entity_bodies_.
    TearDownPhysicsWorld();

    // Restore scene state captured at StartPlayback. Doing this before clearing
    // scene_ so RestoreSceneSnapshot can find the entities.
    if (is_playing_) {
        RestoreSceneSnapshot();
    }
    entity_snapshots_.clear();

    is_playing_ = false;
    is_paused_ = false;
    is_cursor_captured_ = false;  // Host will restore the OS cursor
    is_input_focused_ = false;
    mouse_delta_x_ = 0.0f;
    mouse_delta_y_ = 0.0f;
    playback_time_ = 0.0f;
    is_on_ground_ = false;
    player_entity_ = nullptr;
    playback_camera_ = nullptr;
    player_controller_ = nullptr;
    scene_ = nullptr;

    auto logger = spdlog::get("editor");
    if (logger) logger->info("Scene playback stopped");
}

void ScenePlaybackManager::Update(float delta_time) {
    if (!is_playing_ || is_paused_ || !player_entity_) {
        return;
    }

    last_dt_ = delta_time;
    if (game_paused_) {   // a pause menu: the world stands still, the camera stays put
        UpdateCamera();
        return;
    }
    playback_time_ += delta_time;

    UpdateMouseLook();
    UpdateDryShapes();
    DriveCharacterController(delta_time);
    // Physics runs after the player is integrated so any future Kinematic
    // player body (Phase 3) gets to update its target position before the
    // world resolves Dynamic-vs-Kinematic contacts.
    StepPhysics(delta_time);
    UpdateCamera();
}

bool ScenePlaybackManager::FindAndSetupPlayer() {
    if (!scene_) return false;
    
    // Try to find entity named "Player"
    player_entity_ = scene_->GetEntityByName("Player");
    
    if (!player_entity_) {
        auto logger = spdlog::get("editor");
        if (logger) logger->warn("No entity named 'Player' found in scene");
        return false;
    }
    
    auto logger = spdlog::get("editor");
    if (logger) logger->info("Player entity found: {}", player_entity_->GetName());
    
    return true;
}

bool ScenePlaybackManager::AttachCharacterController() {
    if (!player_entity_ || !scene_) return false;

    try {
        // CharacterController is constructed with an entt::entity but never
        // dereferences a registry â€” its subsystems (GroundDetector, etc.) just
        // hold the id. entt::null is fine because we feed position/ground state
        // via SetPosition/SetGrounded from the scene's Entity instead.
        player_controller_ = std::make_shared<engine::character::CharacterController>(
            entt::null);

        auto logger = spdlog::get("editor");
        if (logger) logger->info("CharacterController attached to player '{}'",
                                 player_entity_->GetName());
        return true;
    } catch (const std::exception& e) {
        auto logger = spdlog::get("editor");
        if (logger) logger->error("Exception when attaching CharacterController: {}",
                                  e.what());
        return false;
    }
}

void ScenePlaybackManager::UpdateCamera() {
    if (!playback_camera_) return;
    if (auto camera_transform = playback_camera_->GetTransform()) {
        // Without a Camera Rig, playback observes the camera transform; it does
        // not impose a camera mode or a hard-coded gameplay offset. With one
        // (third person), the camera goes behind and beside the player, looking
        // the way it looks, kept in front of walls. Back out of third person (a
        // gun drawn after a blade), the camera goes back to its place on the player.
        if (!fp_cam_known_) { fp_cam_local_ = camera_transform->GetLocalPosition(); fp_cam_known_ = true; }
        const bool third = rig_set_ && camera_rig_.third_person && player_entity_ && physics_world_;
        if (!third && rig_was_third_) camera_transform->SetLocalPosition(fp_cam_local_);
        rig_was_third_ = third;
        if (orbit_active_ && third)
            camera_transform->SetWorldRotation(glm::angleAxis(orbit_yaw_, glm::vec3(0.0f, 1.0f, 0.0f)) *
                                               glm::angleAxis(orbit_pitch_, glm::vec3(1.0f, 0.0f, 0.0f)));
        if (third) {
            auto pt = player_entity_->GetTransform();
            const glm::vec3 centre = player_char_id_ != 0xFFFFFFFFu
                                         ? physics_world_->character_position(player_char_id_)
                                         : pt->GetWorldPosition();
            const glm::vec3 pivot = centre + glm::vec3(0.0f, camera_rig_.height, 0.0f);
            const glm::vec3 view = glm::normalize(camera_transform->GetWorldRotation() * glm::vec3(0.0f, 0.0f, -1.0f));
            glm::vec3 right = orbit_active_ ? glm::vec3(std::cos(orbit_yaw_), 0.0f, -std::sin(orbit_yaw_)) : pt->GetRight();
            right.y = 0.0f;
            right = glm::length(right) > 1e-4f ? glm::normalize(right) : glm::vec3(1.0f, 0.0f, 0.0f);
            physics::PhysicsWorld& pw = *physics_world_;
            const glm::vec3 pos = schizo::ecs::place_camera_rig(
                camera_rig_, pivot, view, right, rig_aiming_,
                [&pw](const glm::vec3& o, const glm::vec3& d, float m) {
                    const physics::RayHit h = pw.raycast(o, d, m);
                    return h.hit ? h.distance : -1.0f;
                },
                last_dt_);
            camera_transform->SetWorldPosition(pos);
        }
        camera_position_ = camera_transform->GetWorldPosition();
    }
}

void ScenePlaybackManager::UpdateMouseLook() {
    if (!player_entity_) return;
    auto player_transform = player_entity_->GetTransform();
    if (!player_transform) return;

    // While the cursor is captured the host (main.cpp) feeds raw GLFW deltas
    // through OnMouseDelta() â€” ImGui's NoMouse flag zeros io.MousePos so we
    // cannot read it here. Yaw is applied to the player body; pitch is applied
    // to the one player camera for up/down look.
    // Orbit: the mouse turns the camera round the player, not the player (it is
    // turned toward where it goes in DriveMovement); a lock-on keeps its target in view.
    const bool orbit = rig_set_ && camera_rig_.third_person && camera_rig_.orbit && playback_camera_ && physics_world_;
    if (orbit != orbit_active_) {
        if (orbit) {
            const glm::vec3 f = player_transform->GetForward();
            orbit_yaw_ = std::atan2(-f.x, -f.z);
            orbit_pitch_ = glm::clamp(glm::eulerAngles(playback_camera_->GetTransform()->GetLocalRotation()).x, -1.3f, 1.2f);
        } else if (playback_camera_) {
            // Back to the mouse turning the player: it faces where the camera looked.
            player_transform->SetWorldRotation(glm::angleAxis(orbit_yaw_, glm::vec3(0.0f, 1.0f, 0.0f)));
            playback_camera_->GetTransform()->SetLocalRotation(glm::quat(glm::vec3(orbit_pitch_, 0.0f, 0.0f)));
        }
        orbit_active_ = orbit;
    }
    if (orbit_active_) {
        const float sens = 0.0025f * look_scale_;
        if (HasInputFocus()) {
            orbit_yaw_ -= mouse_delta_x_ * sens;
            orbit_pitch_ = glm::clamp(orbit_pitch_ - mouse_delta_y_ * sens * (look_invert_ ? -1.0f : 1.0f), -1.3f, 1.2f);
        }
        if (look_on_) {
            const glm::vec3 eye = player_transform->GetWorldPosition() + glm::vec3(0.0f, camera_rig_.height, 0.0f);
            const glm::vec3 to = look_point_ - eye;
            const float flat = std::sqrt(to.x * to.x + to.z * to.z);
            if (flat > 0.4f) {
                float d = std::atan2(-to.x, -to.z) - orbit_yaw_;
                while (d > 3.14159265f) d -= 6.2831853f;
                while (d < -3.14159265f) d += 6.2831853f;
                const float dt = std::clamp(last_dt_, 0.0f, 0.1f);
                orbit_yaw_ += d * (1.0f - std::exp(-9.0f * dt));
                // A little down at it, never steeply (a target close by is not looked down on).
                const float want_pitch = glm::clamp(std::atan2(to.y, std::max(flat, 4.0f)) - 0.12f, -0.4f, 0.25f);
                orbit_pitch_ += (want_pitch - orbit_pitch_) * (1.0f - std::exp(-5.0f * dt));
            }
        }
        mouse_delta_x_ = 0.0f;
        mouse_delta_y_ = 0.0f;
        return;
    }
    if (HasInputFocus()) {
        const float MOUSE_SENSITIVITY = 0.0025f * look_scale_;  // radians per pixel, times the player's setting

        if (std::abs(mouse_delta_x_) > 0.0f) {
            float yaw_angle = -mouse_delta_x_ * MOUSE_SENSITIVITY;
            player_transform->Rotate(glm::vec3(0.0f, 1.0f, 0.0f), yaw_angle);
        }

        if (std::abs(mouse_delta_y_) > 0.0f && playback_camera_) {
            auto camera_transform = playback_camera_->GetTransform();
            if (camera_transform) {
                // GLFW cursor Y grows downward, and a positive rotation around
                // local X tilts the camera up. Negate so pushing the mouse
                // forward (cursor Y decreasing) looks up â€” standard FPS feel.
                float pitch_angle = -mouse_delta_y_ * MOUSE_SENSITIVITY * (look_invert_ ? -1.0f : 1.0f);
                glm::quat current_rot = camera_transform->GetLocalRotation();
                glm::vec3 euler = glm::eulerAngles(current_rot);
                euler.x = glm::clamp(euler.x + pitch_angle, -1.57f, 1.57f);
                camera_transform->SetLocalRotation(glm::quat(euler));
            }
        }
    }
    mouse_delta_x_ = 0.0f;
    mouse_delta_y_ = 0.0f;
}

void ScenePlaybackManager::DriveCharacterController(float delta_time) {
    if (!player_entity_ || !player_controller_) return;
    auto player_transform = player_entity_->GetTransform();
    if (!player_transform) return;

    // 1. Sync world position into the controller before it ticks, and
    //    determine grounded state via a short downward raycast from just
    //    below the player capsule's bottom. The previous code clamped
    //    against a hard-coded y=0 floor; with Phase 3 the ground is
    //    whatever Static body the cast hits within ~10cm of the feet.
    glm::vec3 player_pos = player_transform->GetWorldPosition();
    player_controller_->SetPosition(player_pos);
    player_controller_->SetGrounded(is_on_ground_);

    // With a physics character the moves come from ecs/gameplay_movement.h:
    // crouch, slide, dash, mantle, glide, wall run, climb and swim as well as
    // walking and jumping. The older controller below only runs without one.
    if (player_char_id_ != 0xFFFFFFFFu && physics_world_) {
        DriveMovement(delta_time);
        return;
    }

    // 2. Build the input action from the keyboard and hand it to the
    //    controller. Cursor capture is also the play-input focus: after Escape
    //    releases it, the simulation keeps ticking but WASD/Shift/Space cannot
    //    control the character until the user clicks back into the scene.
    //    Calling ProcessInput directly bypasses the input buffer, which is fine
    //    for editor playback â€” the buffer is for network sync.
    engine::character::InputAction input;
    if (HasInputFocus()) {
        if (ImGui::IsKeyDown(ImGuiKey_W)) input.forward += 1.0f;
        if (ImGui::IsKeyDown(ImGuiKey_S)) input.forward -= 1.0f;
        if (ImGui::IsKeyDown(ImGuiKey_D)) input.lateral += 1.0f;
        if (ImGui::IsKeyDown(ImGuiKey_A)) input.lateral -= 1.0f;
        if (ImGui::IsKeyDown(ImGuiKey_LeftShift) ||
            ImGui::IsKeyDown(ImGuiKey_RightShift)) {
            input.sprint = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Space)) input.jump = true;
    }
    player_controller_->ProcessInput(input);

    // 3. Tick the controller: state machine, gravity-or-clamp, stamina, dash.
    player_controller_->Update(delta_time);

    // 4. The controller produces a velocity in its own (input-aligned) axis
    //    frame: input.lateral â†’ +x, input.forward â†’ +z. Project onto the
    //    player's basis (yaw-rotated) so movement follows facing direction.
    glm::vec3 cv = player_controller_->GetVelocity();
    glm::vec3 right    = player_transform->GetRight();
    glm::vec3 forward  = player_transform->GetForward();
    glm::vec3 world_velocity = right * cv.x + forward * cv.z;
    world_velocity.y = cv.y;

    // 5. Swimming: when the player's torso is under a PHYSICAL water surface,
    //    replace the controller's gravity-driven vertical velocity with a swim
    //    model â€” damped movement, gentle sink, Space to swim up. Above the
    //    surface the normal gravity/jump behavior resumes (so you bob).
    {
        glm::vec2 current(0.0f);
        const float wl = WaterAt(player_pos, &current);
        if (wl > -1e9f && player_pos.y + 0.4f < wl) {
            world_velocity.x = world_velocity.x * 0.6f + current.x;   // carried by the current
            world_velocity.z = world_velocity.z * 0.6f + current.y;
            float vy = glm::clamp(world_velocity.y, -8.0f, 8.0f) * 0.35f - 0.4f;
            if (HasInputFocus() && ImGui::IsKeyDown(ImGuiKey_Space))
                vy = 3.0f;                                           // swim up
            world_velocity.y = vy;
        }
    }

    // 6. Drive the Jolt character with the controller's full velocity (the
    //    controller already owns gravity/jump in world_velocity.y). Jolt does
    //    the collide-and-slide; StepPhysics writes the corrected position back
    //    to the entity transform.
    if (player_char_id_ != 0xFFFFFFFFu && physics_world_) {
        physics_world_->update_character(player_char_id_, world_velocity, delta_time);
    }
}

void ScenePlaybackManager::DriveMovement(float delta_time) {
    namespace ecs = schizo::ecs;
    auto pt = player_entity_->GetTransform();
    physics::PhysicsWorld& pw = *physics_world_;
    const uint32_t id = player_char_id_;

    const glm::vec3 center = pw.character_position(id);
    const float     cyl = pw.character_height(id);
    ecs::MoveBody body;
    body.radius = player_radius_;
    body.height = cyl + 2.0f * player_radius_;
    body.standing_height = player_standing_cyl_ + 2.0f * player_radius_;
    body.feet = center - glm::vec3(0.0f, 0.5f * body.height, 0.0f);
    body.grounded = is_on_ground_;
    body.ground_normal = pw.character_ground_normal(id);
    glm::vec2 current(0.0f);
    {
        const float wl = WaterAt(center, &current);
        body.in_water = wl > -1e9f && center.y + 0.4f < wl;
        if (!body.in_water) current = glm::vec2(0.0f);
    }

    ecs::MoveInput in;
    if (scripted_input_set_) {
        in = scripted_input_;
    } else if (HasInputFocus() && actions_) {
        // The player's controls by action, so a rebound key moves the player too.
        const auto& a = *actions_;
        if (a.down("move_forward")) in.move.y += 1.0f;
        if (a.down("move_back"))    in.move.y -= 1.0f;
        if (a.down("move_right"))   in.move.x += 1.0f;
        if (a.down("move_left"))    in.move.x -= 1.0f;
        in.sprint = a.down("sprint");
        in.crouch = a.down("crouch");
        in.jump_pressed = a.pressed("jump");
        in.jump_held = a.down("jump");
        in.dash_pressed = a.pressed("dash");
    }
    in.forward = pt->GetForward();
    in.right = pt->GetRight();
    if (orbit_active_) {   // the camera's way, not the player's
        in.forward = glm::vec3(-std::sin(orbit_yaw_), 0.0f, -std::cos(orbit_yaw_));
        in.right = glm::vec3(std::cos(orbit_yaw_), 0.0f, -std::sin(orbit_yaw_));
    }
    move_intent_ = in.forward * in.move.y + in.right * in.move.x;
    move_intent_.y = 0.0f;
    if (glm::length(move_intent_) > 1.0f) move_intent_ = glm::normalize(move_intent_);
    const bool in_melee_move = melee_move_;
    // Melee: a move's clip carries the player; a drawn blade's dash key is its dodge.
    if (melee_drawn_) in.dash_pressed = false;
    if (melee_move_) {
        in.move = glm::vec2(0.0f);
        in.sprint = false;
        in.jump_pressed = false;
        in.dash_pressed = false;
    }

    auto ray = [this, &pw](const glm::vec3& o, const glm::vec3& d, float max_d) {
        ecs::MoveHit h;
        const physics::RayHit r = pw.raycast(o, d, max_d);
        if (!r.hit) return h;
        h.hit = true;
        h.distance = r.distance;
        h.point = r.position;
        h.normal = r.normal;
        if (climbable_query_) {
            auto it = climbable_bodies_.find(r.body);
            if (it == climbable_bodies_.end()) {
                const uint32_t eid = EntityForBody(r.body);
                it = climbable_bodies_.emplace(r.body, eid != 0 && climbable_query_(eid)).first;
            }
            h.climbable = it->second;
        }
        return h;
    };
    // Bonuses (passives, buffs): faster, more jumps in the air -- this step only.
    const ecs::MovementSettings base_settings = player_movement_.settings;
    if (move_bonus_pct_ != 0.0f || walk_bonus_pct_ != 0.0f || extra_jumps_ != 0) {
        const float k = std::max(0.2f, 1.0f + move_bonus_pct_ / 100.0f);
        auto& ms = player_movement_.settings;
        ms.walk_speed *= std::max(0.2f, k + walk_bonus_pct_ / 100.0f); ms.sprint_speed *= k; ms.crouch_speed *= k; ms.swim_speed *= k;
        ms.air_jumps = std::max(0, ms.air_jumps + extra_jumps_);
    }
    ecs::MoveResult res = ecs::step_movement(player_movement_, in, body, ray, delta_time);
    player_movement_.settings = base_settings;
    if (melee_move_ && delta_time > 1e-5f) {
        // The clip's root motion along the ground (gravity, a slope, a wall still the world's).
        res.velocity.x = melee_delta_.x / delta_time;
        res.velocity.z = melee_delta_.z / delta_time;
        player_movement_.state.velocity.x = res.velocity.x;
        player_movement_.state.velocity.z = res.velocity.z;
    }
    melee_move_ = false;
    melee_delta_ = glm::vec3(0.0f);
    if (std::abs(res.height - body.height) > 1e-3f)
        pw.set_character_height(id, std::max(0.05f, res.height - 2.0f * player_radius_));
    // In a river the current carries the swimmer (on top of the stroke, not
    // into it: the stroke's own speed is unchanged).
    pw.update_character(id, res.velocity + glm::vec3(current.x, 0.0f, current.y), delta_time);

    // The turn: toward what it is locked on to; else, orbiting, toward where it goes.
    // (In a melee move its clip and its tracking turn it: the host.)
    if (!in_melee_move) {
        glm::vec3 want(0.0f);
        float rate = camera_rig_.turn_rate;
        if (face_on_) { want = face_dir_; rate = face_rate_; }
        else if (orbit_active_ && glm::length(move_intent_) > 0.1f) want = move_intent_;
        want.y = 0.0f;
        glm::vec3 fwd = pt->GetForward();
        fwd.y = 0.0f;
        if (glm::length(want) > 1e-3f && glm::length(fwd) > 1e-3f) {
            want = glm::normalize(want);
            fwd = glm::normalize(fwd);
            const float ang = std::atan2(fwd.z * want.x - fwd.x * want.z, glm::dot(fwd, want));
            const float step = glm::radians(std::max(1.0f, rate)) * delta_time;
            pt->Rotate(glm::vec3(0.0f, 1.0f, 0.0f), std::clamp(ang, -step, step));
        }
    }
    face_on_ = false;

    if (player_controller_) {   // keep the older controller's view in step (panel, stats)
        player_controller_->SetPosition(center);
        player_controller_->SetGrounded(is_on_ground_);
        player_controller_->SetVelocity(res.velocity);
    }
}

void ScenePlaybackManager::TeleportPlayer(const glm::vec3& position, const glm::quat& rotation,
                                          const glm::quat* camera_local) {
    if (!player_entity_) return;
    auto t = player_entity_->GetTransform();
    t->SetWorldPosition(position);
    t->SetWorldRotation(rotation);
    if (camera_local && playback_camera_) playback_camera_->GetTransform()->SetLocalRotation(*camera_local);
    if (physics_world_ && player_char_id_ != 0xFFFFFFFFu)
        physics_world_->set_character_position(player_char_id_, position + player_collider_offset_);
    player_movement_.state.velocity = glm::vec3(0.0f);
    player_movement_.state.mode = schizo::ecs::MoveMode::Air;   // lands where it is put
    if (player_controller_) player_controller_->SetVelocity(glm::vec3(0.0f));
}

void ScenePlaybackManager::ApplyOriginShift(const glm::vec3& shift) {
    if (shift == glm::vec3(0.0f) || !is_playing_) return;

    // 1) The simulation. Bodies AND the player character; the character is not
    //    a rigid body, so it is not in the body list.
    if (physics_world_) physics_world_->translate_world(shift);
    last_ground_ += shift;
    world_floor_ += shift.y;

    // 2) The restore snapshot. Roots only -- a child's local position is
    //    relative to its parent and the rebase never touched it. Shifting
    //    children too would move them twice on Stop.
    if (scene_) {
        for (const auto& ent : scene_->GetEntities()) {
            if (!ent || ent->GetParent()) continue;
            auto it = entity_snapshots_.find(ent->GetId());
            if (it != entity_snapshots_.end()) it->second.local_position += shift;
        }
    }

    // 3) Physical water. Gathered once at play start, in world space.
    for (WaterVolume& wv : water_volumes_) {
        wv.center_xz += glm::vec2(shift.x, shift.z);
        wv.level     += shift.y;
        for (glm::vec4& q : wv.path) { q.x += shift.x; q.y += shift.z; q.z += shift.y; }
        for (glm::vec4& q : wv.river.path) { q.x += shift.x; q.y += shift.y; q.z += shift.z; }
    }
    water_map_.origin += glm::vec2(shift.x, shift.z);
    water_field_.origin += glm::vec2(shift.x, shift.z);
    for (float& l : water_field_.level) if (l > -1e29f) l += shift.y;

    // 4) Cached world-space camera position follows the same rebase.
    camera_position_ += shift;
}

void ScenePlaybackManager::CaptureSceneSnapshot() {
    entity_snapshots_.clear();
    if (!scene_) return;
    for (const auto& ent : scene_->GetEntities()) {
        if (!ent) continue;
        auto t = ent->GetTransform();
        if (!t) continue;
        EntitySnapshot snap;
        snap.local_position = t->GetLocalPosition();
        snap.local_rotation = t->GetLocalRotation();
        snap.local_scale    = t->GetLocalScale();
        entity_snapshots_[ent->GetId()] = snap;
    }
    auto logger = spdlog::get("editor");
    if (logger) logger->debug("Captured snapshot of {} entity transforms",
                              entity_snapshots_.size());
}

void ScenePlaybackManager::RestoreSceneSnapshot() {
    if (!scene_) return;
    size_t restored = 0;
    for (const auto& ent : scene_->GetEntities()) {
        if (!ent) continue;
        auto it = entity_snapshots_.find(ent->GetId());
        if (it == entity_snapshots_.end()) continue;
        auto t = ent->GetTransform();
        if (!t) continue;
        t->SetLocalPosition(it->second.local_position);
        t->SetLocalRotation(it->second.local_rotation);
        t->SetLocalScale(it->second.local_scale);
        ++restored;
    }
    auto logger = spdlog::get("editor");
    if (logger) logger->debug("Restored {} entity transforms from snapshot",
                              restored);
}

void ScenePlaybackManager::SetupPlaybackCamera() {
    auto logger = spdlog::get("editor");
    if (!player_entity_ || !scene_) {
        if (logger) logger->error("SetupPlaybackCamera: player or scene is null");
        return;
    }

    auto find_child = [this](const std::string& name) -> std::shared_ptr<schizo::scene::Entity> {
        for (const auto& child : player_entity_->GetChildren()) {
            if (child && child->GetName() == name) return child;
        }
        return nullptr;
    };

    // New scenes use one PlayerCamera. Legacy names are accepted only so old
    // projects remain loadable; no gameplay meaning is assigned to the names.
    playback_camera_ = find_child("PlayerCamera");
    if (!playback_camera_) playback_camera_ = find_child("Camera");
    if (!playback_camera_) playback_camera_ = find_child("FirstPersonCamera");
    if (!playback_camera_) playback_camera_ = find_child("ThirdPersonCamera");

    if (!playback_camera_) {
        playback_camera_ = scene_->CreateEntity("PlayerCamera");
        if (!playback_camera_) return;
        playback_camera_->SetParent(player_entity_);
        playback_camera_->SetTag("Camera");
        if (logger) logger->info("Playback camera: created PlayerCamera");
    }

    // Preserve the authored transform exactly. Playback only ensures that the
    // selected camera really is a camera; camera rigs/modes belong to game code.
    if (!playback_camera_->GetComponent<schizo::scene::CameraComponent>())
        playback_camera_->AddComponent<schizo::scene::CameraComponent>();

    if (logger) logger->info("Playback camera: '{}' (authored transform preserved)",
                             playback_camera_->GetName());
}

static bool fill_collider_shape(const schizo::scene::ColliderComponent& c, const glm::vec3& world_scale,
                                schizo::physics::BodyDesc& d) {
    using schizo::physics::ShapeType;
    switch (c.GetShape()) {
        case schizo::scene::ColliderShape::Box:
            d.shape = ShapeType::Box;
            d.half_extents = c.GetHalfExtents() * world_scale;
            return true;
        case schizo::scene::ColliderShape::Sphere:
            d.shape = ShapeType::Sphere;
            d.radius = c.GetRadius() * std::max({world_scale.x, world_scale.y, world_scale.z});
            return true;
        case schizo::scene::ColliderShape::Capsule:
            d.shape  = ShapeType::Capsule;
            d.radius = c.GetRadius() * std::max(world_scale.x, world_scale.z);
            d.height = c.GetHeight() * world_scale.y;   // full cylinder span
            return true;
        case schizo::scene::ColliderShape::Cylinder:
            d.shape  = ShapeType::Cylinder;
            d.radius = c.GetRadius() * std::max(world_scale.x, world_scale.z);
            d.height = c.GetHeight() * world_scale.y;
            return true;
        case schizo::scene::ColliderShape::Plane:
            // Jolt has no infinite plane body â€” approximate with a large,
            // thin box (the authored normal is assumed +Y for ground).
            d.shape = ShapeType::Box;
            d.half_extents = glm::vec3(500.0f, 0.05f, 500.0f);
            return true;
        default:
            return false;   // Mesh handled on the dedicated path below
    }
}

void ScenePlaybackManager::BuildPhysicsWorld() {
    TearDownPhysicsWorld();
    if (!scene_) return;

    // Triangle sources for this build. Counted rather than merely used, because
    // "it got faster" and "it stopped reading the disk" are different claims and
    // only the second one is the fix â€” a silent fallback to the disk path would
    // restore the 609 ms stall with nothing in the log to say so.
    std::unordered_map<std::string, std::vector<glm::vec3>> tri_memo;
    size_t stats_from_asset = 0, stats_from_disk = 0, stats_from_memo = 0;

    using namespace schizo::physics;
    physics_world_ = std::make_unique<PhysicsWorld>();
    if (!physics_world_->init(glm::vec3(0.0f, -9.81f, 0.0f))) {
        auto logger = spdlog::get("editor");
        if (logger) logger->error("BuildPhysicsWorld: Jolt PhysicsWorld init failed");
        physics_world_.reset();
        return;
    }

    size_t built = 0;
    auto logger = spdlog::get("editor");

    // Mesh colliders' triangles, before the bodies: from the last Play when
    // the file has not changed, from a mesh asset already in memory, or else
    // parsed from disk -- all the files at once, on the job workers, instead
    // of one after another on this thread (the renderer parses its meshes on
    // a worker and keeps no CPU copy, so this used to be a synchronous load
    // per file in the frame that entered Play).
    {
        GWS_PROFILE_ZONE("physics.collider_meshes");
        std::vector<std::string> to_parse;
        for (const auto& ent : scene_->GetEntities()) {
            if (!ent || !ent->IsActiveInHierarchy()) continue;
            auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
            auto* mc = ent->GetMeshComponent();
            if (!col || col->GetShape() != schizo::scene::ColliderShape::Mesh || !mc || mc->mesh_path.empty()) continue;
            const std::string& path = mc->mesh_path;
            if (tri_memo.count(path)) continue;
            std::error_code ec;
            const auto stamp = std::filesystem::last_write_time(utf8_path(resolve_asset_path(path)), ec);
            if (auto it = collider_meshes_.find(path); it != collider_meshes_.end() && !ec && it->second.stamp == stamp) {
                tri_memo.emplace(path, it->second.tris);
                ++stats_from_memo;
                continue;
            }
            if (mc->use_asset_mesh && schizo::assets::AssetManager::GetInstance().GetMesh(path)) {
                std::vector<glm::vec3> tris;
                if (collider_triangles_from_asset(*mc, tris) && !tris.empty()) {
                    collider_meshes_[path] = {ec ? std::filesystem::file_time_type{} : stamp, tris};
                    tri_memo.emplace(path, std::move(tris));
                    ++stats_from_asset;
                    continue;
                }
            }
            if (std::find(to_parse.begin(), to_parse.end(), path) == to_parse.end()) to_parse.push_back(path);
        }
        std::vector<std::vector<glm::vec3>> parsed(to_parse.size());
        auto parse = [&](size_t i) {
            GWS_PROFILE_ZONE("physics.collider_parse");
            if (!collider_triangles_from_disk(to_parse[i], parsed[i])) parsed[i].clear();
        };
        auto& js = gws::jobs::JobSystem::instance();
        if (js.initialized() && to_parse.size() > 1)
            js.parallel_for(0, to_parse.size(), parse, 1);
        else
            for (size_t i = 0; i < to_parse.size(); ++i) parse(i);
        for (size_t i = 0; i < to_parse.size(); ++i) {
            if (parsed[i].empty()) continue;   // the per-body path tries again, and says why it fails
            std::error_code ec;
            const auto stamp = std::filesystem::last_write_time(utf8_path(resolve_asset_path(to_parse[i])), ec);
            collider_meshes_[to_parse[i]] = {ec ? std::filesystem::file_time_type{} : stamp, parsed[i]};
            tri_memo.emplace(to_parse[i], std::move(parsed[i]));
            ++stats_from_disk;
        }
    }
    // Rivers are shaped as the renderer shapes them (water_shape.h): from all
    // the scene's still water, rivers and ground.
    namespace sw = schizo::scene::water;
    sw::WaterSet water_set;
    std::vector<sw::RiverIn> shape_rivers;
    std::vector<int> shape_volume;   // the volume each river is (-1: not physical)
    std::vector<std::pair<glm::vec3, std::shared_ptr<schizo::scene::TerrainComponent>>> ground_terrains;
    std::optional<gws::profile::ScopedZone> bodies_zone;
    bodies_zone.emplace("physics.bodies");
    for (const auto& ent : scene_->GetEntities()) {
        if (!ent || !ent->IsActiveInHierarchy()) continue;

        // PHYSICAL water volumes (buoyancy + swimming). Standalone
        // WaterComponent: entity Y is the surface level.
        if (auto wcomp = ent->GetComponent<schizo::scene::WaterComponent>()) {
            // Every surface shapes the rivers, physical or not (as drawn).
            if (auto wt0 = ent->GetTransform()) {
                const glm::vec3 wp = wt0->GetWorldPosition();
                if (wcomp->IsRiver()) {
                    shape_rivers.push_back({{}, wcomp->GetWaveSpeed()});
                    for (const glm::vec4& q : wcomp->GetPath())
                        shape_rivers.back().path.push_back(glm::vec4(wp.x + q.x, wp.y + q.z, wp.z + q.y, q.w));
                    shape_volume.push_back(wcomp->IsPhysical() ? static_cast<int>(water_volumes_.size()) : -1);
                } else if (wcomp->HasMask()) {
                    water_set.still.push_back({wp, wcomp->GetSize(), wcomp->GetMaskNx(), wcomp->GetMaskNz(), wcomp->GetMask(),
                                               wcomp->GetPriority(), wcomp->IsPhysical()});
                } else {
                    water_set.still.push_back({wp, wcomp->GetSize(), 0, 0, {}, wcomp->GetPriority(), wcomp->IsPhysical()});
                }
            }
            if (wcomp->IsPhysical()) {
                auto wt = ent->GetTransform();
                if (wt) {
                    WaterVolume v;
                    const glm::vec3 wp = wt->GetWorldPosition();
                    v.center_xz = glm::vec2(wp.x, wp.z);
                    v.half_size = wcomp->GetSize() * 0.5f;
                    v.level     = wp.y;
                    if (wcomp->HasMask()) {
                        v.mask = wcomp->GetMask();
                        v.mask_nx = wcomp->GetMaskNx();
                        v.mask_nz = wcomp->GetMaskNz();
                    }
                    if (wcomp->IsRiver()) {
                        // World space, with a box round it for a quick reject.
                        glm::vec2 lo(1e30f), hi(-1e30f);
                        for (const glm::vec4& q : wcomp->GetPath()) {
                            const glm::vec4 w(q.x + wp.x, q.y + wp.z, q.z + wp.y, q.w);
                            v.path.push_back(w);
                            lo = glm::min(lo, glm::vec2(w.x, w.y) - glm::vec2(w.w));
                            hi = glm::max(hi, glm::vec2(w.x, w.y) + glm::vec2(w.w));
                        }
                        v.center_xz = (lo + hi) * 0.5f;
                        v.half_size = (hi - lo) * 0.5f;
                    }
                    water_volumes_.push_back(v);
                    if (logger) logger->info("  +water volume '{}' (level {:.2f})",
                                             ent->GetName(), v.level);
                }
            }
            // Water entities have no collider â€” nothing else to build.
        }

        // Terrain: a static triangle-mesh collider built from the heightmap so
        // the player + dynamic bodies stand on it. (Built at play start; re-enter
        // Play to refresh collision after sculpting.) Hole cells are carved out
        // of the collision too. Terrain-integrated PHYSICAL water becomes a
        // volume covering the terrain rect.
        if (auto terr = ent->GetComponent<schizo::scene::TerrainComponent>()) {
            auto tt = ent->GetTransform();
            if (tt) {
                // A height field (a few ms where a triangle mesh of the same
                // ground took seconds); a small mesh patch gives back what its
                // per-corner holes take round carved cells.
                if (terr->GetResolution() > 0) {
                    PhysicsWorld::TerrainGrid g;
                    g.res = terr->GetResolution();
                    g.cell = terr->CellSize();
                    g.height_scale = terr->GetHeightScale();
                    const schizo::scene::TerrainComponent* tcp = terr.get();
                    g.height = [tcp](int ix, int iz) { return tcp->HeightAt(ix, iz); };
                    g.hole   = [tcp](int cx, int cz) { return tcp->HasHole(cx, cz); };
                    g.heights = tcp->Heights().data();
                    g.holes   = tcp->Holes().data();
                    BodyId patch = kInvalidBody;
                    const BodyId tid = physics_world_->add_terrain_body(g, tt->GetWorldPosition(), &patch);
                    if (tid != kInvalidBody) {
                        entity_bodies_.emplace(ent->GetId(), tid);
                        if (patch != kInvalidBody) extra_bodies_.emplace(patch, ent->GetId());
                        ++built;
                        if (logger) logger->info("  +terrain collider '{}' ({}x{} height field{})",
                                                 ent->GetName(), g.res, g.res, patch != kInvalidBody ? " + hole patch" : "");
                        // Automated runs: the collider stands where the terrain is drawn
                        // (down-rays at a few grid points against its heights).
                        if (std::getenv("GWS_TEST_PLAY")) {
                            const glm::vec3 o = tt->GetWorldPosition();
                            const float half = 0.5f * g.res * g.cell;
                            int hits = 0, tried = 0; float worst = 0.0f;
                            for (int k = 1; k <= 7; ++k) {
                                const int ix = g.res * k / 8, iz = g.res * (8 - k) / 9 + 1;
                                if (terr->HasHole(ix, iz) || terr->HasHole(ix - 1, iz - 1)) continue;
                                const glm::vec3 at(o.x - half + ix * g.cell, 0.0f, o.z - half + iz * g.cell);
                                const float want = o.y + terr->HeightAt(ix, iz) * g.height_scale;
                                const RayHit h = physics_world_->raycast_static(glm::vec3(at.x, want + 50.0f, at.z),
                                                                                glm::vec3(0, -1, 0), 200.0f);
                                ++tried;
                                if (h.hit && EntityForBody(h.body) == ent->GetId()) { ++hits; worst = std::max(worst, std::fabs(h.position.y - want)); }
                            }
                            spdlog::info("[test] terrain collider '{}' {}x{}: {} of {} down-rays hit it, worst height off {:.4f} m",
                                         ent->GetName(), g.res, g.res, hits, tried, worst);
                        }
                    }
                }
                // Solid foliage: a static capsule per trunk, a sphere per rock.
                if (auto fol = ent->GetComponent<schizo::scene::FoliageComponent>()) {
                    const auto& layers = fol->Layers();
                    const auto& scatter = fol->Scatter(*terr);
                    const glm::vec3 origin = tt->GetWorldPosition();
                    size_t solid = 0;
                    for (size_t li = 0; li < layers.size() && li < scatter.size(); ++li) {
                        if (!schizo::scene::foliage_solid(layers[li])) continue;
                        for (const auto& cell : scatter[li].cells)
                            for (const auto& in : cell.items) {
                                const auto c = schizo::scene::foliage_collider(layers[li], in);
                                BodyDesc d;
                                d.shape    = c.sphere ? ShapeType::Sphere : ShapeType::Capsule;
                                d.radius   = c.radius;
                                d.height   = c.height;
                                d.position = origin + c.center;
                                d.motion   = MotionType::Static;
                                d.mass     = 0.0f;
                                d.friction = 0.7f;
                                if (physics_world_->add_body(d) != kInvalidBody) ++solid;
                            }
                    }
                    if (solid > 0) spdlog::info("[physics] solid foliage on '{}': {} trunks and rocks", ent->GetName(), solid);
                }
                {
                    const glm::vec3 o = tt->GetWorldPosition();
                    ground_terrains.push_back({o, terr});
                    if (terr->IsWaterEnabled())
                        water_set.still.push_back({o + glm::vec3(0.0f, terr->GetWaterLevel(), 0.0f),
                                                   glm::vec2(terr->GetSize()), 0, 0, {}, 0, terr->IsWaterPhysical()});
                }
                if (terr->IsWaterEnabled() && terr->IsWaterPhysical()) {
                    WaterVolume v;
                    const glm::vec3 wp = tt->GetWorldPosition();
                    v.center_xz = glm::vec2(wp.x, wp.z);
                    // The sea to the horizon (W5.3) goes on past the terrain, as drawn.
                    v.half_size = glm::vec2(terr->IsWaterToHorizon() ? 40000.0f : terr->GetSize() * 0.5f);
                    v.level     = wp.y + terr->GetWaterLevel();
                    water_volumes_.push_back(v);
                    if (logger) logger->info("  +terrain water volume '{}' (level {:.2f})",
                                             ent->GetName(), v.level);
                }
            }
            continue;
        }

        auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
        if (!col) continue;
        auto t = ent->GetTransform();
        if (!t) continue;

        const glm::vec3 world_scale = t->GetWorldScale();
        const glm::vec3 wpos = t->GetWorldPosition() + col->GetOffset();
        const glm::quat wrot = t->GetWorldRotation();
        const bool is_player = (player_entity_ && ent == player_entity_);

        // The player is a kinematic capsule character (collide-and-slide),
        // driven by the CharacterController â€” not a rigid body.
        if (is_player) {
            CharacterDesc cd;
            cd.radius   = col->GetRadius() * std::max(world_scale.x, world_scale.z);
            cd.height   = (col->GetShape() == schizo::scene::ColliderShape::Box)
                            ? col->GetHalfExtents().y * 2.0f * world_scale.y
                            : col->GetHeight() * world_scale.y;
            if (cd.height < 0.1f) cd.height = 1.2f;
            cd.position = wpos;
            player_char_id_ = physics_world_->add_character(cd);
            player_radius_ = cd.radius;
            player_standing_cyl_ = cd.height;
            player_collider_offset_ = col->GetOffset();
            player_movement_.state = schizo::ecs::MovementState{};
            climbable_bodies_.clear();
            if (logger) logger->info("  +player character (capsule r={:.2f} h={:.2f})", cd.radius, cd.height);
            continue;
        }

        BodyId id = kInvalidBody;
        if (col->GetShape() == schizo::scene::ColliderShape::Mesh) {
            auto* mc = ent->GetMeshComponent();
            std::vector<glm::vec3> tris;
            if (!mc || mc->mesh_path.empty()) {
                if (logger) logger->warn("MeshCollider on '{}' unavailable â€” skipped", ent->GetName());
                continue;
            }
            // Memoised for this build: three colliders sharing one mesh used to
            // parse the same file three times.
            if (auto cached = tri_memo.find(mc->mesh_path); cached != tri_memo.end()) {
                tris = cached->second;
                ++stats_from_memo;
            } else {
                // Cached asset first, disk only as the fallback. See the note
                // above collider_triangles_from_asset.
                GWS_PROFILE_ZONE("physics.collider_triangles");
                if (collider_triangles_from_asset(*mc, tris) && !tris.empty()) {
                    ++stats_from_asset;
                } else if (collider_triangles_from_disk(mc->mesh_path, tris) && !tris.empty()) {
                    ++stats_from_disk;
                } else {
                    if (logger) logger->warn("MeshCollider on '{}' unavailable â€” skipped", ent->GetName());
                    continue;
                }
                tri_memo.emplace(mc->mesh_path, tris);
            }
            for (auto& v : tris) v *= world_scale;           // bake scale into the verts
            if (col->IsDynamic()) {
                // Jolt triangle meshes can't be dynamic â€” use the convex hull of
                // the mesh verts (the standard approximation for dynamic meshes).
                BodyDesc d;
                d.position = wpos; d.rotation = wrot;
                // Net clients don't simulate props: dynamic colliders become
                // Kinematic bodies driven from the replicated entity transforms,
                // so the local player still collides with them where drawn.
                d.motion = net_client_mode_ ? MotionType::Kinematic : MotionType::Dynamic;
                d.mass = col->GetMass();
                GWS_PROFILE_ZONE("physics.convex_body");
                id = physics_world_->add_convex_body(tris, d);
            } else {
                GWS_PROFILE_ZONE("physics.mesh_body");
                id = physics_world_->add_mesh_body(tris, t->GetWorldPosition() + col->GetOffset(), wrot);
            }
        } else {
            BodyDesc d;
            if (!fill_collider_shape(*col, world_scale, d)) continue;
            d.position    = wpos;
            d.rotation    = wrot;
            // Net clients: see the kinematic note on the dynamic-mesh path above.
            d.motion      = col->IsDynamic()
                              ? (net_client_mode_ ? MotionType::Kinematic : MotionType::Dynamic)
                              : MotionType::Static;
            d.mass        = col->IsDynamic() ? col->GetMass() : 0.0f;
            id = physics_world_->add_body(d);
        }
        if (id == kInvalidBody) continue;

        entity_bodies_.emplace(ent->GetId(), id);
        if (col->IsDynamic()) dynamic_entities_.push_back(ent->GetId());  // incl. dynamic mesh (convex)
        if (logger) logger->info("  +body '{}' [{}] shape={}", ent->GetName(),
                                 col->IsDynamic() ? "Dynamic" : "Static", static_cast<int>(col->GetShape()));
        ++built;
    }
    // The physical rivers, shaped as they show: level, width and current.
    bodies_zone.reset();
    water_set.ground = [ground_terrains](float x, float z, float& h) {
            bool any = false;
            for (const auto& [o, tc] : ground_terrains) {
                const float half = tc->GetSize() * 0.5f;
                if (std::abs(x - o.x) > half || std::abs(z - o.z) > half) continue;
                const float g = o.y + tc->SampleHeightLocal(x - o.x, z - o.z);
                h = any ? std::max(h, g) : g;
                any = true;
            }
            return any;
        };
    std::vector<sw::ShapedRiver> all_shaped(shape_rivers.size());
    {
        GWS_PROFILE_ZONE("physics.rivers");
        const std::vector<sw::RiverLink> links = sw::link_rivers(water_set, shape_rivers);
        for (size_t i = 0; i < shape_rivers.size(); ++i) all_shaped[i] = sw::shape_river(water_set, shape_rivers, i, links[i]);
        // Still water carries a river's current on where it runs in (the map, W2.4).
        water_map_ = sw::build_water_map(all_shaped, {});
        for (size_t i = 0; i < shape_rivers.size(); ++i) {
            if (shape_volume[i] < 0) continue;
            WaterVolume& v = water_volumes_[static_cast<size_t>(shape_volume[i])];
            v.river = all_shaped[i];
            glm::vec2 lo(1e30f), hi(-1e30f);
            for (const glm::vec4& q : v.river.path) {
                lo = glm::min(lo, glm::vec2(q.x, q.z) - glm::vec2(q.w));
                hi = glm::max(hi, glm::vec2(q.x, q.z) + glm::vec2(q.w));
            }
            if (!v.river.path.empty()) {
                v.center_xz = (lo + hi) * 0.5f;
                v.half_size = (hi - lo) * 0.5f;
            }
            spdlog::info("[water] river shaped: {} -> {} points, end {}, start {}", v.river.path_in,
                                     v.river.path.size(), v.river.joined_end ? v.river.end_kind : "free",
                                     v.river.joined_start ? v.river.start_kind : "free");
        }
        // GWS_WATER_LOG=1: the water play finds along each river as drawn.
        if (::gws::live::on(::gws::live::WaterLog))
            for (size_t i = 0; i < shape_rivers.size(); ++i) {
                const auto& path = shape_rivers[i].path;
                for (size_t k : {size_t(0), path.size() / 2, path.size() - 1}) {
                    glm::vec2 f(0.0f);
                    const float lvl = WaterAt(glm::vec3(path[k].x, path[k].y - 1.0f, path[k].z), &f);
                    spdlog::info("[water] play: river {} point {} ({:.1f}, {:.1f}): level {:.2f} (drawn {:.2f}), current ({:.2f}, {:.2f})",
                                 i, k, path[k].x, path[k].z, lvl, path[k].y, f.x, f.y);
                }
            }
    }
    // The water field (0.9.28): the physical still water over the terrains --
    // which body (priority, then level), its current (lake currents) -- as
    // the renderer has it.
    if (!ground_terrains.empty() && !water_set.still.empty()) {
        GWS_PROFILE_ZONE("physics.water_map");
        glm::vec4 rect(1e30f, 1e30f, -1e30f, -1e30f);
        for (const auto& [o, tc] : ground_terrains) {
            const float half = tc->GetSize() * 0.5f;
            rect = glm::vec4(std::min(rect.x, o.x - half), std::min(rect.y, o.z - half),
                             std::max(rect.z, o.x + half), std::max(rect.w, o.z + half));
        }
        // A Settle water run's current (W4.6), baked into the terrains.
        const sw::SettledAt settled = [&](const glm::vec2& p, glm::vec2& v) {
            for (const auto& [o, tc] : ground_terrains)
                if (tc->HasSettledFlow() && tc->SettledFlowAt(p.x - o.x, p.y - o.z, v)) return true;
            return false;
        };
        // The same water over the same ground as the last Play: the same field.
        // By the ground's contents, not its version (another scene's terrain
        // may have the same one).
        ContentHash key;
        key.value(sw::water_field_key(water_set, all_shaped, rect, 0));
        for (const auto& [o, tc] : ground_terrains) {
            key.value(o);
            key.value(tc->GetSize());
            key.value(tc->GetHeightScale());
            key.add(tc->SettledFlow().data(), tc->SettledFlow().size() * sizeof(glm::vec2));
            key.add(tc->Heights().data(), tc->Heights().size() * sizeof(float));
        }
        if (water_field_kept_.empty() || !(key == water_field_hash_)) {
            water_field_kept_ = sw::build_water_field(water_set, all_shaped, rect,
                                                      [&](size_t i) { return water_set.still[i].physical; }, settled);
            water_field_hash_ = key;
        }
        water_field_ = water_field_kept_;
        if (::gws::live::on(::gws::live::WaterLog))
            for (size_t i = 0; i < water_set.still.size(); ++i) {
                const glm::vec3 cpos = water_set.still[i].center;
                glm::vec2 f(0.0f);
                const float lvl = WaterAt(cpos - glm::vec3(0.0f, 1.0f, 0.0f), &f);
                spdlog::info("[water] play: still {} centre ({:.1f}, {:.1f}): level {:.2f} (its own {:.2f}), current ({:.3f}, {:.3f})",
                             i, cpos.x, cpos.z, lvl, cpos.y, f.x, f.y);
            }
    }
    // Far enough under everything that nothing there can be stood on.
    world_floor_ = built ? physics_world_->lowest_point() - 50.0f : -FLT_MAX;
    if (player_entity_ && player_entity_->GetTransform()) last_ground_ = player_entity_->GetTransform()->GetWorldPosition();
    last_mesh_from_asset_ = stats_from_asset;
    last_mesh_from_disk_  = stats_from_disk;
    last_mesh_from_memo_  = stats_from_memo;
    if (logger) logger->info("Jolt PhysicsWorld built: {} bodies, {} dynamic, player={}",
                             built, dynamic_entities_.size(),
                             player_char_id_ != 0xFFFFFFFFu ? "yes" : "no");
    if (logger && (stats_from_asset || stats_from_disk || stats_from_memo)) {
        // Read from disk: the first Play, or a file that changed since.
        logger->info("  mesh colliders: {} from a loaded asset, {} kept from before or shared, {} read from disk",
                     stats_from_asset, stats_from_memo, stats_from_disk);
    }
}

uint64_t ScenePlaybackManager::PhysicsPrepareSignature(const schizo::scene::Scene& scene) {
    physics::ContentHash h;
    for (const auto& ent : scene.GetEntities()) {
        if (!ent || !ent->IsActiveInHierarchy()) continue;
        if (const auto terr = ent->GetComponent<schizo::scene::TerrainComponent>()) {
            h.value(reinterpret_cast<uintptr_t>(terr.get()));
            h.value(terr->Version());
            h.value(terr->GetResolution());
            h.value(terr->GetSize());
            h.value(terr->GetHeightScale());
            continue;
        }
        const auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
        const auto* mc = ent->GetMeshComponent();
        if (!col || col->GetShape() != schizo::scene::ColliderShape::Mesh || !mc || mc->mesh_path.empty() || !ent->GetTransform()) continue;
        h.add(mc->mesh_path.data(), mc->mesh_path.size());
        h.value(ent->GetTransform()->GetWorldScale());
        h.value(col->IsDynamic());
    }
    return h.a;
}

std::function<void()> ScenePlaybackManager::PreparePhysics(const std::shared_ptr<schizo::scene::Scene>& scene) {
    struct Ground { physics::PhysicsWorld::TerrainGrid grid; std::vector<float> heights; std::vector<uint8_t> holes; };
    struct MeshJob { std::string path; std::vector<std::pair<glm::vec3, bool>> uses; std::vector<glm::vec3> tris; };   // uses: scale, dynamic
    auto grounds = std::make_shared<std::vector<Ground>>();
    auto meshes  = std::make_shared<std::vector<MeshJob>>();
    if (scene) for (const auto& ent : scene->GetEntities()) {
        if (!ent || !ent->IsActiveInHierarchy()) continue;
        if (const auto terr = ent->GetComponent<schizo::scene::TerrainComponent>()) {
            Ground g;
            g.grid.res = terr->GetResolution();
            g.grid.cell = terr->CellSize();
            g.grid.height_scale = terr->GetHeightScale();
            g.heights = terr->Heights();
            g.holes = terr->Holes();
            grounds->push_back(std::move(g));
            continue;
        }
        const auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
        const auto* mc = ent->GetMeshComponent();
        if (!col || col->GetShape() != schizo::scene::ColliderShape::Mesh || !mc || mc->mesh_path.empty() || !ent->GetTransform()) continue;
        // Meshes with an asset in memory take their triangles from it in Play
        // (its contents may differ from the file's): left to Play.
        if (mc->use_asset_mesh && schizo::assets::AssetManager::GetInstance().GetMesh(mc->mesh_path)) continue;
        auto it = std::find_if(meshes->begin(), meshes->end(), [&](const MeshJob& j) { return j.path == mc->mesh_path; });
        if (it == meshes->end()) { meshes->push_back({mc->mesh_path, {}, {}}); it = std::prev(meshes->end()); }
        it->uses.push_back({ent->GetTransform()->GetWorldScale(), col->IsDynamic()});
    }
    if (grounds->empty() && meshes->empty()) return {};
    prepared_ = std::make_shared<PreparedMeshes>();
    return [grounds, meshes, out = prepared_] {
        for (Ground& g : *grounds) {
            g.grid.heights = g.heights.data();
            g.grid.holes = g.holes.data();
            physics::PhysicsWorld::prepare_terrain(g.grid);
        }
        for (MeshJob& j : *meshes) {
            // The stamp first: a file saved while it is read is read again in Play.
            std::error_code ec;
            const auto stamp = std::filesystem::last_write_time(utf8_path(resolve_asset_path(j.path)), ec);
            if (ec || !collider_triangles_from_disk(j.path, j.tris) || j.tris.empty()) continue;
            for (const auto& [scale, dynamic] : j.uses) {
                std::vector<glm::vec3> tris = j.tris;
                for (auto& v : tris) v *= scale;   // as BuildPhysicsWorld bakes it
                if (dynamic) physics::PhysicsWorld::prepare_convex(tris);
                else         physics::PhysicsWorld::prepare_mesh(tris);
            }
            out->meshes.push_back({j.path, {stamp, std::move(j.tris)}});
        }
    };
}

void ScenePlaybackManager::MergePreparedColliders() {
    if (!prepared_) return;
    for (auto& [path, mesh] : prepared_->meshes) collider_meshes_[path] = std::move(mesh);
    prepared_.reset();
}

void ScenePlaybackManager::ReturnPlayerToWorld() {
    auto t = player_entity_->GetTransform();
    const glm::vec3 from = t->GetWorldPosition();
    spdlog::warn("[play] the player fell out of the world at ({:.1f}, {:.1f}, {:.1f}); back to where they last stood, ({:.1f}, {:.1f}, {:.1f})",
                 from.x, from.y, from.z, last_ground_.x, last_ground_.y, last_ground_.z);
    TeleportPlayer(last_ground_ + glm::vec3(0.0f, 0.1f, 0.0f), t->GetWorldRotation());
}

void ScenePlaybackManager::TearDownPhysicsWorld() {
    entity_bodies_.clear();
    extra_bodies_.clear();
    dynamic_entities_.clear();
    remote_player_bodies_.clear();
    water_volumes_.clear();
    water_map_ = {};
    water_field_ = {};
    player_char_id_ = 0xFFFFFFFFu;
    physics_world_.reset();   // PhysicsWorld dtor frees all Jolt bodies/characters
}

void ScenePlaybackManager::UpdateDryShapes() {
    dry_shapes_.clear();
    if (!scene_) return;
    for (const auto& e : scene_->EntitiesWithAny<schizo::scene::DryVolumeComponent>()) {
        if (!e || !e->IsActiveInHierarchy() || !e->GetTransform()) continue;
        const auto dv = e->GetComponent<schizo::scene::DryVolumeComponent>();
        dry_shapes_.push_back(schizo::scene::water::make_dry_shape(
            e->GetTransform()->GetWorldMatrix(), dv->GetSize(),
            dv->GetShape() == schizo::scene::DryVolumeComponent::Shape::Ellipsoid));
    }
}

float ScenePlaybackManager::WaterAt(const glm::vec3& pos, glm::vec2* flow) const {
    // Inside a dry volume (W6.2: a hull, a cave) there is no water.
    for (const auto& d : dry_shapes_)
        if (schizo::scene::water::dry_contains(d, pos)) {
            if (flow) *flow = glm::vec2(0.0f);
            return -FLT_MAX;
        }
    float still = -FLT_MAX, river = -FLT_MAX;
    glm::vec2 river_flow(0.0f), still_flow(0.0f);
    const glm::vec2 p(pos.x, pos.z);
    // Over the terrains the field says which still water is here (priority,
    // then the higher surface) and how it moves (lake currents).
    const long fi = water_field_.index(p);
    const bool in_field = fi >= 0;
    if (in_field && water_field_.body[static_cast<size_t>(fi)] > 0) {
        const auto& b = water_field_;
        const int16_t body = b.body[static_cast<size_t>(fi)];
        still = b.level[static_cast<size_t>(fi)];
        (void)body;
        if (!b.river[static_cast<size_t>(fi)]) still_flow = b.flow[static_cast<size_t>(fi)];
    }
    for (const WaterVolume& v : water_volumes_) {
        if (std::abs(pos.x - v.center_xz.x) > v.half_size.x ||
            std::abs(pos.z - v.center_xz.y) > v.half_size.y)
            continue;
        if (!v.river.path.empty()) {   // a river, as it shows
            schizo::scene::water::RiverHit h;
            if (schizo::scene::water::river_at(v.river, p, h) && h.level > river) {
                river = h.level;
                river_flow = h.flow;
            }
            continue;
        }
        if (v.path.size() >= 2) continue;   // a river too short to show
        if (in_field) continue;               // still water: the field has it
        if (!v.mask.empty()) {   // a lake: within its shape, not just its rect
            const glm::vec2 f = (p - v.center_xz) / (v.half_size * 2.0f) + 0.5f;
            const int ix = std::clamp(static_cast<int>(f.x * v.mask_nx), 0, v.mask_nx - 1);
            const int iz = std::clamp(static_cast<int>(f.y * v.mask_nz), 0, v.mask_nz - 1);
            if (!v.mask[static_cast<size_t>(iz) * v.mask_nx + ix]) continue;
        }
        still = std::max(still, v.level);
    }
    // Still water rises and falls with the waves as they are drawn (W5.2).
    if (still > -FLT_MAX && wave_offset_) still += wave_offset_(p);
    // A river running into still water is just under its level there: its
    // current carries on.
    if (flow) {
        if (river > still - 0.1f) *flow = river_flow;
        else {
            // Still water: its current (the field), and a river's where one
            // runs in (the water map).
            *flow = still_flow;
            if (still > -FLT_MAX && !water_map_.empty()) {
                const glm::vec2 uv = (p - water_map_.origin) / water_map_.extent;
                if (uv.x >= 0.0f && uv.y >= 0.0f && uv.x < 1.0f && uv.y < 1.0f) {
                    const int n = schizo::scene::water::WaterMap::kSize;
                    const glm::vec4 a = water_map_.a[static_cast<size_t>(uv.y * n) * n + static_cast<size_t>(uv.x * n)];
                    if (a.w > 1e-3f) *flow = glm::mix(still_flow, glm::vec2(a.y, a.z) / a.w, std::min(1.0f, a.w));
                }
            }
        }
        // Where Settle water ran (W4.6), rivers too: the current it settled on.
        if (in_field && (river > -FLT_MAX || still > -FLT_MAX) && !water_field_.settled.empty() &&
            water_field_.settled[static_cast<size_t>(fi)])
            *flow = water_field_.flow[static_cast<size_t>(fi)];
    }
    return std::max(still, river);
}

bool ScenePlaybackManager::WaterCrossing(const glm::vec3& a, const glm::vec3& b, glm::vec3& at) const {
    if (water_volumes_.empty()) return false;
    const float len = glm::length(b - a);
    if (len < 1e-3f) return false;
    // Above the water at a -> under it somewhere: march, then halve the step.
    auto under = [&](const glm::vec3& p) { return p.y < WaterLevelAt(p); };
    if (under(a)) return false;   // started in it
    const int steps = std::clamp(static_cast<int>(len / 1.5f), 1, 400);
    glm::vec3 prev = a;
    for (int i = 1; i <= steps; ++i) {
        const glm::vec3 p = a + (b - a) * (static_cast<float>(i) / steps);
        if (under(p)) {
            glm::vec3 lo = prev, hi = p;
            for (int k = 0; k < 12; ++k) {
                const glm::vec3 m = (lo + hi) * 0.5f;
                (under(m) ? hi : lo) = m;
            }
            at = hi;
            const float lvl = WaterLevelAt(hi);
            if (lvl > -1e30f) at.y = lvl;
            return true;
        }
        prev = p;
    }
    return false;
}

uint32_t ScenePlaybackManager::BodyForEntity(uint32_t entity_id) const {
    auto it = entity_bodies_.find(entity_id);
    return it != entity_bodies_.end() ? it->second : 0xFFFFFFFFu;
}

int ScenePlaybackManager::PushBodies(const glm::vec3& at, float radius, float force) {
    if (!physics_world_ || !scene_ || force == 0.0f || radius <= 0.0f) return 0;
    int moved = 0;
    for (uint32_t eid : dynamic_entities_) {
        auto it = entity_bodies_.find(eid);
        auto ent = scene_->GetEntityById(eid);
        if (it == entity_bodies_.end() || !ent || !ent->GetTransform()) continue;
        const glm::vec3 off = ent->GetTransform()->GetWorldPosition() - at;
        const float d = glm::length(off);
        if (d >= radius) continue;
        glm::vec3 dir = d > 1e-3f ? off / d : glm::vec3(0.0f, 1.0f, 0.0f);
        if (force > 0.0f) dir = glm::normalize(dir + glm::vec3(0.0f, 0.5f, 0.0f));   // (thrown up a little, not along the ground)
        const glm::vec3 dv = dir * (force * (1.0f - d / radius));
        physics_world_->set_linear_velocity(it->second, physics_world_->get_linear_velocity(it->second) + dv);
        ++moved;
    }
    return moved;
}

uint32_t ScenePlaybackManager::EntityForBody(uint32_t body_id) const {
    for (const auto& [eid, bid] : entity_bodies_)
        if (bid == body_id) return eid;
    auto it = extra_bodies_.find(body_id);
    return it != extra_bodies_.end() ? it->second : 0;
}

bool ScenePlaybackManager::AddRuntimeBody(const std::shared_ptr<schizo::scene::Entity>& ent) {
    using namespace schizo::physics;
    if (!physics_world_ || !ent) return false;
    auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
    auto t   = ent->GetTransform();
    if (!col || !t) return false;
    if (entity_bodies_.count(ent->GetId())) return true;   // already has one

    const glm::vec3 ws = t->GetWorldScale();
    BodyDesc d;
    d.position = t->GetWorldPosition() + col->GetOffset();
    d.rotation = t->GetWorldRotation();
    d.motion   = col->IsDynamic()
                   ? (net_client_mode_ ? MotionType::Kinematic : MotionType::Dynamic)
                   : MotionType::Static;
    d.mass     = col->IsDynamic() ? col->GetMass() : 0.0f;
    BodyId id = kInvalidBody;
    if (col->GetShape() == schizo::scene::ColliderShape::Mesh) {
        const auto* mesh = std::as_const(*ent).GetMeshComponent();
        std::vector<glm::vec3> triangles;
        if (!mesh || mesh->mesh_path.empty() ||
            (!collider_triangles_from_asset(*mesh, triangles) && !collider_triangles_from_disk(mesh->mesh_path, triangles)) ||
            triangles.empty()) return false;
        for (auto& vertex : triangles) vertex *= ws;
        id = col->IsDynamic() ? physics_world_->add_convex_body(triangles, d)
                              : physics_world_->add_mesh_body(triangles, d.position, d.rotation);
    } else if (fill_collider_shape(*col, ws, d)) {
        id = physics_world_->add_body(d);
    }
    if (id == kInvalidBody) return false;
    entity_bodies_.emplace(ent->GetId(), id);
    if (col->IsDynamic()) dynamic_entities_.push_back(ent->GetId());
    return true;
}

void ScenePlaybackManager::RemoveBodyForEntity(uint32_t entity_id) {
    auto it = entity_bodies_.find(entity_id);
    if (it == entity_bodies_.end()) return;
    if (physics_world_) physics_world_->remove_body(it->second);
    entity_bodies_.erase(it);
    dynamic_entities_.erase(
        std::remove(dynamic_entities_.begin(), dynamic_entities_.end(), entity_id),
        dynamic_entities_.end());
}

void ScenePlaybackManager::SyncRemotePlayerBodies(const std::vector<glm::vec3>& positions,
                                                  float dt) {
    using namespace schizo::physics;
    if (!physics_world_ || !is_playing_) return;

    // Grow: one kinematic capsule per remote player (dimensions match the
    // player factory: radius 0.4, cylinder height 1.0 -> 1.8 total).
    while (remote_player_bodies_.size() < positions.size()) {
        BodyDesc d;
        d.shape    = ShapeType::Capsule;
        d.radius   = 0.4f;
        d.height   = 1.0f;
        d.motion   = MotionType::Kinematic;
        d.position = positions[remote_player_bodies_.size()];
        const BodyId id = physics_world_->add_body(d);
        if (id == kInvalidBody) return;
        remote_player_bodies_.push_back(id);
    }
    // Shrink: a player left.
    while (remote_player_bodies_.size() > positions.size()) {
        physics_world_->remove_body(remote_player_bodies_.back());
        remote_player_bodies_.pop_back();
    }
    // Kinematic move (not teleport) so the capsules push dynamic props with
    // proper velocities as remote players walk into them.
    for (size_t i = 0; i < positions.size(); ++i)
        physics_world_->move_kinematic(remote_player_bodies_[i], positions[i],
                                       glm::quat(1.0f, 0.0f, 0.0f, 0.0f), dt);
}

void ScenePlaybackManager::StepPhysics(float delta_time) {
    if (!physics_world_) return;

    // Net client mode: the replication layer owns prop transforms. Push
    // entity -> body BEFORE stepping so contacts (and the player character)
    // resolve against the replicated positions, not stale local-sim ones.
    if (net_client_mode_) {
        for (uint32_t eid : dynamic_entities_) {
            auto it = entity_bodies_.find(eid);
            if (it == entity_bodies_.end()) continue;
            auto ent = scene_ ? scene_->GetEntityById(eid) : nullptr;
            if (!ent) continue;
            auto t = ent->GetTransform();
            if (!t) continue;
            const auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
            physics_world_->set_transform(it->second, t->GetWorldPosition() + (col ? col->GetOffset() : glm::vec3(0)),
                                          t->GetWorldRotation());
        }
    }

    // Buoyancy: dynamic bodies inside a PHYSICAL water volume get an upward
    // acceleration proportional to submersion plus velocity drag, so props
    // splash in, bob up, and settle floating. (Skipped on net clients â€” their
    // props are kinematic mirrors of the host's simulation.)
    if (!net_client_mode_ && !water_volumes_.empty()) {
        for (uint32_t eid : dynamic_entities_) {
            auto it = entity_bodies_.find(eid);
            if (it == entity_bodies_.end()) continue;
            const auto st = physics_world_->get_state(it->second);
            glm::vec2 current(0.0f);
            const float level = WaterAt(st.position, &current);
            if (level <= -1e9f || st.position.y >= level) continue;
            const float submerged = glm::clamp((level - st.position.y) / 1.0f, 0.0f, 1.0f);
            glm::vec3 v = st.linear_velocity;
            v.y += delta_time * 9.81f * 1.7f * submerged;              // buoyant lift (> gravity when deep)
            const float drag = glm::min(0.9f, 3.0f * submerged * delta_time);
            // Water resistance, relative to the water: in a river it carries the body along.
            const glm::vec3 water(current.x, 0.0f, current.y);
            v = water + (v - water) * (1.0f - drag);
            physics_world_->set_linear_velocity(it->second, v);
        }
    }

    physics_world_->step(delta_time);

    // Write simulated dynamic bodies back to their entity transforms.
    // (Skipped on net clients â€” the replication layer owns those transforms.)
    if (!net_client_mode_)
    for (uint32_t eid : dynamic_entities_) {
        auto it = entity_bodies_.find(eid);
        if (it == entity_bodies_.end()) continue;
        auto ent = scene_ ? scene_->GetEntityById(eid) : nullptr;
        if (!ent) continue;
        auto t = ent->GetTransform();
        if (!t) continue;
        const schizo::physics::BodyState s = physics_world_->get_state(it->second);
        const auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
        t->SetWorldPosition(s.position - (col ? col->GetOffset() : glm::vec3(0)));
        t->SetWorldRotation(s.rotation);
    }

    // Write the player character's collide-and-slide result back + refresh the
    // grounded flag the CharacterController reads next frame.
    if (player_char_id_ != 0xFFFFFFFFu && player_entity_) {
        if (auto t = player_entity_->GetTransform())
            t->SetWorldPosition(physics_world_->character_position(player_char_id_) - player_collider_offset_);
        is_on_ground_ = physics_world_->character_on_ground(player_char_id_);
        if (auto t = player_entity_->GetTransform()) {
            if (is_on_ground_) last_ground_ = t->GetWorldPosition();
            else if (!net_client_mode_ && t->GetWorldPosition().y < world_floor_) ReturnPlayerToWorld();   // (a client's place is the host's to say)
        }
    } else {
        is_on_ground_ = false;
    }
}

} // namespace schizo::editor
