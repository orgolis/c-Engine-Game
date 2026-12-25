/**
 * @file hzb_view.h
 * @brief What an earlier frame showed, ready for many questions: can this box be seen now?
 *
 * hzb_test_box compares the nearest corner of a box with everything in its part of the
 * picture. That is quick, and enough for something small and far away. It says nothing about
 * a box that reaches past the edge of the picture or behind the eye -- and on a map of
 * kilometres nearly every large one does: a block of plants, a river, a tile of a city.
 *
 * Here each part of the picture is asked for itself: how near can the box be THERE, and is
 * that behind what was seen there? And what lay beside the old picture is unknown only where
 * the camera looks now.
 */
#pragma once

#include "hzb_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gws::renderer::gpu {

class HzbView {
public:
    HzbView() = default;
    /// `furthest`: width * height depths of an earlier frame, each the furthest of its part of
    /// the screen; `view`, `proj`: that frame's camera; `now_view`, `now_proj`: today's.
    HzbView(const float* furthest, uint32_t width, uint32_t height, const glm::mat4& view, const glm::mat4& proj,
            const glm::mat4& now_view, const glm::mat4& now_proj);

    /// False without a picture or without perspective: then nothing is hidden.
    bool usable() const { return !nearness_.empty(); }

    /// Nothing of this box (in the world) can be in the camera's picture: it is behind what was
    /// seen, or beside the picture.
    bool hides(const glm::vec3& mn, const glm::vec3& mx) const;

private:
    // A piece of a picture, from where it was taken: the ray through its middle, a metre ahead,
    // and how far the rays through its corners differ from that along each axis of the world.
    struct Piece { glm::vec3 ray{0.0f}, part{0.0f}; };
    struct Between { float most, least; };

    // Between `least` and `most` times 1 / metres ahead lies what a box has in that piece, if it
    // is in it at all (most >= least). `from`, `to`: its corners, seen from the eye.
    static Between in_piece(const Piece& p, const glm::vec3& from, const glm::vec3& to) {
        Between b{1e30f, 0.0f};
        for (int k = 0; k < 3; ++k) {
            const float high = p.ray[k] + p.part[k], low = p.ray[k] - p.part[k];
            if (from[k] > 0.0f)      b.most = std::min(b.most, high / from[k]);
            else if (from[k] < 0.0f) b.least = std::max(b.least, high / from[k]);
            else if (high < 0.0f)    b.most = -1.0f;
            if (to[k] < 0.0f)        b.most = std::min(b.most, low / to[k]);
            else if (to[k] > 0.0f)   b.least = std::max(b.least, low / to[k]);
            else if (low > 0.0f)     b.most = -1.0f;
        }
        return b;
    }

    // A camera's rays: the one through (x, y) of its picture, -1 .. 1, is mid + x * across + y * up.
    struct Rays {
        glm::vec3 eye{0.0f}, mid{0.0f}, across{0.0f}, up{0.0f};
        Rays() = default;
        Rays(const glm::mat4& view, const glm::mat4& proj) {
            const glm::mat4 inverse = glm::inverse(view);
            const glm::mat3 turn(inverse);
            eye    = glm::vec3(inverse[3]);
            across = turn[0] / proj[0][0];
            up     = turn[1] / proj[1][1];
            mid    = turn * glm::vec3(proj[2][0] / proj[0][0], proj[2][1] / proj[1][1], -1.0f);
        }
        Piece piece(const glm::vec2& lo, const glm::vec2& hi) const {
            const glm::vec2 at = 0.5f * (lo + hi), half = 0.5f * (hi - lo);
            return {mid + at.x * across + at.y * up, half.x * glm::abs(across) + half.y * glm::abs(up)};
        }
    };
    // The four sides of a camera's picture, pointing in.
    static std::array<glm::vec4, 4> sides(const glm::mat4& m) {
        std::array<glm::vec4, 4> out;
        for (int side = 0; side < 4; ++side) {
            const int   axis = side / 2;
            const float sign = (side & 1) ? -1.0f : 1.0f;
            glm::vec4& p = out[static_cast<std::size_t>(side)];
            for (int c = 0; c < 4; ++c) p[c] = m[c][3] + sign * m[c][axis];
            p /= glm::length(glm::vec3(p));
        }
        return out;
    }
    // How far the box reaches to the inner side of one of them.
    static float inside(const glm::vec4& s, const glm::vec3& mn, const glm::vec3& mx) {
        return s.x * (s.x > 0.0f ? mx.x : mn.x) + s.y * (s.y > 0.0f ? mx.y : mn.y) + s.z * (s.z > 0.0f ? mx.z : mn.z) + s.w;
    }

