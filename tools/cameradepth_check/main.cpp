// ============================================================================
// cameradepth_check -- the camera's depth: 1 at the near plane, 0 at the far one
// (engine/renderer/gpu/vulkan/camera_depth.h). Runs without a graphics card.
//
// Turned the usual way round, a scene with Near 0.1 showed nothing past some 7 km
// whatever Far said, told walls 10 km away apart only when 30 m lay between them,
// and read positions back metres off. The checks here are what that must not come
// back to:
//   [1] near is 1, far is 0, and x, y and w are what glm's projection gives
//   [2] a place read back from its depth is where it was, near and far, also far
//       from the world's origin
//   [3] of two walls the nearer one wins, 10 km away too
//   [4] what is drawn is never taken for the sky
//   [5] the frustum keeps what the picture shows
//   [6] a far plane too far for a float is one at infinity, not a NaN
//   [7] the same view with a farther far plane (the water's)
//   [8] what an earlier frame hid: behind a wall yes, the wall itself never
//   [9] and after the camera has moved on, what it may have uncovered no longer
//   [10] what is large, reaches past that picture or lies round the camera (HzbView)
//   [11] no shader goes by the old numbers
//   [12] a cluster of triangles is left out for showing its back only when the card
//        would drop every one of them (cluster_faces_away)
//   [13] how far a point has come on the screen since the last frame, and when there is
//        no last frame to go on from (LastView)
// ============================================================================

#include "camera_depth.h"
#include "culling.h"
#include "hzb_test.h"
#include "hzb_view.h"
#include "last_view.h"
#include "upscale_frame.h"

#include <glm/gtc/matrix_transform.hpp>
#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace gws::renderer::gpu;

