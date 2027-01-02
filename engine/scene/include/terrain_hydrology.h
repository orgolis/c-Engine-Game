#pragma once
// ============================================================================
// terrain_hydrology -- where water goes when it is let out on a terrain.
//
// Water starts at a spring and runs down the steepest way. Where it reaches a
// hollow with no way down, the hollow fills: a lake, up to the lowest point
// of its rim, and the water goes on from there. It ends at the edge of the
// terrain, at the sea (the terrain's own water level), or when it has run out
// of steps.
//
// The result is a description (a river as points going downhill, lakes as a
// level and an extent). More functions turn it into something to see:
// carve_river() cuts the river's bed into the heightmap; river_paths() gives
// each stretch of river as ONE continuous surface -- a smoothed path whose
// level falls with the bed -- and river_surfaces() the older chain of flat
// surfaces (each a little lower than the one before, which read as steps).
// A surface only shows where the ground is below it, so water in a carved
// bed shows in the bed, and a lake's surface shows as the lake, whatever its
// outline is.
//
// All positions are LOCAL to the terrain; heights are world heights relative
// to the terrain's origin (stored height times height scale).
// Checked by tools/terrainbrush_check.
// ============================================================================

#include "terrain_component.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <utility>
#include <vector>

namespace schizo::scene {

struct WaterRun {
    struct Point {
        float x = 0.0f, z = 0.0f;   // local position
        float bed = 0.0f;           // ground height there
    };
    struct Lake {
        float level = 0.0f;                        // its surface
        float min_x = 0.0f, min_z = 0.0f, max_x = 0.0f, max_z = 0.0f;
        float deepest_x = 0.0f, deepest_z = 0.0f;  // where it is deepest
        int   cells = 0;
        std::vector<int> cell_index;               // the terrain vertices under it (z * n + x)
        size_t at_river = 0;                       // river points before it (downstream order)
    };
    std::vector<Point> river;        // downhill order; a lake's stretch is skipped
    std::vector<size_t> breaks;      // indices into `river` where a new stretch starts (after a lake)
    std::vector<Lake>  lakes;
    bool reached_edge = false;
    bool reached_sea = false;
};

struct HydrologySettings {
    bool  has_sea = false;
    float sea_level = 0.0f;
    int   max_steps = 20000;
    float max_lake_fraction = 0.35f;   // a lake that would cover more of the terrain than this ends the run
    /// Above 0, water is routed over the land with every hollow filled to
    /// its rim (and a hair of slope toward the way out), so a river runs on
    /// to the edge or the sea in one go instead of zigzagging between
    /// hollows. Where the hollow under it is deeper than this the river
    /// widens into a lake at the rim's level; shallower, it cuts through
    /// (carving makes the trench). 0: every hollow fills, as it is reached.
    float breach_depth = 0.0f;
};

inline WaterRun trace_water_routed(const TerrainComponent& tc, float lx, float lz, const HydrologySettings& hs);

/// Follow water from a spring at (lx, lz).
inline WaterRun trace_water(const TerrainComponent& tc, float lx, float lz, const HydrologySettings& hs = {}) {
    if (hs.breach_depth > 0.0f) return trace_water_routed(tc, lx, lz, hs);
    WaterRun    run;
    const int   res = tc.GetResolution(), n = tc.VertsPerSide();
    const float half = tc.GetSize() * 0.5f, cell = tc.CellSize(), scale = tc.GetHeightScale();
    const std::vector<float>& H = tc.Heights();
    // The ground as the water sees it: a lake it has filled is a flat surface
    // at the lake's level, so water that leaves a lake cannot run back into it.
    std::vector<float> eff(H.size());
    for (size_t i = 0; i < H.size(); ++i) eff[i] = H[i] * scale;
    auto h = [&](int x, int z) { return eff[static_cast<size_t>(z) * n + x]; };
    auto wx = [&](int x) { return -half + x * cell; };
    auto on_edge = [&](int x, int z) { return x <= 0 || z <= 0 || x >= res || z >= res; };

    int cx = std::clamp(static_cast<int>(std::lround((lx + half) / cell)), 0, res);
    int cz = std::clamp(static_cast<int>(std::lround((lz + half) / cell)), 0, res);
    std::vector<uint8_t> in_lake(H.size(), 0);
    run.river.push_back({wx(cx), wx(cz), h(cx, cz)});
    const int max_lake = std::max(8, static_cast<int>(hs.max_lake_fraction * static_cast<float>(H.size())));

    for (int step = 0; step < hs.max_steps; ++step) {
        if (hs.has_sea && h(cx, cz) <= hs.sea_level) {
            run.reached_sea = true;
            break;
        }
        if (on_edge(cx, cz)) {
            run.reached_edge = true;
            break;
        }
        // The steepest way down among the eight neighbours.
        int   bx = cx, bz = cz;
        float best = 0.0f;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                if (!dx && !dz) continue;
                const int   x = cx + dx, z = cz + dz;
                const float drop = (h(cx, cz) - h(x, z)) / ((dx && dz) ? 1.41421356f : 1.0f);
                if (drop > best) {
                    best = drop;
                    bx = x;
                    bz = z;
                }
            }
        if (best > 1e-6f) {
            cx = bx;
            cz = bz;
            run.river.push_back({wx(cx), wx(cz), h(cx, cz)});
            continue;
        }

        // A hollow. Fill it from its lowest point outward, always taking the
        // lowest ground on the shore next, until ground LOWER than the water
        // has been reached: that is over the rim, and the water runs on there.
        using Item = std::pair<float, int>;   // height, vertex index
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> shore;
        std::vector<uint8_t> seen(H.size(), 0);
        std::vector<int>     filled;
        const int start = cz * n + cx;
        shore.push({h(cx, cz), start});
        seen[static_cast<size_t>(start)] = 1;
        float level = h(cx, cz);
        int   out_x = -1, out_z = -1;
        bool  off_edge = false;
        while (!shore.empty()) {
            const Item it = shore.top();
            shore.pop();
            const int x = it.second % n, z = it.second / n;
            if (it.first < level - 1e-6f) {   // lower than the lake: the way out
                out_x = x;
                out_z = z;
                break;
            }
            level = it.first;
            filled.push_back(it.second);
            if (on_edge(x, z)) {              // the lake reaches the edge of the world and runs off it
                off_edge = true;
                break;
            }
            if (static_cast<int>(filled.size()) > max_lake) break;
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = x + dx, nz = z + dz;
                    if ((!dx && !dz) || nx < 0 || nz < 0 || nx > res || nz > res) continue;
                    const size_t ni = static_cast<size_t>(nz) * n + nx;
                    if (seen[ni]) continue;
                    seen[ni] = 1;
                    shore.push({h(nx, nz), static_cast<int>(ni)});
                }
        }
        WaterRun::Lake lake;
        lake.level = level;
        lake.at_river = run.river.size();
        lake.cell_index = filled;
        lake.min_x = lake.min_z = std::numeric_limits<float>::max();
        lake.max_x = lake.max_z = std::numeric_limits<float>::lowest();
        float deepest = std::numeric_limits<float>::max();
        for (int vi : filled) {
            const int x = vi % n, z = vi / n;
            in_lake[static_cast<size_t>(vi)] = 1;
            eff[static_cast<size_t>(vi)] = level;
            lake.min_x = std::min(lake.min_x, wx(x));
            lake.max_x = std::max(lake.max_x, wx(x));
            lake.min_z = std::min(lake.min_z, wx(z));
            lake.max_z = std::max(lake.max_z, wx(z));
            const float real = H[static_cast<size_t>(vi)] * scale;
            if (real < deepest) {
                deepest = real;
                lake.deepest_x = wx(x);
                lake.deepest_z = wx(z);
            }
        }
        lake.cells = static_cast<int>(filled.size());
        if (lake.cells > 1) run.lakes.push_back(lake);
        if (off_edge) {
            run.reached_edge = true;
            break;
        }
        if (out_x < 0) break;   // too big to fill, or nowhere to go
        cx = out_x;
        cz = out_z;
        run.breaks.push_back(run.river.size());
        run.river.push_back({wx(cx), wx(cz), h(cx, cz)});
    }
    return run;
}

