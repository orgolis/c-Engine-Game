#pragma once

// ============================================================================
// Effects -- short-lived particle bursts and streams for gameplay: a gun's
// muzzle, its tracer and what its rounds hit, an ability's wind-up, flight,
// beam and blast, a creature's attack.
// ============================================================================
//
// An effect is DATA: `effect` blocks in a project's .items files, each a few
// layers of particles. The engine has a built-in set (below) so every gun and
// ability looks like something with no data at all; a project replaces any of
// them by defining an effect of the same name.
//
//   effect firebolt_trail
//     # layer <name> then key / values, any order:
//     layer core   rate 90 life 0.10 0.16 size 0.45 0.15 color 4 1.8 0.5 1 to 2 0.4 0.1 0
//     layer embers rate 60 life 0.3 0.6 speed 0.5 2 spread 180 size 0.08 0.02 color 3 1.2 0.3 1 gravity -1 drag 2
//     layer smoke  rate 20 life 0.6 1.1 speed 0.2 0.6 spread 180 size 0.2 0.7 color 0.2 0.2 0.2 0.45 blend gravity -0.6
//   end
//
// Layer keys:
//   count N           a burst of N when the effect starts
//   rate N            N a second while it streams (trails: along the path flown)
//   path N            N a metre along the line to `reach` (beams)
//   life a [b]        seconds, random between a and b
//   speed a [b]       metres a second
//   dir along|back|normal|up|any|out|in   which way they go (default along);
//                     out / in: away from / towards the effect's point
//   spread deg        cone around that way (180: every way)
//   size a [b]        width at birth, at death
//   color r g b a     at birth (above 1 glows); `to r g b a` at death (default: the same,
//                     clear) -- up to three `to`s: the colours it passes through, evenly
//                     over its life (white-hot, orange, red, gone)
//   add | blend       add light (default) or cover what is behind (smoke, dust)
//   gravity g         metres a second squared down (below 0 rises)
//   drag d            slows by this share a second
//   streak k          stretched along their motion: length = speed x k (sparks, tracers)
//   jitter r          born up to r metres from the point
//   ring r            born on a level ring of radius r, moving outward (novas)
//   sphere r          born on a sphere of radius r, moving outward (`dir in`: inward)
//                     -- a burst spreads evenly over it
//   ease out|in       how its size grows: fast then slow (a fireball, a shockwave), or
//                     slow then fast (default: evenly)
//   flat              drawn flat on the surface (the effect's normal: the ground)
//                     instead of facing the eye -- a shockwave on the ground
//   delay s           starts s seconds later (a blast's smoke after its flash)
//   spin a [b]        turns as it faces the eye, degrees a second (random between a and
//                     b, either way): tumbling smoke, debris, leaves
//   turbulence t [f]  pushed about by swirling air of strength t (m/s^2), f swirls a
//                     metre (default 1): flickering flame, drifting smoke, magic motes
//   bounce b          stops at the surface it came off (the ground) and bounces with
//                     this share of its speed (0: lands and slides to a stop)
//   fade_in f         fades in over the first f of its life (0..1): smoke that does not pop
//   inherit k         a stream's particles keep k of the emitter's velocity (a trail
//                     that follows a fast fireball instead of hanging in the air)
//   orbit w           swept round the effect's point (about its normal), w degrees a
//                     second: a vortex, a tornado, a magic circle
//   attract a         pulled towards the effect's point, a m/s^2 (below 0: pushed away)
//   box x [y z]       born anywhere in a box of these half-sizes round the point
//   on_death <effect> each particle sets that effect off where it dies (a sub-emitter:
//                     fireworks, embers that leave smoke, drops that splash)
//   collide b [die]   hits the scene (ray-cast against the physics world, on screen or
//                     not) and bounces with this share of its speed (0: lands and slides;
//                     default 0.3); `die`: it ends where it hits (rain, bullets' sparks)
//   on_hit <effect>   that effect goes off where it first hits (a splash, a scorch, a spark)
//   ribbon            the layer's particles are joined into one strip instead of drawn
//                     one by one: a stream's (a trail behind a fireball, a sword's arc)
//                     follow its path; a burst's (a `path` beam, a `ring`) are joined in
//                     the order they are born. Width: `size`; colour over life as ever
//   tile m            a ribbon's texture / pattern repeats every m metres (default: once
//                     along its whole length)
//   trail s           every particle draws a tail of where it was over the last s seconds
//                     (fireworks, sparks with streaks that curve, magic missiles)
//   texture <png> [cols rows [frames]]  drawn from an image instead of a shape: a sprite
//                     sheet of cols x rows frames played over its life (a flipbook --
//                     an explosion, flame, smoke); colour multiplies it
//   fps f             the flipbook plays at f frames a second, looping (default: once
//                     over its life)
//   random_frame      each particle shows one frame at random (debris, leaves, variety)
//   motion <png> [k]  the sheet's motion vectors (red, green: how each pixel moves to the
//                     next frame, 0.5 = still), the same size and layout: frames are
//                     blended along them instead of cross-faded, so few frames play
//                     smoothly; k scales them (default 1)
//   reach             lives until it has travelled to the effect's reach (tracers)
//   shape glow|smoke|soft|orb|shell|fire|ring|flare|lightning|shard|wisp  how one is drawn: a hot core, a
//                     ragged puff, a soft disc, a lit ball, a hollow sphere bright at its
//                     rim (a shockwave, a bubble, a shield), a turbulent flame, a thin
//                     ring (default: covering ones smoke, light-adding ones glow,
//                     streaked ones soft)
//
// And, once in a block:
//   light r g b intensity range life   it lights its surroundings for `life`
//                     seconds, fading (a muzzle flash, a blast); in a stream (a
//                     flying fireball) it moves with it
//
// Areas pass a scale (their radius over 3 m): distances and speeds grow with
// it, sizes with its square root.
//
// Names the engine looks up (each falls back to the built-in one):
//   guns      <weapon>_muzzle, <weapon>_tracer, <weapon>_impact, <weapon>_hit
//             then muzzle, tracer, impact, impact_actor
//   melee     <weapon>_melee_hit, _melee_block, _melee_parry, _melee_riposte,
//             then melee_hit, melee_block, melee_parry, melee_riposte
//   abilities <vfx>_<stage>, then <element>_<stage>; stages windup (while it
//             is cast), cast (it goes off), trail (in flight), beam (aimed,
//             instant), hit (where it lands), area (around the caster), self;
//             elements by damage type: fire, cold, shock, poison, physical,
//             explosive, magic -- and heal for abilities that only restore.
//
// Checked by tools/vfx_check.

#include "ecs/definition_text.h"
#include "vfx/particle_system.h"   // BillboardVertex

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

