#pragma once

// ============================================================================
// View > Show, as lines: what is only a number in the Inspector. A short function for each
// kind, all adding to one list; debug_view.h calls them and has the list drawn.
//
// The numbers are those the game itself goes by: a collider is drawn from the body that the
// physics makes of it (collider_body.h), an agent's sight from what can_see() is asked with.
//
// No ImGui and no Vulkan in here, so that debugshapes_check runs without a window.
// ============================================================================

#include "debug_line.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace schizo::ai { class NavMesh; }
namespace schizo::ecs { struct TriggerVolume; }
namespace schizo::physics { struct BodyDesc; }
namespace schizo::scene { class Entity; class FogVolumeComponent; class LightComponent; struct NpcAgentComponent; class Scene; }

namespace schizo::editor {

/// What is shown.
struct DebugShow {
    bool colliders = false, triggers = false, lights = false, navmesh = false, senses = false, fog = false;
    bool only_selected = false;      ///< of the objects, only the selected one and what belongs to it
    bool any() const { return colliders || triggers || lights || navmesh || senses || fog; }
    bool operator==(const DebugShow&) const = default;
};
/// "colliders,fog": for the settings and for GWS_TEST_SHOW. Words it does not know count for nothing.
std::string show_to_text(const DebugShow& show);
DebugShow   show_from_text(std::string_view text);

namespace lines {

using List = std::vector<gws::renderer::gpu::DebugLine>;

constexpr uint32_t colour(uint32_t r, uint32_t g, uint32_t b, uint32_t a = 255) { return r | g << 8 | b << 16 | a << 24; }
inline constexpr uint32_t kStill    = colour(90, 220, 120);         // a collider that stays where it is
inline constexpr uint32_t kMoving   = colour(80, 190, 255);         // one the physics moves, and the player
inline constexpr uint32_t kTrigger  = colour(255, 165, 40);
inline constexpr uint32_t kNoBody   = colour(150, 150, 150, 160);   // in Play: nothing collides with it
inline constexpr uint32_t kNav      = colour(60, 140, 230, 110);
inline constexpr uint32_t kNavEdge  = colour(120, 230, 255);
inline constexpr uint32_t kCalm     = colour(110, 220, 110);        // an agent that knows of nobody,
inline constexpr uint32_t kAlert    = colour(255, 210, 60);         // one that looks for somebody,
inline constexpr uint32_t kSees     = colour(255, 70, 60);          // and one that has its target in sight
inline constexpr uint32_t kHears    = colour(190, 140, 255, 200);
inline constexpr uint32_t kFog      = colour(215, 225, 240);
inline constexpr uint32_t kFroxels  = colour(150, 175, 210, 170);

/// The columns of `half` are the half sides.
void box(List& to, const glm::vec3& centre, const glm::mat3& half, uint32_t rgba);
/// `x` and `y` are the radii: an ellipse when they differ.
void circle(List& to, const glm::vec3& centre, const glm::vec3& x, const glm::vec3& y, uint32_t rgba);
/// The columns of `radii` are its radii: three circles.
void sphere(List& to, const glm::vec3& centre, const glm::mat3& radii, uint32_t rgba);
/// The part of a sphere that lies within `half_angle` degrees of `along`: `spokes` lines from its
/// middle to the rim, the rim, and two arcs across. More than 90 degrees is fine.
void cone(List& to, const glm::vec3& tip, const glm::vec3& along, float half_angle, float range, int spokes, uint32_t rgba);
/// Box, sphere, capsule or cylinder, where the body is.
void body(List& to, const schizo::physics::BodyDesc& d, uint32_t rgba);

/// How far it reaches; nothing for the sun, which reaches everywhere.
void light(List& to, const schizo::scene::LightComponent& light);

/// The walkable triangles round `eye`, a little over the ground.
void navmesh(List& to, const schizo::ai::NavMesh& nav, const glm::vec3& eye, float radius);

enum class Aware { Calm, Alert, Sees };
/// What an agent sees and hears; `world`: its object's matrix.
void senses(List& to, const schizo::scene::NpcAgentComponent& agent, const glm::mat4& world, Aware aware);

/// A Trigger Volume component; `at`: the position that the game tests it at.
void trigger(List& to, const schizo::ecs::TriggerVolume& volume, const glm::vec3& at);

/// A fog volume: its boundary, and fainter where its fog is as thick as it gets.
void fog_volume(List& to, const schizo::scene::FogVolumeComponent& fog, const glm::mat4& world);
/// The space the volumetric fog of a camera is worked out in: its corners, and every eighth of
/// the 64 slices. `proj` as glm makes it.
void froxels(List& to, const glm::mat4& view, const glm::mat4& proj, float range);
/// Where the fog ends, as a circle at the height where it is thickest.
void fog_end(List& to, const glm::vec3& eye, float range, float height_base);

}  // namespace lines

/// Whether it is that object or below it; without one, any object is.
bool belongs_to(const schizo::scene::Entity& object, const std::optional<uint32_t>& to);

/// Where a fog volume is and how large: for the picture and for the lines.
struct FogPlace {
    glm::vec3 centre{0.0f};
    glm::mat3 axes{1.0f};
    glm::vec3 half_size{1.0f};
};
FogPlace fog_place(const schizo::scene::FogVolumeComponent& fog, const glm::mat4& world);

/// A model as its Mesh collider is drawn, in its own space.
struct ModelEdges {
    static constexpr size_t kMostTriangles = 4000;             ///< more than that, and it is a box round them
    std::vector<std::pair<glm::vec3, glm::vec3>> sides;        ///< of its triangles, each once
    glm::vec3 min{0.0f}, max{0.0f};
    size_t    triangles = 0;
};
/// `corners`: three for every triangle.
ModelEdges model_edges(const std::vector<glm::vec3>& corners);

/// The colliders near the camera, as lines that stay from one frame to the next. Only what has
/// moved is drawn anew. All of them are gone through again when the camera has moved some way;
/// in between, a part of the far ones is asked in each frame whether it has come near.
class ColliderLines {
public:
    static constexpr float  kFar       = 150.0f;       ///< metres to the nearest point of what is left out
    static constexpr float  kAgain     = 20.0f;        ///< the camera has moved that far: choose again
    static constexpr size_t kMostLines = 150000;       ///< the nearest ones first

