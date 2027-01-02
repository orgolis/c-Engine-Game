// ====================
// terrainbrush_check -- what each sculpting brush does to a heightmap.
//
// The brushes used to live inside the editor's frame loop, where the only test
// was a person dragging the mouse. They are plain functions now
// (scene/terrain_brush.h); this asserts the properties a person relies on:
// a brush stays inside its radius, Flatten and Terrace arrive at their target
// instead of overshooting, erosion moves material without creating or
// destroying it, a ramp is straight, and a heightmap written to a file reads
// back as the same terrain.
//
// Pure CPU. Prints "terrainbrush_check: ALL OK (N checks)" and exits 0.
// ====================

#include "terrain_brush.h"
#include "terrain_hydrology.h"
#include "terrain_stamps.h"
#include "foliage.h"
#include "foliage_regions.h"
#include "biome.h"
#include "world_preset.h"
#include "tree_mesh.h"
#include "water_shape.h"
#include "water_map.h"
#include "water_settle.h"
#include "water_lod.h"
#include "water_fft.h"
#include "dry_volume_component.h"
#include <glm/gtc/matrix_transform.hpp>
#include "scene.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace schizo::scene;

namespace {
int g_pass = 0, g_fail = 0;
void check(bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "OK" : "FAIL", what.c_str());
    if (ok) ++g_pass; else ++g_fail;
}
double total(const TerrainComponent& t) {
    double s = 0.0;
    for (float h : t.Heights()) s += h;
    return s;
}
float max_slope(const TerrainComponent& t) {
    float m = 0.0f;
    const int r = t.GetResolution();
    for (int z = 0; z <= r; ++z)
        for (int x = 0; x < r; ++x) {
            m = std::max(m, std::fabs(t.HeightAt(x + 1, z) - t.HeightAt(x, z)) / t.CellSize());
            m = std::max(m, std::fabs(t.HeightAt(z, x + 1) - t.HeightAt(z, x)) / t.CellSize());
        }
    return m;
}
// How plants were placed before that was done in parts and on all cores: one square after the
// other over the whole terrain, every question asked. What comes out has to be the same.
float plain_density_at(const TerrainComponent& tc, const FoliageLayer& l, float lx, float lz) {
    const float size = tc.GetSize(), half = size * 0.5f;
    const float u = (lx + half) / size, v = (lz + half) / size;
    if (u < 0.0f || v < 0.0f || u > 1.0f || v > 1.0f) return 0.0f;
    float d = l.mask_at(u, v);
    if (d <= 0.0f) return 0.0f;
    // A hole in the terrain has no ground to grow on.
    const int cx = std::clamp(static_cast<int>(u * tc.GetResolution()), 0, tc.GetResolution() - 1);
    const int cz = std::clamp(static_cast<int>(v * tc.GetResolution()), 0, tc.GetResolution() - 1);
    if (tc.HasHole(cx, cz)) return 0.0f;
    if (l.rule.enabled) {
        const float h = tc.SampleHeightLocal(lx, lz);
        const float slope = terrain_slope_degrees(tc, lx, lz);
        d *= std::min(1.0f, terrain_rule_fit(l.rule, h, slope, lx, lz, l.seed * 7919u + 3u) / std::max(1e-3f, l.rule.weight));
    }
    if (l.on_texture_layer >= 0 && l.on_texture_layer < kTerrainLayers) {
        const int   res = tc.SplatResolution();
        const int   sx = std::clamp(static_cast<int>(u * res), 0, res - 1), sz = std::clamp(static_cast<int>(v * res), 0, res - 1);
        const float w = tc.Splat()[(static_cast<size_t>(sz) * res + sx) * kSplatChannels + l.on_texture_layer] / 255.0f;
        // Full where the layer is at least min weight, fading to none below half of it.
        const float lo = l.min_texture_weight * 0.5f;
        d *= std::clamp((w - lo) / std::max(1e-3f, l.min_texture_weight - lo), 0.0f, 1.0f);
    }
    return d;
}
FoliageScatter plain_scatter(const TerrainComponent& tc, const FoliageLayer& l, size_t max_instances = SIZE_MAX) {
    using foliage_detail::rnd;
    FoliageScatter out;
    const float size = tc.GetSize(), half = size * 0.5f;
    if (l.density <= 0.0f || size <= 0.0f) return out;
    // One candidate per grid square of this area holds the asked density. Clumping
    // moves growth from the gaps into the groves, which then hold up to 1 + |clump|
    // times the density: the candidates are that much denser, each kept less often.
    const float clump = std::clamp(l.clump, -1.0f, 1.0f), ca = std::fabs(clump);
    const float spacing = std::sqrt(100.0f / (l.density * (1.0f + ca)));
    const int   steps = std::max(1, static_cast<int>(std::ceil(size / spacing)));
    const int   cells_per_side = std::max(1, static_cast<int>(std::ceil(size / kFoliageCell)));
    out.cells.resize(static_cast<size_t>(cells_per_side) * cells_per_side);
    for (FoliageCell& c : out.cells) {
        c.min = glm::vec3(1e30f);
        c.max = glm::vec3(-1e30f);
    }
    const float top = l.size * std::max(l.min_scale, l.max_scale);
    out.top = top;
    out.reach = top * 0.5f;
    for (int gz = 0; gz < steps && out.count < max_instances; ++gz)
        for (int gx = 0; gx < steps && out.count < max_instances; ++gx) {
            const uint32_t ux = static_cast<uint32_t>(gx), uz = static_cast<uint32_t>(gz);
            const float    lx = -half + (gx + rnd(ux, uz, l.seed, 1)) * spacing;
            const float    lz = -half + (gz + rnd(ux, uz, l.seed, 2)) * spacing;
            if (lx > half || lz > half) continue;
            float keep = plain_density_at(tc, l, lx, lz);
            float grove = 0.5f;
            if (ca > 0.0f && keep > 0.0f) {
                grove = foliage_grove_at(l, lx, lz);
                if (clump < 0.0f) grove = 1.0f - grove;
                // Averages 1 over the ground (the grove pattern covers about half of it).
                keep *= (1.0f - ca + 2.0f * ca * grove) / (1.0f + ca);
            }
            if (keep <= 0.0f || rnd(ux, uz, l.seed, 3) >= keep) continue;
            FoliageInstance in;
            in.yaw = rnd(ux, uz, l.seed, 4) * 6.2831853f;
            float st = rnd(ux, uz, l.seed, 5);
            if (ca > 0.0f && l.clump_scale > 0.0f)   // old in the middle of a grove, young at its edge
                st = st + (std::clamp(grove * 1.15f - 0.075f, 0.0f, 1.0f) - st) * std::clamp(l.clump_scale, 0.0f, 1.0f) * 0.8f;
            in.scale = l.min_scale + (l.max_scale - l.min_scale) * st;
            if (l.width_jitter > 0.0f)
                in.width = std::max(0.2f, l.width * (1.0f + (rnd(ux, uz, l.seed, 6) * 2.0f - 1.0f) * std::min(l.width_jitter, 0.9f)));
            else
                in.width = std::max(0.2f, l.width);
            in.up = glm::vec3(0.0f, 1.0f, 0.0f);
            if (l.align_to_slope) {
                const float e = tc.CellSize();
                const float dx = tc.SampleHeightLocal(lx + e, lz) - tc.SampleHeightLocal(lx - e, lz);
                const float dz = tc.SampleHeightLocal(lx, lz + e) - tc.SampleHeightLocal(lx, lz - e);
                in.up = glm::normalize(glm::vec3(-dx, 2.0f * e, -dz));
            }
            if (l.lean > 0.0f) {
                // Most stand near upright; a few lean far (the square of a uniform draw).
                const float a = rnd(ux, uz, l.seed, 7), az = rnd(ux, uz, l.seed, 8) * 6.2831853f;
                const float tilt = std::min(l.lean, 60.0f) * 0.017453293f * a * a;
                in.up = glm::normalize(in.up * std::cos(tilt) + glm::vec3(std::cos(az), 0.0f, std::sin(az)) * std::sin(tilt));
            }
            in.pos = glm::vec3(lx, tc.SampleHeightLocal(lx, lz) - l.sink * l.size * in.scale, lz);
            in.local = foliage_matrix(in, l.size);
            const int cx = std::clamp(static_cast<int>((lx + half) / kFoliageCell), 0, cells_per_side - 1);
            const int cz = std::clamp(static_cast<int>((lz + half) / kFoliageCell), 0, cells_per_side - 1);
            FoliageCell& c = out.cells[static_cast<size_t>(cz) * cells_per_side + cx];
            const float  r = top * 0.5f;
            c.min = glm::min(c.min, in.pos - glm::vec3(r, 0.0f, r));
            c.max = glm::max(c.max, in.pos + glm::vec3(r, top, r));
            c.items.push_back(in);
            ++out.count;
        }
    out.arrange(cells_per_side);
    return out;
}
bool same_plants(const FoliageScatter& a, const FoliageScatter& b) {
    if (a.count != b.count || a.cells.size() != b.cells.size() || a.nodes.size() != b.nodes.size() || a.full != b.full) return false;
    for (size_t c = 0; c < a.cells.size(); ++c) {
        const FoliageCell &x = a.cells[c], &y = b.cells[c];
        if (x.items.size() != y.items.size() || x.min != y.min || x.max != y.max) return false;
        for (size_t i = 0; i < x.items.size(); ++i)
            if (x.items[i].local != y.items[i].local || x.items[i].pos != y.items[i].pos) return false;
    }
    return true;
}
void on_threads(std::size_t n, const std::function<void(std::size_t)>& one) {
    std::atomic<std::size_t> next{0};
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < std::max(2u, std::thread::hardware_concurrency()); ++t)
        threads.emplace_back([&] { for (std::size_t i; (i = next++) < n;) one(i); });
    for (std::thread& t : threads) t.join();
}

// ---- Stamps and roads: only a part of the ground is worked on, and it is as if it had been all ----

// The file with the ground beneath, as releases before this one wrote it.
std::string stack_file(const TerrainComponent& t) {
    const auto& ground = t.StackBaseHeights();
    const auto& paint  = t.StackBaseSplat();
    std::string b = stack_file_head(t);
    const uint32_t count = static_cast<uint32_t>(paint.size());
    b.append(reinterpret_cast<const char*>(ground.data()), ground.size() * sizeof(float));
    b.append(reinterpret_cast<const char*>(&count), 4);
    b.append(reinterpret_cast<const char*>(paint.data()), paint.size());
    return b;
}

// The plain way to do it: the whole of every map each time, one shape after the other, with a copy
// of the result to tell afterwards what was done by hand.
struct Plain {
    std::vector<float>   ground, last;
    std::vector<uint8_t> paint, last_paint;

    static int whole(double v, int side) { return v != v ? 0 : static_cast<int>(std::clamp(v, 0.0, side - 1.0)); }

    static void shapes_on(const TerrainComponent& t, std::vector<float>& out) {
        const int   n = t.VertsPerSide();
        const float cell = t.CellSize(), half = t.GetSize() * 0.5f, hs = std::max(1e-6f, t.GetHeightScale());
        const auto in_box = [&](float ax, float az, float bx, float bz, auto&& at) {
            const int x0 = whole(std::floor((ax + half) / cell), n), x1 = whole(std::ceil((bx + half) / cell), n);
            const int z0 = whole(std::floor((az + half) / cell), n), z1 = whole(std::ceil((bz + half) / cell), n);
            for (int z = z0; z <= z1; ++z) for (int x = x0; x <= x1; ++x) at(x * cell - half, z * cell - half, out[static_cast<size_t>(z) * n + x]);
        };
        for (const auto& s : t.Stamps()) {
            if (!s.enabled) continue;
            const float r = stamp_reach(s);
            in_box(s.x - r, s.z - r, s.x + r, s.z + r, [&](float lx, float lz, float& h) {
                float d, w;
                stamp_at(s, lx, lz, d, w);
                if (w <= 0.0f) return;
                const float m = h * hs;
                h = (s.shape == TerrainStamp::Flatten ? m + (d - m) * w : s.blend == TerrainStamp::Max ? std::max(m, d)
                     : s.blend == TerrainStamp::Min ? (d < 0.0f ? std::min(m, d) : m) : m + d * w) / hs;
            });
        }
        for (const auto& s : t.Splines()) {
            if (!s.enabled || s.points.empty()) continue;
            float x0, z0, x1, z1;
            spline_bounds(s, x0, z0, x1, z1);
            in_box(x0, z0, x1, z1, [&](float lx, float lz, float& h) {
                float y = 0.0f;
                const float w = spline_at(s, lx, lz, y);
                if (w <= 0.0f) return;
                const float m = h * hs;
                h = (s.kind == TerrainSpline::Road ? m + (y - m) * w : m + y * w) / hs;
            });
        }
    }
    static void shapes_on(const TerrainComponent& t, std::vector<uint8_t>& out) {
        const int   n = t.SplatResolution();
        const float half = t.GetSize() * 0.5f, dot = t.GetSize() / static_cast<float>(n);
        const auto in_box = [&](int layer, float ax, float az, float bx, float bz, auto&& weight) {
            if (layer < 0) return;
            const int x0 = whole((ax + half) / dot - 1.0, n), x1 = whole((bx + half) / dot + 1.0, n), z0 = whole((az + half) / dot - 1.0, n), z1 = whole((bz + half) / dot + 1.0, n);
            for (int z = z0; z <= z1; ++z)
                for (int x = x0; x <= x1; ++x) {
                    const float w = weight((x + 0.5f) * dot - half, (z + 0.5f) * dot - half);
                    if (w <= 0.0f) continue;
                    uint8_t* px = &out[(static_cast<size_t>(z) * n + x) * kSplatChannels];
                    int sum = 0;
                    for (int c = 0; c < kSplatChannels; ++c) {
                        px[c] = static_cast<uint8_t>(std::clamp(px[c] * (1.0f - w) + (c == layer ? 255.0f * w : 0.0f) + 0.5f, 0.0f, 255.0f));
                        sum += px[c];
                    }
                    if (sum != 255) px[layer] = static_cast<uint8_t>(std::clamp(px[layer] + 255 - sum, 0, 255));
                }
        };
        for (const auto& s : t.Stamps()) {
            const float r = stamp_reach(s);
            if (s.enabled) in_box(s.paint_layer, s.x - r, s.z - r, s.x + r, s.z + r, [&](float lx, float lz) { return stamp_paint_at(s, lx, lz); });
        }
        for (const auto& s : t.Splines()) {
            float x0, z0, x1, z1;
            spline_bounds(s, x0, z0, x1, z1);
            if (s.enabled && !s.points.empty()) in_box(s.paint_layer, x0, z0, x1, z1, [&](float lx, float lz) { return spline_paint_at(s, lx, lz); });
        }
    }

    // `heights` and `dots` as they are before.
    void rebuild(const TerrainComponent& t, std::vector<float>& heights, std::vector<uint8_t>& dots) {
        const TerrainShapes living = t.Shapes().living();
        const bool paints = std::any_of(living.stamps.begin(), living.stamps.end(), [](const auto& s) { return s.paint_layer >= 0; }) ||
                            std::any_of(living.splines.begin(), living.splines.end(), [](const auto& s) { return s.paint_layer >= 0; });
        if (ground.size() == heights.size()) for (size_t i = 0; i < heights.size(); ++i) ground[i] += heights[i] - last[i];
        else                                 ground = heights;
        heights = ground;
        shapes_on(t, heights);
        last = heights;
        if (living.none()) ground.clear();
        if (!paints && paint.empty()) return;
        if (paint.size() == dots.size()) {
            for (size_t p = 0; p < dots.size(); p += kSplatChannels) {
                int sum = 0;
                for (size_t i = p; i < p + kSplatChannels; ++i) sum += paint[i] = static_cast<uint8_t>(std::clamp(int(paint[i]) + int(dots[i]) - int(last_paint[i]), 0, 255));
                if (sum == 0) paint[p] = 255;
            }
        } else {
            paint = dots;
        }
        dots = paint;
        shapes_on(t, dots);
        last_paint = dots;
        if (!paints) paint.clear();
    }
};

// Where two maps differ.
template <class T>
CellRect difference(const std::vector<T>& a, const std::vector<T>& b, int side, int values) {
    CellRect r;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) {
            const int cell = static_cast<int>(i / static_cast<size_t>(values));
            r.add(cell % side, cell / side, cell % side, cell / side);
        }
    return r;
}

