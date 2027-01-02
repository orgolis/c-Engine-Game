#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include "ecs/gameplay_movement.h"   // the player's moves (C4)
#include "ecs/gameplay_camera_areas.h"
#include "ecs/gameplay_camera.h"     // third-person camera rig (C4)
#include "input/action_map.h"         // the player's controls, by action
#include <filesystem>
#include <functional>
#include <cfloat>
#include "physics/jolt_physics.h"   // ContentHash (the header itself is Jolt-free)
#include <cstdint>
#include <unordered_map>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include "water_shape.h"          // rivers as drawn (shared with the renderer)
#include "water_map.h"            // rivers carried on into still water
#include "dry_volume_component.h" // water stays out of hulls and caves (W6.2)
#include "scene_snapshot.h"       // Stop gives back the scene as it was
#include "play_colliders.h"       // on a large map they come while the game runs

namespace engine::character {
    class CharacterController;
}

namespace schizo::scene {
    class Entity;
    class Scene;
    struct MeshComponent;
    class TerrainComponent;
    class FoliageComponent;
}

namespace schizo::physics {
    class PhysicsWorld;   // Jolt-backed (Stage 4)
}

namespace schizo::editor {

/**
 * @class ScenePlaybackManager
 * @brief Manages scene playback with character controller integration
 *
 * Features:
 * - Play/pause/stop scene execution
 * - Player entity detection and setup
 * - Character controller attachment
 * - Uses the authored player camera without imposing a camera mode
 * - Game loop time management
 */
class ScenePlaybackManager {
public:
    ScenePlaybackManager();
    ~ScenePlaybackManager();

    /**
     * Start playing the scene
     * @param scene Scene to play
     * @return true if playback started successfully
     */
    bool StartPlayback(std::shared_ptr<schizo::scene::Scene> scene);

    /**
     * Stop playing the scene
     */
    void StopPlayback();

    /// Call before the game changes an object's colour, glow or clip, so that
    /// Stop gives back the scene's own.
    void KeepForStop(const std::shared_ptr<schizo::scene::Entity>& entity) { before_play_.keep(entity); }
    const schizo::scene::SceneSnapshot& BeforePlay() const { return before_play_; }

    /// How many model files of Mesh colliders the last Play had to read, and how many it
    /// still had from before. One read means a stall in the frame that enters Play.
    size_t ModelsRead() const { return models_read_; }
    size_t ModelsKept() const { return models_kept_; }
    /// How many objects of the scene have a collider that came to nothing when Play began: no
    /// room, no size, or a model that is missing or empty. (Solid plants without room are not in it.)
    /// While colliders are still to come (CollidersToCome) it can grow.
    size_t WithoutCollision() const { return without_; }

    // ---- Colliders that come while the game runs ----
    // A small scene has all of them when Play begins. On a large map Play begins with those
    // around the player and the camera; the others are made in the background, near first, and
    // join a few in each frame. One that is there stays. What moves -- the player, crates,
    // creatures -- is held where it stands while something is missing on the ground under it.
    // Everything is made first, as on a small scene, with the switch GWS_PLAY_ALL_AT_ONCE, and
    // in runs that must repeat exactly (GWS_FIXED_DT, GWS_TEST_REPLAY).

    /// How many pieces are still to come: models as they are placed, terrains, squares of solid plants.
    size_t CollidersToCome() const { return places_.left(); }
    /// Is every collider there within `radius` of a place, at any height? A ray into a place that
    /// is not ready goes through what is still missing there.
    bool PlaceReady(const glm::vec3& at, float radius = 1.0f) const;
    /// Waits until everything is there.
    void FinishColliders();
    /// The player is held, because the ground around them is not there yet.
    bool IsPlayerHeld() const { return player_held_; }
    /// A scene whose colliders take less work than this (in seconds of one thread, estimated from
    /// the sizes of its files) has all of them when Play begins. For a larger one: the time a
    /// frame gives the colliders that join while the game runs (at least one joins, also with 0).
    void SetSmallScene(double seconds, double join_ms = 2.0) { small_scene_ = seconds; join_ms_ = join_ms; }

