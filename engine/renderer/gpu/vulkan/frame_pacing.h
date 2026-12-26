/**
 * @file frame_pacing.h
 * @brief With vsync on: how far the loop may run ahead of the screen.
 *
 * A frame starts once an earlier one is on screen (VulkanSwapchain::wait_presented).
 * If that is the one before last, two frames are on their way at a time, and each has
 * two refreshes from its start to the screen: the processor's part, then the card's.
 * And the screen wants the picture some time before the refresh. A frame that is later
 * is shown one refresh on, and the frame that waits for it takes two: 13 ms, 27 ms, 13 ms,
 * 27 ms at 75 Hz, although neither the processor nor the card needs that long. So a loop
 * whose work does not fit gets one frame more on its way. (That is one refresh more from
 * the hand to the screen.)
 *
 * Free of Vulkan: presentmode_check runs a loop, a card and a screen against it.
 */
#pragma once

#include <algorithm>
#include <cstdint>

namespace gws::renderer::gpu {

/// Images of a swapchain that shows one per refresh. One is on screen until the next
/// takes its place: with three, a frame gets no image before the one before last is
/// shown, whatever it waited for at its start. Three frames on their way need four.
/// `paced`: the loop waits for the screen (without that, more images are only more delay).
constexpr uint32_t swapchain_images(uint32_t least, uint32_t most, bool paced) {
    const uint32_t n = paced ? std::max(least + 1, 4u) : least + 1;
    return most > 0 ? std::min(n, most) : n;   // most 0: no limit
}

/// What a frame needs besides the work that is measured, in ms. From a recording at 75 Hz,
/// in a window: 9.5 ms of work and 12.4 ms of passes are 22 ms and fit into two refreshes
/// (26.7 ms), yet three frames in ten were late.
struct PacingRoom {
    static constexpr double kPasses = 0.7;    // between the card's passes, which are timed one by one
    static constexpr double kStart  = 0.6;    // from handing the work over until the card begins
    static constexpr double kScreen = 3.0;    // so long before the refresh the picture has to be there
    static constexpr double kUnrest = 1.7;    // frames that take longer than the usual one
    static constexpr double kBack   = 1.5;    // the work has to be so much less to go back
};

class FramePacer {
public:
    /// Which present the next frame waits for: 1 the one before last, 2 the one before
    /// that. `cpu_ms`: the main thread's work in a frame without its waits; `card_ms`: the
    /// card's passes together (0: not known); `refresh_ms`: of the screen. Waits are in neither, so the
    /// decision does not chase itself. (More frames on their way can only make the work look longer, not shorter.)
    uint32_t behind(double cpu_ms, double card_ms, double refresh_ms) {
        if (refresh_ms <= 0.0) return behind_;
        const double most = 2.0 * refresh_ms;   // one long frame (a load) is not how long frames are
        const auto follow = [&](double& mean, double now) {
            now = std::clamp(now, 0.0, most);
            mean = started_ ? mean + (now - mean) * 0.1 : now;
        };
        follow(cpu_, cpu_ms);
        follow(card_, card_ms);
        started_ = true;
        // Changed at one limit and back at a lower one: work close to it does not go to and fro.
        using R = PacingRoom;
        const auto fits = [&](double spare) {
            return cpu_ < refresh_ms - spare && card_ + R::kPasses < refresh_ms - spare &&
                   cpu_ + card_ + R::kPasses + R::kStart + R::kScreen + R::kUnrest < 2.0 * refresh_ms - spare;
        };
        if (behind_ == 1 && !fits(0.0)) behind_ = 2;
        else if (behind_ == 2 && fits(R::kBack)) behind_ = 1;
        return behind_;
    }

private:
    double   cpu_ = 0.0, card_ = 0.0;
    bool     started_ = false;
    uint32_t behind_ = 1;
};

}  // namespace gws::renderer::gpu
