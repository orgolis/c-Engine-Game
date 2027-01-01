// ====================
// ai_check — headless verification of the AI systems (Stage 9)
// ====================
//
//   1. NavMesh: build a flat grid with a wall gap, verify A* + funnel finds a
//      path that (a) connects start→end, (b) stays on the mesh, (c) detours
//      around the wall (length > straight line), (d) is smooth (few corners).
//   2. NavMesh: an unreachable target (isolated island) returns no path.
//      A terrain as a grid of heights: the same answers as its triangles in a
//      list, wherever it lies; terrains side by side are one ground.
//   3. Behavior tree: selector(chase / patrol) with a blackboard — patrol when
//      no target, chase (move) when a target is seen; sequence running-memory;
//      inverter; cooldown one-shot-then-block.
//
// Pure CPU. Prints "ai_check: ALL OK" + exits 0 on pass.

#include "ai/navmesh.h"
#include "ai/behavior_tree.h"
#include "ai/nav_builder.h"
#include "ai/path_follow.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include <cstdint>

using namespace schizo::ai;

namespace {
int g_checks = 0;
bool check(bool ok, const char* what) {
    ++g_checks;
    std::printf("  [%s] %s\n", ok ? "OK" : "FAIL", what);
    return ok;
}
#define REQUIRE(c, w) do { if (!check((c), (w))) { \
    std::printf("ai_check: FAILED at '%s'\n", w); return 1; } } while (0)

// Add a quad (two CCW-from-above triangles) at grid cell (x,z), size 1x1.
void add_cell(std::vector<glm::vec3>& tv, int x, int z) {
    const glm::vec3 a(x + 0.0f, 0, z + 0.0f), b(x + 1.0f, 0, z + 0.0f);
    const glm::vec3 c(x + 1.0f, 0, z + 1.0f), d(x + 0.0f, 0, z + 1.0f);
    tv.insert(tv.end(), {a, b, c,  a, c, d});
}

