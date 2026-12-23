#pragma once
// Non-destructive terrain stamps and splines (0.9.24).
//
// A stamp (hill, mountain, crater, plateau, flatten) or a spline (road, ridge)
// is kept on the TerrainComponent as data, not baked into the heights. The
// terrain also keeps the ground WITHOUT them ("base") and the result it last
// wrote ("last"). Rebuilding:
//
//   base += heights - last      hand sculpting, carving and erosion done since
//                               the last rebuild are kept, wherever they are
//   heights = apply(base, stamps, splines)
//   last = heights
//
// so a stamp can be moved, resized or deleted at any time and the ground it
// leaves behind is exactly what was there, plus whatever was sculpted since.
// The splat (texture layers) works the same way for stamps and splines that
// paint a layer. With no stamps and no splines, nothing extra is stored.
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
#include <cstring>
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

}  // namespace stamp_detail

/// Where a stamp reaches, in terrain-local metres (its rotated, stretched
/// footprint's bounding circle).
inline float stamp_reach(const TerrainStamp& s) {
    return std::max(0.01f, s.radius) * std::max(1.0f, s.stretch);
}

/// A stamp at a terrain-local point: what it does there. `delta` is metres
/// (Add/Max/Min) or the level to bring the ground to (Flatten); `weight` is
/// how strongly it applies (0 outside it).
inline void stamp_at(const TerrainStamp& s, float lx, float lz, float& delta, float& weight) {
    using namespace stamp_detail;
    delta = 0.0f;
    weight = 0.0f;
    const float r0 = std::max(0.01f, s.radius);
    const float a  = -s.rotation * 0.017453292f;
    const float dx = lx - s.x, dz = lz - s.z;
    const float u  = (dx * std::cos(a) - dz * std::sin(a)) / (r0 * std::max(0.05f, s.stretch));
    const float v  = (dx * std::sin(a) + dz * std::cos(a)) / r0;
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
    for (size_t i = 0; i + 1 < P.size(); ++i) {
        const glm::vec2 a(P[i].x, P[i].y), b(P[i + 1].x, P[i + 1].y), p(lx, lz);
        const glm::vec2 ab = b - a;
        const float len2 = glm::dot(ab, ab);
        const float t = len2 > 1e-8f ? std::clamp(glm::dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
        const float d = glm::length(p - (a + ab * t));
        if (d < best) {
            best = d;
            y = P[i].z + (P[i + 1].z - P[i].z) * t;
            half_width = P[i].w + (P[i + 1].w - P[i].w) * t;
        }
    }
    dist = best;
    return true;
}

/// A spline at a point: weight of its influence (0..1), and its y there.
inline float spline_at(const TerrainSpline& sp, float lx, float lz, float& y) {
    float d, w;
    if (!spline_nearest(sp, lx, lz, d, y, w)) return 0.0f;
    w = std::max(0.05f, w);
    if (d <= w) return 1.0f;
    const float sh = std::max(0.01f, sp.shoulder);
    if (d >= w + sh) return 0.0f;
    return 1.0f - stamp_detail::smoothstep(w, w + sh, d);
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


/// Apply the stack over `out` (heights, stored units) -- base in, result out.
inline void apply_terrain_stack(const TerrainComponent& tc, std::vector<float>& out) {
    const int   n    = tc.GetResolution() + 1;
    const float cell = tc.CellSize();
    const float half = tc.GetSize() * 0.5f;
    const float hs   = std::max(1e-6f, tc.GetHeightScale());
    auto range = [&](float a, float b, int& i0, int& i1) {
        i0 = std::clamp(static_cast<int>(std::floor((a + half) / cell)), 0, n - 1);
        i1 = std::clamp(static_cast<int>(std::ceil((b + half) / cell)), 0, n - 1);
    };
    for (const auto& s : tc.Stamps()) {
        if (!s.enabled) continue;
        const float reach = stamp_reach(s);
        int x0, x1, z0, z1;
        range(s.x - reach, s.x + reach, x0, x1);
        range(s.z - reach, s.z + reach, z0, z1);
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                float d, w;
                stamp_at(s, x * cell - half, z * cell - half, d, w);
                if (w <= 0.0f) continue;
                float& h = out[static_cast<size_t>(z) * n + x];
                const float m = h * hs;   // metres
                float r = m;
                if (s.shape == TerrainStamp::Flatten)          r = m + (d - m) * w;
                else if (s.blend == TerrainStamp::Max)         r = std::max(m, d);
                else if (s.blend == TerrainStamp::Min)         r = d < 0.0f ? std::min(m, d) : m;
                else                                           r = m + d * w;
                h = r / hs;
            }
    }
    for (const auto& sp : tc.Splines()) {
        if (!sp.enabled || sp.points.empty()) continue;
        float bx0, bz0, bx1, bz1;
        spline_bounds(sp, bx0, bz0, bx1, bz1);
        int x0, x1, z0, z1;
        range(bx0, bx1, x0, x1);
        range(bz0, bz1, z0, z1);
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                float y = 0.0f;
                const float w = spline_at(sp, x * cell - half, z * cell - half, y);
                if (w <= 0.0f) continue;
                float& h = out[static_cast<size_t>(z) * n + x];
                const float m = h * hs;
                const float r = sp.kind == TerrainSpline::Road ? m + (y - m) * w : m + y * w;
                h = r / hs;
            }
    }
}

