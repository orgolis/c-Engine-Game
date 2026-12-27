// ============================================================================
// sunshadow_check -- where the sun's shadow maps lie and when one is drawn again
// (sun_maps.h). Runs without a graphics card; sun_shadow.glsl does the same sums.
//
//   [1] every place within the shadow distance lies in a map, wherever the camera walks
//   [2] near the camera the texels are fine, and each map's are finer than the next one's
//   [3] what the shaders are given says the same as the box
//   [4] a map that moves on moves by whole texels: a place keeps its spot in one
//   [5] nothing changes: nothing is drawn, but for a map now and then
//   [6] something changes: every map is drawn within its turn, the far ones never together
//   [7] a leap, another sun or another distance: drawn at once
// ============================================================================

#include "sun_maps.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>

using namespace gws::renderer::gpu;

namespace {

int g_failed = 0;
void check(bool ok, const char* what) {
    std::printf("[%s] %s\n", ok ? "OK  " : "FAIL", what);
    g_failed += ok ? 0 : 1;
}

/// A frame as SunShadows::choose does it. Gives back the maps drawn, a bit each.
uint32_t frame(SunMapPlan& plan, const SunMapPlan::Want& w, uint64_t content = 1, uint32_t moving = 0) {
    uint32_t drawn = 0;
    for (uint32_t i = 0; i < kSunMaps; ++i) {
        const SunMapPlan::Turn t = plan.turn(i, w);
        if (t == SunMapPlan::Turn::Keep) continue;
        const bool anew = plan.anew(i, w, content, moving);
        if (!anew && plan.at_rest(i, moving)) continue;
        plan.drew(i, w, content, moving, anew);
        drawn |= (anew ? 9u : 1u) << i;      // 8, 16, 32: what stands still too
    }
    return drawn;
}

glm::vec3 in_set(const SunMapSet& s, uint32_t i, const glm::vec3& p) {
    const glm::vec4 q(p, 1.0f);
    return {glm::dot(s.rows[i * 3], q), glm::dot(s.rows[i * 3 + 1], q), glm::dot(s.rows[i * 3 + 2], q)};
}

}  // namespace