/// Water routed over the land with its hollows filled (priority-flood from
/// the edges and the sea, a hair of slope added per cell so every flat drains
/// toward its way out). The walk follows the steepest way down that filled
/// land, so it always reaches the edge or the sea. Where the real ground
/// under it lies deeper below the filled surface than `breach_depth`, the
/// water stands there as a lake (its extent: every cell under the filled
/// surface connected to it); elsewhere the river runs straight on.
inline WaterRun trace_water_routed(const TerrainComponent& tc, float lx, float lz, const HydrologySettings& hs) {
    WaterRun    run;
    const int   res = tc.GetResolution(), n = tc.VertsPerSide();
    const float half = tc.GetSize() * 0.5f, cell = tc.CellSize(), scale = tc.GetHeightScale();
    const std::vector<float>& H = tc.Heights();
    auto real = [&](size_t i) { return H[i] * scale; };
    auto wx = [&](int x) { return -half + x * cell; };
    auto on_edge = [&](int x, int z) { return x <= 0 || z <= 0 || x >= res || z >= res; };
    auto is_sea = [&](size_t i) { return hs.has_sea && real(i) <= hs.sea_level; };

    // The filled land.
    std::vector<float>   F(H.size());
    std::vector<uint8_t> done(H.size(), 0);
    using Item = std::pair<float, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    for (int z = 0; z <= res; ++z)
        for (int x = 0; x <= res; ++x) {
            const size_t i = static_cast<size_t>(z) * n + x;
            F[i] = real(i);
            if (on_edge(x, z) || is_sea(i)) {
                done[i] = 1;
                open.push({F[i], static_cast<int>(i)});
            }
        }
    const float eps = 1e-3f;
    while (!open.empty()) {
        const Item it = open.top();
        open.pop();
        const int x = it.second % n, z = it.second / n;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = x + dx, nz = z + dz;
                if ((!dx && !dz) || nx < 0 || nz < 0 || nx > res || nz > res) continue;
                const size_t ni = static_cast<size_t>(nz) * n + nx;
                if (done[ni]) continue;
                done[ni] = 1;
                F[ni] = std::max(F[ni], F[static_cast<size_t>(it.second)] + eps);
                open.push({F[ni], static_cast<int>(ni)});
            }
    }

    int cx = std::clamp(static_cast<int>(std::lround((lx + half) / cell)), 0, res);
    int cz = std::clamp(static_cast<int>(std::lround((lz + half) / cell)), 0, res);
    std::vector<uint8_t> in_lake(H.size(), 0);
    run.river.push_back({wx(cx), wx(cz), real(static_cast<size_t>(cz) * n + cx)});
    bool lake_now = false;
    for (int step = 0; step < hs.max_steps; ++step) {
        const size_t c = static_cast<size_t>(cz) * n + cx;
        if (is_sea(c)) { run.reached_sea = true; break; }
        if (on_edge(cx, cz)) { run.reached_edge = true; break; }
        int   bx = -1, bz = -1;
        float best = 0.0f;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                if (!dx && !dz) continue;
                const int    x = cx + dx, z = cz + dz;
                const size_t i = static_cast<size_t>(z) * n + x;
                const float  drop = (F[c] - F[i]) / ((dx && dz) ? 1.41421356f : 1.0f);
                if (drop > best) { best = drop; bx = x; bz = z; }
            }
        if (bx < 0) break;   // cannot happen on filled land; a guard
        cx = bx;
        cz = bz;
        const size_t i = static_cast<size_t>(cz) * n + cx;
        if (F[i] - real(i) > hs.breach_depth) {
            // Deep water: a lake. Its extent is everything under the filled
            // surface connected to here, at the level of its rim.
            if (!in_lake[i]) {
                WaterRun::Lake lake;
                lake.level = F[i];
                lake.at_river = run.river.size();
                lake.min_x = lake.min_z = std::numeric_limits<float>::max();
                lake.max_x = lake.max_z = std::numeric_limits<float>::lowest();
                float deepest = std::numeric_limits<float>::max();
                std::vector<int> stack{static_cast<int>(i)};
                in_lake[i] = 1;
                const int max_lake = std::max(8, static_cast<int>(hs.max_lake_fraction * static_cast<float>(H.size())));
                while (!stack.empty() && lake.cells < max_lake) {
                    const int vi = stack.back();
                    stack.pop_back();
                    const int x = vi % n, z = vi / n;
                    ++lake.cells;
                    lake.cell_index.push_back(vi);
                    lake.level = std::max(lake.level, F[static_cast<size_t>(vi)]);
                    lake.min_x = std::min(lake.min_x, wx(x)); lake.max_x = std::max(lake.max_x, wx(x));
                    lake.min_z = std::min(lake.min_z, wx(z)); lake.max_z = std::max(lake.max_z, wx(z));
                    if (real(static_cast<size_t>(vi)) < deepest) {
                        deepest = real(static_cast<size_t>(vi));
                        lake.deepest_x = wx(x);
                        lake.deepest_z = wx(z);
                    }
                    for (int dz = -1; dz <= 1; ++dz)
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int nx = x + dx, nz = z + dz;
                            if ((!dx && !dz) || nx < 0 || nz < 0 || nx > res || nz > res) continue;
                            const size_t ni = static_cast<size_t>(nz) * n + nx;
                            if (in_lake[ni] || F[ni] - real(ni) < 0.05f) continue;
                            in_lake[ni] = 1;
                            stack.push_back(static_cast<int>(ni));
                        }
                }
                if (lake.cells > 1) run.lakes.push_back(lake);
            }
            lake_now = true;
            continue;
        }
        if (in_lake[i]) { lake_now = true; continue; }   // the shallows of a lake
        if (lake_now) { run.breaks.push_back(run.river.size()); lake_now = false; }
        run.river.push_back({wx(cx), wx(cz), real(i)});
    }
    return run;
}