    /**
     * Pause/resume playback
     */
    void SetPaused(bool paused) { is_paused_ = paused; }

    /**
     * Net client mode. Set BEFORE StartPlayback. When enabled, dynamic-collider
     * props are created as Kinematic bodies that FOLLOW their entity transforms
     * (written by the replication layer) instead of being simulated locally.
     * The player is unaffected (still a CharacterVirtual — the client owns it).
     */
    void SetNetClientMode(bool enabled) { net_client_mode_ = enabled; }
    bool IsNetClientMode() const { return net_client_mode_; }

    /**
     * Host-side ghost colliders for REMOTE players: one kinematic capsule per
     * connected player, kinematically moved to its replicated position each
     * frame so remote players push dynamic props in the authoritative
     * simulation (which then replicates back to everyone). Call every frame
     * while playing; pass the CURRENT remote positions (count may change).
     */
    /**
     * Re-express everything play mode remembers in world space after a
     * floating-origin rebase.
     *
     * A rebase moves the scene out from under a running simulation. Three
     * separate caches go stale, and each fails differently:
     *   - the Jolt bodies, which then write their pre-rebase positions back
     *     over the entities -- the dynamic half of the level snaps to the old
     *     origin while the static half moves, and the world tears in two;
     *   - the water volumes, so buoyancy and swimming trigger over dry ground;
     *   - the cached camera world position.
     * What Stop puts back is not moved: the world goes back home first.
     */
    void ApplyOriginShift(const glm::vec3& shift);

    /// How far the world has been moved in this Play. A position that is to
    /// outlast it (a saved game, where the player starts) is noted without this.
    const glm::vec3& OriginShift() const { return origin_shift_; }

    void SyncRemotePlayerBodies(const std::vector<glm::vec3>& positions, float dt);

    // ---- Script-system physics access (Stage 12) ----
    schizo::physics::PhysicsWorld* GetPhysicsWorld() { return physics_world_.get(); }
    /// The player's character in there (0xFFFFFFFF if none).
    uint32_t PlayerCharacter() const { return player_char_id_; }
    /// Jolt BodyId for an entity's rigid body (0xFFFFFFFF if none).
    uint32_t BodyForEntity(uint32_t entity_id) const;
    // An explosion's push on the dynamic bodies within `radius` of `at`: `force`
    // m/s at its centre, none at its edge -- away and a little up, or (below 0)
    // towards it. Returns how many it moved.
    int PushBodies(const glm::vec3& at, float radius, float force);
    /// Reverse lookup: which entity owns this body (0 if none).
    uint32_t EntityForBody(uint32_t body_id) const;
    /// Create a live rigid body for an entity spawned DURING play from its
    /// ColliderComponent (Box/Sphere only — the script-spawnable primitives).
    /// One whose own collider is still on its way gets it at the place it has now, when it is
    /// made: true, and BodyForEntity() has nothing yet.
    bool AddRuntimeBody(const std::shared_ptr<schizo::scene::Entity>& ent);
    /// Something other than the physics has just moved this object: its bodies, and those of what
    /// hangs on it, go there in the next step, and take along or push what is in the way. Over a
    /// longer distance they are simply there.
    void CarryObject(const schizo::scene::Entity& object);
    /// Remove an entity's body (entity being destroyed mid-play), also one that is on its way.
    void RemoveBodyForEntity(uint32_t entity_id);

