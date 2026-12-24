#pragma once
// Which bones are a character's arms. In first person nothing else of the player's own body is
// drawn: the eye sits in its head, and what is left of the neck would stand in the picture.
#include "skeleton.h"

#include <cstdint>
#include <vector>

namespace schizo::renderer {

/// One entry for each bone: 1 for the arms, 0 for the rest of the body. An arm is its upper arm
/// bone, everything below that, and above it what carries neither another arm nor the head (the
/// collar bone). A bone that the model does not have is -1.
inline std::vector<uint8_t> arm_bones(const Skeleton& skeleton, const std::vector<int>& upper_arms, int head) {
    const int  n      = static_cast<int>(skeleton.GetBoneCount());
    const auto known  = [n](int b) { return b >= 0 && b < n; };
    const auto parent = [&](int b) { return static_cast<int>(skeleton.GetBone(static_cast<uint16_t>(b))->parent_id); };
    const auto within = [&](int b, int top) {   // b is `top` or hangs below it
        for (int steps = 0; known(b) && steps < n; b = parent(b), ++steps)
            if (b == top) return true;
        return false;
    };
    std::vector<uint8_t> arms(static_cast<size_t>(n), 0);
    for (const int upper : upper_arms) {
        if (!known(upper)) continue;
        std::vector<int> others;   // what is not this arm
        for (const int b : upper_arms)
            if (known(b) && b != upper) others.push_back(b);
        if (known(head)) others.push_back(head);
        int top = upper;
        for (int p = parent(top), steps = 0; !others.empty() && known(p) && steps < n; p = parent(p), ++steps) {
            bool shared = false;
            for (const int b : others) shared = shared || within(b, p);
            if (shared) break;
            top = p;
        }
        for (int b = 0; b < n; ++b)
            if (within(b, top)) arms[static_cast<size_t>(b)] = 1;
    }
    return arms;
}

}  // namespace schizo::renderer
