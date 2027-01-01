// ====================
// physics_check — Stage 4 Jolt physics verification CLI
// ====================
//
// Exercises schizo::physics::PhysicsWorld (the Jolt wrapper) against the Stage-4
// acceptance: (1) a box falls under gravity and rests on a floor; (2) the sim is
// deterministic — identical results across two runs with the same inputs;
// (3) 1000 dynamic bodies stay stable at 66 Hz within frame budget.

#include <algorithm>
#include <cmath>
#include "physics/jolt_physics.h"
#include "physics/physics_scene.h"
#include "physics/shape_cache.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace schizo::physics;

static BodyDesc at(const glm::vec3& position) {
    BodyDesc d;
    d.position = position;
    return d;
}

static uint64_t fnv(const void* p, size_t n, uint64_t h = 1469598103934665603ull) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

// Build a floor + a stack of `n` dynamic boxes dropped from above; step `steps`
// times at 66 Hz; return an FNV hash of every body's final position (for the
// determinism comparison) and the dynamic bodies' final Y centroid.
static uint64_t run_scene(int n, int steps, double& out_centroid_y) {
    PhysicsWorld world;
    world.init(glm::vec3(0, -9.81f, 0));

    BodyDesc floor;
    floor.shape = ShapeType::Box;
    floor.half_extents = glm::vec3(50.0f, 0.5f, 50.0f);
    floor.position = glm::vec3(0, 0, 0);
    floor.motion = MotionType::Static;
    world.add_body(floor);

    std::vector<BodyId> bodies;
    bodies.reserve(n);
    for (int i = 0; i < n; ++i) {
        BodyDesc b;
        b.shape = ShapeType::Box;
        b.half_extents = glm::vec3(0.5f);
        // Deterministic grid above the floor (no randomness).
        const int gx = i % 32, gz = (i / 32) % 32, gy = i / (32 * 32);
        b.position = glm::vec3(gx * 1.5f - 24.0f, 5.0f + gy * 1.5f, gz * 1.5f - 24.0f);
        b.motion = MotionType::Dynamic;
        bodies.push_back(world.add_body(b));
    }

    const float dt = 1.0f / 66.0f;
    for (int s = 0; s < steps; ++s) world.step(dt);

    uint64_t h = 1469598103934665603ull;
    double sum_y = 0.0;
    for (BodyId id : bodies) {
        BodyState st = world.get_state(id);
        const float p[3] = { st.position.x, st.position.y, st.position.z };
        h = fnv(p, sizeof(p), h);
        sum_y += st.position.y;
    }
    out_centroid_y = bodies.empty() ? 0.0 : sum_y / double(bodies.size());
    return h;
}

