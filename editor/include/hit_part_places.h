#pragma once

// ============================================================================
// Where a character's Hit Parts are (ecs/gameplay_hit_parts.h), from its posed
// skeleton, and which parts a human skeleton should have to begin with.
// ============================================================================

#include "ecs/gameplay_hit_parts.h"

#include <glm/glm.hpp>

#include <functional>
#include <string>
#include <vector>

namespace schizo::editor {

/// What this needs of a skeleton: its bones by name, the parent of each, and where they are now.
struct PosedBones {
    int count = 0;
    std::function<std::string(int)> name;
    std::function<int(int)>         parent;
    std::function<glm::vec3(int)>   world;
    std::function<int(const std::string&)> find;     // -1: none
};

/// Head, body, arms and legs, by the usual names of their bones and as long as these are. Empty
/// for a skeleton that is not a person's.
std::vector<ecs::HitPart> suggest_hit_parts(const PosedBones& bones);

/// The parts at their bones. A part whose bone there is none of is left out of the way.
void place_hit_parts(ecs::HitParts& parts, const PosedBones& bones, const glm::mat4& object);

}  // namespace schizo::editor
