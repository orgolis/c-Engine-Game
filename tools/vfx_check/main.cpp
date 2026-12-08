// ====================
// vfx_check — headless verification of the particle/VFX system (VFX pillar)
// ====================
//
//   1. Spawn-by-rate: update at a known rate emits the expected particle count.
//   2. Integration: gravity + drag move a particle deterministically.
//   3. Life: particles fade and are reaped when age >= life.
//   4. Burst: emit_burst adds particles immediately.
//   5. Floating-origin: apply_shift moves every world-space particle (rebase).
//   6. Billboards: quads are camera-facing (normal points at the camera) and
//      planar/perpendicular to the view direction — for ANY camera position.
//
// Pure CPU. Prints "vfx_check: ALL OK" + exits 0 on pass.

#include "vfx/particle_system.h"
#include "vfx/effects.h"

#include <glm/glm.hpp>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace schizo::vfx;

namespace {
int g_checks = 0;
bool check(bool ok, const char* what) {
    ++g_checks;
    std::printf("  [%s] %s\n", ok ? "OK" : "FAIL", what);
    return ok;
}
#define REQUIRE(msg, ...) do { if (!check((__VA_ARGS__), (msg))) { \
    std::printf("vfx_check: FAILED at '%s'\n", (msg)); return 1; } } while (0)
