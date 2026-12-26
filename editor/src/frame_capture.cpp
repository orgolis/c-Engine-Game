#include "frame_capture.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <glm/gtc/packing.hpp>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#include <stb_image_write.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

using gws::renderer::gpu::VulkanDevice;
using gws::renderer::gpu::VulkanSwapchain;

namespace {

struct Use {
    VkImageLayout        layout;
    VkAccessFlags        access;
    VkPipelineStageFlags stage;
};

// Copies `src` into a buffer of its own. The image is in `before` and is handed
// back in `after`.
bool record_copy(VulkanDevice& device, VkImage src, VkCommandBuffer cmd, Use before, Use after, FrameCapture& cap) {
    VkDevice vk = device.get_device();
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = VkDeviceSize(cap.w) * cap.h * cap.bytes_per_pixel;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(vk, &bi, nullptr, &cap.buf) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk, cap.buf, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = device.find_memory_type(
        req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &cap.mem) != VK_SUCCESS) {
        vkDestroyBuffer(vk, cap.buf, nullptr);
        cap.buf = VK_NULL_HANDLE;
        return false;
    }
    vkBindBufferMemory(vk, cap.buf, cap.mem, 0);

    const Use read{VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT};
    auto barrier = [&](const Use& from, const Use& to) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = from.layout;
        b.newLayout = to.layout;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = src;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.srcAccessMask = from.access;
        b.dstAccessMask = to.access;
        vkCmdPipelineBarrier(cmd, from.stage, to.stage, 0, 0, nullptr, 0, nullptr, 1, &b);
    };
    barrier(before, read);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {cap.w, cap.h, 1};
    vkCmdCopyImageToBuffer(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, cap.buf, 1, &region);
    barrier(read, after);
    return true;
}

// Calls `use` with the pixels and frees the capture. False if there were none.
template <class F>
bool read_and_free(VulkanDevice& device, FrameCapture& cap, F&& use) {
    if (cap.buf == VK_NULL_HANDLE) return false;
    VkDevice vk = device.get_device();
    void* mapped = nullptr;
    const bool ok = vkMapMemory(vk, cap.mem, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped != nullptr;
    if (ok) {
        use(static_cast<const uint8_t*>(mapped));
        vkUnmapMemory(vk, cap.mem);
    }
    vkFreeMemory(vk, cap.mem, nullptr);
    vkDestroyBuffer(vk, cap.buf, nullptr);
    cap = FrameCapture{};
    return ok;
}

// TGA needs no library: 18 bytes of header and raw BGR, which is exactly the
// swapchain's channel order.
void write_tga(const std::string& path, uint32_t w, uint32_t h, const std::vector<uint8_t>& bgr_top_down) {
    const uint8_t hdr[18] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                             uint8_t(w & 0xFF), uint8_t((w >> 8) & 0xFF),
                             uint8_t(h & 0xFF), uint8_t((h >> 8) & 0xFF), 24, 0x20};   // top-down
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(hdr), 18);
    f.write(reinterpret_cast<const char*>(bgr_top_down.data()), static_cast<std::streamsize>(bgr_top_down.size()));
}

} // namespace

// The readback is recorded into the final frame's own command buffer, while the
// swapchain image is still acquired. It used to run as a separate submission
// after the present, on an image no longer owned by the application, which the
// validation layers flag.
bool record_swapchain_capture(VulkanDevice& device, VulkanSwapchain* swapchain, uint32_t image_index,
                              VkCommandBuffer cmd, FrameCapture& cap) {
    if (swapchain == nullptr || cmd == VK_NULL_HANDLE) return false;
    cap.w = swapchain->get_width();
    cap.h = swapchain->get_height();
    cap.bytes_per_pixel = 4;
    // The UI pass left the image in PRESENT_SRC; read it, then hand it back.
    return record_copy(device, swapchain->get_image(image_index), cmd,
                       {VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT},
                       {VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT}, cap);
}

void write_swapchain_capture(VulkanDevice& device, FrameCapture& cap, const std::string& path) {
    const uint32_t w = cap.w, h = cap.h;
    read_and_free(device, cap, [&](const uint8_t* px) {
        // Swapchain is B8G8R8A8, which is already TGA's channel order.
        // Rows bottom-up here (the default of the format): what reads these
        // files has always got them so.
        std::vector<uint8_t> out;
        out.reserve(18 + size_t(w) * h * 3);
        const uint8_t hdr[18] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                 uint8_t(w & 0xFF), uint8_t((w >> 8) & 0xFF),
                                 uint8_t(h & 0xFF), uint8_t((h >> 8) & 0xFF), 24, 0};
        out.insert(out.end(), hdr, hdr + 18);
        double   lum_sum = 0.0;
        uint64_t white_px = 0;
        for (int y = int(h) - 1; y >= 0; --y) {
            const uint8_t* row = px + size_t(y) * w * 4;
            for (uint32_t x = 0; x < w; ++x) {
                const uint8_t b = row[x * 4 + 0], g = row[x * 4 + 1], r = row[x * 4 + 2];
                out.push_back(b);
                out.push_back(g);
                out.push_back(r);
                lum_sum += (0.2126 * r + 0.7152 * g + 0.0722 * b);
                if (r > 250 && g > 250 && b > 250) ++white_px;
            }
        }
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
        const double total = double(w) * h;
        // The numbers matter as much as the file: they make "the screen is
        // white" a measurement rather than a description.
        spdlog::info("[screenshot] wrote {} ({}x{}) — mean luminance {:.1f}/255, pure-white pixels {:.1f}%",
                     path, w, h, lum_sum / total, 100.0 * double(white_px) / total);
    });
}