/// Paint the stack's layers over `out` (the 8-channel splat), base in.
inline void apply_terrain_stack_paint(const TerrainComponent& tc, std::vector<uint8_t>& out) {
    const int   res  = tc.SplatResolution();
    const float size = tc.GetSize(), half = size * 0.5f;
    const float texel = size / static_cast<float>(res);
    auto paint = [&](int layer, float x0f, float z0f, float x1f, float z1f, auto&& weight_at) {
        if (layer < 0 || layer >= kTerrainLayers) return;
        const int x0 = std::clamp(static_cast<int>((x0f + half) / texel) - 1, 0, res - 1);
        const int x1 = std::clamp(static_cast<int>((x1f + half) / texel) + 1, 0, res - 1);
        const int z0 = std::clamp(static_cast<int>((z0f + half) / texel) - 1, 0, res - 1);
        const int z1 = std::clamp(static_cast<int>((z1f + half) / texel) + 1, 0, res - 1);
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                const float w = weight_at((x + 0.5f) * texel - half, (z + 0.5f) * texel - half);
                if (w <= 0.0f) continue;
                uint8_t* px = &out[(static_cast<size_t>(z) * res + x) * kSplatChannels];
                int sum = 0;
                for (int c = 0; c < kSplatChannels; ++c) {
                    const float v = px[c] * (1.0f - w) + (c == layer ? 255.0f * w : 0.0f);
                    px[c] = static_cast<uint8_t>(std::clamp(v + 0.5f, 0.0f, 255.0f));
                    sum += px[c];
                }
                if (sum != 255) px[layer] = static_cast<uint8_t>(std::clamp(px[layer] + 255 - sum, 0, 255));
            }
    };
    for (const auto& s : tc.Stamps()) {
        if (!s.enabled || s.paint_layer < 0) continue;
        const float r = stamp_reach(s);
        paint(s.paint_layer, s.x - r, s.z - r, s.x + r, s.z + r,
              [&](float lx, float lz) { return stamp_paint_at(s, lx, lz); });
    }
    for (const auto& sp : tc.Splines()) {
        if (!sp.enabled || sp.paint_layer < 0 || sp.points.empty()) continue;
        float x0, z0, x1, z1;
        spline_bounds(sp, x0, z0, x1, z1);
        paint(sp.paint_layer, x0, z0, x1, z1, [&](float lx, float lz) {
            float d, y, w;
            if (!spline_nearest(sp, lx, lz, d, y, w)) return 0.0f;
            // Paint the path itself and half its shoulder, so a road reads as one.
            const float wd = std::max(0.05f, w), sh = std::max(0.01f, sp.shoulder) * 0.5f;
            return d <= wd ? 1.0f : 1.0f - stamp_detail::smoothstep(wd, wd + sh, d);
        });
    }
}

inline bool terrain_stack_paints(const TerrainComponent& tc) {
    for (const auto& s : tc.Stamps())  if (s.enabled && s.paint_layer >= 0) return true;
    for (const auto& s : tc.Splines()) if (s.enabled && s.paint_layer >= 0 && !s.points.empty()) return true;
    return false;
}