bool near(float a, float b, float e = 1e-3f) { return std::fabs(a - b) < e; }
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== vfx_check: particle system ===\n");

    // ---- 1. Spawn by rate --------------------------------------------------
    {
        EmitterConfig cfg;
        cfg.spawn_rate = 100.0f;      // 100 / sec
        cfg.life_min = cfg.life_max = 10.0f;   // long life so none die yet
        cfg.gravity = glm::vec3(0);
        ParticleSystem ps(cfg);
        ps.set_seed(42);
        for (int i = 0; i < 100; ++i) ps.update(0.01f);   // 1.0s total
        REQUIRE("spawn-by-rate emits ~rate*time particles",
                ps.alive() >= 99 && ps.alive() <= 101);
    }

    // ---- 2. Deterministic integration (gravity + drag) ---------------------
    {
        EmitterConfig cfg;
        cfg.spawn_rate = 0.0f;                 // no auto spawn
        cfg.base_velocity = glm::vec3(0.0f, 10.0f, 0.0f);
        cfg.velocity_spread = 0.0f;            // no randomness → exact
        cfg.gravity = glm::vec3(0.0f, -10.0f, 0.0f);
        cfg.drag = 0.0f;
        cfg.life_min = cfg.life_max = 100.0f;
        ParticleSystem ps(cfg);
        ps.set_position(glm::vec3(0.0f));
        ps.emit_burst(1);
        REQUIRE("burst emits one", ps.alive() == 1);
        // One 0.1s step: v += g*dt → 10-1=9 ; pos += v*dt → 0.9
        ps.update(0.1f);
        const Particle& p = ps.particles()[0];
        REQUIRE("velocity integrates under gravity", near(p.vel.y, 9.0f));
        REQUIRE("position integrates from velocity", near(p.pos.y, 0.9f));
    }

    // ---- 3. Life fade + reap ----------------------------------------------
    {
        EmitterConfig cfg;
        cfg.spawn_rate = 0.0f;
        cfg.life_min = cfg.life_max = 0.5f;
        cfg.gravity = glm::vec3(0);
        ParticleSystem ps(cfg);
        ps.emit_burst(5);
        REQUIRE("5 particles alive", ps.alive() == 5);
        ps.update(0.4f);
        REQUIRE("still alive before life elapses", ps.alive() == 5);
        ps.update(0.2f);   // total 0.6 > 0.5
        REQUIRE("reaped once past life", ps.alive() == 0);
    }

    // ---- 4. Floating-origin rebase ----------------------------------------
    {
        EmitterConfig cfg;
        cfg.spawn_rate = 0.0f;
        cfg.velocity_spread = 0.0f;
        cfg.base_velocity = glm::vec3(0);
        cfg.gravity = glm::vec3(0);
        cfg.life_min = cfg.life_max = 100.0f;
        cfg.world_space = true;
        ParticleSystem ps(cfg);
        ps.set_position(glm::vec3(1000.0f, 0.0f, 0.0f));
        ps.emit_burst(3);
        const glm::vec3 shift(-1024.0f, 0.0f, 512.0f);
        ps.apply_shift(shift);
        bool all_shifted = true;
        for (const Particle& p : ps.particles())
            if (!near(p.pos.x, 1000.0f - 1024.0f) || !near(p.pos.z, 512.0f))
                all_shifted = false;
        REQUIRE("floating-origin rebase shifts every world particle", all_shifted);
    }

    // ---- 5. Camera-facing billboards --------------------------------------
    {
        EmitterConfig cfg;
        cfg.spawn_rate = 0.0f;
        cfg.velocity_spread = 0.0f;
        cfg.base_velocity = glm::vec3(0);
        cfg.gravity = glm::vec3(0);
        cfg.life_min = cfg.life_max = 100.0f;
        cfg.size_start = cfg.size_end = 2.0f;   // constant size for the check
        ParticleSystem ps(cfg);
        ps.set_position(glm::vec3(0.0f, 0.0f, 0.0f));
        ps.emit_burst(1);

        std::vector<BillboardVertex> quads;

        // Camera off to the side + above, so a naive XY quad would NOT face it.
        const glm::vec3 cam_pos(5.0f, 4.0f, -3.0f);
        const glm::vec3 cam_up(0.0f, 1.0f, 0.0f);
        ps.build_billboards(cam_pos, cam_up, quads);
        REQUIRE("one particle → 4 billboard verts", quads.size() == 4);

        // Quad corners → plane normal (cross of two edges).
        const glm::vec3 e1 = quads[1].pos - quads[0].pos;
        const glm::vec3 e2 = quads[3].pos - quads[0].pos;
        glm::vec3 n = glm::normalize(glm::cross(e1, e2));
        const glm::vec3 center = 0.25f * (quads[0].pos + quads[1].pos +
                                          quads[2].pos + quads[3].pos);
        const glm::vec3 to_cam = glm::normalize(cam_pos - center);
        // Normal is (anti)parallel to the camera direction → the quad faces it.
        REQUIRE("billboard quad faces the camera",
                near(std::fabs(glm::dot(n, to_cam)), 1.0f, 1e-3f));

        // All four corners are coplanar & equidistant from centre (a square).
        const float r0 = glm::length(quads[0].pos - center);
        bool square = true;
        for (int i = 1; i < 4; ++i)
            if (!near(glm::length(quads[i].pos - center), r0, 1e-3f)) square = false;
        REQUIRE("billboard is a centred square", square);

        // Move the camera to the opposite side — the quad re-orients to face it.
        const glm::vec3 cam2(-6.0f, -2.0f, 8.0f);
        ps.build_billboards(cam2, cam_up, quads);
        const glm::vec3 c2 = 0.25f * (quads[0].pos + quads[1].pos +
                                      quads[2].pos + quads[3].pos);
        glm::vec3 n2 = glm::normalize(glm::cross(quads[1].pos - quads[0].pos,
                                                 quads[3].pos - quads[0].pos));
        const glm::vec3 to_cam2 = glm::normalize(cam2 - c2);
        REQUIRE("billboard re-faces a moved camera (any camera rig)",
                near(std::fabs(glm::dot(n2, to_cam2)), 1.0f, 1e-3f));
    }

    // ---- Effects: the data, the built-in set, bursts, streams, quads -------
    {
        const auto defs = parse_effects_text(
            "# guns\n"
            "effect t_muzzle\n"
            "  layer flash count 2 life 0.05 size 0.3 0.1 color 5 3 1 1 to 2 1 0.2 0\n"
            "  layer smoke count 3 life 1 speed 1 2 spread 30 size 0.1 0.5 color 0.5 0.5 0.5 0.4 blend gravity -1 delay 0.1\n"
            "end\n"
            "ability x\n  effect Speed -2 3\nend\n"
            "effect t_trail\n  layer core rate 100 life 0.5 size 0.2\nend\n"
            "effect t_tracer\n  layer round count 1 reach speed 100 size 0.05 streak 0.02\nend\n");
        REQUIRE("effect blocks parse (an ability's effect line is not one)",
                defs.size() == 3 && defs[0].id == "t_muzzle" && defs[0].layers.size() == 2 &&
                defs[0].layers[1].blend && near(defs[0].layers[1].delay, 0.1f) && near(defs[0].layers[1].gravity, -1.0f) &&
                defs[0].layers[0].count == 2 && near(defs[0].layers[0].color_end.a, 0.0f) &&
                near(defs[0].layers[1].color_end.a, 0.0f) && near(defs[0].layers[1].color_end.r, 0.5f));
        for (const auto& d : defs) register_effect(d);
        const char* stages[] = {"windup", "cast", "trail", "beam", "hit", "area"};
        const char* elements[] = {"fire", "cold", "shock", "poison", "physical", "explosive", "magic"};
        bool all = find_effect("muzzle") && find_effect("tracer") && find_effect("impact") && find_effect("impact_actor") &&
                   find_effect("heal_self") && find_effect("heal_windup") && find_effect("magic_self");
        for (const char* e : elements)
            for (const char* s : stages) all = all && find_effect(std::string(e) + "_" + s) != nullptr;
        REQUIRE("the built-in set has every gun and element stage", all);
        REQUIRE("a project's effect of a built-in name replaces it",
                (register_effect(EffectDef{"impact", {}}), find_effect("impact")->layers.empty()));
        REQUIRE("elements from damage types", effect_element("fire", false) == "fire" && effect_element("frost", false) == "cold" &&
                effect_element("kinetic", false) == "physical" && effect_element("", true) == "heal" &&
                effect_element("arcane", false) == "magic");

        EffectParticles fx;
        EffectSpawn at;
        at.pos = glm::vec3(1, 2, 3);
        fx.burst(*find_effect("t_muzzle"), at);
        const size_t first = fx.alive();
        fx.update(0.06f);   // the flash is gone, the smoke not yet born
        const size_t mid = fx.alive();
        fx.update(0.06f);
        REQUIRE("a burst: its layers now, a delayed one later, each gone after its life",
                first == 2 && mid == 0 && fx.alive() == 3);
        std::vector<BillboardVertex> quads;
        fx.build(glm::vec3(0, 2, 10), quads);
        bool covering = quads.size() == 12;
        for (const auto& v : quads) covering = covering && v.color.a < 0.0f;
        REQUIRE("quads, four corners each; a covering (blend) particle is marked by a negative alpha", covering);

        EffectParticles st;
        st.stream(*find_effect("t_trail"), glm::vec3(0), glm::vec3(0, 0, -10), 0.1f);
        REQUIRE("a stream: its rate for the time, along the path", st.alive() == 10);

        EffectParticles tr;
        at.reach = 50.0f;
        at.dir = glm::vec3(1, 0, 0);
        tr.burst(*find_effect("t_tracer"), at);
        tr.update(0.25f);
        const size_t flying = tr.alive();
        tr.update(0.3f);
        std::vector<BillboardVertex> one;
        EffectParticles tr2;
        tr2.burst(*find_effect("t_tracer"), at);
        tr2.update(0.01f);
        tr2.build(glm::vec3(0, 50, 0), one);
        const float len = one.size() == 4 ? glm::length(one[2].pos - one[1].pos) : 0.0f;   // along its motion
        const float wid = one.size() == 4 ? glm::length(one[1].pos - one[0].pos) : 0.0f;
        REQUIRE("a tracer lives until it has reached the end, drawn stretched along its flight",
                flying == 1 && tr.alive() == 0 && len > wid * 10.0f);
    }

    // Effect lights and particle shapes.
    {
        const auto defs = parse_effects_text(
            "effect t_flash\n"
            "  light 1 0.6 0.3 12 7 0.1\n"
            "  layer glow  count 1 life 1 size 0.2\n"
            "  layer smoke count 1 life 1 size 0.2 blend\n"
            "  layer spark count 1 life 1 speed 5 size 0.02 streak 0.03\n"
            "  layer puff  count 1 life 1 size 0.2 shape smoke\n"
            "end\n");
        REQUIRE("an effect's light parses", defs.size() == 1 && near(defs[0].light.intensity, 12.0f) &&
                near(defs[0].light.range, 7.0f) && near(defs[0].light.life, 0.1f) && defs[0].layers[3].shape == 2);
        EffectParticles fx;
        EffectSpawn at;
        at.pos = glm::vec3(0, 0, -5);
        fx.burst(defs[0], at);
        const auto l0 = fx.lights();
        fx.update(0.05f);
        const auto l1 = fx.lights();
        fx.update(0.06f);
        REQUIRE("it lights its surroundings, fading, then gone",
                l0.size() == 1 && near(l0[0].intensity, 12.0f) && l1.size() == 1 && l1[0].intensity < 4.0f &&
                fx.lights().empty());
        std::vector<BillboardVertex> v;
        fx.build(glm::vec3(0), v);
        // Farthest first; all at the same distance, so check the set of shapes.
        int glow = 0, smoke = 0, soft = 0;
        for (size_t i = 0; i < v.size(); i += 4) {
            const int s = static_cast<int>(v[i].extra.x + 0.5f);
            glow += s == 1; smoke += s == 2; soft += s == 0;
        }
        REQUIRE("shapes by kind: light-adding glows, covering is smoke, streaks soft; a layer can choose",
                v.size() == 16 && glow == 1 && smoke == 2 && soft == 1);
    }

    // Spheres, explosions: born on a sphere, out and in, colours through their keys,
    // eased growth, flat on the ground, the new shapes (0.8.70).
    {
        const auto defs = parse_effects_text(
            "effect t_ball\n"
            "  layer out  count 40 life 1 speed 2 sphere 1.5 size 0.01\n"
            "  layer in   count 20 life 1 speed 3 sphere 2 dir in size 0.01\n"
            "  layer heat count 1 life 1 size 1 9 ease out color 8 8 8 1 to 4 2 0 1 to 0 0 0 0 shape fire\n"
            "  layer flat count 1 life 1 size 2 shape ring flat\n"
            "  layer orbs count 1 life 1 size 1 shape orb\n"
            "  layer bub  count 1 life 1 size 1 shape shell\n"
            "end\n");
        const EffectLayer& heat = defs[0].layers[2];
        REQUIRE("sphere, dir in, three colour keys, ease, flat and the new shapes parse",
                defs.size() == 1 && near(defs[0].layers[0].sphere, 1.5f) && defs[0].layers[1].dir == EffectLayer::Dir::In &&
                heat.color_mids == 1 && near(heat.color_mid[0].r, 4.0f) && near(heat.color_end.a, 0.0f) &&
                heat.ease == EffectLayer::Ease::Out && heat.shape == kShapeFire && defs[0].layers[3].flat &&
                defs[0].layers[3].shape == kShapeRing && defs[0].layers[4].shape == kShapeOrb && defs[0].layers[5].shape == kShapeShell);

        // Positions and motion: one layer at a time (centre of each quad).
        auto centres = [](const EffectParticles& fx, const glm::vec3& cam) {
            std::vector<BillboardVertex> q;
            fx.build(cam, q);
            std::vector<glm::vec3> c;
            for (size_t i = 0; i + 3 < q.size(); i += 4) c.push_back(0.25f * (q[i].pos + q[i + 1].pos + q[i + 2].pos + q[i + 3].pos));
            return c;
        };
        const glm::vec3 o(3, 1, -2);
        auto only = [&](int layer) {
            EffectDef d = defs[0];
            d.layers = {defs[0].layers[static_cast<size_t>(layer)]};
            return d;
        };
        EffectSpawn at;
        at.pos = o;
        EffectParticles out;
        out.burst(only(0), at);
        const auto b0 = centres(out, glm::vec3(0, 50, 0));
        bool on_sphere = b0.size() == 40;
        glm::vec3 mean(0.0f);
        for (const auto& c : b0) { on_sphere = on_sphere && near(glm::length(c - o), 1.5f, 1e-3f); mean += c - o; }
        out.update(0.25f);
        const auto b1 = centres(out, glm::vec3(0, 50, 0));
        bool moved_out = b1.size() == 40;
        for (const auto& c : b1) moved_out = moved_out && near(glm::length(c - o), 2.0f, 1e-2f);
        REQUIRE("a sphere burst: all on it, evenly (they balance round the point), moving straight out",
                on_sphere && glm::length(mean / 40.0f) < 0.1f && moved_out);
        EffectParticles in;
        in.burst(only(1), at);
        in.update(0.25f);
        const auto ci = centres(in, glm::vec3(0, 50, 0));
        bool moved_in = ci.size() == 20;
        for (const auto& c : ci) moved_in = moved_in && near(glm::length(c - o), 1.25f, 1e-2f);
        REQUIRE("dir in: from the sphere towards the point", moved_in);

        EffectParticles h;
        h.burst(only(2), at);
        h.update(0.5f);   // half its life: the middle colour, past most of its growth
        std::vector<BillboardVertex> hq;
        h.build(o + glm::vec3(0, 0, 20), hq);
        const float w = hq.size() == 4 ? glm::length(hq[1].pos - hq[0].pos) : 0.0f;
        REQUIRE("colours pass through their keys; ease out grows fast, then slow (size 1 -> 9: 8 at half its life)",
                hq.size() == 4 && near(hq[0].color.r, 4.0f, 1e-3f) && near(hq[0].color.g, 2.0f, 1e-3f) &&
                near(w, 1.0f + 8.0f * 0.875f, 1e-2f) && static_cast<int>(hq[0].extra.x + 0.5f) == kShapeFire);

        EffectParticles f;
        at.normal = glm::vec3(0, 1, 0);
        f.burst(only(3), at);
        std::vector<BillboardVertex> fq;
        f.build(o + glm::vec3(5, 3, 7), fq);   // seen from anywhere it lies on the ground
        bool level = fq.size() == 4;
        for (const auto& v : fq) level = level && near(v.pos.y, o.y + 0.04f, 1e-3f);
        REQUIRE("flat: on the surface (level on the ground), not facing the eye", level);
    }

    // Scene collision, hit effects, ribbons, trails and flipbooks (0.9.12).
    {
        const auto defs = parse_effects_text(
            "effect t_fall\n  layer count 1 life 3 speed 0 gravity 10 size 0.1 collide 0\nend\n"
            "effect t_drop\n  layer count 1 life 3 speed 0 gravity 10 size 0.1 on_hit t_splash collide 0 die\nend\n"
            "effect t_splash\n  layer count 6 life 1 speed 1 size 0.1\nend\n"
            "effect t_rib\n  layer rate 10 life 5 speed 0 size 0.2 ribbon tile 2\nend\n"
            "effect t_tail\n  layer count 1 life 2 speed 5 size 0.2 trail 0.5\nend\n"
            "effect t_book\n  layer count 1 life 1 size 1 texture fx/fire.png 4 4 15 motion fx/fire_mv.png 0.5\nend\n");
        for (const auto& d : defs) register_effect(d);
        REQUIRE("collide, on_hit, ribbon, tile, trail, texture sheet and motion parse",
                defs.size() == 6 && near(defs[0].layers[0].collide, 0.0f) && defs[1].layers[0].collide_die &&
                defs[1].layers[0].on_hit == "t_splash" && defs[3].layers[0].ribbon && near(defs[3].layers[0].tile, 2.0f) &&
                near(defs[4].layers[0].trail, 0.5f) && defs[5].layers[0].cols == 4 && defs[5].layers[0].rows == 4 &&
                defs[5].layers[0].frames == 15 && defs[5].layers[0].texture >= 0 && defs[5].layers[0].motion >= 0 &&
                near(defs[5].layers[0].motion_strength, 0.5f));

        // A ground plane at y = 0 standing in for the physics world.
        auto ground = [](const glm::vec3& a, const glm::vec3& b, glm::vec3& hit, glm::vec3& n) {
            if (a.y < 0.0f || b.y >= 0.0f) return false;
            const float t = a.y / (a.y - b.y);
            hit = a + (b - a) * t;
            n = glm::vec3(0, 1, 0);
            return true;
        };
        EffectSpawn at;
        at.pos = glm::vec3(0, 1, 0);
        at.dir = glm::vec3(0, -1, 0);
        EffectParticles fall, through;
        fall.set_scene(ground);
        fall.burst(defs[0], at);
        through.burst(defs[0], at);
        for (int i = 0; i < 60; ++i) { fall.update(1.0f / 30.0f); through.update(1.0f / 30.0f); }
        auto centre = [](const EffectParticles& fx) {
            std::vector<BillboardVertex> q;
            fx.build(glm::vec3(0, 2, 10), q);
            return q.size() >= 4 ? 0.25f * (q[0].pos + q[1].pos + q[2].pos + q[3].pos) : glm::vec3(-99.0f);
        };
        REQUIRE("collide: it lands on the scene and rests there; without a scene it falls through",
                near(centre(fall).y, 0.01f, 0.02f) && centre(through).y < -5.0f);

        EffectParticles drop;
        drop.set_scene(ground);
        drop.burst(defs[1], at);
        for (int i = 0; i < 20; ++i) drop.update(1.0f / 30.0f);
        REQUIRE("on_hit ... die: it dies where it hits and sets off its hit effect there", drop.alive() == 6);

        EffectParticles rib;
        rib.stream(defs[3], glm::vec3(0, 0, 0), glm::vec3(4, 0, 0), 1.0f);
        rib.stream(defs[3], glm::vec3(4, 0, 0), glm::vec3(8, 0, 0), 1.0f);   // carries on the same strip
        std::vector<BillboardVertex> rq;
        rib.build(glm::vec3(4, 0, 10), rq);
        bool strips = !rq.empty();
        float vmax = 0.0f;
        for (const auto& v : rq) { strips = strips && v.extra.x >= 32.0f; vmax = std::max(vmax, v.uv.y); }
        REQUIRE("ribbon: 21 points make one strip of 20 segments, its texture tiled every 2 m",
                rib.alive() == 21 && rq.size() == 20 * 4 && strips && vmax > 3.0f && vmax < 4.1f);

        EffectParticles tail;
        at.dir = glm::vec3(1, 0, 0);
        tail.burst(defs[4], at);
        for (int i = 0; i < 30; ++i) tail.update(1.0f / 60.0f);
        std::vector<BillboardVertex> tq;
        tail.build(glm::vec3(0, 1, 10), tq);
        int segs = 0;
        for (size_t i = 0; i + 3 < tq.size(); i += 4) segs += tq[i].extra.x >= 32.0f ? 1 : 0;
        REQUIRE("trail: the particle and a strip behind it", tq.size() > 4 && segs * 4 + 4 == static_cast<int>(tq.size()));

        EffectParticles book;
        book.burst(defs[5], at);
        book.update(0.5f);
        std::vector<BillboardVertex> bq;
        book.build(glm::vec3(0, 1, 10), bq);
        REQUIRE("flipbook: over its life the frames play (half way: frame 7 of 15), its sheet and motion ride along",
                bq.size() == 4 && near(bq[0].tex.y, 7.0f, 0.05f) && near(bq[0].tex.z, 4.0f) && near(bq[0].tex.w, 4.0f) &&
                bq[0].tex.x >= 1.0f && bq[0].tex2.x >= 1.0f && near(bq[0].tex2.y, 0.5f) && near(bq[0].tex2.z, 15.0f));
    }

    std::printf("vfx_check: ALL OK (%d checks)\n", g_checks);
    return 0;
}
