#pragma once

/**
 * @file frame_capture.h
 * @brief Pictures of a frame: the whole window as .tga (--screenshot), or only
 *        the 3D picture as .png (--picture, which `gws screenshot` uses).
 *
 * The copy is recorded into the frame's own commands. Read it once the frame's
 * fence has been waited on.
 */

#include "vulkan/gpu_memory.h"
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_swapchain.h"

#include <cstdint>
#include <string>
#include <vector>

struct FrameCapture {
    VkBuffer       buf = VK_NULL_HANDLE;
    gws::renderer::gpu::GpuMemory mem = nullptr;
    void*          at = nullptr;   // the pixels, once the card has copied them
    uint32_t       w = 0, h = 0;
};

/// The window's picture, between the UI pass and vkEndCommandBuffer (the
/// swapchain image is still acquired then).
bool record_swapchain_capture(gws::renderer::gpu::VulkanDevice& device,
                              gws::renderer::gpu::VulkanSwapchain* swapchain,
                              uint32_t image_index, VkCommandBuffer cmd, FrameCapture& cap);
/// Writes it as .tga and logs how bright it is. Frees the capture.
void write_swapchain_capture(gws::renderer::gpu::VulkanDevice& device, FrameCapture& cap, const std::string& path);

/// The finished 3D picture (the post-processing's output, half floats, ready to
/// be shown, in the layout for reading in a shader).
bool record_picture_capture(gws::renderer::gpu::VulkanDevice& device, VkImage image, uint32_t w, uint32_t h,
                            VkCommandBuffer cmd, FrameCapture& cap);
/// Writes it as .png. False (and a line in the log) if the file cannot be
/// written. Frees the capture.
bool write_picture_png(gws::renderer::gpu::VulkanDevice& device, FrameCapture& cap, const std::string& path);

/// The bytes of a capture whose frame is done, and the .png of them: the second part takes a
/// tenth of a second and needs no card, so it can go into another thread.
struct CapturedPicture {
    uint32_t w = 0, h = 0;   // four bytes a pixel, blue first: the window and the 3D picture alike
    std::vector<uint8_t> bytes;
};
CapturedPicture take_capture(gws::renderer::gpu::VulkanDevice& device, FrameCapture& cap);
bool write_png(const CapturedPicture& picture, const std::string& path);

/// GWS_TEST_SHOTS_ASYNC: a capture read back once its frame's fence has been
/// waited on anyway (no stall), kept in memory at half size, and written when
/// the run ends -- a sequence of frames with the timing of an ordinary run.
struct HeldShot {
    uint32_t frame = 0, w = 0, h = 0;
    std::vector<uint8_t> bgr;   // top-down rows
};
void hold_swapchain_capture(gws::renderer::gpu::VulkanDevice& device, FrameCapture& cap, uint32_t frame,
                            std::vector<HeldShot>& held);
void write_held_shots(const std::vector<HeldShot>& held, const std::string& path);

/// When a --picture run may take its picture: once nothing has been loading for
/// `quiet` frames in a row (shadows, lighting and exposure have settled then),
/// or when it has waited `most_seconds`.
struct PictureWait {
    int    quiet = 120;
    double most_seconds = 240.0;
    int    quiet_now = 0;

    /// Once a frame; true = take it now.
    bool ready(bool loading, double seconds) {
        quiet_now = loading ? 0 : quiet_now + 1;
        return quiet_now >= quiet || seconds >= most_seconds;
    }
};