    // ---- Physical water (terrain-integrated + WaterComponent volumes) ----
    /// Rect water volume gathered at play start from PHYSICAL water only.
    struct WaterVolume {
        glm::vec2 center_xz{0.0f};
        glm::vec2 half_size{0.0f};
        float     level = 0.0f;    // world-space surface height
        int       priority = 0;    // where still waters overlap: the higher one, then the higher surface
        // A river: world (x, z, level, half width) points; the water is
        // within half width of the path, at the level there.
        std::vector<glm::vec4> path;
        // The river as it shows (0.9.27): eased into the water it joins, run
        // on into it, tapered at a free end -- its level and current.
        schizo::scene::water::ShapedRiver river;
        // A lake's shape over the rect (nz rows of nx; empty: all of it).
        std::vector<uint8_t> mask;
        int mask_nx = 0, mask_nz = 0;
    };
    /// Water surface height above `pos` (XZ containment), or -FLT_MAX when
    /// not over any physical water volume.
    float WaterLevelAt(const glm::vec3& pos) const { return WaterAt(pos, nullptr); }
    /// The same, and the water's current there (world xz, m/s; zero in still
    /// water) when `flow` is given.
    float WaterAt(const glm::vec3& pos, glm::vec2* flow) const;
    /// How far the drawn waves lift still water at an xz above its level
    /// (W5.2: the renderer's surface), so things float and swim on the waves
    /// as drawn. Empty: a flat surface.
    void SetWaveOffset(std::function<float(const glm::vec2&)> f) { wave_offset_ = std::move(f); }
    /// Where the segment a -> b first goes from above physical water into it
    /// (`at` on the surface). False when it never does.
    bool WaterCrossing(const glm::vec3& a, const glm::vec3& b, glm::vec3& at) const;
    bool HasWater() const { return !water_volumes_.empty(); }

    /**
     * Update scene during playback (called each frame)
     * @param delta_time Time elapsed since last update
     */
    void Update(float delta_time);

    /**
     * Check if scene is currently playing
     */
    bool IsPlaying() const { return is_playing_; }

    /**
     * Check if scene is paused
     */
    bool IsPaused() const { return is_paused_; }

    /// The game stands still (a pause menu, Pause Game) while scripts and UI
    /// go on: no movement, physics or mouse look. Not the editor's Pause.
    void SetGamePaused(bool p) { game_paused_ = p; }
    bool IsGamePaused() const { return game_paused_; }
    /// A modal UI document is shown over a focused game view: the mouse is
    /// free for its buttons, and scripts still hear the keys (Esc to close it).
    void SetUiHasInput(bool u) { ui_has_input_ = u; }
    /// The player's controls this frame (main reads the keys once a frame),
    /// and how the mouse looks (speed multiplier, inverted up/down).
    void SetActions(const schizo::input::ActionStates* a) { actions_ = a; }
    void SetLook(float sensitivity, bool invert_y) { look_scale_ = sensitivity; look_invert_ = invert_y; }
    bool UiHasInput() const { return ui_has_input_; }

    /// The scene that plays (null: none).
    const std::shared_ptr<schizo::scene::Scene>& PlayedScene() const { return scene_; }

    /**
     * Get the player entity (if any)
     */
    schizo::scene::Entity* GetPlayerEntity() const { return player_entity_.get(); }

    /**
     * Get the character controller for the player
     */
    engine::character::CharacterController* GetPlayerController() const
    { return player_controller_.get(); }

    /**
     * Get total playback time
     */
    float GetPlaybackTime() const { return playback_time_; }

    /**
     * Get the authored camera used by playback.
     */
    schizo::scene::Entity* GetPlaybackCamera() const { return playback_camera_.get(); }
    /// The camera that Play looks through, or null when the player has none yet.
    static std::shared_ptr<schizo::scene::Entity> CameraOf(const schizo::scene::Entity& player);

    /**
     * Cursor capture is the game's intent to own input. HasInputFocus() also
     * requires the scene/game surface to be the focused window, so another
     * editor panel can never leak keyboard input into gameplay.
     */
    bool IsCursorCaptured() const { return is_cursor_captured_; }
    void SetCursorCaptured(bool captured) { is_cursor_captured_ = captured; }
    void ToggleCursorCaptured() { is_cursor_captured_ = !is_cursor_captured_; }
    bool HasInputFocus() const { return OwnsInput() && !held_; }
    /// The mouse and the keys are the game's, also while the player is held.
    bool OwnsInput() const { return is_cursor_captured_ && is_input_focused_; }
    /// A cutscene runs: the player stands still and looks at it.
    void SetHeld(bool held) { held_ = held; }
    bool IsHeld() const { return held_; }
    void SetInputFocused(bool focused) { is_input_focused_ = focused; }

