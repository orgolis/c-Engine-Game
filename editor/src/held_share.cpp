#include "held_share.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>

namespace schizo::editor {

float HeldShare::next(float ms, float share, float allowed, float smallest) {
    if (!(ms > 0.0f) || !(share > 0.0f) || !(allowed > 0.0f)) return now_;
    // The time goes with the area. What does not is found out in a few rounds.
    right_[at_] = share * std::sqrt(allowed / ms);
    at_         = (at_ + 1) % right_.size();
    known_      = std::min(known_ + 1, right_.size());
    // The middle one of the last few: a single long frame is something else, a model that arrived for example.
    std::array<float, 5> sorted = right_;
    const auto           last   = sorted.begin() + static_cast<std::ptrdiff_t>(known_);
    std::sort(sorted.begin(), last);
    const float right = sorted[known_ / 2];

    if (right < now_ * 0.99f) {
        now_ -= std::min(0.4f * (now_ - right), 0.05f);
        spare_ = 0;
    } else if (right > now_ * 1.05f) {
        if (++spare_ > 15) now_ += std::min(0.1f * (right - now_), 0.004f);
    } else {
        spare_ = 0;
    }
    now_ = std::clamp(now_, std::clamp(smallest, 0.1f, 1.0f), 1.0f);
    return now_;
}

TestShare::TestShare(const char* text) {
    if (!text) return;
    const int n = std::sscanf(text, "%f,%f,%d", &from_, &to_, &frames_);
    if (n < 1) from_ = 0.0f;
    if (n < 2) to_ = from_;
    frames_ = std::max(frames_, 1);
}

float TestShare::at(int frame) const {
    const int k = frame % (2 * frames_);
    return from_ + (to_ - from_) * static_cast<float>(k < frames_ ? k : 2 * frames_ - k) / static_cast<float>(frames_);
}

}  // namespace schizo::editor