namespace schizo::vfx {

struct EffectLayer {
    std::string name;
    int   count = 0;                 // burst
    float rate = 0.0f;               // a second, while streaming
    float per_metre = 0.0f;          // along a beam
    float life_min = 0.3f, life_max = 0.3f;
    float speed_min = 0.0f, speed_max = 0.0f;
    enum class Dir : uint8_t { Along, Back, Normal, Up, Any, Out, In } dir = Dir::Along;
    float spread_deg = 0.0f;
    float size_start = 0.2f, size_end = 0.2f;
    glm::vec4 color_start{1.0f}, color_end{1.0f, 1.0f, 1.0f, 0.0f};
    glm::vec4 color_mid[5]{glm::vec4(1.0f), glm::vec4(1.0f), glm::vec4(1.0f), glm::vec4(1.0f), glm::vec4(1.0f)};   // `to`s between start and end
    int   color_mids = 0;
    bool  blend = false;             // covers (alpha) rather than adds light
    float gravity = 0.0f, drag = 0.0f, streak = 0.0f, jitter = 0.0f, ring = 0.0f, delay = 0.0f;
    float sphere = 0.0f;             // born on a sphere of this radius
    float spin_min = 0.0f, spin_max = 0.0f;   // degrees a second, either way
    float turbulence = 0.0f, turb_freq = 1.0f;
    float bounce = -1.0f;            // <0: passes through the surface it came off
    float fade_in = 0.0f, inherit = 0.0f;
    float orbit = 0.0f;              // turns round the effect's point, degrees a second (about its normal)
    float attract = 0.0f;            // pulled towards the effect's point, m/s^2 (below 0: pushed away)
    glm::vec3 box{0.0f};             // born anywhere in a box of these half-sizes round the point
    std::string on_death;            // an effect each particle sets off where it dies (fireworks, embers that smoke)
    enum class Ease : uint8_t { Linear, Out, In } ease = Ease::Linear;   // the size's growth
    bool  flat = false;              // on the surface (the effect's normal), not facing the eye
    bool  reach = false;
    int   shape = -1;                // -1 by its kind; else 0 soft disc, 1 glow, 2 smoke, 3 orb, 4 shell, 5 fire, 6 ring
    float collide = -1.0f;           // <0: passes through the scene; else bounces off it with this share
    bool  collide_die = false;       // ends where it hits
    std::string on_hit;              // an effect set off where it first hits
    bool  ribbon = false;            // joined into one strip
    float tile = 0.0f;               // a ribbon's pattern repeats every this many metres (0: once)
    float trail = 0.0f;              // seconds of tail each particle draws
    int   texture = -1, motion = -1; // indices into effect_textures()
    int   cols = 1, rows = 1, frames = 0;   // the sheet (frames 0: cols x rows)
    float fps = 0.0f, motion_strength = 1.0f;
    bool  random_frame = false;
    bool operator==(const EffectLayer&) const = default;
};

/// Images effects are drawn from (project-relative paths), in the order first named.
/// The renderer packs them into one atlas and fills effect_atlas() with where each
/// landed (u0, v0, width, height in 0..1; zero size: not loaded, drawn as its shape).
inline std::vector<std::string>& effect_textures() { static std::vector<std::string> t; return t; }
inline std::vector<glm::vec4>& effect_atlas() { static std::vector<glm::vec4> a; return a; }
inline int effect_texture_index(const std::string& path) {
    auto& t = effect_textures();
    for (size_t i = 0; i < t.size(); ++i) if (t[i] == path) return static_cast<int>(i);
    t.push_back(path);
    return static_cast<int>(t.size() - 1);
}

/// The shapes a particle is drawn as (the particle shader's kinds; their words are in effect_layer_fields).
enum EffectShape : int { kShapeSoft = 0, kShapeGlow, kShapeSmoke, kShapeOrb, kShapeShell, kShapeFire, kShapeRing,
                         kShapeFlare, kShapeLightning, kShapeShard, kShapeWisp };
/// The size's growth over a life (0..1 in, 0..1 out).
inline float effect_ease(EffectLayer::Ease e, float t) {
    if (e == EffectLayer::Ease::Out) { const float u = 1.0f - t; return 1.0f - u * u * u; }
    if (e == EffectLayer::Ease::In) return t * t;
    return t;
}

/// Light an effect gives its surroundings: a muzzle flash, a blast, a fireball.
struct EffectLight {
    glm::vec3 color{1.0f, 0.7f, 0.4f};
    float     intensity = 0.0f;      // 0: none
    float     range = 6.0f;
    float     life = 0.1f;
    bool operator==(const EffectLight&) const = default;
};

struct EffectDef {
    std::string id;
    std::vector<EffectLayer> layers;
    EffectLight light;
    bool operator==(const EffectDef&) const = default;
};

// ---- as text -----------------------------------------------------------------------------------

/// An image by its place in effect_textures().
template <int EffectLayer::*Image> def::Field effect_image(const char* line, const char* name) {
    return def::field<Image>(line, name).names("image").through(
        [](const void* p) {
            const int i = static_cast<const EffectLayer*>(p)->*Image;
            return i >= 0 && i < static_cast<int>(effect_textures().size()) ? effect_textures()[static_cast<size_t>(i)] : std::string();
        },
        [](void* p, const std::string& s) { static_cast<EffectLayer*>(p)->*Image = s.empty() ? -1 : effect_texture_index(s); });
}
/// The `to`s of a layer. Until one is read its last colour is no number.
inline std::vector<glm::vec4> effect_to_colors(const void* p) {
    const auto& l = *static_cast<const EffectLayer*>(p);
    if (std::isnan(l.color_end.x) || (l.color_mids == 0 && l.color_end == glm::vec4(glm::vec3(l.color_start), 0.0f))) return {};
    std::vector<glm::vec4> all(l.color_mid, l.color_mid + l.color_mids);
    all.push_back(l.color_end);
    return all;
}
inline void add_effect_to_color(void* p, const float* rgba, int n) {
    auto& l = *static_cast<EffectLayer*>(p);
    if (std::isnan(l.color_end.x)) l.color_end = EffectLayer{}.color_end;
    else if (l.color_mids < 5)     l.color_mid[l.color_mids++] = l.color_end;     // each one past the first pushes the one before it into the middle
    for (int c = 0; c < n; ++c) l.color_end[c] = rgba[c];
}
inline void set_effect_to_colors(void* p, const std::vector<glm::vec4>& all) {
    auto& l = *static_cast<EffectLayer*>(p);
    const EffectLayer fresh;
    std::copy(std::begin(fresh.color_mid), std::end(fresh.color_mid), l.color_mid);
    l.color_mids = 0;
    l.color_end  = glm::vec4(glm::vec3(l.color_start), 0.0f);
    if (all.empty()) return;
    l.color_end.x = std::nanf("");
    for (const glm::vec4& c : all) add_effect_to_color(p, &c.x, 4);
}

/// What stands behind `layer core`: words with their values, in any order.
inline const def::Fields& effect_layer_fields() {
    using D = EffectLayer;
    using def::field;
    static const auto of = [](const void* p) -> const D& { return *static_cast<const D*>(p); };
    static const auto pictures = [](const void* p) { return of(p).texture >= 0; };
    static const def::Fields f = [] {
        def::Field to = field<&D::color_end>("to", "then").color().hint("The colours it passes through, evenly over its life; the last is at its death.\nWithout one: the same colour, clear.");
        to.type       = def::Field::Type::Colors;
        to.get_colors = &effect_to_colors;
        to.add_color  = &add_effect_to_color;
        to.set_colors = &set_effect_to_colors;
        def::Fields d = def::describe<D>("", {
            def::under(nullptr, {field<&D::name>("", "name")}),
            def::under("How many, and when", {
                field<&D::count>("count", "at the start").range(0, 10000).at_least(0).hint("A burst of so many."),
                field<&D::rate>("rate", "a second").range(0, 10000).drag(0.5f).hint("While it streams (a trail, a flame)."),
                field<&D::per_metre>("path", "a metre").range(0, 1000).drag(0.1f).hint("Along the line to what it reaches (a beam)."),
                field<&D::delay>("delay", "starts after").unit("s").range(0, 60).drag(0.01f),
                field<&D::life_min>("life", "lives").unit("s").range(0, 60).drag(0.01f),
                field<&D::life_max>("life", "... to").unit("s").range(0, 60).drag(0.01f).as_before(),
            }),
            def::under("Where", {
                field<&D::jitter>("jitter", "within").unit("m").range(0, 100).drag(0.005f).hint("Born up to this far from the point."),
                field<&D::ring>("ring", "on a ring").unit("m").range(0, 100).drag(0.01f).zero("no").hint("Its radius; moving outward (novas)."),
                field<&D::sphere>("sphere", "on a sphere").unit("m").range(0, 100).drag(0.01f).zero("no"),
                field<&D::box>("box", "in a box").unit("m").range(0, 1000).drag(0.02f).as_first().hint("Its half sizes."),
            }),
            def::under("How they move", {
                field<&D::speed_min>("speed", "speed").unit("m/s").range(0, 1000).drag(0.05f),
                field<&D::speed_max>("speed", "... to").unit("m/s").range(0, 1000).drag(0.05f).as_before(),
                field<&D::dir>("dir", "which way").one_of({{"along", "along"}, {"back", "back"}, {"normal", "off the surface"}, {"up", "up"},
                                                           {"any", "any"}, {"out", "away from the point"}, {"in", "towards the point"}}),
                field<&D::spread_deg>("spread", "spread").unit("deg").range(0, 180).drag(0.5f).hint("A cone round that way; 180: every way."),
                field<&D::gravity>("gravity", "gravity").unit("m/s2").drag(0.05f).hint("Down; below 0 it rises."),
                field<&D::drag>("drag", "slows down").unit("1/s").range(0, 100).drag(0.02f),
                field<&D::turbulence>("turbulence", "swirling air").unit("m/s2").range(0, 1000).drag(0.05f),
                field<&D::turb_freq>("turbulence", "swirls a metre").range(0, 100).drag(0.01f).left_out(1)
                    .show_if([](const void* p) { return of(p).turbulence != 0.0f; }),
                field<&D::orbit>("orbit", "swept round").unit("deg/s").drag(1).hint("Round the effect's point: a vortex."),
                field<&D::attract>("attract", "pulled in").unit("m/s2").drag(0.05f).hint("Below 0: pushed away."),
                field<&D::inherit>("inherit", "keeps the emitter's speed").range(0, 1).drag(0.01f),
                field<&D::reach>("reach", "lives until it is there").hint("Until it has travelled to what the effect reaches (tracers)."),
            }),
            def::under("What they hit", {
                field<&D::bounce>("bounce", "bounces off the surface").range(-1, 1).drag(0.01f).keep_in(0, 1)
                    .hint("The share of its speed it keeps at the surface it came off. Below 0: passes through."),
                field<&D::collide>("collide", "bounces off the scene").range(-1, 1).drag(0.01f).left_out(0.3f).keep_in(0, 1)
                    .hint("The share of its speed it keeps. Below 0: passes through."),
                field<&D::collide_die>("collide", "ends where it hits").by_word("die").show_if([](const void* p) { return of(p).collide >= 0.0f; }),
                field<&D::on_hit>("on_hit", "where it hits").names("effect")
                    .then([](void* p) { auto& l = *static_cast<D*>(p); if (l.collide < 0.0f && !l.on_hit.empty()) l.collide = 0.3f; }),
                field<&D::on_death>("on_death", "where it dies").names("effect"),
            }),
            def::under("How they look", {
                field<&D::size_start>("size", "size").unit("m").range(0, 100).drag(0.005f),
                field<&D::size_end>("size", "... to").unit("m").range(0, 100).drag(0.005f).as_before(),
                field<&D::ease>("ease", "grows").one_of({{"linear", "evenly"}, {"out", "fast, then slow"}, {"in", "slow, then fast"}}),
                field<&D::color_start>("color", "colour").color().hint("Above 1 it glows."),
                to,
                field<&D::blend>("blend", "covers what is behind").hint("Smoke, dust. Off: it adds light."),
                field<&D::blend>("add", "").off().hide(),
                field<&D::fade_in>("fade_in", "fades in over").range(0, 0.95f).drag(0.01f).keep_in(0, 0.95f).hint("The first share of its life."),
                field<&D::shape>("shape", "shape").only({{"soft", "soft disc"}, {"glow", "glow"}, {"smoke", "smoke"}, {"orb", "orb"}, {"shell", "shell"},
                                                         {"fire", "fire"}, {"ring", "ring"}, {"flare", "flare"}, {"lightning", "lightning"},
                                                         {"shard", "shard"}, {"wisp", "wisp"}}, -1),
                field<&D::streak>("streak", "stretched").range(0, 10).drag(0.002f).hint("Along its motion: length = speed x this."),
                field<&D::spin_min>("spin", "turns").unit("deg/s").drag(1),
                field<&D::spin_max>("spin", "... to").unit("deg/s").drag(1).as_before(),
                field<&D::flat>("flat", "flat on the surface"),
                field<&D::ribbon>("ribbon", "joined into a ribbon"),
                field<&D::tile>("tile", "pattern repeats every").unit("m").range(0, 100).drag(0.01f).zero("once").show_if([](const void* p) { return of(p).ribbon; }),
                field<&D::trail>("trail", "tail").unit("s").range(0, 10).drag(0.01f).zero("none"),
            }),
            def::under("Drawn from an image", {
                effect_image<&D::texture>("texture", "image"),
                field<&D::cols>("texture", "columns").range(1, 64).at_least(1).show_if(pictures),
                field<&D::rows>("texture", "rows").range(1, 64).at_least(1).left_out(1).show_if(pictures),
                field<&D::frames>("texture", "frames").range(0, 4096).at_least(1).zero("all").show_if(pictures),
                field<&D::fps>("fps", "frames a second").range(0, 240).drag(0.1f).zero("once over its life").show_if(pictures),
                field<&D::random_frame>("random_frame", "one frame at random").show_if(pictures),
                effect_image<&D::motion>("motion", "motion vectors").show_if(pictures),
                field<&D::motion_strength>("motion", "their strength").range(0, 10).drag(0.01f).show_if([](const void* p) { return of(p).motion >= 0; }),
            }),
        });
        d.finish = [](void* p) {
            auto& l = *static_cast<D*>(p);
            if (std::isnan(l.color_end.x)) l.color_end = glm::vec4(glm::vec3(l.color_start), 0.0f);
            if (l.life_max < l.life_min) std::swap(l.life_min, l.life_max);
        };
        return d;
    }();
    return f;
}

inline const def::Fields& effect_fields() {
    using D = EffectDef;
    using L = EffectLight;
    using def::field;
    static const auto lit = [](const void* p) { return static_cast<const D*>(p)->light.intensity != 0.0f; };
    static const def::Fields f = def::describe<D>("effect", {
        def::under("Light on what is round it", {
            field<&D::light, &L::color>("light", "colour").color().show_if(lit),
            field<&D::light, &L::intensity>("light", "brightness").range(0, 10000).drag(0.1f).zero("none").must_be().written(),
            field<&D::light, &L::range>("light", "range").unit("m").range(0, 1000).drag(0.05f).show_if(lit),
            field<&D::light, &L::life>("light", "lasts").unit("s").range(0, 60).drag(0.005f).show_if(lit),
        }),
        def::under("Layers", {
            def::list<&D::layers>("layer", "layer", &effect_layer_fields)
                .words({"layer"}, [](const void*) { return 0; },
                       [](void* p, int) { static_cast<EffectLayer*>(p)->color_end.x = std::nanf(""); }).in_parts(),
        }),
    });
    return f;
}

/// The `effect` blocks in a text (other blocks are left alone).
inline std::vector<EffectDef> parse_effects_text(const std::string& text) { return def::read_blocks<EffectDef>(effect_fields(), text); }

// ---- the catalog -------------------------------------------------------------------------------
inline std::vector<EffectDef>& effect_registry() { static std::vector<EffectDef> r; return r; }
inline void register_effect(const EffectDef& d) {
    for (auto& e : effect_registry()) if (e.id == d.id) { e = d; return; }
    effect_registry().push_back(d);
}

/// The built-in effects: what a gun or an ability looks like when the
/// project says nothing. Colours above 1 glow (bloom).
inline const char* builtin_effects_text() {
    return R"(
effect muzzle
  light 1 0.62 0.28 14 7 0.06
  layer core   count 2  life 0.035 0.05 size 0.24 0.12 color 9 5.5 2.2 1 to 4 1.6 0.4 0 jitter 0.008
  layer cone   count 6  life 0.03 0.05 speed 1.5 4 spread 6 size 0.15 0.05 color 7 3.6 1.1 1 to 3 1 0.2 0 streak 0.07
  layer sparks count 3  life 0.06 0.14 speed 6 14 spread 10 size 0.02 0.008 color 5 3 1.2 1 to 2 0.6 0.1 0 streak 0.03 gravity 4 drag 2
  layer smoke  count 7  life 0.6 1.2 speed 0.3 1.1 spread 16 size 0.05 0.38 color 0.6 0.58 0.55 0.22 to 0.62 0.62 0.62 0 blend drag 4 gravity -0.5 jitter 0.03 spin 20 60 fade_in 0.15
end
effect tracer
  layer round  count 1 reach speed 320 size 0.035 0.035 color 9 6 2.6 1 to 6 3 1 0.8 streak 0.024 shape soft
end
effect impact
  light 1 0.7 0.4 3 3 0.05
  layer flash  count 1 life 0.04 size 0.22 0.08 color 6 4 2 1 to 2 1 0.3 0
  layer sparks count 8 life 0.12 0.35 speed 3 9 dir normal spread 55 size 0.02 0.008 color 5 3 1.2 1 to 2 0.5 0.1 0 streak 0.03 gravity 9.8 drag 1 bounce 0.35
  layer dust   count 9 life 0.6 1.3 speed 0.4 1.8 dir normal spread 50 size 0.1 0.7 color 0.45 0.41 0.35 0.4 to 0.47 0.44 0.4 0 blend drag 3.5 gravity -0.15 jitter 0.05 spin 10 40 fade_in 0.1
  layer chips  count 5 life 0.4 0.8 speed 2 5.5 dir normal spread 50 size 0.035 0.03 color 0.18 0.16 0.13 0.95 to 0.18 0.16 0.13 0.7 blend gravity 9.8 shape soft bounce 0.35
end
effect splash
  layer spray  count 16 life 0.35 0.8 speed 2 5.5 dir normal spread 20 size 0.05 0.025 color 0.8 0.86 0.9 0.9 to 0.75 0.82 0.86 0 blend gravity 9.8 drag 0.6 shape soft
  layer column count 4 life 0.25 0.5 speed 1.5 3.6 dir normal spread 6 size 0.1 0.22 color 0.85 0.9 0.95 0.7 to 0.8 0.86 0.9 0 blend gravity 7 drag 1 shape soft
  layer mist   count 5 life 0.5 1 speed 0.3 1 dir normal spread 70 size 0.2 0.6 color 0.82 0.88 0.92 0.28 to 0.82 0.88 0.92 0 blend drag 3 jitter 0.03 shape smoke spin 10 40 fade_in 0.1
end
effect splash_big
  layer column count 14 life 0.6 1.2 speed 5 11 dir normal spread 14 size 0.25 0.45 color 0.85 0.9 0.95 0.85 to 0.8 0.86 0.9 0 blend gravity 9.8 drag 0.5 shape soft
  layer spray  count 40 life 0.5 1.1 speed 3 8 dir normal spread 45 size 0.07 0.035 color 0.8 0.86 0.9 0.9 to 0.75 0.82 0.86 0 blend gravity 9.8 drag 0.6 shape soft
  layer mist   count 14 life 1 2 speed 0.5 2 dir any size 0.6 2 color 0.82 0.88 0.92 0.3 to 0.82 0.88 0.92 0 blend drag 2.5 gravity -0.3 jitter 0.1 shape smoke spin 10 40 fade_in 0.1
end
effect impact_actor
  layer burst  count 1 life 0.05 size 0.24 0.1 color 3 0.6 0.4 1 to 1 0.1 0.1 0
  layer spray  count 14 life 0.25 0.55 speed 1.5 4.5 dir normal spread 55 size 0.05 0.025 color 0.45 0.04 0.03 0.95 to 0.3 0.02 0.02 0.6 blend gravity 9.8 drag 0.8 shape soft
  layer mist   count 6 life 0.35 0.7 speed 0.3 1.1 dir normal spread 60 size 0.12 0.5 color 0.5 0.06 0.05 0.35 to 0.4 0.05 0.05 0 blend drag 3 jitter 0.04 spin 10 40 fade_in 0.1
end

effect melee_hit
  light 1 0.4 0.3 2 2.5 0.05
  layer cut    count 1 life 0.06 size 0.5 0.06 color 4 3.4 3 1 to 2 0.6 0.4 0 streak 0.05
  layer spray  count 18 life 0.25 0.6 speed 2 6 dir normal spread 50 size 0.05 0.02 color 0.5 0.03 0.02 0.95 to 0.3 0.02 0.02 0.5 blend gravity 9.8 drag 0.8 shape soft
  layer drops  count 8 life 0.4 0.8 speed 1 3 dir any size 0.04 0.03 color 0.42 0.02 0.02 0.9 to 0.3 0.01 0.01 0.6 blend gravity 9.8 shape soft
  layer mist   count 5 life 0.3 0.6 speed 0.3 1 dir normal spread 60 size 0.15 0.5 color 0.45 0.05 0.04 0.3 to 0.4 0.05 0.05 0 blend drag 3 jitter 0.04 spin 10 40 fade_in 0.1
end
effect melee_block
  light 1 0.75 0.45 10 4 0.06
  layer flash  count 1 life 0.05 size 0.45 0.15 color 8 6 3.5 1 to 3 1.6 0.6 0
  layer sparks count 26 life 0.15 0.45 speed 4 11 dir any size 0.025 0.01 color 6 4 1.6 1 to 2.5 0.8 0.15 0 streak 0.035 gravity 9.8 drag 1.2 bounce 0.35
end
effect melee_parry
  light 0.7 0.85 1 30 7 0.12
  layer flash  count 1 life 0.08 size 1.1 0.3 color 7 8 10 1 to 2 2.6 4 0 shape glow
  layer ring   count 1 life 0.22 size 0.2 1.6 color 4 5 7 1 to 1 1.4 2.4 0 shape ring ease out
  layer sparks count 40 life 0.2 0.6 speed 5 14 dir any size 0.03 0.012 color 7 6 4 1 to 3 2 0.8 0 streak 0.04 gravity 7 drag 1.5 bounce 0.35
end
effect melee_riposte
  light 1 0.35 0.25 8 4 0.12
  layer cut    count 2 life 0.1 size 0.9 0.1 color 5 3.6 3 1 to 2 0.5 0.3 0 streak 0.06
  layer spray  count 40 life 0.35 0.8 speed 2.5 8 dir normal spread 60 size 0.07 0.025 color 0.5 0.03 0.02 0.95 to 0.3 0.02 0.02 0.5 blend gravity 9.8 drag 0.7 shape soft
  layer mist   count 12 life 0.5 1 speed 0.5 1.6 dir any size 0.2 0.8 color 0.45 0.05 0.04 0.35 to 0.4 0.05 0.05 0 blend drag 2.5 jitter 0.06 spin 10 40 fade_in 0.1
end

effect fire_windup
  layer swirl  rate 70 life 0.18 0.32 speed 0.6 1.4 dir any size 0.14 0.03 color 4 1.6 0.4 1 to 2 0.4 0.1 0 jitter 0.18 drag 4
  layer core   rate 40 life 0.06 0.1 size 0.2 0.08 color 5 2.2 0.6 1 to 3 0.8 0.2 0
end
effect fire_cast
  layer flash  count 2 life 0.06 0.1 size 0.5 0.2 color 6 2.8 0.8 1 to 3 0.8 0.2 0
  layer embers count 10 life 0.2 0.45 speed 2 6 spread 35 size 0.07 0.02 color 4 1.6 0.4 1 to 2 0.4 0.1 0 streak 0.02 drag 2
end
effect fire_trail
  light 1 0.55 0.25 8 6 0.05
  layer core   rate 140 life 0.06 0.1 size 0.32 0.12 color 3.2 1.4 0.35 1 to 2 0.4 0.1 0 jitter 0.03
  layer flame  rate 90 life 0.14 0.26 speed 0.3 1 dir any size 0.2 0.04 color 2.6 0.9 0.2 1 to 1.2 0.2 0.04 0 jitter 0.06 gravity -2 drag 2 turbulence 6 2
  layer embers rate 45 life 0.3 0.6 speed 0.5 2 dir any size 0.05 0.015 color 3 1.2 0.3 1 to 1.5 0.3 0.08 0 gravity -1.5 drag 1.5 turbulence 6 2
  layer smoke  rate 40 life 0.5 1.1 speed 0.2 0.6 dir any size 0.12 0.55 color 0.16 0.14 0.13 0.28 to 0.22 0.21 0.2 0 blend gravity -0.8 drag 2 jitter 0.04 spin 20 60 fade_in 0.15
end
effect fire_beam
  layer bolt   path 7 life 0.08 0.16 size 0.3 0.08 color 5 2 0.5 1 to 2 0.5 0.1 0 jitter 0.08
end
effect fire_hit
  light 1 0.5 0.2 30 10 0.25
  layer flash  count 3 life 0.07 0.12 size 1.2 0.4 color 7 3 0.8 1 to 3 0.8 0.2 0 jitter 0.1
  layer flame  count 30 life 0.25 0.55 speed 1.5 5 dir any size 0.45 0.1 color 4 1.5 0.35 1 to 1.2 0.25 0.05 0 drag 3 gravity -2
  layer embers count 22 life 0.4 0.9 speed 3 9 dir any size 0.06 0.02 color 4 1.8 0.4 1 to 2 0.4 0.1 0 streak 0.02 gravity 6 drag 1
  layer smoke  count 18 life 0.9 1.8 speed 0.4 1.6 dir any size 0.4 1.6 color 0.16 0.15 0.14 0.4 to 0.22 0.21 0.2 0 blend gravity -1 drag 2 delay 0.05 jitter 0.2 spin 20 60 fade_in 0.15
end
effect fire_area
  layer ring   count 48 life 0.35 0.6 speed 6 9 size 0.5 0.15 color 4 1.6 0.4 1 to 1.5 0.3 0.05 0 ring 0.6 drag 3
  layer flash  count 2 life 0.08 0.14 size 2 0.6 color 5 2.2 0.6 1 to 2 0.5 0.1 0
end

effect cold_windup
  layer frost  rate 60 life 0.2 0.35 speed 0.4 1 dir any size 0.1 0.03 color 1.2 2.4 4 1 to 0.5 1 2 0 jitter 0.2 drag 4
end
effect cold_cast
  layer flash  count 2 life 0.06 0.1 size 0.45 0.2 color 1.5 3 5 1 to 0.6 1.2 2.5 0
end
effect cold_trail
  layer core   rate 120 life 0.08 0.14 size 0.4 0.15 color 1.6 3 5 1 to 0.6 1.2 2.5 0
  layer shards rate 60 life 0.3 0.6 speed 0.5 2 dir any size 0.06 0.02 color 1.5 2.5 4 1 to 0.6 1 2 0 gravity 2 drag 1
  layer mist   rate 20 life 0.5 1 speed 0.1 0.4 dir any size 0.2 0.6 color 0.7 0.85 1 0.35 to 0.8 0.9 1 0 blend drag 2 spin 10 40 fade_in 0.1
end
effect cold_beam
  layer bolt   path 7 life 0.1 0.18 size 0.24 0.06 color 1.5 3 5 1 to 0.6 1.2 2.5 0 jitter 0.06
end
effect cold_hit
  layer flash  count 2 life 0.08 0.12 size 1 0.3 color 2 3.5 6 1 to 0.8 1.4 3 0
  layer shards count 26 life 0.4 0.8 speed 3 8 dir any size 0.08 0.03 color 1.5 2.6 4 1 to 0.6 1 2 0 streak 0.02 gravity 8 drag 1
  layer mist   count 10 life 0.8 1.5 speed 0.4 1.4 dir any size 0.4 1.4 color 0.75 0.88 1 0.4 to 0.8 0.9 1 0 blend drag 2 spin 10 40 fade_in 0.1
end
effect cold_area
  light 0.5 0.75 1 15 10 0.35
  layer ring   count 64 life 0.45 0.7 speed 7 10 size 0.45 0.2 color 1.4 2.6 4.5 1 to 0.5 1 2 0 ring 0.6 drag 3
  layer shards count 40 life 0.4 0.8 speed 2 6 dir up spread 70 size 0.09 0.03 color 1.6 2.8 4.5 1 to 0.6 1 2 0 streak 0.02 gravity 9 ring 1
  layer mist   count 30 life 0.8 1.5 speed 2 4 size 0.6 1.6 color 0.75 0.88 1 0.32 to 0.8 0.9 1 0 blend ring 0.8 drag 3 jitter 0.2 spin 10 40 fade_in 0.1
end

effect shock_windup
  layer arcs   rate 80 life 0.04 0.08 speed 2 5 dir any size 0.06 0.02 color 3 2.6 6 1 to 1.5 1 3 0 jitter 0.2 streak 0.05
end
effect shock_cast
  layer flash  count 2 life 0.04 0.08 size 0.5 0.2 color 4 3.5 8 1 to 2 1.5 4 0
end
effect shock_trail
  layer core   rate 120 life 0.05 0.1 size 0.35 0.12 color 4 3.5 8 1 to 2 1.5 4 0 jitter 0.06
  layer arcs   rate 80 life 0.05 0.1 speed 3 7 dir any size 0.05 0.02 color 3 2.6 6 1 to 1.5 1 3 0 streak 0.04
end
effect shock_beam
  light 0.6 0.6 1 20 10 0.1
  layer bolt   path 9 life 0.08 0.14 size 0.16 0.06 color 5 4.5 10 1 to 2 1.5 5 0 jitter 0.22
  layer glow   path 2 life 0.12 0.2 size 0.6 0.3 color 1.2 1 2.6 1 to 0.4 0.3 1 0 jitter 0.1
end
effect shock_hit
  light 0.6 0.6 1 25 9 0.15
  layer flash  count 2 life 0.05 0.1 size 1.1 0.3 color 6 5 12 1 to 2 1.5 5 0
  layer arcs   count 24 life 0.08 0.2 speed 4 12 dir any size 0.05 0.02 color 4 3.5 8 1 to 2 1.5 4 0 streak 0.04
end
effect shock_area
  layer ring   count 56 life 0.2 0.35 speed 9 13 size 0.25 0.08 color 4 3.5 8 1 to 2 1.5 4 0 ring 0.6 streak 0.03
end

effect poison_windup
  layer bubbles rate 40 life 0.25 0.45 speed 0.3 0.9 dir up spread 60 size 0.1 0.04 color 0.7 2.4 0.4 1 to 0.3 1 0.2 0 jitter 0.25
end
effect poison_cast
  layer splash count 10 life 0.15 0.3 speed 2 5 spread 30 size 0.1 0.04 color 0.25 0.6 0.12 0.9 to 0.2 0.5 0.1 0 blend gravity 6
end
effect poison_trail
  layer glob   rate 110 life 0.1 0.16 size 0.32 0.14 color 0.9 2.6 0.5 1 to 0.4 1.2 0.2 0
  layer drips  rate 45 life 0.3 0.6 speed 0.2 1 dir any size 0.07 0.03 color 0.25 0.55 0.1 0.9 to 0.2 0.45 0.08 0 blend gravity 6
  layer fume   rate 18 life 0.5 1 speed 0.1 0.4 dir any size 0.2 0.6 color 0.35 0.6 0.2 0.35 to 0.4 0.6 0.25 0 blend gravity -0.5 spin 10 40 fade_in 0.1
end
effect poison_beam
  layer bolt   path 6 life 0.1 0.18 size 0.25 0.08 color 0.9 2.6 0.5 1 to 0.4 1.2 0.2 0 jitter 0.05
end
effect poison_hit
  layer splash count 22 life 0.3 0.6 speed 2 5 dir normal spread 70 size 0.12 0.04 color 0.25 0.6 0.12 0.95 to 0.2 0.5 0.1 0.4 blend gravity 9
  layer glow   count 2 life 0.08 0.14 size 0.8 0.3 color 1.2 3 0.6 1 to 0.4 1 0.2 0
  layer fume   count 8 life 0.8 1.5 speed 0.3 1 dir any size 0.4 1.2 color 0.35 0.6 0.2 0.4 to 0.4 0.6 0.25 0 blend gravity -0.4 drag 2 spin 10 40 fade_in 0.1
end
effect poison_area
  layer ring   count 40 life 0.5 0.8 speed 4 6 size 0.6 0.3 color 0.35 0.6 0.2 0.5 to 0.4 0.6 0.25 0 blend ring 0.8 drag 2
end

effect physical_windup
  layer glint  rate 30 life 0.1 0.2 size 0.12 0.04 color 2 1.8 1.5 1 to 1 0.8 0.6 0 jitter 0.25
end
effect physical_cast
  layer whoosh count 8 life 0.08 0.16 speed 4 8 spread 25 size 0.06 0.02 color 1.6 1.5 1.4 0.8 to 1 0.9 0.8 0 streak 0.05
end
effect physical_trail
  layer core   rate 80 life 0.08 0.12 size 0.25 0.1 color 1.4 1.3 1.2 0.7 to 0.8 0.7 0.6 0
end
effect physical_beam
  layer streak path 4 life 0.06 0.1 size 0.12 0.05 color 2 1.9 1.7 1 to 1 0.9 0.8 0
end
effect physical_hit
  layer slash  count 10 life 0.1 0.22 speed 3 8 dir any size 0.05 0.02 color 2.5 2.2 1.8 1 to 1 0.8 0.6 0 streak 0.04
  layer dust   count 4 life 0.4 0.8 speed 0.5 1.5 dir any size 0.15 0.5 color 0.45 0.42 0.38 0.45 to 0.45 0.42 0.38 0 blend drag 3 spin 10 40 fade_in 0.1
end
effect physical_area
  layer dust   count 40 life 0.5 0.9 speed 4 7 size 0.4 1.2 color 0.45 0.42 0.38 0.5 to 0.45 0.42 0.38 0 blend ring 0.6 drag 3 spin 10 40 fade_in 0.1
end

effect explosive_windup
  layer fuse   rate 50 life 0.1 0.2 speed 1 3 dir up spread 40 size 0.05 0.02 color 4 2.4 0.8 1 to 2 0.6 0.1 0 streak 0.03
end
effect explosive_cast
  layer whoosh count 6 life 0.1 0.2 speed 2 5 spread 30 size 0.06 0.02 color 1.5 1.4 1.3 0.8 to 1 0.9 0.8 0 streak 0.04
end
effect explosive_trail
  layer fuse   rate 70 life 0.08 0.16 size 0.12 0.04 color 5 2.6 0.8 1 to 2 0.6 0.1 0
  layer smoke  rate 30 life 0.4 0.8 speed 0.1 0.4 dir any size 0.08 0.35 color 0.3 0.3 0.3 0.4 to 0.35 0.35 0.35 0 blend spin 20 60 fade_in 0.15
end
effect explosive_beam
  layer streak path 4 life 0.08 0.12 size 0.15 0.05 color 4 2.4 0.8 1 to 2 0.6 0.1 0
end
effect explosive_hit
  light 1 0.5 0.2 90 20 0.5
  layer flash    count 1 life 0.08 size 3 6 ease out color 9 7 5 1 to 4 2 0.6 0 shape orb
  layer core     count 1 life 0.5 size 2 7 ease out color 5 3 1.2 1 to 3 1.1 0.2 0.8 to 0.5 0.1 0.02 0 shape orb
  layer fireball count 14 life 0.9 1.7 speed 1.5 4 dir out sphere 0.4 size 1.8 4.4 ease out color 5 2.8 0.9 0.95 to 2.4 0.7 0.12 0.9 to 0.16 0.11 0.08 0.75 to 0.13 0.12 0.11 0 blend shape fire drag 3 gravity -1.8
  layer shock    count 1 life 0.35 size 1 10 ease out color 2.4 2 1.6 0.7 to 1 0.8 0.6 0 shape shell
  layer ground   count 1 life 0.6 size 1 12 ease out color 4 2.4 1.1 1 to 1.2 0.5 0.2 0 shape ring flat
  layer sparks   count 40 life 0.5 1.2 speed 7 19 dir any size 0.06 0.02 color 6 3 1 1 to 2 0.6 0.1 0 streak 0.03 gravity 9 drag 0.8 bounce 0.35
  layer debris   count 26 life 0.7 1.5 speed 5 14 dir up spread 70 size 0.12 0.07 color 0.12 0.1 0.08 1 to 0.12 0.1 0.08 0.8 blend gravity 14 drag 0.5 shape soft bounce 0.35
  layer smoke    count 18 life 2.2 4.2 speed 0.8 2.2 dir out sphere 0.8 size 1.8 5.5 ease out color 0.12 0.1 0.09 0.7 to 0.2 0.18 0.17 0 blend gravity -1.5 drag 1.8 delay 0.18 shape smoke spin 20 60 fade_in 0.15
  layer dust     count 24 life 0.6 1.1 speed 4 7 size 0.5 1.4 color 0.3 0.27 0.22 0.35 to 0.32 0.3 0.26 0 blend ring 0.6 drag 4 spin 10 40 fade_in 0.1
end
effect explosive_area
  light 1 0.5 0.2 60 16 0.4
  layer flash    count 1 life 0.08 size 3 6 ease out color 9 7 5 1 to 4 2 0.6 0 shape orb
  layer fire     count 36 life 0.5 0.9 speed 6 9 size 1 2.2 ease out color 5 2.8 0.9 0.95 to 2.4 0.7 0.12 0.8 to 0.15 0.12 0.1 0 blend ring 0.6 drag 3.5 shape fire
  layer shock    count 1 life 0.35 size 1 10 ease out color 2.4 2 1.6 0.7 to 1 0.8 0.6 0 shape shell
  layer ground   count 1 life 0.6 size 1 12 ease out color 4 2.4 1.1 1 to 1.2 0.5 0.2 0 shape ring flat
end
effect explosion
  light 1 0.5 0.2 90 20 0.5
  layer flash    count 1 life 0.08 size 3 6 ease out color 9 7 5 1 to 4 2 0.6 0 shape orb
  layer core     count 1 life 0.5 size 2 7 ease out color 5 3 1.2 1 to 3 1.1 0.2 0.8 to 0.5 0.1 0.02 0 shape orb
  layer fireball count 14 life 0.9 1.7 speed 1.5 4 dir out sphere 0.4 size 1.8 4.4 ease out color 5 2.8 0.9 0.95 to 2.4 0.7 0.12 0.9 to 0.16 0.11 0.08 0.75 to 0.13 0.12 0.11 0 blend shape fire drag 3 gravity -1.8
  layer shock    count 1 life 0.35 size 1 10 ease out color 2.4 2 1.6 0.7 to 1 0.8 0.6 0 shape shell
  layer ground   count 1 life 0.6 size 1 12 ease out color 4 2.4 1.1 1 to 1.2 0.5 0.2 0 shape ring flat
  layer sparks   count 40 life 0.5 1.2 speed 7 19 dir any size 0.06 0.02 color 6 3 1 1 to 2 0.6 0.1 0 streak 0.03 gravity 9 drag 0.8 bounce 0.35
  layer debris   count 26 life 0.7 1.5 speed 5 14 dir up spread 70 size 0.12 0.07 color 0.12 0.1 0.08 1 to 0.12 0.1 0.08 0.8 blend gravity 14 drag 0.5 shape soft bounce 0.35
  layer smoke    count 18 life 2.2 4.2 speed 0.8 2.2 dir out sphere 0.8 size 1.8 5.5 ease out color 0.12 0.1 0.09 0.7 to 0.2 0.18 0.17 0 blend gravity -1.5 drag 1.8 delay 0.18 shape smoke spin 20 60 fade_in 0.15
  layer dust     count 24 life 0.6 1.1 speed 4 7 size 0.5 1.4 color 0.3 0.27 0.22 0.35 to 0.32 0.3 0.26 0 blend ring 0.6 drag 4 spin 10 40 fade_in 0.1
end

effect magic_windup
  layer swirl  rate 60 life 0.2 0.35 speed 0.5 1.2 dir any size 0.1 0.03 color 2.4 1.2 4 1 to 1 0.4 2 0 jitter 0.2 drag 4
end
effect magic_cast
  layer flash  count 2 life 0.06 0.1 size 0.45 0.2 color 3 1.5 5 1 to 1.2 0.6 2.5 0
end
effect magic_trail
  layer core   rate 120 life 0.08 0.14 size 0.4 0.15 color 3 1.5 5 1 to 1.2 0.6 2.5 0
  layer motes  rate 50 life 0.3 0.6 speed 0.3 1.2 dir any size 0.06 0.02 color 2.4 1.2 4 1 to 1 0.4 2 0 drag 1.5
end
effect magic_beam
  layer bolt   path 7 life 0.1 0.16 size 0.24 0.08 color 3 1.5 5 1 to 1.2 0.6 2.5 0 jitter 0.06
end
effect magic_hit
  layer flash  count 2 life 0.08 0.12 size 1 0.3 color 4 2 6 1 to 1.5 0.8 3 0
  layer motes  count 24 life 0.3 0.7 speed 2 6 dir any size 0.07 0.02 color 2.4 1.2 4 1 to 1 0.4 2 0 streak 0.02 drag 1.5
end
effect magic_area
  layer ring   count 56 life 0.35 0.6 speed 6 9 size 0.4 0.12 color 2.4 1.2 4 1 to 1 0.4 2 0 ring 0.6 drag 3
end

effect heal_windup
  layer motes  rate 50 life 0.4 0.8 speed 0.3 0.8 dir up spread 30 size 0.08 0.02 color 0.8 3 1.2 1 to 0.3 1.2 0.5 0 jitter 0.45
end
effect heal_self
  light 0.4 1 0.5 8 5 0.5
  layer rise   count 40 life 0.7 1.3 speed 0.8 2 dir up spread 20 size 0.1 0.03 color 0.9 3.2 1.3 1 to 0.3 1.2 0.5 0 ring 0.55 drag 0.5
  layer glow   count 3 life 0.25 0.4 size 1.6 0.6 color 0.5 1.6 0.7 1 to 0.2 0.6 0.3 0
end
effect heal_hit
  layer rise   count 24 life 0.6 1.1 speed 0.6 1.6 dir up spread 25 size 0.09 0.03 color 0.9 3.2 1.3 1 to 0.3 1.2 0.5 0 ring 0.4
end
effect magic_self
  layer rise   count 30 life 0.6 1.1 speed 0.6 1.6 dir up spread 25 size 0.09 0.03 color 2.4 1.2 4 1 to 1 0.4 2 0 ring 0.5
end
)";
}