namespace {

int g_passed = 0, g_failed = 0;
void check(bool ok, const std::string& what) {
    std::printf("  %s %s\n", ok ? "OK  " : "FAIL", what.c_str());
    (ok ? g_passed : g_failed)++;
}

glm::mat4 lens(float near_plane, float far_plane, float fov = 45.0f) {
    glm::mat4 p = glm::perspective(glm::radians(fov), 1920.0f / 1032.0f, near_plane, far_plane);
    p[1][1] *= -1.0f;   // as the editor does it, before it turns the depth round
    return camera_depth(p);
}

float depth_at(const glm::mat4& proj, float metres) {   // of a surface that far along the view, as the card stores it
    const glm::vec4 c = proj * glm::vec4(0.0f, 0.0f, -metres, 1.0f);
    return c.z / c.w;
}

std::string text_of(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

struct Range { float n, f; };
constexpr Range kRanges[] = {{0.1f, 100.0f}, {0.1f, 1000.0f}, {0.2f, 20000.0f}, {0.1f, 100000.0f}, {1.0f, 100000.0f}, {0.05f, 25000.0f}};

}  // namespace

int main(int, char** argv) {
    std::printf("cameradepth_check\n[1] near is 1, far is 0\n");
    {
        bool ends = true, rest = true, falls = true;
        for (const Range& r : kRanges) {
            const glm::mat4 p = lens(r.n, r.f);
            glm::mat4 g = glm::perspective(glm::radians(45.0f), 1920.0f / 1032.0f, r.n, r.f);
            g[1][1] *= -1.0f;
            ends = ends && std::fabs(depth_at(p, r.n) - 1.0f) < 1e-5f && std::fabs(depth_at(p, r.f)) < 1e-6f;
            for (int c = 0; c < 4; ++c) rest = rest && p[c][0] == g[c][0] && p[c][1] == g[c][1] && p[c][3] == g[c][3];
            float last = 2.0f;
            for (float d = r.n; d < r.f; d *= 1.01f) { const float z = depth_at(p, d); falls = falls && z < last; last = z; }
        }
        check(ends, "1 at the near plane and 0 at the far one, for six pairs of them");
        check(rest, "x, y and w are what glm's projection gives");
        check(falls, "and it falls with every step of a hundredth in between");

        const glm::mat4 o = camera_depth(glm::ortho(-10.0f, 10.0f, -10.0f, 10.0f, 0.5f, 200.0f));
        check(std::fabs(depth_at(o, 0.5f) - 1.0f) < 1e-6f && std::fabs(depth_at(o, 200.0f)) < 1e-6f &&
              std::fabs(depth_at(o, 100.25f) - 0.5f) < 1e-6f, "a camera without perspective: the same, and evenly");
    }

    std::printf("[2] a place read back from its depth\n");
    {
        // As the shaders do it: from the picture's x and y and the stored depth, through
        // the inverse of view and projection. Once relative to the camera (lighting,
        // ambient occlusion, reflections), once in the world (water, fog, clouds).
        std::mt19937 rng(11);
        std::uniform_real_distribution<float> one(-1.0f, 1.0f);
        const glm::mat4 p = lens(0.1f, 25000.0f);
        const auto worst_at = [&](const glm::vec3& eye, float metres, bool world) {
            float worst = 0.0f;
            for (int k = 0; k < 400; ++k) {
                const glm::vec3 to = glm::normalize(glm::vec3(one(rng), 0.4f * one(rng), one(rng)));
                const glm::mat4 view = glm::lookAt(eye, eye + to, glm::vec3(0, 1, 0));
                const glm::mat4 turn = glm::mat4(glm::mat3(view));
                // A point in the picture at that distance.
                const glm::vec3 seen(0.6f * one(rng) * metres, 0.35f * one(rng) * metres, -metres);
                const glm::vec3 rel = glm::transpose(glm::mat3(view)) * seen;
                const glm::vec4 c = p * turn * glm::vec4(rel, 1.0f);
                const glm::vec4 at(c.x / c.w, c.y / c.w, c.z / c.w, 1.0f);
                if (world) {
                    const glm::vec4 h = glm::inverse(p * view) * at;
                    worst = std::max(worst, glm::length((glm::vec3(h) / h.w - eye) - rel));
                } else {
                    const glm::vec4 h = glm::inverse(p * turn) * at;
                    worst = std::max(worst, glm::length(glm::vec3(h) / h.w - rel));
                }
            }
            return worst;
        };
        for (const float metres : {1.0f, 10.0f, 100.0f, 1000.0f, 10000.0f}) {
            const float near_origin = worst_at(glm::vec3(3.0f, 2.0f, 5.0f), metres, false);
            const float far_out     = worst_at(glm::vec3(8000.0f, 120.0f, -8000.0f), metres, false);
            const float in_world    = worst_at(glm::vec3(8000.0f, 120.0f, -8000.0f), metres, true);
            std::printf("       %6.0f m away: %.5f m off, 11 km from the origin %.5f m, in the world %.5f m\n", metres, near_origin, far_out, in_world);
            check(near_origin < 1e-3f + metres * 3e-6f && far_out < 1e-3f + metres * 3e-6f && in_world < 0.02f + metres * 6e-6f,
                  std::to_string(static_cast<int>(metres)) + " m away it is where it was");
        }
    }

    std::printf("[3] of two walls the nearer one wins\n");
    {
        const glm::mat4 p = lens(0.1f, 25000.0f);
        const struct { float at, apart; } walls[] = {{0.2f, 1e-5f}, {10.0f, 1e-4f}, {100.0f, 1e-3f}, {1000.0f, 0.01f}, {10000.0f, 0.1f}, {20000.0f, 0.2f}};
        bool order = true;
        for (const auto& w : walls)
            for (int k = 0; k < 200; ++k) {
                const float a = w.at * (1.0f + 0.001f * static_cast<float>(k));
                order = order && depth_at(p, a) > depth_at(p, a + 2.0f * w.apart);
            }
        check(order, "two hundred-thousandths of the distance between them are enough, from 20 cm to 20 km");
    }

    std::printf("[4] what is drawn is not the sky\n");
    {
        bool drawn = true;
        for (const Range& r : kRanges)
            for (float d = r.n; d < r.f * 0.9f; d *= 1.02f) drawn = drawn && depth_at(lens(r.n, r.f), d) > kFarDepth;
        check(drawn, "every surface up to the far plane is in front of the cleared depth");
    }

    std::printf("[5] the frustum keeps what the picture shows\n");
    {
        std::mt19937 rng(23);
        std::uniform_real_distribution<float> one(-1.0f, 1.0f), zero(0.0f, 1.0f);
        int lost = 0, shown = 0, kept = 0, boxes = 0;
        for (const Range& r : {Range{0.1f, 1000.0f}, Range{0.1f, 25000.0f}}) {
            const glm::vec3 eye(120.0f, 30.0f, -40.0f);
            const glm::mat4 vp = lens(r.n, r.f) * glm::lookAt(eye, eye + glm::vec3(0.6f, -0.1f, 0.7f), glm::vec3(0, 1, 0));
            const Frustum frustum = Frustum::from_matrix(vp);
            for (int k = 0; k < 20000; ++k, ++boxes) {
                const float away = r.n * std::pow(r.f * 1.5f / r.n, zero(rng));
                const glm::vec3 mid = eye + away * glm::vec3(one(rng), 0.5f * one(rng), one(rng));
                const glm::vec3 half = away * 0.2f * glm::vec3(zero(rng), zero(rng), zero(rng));
                bool in_picture = false;
                for (int s = 0; s < 27 && !in_picture; ++s) {
                    const glm::vec4 c = vp * glm::vec4(mid + half * glm::vec3(static_cast<float>(s % 3 - 1), static_cast<float>(s / 3 % 3 - 1), static_cast<float>(s / 9 - 1)), 1.0f);
                    in_picture = c.w > 0.0f && std::fabs(c.x) <= c.w && std::fabs(c.y) <= c.w && c.z >= 0.0f && c.z <= c.w;
                }
                const bool keeps = frustum.is_visible(AABB(mid - half, mid + half));
                shown += in_picture;
                kept += keeps;
                lost += in_picture && !keeps;
            }
        }
        std::printf("       %d boxes, %d in the picture, %d kept, %d lost\n", boxes, shown, kept, lost);
        check(lost == 0 && shown > 1000, "no box that is in the picture is left out");
        check(kept < boxes / 2, "and most of the others are");

        const Frustum f = Frustum::from_matrix(lens(0.1f, 1000.0f)), one_metre = Frustum::from_matrix(lens(1.0f, 1000.0f));
        const auto box = [](float z) { return AABB(glm::vec3(-0.01f, -0.01f, z - 0.01f), glm::vec3(0.01f, 0.01f, z + 0.01f)); };
        check(f.is_visible(box(-0.15f)) && f.is_visible(box(-999.0f)) && !f.is_visible(box(-1001.0f)) && !f.is_visible(box(1.0f)) &&
              one_metre.is_visible(box(-1.1f)) && !one_metre.is_visible(box(-0.8f)),
              "it begins at Near and ends at Far");
    }

    std::printf("[6] farther than a float can say\n");
    {
        // Near 1 mm and Far 100 km: (far + near) / (far - near) is 1 in a float.
        const glm::mat4 p = lens(0.001f, 100000.0f);
        const Frustum f = Frustum::from_matrix(p);
        bool numbers = true;
        for (int i = 0; i < Frustum::plane_count; ++i)
            numbers = numbers && std::isfinite(glm::length(f.planes()[i].normal)) && std::isfinite(f.planes()[i].offset);
        check(p[2][2] == 0.0f, "its far plane is at infinity");
        check(numbers, "the frustum's planes are numbers");
        check(f.is_visible(AABB(glm::vec3(-10.0f, -10.0f, -90010.0f), glm::vec3(10.0f, 10.0f, -90000.0f))) &&
              !f.is_visible(AABB(glm::vec3(-10.0f, -10.0f, 100.0f), glm::vec3(10.0f, 10.0f, 110.0f))),
              "a box 90 km ahead is kept, one behind the camera is not");
        check(depth_at(p, 90000.0f) > kFarDepth && depth_at(p, 90000.0f) < depth_at(p, 80000.0f), "and depth still counts out there");
        // depth.glsl's depth_view_ray: without dividing by the far point's w, which is 0.
        const glm::mat4 inv = glm::inverse(p);
        const glm::vec4 a = inv * glm::vec4(0.3f, -0.2f, 1.0f, 1.0f), b = inv * glm::vec4(0.3f, -0.2f, 0.0f, 1.0f);
        const glm::vec3 ray = glm::normalize(glm::vec3(b) * a.w - glm::vec3(a) * b.w);
        const glm::vec4 c = p * glm::vec4(ray * 5000.0f, 1.0f);
        check(std::fabs(c.x / c.w - 0.3f) < 1e-4f && std::fabs(c.y / c.w + 0.2f) < 1e-4f && ray.z < 0.0f, "the ray through a pixel is right");
    }

    std::printf("[7] the same view with a farther far plane\n");
    {
        const glm::mat4 p = lens(0.1f, 1000.0f), q = camera_depth_reaching(p, 30000.0f);
        check(std::fabs(depth_at(q, 0.1f) - 1.0f) < 1e-4f && std::fabs(depth_at(q, 30000.0f)) < 1e-7f, "near stays, far is where it was asked for");
        check(q[0] == p[0] && q[1] == p[1] && q[2][3] == p[2][3], "and the picture is the same");
        check(camera_depth_reaching(p, 500.0f) == p && camera_depth_reaching(lens(0.001f, 100000.0f), 50000.0f) == lens(0.001f, 100000.0f),
              "a view that reaches that far already is left alone");
        const glm::mat4 o = camera_depth(glm::ortho(-1.0f, 1.0f, -1.0f, 1.0f, 0.1f, 50.0f));
        check(camera_depth_reaching(o, 30000.0f) == o, "one without perspective too");
    }

    std::printf("[8] what an earlier frame hid\n");
    {
        // The pyramid's level: 60 x 32 depths, each the furthest of its part. A wall fills
        // one half of the picture at `wall`, beside it is the sky.
        constexpr uint32_t W = 60, H = 32;
        const glm::mat4 p = lens(0.1f, 25000.0f);
        bool hidden = true, front = true, itself = true, sky = true, edge = true;
        for (const float side : {1.0f, -1.0f})
        for (const float wall : {3.0f, 40.0f, 1000.0f, 8000.0f}) {
            std::vector<float> seen(W * H);
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < W; ++x) seen[y * W + x] = (x < W / 2) == (side > 0.0f) ? depth_at(p, wall) : kFarDepth;
            const float s = wall * 0.02f;   // of the box
            const auto ask = [&](float x, float z) {
                x *= side;
                return hzb_test_box(seen.data(), W, H, p, glm::vec3(x - s, -s, -z - s), glm::vec3(x + s, s, -z + s));
            };
            const float left = -0.3f;       // times the distance: well inside the wall's half (left, then right)
            hidden = hidden && ask(left * wall * 1.2f, wall * 1.2f) == HzbVerdict::Hidden && ask(left * wall * 1.05f, wall * 1.05f) == HzbVerdict::Hidden;
            front  = front && ask(left * wall * 0.8f, wall * 0.8f) == HzbVerdict::Visible;
            itself = itself && ask(left * wall, wall + s) == HzbVerdict::Visible;           // its front lies on the wall
            sky    = sky && ask(0.3f * wall * 1.2f, wall * 1.2f) == HzbVerdict::Visible;
            edge   = edge && ask(0.0f, wall * 1.2f) == HzbVerdict::Visible;                 // half of it shows beside the wall
        }
        check(hidden, "behind a wall is hidden, 3 m to 8 km away, from a twentieth of the distance on");
        check(front && sky && edge, "in front of it, before the sky and at its edge is not");
        check(itself, "nor what the wall itself is made of");
        std::vector<float> all(W * H, depth_at(p, 5.0f));
        check(hzb_test_box(all.data(), W, H, p, glm::vec3(300.0f, -1.0f, -21.0f), glm::vec3(302.0f, 1.0f, -20.0f)) == HzbVerdict::OffScreen &&
              hzb_test_box(all.data(), W, H, p, glm::vec3(-1.0f, -1.0f, -1.0f), glm::vec3(1.0f, 1.0f, 1.0f)) == HzbVerdict::AtTheEye &&
              hzb_test_box(all.data(), W, H, p, glm::vec3(-50.0f, -1.0f, -21.0f), glm::vec3(2.0f, 1.0f, -20.0f)) == HzbVerdict::PartlyOff,
              "beside the picture, round the eye and half out of it are said as such");
    }

