#pragma once
#include <optional>

// ============================================================================
// G12 · Shooter / gunplay — weapons, ammo, hitscan + projectiles, spread.
// ============================================================================
//
// A WeaponDef is authored data (fire rate, damage + type, magazine, spread,
// range, hitscan-vs-projectile, reload). WeaponState is the per-shooter runtime
// (equipped weapon, ammo, cooldown, reload). fire_weapon() resolves hitscan shots
// against G2 hurtboxes (ray-vs-sphere) and routes damage through G0, or spawns a
// Projectile that travels and hits. Composes with combat/damage/effects — no
// bespoke shooter code beyond the firing/ammo model.

#include "world.h"
#include "components.h"           // Transform
#include "gameplay_events.h"
#include "gameplay_attributes.h"   // bonus stats (Damage, ReloadSpeed)
#include "gameplay_damage.h"
#include "gameplay_combat.h"      // CombatActor / combat_hurtbox / HitSphere
#include "gameplay_hit_parts.h"   // which part of somebody a shot meets
#include "gameplay_items.h"       // Rng
#include "gameplay_inventory.h"   // ammunition carried as an item
#include "authorable_components.h"
#include "component_serialize.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace schizo::ecs {

enum class FireMode : uint32_t { Semi = 0, Auto = 1, Burst = 2 };

struct WeaponRating {
    std::string label, field;
    int points = 0;
    float at_zero = 0, at_max = 0;
    bool operator==(const WeaponRating&) const = default;
};
struct WeaponDef {
    std::string id, name;
    std::string icon;                  // an image for UI cells (project path)
    FireMode    fire_mode = FireMode::Semi;
    float       damage = 20.0f;
    std::string damage_type = "kinetic";
    float       rpm = 600.0f;             // rounds/min -> cooldown = 60/rpm
    int         mag_size = 30;
    float       draw_time = 0.4f;         // seconds from switching to it until it fires
    int         pellets = 1;              // >1 = shotgun
    float       spread_deg = 1.0f;
    float       range = 100.0f;
    float       projectile_speed = 0.0f;  // 0 = hitscan
    float       reload_time = 2.0f;
    // Feel (C3). Every default is "none", so a weapon written before these
    // existed fires exactly as it did.
    int         burst = 3;                // shots per trigger pull in Burst mode
    float       recoil_pitch = 0.0f;      // degrees the view kicks up per shot
    float       recoil_yaw = 0.0f;        // degrees of random sideways kick per shot (+/-)
    float       spread_bloom = 0.0f;      // degrees added to the spread per shot ...
    float       spread_max = 10.0f;       // ... up to this much in all
    float       bloom_recovery = 6.0f;    // degrees per second the bloom settles back
    float       ads_fov_scale = 1.0f;     // the view's field of view while aiming (0.6 = zoomed in)
    float       ads_spread = 1.0f;        // spread while aiming, as a share of hip-fire spread
    float       ads_time = 0.15f;         // seconds to raise the sights
    bool        muzzle_flash = false;
    int         tracer_every = 0;         // a visible tracer every Nth round (0: none)
    glm::vec3   tracer_color = glm::vec3(1.0f, 0.75f, 0.35f);
    float       impact_size = 0.0f;       // mark left where a shot hits the world (0: none)
    std::string ammo_item;                // reserve is this inventory item, when set
    // Seen in first person: a rigged gun model (its clips: idle, fire, reload,
    // draw -- found by name) held at `view_offset` from the eye (right, up,
    // forward, metres), its muzzle where shots and the flash come from.
    std::string model;
    glm::vec3   view_offset = glm::vec3(0.16f, -0.17f, 0.34f);
    glm::vec3   view_angles = glm::vec3(0.0f);   // degrees: turned in (yaw), tipped (pitch), rolled
    // How it is held: "rifle" (two hands, the default), "pistol", "melee" --
    // a character's clips for it are <state>_<hold> (aim_pistol=...) when it
    // has them, and the first-person arms hold it so.
    std::string hold;
    // How a character's hand holds it: the gun's root relative to `grip_bone`
    // (default weapon_socket), moved by grip_pos, turned by grip_rot (degrees)
    // -- the same numbers as a held gun's Held at parent bone. The first-person
    // arms put the right hand there.
    std::string grip_bone;
    glm::vec3   grip_pos = glm::vec3(0.0f);
    glm::vec3   grip_rot = glm::vec3(0.0f);
    // A melee weapon (a sword): no rounds; a swing reaches everyone within
    // `melee_reach` metres in front, inside `melee_arc` degrees, not through
    // walls. `rpm` is swings a minute.
    bool        melee = false;
    float       melee_reach = 2.2f;
    float       melee_arc = 100.0f;
    // 0.9.1: a melee weapon's moves (a `moveset` block: gameplay_melee.h), its edge --
    // from the hilt to the tip, in the weapon model's own space -- and the view it asks
    // for while held ("first", "third", "" no preference).
    std::string moveset;
    glm::vec3   blade_hilt = glm::vec3(0.0f, 0.1f, 0.0f), blade_tip = glm::vec3(0.0f, 1.0f, 0.0f);
    std::string camera;
    std::vector<WeaponRating> ratings;
    bool operator==(const WeaponDef&) const = default;
};