/// The shape of a river's bed across it (W6.3), after Rosgen's stream types
/// (1994) and the river cross-sections of Peytavie et al. (2019):
/// Round  -- the default: rounded, deepest in the middle.
/// Vee    -- a mountain stream (Rosgen A/B): narrow, a V.
/// Flat   -- a wide or braided river (Rosgen D/F): a flat floor, steep sides.
/// Meander -- a lowland river (Rosgen C/E): a pool at the outside of each
///           bend, a point bar on the inside; straight runs as Round.
enum class RiverBed : int { Round = 0, Vee = 1, Flat = 2, Meander = 3 };
constexpr int kRiverBeds = 4;
inline const char* river_bed_name(RiverBed b) {
    switch (b) {
    case RiverBed::Vee:     return "V (mountain stream)";
    case RiverBed::Flat:    return "Flat (wide, braided)";
    case RiverBed::Meander: return "Meander (pools in bends)";
    default:                return "Round";
    }
}
inline RiverBed river_bed_from_int(int i) { return i >= 0 && i < kRiverBeds ? static_cast<RiverBed>(i) : RiverBed::Round; }

/// How deep the bed is, as a fraction of the depth, at `s` across it (-1..1
/// of the half width; + is the left bank looking downstream), where the river
/// turns by `bend` (-1..1, + to the left; see path_bend). A Meander pool goes
/// up to 1.3 deep.
inline float river_bed_depth(RiverBed b, float s, float bend) {
    const float t = std::min(std::abs(s), 1.0f);
    switch (b) {
    case RiverBed::Vee: return 1.0f - t;
    case RiverBed::Flat: {
        const float u = std::clamp((t - 0.55f) / 0.45f, 0.0f, 1.0f);
        return 1.0f - u * u * (3.0f - 2.0f * u);
    }
    case RiverBed::Meander: {
        const float c = std::clamp(-0.7f * bend, -0.65f, 0.65f);   // the deepest line: toward the outside of the bend
        const float sc = std::clamp(s, -1.0f, 1.0f);
        const float q = (sc - c) / (sc > c ? 1.0f - c : 1.0f + c);
        return (1.0f - q * q) * (1.0f + 0.3f * std::abs(bend) * (1.0f - std::abs(q)));   // the pool deeper
    }
    default: return 1.0f - t * t;
    }
}

/// How hard a line of points (x, z) turns at `i`, over about `reach` metres
/// either side: 1 for a bend of about 2.5 half widths radius, + turning left
/// (toward (-dir.y, dir.x)). `dir` gets the line's direction there.
inline float path_bend(const std::vector<glm::vec2>& p, size_t i, float reach, float half_width, glm::vec2& dir) {
    dir = glm::vec2(1.0f, 0.0f);
    if (p.size() < 2 || i >= p.size()) return 0.0f;
    size_t a = i, b = i;
    while (a > 0 && glm::length(p[i] - p[a]) < reach) --a;
    while (b + 1 < p.size() && glm::length(p[b] - p[i]) < reach) ++b;
    const glm::vec2 span = p[b] - p[a];
    if (glm::dot(span, span) > 1e-10f) dir = glm::normalize(span);
    const glm::vec2 d1 = p[i] - p[a], d2 = p[b] - p[i];
    const float l1 = glm::length(d1), l2 = glm::length(d2);
    if (l1 < 1e-4f || l2 < 1e-4f) return 0.0f;
    const float turn = std::atan2(d1.x * d2.y - d1.y * d2.x, glm::dot(d1, d2));
    return std::clamp(2.5f * turn / (0.5f * (l1 + l2)) * half_width, -1.0f, 1.0f);
}

