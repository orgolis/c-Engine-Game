#pragma once

// ============================================================================
// C5 · Casting abilities -- cast time, channelling, targeting, a hotbar.
// ============================================================================
//
// gameplay_abilities.h has the primitive (cost, cooldown, tag gates, effects
// applied at once). This is what a player casts:
//
//   AbilityDef   -- data (`ability <id>` blocks in .items files): cost,
//                   cooldown, tags, a cast time before it goes off (optionally
//                   broken by moving), or a channel that keeps going off while
//                   the key is held; who it reaches (the caster, the one aimed
//                   at, everyone around the caster, everyone around the aimed
//                   point); damage and effects for them and for the caster;
//                   a VFX name handed out with its events.
//   AbilityBar   -- the authorable component: which ability is on which slot
//                   (keys 1..8 in Play), plus the cooldowns and the cast now.
//   step_ability_bar -- one frame: start, wind up, fire, channel, cool down.
//
// An aimed or area-at-aim ability with a `speed` flies (AbilityShots on the
// caster, moved by tick_ability_shots): it falls by its `arc`, and takes
// effect where it meets someone (not of the caster's team) or the world -- an
// area one goes off there too, or where its flight ends. Without a speed it
// takes effect at once, as before.
//
// Every stage publishes a gameplay event (ability.cast, ability.fire,
// ability.hit, ability.interrupted, ability.end) carrying the ability id; the
// AbilityFired list says where each one went off -- the hooks for effects,
// sounds and scripts. Checked by tools/gameplay_check.
//
// Since 0.8.68: an ability puts statuses on who it reaches (`inflict burning 2`)
// or on its caster (`self_status hasted`) -- gameplay_status.h; `target cone`
// reaches those in front within `radius` and `angle`; `zone 6 1` leaves its
// area behind for 6 s, going off again every second (`zone_hits allies`: on the
// caster's side instead); `labels` are free words a game's rules look for
// (gameplay_perks.h).

#include "world.h"
#include "definition_text.h"
#include "gameplay_abilities.h"
#include "gameplay_attributes.h"
#include "gameplay_combat.h"
#include "gameplay_damage.h"
#include "gameplay_effects.h"
#include "gameplay_events.h"
#include "gameplay_tags.h"
#include "gameplay_weapons.h"   // hitscan_target, WorldRayFn
#include "gameplay_skills.h"    // learning a skill grants abilities
#include "gameplay_status.h"    // what abilities put on who they reach
#include "authorable_components.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <cstdint>
#include <string>
#include <vector>

