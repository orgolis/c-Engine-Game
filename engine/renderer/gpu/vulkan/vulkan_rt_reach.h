/**
 * @file vulkan_rt_reach.h
 * @brief Where the rays of a frame can go, so that only what they can meet is in the
 *        ray-traced scene (vulkan_rt_scene.h).
 *
 *   - The sun's shadows: a ray leaves what is lit within the shadow distance of the camera and
 *     goes 1000 m towards the sun. That is a tube from the camera to the sun, as wide as the
 *     shadow distance.
 *   - A lamp's shadows: a ray goes from what the lamp lights to the lamp. That is a ball round
 *     the lamp, as large as its light can still be seen.
 *   - Reflections, bounced light and occlusion by rays leave any point in sight: everything.
 *
 * Without a user of rays there is no reach, and the ray-traced scene lets go of its memory.
 */
#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace gws::renderer::gpu {

class VulkanLightingPass;
class VulkanSsaoPass;
class VulkanSsrPass;
class VulkanDdgiPass;

struct RtReach {
    bool everything = false;
    /// The sun's tube. A radius of 0: no sun.
    glm::vec3 from{0.0f};
    glm::vec3 to_sun{0.0f, 1.0f, 0.0f};
    float     radius = 0.0f;
    float     spread = 0.0f;     // how much wider a metre along it: the sun is a disc, not a point
    struct Ball {
        glm::vec3 at{0.0f};
        float     radius = 0.0f;
    };
    std::vector<Ball> lamps;

    static constexpr float kSunRay = 1000.0f;   // as long as the shader's (lighting_pass.frag)

    static RtReach all() { RtReach r; r.everything = true; return r; }
    /// Does any ray go anywhere?
    bool needed() const { return everything || radius > 0.0f || !lamps.empty(); }
    /// Can a ray meet something inside this ball?
    bool meets(const glm::vec3& centre, float r) const;
};

/// How far from a lamp its light can still be seen, for the falloff 1 / (c + l d + q d^2).
float rt_lamp_reach(float brightness, float c, float l, float q);

/// What this frame's passes trace. Any of them may be null. The lights must be set.
RtReach rt_reach_of(const VulkanLightingPass* lighting, const VulkanSsaoPass* ssao, const VulkanSsrPass* ssr,
                    const VulkanDdgiPass* ddgi, const glm::vec3& camera);

/// The reach that is kept while the camera moves: a little wider than what a frame needs, and
/// made again only when that no longer covers it. So walking does not change the ray-traced
/// scene every frame.
class RtKeptReach {
public:
    /// Makes it cover `now`. True when it changed: what is in the ray-traced scene must be
    /// chosen again. `frame` counts up.
    bool cover(const RtReach& now, uint32_t frame);
    const RtReach& reach() const { return kept_; }
    void forget() { *this = {}; }

    static constexpr uint32_t kStaleFrames = 600;   // what was not needed for so long is dropped

private:
    bool covers_sun(const RtReach& now) const;
    RtReach               kept_;
    std::vector<uint32_t> lamp_seen_;     // the last frame each kept lamp was needed
    uint32_t              sun_seen_ = 0;  // the last frame the sun's tube was needed, and needed so wide
    uint32_t              all_seen_ = 0;
    bool                  any_ = false;
};

}  // namespace gws::renderer::gpu
