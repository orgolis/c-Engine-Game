#pragma once

#include <glm/vec3.hpp>
#include <cstdint>
#include <map>
#include <unordered_set>
#include <memory>
#include "ecs/gameplay_weapons.h"

namespace engine::network::game { struct Writer; struct Reader; }
namespace schizo::scene { class Scene; }
namespace schizo::editor {
class EcsSceneBridge;
class ScenePlaybackManager;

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
