#pragma once

// ============================================================================
// The permanent ID of an object as text: "x4556123987123409812".
//
// The letter is there for the editors up to 0.9.48. They read an object's
// number with std::stoul, which throws on it, so they say that they cannot open
// the scene. Without it they would open it, and saving it would delete whatever
// they do not know.
//
// Their own files have a bare number ("ID=12"), which is read as it is.
// ============================================================================

#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>

namespace gws::assets {

/// The number behind SCENE_VERSION=, PREFAB_VERSION= and GAMEPLAY_VERSION=. It
/// goes up when a line of such a file gets another meaning (scene_serializer.cpp).
inline constexpr int kSceneFormat = 2;

/// The highest that is read. 3: the same lines, with a terrain of more than 2,048 cells a
/// side, which editors before 0.9.55 would cut off and then save. Only such a file has it.
inline constexpr int kNewestSceneFormat = 3;

inline std::string permanent_id_text(uint64_t id) { return "x" + std::to_string(id); }

/// The ID at the start of `text`, or 0, which no object has.
inline uint64_t read_permanent_id(std::string_view text) {
    if (!text.empty() && text.front() == 'x') text.remove_prefix(1);
    uint64_t id = 0;
    return std::from_chars(text.data(), text.data() + text.size(), id).ec == std::errc{} ? id : 0;
}

}  // namespace gws::assets