    /**
     * Mouse delta from the editor host. While the cursor is captured, ImGui
     * is told to ignore the mouse, so the host (main.cpp) reads the raw
     * GLFW position delta and feeds it here for the player look code.
     */
    void OnMouseDelta(float dx, float dy) { mouse_delta_x_ += dx; mouse_delta_y_ += dy; }
    /// The right stick of a gamepad: how far to turn the view now, in radians (right, up).
    void OnStickLook(float right, float up) { stick_look_x_ += right; stick_look_y_ += up; }

    // ---- The player's moves (ecs/gameplay_movement.h) ----
    /// The settings the player moves with: the host hands in the player's
    /// Movement component each frame (defaults when it has none).
    void SetPlayerMovementSettings(const schizo::ecs::MovementSettings& s) { player_movement_.settings = s; }
    /// The player's MoveSpeed (%) and ExtraJumps bonuses this frame (passives, buffs).
    void SetMoveBonus(float speed_pct, int extra_jumps, float walk_pct = 0.0f) { walk_bonus_pct_ = walk_pct; move_bonus_pct_ = speed_pct; extra_jumps_ = extra_jumps; }
    /// An ability's movement: a dash along `dir`, a throw (a leap).
    void DashPlayer(const glm::vec3& dir, float distance, float time = 0.22f) { schizo::ecs::start_dash(player_movement_, dir, distance, time); }
    void LaunchPlayer(const glm::vec3& velocity) { schizo::ecs::launch(player_movement_, velocity); }
    // Melee (0.9.1). While a move plays its clip carries the player: `delta` (world, this
    // frame's root motion) moves it, the controls do not (until the next call says so).
    // With a melee weapon drawn the dash key is the dodge's, not the movement's.
    void SetMeleeMove(bool on, const glm::vec3& delta) { melee_move_ = on; melee_delta_ = delta; }
    void SetMeleeDrawn(bool drawn) { melee_drawn_ = drawn; }
    /// This frame, the player turns toward `dir` (world, flat) at `rate_deg` a second
    /// instead of the way it goes or looks -- a lock-on. Set each frame (it lapses).
    void SetFaceOverride(bool on, const glm::vec3& dir = glm::vec3(0.0f), float rate_deg = 720.0f) {
        face_on_ = on; face_dir_ = dir; face_rate_ = rate_deg;
    }
    /// An orbiting camera keeps `point` in view (a lock-on's target). Set each frame.
    void SetCameraLook(bool on, const glm::vec3& point = glm::vec3(0.0f)) { look_on_ = on; look_point_ = point; }
    /// The camera goes round the player (a Camera Rig with `orbit` in use).
    bool OrbitActive() const { return orbit_active_; }
    /// Where the controls push the player this frame (world, flat, up to 1; zero: not
    /// pushed) -- a dodge's way, a swing's.
    glm::vec3 GetMoveIntent() const { return move_intent_; }
    const schizo::ecs::MovementState& GetPlayerMovementState() const { return player_movement_.state; }
    const schizo::ecs::MovementSettings& GetPlayerMovementSettings() const { return player_movement_.settings; }
    /// Whether a scene entity's surface can be climbed (the host answers from
    /// its gameplay tags: surface.climbable).
    void SetClimbableQuery(std::function<bool(uint32_t entity_id)> q) { climbable_query_ = std::move(q); }
    /// The player's Camera Rig for this frame (null: the authored camera as it
    /// is), and whether the player is aiming (the rig moves in over the shoulder).
    void SetCameraRig(const schizo::ecs::CameraRig* rig, bool aiming) {
        rig_set_ = rig != nullptr;
        rig_aiming_ = aiming;
        if (!rig) return;
        const float d = camera_rig_.cur_distance, s = camera_rig_.cur_shoulder, a = camera_rig_.aim;
        camera_rig_ = *rig;
        camera_rig_.cur_distance = d; camera_rig_.cur_shoulder = s; camera_rig_.aim = a;   // keep the runtime part
    }
    /// Another camera than the player's (a Camera Area; null: the player's own again). Set each
    /// frame. `number`: which one; with another number it takes `seconds` to get there. Until
    /// then and while it lasts the controls go by this camera, and the player turns to where it
    /// goes, or to where the mouse or the right stick points.
    void SetAreaCamera(const schizo::ecs::CameraShot* shot, float seconds, uint64_t number);
    bool  AreaCamera() const { return area_number_ != 0; }
    float AreaFov() const { return area_number_ != 0 || area_blend_.running() ? area_shown_.fov : 0.0f; }   // 0: the camera's own
    /// From where and where to the player shoots, builds and looks for what to use: as the
    /// camera sees it, but under an area's camera from its own eyes the way it faces.
    struct Aim { glm::vec3 from{0.0f}, along{0.0f, 0.0f, -1.0f}; };
    Aim GetAim() const;
    /// The player's own camera on the player, whoever has the picture now (for a saved game).
    glm::quat OwnCameraRotation() const;
    /// The player sits in something that moves: there it is each frame, instead of walking, and
    /// the camera (an orbiting rig) turns along. Null: it walks again.
    struct Seat {
        glm::vec3 position{0.0f};
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
        float look = 0.0f;              // the way it goes, as the camera's yaw
        float turned = 0.0f;            // since the last frame
        bool  enters = false;           // it has just sat down
        bool  follow = false;           // the camera comes back behind it when nobody turns it
        std::vector<uint32_t> own;      // its bodies: the camera looks through them
    };
    void SetSeat(const Seat* seat) { seated_ = seat != nullptr; if (seat) seat_ = *seat; else seat_.own.clear(); }
    /// Put the player somewhere (a loaded save, a checkpoint): the transform,
    /// the physics capsule, and optionally the camera's look up/down. The
    /// player stops moving.
    void TeleportPlayer(const glm::vec3& position, const glm::quat& rotation, const glm::quat* camera_local = nullptr);
    /// Get Play's colliders ready while editing, so entering Play only places
    /// them. What there is to prepare in `scene`, as a number: it changes when a
    /// terrain or a mesh collider does (cheap: versions and paths, no contents).
    static uint64_t PhysicsPrepareSignature(const schizo::scene::Scene& scene);
    /// Copies what the colliders are made of (this thread) and returns the work,
    /// for a background thread; it takes some more of its own (background_for.h).
    /// Call MergePreparedColliders() on this thread once it is done. It ends early
    /// when `cancelled` says so, after StopPreparing() and when Play starts: with the
    /// models that are in hand, and those that are ready by then are good.
    using PrepareWork = std::function<void(const std::function<bool()>& cancelled)>;
    PrepareWork PreparePhysics(const std::shared_ptr<schizo::scene::Scene>& scene);
    void StopPreparing() { if (prepared_) prepared_->stop = true; }
    void MergePreparedColliders();
    /// Test hook: input for the player instead of the keyboard (GWS_TEST_MOVES).
    void SetScriptedMoveInput(const schizo::ecs::MoveInput* in) {
        scripted_input_set_ = in != nullptr;
        if (in) scripted_input_ = *in;
    }

private:
    size_t models_read_ = 0, models_kept_ = 0, without_ = 0;   // the last BuildPhysicsWorld()

