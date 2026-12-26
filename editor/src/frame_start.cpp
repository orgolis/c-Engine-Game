#include "frame_start.h"

#include "window_refresh.h"

#include "profiler/live_switches.h"
#include "profiler/profiler.h"
#include "profiler/trace.h"
#include "vulkan/vulkan_swapchain.h"

#include <GLFW/glfw3.h>

#include <cstdint>

namespace schizo::editor {

using gws::renderer::gpu::VulkanSwapchain;

FrameStart& frame_start() {
    static FrameStart one;
    return one;
}

// Frame pacing (vsync). Left alone, a loop that runs ahead of the display is held back by the
// fence and the swapchain in uneven pairs -- 23, 4, 22, 4 ms at 75 Hz, 13.3 on average -- and
// the simulation, which advances by the time between frames, judders while the screen still
// refreshes evenly. Waiting until the frame before last is on screen starts every frame one
// refresh after the one before. Work that does not fit into the two refreshes a frame has then
// would take every second frame twice as long: it waits for the one before that (frame_pacing.h).
// Low latency waits for the last frame instead: one frame less delay, but a frame that misses
// its refresh costs two.
void FrameStart::wait(VulkanSwapchain* swapchain, uint32_t slot, double work_ms, double card_ms) {
    const int rule = ::gws::live::int_or(::gws::live::FramePacing, 0);  // 0 steady, 1 off, 2 low latency, 3 always the one before last
    paced_ = rule != 1 && swapchain && swapchain->pacing_available();
    // For the frame verdicts (capture.h diagnose): a wait with the GPU
    // idle is the display with vsync, something outside without it.
    gws::trace::counter("frame.vsync", VulkanSwapchain::vsync() ? 1.0 : 0.0);
    look(swapchain);
    if (paced_) {
        GWS_PROFILE_ZONE("wait_for_display");
        if (frames_++ % 120 == 0 || refresh_ms_ <= 0.0) refresh_ms_ = window_refresh_ms(window_);
        const uint32_t fitting = pacer_.behind(work_ms, card_ms, refresh_ms_);
        const uint32_t behind = rule == 2 ? 0 : rule == 3 ? 1 : fitting;
        gws::trace::counter("frame.behind", behind);
        const double before = glfwGetTime();
        if (swapchain->wait_presented(behind, 100'000'000ull) && by_screen_ && pictures_ > behind) {
            const double now = glfwGetTime();
            delay_.look(pictures_ - behind, now, /*at_once=*/now - before > 0.0002);
        }
    }
    // The card: a frame has to wait for it anyway before it can be recorded. A lost device is
    // found and reported there.
    GWS_PROFILE_ZONE("wait_prev_frame_fence");
    if (vkGetFenceStatus(device_, fences_[slot]) == VK_NOT_READY) {
        vkWaitForFences(device_, 1, &fences_[slot], VK_TRUE, 1'000'000'000ull);
        look(swapchain);
    }
}

void FrameStart::read(bool woken) {
    delay_.read(glfwGetTime(), woken);
    if (delay_.shown()) gws::trace::counter("frame.input_ms", delay_.ms());
}

void FrameStart::handed(VulkanSwapchain* swapchain, uint32_t slot) {
    look(swapchain);
    by_screen_ = swapchain->pacing_available();
    slot_of_[++pictures_ % slot_of_.size()] = slot;
    first_of_screen_ = swapchain->last_present() - pictures_;
    delay_.handed(pictures_);
}

void FrameStart::look(VulkanSwapchain* swapchain) {
    const uint64_t oldest = delay_.next();
    if (oldest == 0 || !swapchain) return;
    // With vsync the screen says so. Without, a picture is on it as soon as the card has finished it.
    uint64_t there = oldest - 1;
    while (there < pictures_) {
        const uint64_t next = there + 1;
        const bool     is = by_screen_ ? swapchain->is_shown(next + first_of_screen_)
                                       : vkGetFenceStatus(device_, fences_[slot_of_[next % slot_of_.size()]]) == VK_SUCCESS;
        if (!is) break;
        there = next;
    }
    delay_.look(there, glfwGetTime());
}

}  // namespace schizo::editor
