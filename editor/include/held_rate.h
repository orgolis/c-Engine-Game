#pragma once
/**
 * @file held_rate.h
 * @brief "Hold frame rate": the scene is drawn smaller while the card needs too long for it.
 *
 * Every frame's time on the card is measured. When it is longer than the wanted frame rate
 * allows, the next frames fill a smaller part of their pictures (drawn_part.h) and upscaling
 * makes the full size out of it; with time to spare it grows again. Down goes fast and up goes
 * slowly, so that it does not swing. RenderSettings::hold_fps, hold_smallest.
 */

#include "held_share.h"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>

namespace gws::renderer::gpu {
class VulkanDevice;
}

namespace schizo::editor {

/// HeldShare with the card's clock.
class HeldRate {
public:
    /// The share this frame is drawn at. `slot`: the frame in flight, whose last use the card
    /// is done with; its command buffer has just begun. `fps` 0: not held.
    float begin(gws::renderer::gpu::VulkanDevice& device, VkCommandBuffer cmd, uint32_t slot, int fps, float smallest);
    /// After the scene and its post-processing. Not after the window's own pass, which waits for the screen.
    void end(VkCommandBuffer cmd, uint32_t slot);
    /// The card's time for the last frame known, in milliseconds.
    float milliseconds() const { return ms_; }
    /// Before the device goes.
    void shutdown();

private:
    static constexpr uint32_t kSlots = 4;
    HeldShare                      held_;
    gws::renderer::gpu::VulkanDevice* device_ = nullptr;
    VkQueryPool                    pool_ = VK_NULL_HANDLE;
    std::array<float, kSlots>      share_{};      // of the frame whose times lie there; 0: none do
    uint64_t                       last_end_ = 0;
    float                          tick_ms_ = 0.0f, ms_ = 0.0f;
    bool                           running_ = false, failed_ = false;
};

/// The one of this program.
HeldRate& held_rate();

}  // namespace schizo::editor