    std::shared_ptr<schizo::scene::Scene> scene_;
    std::shared_ptr<schizo::scene::Entity> player_entity_;
    std::shared_ptr<schizo::scene::Entity> playback_camera_;  // authored camera used by Play
    std::shared_ptr<engine::character::CharacterController> player_controller_;

    bool is_playing_ = false;
    bool is_paused_ = false;
    bool game_paused_ = false;
    bool ui_has_input_ = false;
    const schizo::input::ActionStates* actions_ = nullptr;
    float look_scale_ = 1.0f;
    bool  look_invert_ = false;
    bool is_cursor_captured_ = false;  // True while the host should hide+lock the OS cursor
    bool is_input_focused_ = false;    // True only while the scene/game surface owns input
    bool net_client_mode_ = false;     // Props follow net-set transforms, no local sim
    float playback_time_ = 0.0f;

    // Mouse delta accumulated by the host between Update() calls (raw GLFW)
    float mouse_delta_x_ = 0.0f;
    float mouse_delta_y_ = 0.0f;
    float stick_look_x_ = 0.0f, stick_look_y_ = 0.0f;

    // External ground check fed into the CharacterController, since the
    // controller's GroundDetector raycast is a stub. Hard-coded floor for now.
    static constexpr float GROUND_LEVEL = 0.0f;
    bool is_on_ground_ = false;

