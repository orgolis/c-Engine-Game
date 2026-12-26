#pragma once

// Prefabs that are placed while the game runs: by an ability, by a script or a graph, by a Spawner.
#include <glm/vec3.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <map>
#include <unordered_set>
#include <memory>
#include <string>
#include <vector>
#include "ecs/gameplay_weapons.h"

namespace engine::network::game { struct Writer; struct Reader; }
namespace schizo::scene { class Scene; class Entity; }
namespace schizo::editor {
class EcsSceneBridge;
class ScenePlaybackManager;

/// Places a prefab of the project ("assets/prefabs/crate.prefab") as if it had been in the scene
/// from the start: with its scripts, its gameplay components and its bodies. Stop takes it away
/// again. Its first object, or null (and a line in the log) when it cannot be read. A player who
/// has joined somebody's game places nothing: they get what the host places.
std::shared_ptr<scene::Entity> place_prefab(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge,
                                            ScenePlaybackManager& play, const std::string& prefab, const glm::vec3& at,
                                            const glm::quat& turn);

/// The prefabs that scripts and Spawners have placed and that are still there, for a saved game.
struct PlacedPrefab {
    std::string prefab;
    ecs::Entity spawner = ecs::null_entity;
    std::vector<std::shared_ptr<scene::Entity>> parts;      // the first one is its root
};
std::vector<PlacedPrefab> placed_prefabs(EcsSceneBridge& bridge);
/// Places one again: the same objects in the same order, where the prefab has them.
std::vector<std::shared_ptr<scene::Entity>> put_prefab(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge,
                                                       ScenePlaybackManager& play, const std::string& prefab, ecs::Entity spawner);

/// Once a frame: what abilities and Spawners asked for, and what is over. True when somebody was
/// placed who walks, and so needs a navmesh.
bool tick_ability_objects(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge,
                          ScenePlaybackManager& play, float dt);
ecs::WorldRayFn ability_object_ray(ecs::Entity caster, EcsSceneBridge& bridge, ScenePlaybackManager& play);
void clear_ability_objects(const std::shared_ptr<scene::Scene>& scene, EcsSceneBridge& bridge,
                           ScenePlaybackManager& play);
void write_ability_objects(engine::network::game::Writer&, EcsSceneBridge&, glm::vec3 origin);
std::unordered_set<uint32_t> ability_object_part_ids(EcsSceneBridge&);
void read_ability_objects(engine::network::game::Reader&, const std::shared_ptr<scene::Scene>&,
                          EcsSceneBridge&, ScenePlaybackManager&, glm::vec3 origin,
                          std::map<uint32_t, uint32_t>& replica);
}
