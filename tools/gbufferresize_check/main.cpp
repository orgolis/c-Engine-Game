// ============================================================================
// gbufferresize_check — VulkanGBuffer::resize must hand over its handles, not
// destroy them twice.
//
// resize() builds a new G-buffer and move-assigns it into *this. The defaulted
// move copies raw Vulkan handles and leaves them in the source as well, so the
// source's destructor used to destroy every handle *this had just taken over:
// a double destroy at the resize, then a use-after-free on the next frame.
// Nothing called resize() yet, which is why it stayed hidden; a viewport that
// follows the window will.
//
// Creates a real device with the validation layers on, resizes the G-buffer
// twice, records a geometry pass into the result, and tears everything down.
// The layers must report nothing. Without them installed the check still runs
// the sequence (a driver may crash on the double destroy) but cannot assert on
// what the layers would have said.
//
// Then the lines of View > Show (vulkan_debug_lines.h) over a picture that is larger than the
// G-buffer: whole in front of a surface, faint behind it, and still there after a resize.
// ============================================================================
#include "vulkan/vulkan_debug_lines.h"
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_g_buffer.h"

#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <string>
#include <vector>

using namespace gws::renderer::gpu;

namespace {
int g_pass = 0, g_fail = 0;
void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

void submit(VulkanDevice& device, const std::function<void(VkCommandBuffer)>& record) {
    VkDevice vk = device.get_device();
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool        = device.get_command_pool();
    ai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(vk, &ai, &cmd);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    record(cmd);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers    = &cmd;
    vkQueueSubmit(device.get_graphics_queue(), 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(device.get_graphics_queue());
    vkFreeCommandBuffers(vk, device.get_command_pool(), 1, &cmd);
}

constexpr glm::vec4 kGround(0.2f, 0.2f, 0.2f, 0.5f);      // the picture before the lines

/// A picture like the one the post-processing leaves, and what is in it after `lines`.
std::vector<glm::vec4> drawn_over(VulkanDevice& device, VulkanGBuffer& scene, VulkanDebugLines& pass, uint32_t w, uint32_t h,
                                  const std::vector<DebugLine>& lines, uint64_t version, bool linear) {
    VkDevice vk = device.get_device();
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = VK_FORMAT_R16G16B16A16_SFLOAT;
    ii.extent      = {w, h, 1};
    ii.mipLevels   = ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImage image = VK_NULL_HANDLE;
    vkCreateImage(vk, &ii, nullptr, &image);
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size  = VkDeviceSize{8} * w * h;
    ci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    vkCreateBuffer(vk, &ci, nullptr, &buffer);
    const auto memory = [&](const VkMemoryRequirements& need, VkMemoryPropertyFlags flags) {
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize  = need.size;
        ai.memoryTypeIndex = device.find_memory_type(need.memoryTypeBits, flags);
        VkDeviceMemory m = VK_NULL_HANDLE;
        vkAllocateMemory(vk, &ai, nullptr, &m);
        return m;
    };
    VkMemoryRequirements need{};
    vkGetImageMemoryRequirements(vk, image, &need);
    VkDeviceMemory image_memory = memory(need, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vkBindImageMemory(vk, image, image_memory, 0);
    vkGetBufferMemoryRequirements(vk, buffer, &need);
    VkDeviceMemory buffer_memory = memory(need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    vkBindBufferMemory(vk, buffer, buffer_memory, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = image;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = ii.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    vkCreateImageView(vk, &vi, nullptr, &view);

    submit(device, [&](VkCommandBuffer cmd) {
        const auto turn = [&](VkImageLayout from, VkImageLayout to) {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            b.oldLayout = from;
            b.newLayout = to;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = image;
            b.subresourceRange = vi.subresourceRange;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        };
        // The scene: a wall over its left half at depth 0.7, nothing in the right one.
        scene.begin_geometry_pass(cmd);
        VkClearAttachment wall{};
        wall.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        wall.clearValue.depthStencil = {0.7f, 0};
        const VkClearRect left{{{0, 0}, {scene.get_width() / 2, scene.get_height()}}, 0, 1};
        vkCmdClearAttachments(cmd, 1, &wall, 1, &left);
        scene.end_geometry_pass(cmd);

        turn(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkClearColorValue ground{{kGround.r, kGround.g, kGround.b, kGround.a}};
        vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &ground, 1, &vi.subresourceRange);
        turn(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        pass.draw(&device, cmd, {view, ii.format, w, h, scene.get_depth_view(), linear}, glm::mat4(1.0f), lines, version);
        turn(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent      = ii.extent;
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
    });
    std::vector<glm::vec4> out(size_t{w} * h);
    void* at = nullptr;
    vkMapMemory(vk, buffer_memory, 0, VK_WHOLE_SIZE, 0, &at);
    for (size_t i = 0; i < out.size(); ++i) out[i] = glm::unpackHalf4x16(static_cast<const uint64_t*>(at)[i]);
    pass.forget_target();      // this picture goes
    vkDestroyImageView(vk, view, nullptr);
    vkDestroyImage(vk, image, nullptr);
    vkDestroyBuffer(vk, buffer, nullptr);
    vkFreeMemory(vk, image_memory, nullptr);
    vkFreeMemory(vk, buffer_memory, nullptr);
    return out;
}

void debug_lines(VulkanDevice& device, VulkanGBuffer& scene) {
    VulkanDebugLines pass;
    const auto close = [](const glm::vec4& a, const glm::vec4& b) { return glm::all(glm::lessThan(glm::abs(a - b), glm::vec4(0.01f))); };
    const uint32_t w = 960, h = 540;
    const size_t y = 270, left = 240, right = 720;
    const std::vector<DebugLine> none, red{{{-1.0f, 0.001f, 0.5f}, {1.0f, 0.001f, 0.5f}, 0xFF0000FFu}};
    auto got = drawn_over(device, scene, pass, w, h, none, 1, false);
    check(!pass.made() && close(got[y * w + right], kGround), "without lines nothing is made and nothing is drawn");

    got = drawn_over(device, scene, pass, w, h, red, 2, false);
    size_t touched = 0;
    for (const glm::vec4& p : got) touched += close(p, kGround) ? 0 : 1;
    check(close(got[y * w + right], {1.0f, 0.0f, 0.0f, kGround.a}), "a line in front of everything has its own colour");
    check(close(got[y * w + left], {0.4f, 0.15f, 0.15f, kGround.a}), "a quarter of it is left behind a wall");
    check(touched > w - 4 && touched <= w, "and nothing else in the picture has changed (" + std::to_string(touched) + " dots)");

    const std::vector<DebugLine> on_it{{{-1.0f, 0.001f, 0.6995f}, {0.0f, 0.001f, 0.6995f}, 0xFF808080u}};
    got = drawn_over(device, scene, pass, w, h, on_it, 3, true);
    check(close(got[y * w + left], {0.216f, 0.216f, 0.216f, kGround.a}), "one that lies on the wall is whole; in a picture of linear light it looks the same");

    scene.resize(&device, 700, 394);
    got = drawn_over(device, scene, pass, 1400, 788, red, 4, false);
    check(close(got[394 * 1400 + 1050], {1.0f, 0.0f, 0.0f, kGround.a}) && close(got[394 * 1400 + 350], {0.4f, 0.15f, 0.15f, kGround.a}),
          "after a resize it is the same in the new pictures");
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== gbufferresize_check ===\n\n");

    VulkanDevice device;
    RenderConfig cfg{};
    cfg.window_width = 64; cfg.window_height = 64;
    cfg.enable_validation = true;
    cfg.app_name = "gbufferresize_check";
    try { device.initialize(cfg); }
    catch (const std::exception& e) {
        std::printf("SKIP gbufferresize_check: no Vulkan device (%s)\n", e.what());
        return 0;
    }
    const uint32_t before = VulkanDevice::validation_message_count();

    {
        GBufferConfig gc{};
        gc.width = 640; gc.height = 360;
        auto gb = VulkanGBuffer::create(&device, gc);
        check(gb != nullptr, "a G-buffer is created");
        if (gb) {
            gb->resize(&device, 800, 600);
            check(gb->get_width() == 800 && gb->get_height() == 600 &&
                  gb->get_normal_view() != VK_NULL_HANDLE && gb->get_render_pass() != VK_NULL_HANDLE,
                  "resize gives it the new size and live handles");
            gb->resize(&device, 1280, 720);
            check(gb->get_width() == 1280 && gb->get_height() == 720,
                  "a second resize works too");

            // Use it: record and submit an empty geometry pass on the resized
            // targets, so a handle destroyed by the resize would be caught here.
            submit(device, [&](VkCommandBuffer cmd) {
                gb->begin_geometry_pass(cmd);
                gb->end_geometry_pass(cmd);
            });
            check(true, "a geometry pass records and runs on the resized G-buffer");
            gb->resize(&device, 640, 360);
            debug_lines(device, *gb);
        }
        vkDeviceWaitIdle(device.get_device());
    }   // G-buffer destroyed here: must not touch anything twice

    const uint32_t msgs = VulkanDevice::validation_message_count() - before;
    if (device.validation_enabled())
        check(msgs == 0, "the validation layers reported nothing (" + std::to_string(msgs) + ")");
    else
        std::printf("  NOTE validation layers not installed: the layer assertion is skipped\n");

    device.shutdown();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail) std::printf("FAIL gbufferresize_check\n");
    return g_fail ? 1 : 0;
}
