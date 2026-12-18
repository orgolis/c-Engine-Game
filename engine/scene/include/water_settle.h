// water_settle.h -- Settle water (W4.6, 0.9.30).
//
// A shallow-water run over the water field: the "pipe model" (virtual pipes
// between neighbouring cells; O'Brien & Hodgins 1995, Mei et al. 2007).
// Each cell holds a depth over its ground; each pipe carries a flux driven by
// the difference of the water surfaces, damped (friction). Run on the field's
// wet cells only -- dry cells (the banks, a rock standing out of a river) are
// walls -- with heads where rivers start and end (their drawn level) and the
// open sea away from its shore, until it settles. The current it settles on
// bends around rocks and mixes through confluences; the editor bakes it into
// the terrains and the field takes it from there.
//
// Plain data, no scene, no GPU: terrainbrush_check runs it on a channel.
#pragma once

#include "water_map.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <vector>

namespace schizo::scene::water {

/// Water held at a level: a disc around a river's start or end.
struct SettleHead {
    glm::vec2 p{0.0f};
    float     radius = 1.0f;
    float     level = 0.0f;
};

struct SettleOptions {
    float seconds   = 120.0f;   // simulated time
    int   max_steps = 8000;
    float damping   = 0.5f;     // per second, on each pipe's flux (friction)
    float min_depth = 0.03f;    // shallower wet texels are walls (a rock just awash)
    float open_from_shore = 0.0f;    // a fixed body's texels this far from its shore hold its level (0: all of it)
};

/// The settled current on the field's grid; NaN where the run had none.
struct SettledFlow {
    glm::vec2 origin{0.0f}, extent{0.0f};
    int       n = 0;
    std::vector<glm::vec2> flow;
    int    steps = 0;
    size_t cells = 0;      // cells that moved
    float  scale = 1.0f;   // the run's speeds times this match the drawn rivers'
    float  max_speed = 0.0f;
    float  drawn_mean = 0.0f, drawn_max = 0.0f;   // the rivers' drawn current where it ran
    bool empty() const { return n <= 0; }
    /// The current at world xz (nearest texel); false where none.
    bool at(const glm::vec2& p, glm::vec2& out) const {
        if (n <= 0 || extent.x <= 0.0f || extent.y <= 0.0f) return false;
        const glm::vec2 uv = (p - origin) / extent;
        if (!(uv.x >= 0.0f && uv.y >= 0.0f && uv.x < 1.0f && uv.y < 1.0f)) return false;
        const glm::vec2 v = flow[static_cast<size_t>(static_cast<int>(uv.y * n)) * n + static_cast<int>(uv.x * n)];
        if (std::isnan(v.x)) return false;
        out = v;
        return true;
    }
};

/// Run it. `fixed_body[b]`: still body b (field body - 1) holds its level away
/// from its shore (the sea). `progress(t)`, t in 0..1: return false to stop
/// (the result is then empty).
inline SettledFlow settle_water(const WaterField& f, const std::vector<SettleHead>& heads,
                                const std::vector<uint8_t>& fixed_body, const SettleOptions& o = {},
                                const std::function<bool(float)>& progress = {}) {
    SettledFlow out;
    if (f.empty()) return out;
    constexpr int N = WaterField::kSize;
    const glm::vec2 tx = f.texel();
    auto centre = [&](int x, int z) { return f.origin + (glm::vec2(x, z) + 0.5f) * tx; };

    // Each texel: 0 a wall, 1 free, 2 held at a level.
    const size_t count = static_cast<size_t>(N) * N;
    std::vector<uint8_t> kind(count, 0);
    std::vector<float> hold(count, 0.0f);
    int bx0 = N, bz0 = N, bx1 = -1, bz1 = -1;
    for (int z = 0; z < N; ++z)
        for (int x = 0; x < N; ++x) {
            const size_t i = static_cast<size_t>(z) * N + x;
            if (f.level[i] <= -1e29f || f.depth[i] < o.min_depth) continue;
            kind[i] = 1;
            const int b = f.body[i] - 1;
            if (b >= 0 && static_cast<size_t>(b) < fixed_body.size() && fixed_body[static_cast<size_t>(b)] &&
                f.shore[i] >= o.open_from_shore) {
                kind[i] = 2;
                hold[i] = f.level[i];
            }
            const glm::vec2 p = centre(x, z);
            for (const SettleHead& h : heads)
                if (glm::dot(p - h.p, p - h.p) <= h.radius * h.radius) { kind[i] = 2; hold[i] = h.level; break; }
            if (kind[i] == 1) {
                bx0 = std::min(bx0, x); bx1 = std::max(bx1, x);
                bz0 = std::min(bz0, z); bz1 = std::max(bz1, z);
            }
        }
    if (bx1 < bx0) return out;
    bx0 = std::max(0, bx0 - 1); bz0 = std::max(0, bz0 - 1);
    bx1 = std::min(N - 1, bx1 + 1); bz1 = std::min(N - 1, bz1 + 1);
    const int W = bx1 - bx0 + 1, H = bz1 - bz0 + 1;
    const size_t M = static_cast<size_t>(W) * H;
    auto gi = [&](int lx, int lz) { return static_cast<size_t>(lz + bz0) * N + (lx + bx0); };

    // Ground and depth; free cells and the held cells next to them.
    std::vector<uint8_t> k(M, 0);
    std::vector<float> ground(M, 0.0f), d(M, 0.0f);
    std::vector<size_t> active;
    float dmax = 0.1f;
    for (int z = 0; z < H; ++z)
        for (int x = 0; x < W; ++x) {
            const size_t li = static_cast<size_t>(z) * W + x, i = gi(x, z);
            k[li] = kind[i];
            if (!k[li]) continue;
            ground[li] = f.level[i] - f.depth[i];
            d[li] = k[li] == 2 ? std::max(0.0f, hold[i] - ground[li]) : f.depth[i];
            dmax = std::max(dmax, std::min(d[li], 30.0f));
        }
    for (int z = 0; z < H; ++z)
        for (int x = 0; x < W; ++x) {
            const size_t li = static_cast<size_t>(z) * W + x;
            if (k[li] == 1) { active.push_back(li); continue; }
            if (k[li] != 2) continue;
            const bool by_free = (x > 0 && k[li - 1] == 1) || (x + 1 < W && k[li + 1] == 1) ||
                                 (z > 0 && k[li - W] == 1) || (z + 1 < H && k[li + W] == 1);
            if (by_free) active.push_back(li);
        }

    // The pipes: out of each cell toward -x, +x, -z, +z.
    const float l = 0.5f * (tx.x + tx.y), area = l * l;
    const float g = 9.81f;
    const float dt = std::min(0.25f, 0.45f * l / std::sqrt(g * dmax));
    const int steps = std::max(1, std::min(o.max_steps, static_cast<int>(std::ceil(o.seconds / dt))));
    const int from_avg = steps - std::max(1, steps / 5);   // average the last fifth
    std::vector<glm::vec4> flux(M, glm::vec4(0.0f));
    std::vector<glm::vec2> vsum(M, glm::vec2(0.0f));
    const float keep = std::max(0.0f, 1.0f - o.damping * dt);
    const int off[4] = {-1, 1, -W, W};
    for (int s = 0; s < steps; ++s) {
        if (progress && (s & 63) == 0 && !progress(static_cast<float>(s) / steps)) return SettledFlow{};
        // Fluxes from the surfaces' differences.
        for (const size_t li : active) {
            const int x = static_cast<int>(li % W), z = static_cast<int>(li / W);
            const bool ok[4] = {x > 0, x + 1 < W, z > 0, z + 1 < H};
            const float hi = ground[li] + d[li];
            glm::vec4& fl = flux[li];
            float sum = 0.0f;
            for (int n = 0; n < 4; ++n) {
                float v = 0.0f;
                if (ok[n]) {
                    const size_t j = static_cast<size_t>(static_cast<long>(li) + off[n]);
                    if (k[j] && !(k[li] == 2 && k[j] == 2))
                        v = std::max(0.0f, fl[n] * keep + dt * g * l * (hi - (ground[j] + d[j])));
                }
                fl[n] = v;
                sum += v;
            }
            // Never more out than the cell holds.
            if (sum * dt > d[li] * area && sum > 0.0f) fl *= d[li] * area / (sum * dt);
        }
        // Depths from what came in and went out; held cells keep theirs.
        const bool avg = s >= from_avg;
        for (const size_t li : active) {
            if (k[li] != 1) continue;
            const glm::vec4 fo = flux[li];
            const int x = static_cast<int>(li % W), z = static_cast<int>(li / W);
            const glm::vec4 none(0.0f);
            const glm::vec4 fl = x > 0 ? flux[li - 1] : none, fr = x + 1 < W ? flux[li + 1] : none;
            const glm::vec4 ft = z > 0 ? flux[li - W] : none, fb = z + 1 < H ? flux[li + W] : none;
            const float in = fl[1] + fr[0] + ft[3] + fb[2];
            const float d0 = d[li];
            d[li] = std::max(0.0f, d0 + dt * (in - (fo[0] + fo[1] + fo[2] + fo[3])) / area);
            if (!avg) continue;
            // The velocity through the cell: the mean of its x and z throughflow.
            const float dm = std::max(0.05f, 0.5f * (d0 + d[li]));
            const float qx = 0.5f * (fl[1] - fo[0] + fo[1] - fr[0]);
            const float qz = 0.5f * (ft[3] - fo[2] + fo[3] - fb[2]);
            vsum[li] += glm::vec2(qx, qz) / (l * dm);
        }
    }
    if (progress) progress(1.0f);

    // The mean over the last steps, smoothed over the neighbours (one 3x3
    // pass over the moving cells, the centre weighted): the pipes leave a
    // texel-to-texel grain that the ripples, carried along it, would show as
    // swirls; more passes wash out a rock's wake.
    const float navg = static_cast<float>(steps - from_avg);
    for (const size_t li : active)
        if (k[li] == 1) vsum[li] /= navg;
    for (int pass = 0; pass < 1; ++pass) {
        std::vector<glm::vec2> sm = vsum;
        for (const size_t li : active) {
            if (k[li] != 1) continue;
            const int x = static_cast<int>(li % W), z = static_cast<int>(li / W);
            glm::vec2 acc(0.0f);
            float wsum = 0.0f;
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int xx = x + dx, zz = z + dz;
                    if (xx < 0 || zz < 0 || xx >= W || zz >= H) continue;
                    const size_t j = static_cast<size_t>(zz) * W + xx;
                    if (k[j] != 1) continue;
                    const float wt = (dx == 0 ? 2.0f : 1.0f) * (dz == 0 ? 2.0f : 1.0f);
                    acc += vsum[j] * wt;
                    wsum += wt;
                }
            sm[li] = acc / wsum;
        }
        vsum.swap(sm);
    }