    static constexpr float kClose = 10.0f;    // metres

    // A side of the old picture past which the camera looks now, and the piece of today's
    // picture in which that is so further than kClose ahead. `at_once`: closer than that too.
    struct Beside { glm::vec4 side; Piece strip; bool far_too, at_once; };

    Rays      was_, now_;
    glm::vec3 part_{0.0f};               // of Piece, of every part of the old picture
    glm::mat4 view_proj_{1.0f};
    int       width_ = 0, height_ = 0;
    std::vector<float> nearness_;        // 1 / metres, of the furthest there; 0 where nothing is known
    std::array<glm::vec4, 4> now_sides_{};
    std::array<Beside, 4> beside_{};
    int       besides_ = 0;
};

inline HzbView::HzbView(const float* furthest, uint32_t width, uint32_t height, const glm::mat4& view, const glm::mat4& proj,
                        const glm::mat4& now_view, const glm::mat4& now_proj) {
    if (!furthest || !width || !height || std::abs(proj[2][3] + 1.0f) > 1e-4f || std::abs(now_proj[2][3] + 1.0f) > 1e-4f) return;
    width_ = static_cast<int>(width);
    height_ = static_cast<int>(height);
    view_proj_ = proj * view;
    was_ = Rays(view, proj);
    now_ = Rays(now_view, now_proj);
    const float w = static_cast<float>(width_), h = static_cast<float>(height_);
    part_ = glm::abs(was_.across) / w + glm::abs(was_.up) / h;
    now_sides_ = sides(now_proj * now_view);

    // Where the camera looks past the old picture. A point z metres ahead on a ray of today's is
    // past a side when z * (side . ray) < out, `out` being how far past it the eye itself is: at
    // kClose and beyond that is a piece of the picture cut off by a straight line.
    for (const glm::vec4& side : sides(view_proj_)) {
        const float out = -(glm::dot(glm::vec3(side), now_.eye) + side.w);
        const float limit = std::max(out, 0.0f) / kClose - 5e-4f;       // (less than a pixel is none)
        const auto  past = [&](const glm::vec2& at) { return limit - glm::dot(glm::vec3(side), now_.mid + at.x * now_.across + at.y * now_.up); };
        glm::vec2 lo(1e30f), hi(-1e30f);
        const glm::vec2 corners[4] = {{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}};
        for (int c = 0; c < 4; ++c) {
            const glm::vec2 a = corners[c], b = corners[(c + 1) % 4];
            const float pa = past(a), pb = past(b);
            if (pa > 0.0f) { lo = glm::min(lo, a); hi = glm::max(hi, a); }
            if ((pa > 0.0f) != (pb > 0.0f)) {
                const glm::vec2 cut = a + (b - a) * (pa / (pa - pb));
                lo = glm::min(lo, cut);
                hi = glm::max(hi, cut);
            }
        }
        const bool far_too = lo.x <= hi.x, at_once = out > 0.05f;       // a hand's breadth of it is left aside
        if (far_too || at_once) beside_[static_cast<std::size_t>(besides_++)] = {side, far_too ? now_.piece(lo, hi) : Piece{}, far_too, at_once};
    }

    // How near the furthest is, for each part. After the camera has moved, the line to something
    // behind it passes it a little further over: then the furthest of all it passes (HzbMoved).
    const HzbMoved moved = hzb_moved(view, proj, now_.eye);
    const float a = proj[2][2], b = proj[3][2];
    nearness_.assign(static_cast<std::size_t>(width) * height, 0.0f);
    for (int y = 0; y < height_; ++y)
        for (int x = 0; x < width_; ++x) {
            const std::size_t at = static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x);
            float depth = furthest[at];
            if (!(depth > 0.0f)) continue;                 // the sky
            if (moved.any) {
                const float x0 = 2.0f * static_cast<float>(x) / w - 1.0f, x1 = x0 + 2.0f / w, y0 = 2.0f * static_cast<float>(y) / h - 1.0f, y1 = y0 + 2.0f / h;
                const float left = std::min(x0, x0 + moved.over_x(x0, depth)), right = std::max(x1, x1 + moved.over_x(x1, depth));
                const float low = std::min(y0, y0 + moved.over_y(y0, depth)), high = std::max(y1, y1 + moved.over_y(y1, depth));
                // A line that passes it beside the picture may find a gap there. (A quarter of a part is left aside.)
                if (left < -1.0f - 0.5f / w || right > 1.0f + 0.5f / w || low < -1.0f - 0.5f / h || high > 1.0f + 0.5f / h) continue;
                constexpr float kHair = 1e-4f;             // an edge is not yet the next part
                const auto column = [&](float v) { return std::clamp(static_cast<int>((v * 0.5f + 0.5f) * w), 0, width_ - 1); };
                const auto row = [&](float v) { return std::clamp(static_cast<int>((v * 0.5f + 0.5f) * h), 0, height_ - 1); };
                const int fx = column(left + kHair), tx = column(right - kHair), fy = row(low + kHair), ty = row(high - kHair);
                if (tx - fx > 16 || ty - fy > 16) continue;
                for (int j = fy; j <= ty; ++j)
                    for (int i = fx; i <= tx; ++i) depth = std::min(depth, furthest[static_cast<std::size_t>(j) * width + static_cast<std::size_t>(i)]);
                if (!(depth > 0.0f)) continue;
            }
            nearness_[at] = (depth + a) / b * (1.0f - 1e-3f);    // a thousandth of the distance, for the rounding
        }
}