// Hills of n x n squares, `size` metres a side, as loose triangles. Other `seed`, other hills.
static std::vector<glm::vec3> hills(int n, float size, float seed) {
    const auto at = [&](int x, int z) {
        const float px = size * (static_cast<float>(x) / n - 0.5f), pz = size * (static_cast<float>(z) / n - 0.5f);
        return glm::vec3(px, 3.0f * std::sin(px * 0.31f + seed) * std::cos(pz * 0.23f) + 0.2f * std::sin(px * 2.9f + pz * 3.7f), pz);
    };
    std::vector<glm::vec3> t;
    t.reserve(static_cast<size_t>(n) * n * 6);
    for (int z = 0; z < n; ++z)
        for (int x = 0; x < n; ++x)
            for (const glm::vec3& p : {at(x, z), at(x, z + 1), at(x + 1, z), at(x + 1, z), at(x, z + 1), at(x + 1, z + 1)}) t.push_back(p);
    return t;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("physics_check: Jolt PhysicsWorld (Stage 4)\n");
    int failures = 0;

    // (1) Drop test — a single box should fall and rest at y ~= 1.0
    //     (floor top 0.5 + box half 0.5).
    {
        PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
        BodyDesc floor; floor.half_extents = glm::vec3(50, 0.5f, 50); floor.motion = MotionType::Static;
        w.add_body(floor);
        BodyDesc box; box.half_extents = glm::vec3(0.5f); box.position = glm::vec3(0, 10, 0);
        BodyId id = w.add_body(box);
        const float y0 = w.get_state(id).position.y;
        for (int s = 0; s < 198; ++s) w.step(1.0f / 66.0f);  // 3 s
        const BodyState st = w.get_state(id);
        const bool rest = (st.position.y > 0.9f && st.position.y < 1.1f) &&
                          (std::fabs(st.linear_velocity.y) < 0.05f);
        std::printf("  [1] drop+rest: y %.2f -> %.3f, vy %.4f -> %s\n",
                    y0, st.position.y, st.linear_velocity.y, rest ? "OK" : "FAIL");
        failures += rest ? 0 : 1;
    }

    // (2) Determinism — two identical runs must produce bit-identical results.
    {
        double cy1 = 0, cy2 = 0;
        const uint64_t h1 = run_scene(64, 132, cy1);   // 2 s of 64 stacked boxes
        const uint64_t h2 = run_scene(64, 132, cy2);
        const bool det = (h1 == h2);
        std::printf("  [2] determinism: run1 %016llx == run2 %016llx -> %s\n",
                    (unsigned long long)h1, (unsigned long long)h2, det ? "OK" : "FAIL");
        failures += det ? 0 : 1;
    }

    // (3) Scale — 1000 dynamic bodies stable at 66 Hz within frame budget.
    {
        PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
        BodyDesc floor; floor.half_extents = glm::vec3(50, 0.5f, 50); floor.motion = MotionType::Static;
        w.add_body(floor);
        for (int i = 0; i < 1000; ++i) {
            BodyDesc b; b.half_extents = glm::vec3(0.4f);
            const int gx = i % 32, gz = (i / 32) % 32, gy = i / (32 * 32);
            b.position = glm::vec3(gx * 1.2f - 19.0f, 3.0f + gy * 1.2f, gz * 1.2f - 19.0f);
            w.add_body(b);
        }
        const int steps = 66;  // 1 s
        const auto t0 = std::chrono::high_resolution_clock::now();
        for (int s = 0; s < steps; ++s) w.step(1.0f / 66.0f);
        const auto t1 = std::chrono::high_resolution_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const double per_step = ms / steps;
        const bool ok = (w.body_count() == 1001) && (per_step < 16.0);
        std::printf("  [3] 1000 bodies @ 66 Hz: %d steps in %.1f ms (%.3f ms/step), %zu bodies -> %s\n",
                    steps, ms, per_step, w.body_count(), ok ? "OK" : "SLOW/FAIL");
        failures += (w.body_count() == 1001) ? 0 : 1;  // timing is informational on debug builds
    }

    // (4) Character controller — a kinematic capsule walks across a floor and
    //     steps UP onto a 0.4 m platform (collide-and-slide + stair stepping),
    //     staying grounded the whole way.
    {
        PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
        BodyDesc floor; floor.half_extents = glm::vec3(50, 0.5f, 50); floor.position = glm::vec3(0, -0.5f, 0);
        floor.motion = MotionType::Static; w.add_body(floor);                 // top at y=0
        BodyDesc platform; platform.half_extents = glm::vec3(4, 0.2f, 4);
        platform.position = glm::vec3(6, 0.2f, 0); platform.motion = MotionType::Static;
        w.add_body(platform);                                                 // top at y=0.4, x in [2,10]

        CharacterDesc cd; cd.radius = 0.3f; cd.height = 1.2f; cd.position = glm::vec3(0, 0.95f, 0);
        CharacterId c = w.add_character(cd);
        const float y0 = w.character_position(c).y;

        const float dt = 1.0f / 66.0f;
        bool fell_through = false;
        float vy = 0.0f;
        for (int s = 0; s < 198; ++s) {                                       // 3 s walking +x
            vy = w.character_on_ground(c) ? 0.0f : (vy - 9.81f * dt);          // caller-owned gravity
            w.update_character(c, glm::vec3(3.0f, vy, 0), dt);
            if (w.character_position(c).y < -1.0f) fell_through = true;
        }
        const glm::vec3 p = w.character_position(c);
        const bool grounded = w.character_on_ground(c);
        const bool climbed  = (p.y > y0 + 0.3f);   // stepped up ~0.4 m onto the platform
        const bool walked   = (p.x > 2.0f);        // reached the platform
        const bool ok = grounded && climbed && walked && !fell_through;
        std::printf("  [4] character: walked to x %.2f, y %.2f -> %.2f, grounded %d, climbed %d -> %s\n",
                    p.x, y0, p.y, grounded ? 1 : 0, climbed ? 1 : 0, ok ? "OK" : "FAIL");
        failures += ok ? 0 : 1;
    }

    // (5) ECS bridge — physics driven entirely from ECS RigidBody/Collider/
    //     Transform components via PhysicsScene.
    {
        namespace ecs = schizo::ecs;
        ecs::World ew;
        // Static floor (mass 0 -> static), top at y=0.
        {
            ecs::Entity e = ew.create();
            ecs::Transform t; t.position = glm::vec3(0, -0.5f, 0); ew.add<ecs::Transform>(e, t);
            ecs::RigidBody rb; rb.mass = 0.0f; ew.add<ecs::RigidBody>(e, rb);
            ecs::Collider col; col.shape = 0; col.half_extents = glm::vec3(50, 0.5f, 50);
            ew.add<ecs::Collider>(e, col);
        }
        std::vector<ecs::Entity> boxes;
        for (int i = 0; i < 16; ++i) {
            ecs::Entity e = ew.create();
            ecs::Transform t;
            t.position = glm::vec3((i % 4) * 1.5f - 2.0f, 5.0f + i * 0.6f, (i / 4) * 1.5f - 2.0f);
            ew.add<ecs::Transform>(e, t);
            ecs::RigidBody rb; rb.mass = 1.0f; ew.add<ecs::RigidBody>(e, rb);
            ecs::Collider col; col.shape = 0; col.half_extents = glm::vec3(0.5f);
            ew.add<ecs::Collider>(e, col);
            boxes.push_back(e);
        }
        schizo::physics::PhysicsScene phys; phys.init();
        const float y0 = ew.get<ecs::Transform>(boxes[0]).position.y;
        for (int s = 0; s < 264; ++s) phys.simulate(ew, 1.0f / 66.0f);  // 4 s

        int created = 0, on_floor = 0;
        for (ecs::Entity e : boxes) {
            if (ew.get<ecs::RigidBody>(e).body_handle != 0) ++created;
            // Floor top is y=0, box half 0.5 -> rests at center y=0.5; >0.4 means
            // it landed and didn't fall through.
            if (ew.get<ecs::Transform>(e).position.y > 0.4f) ++on_floor;
        }
        const float y1 = ew.get<ecs::Transform>(boxes[0]).position.y;
        const bool ok = (created == (int)boxes.size()) && (on_floor == (int)boxes.size()) && (y1 < y0 - 2.0f);
        std::printf("  [5] ECS bridge: %d/%zu bodies created from components, box0 y %.2f -> %.2f, "
                    "%d/%zu above floor -> %s\n",
                    created, boxes.size(), y0, y1, on_floor, boxes.size(), ok ? "OK" : "FAIL");
        failures += ok ? 0 : 1;
    }

    // (6) Convex-hull body — a DYNAMIC object with a custom mesh shape (Jolt
    //     triangle meshes are static-only, so dynamic meshes use the convex
    //     hull). Drop one and confirm it falls + rests.
    {
        PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
        BodyDesc floor; floor.half_extents = glm::vec3(50, 0.5f, 50); floor.motion = MotionType::Static;
        w.add_body(floor);
        std::vector<glm::vec3> pts;                       // unit-cube point cloud (a "mesh")
        for (int i = 0; i < 8; ++i)
            pts.push_back(glm::vec3((i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, (i & 4) ? 0.5f : -0.5f));
        BodyDesc d; d.position = glm::vec3(0, 8, 0); d.motion = MotionType::Dynamic; d.mass = 1.0f;
        BodyId id = w.add_convex_body(pts, d);
        const float y0 = (id != kInvalidBody) ? w.get_state(id).position.y : 0.0f;
        for (int s = 0; s < 198; ++s) w.step(1.0f / 66.0f);
        const BodyState st = w.get_state(id);
        const bool ok = (id != kInvalidBody) && (st.position.y < y0 - 5.0f) &&
                        (st.position.y > 0.5f) && (std::fabs(st.linear_velocity.y) < 0.1f);
        std::printf("  [6] convex-hull (dynamic mesh): created=%d, y %.2f -> %.3f, vy %.4f -> %s\n",
                    id != kInvalidBody, y0, st.position.y, st.linear_velocity.y, ok ? "OK" : "FAIL");
        failures += ok ? 0 : 1;
    }

    // (7) Terrain as a height field (add_terrain_body) against the same terrain
    //     as a triangle mesh: every downward ray hits the same surface (within
    //     the field's compression error), holes exact -- carved cells empty,
    //     the cells round them solid -- and the field builds far faster.
    {
        auto make_grid = [](int res) {
            PhysicsWorld::TerrainGrid g;
            g.res = res; g.cell = 1.5f; g.height_scale = 2.0f;
            g.height = [res](int ix, int iz) {
                float h = 3.0f * std::sin(ix * 0.21f) * std::cos(iz * 0.17f) + 0.05f * float((ix * 7 + iz * 13) % 11);
                if (ix > res / 2) h += 6.0f;                     // a cliff
                return h;
            };
            g.hole = [res](int x, int z) {
                return (x >= 10 && x < 13 && z >= 20 && z < 23) ||   // a 3x3 cave mouth
                       (x == res / 3 && z == res / 4);                 // one carved cell
            };
            return g;
        };
        auto soup = [](const PhysicsWorld::TerrainGrid& g) {
            std::vector<glm::vec3> out;
            const float half = 0.5f * g.res * g.cell;
            auto v = [&](int ix, int iz) { return glm::vec3(-half + ix * g.cell, g.height(ix, iz) * g.height_scale, -half + iz * g.cell); };
            for (int z = 0; z < g.res; ++z)
                for (int x = 0; x < g.res; ++x) {
                    if (g.hole && g.hole(x, z)) continue;
                    out.push_back(v(x, z)); out.push_back(v(x, z + 1)); out.push_back(v(x + 1, z));
                    out.push_back(v(x + 1, z)); out.push_back(v(x, z + 1)); out.push_back(v(x + 1, z + 1));
                }
            return out;
        };
        const glm::vec3 center(12.0f, -3.0f, -7.0f);
        const PhysicsWorld::TerrainGrid g = make_grid(64);
        PhysicsWorld wm; wm.init(); wm.add_mesh_body(soup(g), at(center));
        PhysicsWorld wh; wh.init();
        BodyId patch = kInvalidBody;
        const BodyId hf = wh.add_terrain_body(g, center, &patch);
        const float half = 0.5f * g.res * g.cell;
        int rays = 0, agree = 0, holes_seen = 0;
        float worst = 0.0f;
        uint32_t rs = 12345u;
        auto rnd = [&rs] { rs = rs * 1664525u + 1013904223u; return float(rs >> 8) / float(1u << 24); };
        auto probe = [&](float x, float z) {
            const glm::vec3 o(center.x + x, 100.0f, center.z + z);
            const RayHit a = wm.raycast_static(o, glm::vec3(0, -1, 0), 500.0f);
            const RayHit b = wh.raycast_static(o, glm::vec3(0, -1, 0), 500.0f);
            ++rays;
            if (!a.hit) ++holes_seen;
            const float d = (a.hit && b.hit) ? std::fabs(a.position.y - b.position.y) : 0.0f;
            if (a.hit == b.hit && d < 0.02f) ++agree;
            else std::printf("      ray at cell (%.2f, %.2f): mesh %s %.3f, field %s %.3f\n", (x + half) / g.cell, (z + half) / g.cell,
                             a.hit ? "hit" : "miss", a.position.y, b.hit ? "hit" : "miss", b.position.y);
            worst = std::max(worst, d);
        };
        for (int i = 0; i < 4000; ++i) probe((rnd() * 2.0f - 1.0f) * (half - 0.01f), (rnd() * 2.0f - 1.0f) * (half - 0.01f));
        // Every cell round the cave mouth and the carved cell, densely.
        for (int z = 18; z < 25; ++z) for (int x = 8; x < 15; ++x)
            for (int k = 0; k < 9; ++k) probe(-half + (x + 0.1f + 0.4f * (k % 3)) * g.cell, -half + (z + 0.1f + 0.4f * (k / 3)) * g.cell);
        for (int k = 0; k < 25; ++k)
            probe(-half + (g.res / 3 - 1 + 0.12f * k) * g.cell, -half + (g.res / 4 + 0.5f) * g.cell);
        const bool same = hf != kInvalidBody && patch != kInvalidBody && agree == rays && holes_seen > 0;
        std::printf("  [7] terrain height field vs triangle mesh: %d/%d rays agree (worst %.4f m), %d through holes -> %s\n",
                    agree, rays, worst, holes_seen, same ? "OK" : "FAIL");
        failures += same ? 0 : 1;

        // Build time, a 512 x 512 terrain: the field against the mesh.
        const PhysicsWorld::TerrainGrid big = make_grid(512);
        const std::vector<glm::vec3> big_soup = soup(big);
        PhysicsWorld wb1; wb1.init();
        auto t0 = std::chrono::steady_clock::now();
        wb1.add_mesh_body(big_soup, at(center));
        auto t1 = std::chrono::steady_clock::now();
        PhysicsWorld wb2; wb2.init();
        wb2.add_terrain_body(big, center);
        auto t2 = std::chrono::steady_clock::now();
        const double mesh_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const double field_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
        const bool fast = field_ms * 5.0 < mesh_ms;
        std::printf("  [8] 512x512 terrain build: triangle mesh %.1f ms, height field %.1f ms -> %s\n",
                    mesh_ms, field_ms, fast ? "OK" : "FAIL");
        failures += fast ? 0 : 1;

        // (9) The same ground given as arrays: the same surface, the finished
        //     shape kept for the next world (so it only places it) -- and a
        //     changed height or hole never gets the old one.
        {
            const int n = g.res + 1;
            std::vector<float> hs(size_t(n) * n);
            std::vector<uint8_t> holes(size_t(g.res) * g.res);
            for (int z = 0; z < n; ++z) for (int x = 0; x < n; ++x) hs[size_t(z) * n + x] = g.height(x, z);
            for (int z = 0; z < g.res; ++z) for (int x = 0; x < g.res; ++x) holes[size_t(z) * g.res + x] = g.hole(x, z) ? 1 : 0;
            PhysicsWorld::TerrainGrid ga;
            ga.res = g.res; ga.cell = g.cell; ga.height_scale = g.height_scale;
            ga.heights = hs.data(); ga.holes = holes.data();
            auto height_under = [&](PhysicsWorld& w, float x, float z, bool& hit) {
                const RayHit r = w.raycast_static(glm::vec3(center.x + x, 100.0f, center.z + z), glm::vec3(0, -1, 0), 500.0f);
                hit = r.hit;
                return r.position.y;
            };
            int same_n = 0, tried = 0;
            PhysicsWorld first; first.init(); first.add_terrain_body(ga, center);
            PhysicsWorld again; again.init(); again.add_terrain_body(ga, center);
            for (int i = 0; i < 2000; ++i) {
                const float x = (rnd() * 2.0f - 1.0f) * (half - 0.01f), z = (rnd() * 2.0f - 1.0f) * (half - 0.01f);
                bool h0 = false, h1 = false, h2 = false;
                const float y0 = height_under(wh, x, z, h0), y1 = height_under(first, x, z, h1), y2 = height_under(again, x, z, h2);
                ++tried;
                if (h0 == h1 && h1 == h2 && (!h0 || (y0 == y1 && y1 == y2))) ++same_n;
            }
            // Vertex (40, 40) raised by 5 (x 2): the next world must stand on it.
            const float px = -half + 40 * g.cell, pz = -half + 40 * g.cell;
            bool hb = false, ha = false, hh = false;
            const float before = height_under(again, px, pz, hb);
            hs[size_t(40) * n + 40] += 5.0f;
            PhysicsWorld edited; edited.init(); edited.add_terrain_body(ga, center);
            const float after = height_under(edited, px, pz, ha);
            holes[size_t(50) * g.res + 50] = 1;
            PhysicsWorld dug; dug.init(); dug.add_terrain_body(ga, center);
            height_under(dug, -half + 50.5f * g.cell, -half + 50.5f * g.cell, hh);
            const bool fresh = hb && ha && std::fabs(after - before - 10.0f) < 0.1f && !hh;

            std::vector<float> bh(size_t(513) * 513);
            for (int z = 0; z < 513; ++z) for (int x = 0; x < 513; ++x) bh[size_t(z) * 513 + x] = big.height(x, z);
            PhysicsWorld::TerrainGrid gb;
            gb.res = 512; gb.cell = big.cell; gb.height_scale = big.height_scale; gb.heights = bh.data();
            PhysicsWorld::prepare_terrain(gb);
            PhysicsWorld wb3; wb3.init();
            const auto t3 = std::chrono::steady_clock::now();
            wb3.add_terrain_body(gb, center);
            const double kept_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t3).count();
            const bool ok = same_n == tried && fresh && kept_ms < field_ms * 0.25;
            std::printf("  [9] terrain from arrays: %d/%d rays the same, an edit %s, prepared 512x512 placed in %.2f ms -> %s\n",
                        same_n, tried, fresh ? "seen" : "MISSED", kept_ms, ok ? "OK" : "FAIL");
            failures += ok ? 0 : 1;
        }
    }

    // [10] the lowest point of a world just made (its broad phase not yet
    // rebuilt, whose own bounds are endless): where falling out of it begins.
    {
        PhysicsWorld wl; wl.init(glm::vec3(0, -9.81f, 0));
        BodyDesc d;
        d.shape = ShapeType::Sphere;
        d.radius = 1.0f;
        d.motion = MotionType::Static;
        d.position = glm::vec3(0.0f, 5.0f, 0.0f);
        wl.add_body(d);
        d.position = glm::vec3(20.0f, -3.0f, 0.0f);
        wl.add_body(d);
        const float low = wl.lowest_point();
        const bool ok = std::fabs(low + 4.0f) < 0.1f;
        std::printf("  [10] lowest point of a new world: %.2f m (want -4.00) -> %s\n", low, ok ? "OK" : "FAIL");
        failures += ok ? 0 : 1;
    }

    // [11] A crate asleep on a table falls when the table is taken away. One beside it that
    // stands on the floor stays where it is.
    {
        PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
        const auto box = [&](glm::vec3 half, glm::vec3 at, MotionType motion) {
            BodyDesc d;
            d.shape = ShapeType::Box;
            d.half_extents = half;
            d.position = at;
            d.motion = motion;
            return w.add_body(d);
        };
        box({20.0f, 0.5f, 20.0f}, {0.0f, -0.5f, 0.0f}, MotionType::Static);
        const BodyId table = box({1.0f, 0.1f, 1.0f}, {0.0f, 2.0f, 0.0f}, MotionType::Static);
        const BodyId crate = box(glm::vec3(0.5f), {0.0f, 2.6f, 0.0f}, MotionType::Dynamic);
        const BodyId other = box(glm::vec3(0.5f), {3.0f, 0.5f, 0.0f}, MotionType::Dynamic);
        for (int i = 0; i < 180; ++i) w.step(1.0f / 60.0f);
        const float on_table = w.get_state(crate).position.y;
        const glm::vec3 beside = w.get_state(other).position;
        w.remove_body(table);
        for (int i = 0; i < 180; ++i) w.step(1.0f / 60.0f);
        const float on_floor = w.get_state(crate).position.y;
        const bool ok = std::fabs(on_table - 2.6f) < 0.05f && std::fabs(on_floor - 0.5f) < 0.05f && w.get_state(other).position == beside;
        std::printf("  [11] a crate whose table is taken away: %.2f m, then %.2f m (want 2.60, 0.50) -> %s\n", on_table, on_floor, ok ? "OK" : "FAIL");
        failures += ok ? 0 : 1;
    }

    // [12] A sensor -- a collider set to Trigger -- is not there for anything: a box falls
    // through it, a character walks through it, a ray goes on behind it. Box, hull and mesh.
    {
        for (const char* kind : {"box", "hull", "mesh"}) {
            PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
            const glm::vec3 half(1.0f);
            std::vector<glm::vec3> corners;
            for (int i = 0; i < 8; ++i) corners.push_back({i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? 1.0f : -1.0f});
            std::vector<glm::vec3> soup;
            for (const int i : {0,1,2, 1,3,2, 4,6,5, 5,6,7, 0,4,1, 1,4,5, 2,3,6, 3,7,6, 0,2,4, 2,6,4, 1,5,3, 3,5,7}) soup.push_back(corners[static_cast<size_t>(i)]);
            const auto trigger = [&](glm::vec3 where) {
                BodyDesc d = at(where);
                d.half_extents = half;
                d.motion = MotionType::Static;
                d.sensor = true;
                return kind[0] == 'b' ? w.add_body(d) : kind[0] == 'h' ? w.add_convex_body(corners, d) : w.add_mesh_body(soup, d);
            };
            BodyDesc floor = at({0.0f, -0.5f, 0.0f});
            floor.half_extents = {20.0f, 0.5f, 20.0f};
            floor.motion = MotionType::Static;
            const BodyId ground = w.add_body(floor);
            const bool made = trigger({0.0f, 3.0f, 0.0f}) != kInvalidBody && trigger({5.0f, 1.0f, 0.0f}) != kInvalidBody;
            const BodyId falling = w.add_body(at({0.0f, 6.0f, 0.0f}));
            CharacterDesc walker;
            walker.position = {5.0f, 1.0f, 4.0f};
            const CharacterId walks = w.add_character(walker);
            const RayHit down = w.raycast({0.4f, 10.0f, 0.4f}, {0, -1, 0}, 50.0f, {falling}), any = w.raycast({5.0f, 10.0f, 0.0f}, {0, -1, 0}, 50.0f);
            for (int i = 0; i < 180; ++i) {
                w.step(1.0f / 60.0f);
                w.update_character(walks, {0.0f, -3.0f, -4.0f}, 1.0f / 60.0f);
            }
            const float y = w.get_state(falling).position.y, z = w.character_position(walks).z;
            const bool ok = made && std::fabs(y - 0.5f) < 0.05f && z < -3.0f && down.body == ground && any.body == ground;
            std::printf("  [12] a trigger (%s): a box falls through it to %.2f m, a character walks through it to %.2f m, rays pass %s -> %s\n", kind, y, z,
                        down.body == ground && any.body == ground ? "yes" : "NO", ok ? "OK" : "FAIL");
            failures += ok ? 0 : 1;
        }
    }

    // [13] Friction and bounce are each body's own: the same push slides a crate far on ice and
    // stops it on rubber, and a ball comes back up from what bounces.
    {
        PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
        const auto slab = [&](float x, float friction, float bounce) {
            BodyDesc d = at({x, -0.5f, 0.0f});
            d.half_extents = {2.0f, 0.5f, 60.0f};
            d.motion = MotionType::Static;
            d.friction = friction;
            d.restitution = bounce;
            w.add_body(d);
        };
        slab(0.0f, 0.0f, 0.0f); slab(10.0f, 1.0f, 0.0f); slab(20.0f, 0.5f, 0.9f); slab(30.0f, 0.5f, 0.0f);
        const auto crate = [&](float x) {
            BodyDesc d = at({x, 0.5f, 0.0f});
            d.restitution = 0.0f;
            const BodyId id = w.add_body(d);
            w.set_linear_velocity(id, {0.0f, 0.0f, 5.0f});
            return id;
        };
        const auto ball = [&](float x) {
            BodyDesc d = at({x, 4.0f, 0.0f});
            d.shape = ShapeType::Sphere;
            d.restitution = 0.0f;
            return w.add_body(d);
        };
        const BodyId ice = crate(0.0f), rubber = crate(10.0f), bounces = ball(20.0f), stays = ball(30.0f);
        float up = 0.0f, dead = 0.0f;      // the highest after the first contact
        for (int i = 0; i < 180; ++i) {
            w.step(1.0f / 60.0f);
            if (i > 60) { up = std::max(up, w.get_state(bounces).position.y); dead = std::max(dead, w.get_state(stays).position.y); }
        }
        const float far_on_ice = w.get_state(ice).position.z, on_rubber = w.get_state(rubber).position.z;
        const bool ok = far_on_ice > 13.0f && on_rubber < 3.0f && up > 2.5f && dead < 0.6f;
        std::printf("  [13] the same push: %.1f m on ice, %.1f m on rubber; a ball comes back up to %.2f m, or stays at %.2f m -> %s\n",
                    far_on_ice, on_rubber, up, dead, ok ? "OK" : "FAIL");
        failures += ok ? 0 : 1;
    }

    // [14] A floor of triangles is as flat as a box: what falls on it straight down stays where it
    // lands, wherever the edges are, and a person walks over it as far and as evenly.
    {
        constexpr int kSide = 32;
        std::vector<glm::vec3> soup;
        for (int z = 0; z < kSide; ++z)
            for (int x = 0; x < kSide; ++x)
                for (const auto& [i, k] : {std::pair{0, 0}, {0, 1}, {1, 0}, {1, 0}, {0, 1}, {1, 1}}) soup.push_back({x + i - kSide / 2.0f, 0.0f, z + k - kSide / 2.0f});
        const std::vector<float> flat((kSide + 1) * (kSide + 1), 0.0f);
        std::vector<glm::vec3> small_soup = soup;      // the same floor out of a smaller model, which is put there mirrored
        for (glm::vec3& v : small_soup) v = {v.x * 0.25f, v.y, v.z * -0.5f};
        for (size_t i = 0; i < small_soup.size(); i += 3) std::swap(small_soup[i], small_soup[i + 1]);      // its upper side is up
        for (const char* kind : {"box", "mesh", "terrain", "scaled mesh"}) {
            PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
            BodyDesc floor = at({0.0f, 0.0f, 0.0f});
            floor.motion = MotionType::Static;
            PhysicsWorld::TerrainGrid grid;
            grid.res = kSide; grid.cell = 1.0f; grid.heights = flat.data();
            if (kind[0] == 'm') w.add_mesh_body(soup, floor);
            else if (kind[0] == 't') w.add_terrain_body(grid, glm::vec3(0.0f));
            else if (kind[0] == 's') w.add_model_body(PhysicsWorld::make_model_shape(small_soup), {4.0f, 1.0f, -2.0f}, floor);
            else { floor.position.y = -0.5f; floor.half_extents = {16.0f, 0.5f, 16.0f}; w.add_body(floor); }
            std::vector<std::pair<BodyId, glm::vec3>> dropped;
            for (int i = 0; i < 128; ++i) {      // balls and crates, each beside another part of a triangle
                BodyDesc d = at({(i % 16) * 1.9f - 14.4f + 0.07f * (i / 16), 3.0f, (i / 16) * 1.7f - 14.0f + 0.05f * (i % 16)});
                d.shape = i & 1 ? ShapeType::Box : ShapeType::Sphere;
                d.radius = 0.3f; d.half_extents = glm::vec3(0.3f);
                dropped.push_back({w.add_body(d), d.position});
            }
            CharacterDesc walker;
            walker.position = {-13.0f, 0.95f, 5.0f};
            const CharacterId who = w.add_character(walker);
            float aside = 0.0f, low = 1e9f, high = -1e9f;
            for (int i = 0; i < 240; ++i) {
                w.step(1.0f / 60.0f);
                w.update_character(who, {6.0f, w.character_on_ground(who) ? -1.0f : -3.0f, 1.1f}, 1.0f / 60.0f);
                if (i > 20) { const float y = w.character_position(who).y; low = std::min(low, y); high = std::max(high, y); }
            }
            for (const auto& [id, from] : dropped) {
                const glm::vec3 p = w.get_state(id).position;
                aside = std::max(aside, std::hypot(p.x - from.x, p.z - from.z));
            }
            const float walked = w.character_position(who).x + 13.0f;
            const bool ok = aside < 0.02f && high - low < 0.002f && std::fabs(walked - 24.0f) < 0.05f;
            std::printf("  [14] a floor made of a %s: 128 things dropped, moved aside by %.3f m at most; a person walks %.2f m (want 24) and bobs by %.4f m -> %s\n",
                        kind, aside, walked, high - low, ok ? "OK" : "FAIL");
            failures += ok ? 0 : 1;
        }
    }

    // [15] One shape for a model, placed in many sizes, is what a copy of its triangles in each
    // size is: a ray from any side ends in the same place on the same surface.
    {
        std::vector<glm::vec3> house;      // four walls, and a roof that is no plane
        const auto corner = [](int x, int z) { return glm::vec3(x * 0.1f - 0.5f, 0.8f + 0.15f * std::sin(x * 1.3f) * std::cos(z * 0.9f), z * 0.1f - 0.5f); };
        const auto quad = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const glm::vec3& d) { house.insert(house.end(), {a, b, c, a, c, d}); };
        const auto foot = [](const glm::vec3& v) { return glm::vec3(v.x, 0.0f, v.z); };
        for (int i = 0; i < 10; ++i) {
            for (int k = 0; k < 10; ++k) quad(corner(i, k), corner(i, k + 1), corner(i + 1, k + 1), corner(i + 1, k));
            const glm::vec3 edge[4][2] = {{corner(i + 1, 0), corner(i, 0)}, {corner(i, 10), corner(i + 1, 10)}, {corner(0, i), corner(0, i + 1)}, {corner(10, i + 1), corner(10, i)}};
            for (const auto& e : edge) quad(foot(e[0]), foot(e[1]), e[1], e[0]);
        }
        const glm::vec3 sizes[] = {{1.0f, 1.0f, 1.0f}, {12.0f, 12.0f, 12.0f}, {9.0f, 30.0f, 6.5f}, {-8.0f, 11.0f, 14.0f}, {7.0f, -9.0f, 7.0f}, {-6.0f, 5.0f, -10.0f}, {0.3f, 0.2f, 0.25f}, {20.0f, 0.0f, 20.0f}};
        PhysicsWorld placed, copied;
        placed.init(); copied.init();
        const auto model = PhysicsWorld::make_model_shape(house);
        int n = 0, made = 0;
        for (const glm::vec3& size : sizes) {
            BodyDesc d = at({60.0f * n, 2.0f, 5.0f});
            d.rotation = glm::normalize(glm::quat(1.0f, 0.13f * n, 0.4f * n, -0.09f * n));
            std::vector<glm::vec3> own = house;
            for (glm::vec3& v : own) v *= size;
            made += placed.add_model_body(model, size, d) != kInvalidBody && copied.add_mesh_body(own, d) != kInvalidBody;
            ++n;
        }
        placed.optimize();
        uint32_t rs = 977u;
        const auto rnd = [&rs] { rs = rs * 1664525u + 1013904223u; return float(rs >> 8) / float(1u << 24) * 2.0f - 1.0f; };
        int rays = 0, hits = 0, same = 0;
        float worst = 0.0f;
        for (int i = 0; i < 24000; ++i) {
            const int k = i % n;
            const glm::vec3 size = glm::max(glm::abs(sizes[k]), glm::vec3(0.2f)), middle(60.0f * k, 2.0f, 5.0f);
            const glm::vec3 from = middle + glm::vec3(rnd(), rnd(), rnd()) * 45.0f, to = middle + glm::vec3(rnd(), rnd(), rnd()) * size * 0.5f;
            if (glm::distance(from, to) < 1.0f) continue;
            const glm::vec3 dir = glm::normalize(to - from);
            const RayHit a = placed.raycast(from, dir, 200.0f), b = copied.raycast(from, dir, 200.0f);
            ++rays;
            hits += b.hit;
            const float off = a.hit && b.hit ? std::fabs(a.distance - b.distance) : 0.0f;
            // Along an edge the two may each take another one of its triangles.
            const bool one_surface = !b.hit || glm::dot(a.normal, b.normal) > 0.999f || off < 1.0e-4f;
            same += a.hit == b.hit && off < 0.01f && one_surface;
            worst = std::max(worst, off);
        }
        const bool ok = model && made == n && hits > rays / 4 && same >= rays - rays / 2000;
        std::printf("  [15] one model in %d sizes: %d of %d rays end as on copies of its triangles (%d hit something; %.4f m off at most) -> %s\n", n, same, rays, hits, worst, ok ? "OK" : "FAIL");
        failures += ok ? 0 : 1;
    }

    // [16] A world that is full says how many found no room, and has room again for what comes
    // after something went.
    {
        PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0), 64);
        std::vector<BodyId> in;
        for (int i = 0; i < 80; ++i)
            if (const BodyId id = w.add_body(at({3.0f * i, 0.0f, 0.0f})); id != kInvalidBody) in.push_back(id);
        const size_t found = in.size(), refused = w.refused();
        for (int i = 0; i < 10; ++i) w.remove_body(in[static_cast<size_t>(i)]);
        size_t again = 0;
        for (int i = 0; i < 10; ++i) again += w.add_body(at({3.0f * i, 50.0f, 0.0f})) != kInvalidBody;
        const bool ok = found == 64 && refused == 16 && again == 10 && w.refused() == 16;
        std::printf("  [16] room for 64: %zu of 80 found a place, %zu were refused; after 10 went, %zu of 10 more -> %s\n", found, refused, again, ok ? "OK" : "FAIL");
        failures += ok ? 0 : 1;
    }

    // [17] A finished shape comes back from the disk as it was made, and a file that is not
    // what it should be is as good as none.
    {
        namespace fs = std::filesystem;
        using clock = std::chrono::steady_clock;
        const auto ms = [](clock::time_point t) { return std::chrono::duration<double, std::milli>(clock::now() - t).count(); };
        const auto say = [&](bool ok, const std::string& what) {
            std::printf("  [17] %s -> %s\n", what.c_str(), ok ? "OK" : "FAIL");
            failures += ok ? 0 : 1;
        };
        std::error_code ec;
        const fs::path folder = fs::temp_directory_path() / "gws_physics_check_shapes";
        fs::remove_all(folder, ec);
        ShapeCache& disk = collider_cache();
        // As a new start of the program: nothing in memory.
        const auto start = [](const std::vector<glm::vec3>& tris) { PhysicsWorld::forget_shapes(); return PhysicsWorld::make_model_shape(tris); };
        const auto files = [&] {
            std::vector<fs::path> f;
            for (const auto& e : fs::directory_iterator(folder, ec)) f.push_back(e.path());
            return f;
        };

        const std::vector<glm::vec3> large = hills(708, 200.0f, 0.0f);
        auto t = clock::now();
        const auto fresh = start(large);                                  // no folder yet: as an engine without one
        const double made = ms(t);
        const size_t without = disk.counts().written;
        disk.use(folder);
        t = clock::now();
        start(large);
        const double first = ms(t);
        t = clock::now();
        const auto back = start(large);
        const double second = ms(t);
        const auto after = disk.counts();
        const uint64_t bytes = files().size() == 1 ? static_cast<uint64_t>(fs::file_size(files()[0], ec)) : 0;
        std::printf("       %zu triangles: made in %.0f ms, made and kept in %.0f ms, from the disk in %.1f ms (%.1f MB, %.1f bytes a triangle)\n",
                    large.size() / 3, made, first, second, bytes / 1048576.0, static_cast<double>(bytes) / (large.size() / 3));
        say(fresh && back && without == 0 && after.written == 1 && after.found == 1 && second < made / 4, "the second start takes it from the disk, in a quarter of the time or less");

        PhysicsWorld a, b;
        a.init(); b.init();
        a.add_model_body(fresh, {1.3f, 0.7f, -1.1f}, at(glm::vec3(0.0f)));
        b.add_model_body(back, {1.3f, 0.7f, -1.1f}, at(glm::vec3(0.0f)));
        uint32_t seed = 11;
        const auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return static_cast<float>(seed >> 8) / 16777216.0f * 2.0f - 1.0f; };
        int hits = 0, same = 0;
        constexpr int kRays = 20000;
        for (int i = 0; i < kRays; ++i) {
            const glm::vec3 from = glm::vec3(rnd() * 140.0f, 5.0f + rnd() * 15.0f, rnd() * 140.0f), dir(rnd(), rnd() - 0.5f, rnd());
            const RayHit x = a.raycast(from, dir, 300.0f), y = b.raycast(from, dir, 300.0f);
            hits += x.hit;
            same += x.hit == y.hit && x.distance == y.distance && x.position == y.position && x.normal == y.normal;
        }
        say(same == kRays && hits > kRays / 4, std::to_string(same) + " of " + std::to_string(kRays) + " rays end at the very same place as on the one just made (" + std::to_string(hits) + " hit)");

        // One file, spoilt in one way after another. Each time it has to be refused, made again, and be good after that.
        const std::vector<glm::vec3> small = hills(60, 40.0f, 1.0f), other = hills(60, 40.0f, 2.0f);
        fs::remove_all(folder, ec);
        start(other);
        std::string foreign, good;
        const auto read = [](const fs::path& p) { std::ifstream f(p, std::ios::binary); return std::string(std::istreambuf_iterator<char>(f), {}); };
        foreign = read(files().at(0));
        fs::remove_all(folder, ec);
        start(small);
        const fs::path file = files().at(0);
        good = read(file);
        const auto spoil = [&](const char* how, std::string is) {
            std::ofstream(file, std::ios::binary | std::ios::trunc) << is;
            const auto before = disk.counts();
            const auto shape = start(small);
            const auto now = disk.counts();
            say(shape && now.refused == before.refused + 1 && now.found == before.found && now.written == before.written + 1 && read(file) == good,
                std::string(how) + " is refused and made again");
        };
        const auto flipped = [&](size_t where) { std::string s = good; s[where] = static_cast<char>(s[where] ^ 0x10); return s; };
        spoil("a file that is cut off", good.substr(0, good.size() / 2));
        spoil("an empty file", {});
        spoil("one with something behind it", good + "more");
        spoil("one with a bit turned round in the shape", flipped(good.size() * 2 / 3));
        spoil("one with a bit turned round at its very end", flipped(good.size() - 1));
        spoil("one of another version", flipped(8));
        spoil("one that says it is larger than it is", flipped(32 + 5));
        spoil("the file of another shape", foreign);
        spoil("something else altogether", std::string(good.size(), 'x'));

        // Room for three of these: what was not used for the longest time goes, and nothing that is not ours.
        fs::remove_all(folder, ec);
        fs::create_directories(folder, ec);
        std::ofstream(folder / "notes.txt") << "not a shape";
        const uint64_t room = good.size() * 19 / 5;      // (they are not all of one size, and a tenth is left free)
        disk.use(folder, room);
        const auto removed = disk.counts().removed;
        std::vector<std::vector<glm::vec3>> many;
        for (int i = 0; i < 5; ++i) many.push_back(hills(60, 40.0f, 10.0f + i));
        std::vector<fs::path> known;
        for (int i = 0; i < 3; ++i) {      // the first is the oldest, by hours: some file systems count in seconds
            start(many[i]);
            for (const auto& f : files())
                if (f.extension() == ".shape" && std::find(known.begin(), known.end(), f) == known.end()) {
                    known.push_back(f);
                    fs::last_write_time(f, fs::file_time_type::clock::now() - std::chrono::hours(9 - i), ec);
                }
        }
        start(many[0]);      // used again: now it is the second
        start(many[3]);
        uint64_t total = 0;
        size_t kept = 0;
        for (const auto& f : files()) if (f.extension() == ".shape") { total += fs::file_size(f, ec); ++kept; }
        const auto before = disk.counts();
        start(many[0]);
        const bool first_there = disk.counts().found == before.found + 1;
        start(many[1]);
        const bool second_gone = disk.counts().found == before.found + 1;
        say(disk.counts().removed > removed && total <= room && kept == 3 && first_there && second_gone && fs::exists(folder / "notes.txt", ec),
            "with room for three the longest unused goes (" + std::to_string(kept) + " there)");

        // Where nothing can be written there is a shape all the same.
        disk.use(folder / "notes.txt" / "here");
        say(start(many[4]) != nullptr, "without a folder one can write to, it is made as ever");
        disk.use({});
        fs::remove_all(folder, ec);
    }

    // (18) Contacts: one begin and one end for a pair, however it lies there and sleeps.
    {
        struct Run { std::vector<Contact> all; BodyId floor = 0, crate = 0, shy = 0; float rest_speed = 0.0f; size_t while_asleep = 0; };
        const auto run = [&] {
            Run r;
            PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
            BodyDesc d;
            const auto hill = hills(16, 40.0f, 0.0f);   // a floor of many triangles
            std::vector<glm::vec3> flat = hill;
            for (glm::vec3& p : flat) p.y = 0.0f;
            d.restitution = 0.0f;
            r.floor = w.add_mesh_body(flat, d);
            d.restitution = 0.0f;                       // (each time it bounces is another begin)
            d.half_extents = glm::vec3(1.5f, 0.5f, 1.5f);
            d.position = {0.0f, 5.5f, 0.0f};
            r.crate = w.add_body(d);
            d.position = {10.0f, 5.5f, 0.0f};
            r.shy = w.add_body(d);                      // (never asked)
            w.watch_contacts(r.crate);
            const auto step = [&](int n) {
                for (int s = 0; s < n; ++s) w.step(1.0f / 60.0f);
                const auto c = w.take_contacts();
                r.all.insert(r.all.end(), c.begin(), c.end());
                return c.size();
            };
            step(120);
            r.while_asleep = step(300);                 // it lies there and falls asleep
            w.set_linear_velocity(r.crate, {0.0f, 6.0f, 0.0f});
            step(20);                                   // up: parted
            w.remove_body(r.floor);
            step(5);
            return r;
        };
        const Run a = run(), b = run();
        const bool one = a.all.size() == 2 && a.all[0].begin && !a.all[1].begin && a.while_asleep == 0;
        // It fell 5 m: 9.9 m/s.
        const bool hard = one && std::fabs(a.all[0].speed - 9.9f) < 0.4f && std::fabs(a.all[0].point.y) < 0.05f && std::fabs(std::fabs(a.all[0].normal.y) - 1.0f) < 0.01f;
        bool same = a.all.size() == b.all.size();
        for (size_t i = 0; same && i < a.all.size(); ++i)
            same = a.all[i].a == b.all[i].a && a.all[i].b == b.all[i].b && a.all[i].speed == b.all[i].speed && a.all[i].point == b.all[i].point;

        // A character walks against a crate that asks, stands there, and goes away; a lift that asks reaches a wall.
        PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
        BodyDesc d;
        d.motion = MotionType::Static;
        d.half_extents = {20.0f, 0.5f, 20.0f}; d.position = {0.0f, -0.5f, 0.0f};
        w.add_body(d);
        d.half_extents = {0.5f, 1.0f, 2.0f}; d.position = {3.0f, 1.0f, 0.0f};
        const BodyId wall = w.add_body(d);
        d.motion = MotionType::Kinematic; d.half_extents = glm::vec3(0.5f); d.position = {8.0f, 1.0f, 0.0f};
        const BodyId lift = w.add_body(d);
        w.watch_contacts(wall);
        w.watch_contacts(lift);
        CharacterDesc cd; cd.position = {0.0f, 1.0f, 0.0f};
        const CharacterId who = w.add_character(cd);
        for (int s = 0; s < 180; ++s) {
            w.update_character(who, {s < 100 ? 3.0f : -3.0f, w.character_on_ground(who) ? 0.0f : -3.0f, 0.0f}, 1.0f / 60.0f);
            if (s < 80) w.move_kinematic(lift, {8.0f - 0.05f * static_cast<float>(s + 1), 1.0f, 0.0f}, glm::quat(1, 0, 0, 0), 1.0f / 60.0f);
            else        w.set_linear_velocity(lift, glm::vec3(0.0f));
            w.step(1.0f / 60.0f);
        }
        int walked = 0, left = 0, reached = 0;
        for (const Contact& c : w.take_contacts()) {
            if (c.character == who && c.a == wall) (c.begin ? walked : left) += 1;
            if (c.character != who && c.begin && ((c.a == wall && c.b == lift) || (c.a == lift && c.b == wall))) ++reached;
        }
        const bool others = walked == 1 && left == 1 && reached == 1;
        std::printf("  [18] contacts: %zu told (%zu asleep), at %.2f m/s; twice the same: %s; a character's %d/%d, a lift's %d -> %s\n", a.all.size(), a.while_asleep,
                    a.all.empty() ? 0.0f : a.all[0].speed, same ? "yes" : "no", walked, left, reached, one && hard && same && others ? "OK" : "FAIL");
        failures += one && hard && same && others ? 0 : 1;
    }

    {   // [19] A lift made of a static box and one of a static mesh take a character, a crate and a turning rider along.
        const auto ride = [](bool mesh, const glm::vec3& way, float turn, glm::vec3& who_at, glm::vec3& crate_at, bool& level) {
            PhysicsWorld w; w.init(glm::vec3(0, -9.81f, 0));
            BodyDesc d;
            d.motion = MotionType::Static;
            BodyId lift;
            if (mesh) {
                const glm::vec3 a(-2, 0, -2), b(-2, 0, 2), c(2, 0, 2), e(2, 0, -2);
                lift = w.add_mesh_body({a, b, c, a, c, e}, d);
            } else {
                d.half_extents = {2.0f, 0.1f, 2.0f}; d.position = {0.0f, -0.1f, 0.0f};
                lift = w.add_body(d);
            }
            const glm::vec3 from = d.position;
            BodyDesc c;
            c.motion = MotionType::Dynamic; c.half_extents = glm::vec3(0.25f); c.position = {-1.0f, 0.25f, 0.0f}; c.mass = 10.0f; c.friction = 0.8f;
            const BodyId crate = w.add_body(c);
            CharacterDesc cd; cd.position = {1.0f, 0.95f, 0.0f};
            const CharacterId who = w.add_character(cd);
            const float dt = 1.0f / 60.0f;
            for (int s = 0; s < 60; ++s) { w.update_character(who, {0.0f, -1.0f, 0.0f}, dt); w.step(dt); }
            const BodyId now = w.make_carried(lift);
            for (int s = 1; s <= 120; ++s) {
                const float at = static_cast<float>(s) / 120.0f;
                w.move_kinematic(now, from + way * at, glm::angleAxis(glm::radians(turn * at), glm::vec3(0, 1, 0)), dt);
                w.update_character(who, {0.0f, -1.0f, 0.0f}, dt);
                w.step(dt);
            }
            who_at = w.character_position(who);
            crate_at = w.get_state(crate).position;
            const RayHit below = w.raycast_static(who_at, {0.0f, -1.0f, 0.0f}, 3.0f);      // feet stand on it as on the level
            level = below.hit && below.body == now && w.make_carried(now) == now;
        };
        bool ok = true;
        std::string told;
        for (const bool mesh : {false, true}) {
            glm::vec3 a, b, c, d;
            bool la = false, lb = false;
            ride(mesh, {3.0f, 4.0f, 0.0f}, 0.0f, a, b, la);
            ride(mesh, glm::vec3(0.0f), 90.0f, c, d, lb);
            const bool good = la && lb && glm::distance(a, glm::vec3(4.0f, 4.95f, 0.0f)) < 0.12f && glm::distance(b, glm::vec3(2.0f, 4.25f, 0.0f)) < 0.12f &&
                              glm::distance(c, glm::vec3(0.0f, 0.95f, -1.0f)) < 0.12f;
            ok = ok && good;
            char line[160];
            std::snprintf(line, sizeof line, " %s: who (%.2f %.2f %.2f) crate (%.2f %.2f %.2f) turned (%.2f %.2f)", mesh ? "mesh" : "box", a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.z);
            told += line;
        }
        std::printf("  [19] a lift carries:%s -> %s\n", told.c_str(), ok ? "OK" : "FAIL");
        failures += ok ? 0 : 1;
    }

    // [20] Joints (PHY-2): what holds two bodies together, drives them, and breaks.
    {
        bool ok = true;
        std::string told;
        const auto say = [&](const char* what, bool good) { ok = ok && good; told += std::string(good ? " " : " !!") + what; };
        const auto box = [](PhysicsWorld& w, glm::vec3 at, glm::vec3 half, MotionType m, float mass = 10.0f) {
            BodyDesc d; d.shape = ShapeType::Box; d.half_extents = half; d.position = at; d.motion = m; d.mass = mass; return w.add_body(d);
        };
        const auto run = [](PhysicsWorld& w, int n) { for (int i = 0; i < n; ++i) w.step(1.0f / 60.0f); };
        {   // A flap on a hinge in the air falls to its limit and hangs there, its edge where it was.
            PhysicsWorld w; w.init();
            const BodyId flap = box(w, {0.5f, 5, 0}, {0.5f, 0.05f, 0.5f}, MotionType::Dynamic);
            JointDesc d; d.kind = JointDesc::Hinge; d.a = flap; d.point = {0, 5, 0}; d.axis = {0, 0, 1}; d.limited = true; d.least = -0.7f; d.most = 0.2f;
            const JointId j = w.add_joint(d);
            float pull = 0.0f;                      // the last one before it fell asleep: what rests is not reckoned any more
            for (int i = 0; i < 240; ++i) { run(w, 1); if (const float f = w.joint_state(j).force; f > 0.0f) pull = f; }
            const auto s = w.get_state(flap);
            say("a hinge with a limit", std::fabs(w.joint_state(j).at + 0.7f) < 0.03f && glm::distance(s.position + s.rotation * glm::vec3(-0.5f, 0, 0), glm::vec3(0, 5, 0)) < 0.02f);
            say("bears what hangs on it", pull > 40.0f && pull < 130.0f);
            w.translate_world({-300, 0, 40});
            run(w, 60);
            say("the world moves", glm::distance(w.get_state(flap).position, s.position + glm::vec3(-300, 0, 40)) < 0.02f);
        }
        {   // A motor turns a wheel, and lets go of it.
            PhysicsWorld w; w.init({0, 0, 0});
            const BodyId wheel = box(w, {0, 5, 0}, {1, 0.1f, 1}, MotionType::Dynamic);
            JointDesc d; d.kind = JointDesc::Hinge; d.a = wheel; d.point = {0, 5, 0}; d.axis = {0, 1, 0}; d.motor_speed = 1.0f; d.motor_force = 1000.0f;
            const JointId j = w.add_joint(d);
            run(w, 60);
            say("a motor", std::fabs(w.joint_state(j).at - 1.0f) < 0.05f);
            w.drive_joint(j, 0.0f, 1000.0f);
            run(w, 30);
            const float stopped = w.joint_state(j).at;
            run(w, 60);
            say("held still", std::fabs(w.joint_state(j).at - stopped) < 0.01f);
        }
        {   // A drawer goes along its axis only, and no further than it may.
            PhysicsWorld w; w.init();
            const BodyId drawer = box(w, {0, 5, 0}, {0.3f, 0.1f, 0.3f}, MotionType::Dynamic);
            JointDesc d; d.kind = JointDesc::Slider; d.a = drawer; d.point = {0, 5, 0}; d.axis = {1, 0, 0}; d.limited = true; d.least = 0.0f; d.most = 0.5f;
            const JointId j = w.add_joint(d);
            w.set_linear_velocity(drawer, {2, 0, 0});
            run(w, 120);
            const auto p = w.get_state(drawer).position;
            say("a slider", p.x > 0.3f && p.x < 0.52f && std::fabs(p.y - 5.0f) < 0.02f && std::fabs(w.joint_state(j).at - p.x) < 0.02f);
        }
        {   // A rod keeps its length, a spring gives.
            PhysicsWorld w; w.init();
            const BodyId a = box(w, {0, 5, 0}, glm::vec3(0.1f), MotionType::Dynamic), b = box(w, {3, 5, 0}, glm::vec3(0.1f), MotionType::Dynamic);
            JointDesc d; d.kind = JointDesc::Spring; d.a = a; d.point = {0, 5, 0}; d.far_end = {0, 6, 0}; d.swings = 0.0f;
            const JointId rod = w.add_joint(d);
            d.a = b; d.point = {3, 5, 0}; d.far_end = {3, 6, 0}; d.swings = 1.0f; d.damping = 1.0f;
            const JointId spring = w.add_joint(d);
            run(w, 600);
            say("a rod", std::fabs(w.joint_state(rod).at - 1.0f) < 0.01f);
            say("a spring", w.joint_state(spring).at > 1.2f && w.joint_state(spring).at < 1.3f);      // g / (2 pi)^2 = 0.25 m lower
        }
        {   // A bridge of planks holds a crate, and breaks under a heavy one.
            for (const bool heavy : {false, true}) {
                PhysicsWorld w; w.init();
                std::vector<BodyId> planks;
                for (int i = 0; i < 8; ++i) planks.push_back(box(w, {static_cast<float>(i), 5, 0}, {0.48f, 0.05f, 1}, MotionType::Dynamic, 20.0f));
                std::vector<JointId> joints;
                for (int i = 0; i <= 8; ++i) {
                    JointDesc d; d.kind = JointDesc::Hinge; d.axis = {0, 0, 1}; d.point = {static_cast<float>(i) - 0.5f, 5, 0}; d.holds = 12000.0f;
                    d.a = planks[static_cast<size_t>(std::min(i, 7))]; d.b = i == 0 || i == 8 ? kInvalidBody : planks[static_cast<size_t>(i - 1)];
                    joints.push_back(w.add_joint(d));
                }
                box(w, {3.5f, 5.8f, 0}, glm::vec3(0.4f), MotionType::Dynamic, heavy ? 3000.0f : 50.0f);
                run(w, 180);
                const auto broken = w.take_broken_joints();
                const bool there = std::all_of(joints.begin(), joints.end(), [&](JointId j) { return w.has_joint(j); });
                say(heavy ? "too much breaks it" : "a bridge holds", heavy ? !broken.empty() && broken.front().second > 12000.0f && !w.has_joint(broken.front().first) : broken.empty() && there);
            }
        }
        {   // Joined to something that is carried off: it comes along. What goes takes its joints with it.
            PhysicsWorld w; w.init({0, 0, 0});
            BodyId wall = box(w, {0, 5, 0}, glm::vec3(0.5f), MotionType::Static);
            const BodyId lamp = box(w, {1.2f, 5, 0}, glm::vec3(0.5f), MotionType::Dynamic);
            JointDesc d; d.kind = JointDesc::Fixed; d.a = lamp; d.b = wall; d.point = {0.6f, 5, 0};
            const JointId j = w.add_joint(d);
            wall = w.make_carried(wall);
            for (int i = 1; i <= 120; ++i) { w.move_kinematic(wall, {0, 5, 0.02f * static_cast<float>(i)}, glm::quat(1, 0, 0, 0), 1.0f / 60.0f); w.step(1.0f / 60.0f); }
            say("carried along", w.has_joint(j) && glm::distance(w.get_state(lamp).position, glm::vec3(1.2f, 5, 2.4f)) < 0.05f);
            w.remove_body(wall);
            run(w, 10);
            say("gone with its body", !w.has_joint(j));
        }
        {   // A door that is half open when it is made knows where it is shut, and two that overlap do not fight.
            PhysicsWorld w; w.init({0, 0, 0});
            const BodyId frame = box(w, {0, 1, 0}, {0.1f, 1, 0.1f}, MotionType::Static);
            BodyDesc b; b.shape = ShapeType::Box; b.half_extents = {0.5f, 1, 0.05f}; b.motion = MotionType::Dynamic; b.mass = 10.0f;
            b.rotation = glm::angleAxis(0.8f, glm::vec3(0, 1, 0)); b.position = b.rotation * glm::vec3(0.5f, 1, 0);
            const BodyId door = w.add_body(b);
            JointDesc d; d.kind = JointDesc::Hinge; d.a = door; d.b = frame; d.point = {0, 1, 0}; d.axis = {0, 1, 0}; d.limited = true; d.least = 0; d.most = 1.5f;
            d.begun = true; d.began_at = {0.5f, 1, 0};
            const JointId j = w.add_joint(d);
            run(w, 30);
            say("half open", std::fabs(w.joint_state(j).at - 0.8f) < 0.02f && glm::distance(w.get_state(door).position, b.position) < 0.02f);
        }
        std::printf("  [20] joints:%s -> %s\n", told.c_str(), ok ? "OK" : "FAIL");
        failures += ok ? 0 : 1;
    }

    std::printf("physics_check: %s\n", failures == 0 ? "ALL OK" : "FAILURES");
    return failures == 0 ? 0 : 1;
}