/// The bed's depth fraction at `off` from a point of the line, within the half
/// width `w`: the cross-section there, rounded off ahead and behind, so the
/// cuts of the points along the line join into the channel (for Round, the
/// 1 - d^2 / w^2 disc the beds were cut with before).
inline float river_bed_at(RiverBed b, const glm::vec2& off, const glm::vec2& dir, float w, float bend) {
    const glm::vec2 nrm(-dir.y, dir.x);
    const float a = glm::dot(off, dir) / w, s = glm::dot(off, nrm) / w;
    const float chord = 1.0f - a * a;
    if (chord <= 0.0f) return 0.0f;
    return std::max(river_bed_depth(b, s / std::sqrt(chord), bend), 0.0f) * chord;
}

/// Cut the river's bed into the terrain: along each stretch the bed is made to
/// go steadily downhill (never up), `depth` below the ground it ran over at
/// the middle and rising to the banks over `width`. Returns true when the
/// terrain changed.
inline bool carve_river(TerrainComponent& tc, WaterRun& run, float width, float depth,
                        const std::vector<uint8_t>* keep = nullptr, RiverBed shape = RiverBed::Round) {
    if (run.river.size() < 2 || width <= 0.0f || depth <= 0.0f) return false;
    const int   res = tc.GetResolution(), n = tc.VertsPerSide();
    const float half = tc.GetSize() * 0.5f, cell = tc.CellSize();
    const float scale = tc.GetHeightScale() > 1e-3f ? tc.GetHeightScale() : 1.0f;
    std::vector<float>& H = tc.MutableHeights();
    if (H.size() != static_cast<size_t>(n) * n) return false;
    // Points in standing water do not set the bed (0.9.27): the run's own
    // lakes and whatever the caller marks (`keep`, one byte per terrain
    // vertex: an existing lake, the sea). A river drawn out of a lake used to
    // start its bed on the lake's floor -- and, since a bed only falls, cut
    // the whole channel after the outlet that deep: a trench, a pit at its head.
    std::vector<uint8_t> wet(H.size(), 0);
    if (keep && keep->size() == H.size()) wet = *keep;
    for (const WaterRun::Lake& l : run.lakes)
        for (int vi : l.cell_index)
            if (vi >= 0 && static_cast<size_t>(vi) < wet.size()) wet[static_cast<size_t>(vi)] = 1;
    auto point_wet = [&](const WaterRun::Point& p) {
        const int vx = std::clamp(static_cast<int>(std::lround((p.x + half) / cell)), 0, n - 1);
        const int vz = std::clamp(static_cast<int>(std::lround((p.z + half) / cell)), 0, n - 1);
        return wet[static_cast<size_t>(vz) * n + vx] != 0;
    };
    bool changed = false;
    int  rx0 = res, rz0 = res, rx1 = 0, rz1 = 0;
    auto is_break = [&](size_t i) { return std::find(run.breaks.begin(), run.breaks.end(), i) != run.breaks.end(); };
    // The bank (0.9.27): past the half width the ground rises at about 35
    // degrees until it meets the land, out to 2.5 half widths -- before, the
    // cut stopped at the half width and left a wall wherever the land sloped
    // across the river.
    constexpr float kBankSlope = 0.7f;
    const float outer = width * 2.5f;
    // The bed, from the dry points only: in standing water it carries on
    // flat from the bed either side, so an outlet's channel runs on into the
    // lake's floor at its own depth (lowering only floor that is higher)
    // instead of the lake's floor setting the depth of the whole channel.
    bool  started = false;
    float bed = 0.0f;
    std::vector<size_t> leading;   // points in water before the first dry one
    for (size_t i = 0; i < run.river.size(); ++i) {
        WaterRun::Point& p = run.river[i];
        if (point_wet(p)) {
            if (started) p.bed = bed;
            else leading.push_back(i);
            continue;
        }
        // Downhill only: a bump in the ground does not become a dam.
        bed = (!started || is_break(i)) ? p.bed - depth : std::min(bed, p.bed - depth);
        if (!started) {
            for (size_t k : leading) run.river[k].bed = bed;
            started = true;
        }
        p.bed = bed;
    }
    if (!started) return false;   // all of it in water: nothing to cut
    const int r = static_cast<int>(std::ceil(outer / cell)) + 1;
    // Each point's direction and bend (W6.3): the run steps cell by cell, so
    // over a reach of a few cells.
    std::vector<glm::vec2> line;
    line.reserve(run.river.size());
    for (const WaterRun::Point& p : run.river) line.push_back(glm::vec2(p.x, p.z));
    const float reach = std::max(2.0f * width, 4.0f * cell);
    for (size_t pi = 0; pi < run.river.size(); ++pi) {
        const WaterRun::Point& p = run.river[pi];
        glm::vec2 dir(1.0f, 0.0f);
        const float bend = shape == RiverBed::Round ? 0.0f : path_bend(line, pi, reach, width, dir);
        const int vx = static_cast<int>(std::lround((p.x + half) / cell)), vz = static_cast<int>(std::lround((p.z + half) / cell));
        for (int z = std::max(0, vz - r); z <= std::min(res, vz + r); ++z)
            for (int x = std::max(0, vx - r); x <= std::min(res, vx + r); ++x) {
                const size_t vi = static_cast<size_t>(z) * n + x;
                const float dx = (-half + x * cell) - p.x, dz = (-half + z * cell) - p.z;
                const float d = std::sqrt(dx * dx + dz * dz);
                if (d > outer) continue;
                float want;
                if (d <= width) want = shape == RiverBed::Round ? p.bed + depth * (d / width) * (d / width)   // a rounded bed
                                                                : p.bed + depth * (1.0f - river_bed_at(shape, glm::vec2(dx, dz), dir, width, bend));
                else want = p.bed + depth + (d - width) * kBankSlope;                          // the bank
                want /= scale;
                float& hh = H[vi];
                if (want < hh) {
                    hh = want;
                    changed = true;
                    rx0 = std::min(rx0, x); rz0 = std::min(rz0, z);
                    rx1 = std::max(rx1, x); rz1 = std::max(rz1, z);
                }
            }
    }
    if (changed) tc.MarkDirtyRect(rx0 - 1, rz0 - 1, rx1 + 1, rz1 + 1);
    return changed;
}

