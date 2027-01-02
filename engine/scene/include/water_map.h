// water_map.h -- the water map, first cut (W2.0 spike, 0.9.28).
//
// A top-down grid over where rivers run into still water (a lake, the sea):
// per texel the river's level, its current, how much of the river is there
// (w: 1 in the river, falling to 0 out in the lake and towards its banks),
// and its look. The still water reads it: where w is high it takes the
// river's current, colour and ripples and stops swelling, so the river and
// the lake are one surface where they meet instead of a river ribbon faded
// over a lake.
//
// Plain data: built on the CPU from shaped rivers (water_shape.h); the
// renderer uploads it as a texture. No scene, no GPU.
#pragma once

#include "water_shape.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

namespace schizo::scene::water {

/// A river's look, carried into the water it joins.
struct RiverLook {
    glm::vec3 deep{0.0f};
    float     clarity = 1.0f;
    glm::vec3 shallow{0.0f};
    float     wave_scale = 1.0f;
};

struct WaterMap {
    static constexpr int kSize = 512;   // texels per side (fixed: the GPU image never changes size)
    glm::vec2 origin{0.0f};             // world xz of the map's corner
    glm::vec2 extent{0.0f};             // world size it covers (0: empty map)
    // Per texel, rows of kSize from origin.z: (level, flow x, flow z, w),
    // (deep rgb, clarity), (shallow rgb, wave scale) -- all but w times w.
    std::vector<glm::vec4> a, b, c;
    bool empty() const { return extent.x <= 0.0f || extent.y <= 0.0f; }
};

/// A hash of what the map is built from: rebuild only when it changes.
inline uint64_t water_map_key(const std::vector<ShapedRiver>& rivers, const std::vector<RiverLook>& looks) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](const void* p, size_t n) {
        const unsigned char* c = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= c[i]; h *= 1099511628211ull; }
    };
    for (const ShapedRiver& r : rivers) {
        if (!r.path.empty()) mix(r.path.data(), r.path.size() * sizeof(glm::vec4));
        if (!r.fade.empty()) mix(r.fade.data(), r.fade.size() * sizeof(float));
        if (!r.calm.empty()) mix(r.calm.data(), r.calm.size() * sizeof(float));
        if (!r.flow.empty()) mix(r.flow.data(), r.flow.size() * sizeof(glm::vec2));
    }
    if (!looks.empty()) mix(looks.data(), looks.size() * sizeof(RiverLook));
    return h;
}

