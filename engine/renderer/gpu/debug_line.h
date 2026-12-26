#pragma once

// A line in the world, drawn over the finished picture (vulkan/vulkan_debug_lines.h).
// No Vulkan in here: what makes the lines runs without a device.

#include <glm/glm.hpp>

#include <cstdint>

namespace gws::renderer::gpu {

struct DebugLine {
    glm::vec3 a{0.0f}, b{0.0f};
    uint32_t  rgba = 0xFFFFFFFFu;      ///< as it should look; red in the lowest byte, how opaque in the highest
};
static_assert(sizeof(DebugLine) == 28, "the card reads them as they are");

}  // namespace gws::renderer::gpu
