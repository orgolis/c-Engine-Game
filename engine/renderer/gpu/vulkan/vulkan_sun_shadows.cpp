#include "vulkan_sun_shadows.h"

#include "profiler/profiler.h"
#include "vulkan_gpu_instances.h"
#include "vulkan_scene_material.h"
#include "vulkan_render_graph.h"
#include "vulkan_scene_mesh.h"
#include "vulkan_shadow_map.h"
#include "jobs/job_system.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace gws::renderer::gpu {
namespace {

uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}

uint64_t number_of(const DrawItem& d) {
    uint64_t h = mix(reinterpret_cast<uintptr_t>(d.mesh), reinterpret_cast<uintptr_t>(d.material));
    h = mix(h, (static_cast<uint64_t>(d.submesh_index) << 32) | d.mesh->vertex_count());
    for (int c = 0; c < 4; ++c)
        h = mix(h, (static_cast<uint64_t>(std::bit_cast<uint32_t>(d.model[c].x)) << 32) ^
                   (static_cast<uint64_t>(std::bit_cast<uint32_t>(d.model[c].y)) << 16) ^ std::bit_cast<uint32_t>(d.model[c].z));
    return h;
}

}  // namespace

void SunShadows::begin(const Frame& f, uint32_t texels) {
    on_ = true;
    want_.frame  = f.number;
    want_.eye    = f.eye;
    want_.ahead  = f.ahead;
    want_.sun    = f.sun;
    // With rays the maps are for the plants, the fog and the shafts of light: not as far.
    want_.reach  = f.rays ? std::clamp(f.distance * 0.75f, SunMapPlan::kNearest * 1.25f, 240.0f) : f.distance;
    want_.texels = texels;
}

namespace {

/// Whether all that throws a shadow into `inner` is among what throws one into `outer`.
bool holds(const SunBox& outer, const SunBox& inner) {
    if (outer.sun != inner.sun || outer.deep != inner.deep) return false;
    const glm::vec3 c = outer.place(inner.centre) * 2.0f - 1.0f;
    const float r = inner.half / outer.half;
    return std::abs(c.x) + r <= 1.0f && std::abs(c.y) + r <= 1.0f;
}

float size_of(const DrawItem& d) {
    const AABB& b = d.mesh->bounding_box();
    const float scale = std::max({glm::length(glm::vec3(d.model[0])), glm::length(glm::vec3(d.model[1])), glm::length(glm::vec3(d.model[2]))});
    return glm::length(b.max - b.min) * scale;
}

bool moves(const DrawItem& d) { return d.moved != 0 || d.mesh->shape_changes(); }

/// One look at everything there is, for all the maps whose turn it is.
struct Search {
    static constexpr uint8_t kMoves = 1u << 7;
    const SunShadows::Casters*    casters = nullptr;
    std::span<const DrawItem>     list;
    std::array<uint32_t, kSunMaps> maps{};       // the largest first
    std::array<bool, kSunMaps>    within{};      // it lies in the one before
    std::array<Frustum, kSunMaps> frustum{};
    std::array<float, kSunMaps>   least{};       // metres: a smaller thing's shadow is not seen in it
    uint32_t                      count = 0;
    std::vector<uint8_t>          in;            // for each draw: a bit for each map it is drawn into
    std::vector<uint64_t>         number;

    void look(size_t k) {
        const DrawItem& d = list[k];
        in[k] = 0;
        if (!d.mesh || !d.casts_shadow) return;
        uint8_t found = 0;
        bool    before = true;
        for (uint32_t n = 0; n < count; ++n) {
            before = (before || !within[n]) && frustum_keeps(d, frustum[n]);
            if (before) found |= static_cast<uint8_t>(1u << maps[n]);
        }
        if (!found) return;
        const float size = size_of(d);
        for (uint32_t n = 0; n < count; ++n) if (size < least[n]) found &= static_cast<uint8_t>(~(1u << maps[n]));
        if (!found || (casters->leave_out && casters->leave_out(d))) return;
        if (moves(d)) found |= kMoves;
        else number[k] = number_of(d);
        in[k] = found;
    }
};

}  // namespace

void SunShadows::describe(const std::vector<DrawItem>& draws, uint64_t& content, bool& moving) {
    content = draws.size();
    moving  = false;
    for (const DrawItem& d : draws) {
        moving  = moving || d.moved != 0 || d.mesh->shape_changes();
        content = mix(content, number_of(d));
    }
}

