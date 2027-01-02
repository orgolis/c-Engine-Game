#include "profiler/profiler.h"
#include "diagnostics/crash_handler.h"

#include <optional>   // play-start steps as zones (the tracking tool)
#include "scene_playback_manager.h"
#include "must_repeat.h"
#include "character_controller.h"
#include "input_buffer.h"
#include "scene.h"
#include "entity.h"
#include "collider_body.h"         // the body a collider makes
#include "collider_component.h"
#include "camera_component.h"
#include "mesh_component.h"
#include "asset_path_util.h"       // resolve_asset_path / utf8_path (shared w/ render loader)
#include "collider_mesh.h"         // the triangles of a Mesh collider
#include "terrain_component.h"
#include "solid_plants.h"            // solid trees and rocks in Play
#include "water_component.h"
#include "jobs/background_for.h"    // the same while somebody edits
#include "jobs/job_system.h"        // collider meshes parsed side by side
#include "physics/jolt_physics.h"   // Stage 4 â€” Jolt-backed PhysicsWorld
#include "physics/shape_cache.h"    // finished shapes from the last start
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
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
/// When the file was last written, or the beginning of time when it is not there.
std::filesystem::file_time_type file_stamp(const std::string& path) {
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(utf8_path(resolve_asset_path(path)), ec);
    return ec ? std::filesystem::file_time_type{} : stamp;
}

std::vector<glm::vec3> in_size(std::vector<glm::vec3> points, const glm::vec3& scale) {
    for (glm::vec3& p : points) p *= scale;
    return points;
}

/// How far round the player and the camera everything is there when Play begins, to the
/// nearest point of each collider. At a run that is ten seconds of the way.
constexpr float kThereAtTheStart = 64.0f;
/// Solid plants join by squares of the ground: a few hundred trees each, and not more of
/// them to a side of a terrain than that.
constexpr float kPlantSquare = 64.0f;
constexpr int   kPlantSquares = 128;
/// More work than this with the plants (seconds), and only the near ones are there when Play begins.
constexpr double kPlantsAtTheStart = 0.25;

/// Runs that have to repeat exactly, and the old way to compare with.
bool everything_first() {
    return must_repeat() || ::gws::live::on(::gws::live::PlayAllAtOnce);
}

/// What a model covers of the ground where it stands: x and z from, x and z to. `low`: its lowest point.
glm::vec4 ground_box(const glm::vec3& lo, const glm::vec3& hi, const glm::vec3& size, const schizo::physics::BodyDesc& at, float* low = nullptr) {
    const glm::vec3 middle = at.position + at.rotation * ((lo + hi) * 0.5f * size), half = (hi - lo) * 0.5f * glm::abs(size);
    const glm::mat3 turn = glm::mat3_cast(at.rotation);
    glm::vec3 reach(0.0f);
    for (int k = 0; k < 3; ++k) reach += glm::abs(turn[k]) * half[k];
    if (low) *low = middle.y - reach.y;
    return {middle.x - reach.x, middle.z - reach.z, middle.x + reach.x, middle.z + reach.z};
}

glm::vec4 terrain_box(const schizo::scene::TerrainComponent& terrain, const glm::vec3& origin) {
    const float half = terrain.GetSize() * 0.5f;
    return {origin.x - half, origin.z - half, origin.x + half, origin.z + half};
}

/// The terrain as the physics takes it. The arrays have to stay for as long as it is used.
schizo::physics::PhysicsWorld::TerrainGrid terrain_grid(const schizo::scene::TerrainComponent& terrain, const std::vector<float>& heights,
                                                        const std::vector<uint8_t>& holes) {
    schizo::physics::PhysicsWorld::TerrainGrid g;
    g.res          = terrain.GetResolution();
    g.cell         = terrain.CellSize();
    g.height_scale = terrain.GetHeightScale();
    g.heights      = heights.data();
    g.holes        = holes.data();
    return g;
}

/// A trunk is an upright capsule, a rock a sphere.
schizo::physics::BodyDesc plant_body(const schizo::scene::FoliageLayer& layer, const schizo::scene::FoliageInstance& in, const glm::vec3& origin) {
    const auto c = schizo::scene::foliage_collider(layer, in);
    schizo::physics::BodyDesc d;
    d.shape    = c.sphere ? schizo::physics::ShapeType::Sphere : schizo::physics::ShapeType::Capsule;
    d.radius   = c.radius;
    d.height   = c.height;
    d.position = origin + c.center;
    d.motion   = schizo::physics::MotionType::Static;
    d.mass     = 0.0f;
    d.friction = 0.7f;
    return d;
}
}  // namespace

ScenePlaybackManager::ScenePlaybackManager() = default;

ScenePlaybackManager::~ScenePlaybackManager() {
    StopPlayback();
    StopPreparing();
    to_disk_->pause();      // what is not written now is made again at the next start
}

bool ScenePlaybackManager::StartPlayback(std::shared_ptr<schizo::scene::Scene> scene) {
    if (is_playing_) {
        spdlog::warn("Scene already playing");
        return false;
    }
    const gws::diag::HangPatience patience("Play begins");

    scene_ = scene;

    // Snapshot BEFORE finding the player. If the user has the player
    // selected and play setup fails, we still want a clean restore path.
    { GWS_PROFILE_ZONE("play.snapshot"); before_play_.take(scene_); }
    origin_shift_ = glm::vec3(0.0f);

    // Find and setup player entity
    if (!FindAndSetupPlayer()) {
        spdlog::error("Failed to find player entity in scene");
        before_play_.clear();
        scene_ = nullptr;
        return false;
    }

    // Attach character controller
    if (!AttachCharacterController()) {
        spdlog::error("Failed to attach character controller");
        before_play_.clear();
        scene_ = nullptr;
        player_entity_ = nullptr;
        return false;
    }

    // Resolve the authored camera used for playback. Playback does not choose
    // first-person, third-person, top-down, etc.; that is game code.
    { GWS_PROFILE_ZONE("play.camera"); SetupPlaybackCamera(); }
    if (!playback_camera_) {
        spdlog::error("Failed to set up player camera");
        before_play_.clear();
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
    fp_cam_known_ = rig_was_third_ = orbit_active_ = seated_ = false;
    area_number_ = 0;
    held_ = false;
    area_blend_.cut();
    area_new_ = area_has_camera_ = area_keys_held_ = false;
    face_on_ = look_on_ = false;
    is_paused_ = false;
    is_cursor_captured_ = true;  // Host will hide+lock the OS cursor
    is_input_focused_ = false;   // Host enables this only for the focused scene surface
    mouse_delta_x_ = mouse_delta_y_ = 0.0f;
    stick_look_x_ = stick_look_y_ = 0.0f;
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

    spdlog::info("Scene playback started with camera: {}",
                             playback_camera_ ? playback_camera_->GetName() : "none");

    return true;
}

void ScenePlaybackManager::StopPlayback() {
    // Tear down the physics world FIRST so the bodies' raw pointers in the
    // world don't outlive the unique_ptrs we own in entity_bodies_.
    TearDownPhysicsWorld();

    // The scene is again what it was at StartPlayback.
    if (is_playing_) {
        GWS_PROFILE_ZONE("play.put_back");
        const auto changed = before_play_.put_back();
        if (changed.made || changed.destroyed)
            spdlog::info("Stop: removed {} object(s) made during Play, brought back {} destroyed in it", changed.made, changed.destroyed);
    }
    before_play_.clear();

    is_playing_ = false;
    is_paused_ = false;
    is_cursor_captured_ = false;  // Host will restore the OS cursor
    is_input_focused_ = false;
    mouse_delta_x_ = mouse_delta_y_ = 0.0f;
    stick_look_x_ = stick_look_y_ = 0.0f;
    playback_time_ = 0.0f;
    is_on_ground_ = false;
    player_entity_ = nullptr;
    playback_camera_ = nullptr;
    player_controller_ = nullptr;
    scene_ = nullptr;

    spdlog::info("Scene playback stopped");
}

void ScenePlaybackManager::Update(float delta_time) {
    if (!is_playing_) return;
    // In a pause as well: the world stands still, and what is missing of it comes.
    if (everything_first()) FinishColliders();
    else JoinColliders(join_ms_);
    if (is_paused_ || !player_entity_) return;

    last_dt_ = delta_time;
    if (game_paused_) {   // a pause menu: the world stands still, the camera stays put
        UpdateCamera();
        return;
    }
    playback_time_ += delta_time;

    UpdateMouseLook();
    UpdateDryShapes();
    if (seated_) Sit(delta_time);
    else DriveCharacterController(delta_time);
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
        spdlog::warn("No entity named 'Player' found in scene");
        return false;
    }
    
    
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

        return true;
    } catch (const std::exception& e) {
        spdlog::error("Exception when attaching CharacterController: {}",
                                  e.what());
        return false;
    }
}