int main() {
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> any(-1.0f, 1.0f);
    SunMapPlan::Want w;
    w.sun   = glm::normalize(glm::vec3(0.4f, -0.8f, 0.25f));
    w.ahead = {0.0f, 0.0f, -1.0f};

    {   // [1] [3]
        bool covered = true, same = true, ordered = true;
        for (const float reach : {40.0f, 120.0f, 250.0f, 500.0f}) {
            SunMapPlan plan;
            w.reach = reach;
            w.eye = {1200.0f, 30.0f, -800.0f};
            for (int f = 0; f < 400; ++f) {
                ++w.frame;
                w.eye += glm::vec3(0.4f, 0.02f, 0.3f);   // 30 m/s
                const float turn = static_cast<float>(f) * 0.03f;
                w.ahead = {std::sin(turn), 0.0f, std::cos(turn)};
                frame(plan, w);
                const SunMapSet s = plan.set(w.texels);
                for (int k = 0; k < 20; ++k) {
                    glm::vec3 to(any(rng), any(rng) * 0.4f, any(rng));
                    if (glm::length(to) > 1.0f) continue;
                    const glm::vec3 p = w.eye + to * reach;
                    float edge = 2.0f;
                    for (uint32_t i = 0; i < kSunMaps; ++i) {
                        edge = std::min(edge, plan.box(i).edge(p));
                        const glm::vec3 a = plan.box(i).place(p), b = in_set(s, i, p);
                        same = same && glm::length(a - b) < 1e-3f;
                        if (i == kSunMaps - 1) covered = covered && a.z > 0.0f && a.z < 1.0f;
                    }
                    covered = covered && edge < 1.0f;
                }
                for (uint32_t i = 0; i + 1 < kSunMaps; ++i) ordered = ordered && plan.box(i).texel < plan.box(i + 1).texel;
            }
        }
        check(covered, "[1] every place within the shadow distance lies in a map");
        check(ordered, "[2] each map is finer than the next");
        check(same, "[3] the shaders are given the same boxes");
    }
    {   // [2]
        w.reach = 1000.0f;
        w.eye = {0.0f, 2.0f, 0.0f};
        w.ahead = {0.0f, 0.0f, -1.0f};
        const SunBox b = SunMapPlan::box_for(0, w);
        check(b.texel <= 0.032f, "[2] about 3 cm a texel near the camera, also at the largest distance");
        check(b.edge(w.eye) < 0.85f && b.edge(w.eye + w.ahead * 25.0f) < 0.95f, "[2] the first map holds the camera and what it looks at");
        w.ahead = {0.0f, -1.0f, 0.0f};
        check(SunMapPlan::box_for(0, w).edge(w.eye) < 0.1f, "[2] and lies around it when it looks down");
        w.ahead = {0.0f, 0.0f, -1.0f};
    }
    {   // [4]
        bool whole = true;
        const glm::vec3 p(3.7f, 1.2f, -8.3f);
        for (int k = 0; k < 50; ++k) {
            const SunBox a = sun_box({any(rng) * 9.0f, any(rng), any(rng) * 9.0f}, w.sun, 32.0f, 300.0f, 2048);
            const SunBox b = sun_box({any(rng) * 9.0f, any(rng), any(rng) * 9.0f}, w.sun, 32.0f, 300.0f, 2048);
            const glm::vec3 d = (a.place(p) - b.place(p)) * 2048.0f;
            whole = whole && std::abs(d.x - std::round(d.x)) < 0.02f && std::abs(d.y - std::round(d.y)) < 0.02f;
        }
        check(whole, "[4] a box moves by whole texels");
    }
    {   // [5]
        SunMapPlan plan;
        w.reach = 250.0f;
        w.frame = 100;
        check(frame(plan, w) == 63u, "[5] the first frame draws all three");
        int drawn = 0;
        for (int f = 0; f < 64 * 4; ++f) { ++w.frame; const uint32_t d = frame(plan, w); drawn += (d & 1) + (d >> 1 & 1) + (d >> 2 & 1); }
        check(drawn <= 12, "[5] a still picture hardly draws any");
    }
    {   // [6]
        SunMapPlan plan;
        frame(plan, w);
        int last[kSunMaps] = {}, longest[kSunMaps] = {}, together = 0, whole = 0;
        for (int f = 1; f < 400; ++f) {
            ++w.frame;
            const uint32_t d = frame(plan, w, 1, 1);
            together += (d & 6u) == 6u ? 1 : 0;
            whole += (d >> 3 & 1) + (d >> 4 & 1) + (d >> 5 & 1);
            for (uint32_t i = 0; i < kSunMaps; ++i) {
                if (d >> i & 1u) last[i] = f;
                longest[i] = std::max(longest[i], f - last[i]);
            }
        }
        check(longest[0] == 0 && longest[1] == 1 && longest[2] == 3, "[6] a map something moves in is drawn at every turn");
        check(together == 0, "[6] never both far ones in a frame");
        check(whole <= 3 * 400 / 64 + 3, "[6] and what stands still in it hardly ever");
        SunMapPlan still;
        frame(still, w);
        uint32_t d = 0;
        for (int f = 0; f < 20; ++f) { ++w.frame; d |= frame(still, w, 2); }
        check(d == 63u, "[6] other contents are drawn, far off a little later");
        whole = 0;
        for (int f = 0; f < 160; ++f) { ++w.frame; d = frame(still, w, 3 + f / 2 % 2); whole += (d >> 4 & 1) + (d >> 5 & 1); }
        check(whole <= 160 / 8 + 160 / 16 + 6, "[6] what comes and goes does not have the far ones drawn every time");
        for (int f = 0; f < 40; ++f) { ++w.frame; frame(still, w, 5, 1); }
        d = 0;
        for (int f = 0; f < 4; ++f) { ++w.frame; d |= frame(still, w, 6, 0); }
        check(d == 63u, "[6] what came to rest is drawn within four frames");
    }
    {   // [7]
        SunMapPlan plan;
        frame(plan, w);
        ++w.frame;
        w.eye += glm::vec3(200.0f, 0.0f, 0.0f);
        check(frame(plan, w) == 63u, "[7] after a leap all of them are drawn at once");
        ++w.frame;
        w.sun = glm::normalize(glm::vec3(-0.4f, -0.8f, 0.25f));
        check(frame(plan, w) == 63u, "[7] with another sun too");
        ++w.frame;
        w.reach = 120.0f;
        check(frame(plan, w) == 63u, "[7] and with another shadow distance");
        plan.forget();
        ++w.frame;
        check(frame(plan, w) == 63u, "[7] and when the sun comes back");
    }
    std::printf("%s\n", g_failed ? "FAILED" : "sunshadow_check: all good");
    return g_failed ? 1 : 0;
}