/// Cut a bed for a water path into the terrain (0.9.22): `points` are
/// terrain-local (x, z, water level, half width). Across each point the bed is
/// `depth` under the level in the middle, rounding up to the level at the half
/// width, and the bank then rises to `bank` above the level over half the half
/// width again -- so the water lies in a channel wherever the path goes. Only
/// lowers the ground (an old bed the path left stays). `depths`: a depth for
/// each point in place of `depth`. Returns true when the terrain changed.
inline bool carve_path(TerrainComponent& tc, const std::vector<glm::vec4>& points, float depth, float bank,
                       RiverBed shape = RiverBed::Round, const std::vector<float>* depths = nullptr) {
    if (points.empty() || depth <= 0.0f) return false;
    const int   res = tc.GetResolution(), n = tc.VertsPerSide();
    const float half = tc.GetSize() * 0.5f, cell = tc.CellSize();
    const float scale = tc.GetHeightScale() > 1e-3f ? tc.GetHeightScale() : 1.0f;
    std::vector<float>& H = tc.MutableHeights();
    bool changed = false;
    int  rx0 = res, rz0 = res, rx1 = 0, rz1 = 0;
    // Each point's direction and bend, for a bed shape other than Round (W6.3).
    std::vector<glm::vec2> line;
    for (const glm::vec4& p : points) line.push_back(glm::vec2(p.x, p.y));
    const auto deep = [&](size_t i) { return depths && i < depths->size() ? (*depths)[i] : depth; };
    auto cut = [&](const glm::vec4& p, const glm::vec2& dir, float bend, float depth) {
        const float w = std::max(p.w, cell * 0.5f), outer = w * 1.5f;
        const int r = static_cast<int>(std::ceil(outer / cell)) + 1;
        const int vx = static_cast<int>(std::lround((p.x + half) / cell)), vz = static_cast<int>(std::lround((p.y + half) / cell));
        for (int z = std::max(0, vz - r); z <= std::min(res, vz + r); ++z)
            for (int x = std::max(0, vx - r); x <= std::min(res, vx + r); ++x) {
                const float dx = (-half + x * cell) - p.x, dz = (-half + z * cell) - p.y;
                const float d = std::sqrt(dx * dx + dz * dz);
                if (d > outer) continue;
                float want;
                if (d <= w) want = shape == RiverBed::Round ? p.z - depth * (1.0f - (d / w) * (d / w))
                                                            : p.z - depth * river_bed_at(shape, glm::vec2(dx, dz), dir, w, bend);
                else want = p.z + bank * (d - w) / (outer - w);
                float& hh = H[static_cast<size_t>(z) * n + x];
                if (want / scale < hh) {
                    hh = want / scale;
                    changed = true;
                    rx0 = std::min(rx0, x); rz0 = std::min(rz0, z);
                    rx1 = std::max(rx1, x); rz1 = std::max(rz1, z);
                }
            }
    };
    std::vector<glm::vec2> dirs(points.size(), glm::vec2(1.0f, 0.0f));
    std::vector<float> bends(points.size(), 0.0f);
    if (shape != RiverBed::Round)
        for (size_t i = 0; i < points.size(); ++i)
            bends[i] = path_bend(line, i, std::max(1.5f * points[i].w, 2.0f), points[i].w, dirs[i]);
    for (size_t i = 0; i < points.size(); ++i) {
        cut(points[i], dirs[i], bends[i], deep(i));
        if (i + 1 < points.size()) {   // fill long gaps, so the bed is unbroken
            const float len = glm::length(glm::vec2(points[i + 1] - points[i]));
            const int k = static_cast<int>(len / std::max(cell, 0.5f));
            for (int j = 1; j < k; ++j) {
                const float f = static_cast<float>(j) / k;
                glm::vec2 dm = glm::mix(dirs[i], dirs[i + 1], f);
                dm = glm::dot(dm, dm) > 1e-8f ? glm::normalize(dm) : dirs[i];
                cut(glm::mix(points[i], points[i + 1], f), dm, glm::mix(bends[i], bends[i + 1], f), glm::mix(deep(i), deep(i + 1), f));
            }
        }
    }
    if (changed) tc.MarkDirtyRect(rx0 - 1, rz0 - 1, rx1 + 1, rz1 + 1);
    return changed;
}

/// How deep the water is at each point of a path (0.9.76), read from the ground
/// under it: 0 where the ground stands over the water.
inline std::vector<float> path_depths(const TerrainComponent& tc, const std::vector<glm::vec4>& points) {
    std::vector<float> out;
    out.reserve(points.size());
    for (const glm::vec4& p : points) out.push_back(std::max(p.z - tc.SampleHeightLocal(p.x, p.y), 0.0f));
    return out;
}

