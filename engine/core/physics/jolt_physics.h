#pragma once

// ====================
// PhysicsWorld — thin engine interface over Jolt  (Master Plan Stage 4)
// ====================
//
// Wraps Jolt Physics behind an engine-native API so gameplay/ECS never bind to
// Jolt types (the plan's "wrap in schizo::physics::PhysicsWorld behind a thin
// engine interface"). Jolt headers live ONLY in jolt_physics.cpp (pimpl). Step
// the world at a FIXED timestep inside the deterministic sim (Jolt is
// deterministic given identical inputs/order — built with
// CROSS_PLATFORM_DETERMINISTIC).

#include <utility>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "assets/kept_files.h"   // ContentHash

#include <cstdint>
#include <memory>
#include <functional>
#include <vector>

namespace schizo::physics {

enum class ShapeType : uint32_t { Box = 0, Sphere = 1, Capsule = 2, Cylinder = 3 };
enum class MotionType : uint32_t { Static = 0, Dynamic = 1, Kinematic = 2 };

using BodyId = uint32_t;
inline constexpr BodyId kInvalidBody = 0xFFFFFFFFu;

struct BodyDesc {
    ShapeType  shape        = ShapeType::Box;
    glm::vec3  half_extents{0.5f, 0.5f, 0.5f};  // box
    float      radius       = 0.5f;             // sphere / capsule
    float      height       = 1.0f;             // capsule cylinder height
    glm::vec3  position{0.0f, 0.0f, 0.0f};
    glm::quat  rotation{1.0f, 0.0f, 0.0f, 0.0f};
    MotionType motion       = MotionType::Dynamic;
    float      mass         = 1.0f;
    float      friction     = 0.5f;
    float      restitution  = 0.2f;
    bool       sensor       = false;            // a trigger: everything goes through it, rays too
};

struct BodyState {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 linear_velocity{0.0f};
};

// Closest-hit ray query result (used for audio occlusion, line-of-sight, etc.).
struct RayHit {
    bool      hit      = false;
    float     distance = 0.0f;          // along the ray, in world units
    glm::vec3 position{0.0f};           // world-space hit point
    glm::vec3 normal{0.0f, 1.0f, 0.0f}; // surface normal at the hit point
    BodyId    body     = kInvalidBody;
};

// Kinematic capsule character controller (Jolt CharacterVirtual): collide-and-
// slide against the world with slope + stair handling. Drives the Stage-10
// movement state machine.
// A ragdoll: rigid capsules joined by limited joints, in the world as its
// character's bones are when it goes limp. Its parts collide with the static
// world and other ragdolls -- never a character (not its own capsule) or a crate.
struct RagdollPart {
    int       parent = -1;                  // an earlier part, -1: the root part
    glm::vec3 joint{0.0f};                  // world: the part's pivot (its bone's joint)
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};   // world: the part's turn (its bone's)
    glm::vec3 tip{0.0f, 0.3f, 0.0f};        // world: the far end of its capsule
    float     radius = 0.08f;
    float     mass   = 5.0f;
    // The joint to its parent: a hinge (a knee, an elbow) or a cone.
    bool      hinge = false;
    glm::vec3 hinge_axis{1.0f, 0.0f, 0.0f}; // world; a turn about it by + bends the joint further
    float     hinge_min = 0.0f, hinge_max = 0.0f;   // radians, from the pose it starts in
    float     cone = 0.5f, twist = 0.3f;    // radians: the swing cone's half angle, the twist either way
};
using RagdollId = uint32_t;   // 0: none

using CharacterId = uint32_t;

struct CharacterDesc {
    float     radius        = 0.3f;   // capsule radius
    float     height        = 1.2f;   // capsule cylinder height (total = height + 2*radius)
    glm::vec3 position{0.0f, 1.0f, 0.0f};
    float     max_slope_deg = 50.0f;  // steeper than this = not walkable (slides)
};

// Two things met, or parted (watch_contacts).
struct Contact {
    BodyId      a = kInvalidBody;            // when a character touched it: the body
    BodyId      b = kInvalidBody;            // when a character touched `a`: none
    CharacterId character = 0xFFFFFFFFu;     // the character that touched `a`
    bool        begin = true;
    glm::vec3   point{0.0f};                 // where they met
    glm::vec3   normal{0.0f, 1.0f, 0.0f};    // from `a` towards the other one
    float       speed = 0.0f;                // m/s at which they came together (0 for an end)
};

// A hash of what a shape (or a water field) is built from: 128 bits over the
// bytes themselves, so what is kept by it can never be out of date.
using ContentHash = gws::assets::ContentHash;

// ---- joints --------------------------------------------------------------------

using JointId = uint32_t;
inline constexpr JointId kNoJoint = 0;