    std::printf("[9] what it hid, after the camera has turned and moved\n");
    {
        // A street of blocks and things between them, many times over. The old picture is
        // ray cast, and so is what the camera sees from its new place.
        struct Box { glm::vec3 mn, mx; };
        constexpr int CELL = 4, W = 60, H = 32, PW = W * CELL, PH = H * CELL;
        const glm::mat4 p = camera_depth(glm::perspective(glm::radians(60.0f), float(PW) / float(PH), 0.1f, 25000.0f));
        const float tan_y = std::tan(glm::radians(30.0f)), tan_x = tan_y * float(PW) / float(PH);
        const auto hit = [](const Box& b, const glm::vec3& from, const glm::vec3& ray) {   // times the ray, or a lot
            const glm::vec3 a = (b.mn - from) / ray, c = (b.mx - from) / ray, lo = glm::min(a, c), hi = glm::max(a, c);
            const float enter = std::max(std::max(lo.x, lo.y), std::max(lo.z, 0.0f)), leave = std::min(std::min(hi.x, hi.y), hi.z);
            return enter <= leave ? enter : 1e30f;
        };
        std::mt19937 random(7);
        const auto between = [&](float a, float b) { return a + (b - a) * (static_cast<float>(random() >> 8) / 16777216.0f); };
        struct Count { int hidden = 0, wrong = 0; };
        const auto go = [&](int scenes, float step, Count& still, Count& now) {   // `still`: as if it had only turned
            for (int scene = 0; scene < scenes; ++scene) {
                std::vector<Box> walls{{glm::vec3(-5000.0f, -2.7f, -5000.0f), glm::vec3(5000.0f, -1.7f, 5000.0f)}}, things;
                for (int i = 0; i < 40; ++i) {
                    const float d = 3.0f * std::pow(100.0f, between(0.0f, 1.0f)), x = between(-1.2f, 1.2f) * d;
                    const float across = between(0.04f, 0.4f) * d, deep = between(0.04f, 0.4f) * d, high = between(2.0f, 25.0f);
                    walls.push_back({glm::vec3(x - across, -1.7f, -d - deep), glm::vec3(x + across, high, -d + deep)});
                }
                for (int i = 0; i < 60; ++i) {
                    const float d = 5.0f * std::pow(200.0f, between(0.0f, 1.0f)), x = between(-1.0f, 1.0f) * d;
                    const float s = between(0.3f, 1.0f) * (0.5f + d * 0.05f);
                    things.push_back({glm::vec3(x - s, -1.7f, -d - s), glm::vec3(x + s, -1.7f + 2.0f * s, -d + s)});
                }
                const float way = between(0.0f, 6.2831f), turn = between(-0.3f, 0.3f);
                const glm::vec3 to = step * glm::vec3(std::cos(way), between(-0.1f, 0.1f), std::sin(way));
                bool blocked = false;   // it stands in no wall and goes through none
                for (const Box& b : walls)
                    for (const glm::vec3& at : {glm::vec3(0.0f), to})
                        blocked = blocked || (glm::all(glm::greaterThan(at, b.mn - 0.3f)) && glm::all(glm::lessThan(at, b.mx + 0.3f)));
                for (const Box& b : walls) blocked = blocked || (step > 0.0f && hit(b, glm::vec3(0.0f), to) < 1.0f + 0.3f / step);
                if (blocked) continue;
                std::vector<float> seen(static_cast<size_t>(W) * H, 1.0f);
                for (int y = 0; y < PH; ++y)
                    for (int x = 0; x < PW; ++x) {
                        const glm::vec3 ray((2.0f * (x + 0.5f) / PW - 1.0f) * tan_x, (2.0f * (y + 0.5f) / PH - 1.0f) * tan_y, -1.0f);
                        float d = 1e30f;
                        for (const Box& b : walls) d = std::min(d, hit(b, glm::vec3(0.0f), ray));
                        float& cell = seen[static_cast<size_t>(y / CELL) * W + static_cast<size_t>(x / CELL)];
                        cell = std::min(cell, d < 1e29f ? std::max(depth_at(p, d), kFarDepth) : kFarDepth);
                    }
                const HzbMoved moved = hzb_moved(glm::mat4(1.0f), p, to);
                for (const Box& b : things) {
                    const bool a = hzb_test_box(seen.data(), W, H, p, b.mn, b.mx) == HzbVerdict::Hidden;
                    const bool c = hzb_test_box(seen.data(), W, H, p, b.mn, b.mx, moved) == HzbVerdict::Hidden;
                    if (!a && !c) continue;
                    bool shows = false;
                    for (int k = 0; k < 300 && !shows; ++k) {
                        const glm::vec3 at(between(b.mn.x, b.mx.x), between(b.mn.y, b.mx.y), between(b.mn.z, b.mx.z)), ray = at - to;
                        const glm::vec3 v(std::cos(turn) * ray.x - std::sin(turn) * ray.z, ray.y, std::sin(turn) * ray.x + std::cos(turn) * ray.z);
                        if (v.z > -0.1f || std::fabs(v.x) > -v.z * tan_x || std::fabs(v.y) > -v.z * tan_y) continue;
                        const float own = hit(b, to, ray);
                        shows = std::none_of(walls.begin(), walls.end(), [&](const Box& w) { return hit(w, to, ray) < own; });
                    }
                    still.hidden += a;
                    still.wrong += a && shows;
                    now.hidden += c;
                    now.wrong += c && shows;
                }
            }
        };
        const auto say = [](const char* what, const Count& still, const Count& now) {
            std::printf("     %s: %d hidden, %d of them show; without asking where it is %d, %d\n", what, now.hidden, now.wrong, still.hidden, still.wrong);
        };
        Count turned, turned_now, walk, walk_now, fly, fly_now;
        go(20, 0.0f, turned, turned_now);
        say("turned on the spot", turned, turned_now);
        go(150, 0.5f, walk, walk_now);
        say("half a metre", walk, walk_now);
        go(150, 1.5f, fly, fly_now);
        say("a metre and a half", fly, fly_now);
        check(turned.hidden > 500 && turned_now.hidden == turned.hidden && turned.wrong == 0, "turning on the spot uncovers nothing of it");
        // What is left are gaps that something near stood in front of: that picture cannot know them.
        check(walk.wrong >= 10 && walk_now.wrong * 2 < walk.wrong && walk_now.wrong * 500 < walk_now.hidden && walk_now.hidden > walk.hidden * 85 / 100,
              "after half a metre next to nothing that shows is taken for hidden, and most is still known to be");
        check(fly.wrong >= 15 && fly_now.wrong * 2 < fly.wrong && fly_now.hidden > fly.hidden * 65 / 100, "after a metre and a half less than half of it, and most is known");
        const HzbMoved flat = hzb_moved(glm::mat4(1.0f), camera_depth(glm::ortho(-10.0f, 10.0f, -10.0f, 10.0f, 0.1f, 100.0f)), glm::vec3(5.0f, 0.0f, 0.0f));
        check(!flat.any, "without perspective nothing shifts");
    }