/// Build the map over the rivers' joined stretches (where calm < 1), with a
/// margin. Rivers without a join leave it empty.
/// `only` (world x0, z0, x1, z1): just what of them lies there, over exactly that.
inline WaterMap build_water_map(const std::vector<ShapedRiver>& rivers, const std::vector<RiverLook>& looks,
                                const glm::vec4* only = nullptr) {
    WaterMap m;
    glm::vec2 lo(1e30f), hi(-1e30f);
    for (const ShapedRiver& r : rivers)
        for (size_t i = 0; i < r.path.size(); ++i)
            if (r.calm[i] < 0.999f) {
                const glm::vec2 p(r.path[i].x, r.path[i].z);
                lo = glm::min(lo, p - glm::vec2(r.path[i].w * 2.0f + 4.0f));
                hi = glm::max(hi, p + glm::vec2(r.path[i].w * 2.0f + 4.0f));
            }
    if (hi.x <= lo.x) return m;
    if (only) {
        if (hi.x < only->x || hi.y < only->y || lo.x > only->z || lo.y > only->w) return m;
        lo = glm::vec2(only->x, only->y);
        hi = glm::vec2(only->z, only->w);
    }
    // At least 0.1 m texels; square-ish cover is not needed (x and z apart).
    const float n = static_cast<float>(WaterMap::kSize);
    hi = glm::max(hi, lo + glm::vec2(n * 0.1f));
    m.origin = lo;
    m.extent = hi - lo;
    const size_t count = static_cast<size_t>(WaterMap::kSize) * WaterMap::kSize;
    m.a.assign(count, glm::vec4(0.0f));
    m.b.assign(count, glm::vec4(0.0f));
    m.c.assign(count, glm::vec4(0.0f));
    const glm::vec2 texel = m.extent / n;

    for (size_t ri = 0; ri < rivers.size(); ++ri) {
        const ShapedRiver& r = rivers[ri];
        const RiverLook look = ri < looks.size() ? looks[ri] : RiverLook{};
        // How much of the river the still water takes on: all of it as far as
        // the river is drawn (to where it has eased to that water's level,
        // calm 0), then fading out over the run-on, its sides softening.
        const size_t np = r.path.size();
        std::vector<float> fade(np, 1.0f), soft(np, 0.0f);
        {
            size_t first = 0, last = np - 1;
            while (first + 1 < np && r.calm[first] < 0.001f) ++first;
            while (last > 0 && r.calm[last] < 0.001f) --last;
            if (first > last) continue;   // all of it in still water
            auto plume = [&](size_t from, bool up) {
                float total = 0.0f;
                std::vector<float> d(np, 0.0f);
                for (size_t k = from; up ? k + 1 < np : k > 0; up ? ++k : --k) {
                    const size_t j = up ? k + 1 : k - 1;
                    total += glm::length(glm::vec2(r.path[j].x - r.path[k].x, r.path[j].z - r.path[k].z));
                    d[j] = total;
                }
                total = std::max(total, 1e-3f);
                for (size_t k = from; up ? k < np : true; up ? ++k : --k) {
                    const float u = d[k] / total;
                    fade[k] = 1.0f - u * u * (3.0f - 2.0f * u);
                    soft[k] = std::min(1.0f, u * 4.0f);
                    if (!up && k == 0) break;
                }
            };
            if (last + 1 < np) plume(last, true);
            if (first > 0) plume(first, false);
        }
        for (size_t i = 0; i + 1 < r.path.size(); ++i) {
            if (r.calm[i] >= 0.999f && r.calm[i + 1] >= 0.999f) continue;   // only where it joins
            const glm::vec4 P = r.path[i], Q = r.path[i + 1];
            const glm::vec2 a(P.x, P.z), b(Q.x, Q.z), ab = b - a;
            const float l2 = glm::dot(ab, ab);
            const float reach = std::max(P.w, Q.w);
            const glm::vec2 blo = glm::min(a, b) - glm::vec2(reach), bhi = glm::max(a, b) + glm::vec2(reach);
            const int x0 = std::max(0, static_cast<int>(std::floor((blo.x - m.origin.x) / texel.x)));
            const int x1 = std::min(WaterMap::kSize - 1, static_cast<int>(std::ceil((bhi.x - m.origin.x) / texel.x)));
            const int z0 = std::max(0, static_cast<int>(std::floor((blo.y - m.origin.y) / texel.y)));
            const int z1 = std::min(WaterMap::kSize - 1, static_cast<int>(std::ceil((bhi.y - m.origin.y) / texel.y)));
            for (int z = z0; z <= z1; ++z)
                for (int x = x0; x <= x1; ++x) {
                    const glm::vec2 p = m.origin + (glm::vec2(x, z) + 0.5f) * texel;
                    const float t = l2 > 1e-8f ? glm::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
                    const float half = P.w + (Q.w - P.w) * t;
                    const float d = glm::length(p - (a + ab * t));
                    if (half <= 1e-4f || d >= half) continue;
                    const float s = d / half;   // 0 on the centre line, 1 at the bank
                    const float fd = fade[i] + (fade[i + 1] - fade[i]) * t;
                    const float sf = soft[i] + (soft[i + 1] - soft[i]) * t;
                    const float e0 = 0.6f + (0.2f - 0.6f) * sf;   // softer sides out in the lake
                    const float k = glm::clamp((s - e0) / (1.0f - e0), 0.0f, 1.0f);
                    const float w = fd * (1.0f - k * k * (3.0f - 2.0f * k));
                    const size_t ti = static_cast<size_t>(z) * WaterMap::kSize + x;
                    if (w <= m.a[ti].w) continue;   // the stronger river wins
                    const glm::vec2 f = r.flow[i] + (r.flow[i + 1] - r.flow[i]) * t;
                    // Times w, so the GPU's filtering between a river texel and
                    // an empty one does not pull the values to zero: the
                    // shader divides by the filtered w.
                    m.a[ti] = glm::vec4(glm::vec3(P.y + (Q.y - P.y) * t, f.x, f.y) * w, w);
                    m.b[ti] = glm::vec4(look.deep, look.clarity) * w;
                    m.c[ti] = glm::vec4(look.shallow, look.wave_scale) * w;
                }
        }
    }
    return m;
}

}  // namespace schizo::scene::water