/// What holds two bodies together. All of it is in world space, as they stand when it is made
/// (or as `a` stood when they were joined: a door of a saved game is half open already).
struct JointDesc {
    enum Kind : uint32_t { Fixed = 0, Hinge = 1, Slider = 2, Spring = 3, Ball = 4 };
    uint32_t  kind = Hinge;
    BodyId    a = kInvalidBody;             // one that moves
    BodyId    b = kInvalidBody;             // what it hangs on; none: the world itself
    glm::vec3 point{0.0f};                  // where they are joined; spring: its end at `a`
    glm::vec3 far_end{0.0f};                // spring: its other end
    glm::vec3 axis{0.0f, 1.0f, 0.0f};       // hinge: turns about it. slider: goes along it
    bool      limited = false;
    float     least = 0.0f, most = 0.0f;    // hinge: radians. slider: metres. From how it stands now; least <= 0 <= most
    float     motor_speed = 0.0f;           // radians or metres a second
    float     motor_force = 0.0f;           // newton metres or newton at the most; 0: no motor
    float     brake = 0.0f;                 // the same, to stop it where nothing drives it: the friction in it
    float     length = -1.0f;               // spring: metres at rest; negative: as far as the ends are apart now
    float     swings = 2.0f;                // spring: how stiff, in swings a second; 0: a rod
    float     damping = 0.3f;               // spring: 0 swings on for ever, 1 not at all
    float     holds = 0.0f;                 // newton it bears before it breaks; 0: everything
    bool      collide = false;              // the two touch each other as well
    bool      begun = false;                // `a` stood at `began_at`, turned `began_turn`, when they were joined
    glm::vec3 began_at{0.0f};
    glm::quat began_turn{1.0f, 0.0f, 0.0f, 0.0f};
};
struct JointState {
    float at = 0.0f;                        // radians or metres from where it began; spring: how long it is
    float force = 0.0f;                     // newton in the last step
};

class PhysicsWorld {
public:
    PhysicsWorld();
    ~PhysicsWorld();
    PhysicsWorld(const PhysicsWorld&)            = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    // Bring up the Jolt world (process-global Jolt state is initialised once,
    // lazily, across all PhysicsWorld instances). It has room for `max_bodies` at
    // once: a body more than that is refused, and nothing collides with it.
    bool init(glm::vec3 gravity = glm::vec3(0.0f, -9.81f, 0.0f), uint32_t max_bodies = 65536);
    // How many bodies found no room so far (the log said so once).
    size_t refused() const;

    // Create + add a body; returns its id (kInvalidBody on failure).
    BodyId add_body(const BodyDesc& desc);
    // Add a STATIC triangle-mesh body (e.g. terrain / level geometry collider).
    // `triangles` is a soup: every 3 consecutive verts form one triangle.
    // `desc.shape` and `desc.motion` are ignored.
    BodyId add_mesh_body(const std::vector<glm::vec3>& triangles, const BodyDesc& desc);
    // The shape of a model that stays where it is, made once and placed as often as
    // wanted, in any size (a mirrored one too): a city of eight thousand houses has a
    // hundred models. Null when nothing in it is solid. From any thread. A large one is
    // also kept on disk, where there is a folder for it (shape_cache.h).
    struct ModelShape;
    using ModelShapeRef = std::shared_ptr<const ModelShape>;
    // `to_disk`: given, the shape is not written to the disk in here, which takes as long as
    // making it: the work comes back in it (empty: nothing to write), for any thread, any time.
    // `key`: what the shape is known by, for kept_model_shape().
    static ModelShapeRef make_model_shape(const std::vector<glm::vec3>& triangles, std::function<void()>* to_disk = nullptr,
                                          ContentHash* key = nullptr);
    // The one make_model_shape() made before, in this start or an earlier one, without its
    // triangles. Null when it is neither in memory nor on the disk.
    static ModelShapeRef kept_model_shape(const ContentHash& key);
    // One of fewer corners than this is not kept on the disk: it is made in the ten milliseconds
    // that a virus scanner may take to let a file be opened that it has not seen before.
    static constexpr size_t kWorthAFile = 3 * 4000;
    BodyId add_model_body(const ModelShapeRef& model, const glm::vec3& scale, const BodyDesc& desc);
    // Add a body whose shape is the CONVEX HULL of `points` — the standard way
    // to give a DYNAMIC object a custom mesh shape (Jolt triangle meshes can
    // only be static). `desc.shape` is ignored; motion/mass/friction/etc. apply.
    BodyId add_convex_body(const std::vector<glm::vec3>& points, const BodyDesc& desc);
    // The same in two steps: the hull from any thread, and the body that only takes it.
    static ModelShapeRef make_hull_shape(const std::vector<glm::vec3>& points);
    BodyId add_hull_body(const ModelShapeRef& hull, const BodyDesc& desc);