    // The scene as it was before Play. StopPlayback puts it back.
    schizo::scene::SceneSnapshot before_play_;
    glm::vec3 origin_shift_{0.0f};

    // Stage-4 physics: a Jolt PhysicsWorld is rebuilt fresh on every
    // StartPlayback from the scene's ColliderComponents. `entity_bodies_` maps
    // entity id -> Jolt BodyId; `dynamic_entities_` is the subset whose
    // simulated transform is written back each step. The player is a Jolt
    // CharacterVirtual (`player_char_id_`), not a rigid body.
    std::unique_ptr<schizo::physics::PhysicsWorld> physics_world_;
    bool      melee_move_ = false, melee_drawn_ = false;   // SetMeleeMove / SetMeleeDrawn
    glm::vec3 melee_delta_{0.0f};
    bool      face_on_ = false, look_on_ = false;           // SetFaceOverride / SetCameraLook
    glm::vec3 face_dir_{0.0f}, look_point_{0.0f}, move_intent_{0.0f};
    float     face_rate_ = 720.0f;
    bool      orbit_active_ = false;                        // an orbiting rig: the camera's own yaw and pitch
    float     orbit_yaw_ = 0.0f, orbit_pitch_ = 0.0f;
    bool      seated_ = false;                              // SetSeat
    Seat      seat_;
    float     look_rests_ = 0.0f;                           // s since somebody turned the camera
    void      Sit(float delta_time);
    // SetAreaCamera. The camera object stands where the area wants it; its own place on the player
    // is kept meanwhile, and given back before anything else turns it.
    bool      held_ = false;
    uint64_t  area_number_ = 0;
    schizo::ecs::CameraShot  area_shot_, area_shown_;
    schizo::ecs::CameraBlend area_blend_;
    bool      area_new_ = false, area_has_camera_ = false, area_keys_held_ = false;
    float     area_seconds_ = 0.0f, area_yaw_ = 0.0f;       // the way "forward" goes
    glm::vec2 area_aim_{0.0f};                              // where the mouse points: right, up
    glm::vec3 own_cam_position_{0.0f};
    glm::quat own_cam_rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    glm::quat area_shown_rotation_{1.0f, 0.0f, 0.0f, 0.0f}; // the picture's in the last frame, whoever's camera it was
    void      GiveCameraBack();
    void      PlaceAreaCamera();
    glm::vec3 fp_cam_local_{0.0f};                          // the camera's place on the player as authored
    bool      fp_cam_known_ = false, rig_was_third_ = false;
    std::unordered_map<uint32_t, uint32_t> entity_bodies_;   // entity id -> BodyId
    std::unordered_map<uint32_t, uint32_t> body_entities_;   // BodyId -> entity id: every body, an entity's second one too (a terrain's hole patch)
    // What a model file collides as, kept from one Play to the next (the renderer keeps
    // no CPU copy of what it loads) and read again only when the file changes.
    struct ColliderMesh {
        std::filesystem::file_time_type stamp{};
        schizo::physics::PhysicsWorld::ModelShapeRef still;   // for what stays where it is: one shape, placed in any size
        std::shared_ptr<const std::vector<glm::vec3>> points; // for what moves: its hull is another one in each size
        bool has(bool for_still, bool for_moving) const { return (!for_still || still) && (!for_moving || points); }
        /// `later`: gets what is to be written to the disk.
        static ColliderMesh read(const std::string& path, bool for_still, bool for_moving, LaterWrites& later, const std::function<bool()>& stopped = {});
    };
    std::unordered_map<std::string, ColliderMesh> collider_meshes_;
    /// The one for this file, read now when it is not here or the file has changed.
    const ColliderMesh& ColliderMeshOf(const std::string& path, bool for_still, bool for_moving);
    uint32_t AddModelBody(const ColliderMesh& model, bool moves, const glm::vec3& scale, const schizo::physics::BodyDesc& desc);
    // The box of a model file, from its first lines (collider_box). Without one its collider is
    // made before Play begins: nobody can say what is near it.
    struct FileBox {
        std::filesystem::file_time_type stamp{};
        bool      known = false;
        glm::vec3 lo{0.0f}, hi{0.0f};
        static FileBox read(const std::string& path);
    };
    std::unordered_map<std::string, FileBox> file_boxes_;
    // The shape of a terrain, for as long as it is this ground.
    struct GroundShape {
        std::weak_ptr<schizo::scene::TerrainComponent> of;
        uint64_t version = 0;
        int      res = 0;
        float    size = 0.0f, height_scale = 0.0f;
        schizo::physics::PhysicsWorld::ModelShapeRef shape;
        static GroundShape of_now(const std::shared_ptr<schizo::scene::TerrainComponent>& terrain);
        bool same(const GroundShape& o) const {
            return !of.owner_before(o.of) && !o.of.owner_before(of) && version == o.version && res == o.res && size == o.size && height_scale == o.height_scale;
        }
    };
    std::vector<GroundShape> ground_shapes_;
    schizo::physics::PhysicsWorld::ModelShapeRef KeptGround(const GroundShape& now) const;
    void KeepGround(const GroundShape& made);
    void KeepMesh(const std::string& path, ColliderMesh mesh);
    struct PreparedMeshes {
        std::atomic<bool> stop{false};
        std::mutex        m;        // for what is below
        std::vector<std::pair<std::string, ColliderMesh>> meshes;
        std::vector<std::pair<std::string, FileBox>>      boxes;
        std::vector<GroundShape>                          grounds;
    };