    /// The body of an object in Play.
    struct Body {
        bool      there = false;
        glm::vec3 position{0.0f};
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
        float     height = -1.0f;                      ///< the player's capsule: it gets shorter as they crouch
        bool operator==(const Body&) const = default;
    };
    struct From {
        glm::vec3 eye{0.0f};
        bool      solid = true, triggers = true;
        std::optional<uint32_t> only;                  ///< this object and those below it, however far
        /// In Play: where the physics has it. That is not always where the object is: a body
        /// that is not simulated stays when a script moves its object. Empty: not playing.
        std::function<Body(const schizo::scene::Entity&)> body;
        /// The model of a Mesh collider, or null while there is none.
        std::function<const ModelEdges*(const std::string& path)> model;
        uint64_t  models = 0;                          ///< another number when a model has come or changed
    };

    /// True when the lines are not what they were.
    bool update(schizo::scene::Scene& scene, const From& from);
    void clear();
    const lines::List& all() const { return lines_; }
    /// Colliders near enough that found no room among kMostLines.
    size_t left_out() const { return left_out_; }

private:
    struct Placed;
    struct Near {
        const schizo::scene::Entity* who = nullptr;
        uint32_t  which = 0;                           // of the scene's colliders
        uint32_t  first = 0, count = 0;                // its lines
        uint64_t  content = 0;                         // Entity::ContentStamp
        glm::mat4 at{1.0f};
        Body      body;
    };
    bool place(const schizo::scene::Entity& e, const From& from, Placed& p) const;
    static void draw(const Placed& p, lines::List& to);
    void choose(schizo::scene::Scene& scene, const From& from);
    bool redraw_moved(schizo::scene::Scene& scene, const From& from, bool& changed);

    lines::List       lines_, one_;
    std::vector<Near> near_;
    std::vector<uint8_t> is_near_;                     // for every collider of the scene
    const schizo::scene::Scene*  scene_ = nullptr;
    const schizo::scene::Entity* player_ = nullptr;
    glm::vec3 centre_{0.0f};                           // the eye when they were chosen
    bool      solid_ = false, triggers_ = false, playing_ = false;
    std::optional<uint32_t> only_;
    uint64_t  models_ = 0, looked_ = 0;                // looked_: Transform::ChangeStampCounter() then
    size_t    turn_ = 0, to_ask_ = 0;                  // the far ones: whose turn it is, and how many are still to be asked
    size_t    left_out_ = 0;
};

}  // namespace schizo::editor