/// Bring the heights (and splat) up to date with the stamps and splines.
/// Cheap when nothing changed. True when the ground was rewritten.
inline bool rebuild_terrain_stack(TerrainComponent& tc, bool force = false) {
    // Checked through const access first: the mutable accessors stamp the
    // entity as changed, and this runs every frame.
    const TerrainComponent& ct = tc;
    const size_t n = static_cast<size_t>(tc.VertsPerSide()) * tc.VertsPerSide();
    const bool has = tc.HasStack();
    if (!force && tc.StackBuiltVersion() == tc.StackVersion() &&
        (!has || (ct.StackBaseHeights().size() == n && ct.StackLastHeights().size() == n)))
        return false;
    if (!has && ct.StackBaseHeights().empty() && ct.StackBaseSplat().empty()) {
        if (tc.StackBuiltVersion() != tc.StackVersion()) tc.SetStackBuiltVersion(tc.StackVersion());
        return false;
    }
    tc.SetStackBuiltVersion(tc.StackVersion());
    auto& base = tc.StackBaseHeights();
    auto& last = tc.StackLastHeights();

    // ---- Heights ----
    std::vector<float>& H = tc.MutableHeights();
    if (base.size() == n && last.size() == n) {
        for (size_t i = 0; i < n; ++i) base[i] += H[i] - last[i];   // keep edits made since
    } else {
        base = H;   // first time, or the terrain was resized: the ground as it is
    }
    std::vector<float> out = base;
    if (has) apply_terrain_stack(tc, out);
    const int vps = tc.VertsPerSide();
    int x0 = vps, z0 = vps, x1 = -1, z1 = -1;
    for (size_t i = 0; i < n; ++i)
        if (out[i] != H[i]) {
            const int x = static_cast<int>(i % vps), z = static_cast<int>(i / vps);
            x0 = std::min(x0, x); x1 = std::max(x1, x);
            z0 = std::min(z0, z); z1 = std::max(z1, z);
        }
    H = out;
    if (x1 >= 0) tc.MarkDirtyRect(x0, z0, x1, z1);
    if (has) last = out;
    else { base.clear(); base.shrink_to_fit(); last.clear(); last.shrink_to_fit(); }

    // ---- Splat ----
    auto& sb = tc.StackBaseSplat();
    auto& sl = tc.StackLastSplat();
    const bool paints = has && terrain_stack_paints(tc);
    if (paints || !sb.empty()) {
        std::vector<uint8_t>& S = tc.MutableSplat();
        if (sb.size() == S.size() && sl.size() == S.size()) {
            const int res = tc.SplatResolution();
            for (size_t p = 0; p < static_cast<size_t>(res) * res; ++p) {
                int sum = 0;
                uint8_t* b = &sb[p * kSplatChannels];
                for (int c = 0; c < kSplatChannels; ++c) {
                    const size_t i = p * kSplatChannels + c;
                    b[c] = static_cast<uint8_t>(std::clamp(int(b[c]) + int(S[i]) - int(sl[i]), 0, 255));
                    sum += b[c];
                }
                if (sum == 0) b[0] = 255;
            }
        } else {
            sb = S;
        }
        std::vector<uint8_t> so = sb;
        if (paints) apply_terrain_stack_paint(tc, so);
        S = so;
        tc.MarkSplatDirty();
        if (paints) sl = so;
        else { sb.clear(); sb.shrink_to_fit(); sl.clear(); sl.shrink_to_fit(); }
    }
    return true;
}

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

inline std::string stack_sidecar_bytes(const TerrainComponent& tc) {
    std::string b = "GWSSTACK1\n";
    auto put32 = [&](uint32_t v) { b.append(reinterpret_cast<const char*>(&v), 4); };
    const auto& base = tc.StackBaseHeights();
    const auto& sb   = tc.StackBaseSplat();
    put32(static_cast<uint32_t>(base.size()));
    b.append(reinterpret_cast<const char*>(base.data()), base.size() * sizeof(float));
    put32(static_cast<uint32_t>(sb.size()));
    b.append(reinterpret_cast<const char*>(sb.data()), sb.size());
    return b;
}

/// Restore the base from a sidecar; the current heights and splat (as loaded)
/// become "last", so nothing is rebuilt until the stack is changed.
inline bool load_stack_sidecar(TerrainComponent& tc, const std::string& bytes) {
    const std::string magic = "GWSSTACK1\n";
    if (bytes.compare(0, magic.size(), magic) != 0) return false;
    size_t at = magic.size();
    auto get32 = [&](uint32_t& v) {
        if (at + 4 > bytes.size()) return false;
        std::memcpy(&v, bytes.data() + at, 4); at += 4; return true;
    };
    uint32_t nh = 0, ns = 0;
    if (!get32(nh) || at + size_t(nh) * 4 > bytes.size()) return false;
    const size_t n = static_cast<size_t>(tc.VertsPerSide()) * tc.VertsPerSide();
    std::vector<float> base(nh);
    std::memcpy(base.data(), bytes.data() + at, size_t(nh) * 4);
    at += size_t(nh) * 4;
    if (!get32(ns) || at + ns > bytes.size()) return false;
    if (nh != n) return false;   // resized since: the heights alone are the ground
    tc.StackBaseHeights() = std::move(base);
    tc.StackLastHeights() = tc.Heights();
    if (ns > 0 && ns == tc.Splat().size()) {
        tc.StackBaseSplat().assign(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                                   bytes.begin() + static_cast<std::ptrdiff_t>(at + ns));
        tc.StackLastSplat() = tc.Splat();
    }
    tc.SetStackBuiltVersion(tc.StackVersion());
    return true;
}

}  // namespace schizo::scene
