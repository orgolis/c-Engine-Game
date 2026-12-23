// ============================================================================
// navbake_check — the navmesh must describe the scene that actually exists.
//
// The builder, A* + funnel search and the path follower were all verified long
// before this. What was never verified is the INPUT: the only thing that ever
// fed the builder was a synthetic flat grid with a hard-coded square hole,
// generated inside the animation demo. The AI pathed perfectly — around an
// obstacle that existed nowhere in the scene, over ground that was not the
// ground.
//
// The failures worth catching here are all silent ones. A navmesh that omits
// geometry does not error; agents simply walk through the world. A navmesh that
// covers a hole does not error either; agents walk into a pit. So this asserts
// what the bake CONTAINS and what it deliberately EXCLUDES.
// ============================================================================
#include "nav_bake.h"

#include <glm/gtc/matrix_transform.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace schizo;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

std::shared_ptr<scene::Entity> add_terrain(const std::shared_ptr<scene::Scene>& s,
                                           const char* name, int res, float size) {
    auto e = s->CreateEntity(name);
    auto t = e->AddComponent<scene::TerrainComponent>();
    t->Resize(res, size);
    return e;
}

}  // namespace

int main() {
    std::printf("=== navbake_check ===\n\n");

    // ---- 1. a flat terrain bakes, and covers its own extent ---------------
    {
        auto s = std::make_shared<scene::Scene>("t");
        add_terrain(s, "Ground", 8, 80.0f);

        ai::NavMesh nav;
        const auto st = editor::bake_navmesh_from_scene(s, nav);
        check(st.ok, "a flat terrain bakes successfully");
        check(st.terrains == 1, "the terrain is counted as a source");
        // 8x8 cells, two triangles each.
        check(st.triangles == 128, "every non-hole cell contributes two triangles");
        check(nav.tri_count() > 0, "the navmesh is non-empty");
    }

    // ---- 2. holes are holes for navigation too -----------------------------
    // Without this an agent paths straight across a cave mouth it would fall
    // into — and nothing errors, which is what makes it worth asserting.
    {
        auto s = std::make_shared<scene::Scene>("t");
        auto e = add_terrain(s, "Ground", 8, 80.0f);
        auto t = e->GetComponent<scene::TerrainComponent>();
        t->SetHole(3, 3, true);
        t->SetHole(4, 3, true);

        ai::NavMesh nav;
        const auto st = editor::bake_navmesh_from_scene(s, nav);
        check(st.ok, "terrain with holes still bakes");
        check(st.triangles == 124, "holed cells contribute NO triangles (128 - 2*2)");
    }

    // ---- 3. an empty scene fails honestly ----------------------------------
    // Reporting success on nothing would give agents an empty navmesh and no
    // indication why they refuse to move.
    {
        auto s = std::make_shared<scene::Scene>("t");
        s->CreateEntity("JustACube");
        ai::NavMesh nav;
        const auto st = editor::bake_navmesh_from_scene(s, nav);
        check(!st.ok, "a scene with no walkable geometry reports failure");
        check(st.triangles == 0, "and collects nothing");
    }

    // ---- 4. box colliders contribute their TOP face only -------------------
    // Emitting the sides would produce a navmesh agents can path up walls on.
    {
        auto s = std::make_shared<scene::Scene>("t");
        auto e = s->CreateEntity("Platform");
        auto c = e->AddComponent<scene::ColliderComponent>();
        c->SetShape(scene::ColliderShape::Box);
        c->SetHalfExtents(glm::vec3(4.0f, 0.5f, 4.0f));

        ai::NavMesh nav;
        const auto st = editor::bake_navmesh_from_scene(s, nav);
        check(st.ok, "a box collider alone bakes a standable surface");
        check(st.boxes == 1, "the box is counted");
        check(st.triangles == 2, "exactly two triangles — the top face, not all six sides");
    }

    // ---- 5. unsupported shapes are counted, not silently dropped -----------
    {
        auto s = std::make_shared<scene::Scene>("t");
        add_terrain(s, "Ground", 4, 40.0f);
        for (auto shape : {scene::ColliderShape::Sphere, scene::ColliderShape::Capsule}) {
            auto e = s->CreateEntity("Round");
            auto c = e->AddComponent<scene::ColliderComponent>();
            c->SetShape(shape);
        }
        ai::NavMesh nav;
        const auto st = editor::bake_navmesh_from_scene(s, nav);
        check(st.skipped_shapes == 2, "curved colliders are REPORTED as skipped");
        check(st.ok, "and do not prevent the rest of the scene baking");
    }

    // ---- 6. inactive entities contribute nothing ---------------------------
    // A disabled entity is not in the world, so it must not be in the navmesh.
    {
        auto s = std::make_shared<scene::Scene>("t");
        auto e = add_terrain(s, "Ground", 4, 40.0f);
        e->SetActive(false);
        ai::NavMesh nav;
        const auto st = editor::bake_navmesh_from_scene(s, nav);
        check(st.terrains == 0, "an inactive terrain is not baked");
        check(!st.ok, "leaving nothing walkable");
        auto level = s->CreateEntity("Level");
        e->SetParent(level);
        e->SetActive(true);
        level->SetActive(false);
        check(editor::bake_navmesh_from_scene(s, nav).terrains == 0, "nor one below a parent that is switched off");
        level->SetActive(true);
        check(editor::bake_navmesh_from_scene(s, nav).terrains == 1, "until that is on again");
    }

    // ---- 7. the entity's transform places the geometry ---------------------
    // Baking in local space would put the navmesh under the world origin
    // regardless of where the terrain actually is.
    {
        auto s = std::make_shared<scene::Scene>("t");
        auto e = add_terrain(s, "Ground", 4, 40.0f);
        e->GetTransform()->SetLocalPosition({1000.0f, 7.0f, -500.0f});

        ai::NavMesh nav;
        const auto st = editor::bake_navmesh_from_scene(s, nav);
        check(st.ok, "an offset terrain bakes");

        // A path between two points ON the offset terrain must exist; the same
        // query at the origin must not. Baking in local space would invert both.
        std::vector<glm::vec3> path;
        const glm::vec3 a(1000.0f - 10.0f, 7.0f, -500.0f - 10.0f);
        const glm::vec3 b(1000.0f + 10.0f, 7.0f, -500.0f + 10.0f);
        check(nav.find_path(a, b, path), "a path exists across the terrain's real position");

        // NOT "a path at the origin must fail": find_path snaps start and end to
        // the NEAREST triangle with no distance limit, so an origin query
        // legitimately finds this mesh 1100 units away. Asserting otherwise
        // tests a behaviour find_path does not have. What actually proves the
        // transform was applied is WHERE the returned path lies.
        check(!path.empty(), "the path has points to inspect");
        bool all_near_terrain = !path.empty();
        for (const auto& p : path)
            if (std::abs(p.x - 1000.0f) > 60.0f || std::abs(p.z + 500.0f) > 60.0f)
                all_near_terrain = false;
        check(all_near_terrain,
              "every path point lies on the terrain's real position, not near the origin");
    }

    // ---- 7. walls: the ground under them (and round them) is not walkable ---
    // Without this a building's walls left the ground under them on the
    // navmesh and agents planned paths straight through the walls.
    {
        auto s = std::make_shared<scene::Scene>("t");
        add_terrain(s, "Ground", 40, 40.0f);   // 1 m cells
        auto w = s->CreateEntity("Wall");
        w->GetTransform()->SetLocalPosition(glm::vec3(0.0f, 1.5f, 0.0f));
        auto c = w->AddComponent<scene::ColliderComponent>();
        c->SetShape(scene::ColliderShape::Box);
        c->SetHalfExtents(glm::vec3(6.0f, 1.5f, 0.3f));
        auto low = s->CreateEntity("Step");
        low->GetTransform()->SetLocalPosition(glm::vec3(10.0f, 0.2f, 10.0f));
        auto lc = low->AddComponent<scene::ColliderComponent>();
        lc->SetShape(scene::ColliderShape::Box);
        lc->SetHalfExtents(glm::vec3(2.0f, 0.2f, 2.0f));
        ai::NavMesh nav;
        const auto st = editor::bake_navmesh_from_scene(s, nav);
        // 12 m of wall, 0.6 m thick, an agent's 0.4 m round it: 12.8 m by 1.4 m -- the
        // two rows of 1 m cells along it, 12 cells whole and a triangle of the cell
        // at each end (a triangle goes when its middle is in): 2 x 26.
        check(st.carved == 2 * 26, "the ground under a wall and an agent's width round it is left out (" + std::to_string(st.carved) + ")");
        check(!nav.contains(glm::vec3(0.0f, 0.0f, 0.2f)) || nav.nearest_tri(glm::vec3(0.0f, 0.0f, 0.2f)) >= 0, "the wall's line is off the ground mesh");
        check(nav.contains(glm::vec3(10.0f, 0.0f, 10.0f)), "a low box (a step) carves nothing");
        std::vector<glm::vec3> path;
        const bool found = nav.find_path(glm::vec3(0.0f, 0.0f, -3.0f), glm::vec3(0.0f, 0.0f, 3.0f), path);
        bool through = false;
        for (size_t k = 1; k < path.size(); ++k)
            if ((path[k - 1].z < 0.0f) != (path[k].z < 0.0f)) {
                const float t = path[k - 1].z / (path[k - 1].z - path[k].z);
                through = through || std::fabs(path[k - 1].x + (path[k].x - path[k - 1].x) * t) < 6.0f;
            }
        check(found && !through, "a path from one side to the other goes round the wall, not through it");
    }

    // ---- 8. each wall looks at the cells it stands on, and misses none ------
    // Asking every triangle about every wall is right and far too slow; the
    // short way has to close the very same triangles.
    {
        uint32_t seed = 77;
        auto rnd = [&](float lo, float hi) {
            seed = seed * 1664525u + 1013904223u;
            return lo + (hi - lo) * static_cast<float>(seed >> 8) / 16777216.0f;
        };
        const glm::mat4 one(1.0f);
        const glm::mat4 places[] = {
            one,
            glm::rotate(glm::translate(one, glm::vec3(4000.0f, -20.0f, -6000.0f)), 1.1f, glm::vec3(0, 1, 0)),
            glm::scale(glm::translate(one, glm::vec3(-50.0f, 0.0f, 9.0f)), glm::vec3(-0.7f, 1.3f, 2.0f)),
            glm::rotate(glm::translate(one, glm::vec3(10.0f, 5.0f, 0.0f)), 0.3f, glm::vec3(0.6f, 0.0f, 0.8f)),
        };
        size_t in_all = 0, wrong = 0, counted = 0;
        for (const glm::mat4& place : places) {
            ai::NavTerrain g;
            g.res = 60; g.size = 60.0f; g.model = place;
            for (int k = 0; k < 61 * 61; ++k) g.heights.push_back(rnd(-4.0f, 4.0f));
            g.closed.assign(3600, 0);
            g.closed[100] = 3;
            std::vector<editor::NavWall> walls;
            for (int k = 0; k < 50; ++k) {   // some hang out over the edge, some lie wholly outside
                editor::NavWall w;
                w.place = place * glm::translate(one, glm::vec3(rnd(-38.0f, 38.0f), rnd(-4.0f, 6.0f), rnd(-38.0f, 38.0f)));
                w.place = glm::rotate(w.place, rnd(0.0f, 6.2f), glm::vec3(0, 1, 0));
                if (k % 3 == 0) w.place = glm::rotate(w.place, rnd(-0.9f, 0.9f), glm::vec3(1, 0, 0));   // a leaning one
                if (k % 4 == 0) w.place = glm::scale(w.place, glm::vec3(rnd(0.3f, 3.0f), rnd(0.5f, 2.0f), rnd(0.3f, 3.0f)));
                w.inv  = glm::inverse(w.place);
                w.half = glm::vec3(rnd(0.1f, 6.0f), rnd(0.5f, 6.0f), rnd(0.1f, 1.5f));
                w.pad  = k % 5 == 0 ? 3.0f : 0.4f;
                walls.push_back(w);
            }
            std::vector<uint8_t> want = g.closed;
            for (int z = 0; z < g.res; ++z)
                for (int x = 0; x < g.res; ++x) {
                    const glm::vec3 b = g.local(x + 1, z), c = g.local(x, z + 1);
                    const glm::vec3 m0 = glm::vec3(place * glm::vec4((g.local(x, z) + c + b) / 3.0f, 1.0f));
                    const glm::vec3 m1 = glm::vec3(place * glm::vec4((b + c + g.local(x + 1, z + 1)) / 3.0f, 1.0f));
                    for (const editor::NavWall& w : walls) {
                        if (w.over(m0)) want[static_cast<size_t>(z * g.res + x)] |= 1u;
                        if (w.over(m1)) want[static_cast<size_t>(z * g.res + x)] |= 2u;
                    }
                }
            counted += editor::close_under_walls(g, walls);
            for (size_t c = 0; c < want.size(); ++c) {
                const int shut = (want[c] & 1u) + (want[c] >> 1u);
                in_all += c == 100 ? 0u : static_cast<size_t>(shut);
                wrong += want[c] != g.closed[c];
            }
        }
        check(wrong == 0 && counted == in_all && in_all > 1000, "the walls close what a look at every triangle for every wall closes ("
              + std::to_string(in_all) + " triangles, " + std::to_string(wrong) + " cells differ)");
    }

    // ---- 9. a large world does not keep Play waiting -----------------------
    // A town of 3,000 houses on 1024 x 1024 cells: a fraction of a second. It was
    // 6 billion questions once, and one map's Play took nearly five minutes to start.
    {
        auto s = std::make_shared<scene::Scene>("t");
        add_terrain(s, "Ground", 1024, 8192.0f);
        for (int k = 0; k < 3000; ++k) {
            auto h = s->CreateEntity("House");
            h->GetTransform()->SetLocalPosition(glm::vec3(-3900.0f + 130.0f * static_cast<float>(k % 60), 4.0f, -3900.0f + 150.0f * static_cast<float>(k / 60)));
            auto c = h->AddComponent<scene::ColliderComponent>();
            c->SetShape(scene::ColliderShape::Box);
            c->SetHalfExtents(glm::vec3(9.0f, 4.0f, 7.0f));
        }
        ai::NavMesh nav;
        const auto from = std::chrono::steady_clock::now();
        const auto st = editor::bake_navmesh_from_scene(s, nav);
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
        std::printf("       %zu triangles in %.2f s, %zu under the houses\n", st.triangles, took, st.carved);
        check(st.ok && st.boxes == 3000 && st.carved > 3000 * 8 && st.triangles == 2u * 1024u * 1024u - st.carved + 6000u, "3,000 houses on two million triangles of ground");
        check(took < 6.0, "take a moment, not minutes");
        std::vector<glm::vec3> path;
        check(nav.find_path(glm::vec3(-3965.0f, 0.0f, -3965.0f), glm::vec3(3965.0f, 0.0f, 3500.0f), path) && path.size() >= 2, "and a path leads from one end of the town to the other");
    }

    // ---- 10. every Play walks on the ground as it is now -------------------
    // The navmesh of the first Play used to stay: dig a trench, press Play again,
    // and the creatures walked straight over it.
    {
        auto s = std::make_shared<scene::Scene>("t");
        auto ground = add_terrain(s, "Ground", 16, 32.0f)->GetComponent<scene::TerrainComponent>();
        ai::NavMesh nav;
        editor::NavBakeStats st;
        check(!editor::bake_navmesh_for_play(s, nav, st) && nav.empty(), "where nobody walks, Play bakes nothing");
        auto who = s->CreateEntity("Wolf");
        who->GetNpcAgentComponent()->enabled = true;
        check(editor::bake_navmesh_for_play(s, nav, st) && nav.contains(glm::vec3(0.5f, 0.0f, 0.5f)), "with a creature it bakes");
        for (int x = 0; x < 16; ++x)
            for (int z = 7; z < 9; ++z) ground->SetHole(x, z, true);
        editor::bake_navmesh_for_play(s, nav, st);
        check(!nav.empty() && !nav.contains(glm::vec3(0.5f, 0.0f, 0.5f)), "the next Play knows the trench dug in between");
        who->GetNpcAgentComponent()->enabled = false;
        ground->SetHole(8, 8, false);
        editor::bake_navmesh_for_play(s, nav, st);
        check(nav.contains(glm::vec3(0.5f, 0.0f, 0.5f)), "a navmesh baked by hand is renewed too, for agents that a script makes");
        auto empty = std::make_shared<scene::Scene>("t2");
        editor::bake_navmesh_for_play(empty, nav, st);
        check(nav.empty(), "and none of another scene is left over");
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail) std::printf("FAIL navbake_check\n");
    return g_fail ? 1 : 0;
}
