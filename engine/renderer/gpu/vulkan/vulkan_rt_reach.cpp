#include "vulkan_rt_reach.h"

#include "light_grid.h"
#include "vulkan_ddgi_pass.h"
#include "vulkan_lighting_pass.h"
#include "vulkan_ssao_pass.h"
#include "vulkan_ssr_pass.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace gws::renderer::gpu {

bool RtReach::meets(const glm::vec3& centre, float r) const {
    if (everything) return true;
    if (radius > 0.0f) {
        const glm::vec3 d = centre - from;
        const float along = std::clamp(glm::dot(d, to_sun), 0.0f, kSunRay);
        const float room = radius + r + (along + r) * spread;
        const glm::vec3 off = d - to_sun * along;
        if (glm::dot(off, off) <= room * room) return true;
    }
    for (const Ball& b : lamps) {
        const glm::vec3 d = centre - b.at;
        if (glm::dot(d, d) <= (b.radius + r) * (b.radius + r)) return true;
    }
    return false;
}

float rt_lamp_reach(float brightness, float c, float l, float q) {
    // Where 1 / 2000 of a white surface's light is left: less than one step of the picture, also
    // when the exposure is a few stops up.
    const float want = brightness * 2000.0f - c;
    if (!(want > 0.0f)) return 0.0f;
    if (q > 1e-9f) return (-l + std::sqrt(l * l + 4.0f * q * want)) / (2.0f * q);
    return l > 1e-9f ? want / l : 1e9f;
}

RtReach rt_reach_of(const VulkanLightingPass* lighting, const VulkanSsaoPass* ssao, const VulkanSsrPass* ssr,
                    const VulkanDdgiPass* ddgi, const glm::vec3& camera) {
    if ((ssao && ssao->is_enabled() && ssao->uses_rt()) || (ssr && ssr->is_enabled() && ssr->uses_rt()) ||
        (ddgi && ddgi->is_enabled()))
        return RtReach::all();
    RtReach r;
    if (!lighting || !lighting->is_rt_enabled()) return r;
    for (uint32_t i = 0; i < lighting->get_light_count(); ++i) {
        const Light& l = lighting->get_light(i);
        if (l.casts_shadow == 0) continue;
        if (l.position.w < 0.5f) {
            const float reach = l.color_radius.w;      // its shadows' distance; 0: no end
            const glm::vec3 to_sun = -glm::vec3(l.direction);
            const float length = glm::length(to_sun);
            // Two suns, or one without an end: no tube holds that.
            if (reach <= 0.0f || !(length > 1e-6f) || r.radius > 0.0f) return RtReach::all();
            r.from   = camera;
            r.to_sun = to_sun / length;
            r.radius = reach;
            r.spread = lighting->shadow_softness() * 0.08f;
        } else {
            const float bright = std::max({l.color_radius.x, l.color_radius.y, l.color_radius.z}) * l.direction.w;
            float reach = rt_lamp_reach(bright, l.attenuation.x, l.attenuation.y, l.attenuation.z);
            if (l.color_radius.w > 0.0f) reach = std::min(reach, l.color_radius.w * kLightReach);
            if (reach > 0.0f) r.lamps.push_back({glm::vec3(l.position), reach});
        }
    }
    return r;
}

bool RtKeptReach::covers_sun(const RtReach& now) const {
    if (now.radius <= 0.0f) return true;
    if (kept_.radius <= 0.0f || now.spread > kept_.spread + 1e-6f) return false;
    // Both ends of the new tube lie inside the kept one, with its radius to spare.
    const float room = kept_.radius - now.radius;
    const glm::vec3 begin = now.from - kept_.from;
    const glm::vec3 end = begin + (now.to_sun - kept_.to_sun) * RtReach::kSunRay;
    return room >= 0.0f && glm::dot(begin, begin) <= room * room && glm::dot(end, end) <= room * room;
}

bool RtKeptReach::cover(const RtReach& now, uint32_t frame) {
    bool changed = !any_;
    any_ = true;
    if (now.everything) {
        all_seen_ = frame;
        changed = changed || !kept_.everything;
        kept_ = RtReach::all();
        lamp_seen_.clear();
        return changed;
    }
    // What is needed no longer is dropped after a while, not at once: a lamp at the edge of the
    // view comes and goes, and an effect may be switched back on.
    if (kept_.everything && !changed) {
        if (frame - all_seen_ < kStaleFrames) return false;
        kept_ = {};
        changed = true;
    }
    if (now.radius > 0.0f) {
        const float margin = std::clamp(now.radius * 0.15f, 16.0f, 64.0f);
        const bool covered = covers_sun(now);
        if (covered && kept_.radius <= now.radius + margin * 1.5f) sun_seen_ = frame;
        if (!covered || frame - sun_seen_ >= kStaleFrames) {
            kept_.from = now.from;
            kept_.to_sun = now.to_sun;
            kept_.radius = now.radius + margin;
            kept_.spread = now.spread;
            sun_seen_ = frame;
            changed = true;
        }
    } else if (kept_.radius > 0.0f && frame - sun_seen_ >= kStaleFrames) {
        kept_.radius = 0.0f;
        changed = true;
    }
    for (const RtReach::Ball& b : now.lamps) {
        bool covered = false;
        for (size_t i = 0; i < kept_.lamps.size() && !covered; ++i) {
            const RtReach::Ball& k = kept_.lamps[i];
            covered = glm::length(b.at - k.at) + b.radius <= k.radius;
            if (covered) lamp_seen_[i] = frame;
        }
        if (covered) continue;
        kept_.lamps.push_back({b.at, b.radius + std::max(4.0f, b.radius * 0.1f)});
        lamp_seen_.push_back(frame);
        changed = true;
    }
    const uint32_t patience = kept_.lamps.size() > 256 ? 1 : kStaleFrames;
    for (size_t i = kept_.lamps.size(); i-- > 0;) {
        if (frame - lamp_seen_[i] < patience) continue;
        kept_.lamps.erase(kept_.lamps.begin() + static_cast<std::ptrdiff_t>(i));
        lamp_seen_.erase(lamp_seen_.begin() + static_cast<std::ptrdiff_t>(i));
        changed = true;
    }
    return changed;
}

}  // namespace gws::renderer::gpu
