#pragma once

// ====================
// The solid trees and rocks of a terrain, for the physics of Play
// ====================
//
// Play asks for them here and nowhere else, a rectangle of the ground at a time. They grow
// where they are asked for (foliage_regions.h): nothing here grows the whole terrain. On
// the main thread.

#include "all_cores.h"
#include "foliage.h"
#include "foliage_regions.h"
#include "terrain_component.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cstddef>
#include <utility>

namespace schizo::editor {

/// How many places in the physics world they take, at most. Until they are counted: as many as
/// there would be if one grew at every spot.
inline size_t count_solid_plants(schizo::scene::FoliageComponent& foliage, const schizo::scene::TerrainComponent& terrain) {
    auto& regions = schizo::scene::foliage_regions(foliage);
    regions.look(foliage, terrain);
    size_t n = 0;
    for (size_t l = 0; l < foliage.Layers().size(); ++l) {
        const auto& layer = std::as_const(foliage).Layers()[l];
        if (!schizo::scene::foliage_solid(layer)) continue;
        const auto now = regions.number(l);
        const double spots = static_cast<double>(terrain.GetSize()) * terrain.GetSize() * std::max(0.0f, layer.density) * 1.25 + 1024.0;
        n += now.counted ? now.plants : static_cast<size_t>(std::min(spots, static_cast<double>(schizo::scene::kFoliageMost)));
    }
    return n;
}

/// Those that stand from `from` up to, but not on, `to` (the terrain's own x and z), always in
/// the same order: `each(layer, instance)`.
template <typename Each>
void solid_plants_in(schizo::scene::FoliageComponent& foliage, const schizo::scene::TerrainComponent& terrain,
                     const glm::vec2& from, const glm::vec2& to, const Each& each) {
    for (size_t l = 0; l < foliage.Layers().size(); ++l) {
        if (!schizo::scene::foliage_solid(std::as_const(foliage).Layers()[l])) continue;
        for (const auto& in : schizo::scene::plants_in(foliage, terrain, l, from.x, from.y, to.x, to.y, on_all_cores))
            each(std::as_const(foliage).Layers()[l], in);
    }
}

}  // namespace schizo::editor