    // A terrain grid: res x res cells of `cell` metres, (res+1)^2 vertex
    // heights (raw, times height_scale), and carved cells (holes).
    struct TerrainGrid {
        int   res = 0;
        float cell = 1.0f;
        float height_scale = 1.0f;
        std::function<float(int ix, int iz)> height;   // vertex height
        std::function<bool(int x, int z)>    hole;     // carved cell; empty: none
        float max_error = 0.005f;                      // metres, after compression
        // The same as arrays, row by row ((res+1)^2 heights, res^2 cells; no
        // holes: null). Given, they are read instead of the functions, and the
        // finished shape is kept for the next world with the same ground.
        const float*   heights = nullptr;
        const uint8_t* holes   = nullptr;
    };
    // Build a shape before it is wanted, on any thread: the finished shapes of
    // terrains, triangle meshes and hulls are kept (by what they are made of),
    // so the add_* call with the same data only places it.
    static void prepare_terrain(const TerrainGrid& grid);
    // The same, handed out: whoever has it places it without a look at the heights
    // (add_terrain_body), and it stays, however many other shapes are made meanwhile.
    static ModelShapeRef make_terrain_shape(const TerrainGrid& grid);
    static void prepare_convex(const std::vector<glm::vec3>& points);
    // Drops the ones kept in memory, as a new start of the program does.
    static void forget_shapes();
    // Once after many bodies were added: the tree that rays and contacts find them
    // by is built for all of them. Without it the first steps and rays go through
    // them one after another.
    void   optimize();
    // The lowest point of any body now in the world (0 without bodies).
    float  lowest_point() const;
    // A STATIC terrain collider centred on `center` (vertex (0,0) at
    // center + (-res*cell/2, 0, -res*cell/2)), the same surface as the triangle
    // soup (x,z),(x,z+1),(x+1,z) / (x+1,z),(x,z+1),(x+1,z+1) per cell -- but a
    // Jolt height field: built in milliseconds where the triangle mesh of a
    // large terrain took seconds. Jolt splits a quad along the other diagonal,
    // so the field is turned 90 degrees about Y to put its diagonal on ours.
    // Its holes are per sample: a carved cell takes the triangles round its
    // corners with it, and a small triangle mesh gives back the ones that are
    // not carved, overlapping the field by a ring of cells so no edge between
    // the two is a seam (`patch`, kInvalidBody when there are no holes).
    BodyId add_terrain_body(const TerrainGrid& grid, const glm::vec3& center, BodyId* patch = nullptr);
    // Of the grid only `res` and `cell` are read here.
    BodyId add_terrain_body(const ModelShapeRef& ground, const TerrainGrid& grid, const glm::vec3& center, BodyId* patch = nullptr);
    // What was at rest on it wakes up, and falls.
    void   remove_body(BodyId id);

    // Many bodies while the world runs, between two steps: those that stay where they are and
    // are added from here on come in together at the end, as one well-made part of the tree that
    // rays and contacts find them by. Until then nothing meets them.
    void   begin_adding();
    void   finish_adding();

    // A moving body that has to wait, because the ground under it is not made yet: it stands
    // still where it is, solid, without weight. A velocity or a push it is given meanwhile
    // is kept, and it goes on with that when it is let go.
    void   hold(BodyId id);
    void   let_go(BodyId id);
    bool   held(BodyId id) const;
    // Whether the physics moves it: a crate, never a wall nor a door.
    bool   is_dynamic(BodyId id) const;
    // The box round a body where it is now. False when there is no such body.
    bool   body_box(BodyId id, glm::vec3& lo, glm::vec3& hi) const;

    // Advance the simulation by `dt`. Call at a fixed timestep for determinism.
    void   step(float dt, int collision_steps = 1);

    BodyState get_state(BodyId id) const;

    // Cast a ray from `origin` along `direction` (need not be unit-length) up to
    // `max_distance`, returning the closest hit (never a sensor). Used by audio occlusion to test
    // line-of-sight between the listener and a source.
    RayHit    raycast(const glm::vec3& origin, const glm::vec3& direction, float max_distance,
                      const std::vector<BodyId>& ignore = {}) const;
    // The same against static bodies only (terrain, buildings): the ground under
    // a character's feet, never a character, a crate or the character itself.
    // Safe from several threads at once while the world is not being stepped.
    RayHit    raycast_static(const glm::vec3& origin, const glm::vec3& direction, float max_distance) const;

    // Whether anything solid is in this box (never a sensor, nor a character).
    bool      overlaps_box(const glm::vec3& middle, const glm::vec3& half, const glm::quat& turn) const;