bool record_picture_capture(VulkanDevice& device, VkImage image, uint32_t w, uint32_t h, VkCommandBuffer cmd,
                            FrameCapture& cap) {
    if (image == VK_NULL_HANDLE || cmd == VK_NULL_HANDLE || w == 0 || h == 0) return false;
    cap.w = w;
    cap.h = h;
    cap.bytes_per_pixel = 8;   // R16G16B16A16_SFLOAT
    return record_copy(device, image, cmd,
                       {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT},
                       {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT}, cap);
}

CapturedPicture take_capture(VulkanDevice& device, FrameCapture& cap) {
    CapturedPicture p;
    p.w = cap.w;
    p.h = cap.h;
    p.bytes_per_pixel = cap.bytes_per_pixel;
    const size_t size = size_t(p.w) * p.h * p.bytes_per_pixel;
    read_and_free(device, cap, [&](const uint8_t* px) { p.bytes.assign(px, px + size); });
    return p;
}

bool write_png(const CapturedPicture& p, const std::string& path) {
    const size_t pixels = size_t(p.w) * p.h;
    if (pixels == 0 || p.bytes.size() != pixels * p.bytes_per_pixel) return false;
    std::vector<uint8_t> rgb(pixels * 3);
    double sum = 0.0;
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t* px = &p.bytes[i * p.bytes_per_pixel];
        if (p.bytes_per_pixel == 4) {
            rgb[i * 3] = px[2]; rgb[i * 3 + 1] = px[1]; rgb[i * 3 + 2] = px[0];
        } else {
            uint16_t half[3];
            std::memcpy(half, px, sizeof half);
            for (int c = 0; c < 3; ++c) {
                const float v = glm::unpackHalf1x16(half[c]);
                // `v > 0` is false for "not a number" too.
                rgb[i * 3 + c] = v > 0.0f ? static_cast<uint8_t>(std::min(v, 1.0f) * 255.0f + 0.5f) : uint8_t(0);
            }
        }
        sum += 0.2126 * rgb[i * 3] + 0.7152 * rgb[i * 3 + 1] + 0.0722 * rgb[i * 3 + 2];
    }
    std::error_code ec;
    const std::filesystem::path file(path);
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    const int coded = f ? stbi_write_png_to_func(
        [](void* to, void* data, int size) {
            static_cast<std::ofstream*>(to)->write(static_cast<const char*>(data), size);
        }, &f, int(p.w), int(p.h), 3, rgb.data(), int(p.w) * 3) : 0;
    f.close();
    const bool written = coded != 0 && !f.fail();
    if (written) spdlog::info("[picture] wrote {} ({}x{}), mean brightness {:.1f} of 255", path, p.w, p.h, sum / double(pixels));
    else         spdlog::error("[picture] could not write {}", path);
    return written;
}

bool write_picture_png(VulkanDevice& device, FrameCapture& cap, const std::string& path) {
    return write_png(take_capture(device, cap), path);
}

void hold_swapchain_capture(VulkanDevice& device, FrameCapture& cap, uint32_t frame, std::vector<HeldShot>& held) {
    const uint32_t full_w = cap.w;
    HeldShot s;
    s.frame = frame;
    s.w = cap.w / 2;
    s.h = cap.h / 2;
    if (!read_and_free(device, cap, [&](const uint8_t* px) {
            s.bgr.resize(size_t(s.w) * s.h * 3);
            for (uint32_t y = 0; y < s.h; ++y)
                for (uint32_t x = 0; x < s.w; ++x) {
                    const uint8_t* p = px + (size_t(y * 2) * full_w + x * 2) * 4;
                    uint8_t* o = &s.bgr[(size_t(y) * s.w + x) * 3];
                    o[0] = p[0]; o[1] = p[1]; o[2] = p[2];
                }
        })) return;
    held.push_back(std::move(s));
}

void write_held_shots(const std::vector<HeldShot>& held, const std::string& path) {
    for (const HeldShot& s : held) {
        std::string p = path;
        const size_t dot = p.rfind('.');
        p.insert(dot == std::string::npos ? p.size() : dot, "_" + std::to_string(s.frame));
        write_tga(p, s.w, s.h, s.bgr);
    }
    if (!held.empty()) spdlog::info("[screenshot] wrote {} held frame(s) ({}x{})", held.size(), held[0].w, held[0].h);
}