float path_len(const std::vector<glm::vec3>& p) {
    float L = 0.0f;
    for (size_t i = 1; i < p.size(); ++i) L += glm::length(p[i] - p[i - 1]);
    return L;
}
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== ai_check: navmesh + behavior trees (Stage 9) ===\n");

    // ---- 1. NavMesh with a wall forcing a detour --------------------------
    // 10x10 floor. Wall = remove cells x==5 for z in [0..7] (a barrier from the
    // bottom edge with a gap at z 8,9 up top), so a path from bottom-left to
    // bottom-right must go up and around.
    {
        std::vector<glm::vec3> tv;
        for (int z = 0; z < 10; ++z)
            for (int x = 0; x < 10; ++x) {
                if (x == 5 && z <= 7) continue;   // wall with a gap at top
                add_cell(tv, x, z);
            }
        NavMesh nav;
        REQUIRE(nav.build(tv), "navmesh builds from walkable triangles");
        REQUIRE(nav.tri_count() == static_cast<size_t>((100 - 8) * 2),
                "triangle count matches (100 cells - 8 wall) x2");

        const glm::vec3 start(1.5f, 0, 1.5f);
        const glm::vec3 end(8.5f, 0, 1.5f);
        std::vector<glm::vec3> path;
        REQUIRE(nav.find_path(start, end, path), "path found across the barrier");
        REQUIRE(path.size() >= 2, "path has at least start+end");
        REQUIRE(glm::length(path.front() - start) < 0.01f, "path starts at start");
        REQUIRE(glm::length(path.back() - end) < 0.01f, "path ends at end");

        // Every corner sits on the mesh.
        bool on_mesh = true;
        for (const auto& p : path) if (nav.nearest_tri(p) < 0) on_mesh = false;
        REQUIRE(on_mesh, "every path corner is on the navmesh");

        const float straight = glm::length(end - start);      // ~7
        const float L = path_len(path);
        std::printf("       path: %zu corners, length %.2f (straight %.2f)\n",
                    path.size(), L, straight);
        REQUIRE(L > straight * 1.3f, "path detours around the wall (longer than straight)");
        REQUIRE(path.size() <= 6, "funnel keeps the path smooth (few corners)");

        // A clear straight shot on open floor should be ~straight + near 2 pts.
        std::vector<glm::vec3> open_path;
        nav.find_path(glm::vec3(1.5f, 0, 8.5f), glm::vec3(4.0f, 0, 8.5f), open_path);
        REQUIRE(open_path.size() == 2 &&
                std::abs(path_len(open_path) - 2.5f) < 0.1f,
                "open-floor path is a straight 2-point segment");
    }

    // ---- 2. Unreachable target (disconnected island) ----------------------
    {
        std::vector<glm::vec3> tv;
        add_cell(tv, 0, 0);            // island A
        add_cell(tv, 50, 50);          // island B (far, unconnected)
        NavMesh nav;
        REQUIRE(nav.build(tv), "two-island navmesh builds");
        std::vector<glm::vec3> path;
        const bool ok = nav.find_path(glm::vec3(0.5f, 0, 0.5f),
                                      glm::vec3(50.5f, 0, 50.5f), path);
        REQUIRE(!ok, "no path between disconnected islands");
    }

    // ---- 3. Behavior tree -------------------------------------------------
    {
        int patrol_ticks = 0, move_ticks = 0;
        BehaviorTree tree;
        auto root = std::make_unique<Selector>();
        // Chase: IF can_see_target THEN move_to_target.
        auto chase = std::make_unique<Sequence>();
        chase->add(make_condition([](Blackboard& bb) { return bb.get<bool>("can_see_target"); }));
        chase->add(make_action([&](Blackboard&, float) { ++move_ticks; return BtStatus::Success; }));
        root->add(std::move(chase));
        // Fallback: patrol.
        root->add(make_action([&](Blackboard&, float) { ++patrol_ticks; return BtStatus::Success; }));
        tree.set_root(std::move(root));

        Blackboard bb;
        bb.set<bool>("can_see_target", false);
        tree.tick(bb, 0.016f);
        REQUIRE(patrol_ticks == 1 && move_ticks == 0, "no target → patrols");

        bb.set<bool>("can_see_target", true);
        const BtStatus s = tree.tick(bb, 0.016f);
        REQUIRE(s == BtStatus::Success && move_ticks == 1 && patrol_ticks == 1,
                "target seen → chase runs move (patrol not run)");

        // Sequence running-memory: a Running action holds the sequence and
        // resumes at that child without re-running earlier ones.
        int cond_evals = 0, longact_runs = 0; bool finish = false;
        Sequence seq;
        seq.add(make_condition([&](Blackboard&) { ++cond_evals; return true; }));
        seq.add(make_action([&](Blackboard&, float) {
            ++longact_runs; return finish ? BtStatus::Success : BtStatus::Running; }));
        REQUIRE(seq.tick(bb, 0.016f) == BtStatus::Running, "sequence is Running on a Running child");
        seq.tick(bb, 0.016f);   // second tick
        REQUIRE(cond_evals == 1 && longact_runs == 2,
                "running-memory: condition not re-evaluated, action resumed");
        finish = true;
        REQUIRE(seq.tick(bb, 0.016f) == BtStatus::Success, "sequence completes when action succeeds");

        // Reactive selector: a patrol that is always Running does not stop a
        // chase from taking over the moment the target is seen, and the chase
        // stops again when it is lost (the plain Selector stays on patrol).
        {
            int chase_runs = 0, patrol_runs = 0;
            ReactiveSelector rs;
            auto ch = std::make_unique<ReactiveSequence>();
            ch->add(make_condition([](Blackboard& b) { return b.get<bool>("seen"); }));
            ch->add(make_action([&](Blackboard&, float) { ++chase_runs; return BtStatus::Running; }));
            rs.add(std::move(ch));
            rs.add(make_action([&](Blackboard&, float) { ++patrol_runs; return BtStatus::Running; }));
            Blackboard rb;
            rb.set<bool>("seen", false);
            rs.tick(rb, 0.016f); rs.tick(rb, 0.016f);
            rb.set<bool>("seen", true);
            rs.tick(rb, 0.016f);
            const bool took_over = chase_runs == 1 && patrol_runs == 2;
            rb.set<bool>("seen", false);
            rs.tick(rb, 0.016f);
            REQUIRE(took_over && chase_runs == 1 && patrol_runs == 3,
                    "reactive selector: chase takes over a running patrol when seen, and lets go when lost");
            // The plain Selector, for contrast: it stays on the running patrol.
            int c2 = 0, p2 = 0;
            Selector ms;
            auto ch2 = std::make_unique<Sequence>();
            ch2->add(make_condition([](Blackboard& b) { return b.get<bool>("seen"); }));
            ch2->add(make_action([&](Blackboard&, float) { ++c2; return BtStatus::Running; }));
            ms.add(std::move(ch2));
            ms.add(make_action([&](Blackboard&, float) { ++p2; return BtStatus::Running; }));
            Blackboard mb;
            mb.set<bool>("seen", false);
            ms.tick(mb, 0.016f);
            mb.set<bool>("seen", true);
            ms.tick(mb, 0.016f);
            REQUIRE(c2 == 0 && p2 == 2, "selector (with memory) resumes its running child -- why agents use the reactive one");
        }

        // Inverter.
        Inverter inv(make_condition([](Blackboard&) { return false; }));
        REQUIRE(inv.tick(bb, 0.016f) == BtStatus::Success, "inverter flips Failure→Success");

        // Cooldown: succeeds once, then blocks (Failure) for the duration.
        int cd_runs = 0;
        Cooldown cd(1.0f, make_action([&](Blackboard&, float) { ++cd_runs; return BtStatus::Success; }));
        REQUIRE(cd.tick(bb, 0.016f) == BtStatus::Success, "cooldown: first tick succeeds");
        REQUIRE(cd.tick(bb, 0.016f) == BtStatus::Failure && cd_runs == 1,
                "cooldown: blocks (child not re-run) during cooldown");
        // Tick until it fires again (don't overshoot into a second cooldown).
        BtStatus cs = BtStatus::Failure; int elapsed = 0;
        while (elapsed < 200 && (cs = cd.tick(bb, 0.016f)) != BtStatus::Success) ++elapsed;
        REQUIRE(cs == BtStatus::Success && cd_runs == 2 && elapsed >= 55,
                "cooldown: child runs again only after the ~1s cooldown elapses");
    }

    // ---- 4. NavMeshBuilder slope filter -----------------------------------
    {
        NavMeshBuilder b;
        b.set_max_slope_deg(45.0f);
        // Flat floor triangle (walkable) + a vertical wall triangle (steep).
        b.add_triangle({0, 0, 0}, {1, 0, 0}, {0, 0, 1});          // normal ~+Y
        b.add_triangle({0, 0, 0}, {0, 2, 0}, {0, 0, 1});          // normal ~±X (wall)
        REQUIRE(b.walkable_triangle_count() == 1,
                "builder keeps flat floor, drops the steep wall");
    }

    // ---- 5. Full agent: bake → path → steer → arrive ----------------------
    {
        // 12x12 floor with a wall at x==6, z<=9 (gap at top) forcing a detour.
        std::vector<glm::vec3> verts;
        std::vector<uint32_t>  idx;
        auto quad = [&](int x, int z) {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            verts.push_back({x + 0.0f, 0, z + 0.0f});
            verts.push_back({x + 1.0f, 0, z + 0.0f});
            verts.push_back({x + 1.0f, 0, z + 1.0f});
            verts.push_back({x + 0.0f, 0, z + 1.0f});
            idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
        };
        for (int z = 0; z < 12; ++z)
            for (int x = 0; x < 12; ++x) {
                if (x == 6 && z <= 9) continue;
                quad(x, z);
            }
        NavMeshBuilder builder;
        builder.add_indexed(verts, idx, glm::mat4(1.0f));
        NavMesh nav;
        REQUIRE(builder.build(nav), "builder bakes the floor navmesh");

        const glm::vec3 start(1.5f, 0, 1.5f), goal(10.5f, 0, 1.5f);
        std::vector<glm::vec3> path;
        REQUIRE(nav.find_path(start, goal, path), "agent gets a path to the goal");

        PathFollower follower;
        follower.set_path(path);

        // Simulate an agent stepping along the corridor.
        glm::vec3 pos = start;
        float yaw = 0.0f;
        bool on_mesh = true;
        int steps = 0;
        const float dt = 1.0f / 60.0f, spd = 3.0f;
        for (; steps < 2000 && !follower.arrived(); ++steps) {
            auto st = follower.steer(pos, spd, yaw);
            if (st.arrived) break;
            pos += st.velocity * dt;
            yaw = st.yaw;
            if (nav.nearest_tri(pos) < 0) on_mesh = false;
        }
        std::printf("       agent walked to (%.2f,%.2f) in %d steps (goal 10.5,1.5)\n",
                    pos.x, pos.z, steps);
        REQUIRE(follower.arrived() || glm::length(pos - goal) < 0.5f,
                "agent path-follows to the goal");
        REQUIRE(glm::length(pos - goal) < 0.6f, "agent ends near the goal");
        REQUIRE(on_mesh, "agent stayed on the navmesh the whole way");
        REQUIRE(steps < 2000, "agent arrived in a bounded number of steps");
    }

    // ---- the grid over the mesh: the answers looking at every triangle gives --
    {
        std::vector<glm::vec3> tv;
        for (int z = 0; z < 40; ++z)
            for (int x = 0; x < 40; ++x) add_cell(tv, x, z);
        const glm::vec3 fa(10, 3, 10), fb(14, 3, 10), fc(14, 3, 14), fd(10, 3, 14);   // a floor 3 m up over part of it
        tv.insert(tv.end(), {fa, fb, fc, fa, fc, fd});
        NavMesh nav;
        nav.build(tv);
        auto brute = [&](const glm::vec3& p, bool& inside) {
            // The rule: of the triangles holding p (XZ), the nearest in height; else the nearest centroid.
            int best = -1; float bd = 1e30f; inside = false;
            for (int t = 0; t < static_cast<int>(tv.size() / 3); ++t) {
                const glm::vec3 a = tv[t * 3], b = tv[t * 3 + 1], c = tv[t * 3 + 2];
                auto side = [](glm::vec3 p0, glm::vec3 p1, glm::vec3 q) { return (p1.x - p0.x) * (q.z - p0.z) - (p1.z - p0.z) * (q.x - p0.x); };
                const float s0 = side(a, b, p), s1 = side(b, c, p), s2 = side(c, a, p);
                const bool in = (s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0);
                if (in) {
                    const float d = std::fabs(a.y - p.y);   // flat triangles: their height is any corner's
                    if (!inside || d < bd) { bd = d; best = t; inside = true; }
                }
            }
            if (inside) return bd;
            for (int t = 0; t < static_cast<int>(tv.size() / 3); ++t) {
                const glm::vec3 cc = (tv[t * 3] + tv[t * 3 + 1] + tv[t * 3 + 2]) / 3.0f;
                bd = std::min(bd, glm::length(cc - p));
            }
            return bd;
        };
        uint32_t s = 12345u;
        auto rnd = [&s](float lo, float hi) { s = s * 1664525u + 1013904223u; return lo + (hi - lo) * ((s >> 8) & 0xFFFF) / 65535.0f; };
        int agree = 0, total = 0;
        for (int k = 0; k < 400; ++k) {
            const glm::vec3 p(rnd(-8.0f, 48.0f), rnd(-1.0f, 4.0f), rnd(-8.0f, 48.0f));
            bool inside = false;
            const float want = brute(p, inside);
            const int t = nav.nearest_tri(p);
            float got;
            if (inside) got = std::fabs(nav.height_on(t, p) - p.y);
            else {
                const glm::vec3 a = tv[t * 3], b = tv[t * 3 + 1], c = tv[t * 3 + 2];
                got = glm::length((a + b + c) / 3.0f - p);
            }
            ++total;
            if (std::fabs(got - want) < 1e-3f && nav.contains(p) == inside) ++agree;
        }
        std::printf("       grid vs every triangle: %d of %d points agree\n", agree, total);
        REQUIRE(agree == total, "the grid finds what a look at every triangle finds (on, off and beside the mesh)");
        REQUIRE(std::fabs(nav.height_on(nav.nearest_tri(glm::vec3(12, 2.8f, 12)), glm::vec3(12, 2.8f, 12)) - 3.0f) < 1e-4f &&
                std::fabs(nav.height_on(nav.nearest_tri(glm::vec3(12, 0.2f, 12)), glm::vec3(12, 0.2f, 12))) < 1e-4f,
                "stacked surfaces: the one at the point's height (a floor over the ground)");
        nav.translate(glm::vec3(100.0f, 0.0f, 0.0f));
        REQUIRE(std::fabs(nav.height_on(nav.nearest_tri(glm::vec3(112, 2.8f, 12)), glm::vec3(112, 2.8f, 12)) - 3.0f) < 1e-4f &&
                nav.contains(glm::vec3(105.5f, 0, 5.5f)) && !nav.contains(glm::vec3(5.5f, 0, 5.5f)),
                "the grid moves with the mesh (a rebase)");
    }

    // ---- 7. a terrain as a grid of heights ----------------------------------
    // The same ground twice: written out as triangles, and as a grid. Every
    // question has the same answer, wherever the terrain lies.
    {
        uint32_t seed = 20261223;
        auto rnd = [&](float lo, float hi) {
            seed = seed * 1664525u + 1013904223u;
            return lo + (hi - lo) * static_cast<float>(seed >> 8) / 16777216.0f;
        };
        struct Place { const char* what; glm::mat4 m; };
        const glm::mat4 one(1.0f);
        const Place places[] = {
            {"where it was made", one},
            {"far out and turned", glm::rotate(glm::translate(one, glm::vec3(2100.0f, 30.0f, -900.0f)), 0.7f, glm::vec3(0, 1, 0))},
            {"mirrored and stretched", glm::scale(glm::translate(one, glm::vec3(-300.0f, 0.0f, 40.0f)), glm::vec3(-1.0f, 1.0f, 1.4f))},
            {"tilted", glm::rotate(one, 0.06f, glm::vec3(1, 0, 0))},
        };
        for (const Place& pl : places) {
            NavTerrain g;
            g.res = 48; g.size = 72.0f; g.model = pl.m;
            for (int z = 0; z <= g.res; ++z)
                for (int x = 0; x <= g.res; ++x) g.heights.push_back(2.5f * std::sin(0.31f * static_cast<float>(x)) * std::cos(0.23f * static_cast<float>(z)));
            for (int z = 0; z < g.res; ++z)
                for (int x = 0; x < g.res; ++x) {
                    const bool wall = z == 24 && x > 5 && x < 40;   // to be walked round
                    g.closed.push_back(static_cast<uint8_t>(wall ? 3 : rnd(0.0f, 1.0f) < 0.06f ? 1 + static_cast<int>(rnd(0.0f, 2.99f)) : 0));
                }
            std::vector<glm::vec3> tv; std::vector<uint32_t> idx;
            for (int z = 0; z <= g.res; ++z) for (int x = 0; x <= g.res; ++x) tv.push_back(g.local(x, z));
            for (int z = 0; z < g.res; ++z)
                for (int x = 0; x < g.res; ++x) {
                    const uint32_t p = static_cast<uint32_t>(z * (g.res + 1) + x), q = p + 1, r = p + static_cast<uint32_t>(g.res) + 1, s = r + 1;
                    const uint8_t shut = g.closed[static_cast<size_t>(z * g.res + x)];
                    if ((shut & 1) == 0) idx.insert(idx.end(), {p, r, q});
                    if ((shut & 2) == 0) idx.insert(idx.end(), {q, r, s});
                }
            NavMeshBuilder as_list, as_grid;
            as_list.set_max_slope_deg(24.0f); as_grid.set_max_slope_deg(24.0f);   // some of it is too steep
            as_list.add_indexed(tv, idx, g.model);
            as_grid.add_terrain(g);
            NavMesh list, grid;
            REQUIRE(as_list.build(list) && as_grid.build(grid) && list.tri_count() == grid.tri_count() &&
                    as_grid.walkable_triangle_count() == grid.tri_count() && grid.tri_count() < 2u * 48u * 48u,
                    (std::string("a terrain ") + pl.what + ": the same triangles are walkable").c_str());
            for (int moved = 0; moved < 2; ++moved) {
                const glm::vec3 by = moved ? glm::vec3(-1024.0f, 0.0f, 512.0f) : glm::vec3(0.0f);
                if (moved) { list.translate(by); grid.translate(by); }
                auto somewhere = [&](float beyond) {
                    return glm::vec3(g.model * glm::vec4(rnd(-36.0f - beyond, 36.0f + beyond), rnd(-3.0f, 3.0f), rnd(-36.0f - beyond, 36.0f + beyond), 1.0f)) + by;
                };
                auto middle = [](const NavMesh& m, int tri) { glm::vec3 v[3]; m.corners(tri, v); return (v[0] + v[1] + v[2]) / 3.0f; };
                int points = 0, paths = 0, found = 0;
                for (int k = 0; k < 500; ++k) {
                    const glm::vec3 p = somewhere(12.0f);
                    const int l = list.nearest_tri(p), t = grid.nearest_tri(p);
                    const bool on = list.contains(p);
                    if (on != grid.contains(p)) continue;
                    points += on ? std::fabs(list.height_on(l, p) - grid.height_on(t, p)) < 2e-3f
                                 : std::fabs(glm::length(middle(list, l) - p) - glm::length(middle(grid, t) - p)) < 2e-3f;
                }
                for (int k = 0; k < 120; ++k) {
                    const glm::vec3 from = somewhere(0.0f), to = somewhere(0.0f);
                    std::vector<glm::vec3> p, q;
                    const bool a = list.find_path(from, to, p), b = grid.find_path(from, to, q);
                    bool same = a == b && p.size() == q.size();
                    for (size_t i = 0; same && i < p.size(); ++i) same = glm::length(p[i] - q[i]) < 2e-3f;
                    paths += same; found += a;
                }
                std::printf("       %s%s: %d of 500 points, %d of 120 paths the same (%d lead there)\n", pl.what, moved ? ", after a rebase" : "", points, paths, found);
                REQUIRE(points == 500 && paths == 120 && found > 60, "and it answers as the list of its triangles does");
            }
        }

        // Terrains side by side are one ground, a gap between them is not.
        auto tile = [](float at_x) {
            NavTerrain g;
            g.res = 8; g.size = 16.0f; g.model = glm::translate(glm::mat4(1.0f), glm::vec3(at_x, 0.0f, 0.0f));
            g.heights.assign(81, 1.0f); g.closed.assign(64, 0);
            return g;
        };
        std::vector<glm::vec3> path;
        NavMesh two, apart;
        NavMeshBuilder b2, ba;
        b2.add_terrain(tile(0.0f)); b2.add_terrain(tile(16.0f)); b2.add_terrain(tile(32.0f)); b2.build(two);
        ba.add_terrain(tile(0.0f)); ba.add_terrain(tile(17.0f)); ba.build(apart);
        REQUIRE(two.find_path(glm::vec3(-5, 1, -5), glm::vec3(37, 1, 5), path) && path_len(path) < 1.1f * std::sqrt(42.0f * 42.0f + 100.0f),
                "a path goes on over three terrains that lie side by side");
        REQUIRE(!apart.find_path(glm::vec3(-5, 1, -5), glm::vec3(20, 1, 5), path), "but not over a gap between two");
        // The edge of a platform on the edge of a terrain: one goes on to the other.
        NavMeshBuilder bp;
        bp.add_terrain(tile(0.0f));
        bp.add_indexed({{8, 1, 0}, {12, 1, 0}, {12, 1, 2}, {8, 1, 2}}, {0, 2, 1, 0, 3, 2}, glm::mat4(1.0f));
        NavMesh plat;
        REQUIRE(bp.build(plat) && plat.find_path(glm::vec3(-5, 1, -5), glm::vec3(11, 1, 1), path) && path_len(path) < 1.1f * std::sqrt(16.0f * 16.0f + 6.0f * 6.0f),
                "and from a terrain onto a platform at its edge");
    }

    // Search after search, as a game with creatures does it: what one leaves behind must not
    // lead the next astray. On a ground of this size that once ended in a search without an end.
    {
        NavTerrain ground;
        ground.res = 236; ground.size = 236.0f;
        ground.heights.assign(237u * 237u, 0.0f);
        ground.closed.assign(236u * 236u, 0);
        NavMeshBuilder builder;
        builder.add_terrain(ground);
        NavMesh nav;
        REQUIRE(builder.build(nav), "a flat terrain of 236 x 236 cells builds");
        std::uint32_t seed = 3;
        const auto next = [&seed](float most) {
            seed = seed * 1664525u + 1013904223u;
            return (static_cast<float>(seed >> 8) / 16777216.0f * 2.0f - 1.0f) * most;
        };
        int lost = 0;
        for (int i = 0; i < 6000; ++i) {
            // (one after the other: the order decides what the numbers are)
            const float x = next(102.0f), z = next(102.0f), dx = next(14.0f), dz = next(14.0f);
            const glm::vec3 from(x, 0.0f, z), to = from + glm::vec3(dx, 0.0f, dz);
            std::vector<glm::vec3> path;
            if (!nav.find_path(from, to, path) || path_len(path) > glm::length(to - from) * 1.5f + 0.5f) ++lost;
        }
        REQUIRE(lost == 0, "6000 searches in a row all come to an end, and arrive");
    }

    std::printf("ai_check: ALL OK (%d checks)\n", g_checks);
    return 0;
}
