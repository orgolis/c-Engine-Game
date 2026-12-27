// ====================
// world_check — headless verification of world streaming (World-streaming pillar)
// ====================
//
//   1. WorldGrid: pos↔cell, nearest-point distance, radius query.
//   2. StreamingManager: loads a block around the focus, incremental load/unload
//      as the focus moves, radius HYSTERESIS (band cells persist; only cells
//      beyond the unload radius drop), load→loaded state, callbacks.
//   3. FloatingOrigin: no rebase under threshold; rebase past it preserves the
//      absolute world position exactly and re-centres the focus near origin.
//   4. near_first.h: which models the graphics card has when not all of them fit. A
//      card is played through frame by frame: a flight, a jump, a step to and fro at
//      the border, two players, a map that fits.
//
// Pure CPU. Prints "world_check: ALL OK" + exits 0 on pass.

#include "world/world_grid.h"
#include "world/streaming_manager.h"
#include "world/floating_origin.h"
#include "world/near_first.h"

#include <glm/glm.hpp>
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace schizo::world;

namespace {
int g_checks = 0;
bool check(bool ok, const char* what) {
    ++g_checks;
    std::printf("  [%s] %s\n", ok ? "OK" : "FAIL", what);
    return ok;
}
// Message FIRST so the (variadic) condition may contain brace-init commas.
#define REQUIRE(msg, ...) do { if (!check((__VA_ARGS__), (msg))) { \
    std::printf("world_check: FAILED at '%s'\n", (msg)); return 1; } } while (0)
bool near(double a, double b, double e = 1e-4) { return std::abs(a - b) < e; }
bool has(const std::vector<CellCoord>& v, CellCoord c) {
    for (auto& e : v) if (e == c) return true; return false;
}

/// A card with a budget, and models on it. A frame does what the editor's does
/// (AssetMeshCache::frame): plans, lets go as much as is needed, brings some.
struct Card {
    struct Model { glm::vec3 at; float half; };
    std::vector<Model>     models;
    std::vector<NearFirst> all;
    NearFirstPlan          plan;
    uint64_t budget = 0, used = 0, most = 0;
    size_t   brought = 0, gone = 0, wrong_way = 0;

    void add(glm::vec3 at, float half, uint64_t bytes) {
        models.push_back({at, half});
        NearFirst t;
        t.size  = half;
        t.bytes = bytes;
        all.push_back(t);
    }
    void look(const std::vector<glm::vec3>& from) {
        for (size_t i = 0; i < models.size(); ++i) {
            all[i].distance = NearFirst::kNobody;
            for (const glm::vec3& p : from)
                all[i].distance = std::min(all[i].distance, distance_to_box(p, models[i].at - models[i].half, models[i].at + models[i].half));
            all[i].ahead = !from.empty() && models[i].at.x >= from[0].x;
        }
        plan_near_first(all, budget, plan);
    }
    void frame(const std::vector<glm::vec3>& from) {
        look(from);
        size_t next = 0;
        for (size_t n = 0; n < 8 && n < plan.fetch.size(); ++n) {
            NearFirst& t = all[plan.fetch[n]];
            while (used + t.bytes > budget && next < plan.go.size()) {
                NearFirst& old = all[plan.go[next++]];
                old.there = false;
                used -= old.bytes;
                ++gone;
                if (old.distance < t.distance) ++wrong_way;      // the nearer one has gone for the further one
            }
            if (used + t.bytes > budget) break;
            t.there = true;
            used += t.bytes;
            ++brought;
        }
        most = std::max(most, used);
    }
    /// Until nothing is missing that is wanted. How many frames that took, or -1.
    int rest(const std::vector<glm::vec3>& from) {
        for (int i = 0; i < 2000; ++i) {
            frame(from);
            look(from);
            if (plan.fetch.empty()) return i + 1;
        }
        return -1;
    }
    /// How far off the nearest one is that is missing, and the furthest that is there.
    float nearest_missing() const {
        float d = 1e30f;
        for (const NearFirst& t : all) if (!t.there && t.bytes <= budget) d = std::min(d, t.distance);
        return d;
    }
    /// (Without what only stays because nothing that is missing needs its room.)
    float furthest_there() const {
        float d = 0.0f;
        for (uint32_t i = 0; i < all.size(); ++i)
            if (all[i].there && std::find(plan.go.begin(), plan.go.end(), i) == plan.go.end()) d = std::max(d, all[i].distance);
        return d;
    }
};

