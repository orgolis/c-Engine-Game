// water_shape.h -- a river as it is drawn, for the renderer and for play (0.9.27).
//
// A river's path is what the user drew. What shows is more: an end in a lake,
// the sea or another river eases to that water's level and flow and runs on
// into it; a free end narrows to a round tip; a fall keeps its level to a lip
// and drops there. This used to live in the water renderer only, so play
// (swimming, floating) read the raw path: water where none was drawn, none
// where it was, and no current at all. Now both call shape_river() and get
// the same water.
//
// Plain data in, plain data out: no scene, no GPU. World space throughout,
// points are (x, level, z, half width).
#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <utility>
#include <vector>

namespace schizo::scene::water {

/// Still water a river can end in or start from: a shaped lake (mask, nz rows
/// of nx over the rect) or an open surface (mask empty: all of its rect --
/// where the ground is below it).
struct StillWater {
    glm::vec3 center{0.0f};   // world; y is the level
    glm::vec2 size{0.0f};
    int nx = 0, nz = 0;
    std::vector<uint8_t> mask;
    int  priority = 0;        // overlapping still water: the higher one is the water there
    bool physical = true;     // swum in, floated on (play)

    /// Its rect / shape within `reach` of p (xz).
    bool near(const glm::vec2& p, float reach) const {
        const glm::vec2 lo(center.x - size.x * 0.5f, center.z - size.y * 0.5f);
        if (p.x < lo.x - reach || p.y < lo.y - reach || p.x > lo.x + size.x + reach || p.y > lo.y + size.y + reach)
            return false;
        if (mask.empty() || nx <= 0 || nz <= 0) return true;
        const glm::vec2 cell(size.x / nx, size.y / nz);
        const int x0 = static_cast<int>(std::floor((p.x - reach - lo.x) / cell.x));
        const int x1 = static_cast<int>(std::floor((p.x + reach - lo.x) / cell.x));
        const int z0 = static_cast<int>(std::floor((p.y - reach - lo.y) / cell.y));
        const int z1 = static_cast<int>(std::floor((p.y + reach - lo.y) / cell.y));
        for (int z = std::max(z0, 0); z <= std::min(z1, nz - 1); ++z)
            for (int x = std::max(x0, 0); x <= std::min(x1, nx - 1); ++x)
                if (mask[static_cast<size_t>(z) * nx + x]) return true;
        return false;
    }
};

/// The still water of a world, and its ground (world x, z -> height; false
/// where there is none).
struct WaterSet {
    std::vector<StillWater> still;
    std::function<bool(float, float, float&)> ground;