// A project maps a card rating to one or more physical weapon properties.
inline void apply_weapon_ratings(WeaponDef& d) {
    for (auto& r : d.ratings) {
        r.points = std::clamp(r.points, 0, 100);
        const float v = r.at_zero + (r.at_max - r.at_zero) * (r.points / 100.0f);
        if (r.field == "damage") d.damage = v;
        else if (r.field == "reload") d.reload_time = v;
        else if (r.field == "draw") d.draw_time = v;
        else if (r.field == "aim_time") d.ads_time = v;
        else if (r.field == "range") d.range = v;
        else if (r.field == "reach") d.melee_reach = v;
        else if (r.field == "recoil") d.recoil_pitch = v;
        else if (r.field == "bloom") d.spread_bloom = v;
        else if (r.field == "zoom") d.ads_fov_scale = 1.0f / std::max(0.01f, v);
    }
}

inline std::vector<WeaponDef>& weapon_registry() { static std::vector<WeaponDef> r; return r; }
inline void register_weapon(const WeaponDef& d) {
    for (auto& e : weapon_registry()) if (e.id == d.id) { e = d; return; }
    weapon_registry().push_back(d);
}
inline const WeaponDef* find_weapon(const std::string& id) {
    for (const auto& e : weapon_registry()) if (e.id == id) return &e;
    return nullptr;
}

struct WeaponState {
    // Installed mods are restored from the carried instance on selection or load.

    std::string weapon_id;
    int   ammo_in_mag = 0;
    int   reserve = 0;
    float cooldown = 0.0f;    // runtime
    float reloading = 0.0f;   // runtime
    // runtime, C3
    float bloom = 0.0f;       // degrees of extra spread from firing
    float aim = 0.0f;         // 0 hip .. 1 sights up
    bool  aiming = false;     // the player holds aim
    int   burst_left = 0;     // rounds still to come in this burst
    int   rounds_fired = 0;   // for "a tracer every Nth round"
    float kick_pitch = 0.0f, kick_yaw = 0.0f;   // recoil not yet given to the view (degrees)
    int   reserve_synced = -1;                  // the reserve last read from the inventory (ammo_item)
    std::vector<std::string> sockets;
    float aimed_for=0; bool reload_started=false,empty_reload=false;

};

struct GearClock { double seconds=0; };
struct GearWindow { double until=0;Entity subject=null_entity;int count=0; };
struct GearMemory {
    std::map<std::string,GearWindow> windows;
    std::map<std::string,double> cooldowns;
};
// Events may modify the value being resolved synchronously. Project scripts
// receive deferred rewards through the same authoritative event bus as abilities.
inline float gear_signal(World& w,Entity who,const char* event,Entity target,GameplayEventBus* bus,
                         const std::string& flag="") {
    const auto& rules=gear_rules();
    auto list=rules.triggers.find(event);if(list==rules.triggers.end()||!w.valid(who))return 1;
    auto* hand=w.try_get<WeaponState>(who);
    auto item=hand?rules.items.find(hand->weapon_id):rules.items.end();
    auto* tags=w.try_get<GameplayTags>(who);
    float multiplier=1;
    for(const auto& r:list->second) {
        if(r.flag!="-" && r.flag!=flag)continue;
        bool active=tags && tags->has_exact("gear."+r.trait);
        if(!active && item!=rules.items.end())
            active=std::find(item->second.begin(),item->second.end(),r.trait)!=item->second.end();
        if(!active && hand)for(const auto& id:hand->sockets){
            auto mod=rules.mods.find(id);if(mod!=rules.mods.end() && mod->second.field==r.trait){active=true;break;}
        }
        if(!active)continue;
        if(!w.has<GearMemory>(who))w.add<GearMemory>(who,GearMemory{});
        auto& memory=w.get<GearMemory>(who);double now=w.registry().ctx().emplace<GearClock>().seconds;
        const std::string lock=r.trait+"/"+event;
        if(r.cooldown>0 && memory.cooldowns[lock]>now)continue;
        if(r.condition!="-"){
            auto split=r.condition.find('.');auto mode=r.condition.substr(0,split),key=r.condition.substr(split+1);
            auto it=memory.windows.find(key);
            if(it==memory.windows.end()||it->second.until<=now)continue;
            if((mode=="target"||mode=="spendtarget")&&it->second.subject!=target)continue;
            if(mode=="spend"||mode=="spendtarget")memory.windows.erase(it);
        }
        if(r.cooldown>0)memory.cooldowns[lock]=now+r.cooldown;
        if(r.action=="mark")memory.windows[r.key]={now+r.value,target,0};
        else if(r.action=="clear")memory.windows.erase(r.key);
        else if(r.action=="add")multiplier+=r.value;
        else if(r.action=="scale")multiplier*=r.value;
        // `stack <key> <max>` counts up to max (reset with `clear`); `per <key> <v>` scales by 1+v*count.
        else if(r.action=="stack"){auto& m=memory.windows[r.key];m.until=now+3600;m.count=std::min(m.count+1,int(r.value));}
        else if(r.action=="per"){auto it=memory.windows.find(r.key);if(it!=memory.windows.end()&&it->second.until>now)multiplier*=1+r.value*it->second.count;}
        else if(r.action=="chain") {
            auto& m=memory.windows["count."+r.key];
            if(m.subject!=target){m.count=0;m.subject=target;memory.windows.erase(r.key);}
            if(++m.count>=int(r.value)){memory.windows[r.key]={now+3600,target,0};m.count=0;}
        }else if(bus){
            auto* authority=w.registry().ctx().find<DamageAuthority>();
            if(!authority||authority->authoritative){
                GameplayEvent e;e.name="gear."+r.action;e.instigator=who;e.target=target;e.param=r.key;e.value=r.value;bus->publish(e);
            }
        }
    }
    return multiplier;
}
inline void socket_ratings(WeaponDef& d,const std::vector<std::string>& sockets){
    for(auto& id:sockets){auto it=gear_rules().mods.find(id);if(it==gear_rules().mods.end())continue;
        for(auto& [field,points]:socket_fields(it->second))
            for(auto& rating:d.ratings)if(rating.label==field)rating.points=std::clamp(rating.points+points,0,100);
    }
    apply_weapon_ratings(d);
}


