#pragma once
/**
 * @file held_share.h
 * @brief Which share of each side of the picture to draw so that a frame rate holds (held_rate.h).
 */

#include <array>
#include <cstddef>

namespace schizo::editor {

/// Which share of each side to draw. rendersettings_check feeds it.
class HeldShare {
public:
    /// The card took `ms` for a frame that was drawn at `share`; `allowed` would be right.
    /// Returns the share for the next one, `smallest`..1.
    float next(float ms, float share, float allowed, float smallest);
    float now() const { return now_; }
    void  begin_anew() { *this = HeldShare(); }

private:
    std::array<float, 5> right_{};      // what would have been right for each of the last frames
    size_t               known_ = 0, at_ = 0;
    float                now_   = 1.0f;
    int                  spare_ = 0;    // frames in a row that could have been larger
};

/// GWS_TEST_PART: "0.6", or "0.5,1,120" for there and back in as many frames.
class TestShare {
public:
    explicit TestShare(const char* text);
    bool  set() const { return from_ > 0.0f; }
    float at(int frame) const;

private:
    float from_ = 0.0f, to_ = 0.0f;
    int   frames_ = 1;
};

}  // namespace schizo::editor
