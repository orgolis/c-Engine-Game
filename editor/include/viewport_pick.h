#pragma once
// What is under the mouse in the 3D view: an object, a terrain, the ground.
#include <memory>

#include <glm/glm.hpp>

namespace schizo::scene {
class Entity;
class Scene;
}
namespace schizo::editor {
class ViewportCamera;

/// The object that a click on the picture chooses, or null. `x` and `y` are counted from the
/// picture's upper left corner. `distance` gets the metres to it.
std::shared_ptr<scene::Entity> PickEntityAt(const std::shared_ptr<scene::Scene>& scene, const ViewportCamera& camera,
                                            float x, float y, float width, float height, float* distance = nullptr);

/// The object that a file dropped there is for: the one a click chooses, or the terrain when its
/// ground is in front of that one. (A click leaves a terrain alone.)
std::shared_ptr<scene::Entity> DropTargetAt(const std::shared_ptr<scene::Scene>& scene, const ViewportCamera& camera,
                                            float x, float y, float width, float height);

/// Metres along a ray to the ground: any terrain, met from above, else the plane y = 0. -1 when
/// there is none before `max_distance`. `terrain` gets the terrain, or null for the plane.
float GroundHit(const std::shared_ptr<scene::Scene>& scene, const glm::vec3& from, const glm::vec3& direction,
                float max_distance, std::shared_ptr<scene::Entity>* terrain = nullptr);

/// Metres between a point and the ground below it (a terrain, else y = 0), at least 0.
float HeightOverGround(const std::shared_ptr<scene::Scene>& scene, const glm::vec3& point);

}  // namespace schizo::editor