// ============================================================================
// The water field (W2.1-W2.3, 0.9.28): one top-down grid over the terrains,
// every body rendered into it. Per texel: which water is there (one still
// body, by priority then level; or a river), its level, its current, how deep
// it is and how far to the shore. Lakes get currents from where rivers run in
// to where they run out. The renderer uploads it (a texture) and play reads it.
// ============================================================================
namespace schizo::scene::water {

struct WaterField {
    static constexpr int kSize = 512;   // texels per side
    glm::vec2 origin{0.0f};
    glm::vec2 extent{0.0f};             // 0: empty
    std::vector<float>     level;       // world; -1e30: dry
    std::vector<glm::vec2> flow;        // world xz m/s
    std::vector<int16_t>   body;        // still body index + 1; 0: none (dry, or only a river)
    std::vector<uint8_t>   river;       // 1: a river is the water here
    std::vector<float>     depth;       // level - ground (m), 0 where dry or unknown
    std::vector<float>     shore;       // metres to the nearest dry texel
    std::vector<float>     land;        // dry texels: metres to the nearest water (W3.4), 0 where wet
    std::vector<float>     near_level;  // dry texels: that water's level; wet: their own
    std::vector<uint8_t>   settled;     // 1: the current is a Settle water run's (W4.6)
    bool empty() const { return extent.x <= 0.0f || extent.y <= 0.0f; }
    glm::vec2 texel() const { return extent / static_cast<float>(kSize); }
    /// The texel at world xz, or -1 outside.
    long index(const glm::vec2& p) const {
        if (empty()) return -1;
        const glm::vec2 uv = (p - origin) / extent;
        if (uv.x < 0.0f || uv.y < 0.0f || uv.x >= 1.0f || uv.y >= 1.0f) return -1;
        return static_cast<long>(static_cast<int>(uv.y * kSize)) * kSize + static_cast<int>(uv.x * kSize);
    }
};

/// The fine grid (0.9.76). One grid over all terrains is coarse on a large map: 32 m a texel over
/// 16 km. So a second one of this many metres lies round the camera. It moves in steps once
/// the eye is a good way from its middle, and never past the edge of `all`. Empty where the grid
/// over everything is fine enough itself. `now`: where it is (empty: nowhere yet).
inline constexpr float kFineWater = 512.0f;
inline glm::vec4 fine_water_rect(const glm::vec4& all, const glm::vec2& eye, const glm::vec4& now) {
    const glm::vec2 lo(all.x, all.y), hi(all.z, all.w), size = hi - lo;
    if (std::min(size.x, size.y) < kFineWater || std::max(size.x, size.y) < 1.5f * kFineWater) return glm::vec4(0.0f);
    constexpr float half = kFineWater * 0.5f, step = 32.0f;
    const auto inside = [&](const glm::vec2& p) { return glm::clamp(p, lo + half, hi - half); };
    const glm::vec2 wanted = inside(eye), middle = (glm::vec2(now.x, now.y) + glm::vec2(now.z, now.w)) * 0.5f;
    if (now.z > now.x && now.x >= lo.x && now.y >= lo.y && now.z <= hi.x && now.w <= hi.y &&
        std::max(std::abs(wanted.x - middle.x), std::abs(wanted.y - middle.y)) < 96.0f) return now;
    const glm::vec2 m = inside(glm::round(wanted / step) * step);
    return glm::vec4(m - half, m + half);
}

/// The settled current at world xz (W4.6), or false where there is none.
using SettledAt = std::function<bool(const glm::vec2&, glm::vec2&)>;

/// What a field is built from, hashed (with the ground's version from the caller).
inline uint64_t water_field_key(const WaterSet& set, const std::vector<ShapedRiver>& rivers,
                                const glm::vec4& rect, uint64_t ground_version) {
    uint64_t h = water_map_key(rivers, {}) ^ (ground_version * 0x9E3779B97F4A7C15ull);
    auto mix = [&](const void* p, size_t n) {
        const unsigned char* c = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= c[i]; h *= 1099511628211ull; }
    };
    mix(&rect, sizeof(rect));
    for (const StillWater& w : set.still) {
        mix(&w.center, sizeof(w.center));
        mix(&w.size, sizeof(w.size));
        mix(&w.priority, sizeof(w.priority));
        mix(&w.physical, sizeof(w.physical));
        if (!w.mask.empty()) mix(w.mask.data(), w.mask.size());
    }
    return h;
}