    /// Is `l` water within `reach` of p (xz)? Its shape, and for open water
    /// the ground: only where that is below its level. Unknown ground is water.
    bool has_water(const StillWater& l, const glm::vec2& p, float reach) const {
        if (!l.near(p, reach)) return false;
        if (!l.mask.empty() || !ground) return true;
        const glm::vec2 taps[5] = {{0.0f, 0.0f}, {reach, 0.0f}, {-reach, 0.0f}, {0.0f, reach}, {0.0f, -reach}};
        for (const glm::vec2& d : taps) {
            float h = 0.0f;
            if (!ground(p.x + d.x, p.y + d.y, h) || h < l.center.y) return true;
        }
        return false;
    }
    /// The still water a river point (x, level, z, w) is in: within `reach`
    /// and within 2.5 m of its level.
    const StillWater* still_at(const glm::vec4& pt, float reach) const {
        for (const StillWater& l : still)
            if (std::abs(l.center.y - pt.y) < 2.5f && has_water(l, glm::vec2(pt.x, pt.z), reach)) return &l;
        return nullptr;
    }
};

/// A river as drawn: world (x, level, z, half width) points, and how fast it runs.
struct RiverIn {
    std::vector<glm::vec4> path;
    float flow_speed = 1.0f;
};

/// How rivers meet: the river each one's end runs into, whether it starts on
/// another's water, and the order to shape them in (after what they join).
struct RiverLink {
    int  join_river = -1;
    bool start_on_river = false;
    int  order = 0;
};

/// The nearest point of a centre line to p (xz): how far, and the level,
/// direction, half width and drop per metre there.
struct PathHit {
    float dist = 1e9f;
    float level = 0.0f;
    glm::vec2 dir{1.0f, 0.0f};
    float half = 0.0f;
    glm::vec2 point{0.0f};
    float steep = 0.0f;
    size_t seg = 0;   // the segment (seg, seg + 1)
    float t = 0.0f;   // and how far along it
};
inline PathHit nearest_on_path(const std::vector<glm::vec4>& path, const glm::vec2& p) {
    PathHit h;
    for (size_t i = 0; i + 1 < path.size(); ++i) {
        const glm::vec2 a(path[i].x, path[i].z), b(path[i + 1].x, path[i + 1].z);
        const glm::vec2 ab = b - a;
        const float l2 = glm::dot(ab, ab);
        const float t = l2 > 1e-8f ? glm::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
        const float d = glm::length(p - (a + ab * t));
        if (d < h.dist) {
            h.dist  = d;
            h.level = path[i].y + (path[i + 1].y - path[i].y) * t;
            h.half  = path[i].w + (path[i + 1].w - path[i].w) * t;
            h.dir   = l2 > 1e-8f ? ab / std::sqrt(l2) : glm::vec2(1.0f, 0.0f);
            h.point = a + ab * t;
            h.steep = std::max(0.0f, path[i].y - path[i + 1].y) / std::max(std::sqrt(l2), 0.1f);
            h.seg   = i;
            h.t     = t;
        }
    }
    return h;
}

/// How fast a river runs where it drops `drop` over `run` metres: faster down rapids.
inline float river_speed(float flow_speed, float drop, float run) {
    return flow_speed * (0.6f + std::min(4.0f, std::sqrt(std::max(0.0f, drop) / std::max(run, 0.1f)) * 9.0f));
}

/// Which river each one runs into (its last point on another's water, near
/// that water's level -- unless still water takes it first), which start on
/// another's water, and the order to shape them in. A loop is cut.
inline std::vector<RiverLink> link_rivers(const WaterSet& set, const std::vector<RiverIn>& rivers) {
    const size_t nr = rivers.size();
    std::vector<RiverLink> links(nr);
    for (size_t i = 0; i < nr; ++i) {
        const auto& path = rivers[i].path;
        if (path.size() < 2) continue;
        const glm::vec4 e = path.back(), s0 = path.front();
        const bool in_still = set.still_at(e, std::max(e.w, 0.5f) + 1.0f) != nullptr;
        float best = 1e9f;
        for (size_t j = 0; j < nr; ++j) {
            if (j == i || rivers[j].path.size() < 2) continue;
            const PathHit h = nearest_on_path(rivers[j].path, glm::vec2(e.x, e.z));
            if (!in_still && h.dist <= h.half + std::max(0.5f, e.w * 0.5f) && std::abs(h.level - e.y) < 2.5f && h.dist < best) {
                best = h.dist;
                links[i].join_river = static_cast<int>(j);
            }
            const PathHit hs = nearest_on_path(rivers[j].path, glm::vec2(s0.x, s0.z));
            if (hs.dist <= hs.half + 0.5f && std::abs(hs.level - s0.y) < 2.5f) links[i].start_on_river = true;
        }
    }
    for (size_t i = 0; i < nr; ++i) {
        int depth = 0, j = links[i].join_river;
        while (j >= 0 && depth <= static_cast<int>(nr)) {
            if (j == static_cast<int>(i)) { links[i].join_river = -1; depth = 0; break; }
            ++depth;
            j = links[static_cast<size_t>(j)].join_river;
        }
        links[i].order = depth;
    }
    return links;
}

/// A river shaped as it shows. Per point: calm (1 = its own flow, 0 = the
/// water it joins), fade (how much of the ribbon shows), soft (how soft its
/// sides are), churn (extra speed below a fall) and flow (the surface's
/// velocity, world xz m/s).
struct ShapedRiver {
    std::vector<glm::vec4> path;
    std::vector<float> calm, fade, soft, churn;
    std::vector<glm::vec2> flow;
    bool joined_end = false, joined_start = false;
    const char* end_kind = nullptr;     // what its ends joined: "lake", "open water", "river"
    const char* start_kind = nullptr;
    size_t path_in = 0;                 // points as drawn
};

/// Shape river `index` of `all` (as drawn: what the others join).
inline ShapedRiver shape_river(const WaterSet& set, const std::vector<RiverIn>& all, size_t index, const RiverLink& link) {
    ShapedRiver out;
    std::vector<glm::vec4>& path = out.path;
    path = all[index].path;
    out.path_in = path.size();
    if (path.size() < 2) return out;
    const float flow_speed = all[index].flow_speed;
    std::vector<float> calm(path.size(), 1.0f);
    std::vector<float> fade(path.size(), 1.0f);
    std::vector<float> soft(path.size(), 0.0f);
    std::vector<glm::vec2> still(path.size(), glm::vec2(0.10f, 0.04f) * flow_speed);   // the joined water's drift

    // An end in other water -- still water within 2.5 m of its level, or the
    // river it runs into -- is joined to it: the last metres ease to that
    // water's level and flow, and the ribbon runs on into it, fading out.
    auto join = [&](bool at_end) -> bool {
        const size_t n = path.size();
        const size_t e = at_end ? n - 1 : 0, f = at_end ? n - 2 : 1;
        const glm::vec2 E(path[e].x, path[e].z);
        const float width = std::max(path[e].w, 0.5f);
        const StillWater* lake = set.still_at(path[e], width + 1.0f);
        const std::vector<glm::vec4>* other =
            (!lake && at_end && link.join_river >= 0 && link.join_river < static_cast<int>(all.size()))
                ? &all[static_cast<size_t>(link.join_river)].path : nullptr;
        if (!lake && !other) return false;
        (at_end ? out.end_kind : out.start_kind) = other ? "river" : lake->mask.empty() ? "open water" : "lake";
        const float other_flow = other ? all[static_cast<size_t>(link.join_river)].flow_speed : 0.0f;
        // The water joined at a point: its level (just under it) and its drift.
        auto target = [&](const glm::vec2& q, float& level, glm::vec2& drift) {
            if (lake) {
                level = lake->center.y - 0.02f;
                drift = glm::vec2(0.10f, 0.04f) * flow_speed;
            } else {
                const PathHit h = nearest_on_path(*other, q);
                level = h.level - 0.02f;
                // As fast as that river runs there, rapids and all.
                drift = h.dir * other_flow * (0.6f + std::min(4.0f, std::sqrt(h.steep) * 9.0f));
            }
        };
        glm::vec2 dir = E - glm::vec2(path[f].x, path[f].z);
        dir = glm::dot(dir, dir) > 1e-8f ? glm::normalize(dir) : glm::vec2(1.0f, 0.0f);
        // Ease the last metres to the joined water: at least as far back as
        // that water reaches up the channel. (Into a river only over the
        // stretch in its water: before that the river is in its own bed, and
        // lowered to the other's level it would sink under its banks.)
        float ease = other ? std::max(3.0f, width) : std::max(8.0f, width * 4.0f);
        {
            float back = 0.0f;
            for (size_t k = 1; k < n; ++k) {
                const size_t i = at_end ? n - 1 - k : k, j = at_end ? i + 1 : i - 1;
                back += glm::length(glm::vec2(path[i].x - path[j].x, path[i].z - path[j].z));
                bool wet;
                if (lake) wet = set.still_at(path[i], path[i].w) != nullptr;
                else {
                    const PathHit h = nearest_on_path(*other, glm::vec2(path[i].x, path[i].z));
                    wet = h.dist < h.half + path[i].w;
                }
                if (!wet || back > 80.0f) break;
                ease = std::max(ease, back + width * (other ? 1.0f : 2.0f));
            }
        }
        float d = 0.0f;
        for (size_t k = 0; k < n; ++k) {
            const size_t i = at_end ? n - 1 - k : k;
            if (k > 0) {
                const size_t j = at_end ? i + 1 : i - 1;
                d += glm::length(glm::vec2(path[i].x - path[j].x, path[i].z - path[j].z));
            }
            if (d >= ease) break;
            const float w = 1.0f - d / ease;   // 1 at the mouth
            const float s = w * w * (3.0f - 2.0f * w);
            float level; glm::vec2 drift;
            target(glm::vec2(path[i].x, path[i].z), level, drift);
            path[i].y = path[i].y + (level - path[i].y) * s;
            calm[i] = std::min(calm[i], 1.0f - s);
            still[i] = drift;
        }
        // Run on into it, widening a little as a mouth does -- or, into a
        // river, turning with its current and kept between its banks.
        const float run = other ? std::max(4.0f, std::min(width * 3.0f, nearest_on_path(*other, E).half * 2.0f))
                                : std::max(6.0f, width * 3.0f);
        const int steps = std::max(3, static_cast<int>(run / 1.5f));
        std::vector<glm::vec4> more;
        std::vector<glm::vec2> more_still;
        glm::vec2 q = E, qdir = dir;
        for (int k = 1; k <= steps; ++k) {
            const float a = static_cast<float>(k) / steps;
            float level; glm::vec2 drift;
            float w = path[e].w * (1.0f + 0.5f * a);
            if (other) {
                const PathHit h = nearest_on_path(*other, q);
                qdir = glm::normalize(glm::mix(qdir, h.dir, 0.6f));
                q += qdir * (run / steps);
                const PathHit h2 = nearest_on_path(*other, q);
                const float keep = std::max(0.0f, h2.half - path[e].w * 0.5f);
                if (h2.dist > keep && h2.dist > 1e-4f) q = h2.point + (q - h2.point) * (keep / h2.dist);
                w = std::min(path[e].w, h2.half);
            } else {
                q += qdir * (run / steps);
            }
            target(q, level, drift);
            more.push_back(glm::vec4(q.x, level, q.y, w));
            more_still.push_back(drift);
        }
        if (at_end) {
            path.insert(path.end(), more.begin(), more.end());
            calm.insert(calm.end(), more.size(), 0.0f);
            fade.insert(fade.end(), more.size(), 1.0f);
            soft.insert(soft.end(), more.size(), 0.0f);
            still.insert(still.end(), more_still.begin(), more_still.end());
        } else {
            path.insert(path.begin(), more.rbegin(), more.rend());
            calm.insert(calm.begin(), more.size(), 0.0f);
            fade.insert(fade.begin(), more.size(), 1.0f);
            soft.insert(soft.begin(), more.size(), 0.0f);
            still.insert(still.begin(), more_still.rbegin(), more_still.rend());
        }
        // Fade from where it enters the other water to the end of the run-on,
        // its sides softening as soon as they are in that water.
        {
            const size_t m = path.size();
            const size_t ei = at_end ? m - more.size() - 1 : more.size();   // E's index now
            auto inside = [&](size_t i) {
                if (lake) return set.still_at(path[i], 0.0f) != nullptr;
                const PathHit h = nearest_on_path(*other, glm::vec2(path[i].x, path[i].z));
                return h.dist < h.half;
            };
            size_t entry = ei;
            for (size_t k = 1; k < m; ++k) {
                const size_t i = at_end ? ei - std::min(ei, k) : ei + k;
                if ((at_end && k > ei) || (!at_end && i >= m) || !inside(i)) break;
                entry = i;
            }
            std::vector<float> dd(m, 0.0f);
            float total = 0.0f;
            for (size_t k = 1; k < m; ++k) {
                const size_t i = at_end ? entry + k : entry - std::min(entry, k);
                if ((at_end && i >= m) || (!at_end && k > entry)) break;
                const size_t j = at_end ? i - 1 : i + 1;
                total += glm::length(glm::vec2(path[i].x - path[j].x, path[i].z - path[j].z));
                dd[i] = total;
            }
            total = std::max(total, 1e-3f);
            for (size_t i = 0; i < m; ++i) {
                const bool past = at_end ? i >= entry : i <= entry;
                if (!past) continue;
                const float u = dd[i] / total;
                fade[i] = 1.0f - u * u * (3.0f - 2.0f * u);
                soft[i] = std::min(1.0f, u * 4.0f);
            }
        }
        return true;
    };
    out.joined_end = join(true);
    out.joined_start = join(false);

    // A free end (a spring, or where a stretch stops) narrows to a rounded
    // tip. Not a start on another river's water: it flows on from there.
    auto taper = [&](bool at_end) {
        const size_t n = path.size();
        const float len = std::max(6.0f, path[at_end ? n - 1 : 0].w * 3.0f);
        float d = 0.0f;
        for (size_t k = 0; k < n; ++k) {
            const size_t i = at_end ? n - 1 - k : k;
            if (k > 0) {
                const size_t j = at_end ? i + 1 : i - 1;
                d += glm::length(glm::vec2(path[i].x - path[j].x, path[i].z - path[j].z));
            }
            if (d >= len) break;
            const float w = d / len;                                  // 0 at the tip
            path[i].w *= 0.15f + 0.85f * std::sqrt(w * (2.0f - w));   // a round end
        }
    };
    if (!out.joined_end) taper(true);
    if (!out.joined_start && !link.start_on_river) taper(false);

    // Waterfalls: where the path drops more than it runs, the water keeps its
    // level to a lip just before the foot and falls there as a near-upright
    // sheet; below it the pool churns white for a while.
    std::vector<float> churn(path.size(), 0.0f);
    {
        constexpr float kFall = 0.7f;   // drop per metre of run that counts as a fall
        std::vector<glm::vec4> fp;
        std::vector<float> fc, fm, ff, fso;
        std::vector<glm::vec2> fs;
        fp.reserve(path.size() + 8);
        for (size_t i = 0; i < path.size(); ++i) {
            if (i > 0) {
                const glm::vec4 a = path[i - 1], b = path[i];
                const glm::vec2 d(b.x - a.x, b.z - a.z);
                const float run = glm::length(d), drop = a.y - b.y;
                if (drop > 0.5f && drop > kFall * run && run > 1e-3f) {
                    const float sheet = std::min(run * 0.5f, 0.12f * drop + 0.15f);
                    glm::vec4 lip = b;
                    lip.x -= d.x / run * sheet;
                    lip.z -= d.y / run * sheet;
                    lip.y = a.y;
                    fp.push_back(lip);
                    fc.push_back(0.0f);
                    fm.push_back(calm[i - 1]);
                    ff.push_back(fade[i - 1]);
                    fso.push_back(soft[i - 1]);
                    fs.push_back(still[i - 1]);
                    const float len = std::max(3.0f, 1.5f * drop);
                    float dist = 0.0f;
                    for (size_t k = i; k < path.size(); ++k) {
                        if (k > i) dist += glm::length(glm::vec2(path[k].x - path[k - 1].x, path[k].z - path[k - 1].z));
                        if (dist >= len) break;
                        churn[k] = std::max(churn[k], 3.2f * (1.0f - dist / len));
                    }
                }
            }
            fp.push_back(path[i]);
            fc.push_back(churn[i]);
            fm.push_back(calm[i]);
            ff.push_back(fade[i]);
            fso.push_back(soft[i]);
            fs.push_back(still[i]);
        }
        path.swap(fp);
        churn.swap(fc);
        calm.swap(fm);
        fade.swap(ff);
        soft.swap(fso);
        still.swap(fs);
    }

    // The surface's velocity at each point: downstream, faster where it falls
    // steeply; joined water moves as that water does.
    const size_t n = path.size();
    out.flow.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const size_t j0 = i > 0 ? i - 1 : 0, j1 = i + 1 < n ? i + 1 : n - 1;
        glm::vec2 dir(path[j1].x - path[j0].x, path[j1].z - path[j0].z);
        const float run = glm::length(dir);
        dir = run > 1e-4f ? dir / run : glm::vec2(1.0f, 0.0f);
        const float speed = river_speed(flow_speed, path[j0].y - path[j1].y, run);
        out.flow[i] = dir * std::max(speed, churn[i]) * calm[i] + still[i] * (1.0f - calm[i]);
    }
    out.calm.swap(calm);
    out.fade.swap(fade);
    out.soft.swap(soft);
    out.churn.swap(churn);
    return out;
}

