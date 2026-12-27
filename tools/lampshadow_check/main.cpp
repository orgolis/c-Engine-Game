// ============================================================================
// lampshadow_check -- the tiles of the lamps' shadow map (lamp_tiles.h). Runs without a
// graphics card; lamp_shadow.glsl does the same sums.
//
//   [1] the tiles lie beside each other in the picture
//   [2] where a place is looked up is where drawing puts it, for every way a lamp shines
//   [3] a lamp sees everything its light gets to, and the filter stays inside the tile
//   [4] no two lamps share a tile, and one keeps its own while others come and go
//   [5] the large lamps come first when there is no room for all
//   [6] a lamp that stands still is not drawn again; one that moves is, at once
//   [7] every lamp has its turn, those with something moving sooner
// ============================================================================

#include "lamp_tiles.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <set>
#include <vector>

using namespace gws::renderer::gpu;

namespace {

int g_failed = 0;
void check(bool ok, const char* what) {
    std::printf("[%s] %s\n", ok ? "OK  " : "FAIL", what);
    g_failed += ok ? 0 : 1;
}

std::mt19937 rng(3);
float any(float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); }
glm::vec3 way() {
    for (;;) {
        const glm::vec3 v(any(-1, 1), any(-1, 1), any(-1, 1));
        if (const float l = glm::length(v); l > 0.1f && l < 1.0f) return v / l;
    }
}

/// A frame as LampShadows::choose does it. Gives back who was drawn.
std::set<uint64_t> frame(LampPlan& plan, const std::vector<Lamp>& lamps, uint64_t number, uint64_t moving = 0) {
    std::set<uint64_t> drawn;
    plan.choose(lamps, glm::vec3(0.0f));
    for (const LampPlan::Due& d : plan.due(lamps, number))
        if (plan.look(lamps[d.lamp], d.must, 1, lamps[d.lamp].id == moving, number)) drawn.insert(lamps[d.lamp].id);
    return drawn;
}

bool apart(const LampPlan& plan, const std::vector<Lamp>& lamps, uint32_t* with = nullptr) {
    std::set<uint32_t> used;
    uint32_t n = 0;
    for (const Lamp& l : lamps) {
        const uint32_t first = plan.first_tile(l.id);
        if (first == LampPlan::kNone) continue;
        ++n;
        for (uint32_t t = 0; t < l.tiles(); ++t)
            if (first + t >= LampTiles::kTiles || !used.insert(first + t).second) return false;
        if ((first < LampTiles::kLargeTiles) != (first + l.tiles() - 1 < LampTiles::kLargeTiles)) return false;
    }
    if (with) *with = n;
    return true;
}

}  // namespace

