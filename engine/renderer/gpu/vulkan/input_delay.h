/**
 * @file input_delay.h
 * @brief How long it takes from the hand to the screen.
 *
 * Every picture is made from the keys and the mouse as they were read at one moment. This
 * follows each picture from there until it is on the screen. A key that is pressed waits for
 * the next reading first, half the time between two readings on average, and that is part of it.
 * (What a mouse and a screen take themselves is not known here.)
 *
 * Free of Vulkan: presentmode_check runs a loop, a card and a screen against it.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace gws::renderer::gpu {

class InputDelay {
public:
    /// The input was read at `now` (seconds). `woken`: the loop slept until there was some.
    void read(double now, bool woken = false) {
        gap_ = woken || read_ < 0.0 ? 0.0 : std::min(now - read_, 0.25);
        read_ = now;
    }
    /// The picture made from it is on its way to the screen. Numbers go up.
    void handed(uint64_t picture) {
        if (count_ == flying_.size()) drop(1);       // (a hidden window: its pictures are never shown)
        flying_[count_++] = {picture, read_, gap_};
    }
    /// Pictures up to this one are on the screen, as seen at `now`. `at_once`: the loop slept
    /// until it was. Otherwise it happened at some time since the last look.
    void look(uint64_t up_to, double now, bool at_once = false) {
        size_t n = 0;
        for (; n < count_ && flying_[n].picture <= up_to; ++n) {
            const Picture& p = flying_[n];
            const double   at = at_once && p.picture == up_to ? now : (std::max(looked_, p.read) + now) * 0.5;
            ms_ = (at - p.read + p.gap * 0.5) * 1000.0;
            ++shown_;
        }
        drop(n);
        looked_ = now;
    }
    /// The oldest picture that is not on the screen yet (0: none is on its way).
    uint64_t next() const { return count_ ? flying_[0].picture : 0; }

    double   ms() const { return ms_; }          ///< of the last picture shown (0: none yet)
    uint64_t shown() const { return shown_; }    ///< how many have been
    size_t   on_their_way() const { return count_; }

private:
    struct Picture { uint64_t picture = 0; double read = 0.0, gap = 0.0; };
    void drop(size_t n) {
        std::copy(flying_.begin() + static_cast<std::ptrdiff_t>(n), flying_.begin() + static_cast<std::ptrdiff_t>(count_), flying_.begin());
        count_ -= n;
    }
    std::array<Picture, 8> flying_{};
    size_t   count_ = 0;
    uint64_t shown_ = 0;
    double   read_ = -1.0, gap_ = 0.0, looked_ = 0.0, ms_ = 0.0;
};

}  // namespace gws::renderer::gpu