/// The water of a shaped river at p (xz): within its width, where it shows.
struct RiverHit {
    float level = 0.0f;
    glm::vec2 flow{0.0f};
    float half = 0.0f;
    float dist = 0.0f;
};
inline bool river_at(const ShapedRiver& r, const glm::vec2& p, RiverHit& hit) {
    if (r.path.size() < 2) return false;
    const PathHit h = nearest_on_path(r.path, p);
    if (h.dist > h.half) return false;
    const size_t i = h.seg;
    if (std::min(r.fade[i], r.fade[i + 1]) <= 0.0f && std::max(r.fade[i], r.fade[i + 1]) < 0.5f) return false;
    hit.level = h.level;
    hit.flow  = r.flow[i] + (r.flow[i + 1] - r.flow[i]) * h.t;
    hit.half  = h.half;
    hit.dist  = h.dist;
    return true;
}

// ---- Joining water with the tools (W4.1, 0.9.30) ----------------------------

/// Where a river end placed at p would join water: the nearest still water
/// (its shape; open water where the ground is below it) or river (its width)
/// within `reach` of p's edge, the point to put the end at -- `into` metres
/// inside the edge, so it lies in that water -- and the level there.
struct SnapHit {
    bool hit = false;
    glm::vec2 point{0.0f};   // world xz
    float level = 0.0f;
    int still = -1;          // index into set.still, or
    int river = -1;          // into the rivers
    float gap = 0.0f;        // how far p was from the water (0: already in it)
};
inline SnapHit snap_to_water(const WaterSet& set, const std::vector<RiverIn>& rivers, const glm::vec2& p, float reach,
                             float into, float step = 0.25f) {
    SnapHit best;
    best.gap = 1e9f;
    constexpr float kTau = 6.2831853f;
    for (size_t i = 0; i < set.still.size(); ++i) {
        const StillWater& l = set.still[i];
        if (!l.near(p, reach)) continue;
        auto wet = [&](const glm::vec2& q) { return set.has_water(l, q, 0.0f); };
        glm::vec2 q = p;
        float gap = 0.0f;
        bool found = wet(p);
        // Rings outward: the first wet sample is (about) the nearest water.
        for (float r = step; !found && r <= reach + 1e-4f; r += step) {
            const int k = std::max(8, static_cast<int>(std::ceil(kTau * r / step)));
            for (int a = 0; a < k && !found; ++a) {
                const float ang = kTau * static_cast<float>(a) / static_cast<float>(k);
                const glm::vec2 c = p + r * glm::vec2(std::cos(ang), std::sin(ang));
                if (wet(c)) { q = c; gap = r; found = true; }
            }
        }
        if (!found || gap >= best.gap) continue;
        glm::vec2 at = q;
        if (gap > 0.0f) {   // on in, while it stays water
            const glm::vec2 dir = (q - p) / gap;
            for (float s = into; s > 0.0f; s -= step)
                if (wet(q + dir * s)) { at = q + dir * s; break; }
        }
        best.hit = true;
        best.point = at;
        best.level = l.center.y;
        best.still = static_cast<int>(i);
        best.river = -1;
        best.gap = gap;
    }
    for (size_t j = 0; j < rivers.size(); ++j) {
        if (rivers[j].path.size() < 2) continue;
        const PathHit h = nearest_on_path(rivers[j].path, p);
        const float gap = std::max(0.0f, h.dist - h.half);
        if (gap > reach || gap >= best.gap) continue;
        const glm::vec2 out = h.dist > 1e-4f ? (p - h.point) / h.dist : glm::vec2(0.0f);
        best.hit = true;
        best.point = h.point + out * std::min(h.dist, std::max(0.0f, h.half - into));
        best.level = h.level;
        best.still = -1;
        best.river = static_cast<int>(j);
        best.gap = gap;
    }
    if (!best.hit) best.gap = 0.0f;
    return best;
}