/// Make the water `depth` deep at point `at` of a path, fading out over `reach`
/// metres along it either side (0.9.76). Unlike carve_path this also fills: the
/// bed moves up or down with its own shape across, the banks stay where they are
/// and what was sculpted into the bed stays in it. True when the ground changed.
inline bool set_path_depth(TerrainComponent& tc, const std::vector<glm::vec4>& points, size_t at, float depth, float reach,
                           RiverBed shape = RiverBed::Round) {
    if (at >= points.size() || reach <= 0.0f) return false;
    const int   res = tc.GetResolution(), n = tc.VertsPerSide();
    const float half = tc.GetSize() * 0.5f, cell = tc.CellSize();
    const float scale = tc.GetHeightScale() > 1e-3f ? tc.GetHeightScale() : 1.0f;
    const auto  flat = [](const glm::vec4& p) { return glm::vec2(p.x, p.y); };
    std::vector<float> want = path_depths(std::as_const(tc), points);
    size_t from = at, to = at;
    {
        const float chosen = std::max(depth, 0.0f);
        float along = 0.0f;
        const auto blend = [&](size_t i) {
            const float s = along / reach, k = s >= 1.0f ? 0.0f : (1.0f - s * s) * (1.0f - s * s);
            want[i] = glm::mix(want[i], chosen, k);
            return k > 0.0f;
        };
        blend(at);
        for (size_t i = at; i-- > 0;) { along += glm::length(flat(points[i]) - flat(points[i + 1])); if (!blend(i)) break; from = i; }
        along = 0.0f;
        for (size_t i = at + 1; i < points.size(); ++i) { along += glm::length(flat(points[i]) - flat(points[i - 1])); if (!blend(i)) break; to = i; }
    }
    std::vector<glm::vec2> line;
    for (const glm::vec4& p : points) line.push_back(flat(p));
    int x0 = res, z0 = res, x1 = 0, z1 = 0;
    for (size_t i = from; i <= to; ++i) {
        const float w = std::max(points[i].w, cell);
        x0 = std::min(x0, static_cast<int>(std::floor((points[i].x - w + half) / cell)));
        z0 = std::min(z0, static_cast<int>(std::floor((points[i].y - w + half) / cell)));
        x1 = std::max(x1, static_cast<int>(std::ceil((points[i].x + w + half) / cell)));
        z1 = std::max(z1, static_cast<int>(std::ceil((points[i].y + w + half) / cell)));
    }
    x0 = std::max(x0, 0); z0 = std::max(z0, 0); x1 = std::min(x1, res); z1 = std::min(z1, res);
    if (x0 > x1 || z0 > z1) return false;
    const size_t across = static_cast<size_t>(x1 - x0 + 1);
    std::vector<glm::vec2> part(across * static_cast<size_t>(z1 - z0 + 1));   // how far into the bed, and how much lower it gets
    bool changed = false;
    // A point lies between the corners of a cell, so moving those reaches the depth in a few goes.
    for (int go = 0; go < 12; ++go) {
        const std::vector<float> now = path_depths(std::as_const(tc), points);
        float off = 0.0f;
        for (size_t i = from; i <= to; ++i) off = std::max(off, std::abs(want[i] - now[i]));
        if (off < 0.005f) break;
        std::fill(part.begin(), part.end(), glm::vec2(0.0f));
        const auto stamp = [&](const glm::vec4& p, const glm::vec2& dir, float bend, float lower) {
            const float w = std::max(p.w, cell);
            for (int z = std::max(z0, static_cast<int>(std::ceil((p.y - w + half) / cell))); z <= z1 && -half + z * cell <= p.y + w; ++z)
                for (int x = std::max(x0, static_cast<int>(std::ceil((p.x - w + half) / cell))); x <= x1 && -half + x * cell <= p.x + w; ++x) {
                    const float f = river_bed_at(shape, glm::vec2(-half + x * cell - p.x, -half + z * cell - p.y), dir, w, bend);
                    glm::vec2& q = part[static_cast<size_t>(z - z0) * across + static_cast<size_t>(x - x0)];
                    if (f > q.x) q = glm::vec2(f, lower);
                }
        };
        for (size_t i = from; i <= to; ++i) {
            glm::vec2 dir(1.0f, 0.0f);
            const float bend = path_bend(line, i, std::max(1.5f * points[i].w, 2.0f), points[i].w, dir);
            stamp(points[i], dir, bend, want[i] - now[i]);
            if (i == to) break;
            const int k = static_cast<int>(glm::length(line[i + 1] - line[i]) / std::max(cell, 0.5f));
            for (int j = 1; j < k; ++j) {
                const float f = static_cast<float>(j) / k;
                stamp(glm::mix(points[i], points[i + 1], f), dir, bend, glm::mix(want[i] - now[i], want[i + 1] - now[i + 1], f));
            }
        }
        std::vector<float>& H = tc.MutableHeights();
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                const glm::vec2 q = part[static_cast<size_t>(z - z0) * across + static_cast<size_t>(x - x0)];
                if (q.x <= 0.0f || q.y == 0.0f) continue;
                H[static_cast<size_t>(z) * n + x] -= q.x * q.y / scale;
                changed = true;
            }
    }
    if (changed) tc.MarkDirtyRect(x0 - 1, z0 - 1, x1 + 1, z1 + 1);
    return changed;
}

/// One stretch of river as a continuous surface: points downstream, each
/// (local x, local z, water level, half width). Smoothed (the run steps cell
/// by cell, in zigzags) and evenly spaced; the level never rises.
struct WaterPath {
    std::vector<glm::vec4> points;
    int stretch = 0;   // 0 before the first lake, 1 after it, ...
};

/// The river of a (carved) run as continuous surfaces, one per stretch
/// between lakes. `fill` is how deep the water stands in the bed; `width` the
/// bed's half width (the surface reaches a little past it: where the banks
/// rise above the water they hide it).
inline std::vector<WaterPath> river_paths(const WaterRun& run, float width, float fill, float step = 2.0f) {
    std::vector<WaterPath> out;
    if (run.river.size() < 2) return out;
    std::vector<size_t> cuts{0};
    for (size_t b : run.breaks) if (b > 0 && b < run.river.size()) cuts.push_back(b);
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    cuts.push_back(run.river.size());
    for (size_t c = 0; c + 1 < cuts.size(); ++c) {
        const size_t a = cuts[c], b = cuts[c + 1];
        if (b - a < 3) continue;
        // Smoothed centre line: a moving average over five points (ends kept).
        std::vector<glm::vec3> line;   // x, z, level
        for (size_t i = a; i < b; ++i) {
            glm::vec2 sum(0.0f);
            int       n = 0;
            for (long k = static_cast<long>(i) - 2; k <= static_cast<long>(i) + 2; ++k)
                if (k >= static_cast<long>(a) && k < static_cast<long>(b)) {
                    sum += glm::vec2(run.river[static_cast<size_t>(k)].x, run.river[static_cast<size_t>(k)].z);
                    ++n;
                }
            const bool end = i == a || i + 1 == b;
            const glm::vec2 p = end ? glm::vec2(run.river[i].x, run.river[i].z) : sum / static_cast<float>(n);
            float level = run.river[i].bed + fill;
            if (!line.empty()) level = std::min(level, line.back().z);   // never up
            line.push_back(glm::vec3(p.x, p.y, level));
        }
        // Evenly spaced along it.
        WaterPath wp;
        wp.stretch = static_cast<int>(c);
        wp.points.push_back(glm::vec4(line[0].x, line[0].y, line[0].z, width * 1.1f));
        float carry = 0.0f;
        for (size_t i = 1; i < line.size(); ++i) {
            const glm::vec2 p0(line[i - 1].x, line[i - 1].y), p1(line[i].x, line[i].y);
            const float     len = glm::length(p1 - p0);
            float           s = step - carry;
            while (s <= len) {
                const float     t = s / std::max(len, 1e-6f);
                const glm::vec2 p = glm::mix(p0, p1, t);
                wp.points.push_back(glm::vec4(p.x, p.y, line[i - 1].z + (line[i].z - line[i - 1].z) * t, width * 1.1f));
                s += step;
            }
            carry = len - (s - step);
        }
        const glm::vec3& e = line.back();
        if (glm::length(glm::vec2(wp.points.back().x, wp.points.back().y) - glm::vec2(e.x, e.y)) > step * 0.25f)
            wp.points.push_back(glm::vec4(e.x, e.y, e.z, width * 1.1f));
        if (wp.points.size() >= 2) out.push_back(std::move(wp));
    }
    return out;
}

