/**
 * @file vulkan_sun_shadows.h
 * @brief The sun's shadow maps over the frames: which are drawn again, and with what.
 *
 *   begin()   the camera and the sun of the frame, or none() when nothing throws a shadow
 *   choose()  what could throw one: from here on maps() and plants_for() are the frame's
 *   record()  draws the maps whose turn it is
 *
 * sun_maps.h says where the maps lie and when one is due.
 */
#pragma once

#include "culling.h"
#include "sun_maps.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace gws::renderer::gpu {

struct DrawItem;
class GpuInstances;
class VulkanShadowMap;

class SunShadows {
public:
    struct Frame {
        uint64_t  number = 0;
        glm::vec3 eye{0.0f};
        glm::vec3 ahead{0.0f};
        glm::vec3 sun{0.0f, -1.0f, 0.0f};
        float     distance = 250.0f;   // the player's shadow distance (m)
        bool      rays = false;        // rays find the shadows; the maps only have what they miss
    };
    struct Casters {
        std::array<std::span<const DrawItem>, 3> lists;
        std::function<bool(const DrawItem&)>     leave_out;      // null: all of them count
        bool                                     plants = false; // the card adds plants of its own
    };
    struct Stats { uint32_t maps = 0, draws = 0, triangles = 0; };

    void begin(const Frame& frame, uint32_t texels);
    void none() { on_ = false; plan_.forget(); }
    bool on() const { return on_; }

    void choose(const Casters& casters);
    SunMapSet maps() const { return on_ ? plan_.set(want_.texels) : SunMapSet{}; }
    /// For GpuInstances::record_cull: the maps drawn in this frame, null for the others.
    std::array<const glm::mat4*, kSunMaps> plants_for() const;

    /// What of `casters` lies in a box; nothing smaller than `least` metres.
    static void collect(const glm::mat4& view_proj, const Casters& casters, float least, std::vector<DrawItem>& out);

    /// A number for what they show, and whether it changes without the number knowing.
    static void describe(const std::vector<DrawItem>& draws, uint64_t& content, bool& moving);

    void record(VkCommandBuffer cmd, VulkanShadowMap& map, const GpuInstances* plants);
    const Stats& stats() const { return stats_; }

private:
    SunMapPlan       plan_;
    SunMapPlan::Want want_;
    bool             on_ = false;
    std::array<std::vector<DrawItem>, kSunMaps> draws_, moving_;   // what stands still, and what does not
    std::array<bool, kSunMaps>      due_{};
    std::array<bool, kSunMaps>      anew_{};    // what stands still is drawn again too
    std::array<bool, kSunMaps>      known_{};   // its picture holds something
    std::array<bool, kSunMaps>      still_{};   // VulkanShadowMap::keep_still has what stands still in it
    std::array<glm::mat4, kSunMaps> views_{};
    Stats stats_;
};

}  // namespace gws::renderer::gpu