    // Speeds as drawn: the run's are scaled so the rivers' mean speed matches
    // the field's drawn current there.
    double drawn = 0.0, ran = 0.0; size_t nr = 0;
    float drawn_max = 0.0f;
    for (const size_t li : active) {
        if (k[li] != 1) continue;
        const size_t i = gi(static_cast<int>(li % W), static_cast<int>(li / W));
        const float sd = glm::length(f.flow[i]);
        drawn_max = std::max(drawn_max, sd);
        if (!f.river[i] || sd < 0.05f) continue;
        drawn += sd;
        ran += glm::length(vsum[li]);
        ++nr;
    }
    out.scale = nr >= 8 && ran > 1e-4 ? static_cast<float>(drawn / ran) : 1.0f;
    out.drawn_mean = nr ? static_cast<float>(drawn / nr) : 0.0f;
    out.drawn_max = drawn_max;
    const float cap = drawn_max > 0.05f ? 2.5f * drawn_max : 6.0f;
    out.origin = f.origin;
    out.extent = f.extent;
    out.n = N;
    out.steps = steps;
    out.flow.assign(count, glm::vec2(std::numeric_limits<float>::quiet_NaN()));
    for (const size_t li : active) {
        if (k[li] != 1) continue;
        glm::vec2 v = vsum[li] * out.scale;
        const float sp = glm::length(v);
        if (sp > cap) v *= cap / sp;
        out.flow[gi(static_cast<int>(li % W), static_cast<int>(li / W))] = v;
        out.max_speed = std::max(out.max_speed, std::min(sp, cap));
        ++out.cells;
    }
    return out;
}

}  // namespace schizo::scene::water