// Timed changes follow a carried weapon when the actor draws something else.
struct TimedWeaponRatings {
    struct Entry {std::string weapon,label;int points;float remaining;};
    std::vector<Entry> entries;
};
inline void modify_held_rating(World& w,Entity e,const std::string& label,int points,float seconds) {
    auto* hand=w.try_get<WeaponState>(e);
    const auto* def=hand?find_weapon(hand->weapon_id):nullptr;
    if(!def)return;
    bool matched=false;
    for(const auto& rating:def->ratings)if(rating.label==label) {
        matched=true;
        if(rating.field=="draw" && def->draw_time>0) {
            float v=std::clamp(rating.points+points,0,100)/100.f;
            hand->cooldown*=(rating.at_zero+(rating.at_max-rating.at_zero)*v)/def->draw_time;
        }
    }
    if(!matched || seconds<=0)return;
    if(!w.has<TimedWeaponRatings>(e))w.add<TimedWeaponRatings>(e,TimedWeaponRatings{});
    auto& entries=w.get<TimedWeaponRatings>(e).entries;
    for(auto& entry:entries)if(entry.weapon==def->id && entry.label==label){
        entry.points=points;entry.remaining=seconds;return;
    }
    entries.push_back({def->id,label,points,seconds});
}

/// One round's path, for drawing it: where it started, where it stopped,
/// and what stopped it.
struct ReportShotPaths { bool enabled = false; };
struct ShotTrace {
    enum class Hit : uint8_t { None, World, Actor };
    glm::vec3 start{0.0f}, end{0.0f}, normal{0.0f, 1.0f, 0.0f};
    Hit       hit = Hit::None;
    Entity    target = null_entity;
    bool      tracer = false;
};

/// Level geometry for shots: true when the ray from `o` along unit `d` hits
/// something within `max_t`, with the distance and the surface normal there.
using WorldRayFn = std::function<bool(const glm::vec3& o, const glm::vec3& d, float max_t, float& t, glm::vec3& normal)>;

/// The spread a shot leaves with: base plus bloom, narrowed by aiming.
inline float current_spread(const WeaponDef& wd, const WeaponState& ws) {
    const float hip = std::min(wd.spread_deg + ws.bloom, std::max(wd.spread_deg, wd.spread_max));
    return hip * (1.0f + (wd.ads_spread - 1.0f) * ws.aim);
}

struct Projectile {
    glm::vec3 velocity{0.0f};
    float     damage = 0.0f;
    std::string damage_type;
    uint32_t  owner = 0xFFFFFFFFu;
    float     lifetime = 3.0f;
    float     radius = 0.1f;
};

// ---- helpers ----
inline bool ray_sphere(const glm::vec3& o, const glm::vec3& d, const glm::vec3& c, float r, float max_t, float& out_t) {
    const glm::vec3 oc = o - c;
    const float b = glm::dot(oc, d);
    const float cc = glm::dot(oc, oc) - r * r;
    const float disc = b * b - cc;
    if (disc < 0.0f) return false;
    const float sq = std::sqrt(disc);
    float t = -b - sq;
    if (t < 0.0f) t = -b + sq;              // origin inside the sphere
    if (t < 0.0f || t > max_t) return false;
    out_t = t;
    return true;
}
/// A seed's bits mixed (splitmix64): small, consecutive seeds -- a shot
/// counter, pellet 1, 2, 3 -- otherwise give an xorshift Rng first draws
/// that are all zero, and every pellet the same direction.
inline uint64_t mix_seed(uint64_t s) {
    s += 0x9E3779B97F4A7C15ULL;
    s = (s ^ (s >> 30)) * 0xBF58476D1CE4E5B9ULL;
    s = (s ^ (s >> 27)) * 0x94D049BB133111EBULL;
    return s ^ (s >> 31);
}

