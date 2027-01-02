#pragma once

// ============================================================================
// World Streaming: what is far from the camera and the players is put away. It is not
// drawn, heard or simulated until somebody comes near.
// ============================================================================
//
// An object goes when everybody is farther than `beyond` from it, and comes back at two
// thirds of that, so that it does not come and go at the border. Height does not count:
// who flies over a town sees it. Being put away is a state of its own
// (Entity::SetStreamedOut): the objects' switches and the file stay as they are.
//
// Some things always stay: the sun, the ground, water, cameras, the player; what is as large
// as a whole quarter, because it is seen from afar; what nobody can see or touch, because it
// costs nothing and may run the game; and what is told to (Entity::StaysWhenFar). An object
// goes with all that is below it. One that only holds others together is asked for each of
// them, and so is a large one.
//
// Once the camera of a running game is more than 1,024 m from the origin, the whole world is
// moved back under it (FloatingOrigin), because floats get coarse out there. The shift goes
// to the objects on top; those below follow them. Whoever calls this moves the camera and
// whatever else has a place in the world (FollowOriginShift). Only while playing: a scene that
// is being edited stays where it is, since its file, the undo history and the Inspector all hold
// positions, and floats do not come back exactly. Stop takes the move back.
// ============================================================================

#include "world/floating_origin.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

struct EditorState;                       // editor_state.h
namespace schizo::scene { class Entity; class Scene; }

namespace schizo::editor {

class EditorWorldStreaming {
public:
    static constexpr float kBeyond = 240.0f;      // metres, where the scene says nothing
    static constexpr float kLarge  = 32.0f;       // a radius: what is larger stays

    /// How far a model reaches from its object, in metres; negative: not known yet.
    using Reach = std::function<float(const scene::Entity&)>;

    bool  enabled() const { return enabled_; }
    void  set_enabled(bool e) { enabled_ = e; }   // off: restore_all() and bring_home() as well

    size_t    put_away() const { return put_away_; }        // objects, with what is below them not counted
    size_t    rebase_count() const { return rebases_; }
    glm::vec3 total_shift() const { return total_shift_; }

    /// Drive one frame. `near_to`: the camera first, then the other players. Returns the shift to
    /// be applied to everything that is not in the scene; zero when the world was not moved.
    glm::vec3 update(const std::shared_ptr<scene::Scene>& scene, const std::vector<glm::vec3>& near_to, float beyond,
                     bool may_rebase, const Reach& reach = {});

    /// Everything that was put away comes back: streaming is being switched off.
    void restore_all(const std::shared_ptr<scene::Scene>& scene);

    /// Moves the world back to where it is in the file. Returns the shift, as update() does.
    glm::vec3 bring_home(const std::shared_ptr<scene::Scene>& scene);

private:
    static constexpr double kRebaseBeyond = 1024.0, kSnap = 64.0;

    bool                         enabled_ = false;
    schizo::world::FloatingOrigin origin_{kRebaseBeyond, kSnap};
    size_t                       put_away_ = 0;
    size_t                       rebases_ = 0;
    glm::vec3                    total_shift_{0.0f};
};

/// Each frame: for the tool, or for a game whose scene asks for it.
void StreamWorld(EditorState& st);

}  // namespace schizo::editor