/// Build the field over `rect` (world x0, z0, x1, z1). `still_ok(i)`: which
/// still bodies take part (all when empty). `settled`: a Settle water run's
/// current (W4.6), taken wherever there is water and it has one. `over`: the field over
/// everything, for a fine one over a part of it. A lake's current comes from there, because it
/// depends on the whole lake, and so do distances that reach past the part's edge.
inline WaterField build_water_field(const WaterSet& set, const std::vector<ShapedRiver>& rivers,
                                    const glm::vec4& rect,
                                    const std::function<bool(size_t)>& still_ok = {},
                                    const SettledAt& settled = {},
                                    const WaterField* over = nullptr) {
    WaterField f;
    if (rect.z <= rect.x || rect.w <= rect.y) return f;
    constexpr int N = WaterField::kSize;
    f.origin = glm::vec2(rect.x, rect.y);
    f.extent = glm::vec2(rect.z - rect.x, rect.w - rect.y);
    const size_t count = static_cast<size_t>(N) * N;
    f.level.assign(count, -1e30f);
    f.flow.assign(count, glm::vec2(0.0f));
    f.body.assign(count, 0);
    f.river.assign(count, 0);
    f.depth.assign(count, 0.0f);
    f.shore.assign(count, 0.0f);
    const glm::vec2 tx = f.texel();
    std::vector<float> ground(count, -1e30f);
    auto centre = [&](int x, int z) { return f.origin + (glm::vec2(x, z) + 0.5f) * tx; };
    if (set.ground)
        for (int z = 0; z < N; ++z)
            for (int x = 0; x < N; ++x) {
                const glm::vec2 p = centre(x, z);
                float g = 0.0f;
                if (set.ground(p.x, p.y, g)) ground[static_cast<size_t>(z) * N + x] = g;
            }

    // Still water: in each texel the body with the highest priority, then the
    // highest surface. Shaped lakes by their mask; open water where the
    // ground is below it.
    for (size_t b = 0; b < set.still.size() && b < 32000; ++b) {
        if (still_ok && !still_ok(b)) continue;
        const StillWater& w = set.still[b];
        const glm::vec2 lo(w.center.x - w.size.x * 0.5f, w.center.z - w.size.y * 0.5f);
        const int x0 = std::max(0, static_cast<int>(std::floor((lo.x - f.origin.x) / tx.x)));
        const int x1 = std::min(N - 1, static_cast<int>(std::floor((lo.x + w.size.x - f.origin.x) / tx.x)));
        const int z0 = std::max(0, static_cast<int>(std::floor((lo.y - f.origin.y) / tx.y)));
        const int z1 = std::min(N - 1, static_cast<int>(std::floor((lo.y + w.size.y - f.origin.y) / tx.y)));
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                const size_t i = static_cast<size_t>(z) * N + x;
                const glm::vec2 p = centre(x, z);
                if (!w.near(p, 0.0f)) continue;
                if (w.mask.empty() && ground[i] > -1e29f && ground[i] >= w.center.y) continue;   // dry land
                if (const int cur = f.body[i]; cur > 0) {
                    const StillWater& o = set.still[static_cast<size_t>(cur - 1)];
                    if (o.priority > w.priority || (o.priority == w.priority && o.center.y >= w.center.y)) continue;
                }
                f.body[i] = static_cast<int16_t>(b + 1);
                f.level[i] = w.center.y;
            }
    }

    // Rivers: as drawn (to where they ease into still water), above what is there.
    // A Settle water run works on the grid over everything. A stream that is not two cells of
    // it wide has no current of its own there, so it keeps the one along its path (0.9.76).
    const glm::vec2 settle_cell = over && !over->empty() ? over->texel() : tx;
    const float     settle_half = std::max(settle_cell.x, settle_cell.y);
    std::vector<uint8_t> brook(count, 0);
    for (const ShapedRiver& r : rivers) {
        const size_t np = r.path.size();
        for (size_t i = 0; i + 1 < np; ++i) {
            if (r.calm[i] < 0.001f && r.calm[i + 1] < 0.001f) continue;   // carried on by the still water
            const glm::vec4 P = r.path[i], Q = r.path[i + 1];
            const glm::vec2 a(P.x, P.z), ab = glm::vec2(Q.x, Q.z) - a;
            const float l2 = glm::dot(ab, ab);
            const float reach = std::max(P.w, Q.w);
            const glm::vec2 blo = glm::min(a, a + ab) - glm::vec2(reach), bhi = glm::max(a, a + ab) + glm::vec2(reach);
            const int x0 = std::max(0, static_cast<int>(std::floor((blo.x - f.origin.x) / tx.x)));
            const int x1 = std::min(N - 1, static_cast<int>(std::floor((bhi.x - f.origin.x) / tx.x)));
            const int z0 = std::max(0, static_cast<int>(std::floor((blo.y - f.origin.y) / tx.y)));
            const int z1 = std::min(N - 1, static_cast<int>(std::floor((bhi.y - f.origin.y) / tx.y)));
            for (int z = z0; z <= z1; ++z)
                for (int x = x0; x <= x1; ++x) {
                    const glm::vec2 p = centre(x, z);
                    const float t = l2 > 1e-8f ? glm::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
                    if (glm::length(p - (a + ab * t)) > P.w + (Q.w - P.w) * t) continue;
                    const size_t ti = static_cast<size_t>(z) * N + x;
                    const float lv = P.y + (Q.y - P.y) * t;
                    if (f.level[ti] > lv + 0.1f) continue;   // under still water
                    f.level[ti] = std::max(f.level[ti], lv);
                    f.river[ti] = 1;
                    brook[ti] = P.w + (Q.w - P.w) * t < settle_half;
                    f.flow[ti] = r.flow[i] + (r.flow[i + 1] - r.flow[i]) * t;
                }
        }
    }

    // Depth, and the distance to the shore (two-pass chamfer, metres).
    const float big = 1e9f;
    for (size_t i = 0; i < count; ++i) {
        const bool wet = f.level[i] > -1e29f;
        f.depth[i] = wet && ground[i] > -1e29f ? std::max(0.0f, f.level[i] - ground[i]) : 0.0f;
        f.shore[i] = wet ? big : 0.0f;
    }
    {
        const float dx = tx.x, dz = tx.y, dd = std::sqrt(dx * dx + dz * dz);
        auto relax = [&](int x, int z, int ox, int oz, float c) {
            const int nx = x + ox, nz = z + oz;
            if (nx < 0 || nz < 0 || nx >= N || nz >= N) return;
            float& d = f.shore[static_cast<size_t>(z) * N + x];
            d = std::min(d, f.shore[static_cast<size_t>(nz) * N + nx] + c);
        };
        for (int z = 0; z < N; ++z)
            for (int x = 0; x < N; ++x) {
                relax(x, z, -1, 0, dx); relax(x, z, 0, -1, dz); relax(x, z, -1, -1, dd); relax(x, z, 1, -1, dd);
            }
        for (int z = N - 1; z >= 0; --z)
            for (int x = N - 1; x >= 0; --x) {
                relax(x, z, 1, 0, dx); relax(x, z, 0, 1, dz); relax(x, z, 1, 1, dd); relax(x, z, -1, 1, dd);
            }
        for (float& d : f.shore) d = std::min(d, 1e4f);
    }
    // The other way for dry ground (W3.4, the wet shore): how far to the
    // nearest water, and its level -- carried along the same chamfer.
    f.land.assign(count, 0.0f);
    f.near_level.assign(count, -1e30f);
    for (size_t i = 0; i < count; ++i) {
        const bool wet = f.level[i] > -1e29f;
        f.land[i] = wet ? 0.0f : big;
        if (wet) f.near_level[i] = f.level[i];
    }
    {
        const float dx = tx.x, dz = tx.y, dd = std::sqrt(dx * dx + dz * dz);
        auto relax = [&](int x, int z, int ox, int oz, float c) {
            const int nx = x + ox, nz = z + oz;
            if (nx < 0 || nz < 0 || nx >= N || nz >= N) return;
            const size_t i = static_cast<size_t>(z) * N + x, j = static_cast<size_t>(nz) * N + nx;
            if (f.land[j] + c < f.land[i]) { f.land[i] = f.land[j] + c; f.near_level[i] = f.near_level[j]; }
        };
        for (int z = 0; z < N; ++z)
            for (int x = 0; x < N; ++x) {
                relax(x, z, -1, 0, dx); relax(x, z, 0, -1, dz); relax(x, z, -1, -1, dd); relax(x, z, 1, -1, dd);
            }
        for (int z = N - 1; z >= 0; --z)
            for (int x = N - 1; x >= 0; --x) {
                relax(x, z, 1, 0, dx); relax(x, z, 0, 1, dz); relax(x, z, 1, 1, dd); relax(x, z, -1, 1, dd);
            }
        for (float& d : f.land) d = std::min(d, 1e4f);
    }

    if (over) {
        for (int z = 0; z < N; ++z)
            for (int x = 0; x < N; ++x) {
                const size_t i = static_cast<size_t>(z) * N + x;
                const glm::vec2 p = centre(x, z), at = (p - over->origin) / over->texel() - 0.5f;
                const long there = over->index(p);
                if (there < 0) continue;
                // Nothing nearer than the edge has been missed; past it, the other one knows.
                const float edge = std::min((std::min(x, N - 1 - x) + 0.5f) * tx.x, (std::min(z, N - 1 - z) + 0.5f) * tx.y);
                float shore = 0.0f, land = 0.0f, part = 0.0f;
                glm::vec2 current(0.0f);
                const glm::ivec2 c(glm::floor(at));
                const glm::vec2 t = at - glm::vec2(c);
                for (int k = 0; k < 4; ++k) {
                    const int ox = std::clamp(c.x + (k & 1), 0, N - 1), oz = std::clamp(c.y + (k >> 1), 0, N - 1);
                    const size_t o = static_cast<size_t>(oz) * N + ox;
                    const float share = ((k & 1) ? t.x : 1.0f - t.x) * ((k >> 1) ? t.y : 1.0f - t.y);
                    shore += over->shore[o] * share;
                    land  += over->land[o] * share;
                    if (f.body[i] > 0 && over->body[o] == f.body[i] && !over->river[o]) { current += over->flow[o] * share; part += share; }
                }
                if (f.shore[i] > edge) f.shore[i] = std::max(edge, std::min(f.shore[i], shore));
                if (f.land[i] > edge && land < f.land[i]) {
                    f.land[i] = std::max(edge, land);
                    f.near_level[i] = over->near_level[static_cast<size_t>(there)];
                }
                if (!f.river[i] && part > 1e-3f) f.flow[i] = current / part;
            }
    }

    // Lake currents (W2.3): in each still body, from where rivers run in
    // (sources) to where they run out (sinks). Both: the flow of a potential
    // (relaxed Laplace); only one kind: along the way to / from it, dying
    // away over a few river widths.
    struct Port { glm::vec2 p; float half; float speed; bool in; };
    std::vector<std::vector<Port>> ports(set.still.size());
    for (const ShapedRiver& r : rivers) {
        const size_t np = r.path.size();
        if (np < 2 || over) continue;
        auto add = [&](size_t k, bool in) {
            const glm::vec4& q = r.path[k];
            const long ti = f.index(glm::vec2(q.x, q.z));
            if (ti < 0 || f.body[static_cast<size_t>(ti)] <= 0) return;
            const size_t b = static_cast<size_t>(f.body[static_cast<size_t>(ti)] - 1);
            // The river's own speed near there (where it is still itself), and
            // a lake's current a gentle share of it.
            float v = 0.0f;
            for (size_t j = 0; j < np; ++j)
                if (r.calm[j] > 0.5f && (in ? j + 8 >= k : j <= k + 8)) v = std::max(v, glm::length(r.flow[j]));
            ports[b].push_back({glm::vec2(q.x, q.z), std::max(q.w, tx.x), glm::clamp(0.3f * v, 0.1f, 0.8f), in});
        };
        // The drawn ends: where calm reaches 0 (the mouth) / leaves it (the outlet).
        if (r.joined_end) { size_t k = np - 1; while (k > 0 && r.calm[k] < 0.001f) --k; add(std::min(np - 1, k + 1), true); }
        if (r.joined_start) { size_t k = 0; while (k + 1 < np && r.calm[k] < 0.001f) ++k; add(k > 0 ? k - 1 : 0, false); }
    }
    for (size_t b = 0; b < ports.size(); ++b) {
        if (ports[b].empty()) continue;
        // The body's texels (bounding box first).
        int bx0 = N, bx1 = -1, bz0 = N, bz1 = -1;
        for (int z = 0; z < N; ++z)
            for (int x = 0; x < N; ++x)
                if (f.body[static_cast<size_t>(z) * N + x] == static_cast<int16_t>(b + 1) && !f.river[static_cast<size_t>(z) * N + x]) {
                    bx0 = std::min(bx0, x); bx1 = std::max(bx1, x); bz0 = std::min(bz0, z); bz1 = std::max(bz1, z);
                }
        if (bx1 < 0) continue;
        const int W = bx1 - bx0 + 1, H = bz1 - bz0 + 1;
        auto in_body = [&](int x, int z) {
            if (x < bx0 || z < bz0 || x > bx1 || z > bz1) return false;
            const size_t i = static_cast<size_t>(z) * N + x;
            return f.body[i] == static_cast<int16_t>(b + 1) && !f.river[i];
        };
        // Port texels: within a port's half width of it.
        std::vector<int8_t> port(static_cast<size_t>(W) * H, 0);   // 1 source, -1 sink
        float speed_in = 0.0f, speed_out = 0.0f, half_in = 0.0f, half_out = 0.0f;
        for (const Port& pt : ports[b]) {
            (pt.in ? speed_in : speed_out) = std::max(pt.in ? speed_in : speed_out, pt.speed);
            (pt.in ? half_in : half_out) = std::max(pt.in ? half_in : half_out, pt.half);
            for (int z = bz0; z <= bz1; ++z)
                for (int x = bx0; x <= bx1; ++x)
                    if (in_body(x, z) && glm::length(centre(x, z) - pt.p) <= pt.half + 0.75f * std::max(tx.x, tx.y))
                        port[static_cast<size_t>(z - bz0) * W + (x - bx0)] = pt.in ? 1 : -1;
        }
        const bool has_in = speed_in > 0.0f, has_out = speed_out > 0.0f;
        std::vector<float> phi(static_cast<size_t>(W) * H, 0.0f);
        auto L = [&](int x, int z) -> float& { return phi[static_cast<size_t>(z - bz0) * W + (x - bx0)]; };
        auto P = [&](int x, int z) { return port[static_cast<size_t>(z - bz0) * W + (x - bx0)]; };
        float scale_len = 1.0f;
        if (has_in && has_out && static_cast<size_t>(W) * H <= 120000) {
            // Laplace: 1 at the sources, 0 at the sinks, no flow through the shore.
            for (int z = bz0; z <= bz1; ++z)
                for (int x = bx0; x <= bx1; ++x) L(x, z) = P(x, z) > 0 ? 1.0f : 0.5f;
            const int iters = std::min(3000, 6 * std::max(W, H));
            for (int it = 0; it < iters; ++it)
                for (int z = bz0; z <= bz1; ++z)
                    for (int x = bx0; x <= bx1; ++x) {
                        if (!in_body(x, z) || P(x, z) != 0) { if (P(x, z) < 0) L(x, z) = 0.0f; continue; }
                        float s = 0.0f; int n = 0;
                        const int o[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                        for (const auto& d : o)
                            if (in_body(x + d[0], z + d[1])) { s += L(x + d[0], z + d[1]); ++n; }
                        if (n) L(x, z) += 1.8f * (s / n - L(x, z));   // over-relaxed
                    }
        } else {
            // Distance through the water from the ports (all of one kind; with
            // both on a body too big to relax, from the sinks).
            const bool from_out = has_out;
            std::vector<float>& d = phi;
            std::fill(d.begin(), d.end(), 1e9f);
            for (int z = bz0; z <= bz1; ++z)
                for (int x = bx0; x <= bx1; ++x)
                    if (P(x, z) == (from_out ? -1 : 1)) L(x, z) = 0.0f;
            for (int pass = 0; pass < 4; ++pass) {
                const bool fwd = pass % 2 == 0;
                for (int zz = 0; zz < H; ++zz)
                    for (int xx = 0; xx < W; ++xx) {
                        const int x = fwd ? bx0 + xx : bx1 - xx, z = fwd ? bz0 + zz : bz1 - zz;
                        if (!in_body(x, z)) continue;
                        const int o[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                        for (const auto& q : o)
                            if (in_body(x + q[0], z + q[1]))
                                L(x, z) = std::min(L(x, z), L(x + q[0], z + q[1]) + (q[0] ? tx.x : tx.y));
                    }
            }
            scale_len = std::max(5.0f, 3.0f * (from_out ? half_out : half_in) * 2.0f);
        }
        // The current: down the potential (toward the sinks) -- for distance
        // from sinks that is down the distance; from sources, up it.
        const bool laplace = has_in && has_out && static_cast<size_t>(W) * H <= 120000;
        float grad_at_in = 0.0f; int n_in = 0;
        std::vector<glm::vec2> g(static_cast<size_t>(W) * H, glm::vec2(0.0f));
        for (int z = bz0; z <= bz1; ++z)
            for (int x = bx0; x <= bx1; ++x) {
                if (!in_body(x, z)) continue;
                auto at = [&](int xx, int zz) { return in_body(xx, zz) ? L(xx, zz) : L(x, z); };
                glm::vec2 gr((at(x + 1, z) - at(x - 1, z)) / (2.0f * tx.x), (at(x, z + 1) - at(x, z - 1)) / (2.0f * tx.y));
                g[static_cast<size_t>(z - bz0) * W + (x - bx0)] = gr;
                if (laplace && P(x, z) > 0) { grad_at_in += glm::length(gr); ++n_in; }
            }
        const float lap_scale = n_in && grad_at_in > 1e-6f ? speed_in / (grad_at_in / n_in) : 0.0f;
        for (int z = bz0; z <= bz1; ++z)
            for (int x = bx0; x <= bx1; ++x) {
                if (!in_body(x, z)) continue;
                const glm::vec2 gr = g[static_cast<size_t>(z - bz0) * W + (x - bx0)];
                const size_t i = static_cast<size_t>(z) * N + x;
                glm::vec2 v(0.0f);
                if (laplace) {
                    v = -gr * lap_scale;
                    const float sp = glm::length(v), cap = 1.2f * std::max(speed_in, speed_out);
                    if (sp > cap) v *= cap / sp;
                } else if (glm::length(gr) > 1e-6f) {
                    const float d = L(x, z);
                    const bool from_out = has_out;
                    const glm::vec2 dir = glm::normalize(gr) * (from_out ? -1.0f : 1.0f);
                    v = dir * (from_out ? speed_out : speed_in) * std::exp(-d / scale_len);
                }
                f.flow[i] = v;
            }
    }
    // A Settle water run's current (W4.6) over the drawn and solved ones --
    // not where it runs against them (a river flipped or redrawn since: its
    // drawn current wins until Settle runs again). Eddies beside a rock run
    // across the drawn current, not against it, and stay.
    f.settled.assign(count, 0);
    if (settled)
        for (int z = 0; z < N; ++z)
            for (int x = 0; x < N; ++x) {
                const size_t i = static_cast<size_t>(z) * N + x;
                glm::vec2 v;
                if (f.level[i] <= -1e29f || brook[i] || !settled(centre(x, z), v)) continue;
                const glm::vec2 d = f.flow[i];
                const float dl = glm::length(d), vl = glm::length(v);
                if (dl > 0.05f && vl > 1e-4f && glm::dot(d, v) < -0.5f * dl * vl) continue;
                f.flow[i] = v;
                f.settled[i] = 1;
            }
    return f;
}

}  // namespace schizo::scene::water