namespace schizo::ecs {

enum class AbilityTargeting : uint8_t { Self, Aimed, AreaAroundSelf, AreaAtAim, Cone };

// One change an ability makes to an attribute: at once, or for a while (and
// undone after).
struct AbilityEffect {
    std::string attribute;
    float       amount = 0.0f;
    float       duration = 0.0f;   // 0: at once
    bool operator==(const AbilityEffect&) const = default;
};

inline GameplayEffect to_gameplay_effect(const AbilityEffect& e, const std::string& name) {
    if (e.duration <= 0.0f) return make_instant(name, e.attribute, e.amount);
    GameplayEffect fx;
    fx.name = "ability:" + name + ":" + e.attribute;
    fx.duration_type = EffectDurationType::Duration;
    fx.duration = e.duration;
    fx.revert_on_end = true;
    fx.refresh_existing = true;
    fx.modifiers.push_back({e.attribute, EffectOp::Add, e.amount});
    return fx;
}

struct AbilityDef {
    std::string id, name;
    std::string cost_attribute;            // "" = free
    float       cost = 0.0f;
    float       cooldown = 0.0f;
    int         charges = 1;               // uses it holds; the cooldown gives them back one after another
    std::vector<std::string> require_tags, block_tags;
    float       cast_time = 0.0f;          // wind-up before it goes off
    bool        cast_while_moving = true;  // false: moving breaks the cast
    float       channel_time = 0.0f;       // > 0: goes off every period while held, this long at most
    float       channel_period = 0.5f;
    AbilityTargeting targeting = AbilityTargeting::Self;
    float       range = 25.0f;             // aimed: how far
    float       radius = 3.0f;             // areas
    float       damage = 0.0f;             // to each one reached
    std::string damage_type = "magic";
    std::vector<AbilityEffect> self_effects, target_effects;
    std::string vfx;                       // handed out with the events, for effects to pick up
    float       speed = 0.0f;              // > 0: aimed / area-at-aim abilities fly at this speed (m/s)
    float       arc = 0.0f;                // a flying one falls by this (m/s^2): thrown things
    float       spread = 0.0f;             // aimed: degrees it may go off its aim (a cone; 0: dead on)
    float       knockdown = 0.0f;          // > 0: characters it leaves alive within this (m) are knocked down (a blast)
    // Explosions (0.8.70): how the blast falls off, throws and shakes.
    float       falloff = 1.0f;            // an area's damage at its edge, as a share of the centre's (1: the same all over)
    float       force = 0.0f;              // m/s it throws things at its centre (none at its edge); below 0 pulls in
    float       shake = 0.0f;              // 0..1: how hard the camera shakes near it
    std::string about;                     // what it does, in a sentence
    // Moves the caster as it goes off (the player): `move blink 10` -- there at
    // once, up to 10 m along the aim, stopping short of walls; `move dash 12`
    // -- a 12 m dash along the aim; `move leap 9 7` -- thrown up at 9 m/s and
    // forward at 7.
    enum class Move : uint8_t { None, Blink, Dash, Leap };
    Move        move = Move::None;
    float       move_a = 0.0f, move_b = 0.0f;
    // Elemental powers (0.8.68).
    struct StatusPut {
        std::string id;
        int stacks = 1;
        bool operator==(const StatusPut&) const = default;
    };
    std::vector<StatusPut> inflict;        // on each one reached
    std::vector<StatusPut> self_statuses;  // on the caster
    float       angle = 90.0f;             // cone: how wide (degrees)
    float       zone_time = 0.0f;          // > 0: its area stays this long, going off every zone_period
    float       zone_period = 1.0f;
    enum class ZoneHits : uint8_t { Enemies, Allies, All };
    ZoneHits    zone_hits = ZoneHits::Enemies;
    std::vector<std::string> labels;       // free words the game's rules can look for
    bool report_impact = false;
    bool signal_only = false; // Resolve the impact in a project script.
    int recasts = 0;
    float recast_window = 0;
    std::string recharge_stat, damage_stat; // optional percent bonuses authored by the project
    std::string spawn_prefab;              // project scene prefab, instantiated at the resolved point
    float spawn_lifetime = 0, spawn_health = 0, spawn_forward = 0, spawn_up = 0;
    float spawn_hurt_radius = 0.6f, spawn_hurt_height = 0;
    int spawn_limit = 0;                   // per caster and ability; zero is unlimited
    bool has_label(const std::string& l) const { return std::find(labels.begin(), labels.end(), l) != labels.end(); }
    bool operator==(const AbilityDef&) const = default;
};

inline float recharge_rate(const AttributeSet* attrs, const AbilityDef* d) {
    if (!d || d->recharge_stat.empty()) return 1.0f;
    return std::max(0.01f, 1.0f + bonus_stat(attrs, d->recharge_stat.c_str()) / 100.0f);
}
inline float ability_hit_damage(const AttributeSet* attrs, const AbilityDef& d) {
    const float specialized = d.damage_stat.empty() ? 0.0f : bonus_stat(attrs, d.damage_stat.c_str());
    return d.damage * std::max(0.0f, 1.0f + (bonus_stat(attrs, "Damage") +
               bonus_stat(attrs, "AbilityDamage") + specialized) / 100.0f);
}

inline std::vector<AbilityDef>& ability_def_registry() { static std::vector<AbilityDef> r; return r; }
inline void register_ability_def(const AbilityDef& d) {
    for (auto& e : ability_def_registry()) if (e.id == d.id) { e = d; return; }
    ability_def_registry().push_back(d);
}
inline const AbilityDef* find_ability_def(const std::string& id) {
    for (const auto& e : ability_def_registry()) if (e.id == id) return &e;
    return nullptr;
}

struct AbilityBar {
    std::vector<std::string> slots;        // ability ids, slot i on key i+1
    int max_slots = 0;                     // > 0: this many slots; abilities learned beyond them are known, to equip
    std::vector<std::string> known;        // every ability it has (on the bar or not)
    // Runtime (not saved)
    std::vector<float> cooldown;           // per slot, seconds left (with charges: until the next one is back)
    std::vector<int>   spent;              // per slot, charges used and not back yet (abilities with charges only)
    std::string repeat_id;
    int repeat_left = 0;
    float repeat_time = 0;
    int   casting = -1;                    // the slot being cast or channelled
    float cast_timer = 0.0f;               // wind-up done so far
    bool  channelling = false;
    float channel_timer = 0.0f, tick_timer = 0.0f;
    struct Resting { std::string id; float cooldown = 0.0f; int spent = 0; };
    std::vector<Resting> resting_cooldown; // abilities taken off the bar, cooling down still
};

/// How many uses an ability holds: 1, unless it says `charges`.
inline int ability_charges(const AbilityDef* d) { return d ? std::clamp(d->charges, 1, 99) : 1; }

/// What this caster's cooldowns are of their length: CooldownReduction (a bonus stat) makes them % shorter, at most 75.
inline float cooldown_share(const AttributeSet* attrs) {
    return 1.0f - std::clamp(bonus_stat(attrs, "CooldownReduction"), 0.0f, 75.0f) / 100.0f;
}

/// Take `seconds` off a cooldown. With charges, each time it ends one is back,
/// and it starts again (`whole` seconds) while more are missing; what a long
/// frame has left over counts for the next one.
inline void cool_down(float& left, int& spent, int charges, float whole, float seconds) {
    spent = charges > 1 ? std::clamp(spent, 0, charges) : 0;
    left -= seconds;
    while (left <= 0.0f && spent > 0) {
        if (--spent > 0 && whole > 0.0f) left += whole;
    }
    left = std::max(0.0f, left);
}

/// How many uses the ability in a slot has left now (one without charges: 1 when it has cooled down).
inline int ability_charges_left(const AbilityBar& bar, int slot) {
    if (slot < 0 || slot >= static_cast<int>(bar.slots.size())) return 0;
    const size_t i = static_cast<size_t>(slot);
    const AbilityDef* d = find_ability_def(bar.slots[i]);
    if (!d) return 0;
    const int n = ability_charges(d);
    if (n == 1) return i < bar.cooldown.size() && bar.cooldown[i] > 0.0f ? 0 : 1;
    return std::clamp(n - (i < bar.spent.size() ? bar.spent[i] : 0), 0, n);
}

/// Every ability ready at once, with all its charges, and no cast under way.
inline void refresh_abilities(AbilityBar& bar) {
    bar.cooldown.assign(bar.slots.size(), 0.0f);
    bar.spent.assign(bar.slots.size(), 0);
    bar.resting_cooldown.clear();
    bar.casting = -1;
    bar.channelling = false;
}

struct AbilityCastInput {
    int       pressed = -1;                // slot pressed this frame
    bool      held = false;                // the casting slot's key is down
    glm::vec3 origin{0.0f};                // where aimed abilities start (the eye)
    glm::vec3 aim{0.0f, 0.0f, -1.0f};      // unit
    glm::vec3 caster_pos{0.0f};            // where areas around the caster centre
    bool      moving = false;
};

struct AbilityFired {
    int         slot = -1;
    std::string id, vfx;
    glm::vec3   point{0.0f};               // where it went off (where it was launched, for a flying one)
    int         targets = 0;
    glm::vec3   origin{0.0f}, dir{0.0f, 0.0f, -1.0f};   // where it started and which way
    bool        launched = false;          // flying: it takes effect later (tick_ability_shots)
    bool        on_actor = false;          // aimed: it reached someone
    AbilityDef::Move move = AbilityDef::Move::None;   // the caster to move (the host does it)
    float       move_a = 0.0f, move_b = 0.0f;
};

/// Abilities in flight, on their caster.
struct AbilityShot {
    std::string id;
    glm::vec3   pos{0.0f}, vel{0.0f};
    float       life = 0.0f;               // seconds left
};
struct AbilityShots { std::vector<AbilityShot> shots; };

struct AbilityObjectRequest {
    Entity caster;
    std::string ability;
    glm::vec3 position, facing;
};
struct AbilityObjectRequests { std::vector<AbilityObjectRequest> pending; };
struct AbilityObjectPart { Entity owner; uint32_t root; };

inline void queue_ability_object(World& w, Entity caster, const AbilityDef& d,
                                 glm::vec3 point, glm::vec3 direction) {
    if (d.spawn_prefab.empty()) return;
    if (const auto* policy = w.registry().ctx().find<DamageAuthority>(); policy && !policy->authoritative) return;
    direction.y = 0;
    if (glm::length(direction) < 1e-4f) {
        const auto* t = w.try_get<Transform>(caster);
        direction = t ? t->rotation * glm::vec3(0, 0, 1) : glm::vec3(0, 0, 1);
        direction.y = 0;
    }
    direction = glm::length(direction) > 1e-4f ? glm::normalize(direction) : glm::vec3(0, 0, 1);
    point += direction * d.spawn_forward;
    point.y += d.spawn_up;
    w.registry().ctx().emplace<AbilityObjectRequests>().pending.push_back({caster, d.id, point, direction});
}

/// Where a flying ability took effect (for its effect), and one moved this frame (its trail).
struct AbilityImpact {
    std::string id;
    Entity      caster = null_entity;
    glm::vec3   point{0.0f}, normal{0.0f, 1.0f, 0.0f};
    int         targets = 0;
    bool        on_actor = false;
};
struct AbilityFlight { std::string id; glm::vec3 from{0.0f}, to{0.0f}; };

namespace ability_detail {
inline void publish(GameplayEventBus* bus, const char* name, Entity caster, Entity target, float value, const std::string& id) {
    if (!bus) return;
    GameplayEvent ev; ev.name = name; ev.instigator = caster; ev.target = target; ev.value = value; ev.param = id;
    bus->publish(ev);
}
inline void report_impact(GameplayEventBus* bus, const AbilityDef& d, Entity caster, Entity target,
                          glm::vec3 start, glm::vec3 end) {
    if (!bus || !d.report_impact) return;
    GameplayEvent ev;
    ev.name = "ability.impact";
    ev.instigator = caster;
    ev.target = target;
    ev.param = d.id;
    ev.segment = {start, end, true};
    bus->publish(ev);
}
inline bool affordable(World& w, Entity caster, const AbilityDef& d) {
    if (d.cost_attribute.empty() || d.cost <= 0.0f) return true;
    const AttributeSet* a = w.try_get<AttributeSet>(caster);
    return a && a->get(d.cost_attribute) >= d.cost;
}
inline void pay(World& w, Entity caster, const AbilityDef& d) {
    if (d.cost_attribute.empty() || d.cost <= 0.0f) return;
    if (AttributeSet* a = w.try_get<AttributeSet>(caster)) a->set(d.cost_attribute, a->get(d.cost_attribute) - d.cost);
}
inline bool tags_allow(World& w, Entity caster, const AbilityDef& d) {
    if (const auto* attrs = w.try_get<AttributeSet>(caster))
        if (const auto* health = attrs->find("Health"); health && health->current <= 0.0f) return false;
    const GameplayTags* tags = w.try_get<GameplayTags>(caster);
    if (tags && (tags->has("status.stunned") || tags->has("state.stunned"))) return false;
    for (const auto& t : d.require_tags) if (!tags || !tags->has(t)) return false;
    if (tags) for (const auto& t : d.block_tags) if (tags->has(t)) return false;
    return true;
}
/// The entity's team: its first `team.*` tag ("" when none).
inline std::string team_of(World& w, Entity e) {
    if (!w.valid(e)) return {};
    if (const GameplayTags* t = w.try_get<GameplayTags>(e))
        for (const auto& s : t->tags)
            if (s.rfind("team.", 0) == 0) return s;
    return {};
}
inline bool in_area(World& w, Entity e, const Transform& t, const glm::vec3& centre, float radius) {
    glm::vec3 point = t.position;
    if (const auto* ca = w.try_get<CombatActor>(e)) {
        const auto sphere = combat_hurtbox(*ca, t.position);
        point = sphere.center;
        radius += sphere.radius;
    }
    const auto delta = point - centre;
    return glm::dot(delta, delta) <= radius * radius;
}
/// On the caster's side: the caster, and those of its team.
inline bool ally_of(World& w, Entity caster, Entity e) {
    if (e == caster) return true;
    const std::string team = team_of(w, caster);
    return !team.empty() && team_of(w, e) == team;
}
/// In a cone from `from` along `dir`: within `reach` and half `angle` of it.
inline bool in_cone(World& w, Entity e, const Transform& t, const glm::vec3& from, const glm::vec3& dir, float reach, float angle) {
    if (!in_area(w, e, t, from, reach)) return false;
    glm::vec3 point = t.position;
    if (const auto* ca = w.try_get<CombatActor>(e)) point = combat_hurtbox(*ca, t.position).center;
    glm::vec3 to = point - from;
    to.y = 0.0f;
    glm::vec3 fwd(dir.x, 0.0f, dir.z);
    if (glm::length(to) < 0.8f) return true;   // close enough to touch
    if (glm::length(fwd) < 1e-4f) return true;
    return glm::dot(glm::normalize(to), glm::normalize(fwd)) >= std::cos(glm::radians(angle * 0.5f));
}
/// What an ability does to one it reached: damage, effects, statuses.
inline float affect(World& w, Entity caster, const AbilityDef& d, Entity e, float dmg, GameplayEventBus* bus) {
    GameplayEvent contact;
    const Entity bearer=damage_owner(w,e);
    if(bus && bearer!=null_entity) if(auto* statuses=w.try_get<Statuses>(bearer))
        for(const auto& s:statuses->list)contact.prior_statuses.emplace_back(s.id,s.stacks);
    float dealt = 0.0f;
    if (d.damage > 0.0f) {
        DamageInfo di{dmg, d.damage_type, "Health", caster};
        di.source = d.id;
        dealt = apply_damage(w, e, di);
    }
    const Entity owner = damage_owner(w, e);
    if (owner != null_entity) {
        for (const auto& fx : d.target_effects) apply_effect(w, owner, to_gameplay_effect(fx, d.id));
        for (const auto& st : d.inflict) apply_status(w, owner, st.id, st.stacks, caster, bus);
    }
    if(bus){contact.name="ability.hit";contact.instigator=caster;contact.target=e;
        contact.value=dealt;contact.param=d.id;bus->publish(contact);}
    return dealt;
}
}  // namespace ability_detail

/// A blast the host shows and feels: it throws what has a body (props, the dead,
/// the player -- not the one who set it off), knocks people near its centre down,
/// shakes the camera and, from a script, shows its effect. Queued in the world's
/// context as each goes off; the host takes them every frame (Play: main.cpp).
struct Explosion {
    glm::vec3   at{0.0f};
    float       radius = 3.0f;
    float       force = 0.0f;              // m/s at the centre, none at the edge; below 0 pulls in
    float       shake = 0.0f;              // 0..1
    std::string effect;                    // an effect to show there ("" for an ability: it has its own)
    Entity      by = null_entity;
};
struct Explosions { std::vector<Explosion> list; };
inline Explosions& explosions(World& w) { return w.registry().ctx().emplace<Explosions>(); }

/// An ability's area left behind (`zone`): it goes off again every period.
struct AbilityZone {
    std::string id;
    glm::vec3   pos{0.0f};
    float       remaining = 0.0f, timer = 0.0f;
};
struct AbilityZones { std::vector<AbilityZone> zones; };

namespace ability_detail {
inline void leave_zone(World& w, Entity caster, const AbilityDef& d, const glm::vec3& at) {
    if (d.zone_time <= 0.0f) return;
    if (!w.has<AbilityZones>(caster)) w.add<AbilityZones>(caster, AbilityZones{});
    w.get<AbilityZones>(caster).zones.push_back({d.id, at, d.zone_time, 0.0f});
}

/// The nearest hurtbox along a ray that is not the caster's nor its team's.
inline Entity target_along(World& w, Entity caster, const glm::vec3& origin, const glm::vec3& dir, float max_t, float& out_t) {
    const std::string team = team_of(w, caster);
    Entity best = null_entity;
    float best_t = max_t;
    w.each<CombatActor, Transform>([&](Entity e, CombatActor& ca, Transform& t) {
        if (e == caster) return;
        if (!team.empty() && team_of(w, e) == team) return;
        const HitSphere hb = combat_hurtbox(ca, t.position);
        float tt = 0.0f;
        if (ray_sphere(origin, dir, hb.center, hb.radius, best_t, tt) && tt < best_t) { best_t = tt; best = e; }
    });
    out_t = best_t;
    return best;
}
/// An area's damage on `e`: all of it at the centre, `falloff` of it at the edge.
inline float falloff_at(World& w, const AbilityDef& d, Entity e, const glm::vec3& centre) {
    if (d.falloff >= 1.0f || d.targeting == AbilityTargeting::Aimed || d.radius <= 0.0f) return 1.0f;
    const Transform* t = w.try_get<Transform>(e);
    if (!t) return 1.0f;
    const float k = std::clamp(glm::length(t->position - centre) / d.radius, 0.0f, 1.0f);
    return 1.0f - (1.0f - std::clamp(d.falloff, 0.0f, 1.0f)) * k;
}
/// Apply the ability to who it reached: `hit` (aimed), or everyone around
/// `centre` (areas). Returns how many.
inline int reach_targets(World& w, Entity caster, const AbilityDef& d, const glm::vec3& centre, Entity hit, GameplayEventBus* bus) {
    std::vector<Entity> hits;
    if (d.targeting == AbilityTargeting::Aimed) {
        if (hit != null_entity) hits.push_back(hit);
    } else if (d.targeting != AbilityTargeting::Self) {
        const std::string team = team_of(w, caster);
        w.each<Transform>([&](Entity e, Transform& t) {
            if (e == caster) return;
            if (!w.has<CombatActor>(e) && !w.has<AttributeSet>(e)) return;
            if (!team.empty() && team_of(w, e) == team) return;   // not its own side
            if (in_area(w, e, t, centre, d.radius)) hits.push_back(e);
        });
    }
    if (d.targeting != AbilityTargeting::Aimed) unique_damage_owners(w, hits);
    const float dmg = ability_hit_damage(w.try_get<AttributeSet>(caster), d);
    if (!d.signal_only) for (Entity e : hits) affect(w, caster, d, e, dmg * falloff_at(w, d, e, centre), bus);
    if (d.targeting != AbilityTargeting::Aimed) leave_zone(w, caster, d, centre);
    if (d.force != 0.0f || d.shake > 0.0f) explosions(w).list.push_back({centre, d.radius, d.force, d.shake, {}, caster});
    return static_cast<int>(hits.size());
}

// The ability goes off once: reach its targets and apply everything -- or,
// with a speed, set off in flight.
/// `dir` turned by up to `deg` degrees, evenly over the cone (a spread).
inline glm::vec3 spread_aim(const glm::vec3& dir, float deg, uint64_t& state) {
    if (deg <= 0.0f) return dir;
    auto next = [&state] {
        uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return static_cast<float>((z ^ (z >> 31)) >> 40) / 16777216.0f;
    };
    const float r = std::sqrt(next()) * glm::radians(deg), a = next() * 6.2831853f;
    const glm::vec3 side = glm::normalize(glm::cross(dir, std::fabs(dir.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
    const glm::vec3 up = glm::cross(side, dir);
    return glm::normalize(dir + (side * std::cos(a) + up * std::sin(a)) * std::tan(r));
}
inline uint64_t& ability_spread_state() { static uint64_t s = 0x2545F4914F6CDD1DULL; return s; }

inline AbilityFired fire(World& w, Entity caster, const AbilityDef& d, int slot, const AbilityCastInput& in,
                         const WorldRayFn* world, GameplayEventBus* bus) {
    AbilityFired f;
    f.slot = slot; f.id = d.id; f.vfx = d.vfx;
    f.origin = in.origin;
    // Where it goes: the aim, off by up to its spread.
    glm::vec3 aim0 = glm::length(in.aim) > 1e-5f ? glm::normalize(in.aim) : glm::vec3(0.0f, 0.0f, -1.0f);
    if (d.spread > 0.0f && (d.targeting == AbilityTargeting::Aimed || d.targeting == AbilityTargeting::AreaAtAim))
        aim0 = spread_aim(aim0, d.spread, ability_spread_state());
    f.dir = aim0;
    if (d.speed > 0.0f && (d.targeting == AbilityTargeting::Aimed || d.targeting == AbilityTargeting::AreaAtAim)) {
        AbilityShot s;
        s.id = d.id;
        s.pos = in.origin;
        s.vel = f.dir * d.speed;
        s.life = d.arc > 0.0f ? 8.0f : std::max(0.05f, d.range / d.speed);
        if (!w.has<AbilityShots>(caster)) w.add<AbilityShots>(caster, AbilityShots{});
        w.get<AbilityShots>(caster).shots.push_back(s);
        for (const auto& e : d.self_effects) apply_effect(w, caster, to_gameplay_effect(e, d.name));
        for (const auto& st : d.self_statuses) apply_status(w, caster, st.id, st.stacks, caster, bus);
        f.point = in.origin;
        f.launched = true;
        publish(bus, "ability.fire", caster, null_entity, 0.0f, d.id);
        return f;
    }
    std::vector<Entity> hits;
    glm::vec3 centre = in.caster_pos;
    const glm::vec3 aim = aim0;
    float wall_t = d.range;
    glm::vec3 n(0.0f, 1.0f, 0.0f);
    const bool wall = (d.targeting == AbilityTargeting::Aimed || d.targeting == AbilityTargeting::AreaAtAim) &&
                      world && *world && (*world)(in.origin, aim, d.range, wall_t, n);
    switch (d.targeting) {
        case AbilityTargeting::Self:
            f.point = in.caster_pos;
            break;
        case AbilityTargeting::Cone: {
            // Those in front: from the caster, the way it aims (flat). A dash makes it a
            // lunge: it reaches as far as the dash carries the caster, and its radius on.
            const float reach = d.radius + (d.move == AbilityDef::Move::Dash ? std::max(0.0f, d.move_a) : 0.0f);
            f.point = in.caster_pos + glm::vec3(aim.x, 0.0f, aim.z) * (reach - d.radius * 0.5f);
            const std::string team = team_of(w, caster);
            w.each<Transform>([&](Entity e, Transform& t) {
                if (e == caster) return;
                if (!w.has<CombatActor>(e) && !w.has<AttributeSet>(e)) return;
                if (!team.empty() && team_of(w, e) == team) return;
                if (in_cone(w, e, t, in.caster_pos, aim, reach, d.angle)) hits.push_back(e);
            });
            break;
        }
        case AbilityTargeting::Aimed: {
            float t = 0.0f;
            const Entity hit = target_along(w, caster, in.origin, aim, wall ? wall_t : d.range, t);
            if (hit != null_entity) { hits.push_back(hit); f.point = in.origin + aim * t; f.on_actor = true; }
            else f.point = in.origin + aim * (wall ? wall_t : d.range);
            break;
        }
        case AbilityTargeting::AreaAtAim:
            centre = in.origin + aim * (wall ? wall_t : d.range);
            if (!wall && world && *world) {
                // Aimed at nothing (the sky): it comes down on the ground below.
                float down_t = 0.0f;
                glm::vec3 dn(0.0f, 1.0f, 0.0f);
                if ((*world)(centre, glm::vec3(0.0f, -1.0f, 0.0f), 200.0f, down_t, dn)) centre.y -= down_t;
            }
            [[fallthrough]];
        case AbilityTargeting::AreaAroundSelf: {
            f.point = centre;
            const std::string team = team_of(w, caster);
            w.each<Transform>([&](Entity e, Transform& t) {
                if (e == caster) return;
                if (!w.has<CombatActor>(e) && !w.has<AttributeSet>(e)) return;
                if (!team.empty() && team_of(w, e) == team) return;   // not its own side
                if (in_area(w, e, t, centre, d.radius)) hits.push_back(e);
            });
            break;
        }
    }
    for (const auto& e : d.self_effects) apply_effect(w, caster, to_gameplay_effect(e, d.name));
    for (const auto& st : d.self_statuses) apply_status(w, caster, st.id, st.stacks, caster, bus);
    f.move = d.move;
    f.move_a = d.move_a;
    f.move_b = d.move_b;
    if (d.targeting != AbilityTargeting::Aimed) unique_damage_owners(w, hits);
    const float dmg = ability_hit_damage(w.try_get<AttributeSet>(caster), d);
    const glm::vec3 blast_at = d.targeting == AbilityTargeting::Aimed || d.targeting == AbilityTargeting::Cone ? f.point : centre;
    if (!d.signal_only) for (Entity e : hits) affect(w, caster, d, e, dmg * falloff_at(w, d, e, blast_at), bus);
    if (d.force != 0.0f || d.shake > 0.0f) explosions(w).list.push_back({blast_at, d.radius, d.force, d.shake, {}, caster});
    // An area (or the caster's own place) stays: a zone.
    if (d.targeting == AbilityTargeting::AreaAtAim || d.targeting == AbilityTargeting::AreaAroundSelf ||
        d.targeting == AbilityTargeting::Self)
        leave_zone(w, caster, d, f.point);
    queue_ability_object(w, caster, d, f.point, f.dir);
    report_impact(bus, d, caster, hits.empty() ? null_entity : hits.front(), in.origin, f.point);
    f.targets = static_cast<int>(hits.size());
    publish(bus, "ability.fire", caster, null_entity, static_cast<float>(f.targets), d.id);
    return f;
}
}  // namespace ability_detail

/// Move the abilities in flight: each falls by its arc and takes effect where
/// it meets someone or the world (an area one also where its flight ends).
/// `impacts`: where each took effect; `flights`: the path each flew this frame.
inline void tick_ability_shots(World& w, float dt, const WorldRayFn* world, GameplayEventBus* bus,
                               std::vector<AbilityImpact>* impacts = nullptr, std::vector<AbilityFlight>* flights = nullptr,
                               const std::function<WorldRayFn(Entity)>& caster_ray = {}) {
    std::vector<Entity> casters;
    w.each<AbilityShots>([&](Entity e, AbilityShots& s) { if (!s.shots.empty()) casters.push_back(e); });
    for (Entity caster : casters) {
        if (!w.valid(caster) || !w.has<AbilityShots>(caster)) continue;
        const auto filtered = caster_ray ? caster_ray(caster) : WorldRayFn{};
        const auto* ray = filtered ? &filtered : world;
        std::vector<AbilityShot> shots = std::move(w.get<AbilityShots>(caster).shots);
        std::vector<AbilityShot> keep;
        for (AbilityShot& s : shots) {
            const AbilityDef* d = find_ability_def(s.id);
            if (!d) continue;
            s.vel.y -= d->arc * dt;
            const glm::vec3 step = s.vel * dt;
            const float len = glm::length(step);
            const glm::vec3 dir = len > 1e-6f ? step / len : glm::vec3(0.0f, -1.0f, 0.0f);
            float tw = len;
            glm::vec3 n(0.0f, 1.0f, 0.0f);
            const bool wall = ray && *ray && len > 1e-6f && (*ray)(s.pos, dir, len, tw, n);
            float ta = wall ? tw : len;
            const Entity hit = len > 1e-6f ? ability_detail::target_along(w, caster, s.pos, dir, ta, ta) : null_entity;
            s.life -= dt;
            const bool area = d->targeting == AbilityTargeting::AreaAtAim;
            if (hit != null_entity || wall || (s.life <= 0.0f && area)) {
                AbilityImpact im;
                im.id = d->id;
                im.caster = caster;
                im.on_actor = hit != null_entity;
                im.point = hit != null_entity ? s.pos + dir * ta : wall ? s.pos + dir * tw : s.pos + step;
                im.normal = hit != null_entity ? -dir : wall ? n : glm::vec3(0.0f, 1.0f, 0.0f);
                if (flights) flights->push_back({d->id, s.pos, im.point});
                im.targets = ability_detail::reach_targets(w, caster, *d, im.point, hit, bus);
                queue_ability_object(w, caster, *d, im.point, dir);
                ability_detail::report_impact(bus, *d, caster, hit, s.pos, im.point);
                if (impacts) impacts->push_back(im);
                continue;
            }
            if (flights) flights->push_back({d->id, s.pos, s.pos + step});
            s.pos += step;
            if (s.life > 0.0f) keep.push_back(s);
        }
        if (w.valid(caster) && w.has<AbilityShots>(caster)) {
            auto& now = w.get<AbilityShots>(caster).shots;   // launched while this ran
            keep.insert(keep.end(), now.begin(), now.end());
            now = std::move(keep);
        }
    }
}

/// The zones abilities left (`zone`): each goes off again every period until its
/// time is up -- on the caster's enemies (damage, effects, statuses), or with
/// `zone_hits allies` on its side (effects and statuses: a rift that heals).
inline void tick_ability_zones(World& w, float dt, GameplayEventBus* bus) {
    std::vector<Entity> casters;
    w.each<AbilityZones>([&](Entity e, AbilityZones& z) { if (!z.zones.empty()) casters.push_back(e); });
    for (Entity caster : casters) {
        if (!w.valid(caster) || !w.has<AbilityZones>(caster)) continue;
        std::vector<AbilityZone> zones = std::move(w.get<AbilityZones>(caster).zones);
        std::vector<AbilityZone> keep;
        for (AbilityZone& z : zones) {
            const AbilityDef* d = find_ability_def(z.id);
            if (!d) continue;
            z.timer += dt;
            z.remaining -= dt;
            const float period = std::max(0.1f, d->zone_period);
            while (z.timer >= period) {
                z.timer -= period;
                std::vector<Entity> in;
                w.each<Transform>([&](Entity e, Transform& t) {
                    if (!w.has<CombatActor>(e) && !w.has<AttributeSet>(e)) return;
                    if (w.has<DamageReceiver>(e)) return;   // its owner counts once
                    const bool ally = ability_detail::ally_of(w, caster, e);
                    if (d->zone_hits == AbilityDef::ZoneHits::Enemies && ally) return;
                    if (d->zone_hits == AbilityDef::ZoneHits::Allies && !ally) return;
                    if (ability_detail::in_area(w, e, t, z.pos, d->radius)) in.push_back(e);
                });
                const float dmg = ability_hit_damage(w.try_get<AttributeSet>(caster), *d);
                for (Entity e : in) {
                    if (!w.valid(e)) continue;
                    if (ability_detail::ally_of(w, caster, e)) {
                        for (const auto& fx : d->target_effects) apply_effect(w, e, to_gameplay_effect(fx, d->id));
                        for (const auto& st : d->inflict) apply_status(w, e, st.id, st.stacks, caster, bus);
                    } else {
                        ability_detail::affect(w, caster, *d, e, dmg * ability_detail::falloff_at(w, *d, e, z.pos), bus);
                    }
                }
                if (d->force != 0.0f) explosions(w).list.push_back({z.pos, d->radius, d->force, 0.0f, {}, caster});   // (each pulse throws / pulls)
            }
            if (z.remaining > 0.0f) keep.push_back(z);
        }
        if (w.valid(caster) && w.has<AbilityZones>(caster)) {
            auto& now = w.get<AbilityZones>(caster).zones;   // left while this ran
            keep.insert(keep.end(), now.begin(), now.end());
            now = std::move(keep);
        }
    }
}

/// Can the slot be started now (a charge left or cooled down, tags, cost, nothing else casting)?
inline bool ability_slot_ready(World& w, Entity caster, const AbilityBar& bar, int slot) {
    if (slot < 0 || slot >= static_cast<int>(bar.slots.size()) || bar.casting >= 0) return false;
    const AbilityDef* d = find_ability_def(bar.slots[slot]);
    if (!d) return false;
    if (ability_charges_left(bar, slot) < 1) return false;
    return ability_detail::tags_allow(w, caster, *d) && ability_detail::affordable(w, caster, *d);
}

/// One frame of the bar. Returns how many times an ability went off.
inline int step_ability_bar(World& w, Entity caster, AbilityBar& bar, const AbilityCastInput& in,
                            const WorldRayFn* world, GameplayEventBus* bus, float dt,
                            std::vector<AbilityFired>* fired = nullptr) {
    using namespace ability_detail;
    bar.cooldown.resize(bar.slots.size(), 0.0f);
    bar.spent.resize(bar.slots.size(), 0);
    const auto* attrs = w.try_get<AttributeSet>(caster);
    const float share = cooldown_share(attrs);
    auto advance = [&](float& remaining, int& spent, const std::string& id) {
        if (remaining <= 0.0f && spent == 0) return;
        const AbilityDef* d = find_ability_def(id);
        cool_down(remaining, spent, ability_charges(d), d ? d->cooldown * share : 0.0f, dt * recharge_rate(attrs, d));
    };
    for (size_t i = 0; i < bar.cooldown.size(); ++i) advance(bar.cooldown[i], bar.spent[i], bar.slots[i]);
    int count = 0;
    // Abilities resting off the bar cool down too.
    for (auto& rc : bar.resting_cooldown) advance(rc.cooldown, rc.spent, rc.id);
    bar.resting_cooldown.erase(std::remove_if(bar.resting_cooldown.begin(), bar.resting_cooldown.end(),
                                              [](const auto& rc) { return rc.cooldown <= 0.0f && rc.spent == 0; }),
                               bar.resting_cooldown.end());
    // A use: its cooldown starts. With charges it takes one, and a cooldown that runs already runs on.
    auto start_cooldown = [&](int slot, const AbilityDef& d) {
        if (slot >= static_cast<int>(bar.cooldown.size())) return;
        const float whole = d.cooldown * share;
        if (ability_charges(&d) > 1 && whole > 0.0f && ++bar.spent[slot] > 1 && bar.cooldown[slot] > 0.0f) return;
        bar.cooldown[slot] = whole;
    };
    auto end_cast = [&] { bar.casting = -1; bar.cast_timer = 0.0f; bar.channelling = false; bar.channel_timer = 0.0f; bar.tick_timer = 0.0f; };
    auto go = [&](int slot, const AbilityDef& d) {
        AbilityFired f = fire(w, caster, d, slot, in, world, bus);
        ++count;
        if (fired) fired->push_back(f);
    };

    if (bar.repeat_left > 0) {
        bar.repeat_time -= dt;
        if (bar.repeat_time <= 0 || (attrs && attrs->find("Health") && attrs->get("Health") <= 0) ||
            std::find(bar.slots.begin(), bar.slots.end(), bar.repeat_id) == bar.slots.end()) bar.repeat_left = 0;
        if (bar.repeat_left && bar.casting < 0 && in.pressed >= 0 && in.pressed < int(bar.slots.size()) &&
            bar.slots[in.pressed] == bar.repeat_id) {
            const auto* repeat = find_ability_def(bar.repeat_id);
            if (repeat && tags_allow(w,caster,*repeat)) { --bar.repeat_left; go(in.pressed,*repeat); }
            return count;
        }
    }
    // Start.
    if (in.pressed >= 0 && ability_slot_ready(w, caster, bar, in.pressed)) {
        const AbilityDef& d = *find_ability_def(bar.slots[in.pressed]);
        bar.casting = in.pressed;
        bar.cast_timer = 0.0f;
        publish(bus, "ability.cast", caster, null_entity, d.cast_time, d.id);
    }
    if (bar.casting < 0) return count;
    const AbilityDef* dp = bar.casting < static_cast<int>(bar.slots.size()) ? find_ability_def(bar.slots[bar.casting]) : nullptr;
    if (!dp) { end_cast(); return count; }
    const AbilityDef& d = *dp;
    const int slot = bar.casting;

    // Stuns and changing requirements interrupt channels as well as wind-ups.
    if (!tags_allow(w, caster, d)) {
        if (bar.channelling) start_cooldown(slot, d);
        publish(bus, "ability.interrupted", caster, null_entity, bar.cast_timer, d.id);
        end_cast();
        return count;
    }

    if (!bar.channelling) {
        // Wind-up. Moving breaks a cast that needs standing still.
        if (!d.cast_while_moving && in.moving) {
            publish(bus, "ability.interrupted", caster, null_entity, bar.cast_timer, d.id);
            end_cast();
            return count;
        }
        bar.cast_timer += dt;
        if (bar.cast_timer + 1e-6f < d.cast_time) return count;
        if (!tags_allow(w, caster, d) || !affordable(w, caster, d)) {
            publish(bus, "ability.interrupted", caster, null_entity, bar.cast_timer, d.id);
            end_cast();
            return count;
        }
        pay(w, caster, d);
        if (d.recasts > 0) { bar.repeat_id=d.id; bar.repeat_left=d.recasts; bar.repeat_time=d.recast_window; }
        if (d.channel_time <= 0.0f) {
            go(slot, d);
            start_cooldown(slot, d);
            publish(bus, "ability.end", caster, null_entity, 0.0f, d.id);
            end_cast();
            return count;
        }
        bar.channelling = true;
        bar.channel_timer = 0.0f;
        bar.tick_timer = 0.0f;
        go(slot, d);   // the first pulse as the channel begins
        return count;
    }
    // Releasing must stop before another pulse can be emitted this frame.
    if (!in.held) {
        start_cooldown(slot, d);
        publish(bus, "ability.end", caster, null_entity, bar.channel_timer, d.id);
        end_cast();
        return count;
    }
    // Channel: a pulse every period while the key is held.
    bar.channel_timer += dt;
    bar.tick_timer += dt;
    const float period = std::max(0.02f, d.channel_period);
    while (bar.tick_timer >= period && bar.channel_timer <= d.channel_time + 1e-6f) {
        bar.tick_timer -= period;
        go(slot, d);
    }
    if (!in.held || bar.channel_timer >= d.channel_time) {
        start_cooldown(slot, d);
        publish(bus, "ability.end", caster, null_entity, bar.channel_timer, d.id);
        end_cast();
    }
    return count;
}

// ---- data: `ability <id>` blocks ------------------------------------------------
//   ability fireball
//     name Fireball
//     cost Mana 20
//     cooldown 4
//     charges 3             # used up to 3 times in a row; the cooldown gives one back at a time
//     cast 0.6              # wind-up in seconds
//     still                 # moving breaks the cast
//     channel 3 0.5         # keep going while held: at most 3 s, a pulse every 0.5 s
//     target aimed          # self | aimed | area | area_at_aim
//     range 30
//     radius 3
//     damage 40 fire
//     self Health 10        # to the caster: attribute amount [seconds]
//     effect Speed -2 3     # to each one reached: attribute amount [seconds]
//     require state.alive
//     block state.stunned
//     vfx fireball_burst    # its effects: fireball_burst_cast, _trail, _hit ... (vfx/effects.h)
//     speed 40              # aimed / area_at_aim: it flies (m/s) and takes effect where it lands
//     arc 9.8               # a flying one falls (thrown things)
//     inflict burning 2     # a status on each one reached (gameplay_status.h), stacks
//     self_status hasted    # one on the caster
//     target cone           # those in front within `radius`, `angle` wide:
//     angle 100
//     zone 6 1              # its area stays 6 s, going off every 1 s
//     zone_hits allies      # ...on the caster's side instead (enemies | allies | all)
//     labels fire thrown    # free words the game's rules can look for (perks)
//     falloff 0.3           # an area's damage at its edge: 30% of the centre's
//     force 12              # throws things (props, the dead, the player) at 12 m/s at
//                           # its centre, knocks people near it down; below 0 pulls in
//     shake 0.6             # shakes the camera of those near it (0..1)
//   end
inline const def::Fields& ability_effect_fields() {
    using E = AbilityEffect;
    static const def::Fields f = def::describe<E>("", std::vector<def::Field>{
        def::field<&E::attribute>("", "attribute").names("attribute").required(),
        def::field<&E::amount>("", "amount").drag(0.5f).written(),
        def::field<&E::duration>("", "for").unit("s").range(0, 3600).drag(0.05f).zero("at once"),
    });
    return f;
}
inline const def::Fields& status_put_fields() {
    using P = AbilityDef::StatusPut;
    static const def::Fields f = def::describe<P>("", std::vector<def::Field>{
        def::field<&P::id>("", "status").names("status").required(),
        def::field<&P::stacks>("", "stacks").range(1, 100).left_out(1),
    });
    return f;
}

inline const def::Fields& ability_fields() {
    using D = AbilityDef;
    using T = AbilityTargeting;
    using def::field;
    static const auto of = [](const void* p) -> const D& { return *static_cast<const D*>(p); };
    static const auto aimed   = [](const void* p) { return of(p).targeting == T::Aimed || of(p).targeting == T::AreaAtAim; };
    static const auto area    = [](const void* p) { return of(p).targeting == T::AreaAroundSelf || of(p).targeting == T::AreaAtAim; };
    static const auto zone    = [](const void* p) { return of(p).zone_time > 0.0f; };
    static const auto moves   = [](const void* p) { return of(p).move != D::Move::None; };
    static const auto places  = [](const void* p) { return !of(p).spawn_prefab.empty(); };
    static const auto breaks  = [](const void* p) { return places(p) && of(p).spawn_health > 0.0f; };
    static const def::Fields f = def::describe<D>("ability", {
        def::under(nullptr, {field<&D::name>("name", "name").text()}),
        def::under("Cost and timing", {
            field<&D::cost_attribute>("cost", "cost attribute").names("attribute", "(free)"),
            field<&D::cost>("cost", "cost").range(0, 100000).drag(0.2f).must_be().show_if([](const void* p) { return !static_cast<const D*>(p)->cost_attribute.empty(); }),
            field<&D::cooldown>("cooldown", "cooldown").unit("s").range(0, 3600).drag(0.05f),
            field<&D::charges>("charges", "charges").range(1, 99).at_least(1).may_be()
                .hint("Above 1: it can be used this many times in a row, and the cooldown gives back one use after another."),
            field<&D::cast_time>("cast", "cast time").unit("s").range(0, 60).drag(0.01f),
            field<&D::cast_while_moving>("still", "can move while casting").off().hint("Off: moving breaks the cast."),
            field<&D::channel_time>("channel", "channel for").unit("s").range(0, 600).drag(0.05f).zero("no channel")
                .hint("Above 0: keeps going off while the key is held, this long at most."),
            field<&D::channel_period>("channel", "channel pulse every").unit("s").range(0.02f, 60).drag(0.01f)
                .show_if([](const void* p) { return of(p).channel_time > 0.0f; }),
        }),
        def::under("Whom it reaches", {
            field<&D::targeting>("target", "reaches").one_of({{"self", "the caster"}, {"aimed", "the one aimed at"}, {"area", "everyone around the caster"},
                                                              {"area_at_aim", "everyone around the aimed point"}, {"cone", "those in front (a cone)"}}).written(),
            field<&D::range>("range", "range").unit("m").range(0.1f, 10000).drag(0.2f).show_if(aimed),
            field<&D::radius>("radius", "radius").unit("m").range(0.1f, 1000).drag(0.05f)
                .hint("Of its area; of a cone, how far it reaches.").show_if([](const void* p) { return of(p).targeting == T::Cone || area(p) || zone(p); }),
        }),
        def::under("What it does", {
            field<&D::damage>("damage", "damage").range(0, 100000).drag(0.2f),
            field<&D::damage_type>("damage", "damage type").names("damage type"),
        }),
        def::under("Effects on the caster", {def::list<&D::self_effects>("self", "effect", &ability_effect_fields)}),
        def::under("Effects on each one reached", {def::list<&D::target_effects>("effect", "effect", &ability_effect_fields)}),
        def::under("Tags", {
            field<&D::require_tags>("require", "needs tag").names("tag"),
            field<&D::block_tags>("block", "blocked by tag").names("tag"),
        }),
        def::under(nullptr, {
            field<&D::vfx>("vfx", "vfx").names("effects of", "(by its damage type)")
                .hint("The effects named <vfx>_windup, _cast, _trail, _beam, _hit, _area, _self, _zone;\na stage without one shows the built-in effect for its damage type."),
        }),
        def::under("Whom it reaches", {
            field<&D::speed>("speed", "speed").unit("m/s").range(0, 1000).drag(0.5f).zero("at once").show_if(aimed)
                .hint("Above 0: it flies at this speed and takes effect where it lands (a fireball, a spit, a grenade)."),
            field<&D::arc>("arc", "arc").unit("m/s2").range(0, 100).drag(0.1f).zero("straight")
                .hint("It falls by this on the way: 9.8 for something thrown.").show_if([](const void* p) { return aimed(p) && of(p).speed > 0.0f; }),
            field<&D::spread>("spread", "spread").unit("deg").range(0, 45).drag(0.05f).zero("dead on").show_if(aimed),
        }),
        def::under("What it does", {
            field<&D::knockdown>("knockdown", "knocks down within").unit("m").range(0, 1000).drag(0.05f).zero("nobody"),
            field<&D::falloff>("falloff", "damage at its edge").range(0, 1).drag(0.01f).show_if(area)
                .hint("The share of its damage that reaches the edge of its area (all of it at the centre)."),
            field<&D::force>("force", "force").unit("m/s").range(-100, 100).drag(0.1f).zero("none")
                .hint("An explosion: throws what has a body (props, the dead, the player) at this speed at its centre and\nknocks people near it down. Below 0 pulls in (a vortex)."),
            field<&D::shake>("shake", "camera shake").range(0, 1).drag(0.01f).zero("none").hint("Shakes the camera of those near it."),
        }),
        def::under("Moves the caster", {
            field<&D::move>("move", "move").one_of({{"none", "no"}, {"blink", "blink (there at once)"}, {"dash", "dash"}, {"leap", "leap"}}),
            field<&D::move_a>("move", "distance").must_be().unit("m").range(0, 200).drag(0.1f).show_if(moves).hint("A leap: up, in m/s."),
            field<&D::move_b>("move", "forward").unit("m/s").range(0, 100).drag(0.1f).left_out(0)
                .show_if([](const void* p) { return of(p).move == D::Move::Leap; }),
        }),
        def::under("Statuses on each one reached", {def::list<&D::inflict>("inflict", "status", &status_put_fields)}),
        def::under("Statuses on the caster", {def::list<&D::self_statuses>("self_status", "status", &status_put_fields)}),
        def::under("Whom it reaches", {
            field<&D::angle>("angle", "angle").unit("deg").range(5, 360).drag(0.5f).show_if([](const void* p) { return of(p).targeting == T::Cone; }),
        }),
        def::under("Stays a while (a zone)", {
            field<&D::zone_time>("zone", "stays").unit("s").range(0, 600).drag(0.05f).zero("no")
                .hint("Above 0: its area stays this long and goes off again every pulse (damage, effects, statuses)."),
            field<&D::zone_period>("zone", "pulse every").unit("s").range(0.1f, 60).drag(0.01f).show_if(zone),
            field<&D::zone_hits>("zone_hits", "works on").one_of({{"enemies", "enemies"}, {"allies", "the caster's side"}, {"all", "everyone"}}).show_if(zone),
        }),
        def::under("What it does", {
            field<&D::signal_only>("signal_only", "only sends its events").hint("A script of the game does the rest."),
        }),
        def::under("Physical object", {
            field<&D::spawn_prefab>("spawn_prefab", "prefab").text().names("prefab").hint("Placed where it goes off: assets/prefabs/wall.prefab"),
            field<&D::spawn_lifetime>("spawn_lifetime", "lifetime").unit("s").range(0, 86400).drag(0.1f).zero("until destroyed").show_if(places),
            field<&D::spawn_limit>("spawn_limit", "active per caster").range(0, 2048).zero("unlimited").show_if(places),
            field<&D::spawn_health>("spawn_health", "health").range(0, 1000000).drag(1).zero("indestructible").show_if(places),
            field<&D::spawn_hurt_radius>("spawn_hurtbox", "hurtbox radius").unit("m").range(0.01f, 100).drag(0.01f).show_if(breaks),
            field<&D::spawn_hurt_height>("spawn_hurtbox", "hurtbox centre height").must_be().unit("m").drag(0.01f).show_if(breaks),
            field<&D::spawn_forward>("spawn_offset", "forward").unit("m").drag(0.05f).show_if(places),
            field<&D::spawn_up>("spawn_offset", "up").must_be().unit("m").drag(0.05f).show_if(places),
        }),
        def::under("Cost and timing", {
            field<&D::recasts>("recasts", "recasts").range(0, 100).zero("none").hint("It can be used this many times again ..."),
            field<&D::recast_window>("recasts", "recast within").must_be().unit("s").range(0, 600).drag(0.05f).hint("... within this time.")
                .show_if([](const void* p) { return of(p).recasts > 0; }),
        }),
        def::under("What it does", {
            field<&D::report_impact>("report_impact", "reports where it hits").hint("Sends the event ability.impact."),
        }),
        def::under("Raised by attributes", {
            field<&D::recharge_stat>("recharge_stat", "recharge").names("attribute").hint("% faster cooldown for each point of this attribute."),
            field<&D::damage_stat>("damage_stat", "damage").names("attribute").hint("% more damage for each point of this attribute."),
        }),
        def::under("Labels", {
            field<&D::labels>("labels", "label").called_too("label").in_one_line().names("label")
                .hint("Free words the game's own rules look for: a perk's `when hit label <word>`, `recharge <word>`."),
        }),
        def::under(nullptr, {
            field<&D::about>("about", "about").text().hint("What it does, in a sentence. Shown with it: a HUD slot's or an abilities screen's {grid.info}."),
        }),
    });
    return f;
}
inline std::vector<AbilityDef> parse_abilities_text(const std::string& text) { return def::read_blocks<AbilityDef>(ability_fields(), text); }

// ---- explosions -----------------------------------------------------------------
/// A blast anywhere (a barrel, a mine, a charge a script sets off): `damage`
/// to everyone within `radius` -- all of it at the centre, `falloff` of it at
/// the edge -- as `by`'s (its kill), of the type "explosive"; then thrown,
/// knocked down and shaken (Explosion), with `effect` shown there ("": the
/// built-in "explosion"). Returns how many it hurt.
inline int explode(World& w, const glm::vec3& at, float radius, float damage, float force, const std::string& effect,
                   Entity by = null_entity, GameplayEventBus* bus = nullptr, float falloff = 0.25f) {
    radius = std::max(0.1f, radius);
    std::vector<Entity> hits;
    w.each<Transform>([&](Entity e, Transform& t) {
        if (!w.has<CombatActor>(e) && !w.has<AttributeSet>(e)) return;
        if (ability_detail::in_area(w, e, t, at, radius)) hits.push_back(e);
    });
    unique_damage_owners(w, hits);
    int hurt = 0;
    for (Entity e : hits) {
        if (damage <= 0.0f || !w.valid(e)) continue;
        const Transform* t = w.try_get<Transform>(e);
        const float k = t ? std::clamp(glm::length(t->position - at) / radius, 0.0f, 1.0f) : 0.0f;
        DamageInfo di{damage * (1.0f - (1.0f - std::clamp(falloff, 0.0f, 1.0f)) * k), "explosive", "Health", by};
        di.source = "explosion";
        if (apply_damage(w, e, di) > 0.0f) ++hurt;
    }
    explosions(w).list.push_back({at, radius, force, std::clamp(0.25f + radius / 16.0f, 0.3f, 1.0f),
                                  effect.empty() ? std::string("explosion") : effect, by});
    ability_detail::publish(bus, "explosion", by, null_entity, damage, effect);
    return hurt;
}

// ---- skills that grant abilities -------------------------------------------------
/// Put an ability on `e`'s bar: in the first empty slot, else a new one (up to
/// 8). False when it is already there or the bar is full.
/// The bar's slot count: max_slots, else 8.
inline int ability_slot_count(const AbilityBar& bar) { return bar.max_slots > 0 ? std::min(bar.max_slots, 8) : 8; }
/// Every ability `bar` has, on it or not (known, and the slots of a bar from
/// before there was a known list).
inline std::vector<std::string> known_abilities(const AbilityBar& bar) {
    std::vector<std::string> out = bar.known;
    for (const auto& s : bar.slots)
        if (!s.empty() && std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    return out;
}
/// Give an ability: known from now on, and on the bar when it has room.
inline bool give_ability(World& w, Entity e, const std::string& id) {
    if (!w.has<AbilityBar>(e)) w.add<AbilityBar>(e, AbilityBar{});
    AbilityBar& bar = w.get<AbilityBar>(e);
    if (std::find(bar.known.begin(), bar.known.end(), id) == bar.known.end()) bar.known.push_back(id);
    for (const auto& s : bar.slots) if (s == id) return false;
    for (auto& s : bar.slots) if (s.empty()) { s = id; return true; }
    if (static_cast<int>(bar.slots.size()) >= ability_slot_count(bar)) return true;   // known, to equip
    bar.slots.push_back(id);
    return true;
}
/// Put a known ability in a slot (0-based). Already in another slot: the two
/// change places. What it pushes out rests, its cooldown running on. False
/// when it is not known or the slot is past the bar's slots.
inline bool equip_ability(World& w, Entity e, const std::string& id, int slot) {
    if (!w.has<AbilityBar>(e)) return false;
    AbilityBar& bar = w.get<AbilityBar>(e);
    const std::vector<std::string> known = known_abilities(bar);
    if (slot < 0 || slot >= ability_slot_count(bar) || std::find(known.begin(), known.end(), id) == known.end()) return false;
    if (bar.casting >= 0) return false;   // not while casting
    if (static_cast<int>(bar.slots.size()) <= slot) bar.slots.resize(static_cast<size_t>(slot) + 1);
    bar.cooldown.resize(bar.slots.size(), 0.0f);
    bar.spent.resize(bar.slots.size(), 0);
    if (std::find(bar.known.begin(), bar.known.end(), id) == bar.known.end()) bar.known.push_back(id);
    for (size_t i = 0; i < bar.slots.size(); ++i)
        if (bar.slots[i] == id && static_cast<int>(i) != slot) {
            std::swap(bar.slots[i], bar.slots[static_cast<size_t>(slot)]);
            std::swap(bar.cooldown[i], bar.cooldown[static_cast<size_t>(slot)]);
            std::swap(bar.spent[i], bar.spent[static_cast<size_t>(slot)]);
            return true;
        }
    if (bar.slots[static_cast<size_t>(slot)] == id) return true;
    // The one taken off rests with its cooldown and charges; the one put on brings its own.
    const std::string out = bar.slots[static_cast<size_t>(slot)];
    if (!out.empty() && bar.cooldown[static_cast<size_t>(slot)] > 0.0f)
        bar.resting_cooldown.push_back({out, bar.cooldown[static_cast<size_t>(slot)], bar.spent[static_cast<size_t>(slot)]});
    float cd = 0.0f;
    int   spent = 0;
    for (auto it = bar.resting_cooldown.begin(); it != bar.resting_cooldown.end(); ++it)
        if (it->id == id) { cd = it->cooldown; spent = it->spent; bar.resting_cooldown.erase(it); break; }
    bar.slots[static_cast<size_t>(slot)] = id;
    bar.cooldown[static_cast<size_t>(slot)] = cd;
    bar.spent[static_cast<size_t>(slot)] = spent;
    return true;
}
/// Empty a slot (0-based): what was in it stays known, resting with its cooldown.
/// False when the slot is past the bar's slots or a cast is under way.
inline bool clear_ability_slot(World& w, Entity e, int slot) {
    if (!w.has<AbilityBar>(e)) return false;
    AbilityBar& bar = w.get<AbilityBar>(e);
    if (slot < 0 || slot >= ability_slot_count(bar) || bar.casting >= 0) return false;
    if (static_cast<int>(bar.slots.size()) <= slot) return true;   // empty already
    bar.cooldown.resize(bar.slots.size(), 0.0f);
    bar.spent.resize(bar.slots.size(), 0);
    const size_t i = static_cast<size_t>(slot);
    const std::string out = bar.slots[i];
    if (out.empty()) return true;
    if (std::find(bar.known.begin(), bar.known.end(), out) == bar.known.end()) bar.known.push_back(out);
    if (bar.cooldown[i] > 0.0f) bar.resting_cooldown.push_back({out, bar.cooldown[i], bar.spent[i]});
    bar.slots[i].clear();
    bar.cooldown[i] = 0.0f;
    bar.spent[i] = 0;
    return true;
}
/// Learn a skill (unlock_skill: points, prerequisites, grants, tags) and put
/// the abilities it gives on the bar.
inline bool learn_skill(World& w, Entity e, const std::string& node_id, GameplayEventBus* bus = nullptr) {
    if (!unlock_skill(w, e, node_id, bus)) return false;
    if (const SkillTree* t = w.try_get<SkillTree>(e))
        if (const SkillNode* n = find_node(*t, node_id))
            for (const auto& a : n->abilities) give_ability(w, e, a);
    return true;
}
/// Give `e` the tree with this id from the data files (and what learning
/// needs: unlocked skills, a progression). False when no such tree exists.
inline bool set_skill_tree(World& w, Entity e, const std::string& tree) {
    SkillTree t = skill_tree_named(tree);
    if (t.nodes.empty()) return false;
    if (w.has<SkillTree>(e)) w.get<SkillTree>(e) = t; else w.add<SkillTree>(e, t);
    if (!w.has<UnlockedSkills>(e)) w.add<UnlockedSkills>(e, UnlockedSkills{});
    if (!w.has<Progression>(e)) w.add<Progression>(e, Progression{});
    return true;
}

// ---- the Ability Bar component ----------------------------------------------------
// Cooldowns are not kept: what is loaded is ready. Charges that are missing are, with the
// time until the next one, or loading a game would refill them. Without any missing the
// bytes are those of version 2, and a build that knows only that one reads the rest.
inline void serialize_ability_bar(const void* obj, std::vector<uint8_t>& out) {
    const auto& b = *static_cast<const AbilityBar*>(obj);
    std::vector<AbilityBar::Resting> missing;
    for (size_t i = 0; i < b.slots.size() && i < b.spent.size() && i < b.cooldown.size(); ++i)
        if (b.spent[i] > 0 && !b.slots[i].empty()) missing.push_back({b.slots[i], b.cooldown[i], b.spent[i]});
    for (const auto& r : b.resting_cooldown) if (r.spent > 0) missing.push_back(r);
    detail::put_i32(out, missing.empty() ? 2 : 3);
    detail::put_str_vec(out, b.slots);
    detail::put_i32(out, b.max_slots);
    detail::put_str_vec(out, b.known);
    if (missing.empty()) return;
    detail::put_i32(out, static_cast<int32_t>(missing.size()));
    for (const auto& m : missing) { detail::put_str(out, m.id); detail::put_i32(out, m.spent); detail::put_f32(out, m.cooldown); }
}
inline void deserialize_ability_bar(void* obj, const uint8_t* data, size_t n) {
    auto& b = *static_cast<AbilityBar*>(obj);
    b = AbilityBar{};
    const uint8_t* p = data; const uint8_t* e = data + n;
    int32_t ver = 0;
    if (!detail::get_i32(p, e, ver) || ver < 1) return;
    detail::get_str_vec(p, e, b.slots);
    if (ver < 2) return;
    int32_t ms = 0;
    if (detail::get_i32(p, e, ms)) b.max_slots = ms;
    detail::get_str_vec(p, e, b.known);
    int32_t missing = 0;
    if (ver < 3 || !detail::get_i32(p, e, missing)) return;
    b.cooldown.assign(b.slots.size(), 0.0f);
    b.spent.assign(b.slots.size(), 0);
    for (int32_t k = 0; k < missing; ++k) {
        AbilityBar::Resting m;
        int32_t spent = 0;
        if (!detail::get_str(p, e, m.id) || !detail::get_i32(p, e, spent) || !detail::get_f32(p, e, m.cooldown)) return;
        if (spent < 1 || !std::isfinite(m.cooldown)) continue;
        m.spent = std::min<int32_t>(spent, 99);
        m.cooldown = std::max(0.0f, m.cooldown);
        const auto at = std::find(b.slots.begin(), b.slots.end(), m.id);
        if (at == b.slots.end()) { b.resting_cooldown.push_back(m); continue; }
        b.cooldown[static_cast<size_t>(at - b.slots.begin())] = m.cooldown;
        b.spent[static_cast<size_t>(at - b.slots.begin())] = m.spent;
    }
}
inline void register_ability_cast_components() {
    register_authorable(make_authorable_custom<AbilityBar>("Ability Bar", &serialize_ability_bar, &deserialize_ability_bar));
}

}  // namespace schizo::ecs
