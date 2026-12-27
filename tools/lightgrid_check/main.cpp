// ============================================================================
// lightgrid_check -- which lights a pixel goes through (light_grid.h). Runs without a
// graphics card: light_cells.comp and light_list.glsl do the same sums.
//
//   [1] a place in the view lies in the box of its cell, near and far, also with a shifted
//       projection, far from the world's origin and seen by a camera without perspective
//   [2] no light that reaches a place is missing from the list of its cell
//   [3] the lists are short: a cell does not get the lights of the whole view
//   [4] a spot light's ball holds its cone
//   [5] the sun and a light without a range are in every cell
// ============================================================================

#include "camera_depth.h"
#include "light_grid.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

using namespace gws::renderer::gpu;

namespace {

int g_failed = 0;
void check(bool ok, const char* what) {
    std::printf("[%s] %s\n", ok ? "OK  " : "FAIL", what);
    g_failed += ok ? 0 : 1;
}

Light lamp(const glm::vec3& at, float range, float type = 1.0f) {
    Light l{};
    l.position     = glm::vec4(at, type);
    l.direction    = glm::vec4(0.0f, -1.0f, 0.0f, 1.0f);
    l.color_radius = glm::vec4(1.0f, 1.0f, 1.0f, range);
    return l;
}

}  // namespace

int main() {
    std::mt19937 dice(7);
    const auto roll = [&dice](float low, float high) { return low + (high - low) * static_cast<float>(dice() % 100000u) / 100000.0f; };

    struct View { const char* name; glm::vec3 eye; glm::mat4 lens; bool flat; };
    glm::mat4 wide = glm::perspective(glm::radians(70.0f), 16.0f / 9.0f, 0.1f, 5000.0f);
    wide[1][1] *= -1.0f;
    glm::mat4 shifted = wide;
    shifted[2][0] += 0.004f;
    shifted[2][1] -= 0.003f;
    glm::mat4 flat = glm::ortho(-40.0f, 40.0f, -25.0f, 25.0f, 0.1f, 500.0f);
    flat[1][1] *= -1.0f;
    for (const View& v : {View{"a camera", {3.0f, 2.0f, -5.0f}, wide, false}, View{"a shifted picture", {3.0f, 2.0f, -5.0f}, shifted, false},
                          View{"far from the origin", {9000.0f, 150.0f, -7000.0f}, wide, false}, View{"no perspective", {3.0f, 20.0f, -5.0f}, flat, true}}) {
        const glm::vec3 look = glm::normalize(glm::vec3(0.4f, -0.15f, -1.0f));
        const glm::mat4 view = glm::lookAt(v.eye, v.eye + look, glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::mat4 proj = camera_depth(v.lens);
        std::vector<Light> lamps;
        std::vector<glm::vec4> seen;
        for (int i = 0; i < 1000; ++i) lamps.push_back(lamp(v.eye + look * 60.0f + glm::vec3(roll(-80, 80), roll(-20, 20), roll(-80, 80)), roll(0.5f, 6.0f)));
        const LightGrid grid = LightGrid::of(view, proj, v.eye, static_cast<uint32_t>(lamps.size()));
        for (const Light& l : lamps) seen.push_back(seen_ball(grid, light_ball(l)));

        const glm::mat4 back = glm::inverse(view);
        bool inside = true, all_there = true;
        double listed = 0.0, reaching = 0.0;
        constexpr int kPlaces = 4000;
        for (int i = 0; i < kPlaces; ++i) {
            // A place on the screen, at a depth of 5 cm to 400 m.
            const float far_off = 0.05f * std::pow(8000.0f, roll(0.0f, 1.0f));
            const float w = v.flat ? 1.0f : far_off;
            const glm::vec2 on(roll(-1.0f, 1.0f), roll(-1.0f, 1.0f));
            const glm::vec3 at((on.x * w - proj[3][0] + proj[2][0] * far_off) / proj[0][0], (on.y * w - proj[3][1] + proj[2][1] * far_off) / proj[1][1], far_off);
            const glm::vec3 place(back * glm::vec4(at.x, at.y, -at.z, 1.0f));
            const uint32_t cell = grid.cell_of(place);
            const LightGrid::Box box = grid.box(cell);
            const glm::vec3 slack = glm::vec3(2e-3f) * (1.0f + far_off);
            inside = inside && glm::all(glm::greaterThanEqual(at, box.low - slack)) && glm::all(glm::lessThanEqual(at, box.high + slack));
            for (size_t k = 0; k < lamps.size(); ++k) {
                const bool reaches = glm::length(place - glm::vec3(lamps[k].position)) < lamps[k].color_radius.w * kLightReach;
                const bool there   = ball_meets(seen[k], box);
                all_there = all_there && (there || !reaches);
                listed += there ? 1.0 : 0.0;
                reaching += reaches ? 1.0 : 0.0;
            }
        }
        std::printf("--- %s: of 1000 lights %.1f are in a place's list, %.1f reach it\n", v.name, listed / kPlaces, reaching / kPlaces);
        check(inside, "a place lies in the box of its cell");
        check(all_there, "every light that reaches a place is in its list");
        check(listed / kPlaces < 60.0, "and few others");
    }

    bool held = true;
    for (int i = 0; i < 20000; ++i) {
        Light l = lamp({roll(-5, 5), roll(-5, 5), roll(-5, 5)}, roll(1.0f, 20.0f), 2.0f);
        const glm::vec3 d = glm::normalize(glm::vec3(roll(-1, 1), roll(-1, 1), roll(-1, 1)) + glm::vec3(1e-4f));
        l.direction     = glm::vec4(d, 1.0f);
        l.attenuation.w = std::cos(glm::radians(roll(1.0f, 100.0f)));
        const glm::vec3 to = glm::normalize(glm::vec3(roll(-1, 1), roll(-1, 1), roll(-1, 1)) + glm::vec3(1e-4f));
        if (glm::dot(to, d) < l.attenuation.w) continue;
        const glm::vec3 place = glm::vec3(l.position) + to * roll(0.0f, l.color_radius.w * kLightReach);
        const glm::vec4 ball = light_ball(l);
        held = held && glm::length(place - glm::vec3(ball)) <= ball.w * 1.001f + 0.001f;
    }
    check(held, "a spot light's ball holds all of its cone");

    const LightGrid grid = LightGrid::of(glm::mat4(1.0f), camera_depth(wide), glm::vec3(0.0f), 2);
    bool everywhere = true;
    for (uint32_t c = 0; c < LightGrid::kCells; ++c)
        for (const Light& l : {lamp({0, 0, 0}, 300.0f, 0.0f), lamp({0, 500, 0}, 0.0f, 3.0f)}) everywhere = everywhere && ball_meets(seen_ball(grid, light_ball(l)), grid.box(c));
    check(everywhere, "the sun and a light without a range are in every cell");
    check(LightGrid::whole(3).cell_of({40.0f, 2.0f, -900.0f}) == 0u, "one cell for all of them is always the right one");

    std::printf("\n%d failed\n", g_failed);
    return g_failed ? 1 : 0;
}