/// A town: 60 x 60 models, 40 m apart, of 1 to 20 MB.
Card town(uint64_t budget) {
    Card c;
    c.budget = budget;
    uint32_t dice = 7;
    for (int z = 0; z < 60; ++z)
        for (int x = 0; x < 60; ++x) {
            dice = dice * 1664525u + 1013904223u;
            const uint32_t r = dice >> 8;
            c.add({static_cast<float>(x) * 40.0f, 0.0f, static_cast<float>(z) * 40.0f}, 1.0f + static_cast<float>(r % 15), (1 + r % 20) * 1000000ull);
        }
    return c;
}
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== world_check: world streaming ===\n");

    // ---- 1. Grid math -----------------------------------------------------
    {
        WorldGrid g(64.0f);
        REQUIRE("pos in cell (0,0)", g.to_cell({10, 0, 10}) == CellCoord{0, 0});
        REQUIRE("negative + next cell", g.to_cell({-1, 0, 70}) == CellCoord{-1, 1});
        REQUIRE("focus inside cell → 0", near(g.nearest_dist({0, 0, 0}, CellCoord{0, 0}), 0.0));
        REQUIRE("nearest-point distance to an adjacent cell",
                near(g.nearest_dist({128, 0, 0}, CellCoord{0, 0}), 64.0));
        std::vector<CellCoord> cells;
        g.cells_in_radius({32, 0, 32}, 10.0f, cells);
        REQUIRE("small radius at cell centre → just that cell",
                cells.size() == 1 && cells[0] == CellCoord{0, 0});
    }

    // ---- 2. Streaming with hysteresis -------------------------------------
    {
        int loads = 0, unloads = 0;
        StreamingManager sm(WorldGrid(64.0f), /*load*/150.0f, /*unload*/280.0f);
        sm.set_callbacks([&](const CellCoord&) { ++loads; },
                         [&](const CellCoord&) { ++unloads; });

        sm.update({0, 0, 0});
        const size_t n0 = sm.active_count();
        REQUIRE("initial update loads a block + fires callbacks",
                n0 > 0 && loads == static_cast<int>(n0));
        REQUIRE("cells start in Loading", sm.state({0, 0}) == CellState::Loading);
        // Complete every load the manager actually requested this update.
        const std::vector<CellCoord> requested = sm.last_loads();
        for (const CellCoord& c : requested) sm.mark_loaded(c);
        REQUIRE("mark_loaded transitions Loading → Loaded", sm.loaded_count() == n0);
        REQUIRE("far-but-in-load-radius cell is loaded", sm.state({-3, 0}) == CellState::Loaded);

        loads = unloads = 0;
        sm.update({200, 0, 0});
        REQUIRE("cell beyond unload radius is dropped",
                sm.state({-3, 0}) == CellState::Unloaded && has(sm.last_unloads(), {-3, 0}));
        REQUIRE("band cell (load<d<unload) STAYS loaded — hysteresis, no thrash",
                sm.state({-2, 0}) == CellState::Loaded && !has(sm.last_unloads(), {-2, 0}));
        REQUIRE("new cell within load radius of the moved focus is loaded",
                sm.state({3, 0}) != CellState::Unloaded && has(sm.last_loads(), {3, 0}));
        REQUIRE("the move both loads and unloads", unloads > 0 && loads > 0);

        loads = unloads = 0;
        sm.update({205, 0, 0});
        REQUIRE("sub-cell nudge causes no load/unload churn", loads == 0 && unloads == 0);
    }

    // ---- 3. Floating origin -----------------------------------------------
    {
        FloatingOrigin fo(/*threshold*/1024.0, /*snap*/64.0);
        glm::vec3 shift;
        REQUIRE("no rebase under the threshold", !fo.update({500, 0, 300}, shift));
        REQUIRE("no shift under threshold", shift == glm::vec3(0));

        const glm::vec3 focus_local(1500.0f, 0.0f, 0.0f);
        const glm::vec3 entity_local(1600.0f, 5.0f, 20.0f);
        const glm::dvec3 focus_world_before  = fo.to_world(focus_local);
        const glm::dvec3 entity_world_before = fo.to_world(entity_local);

        REQUIRE("rebase fires past the threshold", fo.update(focus_local, shift));
        const glm::vec3 focus_after  = focus_local + shift;
        const glm::vec3 entity_after = entity_local + shift;
        REQUIRE("focus re-centred near local origin after rebase",
                glm::length(focus_after) < 1024.0f);

        const glm::dvec3 focus_world_after  = fo.to_world(focus_after);
        const glm::dvec3 entity_world_after = fo.to_world(entity_after);
        REQUIRE("focus ABSOLUTE world position preserved across rebase",
                near(focus_world_after.x, focus_world_before.x) &&
                near(focus_world_after.z, focus_world_before.z));
        REQUIRE("entity ABSOLUTE world position preserved across rebase",
                near(entity_world_after.x, entity_world_before.x) &&
                near(entity_world_after.y, entity_world_before.y) &&
                near(entity_world_after.z, entity_world_before.z));
        REQUIRE("rebase shift snapped to the cell grid",
                near(std::fmod(shift.x, 64.0f), 0.0f));
    }

    // ---- 4. Near first ------------------------------------------------------
    {
        constexpr uint64_t MB = 1000000;
        // One may be nearer than another that is there by this much, and still has to wait.
        const auto behind = [](float d) { return d * 0.9f - 5.0f; };

        Card c = town(6000 * MB);
        const glm::vec3 start(300, 2, 300);
        c.frame({start});
        REQUIRE("the first that come are among the nearest", c.brought == 8 && c.furthest_there() < 150.0f);
        REQUIRE("a town of six times the budget: all that is wanted is there in the end", c.rest({start}) > 0 && !c.plan.all_fit);
        REQUIRE("the budget is held and used", c.most <= c.budget && c.used > c.budget * 9 / 10);
        REQUIRE("nothing nearer is missing while something further off is there", c.nearest_missing() >= behind(c.furthest_there()));

        bool right = true;
        int  slow = 0;
        for (int i = 0; i < 1500; ++i) {      // a flight across it, 1 m a frame
            const glm::vec3 at = start + glm::vec3(static_cast<float>(i), 0, static_cast<float>(i) * 0.5f);
            c.frame({at});
            if (i % 50 == 49) {
                const int frames = c.rest({at});
                right = right && frames > 0 && c.nearest_missing() >= behind(c.furthest_there());
                slow = std::max(slow, frames);
            }
        }
        REQUIRE("the same all along a flight across it", right && c.most <= c.budget);
        REQUIRE("which never lets go of the nearer one for the further one", c.wrong_way == 0 && c.gone > 100);

        // To and fro where one thing comes and another goes.
        const glm::vec3 here(1500, 2, 900);
        c.rest({here});
        c.rest({here + glm::vec3(4, 0, 0)});
        c.rest({here});
        size_t moved = c.brought + c.gone;
        for (int i = 0; i < 200; ++i) c.frame({here + glm::vec3(i % 2 ? 4.0f : 0.0f, 0, 0)});
        REQUIRE("a step to and fro 200 times: nothing comes and nothing goes", c.brought + c.gone == moved);
        for (int i = 0; i < 40; ++i) { c.look({here}); for (NearFirst& t : c.all) t.ahead = i % 2 == 0; c.frame({here}); }
        REQUIRE("nor from looking around", c.brought + c.gone == moved);

        // A jump to the other end.
        const glm::vec3 far_off(2300, 2, 2300);
        c.look({far_off});
        const size_t want = c.plan.fetch.size();
        const int    frames = c.rest({far_off});
        REQUIRE("a jump: what is there is wanted as soon as it can be, and the budget is held",
                want > 100 && frames > 0 && frames <= static_cast<int>(want / 8) + 2 && c.most <= c.budget && c.nearest_missing() >= behind(c.furthest_there()));

        // Two players far from each other.
        REQUIRE("two points that count", c.rest({start, far_off}) > 0);
        const auto around = [&](const glm::vec3& p) {
            size_t n = 0;
            for (size_t i = 0; i < c.all.size(); ++i)
                if (distance_to_box(p, c.models[i].at - c.models[i].half, c.models[i].at + c.models[i].half) < 150.0f) n += c.all[i].there ? 0 : 1;
            return n;
        };
        REQUIRE("nothing is missing around either of them", around(start) == 0 && around(far_off) == 0 && c.nearest_missing() >= behind(c.furthest_there()));

        // Less room, from one frame to the next: what goes is the furthest.
        c.rest({start});
        c.budget = 2000 * MB;
        c.look({start});
        uint64_t left = c.used;
        for (const uint32_t i : c.plan.go) left -= c.all[i].bytes;
        REQUIRE("with less room as much is let go as has to be, the furthest first",
                left <= c.budget && std::is_sorted(c.plan.go.begin(), c.plan.go.end(), [&](uint32_t a, uint32_t b) { return c.all[a].distance > c.all[b].distance; }));

        // A map that fits.
        Card small = town(80000 * MB);
        REQUIRE("a map that fits: all of it is there", small.rest({start}) > 0 && small.plan.all_fit && small.brought == small.all.size());
        for (int i = 0; i < 300; ++i) small.frame({glm::vec3(static_cast<float>(i * 97 % 2400), 2, static_cast<float>(i * 31 % 2400))});
        REQUIRE("and nothing of it ever goes", small.gone == 0 && small.plan.go.empty());

        // One that is larger than all the room does not keep the others out.
        Card odd;
        odd.budget = 100 * MB;
        odd.add({0, 0, 0}, 5.0f, 500 * MB);
        odd.add({50, 0, 0}, 5.0f, 60 * MB);
        odd.add({90, 0, 0}, 5.0f, 60 * MB);
        odd.add({130, 0, 0}, 5.0f, 10 * MB);
        REQUIRE("one that would not even fit alone is left out", odd.rest({glm::vec3(0)}) > 0 && odd.plan.too_large.size() == 1 && odd.all[1].there);
        REQUIRE("one further off does not slip in for a larger one before it", !odd.all[2].there && !odd.all[3].there);
        odd.all[1].there = odd.all[3].there = true;
        odd.look({});
        REQUIRE("what nobody uses is the first to go", odd.plan.go.size() == 2 && odd.plan.fetch.empty());

        // How much room there is.
        constexpr uint64_t GB = 1ull << 30;
        const uint64_t room = room_on_card({11 * GB, 3 * GB, 0, 0, 0});
        REQUIRE("the room is the driver's budget less what others use and a reserve", room < 8 * GB && room > 6 * GB - GB / 2);
        REQUIRE("what the models take themselves does not make it less", room_on_card({11 * GB, 8 * GB, 0, 0, 5 * GB}) == room);
        REQUIRE("nor what they gave back and the allocator keeps", room_on_card({11 * GB, 8 * GB, 6 * GB, 3 * GB, 2 * GB}) == room);
        REQUIRE("a full card leaves some room, one that says nothing all", room_on_card({4 * GB, 8 * GB, 0, 0, 0}) >= GB / 2 && room_on_card({}) == UINT64_MAX);
        SteadyRoom steady;
        steady.see(4 * GB, 0.0);
        bool same = true;
        for (int i = 1; i < 100; ++i) same = same && steady.see(4 * GB + (i % 2 ? 1 : -1) * static_cast<int64_t>(100ull << 20), i * 0.1) == 4 * GB;
        REQUIRE("a trembling number is a steady room", same);
        steady.see(2 * GB, 10.0);
        REQUIRE("less room for half a second is less room", steady.see(2 * GB, 10.6) == 2 * GB);
    }

    std::printf("world_check: ALL OK (%d checks)\n", g_checks);
    return 0;
}
