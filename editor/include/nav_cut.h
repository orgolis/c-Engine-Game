#pragma once

// ============================================================================
// nav_cut — the navmesh follows what moves while the game runs.
//
// The navmesh is baked when Play starts. A door that opens, a house that a player
// builds, a crate that was pushed: each is a box collider whose place is another one
// now. This looks over all box colliders, a part of them each tick, and has the
// ground cut anew where one went or came (NavMesh::cut), on another thread. A tick
// pays for the looking, and for putting the finished mesh in the old one's place.
//
//   a box moves          the ground it stood on is free at once
//   it rests             (the same place at two looks in a row) the ground under it is not
//
// so nothing is cut while a lift is on its way. At the beginning the ground is cut
// round everything that stands in the scene already: the bake only knows whole
// triangles of a terrain, so a wall in them took metres of ground with it. Where that
// would be too much, the boxes nearest to the agents come first and the others stay as
// the bake has them.
//
// Nothing has to tell it of a new navmesh, an origin shift or another scene: it sees
// them by NavMesh::ground() and NavMesh::moved().
// ============================================================================

#include "nav_bake.h"

#include "ai/navmesh.h"
#include "jobs/task_runner.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace schizo::editor {

class NavCutter {
public:
    NavCutter() = default;
    ~NavCutter() { runner_.stop(); }
    NavCutter(const NavCutter&) = delete;
    NavCutter& operator=(const NavCutter&) = delete;

    /// Once a tick of Play, before the agents.
    void update(const std::shared_ptr<schizo::scene::Scene>& scene, schizo::ai::NavMesh& nav, float dt);
    /// Forget everything: Play is over.
    void reset();

    /// The mesh is cut in update() itself. For runs that have to repeat exactly.
    bool at_once = false;
    /// So many tiles at most at the beginning.
    std::size_t most_tiles = 2000;

    bool        busy()  const { return job_ != nullptr || !pending_.empty(); }
    std::size_t boxes() const { return known_.size(); }
    std::size_t cuts()  const { return cuts_; }      // meshes put in place since the beginning

private:
    struct Known {
        NavPiece      now;                // as it was at the last look
        bool          counts = false;     // the ground is cut for it, or is about to be
        NavPiece      as;                 // and that is what for
        std::uint32_t round = 0;
    };
    struct Job;

    void begin(const schizo::scene::Scene& scene, const schizo::ai::NavMesh& nav);
    void look(const schizo::scene::Entity& object);
    void gone(std::uint32_t id, Known& k);
    void start(const schizo::scene::Scene* first, const schizo::ai::NavMesh& nav);

    std::weak_ptr<schizo::scene::Scene>      scene_;
    std::uint64_t                            ground_ = 0;
    std::unordered_map<std::uint32_t, Known> known_;       // by object; places without what the world was moved by
    glm::vec3                                moved_{0.0f};
    schizo::ai::NavMesh::Change              pending_;
    std::size_t                              next_ = 0;    // in the list of colliders
    std::uint32_t                            round_ = 1;
    float                                    due_ = 0.0f;  // colliders to look at
    std::size_t                              cuts_ = 0;
    std::shared_ptr<Job>                     job_;
    gws::tasks::TaskRunner                   runner_;
    bool                                     running_ = false;
};

}  // namespace schizo::editor