/// Match a river's ends to the water they join (W4.1). Points are
/// (x, z, level, half width), downstream. From the end back, the points under
/// `end_level` are raised to it and the last one set to it: the river runs
/// into that water at its level, not under it. From the start on, the points
/// over `start_level` are lowered to it and the first one set to it: a river
/// out of a lake leaves at the lake's level and never stands above it. NaN:
/// that end joins nothing. Levels never rise downstream.
inline void match_river_ends(std::vector<glm::vec4>& path, float start_level, float end_level) {
    if (path.empty()) return;
    if (!std::isnan(start_level)) {
        for (size_t i = 0; i < path.size() && path[i].z > start_level; ++i) path[i].z = start_level;
        path.front().z = start_level;
    }
    if (!std::isnan(end_level)) {
        for (size_t i = path.size(); i-- > 0 && path[i].z < end_level;) path[i].z = end_level;
        path.back().z = end_level;
    }
    for (size_t i = 1; i < path.size(); ++i) path[i].z = std::min(path[i].z, path[i - 1].z);
}

/// Is a path point (its x, z) in some water? (W4.1: the water an end was put in.)
using InWater = std::function<bool(const glm::vec2&)>;

/// A river path's levels after some of its points moved (handles dragged).
/// Each moved point (`moved` > 0) lies no higher than its ground less `sink`
/// -- the water stands in its bed -- except the points at either end that are
/// in the water that end was put in (`in_start` / `in_end`; their ground is
/// that water's floor): those take its level. Then never rising downstream,
/// and the ends matched (match_river_ends). `ground` NaN: unknown, not capped.
inline void settle_river_levels(std::vector<glm::vec4>& path, const std::vector<float>& ground,
                                const std::vector<float>& moved, float sink, float start_level, const InWater& in_start,
                                float end_level, const InWater& in_end) {
    const size_t n = path.size();
    if (n == 0) return;
    auto at = [&](size_t i) { return glm::vec2(path[i].x, path[i].y); };
    size_t lead = 0, trail = n;
    if (!std::isnan(start_level) && in_start)
        while (lead < n && in_start(at(lead))) ++lead;
    if (!std::isnan(end_level) && in_end)
        while (trail > lead && in_end(at(trail - 1))) --trail;
    for (size_t i = 0; i < n; ++i) {
        if (i < lead) path[i].z = start_level;
        else if (i >= trail) path[i].z = end_level;
        else if (i < moved.size() && moved[i] > 0.0f && i < ground.size() && !std::isnan(ground[i]))
            path[i].z = std::min(path[i].z, ground[i] - sink);
    }
    for (size_t i = 1; i < n; ++i) path[i].z = std::min(path[i].z, path[i - 1].z);
    match_river_ends(path, start_level, end_level);
}