void ScenePlaybackManager::SetAreaCamera(const schizo::ecs::CameraShot* shot, float seconds, uint64_t number) {
    if (!shot) number = 0;
    if (shot) area_shot_ = *shot;
    if (number == area_number_) return;
    area_new_ = true;                     // the blend begins where the picture was last: PlaceAreaCamera
    area_seconds_ = seconds;
    if (number == 0 && player_entity_) {
        // An orbiting camera comes back behind the player.
        const glm::vec3 f = player_entity_->GetTransform()->GetForward();
        orbit_yaw_ = std::atan2(-f.x, -f.z);
        orbit_pitch_ = -0.2f;
    }
    area_aim_ = glm::vec2(0.0f);
    area_keys_held_ = glm::length(move_intent_) > 0.1f;      // who walks keeps its way until the keys are let go
    area_number_ = number;
}

void ScenePlaybackManager::GiveCameraBack() {
    if (!area_has_camera_ || !playback_camera_) return;
    playback_camera_->GetTransform()->SetLocalPosition(own_cam_position_);
    playback_camera_->GetTransform()->SetLocalRotation(own_cam_rotation_);
    area_has_camera_ = false;
}

glm::quat ScenePlaybackManager::OwnCameraRotation() const {
    if (area_has_camera_) return own_cam_rotation_;
    return playback_camera_ ? playback_camera_->GetTransform()->GetLocalRotation() : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
}

ScenePlaybackManager::Aim ScenePlaybackManager::GetAim() const {
    Aim out;
    if (area_number_ != 0 && player_entity_) {
        const auto* t = player_entity_->GetTransform();
        out.from = t->GetWorldPosition() + glm::vec3(0.0f, 0.5f, 0.0f);
        const glm::vec3 to = look_on_ ? look_point_ - out.from : t->GetForward();
        out.along = glm::length(to) > 1e-3f ? glm::normalize(to) : t->GetForward();
    } else if (playback_camera_) {
        out.from = playback_camera_->GetTransform()->GetWorldPosition();
        out.along = playback_camera_->GetTransform()->GetWorldRotation() * glm::vec3(0.0f, 0.0f, -1.0f);
    }
    return out;
}

// After the player's own camera has its place: where the picture is seen from instead.
void ScenePlaybackManager::PlaceAreaCamera() {
    auto* t = playback_camera_->GetTransform();
    const schizo::ecs::CameraShot own{t->GetWorldPosition(), t->GetWorldRotation(), 0.0f};
    const schizo::ecs::CameraShot& to = area_number_ != 0 ? area_shot_ : own;
    if (area_new_) {
        area_new_ = false;
        // (What was shown last is as far from the goal now as it was then: the world may have been moved.)
        const schizo::ecs::CameraShot from{camera_position_, area_shown_rotation_, area_shown_.fov};
        if (area_seconds_ > 0.0f) area_blend_.begin(from, to, area_seconds_);
        else area_blend_.cut();
    }
    if (area_number_ == 0 && !area_blend_.running()) { area_shown_ = own; return; }
    area_shown_ = area_blend_.step(to, last_dt_);
    own_cam_position_ = t->GetLocalPosition();
    own_cam_rotation_ = t->GetLocalRotation();
    area_has_camera_ = true;
    t->SetWorldPosition(area_shown_.position);
    t->SetWorldRotation(area_shown_.rotation);
    if (area_number_ != 0 && !area_keys_held_) {
        // "Forward" is up the picture, also when it looks straight down.
        const glm::vec3 ahead = area_shot_.rotation * glm::vec3(0.0f, 0.0f, -1.0f), up = area_shot_.rotation * glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 f = std::sqrt(ahead.x * ahead.x + ahead.z * ahead.z) > 0.3f ? ahead : up;
        if (std::fabs(f.x) + std::fabs(f.z) > 1e-3f) area_yaw_ = std::atan2(-f.x, -f.z);
    }
}

void ScenePlaybackManager::UpdateCamera() {
    if (!playback_camera_) return;
    GiveCameraBack();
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
                [this, &pw](const glm::vec3& o, const glm::vec3& d, float m) {
                    const physics::RayHit h = pw.raycast(o, d, m, seat_.own);
                    return h.hit ? h.distance : -1.0f;
                },
                last_dt_);
            camera_transform->SetWorldPosition(pos);
        }
        PlaceAreaCamera();
        camera_position_ = camera_transform->GetWorldPosition();
        area_shown_rotation_ = camera_transform->GetWorldRotation();
    }
}