    void      set_transform(BodyId id, const glm::vec3& pos, const glm::quat& rot);
    // Kinematic move: sets the body's velocities so it reaches the target pose
    // over `dt`, pushing any dynamic bodies it contacts on the way (unlike
    // set_transform, which teleports through them). Intended for kinematic
    // bodies driven from external state (e.g. net-replicated players).
    void      move_kinematic(BodyId id, const glm::vec3& pos, const glm::quat& rot, float dt);
    // A static body becomes one that move_kinematic() can move: a door, a lift. For rays and
    // feet it stays part of the level (raycast_static). It gets another id, which is returned;
    // any other body is returned as it is.
    BodyId    make_carried(BodyId id);
    // Whether it is one of those, or any other kinematic body.
    bool      is_carried(BodyId id) const;
    void      set_linear_velocity(BodyId id, const glm::vec3& v);
    glm::vec3 get_linear_velocity(BodyId id) const;
    // Instantaneous impulse at the body's center of mass (dynamic bodies).
    void      add_impulse(BodyId id, const glm::vec3& impulse);

    // --- What touches what ---
    // Bodies that ask are told of each thing they meet and part from: one begin and one
    // end for a pair, whatever parts of them touch, and nothing when one falls asleep on
    // the other. Those that don't ask cost nothing.
    void      watch_contacts(BodyId id, bool on = true);
    bool      watches_contacts(BodyId id) const;
    // What happened since the last call, in an order that is the same in every run.
    std::vector<Contact> take_contacts();

    // ---- joints (JointDesc). One goes with either of its bodies, and when it is pulled too hard.
    JointId    add_joint(const JointDesc& desc);              // kNoJoint: no such bodies
    void       remove_joint(JointId id);
    bool       has_joint(JointId id) const;
    JointState joint_state(JointId id) const;
    void       drive_joint(JointId id, float speed, float force);     // a hinge's or a slider's motor; force 0: none
    std::vector<std::pair<JointId, float>> take_broken_joints();      // since the last call, and how hard it was pulled

    // --- Ragdolls ---
    // Parts parents first. `velocity` is every part's to start with. 0 on failure.
    RagdollId add_ragdoll(const std::vector<RagdollPart>& parts, const glm::vec3& velocity);
    // A push on one part (kg m/s, world).
    void      ragdoll_impulse(RagdollId id, int part, const glm::vec3& impulse);
    // Where each part is now (its pivot and turn, world), in part order.
    bool      ragdoll_pose(RagdollId id, std::vector<glm::vec3>& positions, std::vector<glm::quat>& rotations) const;
    // Whether it has come to rest (every part asleep).
    bool      ragdoll_asleep(RagdollId id) const;
    void      remove_ragdoll(RagdollId id);
    size_t    ragdoll_count() const;
    // Different for every world made in this process: a ragdoll id is only good in
    // the world it was made in (a new Play makes a new world).
    uint64_t  instance_serial() const;

    // --- Character controller (collide-and-slide) ---
    CharacterId add_character(const CharacterDesc& desc);
    // Advance the character with the caller's FULL desired velocity (the caller
    // owns gravity + jump in velocity.y; this only does collide-and-slide +
    // stair-step). What it stands on carries it along when that is kinematic: a lift,
    // a platform. Call at the fixed timestep.
    void        update_character(CharacterId id, const glm::vec3& velocity, float dt);
    void        set_character_position(CharacterId id, const glm::vec3& pos);
    glm::vec3   character_position(CharacterId id) const;
    bool        character_on_ground(CharacterId id) const;
    // The normal of the ground the character stands on (up when airborne).
    glm::vec3   character_ground_normal(CharacterId id) const;
    // Change the capsule's cylinder height, keeping the feet where they are
    // (crouching). Growing fails -- and nothing changes -- when the taller
    // capsule would not fit (a low ceiling): returns whether it changed.
    bool        set_character_height(CharacterId id, float cylinder_height);
    float       character_height(CharacterId id) const;   // cylinder height now

    /// Move every body and character by `d`, for a floating-origin rebase.
    ///
    /// The rebase moves the scene; the simulation does not follow, and the
    /// write-back then teleports every dynamic entity to its pre-rebase
    /// position -- the dynamic half of the world snaps back to the old origin
    /// while the static half moves, which looks like the level tearing in two.
    ///
    /// Velocities are deliberately untouched: a rigid translation of the whole
    /// world preserves them, and relative positions are unchanged, so no new
    /// contacts appear. Bodies are moved WITHOUT activation for the same
    /// reason -- waking every sleeping body on a rebase would cost more than
    /// the rebase saves and would perturb a simulation that has not changed.
    void translate_world(const glm::vec3& d);

    size_t body_count() const;

private:
    RayHit raycast_filtered(const glm::vec3& origin, const glm::vec3& direction, float max_distance, bool static_only,
                            const std::vector<BodyId>& ignore = {}) const;

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace schizo::physics
