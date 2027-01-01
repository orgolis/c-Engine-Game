#pragma once

// ============================================================================
// Building while playing: the player picks what to build (ui/build.ui, on its key), sees it
// where it would stand, turns it, places it, and can take it down again.
// ============================================================================
//
// What there is to build are the .building files (ecs/gameplay_building.h). What stands
// then is the building's prefab, placed like any other (ability_objects.h): it is saved with
// the game, and guests get it.

#include "ecs/gameplay_events.h"
#include "ecs/gameplay_items.h"
#include "ecs/world.h"
#include "play_goods.h"
#include "ui/ui_document.h"

#include <glm/glm.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace schizo::scene { class Scene; class Entity; class Transform; }
namespace schizo::editor {

class EcsSceneBridge;
class ScenePlaybackManager;
class PlayUi;

/// The game that is played.
struct PlayedGame {
    const std::shared_ptr<scene::Scene>& scene;
    EcsSceneBridge&                      bridge;
    ScenePlaybackManager&                play;
    /// Lays an item on the ground: what does not fit into the bag any more.
    std::function<void(const glm::vec3&, const ecs::ItemInstance&)> lay_down;
};

/// The room a prefab needs, from its colliders: a box around its first object, not turned.
struct RoomBox { glm::vec3 low{-0.5f, 0.0f, -0.5f}, high{0.5f, 1.0f, 0.5f}; };
RoomBox room_of(const std::string& prefab);
RoomBox room_of_objects(const std::vector<std::shared_ptr<scene::Entity>>& parts, const scene::Transform& root);
/// Whether nothing stands there. `at`: the place of its first object.
bool has_room(const PlayedGame& g, const RoomBox& room, const glm::vec3& at, float yaw);

/// Builds it: paid for from the builder's bag, within its reach, where there is room. Null, and
/// `why`, when it can't be. (A guest builds nothing; the host does it for them.)
std::shared_ptr<scene::Entity> build_at(const PlayedGame& g, ecs::Entity builder, const std::string& id, const glm::vec3& at,
                                        float yaw, std::string* why = nullptr);
/// Takes down what was built. False: this was not.
bool take_down(const PlayedGame& g, ecs::Entity builder, const std::shared_ptr<scene::Entity>& building);

/// What a guest asks the host for, as text: "smelter 3 0 -4 90"; and the host doing it.
bool build_as_asked(const PlayedGame& g, ecs::Entity builder, const std::string& what, const std::string& asked);

class BuildMode {
public:
    struct Input { bool open = false, place = false, turn = false, remove = false, cancel = false; };

    /// A Play frame. `eye`, `ahead`: the camera. `ask`: the host does it, for a guest.
    void frame(const PlayedGame& g, PlayUi& ui, const std::string& project, const glm::vec3& eye, const glm::vec3& ahead,
               const Input& in, const GoodsDo& ask);
    /// Something is in hand: the weapons rest.
    bool active() const { return !id_.empty(); }
    void choose(const std::string& id) { chosen_ = id; }
    /// build.name, build.about, build.why, build.keys. False: about something else.
    bool value(const std::string& source, ui::UiValue& out) const;
    /// The edges of the room it needs, as cubes; and whether it can be placed there.
    const std::vector<glm::mat4>& edges() const { return edges_; }
    bool fits() const { return why_.empty(); }
    /// Stop, or another scene.
    void reset(const PlayedGame* g);

private:
    void put_away(const PlayedGame& g);
    std::shared_ptr<scene::Entity> aimed_building(const PlayedGame& g, const glm::vec3& eye, const glm::vec3& ahead) const;

    std::string id_, chosen_, why_;
    std::vector<std::shared_ptr<scene::Entity>> shown_;     // the preview: no body, no scripts, in no file
    float       turned_ = 0.0f;
    bool        can_remove_ = false;
    std::vector<glm::mat4> edges_;
};

/// The rows of `list bind=player.buildings`.
void building_rows(ecs::World& w, ecs::Entity player, std::vector<ui::UiSlot>& out);

}  // namespace schizo::editor