inline std::vector<EffectDef>& builtin_effect_registry() {
    static std::vector<EffectDef> r = parse_effects_text(builtin_effects_text());
    return r;
}

/// A project's effect of that name, else the built-in one; null when neither.
inline const EffectDef* find_effect(const std::string& id) {
    if (id.empty()) return nullptr;
    for (const auto& e : effect_registry()) if (e.id == id) return &e;
    for (const auto& e : builtin_effect_registry()) if (e.id == id) return &e;
    return nullptr;
}
/// The first of several names that exists.
inline const EffectDef* find_effect_of(std::initializer_list<std::string> names) {
    for (const auto& n : names)
        if (const EffectDef* d = find_effect(n)) return d;
    return nullptr;
}

/// The element of a damage type, for an ability's built-in effects.
inline std::string effect_element(const std::string& damage_type, bool restores_only) {
    if (restores_only) return "heal";
    if (damage_type == "fire" || damage_type == "burn") return "fire";
    if (damage_type == "cold" || damage_type == "frost" || damage_type == "ice") return "cold";
    if (damage_type == "shock" || damage_type == "lightning" || damage_type == "electric") return "shock";
    if (damage_type == "poison" || damage_type == "acid") return "poison";
    if (damage_type == "physical" || damage_type == "kinetic" || damage_type == "slash") return "physical";
    if (damage_type == "explosive" || damage_type == "blast") return "explosive";
    return "magic";
}

