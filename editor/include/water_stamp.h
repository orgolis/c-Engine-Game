#pragma once
// Whether something about the scene's water has changed. Working its surfaces out takes a while
// on a large map (a few hundred kilometres of river on one of 16 km), so it is done only then.
#include <cstdint>

#include <glm/glm.hpp>

namespace schizo::scene { class Scene; }
namespace schizo::editor {

/// The ground under the water: the square round all terrains (lowest x and z, highest x and z of
/// the world), and a number that changes with their heights and places. `rect` is empty (0) when
/// the scene has no terrain.
struct WaterGround {
    glm::vec4 rect{0.0f};
    uint64_t  version = 0;
};
WaterGround water_ground(scene::Scene& scene);

/// Changes with what "Settle water" has baked into the terrains (W4.6). 0: nothing.
uint64_t settled_water_version(scene::Scene& scene);

/// Changes with everything the surfaces are made of: the rivers, lakes and open waters and the
/// terrains' own water, which of them there are, their order, looks and places, and the two
/// numbers above. It never is 0.
uint64_t water_stamp(scene::Scene& scene, const WaterGround& ground, uint64_t settled);

}  // namespace schizo::editor