void ScenePlaybackManager::UpdateMouseLook() {
    if (!player_entity_) return;
    auto player_transform = player_entity_->GetTransform();
    if (!player_transform) return;
    GiveCameraBack();
    if (area_number_ != 0) {
        // The camera is not the player's to turn: the mouse and the stick point somewhere in the picture.
        const bool points = std::abs(mouse_delta_x_) + std::abs(mouse_delta_y_) > 0.5f || std::abs(stick_look_x_) + std::abs(stick_look_y_) > 1e-4f;
        look_rests_ = points ? 0.0f : look_rests_ + last_dt_;
        if (HasInputFocus() && points) {
            area_aim_ += glm::vec2(mouse_delta_x_, -mouse_delta_y_) * 0.012f * look_scale_ + glm::vec2(stick_look_x_, stick_look_y_) * 6.0f;
            if (const float l = glm::length(area_aim_); l > 1.0f) area_aim_ /= l;
        }
        mouse_delta_x_ = mouse_delta_y_ = 0.0f;
        stick_look_x_ = stick_look_y_ = 0.0f;
        return;
    }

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
    const bool turns = std::abs(mouse_delta_x_) + std::abs(mouse_delta_y_) > 0.5f || std::abs(stick_look_x_) + std::abs(stick_look_y_) > 1e-4f;
    look_rests_ = turns ? 0.0f : look_rests_ + last_dt_;
    if (orbit_active_) {
        const float sens = 0.0025f * look_scale_;
        if (HasInputFocus()) {
            orbit_yaw_ -= mouse_delta_x_ * sens + stick_look_x_;
            orbit_pitch_ = glm::clamp(orbit_pitch_ + (stick_look_y_ - mouse_delta_y_ * sens) * (look_invert_ ? -1.0f : 1.0f), -1.3f, 1.2f);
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
        mouse_delta_x_ = mouse_delta_y_ = 0.0f;
        stick_look_x_ = stick_look_y_ = 0.0f;
        return;
    }
    if (HasInputFocus()) {
        const float MOUSE_SENSITIVITY = 0.0025f * look_scale_;  // radians per pixel, times the player's setting

        const float yaw_angle = -mouse_delta_x_ * MOUSE_SENSITIVITY - stick_look_x_;
        if (std::abs(yaw_angle) > 0.0f) {
            player_transform->Rotate(glm::vec3(0.0f, 1.0f, 0.0f), yaw_angle);
        }

        if ((std::abs(mouse_delta_y_) > 0.0f || std::abs(stick_look_y_) > 0.0f) && playback_camera_) {
            auto camera_transform = playback_camera_->GetTransform();
            if (camera_transform) {
                // GLFW cursor Y grows downward, and a positive rotation around
                // local X tilts the camera up. Negate so pushing the mouse
                // forward (cursor Y decreasing) looks up â€” standard FPS feel.
                float pitch_angle = (stick_look_y_ - mouse_delta_y_ * MOUSE_SENSITIVITY) * (look_invert_ ? -1.0f : 1.0f);
                glm::quat current_rot = camera_transform->GetLocalRotation();
                glm::vec3 euler = glm::eulerAngles(current_rot);
                euler.x = glm::clamp(euler.x + pitch_angle, -1.57f, 1.57f);
                camera_transform->SetLocalRotation(glm::quat(euler));
            }
        }
    }
    mouse_delta_x_ = mouse_delta_y_ = 0.0f;
    stick_look_x_ = stick_look_y_ = 0.0f;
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
    if (HoldPlayer(delta_time)) return;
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

void ScenePlaybackManager::Sit(float delta_time) {
    auto* t = player_entity_->GetTransform();
    t->SetWorldPosition(seat_.position);
    t->SetWorldRotation(seat_.rotation);
    if (physics_world_ && player_char_id_ != 0xFFFFFFFFu)
        physics_world_->set_character_position(player_char_id_, seat_.position + player_collider_offset_);
    player_movement_.state.velocity = glm::vec3(0.0f);
    is_on_ground_ = true;
    if (!orbit_active_) return;
    if (seat_.enters) { orbit_yaw_ = seat_.look; orbit_pitch_ = -0.2f; look_rests_ = 10.0f; }
    else orbit_yaw_ += seat_.turned;
    if (seat_.follow && look_rests_ > 1.5f) {
        const float k = 1.0f - std::exp(-2.5f * delta_time);
        orbit_yaw_ += std::remainder(seat_.look - orbit_yaw_, 6.2831853f) * k;
        orbit_pitch_ += (-0.2f - orbit_pitch_) * k;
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
        // (A stick pushed halfway walks at half the speed.)
        in.move.y = a.value("move_forward") - a.value("move_back");
        in.move.x = a.value("move_right") - a.value("move_left");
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
    if (area_number_ != 0) {
        if (glm::length(in.move) < 0.1f) area_keys_held_ = false;
        in.forward = glm::vec3(-std::sin(area_yaw_), 0.0f, -std::cos(area_yaw_));
        in.right = glm::vec3(std::cos(area_yaw_), 0.0f, -std::sin(area_yaw_));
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
        else if (area_number_ != 0 && (look_rests_ < 1.0f || rig_aiming_) && glm::length(area_aim_) > 0.3f) want = in.right * area_aim_.x + in.forward * area_aim_.y;
        else if ((orbit_active_ || area_number_ != 0) && glm::length(move_intent_) > 0.1f) want = move_intent_;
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
    GiveCameraBack();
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
    for (auto& [body, to] : carried_) to.position += shift;
    last_ground_ += shift;
    world_floor_ += shift.y;
    origin_shift_ += shift;

    // 2) Physical water. Gathered once at play start, in world space.
    for (WaterVolume& wv : water_volumes_) {
        wv.center_xz += glm::vec2(shift.x, shift.z);
        wv.level     += shift.y;
        for (glm::vec4& q : wv.path) { q.x += shift.x; q.y += shift.z; q.z += shift.y; }
        for (glm::vec4& q : wv.river.path) { q.x += shift.x; q.y += shift.y; q.z += shift.z; }
    }
    water_map_.origin += glm::vec2(shift.x, shift.z);
    water_field_.origin += glm::vec2(shift.x, shift.z);
    for (float& l : water_field_.level) if (l > -1e29f) l += shift.y;

    // 3) Cached world-space places of the camera follow the same rebase.
    camera_position_ += shift;
    look_point_ += shift;
}

std::shared_ptr<schizo::scene::Entity> ScenePlaybackManager::CameraOf(const schizo::scene::Entity& player) {
    // New scenes use one PlayerCamera. Legacy names are accepted only so old
    // projects remain loadable; no gameplay meaning is assigned to the names.
    for (const char* name : {"PlayerCamera", "Camera", "FirstPersonCamera", "ThirdPersonCamera"})
        for (const auto& child : player.GetChildren())
            if (child && child->GetName() == name) return child;
    return nullptr;
}

void ScenePlaybackManager::SetupPlaybackCamera() {
    if (!player_entity_ || !scene_) {
        spdlog::error("SetupPlaybackCamera: player or scene is null");
        return;
    }

    playback_camera_ = CameraOf(*player_entity_);
    if (!playback_camera_) {
        playback_camera_ = scene_->CreateEntity("PlayerCamera");
        if (!playback_camera_) return;
        playback_camera_->SetParent(player_entity_);
        playback_camera_->SetTag("Camera");
    }

    // Preserve the authored transform exactly. Playback only ensures that the
    // selected camera really is a camera; camera rigs/modes belong to game code.
    if (!playback_camera_->GetComponent<schizo::scene::CameraComponent>())
        playback_camera_->AddComponent<schizo::scene::CameraComponent>();

    spdlog::info("Playback camera: '{}' (authored transform preserved)",
                             playback_camera_->GetName());
}

void ScenePlaybackManager::BuildPhysicsWorld() {
    TearDownPhysicsWorld();
    StopPreparing();             // Play needs every core now, and
    MergePreparedColliders();    // takes what is ready
    to_disk_->pause();
    std::erase_if(old_work_, [](const auto& w) { return w->ended(); });
    play_began_ = std::chrono::steady_clock::now();
    without_ = 0;
    if (!scene_) return;

    using namespace schizo::physics;
    // What there is: how many bodies, the models of Mesh colliders and where they stand, the terrains.
    struct Placed { uint32_t entity = 0; BodyDesc desc; glm::vec3 size{1.0f}; bool moves = false; };
    struct ModelUse { bool still = false, moving = false, near = true; std::vector<Placed> placed; int work = -1; };
    struct Ground { std::shared_ptr<schizo::scene::TerrainComponent> terrain; glm::vec3 origin{0.0f}; GroundShape now; float low = 0.0f; bool near = true; };
    std::unordered_map<std::string, ModelUse> uses;
    std::unordered_map<uint32_t, Ground> grounds;      // by entity
    size_t bodies = 0, plants = 0;
    for (const auto& ent : scene_->GetEntities()) {
        if (!ent || !ent->IsActiveInHierarchy()) continue;
        const auto* at = ent->GetTransform();
        if (const auto terr = ent->GetComponent<schizo::scene::TerrainComponent>()) {
            bodies += 2;      // the ground, and the patch round its holes
            if (const auto fol = ent->GetComponent<schizo::scene::FoliageComponent>()) plants += count_solid_plants(*fol, *terr);
            if (at && terr->GetResolution() > 0) grounds[ent->GetId()] = {terr, at->GetWorldPosition(), GroundShape::of_now(terr)};
            continue;
        }
        const auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
        if (!col) continue;
        ++bodies;
        const auto* mc = std::as_const(*ent).GetMeshComponent();
        if (!at || ent == player_entity_ || col->GetShape() != schizo::scene::ColliderShape::Mesh || !mc || mc->mesh_path.empty()) continue;
        ModelUse& use = uses[mc->mesh_path];
        Placed p;
        p.entity = ent->GetId();
        p.moves  = col->IsSimulated();
        p.size   = mirrored_size(*at);
        collider_body(*col, *at, net_client_mode_, p.desc);
        (p.moves ? use.moving : use.still) = true;
        use.placed.push_back(std::move(p));
    }
    bodies += plants;
    // Room for all there is, and for what a game makes while it plays. With a fixed number
    // the trees of a large map took every place, and its houses had no collision.
    constexpr size_t kForTheGame = 16384, kAtLeast = 65536;
    physics_world_ = std::make_unique<PhysicsWorld>();
    if (!physics_world_->init(glm::vec3(0.0f, -9.81f, 0.0f), static_cast<uint32_t>(std::max(kAtLeast, bodies + kForTheGame)))) {
        spdlog::error("BuildPhysicsWorld: Jolt PhysicsWorld init failed");
        physics_world_.reset();
        return;
    }

    size_t built = 0, without = 0;      // without: a collider that came to nothing
    std::string without_name;
    float lowest_to_come = FLT_MAX;

    // The shapes of models and terrains, before the bodies: from the last Play when they have
    // not changed, or else made now -- all of them at once, on the job workers. One shape
    // for each file, whatever sizes it stands there in: made for every object anew they took
    // 14 s of the start in a city of 8,300 houses. On a large map only the near ones: the
    // others come while the game runs (BeginComing).
    models_read_ = models_kept_ = 0;
    bool all_now = true;
    {
        GWS_PROFILE_ZONE("physics.collider_meshes");
        const auto each = [](size_t count, const std::function<void(size_t)>& one) {
            auto& js = gws::jobs::JobSystem::instance();
            if (js.initialized() && count > 1) js.parallel_for(0, count, [&one](size_t i) { one(i); }, 1);
            else for (size_t i = 0; i < count; ++i) one(i);
        };
        std::vector<std::pair<const std::string*, ModelUse*>> models;
        for (auto& [path, use] : uses) models.push_back({&path, &use});
        // What has to be made, and about how much work that is. By the sizes, never by the
        // clock: the same scene begins the same way every time.
        std::vector<uint64_t> bytes(models.size(), 0);
        std::vector<uint8_t>  kept(models.size(), 0);
        each(models.size(), [&](size_t i) {
            const auto& [path, use] = models[i];
            const auto had = collider_meshes_.find(*path);
            kept[i] = had != collider_meshes_.end() && had->second.has(use->still, use->moving) && file_stamp(*path) == had->second.stamp;
            if (kept[i]) return;
            std::error_code ec;
            const auto size = std::filesystem::file_size(utf8_path(resolve_asset_path(*path)), ec);
            bytes[i] = ec ? 0 : static_cast<uint64_t>(size);
        });
        std::vector<std::pair<const std::string*, ModelUse*>> to_read;
        std::vector<Ground*> to_make;
        double work = 0.0;                                                   // seconds of one thread
        for (size_t i = 0; i < models.size(); ++i) {
            if (kept[i]) { ++models_kept_; continue; }
            to_read.push_back(models[i]);
            work += 0.002 + static_cast<double>(bytes[i]) / 20.0e6;
        }
        for (auto& [id, g] : grounds) {
            if (KeptGround(g.now)) continue;
            to_make.push_back(&g);
            work += static_cast<double>(g.now.res + 1) * static_cast<double>(g.now.res + 1) * 70.0e-9;
        }
        // Plants join on this thread, where no other core helps.
        const double plant_work = static_cast<double>(plants) * 1.5e-6;
        all_now = everything_first() || (work + plant_work <= small_scene_ && plant_work <= kPlantsAtTheStart);
        if (!all_now) {
            GWS_PROFILE_ZONE("physics.what_is_near");
            std::vector<FileBox> boxes(to_read.size());
            each(to_read.size(), [&](size_t i) {
                const auto had = file_boxes_.find(*to_read[i].first);
                boxes[i] = had != file_boxes_.end() && had->second.stamp == file_stamp(*to_read[i].first) ? had->second : FileBox::read(*to_read[i].first);
            });
            const std::vector<glm::vec2> focus = FocusPoints();
            const auto away = [&](const glm::vec4& box) {
                float nearest = FLT_MAX;
                for (const glm::vec2& f : focus) nearest = std::min(nearest, PlacesToCome::away(box, f));
                return nearest;
            };
            for (size_t i = 0; i < to_read.size(); ++i) {
                const auto& [path, use] = to_read[i];
                file_boxes_[*path] = boxes[i];
                use->near = !boxes[i].known;
                for (const Placed& p : use->placed) {
                    if (use->near) break;
                    use->near = away(ground_box(boxes[i].lo, boxes[i].hi, p.size, p.desc)) <= kThereAtTheStart;
                }
                if (use->near) continue;
                auto w = std::make_shared<ShapeWork>();
                w->path = *path;
                w->still = use->still;
                use->work = static_cast<int>(shape_works_.size());
                for (const Placed& p : use->placed) {
                    if (p.moves && std::find(w->moving.begin(), w->moving.end(), p.size) == w->moving.end()) w->moving.push_back(p.size);
                    ComingCollider c;
                    c.entity = p.entity;
                    c.work   = use->work;
                    c.desc   = p.desc;
                    c.size   = p.size;
                    c.moves  = p.moves;
                    float low = 0.0f;
                    w->waiting.push_back(places_.add(ground_box(boxes[i].lo, boxes[i].hi, p.size, p.desc, &low)));
                    lowest_to_come = std::min(lowest_to_come, low);
                    coming_.push_back(std::move(c));
                }
                shape_works_.push_back(std::move(w));
            }
            for (Ground* g : to_make) g->near = away(terrain_box(*g->terrain, g->origin)) <= kThereAtTheStart;
            each(to_make.size(), [&](size_t i) {
                if (to_make[i]->near) return;
                float low = 0.0f;
                for (const float h : to_make[i]->terrain->Heights()) low = std::min(low, h);
                to_make[i]->low = to_make[i]->origin.y + low * to_make[i]->terrain->GetHeightScale();
            });
            std::erase_if(to_read, [](const auto& m) { return !m.second->near; });
            std::erase_if(to_make, [](const Ground* g) { return !g->near; });
        }
        // Now those that are wanted at once.
        std::vector<ColliderMesh> read(to_read.size());
        each(to_read.size() + to_make.size(), [&](size_t i) {
            if (i < to_make.size()) {
                Ground& g = *to_make[i];
                g.now.shape = PhysicsWorld::make_terrain_shape(terrain_grid(*g.terrain, g.terrain->Heights(), g.terrain->Holes()));
            } else {
                GWS_PROFILE_ZONE("physics.collider_parse");
                i -= to_make.size();
                read[i] = ColliderMesh::read(*to_read[i].first, to_read[i].second->still, to_read[i].second->moving, *to_disk_);
            }
        });
        for (size_t i = 0; i < to_read.size(); ++i) collider_meshes_[*to_read[i].first] = std::move(read[i]);
        for (Ground* g : to_make) KeepGround(g->now);
        models_read_ = to_read.size();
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
                    v.priority  = wcomp->GetPriority();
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
                const auto ground = grounds.find(ent->GetId());
                if (ground != grounds.end() && !ground->second.near) {
                    auto w = std::make_shared<ShapeWork>();
                    w->terrain = terr;
                    ComingCollider c;
                    c.entity        = ent->GetId();
                    c.work          = static_cast<int>(shape_works_.size());
                    c.desc.position = ground->second.origin;
                    c.terrain       = terr;
                    w->waiting.push_back(places_.add(terrain_box(*terr, ground->second.origin)));
                    coming_.push_back(std::move(c));
                    shape_works_.push_back(std::move(w));
                    lowest_to_come = std::min(lowest_to_come, ground->second.low);
                } else if (ground != grounds.end()) {
                    const PhysicsWorld::TerrainGrid g = terrain_grid(*terr, terr->Heights(), terr->Holes());
                    BodyId patch = kInvalidBody;
                    const BodyId tid = physics_world_->add_terrain_body(KeptGround(ground->second.now), g, tt->GetWorldPosition(), &patch);
                    if (tid != kInvalidBody) {
                        entity_bodies_.emplace(ent->GetId(), tid);
                        body_entities_.emplace(tid, ent->GetId());
                        if (patch != kInvalidBody) body_entities_.emplace(patch, ent->GetId());
                        ++built;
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
                    const glm::vec3 origin = tt->GetWorldPosition();
                    size_t solid = 0;
                    const auto plant = [&](const schizo::scene::FoliageLayer& layer, const schizo::scene::FoliageInstance& in) {
                        solid += physics_world_->add_body(plant_body(layer, in, origin)) != kInvalidBody;
                    };
                    const float half = terr->GetSize() * 0.5f;
                    const auto& layers = fol->Layers();
                    if (all_now) {
                        solid_plants_in(*fol, *terr, glm::vec2(-half), glm::vec2(half + 1.0f), plant);
                    } else if (std::any_of(layers.begin(), layers.end(), [](const auto& l) { return schizo::scene::foliage_solid(l); })) {
                        // Square by square: those round the player and the camera now.
                        const std::vector<glm::vec2> focus = FocusPoints();
                        const int   n    = std::clamp(static_cast<int>(terr->GetSize() / kPlantSquare), 1, kPlantSquares);
                        const float side = terr->GetSize() / static_cast<float>(n);
                        for (int z = 0; z < n; ++z)
                            for (int x = 0; x < n; ++x) {
                                ComingCollider c;
                                c.from = glm::vec2(-half) + side * glm::vec2(x, z);
                                // The last ones hold what stands on the very edge.
                                c.to   = glm::vec2(x + 1 == n ? half + 1.0f : c.from.x + side, z + 1 == n ? half + 1.0f : c.from.y + side);
                                const glm::vec2 at(origin.x, origin.z);
                                const glm::vec4 box(at + c.from, at + c.to);
                                if (std::any_of(focus.begin(), focus.end(), [&](const glm::vec2& f) { return PlacesToCome::away(box, f) <= kThereAtTheStart; })) {
                                    solid_plants_in(*fol, *terr, c.from, c.to, plant);
                                    continue;
                                }
                                c.entity        = ent->GetId();
                                c.desc.position = origin;
                                c.terrain       = terr;
                                c.plants        = fol;
                                places_.add(box);
                                coming_.push_back(std::move(c));
                            }
                    }
                    if (solid > 0) spdlog::info("[physics] solid foliage on '{}': {} trunks and rocks{}", ent->GetName(), solid, all_now ? "" : " near the start");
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
                }
            }
            continue;
        }

        auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
        if (!col) continue;
        auto t = ent->GetTransform();
        if (!t) continue;

        BodyDesc d;
        const bool shaped = collider_body(*col, *t, net_client_mode_, d);
        const bool is_player = (player_entity_ && ent == player_entity_);

        // The player is a kinematic capsule character (collide-and-slide),
        // driven by the CharacterController â€” not a rigid body.
        if (is_player) {
            const CharacterDesc cd = player_capsule(*col, *t);
            player_char_id_ = physics_world_->add_character(cd);
            player_radius_ = cd.radius;
            player_standing_cyl_ = cd.height;
            player_collider_offset_ = col->GetOffset();
            player_movement_.state = schizo::ecs::MovementState{};
            climbable_bodies_.clear();
            continue;
        }

        BodyId id = kInvalidBody;
        if (col->GetShape() == schizo::scene::ColliderShape::Mesh) {
            const auto* mc = std::as_const(*ent).GetMeshComponent();
            if (const auto use = mc ? uses.find(mc->mesh_path) : uses.end(); use != uses.end() && !use->second.near) continue;      // it comes later
            const auto model = mc ? collider_meshes_.find(mc->mesh_path) : collider_meshes_.end();
            if (model != collider_meshes_.end()) id = AddModelBody(model->second, col->IsSimulated(), mirrored_size(*t), d);
        } else if (shaped) {
            id = physics_world_->add_body(d);
        }
        if (id == kInvalidBody) {
            if (without++ == 0) without_name = ent->GetName();
            continue;
        }
        entity_bodies_.emplace(ent->GetId(), id);
        body_entities_.emplace(id, ent->GetId());
        if (col->IsSimulated()) dynamic_entities_.push_back(ent->GetId());  // incl. dynamic mesh (convex)
        ++built;
    }
    physics_world_->optimize();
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
    water_bed_ = water_set.ground;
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
    world_floor_ = !coming_.empty() ? std::min(physics_world_->lowest_point(), lowest_to_come) - 50.0f
                   : built          ? physics_world_->lowest_point() - 50.0f : -FLT_MAX;
    if (player_entity_ && player_entity_->GetTransform()) last_ground_ = player_entity_->GetTransform()->GetWorldPosition();
    without_ = without;
    if (without) spdlog::warn("[physics] {} objects have a collider that nothing collides with (no room, no size, or a model that is missing or empty): '{}'{}", without, without_name, without > 1 ? " and others" : "");
    spdlog::info("[physics] {} bodies ({} that move), room for {}; models of Mesh colliders: {} here from before, {} read",
                 physics_world_->body_count(), dynamic_entities_.size(), std::max(kAtLeast, bodies + kForTheGame), models_kept_, models_read_);
    if (coming_.empty()) to_disk_->start();
    else BeginComing();
}

// ---- Colliders that come while the game runs ----

std::vector<glm::vec2> ScenePlaybackManager::FocusPoints() const {
    std::vector<glm::vec2> at;
    const auto add = [&](const glm::vec3& p) { at.push_back(glm::vec2(p.x - origin_shift_.x, p.z - origin_shift_.z)); };
    if (player_entity_ && player_entity_->GetTransform()) add(player_entity_->GetTransform()->GetWorldPosition());
    if (playback_camera_ && playback_camera_->GetTransform()) add(playback_camera_->GetTransform()->GetWorldPosition());
    if (is_playing_) {
        add(last_ground_);      // who falls out of the world goes back there
        for (const glm::vec3& p : remote_players_) add(p);
    }
    return at;
}

float ScenePlaybackManager::AwayFrom(const std::vector<glm::vec2>& focus, uint32_t coming) const {
    float nearest = FLT_MAX;
    for (const glm::vec2& f : focus) nearest = std::min(nearest, places_.away(coming, f));
    return nearest;
}

bool ScenePlaybackManager::PlaceReady(const glm::vec3& at, float radius) const {
    if (places_.empty()) return true;
    const glm::vec2 p(at.x - origin_shift_.x, at.z - origin_shift_.z);
    return !places_.any_in({p - glm::vec2(radius), p + glm::vec2(radius)});
}

void ScenePlaybackManager::BeginComing() {
    places_.arrange();
    coming_of_.clear();
    can_place_.clear();
    for (uint32_t i = 0; i < coming_.size(); ++i) {
        coming_of_[coming_[i].entity].push_back(i);
        if (coming_[i].work < 0) can_place_.add(i, 0.0f);      // plants have no shape to wait for
    }
    sorted_for_.clear();
    grounds_out_ = 0;
    shapes_to_make_ = std::make_unique<OrderedWork>();
    for (uint32_t w = 0; w < shape_works_.size(); ++w)
        if (!shape_works_[w]->terrain) GiveOut(w);             // the terrains as their turn comes: each is a copy
    spdlog::info("[physics] Play begins with what is near; {} pieces come while it runs ({} models and terrains to make)", places_.left(), shape_works_.size());
}

bool ScenePlaybackManager::GiveOut(uint32_t work) {
    const std::shared_ptr<ShapeWork>& w = shape_works_[work];
    if (w->given_out) return false;
    w->given_out = true;
    const std::vector<glm::vec2> focus = FocusPoints();
    float away = FLT_MAX;
    for (const uint32_t c : w->waiting) away = std::min(away, AwayFrom(focus, c));
    if (w->terrain) {
        // The ground as it is now: a game may dig in it while its shape is made.
        w->ground  = GroundShape::of_now(w->terrain);
        w->heights = w->terrain->Heights();
        w->holes   = w->terrain->Holes();
        ++grounds_out_;
        shapes_to_make_->add(work, away, [w, grid = terrain_grid(*w->terrain, w->heights, w->holes)](const OrderedWork::Stopped&) {
            w->ground.shape = physics::PhysicsWorld::make_terrain_shape(grid);
        });
        return true;
    }
    shapes_to_make_->add(work, away, [w, later = to_disk_](const OrderedWork::Stopped& stopped) {
        GWS_PROFILE_ZONE("physics.collider_parse");
        w->mesh = ColliderMesh::read(w->path, w->still, !w->moving.empty(), *later, stopped);
        for (const glm::vec3& size : w->moving) {
            if (stopped() || !w->mesh.points) break;
            w->hulls.push_back(physics::PhysicsWorld::make_hull_shape(in_size(*w->mesh.points, size)));
        }
    });
    return true;
}

void ScenePlaybackManager::TakeShape(uint32_t work) {
    ShapeWork& w = *shape_works_[work];
    w.taken = true;
    if (w.terrain) {
        --grounds_out_;
        KeepGround(w.ground);
        w.heights = {};
        w.holes = {};
    } else {
        ++models_read_;
        KeepMesh(w.path, w.mesh);      // the next Play has it
    }
}

void ScenePlaybackManager::PlaceOne(uint32_t coming) {
    using namespace schizo::physics;
    ComingCollider& c = coming_[coming];
    if (!places_.waits(coming)) return;         // its object is gone
    places_.here(coming);
    BodyDesc d = c.desc;
    d.position += origin_shift_;
    if (c.plants) {
        solid_plants_in(*c.plants, *c.terrain, c.from, c.to, [&](const schizo::scene::FoliageLayer& layer, const schizo::scene::FoliageInstance& in) {
            physics_world_->add_body(plant_body(layer, in, d.position));
        });
        c.plants.reset();
        c.terrain.reset();
        return;
    }
    const ShapeWork& w = *shape_works_[static_cast<size_t>(c.work)];
    BodyId id = kInvalidBody, patch = kInvalidBody;
    if (c.terrain) {
        PhysicsWorld::TerrainGrid g;
        g.res  = w.ground.res;
        g.cell = w.ground.res > 0 ? w.ground.size / static_cast<float>(w.ground.res) : 1.0f;
        id = physics_world_->add_terrain_body(w.ground.shape, g, d.position, &patch);
        c.terrain.reset();
    } else if (c.moves) {
        const size_t hull = static_cast<size_t>(std::find(w.moving.begin(), w.moving.end(), c.size) - w.moving.begin());
        if (hull < w.hulls.size()) id = physics_world_->add_hull_body(w.hulls[hull], d);
    } else {
        id = physics_world_->add_model_body(w.mesh.still, c.size, d);
    }
    if (id == kInvalidBody) {
        const auto ent = scene_ ? scene_->GetEntityById(c.entity) : nullptr;
        if (without_++ == 0) spdlog::warn("[physics] nothing collides with '{}': no room, no size, or a model that is missing or empty", ent ? ent->GetName() : "");
        return;
    }
    entity_bodies_.emplace(c.entity, id);
    body_entities_.emplace(id, c.entity);
    if (patch != kInvalidBody) body_entities_.emplace(patch, c.entity);
    if (c.moves) dynamic_entities_.push_back(c.entity);
}

void ScenePlaybackManager::JoinColliders(double most_ms) {
    GWS_PROFILE_ZONE("play.colliders_join");
    if (coming_.empty() || !physics_world_) return;
    const auto begin = std::chrono::steady_clock::now();
    const auto in_time = [&] { return most_ms < 0.0 || std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() < most_ms; };
    const std::vector<glm::vec2> focus = FocusPoints();
    const auto farther = [&](uint32_t a, uint32_t b) { return AwayFrom(focus, a) > AwayFrom(focus, b); };
    // Somebody has gone somewhere: what is near is something else now.
    if (focus.size() != sorted_for_.size() || !std::equal(focus.begin(), focus.end(), sorted_for_.begin(), [](const auto& a, const auto& b) { return glm::distance(a, b) < 8.0f; })) {
        shapes_to_make_->order([&](uint32_t work) {
            float away = FLT_MAX;
            for (const uint32_t c : shape_works_[work]->waiting) away = std::min(away, AwayFrom(focus, c));
            return away;
        });
        can_place_.order([&](uint32_t coming) { return AwayFrom(focus, coming); });
        sorted_for_ = focus;
    }
    physics_world_->begin_adding();
    do {
        // A terrain is copied for the background: a few at a time, and not all in the frame Play begins in.
        while (grounds_out_ < 3) {
            uint32_t next = UINT32_MAX;
            for (uint32_t w = 0; w < shape_works_.size(); ++w)
                if (shape_works_[w]->terrain && !shape_works_[w]->given_out && (next == UINT32_MAX || farther(shape_works_[next]->waiting[0], shape_works_[w]->waiting[0]))) next = w;
            if (next == UINT32_MAX || !GiveOut(next)) break;
        }
        for (const uint32_t work : shapes_to_make_->take_done(most_ms < 0.0 && can_place_.empty())) {
            TakeShape(work);
            for (const uint32_t c : shape_works_[work]->waiting) can_place_.add(c, AwayFrom(focus, c));
        }
        for (bool first = true; !can_place_.empty() && (first || in_time()); first = false) {
            PlaceOne(can_place_.take());
        }
        if (shapes_to_make_->ended() && can_place_.empty() && !places_.empty()) {      // the machine has no thread for it
            spdlog::error("[physics] {} colliders could not be made", places_.left());
            for (uint32_t i = 0; i < coming_.size(); ++i)
                if (places_.waits(i)) { places_.here(i); ++without_; }
        }
    } while (most_ms < 0.0 && !places_.empty());
    physics_world_->finish_adding();
    if (places_.empty()) EndComing();
}

void ScenePlaybackManager::FinishColliders() { JoinColliders(-1.0); }

void ScenePlaybackManager::EndComing() {
    spdlog::info("[physics] every collider is there, {:.2f} s after Play began: {} bodies; {} models read", std::chrono::duration<double>(std::chrono::steady_clock::now() - play_began_).count(),
                 physics_world_->body_count(), models_read_);
    if (without_) spdlog::warn("[physics] {} objects have a collider that nothing collides with", without_);
    LeaveWork();      // (objects that went while their model was made: that one is still in hand)
    coming_.clear();
    shape_works_.clear();
    can_place_.clear();
    coming_of_.clear();
    places_.clear();
}

// The pieces in hand own all they touch: nobody waits for them.
void ScenePlaybackManager::LeaveWork() {
    if (!shapes_to_make_) return;
    for (const uint32_t work : shapes_to_make_->take_done()) TakeShape(work);
    shapes_to_make_->stop();
    old_work_.push_back(std::move(shapes_to_make_));
    to_disk_->start();
}

// An object whose model is still being made, and that has moved or was taken out meanwhile (a
// loaded game): it goes on waiting, at the place it has now. False: nothing to wait for.
bool ScenePlaybackManager::WaitOn(uint32_t entity, const std::string& model, const physics::BodyDesc& at, const glm::vec3& size, bool moves) {
    const auto found = coming_of_.find(entity);
    if (found == coming_of_.end()) return false;
    const uint32_t last = found->second.back();
    ComingCollider c = coming_[last];
    if (c.work < 0 || shape_works_[static_cast<size_t>(c.work)]->terrain)
        return std::any_of(found->second.begin(), found->second.end(), [&](uint32_t i) { return places_.waits(i); });
    ShapeWork& w = *shape_works_[static_cast<size_t>(c.work)];
    const glm::vec3 place = at.position - origin_shift_;
    const bool same = w.path == model && c.moves == moves && c.size == size && glm::distance(c.desc.position, place) < 1e-4f &&
                      std::abs(glm::dot(c.desc.rotation, at.rotation)) > 0.999999f;
    if (places_.waits(last)) {
        if (same) return true;
        places_.here(last);
    }
    const auto box = file_boxes_.find(model);
    if (w.taken || w.path != model || box == file_boxes_.end() || !box->second.known) return false;      // it is there by now, or another one is wanted
    if (moves ? std::find(w.moving.begin(), w.moving.end(), size) == w.moving.end() : !w.still) return false;
    c.desc = at;
    c.desc.position = place;
    c.size = size;
    c.moves = moves;
    const uint32_t now = places_.add(ground_box(box->second.lo, box->second.hi, size, c.desc));
    coming_.push_back(std::move(c));
    w.waiting.push_back(now);
    found->second.push_back(now);
    sorted_for_.clear();      // it may be near now
    return true;
}

// What moves waits where there is nothing to stand on yet; its velocity is kept.
void ScenePlaybackManager::HoldBodies(float delta_time) {
    if (net_client_mode_ || (places_.empty() && !bodies_held_)) return;
    bodies_held_ = false;
    for (const uint32_t eid : dynamic_entities_) {
        const auto it = entity_bodies_.find(eid);
        glm::vec3 lo, hi;
        if (it == entity_bodies_.end() || !physics_world_->body_box(it->second, lo, hi)) continue;
        const glm::vec3 v = physics_world_->get_linear_velocity(it->second);
        const float reach = 0.5f + 2.0f * delta_time * glm::length(glm::vec2(v.x, v.z));
        const glm::vec2 shift(origin_shift_.x, origin_shift_.z);
        if (places_.any_in({glm::vec2(lo.x, lo.z) - shift - reach, glm::vec2(hi.x, hi.z) - shift + reach})) {
            physics_world_->hold(it->second);
            bodies_held_ = true;
        } else {
            physics_world_->let_go(it->second);
        }
    }
}

bool ScenePlaybackManager::HoldPlayer(float delta_time) {
    const bool was = std::exchange(player_held_, false);
    if (places_.empty()) return false;
    const glm::vec3 at = player_entity_->GetTransform()->GetWorldPosition(), v = player_movement_.state.velocity;
    player_held_ = !PlaceReady(at, player_radius_ + 0.5f + 2.0f * delta_time * glm::length(glm::vec2(v.x, v.z)));
    if (player_held_ && !was) spdlog::info("[play] the player waits at ({:.1f}, {:.1f}, {:.1f}): the ground there is not ready yet", at.x, at.y, at.z);
    if (!player_held_) return false;
    // What was asked of this frame is over with it.
    move_intent_ = melee_delta_ = glm::vec3(0.0f);
    melee_move_ = face_on_ = false;
    return true;
}

ScenePlaybackManager::GroundShape ScenePlaybackManager::GroundShape::of_now(const std::shared_ptr<schizo::scene::TerrainComponent>& terrain) {
    GroundShape g;
    g.of           = terrain;
    g.version      = terrain->Version();
    g.res          = terrain->GetResolution();
    g.size         = terrain->GetSize();
    g.height_scale = terrain->GetHeightScale();
    return g;
}

physics::PhysicsWorld::ModelShapeRef ScenePlaybackManager::KeptGround(const GroundShape& now) const {
    const auto it = std::find_if(ground_shapes_.begin(), ground_shapes_.end(), [&](const GroundShape& g) { return g.same(now); });
    return it != ground_shapes_.end() ? it->shape : nullptr;
}

void ScenePlaybackManager::KeepGround(const GroundShape& made) {
    if (!made.shape) return;
    std::erase_if(ground_shapes_, [&](const GroundShape& g) { return g.of.expired() || (!g.of.owner_before(made.of) && !made.of.owner_before(g.of)); });
    ground_shapes_.push_back(made);
}

ScenePlaybackManager::FileBox ScenePlaybackManager::FileBox::read(const std::string& path) {
    FileBox b;
    b.stamp = file_stamp(path);
    b.known = collider_box(path, b.lo, b.hi);
    return b;
}

uint64_t ScenePlaybackManager::PhysicsPrepareSignature(const schizo::scene::Scene& scene) {
    physics::ContentHash h;
    for (const auto& ent : scene.GetEntities()) {
        if (!ent || !ent->IsSwitchedOn()) continue;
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
        h.value(col->IsSimulated());
        if (col->IsSimulated()) h.value(mirrored_size(*ent->GetTransform()));   // (what stays put is one shape in every size)
    }
    return h.a;
}

ScenePlaybackManager::PrepareWork ScenePlaybackManager::PreparePhysics(const std::shared_ptr<schizo::scene::Scene>& scene) {
    struct Ground { GroundShape made; physics::PhysicsWorld::TerrainGrid grid; std::vector<float> heights; std::vector<uint8_t> holes; };
    struct Where { glm::vec3 size; physics::BodyDesc at; };
    struct MeshJob {
        bool still = false;
        std::vector<glm::vec3> moving;      // the sizes of what does
        std::vector<Where> placed;
        ColliderMesh kept;
        FileBox box;
        float away = 0.0f;                  // from the player: the nearest first, in case Play begins before it is done
    };
    auto grounds = std::make_shared<std::vector<Ground>>();
    auto meshes  = std::make_shared<std::unordered_map<std::string, MeshJob>>();
    if (scene) for (const auto& ent : scene->GetEntities()) {
        if (!ent || !ent->IsSwitchedOn()) continue;
        if (const auto terr = ent->GetComponent<schizo::scene::TerrainComponent>()) {
            Ground g;
            g.made = GroundShape::of_now(terr);
            if (g.made.res < 1 || KeptGround(g.made)) continue;      // after a stroke of the brush only the one it touched is copied
            g.heights = terr->Heights();
            g.holes = terr->Holes();
            g.grid = terrain_grid(*terr, g.heights, g.holes);
            grounds->push_back(std::move(g));
            continue;
        }
        const auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
        const auto* mc = ent->GetMeshComponent();
        if (!col || col->GetShape() != schizo::scene::ColliderShape::Mesh || !mc || mc->mesh_path.empty() || !ent->GetTransform()) continue;
        MeshJob& job = (*meshes)[mc->mesh_path];
        Where w{mirrored_size(*ent->GetTransform()), {}};
        collider_body(*col, *ent->GetTransform(), false, w.at);
        if (col->IsSimulated()) job.moving.push_back(w.size);
        else                    job.still = true;
        job.placed.push_back(std::move(w));
    }
    if (grounds->empty() && meshes->empty()) return {};
    for (auto& [path, job] : *meshes) {
        if (const auto kept = collider_meshes_.find(path); kept != collider_meshes_.end() && kept->second.has(job.still, !job.moving.empty())) job.kept = kept->second;
        if (const auto box = file_boxes_.find(path); box != file_boxes_.end()) job.box = box->second;
    }
    glm::vec2 player(0.0f);
    if (const auto p = scene->GetEntityByName("Player"); p && p->GetTransform()) player = {p->GetTransform()->GetWorldPosition().x, p->GetTransform()->GetWorldPosition().z};
    StopPreparing();      // the one before, if it still runs
    prepared_ = std::make_shared<PreparedMeshes>();
    return [grounds, meshes, player, later = to_disk_, out = prepared_](const std::function<bool()>& cancelled) {
        const auto begin = std::chrono::steady_clock::now();
        const auto disk_before = physics::collider_cache().counts();
        const std::function<bool()> stopped = [&] { return out->stop || (cancelled && cancelled()); };
        std::vector<std::pair<const std::string*, MeshJob*>> models;
        for (auto& [path, job] : *meshes) models.push_back({&path, &job});
        // Where each is: Play has to know it of those that are not ready when it begins.
        gws::tasks::background_for(models.size(), [&](size_t i) {
            const std::string& path = *models[i].first;
            MeshJob& job = *models[i].second;
            if (!job.box.known || job.box.stamp != file_stamp(path)) job.box = FileBox::read(path);
            if (job.box.known) {
                job.away = FLT_MAX;
                for (const Where& w : job.placed) job.away = std::min(job.away, PlacesToCome::away(ground_box(job.box.lo, job.box.hi, w.size, w.at), player));
            }
            std::lock_guard<std::mutex> lk(out->m);
            out->boxes.push_back({path, job.box});
        }, [&] { return out->stop.load(); });
        std::stable_sort(models.begin(), models.end(), [](const auto& a, const auto& b) { return a.second->away < b.second->away; });
        std::atomic<size_t> ready{0};
        gws::tasks::background_for(grounds->size() + models.size(), [&](size_t i) {
            if (i < grounds->size()) {
                Ground& g = (*grounds)[i];
                g.grid.heights = g.heights.data();
                g.grid.holes = g.holes.data();
                g.made.shape = physics::PhysicsWorld::make_terrain_shape(g.grid);
                g.heights = {};
                g.holes = {};
                std::lock_guard<std::mutex> lk(out->m);
                out->grounds.push_back(g.made);
                return;
            }
            const std::string& path = *models[i - grounds->size()].first;
            MeshJob& job = *models[i - grounds->size()].second;
            const bool moves = !job.moving.empty();
            ColliderMesh& model = job.kept;
            if (!model.has(job.still, moves) || file_stamp(path) != model.stamp) model = ColliderMesh::read(path, job.still, moves, *later, stopped);
            if (!model.has(job.still, moves)) return;
            for (const glm::vec3& scale : job.moving) {
                if (stopped()) break;      // (the model is good without them)
                physics::PhysicsWorld::prepare_convex(in_size(*model.points, scale));
            }
            ++ready;
            std::lock_guard<std::mutex> lk(out->m);
            out->meshes.push_back({path, std::move(model)});
        }, stopped);
        const auto disk = physics::collider_cache().counts();
        spdlog::info("[physics] got ready for Play: {} of {} models in {:.2f} s ({} shapes were on disk){}", ready.load(), models.size(),
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count(),
                     disk.found - disk_before.found, stopped() ? "; stopped" : "");
    };
}

ScenePlaybackManager::ColliderMesh ScenePlaybackManager::ColliderMesh::read(const std::string& path, bool for_still, bool for_moving, LaterWrites& later, const std::function<bool()>& stopped) {
    ColliderMesh model;
    model.stamp = file_stamp(path);      // first: a file saved while it is read is read again
    // The same bytes make the same shape. So where it is on the disk already, the file is only
    // looked over and not taken apart, which takes far longer than all the rest.
    constexpr uint64_t kByFile = 0x656c69665f7962ull;      // what is kept for it: by what the shape is known
    physics::ShapeCache& disk = physics::collider_cache();
    physics::ContentHash file, shape;
    bool by_file = false;
    if (for_still && !for_moving && disk.on()) {
        GWS_PROFILE_ZONE("physics.collider_by_file");
        std::vector<char> bytes;
        by_file = collider_file_bytes(path, bytes);
        if (by_file) {
            file.value(kColliderRecipe);
            file.add(bytes.data(), bytes.size());
            const std::vector<unsigned char> known = disk.load(file, kByFile);
            if (known.size() == sizeof shape) {
                std::memcpy(&shape, known.data(), sizeof shape);
                if ((model.still = physics::PhysicsWorld::kept_model_shape(shape))) return model;
            }
        }
    }
    std::vector<glm::vec3> triangles;
    if (!collider_triangles(path, triangles)) return model;      // the log has said why
    if (stopped && stopped()) return model;
    if (for_still) {
        std::function<void()> write;
        model.still = physics::PhysicsWorld::make_model_shape(triangles, &write, &shape);
        by_file = by_file && model.still && triangles.size() >= physics::PhysicsWorld::kWorthAFile;
        if (write || by_file)
            later.add([write = std::move(write), by_file, file, shape] {
                if (write) write();
                if (!by_file) return;
                std::vector<unsigned char> known(sizeof shape);
                std::memcpy(known.data(), &shape, sizeof shape);
                physics::collider_cache().save(file, kByFile, known);
            });
    }
    // A small one is kept for what a game may throw later; a part of a city is not (36 bytes a triangle).
    constexpr size_t kSmall = 3 * 20000;
    if (for_moving || triangles.size() <= kSmall) model.points = std::make_shared<const std::vector<glm::vec3>>(std::move(triangles));
    return model;
}

const ScenePlaybackManager::ColliderMesh& ScenePlaybackManager::ColliderMeshOf(const std::string& path, bool for_still, bool for_moving) {
    ColliderMesh& kept = collider_meshes_[path];
    if (!kept.has(for_still, for_moving) || kept.stamp != file_stamp(path)) {
        GWS_PROFILE_ZONE("physics.collider_parse");
        kept = ColliderMesh::read(path, for_still || kept.still, for_moving || kept.points, *to_disk_);
    }
    return kept;
}

uint32_t ScenePlaybackManager::AddModelBody(const ColliderMesh& model, bool moves, const glm::vec3& scale, const schizo::physics::BodyDesc& desc) {
    if (!moves) return physics_world_->add_model_body(model.still, scale, desc);
    if (!model.points) return schizo::physics::kInvalidBody;
    // Jolt's triangle meshes cannot move: what moves gets their convex hull. Made in its own
    // size, because a scaled hull has its rounded edges scaled too.
    { GWS_PROFILE_ZONE("physics.convex_body"); return physics_world_->add_convex_body(in_size(*model.points, scale), desc); }
}

void ScenePlaybackManager::MergePreparedColliders() {
    if (!prepared_) return;
    std::lock_guard<std::mutex> lk(prepared_->m);      // it may still be at work: Play has begun
    for (auto& [path, mesh] : prepared_->meshes) KeepMesh(path, std::move(mesh));
    for (auto& [path, box] : prepared_->boxes) file_boxes_[path] = box;
    for (const GroundShape& g : prepared_->grounds) KeepGround(g);
    prepared_->meshes.clear();
    prepared_->boxes.clear();
    prepared_->grounds.clear();
    if (!shapes_to_make_) to_disk_->start();
}

void ScenePlaybackManager::KeepMesh(const std::string& path, ColliderMesh mesh) {
    ColliderMesh& kept = collider_meshes_[path];
    if (kept.stamp != mesh.stamp) { kept = std::move(mesh); return; }
    // Somebody else has read it by now, perhaps for another use.
    if (!kept.still)  kept.still  = std::move(mesh.still);
    if (!kept.points) kept.points = std::move(mesh.points);
}

void ScenePlaybackManager::ReturnPlayerToWorld() {
    auto t = player_entity_->GetTransform();
    const glm::vec3 from = t->GetWorldPosition();
    spdlog::warn("[play] the player fell out of the world at ({:.1f}, {:.1f}, {:.1f}); back to where they last stood, ({:.1f}, {:.1f}, {:.1f})",
                 from.x, from.y, from.z, last_ground_.x, last_ground_.y, last_ground_.z);
    TeleportPlayer(last_ground_ + glm::vec3(0.0f, 0.1f, 0.0f), t->GetWorldRotation());
}

void ScenePlaybackManager::TearDownPhysicsWorld() {
    LeaveWork();
    coming_.clear();
    shape_works_.clear();
    can_place_.clear();
    coming_of_.clear();
    places_.clear();
    remote_players_.clear();
    player_held_ = bodies_held_ = false;
    entity_bodies_.clear();
    body_entities_.clear();
    dynamic_entities_.clear();
    carried_.clear();
    remote_player_bodies_.clear();
    water_volumes_.clear();
    water_bed_ = {};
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
    // Nor in the ground below a lake or a river: a tunnel under it stays dry.
    float bed = 0.0f;
    const bool ground = !water_volumes_.empty() && water_bed_ && water_bed_(pos.x, pos.z, bed);
    if (ground && pos.y < bed - 1.5f) {
        if (flow) *flow = glm::vec2(0.0f);
        return -FLT_MAX;
    }
    float still = -FLT_MAX, river = -FLT_MAX;
    glm::vec2 river_flow(0.0f), still_flow(0.0f);
    const glm::vec2 p(pos.x, pos.z);
    // Over the terrains the field says how still water moves here (lake currents). Which one it is
    // comes from the shapes: on a large map a texel of the field is many metres.
    const long fi = water_field_.index(p);
    const bool in_field = fi >= 0;
    if (in_field && water_field_.body[static_cast<size_t>(fi)] > 0) {
        const auto& b = water_field_;
        if (!b.river[static_cast<size_t>(fi)]) still_flow = b.flow[static_cast<size_t>(fi)];
    }
    int first = 0;      // the priority of the one found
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
        if (v.mask.empty() && ground && bed >= v.level) continue;      // open water: only where the ground is below it
        if (!v.mask.empty()) {   // a lake: within its shape, not just its rect
            const glm::vec2 f = (p - v.center_xz) / (v.half_size * 2.0f) + 0.5f;
            const int ix = std::clamp(static_cast<int>(f.x * v.mask_nx), 0, v.mask_nx - 1);
            const int iz = std::clamp(static_cast<int>(f.y * v.mask_nz), 0, v.mask_nz - 1);
            if (!v.mask[static_cast<size_t>(iz) * v.mask_nx + ix]) continue;
        }
        if (still > -FLT_MAX && (first > v.priority || (first == v.priority && still >= v.level))) continue;
        still = v.level;
        first = v.priority;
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
    const auto it = body_entities_.find(body_id);
    return it != body_entities_.end() ? it->second : 0;
}

bool ScenePlaybackManager::AddRuntimeBody(const std::shared_ptr<schizo::scene::Entity>& ent) {
    using namespace schizo::physics;
    if (!physics_world_ || !ent) return false;
    auto col = ent->GetComponent<schizo::scene::ColliderComponent>();
    auto t   = ent->GetTransform();
    if (!col || !t) return false;
    if (entity_bodies_.count(ent->GetId())) return true;   // already has one

    BodyDesc d;
    const bool shaped = collider_body(*col, *t, net_client_mode_, d);
    BodyId id = kInvalidBody;
    if (col->GetShape() == schizo::scene::ColliderShape::Mesh) {
        // Kept like those of the scene's own objects: a script that throws ten crates
        // reads their file once, and again when it has changed.
        const auto* mesh = std::as_const(*ent).GetMeshComponent();
        if (!mesh || mesh->mesh_path.empty()) return false;
        const bool moves = col->IsSimulated();
        if (WaitOn(ent->GetId(), mesh->mesh_path, d, mirrored_size(*t), moves)) return true;
        id = AddModelBody(ColliderMeshOf(mesh->mesh_path, !moves, moves), moves, mirrored_size(*t), d);
    } else if (shaped) {
        id = physics_world_->add_body(d);
    }
    if (id == kInvalidBody) return false;
    entity_bodies_.emplace(ent->GetId(), id);
    body_entities_.emplace(id, ent->GetId());
    if (col->IsSimulated()) dynamic_entities_.push_back(ent->GetId());
    return true;
}

void ScenePlaybackManager::RemoveBodyForEntity(uint32_t entity_id) {
    if (const auto to_come = coming_of_.find(entity_id); to_come != coming_of_.end())
        for (const uint32_t i : to_come->second) places_.here(i);      // never made, then, unless AddRuntimeBody() asks for it again
    auto it = entity_bodies_.find(entity_id);
    if (it == entity_bodies_.end()) return;
    if (physics_world_) physics_world_->remove_body(it->second);
    carried_.erase(it->second);
    body_entities_.erase(it->second);
    entity_bodies_.erase(it);
    dynamic_entities_.erase(
        std::remove(dynamic_entities_.begin(), dynamic_entities_.end(), entity_id),
        dynamic_entities_.end());
}

void ScenePlaybackManager::CarryObject(const schizo::scene::Entity& object) {
    if (!physics_world_ || !is_playing_ || &object == player_entity_.get()) return;
    if (const auto it = entity_bodies_.find(object.GetId()); it != entity_bodies_.end() && object.GetTransform()) {
        const auto* t   = object.GetTransform();
        const auto  col = object.GetComponent<schizo::scene::ColliderComponent>();
        const glm::vec3 to = t->GetWorldPosition() + (col ? col->GetOffset() : glm::vec3(0.0f));
        const bool simulated = col && col->IsSimulated();
        const auto is = physics_world_->get_state(it->second);
        const bool there = is.position == to && std::abs(glm::dot(is.rotation, t->GetWorldRotation())) > 0.9999999f;
        if (!simulated && !there)
            if (const uint32_t now = physics_world_->make_carried(it->second); now != it->second) {
                climbable_bodies_.erase(it->second);
                body_entities_.erase(it->second);
                body_entities_.emplace(now, object.GetId());
                it->second = now;
            }
        // Faster than 60 m/s is no way, but another place.
        if (!there && (simulated || glm::distance(is.position, to) > 1.0f))
            physics_world_->set_transform(it->second, to, t->GetWorldRotation());
        if (!simulated && (!there || carried_.count(it->second))) carried_[it->second] = {to, t->GetWorldRotation(), true};
    }
    for (const auto& child : object.GetChildren()) if (child) CarryObject(*child);
}

void ScenePlaybackManager::SyncRemotePlayerBodies(const std::vector<glm::vec3>& positions,
                                                  float dt) {
    using namespace schizo::physics;
    if (!physics_world_ || !is_playing_) return;
    remote_players_ = positions;      // the ground round them is wanted too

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

    HoldBodies(delta_time);
    // What was carried on goes there in this step; what was not stands still from now on.
    for (auto it = carried_.begin(); it != carried_.end();) {
        physics_world_->move_kinematic(it->first, it->second.position, it->second.rotation, delta_time);
        if (std::exchange(it->second.moved, false)) ++it; else it = carried_.erase(it);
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
        if (player_held_) return;      // it stands on nothing, and falls nowhere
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