/// A lake as water to place: its rect (centre, local x, z; sides) and which
/// cells of it are water -- the lake's own terrain vertices, one cell each,
/// grown by `pad` cells so its edge runs on under the shore. Not its bounding
/// box: that flooded every low place inside it.
struct LakeShape {
    float x = 0.0f, z = 0.0f, size_x = 0.0f, size_z = 0.0f;
    int   nx = 0, nz = 0;
    std::vector<uint8_t> mask;   // nz rows of nx, nonzero = water
};
inline LakeShape lake_shape(const WaterRun::Lake& l, int n, float cell, float half, int pad = 2) {
    LakeShape s;
    if (l.cell_index.empty() || n <= 0) return s;
    int x0 = n, z0 = n, x1 = -1, z1 = -1;
    for (int vi : l.cell_index) {
        x0 = std::min(x0, vi % n); x1 = std::max(x1, vi % n);
        z0 = std::min(z0, vi / n); z1 = std::max(z1, vi / n);
    }
    x0 -= pad; z0 -= pad; x1 += pad; z1 += pad;
    s.nx = x1 - x0 + 1;
    s.nz = z1 - z0 + 1;
    std::vector<uint8_t> core(static_cast<size_t>(s.nx) * s.nz, 0);
    for (int vi : l.cell_index) core[static_cast<size_t>(vi / n - z0) * s.nx + (vi % n - x0)] = 1;
    s.mask.assign(core.size(), 0);
    for (int z = 0; z < s.nz; ++z)
        for (int x = 0; x < s.nx; ++x) {
            bool w = false;
            for (int dz = -pad; dz <= pad && !w; ++dz)
                for (int dx = -pad; dx <= pad && !w; ++dx) {
                    const int qx = x + dx, qz = z + dz;
                    w = qx >= 0 && qz >= 0 && qx < s.nx && qz < s.nz && core[static_cast<size_t>(qz) * s.nx + qx];
                }
            s.mask[static_cast<size_t>(z) * s.nx + x] = w ? 1 : 0;
        }
    s.size_x = s.nx * cell;
    s.size_z = s.nz * cell;
    s.x = -half + x0 * cell - cell * 0.5f + s.size_x * 0.5f;
    s.z = -half + z0 * cell - cell * 0.5f + s.size_z * 0.5f;
    return s;
}

/// A flat water surface to place: centre (local x, z), level, and side length.
struct WaterSurface {
    float x = 0.0f, z = 0.0f, level = 0.0f;
    float size_x = 1.0f, size_z = 1.0f;
    bool  lake = false;
    int   stretch = 0;   // river surfaces: which stretch (0 before the first lake, 1 after it, ...)
};

/// The surfaces that show a run as water: one per lake, at its level and over
/// its extent, and a chain along the river, each lower than the last. `fill`
/// is how deep the water stands in the bed. A new surface is started whenever
/// the bed has dropped by `max_drop`, so the chain steps down in small falls
/// on a slope and runs long and level where the ground is flat.
inline std::vector<WaterSurface> river_surfaces(const WaterRun& run, float width, float fill, float max_drop = 0.25f,
                                                size_t max_count = 600, int min_lake_cells = 8) {
    std::vector<WaterSurface> out;
    for (const WaterRun::Lake& l : run.lakes) {
        if (l.cells < min_lake_cells) continue;   // a puddle: the river's own water covers it
        WaterSurface s;
        s.lake = true;
        s.level = l.level;
        s.x = (l.min_x + l.max_x) * 0.5f;
        s.z = (l.min_z + l.max_z) * 0.5f;
        s.size_x = (l.max_x - l.min_x) + width * 2.0f;
        s.size_z = (l.max_z - l.min_z) + width * 2.0f;
        out.push_back(s);
    }
    if (run.river.empty()) return out;
    size_t from = 0;
    int    stretch = 0;
    for (size_t i = 1; i <= run.river.size() && out.size() < max_count; ++i) {
        const bool end = i == run.river.size();
        const bool gap = !end && std::find(run.breaks.begin(), run.breaks.end(), i) != run.breaks.end();
        if (!end && !gap && run.river[from].bed - run.river[i].bed < max_drop) continue;
        // One surface over river[from .. i): level with the water at its lower end.
        const size_t last = i - 1;
        float min_x = run.river[from].x, max_x = min_x, min_z = run.river[from].z, max_z = min_z;
        for (size_t k = from; k <= last; ++k) {
            min_x = std::min(min_x, run.river[k].x); max_x = std::max(max_x, run.river[k].x);
            min_z = std::min(min_z, run.river[k].z); max_z = std::max(max_z, run.river[k].z);
        }
        WaterSurface s;
        s.level = run.river[last].bed + fill;
        s.stretch = stretch;
        s.x = (min_x + max_x) * 0.5f;
        s.z = (min_z + max_z) * 0.5f;
        s.size_x = (max_x - min_x) + width * 2.0f;
        s.size_z = (max_z - min_z) + width * 2.0f;
        out.push_back(s);
        from = gap ? i : last;   // the next one starts where this one ended, so they overlap
        if (gap) ++stretch;
    }
    return out;
}