    std::printf("[10] what is large, reaches past the picture or round the camera\n");
    {
        // The same streets, and tunnels and halls round the camera, asked of HzbView with boxes
        // from a crate to a quarter of a map. Whether one shows says the new picture itself, in
        // every one of its points; so a gap as narrow as one of them counts.
        struct Box { glm::vec3 mn, mx; };
        constexpr int CELL = 4, W = 60, H = 32, PW = W * CELL, PH = H * CELL;
        const glm::mat4 p = lens(0.1f, 25000.0f, 60.0f);
        const auto hit = [](const Box& b, const glm::vec3& from, const glm::vec3& over) {   // `over`: 1 / the ray
            const glm::vec3 a = (b.mn - from) * over, c = (b.mx - from) * over, lo = glm::min(a, c), hi = glm::max(a, c);
            const float enter = std::max(std::max(lo.x, lo.y), std::max(lo.z, 0.0f)), leave = std::min(std::min(hi.x, hi.y), hi.z);
            return enter <= leave ? enter : 1e30f;
        };
        std::mt19937 random(11);
        const auto between = [&](float a, float b) { return a + (b - a) * (static_cast<float>(random() >> 8) / 16777216.0f); };
        struct Count { int asked = 0, unseen = 0, hidden = 0, wrong = 0, before = 0; long points = 0; };
        const auto go = [&](int scenes, bool inside, float step, float turn, Count& n) {
#ifndef NDEBUG
            scenes /= 5;   // a build without optimisation takes a minute for all of them
#endif
            for (int scene = 0; scene < scenes; ++scene) {
                std::vector<Box> walls{{glm::vec3(-5000.0f, -2.7f, -5000.0f), glm::vec3(5000.0f, -1.7f, 5000.0f)}}, things;
                if (inside) {   // walls, a ceiling and one end; the other is open now and then
                    const float x0 = -between(1.5f, 8.0f), x1 = between(1.5f, 8.0f), top = between(1.0f, 5.0f), z0 = -between(4.0f, 150.0f), z1 = between(4.0f, 150.0f);
                    walls.push_back({glm::vec3(x0 - 0.3f, -2.0f, z0), glm::vec3(x0, top, z1)});
                    walls.push_back({glm::vec3(x1, -2.0f, z0), glm::vec3(x1 + 0.3f, top, z1)});
                    walls.push_back({glm::vec3(x0 - 0.3f, top, z0), glm::vec3(x1 + 0.3f, top + 0.3f, z1)});
                    walls.push_back({glm::vec3(x0 - 0.3f, -2.0f, z0 - 0.3f), glm::vec3(x1 + 0.3f, top, z0)});
                    if (scene % 3) walls.push_back({glm::vec3(x0 - 0.3f, -2.0f, z1), glm::vec3(x1 + 0.3f, top, z1 + 0.3f)});
                }
                for (int i = 0; i < 30; ++i) {
                    const float d = 3.0f * std::pow(100.0f, between(0.0f, 1.0f)), way = between(0.0f, 6.2831f);
                    const float across = between(0.04f, 0.4f) * d, deep = between(0.04f, 0.4f) * d;
                    const glm::vec2 at = d * glm::vec2(std::cos(way), std::sin(way));
                    walls.push_back({glm::vec3(at.x - across, -1.7f, at.y - deep), glm::vec3(at.x + across, between(2.0f, 25.0f), at.y + deep)});
                }
                for (int i = 0; i < 80; ++i) {
                    const float d = 1500.0f * std::pow(between(0.0f, 1.0f), 2.0f), way = between(0.0f, 6.2831f), s = 0.3f * std::pow(3000.0f, between(0.0f, 1.0f));
                    const glm::vec3 at(d * std::cos(way), between(-1.0f, 1.0f) * std::min(s, 60.0f), d * std::sin(way));
                    const glm::vec3 half(s * between(0.3f, 1.0f), std::min(s, 40.0f) * between(0.3f, 1.0f), s * between(0.3f, 1.0f));
                    things.push_back({at - half, at + half});
                }
                const float way = between(0.0f, 6.2831f);
                const glm::vec3 to = step * glm::vec3(std::cos(way), between(-0.1f, 0.1f), std::sin(way));
                bool blocked = false;
                for (const Box& b : walls) {
                    for (const glm::vec3& at : {glm::vec3(0.0f), to})
                        blocked = blocked || (glm::all(glm::greaterThan(at, b.mn - 0.3f)) && glm::all(glm::lessThan(at, b.mx + 0.3f)));
                    blocked = blocked || (step > 0.0f && hit(b, glm::vec3(0.0f), 1.0f / to) < 1.0f + 0.3f / step);
                }
                if (blocked) continue;
                const auto camera = [&](const glm::vec3& eye, float yaw, float pitch) {
                    const glm::vec3 ahead(std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch));
                    return glm::lookAt(eye, eye + ahead, glm::vec3(0.0f, 1.0f, 0.0f));
                };
                const float yaw = between(0.0f, 6.2831f), pitch = between(-0.5f, 0.5f);
                const glm::mat4 was = camera(glm::vec3(0.0f), yaw, pitch), is = camera(to, yaw + between(-turn, turn), pitch + between(-turn, turn) * 0.5f);
                // 1 / the ray through each point, and for each the nearest wall, times the ray. A box is
                // looked for only where its corners say that it can be.
                struct Picture { std::vector<glm::vec3> over; std::vector<float> wall; };
                const auto each_point = [&](const glm::mat4& view, const Box& b, const auto& at) {
                    int x0 = 0, y0 = 0, x1 = PW - 1, y1 = PH - 1;
                    glm::vec2 lo(1e30f), hi(-1e30f);
                    bool ahead = true;
                    for (int k = 0; k < 8 && ahead; ++k) {
                        const glm::vec4 q = p * view * glm::vec4((k & 1) ? b.mx.x : b.mn.x, (k & 2) ? b.mx.y : b.mn.y, (k & 4) ? b.mx.z : b.mn.z, 1.0f);
                        ahead = q.w > 0.05f;
                        lo = glm::min(lo, glm::vec2(q) / q.w);
                        hi = glm::max(hi, glm::vec2(q) / q.w);
                    }
                    if (ahead) {
                        const auto point = [](float v, int n) { return static_cast<int>(std::clamp((v * 0.5f + 0.5f) * static_cast<float>(n), -4.0f, static_cast<float>(n) + 4.0f)); };
                        x0 = std::max(x0, point(lo.x, PW) - 2);
                        x1 = std::min(x1, point(hi.x, PW) + 2);
                        y0 = std::max(y0, point(lo.y, PH) - 2);
                        y1 = std::min(y1, point(hi.y, PH) + 2);
                    }
                    for (int y = y0; y <= y1; ++y)
                        for (int x = x0; x <= x1; ++x) at(static_cast<size_t>(y) * PW + static_cast<size_t>(x));
                };
                const auto picture = [&](const glm::mat4& view, const glm::vec3& eye) {
                    Picture pic{std::vector<glm::vec3>(static_cast<size_t>(PW) * PH), std::vector<float>(static_cast<size_t>(PW) * PH, 1e30f)};
                    const glm::mat3 round = glm::transpose(glm::mat3(view));
                    for (int y = 0; y < PH; ++y)
                        for (int x = 0; x < PW; ++x)
                            pic.over[static_cast<size_t>(y) * PW + static_cast<size_t>(x)] =
                                1.0f / (round * glm::vec3((2.0f * (x + 0.5f) / PW - 1.0f) / p[0][0], (2.0f * (y + 0.5f) / PH - 1.0f) / p[1][1], -1.0f));
                    for (const Box& b : walls) each_point(view, b, [&](size_t i) { pic.wall[i] = std::min(pic.wall[i], hit(b, eye, pic.over[i])); });
                    return pic;
                };
                std::vector<float> seen(static_cast<size_t>(W) * H, 1.0f);
                const Picture first = picture(was, glm::vec3(0.0f)), now = picture(is, to);
                for (int y = 0; y < PH; ++y)
                    for (int x = 0; x < PW; ++x) {
                        const float d = first.wall[static_cast<size_t>(y) * PW + static_cast<size_t>(x)];
                        float& cell = seen[static_cast<size_t>(y / CELL) * W + static_cast<size_t>(x / CELL)];
                        cell = std::min(cell, d < 1e29f ? std::max(depth_at(p, d), kFarDepth) : kFarDepth);
                    }
                std::vector<int> shows(things.size(), 0);
                for (size_t i = 0; i < things.size(); ++i)
                    each_point(is, things[i], [&](size_t at) { shows[i] += hit(things[i], to, now.over[at]) < now.wall[at]; });
                const HzbView view(seen.data(), W, H, was, p, is, p);
                const HzbMoved moved = hzb_moved(was, p, to);
                for (size_t i = 0; i < things.size(); ++i) {
                    const bool hidden = view.hides(things[i].mn, things[i].mx);
                    ++n.asked;
                    n.unseen += shows[i] == 0;
                    n.hidden += hidden;
                    n.wrong += hidden && shows[i];
                    n.points += hidden ? shows[i] : 0;
                    n.before += hzb_test_box(seen.data(), W, H, p * was, things[i].mn, things[i].mx, moved) == HzbVerdict::Hidden;
                }
            }
        };
        const auto say = [](const char* what, const Count& n) {
            std::printf("     %s: %d of %d do not show, %d known to be hidden (%d by hzb_test_box), %d of those show, in %ld points\n",
                        what, n.unseen, n.asked, n.hidden, n.before, n.wrong, n.points);
        };
        Count still, turned, walk, fly, room, room_turned, room_walk;
        go(60, false, 0.0f, 0.0f, still);
        say("in a street, still", still);
        go(60, false, 0.0f, 0.3f, turned);
        say("turned", turned);
        go(80, false, 0.1f, 0.05f, walk);
        say("a tenth of a metre on, turning", walk);
        go(80, false, 0.5f, 0.05f, fly);
        say("half a metre on, turning", fly);
        go(60, true, 0.0f, 0.0f, room);
        say("in a tunnel, still", room);
        go(60, true, 0.0f, 0.3f, room_turned);
        say("turned", room_turned);
        go(80, true, 0.1f, 0.05f, room_walk);
        say("a tenth of a metre on, turning", room_walk);
        check(still.wrong == 0 && turned.wrong == 0 && room.wrong == 0 && room_turned.wrong == 0, "from the same place nothing that shows is taken for hidden");
        check(walk.wrong + room_walk.wrong == 0 && fly.wrong <= 0.005f * static_cast<float>(fly.hidden) && fly.points <= 20 * fly.wrong,
              "and on the move next to nothing, in a gap of a few points");
        const auto most = [](const Count& n, float part) { return static_cast<float>(n.hidden) >= part * static_cast<float>(n.unseen); };
        check(most(still, 0.95f) && most(room, 0.95f), "standing, nearly all is found that does not show");
        check(most(turned, 0.8f) && most(walk, 0.8f) && most(fly, 0.8f) && most(room_turned, 0.8f) && most(room_walk, 0.8f), "and on the move most of it");
        check(HzbView().hides(glm::vec3(-1.0f), glm::vec3(1.0f)) == false, "without a picture nothing is hidden");
    }

    std::printf("[11] in the shaders\n");
    {
        std::filesystem::path tools;
        std::error_code ec;
        for (std::filesystem::path d = std::filesystem::absolute(argv[0]).parent_path(); !d.empty(); d = d.parent_path()) {
            if (std::filesystem::exists(d / "tools" / "lighting_pass.frag", ec)) { tools = d / "tools"; break; }
            if (d == d.parent_path()) break;
        }
        if (tools.empty()) std::printf("  SKIP needs a source checkout\n");
        else {
            std::string old_ones;
            for (const auto& f : std::filesystem::directory_iterator(tools, ec)) {
                const std::string ext = f.path().extension().string();
                if (ext != ".comp" && ext != ".frag" && ext != ".vert" && ext != ".glsl") continue;
                std::stringstream lines(text_of(f.path()));
                for (std::string line; std::getline(lines, line);)      // (glass blending has a 1 of its own)
                    if (line.find("1.0 - 1e-5") != std::string::npos && line.find("revealage") == std::string::npos)
                        old_ones += " " + f.path().filename().string();
            }
            check(old_ones.empty(), "none takes a depth near 1 for the sky" + old_ones);
            check(text_of(tools / "depth.glsl").find("bool depth_is_sky(float d) { return d <= 0.0; }") != std::string::npos && kFarDepth == 0.0f,
                  "depth.glsl's sky is what the depth is cleared to");
        }
    }

    std::printf("[12] clusters that only show their backs\n");
    {
        std::mt19937 rng(12);
        const auto any = [&](float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); };
        const glm::mat4 proj = lens(0.1f, 25000.0f);
        int asked = 0, all_backs = 0, left_out = 0, wrong = 0;
        for (int n = 0; n < 4000; ++n) {
            // A bent, bumpy sheet of 6x6 squares: a cluster of a real model.
            constexpr int kSide = 6;
            const float bend = any(0.0f, 0.8f), bump = any(0.0f, 0.06f);
            std::vector<glm::vec3> at;
            std::vector<unsigned>  tri;
            for (int y = 0; y <= kSide; ++y)
                for (int x = 0; x <= kSide; ++x) {
                    const glm::vec2 p(x / float(kSide) - 0.5f, y / float(kSide) - 0.5f);
                    at.emplace_back(p.x, p.y, -bend * glm::dot(p, p) + any(-bump, bump));
                }
            for (int y = 0; y < kSide; ++y)
                for (int x = 0; x < kSide; ++x) {
                    const unsigned a = y * (kSide + 1) + x, b = a + 1, c = a + kSide + 1, d = c + 1;
                    for (unsigned i : {a, b, c, b, d, c}) tri.push_back(i);
                }
            const meshopt_Bounds b = meshopt_computeClusterBounds(tri.data(), tri.size(), &at[0].x, at.size(), sizeof(glm::vec3));
            // Turned, stretched unevenly, and up to 16 km from the world's middle.
            const glm::vec3 place(any(-1, 1) * (n % 2 ? 16000.0f : 5.0f), any(-50, 50), any(-1, 1) * (n % 2 ? 16000.0f : 5.0f));
            glm::mat4 model = glm::translate(glm::mat4(1.0f), place);
            model = glm::rotate(model, any(-3.1f, 3.1f), glm::normalize(glm::vec3(any(-1, 1), any(-1, 1), any(0.1f, 1))));
            model = glm::scale(model, glm::vec3(any(0.3f, 4), any(0.3f, 4), any(0.3f, 4)));
            const glm::vec3 eye  = place + glm::normalize(glm::vec3(any(-1, 1), any(-1, 1), any(-1, 1)) + 1e-3f) * any(4.0f, n % 3 ? 12.0f : 400.0f);
            const glm::mat4 mvp  = proj * glm::lookAt(eye, place, glm::vec3(0, 1, 0)) * model;
            int fronts = 0;
            for (size_t t = 0; t < tri.size(); t += 3) {   // as the card tells them apart: the way round on the picture
                glm::vec2 p[3];
                for (int k = 0; k < 3; ++k) {
                    const glm::vec4 c = mvp * glm::vec4(at[tri[t + k]], 1.0f);
                    p[k] = glm::vec2(c) / c.w * glm::vec2(960, 516);
                }
                const float area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[2].x - p[0].x) * (p[1].y - p[0].y);
                if (area < 0.0f) ++fronts;                 // y goes down there: counter-clockwise is below 0
            }
            const glm::vec3 near_eye = glm::vec3(glm::inverse(model) * glm::vec4(eye, 1.0f));
            const bool out = cluster_faces_away(glm::vec3(b.center[0], b.center[1], b.center[2]), b.radius,
                                                glm::vec3(b.cone_axis[0], b.cone_axis[1], b.cone_axis[2]), b.cone_cutoff, near_eye);
            ++asked;
            if (fronts == 0) ++all_backs;
            if (out) ++left_out;
            if (out && fronts > 0) ++wrong;
        }
        std::printf("       %d clusters, %d show only backs, %d of them found, %d wrongly\n", asked, all_backs, left_out, wrong);
        check(wrong == 0, "none is left out that shows a front, stretched or far from the middle of the world too");
        check(left_out * 2 > all_backs && all_backs > asked / 10, "and more than half of those that only show backs are found");
    }

    {
        std::printf("[13] motion on the screen\n");
        const glm::mat4 proj = camera_depth(glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f));
        const auto view = [&](const glm::vec3& eye) { return proj * glm::lookAt(eye, eye + glm::vec3(0, 0, -1), glm::vec3(0, 1, 0)); };
        const glm::vec3 wall(1.0f, 2.0f, -10.0f), aside(0.1f, 0.0f, 0.0f);
        const auto is = [](const glm::vec2& a, const glm::vec2& b) { return glm::length(a - b) < 1e-6f; };
        LastView v;
        v.frame(view(glm::vec3(0)), glm::vec3(0));
        check(!v.goes_on() && is(motion_of(v, wall), glm::vec2(0)), "the first frame: no motion, and nothing to go on from");
        v.frame(view(aside), aside);
        // The camera went 0.1 m to the right, so what is 10 m ahead goes left, by its share of the picture's width there.
        const float width = 2.0f * 10.0f * std::tan(glm::radians(30.0f)) * 16.0f / 9.0f;
        check(v.goes_on() && is(motion_of(v, wall), {-0.1f / width, 0.0f}), "the camera goes right: a wall goes left");
        const glm::mat4 way = glm::translate(glm::mat4(1.0f), -aside);      // it stood 0.1 m to the left
        check(is(motion_of(v, wall, way), glm::vec2(0)), "what goes along with it stays where it is on the screen");
        v.frame(view(aside), aside);
        check(is(motion_of(v, wall), glm::vec2(0)) && is(motion_of(v, wall, way), {0.1f / width, 0.0f}), "the camera stands: only what moved has come");
        v.frame(view(glm::vec3(0, 0, 50)), glm::vec3(0, 0, 50));
        check(!v.goes_on() && is(motion_of(v, wall, way), glm::vec2(0)), "a jump is a cut: nothing has motion, nor does what moved");
        v.frame(view(glm::vec3(0, 0, 51)), glm::vec3(0, 0, 51));
        check(v.goes_on(), "and the frame after goes on again");
        v.forget();
        v.frame(view(glm::vec3(0, 0, 51)), glm::vec3(0, 0, 51));
        check(!v.goes_on(), "but not from a picture that was not drawn");
    }

    std::printf("[4] a small picture shown large\n");
    {
        using namespace gws::renderer::gpu;
        const int steps = shift_steps(1280, 1920);
        glm::vec2 sum(0.0f);
        bool inside = true, all_new = true;
        std::vector<glm::vec2> seen;
        for (int k = 0; k < steps; ++k) {
            const glm::vec2 s = shift_of(static_cast<uint64_t>(k), steps);
            inside = inside && std::fabs(s.x) <= 0.5f && std::fabs(s.y) <= 0.5f;
            for (const glm::vec2& o : seen) all_new = all_new && glm::length(o - s) > 0.02f;
            seen.push_back(s);
            sum += s;
        }
        check(steps == 18 && shift_steps(960, 1920) == 32 && shift_steps(1920, 1920) == 8, "the smaller the picture, the more places the shift goes through");
        check(inside && all_new && glm::length(sum / static_cast<float>(steps)) < 0.06f, "all of them within the pixel, no two alike, and even about its middle");
        check(shift_of(static_cast<uint64_t>(steps), steps) == shift_of(0, steps), "then it begins again");

        const glm::mat4 p = lens(0.1f, 25000.0f), q = shifted(p, {0.25f, -0.5f}, 1280, 688);
        const auto pixel = [](const glm::mat4& m, const glm::vec3& at) {
            const glm::vec4 c = m * glm::vec4(at, 1.0f);
            return glm::vec2(c) / c.w * 0.5f * glm::vec2(1280.0f, 688.0f);
        };
        bool same = true;
        for (const glm::vec3 at : {glm::vec3(1, 2, -5), glm::vec3(-30, 4, -80), glm::vec3(0, 0, -9000)}) {
            same = same && glm::length(pixel(q, at) - pixel(p, at) - glm::vec2(0.25f, -0.5f)) < 2e-3f;
            same = same && std::fabs(depth_at(p, -at.z) - depth_at(q, -at.z)) < 1e-9f;
        }
        check(same, "near and far move by the same part of a pixel, and no depth changes");

        UpscaleConstants c;
        next_frame(c, {1280, 688}, {1920, 1032}, {1920, 1032}, p, {0.1f, 0.2f}, 0.016f, true);
        bool back = true;
        for (const float d : {0.2f, 3.0f, 900.0f}) back = back && std::fabs(c.depth_to_view.y / (depth_at(p, d) - c.depth_to_view.x) - d) < d * 2e-3f;
        check(back, "a distance comes back out of its depth");
        next_frame(c, {1280, 688}, {1920, 1032}, {1920, 1032}, p, {0.3f, 0.4f}, 5.0f, false);
        check(c.frame == 1.0f && c.shift_before == glm::vec2(0.1f, 0.2f) && c.seconds == 1.0f, "the frame after knows the last shift, and a long wait counts as a second");
        next_frame(c, {1280, 688}, {1920, 1032}, {1920, 1032}, p, {0.3f, 0.4f}, 0.016f, true);
        check(c.frame == 0.0f, "a cut begins anew");
    }

    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