    // What Play has begun without. A shape is one piece of background work, and as many
    // colliders may wait for it as there are objects with that model.
    struct ShapeWork {
        std::string path;                     // of a model, or empty: a terrain
        bool        still = false;
        std::vector<glm::vec3> moving;        // the sizes of those that move: a hull for each
        std::shared_ptr<schizo::scene::TerrainComponent> terrain;
        std::vector<uint32_t> waiting;        // places in coming_
        bool        given_out = false, taken = false;
        // The background's from here on, until it is done.
        ColliderMesh mesh;
        std::vector<schizo::physics::PhysicsWorld::ModelShapeRef> hulls;      // as `moving`
        GroundShape  ground;
        std::vector<float>   heights;
        std::vector<uint8_t> holes;
    };
    struct ComingCollider {
        uint32_t entity = 0;
        int      work = -1;                   // in shape_works_; -1: a square of plants
        schizo::physics::BodyDesc desc;       // where it stood when Play began
        glm::vec3 size{1.0f};
        bool      moves = false;
        std::shared_ptr<schizo::scene::TerrainComponent> terrain;
        std::shared_ptr<schizo::scene::FoliageComponent> plants;
        glm::vec2 from{0.0f}, to{0.0f};       // the square, on the terrain
    };
    std::vector<ComingCollider>             coming_;          // the same places as in places_
    std::vector<std::shared_ptr<ShapeWork>> shape_works_;
    PlacesToCome                            places_;          // as the world was when Play began (origin_shift_)
    std::unordered_map<uint32_t, std::vector<uint32_t>> coming_of_;   // entity id -> places in coming_
    NearestFirst                            can_place_;       // their shape is there
    std::unique_ptr<OrderedWork>            shapes_to_make_;
    std::vector<std::unique_ptr<OrderedWork>> old_work_;      // of Plays that are over, until it ends
    std::shared_ptr<LaterWrites>            to_disk_ = std::make_shared<LaterWrites>();
    std::vector<glm::vec3>                  remote_players_;
    std::vector<glm::vec2>                  sorted_for_;      // where everybody was when can_place_ was put in order
    std::chrono::steady_clock::time_point   play_began_;
    double                                  small_scene_ = 4.0, join_ms_ = 2.0;
    size_t                                  grounds_out_ = 0; // given out and not back yet
    bool                                    player_held_ = false;
    bool                                    bodies_held_ = false;     // at least one

