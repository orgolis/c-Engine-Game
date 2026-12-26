#pragma once

// ============================================================================
// PlayMovers -- doors, lifts and levers in Play (ecs/gameplay_movers.h): who sets
// them off, where that puts the object, and its body with it.
// ============================================================================

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace schizo::scene { class Scene; }

namespace schizo::editor {

class EcsSceneBridge;
class ScenePlaybackManager;

class PlayMovers {
public:
    /// Once a frame in Play, before the physics. A guest in somebody else's game moves none:
    /// they come from the host.
    void frame(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play, float dt);
    void reset() { heard_.clear(); }

private:
    struct Heard { std::string name; uint32_t target, by; };
    std::vector<Heard> heard_;                       // the events since the last frame
    const EcsSceneBridge* listens_ = nullptr;
};

}  // namespace schizo::editor