// ---- Editing a river's path (W4.2, 0.9.30) ---------------------------------
// Points (x, z, level, half width), downstream, as WaterComponent keeps them.

/// Turned round: the water runs the other way. Its level never rises
/// downstream, so on a slope the turned river stands level at its lowest
/// point (what water would do in that channel) -- `drop` tells how far it
/// still falls.
inline std::vector<glm::vec4> flip_river(std::vector<glm::vec4> path, float* drop = nullptr) {
    std::reverse(path.begin(), path.end());
    for (size_t i = 1; i < path.size(); ++i) path[i].z = std::min(path[i].z, path[i - 1].z);
    if (drop) *drop = path.size() >= 2 ? path.front().z - path.back().z : 0.0f;
    return path;
}

/// Longer, out to `to` (x, z) from its end (or its start): points every
/// `step` metres along the straight line there, as wide as that end. Their
/// level follows `ground` (NaN: unknown) less `sink`, and never rises
/// downstream -- going on from the end it only falls, going back from the
/// start it only rises.
inline std::vector<glm::vec4> extend_river(std::vector<glm::vec4> path, const glm::vec2& to, bool at_start, float step,
                                           const std::function<float(const glm::vec2&)>& ground, float sink) {
    if (path.empty() || step <= 0.0f) return path;
    const glm::vec4 e = at_start ? path.front() : path.back();
    const glm::vec2 from(e.x, e.y);
    const float len = glm::length(to - from);
    const int n = static_cast<int>(std::ceil(len / step));
    if (n < 1) return path;
    std::vector<glm::vec4> add;
    float lv = e.z;
    for (int k = 1; k <= n; ++k) {
        const glm::vec2 q = glm::mix(from, to, static_cast<float>(k) / n);
        const float g = ground ? ground(q) : std::numeric_limits<float>::quiet_NaN();
        if (!std::isnan(g)) lv = at_start ? std::max(lv, g - sink) : std::min(lv, g - sink);
        add.push_back(glm::vec4(q.x, q.y, lv, e.w));
    }
    if (at_start) {
        std::reverse(add.begin(), add.end());
        path.insert(path.begin(), add.begin(), add.end());
    } else {
        path.insert(path.end(), add.begin(), add.end());
    }
    return path;
}