void stamps_like_everywhere() {
    std::mt19937 dice(26);
    const auto whole = [&](int a, int b) { return a + static_cast<int>(dice() % static_cast<unsigned>(b - a + 1)); };
    const auto real  = [&](float a, float b) { return a + (b - a) * static_cast<float>(dice() % 100003u) / 100003.0f; };
    int rebuilt = 0, worked = 0, nothing = 0, loaded = 0, partial = 0;
    bool heights = true, paint = true, rects = true, beneath = true, idle = true;
    for (const auto& [cells, dots] : {std::pair{40, 30}, {63, 64}, {64, 129}, {150, 100}, {200, 210}}) {
        const float size = real(20.0f, 900.0f);
        auto t = std::make_unique<TerrainComponent>(cells, size);
        t->ResizeSplat(dots);
        generate_terrain_noise(*t, size * 0.1f, size * 0.2f, 3);
        Plain plain;
        const auto place = [&] { return whole(0, 40) == 0 ? real(-1e7f, 1e7f) : real(-0.7f, 0.7f) * t->GetSize(); };
        const auto stamp = [&] {
            TerrainStamp s;
            s.shape = whole(0, TerrainStamp::kShapeCount - 1);
            s.blend = whole(0, TerrainStamp::kBlendCount - 1);
            s.x = place(); s.z = place();
            s.radius = whole(0, 30) == 0 ? 1e12f : real(0.0f, 0.25f) * t->GetSize();
            s.height = real(-0.1f, 0.2f) * t->GetSize();
            s.falloff = real(0.0f, 1.0f); s.rotation = real(-360.0f, 360.0f); s.stretch = real(0.2f, 3.0f); s.roughness = real(0.0f, 1.0f);
            s.seed = dice();
            s.enabled = whole(0, 5) != 0;
            s.paint_layer = whole(-4, kTerrainLayers - 1);
            return s;
        };
        const auto point = [&] { return glm::vec4(place(), place(), real(-0.1f, 0.1f) * t->GetSize(), whole(0, 20) == 0 ? 0.0f : real(0.05f, 0.04f * t->GetSize())); };
        const auto road = [&] {
            TerrainSpline s;
            s.kind = whole(0, 1);
            s.shoulder = whole(0, 15) == 0 ? 0.0f : real(0.01f, 0.06f) * t->GetSize();
            s.paint_layer = whole(-4, kTerrainLayers - 1);
            s.enabled = whole(0, 5) != 0;
            for (int n = whole(0, 12); n > 0; --n) s.points.push_back(point());
            return s;
        };
        const auto change = [&] {
            auto& stamps = t->MutableStamps();
            auto& roads  = t->MutableSplines();
            const int what = whole(0, 15);
            const auto some = [&](const auto& v) { return static_cast<size_t>(whole(0, static_cast<int>(v.size()) - 1)); };
            if (what <= 1 || (stamps.empty() && what < 8))                    stamps.insert(stamps.begin() + whole(0, static_cast<int>(stamps.size())), stamp());
            else if (what == 2)                                               stamps.erase(stamps.begin() + static_cast<std::ptrdiff_t>(some(stamps)));
            else if (what == 3)                                               std::swap(stamps[some(stamps)], stamps[some(stamps)]);
            else if (what == 4)                                               { auto& s = stamps[some(stamps)]; s.enabled = !s.enabled; }
            else if (what == 5)                                               { auto& s = stamps[some(stamps)]; s.height += 1.0f; s.paint_layer = whole(-1, 7); }
            else if (what < 8)                                                { auto& s = stamps[some(stamps)]; s.x += real(-0.1f, 0.1f) * t->GetSize(); s.z += real(-0.1f, 0.1f) * t->GetSize(); }
            else if (what == 8 || roads.empty())                              roads.insert(roads.begin() + whole(0, static_cast<int>(roads.size())), road());
            else if (what == 9)                                               roads.erase(roads.begin() + static_cast<std::ptrdiff_t>(some(roads)));
            else {
                TerrainSpline& s = roads[some(roads)];
                if (what == 10)                          { s.shoulder *= 1.1f; s.kind = whole(0, 1); }
                else if (what == 11 || s.points.empty()) s.points.insert(s.points.begin() + whole(0, static_cast<int>(s.points.size())), point());
                else if (what == 12)                     s.points.erase(s.points.begin() + static_cast<std::ptrdiff_t>(some(s.points)));
                else                                     s.points[some(s.points)] = point();
            }
            if (stamps.size() > 6) stamps.erase(stamps.begin(), stamps.begin() + 3);
            if (roads.size() > 5)  roads.erase(roads.begin(), roads.begin() + 3);
        };
        TerrainShapes was;
        int x0, z0, x1, z1;
        for (int step = 0; step < 260; ++step) {
            // By hand, and with the ground: none of it, or some.
            for (int n = whole(-2, 2); n > 0; --n) {
                TerrainStroke s;
                s.brush = static_cast<TerrainBrush>(whole(0, kTerrainBrushCount - 1));
                s.x = real(-0.5f, 0.5f) * t->GetSize(); s.z = real(-0.5f, 0.5f) * t->GetSize();
                s.start_x = s.x + real(-0.1f, 0.1f) * t->GetSize(); s.start_z = s.z;
                s.radius = real(0.0f, 0.12f) * t->GetSize(); s.strength = 3.0f;
                apply_terrain_brush(*t, s);
                if (whole(0, 1)) t->SetHeightAt(whole(0, t->GetResolution()), whole(0, t->GetResolution()), real(-9.0f, 9.0f));
                t->PaintSplatLocal(s.x, s.z, real(0.0f, 0.1f) * t->GetSize(), whole(0, 7), real(0.0f, 1.0f), 0.5f);
            }
            bool other = false;
            const int rare = whole(0, 60);
            if (rare == 0) { t->SetHeightScale(real(0.3f, 3.0f)); other = true; }
            if (rare == 1) { t->Resize(t->GetResolution(), real(20.0f, 900.0f)); plain.ground.clear(); other = true; }
            if (rare == 2) { t->ResizeSplat(t->SplatResolution() == dots ? dots + 7 : dots); plain.paint.clear(); }
            if (rare == 3) { t->MutableStamps().clear(); t->MutableSplines().clear(); }
            if (rare > 3 && rare < 10 && !t->StackBaseHeights().empty()) {      // saved and opened again
                auto again = std::make_unique<TerrainComponent>(t->GetResolution(), t->GetSize());
                again->SetHeightScale(t->GetHeightScale());
                again->MutableHeights() = t->Heights(); again->MutableHoles() = t->Holes();
                again->ResizeSplat(t->SplatResolution()); again->MutableSplat() = t->Splat();
                again->MutableStamps() = t->Stamps(); again->MutableSplines() = t->Splines();
                std::istringstream file(stack_file(*t));
                const bool still = read_stack_file(*again, file) && !rebuild_terrain_stack(*again) && again->Heights() == t->Heights();
                idle = idle && still;
                t = std::move(again);
                ++loaded;
            }
            if (whole(0, 9)) change();
            if (whole(0, 4) == 0) change();
            const TerrainShapes living = t->Shapes().living();
            std::vector<float>   h = t->Heights();
            std::vector<uint8_t> s = t->Splat();
            const std::vector<float>   h_before = h;
            const std::vector<uint8_t> s_before = s;
            t->ConsumeDirtyRect(x0, z0, x1, z1);
            t->ConsumeSplatRect(x0, z0, x1, z1);
            const bool did = rebuild_terrain_stack(*t, step % 2 ? Each(on_threads) : Each{});
            const std::string here = std::to_string(cells) + " cells, step " + std::to_string(step);
            const auto note = [&](bool ok, bool& all, const char* what) { all = all && ok; if (!ok) std::printf("       %s: %s\n", here.c_str(), what); };
            if (!did) {      // then there was no reason to
                note((living.none() || living == was) && (living.none() || !other) && t->Heights() == h && t->Splat() == s && plain.paint.size() == t->StackBaseSplat().size(), idle, "not done");
                was = living;
                ++nothing;
                continue;
            }
            was = living;
            plain.rebuild(*t, h, s);
            ++rebuilt;
            note(h == t->Heights(), heights, "heights");
            note(s == t->Splat(), paint, "paint");
            note(plain.ground == t->StackBaseHeights() && plain.paint == t->StackBaseSplat(), beneath, "beneath");
            const auto told = [&](const CellRect& want, bool some) { return want.none() ? !some : some && x0 == want.x0 && z0 == want.z0 && x1 == want.x1 && z1 == want.z1; };
            const CellRect ground = difference(h_before, h, t->VertsPerSide(), 1);
            bool right = told(ground, t->ConsumeDirtyRect(x0, z0, x1, z1));
            right = told(difference(s_before, s, t->SplatResolution(), kSplatChannels), t->ConsumeSplatRect(x0, z0, x1, z1)) && right;
            note(right, rects, "rectangle");
            worked += ground.none() ? 0 : 1;
            partial += !ground.none() && (ground.x1 - ground.x0 < cells / 2) ? 1 : 0;
        }
    }
    check(heights && worked > 500, "stamps and roads: the ground is as if all of it had been worked on (" + std::to_string(rebuilt) + " times)");
    check(paint && beneath, "so is the paint, and what lies beneath");
    check(rects && partial > 100, "and what is said to have changed is what has, no more");
    check(idle && nothing > 20 && loaded > 40, "nothing is done when nothing is different, also after loading");
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== terrainbrush_check: sculpting brushes ===\n");
    {
        TerrainComponent t(64, 64.0f);   // 1 unit cells, centre at (0, 0) = vertex (32, 32)
        int x0, z0, x1, z1;
        t.ConsumeDirtyRect(x0, z0, x1, z1);
        TerrainStroke s;
        s.brush = TerrainBrush::Raise;
        s.radius = 5.0f;
        s.strength = 1.0f;
        const bool changed = apply_terrain_brush(t, s);
        check(changed && t.HeightAt(32, 32) > 0.1f && t.HeightAt(32, 32) > t.HeightAt(35, 32) && t.HeightAt(35, 32) > 0.0f,
              "Raise lifts most at the centre and less toward the edge");
        check(t.HeightAt(38, 32) == 0.0f && t.HeightAt(32, 26) == 0.0f, "nothing outside the radius moves");
        const bool rect = t.ConsumeDirtyRect(x0, z0, x1, z1);
        check(rect && x0 <= 27 && x1 >= 37 && x0 > 10 && x1 < 54, "the brush reports the cells it touched, not the whole terrain");
        const float top = t.HeightAt(32, 32);
        s.brush = TerrainBrush::Lower;
        apply_terrain_brush(t, s);
        check(std::fabs(t.HeightAt(32, 32)) < 1e-5f && top > 0.0f, "Lower undoes Raise exactly");
    }
    {
        TerrainComponent t(64, 64.0f);
        for (int z = 0; z <= 64; ++z)
            for (int x = 0; x <= 64; ++x) t.SetHeightAt(x, z, static_cast<float>((x * 7 + z * 13) % 5));
        TerrainStroke s;
        s.brush = TerrainBrush::Flatten;
        s.radius = 8.0f;
        s.strength = 5.0f;
        s.falloff = 0.0f;
        s.target = 2.5f;
        for (int i = 0; i < 400; ++i) apply_terrain_brush(t, s);
        bool flat = true, overshoot = false;
        for (int z = 29; z <= 35; ++z)
            for (int x = 29; x <= 35; ++x) {
                flat = flat && std::fabs(t.HeightAt(x, z) - 2.5f) < 0.02f;
            }
        s.dt = 10.0f;   // a frame that took ten seconds must not throw the surface past the target
        t.SetHeightAt(32, 32, 0.0f);
        apply_terrain_brush(t, s);
        overshoot = t.HeightAt(32, 32) > 2.5f + 1e-4f;
        check(flat, "Flatten arrives at the target height");
        check(!overshoot, "and never goes past it, however long the frame was");
    }
    {
        TerrainComponent t(64, 64.0f);
        for (int z = 0; z <= 64; ++z)
            for (int x = 0; x <= 64; ++x) t.SetHeightAt(x, z, x * 0.37f);
        TerrainStroke s;
        s.brush = TerrainBrush::Terrace;
        s.radius = 10.0f;
        s.strength = 5.0f;
        s.falloff = 0.0f;
        s.step = 2.0f;
        for (int i = 0; i < 600; ++i) apply_terrain_brush(t, s);
        bool stepped = true;
        for (int x = 27; x <= 37; ++x) {
            const float h = t.HeightAt(x, 32);
            stepped = stepped && std::fabs(h - std::round(h / 2.0f) * 2.0f) < 0.05f;
        }
        check(stepped, "Terrace pulls a slope onto steps of the chosen height");
    }
    {
        TerrainComponent t(64, 64.0f);
        TerrainStroke s;
        s.brush = TerrainBrush::Noise;
        s.radius = 12.0f;
        s.strength = 1.0f;
        s.noise_scale = 3.0f;
        apply_terrain_brush(t, s);
        float lo = 0.0f, hi = 0.0f;
        for (float h : t.Heights()) { lo = std::min(lo, h); hi = std::max(hi, h); }
        TerrainComponent u(64, 64.0f);
        apply_terrain_brush(u, s);
        check(lo < -0.01f && hi > 0.01f, "Noise pushes some of the surface up and some down");
        check(t.Heights() == u.Heights(), "the same seed gives the same bumps");
    }
    {
        // A ramp from a low start to a plateau.
        TerrainComponent t(64, 64.0f);
        for (int z = 0; z <= 64; ++z)
            for (int x = 40; x <= 64; ++x) t.SetHeightAt(x, z, 10.0f);
        TerrainStroke s;
        s.brush = TerrainBrush::Ramp;
        s.radius = 3.0f;
        s.strength = 5.0f;
        s.falloff = 0.0f;
        s.start_x = -20.0f; s.start_z = 0.0f;   // vertex (12, 32), height 0
        s.target = 0.0f;
        s.x = 12.0f; s.z = 0.0f;                // vertex (44, 32), height 10
        for (int i = 0; i < 600; ++i) apply_terrain_brush(t, s);
        bool straight = true;
        for (int x = 13; x <= 43; ++x) {
            const float want = 10.0f * static_cast<float>(x - 12) / 32.0f;
            straight = straight && std::fabs(t.HeightAt(x, 32) - want) < 0.15f;
        }
        check(straight, "Ramp makes a straight slope between the start of the stroke and the brush");
        check(t.HeightAt(28, 40) == 0.0f, "and leaves what is beside the ramp alone");
    }
    {
        // A cliff relaxes to the talus slope, and no material is made or lost.
        TerrainComponent t(64, 64.0f);
        for (int z = 0; z <= 64; ++z)
            for (int x = 32; x <= 64; ++x) t.SetHeightAt(x, z, 12.0f);
        const double before = total(t);
        const float  steep = max_slope(t);
        erode_terrain(t, 400, 0.8f);
        const double after = total(t);
        check(steep > 10.0f && max_slope(t) < 0.9f, "erosion wears a cliff down to the slope that holds");
        check(std::fabs(after - before) < 1e-2 * std::fabs(before), "and moves material without creating or destroying it");

        TerrainComponent b(64, 64.0f);
        for (int z = 0; z <= 64; ++z)
            for (int x = 32; x <= 64; ++x) b.SetHeightAt(x, z, 12.0f);
        TerrainStroke s;
        s.brush = TerrainBrush::Erode;
        s.radius = 6.0f;
        s.strength = 2.0f;
        const double bb = total(b);
        for (int i = 0; i < 200; ++i) apply_terrain_brush(b, s);
        check(std::fabs(b.HeightAt(32, 32) - b.HeightAt(31, 32)) < 6.0f && b.HeightAt(31, 60) == 0.0f,
              "the Erode brush softens the cliff under it and not elsewhere");
        check(std::fabs(total(b) - bb) < 1e-2 * std::fabs(bb), "the Erode brush conserves material too");
    }
    {
        TerrainComponent t(32, 32.0f);
        TerrainStroke s;
        s.brush = TerrainBrush::DigHole;
        s.radius = 2.0f;
        const bool dug = apply_terrain_brush(t, s);
        const bool hole = t.HasHole(16, 16);
        s.brush = TerrainBrush::FillHole;
        apply_terrain_brush(t, s);
        check(dug && hole && !t.HasHole(16, 16) && !t.AnyHoles(), "Dig Hole carves cells and Fill Hole puts them back");
    }
    {
        TerrainComponent t(128, 256.0f);
        generate_terrain_noise(t, 40.0f, 60.0f, 7u);
        float lo = 1e9f, hi = -1e9f;
        for (float h : t.Heights()) { lo = std::min(lo, h); hi = std::max(hi, h); }
        check(lo >= 0.0f && hi <= 40.0f && hi - lo > 10.0f, "generated hills stay inside the asked height and use a good part of it");

        // To a file and back, at the same and at another resolution.
        for (const char* path : {"terrainbrush_check.pgm", "terrainbrush_check.r16"}) {
            float flo = 0.0f, fhi = 0.0f;
            const bool wrote = save_terrain_heightmap(t, path, &flo, &fhi);
            TerrainComponent back(128, 256.0f);
            std::string why;
            const bool read = load_terrain_heightmap(back, path, flo, fhi, &why);
            float worst = 0.0f;
            for (size_t i = 0; i < t.Heights().size(); ++i) worst = std::max(worst, std::fabs(t.Heights()[i] - back.Heights()[i]));
            check(wrote && read && worst < (fhi - flo) / 30000.0f, std::string("a heightmap survives ") + path + " to within one 16-bit step");
            TerrainComponent half(64, 256.0f);
            const bool read2 = load_terrain_heightmap(half, path, flo, fhi);
            check(read2 && std::fabs(half.HeightAt(32, 32) - t.HeightAt(64, 64)) < 0.01f, "and is resampled into a terrain of another resolution");
            std::remove(path);
        }
        TerrainComponent bad(16, 16.0f);
        std::string why;
        check(!load_terrain_heightmap(bad, "no_such_file.r16", 0.0f, 1.0f, &why) && !why.empty(), "a file that is not there is refused with a reason");
    }
    {
        // Layers by rule: a mountain with grass low, rock on the steep flank, snow on top.
        TerrainComponent t(128, 256.0f);
        for (int z = 0; z <= 128; ++z)
            for (int x = 0; x <= 128; ++x) {
                const float d = std::sqrt(static_cast<float>((x - 64) * (x - 64) + (z - 64) * (z - 64))) * 2.0f;   // world units from the peak
                t.SetHeightAt(x, z, d < 20.0f ? 80.0f : std::max(0.0f, 80.0f - (d - 20.0f) * 2.0f));           // plateau, 63 degree flank, plain
            }
        TerrainLayerRule rock;
        rock.enabled = true;
        rock.min_slope = 35.0f;
        TerrainLayerRule snow;
        snow.enabled = true;
        snow.min_height = 70.0f;
        snow.max_slope = 30.0f;
        snow.slope_blend = 2.0f;
        t.SetLayerRule(1, rock);
        t.SetLayerRule(2, snow);
        const uint64_t v0 = t.SplatVersion();
        apply_terrain_layer_rules(t);
        const int res = t.SplatResolution();
        auto px = [&](float lx, float lz) {
            const int x = static_cast<int>((lx + 128.0f) / 256.0f * res), z = static_cast<int>((lz + 128.0f) / 256.0f * res);
            return &t.Splat()[(static_cast<size_t>(z) * res + x) * kSplatChannels];
        };
        const uint8_t* plain = px(110.0f, 0.0f);
        const uint8_t* flank = px(40.0f, 0.0f);
        const uint8_t* peak = px(2.0f, 2.0f);
        check(plain[0] == 255 && plain[1] == 0 && plain[2] == 0, "flat low ground is left to the base layer");
        check(flank[1] > 200 && flank[2] < 30, "the steep flank is claimed by the slope rule");
        check(peak[2] > 200 && peak[1] < 30, "the flat top is claimed by the height rule");
        bool whole = true;
        for (size_t i = 0; i < t.Splat().size(); i += kSplatChannels) {
            int sum = 0;
            for (int c = 0; c < kSplatChannels; ++c) sum += t.Splat()[i + c];
            whole = whole && sum == 255;
        }
        check(whole, "every texel's weights add up to exactly one whole");
        check(t.SplatVersion() != v0, "applying rules tells the renderer the splatmap changed");

        rock.noise = 1.0f;
        rock.noise_scale = 6.0f;
        t.SetLayerRule(1, rock);
        apply_terrain_layer_rules(t);
        int lo = 255, hi = 0;
        for (float a = 0.0f; a < 6.2f; a += 0.05f) {
            const uint8_t* p = px(std::cos(a) * 40.0f, std::sin(a) * 40.0f);
            lo = std::min<int>(lo, p[1]);
            hi = std::max<int>(hi, p[1]);
        }
        check(hi - lo > 80, "noise breaks a rule's layer into patches instead of a solid band");
        check(std::fabs(terrain_slope_degrees(t, 40.0f, 0.0f) - 63.4f) < 3.0f && terrain_slope_degrees(t, 110.0f, 0.0f) < 1.0f,
              "the slope the rules see is the slope of the ground");
    }
    {
        // A valley tilted toward +x with a basin halfway down: water from the
        // top runs down, fills the basin to its rim, spills, and leaves at the edge.
        TerrainComponent t(128, 128.0f);   // 1 unit cells, local -64..64
        for (int z = 0; z <= 128; ++z)
            for (int x = 0; x <= 128; ++x) {
                const float lx = x - 64.0f, lz = z - 64.0f;
                float h = 40.0f - lx * 0.25f + std::fabs(lz) * 0.5f;   // downhill toward +x, a V across z
                const float bd = std::sqrt((lx - 0.0f) * (lx - 0.0f) + lz * lz);
                if (bd < 10.0f) h -= (10.0f - bd) * 0.8f;              // a bowl at the middle, 8 deep
                t.SetHeightAt(x, z, h);
            }
        const WaterRun run = trace_water(t, -60.0f, 0.0f);
        bool downhill = true;
        for (size_t i = 1; i < run.river.size(); ++i) {
            const bool after_lake = std::find(run.breaks.begin(), run.breaks.end(), i) != run.breaks.end();
            if (!after_lake && run.river[i].bed > run.river[i - 1].bed + 1e-4f) downhill = false;
        }
        check(downhill && run.river.size() > 20, "water runs downhill, never up, between lakes");
        check(run.lakes.size() == 1 && std::fabs(run.lakes[0].deepest_x) < 2.0f && std::fabs(run.lakes[0].deepest_z) < 2.0f,
              "it fills the basin it reaches into a lake, deepest at the bowl's centre");
        const float rim = 40.0f - 10.0f * 0.25f;   // the ground just past the bowl on the downhill side
        check(!run.lakes.empty() && run.lakes[0].level > rim - 1.5f && run.lakes[0].level < rim + 1.0f,
              "the lake rises to the lowest point of its rim, no higher");
        check(run.reached_edge && !run.reached_sea && run.river.back().x > 60.0f, "then it spills over and runs on to the edge of the land");
        {
            // The lake's shape: water over every vertex it filled, and not
            // over the land far from the bowl inside its rect's corners.
            bool shape_ok = !run.lakes.empty() && !run.lakes[0].cell_index.empty();
            if (shape_ok) {
                const LakeShape s = lake_shape(run.lakes[0], t.VertsPerSide(), t.CellSize(), 64.0f, 2);
                auto water = [&](float x, float z) {
                    const int ix = static_cast<int>((x - (s.x - s.size_x * 0.5f)) / (s.size_x / s.nx));
                    const int iz = static_cast<int>((z - (s.z - s.size_z * 0.5f)) / (s.size_z / s.nz));
                    return ix >= 0 && iz >= 0 && ix < s.nx && iz < s.nz && s.mask[static_cast<size_t>(iz) * s.nx + ix] != 0;
                };
                for (int vi : run.lakes[0].cell_index)
                    shape_ok = shape_ok && water(-64.0f + vi % t.VertsPerSide(), -64.0f + vi / t.VertsPerSide());
                const float cx0 = s.x - s.size_x * 0.5f + 0.5f, cz0 = s.z - s.size_z * 0.5f + 0.5f;
                shape_ok = shape_ok && !water(cx0, cz0) && water(run.lakes[0].deepest_x, run.lakes[0].deepest_z);
            }
            check(shape_ok, "a lake's shape is its basin: water over every point it filled, none in the corners of its box");
        }
        {
            // A hollow shallower than the breach depth is cut through: no
            // lake, one unbroken stretch. The 8-deep bowl still fills.
            HydrologySettings cut_through;
            cut_through.breach_depth = 12.0f;
            const WaterRun through = trace_water(t, -60.0f, 0.0f, cut_through);
            cut_through.breach_depth = 3.0f;
            const WaterRun still_lake = trace_water(t, -60.0f, 0.0f, cut_through);
            check(through.lakes.empty() && through.breaks.empty() && through.reached_edge && still_lake.lakes.size() == 1,
                  "a hollow shallower than the breach depth is cut through, not filled; a deeper one is a lake");
        }

        HydrologySettings sea;
        sea.has_sea = true;
        sea.sea_level = 30.0f;
        const WaterRun to_sea = trace_water(t, -60.0f, 0.0f, sea);
        check(to_sea.reached_sea && to_sea.river.back().bed <= 30.0f + 1e-4f && to_sea.river.back().x < 60.0f,
              "with a sea it stops where the ground goes below the sea level");

        WaterRun cut = run;
        TerrainComponent& tt = t;
        const float before = tt.SampleHeightLocal(30.0f, 0.0f);
        const bool carved = carve_river(tt, cut, 3.0f, 1.5f);
        bool bed_down = true;
        for (size_t i = 1; i < cut.river.size(); ++i) {
            const bool after_lake = std::find(cut.breaks.begin(), cut.breaks.end(), i) != cut.breaks.end();
            if (!after_lake && cut.river[i].bed > cut.river[i - 1].bed + 1e-4f) bed_down = false;
        }
        check(carved && tt.SampleHeightLocal(30.0f, 0.0f) < before - 1.0f && tt.SampleHeightLocal(30.0f, 20.0f) == t.SampleHeightLocal(30.0f, 20.0f),
              "carving cuts a bed along the river and leaves the land beside it");
        check(bed_down, "the carved bed only ever goes down");

        const std::vector<WaterSurface> surf = river_surfaces(cut, 3.0f, 1.0f, 0.5f);
        int lakes = 0;
        bool stepping = true, outflow_below_lake = true;
        float prev = 1e9f;
        int   stretch = -1;
        for (const WaterSurface& s : surf) {
            if (s.lake) { ++lakes; continue; }
            if (s.stretch != stretch) { stretch = s.stretch; prev = 1e9f; }
            if (s.level > prev + 1e-4f) stepping = false;
            if (s.stretch == 1 && !cut.lakes.empty() && s.level > cut.lakes[0].level + 1e-3f) outflow_below_lake = false;
            prev = s.level;
        }
        check(lakes == 1 && surf.size() > 5 && stepping, "the water to show is the lake and a chain along each stretch of river, each lower than the one before");
        check(outflow_below_lake, "the river leaving the lake stands no higher than the lake");

        // The river as continuous surfaces: one per stretch, evenly spaced,
        // never rising, each point over the carved bed, the one after the
        // lake no higher than the lake.
        const std::vector<WaterPath> paths = river_paths(cut, 3.0f, 1.0f, 2.0f);
        bool even = true, never_up = true, over_bed = true, after_lake_ok = true;
        size_t points = 0;
        for (const WaterPath& wp : paths) {
            points += wp.points.size();
            for (size_t i = 1; i < wp.points.size(); ++i) {
                const float gap = glm::length(glm::vec2(wp.points[i].x - wp.points[i - 1].x, wp.points[i].y - wp.points[i - 1].y));
                if (gap > 2.6f || (gap < 0.5f && i + 1 < wp.points.size())) even = false;
                if (wp.points[i].z > wp.points[i - 1].z + 1e-4f) never_up = false;
            }
            for (const glm::vec4& q : wp.points)
                if (tt.SampleHeightLocal(q.x, q.y) > q.z + 0.05f) over_bed = false;
            if (wp.stretch == 1 && !cut.lakes.empty() && wp.points.front().z > cut.lakes[0].level + 1e-3f) after_lake_ok = false;
        }
        check(paths.size() == 2 && points > 20 && even && never_up,
              "the river as one continuous surface per stretch: evenly spaced, never rising");
        check(over_bed && after_lake_ok, "the water stands over its carved bed, and below the lake after it");
    }
    {
        // A closed bowl with no way out: the run ends in a lake and does not loop.
        TerrainComponent t(64, 64.0f);
        for (int z = 0; z <= 64; ++z)
            for (int x = 0; x <= 64; ++x) {
                const float d = std::sqrt(static_cast<float>((x - 32) * (x - 32) + (z - 32) * (z - 32)));
                t.SetHeightAt(x, z, d * 0.5f);
            }
        const WaterRun run = trace_water(t, 20.0f, 0.0f);
        check(!run.lakes.empty() && !run.reached_edge && run.river.size() < 200,
              "water in a bowl whose rim is the edge of the world fills toward it and stops");
    }
    {
        // Real, bumpy ground: water from the highest point finds its way off
        // the land without ever going back into a lake it left.
        for (uint32_t seed : {3u, 7u, 11u}) {
            TerrainComponent t(128, 256.0f);
            generate_terrain_noise(t, 35.0f, 64.0f, seed);
            erode_terrain(t, 40, 0.9f);
            size_t top = 0;
            for (size_t i = 0; i < t.Heights().size(); ++i)
                if (t.Heights()[i] > t.Heights()[top]) top = i;
            const float sx = -128.0f + static_cast<float>(top % 129) * 2.0f, sz = -128.0f + static_cast<float>(top / 129) * 2.0f;
            const WaterRun run = trace_water(t, sx, sz);
            check(run.reached_edge && run.river.size() < 2000,
                  "seed " + std::to_string(seed) + ": water from the summit reaches the edge in " + std::to_string(run.river.size()) +
                      " steps through " + std::to_string(run.lakes.size()) + " hollows");
        }
    }
    {
        // Foliage: how many, where, the same every time, and in culling cells.
        TerrainComponent t(128, 256.0f);   // 65,536 m^2
        FoliageLayer trees;
        trees.density = 2.0f;              // per 100 m^2 -> about 1,310
        const FoliageScatter s = scatter_foliage(t, trees);
        check(s.count > 1200 && s.count < 1420, "a flat terrain gets the asked density: " + std::to_string(s.count) + " trees for ~1,310");
        const FoliageScatter again = scatter_foliage(t, trees);
        bool same = again.count == s.count;
        for (size_t c = 0; same && c < s.cells.size(); ++c)
            for (size_t i = 0; same && i < s.cells[c].items.size(); ++i)
                same = s.cells[c].items[i].pos == again.cells[c].items[i].pos && s.cells[c].items[i].yaw == again.cells[c].items[i].yaw;
        check(same, "the same settings place the same trees in the same places");
        FoliageLayer other = trees;
        other.seed = 2;
        const FoliageScatter s2 = scatter_foliage(t, other);
        check(s2.count > 1200 && !s2.cells.empty() && !s.cells[0].items.empty() && !s2.cells[0].items.empty() &&
                  s2.cells[0].items[0].pos != s.cells[0].items[0].pos,
              "another seed places them elsewhere");
        bool inside = true, boxed = true;
        int  cell_count = 0;
        for (const FoliageCell& c : s.cells) {
            if (!c.items.empty()) ++cell_count;
            for (const FoliageInstance& in : c.items) {
                inside = inside && std::fabs(in.pos.x) <= 128.0f && std::fabs(in.pos.z) <= 128.0f;
                boxed = boxed && in.pos.x >= c.min.x && in.pos.x <= c.max.x && in.pos.z >= c.min.z && in.pos.z <= c.max.z &&
                        in.pos.y >= c.min.y - 1e-3f && in.pos.y + trees.size * in.scale <= c.max.y + 1e-3f;
            }
        }
        check(inside && boxed && cell_count == 64, "every tree is on the terrain and inside its culling cell's box (8 x 8 cells)");

        // Where: a rule, a texture layer, a painted mask, a hole.
        for (int z = 0; z <= 128; ++z)
            for (int x = 0; x <= 128; ++x) t.SetHeightAt(x, z, x * 0.5f);   // height 0 at the west edge, 64 at the east
        FoliageLayer low = trees;
        low.rule.enabled = true;
        low.rule.max_height = 20.0f;
        low.rule.height_blend = 0.0f;
        const FoliageScatter sl = scatter_foliage(t, low);
        bool all_low = sl.count > 100;
        for (const FoliageCell& c : sl.cells)
            for (const FoliageInstance& in : c.items) all_low = all_low && in.pos.y + low.sink * low.size * in.scale <= 20.0f + 1e-3f;
        check(all_low, "a rule keeps trees below the tree line");

        FoliageLayer on_paint = trees;
        on_paint.on_texture_layer = 1;
        t.PaintSplatLocal(0.0f, 0.0f, 30.0f, 1, 1.0f, 0.0f);
        const FoliageScatter sp = scatter_foliage(t, on_paint);
        bool near = sp.count > 10;
        for (const FoliageCell& c : sp.cells)
            for (const FoliageInstance& in : c.items) near = near && std::sqrt(in.pos.x * in.pos.x + in.pos.z * in.pos.z) < 31.0f;
        check(near, "grass told to grow on a texture layer grows only where that layer is painted");

        {   // 0.9.18: groves. About as many trees, gathered, with open ground between.
            FoliageLayer g = trees; g.clump = 1.0f; g.clump_size = 30.0f;
            const FoliageScatter sg = scatter_foliage(t, g);
            const FoliageScatter s0 = scatter_foliage(t, trees);
            check(sg.count > s0.count * 0.75 && sg.count < s0.count * 1.25, "a layer in groves keeps about its density over the whole ground");
            int in_grove = 0, all = 0;
            for (const FoliageCell& c : sg.cells)
                for (const FoliageInstance& in : c.items) { ++all; in_grove += foliage_grove_at(g, in.pos.x, in.pos.z) > 0.5f; }
            check(all > 0 && in_grove > all * 0.8, "trees in groves stand in the groves");
            FoliageLayer m = g; m.clump = -1.0f; m.seed = trees.seed + 1; m.clump_seed = g.seed;
            g.clump_seed = g.seed;
            int in_gap = 0, mall = 0;
            const FoliageScatter sm = scatter_foliage(t, m);
            for (const FoliageCell& c : sm.cells)
                for (const FoliageInstance& in : c.items) { ++mall; in_gap += foliage_grove_at(g, in.pos.x, in.pos.z) < 0.5f; }
            check(mall > 0 && in_gap > mall * 0.8, "a layer with negative groves and the same grove seed grows in the other's gaps");
            FoliageLayer w = trees; w.lean = 20.0f; w.width = 1.5f; w.width_jitter = 0.3f;
            const FoliageScatter sw = scatter_foliage(t, w);
            bool leans = false, wide = true, bounded = true;
            for (const FoliageCell& c : sw.cells)
                for (const FoliageInstance& in : c.items) {
                    leans = leans || in.up.y < 0.99f;
                    bounded = bounded && in.up.y > std::cos(glm::radians(20.5f));
                    wide = wide && in.width > 1.5f * 0.69f && in.width < 1.5f * 1.31f;
                }
            check(leans && bounded && wide, "lean tilts trees up to its angle and no further; width varies around its value");
        }

        FoliageLayer cleared = trees;
        for (int i = 0; i < 10; ++i) paint_foliage_mask(t, cleared, 0.0f, 0.0f, 40.0f, -1.0f, 0.0f);   // the brush held a moment
        const FoliageScatter sc = scatter_foliage(t, cleared);
        bool clearing = sc.count > 1000;
        for (const FoliageCell& c : sc.cells)
            for (const FoliageInstance& in : c.items) clearing = clearing && std::sqrt(in.pos.x * in.pos.x + in.pos.z * in.pos.z) > 37.0f;
        check(clearing, "a clearing painted into the mask has no trees, and the rest of the forest stays");

        {   // The squares that a frame asks from the largest down (FoliageScatter::Node).
            FoliageLayer dense = trees;
            dense.density *= 8.0f;
            for (const FoliageLayer& l : {trees, dense, cleared}) {
                const FoliageScatter f = scatter_foliage(t, l);
                std::vector<int> seen(f.cells.size(), 0);
                size_t plants = 0, lowest = 0;
                bool small = true, around = true, counted = true;
                f.each([](const FoliageScatter::Node&) { return true; }, [&](const FoliageScatter::Node& n) {
                    ++lowest;
                    size_t here = 0;
                    for (uint32_t i = n.first; i < n.first + n.count; ++i) {
                        const FoliageCell& c = f.cells[f.full[i]];
                        ++seen[f.full[i]];
                        here += c.items.size();
                        around = around && glm::all(glm::lessThanEqual(n.min, c.min)) && glm::all(glm::greaterThanEqual(n.max, c.max));
                    }
                    plants += here;
                    counted = counted && here == n.plants;
                    small = small && (n.count == 1 || n.plants <= FoliageScatter::kTogether);
                });
                bool once = true;
                for (size_t i = 0; i < seen.size(); ++i) once = once && seen[i] == (f.cells[i].items.empty() ? 0 : 1);
                check(once && plants == f.count && counted, "every plant is in one stretch, and in no other");
                check(small && around && lowest > 0, "a stretch is 256 plants or one cell, and its box holds them");
                for (const FoliageScatter::Node& n : f.nodes)
                    for (uint32_t i = static_cast<uint32_t>(&n - f.nodes.data()) + 1; i < n.next; ++i)
                        around = around && glm::all(glm::lessThanEqual(n.min, f.nodes[i].min)) && glm::all(glm::greaterThanEqual(n.max, f.nodes[i].max));
                check(around, "a square's box holds those under it");
                // Leaving out squares gives what asking each cell gives.
                const auto west = [](const FoliageScatter::Node& n) { return n.min.x < -20.0f; };
                std::vector<int> kept(f.cells.size(), 0);
                size_t asked = 0;
                f.each([&](const FoliageScatter::Node& n) { ++asked; return west(n); }, [&](const FoliageScatter::Node& n) {
                    for (uint32_t i = n.first; i < n.first + n.count; ++i) kept[f.full[i]] = 1;
                });
                bool same = true;
                for (size_t i = 0; i < f.cells.size(); ++i) same = same && (f.cells[i].items.empty() || f.cells[i].min.x >= -20.0f || kept[i]);
                check(same && asked < f.nodes.size(), "what one says no to is left out with all under it, and nothing else is");
            }
        }

        t.SetHole(64, 64, true);
        const FoliageScatter sh = scatter_foliage(t, trees);
        bool none_in_hole = true;
        for (const FoliageCell& c : sh.cells)
            for (const FoliageInstance& in : c.items)
                none_in_hole = none_in_hole && !(in.pos.x >= 0.0f && in.pos.x < 2.0f && in.pos.z >= 0.0f && in.pos.z < 2.0f);
        check(none_in_hole, "nothing grows in a hole in the terrain");

        // Standing on the ground, and the cache follows the terrain.
        FoliageComponent fc;
        fc.MutableLayers().push_back(trees);
        const FoliageInstance first = fc.Scatter(t)[0].cells[0].items[0];
        const float ground = t.SampleHeightLocal(first.pos.x, first.pos.z);
        check(first.pos.y < ground && first.pos.y > ground - trees.size, "a tree's base is at the ground, sunk in a little");
        const uint64_t v1 = fc.ScatterVersion();
        fc.Scatter(t);
        const bool cached = fc.ScatterVersion() == v1;
        t.Flatten(10.0f);
        const float moved = fc.Scatter(t)[0].cells[0].items[0].pos.y;
        check(cached && fc.ScatterVersion() > v1 && moved > 9.0f, "the scatter is kept until the terrain changes, then follows it");

        const glm::mat4 m = foliage_matrix(first, trees.size);
        check(m == first.local, "the matrix kept with the instance is the one foliage_matrix gives");
        const glm::vec3 tip = glm::vec3(m * glm::vec4(0, 1, 0, 1));
        check(std::fabs(tip.y - first.pos.y - trees.size * first.scale) < 1e-3f && std::fabs(tip.x - first.pos.x) < 1e-3f,
              "an upright tree's matrix stands it on its base, as tall as its size times its scale");
    }
    {
        // Plants placed in parts, and only where something has changed.
        std::mt19937 gen(29);
        const auto any = [&](int from, int to) { return std::uniform_int_distribution<int>(from, to)(gen); };
        const auto part = [&] { return std::uniform_real_distribution<float>(0.0f, 1.0f)(gen); };
        TerrainComponent t(100, 330.0f);          // (cells of 3.3 m, and no whole number of cells to hold plants)
        t.ResizeSplat(200);
        for (int z = 0; z <= 100; ++z)
            for (int x = 0; x <= 100; ++x) t.SetHeightAt(x, z, 12.0f * std::sin(x * 0.17f) * std::cos(z * 0.13f) + part());
        for (size_t p = 0; p < t.Splat().size(); ++p) t.MutableSplat()[p] = static_cast<uint8_t>(any(0, 255));
        for (int i = 0; i < 300; ++i) t.SetHole(any(0, 99), any(0, 99), true);
        t.MarkDirty();
        t.MarkSplatDirty();
        std::vector<FoliageLayer> layers;
        for (int i = 0; i < 40; ++i) {
            FoliageLayer l;
            l.seed = static_cast<uint32_t>(any(1, 100000));
            l.density = i % 5 == 0 ? 0.05f : 0.3f + 20.0f * part();
            l.clump = i % 3 == 0 ? 0.0f : 2.0f * part() - 1.0f;
            l.align_to_slope = i % 2 == 0;
            l.lean = i % 4 == 0 ? 20.0f : 0.0f;
            l.width_jitter = i % 4 == 1 ? 0.5f : 0.0f;
            l.on_texture_layer = i % 3 == 1 ? any(0, 7) : -1;
            if (i % 4 == 2) {
                l.rule.enabled = true;
                l.rule.min_height = -4.0f;
                l.rule.max_height = 6.0f;
            }
            if (i % 2 == 1) {
                const int n = i % 6 == 1 ? 7 : i % 6 == 3 ? 128 : 300;
                l.mask.resize(static_cast<size_t>(n) * n);
                for (uint8_t& m : l.mask) m = part() < 0.5f ? 0 : static_cast<uint8_t>(any(0, 255));
            }
            layers.push_back(l);
        }
        size_t same = 0, plants = 0;
        for (const FoliageLayer& l : layers) {
            const FoliageScatter whole = plain_scatter(t, l);
            plants += whole.count;
            same += same_plants(whole, scatter_foliage(t, l)) && same_plants(whole, scatter_foliage(t, l, kFoliageMost, on_threads)) ? 1 : 0;
        }
        check(same == layers.size() && plants > 20000, "plants placed cell by cell, on one core or on all, stand as they did one square after the other");

        FoliageComponent fc;
        fc.MutableLayers() = layers;
        fc.Scatter(t);
        size_t right = 0, kept = 0;
        constexpr int kRounds = 40;
        for (int r = 0; r < kRounds; ++r) {
            for (int times = any(1, 3); times > 0; --times) switch (any(0, 5)) {
                case 0: {      // a brush on the ground
                    TerrainStroke s;
                    s.brush = r % 2 ? TerrainBrush::Raise : TerrainBrush::Lower;
                    s.x = 330.0f * (part() - 0.5f);
                    s.z = 330.0f * (part() - 0.5f);
                    s.radius = 5.0f + 30.0f * part();
                    s.strength = 1.0f;
                    apply_terrain_brush(t, s);
                    break;
                }
                case 1: {      // paint
                    const int x = any(0, 180), z = any(0, 180);
                    for (int j = z; j < z + 20; ++j)
                        for (int i = x; i < x + 20; ++i) t.MutableSplat()[(static_cast<size_t>(j) * 200 + i) * kSplatChannels + any(0, 7)] = static_cast<uint8_t>(any(0, 255));
                    t.MarkSplatRect(x, z, x + 19, z + 19);
                    break;
                }
                case 2: {      // a hole
                    const int x = any(0, 99), z = any(0, 99);
                    t.SetHole(x, z, !t.HasHole(x, z));
                    t.MarkDirtyRect(x, z, x, z);
                    break;
                }
                case 3: {      // a brush on a mask
                    FoliageLayer& l = fc.MutableLayers()[static_cast<size_t>(any(0, 39))];
                    paint_foliage_mask(t, l, 330.0f * (part() - 0.5f), 330.0f * (part() - 0.5f), 5.0f + 40.0f * part(), part() < 0.5f ? 1.0f : -1.0f, 0.5f);
                    break;
                }
                case 4: fc.MutableLayers()[static_cast<size_t>(any(0, 39))].density = 1.0f + 5.0f * part(); break;
                default: fc.MutableLayers()[static_cast<size_t>(any(0, 39))].draw_distance += 1.0f; break;       // nothing to do with where they stand
            }
            if (r == 20) t.SetHeightScale(1.5f);
            if (r == 30) for (int i = 0; i < 50; ++i) t.MarkDirtyRect(i, i, i, i);                              // more changes than are remembered
            const std::vector<FoliageScatter>& now = fc.Scatter(t, on_threads);
            bool all = true;
            for (size_t i = 0; i < now.size(); ++i) all = all && same_plants(now[i], scatter_foliage(t, fc.Layers()[i]));
            right += all ? 1 : 0;
            const uint64_t v = fc.ScatterVersion();
            kept += same_plants(fc.Scatter(t)[0], now[0]) && fc.ScatterVersion() == v ? 1 : 0;
        }
        check(right == kRounds && kept == kRounds, "after changes of the ground, the paint, holes, masks and layers the plants are those a new start gives");
        FoliageComponent bare;
        bare.MutableLayers().push_back(FoliageLayer{});
        bare.Scatter(t);
        const uint64_t v = bare.ScatterVersion();
        t.MarkSplatRect(0, 0, 50, 50);
        bare.Scatter(t);
        check(bare.ScatterVersion() == v, "paint is no business of a layer that grows on any");

        // The same plants region by region (foliage_regions.h), with jobs that come back in any order
        // while the ground, the paint, the masks and the layers change.
        {
            FoliageComponent far;
            far.MutableLayers() = layers;
            FoliageRegions& regions = foliage_regions(far);
            std::vector<std::shared_ptr<FoliageRegions::Job>> out;
            const auto begin = [&](size_t most) {
                for (size_t i = 0; i < most; ++i) {
                    auto job = regions.next(t);
                    if (!job) return false;
                    out.push_back(std::move(job));
                }
                return true;
            };
            const auto finish = [&](size_t left) {      // any of them, and any of them first
                while (out.size() > left) {
                    const size_t i = static_cast<size_t>(any(0, static_cast<int>(out.size()) - 1));
                    out[i]->run();
                    regions.put(far, *out[i]);
                    out.erase(out.begin() + static_cast<std::ptrdiff_t>(i));
                }
            };
            // Each cell is that of the whole, and none is missing.
            const auto as_whole = [&](FoliageRegions& r, FoliageComponent& of, const TerrainComponent& ground, size_t i, const FoliageScatter& whole) {
                size_t n = 0;
                bool   good = true;
                const foliage_detail::Growth g(ground, of.Layers()[i]);
                r.each(i, [&](const FoliageScatter& s, uint64_t) {
                    size_t here = 0;
                    good = good && s.top == whole.top && s.reach == whole.reach && s.kept == whole.kept;
                    for (const FoliageCell& c : s.cells) {
                        if (c.items.empty()) continue;
                        const FoliageCell& w = whole.cells[static_cast<size_t>(g.cell_of(c.items[0].pos.z)) * g.side + g.cell_of(c.items[0].pos.x)];
                        good = good && c.min == w.min && c.max == w.max && c.items.size() == w.items.size();
                        for (size_t k = 0; good && k < c.items.size(); ++k) good = c.items[k].local == w.items[k].local && c.items[k].pos == w.items[k].pos;
                        here += c.items.size();
                    }
                    good = good && here == s.count;
                    n += here;
                });
                return good && n == whole.count;
            };
            const auto edit = [&](int r) {
                switch (r % 5) {
                    case 0: {
                        TerrainStroke s;
                        s.x = 200.0f * (part() - 0.5f);
                        s.z = 200.0f * (part() - 0.5f);
                        s.radius = 30.0f;
                        s.strength = 2.0f;
                        apply_terrain_brush(t, s);
                        break;
                    }
                    case 1:
                        for (int j = 60; j < 90; ++j)
                            for (int k = 60; k < 90; ++k) t.MutableSplat()[(static_cast<size_t>(j) * 200 + k) * kSplatChannels + any(0, 7)] = static_cast<uint8_t>(any(0, 255));
                        t.MarkSplatRect(60, 60, 89, 89);
                        break;
                    case 2: t.SetHole(r, 50, !t.HasHole(r, 50)); t.MarkDirtyRect(r, 50, r, 50); break;
                    case 3: paint_foliage_mask(t, far.MutableLayers()[static_cast<size_t>(any(0, 39))], 20.0f, -30.0f, 60.0f, -1.0f, 0.5f); break;
                    default: far.MutableLayers()[static_cast<size_t>(any(0, 39))].density = 1.0f + 5.0f * part(); break;
                }
            };
            constexpr float kAll = 1000.0f;             // (times the draw distance: all of the map)
            int rounds = 0, good = 0, at_once = 0, of = 0;
            for (int r = 0; r < 25; ++r) {
                regions.look(far, t);
                regions.want({10.0f, 0.0f, 20.0f}, {0.0f, 0.0f, -1.0f}, kAll);
                if (r % 5 != 4) {                      // in the middle of it something changes
                    begin(60);
                    finish(20);
                    edit(r);
                } else {
                    finish(0);
                    do { regions.look(far, t); regions.want({10.0f, 0.0f, 20.0f}, {0.0f, 0.0f, -1.0f}, kAll); begin(1000000); finish(0); } while (regions.missing() && ++rounds < 100);
                    ++of;
                    bool all = !regions.missing() && !regions.missing_near();
                    for (size_t i = 0; i < far.Layers().size(); ++i) all = all && as_whole(regions, far, t, i, scatter_foliage(t, far.Layers()[i]));
                    good += all ? 1 : 0;
                    // And a brush where all is there shows at once, without a job.
                    edit(r == 24 ? 3 : (r / 5) % 4);
                    regions.look(far, t);
                    all = true;
                    for (size_t i = 0; i < far.Layers().size(); ++i) all = all && as_whole(regions, far, t, i, scatter_foliage(t, far.Layers()[i]));
                    at_once += all ? 1 : 0;
                }
            }
            check(good == of && of == 5, "regions: the plants are those of the whole map, also when something changes while they are placed");
            check(at_once == of, "regions: what a brush changes is there in the same frame");

            // A result of before a change is not taken.
            regions.look(far, t);
            regions.want({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, kAll);
            far.MutableLayers()[1].density = 2.0f;
            regions.look(far, t);
            regions.want({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, kAll);
            begin(1);
            for (int z = 0; z <= 100; ++z) for (int x = 0; x <= 100; ++x) t.SetHeightAt(x, z, 77.0f);
            t.MarkDirtyRect(0, 0, 99, 99);
            regions.look(far, t);
            const auto versions = [&] {
                std::vector<uint64_t> v;
                for (size_t i = 0; i < far.Layers().size(); ++i) regions.each(i, [&](const FoliageScatter&, uint64_t version) { v.push_back(version); });
                return v;
            };
            const auto was = versions();
            const size_t jobs = out.size();
            out[0]->run();
            regions.put(far, *out[0]);
            out.clear();
            const bool left_alone = jobs == 1 && versions() == was;
            regions.want({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, kAll);
            check(left_alone && regions.missing() && regions.missing_near(), "regions: what was placed on the ground of before is thrown away, and asked for again");
            t.MarkDirty();
        }
        {
            // Only what is near, the nearest first; what is left far behind goes.
            TerrainComponent wide(64, 4000.0f);
            FoliageComponent fc2;
            FoliageLayer grass;
            grass.density = 1.0f;
            grass.draw_distance = 200.0f;
            fc2.MutableLayers().push_back(grass);
            FoliageRegions& r = foliage_regions(fc2);
            const glm::vec3 eye(-900.0f, 0.0f, 700.0f);
            r.look(fc2, wide);
            r.want(eye, {1.0f, 0.0f, 0.0f}, 1.0f);
            float  farthest = 0.0f, first = 1e9f;
            size_t jobs = 0;
            bool   near_all = true;
            while (auto job = r.next(wide)) {
                job->run();
                r.put(fc2, *job);
                r.want(eye, {1.0f, 0.0f, 0.0f}, 1.0f);
                if (jobs++ == 0)
                    r.each(0, [&](const FoliageScatter& s, uint64_t) { for (const FoliageCell& c : s.cells) for (const FoliageInstance& in : c.items) first = std::min(first, glm::length(glm::vec2(in.pos.x - eye.x, in.pos.z - eye.z))); });
            }
            size_t held = 0, wanted = 0;
            r.each(0, [&](const FoliageScatter& s, uint64_t) {
                for (const FoliageCell& c : s.cells) for (const FoliageInstance& in : c.items) {
                    const float d = glm::length(glm::vec2(in.pos.x - eye.x, in.pos.z - eye.z));
                    farthest = std::max(farthest, d);
                    held += d <= 200.0f ? 1 : 0;
                }
            });
            const FoliageScatter whole = scatter_foliage(wide, grass);
            for (const FoliageCell& c : whole.cells) for (const FoliageInstance& in : c.items) wanted += glm::length(glm::vec2(in.pos.x - eye.x, in.pos.z - eye.z)) <= 200.0f ? 1 : 0;
            near_all = held == wanted && wanted > 500 && !r.missing();
            check(near_all && farthest < 420.0f && first < 20.0f && jobs < 40, "regions: only those near the camera are placed, the one it stands in first");
            const size_t there = r.size();
            r.want({900.0f, 0.0f, -700.0f}, {1.0f, 0.0f, 0.0f}, 1.0f);
            check(there > 0 && r.size() == 0 && r.missing_near(), "regions: what is left behind goes");

            // The plants of a rectangle, now. Side by side they have each plant once.
            size_t in_parts = 0;
            for (int z = -2; z < 2; ++z)
                for (int x = -2; x < 2; ++x)
                    in_parts += plants_in(fc2, wide, 0, x * 1000.0f, z * 1000.0f, (x + 1) * 1000.0f + (x == 1 ? 1.0f : 0.0f), (z + 1) * 1000.0f + (z == 1 ? 1.0f : 0.0f), on_threads).size();
            const auto one = plants_in(fc2, wide, 0, -915.0f, 685.0f, -885.0f, 715.0f);
            size_t inside = 0;
            for (const FoliageCell& c : whole.cells) for (const FoliageInstance& in : c.items) inside += in.pos.x >= -915.0f && in.pos.x < -885.0f && in.pos.z >= 685.0f && in.pos.z < 715.0f ? 1 : 0;
            check(in_parts == whole.count && one.size() == inside && inside > 0, "the plants of a rectangle are those that stand there");

            // The first layer is taken away, and grass becomes a wood.
            {
                FoliageComponent two;
                FoliageLayer trees = grass;
                trees.kind = FoliageKind::Conifer;
                trees.seed = 99;
                two.MutableLayers() = {grass, trees};
                FoliageRegions& of = foliage_regions(two);
                const auto all = [&] {
                    do { of.look(two, wide); of.want(eye, {1.0f, 0.0f, 0.0f}, 1.0f); if (auto job = of.next(wide)) { job->run(); of.put(two, *job); } } while (of.missing());
                };
                const auto held_by = [&](size_t layer) {
                    std::vector<uint64_t> v;
                    of.each(layer, [&](const FoliageScatter&, uint64_t version) { v.push_back(version); });
                    return v;
                };
                all();
                const auto of_trees = held_by(1);
                of.want({-900.0f, 0.0f, 600.0f}, {1.0f, 0.0f, 0.0f}, 1.0f);
                const auto out = of.next(wide);        // (one is on its way)
                two.MutableLayers().erase(two.MutableLayers().begin());
                of.look(two, wide);
                const bool kept_its_own = !of_trees.empty() && held_by(0) == of_trees;
                if (out) { out->run(); of.put(two, *out); }
                const bool not_taken = out && held_by(0) == of_trees;
                all();
                check(kept_its_own && not_taken && !of.missing(), "regions: with the first layer gone the second still has its own plants");
                two.MutableLayers()[0].kind = FoliageKind::Grass;
                two.MutableLayers()[0].density = 2.0f;
                of.look(two, wide);
                check(held_by(0).empty(), "regions: a layer that is of another kind now does not stand where the old one did");
            }

            // More than there may be: first a guess of the share that is left, in the end the right one.
            fc2.MutableLayers()[0].density = 14.0f;
            const FoliageScatter thin = scatter_foliage(wide, fc2.Layers()[0], kFoliageMost, on_threads);
            r.look(fc2, wide);
            r.want(eye, {1.0f, 0.0f, 0.0f}, 1.0f);
            float guessed = 0.0f;
            int   more = 0;
            while (r.missing() && more < 100000) {
                auto job = r.next(wide);
                if (!job) break;
                job->run();
                r.put(fc2, *job);
                r.look(fc2, wide);
                r.want(eye, {1.0f, 0.0f, 0.0f}, 1.0f);
                if (++more == 1) guessed = r.number(0).kept;
            }
            bool as_thin = true;
            r.each(0, [&](const FoliageScatter& s, uint64_t) { as_thin = as_thin && s.kept == thin.kept; });
            const auto rect = plants_in(fc2, wide, 0, 0.0f, 0.0f, 500.0f, 500.0f);
            size_t there2 = 0;
            for (const FoliageCell& c : thin.cells) for (const FoliageInstance& in : c.items) there2 += in.pos.x >= 0.0f && in.pos.x < 500.0f && in.pos.z >= 0.0f && in.pos.z < 500.0f ? 1 : 0;
            check(thin.kept < 0.6f && std::fabs(guessed / thin.kept - 1.0f) < 0.1f && as_thin && !r.missing() && rect.size() == there2,
                  "regions: a layer of too many is thinned out as on the whole map");
            check(fc2.Scatter(wide, on_threads)[0].kept == thin.kept && fc2.Scatter(wide)[0].count == thin.count, "and Scatter agrees with them");
            // The rectangle alone, before anything is counted.
            FoliageComponent fc3;
            fc3.MutableLayers() = fc2.Layers();
            check(plants_in(fc3, wide, 0, 0.0f, 0.0f, 500.0f, 500.0f, on_threads).size() == there2, "a rectangle of it is right at the first go");
        }

        // More than there may be.
        FoliageLayer thick;
        thick.density = 60.0f;
        const FoliageScatter all = scatter_foliage(t, thick), some = scatter_foliage(t, thick, 20000);
        size_t quarter[4] = {};
        for (const FoliageCell& c : some.cells)
            for (const FoliageInstance& in : c.items) ++quarter[(in.pos.x > 0.0f ? 1 : 0) + (in.pos.z > 0.0f ? 2 : 0)];
        bool even = true;
        for (const size_t q : quarter) even = even && q > 4300 && q < 5700;
        check(all.kept == 1.0f && all.count > 60000 && some.kept < 0.4f && some.count > 19000 && some.count < 21000 && even,
              "where more plants would grow than a layer may have, they are thinned out everywhere alike");

        // Masks of another size.
        FoliageLayer m;
        m.mask.assign(static_cast<size_t>(kFoliageMaskRes) * kFoliageMaskRes, 0);
        m.mask[5 * kFoliageMaskRes + 7] = 200;
        const std::vector<uint8_t> was = m.mask;
        m.set_mask_res(512);
        const bool finer = m.mask.size() == 512u * 512u && m.mask[20 * 512 + 28] == 200 && m.mask[23 * 512 + 31] == 200 && m.mask[24 * 512 + 31] == 0;
        m.set_mask_res(kFoliageMaskRes);
        check(finer && m.mask == was && FoliageLayer::is_mask(16384) && FoliageLayer::is_mask(512 * 512) && !FoliageLayer::is_mask(16385) &&
                  !FoliageLayer::is_mask(0) && !FoliageLayer::is_mask(4096 * 4096),
              "a mask made finer and coarser again is the same; only a square one is a mask");
    }
    {
        // A valley with a lake at the west end rising to a peak at the east:
        // marsh by the water, forest on the slopes, alpine on top.
        TerrainComponent t(128, 256.0f);
        for (int z = 0; z <= 128; ++z)
            for (int x = 0; x <= 128; ++x) t.SetHeightAt(x, z, std::max(0.0f, (x - 16) * 0.6f));   // 0 at the west, ~67 at the east
        t.SetWaterEnabled(true);
        t.SetWaterLevel(1.0f);
        Biome marsh;  marsh.name = "Marsh";  marsh.max_height = 12.0f; marsh.min_moisture = 0.55f; marsh.ground_layer = 1;
        Biome forest; forest.name = "Forest"; forest.min_height = 6.0f; forest.max_height = 42.0f; forest.ground_layer = 2;
        Biome alpine; alpine.name = "Alpine"; alpine.min_height = 40.0f; alpine.ground_layer = 3;
        marsh.foliage = {0.0f};    // no trees in the marsh
        forest.foliage = {1.0f};
        alpine.foliage = {0.1f};
        BiomeComponent bc;
        bc.MutableBiomes() = {marsh, forest, alpine};
        MoistureSettings ms;
        ms.noise = 0.0f;
        bc.SetMoisture(ms);
        const std::vector<float>& map = bc.Map(t, {}, 0);
        const std::vector<float>& mo = bc.MoistureMap();
        check(mo.size() == 128u * 128u && mo[64 * 128 + 2] > 0.95f && mo[64 * 128 + 120] < 0.05f,
              "ground by the lake is wet and ground far from it is dry");
        bool sums = map.size() == 128u * 128u * 3u;
        for (size_t i = 0; sums && i < 128u * 128u; ++i) {
            const float s = map[i * 3] + map[i * 3 + 1] + map[i * 3 + 2];
            sums = std::fabs(s - 1.0f) < 1e-3f || s == 0.0f;
        }
        check(sums, "every spot's biome weights add up to one (or none claims it)");
        std::vector<int> crossed;
        for (float x = -126.0f; x <= 126.0f; x += 2.0f) {
            const int b = bc.DominantAt(t, x, 0.0f);
            if (b >= 0 && (crossed.empty() || crossed.back() != b)) crossed.push_back(b);
        }
        check(crossed == std::vector<int>({0, 1, 2}), "walking from the valley to the peak crosses marsh, forest and alpine, in that order");

        // Paint a patch of alpine into the valley.
        Biome& painted = bc.MutableBiomes()[2];
        for (int i = 0; i < 4; ++i) paint_biome(t, painted, -40.0f, 60.0f, 12.0f, 1.0f, 0.0f);
        bc.Map(t, {}, 0);
        check(bc.DominantAt(t, -40.0f, 60.0f) == 2 && bc.DominantAt(t, -40.0f, -60.0f) != 2, "a biome painted by hand wins where it was painted, only there");

        // Bake: ground textures and foliage density follow the biomes.
        FoliageComponent fc;
        fc.MutableLayers().push_back(FoliageLayer{});
        apply_biomes(t, bc.Biomes(), bc.Map(t, {}, 0), &fc);
        auto splat_at = [&](float lx, float lz, int c) {
            const int res = t.SplatResolution();
            const int x = static_cast<int>((lx + 128.0f) / 256.0f * res), z = static_cast<int>((lz + 128.0f) / 256.0f * res);
            return t.Splat()[(static_cast<size_t>(z) * res + x) * kSplatChannels + c];
        };
        check(splat_at(-120.0f, 0.0f, 1) > 200 && splat_at(0.0f, 0.0f, 2) > 200 && splat_at(120.0f, 0.0f, 3) > 200,
              "applying biomes puts each one's ground texture on its ground");
        const FoliageLayer& trees = fc.Layers()[0];
        auto mask_at = [&](float lx) { return trees.mask[static_cast<size_t>(64) * kFoliageMaskRes + static_cast<size_t>((lx + 128.0f) / 256.0f * kFoliageMaskRes)]; };
        check(!trees.mask.empty() && mask_at(-120.0f) < 10 && mask_at(0.0f) > 245 && mask_at(120.0f) < 40,
              "and each one's foliage density: no trees in the marsh, a full forest, a few up high");

        // The cache: kept until the terrain, the biomes or the water change.
        const uint64_t v = bc.MapVersion();
        bc.Map(t, {}, 0);
        const bool kept = bc.MapVersion() == v;
        bc.Map(t, {WaterRect{50.0f, -10.0f, 70.0f, 10.0f, 100.0f}}, 1);
        check(kept && bc.MapVersion() == v + 1 && bc.MoistureMap()[64 * 128 + 94] > 0.95f,
              "the map is kept until something it depends on changes; new water makes the ground around it wet");
    }
    {
        // Every preset builds a world that has what it promises.
        for (const WorldPreset& p : world_presets()) {
            Scene scene("worldcheck");
            const BuiltWorld w = build_world(scene, p, 7u, std::string());
            auto tc = w.terrain ? w.terrain->GetComponent<TerrainComponent>() : nullptr;
            auto fc = w.terrain ? w.terrain->GetComponent<FoliageComponent>() : nullptr;
            auto bc = w.terrain ? w.terrain->GetComponent<BiomeComponent>() : nullptr;
            bool ok = tc && fc && bc && tc->GetSize() == p.size;
            float lo = 1e9f, hi = -1e9f;
            if (tc)
                for (float h : tc->Heights()) { lo = std::min(lo, h); hi = std::max(hi, h); }
            ok = ok && hi - lo > p.height * 0.3f && hi <= p.height + 1e-3f;
            ok = ok && w.rivers == p.rivers;
            size_t trees = 0;
            if (ok)
                for (const auto& s : fc->Scatter(*tc)) trees += s.count;
            ok = ok && trees > 1000;
            int used = 0;
            if (ok) {
                std::vector<int> share(bc->Biomes().size(), 0);
                for (int z = 0; z < 32; ++z)
                    for (int x = 0; x < 32; ++x) {
                        const int d = bc->DominantAt(*tc, -p.size * 0.5f + (x + 0.5f) * p.size / 32.0f, -p.size * 0.5f + (z + 0.5f) * p.size / 32.0f);
                        if (d >= 0) ++share[static_cast<size_t>(d)];
                    }
                for (int s : share) used += s > 0 ? 1 : 0;
            }
            const int want = std::min<int>(static_cast<int>(p.biomes.size()), 2);
            ok = ok && used >= want;
            // Nothing grows in a river: no plant within a river's half width
            // of its path where the ground lies under its water.
            size_t drowned = 0;
            if (ok)
                for (const auto& m : w.made)
                    if (auto wc = m->GetComponent<WaterComponent>(); wc && wc->IsRiver())
                        for (const auto& s : fc->Scatter(*tc))
                            for (const auto& cellv : s.cells)
                                for (const auto& in : cellv.items)
                                    for (size_t q = 0; q < wc->GetPath().size(); q += 3) {
                                        const glm::vec4& pt = wc->GetPath()[q];
                                        if (glm::length(glm::vec2(in.pos.x - pt.x, in.pos.z - pt.y)) < pt.w * 0.5f && in.pos.y < pt.z - 0.2f)
                                            ++drowned;
                                    }
            ok = ok && drowned == 0;
            // One river at most on any bed: a river that reaches another
            // joins it and ends there, instead of running on top of it.
            size_t doubled = 0;
            std::vector<const WaterComponent*> rivers;
            for (const auto& m : w.made)
                if (auto wc = m->GetComponent<WaterComponent>(); wc && wc->IsRiver()) rivers.push_back(wc.get());
            for (size_t a = 0; a < rivers.size(); ++a)
                for (size_t b = a + 1; b < rivers.size(); ++b) {
                    size_t near_pts = 0;
                    for (const glm::vec4& q : rivers[a]->GetPath())
                        for (const glm::vec4& r : rivers[b]->GetPath())
                            if (glm::length(glm::vec2(q.x - r.x, q.y - r.y)) < 2.0f) { ++near_pts; break; }
                    if (near_pts > 4) ++doubled;
                }
            // Every lake has its shape.
            size_t shapeless = 0;
            for (const auto& m : w.made)
                if (auto wc = m->GetComponent<WaterComponent>(); wc && !wc->IsRiver() && !wc->HasMask()) ++shapeless;
            ok = ok && doubled == 0 && shapeless == 0;
            check(ok, p.name + ": ground from 0 to " + std::to_string(static_cast<int>(hi)) + ", " + std::to_string(w.rivers) +
                          " river(s) (none on another), " + std::to_string(w.lakes) + " lake(s) with their shapes, " +
                          std::to_string(trees) + " plants (none in a river), " + std::to_string(used) + " biomes in use");
        }
        {
            // The test game's world (gws world --size 1024 --rivers 4 --seed 7):
            // there two rivers met and the second ran on top of the first to
            // the edge -- two water surfaces on one bed, flickering.
            WorldPreset big = world_presets()[0];
            big.resolution = static_cast<int>(std::lround(1024.0f / (big.size / static_cast<float>(big.resolution))));
            big.size = 1024.0f;
            big.rivers = 4;
            Scene s("big");
            const BuiltWorld w = build_world(s, big, 7u, std::string());
            std::vector<const WaterComponent*> rivers;
            for (const auto& m : w.made)
                if (auto wc = m->GetComponent<WaterComponent>(); wc && wc->IsRiver()) rivers.push_back(wc.get());
            size_t doubled = 0;
            for (size_t i = 0; i < rivers.size(); ++i)
                for (size_t j = i + 1; j < rivers.size(); ++j) {
                    size_t near_pts = 0;
                    for (const glm::vec4& q : rivers[i]->GetPath())
                        for (const glm::vec4& r : rivers[j]->GetPath())
                            if (glm::length(glm::vec2(q.x - r.x, q.y - r.y)) < 2.0f) { ++near_pts; break; }
                    if (near_pts > 4) ++doubled;
                }
            // No river under a lake: where a river crossed the shallow end of
            // a basin its bed was carved there and showed through the lake.
            size_t under = 0;
            for (const auto& m : w.made) {
                auto lk = m->GetComponent<WaterComponent>();
                if (!lk || lk->IsRiver() || !lk->HasMask()) continue;
                const glm::vec3 lc = m->GetTransform()->GetWorldPosition();
                for (const WaterComponent* rv : rivers)
                    for (const glm::vec4& q : rv->GetPath())
                        if (q.z < lc.y - 1.0f && lk->IsWaterAt(q.x - lc.x, q.y - lc.z)) {
                            ++under;
                            if (std::getenv("GWS_CHECK_VERBOSE"))
                                std::printf("    under %s (level %.2f): point (%.1f, %.1f) level %.2f\n", m->GetName().c_str(), lc.y,
                                            q.x, q.y, q.z);
                        }
            }
            check(under == 0, "1024 m, 4 rivers, seed 7: no river runs on more than a metre under a lake (" + std::to_string(under) + " points)");
            check(rivers.size() >= 4 && doubled == 0,
                  "1024 m, 4 rivers, seed 7: " + std::to_string(rivers.size()) + " river stretches, none running on another (" +
                      std::to_string(doubled) + " pairs)");
        }
        Scene a("a"), b("b");
        const WorldPreset hills = world_presets()[0];
        const BuiltWorld wa = build_world(a, hills, 3u, std::string()), wb = build_world(b, hills, 3u, std::string());
        const BuiltWorld wc = build_world(b, hills, 4u, std::string());
        check(wa.terrain->GetComponent<TerrainComponent>()->Heights() == wb.terrain->GetComponent<TerrainComponent>()->Heights() &&
                  wa.terrain->GetComponent<TerrainComponent>()->Heights() != wc.terrain->GetComponent<TerrainComponent>()->Heights(),
              "the same preset and seed build the same world; another seed another");
    }
    // ---- procedural trees -------------------------------------------------------------
    {
        auto valid = [](const TreeMeshData& m) {
            for (uint32_t i : m.bark_indices) if (i >= m.bark_vertices.size()) return false;
            for (uint32_t i : m.leaf_indices) if (i >= m.leaf_vertices.size()) return false;
            return m.bark_indices.size() % 3 == 0 && m.leaf_indices.size() % 3 == 0;
        };
        auto bounds = [](const TreeMeshData& m, glm::vec3& lo, glm::vec3& hi) {
            lo = glm::vec3(1e9f); hi = glm::vec3(-1e9f);
            for (const auto& v : m.bark_vertices) { lo = glm::min(lo, v.position); hi = glm::max(hi, v.position); }
            for (const auto& v : m.leaf_vertices) { lo = glm::min(lo, v.position); hi = glm::max(hi, v.position); }
        };
        const TreeMeshData oak = generate_broadleaf_tree(1, 0), oak_far = generate_broadleaf_tree(1, 1);
        const TreeMeshData fir = generate_conifer_tree(1, 0), fir_far = generate_conifer_tree(1, 1);
        check(valid(oak) && valid(oak_far) && valid(fir) && valid(fir_far), "trees: every index points at a vertex");
        check(oak.branches >= 1 + 4 + 16 + 48 && fir.branches >= 1 + 11 * 7,
              "trees: a broadleaf has limbs, branches and twigs; a conifer whorls of branches");
        check(!oak.leaf_indices.empty() && !fir.leaf_indices.empty(), "trees: leaves and needles");
        glm::vec3 lo, hi;
        bounds(oak, lo, hi);
        const bool oak_fits = lo.y > -0.05f && hi.y > 0.75f && hi.y < 1.25f && (hi.x - lo.x) > 0.4f && (hi.x - lo.x) < 1.6f;
        std::printf("    broadleaf bounds (%.2f %.2f %.2f) .. (%.2f %.2f %.2f)\n", lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
        bounds(fir, lo, hi);
        const bool fir_fits = lo.y > -0.05f && hi.y > 0.95f && hi.y < 1.15f && (hi.x - lo.x) > 0.3f && (hi.x - lo.x) < 1.0f;
        std::printf("    conifer bounds (%.2f %.2f %.2f) .. (%.2f %.2f %.2f)\n", lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
        check(oak_fits && fir_fits, "trees: stand on their base, about one unit tall, a crown wider than the trunk");
        check(oak.triangles() < 9000 && fir.triangles() < 9000 && oak_far.triangles() * 3 < oak.triangles() &&
                  fir_far.triangles() * 3 < fir.triangles(),
              "trees: under 9000 triangles near, under a third of that for middle distance");
        const TreeMeshData oak2 = generate_broadleaf_tree(2, 0);
        check(generate_broadleaf_tree(1, 0).bark_vertices.size() == oak.bark_vertices.size() &&
                  generate_broadleaf_tree(1, 0).leaf_vertices[7].position == oak.leaf_vertices[7].position &&
                  oak2.leaf_vertices[7].position != oak.leaf_vertices[7].position,
              "trees: the same seed grows the same tree, another seed another");
        std::printf("    (broadleaf %zu / %zu triangles, conifer %zu / %zu, near / middle)\n", oak.triangles(), oak_far.triangles(),
                    fir.triangles(), fir_far.triangles());

        // Tree assemblies (0.9.14): a skeleton, a wood mesh and placed parts.
        {
            auto shape_ok = [](const TreeAssembly& a, size_t parts0, size_t parts1) {
                bool ok = !a.bones.empty() && a.bones[0].parent == -1;
                for (size_t i = 1; i < a.bones.size(); ++i)
                    ok = ok && a.bones[i].parent >= 0 && a.bones[i].parent < static_cast<int>(i);   // parents first: a tree
                for (int d = 0; d < 2; ++d) {
                    ok = ok && a.wood_bone[d].size() == a.wood[d].bark_vertices.size();
                    for (uint32_t b : a.wood_bone[d]) ok = ok && b < a.bones.size();
                    const size_t parts = d == 0 ? parts0 : parts1;
                    for (size_t i = 0; i < a.placements[d].size(); ++i) {
                        const TreePlacement& pl = a.placements[d][i];
                        ok = ok && pl.bone < a.bones.size() && pl.part < parts;
                        if (i) ok = ok && a.placements[d][i - 1].part <= pl.part;   // sorted by part
                    }
                }
                return ok;
            };
            auto counts = [](const TreeAssembly& a, int d, size_t parts) {
                std::vector<size_t> c(parts, 0);
                for (const TreePlacement& pl : a.placements[d]) if (pl.part < parts) ++c[pl.part];
                return c;
            };
            const size_t bp0 = broadleaf_parts(0).size(), bp1 = broadleaf_parts(1).size();
            const size_t cp0 = conifer_parts(0).size(), cp1 = conifer_parts(1).size();
            bool shapes = true, same_counts = true;
            const TreeAssembly b0 = broadleaf_assembly(101), c0 = conifer_assembly(101);
            for (uint32_t v = 0; v < 16; ++v) {
                const TreeAssembly b = broadleaf_assembly(101 + v * 7919u);
                const TreeAssembly c = conifer_assembly(101 + v * 7919u);
                shapes = shapes && shape_ok(b, bp0, bp1) && shape_ok(c, cp0, cp1);
                for (int d = 0; d < 2; ++d) {
                    same_counts = same_counts && counts(b, d, d ? bp1 : bp0) == counts(b0, d, d ? bp1 : bp0) &&
                                  counts(c, d, d ? cp1 : cp0) == counts(c0, d, d ? cp1 : cp0);
                }
            }
            check(shapes, "tree assemblies: bones form a tree, every vertex and placement names a bone, placements sorted by part");
            check(same_counts, "tree assemblies: 16 variants place each part the same number of times (one draw per part covers all)");
            const TreeAssembly b0again = broadleaf_assembly(101);
            const TreeAssembly b1 = broadleaf_assembly(101 + 7919u);
            check(b0again.placements[0].size() == b0.placements[0].size() &&
                      b0again.placements[0][5].transform == b0.placements[0][5].transform &&
                      b1.placements[0][5].transform != b0.placements[0][5].transform,
                  "tree assemblies: the same seed gives the same assembly, another seed another");
            std::printf("    (broadleaf %zu bones, %zu / %zu placements; conifer %zu bones, %zu / %zu)\n", b0.bones.size(),
                        b0.placements[0].size(), b0.placements[1].size(), c0.bones.size(), c0.placements[0].size(), c0.placements[1].size());
        }

        // Rocks and bushes (0.9.4): they were unit spheres.
        const TreeMeshData rock = generate_rock(7, 0), rock_far = generate_rock(7, 1), rock2 = generate_rock(8, 0);
        check(valid(rock) && valid(rock_far) && rock.leaf_indices.empty(), "rocks: every index points at a vertex; no leaves");
        bounds(rock, lo, hi);
        std::printf("    rock bounds (%.2f %.2f %.2f) .. (%.2f %.2f %.2f), %zu / %zu triangles\n", lo.x, lo.y, lo.z, hi.x, hi.y,
                    hi.z, rock.triangles(), rock_far.triangles());
        check(lo.y > -0.02f && lo.y < 0.05f && hi.y > 0.7f && hi.y < 1.25f && hi.x - lo.x > 1.1f && hi.x - lo.x < 1.9f &&
                  hi.z - lo.z > 0.9f && hi.z - lo.z < 1.5f,
              "rocks: in the old sphere's frame (about 1.6 x 1 x 1.3, base on the ground) -- what its collider was sized to");
        // Closed and facing out: the divergence theorem gives the volume from the faces;
        // a hole or a face turned inward makes it wrong or negative.
        auto volume = [](const TreeMeshData& m) {
            double v = 0.0;
            for (size_t i = 0; i + 2 < m.bark_indices.size(); i += 3) {
                const glm::vec3 a = m.bark_vertices[m.bark_indices[i]].position, b = m.bark_vertices[m.bark_indices[i + 1]].position,
                                c = m.bark_vertices[m.bark_indices[i + 2]].position;
                v += glm::dot(a, glm::cross(b, c)) / 6.0;
            }
            return v;
        };
        bool out_facing = true;
        glm::vec3 mid = (lo + hi) * 0.5f;
        for (size_t i = 0; i + 2 < rock.bark_indices.size(); i += 3) {
            const auto& va = rock.bark_vertices[rock.bark_indices[i]];
            const glm::vec3 fc = (va.position + rock.bark_vertices[rock.bark_indices[i + 1]].position +
                                  rock.bark_vertices[rock.bark_indices[i + 2]].position) / 3.0f;
            if (glm::dot(fc - mid, va.normal) < -1e-4f) out_facing = false;
        }
        const double vol = volume(rock);
        check(vol > 0.4 && vol < 1.6 && out_facing, "rocks: closed, every face turned out, and solid (volume " + std::to_string(vol) + ")");
        // Faceted: a face's three corners share its normal, and the cuts leave large flat
        // faces (many faces with the same normal).
        size_t flat_pairs = 0;
        for (size_t i = 3; i < rock.bark_vertices.size(); i += 3)
            if (glm::dot(rock.bark_vertices[i].normal, rock.bark_vertices[i - 3].normal) > 0.9999f) ++flat_pairs;
        check(flat_pairs > rock.triangles() / 5, "rocks: cut flat in places (" + std::to_string(flat_pairs) + " neighbouring faces share a plane)");
        check(rock_far.triangles() * 3 < rock.triangles() + 3 && rock2.bark_vertices[5].position != rock.bark_vertices[5].position,
              "rocks: lighter far away; another seed, another rock");

        const TreeMeshData bush = generate_bush(7, 0), bush_far = generate_bush(7, 1);
        check(valid(bush) && valid(bush_far) && bush.branches >= 5 && bush.leaf_indices.size() / 6 >= 150 &&
                  bush_far.leaf_indices.size() * 2 < bush.leaf_indices.size(),
              "bushes: stems and a dome of leaves; fewer leaves far away");
        bounds(bush, lo, hi);
        std::printf("    bush bounds (%.2f %.2f %.2f) .. (%.2f %.2f %.2f)\n", lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
        check(lo.y > -0.05f && hi.y > 0.8f && hi.y < 1.2f && hi.x - lo.x > 1.0f && hi.x - lo.x < 1.8f,
              "bushes: in the old sphere's frame (about 1.4 wide, 1 tall), on the ground");
    }
    // Solid foliage: which layers, and the shapes (a trunk, a rock).
    {
        FoliageLayer tree;  tree.kind = FoliageKind::Conifer;  tree.size = 10.0f;
        FoliageLayer grass; grass.kind = FoliageKind::Grass;
        FoliageLayer bush;  bush.kind = FoliageKind::Bush;  bush.solid = 1;
        FoliageLayer rock;  rock.kind = FoliageKind::Rock;  rock.size = 1.2f;
        FoliageLayer off = tree; off.solid = 0;
        check(foliage_solid(tree) && foliage_solid(rock) && !foliage_solid(grass) && foliage_solid(bush) && !foliage_solid(off),
              "solid by kind (trees and rocks, not grass), or as set on the layer");
        FoliageInstance in;
        in.pos = glm::vec3(5.0f, 2.0f, -3.0f);
        in.up = glm::vec3(0.0f, 1.0f, 0.0f);
        in.scale = 1.5f;
        const FoliageCollider c = foliage_collider(tree, in);
        const float bottom = c.center.y - c.height * 0.5f - c.radius, top = c.center.y + c.height * 0.5f + c.radius;
        check(!c.sphere && std::fabs(c.center.x - 5.0f) < 1e-4f && std::fabs(bottom - 2.0f) < 1e-3f &&
                  top > 2.0f + 0.4f * 15.0f && top < 2.0f + 15.0f && c.radius > 0.4f && c.radius < 0.6f,
              "a tree is solid at its trunk: a capsule from its base to about half its height, as thick as it is drawn");
        const FoliageCollider r = foliage_collider(rock, in);
        check(r.sphere && r.radius > 0.8f && r.radius < 1.2f && r.center.y > 2.0f,
              "a rock is solid as a whole (a sphere its size)");
    }

    {
        // A dragged river path cuts its bed where it now runs (0.9.22).
        TerrainComponent t(64, 64.0f);
        for (float& h : t.MutableHeights()) h = 10.0f;
        const std::vector<glm::vec4> path = {{-20.0f, 5.0f, 9.0f, 2.0f}, {20.0f, 5.0f, 9.0f, 2.0f}};
        const bool cut = carve_path(t, path, 1.0f, 0.5f);
        const float mid = t.SampleHeightLocal(0.0f, 5.0f), side = t.SampleHeightLocal(0.0f, 12.0f);
        const float bank = t.SampleHeightLocal(0.0f, 7.5f);
        check(cut && std::fabs(mid - 8.0f) < 0.05f && side == 10.0f && bank > 9.0f && bank < 10.0f,
              "carving a path: a bed a depth under its level in the middle, banks up to the land, the land beside it left");
        const double was = total(t);
        check(!carve_path(t, path, 1.0f, 0.5f) && total(t) == was, "carving the same path again changes nothing (it only lowers)");
    }

    {
        // A depth for each point of a river (0.9.76).
        const auto ground = [] { TerrainComponent t(128, 128.0f); for (float& h : t.MutableHeights()) h = 10.0f; return t; };
        std::vector<glm::vec4> path;
        for (float x = -50.0f; x <= 50.0f; x += 2.0f) path.push_back({x, 0.3f, 9.0f, 3.0f});
        const std::vector<float> depths = [&] { std::vector<float> d(path.size(), 1.0f); for (size_t i = 25; i < d.size(); ++i) d[i] = 2.0f; return d; }();
        TerrainComponent t = ground();
        carve_path(t, path, 0.5f, 0.3f, RiverBed::Round, &depths);
        const auto now = path_depths(t, path);
        check(std::fabs(now[10] - 1.0f) < 0.1f && std::fabs(now[40] - 2.0f) < 0.2f, "river depths: a bed is cut to a depth of its own at each point");
        for (const float d : {3.0f, 0.4f}) {
            TerrainComponent u = ground();
            carve_path(u, path, 1.0f, 0.3f);
            const float bank = u.SampleHeightLocal(0.0f, 4.0f), far = u.SampleHeightLocal(40.0f, 0.3f);
            const bool did = set_path_depth(u, path, 25, d, 18.0f);
            const auto after = path_depths(u, path);
            check(did && std::fabs(after[25] - d) < 0.02f && after[25 + 5] > std::min(1.0f, d) && after[25 + 5] < std::max(1.0f, d) &&
                      u.SampleHeightLocal(0.0f, 4.0f) == bank && u.SampleHeightLocal(40.0f, 0.3f) == far,
                  d > 1.0f ? "river depths: deeper at one point, fading along the river; its banks and the rest of it stay"
                           : "river depths: shallower fills the bed the same way");
        }
        TerrainComponent v = ground();      // a brook of 80 cm across in cells of a metre
        std::vector<glm::vec4> brook = path;
        for (glm::vec4& p : brook) p.w = 0.4f;
        carve_path(v, brook, 0.3f, 0.1f);
        set_path_depth(v, brook, 25, 0.8f, 18.0f);
        check(std::fabs(path_depths(v, brook)[25] - 0.8f) < 0.02f, "river depths: a brook narrower than a cell of the ground gets its depth too");
    }

    {
        // Bed shapes across a river (W6.3): a straight river 4 m half width,
        // 2 m deep, sampled in the middle and half way to the bank.
        auto across = [&](RiverBed b, float& mid, float& half_way) {
            TerrainComponent t(64, 64.0f);
            for (float& h : t.MutableHeights()) h = 10.0f;
            std::vector<glm::vec4> path;
            for (float x = -24.0f; x <= 24.0f; x += 2.0f) path.push_back({x, 0.0f, 9.0f, 4.0f});
            carve_path(t, path, 2.0f, 0.5f, b);
            mid = t.SampleHeightLocal(0.0f, 0.0f);
            half_way = t.SampleHeightLocal(0.0f, 2.0f);
        };
        float rm, rh, vm, vh, fm, fh, mm, mh;
        across(RiverBed::Round, rm, rh);
        across(RiverBed::Vee, vm, vh);
        across(RiverBed::Flat, fm, fh);
        across(RiverBed::Meander, mm, mh);
        check(std::fabs(rm - 7.0f) < 0.05f && std::fabs(vm - 7.0f) < 0.05f && std::fabs(fm - 7.0f) < 0.05f && std::fabs(mm - 7.0f) < 0.05f,
              "bed shapes: every shape is its depth deep in the middle of a straight river");
        check(std::fabs(rh - 7.5f) < 0.05f && std::fabs(vh - 8.0f) < 0.05f && std::fabs(fh - 7.0f) < 0.05f && std::fabs(mh - rh) < 0.05f,
              "bed shapes: half way to the bank Round is 3/4 deep, V half, Flat its whole depth, Meander (straight) as Round");
        // A bend (a half circle 12 m round): Meander is deep at the outside, shallow on the inside.
        auto bend = [&](RiverBed b, float& outside, float& inside) {
            TerrainComponent t(64, 64.0f);
            for (float& h : t.MutableHeights()) h = 10.0f;
            std::vector<glm::vec4> path;
            for (int i = 0; i <= 18; ++i) {
                const float a = 3.14159265f * i / 18.0f;
                path.push_back({12.0f * std::cos(a), 12.0f * std::sin(a), 9.0f, 3.0f});
            }
            carve_path(t, path, 2.0f, 0.5f, b);
            outside = t.SampleHeightLocal(0.0f, 13.5f);
            inside = t.SampleHeightLocal(0.0f, 10.5f);
        };
        float ro, ri, mo, mi;
        bend(RiverBed::Round, ro, ri);
        bend(RiverBed::Meander, mo, mi);
        check(std::fabs(ro - ri) < 0.05f && mo < ro - 0.2f && mi > ri + 0.2f,
              "bed shapes: in a bend Meander has a pool at the outside and a bar on the inside (Round is even)");
        std::printf("    (bed across at half way: round %.2f, V %.2f, flat %.2f; bend outside/inside: round %.2f/%.2f, meander %.2f/%.2f)\n",
                    rh, vh, fh, ro, ri, mo, mi);
        // The same through carve_river (a river drawn or followed downhill):
        // 4 m half width, 2 m deep, on flat ground at 10.
        auto run_across = [&](RiverBed b, float& mid, float& half_way) {
            TerrainComponent t(64, 64.0f);
            for (float& h : t.MutableHeights()) h = 10.0f;
            WaterRun run;
            for (float x = -24.0f; x <= 24.0f; x += 1.0f) run.river.push_back({x, 0.0f, 10.0f});
            carve_river(t, run, 4.0f, 2.0f, nullptr, b);
            mid = t.SampleHeightLocal(0.0f, 0.0f);
            half_way = t.SampleHeightLocal(0.0f, 2.0f);
        };
        float qrm, qrh, qvm, qvh;
        run_across(RiverBed::Round, qrm, qrh);
        run_across(RiverBed::Vee, qvm, qvh);
        check(std::fabs(qrm - 8.0f) < 0.05f && std::fabs(qvm - 8.0f) < 0.05f && std::fabs(qrh - 8.5f) < 0.05f && std::fabs(qvh - 9.0f) < 0.05f,
              "bed shapes: a carved run (carve_river) is shaped the same -- Round 3/4 deep half way out, V half");
    }

    {
        // A river's bed has banks (0.9.27): across a slope the cut used to stop at
        // the half width and leave a wall on the uphill side.
        TerrainComponent t(64, 64.0f);   // 1 m cells, vertex 32 = local 0
        for (int z = 0; z <= 64; ++z)
            for (int x = 0; x <= 64; ++x) t.SetHeightAt(x, z, 10.0f + 0.5f * (z - 32));
        WaterRun run;
        for (int x = -20; x <= 20; x += 1) run.river.push_back({static_cast<float>(x), 0.0f, 10.0f});
        carve_river(t, run, 3.0f, 1.5f);
        float step = 0.0f;
        for (int z = 22; z < 42; ++z) step = std::max(step, std::fabs(t.HeightAt(32, z + 1) - t.HeightAt(32, z)));
        check(std::fabs(t.SampleHeightLocal(0.0f, 0.0f) - 8.5f) < 0.05f && step < 1.25f,
              "a carved river has sloping banks: no wall where the land rises across it");
    }

    {
        // A river drawn out of a lake (0.9.27): its bed is set by the dry ground,
        // not the lake's floor -- which made the whole channel a trench that deep.
        TerrainComponent t(64, 64.0f);
        std::vector<uint8_t> keep(65 * 65, 0);
        for (int z = 0; z <= 64; ++z)
            for (int x = 0; x <= 64; ++x) {
                const bool lake = x < 32 - 10;   // local x < -10: a lake 4 m deep
                t.SetHeightAt(x, z, lake ? 6.0f : 10.0f);
                keep[static_cast<size_t>(z) * 65 + x] = lake ? 1 : 0;
            }
        WaterRun run;
        for (int x = -20; x <= 20; x += 1) run.river.push_back({static_cast<float>(x), 0.0f, t.SampleHeightLocal(static_cast<float>(x), 0.0f)});
        carve_river(t, run, 3.0f, 1.5f, &keep);
        check(std::fabs(t.SampleHeightLocal(0.0f, 0.0f) - 8.5f) < 0.05f && std::fabs(run.river.front().bed - 8.5f) < 0.05f &&
                  t.SampleHeightLocal(-15.0f, 0.0f) == 6.0f,
              "a river out of a lake: the channel is cut from the shore's ground, the lake's floor is left as it is");
    }

    {
        // Eight ground layers (0.9.23): painting layer 6 lands in the second map.
        TerrainComponent t(64, 64.0f);
        check(!t.UsesUpperLayers(), "a fresh terrain uses only the first four layers");
        t.PaintSplatLocal(0.0f, 0.0f, 6.0f, 6, 1.0f, 0.0f);
        const int res = t.SplatResolution();
        const size_t c = (static_cast<size_t>(res / 2) * res + res / 2);
        int sum = 0;
        for (int k = 0; k < kSplatChannels; ++k) sum += t.Splat()[c * kSplatChannels + k];
        const std::vector<uint8_t> hi = t.SplatRGBA(4), lo = t.SplatRGBA(0);
        check(t.UsesUpperLayers() && hi[c * 4 + 2] > 200 && lo[c * 4] < 55 && std::abs(sum - 255) <= 2,
              "painting layer 7 puts it in the second map, and the eight weights still make one whole");
        TerrainComponent u(64, 64.0f);
        u.SetSplatRGBA(0, lo);
        u.SetSplatRGBA(4, hi);
        check(u.Splat() == t.Splat(), "the two RGBA maps load back into the same eight layers");
    }

    // ---- Non-destructive stamps and splines (0.9.24) ----
    {
        TerrainComponent t(64, 64.0f);
        for (int z = 0; z <= 64; ++z)
            for (int x = 0; x <= 64; ++x) t.SetHeightAt(x, z, 0.05f * x);   // a gentle slope
        const std::vector<float> ground = t.Heights();
        TerrainStamp hill;
        hill.shape = TerrainStamp::Hill; hill.x = -10; hill.z = 0; hill.radius = 10; hill.height = 6;
        t.MutableStamps().push_back(hill);
        rebuild_terrain_stack(t);
        const float at_hill = t.SampleHeightLocal(-10, 0);
        check(std::abs(at_hill - (ground[32 * 65 + 22] + 6.0f)) < 0.05f, "a hill stamp raises the ground by its height");
        check(std::abs(t.SampleHeightLocal(20, 20) - ground[52 * 65 + 52]) < 1e-5f, "it leaves the ground away from it alone");
        // Sculpt somewhere else by hand, then move the hill.
        t.SetHeightAt(55, 55, t.HeightAt(55, 55) + 3.0f);
        t.MarkDirty();
        t.MutableStamps()[0].x = 10;
        rebuild_terrain_stack(t);
        check(std::abs(t.HeightAt(22, 32) - ground[32 * 65 + 22]) < 1e-4f, "moving a stamp gives back the ground it left");
        check(std::abs(t.HeightAt(55, 55) - (ground[55 * 65 + 55] + 3.0f)) < 1e-4f, "sculpting done since is kept");
        check(t.SampleHeightLocal(10, 0) > ground[32 * 65 + 42] + 5.5f, "the hill is where it was moved");
        // Sculpt on top of the hill: kept when the hill grows.
        t.SetHeightAt(42, 32, t.HeightAt(42, 32) + 1.0f);
        t.MutableStamps()[0].height = 8;
        rebuild_terrain_stack(t);
        check(std::abs(t.HeightAt(42, 32) - (ground[32 * 65 + 42] + 8.0f + 1.0f)) < 0.05f,
              "an edit made on top of a stamp rides on it when the stamp changes");
        // A road flattens to its own height; deleting everything restores the ground and the edits.
        TerrainSpline road;
        road.kind = TerrainSpline::Road; road.shoulder = 3; road.paint_layer = 2;
        road.points = {glm::vec4(-30, -20, 0.5f, 2), glm::vec4(30, -20, 0.5f, 2)};
        t.MutableSplines().push_back(road);
        rebuild_terrain_stack(t);
        check(std::abs(t.SampleHeightLocal(25, -20) - 0.5f) < 1e-4f, "a road brings the ground to its height");
        const int sr = t.SplatResolution();
        const int px = static_cast<int>((25.0f + 32.0f) / 64.0f * sr), pz = static_cast<int>((-20.0f + 32.0f) / 64.0f * sr);
        check(t.SplatRGBA(0)[(static_cast<size_t>(pz) * sr + px) * 4 + 2] > 240, "a road paints its layer along it");
        t.MutableStamps().clear();
        t.MutableSplines().clear();
        rebuild_terrain_stack(t);
        bool same = true;
        for (int z = 0; z <= 64; ++z)
            for (int x = 0; x <= 64; ++x) {
                float want = ground[z * 65 + x] + ((x == 55 && z == 55) || (x == 42 && z == 32) ? (x == 55 ? 3.0f : 1.0f) : 0.0f);
                if (std::abs(t.HeightAt(x, z) - want) > 1e-4f) same = false;
            }
        check(same && t.StackBaseHeights().empty(), "deleting every stamp gives back the ground plus the hand edits, and frees the copy");
        check(t.SplatRGBA(0)[(static_cast<size_t>(pz) * sr + px) * 4 + 2] < 5, "and the road's paint is gone");
        // Scene lines and the sidecar round-trip.
        TerrainStamp m; m.shape = TerrainStamp::Mountain; m.x = 1234.5678f; m.seed = 77; m.paint_layer = 5; m.name = "Big, one";
        TerrainStamp m2;
        check(stamp_from_line(stamp_to_line(m), m2) && m2.shape == m.shape && m2.x == m.x && m2.seed == 77 &&
                  m2.paint_layer == 5 && m2.name == m.name, "a stamp writes and reads back as a scene line");
        TerrainSpline r2;
        road.name = "North road";
        check(spline_from_line(spline_to_line(road), r2) && r2.points.size() == 2 && r2.points[1] == road.points[1] &&
                  r2.paint_layer == 2 && r2.name == road.name, "a spline writes and reads back as a scene line");
        t.MutableStamps().push_back(hill);
        rebuild_terrain_stack(t);
        const std::string side = stack_file(t);
        TerrainComponent u(64, 64.0f);
        u.MutableHeights() = t.Heights();
        u.MutableStamps() = t.Stamps();
        std::istringstream beneath(side);
        check(read_stack_file(u, beneath) && u.StackBaseHeights() == t.StackBaseHeights() && !rebuild_terrain_stack(u),
              "the ground under the stamps loads back, and nothing is rebuilt on load");
        u.MutableStamps().clear(); rebuild_terrain_stack(u);
        check(std::abs(u.HeightAt(22, 32) - ground[32 * 65 + 22]) < 1e-4f, "a loaded stamp still lifts off cleanly");
        // Another number of cells, and another size: the same ground, with its holes.
        {
            const auto hilly = [](double x, double z) { return static_cast<float>(3.0 * std::sin(x * 7.0) + 2.0 * z); };
            const auto made = [&](int cells) {
                TerrainComponent v(cells, 64.0f);
                for (int z = 0; z <= cells; ++z) for (int x = 0; x <= cells; ++x) v.SetHeightAt(x, z, hilly(double(x) / cells, double(z) / cells));
                v.SetHole(cells / 4, cells / 2, true);
                return v;
            };
            TerrainComponent v = made(64);
            const std::vector<float> was = v.Heights();
            refit_terrain(v, 256, 64.0f);
            bool kept = v.Heights().size() == 257u * 257u, straight = kept;
            for (int z = 0; kept && z <= 64; ++z) for (int x = 0; x <= 64; ++x) kept = kept && v.HeightAt(4 * x, 4 * z) == was[static_cast<size_t>(z) * 65 + x];
            for (int x = 0; straight && x < 256; ++x) straight = std::abs(v.HeightAt(x, 7) - (v.HeightAt(x / 4 * 4, 7) * (4 - x % 4) + v.HeightAt(x / 4 * 4 + 4, 7) * (x % 4)) / 4.0f) < 1e-5f;
            check(kept && straight, "four times the cells: every height there was is still there, and between them it is straight");
            int holes = 0;
            for (int z = 0; z < 256; ++z) for (int x = 0; x < 256; ++x) if (v.HasHole(x, z)) { ++holes; if (x / 4 != 16 || z / 4 != 32) holes += 1000; }
            check(holes == 16, "and the hole is as large as it was");
            refit_terrain(v, 64, 64.0f);
            check(v.Heights() == was && v.HasHole(16, 32), "back to as many as before it is the ground from before");
            refit_terrain(v, 64, 640.0f);
            check(v.Heights() == was && std::abs(v.SampleHeightLocal(-160.0f, 0.0f) - hilly(0.25, 0.5)) < 1e-3f, "ten times as long, it is stretched");
            refit_terrain(v, 100, 64.0f);
            double worst = 0.0;
            for (int z = 0; z <= 100; ++z) for (int x = 0; x <= 100; ++x) worst = std::max(worst, std::abs(double(v.HeightAt(x, z)) - hilly(x / 100.0, z / 100.0)));
            check(worst < 0.02, "a number of cells that does not divide it: nowhere more than 2 cm off");
        }
        // Stamps stand where they are in metres, on the ground as it lies then, and hand edits stay.
        {
            TerrainComponent v(64, 64.0f);
            v.MutableStamps().push_back(hill);
            rebuild_terrain_stack(v);
            v.SetHeightAt(60, 60, 5.0f);
            refit_terrain(v, 128, 64.0f);
            rebuild_terrain_stack(v);
            check(std::abs(v.SampleHeightLocal(hill.x, hill.z) - hill.height) < 0.3f && std::abs(v.HeightAt(120, 120) - 5.0f) < 1e-4f, "with more cells a stamp is as high as it was, and so is what was sculpted");
            v.MutableStamps().clear();
            rebuild_terrain_stack(v);
            check(std::abs(v.SampleHeightLocal(hill.x, hill.z)) < 1e-4f && std::abs(v.HeightAt(120, 120) - 5.0f) < 1e-4f, "and comes off again");
        }
        // Resize() makes the ground flat, and what stood on the old one stands on the new one.
        for (const int cells : {64, 128}) {
            TerrainComponent v(64, 64.0f);
            v.SetHeightAt(50, 50, 4.0f);
            v.MutableStamps().push_back(hill);
            rebuild_terrain_stack(v);
            v.Resize(cells, 128.0f);
            rebuild_terrain_stack(v);
            check(std::abs(v.SampleHeightLocal(hill.x, hill.z) - hill.height) < 0.3f && std::abs(v.SampleHeightLocal(40, 40)) < 1e-4f,
                  cells == 64 ? "after another size a stamp stands on the new ground" : "after another resolution too");
            v.MutableStamps().clear();
            rebuild_terrain_stack(v);
            check(std::all_of(v.Heights().begin(), v.Heights().end(), [](float h) { return h == 0.0f; }), "without it that is flat");
        }
        TerrainStamp cr; cr.shape = TerrainStamp::Crater; cr.radius = 12; cr.height = 5;
        TerrainStamp mt; mt.shape = TerrainStamp::Mountain; mt.radius = 12; mt.height = 20;
        float d0, w0, d1, w1, d2, w2;
        stamp_at(cr, 0, 0, d0, w0); stamp_at(cr, 8.6f, 0, d1, w1); stamp_at(mt, 0.5f, 0.5f, d2, w2);
        check(d0 < -4.0f && d1 > 0.5f && d2 > 10.0f, "a crater sinks with a raised rim; a mountain stands tall");
    }

    stamps_like_everywhere();

    // A river as it shows (water_shape.h, 0.9.27): what the renderer draws and
    // what play swims in -- the same water.
    {
        namespace sw = schizo::scene::water;
        sw::WaterSet set;
        std::vector<sw::RiverIn> rs(1);
        rs[0].flow_speed = 1.0f;
        for (int i = 0; i <= 20; ++i) rs[0].path.push_back(glm::vec4(i * 2.0f, 10.0f, 0.0f, 2.0f));
        auto links = sw::link_rivers(set, rs);
        sw::ShapedRiver r = sw::shape_river(set, rs, 0, links[0]);
        sw::RiverHit h;
        check(!r.joined_end && !r.joined_start && r.path.size() == 21, "a river on dry land keeps its points");
        check(sw::river_at(r, glm::vec2(20.0f, 1.5f), h) && std::abs(h.level - 10.0f) < 1e-3f &&
              std::abs(h.flow.x - 0.6f) < 1e-3f && std::abs(h.flow.y) < 1e-3f,
              "mid-river: its level, and a flat river's current downstream");
        check(!sw::river_at(r, glm::vec2(39.5f, 1.5f), h) && sw::river_at(r, glm::vec2(39.5f, 0.0f), h),
              "a free end narrows to a tip");
        check(!sw::river_at(r, glm::vec2(20.0f, 2.5f), h), "no water beside the river");

        // Down a rapid it runs faster.
        std::vector<sw::RiverIn> rp(1);
        for (int i = 0; i <= 20; ++i) rp[0].path.push_back(glm::vec4(i * 2.0f, 10.0f - i * 0.4f, 0.0f, 2.0f));
        sw::ShapedRiver q = sw::shape_river(set, rp, 0, sw::link_rivers(set, rp)[0]);
        check(sw::river_at(q, glm::vec2(20.0f, 0.0f), h) && h.flow.x > 2.0f, "a rapid runs faster");

        // Into a lake: the end eases to the lake's level and runs on into it.
        set.still.push_back({glm::vec3(60.0f, 9.5f, 0.0f), glm::vec2(30.0f, 30.0f), 0, 0, {}});
        std::vector<sw::RiverIn> rl(1);
        for (int i = 0; i <= 25; ++i) rl[0].path.push_back(glm::vec4(i * 2.0f, 10.0f - i * 0.016f, 0.0f, 2.0f));
        sw::ShapedRiver l = sw::shape_river(set, rl, 0, sw::link_rivers(set, rl)[0]);
        check(l.joined_end && l.path.size() > 26 && l.path.back().x > 52.0f, "a river into a lake runs on into it");
        check(sw::river_at(l, glm::vec2(50.0f, 0.0f), h) && std::abs(h.level - 9.48f) < 0.01f &&
              h.flow.x < 0.3f, "at the mouth: the lake's level, and the lake's slow drift");
        check(sw::river_at(l, glm::vec2(20.0f, 0.0f), h) && h.flow.x > 0.5f, "upstream: still its own current");

        // With ground: open water above dry land is no water to join.
        set.ground = [](float, float, float& g) { g = 20.0f; return true; };
        sw::ShapedRiver d = sw::shape_river(set, rl, 0, sw::link_rivers(set, rl)[0]);
        check(!d.joined_end, "open water over higher ground is not joined");

        // The water map (W2.0): the lake takes on the river where it runs in.
        sw::WaterMap m = sw::build_water_map({l}, {sw::RiverLook{glm::vec3(0.1f, 0.2f, 0.3f), 4.0f, glm::vec3(0.5f), 2.0f}});
        auto at = [&](float x, float z) {
            const int ix = static_cast<int>((x - m.origin.x) / m.extent.x * sw::WaterMap::kSize);
            const int iz = static_cast<int>((z - m.origin.y) / m.extent.y * sw::WaterMap::kSize);
            if (ix < 0 || iz < 0 || ix >= sw::WaterMap::kSize || iz >= sw::WaterMap::kSize) return glm::vec4(0.0f);
            return m.a[static_cast<size_t>(iz) * sw::WaterMap::kSize + ix];
        };
        const glm::vec4 mouth = at(49.0f, 0.0f), past = at(l.path.back().x - 0.5f, 0.0f), side = at(49.0f, 1.9f);
        check(!m.empty() && mouth.w > 0.95f && mouth.y / mouth.w > 0.0f,
              "water map: all river at the mouth, with its current");
        check(past.w < 0.2f && side.w < mouth.w && at(49.0f, 6.0f).w == 0.0f,
              "water map: it fades out past the end and towards its banks, none beside");
        check(sw::build_water_map({r}, {}).empty(), "water map: a river joining nothing leaves it empty");
    }

    // The water field (W2.1-W2.5): every body in one grid.
    {
        namespace sw = schizo::scene::water;
        sw::WaterSet set;
        set.ground = [](float, float, float& g) { g = 0.0f; return true; };   // flat ground at 0
        // Two open waters overlapping in x 0..20: B is higher, A has priority.
        set.still.push_back({glm::vec3(-10.0f, 2.0f, 0.0f), glm::vec2(40.0f, 40.0f), 0, 0, {}, 1});   // A
        set.still.push_back({glm::vec3(10.0f, 3.0f, 0.0f), glm::vec2(40.0f, 40.0f), 0, 0, {}, 0});    // B
        const glm::vec4 rect(-40.0f, -30.0f, 40.0f, 30.0f);
        sw::WaterField f = sw::build_water_field(set, {}, rect);
        auto I = [&](float x, float z) { return static_cast<size_t>(f.index(glm::vec2(x, z))); };
        check(f.body[I(0.0f, 0.0f)] == 1 && f.body[I(25.0f, 0.0f)] == 2 && f.body[I(-35.0f, 25.0f)] == 0,
              "water field: the higher priority is the water where two overlap");
        set.still[0].priority = 0;
        f = sw::build_water_field(set, {}, rect);
        check(f.body[I(0.0f, 0.0f)] == 2 && std::abs(f.level[I(0.0f, 0.0f)] - 3.0f) < 1e-4f,
              "water field: equal priority, the higher surface");
        check(std::abs(f.depth[I(25.0f, 0.0f)] - 3.0f) < 1e-3f && f.shore[I(5.0f, 0.0f)] > 15.0f &&
              f.shore[I(29.0f, 0.0f)] < 2.0f, "water field: depth over the ground, distance to the shore");
        // Dry ground 5 m off B's edge (z 20): how far to the water and its level (W3.4).
        check(f.land[I(25.0f, 25.0f)] > 4.0f && f.land[I(25.0f, 25.0f)] < 6.0f &&
              std::abs(f.near_level[I(25.0f, 25.0f)] - 3.0f) < 1e-4f && f.land[I(25.0f, 0.0f)] == 0.0f,
              "water field: on land, the distance to the nearest water and its level");

        // A lake with a river in at the west and out at the east: its current runs east.
        sw::WaterSet lk;
        lk.ground = [](float, float, float& g) { g = 0.0f; return true; };
        lk.still.push_back({glm::vec3(0.0f, 5.0f, 0.0f), glm::vec2(30.0f, 20.0f), 0, 0, {}, 0});
        std::vector<sw::RiverIn> rv(2);
        for (int i = 0; i <= 10; ++i) rv[0].path.push_back(glm::vec4(-40.0f + i * 3.0f, 5.5f - i * 0.05f, 0.0f, 2.0f));   // in
        for (int i = 0; i <= 10; ++i) rv[1].path.push_back(glm::vec4(10.0f + i * 3.0f, 5.0f - i * 0.05f, 0.0f, 2.0f));    // out
        lk.ground = [](float x, float, float& g) { g = std::abs(x) < 15.0f ? 0.0f : 6.0f; return true; };
        const auto lks = sw::link_rivers(lk, rv);
        std::vector<sw::ShapedRiver> sh = {sw::shape_river(lk, rv, 0, lks[0]), sw::shape_river(lk, rv, 1, lks[1])};
        check(sh[0].joined_end && sh[1].joined_start, "a river into the lake and one out of it join it");
        sw::WaterField lf = sw::build_water_field(lk, sh, glm::vec4(-45.0f, -15.0f, 45.0f, 15.0f));
        const long c = lf.index(glm::vec2(0.0f, 0.0f));
        check(c >= 0 && lf.flow[static_cast<size_t>(c)].x > 0.05f && std::abs(lf.flow[static_cast<size_t>(c)].y) < lf.flow[static_cast<size_t>(c)].x,
              "lake current: from the river in to the river out");

        // The fine level (0.9.76): on a map of 16 km a texel of the field is 32 m.
        {
            const glm::vec4 all(-8192.0f, -8192.0f, 8192.0f, 8192.0f);
            const glm::vec4 at = sw::fine_water_rect(all, {1000.0f, 20.0f}, glm::vec4(0.0f));
            check(at.z - at.x == 512.0f && at.x <= 1000.0f - 200.0f && at.z >= 1000.0f + 200.0f && at.y <= -200.0f && at.w >= 200.0f,
                  "fine water: 512 m round the eye");
            check(sw::fine_water_rect(all, {1050.0f, 60.0f}, at) == at && sw::fine_water_rect(all, {1150.0f, 20.0f}, at) != at,
                  "fine water: it stays for a few steps, and follows a long way");
            const glm::vec4 corner = sw::fine_water_rect(all, {9000.0f, -9000.0f}, glm::vec4(0.0f));
            check(corner == glm::vec4(7680.0f, -8192.0f, 8192.0f, -7680.0f), "fine water: never past the edge");
            check(sw::fine_water_rect({0.0f, 0.0f, 512.0f, 512.0f}, {9.0f, 9.0f}, at) == glm::vec4(0.0f), "fine water: none on a small map");

            // A pond of 12 m, and a lake of 600 m of which the part has one shore.
            sw::WaterSet big;
            big.ground = [](float, float, float& g) { g = 0.0f; return true; };
            big.still.push_back({glm::vec3(1003.0f, 2.0f, 3.0f), glm::vec2(12.0f, 12.0f), 0, 0, {}, 0});
            big.still.push_back({glm::vec3(1400.0f, 3.0f, 0.0f), glm::vec2(600.0f, 600.0f), 0, 0, {}, 0});
            sw::WaterField over = sw::build_water_field(big, {}, all);
            for (size_t i = 0; i < over.flow.size(); ++i) if (over.body[i] == 2) over.flow[i] = {0.2f, 0.1f};   // as rivers would
            const sw::WaterField fine = sw::build_water_field(big, {}, at, {}, {}, &over);
            size_t coarse_pond = 0, fine_pond = 0;
            for (const auto b : over.body) coarse_pond += b == 1;
            for (const auto b : fine.body) fine_pond += b == 1;
            check(coarse_pond <= 1 && fine_pond > 130 && fine_pond < 160, "fine water: a pond that falls between the other one's points has its shape");
            const auto I = [&](float x, float z) { return static_cast<size_t>(fine.index({x, z})); };
            check(std::abs(fine.shore[I(1110.0f, 0.0f)] - 10.0f) < 1.5f, "fine water: the shore to the metre");
            check(fine.shore[I(at.z - 3.0f, 0.0f)] > 80.0f, "fine water: its own edge is no shore");
            check(glm::distance(fine.flow[I(1150.0f, 0.0f)], glm::vec2(0.2f, 0.1f)) < 1e-4f && fine.flow[I(1003.0f, 3.0f)] == glm::vec2(0.0f),
                  "fine water: a lake's current is the whole lake's");
            check(std::abs(fine.near_level[I(1050.0f, 100.0f)] - 3.0f) < 1e-4f && std::abs(fine.near_level[I(1015.0f, 3.0f)] - 2.0f) < 1e-4f,
                  "fine water: on land, the level of the nearest");

            // The map's part: none of it where no river runs in.
            const glm::vec4 here(-100.0f, -256.0f, 412.0f, 256.0f), there(4000.0f, 4000.0f, 4512.0f, 4512.0f);
            check(sw::build_water_map(sh, {}, &there).empty() && sw::build_water_map(sh, {}, &here).extent == glm::vec2(512.0f),
                  "fine water: the map's part covers the same, and is empty where no river runs in");
        }

        // Joining water with the tools (W4.1): an end 2 m short of the lake
        // (x 15..) goes 1 m into it; 2 m short of the out-river's side, into
        // that river; 6 m off, nothing (reach 3 m).
        auto sn = sw::snap_to_water(lk, {rv[1]}, glm::vec2(-17.0f, 2.0f), 3.0f, 1.0f);
        check(sn.hit && sn.still == 0 && std::abs(sn.gap - 2.0f) < 0.3f && sn.point.x > -15.0f && sn.point.x < -13.5f &&
                  std::abs(sn.level - 5.0f) < 1e-4f,
              "snap: an end 2 m short of a lake goes into it, at its level");
        sn = sw::snap_to_water(lk, {rv[1]}, glm::vec2(25.0f, 4.0f), 3.0f, 1.0f);
        check(sn.hit && sn.river == 0 && std::abs(sn.gap - 2.0f) < 0.05f && std::abs(sn.point.y - 1.0f) < 0.05f,
              "snap: an end 2 m off a river's side goes 1 m inside its edge");
        check(!sw::snap_to_water(lk, {rv[1]}, glm::vec2(-21.0f, 8.0f), 3.0f, 1.0f).hit, "snap: too far, nothing");
        // Levels (x, z, level, w): a river ending under the lake's level 5 is
        // raised to it at its end; one leaving the lake never stands above it.
        std::vector<glm::vec4> mp = {{0, 0, 8.0f, 1}, {1, 0, 6.0f, 1}, {2, 0, 4.0f, 1}, {3, 0, 3.0f, 1}};
        sw::match_river_ends(mp, std::numeric_limits<float>::quiet_NaN(), 5.0f);
        check(mp[0].z == 8.0f && mp[1].z == 6.0f && mp[2].z == 5.0f && mp[3].z == 5.0f, "match: an end below the lake rises to it");
        mp = {{0, 0, 7.0f, 1}, {1, 0, 6.0f, 1}, {2, 0, 4.0f, 1}};
        sw::match_river_ends(mp, 5.0f, std::numeric_limits<float>::quiet_NaN());
        check(mp[0].z == 5.0f && mp[1].z == 5.0f && mp[2].z == 4.0f, "match: a start above the lake comes down to it");
        mp = {{0, 0, 4.0f, 1}, {1, 0, 3.5f, 1}};
        sw::match_river_ends(mp, 5.0f, std::numeric_limits<float>::quiet_NaN());
        check(mp[0].z == 5.0f && mp[1].z == 3.5f, "match: a start below the lake leaves at its level");
        // A start handle dragged into the lake (x < -15, floor 0, level 5; land
        // 6): the points in it take its level, not the floor less the sink.
        {
            std::vector<glm::vec4> dp;
            std::vector<float> gr, mv;
            for (int i = 0; i < 10; ++i) {
                const float x = -20.0f + i * 2.0f;
                dp.push_back(glm::vec4(x, 0.0f, 5.6f - i * 0.05f, 1.0f));
                gr.push_back(x < -15.0f ? 0.0f : 6.0f);
                mv.push_back(i < 5 ? 1.0f : 0.0f);
            }
            sw::InWater in_lake = [](const glm::vec2& q) { return q.x < -15.0f; };
            sw::settle_river_levels(dp, gr, mv, 0.45f, 5.0f, in_lake, std::numeric_limits<float>::quiet_NaN(), {});
            bool ok = dp[0].z == 5.0f && dp[2].z == 5.0f;
            for (size_t i = 1; i < dp.size(); ++i) ok = ok && dp[i].z <= dp[i - 1].z && dp[i].z > 4.5f;
            check(ok, "settle: a start dragged into a lake stays at its level, never sunk to the floor");
        }

        // Path edits (W4.2). Points (x, z, level, half width).
        {
            const std::vector<glm::vec4> rp = {{0, 0, 10, 1}, {2, 0, 9, 1}, {4, 0, 8, 1}};
            float drop = 1.0f;
            const auto fl = sw::flip_river(rp, &drop);
            check(fl.front().x == 4.0f && fl.back().x == 0.0f && fl[1].z == 8.0f && fl[2].z == 8.0f && drop == 0.0f,
                  "flip: turned round; uphill it stands level at its lowest");
            auto g6 = [](const glm::vec2&) { return 6.0f; };
            auto ex = sw::extend_river(rp, glm::vec2(10, 0), false, 2.0f, g6, 0.5f);
            check(ex.size() == 6 && ex.back().x == 10.0f && ex.back().z == 5.5f && ex[3].z <= ex[2].z,
                  "extend: on from the end, the level falls to the ground less the sink");
            auto g20 = [](const glm::vec2&) { return 20.0f; };
            ex = sw::extend_river(rp, glm::vec2(-4, 0), true, 2.0f, g20, 0.5f);
            bool down = true;
            for (size_t i = 1; i < ex.size(); ++i) down = down && ex[i].z <= ex[i - 1].z;
            check(ex.size() == 5 && ex.front().x == -4.0f && ex.front().z == 19.5f && down,
                  "extend: back from the start, uphill, never rising downstream");
            const auto sp = sw::split_river(rp, 1);
            check(sp.first.size() == 2 && sp.second.size() == 2 && sp.first.back() == sp.second.front() &&
                      sw::split_river(rp, 0).first.empty() && sw::split_river(rp, 2).first.empty(),
                  "split: two rivers sharing the point; never at an end");
            const std::vector<glm::vec4> nb = {{4.3f, 0, 8.5f, 1}, {6, 0, 7, 1}, {8, 0, 6, 1}};
            const auto mg = sw::merge_rivers(rp, nb);
            check(sw::runs_into_start(rp, nb) && !sw::runs_into_start(nb, rp) && mg.size() == 5 && mg[3].x == 6.0f &&
                      mg[3].z == 7.0f && mg.back().z == 6.0f,
                  "merge: a river ending where another starts becomes one");
        }

        // Settle water (W4.6): a channel 40 m long (x -20..20), 8 m wide, 1 m
        // deep, held at 10.2 where it comes in and 9.8 where it goes out, with
        // a rock standing out of it in the middle: the water goes round.
        {
            sw::WaterField cf;
            cf.origin = glm::vec2(-102.4f, -102.4f);
            cf.extent = glm::vec2(204.8f);   // 0.4 m texels
            const size_t cn = static_cast<size_t>(sw::WaterField::kSize) * sw::WaterField::kSize;
            cf.level.assign(cn, -1e30f); cf.flow.assign(cn, glm::vec2(0.0f)); cf.body.assign(cn, 0);
            cf.river.assign(cn, 0); cf.depth.assign(cn, 0.0f); cf.shore.assign(cn, 0.0f);
            const glm::vec2 tx = cf.texel();
            for (int z = 0; z < sw::WaterField::kSize; ++z)
                for (int x = 0; x < sw::WaterField::kSize; ++x) {
                    const glm::vec2 p = cf.origin + (glm::vec2(x, z) + 0.5f) * tx;
                    if (std::abs(p.x) > 22.0f || std::abs(p.y) > 4.0f) continue;
                    const size_t i = static_cast<size_t>(z) * sw::WaterField::kSize + x;
                    cf.level[i] = 10.0f;
                    cf.depth[i] = glm::length(p) < 1.5f ? 0.0f : 1.0f;   // the rock: dry
                }
            const std::vector<sw::SettleHead> heads = {{glm::vec2(-21.0f, 0.0f), 5.0f, 10.2f},
                                                       {glm::vec2(21.0f, 0.0f), 5.0f, 9.8f}};
            const sw::SettledFlow st = sw::settle_water(cf, heads, {});
            glm::vec2 v_up(0.0f), v_side(0.0f), v_rock(0.0f), v_before(0.0f);
            const bool got = st.at(glm::vec2(-10.0f, 2.8f), v_up) && st.at(glm::vec2(0.0f, 2.8f), v_side) &&
                             st.at(glm::vec2(-2.2f, 1.0f), v_before);
            check(got && !st.at(glm::vec2(0.0f, 0.0f), v_rock) && st.cells > 1000,
                  "settle: the water moves everywhere but on the rock");
            bool down = true, finite = true;
            for (const glm::vec2& v : st.flow) {
                if (std::isnan(v.x)) continue;
                finite = finite && std::isfinite(v.x) && std::isfinite(v.y);
                down = down && v.x > -0.02f;
            }
            check(finite && down && v_up.x > 0.05f, "settle: it runs downstream everywhere");
            check(v_side.x > v_up.x * 1.15f, "settle: faster beside the rock than upstream");
            check(v_before.y > 0.01f, "settle: just before the rock it turns aside");
            // A river flipped after Settle: its drawn current runs +x, the bake
            // -x. The field keeps the drawn one there (and takes a bake that
            // runs across it, an eddy).
            {
                sw::WaterSet fs;
                fs.ground = [](float, float, float& g) { g = 0.0f; return true; };
                std::vector<sw::RiverIn> fr(1);
                for (int i = 0; i <= 10; ++i) fr[0].path.push_back(glm::vec4(-20.0f + i * 4.0f, 1.0f, 0.0f, 3.0f));
                fr[0].flow_speed = 1.5f;
                const auto fl = sw::link_rivers(fs, fr);
                const std::vector<sw::ShapedRiver> fsh = {sw::shape_river(fs, fr, 0, fl[0])};
                const glm::vec4 rr(-30.0f, -10.0f, 30.0f, 10.0f);
                const sw::WaterField back = sw::build_water_field(fs, fsh, rr, {},
                    [](const glm::vec2&, glm::vec2& v) { v = glm::vec2(-1.0f, 0.0f); return true; });
                const sw::WaterField across = sw::build_water_field(fs, fsh, rr, {},
                    [](const glm::vec2&, glm::vec2& v) { v = glm::vec2(0.2f, 0.8f); return true; });
                const long c0 = back.index(glm::vec2(0.0f, 0.0f));
                check(c0 >= 0 && back.river[static_cast<size_t>(c0)] && back.flow[static_cast<size_t>(c0)].x > 0.05f &&
                          !back.settled[static_cast<size_t>(c0)] && across.settled[static_cast<size_t>(c0)] &&
                          across.flow[static_cast<size_t>(c0)].y > 0.5f,
                      "settled: a bake running against the river (flipped since) gives way; one across it stays");
                // A map of 1 km is settled in cells of 2 m: a brook of 1.6 m across is not in them.
                std::vector<sw::RiverIn> two = fr;
                for (glm::vec4& q : two[0].path) { q.w = 0.8f; }
                two.push_back(fr[0]);
                for (glm::vec4& q : two[1].path) q.z += 40.0f;
                const auto tl = sw::link_rivers(fs, two);
                const std::vector<sw::ShapedRiver> tsh = {sw::shape_river(fs, two, 0, tl[0]), sw::shape_river(fs, two, 1, tl[1])};
                const sw::SettledAt aside = [](const glm::vec2&, glm::vec2& v) { v = glm::vec2(0.2f, 0.8f); return true; };
                const sw::WaterField whole = sw::build_water_field(fs, tsh, glm::vec4(-512.0f, -512.0f, 512.0f, 512.0f), {}, aside);
                const sw::WaterField near = sw::build_water_field(fs, tsh, glm::vec4(-256.0f, -256.0f, 256.0f, 256.0f), {}, aside, &whole);
                const auto i0 = static_cast<size_t>(near.index(glm::vec2(0.0f, 0.0f))), i1 = static_cast<size_t>(near.index(glm::vec2(0.0f, 40.0f)));
                check(near.river[i0] && !near.settled[i0] && near.flow[i0].x > 0.05f && std::abs(near.flow[i0].y) < 0.05f && near.river[i1] && near.settled[i1],
                      "settled: a brook narrower than two cells of the run keeps the current along its path, a river takes the run's");
            }
            std::printf("    (settle: %d steps, %zu cells, upstream %.2f m/s, beside the rock %.2f, aside %.2f)\n",
                        st.steps, st.cells, v_up.x, v_side.x, v_before.y);
        }
    }

    // Open water as morphing grids (W5.1): over 8 km, the camera 20 m up.
    {
        namespace sw = schizo::scene::water;
        sw::LodParams prm;
        const glm::vec3 cam(13.0f, 20.0f, -7.0f);
        const auto nodes = sw::select_water_lod(prm, glm::vec2(-4000.0f), glm::vec2(4000.0f), cam, 0.0f, 1.0f);
        // Every place covered once: the areas add up.
        double area = 0.0;
        int finest = 99, coarsest = -1;
        for (const auto& n : nodes) {
            area += static_cast<double>(n.size()) * n.size();
            finest = std::min(finest, n.level); coarsest = std::max(coarsest, n.level);
        }
        // Points over the 8 km: each in exactly one node.
        bool ok_area = true;
        for (int k = 0; k < 4000 && ok_area; ++k) {
            const glm::vec2 p(-3999.0f + std::fmod(k * 977.31f, 7998.0f), -3999.0f + std::fmod(k * 613.77f + k * k * 0.37f, 7998.0f));
            int in = 0;
            for (const auto& n : nodes)
                if (p.x >= n.origin.x && p.y >= n.origin.y && p.x < n.origin.x + n.size() && p.y < n.origin.y + n.size()) ++in;
            ok_area = in == 1;
        }
        (void)area;
        check(!nodes.empty() && finest == 0 && coarsest >= 6 && nodes.size() < 600 && ok_area,
              "water LOD: fine near the camera, coarse far, every place once");
        // Neighbours differ by one level at most, and where they differ the
        // fine side's edge vertices land on the coarse side's: no cracks.
        int jumps = 0, cracks = 0, edges = 0;
        for (size_t i = 0; i < nodes.size(); ++i)
            for (size_t j = 0; j < nodes.size(); ++j) {
                const auto& a = nodes[i];
                const auto& b = nodes[j];
                if (a.level >= b.level && i != j && !(a.level == b.level)) continue;
                if (a.level != b.level - 1) {
                    if (a.level < b.level - 1) {
                        // touching?
                        const glm::vec2 alo = a.origin, ahi = a.origin + glm::vec2(a.size());
                        const glm::vec2 blo = b.origin, bhi = b.origin + glm::vec2(b.size());
                        const bool touch = alo.x <= bhi.x + 1e-3f && blo.x <= ahi.x + 1e-3f && alo.y <= bhi.y + 1e-3f &&
                                           blo.y <= ahi.y + 1e-3f &&
                                           (std::min(ahi.x, bhi.x) - std::max(alo.x, blo.x) > 1e-3f ||
                                            std::min(ahi.y, bhi.y) - std::max(alo.y, blo.y) > 1e-3f);
                        if (touch) ++jumps;
                    }
                    continue;
                }
                // a is one level finer than b: the edges they share.
                for (int side = 0; side < 4; ++side) {
                    const float as = a.size(), bs = b.size();
                    bool shared = false;
                    if (side == 0) shared = std::abs(a.origin.x - (b.origin.x + bs)) < 1e-3f;   // a's west = b's east
                    if (side == 1) shared = std::abs(a.origin.x + as - b.origin.x) < 1e-3f;   // a's east = b's west
                    if (side == 2) shared = std::abs(a.origin.y - (b.origin.y + bs)) < 1e-3f;
                    if (side == 3) shared = std::abs(a.origin.y + as - b.origin.y) < 1e-3f;
                    if (!shared) continue;
                    const bool along_z = side < 2;
                    const float a0 = along_z ? a.origin.y : a.origin.x, b0 = along_z ? b.origin.y : b.origin.x;
                    if (a0 + as <= b0 + 1e-3f || b0 + bs <= a0 + 1e-3f) continue;   // only a corner
                    ++edges;
                    const int ga = side == 0 || side == 2 ? 0 : a.cells, gb = side == 0 || side == 2 ? b.cells : 0;
                    std::vector<glm::vec2> bv;
                    for (int k = 0; k <= b.cells; ++k)
                        bv.push_back(along_z ? sw::lod_vertex(b, gb, k, cam, 0.0f) : sw::lod_vertex(b, k, gb, cam, 0.0f));
                    for (int k = 0; k <= a.cells; ++k) {
                        const glm::vec2 v = along_z ? sw::lod_vertex(a, ga, k, cam, 0.0f) : sw::lod_vertex(a, k, ga, cam, 0.0f);
                        const float t = along_z ? v.y : v.x;
                        if (t < b0 - 1e-3f || t > b0 + bs + 1e-3f) continue;   // past b's edge
                        bool on = false;
                        for (const glm::vec2& w : bv) on = on || glm::length(v - w) < 1e-3f;
                        if (!on) ++cracks;
                    }
                }
            }
        check(jumps == 0, "water LOD: neighbours differ by one level at most");
        check(edges > 4 && cracks == 0, "water LOD: where levels meet, the fine edge lands on the coarse one (no cracks)");
        std::printf("    (water LOD: %zu nodes, levels %d-%d, %d level edges, %d cracks)\n", nodes.size(), finest, coarsest, edges, cracks);
        // Dry places and places out of view are left out.
        const auto wetonly = sw::select_water_lod(prm, glm::vec2(-4000.0f), glm::vec2(4000.0f), cam, 0.0f, 1.0f,
                                                  [](const glm::vec2& a, const glm::vec2&) { return a.x < 0.0f; });
        bool west = true;
        for (const auto& n : wetonly) west = west && n.origin.x < 0.0f;
        check(!wetonly.empty() && west && wetonly.size() < nodes.size(), "water LOD: no nodes where it is dry");
    }

    // ---- The sea's FFT waves (W5.2): the spectrum the GPU draws from ----------
    {
        namespace sw = schizo::scene::water;
        const sw::WaveSpectrum spec;
        const float us = spec.unit_scale();
        check(std::isfinite(us) && us > 0.0f, "water FFT: the spectrum holds energy (a finite unit scale)");
        // Along the wind, energy peaks at the JONSWAP peak frequency.
        const glm::vec2 wd(std::cos(spec.wind_dir), std::sin(spec.wind_dir));
        float best_k = 0.0f, best_e = 0.0f;
        for (float k = 0.005f; k < 5.0f; k *= 1.01f) {
            const float e = spec.energy(wd * k);
            if (e > best_e) { best_e = e; best_k = k; }
        }
        const float w_at = std::sqrt(9.81f * best_k);
        check(std::abs(w_at - spec.peak_omega()) < 0.15f * spec.peak_omega(), "water FFT: the energy peaks at the peak frequency");
        check(spec.energy(-wd * best_k) == 0.0f, "water FFT: no waves running upwind");
        // The cascades split the wavelengths between them, each band within what
        // its patch resolves.
        bool bands = spec.cut(0) == 0.0f;
        for (int c = 0; c < sw::WaveSpectrum::kCascades; ++c) {
            const float nyquist = 3.14159265f * sw::WaveSpectrum::kN / spec.patch[c];
            bands = bands && spec.cut(c) < spec.cut(c + 1) && (c + 1 == sw::WaveSpectrum::kCascades || spec.cut(c + 1) < nyquist);
        }
        check(bands, "water FFT: the three patches take one band of wavelengths each");
        std::printf("    (water FFT: peak at %.1f m waves, unit scale %.3g)\n", 6.2831853f / best_k, us);
    }

    // ---- Dry volumes (W6.2): where the water stays out ----------------------
    {
        namespace sw = schizo::scene::water;
        // A hull 4 x 2 x 10 m, turned 90 degrees (its length along x), at (10, 0, 5), scaled 2 along its own x.
        glm::mat4 m = glm::translate(glm::mat4(1.0f), glm::vec3(10.0f, 0.0f, 5.0f));
        m = glm::rotate(m, 1.5707963f, glm::vec3(0.0f, 1.0f, 0.0f));
        m = glm::scale(m, glm::vec3(2.0f, 1.0f, 1.0f));
        const sw::DryShape box = sw::make_dry_shape(m, glm::vec3(4.0f, 2.0f, 10.0f), false);
        const sw::DryShape ell = sw::make_dry_shape(m, glm::vec3(4.0f, 2.0f, 10.0f), true);
        // Turned: its 10 m length runs along world x, its 4 m (x2 = 8 m) width along z.
        check(sw::dry_contains(box, {14.5f, 0.0f, 5.0f}) && !sw::dry_contains(box, {15.5f, 0.0f, 5.0f}) &&
                  sw::dry_contains(box, {10.0f, 0.0f, 8.5f}) && !sw::dry_contains(box, {10.0f, 0.0f, 9.5f}) &&
                  sw::dry_contains(box, {10.0f, 0.9f, 5.0f}) && !sw::dry_contains(box, {10.0f, 1.1f, 5.0f}),
              "dry volume: a turned, scaled box holds what it covers and not past its faces");
        check(sw::dry_contains(ell, {10.0f, 0.0f, 5.0f}) && sw::dry_contains(ell, {14.5f, 0.0f, 5.0f}) &&
                  !sw::dry_contains(ell, {14.0f, 0.0f, 8.0f}) && sw::dry_contains(box, {14.0f, 0.0f, 8.0f}),
              "dry volume: an ellipsoid leaves the box's corners wet");
    }

    if (g_fail) {
        std::printf("terrainbrush_check: %d FAILED, %d passed\n", g_fail, g_pass);
        return 1;
    }
    std::printf("terrainbrush_check: ALL OK (%d checks)\n", g_pass);
    return 0;
}