inline bool HzbView::hides(const glm::vec3& mn, const glm::vec3& mx) const {
    if (nearness_.empty()) return false;
    for (const glm::vec4& side : now_sides_)
        if (inside(side, mn, mx) < 0.0f) return true;                    // not in the picture
    for (int i = 0; i < besides_; ++i) {
        const Beside& s = beside_[static_cast<std::size_t>(i)];
        if (inside(-s.side, mn, mx) < 0.0f) continue;                    // the old picture had all of it, on this side
        const glm::vec3 from = mn - now_.eye, to = mx - now_.eye;
        if (s.at_once) {
            const Between b = in_piece(now_.piece(glm::vec2(-1.0f), glm::vec2(1.0f)), from, to);
            if (b.most >= std::max(b.least, 1.0f / kClose)) return false;
        }
        if (s.far_too) {
            const Between b = in_piece(s.strip, from, to);
            if (b.most >= b.least && b.most > 0.0f) return false;
        }
    }
    // The parts of the old picture it can be in: those round its corners, or all of them when it
    // reaches behind the eye.
    int x0 = 0, y0 = 0, x1 = width_ - 1, y1 = height_ - 1;
    glm::vec2 lo(1e30f), hi(-1e30f);
    float nearest = 0.0f;
    bool ahead = true;
    for (int c = 0; c < 8 && ahead; ++c) {
        const glm::vec4 p = view_proj_ * glm::vec4((c & 1) ? mx.x : mn.x, (c & 2) ? mx.y : mn.y, (c & 4) ? mx.z : mn.z, 1.0f);
        ahead = p.w > 0.01f;
        lo = glm::min(lo, glm::vec2(p) / p.w);
        hi = glm::max(hi, glm::vec2(p) / p.w);
        nearest = std::max(nearest, 1.0f / p.w);
    }
    if (ahead) {
        if (hi.x < -1.0f || lo.x > 1.0f || hi.y < -1.0f || lo.y > 1.0f) return true;     // beside it, and beside_ let it pass
        const float w = static_cast<float>(width_), h = static_cast<float>(height_);
        x1 = std::min(x1, static_cast<int>((std::min(hi.x, 1.0f) * 0.5f + 0.5f) * w));
        y1 = std::min(y1, static_cast<int>((std::min(hi.y, 1.0f) * 0.5f + 0.5f) * h));
        x0 = std::min(x1, static_cast<int>((std::max(lo.x, -1.0f) * 0.5f + 0.5f) * w));
        y0 = std::min(y1, static_cast<int>((std::max(lo.y, -1.0f) * 0.5f + 0.5f) * h));
    } else {
        nearest = 1e30f;
    }
    const glm::vec3 from = mn - was_.eye, to = mx - was_.eye;
    const float step_x = 2.0f / static_cast<float>(width_), step_y = 2.0f / static_cast<float>(height_);
    for (int y = y0; y <= y1; ++y) {
        const float* seen = nearness_.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width_);
        const glm::vec3 row = was_.mid + was_.up * ((static_cast<float>(y) + 0.5f) * step_y - 1.0f);
        for (int x = x0; x <= x1; ++x) {
            if (nearest < seen[x]) continue;
            const Between b = in_piece({row + was_.across * ((static_cast<float>(x) + 0.5f) * step_x - 1.0f), part_}, from, to);
            const float most = std::min(b.most, nearest);
            if (most >= b.least && most > 0.0f && most >= seen[x]) return false;
        }
    }
    return true;
}

}  // namespace gws::renderer::gpu