/// Cut in two at point `at` (both keep it): the part above and the part below.
/// Empty when `at` is an end (nothing would be left on one side).
inline std::pair<std::vector<glm::vec4>, std::vector<glm::vec4>> split_river(const std::vector<glm::vec4>& path, size_t at) {
    if (at == 0 || at + 1 >= path.size()) return {};
    return {std::vector<glm::vec4>(path.begin(), path.begin() + static_cast<long>(at) + 1),
            std::vector<glm::vec4>(path.begin() + static_cast<long>(at), path.end())};
}

/// Does river `a` end where `b` starts (within `b`'s width, at least a metre)?
inline bool runs_into_start(const std::vector<glm::vec4>& a, const std::vector<glm::vec4>& b) {
    if (a.size() < 2 || b.size() < 2) return false;
    return glm::length(glm::vec2(a.back().x - b.front().x, a.back().y - b.front().y)) <= std::max(1.0f, b.front().w);
}

/// One river: `a` then `b` (b's points in a's coordinates), b's first points
/// within half a step of a's end dropped; levels never rising downstream.
inline std::vector<glm::vec4> merge_rivers(std::vector<glm::vec4> a, const std::vector<glm::vec4>& b, float step = 2.0f) {
    if (a.empty()) return b;
    size_t k = 0;
    while (k < b.size() && glm::length(glm::vec2(b[k].x - a.back().x, b[k].y - a.back().y)) < step * 0.5f) ++k;
    for (; k < b.size(); ++k) a.push_back(b[k]);
    for (size_t i = 1; i < a.size(); ++i) a[i].z = std::min(a[i].z, a[i - 1].z);
    return a;
}

}  // namespace schizo::scene::water