    std::vector<glm::vec2> FocusPoints() const;      // on the ground as it was when Play began
    float  AwayFrom(const std::vector<glm::vec2>& focus, uint32_t coming) const;
    void   BeginComing();
    bool   WaitOn(uint32_t entity, const std::string& model, const schizo::physics::BodyDesc& at, const glm::vec3& size, bool moves);
    void   LeaveWork();                              // without waiting for what is in hand
    void   JoinColliders(double most_ms);            // most_ms below 0: all there is
    bool   GiveOut(uint32_t work);
    void   TakeShape(uint32_t work);
    void   PlaceOne(uint32_t coming);
    void   EndComing();
    void   HoldBodies(float delta_time);
    bool   HoldPlayer(float delta_time);
    std::shared_ptr<PreparedMeshes>        prepared_;             // parsed in the background, not merged yet
    schizo::physics::ContentHash           water_field_hash_;     // what water_field_kept_ was built from
    schizo::scene::water::WaterField       water_field_kept_;     // from one Play to the next
    // Out of the world (under a terrain's edge, off a map's side): below this
    // nothing can catch the player, who goes back to where they last stood.
    float                                  world_floor_ = -FLT_MAX;
    glm::vec3                              last_ground_{0.0f};
    void ReturnPlayerToWorld();
    struct Carried { glm::vec3 position{0.0f}; glm::quat rotation{1, 0, 0, 0}; bool moved = false; };
    std::unordered_map<uint32_t, Carried>  carried_;         // BodyId -> where it goes in the next step (CarryObject)
    std::vector<uint32_t>                  dynamic_entities_; // entity ids w/ dynamic body
    std::vector<uint32_t>                  remote_player_bodies_; // ghost kinematic capsules (BodyIds)
    std::vector<WaterVolume>               water_volumes_;        // physical water (play-time)
    schizo::scene::water::WaterMap         water_map_;            // where rivers run into still water
    schizo::scene::water::WaterField       water_field_;          // all the still water over the terrains (0.9.28)
    std::function<bool(float, float, float&)> water_bed_;        // the terrains' height at world x, z; false off them
    std::vector<schizo::scene::water::DryShape> dry_shapes_;      // dry volumes, where they are this frame (W6.2)
    std::function<float(const glm::vec2&)> wave_offset_;          // the drawn waves (W5.2)
    void UpdateDryShapes();
    uint32_t                               player_char_id_ = 0xFFFFFFFFu;
    float                                  player_radius_ = 0.3f;
    float                                  player_standing_cyl_ = 1.2f;   // cylinder height standing
    glm::vec3                              player_collider_offset_{0.0f};
    schizo::ecs::Movement                  player_movement_;
    float                                  move_bonus_pct_ = 0.0f, walk_bonus_pct_ = 0.0f;
    int                                    extra_jumps_ = 0;
    std::function<bool(uint32_t)>          climbable_query_;
    std::unordered_map<uint32_t, bool>     climbable_bodies_;   // body -> climbable (memo, per play)
    bool                                   scripted_input_set_ = false;
    schizo::ecs::MoveInput                 scripted_input_;
    schizo::ecs::CameraRig                 camera_rig_;
    bool                                   rig_set_ = false;
    bool                                   rig_aiming_ = false;
    float                                  last_dt_ = 0.016f;

    // Cached world position of the playback camera (profiling/rebase use).
    glm::vec3 camera_position_ = glm::vec3(0.0f);

    // Helper methods
    bool FindAndSetupPlayer();
    bool AttachCharacterController();
    void SetupPlaybackCamera();
    void UpdateCamera();
    void UpdateMouseLook();
    void DriveCharacterController(float delta_time);
    void DriveMovement(float delta_time);
    void BuildPhysicsWorld();
    void TearDownPhysicsWorld();
    void StepPhysics(float delta_time);
};

} // namespace schizo::editor