void SunShadows::choose(const Casters& casters) {
    due_.fill(false);
    if (!on_) return;
    GWS_PROFILE_ZONE("sun_shadow_casters");
    static Search s;   // keeps its room
    s.casters = &casters;
    s.count   = 0;
    std::array<bool, kSunMaps>     asked{};
    std::array<uint64_t, kSunMaps> content{};
    SunBox before;
    for (uint32_t i = kSunMaps; i-- > 0;) {
        if (plan_.turn(i, want_) == SunMapPlan::Turn::Keep) continue;
        const SunBox box = SunMapPlan::box_for(i, want_);
        const uint32_t n = s.count++;
        s.maps[n]    = i;
        s.within[n]  = n > 0 && holds(before, box);
        s.frustum[n] = Frustum::from_matrix(box.view_proj);
        s.least[n]   = i > 0 ? box.texel : 0.0f;   // smaller than a texel: nobody sees that shadow
        before   = box;
        asked[i] = true;
        draws_[i].clear();
        moving_[i].clear();
    }
    if (s.count == 0) return;
    auto& jobs = gws::jobs::JobSystem::instance();
    for (const auto& list : casters.lists) {
        s.list = list;
        s.in.resize(list.size());
        s.number.resize(list.size());
        if (list.size() >= 2048 && jobs.initialized()) jobs.parallel_for(0, list.size(), [&](size_t k) { s.look(k); });
        else for (size_t k = 0; k < list.size(); ++k) s.look(k);
        for (size_t k = 0; k < list.size(); ++k) {
            if (s.in[k] == 0) continue;
            for (uint32_t i = 0; i < kSunMaps; ++i) {
                if (!(s.in[k] >> i & 1u)) continue;
                if (s.in[k] & Search::kMoves) { moving_[i].push_back(list[k]); continue; }
                draws_[i].push_back(list[k]);
                content[i] = mix(content[i], s.number[k]);
            }
        }
    }
    for (uint32_t i = 0; i < kSunMaps; ++i) {
        if (!asked[i]) continue;
        const uint32_t moving = static_cast<uint32_t>(moving_[i].size()) + (casters.plants ? 1u : 0u);
        const bool     anew   = plan_.anew(i, want_, content[i], moving);
        if (!anew && plan_.at_rest(i, moving)) continue;
        plan_.drew(i, want_, content[i], moving, anew);
        views_[i] = plan_.box(i).view_proj;
        due_[i]   = true;
        anew_[i]  = anew;
    }
}

std::array<const glm::mat4*, kSunMaps> SunShadows::plants_for() const {
    std::array<const glm::mat4*, kSunMaps> v{};
    for (uint32_t i = 0; i < kSunMaps; ++i) v[i] = on_ && due_[i] ? &views_[i] : nullptr;
    return v;
}

void SunShadows::record(VkCommandBuffer cmd, VulkanShadowMap& map, const GpuInstances* plants) {
    stats_ = {};
    for (uint32_t i = 0; i < kSunMaps; ++i) {
        const bool draw = on_ && due_[i];
        if (!draw && known_[i]) continue;   // a picture nobody drew yet is emptied, so it can be bound
        known_[i] = true;
        if (!draw) {
            map.begin_directional_pass(cmd, i);
            map.end_pass(cmd);
            continue;
        }
        const auto put = [&](const std::vector<DrawItem>& list) {
            uint32_t draws = 0, triangles = 0;
            map.draw_items(cmd, glm::mat4(1.0f), views_[i], want_.eye, list.data(), list.size(), &draws, &triangles);
            stats_.draws += draws;
            stats_.triangles += triangles;
        };
        // Where something moves, what stands still is kept in a picture of its own, and only
        // what moves is drawn in most frames.
        if (anew_[i]) still_[i] = false;
        const bool moves = plants || !moving_[i].empty();
        if (moves && !still_[i] && map.keep_still()) {
            map.begin_still_pass(cmd, i);
            put(draws_[i]);
            map.end_pass(cmd);
            still_[i] = true;
        }
        if (still_[i]) {
            map.begin_pass_over_still(cmd, i);
        } else {
            map.begin_directional_pass(cmd, i);
            put(draws_[i]);
        }
        if (!moving_[i].empty()) put(moving_[i]);
        if (plants) map.draw_gpu_instances(cmd, *plants, views_[i], 1 + i);
        map.end_pass(cmd);
        ++stats_.maps;
    }
}

}  // namespace gws::renderer::gpu
