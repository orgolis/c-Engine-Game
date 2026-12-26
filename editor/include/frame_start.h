#pragma once

// The start of a frame: first the waits, for the screen and for the card, and then the
// reading of keys and mouse. The other way round the picture would show an input that was as
// much older as the wait is long. And how long it is from the hand to the screen
// (docs/testing/TRACKING.md, "From the hand to the screen").

#include "vulkan/frame_pacing.h"
#include "vulkan/input_delay.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>

struct GLFWwindow;
namespace gws::renderer::gpu { class VulkanSwapchain; }

namespace schizo::editor {

class FrameStart {
public:
    /// `fences`: one for each frame that may be on its way at a time.
    void begin(VkDevice device, GLFWwindow* window, const VkFence* fences) { device_ = device; window_ = window; fences_ = fences; }

    /// Before the input is read: until the screen shows an earlier picture (vsync) and the card
    /// is done with the frame whose place this one takes (`slot`: its fence). `work_ms`, `card_ms`:
    /// what a frame took lately.
    void wait(gws::renderer::gpu::VulkanSwapchain* swapchain, uint32_t slot, double work_ms, double card_ms);
    /// Right after glfwPollEvents. `woken`: an input ended the editor's rest.
    void read(bool woken);
    /// The picture of this frame went to the screen.
    void handed(gws::renderer::gpu::VulkanSwapchain* swapchain, uint32_t slot);
    /// Whether another picture is on the screen by now: asked a few times in a frame.
    void look(gws::renderer::gpu::VulkanSwapchain* swapchain);

    /// The loop starts its frames by the screen.
    bool paced() const { return paced_; }
    /// From a key or a movement of the mouse to the picture that shows it (0: not known yet).
    const gws::renderer::gpu::InputDelay& delay() const { return delay_; }

private:
    VkDevice                     device_ = VK_NULL_HANDLE;
    GLFWwindow*                  window_ = nullptr;
    const VkFence*               fences_ = nullptr;
    gws::renderer::gpu::FramePacer pacer_;
    gws::renderer::gpu::InputDelay delay_;
    std::array<uint32_t, 16>     slot_of_{};          // by the picture's number
    uint64_t                     pictures_ = 0;       // handed over so far
    uint64_t                     first_of_screen_ = 0; // the screen's own number less ours
    uint32_t                     frames_ = 0;
    double                       refresh_ms_ = 0.0;
    bool                         paced_ = false, by_screen_ = false;
};

FrameStart& frame_start();

}  // namespace schizo::editor