// ---- Water the user places (0.9.25) -------------------------------------

/// A river along points drawn on the terrain (local x, z), resampled every
/// half cell with the ground's height as its bed. Drawn uphill, it is turned
/// round: water runs from the higher end. carve_river() then cuts a bed that
/// only ever falls, so the water follows the line drawn, not the slope.
/// An end placed in water (W4.1) counts at that water's level (`front_level`,
/// `back_level`; NaN: the ground there) -- an outlet drawn from a deep lake
/// down to a valley must not turn round because the lake's floor is lower.
/// `reversed` tells whether it was turned.
inline WaterRun water_run_along(const TerrainComponent& tc, std::vector<glm::vec2> pts,
                                float front_level = std::numeric_limits<float>::quiet_NaN(),
                                float back_level = std::numeric_limits<float>::quiet_NaN(), bool* reversed = nullptr) {
    WaterRun run;
    if (reversed) *reversed = false;
    if (pts.size() < 2) return run;
    const float hb = std::isnan(back_level) ? tc.SampleHeightLocal(pts.back().x, pts.back().y) : back_level;
    const float hf = std::isnan(front_level) ? tc.SampleHeightLocal(pts.front().x, pts.front().y) : front_level;
    if (hb > hf) {
        std::reverse(pts.begin(), pts.end());
        if (reversed) *reversed = true;
    }
    const float half = tc.GetSize() * 0.5f;
    const float step = std::max(0.25f, tc.CellSize() * 0.5f);
    auto add = [&](glm::vec2 q) {
        q = glm::clamp(q, glm::vec2(-half), glm::vec2(half));
        WaterRun::Point p;
        p.x = q.x; p.z = q.y;
        p.bed = tc.SampleHeightLocal(q.x, q.y);
        run.river.push_back(p);
    };
    add(pts[0]);
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        const float len = glm::length(pts[i + 1] - pts[i]);
        const int   n = std::max(1, static_cast<int>(std::ceil(len / step)));
        for (int k = 1; k <= n; ++k) add(glm::mix(pts[i], pts[i + 1], static_cast<float>(k) / n));
    }
    return run;
}

/// The lake that water standing at `level` (metres) makes around (lx, lz):
/// every terrain vertex below the level that connects to the nearest one.
/// `spilled` is set when it reached the terrain's edge or `max_cells` (the
/// level is above the rim there: the water would run away).
inline WaterRun::Lake lake_at(const TerrainComponent& tc, float lx, float lz, float level, bool* spilled = nullptr,
                              int max_cells = 2000000) {
    WaterRun::Lake l;
    l.level = level;
    if (spilled) *spilled = false;
    const int   n = tc.VertsPerSide();
    const float half = tc.GetSize() * 0.5f, cell = tc.CellSize();
    const float scale = tc.GetHeightScale() > 1e-3f ? tc.GetHeightScale() : 1.0f;
    const std::vector<float>& H = tc.Heights();
    if (n < 2 || H.size() != static_cast<size_t>(n) * n) return l;
    const int sx = std::clamp(static_cast<int>(std::lround((lx + half) / cell)), 0, n - 1);
    const int sz = std::clamp(static_cast<int>(std::lround((lz + half) / cell)), 0, n - 1);
    if (H[static_cast<size_t>(sz) * n + sx] * scale >= level) return l;
    std::vector<uint8_t> seen(H.size(), 0);
    std::vector<int> open{sz * n + sx};
    seen[static_cast<size_t>(open[0])] = 1;
    float deepest = 1e30f;
    l.min_x = l.min_z = 1e30f;
    l.max_x = l.max_z = -1e30f;
    while (!open.empty()) {
        const int vi = open.back();
        open.pop_back();
        const int x = vi % n, z = vi / n;
        const float wx = -half + x * cell, wz = -half + z * cell;
        l.cell_index.push_back(vi);
        l.min_x = std::min(l.min_x, wx); l.max_x = std::max(l.max_x, wx);
        l.min_z = std::min(l.min_z, wz); l.max_z = std::max(l.max_z, wz);
        const float h = H[static_cast<size_t>(vi)];
        if (h < deepest) { deepest = h; l.deepest_x = wx; l.deepest_z = wz; }
        if ((x == 0 || z == 0 || x == n - 1 || z == n - 1) && spilled) *spilled = true;
        if (static_cast<int>(l.cell_index.size()) >= max_cells) { if (spilled) *spilled = true; break; }
        static const int kDX[4] = {1, -1, 0, 0}, kDZ[4] = {0, 0, 1, -1};
        for (int k = 0; k < 4; ++k) {
            const int jx = x + kDX[k], jz = z + kDZ[k];
            if (jx < 0 || jz < 0 || jx >= n || jz >= n) continue;
            const int j = jz * n + jx;
            if (seen[static_cast<size_t>(j)] || H[static_cast<size_t>(j)] * scale >= level) continue;
            seen[static_cast<size_t>(j)] = 1;
            open.push_back(j);
        }
    }
    l.cells = static_cast<int>(l.cell_index.size());
    return l;
}

/// The lowest level at which the water around (lx, lz) would spill out of its
/// hollow: a lake filled to just under it is full. Searched by halving
/// between the ground there and `max_level`; returns the ground level when the
/// spot is not in a hollow at all.
inline float lake_rim_level(const TerrainComponent& tc, float lx, float lz, float max_level, int max_cells = 2000000) {
    float lo = tc.SampleHeightLocal(lx, lz), hi = max_level;
    for (int it = 0; it < 14; ++it) {
        const float mid = (lo + hi) * 0.5f;
        bool spilled = false;
        lake_at(tc, lx, lz, mid, &spilled, max_cells);
        (spilled ? hi : lo) = mid;
    }
    return lo;
}

}  // namespace schizo::scene