// ---- the runtime -------------------------------------------------------------------------------
/// Where and how an effect starts.
struct EffectSpawn {
    glm::vec3 pos{0.0f};
    glm::vec3 dir{0.0f, 0.0f, -1.0f};    // along: the shot, the flight
    glm::vec3 normal{0.0f, 1.0f, 0.0f};  // the surface hit
    float     scale = 1.0f;              // areas: radius / 3
    float     reach = 0.0f;              // tracers and beams: the distance to the end
    glm::vec3 vel{0.0f};                 // the emitter's velocity (streams: for `inherit`)
};

/// Particles from effects, simulated on the CPU, drawn as billboards.
class EffectParticles {
public:
    /// The scene, for `collide` layers: a segment cast from -> to; true with where it
    /// hit and the surface's normal. Unset: nothing collides.
    using SceneRay = std::function<bool(const glm::vec3& from, const glm::vec3& to, glm::vec3& hit, glm::vec3& normal)>;
    void set_scene(SceneRay ray) { scene_ = std::move(ray); }

    /// Start an effect: its bursts (`count`, `path`) now or after their delay.
    void burst(const EffectDef& d, const EffectSpawn& at) {
        if (d.light.intensity > 0.0f) lights_.push_back({at.pos + at.normal * 0.3f, d.light, 0.0f, d.light.life});
        for (const auto& L : d.layers) {
            if (L.count <= 0 && L.per_metre <= 0.0f) continue;
            if (L.delay > 0.0f) pending_.push_back({L, at, L.delay});
            else spawn_layer(L, at);
        }
    }
    /// Stream an effect's `rate` layers along a path flown this frame.
    void stream(const EffectDef& d, const glm::vec3& from, const glm::vec3& to, float dt, float scale = 1.0f) {
        const glm::vec3 seg = to - from;
        const float len = glm::length(seg);
        // A moving light: one frame's worth, where it is now.
        if (d.light.intensity > 0.0f) lights_.push_back({to, d.light, 0.0f, std::max(1e-3f, dt * 1.5f)});
        EffectSpawn at;
        at.dir = len > 1e-5f ? seg / len : glm::vec3(0.0f, 1.0f, 0.0f);
        at.scale = scale;
        at.vel = dt > 1e-5f ? seg / dt : glm::vec3(0.0f);
        for (size_t li = 0; li < d.layers.size(); ++li) {
            const EffectLayer& L = d.layers[li];
            if (L.rate <= 0.0f) continue;
            if (L.ribbon) { stream_ribbon(L, key(d, li), from, to, at, dt); continue; }
            float& acc = accum_[key(d, li)];
            acc += L.rate * dt;
            const int n = static_cast<int>(acc);
            acc -= static_cast<float>(n);
            for (int i = 0; i < n; ++i) {
                at.pos = from + seg * ((static_cast<float>(i) + rnd()) / static_cast<float>(n));
                spawn_one(L, at, -1.0f);
            }
        }
    }
    void update(float dt) {
        ++frame_;
        for (auto& [k, hs] : heads_)   // ribbons whose emitter stopped streaming end
            hs.erase(std::remove_if(hs.begin(), hs.end(), [&](const Head& h) { return h.frame + 2 < frame_; }), hs.end());
        std::vector<std::pair<int, EffectSpawn>> hits;
        for (auto& l : lights_) l.age += dt;
        lights_.erase(std::remove_if(lights_.begin(), lights_.end(), [](const Lit& l) { return l.age >= l.life; }), lights_.end());
        for (size_t i = 0; i < pending_.size();) {
            pending_[i].wait -= dt;
            if (pending_[i].wait <= 0.0f) {
                spawn_layer(pending_[i].layer, pending_[i].at);
                pending_.erase(pending_.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
        // The ray budget walks round the list, so every particle gets its turn.
        const size_t np = ps_.size();
        const size_t ray0 = np ? (ray_start_ % np) : 0;
        ray_start_ += static_cast<size_t>(kRayBudget);
        for (size_t pi = 0; pi < np; ++pi) {
            P& p = ps_[pi];
            p.age += dt;
            if (p.hist >= 0) {
                // Where it was: a point every 1/15 of its trail's length.
                Hist& h = hist_[static_cast<size_t>(p.hist)];
                h.since += dt;
                if (h.n == 0 || h.since >= p.trail / static_cast<float>(Hist::kN - 1)) {
                    h.pts[h.head] = p.pos;
                    h.head = (h.head + 1) % Hist::kN;
                    h.n = std::min(h.n + 1, Hist::kN);
                    h.since = 0.0f;
                }
            }
            const glm::vec3 was = p.pos;
            p.vel.y -= p.gravity * dt;
            if (p.turb > 0.0f) {
                // Swirling air: a smooth, divergence-free-looking field, different per particle.
                const glm::vec3 q = p.pos * p.turb_f + glm::vec3(p.seed * 17.0f, p.age * 0.7f, p.seed * 31.0f);
                p.vel += glm::vec3(std::sin(q.y * 1.7f + std::cos(q.z * 1.3f)), std::sin(q.z * 1.5f + std::cos(q.x * 1.9f)),
                                   std::sin(q.x * 1.3f + std::cos(q.y * 1.1f))) * (p.turb * dt);
            }
            if (p.orbit != 0.0f || p.attract != 0.0f) {
                const glm::vec3 axis = glm::length(p.normal) > 1e-4f ? glm::normalize(p.normal) : glm::vec3(0.0f, 1.0f, 0.0f);
                glm::vec3 off = p.pos - p.origin;
                if (p.orbit != 0.0f) {
                    // Swept round the axis through its origin (a vortex, a tornado, a magic circle).
                    const float a = p.orbit * dt, ca = std::cos(a), sa = std::sin(a);
                    const glm::vec3 rotated = off * ca + glm::cross(axis, off) * sa + axis * glm::dot(axis, off) * (1.0f - ca);
                    p.pos += rotated - off;
                    p.vel = p.vel * ca + glm::cross(axis, p.vel) * sa + axis * glm::dot(axis, p.vel) * (1.0f - ca);
                    off = rotated;
                }
                const float ol = glm::length(off);
                if (p.attract != 0.0f && ol > 1e-3f) p.vel -= off / ol * (p.attract * dt);
            }
            p.vel *= std::max(0.0f, 1.0f - p.drag * dt);
            p.pos += p.vel * dt;
            if (p.bounce >= 0.0f) {
                // The surface it came off (a plane through its origin): it stops there and bounces.
                const float h = glm::dot(p.pos - p.origin, p.normal);
                const float vn = glm::dot(p.vel, p.normal);
                if (h < 0.0f && vn < 0.0f) {
                    p.pos -= p.normal * h;
                    const glm::vec3 tangent = p.vel - p.normal * vn;
                    p.vel = tangent * (p.bounce > 0.0f ? 0.8f : std::max(0.0f, 1.0f - 6.0f * dt)) - p.normal * (vn * p.bounce);
                }
            }
            const bool my_turn = ((pi + np - ray0) % std::max<size_t>(1, np)) < static_cast<size_t>(kRayBudget);
            if (p.collide >= 0.0f && scene_ && !my_turn && p.hit) {
                // No ray this frame: the surface it last hit stands in for the scene.
                const float h = glm::dot(p.pos, p.hn) - p.hd;
                const float vn = glm::dot(p.vel, p.hn);
                if (h < 0.0f && vn < 0.0f) {
                    p.pos -= p.hn * h;
                    p.vel = (p.vel - p.hn * vn) * (p.collide > 0.0f ? 0.8f : std::max(0.0f, 1.0f - 6.0f * dt)) - p.hn * (vn * p.collide);
                }
            }
            if (p.collide >= 0.0f && scene_ && my_turn) {
                // The scene: the path it moved this frame, cast against the world.
                const glm::vec3 mv = p.pos - was;
                glm::vec3 hit, n;
                if (glm::dot(mv, mv) > 1e-10f && scene_(was, p.pos, hit, n)) {
                    const float nl = glm::length(n);
                    n = nl > 1e-5f ? n / nl : glm::vec3(0.0f, 1.0f, 0.0f);
                    p.pos = hit + n * 0.01f;
                    p.hn = n;
                    p.hd = glm::dot(hit, n);
                    const float vn = glm::dot(p.vel, n);
                    if (vn < 0.0f) {
                        const glm::vec3 tangent = p.vel - n * vn;
                        p.vel = tangent * (p.collide > 0.0f ? 0.8f : std::max(0.0f, 1.0f - 6.0f * dt)) - n * (vn * p.collide);
                    }
                    if (!p.hit && p.hitfx >= 0) {
                        EffectSpawn at;
                        at.pos = hit;
                        at.normal = n;
                        const float sp = glm::length(p.vel);
                        at.dir = sp > 1e-4f ? p.vel / sp : n;
                        hits.push_back({p.hitfx, at});
                    }
                    p.hit = true;
                    if (p.collide_die) p.life = std::min(p.life, p.age);
                }
            }
        }
        // Sub-emitters: an effect set off where each particle with `on_death` dies.
        // (Collected first: setting them off adds particles to the list being walked.)
        std::vector<std::pair<int, EffectSpawn>> deaths;
        for (const auto& p : ps_) {
            if (p.age < p.life || p.death < 0) continue;
            EffectSpawn at;
            at.pos = p.pos;
            const float sp = glm::length(p.vel);
            at.dir = sp > 1e-4f ? p.vel / sp : glm::vec3(0.0f, 1.0f, 0.0f);
            at.normal = p.normal;
            deaths.push_back({p.death, at});
        }
        for (const auto& p : ps_)
            if (p.age >= p.life && p.hist >= 0) free_hist_.push_back(p.hist);
        ps_.erase(std::remove_if(ps_.begin(), ps_.end(), [](const P& p) { return p.age >= p.life; }), ps_.end());
        for (const auto& [di, at] : deaths)
            if (const EffectDef* d = find_effect(death_[static_cast<size_t>(di)])) burst(*d, at);
        for (const auto& [di, at] : hits)
            if (const EffectDef* d = find_effect(death_[static_cast<size_t>(di)])) burst(*d, at);
    }
    /// Append camera-facing quads, farthest first (smoke covers correctly): each
    /// particle, each particle's trail and each ribbon's segments.
    void build(const glm::vec3& cam_pos, std::vector<BillboardVertex>& out) const {
        quads_.clear();
        quads_.reserve(ps_.size());
        auto push = [&](const glm::vec3& centre, const BillboardVertex& v0, const BillboardVertex& v1,
                        const BillboardVertex& v2, const BillboardVertex& v3) {
            const glm::vec3 d = centre - cam_pos;
            quads_.push_back({glm::dot(d, d), {v0, v1, v2, v3}});
        };
        bool any_ribbon = false;
        for (const P& p : ps_) {
            if (p.ribbon >= 0) { any_ribbon = true; continue; }
            float size = 0.0f;
            glm::vec4 c;
            if (!look(p, cam_pos, size, c)) continue;
            const glm::vec2 ex(p.shape, p.seed);
            const glm::vec4 tx = tex_of(p), tx2 = tex2_of(p);
            if (p.hist >= 0) trail(p, cam_pos, size, c, push);
            glm::vec3 view = cam_pos - p.pos;
            const float vd = glm::length(view);
            view = vd > 1e-5f ? view / vd : glm::vec3(0.0f, 0.0f, 1.0f);
            glm::vec3 r, u;
            const float sp = glm::length(p.vel);
            glm::vec3 at = p.pos;
            if (p.flat) {
                // On the surface it came off (the ground), turned by its seed.
                const glm::vec3 n = glm::length(p.normal) > 1e-4f ? glm::normalize(p.normal) : glm::vec3(0.0f, 1.0f, 0.0f);
                const glm::vec3 ref = std::fabs(n.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                const glm::vec3 x = glm::normalize(glm::cross(ref, n)), y = glm::cross(n, x);
                const float a = p.seed * 6.2831853f;
                r = (x * std::cos(a) + y * std::sin(a)) * size;
                u = (y * std::cos(a) - x * std::sin(a)) * size;
                at += n * 0.04f;   // (just off the ground)
            } else if (p.streak > 0.0f && sp > 1e-3f) {
                // Stretched along the motion as it is seen: a spark, a tracer.
                glm::vec3 axis = p.vel / sp;
                axis -= view * glm::dot(axis, view);
                const float al = glm::length(axis);
                if (al > 1e-4f) {
                    axis /= al;
                    const glm::vec3 side = glm::normalize(glm::cross(view, axis));
                    u = axis * std::max(size, 0.5f * sp * p.streak);
                    r = side * size;
                } else {
                    face(view, size, r, u);
                }
            } else {
                face(view, size, r, u);
                if (p.spin != 0.0f) {   // turned about the line to the eye
                    const float a = p.seed * 6.2831853f + p.spin * p.age;
                    const float ca = std::cos(a), sa = std::sin(a);
                    const glm::vec3 r0 = r;
                    r = r0 * ca + u * sa;
                    u = u * ca - r0 * sa;
                }
            }
            push(p.pos, {at - r - u, {0, 0}, c, ex, tx, tx2}, {at + r - u, {1, 0}, c, ex, tx, tx2},
                 {at + r + u, {1, 1}, c, ex, tx, tx2}, {at - r + u, {0, 1}, c, ex, tx, tx2});
        }
        if (any_ribbon) ribbons(cam_pos, push);
        order_.resize(quads_.size());
        for (size_t i = 0; i < quads_.size(); ++i) order_[i] = {quads_[i].d2, static_cast<uint32_t>(i)};
        std::sort(order_.begin(), order_.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
        out.reserve(out.size() + quads_.size() * 4);
        for (const auto& [d2, i] : order_)
            for (const auto& v : quads_[i].v) out.push_back(v);
    }
    size_t alive() const { return ps_.size(); }
    void clear() { ps_.clear(); pending_.clear(); accum_.clear(); lights_.clear(); hist_.clear(); free_hist_.clear(); heads_.clear(); }

    /// The lights effects give now (fading): for the renderer's point lights.
    struct PointLight { glm::vec3 pos, color; float intensity, range; };
    std::vector<PointLight> lights() const {
        std::vector<PointLight> out;
        out.reserve(lights_.size());
        for (const auto& l : lights_) {
            const float f = 1.0f - std::clamp(l.age / std::max(1e-4f, l.life), 0.0f, 1.0f);
            out.push_back({l.pos, l.def.color, l.def.intensity * f * f, l.def.range});
        }
        return out;
    }
    /// A floating-origin rebase moves every particle with the world.
    void apply_shift(const glm::vec3& d) {
        for (auto& l : lights_) l.pos += d;
        for (auto& p : ps_) { p.pos += d; p.origin += d; p.hd += glm::dot(d, p.hn); }
        for (auto& q : pending_) q.at.pos += d;
        for (auto& h : hist_) for (auto& q : h.pts) q += d;
        for (auto& [k, hs] : heads_) for (auto& h : hs) h.last += d;
    }

    static constexpr size_t kMaxParticles = 32000;

private:
    struct P {
        glm::vec3 pos, vel;
        float age = 0.0f, life = 1.0f, size0 = 0.1f, size1 = 0.1f, gravity = 0.0f, drag = 0.0f, streak = 0.0f;
        glm::vec4 c[7];                  // its colours over its life, evenly
        int   nc = 2;
        bool blend = false, flat = false;
        EffectLayer::Ease ease = EffectLayer::Ease::Linear;
        glm::vec3 normal{0.0f, 1.0f, 0.0f};
        float shape = 0.0f, seed = 0.0f;
        float spin = 0.0f, turb = 0.0f, turb_f = 1.0f, bounce = -1.0f, fade_in = 0.0f;   // radians a second
        glm::vec3 origin{0.0f};
        float orbit = 0.0f, attract = 0.0f;   // radians a second; m/s^2
        int   death = -1;                     // index into death_ (an effect set off where it dies)
        float collide = -1.0f;                // the scene: <0 passes through, else bounces with this share
        bool  collide_die = false, hit = false;
        glm::vec3 hn{0.0f, 1.0f, 0.0f};       // the plane of the surface it last hit
        float hd = 0.0f;
        int   hitfx = -1;                     // index into death_ (an effect set off where it first hits)
        int   hist = -1;                      // index into hist_ (where it has been: its trail)
        float trail = 0.0f;
        int   ribbon = -1;                    // the strip it is a point of
        uint32_t order = 0;                   // its place along that strip
        int   tex = -1, motion = -1, cols = 1, rows = 1, frames = 1;
        float fps = 0.0f, motion_strength = 1.0f, frame0 = 0.0f, tile = 0.0f;
    };
    struct Hist {
        static constexpr int kN = 16;
        glm::vec3 pts[kN];
        int head = 0, n = 0;
        float since = 0.0f;
    };
    struct Head { int id; glm::vec3 last; uint32_t frame; float acc; };
    struct Quad { float d2; BillboardVertex v[4]; };
    static constexpr int kRayBudget = 2000;   // scene rays a frame (the rest pass through that frame)

    /// Its size and colour now; false when there is nothing to draw.
    static bool look(const P& p, const glm::vec3& cam_pos, float& size, glm::vec4& c) {
        const float t = std::clamp(p.age / std::max(1e-4f, p.life), 0.0f, 1.0f);
        size = (p.size0 + (p.size1 - p.size0) * effect_ease(p.ease, t)) * 0.5f;
        c = colour_at(p, t);
        // Fade out right in front of the eye: a particle a hand's width away
        // would fill the screen (a trail leaving the hand, muzzle smoke).
        const float dist = glm::length(p.pos - cam_pos);
        c.a = std::max(0.0f, c.a) * std::clamp((dist - 0.25f) / 0.5f, 0.0f, 1.0f);
        if (p.fade_in > 0.0f && t < p.fade_in) c.a *= t / p.fade_in;
        if (c.a <= 0.0f || size <= 0.0f) return false;
        if (p.blend) c.a = -c.a;   // the shader's mark for "covers"
        return true;
    }
    /// The frame of its sheet now: over its life, or `fps` frames a second (looping).
    static glm::vec4 tex_of(const P& p) {
        if (p.tex < 0) return glm::vec4(0.0f);
        const float n = static_cast<float>(std::max(1, p.frames));
        float f;
        if (p.fps > 0.0f) f = std::fmod(p.frame0 + p.age * p.fps, n);
        else if (p.frame0 > 0.0f || n <= 1.0f) f = p.frame0;   // a random still frame
        else f = std::min(n - 1.0f, std::clamp(p.age / std::max(1e-4f, p.life), 0.0f, 1.0f) * (n - 1.0f));
        return glm::vec4(static_cast<float>(p.tex + 1), f, static_cast<float>(p.cols), static_cast<float>(p.rows));
    }
    static glm::vec4 tex2_of(const P& p) {
        if (p.tex < 0) return glm::vec4(0.0f);
        return glm::vec4(static_cast<float>(p.motion + 1), p.motion_strength, static_cast<float>(std::max(1, p.frames)),
                         p.fps > 0.0f ? 1.0f : 0.0f);
    }
    /// One strip through points (camera-facing, or flat on `normal`): a quad a segment,
    /// edges shared so it bends without gaps. Along the strip runs the uv's y.
    template <class Push>
    static void strip(const glm::vec3& cam_pos, const glm::vec3* pts, const float* half, const glm::vec4* col,
                      const float* along, int n, float shape, float seed, bool flat, const glm::vec3& normal,
                      const glm::vec4& tx, const glm::vec4& tx2, Push& push) {
        if (n < 2) return;
        auto side_at = [&](int i) {
            const glm::vec3 t = pts[std::min(n - 1, i + 1)] - pts[std::max(0, i - 1)];
            glm::vec3 s = flat ? glm::cross(t, normal) : glm::cross(t, cam_pos - pts[i]);
            const float l = glm::length(s);
            return l > 1e-6f ? s / l : glm::vec3(0.0f);
        };
        glm::vec3 sa = side_at(0);
        const glm::vec2 ex(shape + 32.0f, seed);   // +32: a strip, not a billboard
        const glm::vec3 lift = flat ? normal * 0.04f : glm::vec3(0.0f);
        for (int i = 0; i + 1 < n; ++i) {
            const glm::vec3 sb = side_at(i + 1);
            const glm::vec3 a = pts[i] + lift, b = pts[i + 1] + lift;
            if (col[i].a == 0.0f && col[i + 1].a == 0.0f) { sa = sb; continue; }
            push((a + b) * 0.5f, {a - sa * half[i], {0.0f, along[i]}, col[i], ex, tx, tx2},
                 {a + sa * half[i], {1.0f, along[i]}, col[i], ex, tx, tx2},
                 {b + sb * half[i + 1], {1.0f, along[i + 1]}, col[i + 1], ex, tx, tx2},
                 {b - sb * half[i + 1], {0.0f, along[i + 1]}, col[i + 1], ex, tx, tx2});
            sa = sb;
        }
    }
    /// A particle's tail: where it has been, narrowing and fading to nothing.
    template <class Push>
    void trail(const P& p, const glm::vec3& cam_pos, float size, const glm::vec4& c, Push& push) const {
        const Hist& h = hist_[static_cast<size_t>(p.hist)];
        if (h.n < 1) return;
        glm::vec3 pts[Hist::kN + 1];
        float half[Hist::kN + 1], along[Hist::kN + 1];
        glm::vec4 col[Hist::kN + 1];
        int n = 0;
        for (int k = 0; k < h.n; ++k) pts[n++] = h.pts[(h.head - h.n + k + Hist::kN) % Hist::kN];
        pts[n++] = p.pos;
        float len = 0.0f;
        for (int k = n - 1; k >= 0; --k) {
            if (k < n - 1) len += glm::length(pts[k + 1] - pts[k]);
            along[k] = p.tile > 0.0f ? len / p.tile : static_cast<float>(n - 1 - k) / static_cast<float>(n - 1);
            const float f = static_cast<float>(k) / static_cast<float>(n - 1);   // 0 its oldest point, 1 the particle
            half[k] = size * f;
            col[k] = glm::vec4(glm::vec3(c), c.a * f);
        }
        strip(cam_pos, pts, half, col, along, n, p.shape, p.seed, p.flat, p.normal, tex_of(p), tex2_of(p), push);
    }
    /// Ribbons: each strip through its points, in the order they were born.
    template <class Push>
    void ribbons(const glm::vec3& cam_pos, Push& push) const {
        rib_.clear();
        for (uint32_t i = 0; i < ps_.size(); ++i) if (ps_[i].ribbon >= 0) rib_.push_back(i);
        std::sort(rib_.begin(), rib_.end(), [&](uint32_t x, uint32_t y) {
            return ps_[x].ribbon != ps_[y].ribbon ? ps_[x].ribbon < ps_[y].ribbon : ps_[x].order < ps_[y].order;
        });
        std::vector<glm::vec3> pts;
        std::vector<float> half, along;
        std::vector<glm::vec4> col;
        for (size_t s0 = 0; s0 < rib_.size();) {
            size_t s1 = s0;
            while (s1 < rib_.size() && ps_[rib_[s1]].ribbon == ps_[rib_[s0]].ribbon) ++s1;
            pts.clear(); half.clear(); along.clear(); col.clear();
            float len = 0.0f;
            for (size_t k = s0; k < s1; ++k) {
                const P& p = ps_[rib_[k]];
                float size = 0.0f;
                glm::vec4 c;
                if (!look(p, cam_pos, size, c)) { c = glm::vec4(0.0f); size = 0.0f; }
                if (!pts.empty()) len += glm::length(p.pos - pts.back());
                pts.push_back(p.pos); half.push_back(size); col.push_back(c);
                along.push_back(p.tile > 0.0f ? len / p.tile : 0.0f);
            }
            const int n = static_cast<int>(pts.size());
            const P& first = ps_[rib_[s0]];
            if (first.tile <= 0.0f)   // stretched once along it
                for (int k = 0; k < n; ++k) along[static_cast<size_t>(k)] = n > 1 ? static_cast<float>(k) / static_cast<float>(n - 1) : 0.0f;
            strip(cam_pos, pts.data(), half.data(), col.data(), along.data(), n, first.shape,
                  static_cast<float>(first.ribbon % 997) / 997.0f, first.flat, first.normal, tex_of(first), tex2_of(first), push);
            s0 = s1;
        }
    }
    /// A streamed ribbon: carried on from the strip whose head is where this segment starts.
    void stream_ribbon(const EffectLayer& L, uint64_t k, const glm::vec3& from, const glm::vec3& to, EffectSpawn at, float dt) {
        auto& hs = heads_[k];
        Head* h = nullptr;
        for (auto& x : hs) if (glm::length(x.last - from) < 0.05f && x.frame + 1 >= frame_) { h = &x; break; }
        bool fresh = false;
        if (!h) { hs.push_back({next_ribbon_++, from, frame_, 0.0f}); h = &hs.back(); fresh = true; }
        h->acc += L.rate * dt;
        int n = static_cast<int>(h->acc);
        h->acc -= static_cast<float>(n);
        const int id = h->id;
        h->last = to;
        h->frame = frame_;
        cur_ribbon_ = id;
        if (fresh) { at.pos = from; spawn_one(L, at, -1.0f); }   // a new strip starts where its emitter is
        for (int i = 1; i <= n; ++i) {
            at.pos = from + (to - from) * (static_cast<float>(i) / static_cast<float>(n));
            spawn_one(L, at, -1.0f);
        }
        cur_ribbon_ = -1;
    }
    static glm::vec4 colour_at(const P& p, float t) {
        const float s = t * static_cast<float>(p.nc - 1);
        const int i = std::min(p.nc - 2, static_cast<int>(s));
        const float f = s - static_cast<float>(i);
        return p.c[i] + (p.c[i + 1] - p.c[i]) * f;
    }
    struct Pending { EffectLayer layer; EffectSpawn at; float wait; };
    struct Lit { glm::vec3 pos; EffectLight def; float age, life; };

    static void face(const glm::vec3& view, float size, glm::vec3& r, glm::vec3& u) {
        glm::vec3 right = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), view);
        if (glm::length(right) < 1e-4f) right = glm::vec3(1.0f, 0.0f, 0.0f);
        right = glm::normalize(right);
        r = right * size;
        u = glm::normalize(glm::cross(view, right)) * size;
    }
    static uint64_t key(const EffectDef& d, size_t layer) {
        return (reinterpret_cast<uintptr_t>(&d) << 6) ^ layer;
    }
    float rnd() {
        rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
        return static_cast<float>(rng_ & 0xFFFFFFu) / static_cast<float>(0x1000000);
    }
    float range(float a, float b) { return a + (b - a) * rnd(); }
    glm::vec3 any_dir() {
        const float z = range(-1.0f, 1.0f), a = range(0.0f, 6.2831853f), r = std::sqrt(std::max(0.0f, 1.0f - z * z));
        return glm::vec3(r * std::cos(a), z, r * std::sin(a));
    }
    glm::vec3 cone(const glm::vec3& axis, float deg) {
        if (deg >= 179.0f) return any_dir();
        const glm::vec3 a = glm::length(axis) > 1e-5f ? glm::normalize(axis) : glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 ref = std::fabs(a.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
        const glm::vec3 x = glm::normalize(glm::cross(ref, a)), y = glm::cross(a, x);
        const float c = std::cos(glm::radians(deg) * std::sqrt(rnd())), s = std::sqrt(std::max(0.0f, 1.0f - c * c));
        const float phi = range(0.0f, 6.2831853f);
        return glm::normalize(a * c + (x * std::cos(phi) + y * std::sin(phi)) * s);
    }
    void spawn_layer(const EffectLayer& L, const EffectSpawn& at) {
        if (L.ribbon) cur_ribbon_ = next_ribbon_++;   // a burst's points make one strip
        spin_ = range(0.0f, 6.2831853f);   // each burst's sphere turned its own way
        if (L.per_metre > 0.0f && at.reach > 0.0f) {
            const int n = std::min(400, static_cast<int>(L.per_metre * at.reach) + 1);
            for (int i = 0; i < n; ++i) {
                EffectSpawn s = at;
                s.pos = at.pos + at.dir * (at.reach * (static_cast<float>(i) + rnd()) / static_cast<float>(n));
                spawn_one(L, s, -1.0f);
            }
        }
        for (int i = 0; i < L.count; ++i) spawn_one(L, at, static_cast<float>(i) / static_cast<float>(std::max(1, L.count)));
        cur_ribbon_ = -1;
    }
    void spawn_one(const EffectLayer& L, const EffectSpawn& at, float ring_at) {
        if (ps_.size() >= kMaxParticles) return;
        const float k = std::max(0.05f, at.scale), ks = std::sqrt(k);
        P p;
        p.pos = at.pos;
        glm::vec3 base;
        switch (L.dir) {
            case EffectLayer::Dir::Back:   base = -at.dir; break;
            case EffectLayer::Dir::Normal: base = at.normal; break;
            case EffectLayer::Dir::Up:     base = glm::vec3(0.0f, 1.0f, 0.0f); break;
            case EffectLayer::Dir::Any:
            case EffectLayer::Dir::Out:
            case EffectLayer::Dir::In:     base = any_dir(); break;
            default:                       base = at.dir; break;
        }
        glm::vec3 dir = L.dir == EffectLayer::Dir::Any || L.dir == EffectLayer::Dir::Out || L.dir == EffectLayer::Dir::In
                            ? base : cone(base, L.spread_deg);
        if (L.ring > 0.0f) {
            // On a level ring around the point, moving out from it.
            const float a = ring_at >= 0.0f ? ring_at * 6.2831853f + range(-0.1f, 0.1f) : range(0.0f, 6.2831853f);
            const glm::vec3 out(std::cos(a), 0.0f, std::sin(a));
            p.pos += out * (L.ring * k);
            dir = L.dir == EffectLayer::Dir::Up ? cone(glm::vec3(0.0f, 1.0f, 0.0f), L.spread_deg)
                                                : glm::normalize(out + glm::vec3(0.0f, range(0.0f, 0.15f), 0.0f));
        }
        if (L.sphere > 0.0f) {
            // On a sphere around the point: a burst evenly over it (a golden spiral,
            // turned at random), a stream anywhere on it.
            glm::vec3 o;
            if (ring_at >= 0.0f) {
                const float n = static_cast<float>(std::max(1, L.count));
                const float y = 1.0f - 2.0f * (ring_at * n + 0.5f) / n;
                const float rr = std::sqrt(std::max(0.0f, 1.0f - y * y));
                const float a = ring_at * n * 2.3999632f + spin_;
                o = glm::vec3(rr * std::cos(a), y, rr * std::sin(a));
            } else {
                o = any_dir();
            }
            p.pos += o * (L.sphere * k);
            if (L.dir != EffectLayer::Dir::In && L.dir != EffectLayer::Dir::Out && L.dir != EffectLayer::Dir::Up)
                dir = o;   // (outward, unless it says which way)
        }
        if (L.jitter > 0.0f) p.pos += any_dir() * (L.jitter * k * std::cbrt(rnd()));
        if (L.box.x > 0.0f || L.box.y > 0.0f || L.box.z > 0.0f)
            p.pos += glm::vec3((rnd() * 2.0f - 1.0f) * L.box.x, (rnd() * 2.0f - 1.0f) * L.box.y, (rnd() * 2.0f - 1.0f) * L.box.z) * k;
        if (L.dir == EffectLayer::Dir::Out || L.dir == EffectLayer::Dir::In) {
            // Away from the point, or towards it -- from wherever it was born.
            const glm::vec3 off = p.pos - at.pos;
            const float ol = glm::length(off);
            const glm::vec3 radial = ol > 1e-4f ? off / ol : dir;
            dir = L.dir == EffectLayer::Dir::Out ? radial : -radial;
        }
        const float speed = range(L.speed_min, L.speed_max) * k;
        p.vel = dir * speed;
        p.life = L.reach ? (speed > 1e-3f ? std::max(0.01f, at.reach / speed) : 0.0f) : range(L.life_min, L.life_max);
        if (p.life <= 0.0f) return;
        p.size0 = L.size_start * ks;
        p.size1 = L.size_end * ks;
        p.nc = 2 + std::min(5, L.color_mids);
        p.c[0] = L.color_start;
        for (int m = 0; m < p.nc - 2; ++m) p.c[1 + m] = L.color_mid[m];
        p.c[p.nc - 1] = L.color_end;
        p.ease = L.ease;
        p.flat = L.flat;
        p.normal = at.normal;
        p.gravity = L.gravity;
        p.drag = L.drag;
        p.vel += at.vel * L.inherit;
        p.turb = L.turbulence * k;
        p.turb_f = L.turb_freq / std::max(0.05f, k);
        p.bounce = L.bounce;
        p.origin = at.pos;
        p.fade_in = L.fade_in;
        p.orbit = L.orbit * 0.0174533f;
        p.attract = L.attract * k;
        if (!L.on_death.empty()) {
            auto it = std::find(death_.begin(), death_.end(), L.on_death);
            p.death = static_cast<int>(it - death_.begin());
            if (it == death_.end()) death_.push_back(L.on_death);
        }
        if (L.spin_max != 0.0f || L.spin_min != 0.0f)
            p.spin = range(L.spin_min, L.spin_max) * 0.0174533f * (rnd() < 0.5f ? -1.0f : 1.0f);
        p.streak = L.streak;
        p.blend = L.blend;
        p.shape = static_cast<float>(L.shape >= 0 ? L.shape : L.blend ? 2 : L.streak > 0.0f ? 0 : 1);
        p.seed = rnd();
        p.collide = L.collide;
        p.collide_die = L.collide_die;
        if (!L.on_hit.empty()) {
            auto it = std::find(death_.begin(), death_.end(), L.on_hit);
            p.hitfx = static_cast<int>(it - death_.begin());
            if (it == death_.end()) death_.push_back(L.on_hit);
        }
        p.tile = L.tile;
        if (L.ribbon) { p.ribbon = cur_ribbon_ >= 0 ? cur_ribbon_ : next_ribbon_++; p.order = next_order_++; }
        else if (L.trail > 0.0f) {
            p.trail = L.trail;
            if (!free_hist_.empty()) { p.hist = free_hist_.back(); free_hist_.pop_back(); }
            else { p.hist = static_cast<int>(hist_.size()); hist_.emplace_back(); }
            hist_[static_cast<size_t>(p.hist)] = Hist{};
        }
        if (L.texture >= 0) {
            p.tex = L.texture;
            p.motion = L.motion;
            p.cols = L.cols;
            p.rows = L.rows;
            p.frames = L.frames > 0 ? std::min(L.frames, L.cols * L.rows) : L.cols * L.rows;
            p.fps = L.fps;
            p.motion_strength = L.motion_strength;
            if (L.random_frame) p.frame0 = std::floor(rnd() * static_cast<float>(p.frames));
        }
        ps_.push_back(p);
    }

    std::vector<P> ps_;
    std::vector<std::string> death_;   // effects particles set off when they die
    std::vector<Pending> pending_;
    std::unordered_map<uint64_t, float> accum_;
    std::vector<Lit> lights_;
    mutable std::vector<std::pair<float, uint32_t>> order_;
    mutable std::vector<Quad> quads_;
    mutable std::vector<uint32_t> rib_;
    std::vector<Hist> hist_;
    std::vector<int> free_hist_;
    std::unordered_map<uint64_t, std::vector<Head>> heads_;
    SceneRay scene_;
    uint32_t frame_ = 0, next_order_ = 0;
    size_t ray_start_ = 0;
    int next_ribbon_ = 0, cur_ribbon_ = -1;
    uint32_t rng_ = 0x9E3779B9u;
    float spin_ = 0.0f;
};

}  // namespace schizo::vfx