/// A direction within `deg` of `dir`: evenly over the cone's disc.
inline glm::vec3 apply_spread(const glm::vec3& dir, float deg, uint64_t seed) {
    if (deg <= 0.0f) return glm::normalize(dir);
    Rng rng(mix_seed(seed));
    const float r = std::sqrt(rng.unit()) * glm::radians(deg), a = rng.unit() * 6.2831853f;
    const float ax = r * std::cos(a);
    const float ay = r * std::sin(a);
    const glm::vec3 up = std::abs(dir.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
    const glm::vec3 right = glm::normalize(glm::cross(dir, up));
    const glm::vec3 realup = glm::cross(right, glm::normalize(dir));
    return glm::normalize(glm::normalize(dir) + right * std::tan(ax) + realup * std::tan(ay));
}

// Nearest CombatActor hurtbox hit by a ray (excluding the shooter), within max_t. One with Hit
// Parts is hit where they are; `part` gets which one (-1: it has none).
inline Entity hitscan_target(World& w, Entity shooter, const glm::vec3& origin, const glm::vec3& dir,
                             float max_t, float& out_t, Entity skip=null_entity, int* part=nullptr) {
    Entity best = null_entity; float best_t = max_t;
    w.each<CombatActor, Transform>([&](Entity e, CombatActor& ca, Transform& t) {
        if (e == shooter || (skip!=null_entity && damage_owner(w,e)==skip)) return;
        if (const auto* parts = w.try_get<HitParts>(e); parts && parts->ready()) {
            float tt = best_t;
            if (const int hit = ray_hit_parts(*parts, origin, dir, best_t, tt); hit >= 0) {
                best_t = tt; best = e;
                if (part) *part = hit;
            }
            return;
        }
        const HitSphere hb = combat_hurtbox(ca, t.position);
        float tt;
        if (ray_sphere(origin, dir, hb.center, hb.radius, best_t, tt) && tt < best_t) { best_t = tt; best = e; if (part) *part = -1; }
    });
    out_t = best_t;
    return best;
}

// Fire once. Hitscan resolves + applies damage immediately; projectile weapons
// spawn a Projectile per pellet. Returns false if on cooldown / reloading / empty.
// With `world`, hitscan rounds also stop at level geometry (a wall shields
// the one behind it); with `shots`, each round's path is reported for tracers
// and impact marks. Recoil goes into ws.kick_* for the view to take.
inline bool melee_swing(World& w, Entity shooter, const glm::vec3& origin, const glm::vec3& aim, WeaponState& ws,
                        const WeaponDef& wd, GameplayEventBus* bus, const WorldRayFn* world, std::vector<ShotTrace>* shots);

inline bool fire_weapon(World& w, Entity shooter, const glm::vec3& origin, const glm::vec3& aim,
                        WeaponState& ws, GameplayEventBus* bus = nullptr, uint64_t seed = 1,
                        const WorldRayFn* world = nullptr, std::vector<ShotTrace>* shots = nullptr) {
    if (const auto* tags = w.try_get<GameplayTags>(shooter); tags && (tags->has("status.stunned") || tags->has("state.stunned"))) return false;
    if (const auto* attrs = w.try_get<AttributeSet>(shooter))
        if (const auto* hp = attrs->find("Health"); hp && hp->current <= 0.0f) return false;
    const WeaponDef* wd = find_weapon(ws.weapon_id);
    std::optional<WeaponDef> adjusted;
    if(wd && !ws.sockets.empty()){adjusted=*wd;socket_ratings(*adjusted,ws.sockets);wd=&*adjusted;}
    if(wd && named_gear(wd->id)){int points=int(gear_signal(w,shooter,"stability",null_entity,bus)-1);if(points){if(!adjusted)adjusted=*wd;for(auto& r:adjusted->ratings)if(r.label=="Stability")r.points+=points;apply_weapon_ratings(*adjusted);wd=&*adjusted;}}
    if (wd) if(auto* buffs=w.try_get<TimedWeaponRatings>(shooter)) {
        for(const auto& entry:buffs->entries) if(entry.weapon==wd->id) {
            if(!adjusted)adjusted=*wd;
            for(auto& rating:adjusted->ratings)if(rating.label==entry.label)rating.points+=entry.points;
        }
        if(adjusted){apply_weapon_ratings(*adjusted);wd=&*adjusted;}
    }
    if (wd && wd->melee) return melee_swing(w, shooter, origin, aim, ws, *wd, bus, world, shots);
    const auto& tuning=gear_gun(ws.weapon_id);
    if(tuning.shell>0 && ws.reloading>0 && ws.ammo_in_mag>0 && ws.cooldown<=0){ws.reloading=0;ws.reload_started=false;}
    if (!wd || ws.reloading > 0.0f || ws.cooldown > 0.0f || ws.ammo_in_mag <= 0) return false;
    const int chambers=ws.aiming && ws.ammo_in_mag>=tuning.discharge?tuning.discharge:1;
    const bool piercing=tuning.penetration>0 && ws.aimed_for>=tuning.hold;
    ws.aimed_for=0;
    ws.ammo_in_mag-=chambers;
    std::vector<Entity> impacted;
    ws.cooldown = 60.0f / (wd->rpm > 1.0f ? wd->rpm : 1.0f);
    if(piercing)ws.cooldown+=tuning.cycle;
    ++ws.rounds_fired;
    if (bus) { GameplayEvent ev; ev.name = "weapon.fire"; ev.instigator = shooter; ev.param = ws.weapon_id; bus->publish(ev); }

    const float handling = 1.0f - std::clamp(bonus_stat(w.try_get<AttributeSet>(shooter), "WeaponHandling"), 0.0f, 60.0f) / 100.0f;
    const float spread = current_spread(*wd, ws) * handling * (chambers>1?tuning.spread:1) * gear_signal(w,shooter,"spread",null_entity,bus,ws.aim>=.99f?"aimed":"hip");
    const int pellets = std::max(1,wd->pellets)*chambers;
    for (int i = 0; i < pellets; ++i) {
        const glm::vec3 dir = apply_spread(aim, spread, seed + static_cast<uint64_t>(i));
        ShotTrace st;
        st.start = origin;
        // A tracer round shows every pellet (a shotgun's spread can be seen).
        st.tracer = wd->tracer_every > 0 && (ws.rounds_fired % wd->tracer_every) == 0;
        if (wd->projectile_speed > 0.0f) {
            const Entity pe = w.create();
            Transform t; t.position = origin; w.add<Transform>(pe, t);
            w.add<Projectile>(pe, Projectile{dir * wd->projectile_speed, wd->damage * damage_bonus(w.try_get<AttributeSet>(shooter), "WeaponDamage"), wd->damage_type,
                                             static_cast<uint32_t>(shooter), wd->range / wd->projectile_speed + 0.1f, 0.1f});
            st.end = origin + dir * std::min(wd->range, 2.0f);   // the muzzle end; the projectile draws itself
        } else {
            float wall_t = wd->range;
            glm::vec3 wall_n(0.0f, 1.0f, 0.0f);
            const bool wall = world && *world && (*world)(origin, dir, wd->range, wall_t, wall_n);
            float t;
            int where = -1;
            const Entity hit = hitscan_target(w, shooter, origin, dir, wall ? wall_t : wd->range, t, null_entity, &where);
            if (hit != null_entity) {
                // The shooter's Damage bonus (a passive, a buff).
                const Entity owner=damage_owner(w,hit);
                const auto* part=w.try_get<DamageReceiver>(hit);
                const auto* actor=w.try_get<CombatActor>(hit);
                const auto* tx=w.try_get<Transform>(hit);
                st.end=origin+dir*t;
                const auto* parts=where>=0?w.try_get<HitParts>(hit):nullptr;
                const float part_damage=parts?std::max(0.0f,parts->parts[static_cast<size_t>(where)].damage):1.0f;
                bool precise=(part && part->multiplier>1)||part_damage>1;
                if(!part && !parts && actor && tx){auto hb=combat_hurtbox(*actor,tx->position);precise=st.end.y>=hb.center.y+hb.radius*.4f;}
                const float base=wd->damage*damage_bonus(w.try_get<AttributeSet>(shooter),"WeaponDamage");
                const float factor=(precise?1:gear_signal(w,shooter,"body",owner,bus))*gear_signal(w,shooter,"direct",owner,bus);
                const float dealt=apply_damage(w,hit,DamageInfo{base*factor*part_damage,wd->damage_type,"Health",shooter});
                if(bus){GameplayEvent ev;ev.name="weapon.hit";ev.instigator=shooter;ev.target=hit;ev.value=dealt;ev.param=wd->damage_type;bus->publish(ev);}
                if(dealt>0 && owner!=null_entity) {
                    const bool first=std::find(impacted.begin(),impacted.end(),owner)==impacted.end();
                    if(first){impacted.push_back(owner);gear_signal(w,shooter,"gun_hit",owner,bus);}
                    if(precise){
                        gear_signal(w,shooter,"precision",owner,bus);
                        auto* hp=w.try_get<AttributeSet>(owner);
                        if(hp && hp->get("Health")<=0)gear_signal(w,shooter,"precision_kill",owner,bus);
                        if(bus){GameplayEvent ev;ev.name="weapon.precision";ev.instigator=shooter;ev.target=hit;ev.param=ws.weapon_id;ev.value=dealt;bus->publish(ev);}
                    }
                    if(first && ws.ammo_in_mag==0)gear_signal(w,shooter,"last_hit",owner,bus);
                    if(first && chambers>1)if(auto* body=w.try_get<CombatActor>(owner)){
                        body->poise-=tuning.poise;
                        if(body->poise<=0){body->poise=body->max_poise;combat_stagger(*body,16);
                            if(bus){GameplayEvent ev;ev.name="melee.stagger";ev.instigator=shooter;ev.target=owner;ev.param="stagger_heavy";bus->publish(ev);}
                            auto* hp=w.try_get<AttributeSet>(owner);
                            if(t<=5 && hp && hp->get("Health")>0)gear_signal(w,shooter,"close_alt_stagger",owner,bus);
                        }
                    }
                    if(piercing){float t2;Entity next=hitscan_target(w,shooter,origin,dir,wall?wall_t:wd->range,t2,owner);
                        if(next!=null_entity && t2>=t){Entity second=damage_owner(w,next);
                            if(second!=null_entity && apply_damage(w,second,DamageInfo{base*tuning.penetration,wd->damage_type,"Health",shooter})>0){
                                gear_signal(w,shooter,"pierced",second,bus);st.end=origin+dir*t2;
                            }
                        }
                    }
                }
                st.hit = ShotTrace::Hit::Actor;
                st.target = hit;
                st.normal = -dir;
            } else if (wall) {
                st.end = origin + dir * wall_t;
                st.hit = ShotTrace::Hit::World;
                st.normal = wall_n;
                if (bus) { GameplayEvent ev; ev.name = "weapon.impact"; ev.instigator = shooter; ev.value = wall_t;
                           ev.param = ws.weapon_id; bus->publish(ev); }
            } else {
                st.end = origin + dir * wd->range;
            }
        }
        const auto* report = w.registry().ctx().find<ReportShotPaths>();
        if (bus && report && report->enabled && wd->projectile_speed <= 0) {
            GameplayEvent ev;
            ev.name = "weapon.path";
            ev.instigator = shooter;
            ev.target = st.target;
            ev.segment = {st.start, st.end, true};
            bus->publish(ev);
        }
        if (shots) shots->push_back(st);
    }
    if(impacted.empty())gear_signal(w,shooter,"miss",null_entity,bus);
    // After the round left: spread blooms, the view kicks.
    ws.bloom = std::min(ws.bloom + wd->spread_bloom, std::max(0.0f, wd->spread_max - wd->spread_deg));
    if (wd->recoil_pitch != 0.0f || wd->recoil_yaw != 0.0f) {
        Rng rng(mix_seed(seed * 2654435761u + 17u));
        const float ads = (1.0f - 0.35f * ws.aim)*(chambers>1?tuning.recoil:1);   // a braced aim kicks less
        ws.kick_pitch += wd->recoil_pitch * ads * handling;
        ws.kick_yaw += (rng.unit() * 2.0f - 1.0f) * wd->recoil_yaw * ads * handling;
    }
    return true;
}

/// A melee lunge (motion warping onto a target): the nearest one still standing
/// just out of the blade's reach -- farther than `melee_reach`, within `reach +
/// extra` m, within `half_angle` degrees of `aim`, not behind a wall. `*at` is
/// its middle, `*gap` how far its hurtbox is. The swing then waits for the lunge.
inline bool melee_lunge_target(World& w, Entity shooter, const glm::vec3& origin, const glm::vec3& aim, const WeaponDef& wd,
                               const WorldRayFn* world, float extra, float half_angle, glm::vec3* at, float* gap) {
    if (!wd.melee || extra <= 0.0f) return false;
    const glm::vec3 fwd = glm::length(aim) > 1e-6f ? glm::normalize(aim) : glm::vec3(0.0f, 0.0f, -1.0f);
    const float cos_half = std::cos(glm::radians(std::clamp(half_angle, 1.0f, 89.0f)));
    float best = 1e9f;
    bool found = false;
    w.each<CombatActor, Transform>([&](Entity e, CombatActor& ca, Transform& t) {
        if (e == shooter) return;
        const Entity owner = damage_owner(w, e);
        if (owner == null_entity || owner == shooter) return;
        if (const auto* a = w.try_get<AttributeSet>(owner); a && a->get("Health") <= 0.0f) return;
        const HitSphere hb = combat_hurtbox(ca, t.position);
        const glm::vec3 to = hb.center - origin;
        const float len = glm::length(to);
        const float dist = std::max(0.0f, len - hb.radius);
        if (dist <= wd.melee_reach || dist > wd.melee_reach + extra || len < 1e-4f) return;
        if (glm::dot(to / len, fwd) < cos_half) return;
        float wall_t = 0.0f;
        glm::vec3 wall_n(0.0f, 1.0f, 0.0f);
        if (world && *world && (*world)(origin, to / len, len, wall_t, wall_n) && wall_t < dist) return;   // behind a wall
        if (dist < best) { best = dist; found = true; if (at) *at = hb.center; if (gap) *gap = dist; }
    });
    return found;
}

/// A melee weapon's swing: everyone within its reach in front of `origin`,
/// inside its arc around `aim`, with nothing solid between -- each takes the
/// weapon's damage (and the swinger's Damage bonus). Reported like shots: a
/// trace to each one reached, else to what the swing met (a wall, a tree).
inline bool melee_swing(World& w, Entity shooter, const glm::vec3& origin, const glm::vec3& aim, WeaponState& ws,
                        const WeaponDef& wd, GameplayEventBus* bus, const WorldRayFn* world, std::vector<ShotTrace>* shots) {
    if (ws.cooldown > 0.0f) return false;
    ws.cooldown = 60.0f / (wd.rpm > 1.0f ? wd.rpm : 1.0f);
    ++ws.rounds_fired;
    if (bus) { GameplayEvent ev; ev.name = "weapon.fire"; ev.instigator = shooter; ev.param = ws.weapon_id; bus->publish(ev); }
    const glm::vec3 fwd = glm::length(aim) > 1e-6f ? glm::normalize(aim) : glm::vec3(0.0f, 0.0f, -1.0f);
    const float cos_half = std::cos(glm::radians(std::clamp(wd.melee_arc, 1.0f, 360.0f) * 0.5f));
    const float dmg = wd.damage * damage_bonus(w.try_get<AttributeSet>(shooter), "WeaponDamage");
    std::vector<Entity> hit_owners;
    int reached = 0;
    w.each<CombatActor, Transform>([&](Entity e, CombatActor& ca, Transform& t) {
        if (e == shooter) return;
        const HitSphere hb = combat_hurtbox(ca, t.position);
        glm::vec3 to = hb.center - origin;
        const float dist = std::max(0.0f, glm::length(to) - hb.radius);
        if (dist > wd.melee_reach) return;
        const float len = glm::length(to);
        const glm::vec3 dir = len > 1e-4f ? to / len : fwd;
        if (len > hb.radius && glm::dot(dir, fwd) < cos_half) return;
        float wall_t = 0.0f;
        glm::vec3 wall_n(0.0f, 1.0f, 0.0f);
        if (world && *world && (*world)(origin, dir, len, wall_t, wall_n) && wall_t < dist) return;   // behind a wall
        const Entity owner = damage_owner(w, e);
        if (owner == null_entity || std::find(hit_owners.begin(), hit_owners.end(), owner) != hit_owners.end()) return;
        hit_owners.push_back(owner);
        const float dealt = apply_damage(w, owner, DamageInfo{dmg, wd.damage_type,"Health",shooter});
        ++reached;
        if (bus) { GameplayEvent ev; ev.name = "weapon.hit"; ev.instigator = shooter; ev.target = e;
                   ev.value = dealt; ev.param = wd.damage_type; bus->publish(ev); }
        if (shots) {
            ShotTrace st;
            st.start = origin;
            st.end = origin + dir * std::max(0.0f, len - hb.radius * 0.5f);
            st.hit = ShotTrace::Hit::Actor;
            st.target = e;
            st.normal = -dir;
            shots->push_back(st);
        }
    });
    if (reached == 0 && shots) {   // the blade meets the world, or the air
        ShotTrace st;
        st.start = origin;
        float wall_t = wd.melee_reach;
        glm::vec3 wall_n(0.0f, 1.0f, 0.0f);
        if (world && *world && (*world)(origin, fwd, wd.melee_reach, wall_t, wall_n)) {
            st.end = origin + fwd * wall_t;
            st.hit = ShotTrace::Hit::World;
            st.normal = wall_n;
            if (bus) { GameplayEvent ev; ev.name = "weapon.impact"; ev.instigator = shooter; ev.value = wall_t;
                       ev.param = ws.weapon_id; bus->publish(ev); }
            shots->push_back(st);
        }
    }
    return true;
}

/// Trigger handling for a held button: `pressed` is this frame's edge, `held`
/// whether it is down. Semi fires on the press, Auto while held, Burst fires
/// `burst` rounds from one press. Returns rounds fired this call.
inline int trigger_weapon(World& w, Entity shooter, const glm::vec3& origin, const glm::vec3& aim, WeaponState& ws,
                          bool pressed, bool held, GameplayEventBus* bus = nullptr, uint64_t seed = 1,
                          const WorldRayFn* world = nullptr, std::vector<ShotTrace>* shots = nullptr) {
    const WeaponDef* wd = find_weapon(ws.weapon_id);
    if (!wd) return 0;
    if(!held)gear_signal(w,shooter,"release",null_entity,bus);
    bool want = false;
    switch (wd->fire_mode) {
        case FireMode::Semi: want = pressed; break;
        case FireMode::Auto: want = held; break;
        case FireMode::Burst:
            if (pressed && ws.burst_left <= 0 && ws.cooldown<=0 && ws.reloading<=0){ws.burst_left = std::max(1, wd->burst);gear_signal(w,shooter,"burst_start",null_entity,bus);}
            want = ws.burst_left > 0;
            break;
    }
    if (!want) return 0;
    if (!fire_weapon(w, shooter, origin, aim, ws, bus, seed, world, shots)) {
        if (ws.ammo_in_mag <= 0) ws.burst_left = 0;   // a burst ends with the magazine
        return 0;
    }
    ws.cooldown*=gear_signal(w,shooter,"fire_interval",null_entity,bus,held?"held":"press");
    if (wd->fire_mode == FireMode::Burst && --ws.burst_left<=0){if(auto pause=gear_gun(wd->id).burst_pause;pause>0)ws.cooldown=pause;gear_signal(w,shooter,"burst_end",null_entity,bus);}
    return 1;
}

/// For a weapon whose ammunition is an inventory item: what a reload took
/// from the reserve comes out of the inventory, and the reserve is then what
/// the inventory holds (picked-up rounds count at once). Call once a frame.
inline void sync_ammo_with_inventory(WeaponState& ws, Inventory& inv) {
    const WeaponDef* wd = find_weapon(ws.weapon_id);
    if (!wd || wd->ammo_item.empty()) return;
    if (ws.reserve_synced >= 0 && ws.reserve < ws.reserve_synced)
        inventory_remove(inv, wd->ammo_item, ws.reserve_synced - ws.reserve);
    ws.reserve = inventory_count(inv, wd->ammo_item);
    ws.reserve_synced = ws.reserve;
}

/// Take the recoil not yet applied to the view (degrees), and clear it.
inline void take_recoil(WeaponState& ws, float& pitch, float& yaw) {
    pitch = ws.kick_pitch;
    yaw = ws.kick_yaw;
    ws.kick_pitch = ws.kick_yaw = 0.0f;
}

inline void reload_weapon(WeaponState& ws) {
    const WeaponDef* wd = find_weapon(ws.weapon_id);
    if (!wd || wd->melee || ws.reloading > 0.0f || ws.ammo_in_mag >= wd->mag_size || ws.reserve <= 0) return;
    ws.empty_reload=ws.ammo_in_mag==0;ws.reload_started=false;
    if(auto shell=gear_gun(wd->id).shell;shell>0)ws.reloading=shell;
    else if(!ws.sockets.empty()){auto adjusted=*wd;socket_ratings(adjusted,ws.sockets);ws.reloading=adjusted.reload_time;}
    else ws.reloading = wd->reload_time;
}

inline void tick_weapons(World& w, float dt, GameplayEventBus* bus=nullptr) {
    if(!gear_rules().triggers.empty())w.registry().ctx().emplace<GearClock>().seconds+=dt;
    w.each<WeaponState>([&](Entity owner, WeaponState& ws) {
        if(auto* buffs=w.try_get<TimedWeaponRatings>(owner)) {
            auto& entries=buffs->entries;
            for(auto& entry:entries)entry.remaining-=dt;
            entries.erase(std::remove_if(entries.begin(),entries.end(),[](const auto& entry){return entry.remaining<=0;}),entries.end());
        }
        if (ws.cooldown > 0.0f) ws.cooldown = std::max(0.0f, ws.cooldown - dt);
        if (const WeaponDef* wd = find_weapon(ws.weapon_id)) {
            if (ws.bloom > 0.0f) ws.bloom = std::max(0.0f, ws.bloom - wd->bloom_recovery * dt);
            std::optional<WeaponDef> adjusted;
            if(!ws.sockets.empty()){adjusted=*wd;socket_ratings(*adjusted,ws.sockets);wd=&*adjusted;}
            if(auto* timed=w.try_get<TimedWeaponRatings>(owner))for(const auto& entry:timed->entries)if(entry.weapon==wd->id && entry.label=="Handling"){
                if(!adjusted)adjusted=*wd;for(auto& r:adjusted->ratings)if(r.label==entry.label)r.points+=entry.points;apply_weapon_ratings(*adjusted);wd=&*adjusted;
            }
            int extra=int(gear_signal(w,owner,"handling",null_entity,bus)-1);if(extra){if(!adjusted)adjusted=*wd;for(auto& r:adjusted->ratings)if(r.label=="Handling")r.points+=extra;apply_weapon_ratings(*adjusted);wd=&*adjusted;}
            const float step = wd->ads_time > 1e-4f ? dt * std::max(0.01f, 1.0f + bonus_stat(w.try_get<AttributeSet>(owner), "AimSpeed") / 100.0f) / wd->ads_time : 1.0f;
            const bool  can_aim = ws.reloading <= 0.0f;   // the sights come down to reload
            ws.aim = ws.aiming && can_aim ? std::min(1.0f, ws.aim + step) : std::max(0.0f, ws.aim - step);
            ws.aimed_for=ws.aim>=.999f && ws.aiming?ws.aimed_for+dt:0;
        }
        if (ws.reloading > 0.0f) {
            if(!ws.reload_started){ws.reload_started=true;ws.reloading*=gear_signal(w,owner,"reload_start",null_entity,bus,ws.empty_reload?"empty":"partial");}
            // ReloadSpeed: % faster (a passive).
            ws.reloading -= dt * std::max(0.1f, 1.0f + bonus_stat(w.try_get<AttributeSet>(owner), "ReloadSpeed") / 100.0f);
            if (ws.reloading <= 0.0f) {
                ws.reloading = 0.0f;
                if (const WeaponDef* wd = find_weapon(ws.weapon_id)) {
                    const int need = wd->mag_size - ws.ammo_in_mag;
                    const float shell=gear_gun(wd->id).shell;
                    const int take = std::min(shell>0?std::min(1,need):need, ws.reserve);
                    ws.ammo_in_mag += take; ws.reserve -= take;
                    if(shell>0 && ws.reserve>0 && ws.ammo_in_mag<wd->mag_size)ws.reloading=shell;
                    else {ws.reload_started=false;if(ws.empty_reload && take>0)gear_signal(w,owner,"full_empty_reload",null_entity,bus);}
                    if (bus && take>0) { GameplayEvent ev; ev.name="weapon.reloaded"; ev.target=owner;
                        ev.param=ws.weapon_id; ev.value=float(take); bus->publish(ev); }
                }
            }
        }
    });
}

// Advance projectiles: move, collide vs hurtboxes (apply damage), expire.
inline void tick_projectiles(World& w, float dt, GameplayEventBus* bus = nullptr) {
    std::vector<Entity> dead;
    w.each<Projectile, Transform>([&](Entity e, Projectile& pr, Transform& t) {
        const glm::vec3 from = t.position;
        t.position += pr.velocity * dt;
        pr.lifetime -= dt;
        // The first one it meets on the whole way of this step: a fast one is past a head within it.
        const glm::vec3 way = t.position - from;
        const float     len = glm::length(way);
        const glm::vec3 dir = len > 1e-6f ? way / len : glm::vec3(0.0f, 1.0f, 0.0f);
        Entity hit = null_entity;
        float  best = len, part_damage = 1.0f;
        w.each<CombatActor, Transform>([&](Entity te, CombatActor& ca, Transform& tt) {
            if (static_cast<uint32_t>(te) == pr.owner) return;
            const HitParts* parts = w.try_get<HitParts>(te);
            float at = -1.0f, damage = 1.0f;
            if (parts && parts->ready()) {
                const int part = ray_hit_parts(*parts, from, dir, best, at, pr.radius);
                if (part < 0) return;
                damage = std::max(0.0f, parts->parts[static_cast<size_t>(part)].damage);
            } else {
                const HitSphere hb = combat_hurtbox(ca, tt.position);
                at = ray_capsule(from, dir, hb.center, hb.center, hb.radius + pr.radius);
                if (at < 0.0f || at > best) return;
            }
            if (hit != null_entity && at >= best) return;
            hit = te; best = at; part_damage = damage;
        });
        if (hit != null_entity) {
            const float dealt = apply_damage(w, hit, DamageInfo{pr.damage * part_damage, pr.damage_type,"Health",static_cast<Entity>(pr.owner)});
            if (bus) { GameplayEvent ev; ev.name = "projectile.hit"; ev.instigator = static_cast<Entity>(pr.owner);
                       ev.target = hit; ev.value = dealt; bus->publish(ev); }
        }
        if (hit != null_entity || pr.lifetime <= 0.0f) dead.push_back(e);
    });
    for (Entity e : dead) w.destroy(e);
}

// ---------------- custom serialization ----------------
inline void serialize_weapon_state(const void* obj, std::vector<uint8_t>& out) {
    const auto& ws = *static_cast<const WeaponState*>(obj);
    detail::put_str(out, ws.weapon_id);
    detail::put_i32(out, ws.ammo_in_mag);
    detail::put_i32(out, ws.reserve);
}
inline void deserialize_weapon_state(void* obj, const uint8_t* data, size_t n) {
    auto& ws = *static_cast<WeaponState*>(obj);
    const uint8_t* p = data; const uint8_t* e = data + n;
    if (!detail::get_str(p, e, ws.weapon_id)) return;
    detail::get_i32(p, e, ws.ammo_in_mag);
    detail::get_i32(p, e, ws.reserve);
    ws.cooldown = 0.0f; ws.reloading = 0.0f;
}
inline void register_weapon_components() {
    register_authorable(make_authorable_custom<WeaponState>("Weapon", &serialize_weapon_state, &deserialize_weapon_state));
}

}  // namespace schizo::ecs
