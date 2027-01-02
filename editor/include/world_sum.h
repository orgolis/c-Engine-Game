#pragma once

// ============================================================================
// The sum of a running game's world: two runs that are the same have the same one,
// bit for bit. Where they do not, what_differs says at which object, and whether it is
// its place, what its rules hold, or a thing that only one of the two has.
// ============================================================================

#include "playtest/play_tape.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace schizo::scene { class Scene; }

namespace schizo::editor {

class EcsSceneBridge;

struct ObjectSum {
    std::string   name;
    std::uint64_t place = 0, rules = 0;
    bool operator==(const ObjectSum&) const = default;
};

/// `each`, when given, gets one for every object, in the scene's order.
schizo::playtest::TapeSum sum_of_world(const schizo::scene::Scene& scene, EcsSceneBridge& bridge, std::uint64_t chance = 0, std::vector<ObjectSum>* each = nullptr);

/// For a person: at most `most` lines. Empty: they are the same.
std::vector<std::string> what_differs(const std::vector<ObjectSum>& was, const std::vector<ObjectSum>& is, std::size_t most = 8);

}  // namespace schizo::editor