int main() {
    {   // [1]
        std::vector<bool> used(64 * 64, false);
        bool fit = true;
        for (uint32_t t = 0; t < LampTiles::kTiles; ++t) {
            const auto r = LampTiles::rect(t);
            for (uint32_t y = r.y / 64; y < (r.y + r.side) / 64; ++y)
                for (uint32_t x = r.x / 64; x < (r.x + r.side) / 64; ++x) {
                    fit = fit && x < 64 && y < 64 && !used[y * 64 + x];
                    if (x < 64 && y < 64) used[y * 64 + x] = true;
                }
        }
        check(fit, "[1] the tiles lie beside each other");
    }
    {   // [2] [3]
        bool same = true, seen = true, inside = true;
        for (int k = 0; k < 4000; ++k) {
            Lamp l;
            l.id = 1;
            l.spot = k % 2;
            l.at = {any(-50, 50), any(-5, 20), any(-50, 50)};
            l.dir = k % 40 == 1 ? glm::vec3(0.0f, -1.0f, 0.0f) : way();
            l.reach = any(2.0f, 60.0f);
            const float half = any(0.1f, 1.3f);
            l.outer_cos = std::cos(half);
            glm::vec3 to = way();
            if (l.spot) {   // within its cone
                const glm::vec3 side = glm::normalize(glm::cross(l.dir, way()));
                const float a = any(0.0f, half * 0.999f);
                to = l.dir * std::cos(a) + side * std::sin(a);
            }
            const glm::vec3 p = l.at + to * any(0.3f, l.reach * 0.99f);
            const uint32_t side = k % 3 ? LampTiles::kLarge : LampTiles::kSmall;
            const LampPlace a = lamp_place(l, side, p);
            seen = seen && a.in && a.deep > 0.0f && a.deep < 1.0f;
            const glm::vec4 c = lamp_view_proj(l, a.tile, side) * glm::vec4(p, 1.0f);
            const glm::vec3 q(glm::vec2(c) / c.w * 0.5f + 0.5f, c.z / c.w);
            same = same && glm::length(q - glm::vec3(a.on, a.deep)) < 2e-3f;
            const float edge = LampTiles::kBorder / static_cast<float>(side) * 0.99f;
            inside = inside && a.on.x >= edge && a.on.x <= 1.0f - edge && a.on.y >= edge && a.on.y <= 1.0f - edge;
        }
        check(same, "[2] looked up where it was drawn");
        check(seen, "[3] a lamp sees everything in its light");
        check(inside, "[3] and leaves the filter its border");
    }
    std::vector<Lamp> lamps;
    const auto add = [&](uint64_t id, bool spot, float away, float reach) {
        Lamp l;
        l.id = id; l.spot = spot; l.at = {away, 0.0f, 0.0f}; l.reach = reach;
        lamps.push_back(l);
    };
    {   // [4]
        LampPlan plan;
        bool ok = true, kept = true;
        for (uint64_t k = 1; k <= 14; ++k) add(k, k % 3 == 0, 3.0f + static_cast<float>(k) * 3.0f, 12.0f);
        for (uint64_t f = 1; f < 12; ++f) frame(plan, lamps, f);
        const uint32_t own = plan.first_tile(1);
        for (uint64_t f = 12; f < 300; ++f) {
            std::vector<Lamp> now;
            for (const Lamp& l : lamps) if (l.id == 1 || any(0, 1) < 0.7f) now.push_back(l);
            frame(plan, now, f);
            ok = ok && apart(plan, now);
            kept = kept && plan.first_tile(1) == own;
        }
        check(ok, "[4] no two lamps share a tile");
        check(kept, "[4] a lamp keeps its own while others come and go");
    }
    {   // [5]
        lamps.clear();
        for (uint64_t k = 1; k <= 60; ++k) add(k, false, 5.0f + static_cast<float>(k) * 2.0f, 10.0f);
        LampPlan plan;
        for (uint64_t f = 1; f < 40; ++f) frame(plan, lamps, f);
        uint32_t with = 0;
        const bool ok = apart(plan, lamps, &with);
        check(ok && with >= 21, "[5] as many as there is room for");
        bool first = true;
        for (uint64_t k = 1; k <= with; ++k) first = first && plan.first_tile(k) != LampPlan::kNone;
        check(first, "[5] the ones largest in the view");
    }
    {   // [6]
        lamps.clear();
        for (uint64_t k = 1; k <= 8; ++k) add(k, k % 2, 4.0f, 10.0f);
        LampPlan plan;
        size_t drawn = 0, later = 0;
        for (uint64_t f = 1; f < 10; ++f) drawn += frame(plan, lamps, f).size();
        for (uint64_t f = 10; f < 100; ++f) later += frame(plan, lamps, f).size();
        check(drawn == 8 && later == 0, "[6] each is drawn once while nothing moves");
        bool at_once = true;
        for (uint64_t f = 100; f < 120; ++f) { lamps[3].at.y += 0.1f; at_once = at_once && frame(plan, lamps, f).count(4) == 1; }
        check(at_once, "[6] a lamp that moves is drawn in every frame");
        // [7]
        uint64_t moved = 0, longest = 0, last = 120;
        for (uint64_t f = 120; f < 220; ++f)
            if (frame(plan, lamps, f, 6).count(6)) { ++moved; longest = std::max(longest, f - last); last = f; }
        check(moved > 30 && longest <= 4, "[7] where something moves the shadow follows");
    }
    std::printf("%s\n", g_failed ? "FAILED" : "lampshadow_check: all good");
    return g_failed ? 1 : 0;
}
