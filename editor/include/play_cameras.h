#pragma once

// ============================================================================
// PlayCameras -- which Camera Area the player stands in, and where that puts the
// camera (ecs/gameplay_camera_areas.h). The camera itself belongs to
// ScenePlaybackManager: SetAreaCamera.
// ============================================================================

#include "ecs/gameplay_camera_areas.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace schizo::scene { class Entity; class Scene; }

namespace schizo::editor {

class EcsSceneBridge;
class ScenePlaybackManager;

class PlayCameras {
public:
    /// Once a frame in Play, before ScenePlaybackManager::Update.
    void frame(const std::shared_ptr<schizo::scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play, float dt);
    void reset() { entered_ = 0; active_ = 0xFFFFFFFFu; known_ = false; behind_ = glm::vec3(0.0f); }

private:
    std::uint64_t entered_ = 0;
    std::uint32_t active_ = 0xFFFFFFFFu;       // the area's entity
    bool          known_ = false;              // where the player was in the last frame
    glm::vec3     last_{0.0f}, behind_{0.0f};  // how far the camera lags behind it
};

/// The object a fixed camera stands at, or the one whose children are a rail's points.
/// None named: a fixed camera stands at the area's first child, if there is one.
std::shared_ptr<schizo::scene::Entity> camera_area_object(const schizo::ecs::CameraArea& area, schizo::scene::Scene& scene,
                                                          const std::shared_ptr<schizo::scene::Entity>& own);
/// What the area has to know of the scene. Also for the lines the editor draws.
schizo::ecs::CameraAreaScene camera_area_scene(const schizo::ecs::CameraArea& area, schizo::scene::Scene& scene,
                                               const std::shared_ptr<schizo::scene::Entity>& own, const glm::vec3& player);

}  // namespace schizo::editor
