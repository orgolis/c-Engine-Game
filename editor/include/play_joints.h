#pragma once

// ============================================================================
// PlayJoints -- the Joint components (ecs/gameplay_joints.h) in the physics of Play.
// ============================================================================

#include "ecs/gameplay_joints.h"

#include <cstdint>
#include <map>
#include <memory>
#include <set>

namespace schizo::scene { class Entity; class Scene; }

namespace schizo::editor {

class EcsSceneBridge;
class ScenePlaybackManager;

class PlayJoints {
public:
    /// Once a frame in Play, before the physics: joins what has its bodies by now, drives the
    /// motors, and tells of what broke. A guest in somebody else's game joins nothing: what
    /// moves comes from the host.
    void frame(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play);
    void reset() { made_.clear(); told_.clear(); world_ = 0; }

private:
    std::map<std::uint32_t, std::uint32_t> made_;          // gameplay entity -> the physics' joint
    std::set<std::uint32_t>                told_;          // those the log has spoken of
    std::uint64_t                          world_ = 0;     // the physics they belong to
};

/// The object a joint goes to: the one of its name beside it, where there is one (a copy, a
/// prefab), else the one of its permanent ID, else of its name. Null: none.
std::shared_ptr<scene::Entity> joint_partner(const schizo::ecs::ObjectJoint& joint, scene::Scene& scene, const scene::Entity& own);

}  // namespace schizo::editor
