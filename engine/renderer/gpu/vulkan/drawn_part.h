/**
 * @file drawn_part.h
 * @brief The part of its pictures the scene is drawn into.
 *
 * To make new pictures for another size takes tens of milliseconds. So they are made for the
 * largest one, and a frame that has to be cheaper uses their upper left part. Every pass asks
 * drawn() how much of a picture to fill; its shader finds the part's places in a picture with
 * tools/drawn_part.glsl. vulkan_upscaler.h makes the whole picture out of it.
 *
 * It is one per program, like the pictures, and changes between two frames only.
 */
#pragma once

#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gws::renderer::gpu {

struct DrawnPart {
    glm::uvec2 size{0};      // what is drawn, in pixels of the G-buffer
    glm::uvec2 of{0};        // the G-buffer's size; 0: all of everything is drawn
    glm::vec2  before{1.0f}; // the last frame's share, for a shader that reads the last picture

    glm::vec2 share() const { return of.x == 0 || of.y == 0 ? glm::vec2(1.0f) : glm::vec2(size) / glm::vec2(of); }
};

inline DrawnPart& drawn_part() {
    static DrawnPart one;
    return one;
}

/// How much of a picture of `width` x `height` is drawn, whether that is the G-buffer's size or half of it.
inline VkExtent2D drawn(uint32_t width, uint32_t height) {
    const DrawnPart& p = drawn_part();
    if (p.of.x == 0 || p.of.y == 0 || p.size == p.of) return {width, height};
    const auto part = [](uint32_t n, uint32_t size, uint32_t of) {
        return std::clamp(static_cast<uint32_t>(uint64_t{n} * size / of), 1u, std::max(n, 1u));
    };
    return {part(width, p.size.x, p.of.x), part(height, p.size.y, p.of.y)};
}

/// The viewport and the scissor for it.
inline void draw_into_part(VkCommandBuffer cmd, uint32_t width, uint32_t height) {
    const VkExtent2D size = drawn(width, height);
    const VkViewport view{0.0f, 0.0f, static_cast<float>(size.width), static_cast<float>(size.height), 0.0f, 1.0f};
    const VkRect2D   cut{{0, 0}, size};
    vkCmdSetViewport(cmd, 0, 1, &view);
    vkCmdSetScissor(cmd, 0, 1, &cut);
}

/// `firstInstance` of the triangle that covers the screen: how its shader learns the share.
/// 15 bits each way; 0 when all of it is drawn.
inline uint32_t share_as_instance() {
    const glm::vec2 s = drawn_part().share();
    if (s.x >= 1.0f && s.y >= 1.0f) return 0;
    const auto bits = [](float f) { return static_cast<uint32_t>(std::lround(std::clamp(f, 0.0f, 1.0f) * 32767.0f)); };
    return bits(s.x) | bits(s.y) << 15;
}

}  // namespace gws::renderer::gpu
