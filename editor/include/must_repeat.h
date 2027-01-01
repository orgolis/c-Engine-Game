#pragma once

#include <cstdlib>

namespace schizo::editor {

/// A run that has to come out the same each time: a fixed step, or a Play that is compared
/// with another. Nothing in it may depend on how fast the computer, the disk or the
/// graphics card happens to be.
inline bool must_repeat() {
    static const bool repeats = std::getenv("GWS_FIXED_DT") != nullptr || std::getenv("GWS_TEST_REPLAY") != nullptr;
    return repeats;
}

}  // namespace schizo::editor
