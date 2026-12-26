#pragma once

// ============================================================================
// PlayContacts -- the physics' contacts as gameplay events (ecs/gameplay_contacts.h).
// ============================================================================

#include <cstdint>
#include <memory>
#include <set>
#include <utility>

namespace schizo::scene { class Scene; }

namespace schizo::editor {

class EcsSceneBridge;
class ScenePlaybackManager;

class PlayContacts {
public:
    /// Once a frame in Play, after the physics: whoever has the component is asked for,
    /// and what happened goes on the event bus.
    void frame(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play);
    void reset() { quiet_.clear(); }

private:
    std::set<std::pair<uint32_t, uint32_t>> quiet_;   // object and body that met too softly to be told
};

}  // namespace schizo::editor
