#include "held_rate.h"

#include "vulkan/vulkan_device.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cstdint>

namespace schizo::editor {

HeldRate& held_rate() {
    static HeldRate one;
    return one;
}

float HeldRate::begin(gws::renderer::gpu::VulkanDevice& device, VkCommandBuffer cmd, uint32_t slot, int fps, float smallest) {
    running_ = false;
    if (fps <= 0 || failed_ || slot >= kSlots) {
        held_.begin_anew();
        share_.fill(0.0f);
        last_end_ = 0;
        return 1.0f;
    }
    if (pool_ == VK_NULL_HANDLE) {
        device_ = &device;
        VkPhysicalDeviceProperties card{};
        vkGetPhysicalDeviceProperties(device.get_physical_device(), &card);
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType  = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = kSlots * 2;
        if (card.limits.timestampComputeAndGraphics != VK_TRUE || vkCreateQueryPool(device.get_device(), &qi, nullptr, &pool_) != VK_SUCCESS) {
            spdlog::warn("[hold] this card does not tell how long it takes; the frame rate is not held");
            pool_   = VK_NULL_HANDLE;
            failed_ = true;
            return 1.0f;
        }
        tick_ms_ = card.limits.timestampPeriod * 1e-6f;
    }
    if (share_[slot] > 0.0f) {
        std::array<uint64_t, 2> t{};
        if (vkGetQueryPoolResults(device.get_device(), pool_, slot * 2, 2, sizeof t, t.data(), sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] > t[0]) {
            // A frame that began while the card was still at the one before counts from that one's end.
            const uint64_t from = last_end_ < t[1] ? std::max(t[0], last_end_) : t[0];
            last_end_ = t[1];
            ms_       = static_cast<float>(t[1] - from) * tick_ms_;
            // A tenth is left for the window itself and for frames that differ.
            held_.next(ms_, share_[slot], 900.0f / static_cast<float>(fps), smallest);
        }
    }
    vkCmdResetQueryPool(cmd, pool_, slot * 2, 2);
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pool_, slot * 2);
    share_[slot] = 0.0f;
    running_     = true;
    return held_.now();
}

void HeldRate::end(VkCommandBuffer cmd, uint32_t slot) {
    if (!running_) return;
    running_ = false;
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool_, slot * 2 + 1);
    share_[slot] = held_.now();
}

void HeldRate::shutdown() {
    if (pool_ != VK_NULL_HANDLE && device_) vkDestroyQueryPool(device_->get_device(), pool_, nullptr);
    pool_ = VK_NULL_HANDLE;
}

}  // namespace schizo::editor
