#pragma once

#include "vulkan/gpu_memory.h"

#include "profiler/calm_times.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <utility>

struct ImDrawList;
struct ImVec2;

namespace gws::renderer::gpu { class VulkanDevice; }

namespace schizo::editor {

/// View > Debug switches: every debug view, A/B switch, tunable and log of
/// the engine (profiler/live_switches.h) in one window, changeable while the
/// editor runs; and a before/after compare -- a picture of the viewport kept
/// when a switch flips, shown left of a divider dragged across the viewport,
/// with the frame's cost before and now.
class LivePanel {
public:
    void init(gws::renderer::gpu::VulkanDevice* device);
    /// The device is idle: free the picture.
    void shutdown();
    /// The scene targets changed size (the device is idle): the picture no longer fits.
    void on_resize();

    /// The window. `cpu_ms`, `gpu_ms`: this frame's cost.
    void draw(bool* open, float cpu_ms, float gpu_ms);
    /// After the frame's post-processing, before the UI pass: keep the picture
    /// if one was asked for. `src` is the viewport's image, in
    /// SHADER_READ_ONLY_OPTIMAL (and left so).
    void record(VkCommandBuffer cmd, VkImage src, VkFormat format, uint32_t width, uint32_t height);
    /// Over the viewport image (min..max): the picture left of the divider.
    void draw_viewport_overlay(ImDrawList* dl, const ImVec2& min, const ImVec2& max, bool hovered);

    /// GWS_TEST_LIVE=<frame>:<VAR>=<value>[,<frame>:<VAR>=<value>...] flips
    /// switches at those frames (as the panel would, picture first);
    /// GWS_TEST_LIVE_OPEN=1 opens the window. Called once a frame.
    void test_step(uint64_t frame, bool* open);

    bool comparing() const { return compare_on_ && ready_; }
    /// The divider is being dragged: the viewport's own mouse handling waits.
    bool blocks_viewport_input() const;

private:
    void request_picture();
    void apply(int id, bool on, float value);
    void destroy();

    gws::renderer::gpu::VulkanDevice* device_ = nullptr;
    VkImage         image_  = VK_NULL_HANDLE;
    gws::renderer::gpu::GpuMemory       memory_ = VK_NULL_HANDLE;
    VkImageView     view_   = VK_NULL_HANDLE;
    VkDescriptorSet tex_    = VK_NULL_HANDLE;
    uint32_t        w_ = 0, h_ = 0;
    bool            want_  = false;   // keep the next frame's picture
    bool            ready_ = false;   // a picture is kept
    int             wait_frames_ = 0; // frames the pending flips have waited for the picture

    struct Pending { int id; bool on; float value; };
    Pending pending_[16];
    int     pending_n_ = 0;

    bool  compare_on_    = true;   // the split is shown when a picture is kept
    bool  auto_picture_  = true;   // a picture before each flip
    bool  changed_only_  = false;
    char  filter_[64]    = {};
    float split_         = 0.5f;   // where the divider is, 0..1 across the viewport
    bool  dragging_      = false;
    bool  show_before_   = false;  // held: the whole viewport shows the picture

    // The frame's cost, smoothed; and what it was when the picture was kept.
    float cpu_avg_ = 0, gpu_avg_ = 0;
    gws::profile::Calm<std::pair<float, float>> shown_;   // the two, as they stand there
    float cpu_before_ = 0, gpu_before_ = 0;
    char  before_label_[96] = {};
};

LivePanel& live_panel();

}  // namespace schizo::editor
