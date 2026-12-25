#pragma once
// Non-destructive terrain stamps and splines (0.9.24).
//
// A stamp (hill, mountain, crater, plateau, flatten) or a spline (road, ridge)
// is kept on the TerrainComponent as data, not baked into the heights. The
// terrain also keeps the ground WITHOUT them ("base"), and which shapes it was
// that were last worked in. Rebuilding:
//
//   last    = apply(base, the shapes from last time)
//   base   += heights - last    hand sculpting, carving and erosion done since
//                               the last rebuild are kept, wherever they are
//   heights = apply(base, the shapes there are now)
//
// so a stamp can be moved, resized or deleted at any time and the ground it
// leaves behind is exactly what was there, plus whatever was sculpted since.
// The splat (texture layers) works the same way for stamps and splines that
// paint a layer. With no stamps and no splines, nothing extra is stored.
//
// All of that is done only where it can come out as something else: where
// something was changed by hand since, and where shapes stand or stood that are
// not the same any more. The rest of the ground is not looked at.
//
// Heights are stored divided by the terrain's height scale (as everywhere);
// every value on a stamp or spline is in metres.

#include "assets/exact_numbers.h"
#include "terrain_component.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <istream>
#include <sstream>
#include <string>
#include <vector>

namespace schizo::scene {

namespace stamp_detail {

inline float hash01(int x, int z, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(z) * 668265263u +
                 seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return static_cast<float>(h & 0xffffffu) / 16777215.0f;
}

inline float value_noise(float x, float z, uint32_t seed) {
    const float fx = std::floor(x), fz = std::floor(z);
    const int ix = static_cast<int>(fx), iz = static_cast<int>(fz);
    float tx = x - fx, tz = z - fz;
    tx = tx * tx * (3.0f - 2.0f * tx);
    tz = tz * tz * (3.0f - 2.0f * tz);
    const float a = hash01(ix, iz, seed),     b = hash01(ix + 1, iz, seed);
    const float c = hash01(ix, iz + 1, seed), d = hash01(ix + 1, iz + 1, seed);
    return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * tz;
}

/// Ridged noise in 0..1, sharp crests: what makes a mountain look broken.
inline float ridged(float x, float z, uint32_t seed) {
    float sum = 0.0f, amp = 0.5f, freq = 1.0f, norm = 0.0f;
    for (int o = 0; o < 4; ++o) {
        const float n = 1.0f - std::fabs(value_noise(x * freq, z * freq, seed + o * 101u) * 2.0f - 1.0f);
        sum += n * n * amp;
        norm += amp;
        amp *= 0.5f;
        freq *= 2.1f;
    }
    return sum / norm;
}

inline float smoothstep(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

/// Which way a stamp is turned. The same for all of its points.
struct Turn {
    float c, s;
    explicit Turn(const TerrainStamp& stamp) {
        const float a = -stamp.rotation * 0.017453292f;
        c = std::cos(a);
        s = std::sin(a);
    }
};

/// Looks at one more segment of a path, from `a` to `b`: when it is nearer to `p` than `best`,
/// then `best`, `y` and `half_width` are what the path has there.
inline void nearer(const glm::vec4& from, const glm::vec4& to, const glm::vec2& p, float& best, float& y, float& half_width) {
    const glm::vec2 a(from.x, from.y), b(to.x, to.y);
    const glm::vec2 ab = b - a;
    const float len2 = glm::dot(ab, ab);
    const float t = len2 > 1e-8f ? std::clamp(glm::dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
    const float d = glm::length(p - (a + ab * t));
    if (d < best) {
        best = d;
        y = from.z + (to.z - from.z) * t;
        half_width = from.w + (to.w - from.w) * t;
    }
}

/// How strongly a path changes the ground, or paints it, at a distance from its middle.
inline float path_weight(float d, float half_width, float shoulder) {
    const float w = std::max(0.05f, half_width), sh = std::max(0.01f, shoulder);
    if (d <= w) return 1.0f;
    if (d >= w + sh) return 0.0f;
    return 1.0f - smoothstep(w, w + sh, d);
}
inline float path_paint(float d, float half_width, float shoulder) {
    // The path itself and half its shoulder, so a road reads as one.
    const float w = std::max(0.05f, half_width), sh = std::max(0.01f, shoulder) * 0.5f;
    return d <= w ? 1.0f : 1.0f - smoothstep(w, w + sh, d);
}

}  // namespace stamp_detail

/// Where a stamp reaches, in terrain-local metres (its rotated, stretched
/// footprint's bounding circle).
inline float stamp_reach(const TerrainStamp& s) {
    return std::max(0.01f, s.radius) * std::max(1.0f, s.stretch);
}

/// A stamp at a terrain-local point: what it does there. `delta` is metres
/// (Add/Max/Min) or the level to bring the ground to (Flatten); `weight` is
/// how strongly it applies (0 outside it).
inline void stamp_at(const TerrainStamp& s, const stamp_detail::Turn& turn, float lx, float lz, float& delta, float& weight) {
    using namespace stamp_detail;
    delta = 0.0f;
    weight = 0.0f;
    const float r0 = std::max(0.01f, s.radius);
    const float dx = lx - s.x, dz = lz - s.z;
    const float u  = (dx * turn.c - dz * turn.s) / (r0 * std::max(0.05f, s.stretch));
    const float v  = (dx * turn.s + dz * turn.c) / r0;
    const float r  = std::sqrt(u * u + v * v);
    if (r >= 1.0f) return;
    const float f     = std::clamp(s.falloff, 0.0f, 1.0f);
    const float inner = 1.0f - std::max(0.02f, f);
    const float edge  = 1.0f - smoothstep(inner, 1.0f, r);      // 1 inside, fades to 0 at the rim
    const float bell  = (1.0f - r * r) * (1.0f - r * r);          // smooth dome, flat at the rim
    switch (s.shape) {
        case TerrainStamp::Hill:
            delta = s.height * bell;
            weight = 1.0f;
            break;
        case TerrainStamp::Mountain: {
            // Peaks and ridges from noise that moves and turns with the stamp,
            // so the same mountain comes back wherever it is put.
            const float n  = ridged(u * 2.5f + 17.0f, v * 2.5f + 31.0f, s.seed);
            const float rr = std::clamp(s.roughness, 0.0f, 1.0f);
            const float cone = std::pow(std::max(0.0f, 1.0f - r), 1.4f);
            delta = s.height * cone * ((1.0f - rr * 0.6f) + rr * 0.9f * n) * (1.0f - smoothstep(0.85f, 1.0f, r));
            weight = 1.0f;
            break;
        }
        case TerrainStamp::Crater: {
            // A bowl sunk by `height` with a raised rim, fading out past it.
            const float bowl = std::max(0.0f, 1.0f - (r / 0.7f) * (r / 0.7f));
            const float rim  = std::exp(-((r - 0.72f) / 0.13f) * ((r - 0.72f) / 0.13f));
            delta = s.height * (0.35f * rim - bowl) * (1.0f - smoothstep(0.85f, 1.0f, r));
            weight = 1.0f;
            break;
        }
        case TerrainStamp::Plateau:
            delta = s.height * edge;
            weight = 1.0f;
            break;
        case TerrainStamp::Flatten:
        default:
            delta = s.height;
            weight = edge;
            break;
    }
}
inline void stamp_at(const TerrainStamp& s, float lx, float lz, float& delta, float& weight) {
    stamp_at(s, stamp_detail::Turn(s), lx, lz, delta, weight);
}

/// How much of a texture layer a stamp paints at a point (0..1).
inline float stamp_paint_at(const TerrainStamp& s, float lx, float lz) {
    float d, w;
    TerrainStamp flat = s;
    flat.shape = TerrainStamp::Flatten;   // the footprint with its soft edge
    stamp_at(flat, lx, lz, d, w);
    return w;
}

/// The nearest point of a spline to (lx, lz): distance, and the point's
/// interpolated y and half width. False when the spline has no segment.
inline bool spline_nearest(const TerrainSpline& sp, float lx, float lz,
                           float& dist, float& y, float& half_width) {
    const auto& P = sp.points;
    if (P.empty()) return false;
    float best = 1e30f;
    if (P.size() == 1) {
        best = glm::length(glm::vec2(lx - P[0].x, lz - P[0].y));
        y = P[0].z; half_width = P[0].w;
    }
    for (size_t i = 0; i + 1 < P.size(); ++i) stamp_detail::nearer(P[i], P[i + 1], glm::vec2(lx, lz), best, y, half_width);
    dist = best;
    return true;
}

/// A spline at a point: weight of its influence (0..1), and its y there.
inline float spline_at(const TerrainSpline& sp, float lx, float lz, float& y) {
    float d, w;
    return spline_nearest(sp, lx, lz, d, y, w) ? stamp_detail::path_weight(d, w, sp.shoulder) : 0.0f;
}
/// How much of a texture layer it paints there (0..1).
inline float spline_paint_at(const TerrainSpline& sp, float lx, float lz) {
    float d, y, w;
    return spline_nearest(sp, lx, lz, d, y, w) ? stamp_detail::path_paint(d, w, sp.shoulder) : 0.0f;
}

/// Terrain-local box a spline can touch.
inline void spline_bounds(const TerrainSpline& sp, float& x0, float& z0, float& x1, float& z1) {
    x0 = z0 = 1e30f; x1 = z1 = -1e30f;
    for (const auto& p : sp.points) {
        const float r = p.w + sp.shoulder;
        x0 = std::min(x0, p.x - r); x1 = std::max(x1, p.x + r);
        z0 = std::min(z0, p.y - r); z1 = std::max(z1, p.y + r);
    }
}

/// Bring the heights (and the paint) up to date with the stamps and splines, where they have
/// changed since the last time. What was changed by hand alone is no reason to: it stays as it is
/// until a shape changes. True when there was something to do.
bool rebuild_terrain_stack(TerrainComponent& tc, const Each& each = {});

/// Another number of cells or another size, and the ground stays: what was a third of the
/// way across is that afterwards, so a larger size stretches it, and more cells lie on the
/// slopes there were. Fewer lose what is between them. Stamps and splines keep their metres:
/// they come off before and go on again afterwards.
void refit_terrain(TerrainComponent& tc, int cells, float size, const Each& each = {});

// ---- Scene file lines -------------------------------------------------------
// TERRAIN_STAMP=enabled,shape,blend,x,z,radius,height,falloff,rotation,stretch,roughness,seed,paint,name
// TERRAIN_SPLINE=enabled,kind,shoulder,paint,count,x,z,y,w,...,name
// The name is last so it may hold commas.

inline std::string stamp_to_line(const TerrainStamp& s) {
    std::ostringstream o;
    gws::assets::exact_numbers(o);
    o << (s.enabled ? 1 : 0) << ',' << s.shape << ',' << s.blend << ',' << s.x << ',' << s.z << ',' << s.radius << ','
      << s.height << ',' << s.falloff << ',' << s.rotation << ',' << s.stretch << ',' << s.roughness << ',' << s.seed
      << ',' << s.paint_layer << ',' << s.name;
    return o.str();
}

namespace stamp_detail {
/// The comma-separated numbers of a line, read one after the other. `ok` turns
/// false where one is missing; `pos` is where the rest of the line starts.
struct Numbers {
    const std::string& line;
    size_t pos = 0;
    bool ok = true;

    float real() {
        float v = 0.0f;
        ok = gws::assets::read_float(next(), v) && ok;
        return v;
    }
    int whole(int low, int high) {
        const char* at = next();
        char* end = nullptr;
        const long v = std::strtol(at, &end, 10);
        ok = ok && end != at;
        return static_cast<int>(std::clamp(v, static_cast<long>(low), static_cast<long>(high)));
    }
    uint32_t seed() {
        const char* at = next();
        char* end = nullptr;
        const unsigned long v = std::strtoul(at, &end, 10);
        ok = ok && end != at;
        return static_cast<uint32_t>(v);
    }

private:
    const char* next() {
        const size_t comma = line.find(',', pos);
        if (comma == std::string::npos) return "";
        const char* at = line.c_str() + pos;
        pos = comma + 1;
        return at;
    }
};
}  // namespace stamp_detail

inline bool stamp_from_line(const std::string& line, TerrainStamp& s) {
    stamp_detail::Numbers n{line};
    TerrainStamp r;
    r.enabled = n.whole(0, 1) != 0;
    r.shape = n.whole(0, TerrainStamp::kShapeCount - 1);
    r.blend = n.whole(0, TerrainStamp::kBlendCount - 1);
    r.x = n.real(); r.z = n.real(); r.radius = n.real(); r.height = n.real();
    r.falloff = n.real(); r.rotation = n.real(); r.stretch = n.real(); r.roughness = n.real();
    r.seed = n.seed();
    r.paint_layer = n.whole(-1, kTerrainLayers - 1);
    if (!n.ok) return false;
    r.name = line.substr(n.pos);
    s = r;
    return true;
}

inline std::string spline_to_line(const TerrainSpline& sp) {
    std::ostringstream o;
    gws::assets::exact_numbers(o);
    o << (sp.enabled ? 1 : 0) << ',' << sp.kind << ',' << sp.shoulder << ',' << sp.paint_layer << ','
      << sp.points.size() << ',';
    for (const auto& p : sp.points) o << p.x << ',' << p.y << ',' << p.z << ',' << p.w << ',';
    o << sp.name;
    return o.str();
}

inline bool spline_from_line(const std::string& line, TerrainSpline& sp) {
    stamp_detail::Numbers n{line};
    TerrainSpline r;
    r.enabled = n.whole(0, 1) != 0;
    r.kind = n.whole(0, TerrainSpline::kKindCount - 1);
    r.shoulder = n.real();
    r.paint_layer = n.whole(-1, kTerrainLayers - 1);
    const int count = n.whole(0, 4096);
    for (int i = 0; i < count && n.ok; ++i) {
        glm::vec4 p;
        for (int c = 0; c < 4; ++c) p[c] = n.real();
        r.points.push_back(p);
    }
    if (!n.ok) return false;
    r.name = line.substr(n.pos);
    sp = r;
    return true;
}

// ---- Sidecar: the ground without the stack ---------------------------------
// <scene>.terrain_<n>.stack: "GWSSTACK1\n", uint32 heights count, floats, uint32 splat
// bytes count, bytes (0 when no stamp paints). Written only when HasStack().

/// What comes before the heights.
inline std::string stack_file_head(const TerrainComponent& tc) {
    const uint32_t count = static_cast<uint32_t>(tc.StackBaseHeights().size());
    std::string head = "GWSSTACK1\n";
    head.append(reinterpret_cast<const char*>(&count), sizeof count);
    return head;
}

/// Takes the ground beneath out of such a file. The heights, the paint and the shapes have to be
/// there already. False when the file is not for this terrain, or not complete.
bool read_stack_file(TerrainComponent& tc, std::istream& in);

/// Without the file: what can be told of the ground beneath from the heights. Right for a shape
/// that adds to it, but what a road or a plateau has made flat stays so.
void guess_stack_base(TerrainComponent& tc);

}  // namespace schizo::scene
