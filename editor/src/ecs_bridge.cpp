#include "ecs_bridge.h"
#include <utility>   // std::as_const: reads must not stamp the entity
#include "profiler/profiler.h"
#include <optional>
#include "ecs/register_all.h"
#include "ecs/gameplay_tick.h"
#include "save_files.h"                 // disk_path
#include "scene_serializer.h"           // kSceneFormat
#include "assets/permanent_id.h"

#include "ecs/world.h"
#include "camera_component.h"
#include "water_component.h"
#include "terrain_component.h"
#include "script_component.h"
#include "audio_components.h"
#include "light_component.h"
#include "collider_component.h"
#include "npc_agent_component.h"
#include "particle_emitter_component.h"
#include "skinned_mesh_component.h"
#include "ecs/components.h"
#include "ecs/scene_components.h"        // 3.6: the ECS half of the scene component set
#include "ecs/authorable_components.h"   // authorable registry (gameplay persistence)
#include "ecs/component_serialize.h"     // generic reflection-driven (de)serialization
#include "ecs/gameplay_attributes.h"     // G0 data-driven attributes
#include "ecs/gameplay_tags.h"           // G0 data-driven tags
#include "ecs/gameplay_effects.h"        // G0 effects engine (tick)
#include "ecs/gameplay_abilities.h"      // G0 ability cooldown tick
#include "ecs/gameplay_events.h"         // G0 event bus + timer manager
#include "ecs/gameplay_triggers.h"       // G0 trigger-volume overlap system
#include "ecs/gameplay_state_machine.h"  // G1 gameplay state machine
#include "ecs/gameplay_combat.h"         // G2 ECS melee combat (fixed-tick)
#include "ecs/gameplay_progression.h"    // G3 derived stats / regen / leveling
#include "ecs/gameplay_skills.h"         // G3 skill trees
#include "ecs/gameplay_items.h"          // G4 item defs / instances / loot
#include "ecs/gameplay_inventory.h"      // G4 inventory + equipment
#include "ecs/gameplay_definitions.h"    // F5 definition files
#include "ecs/gameplay_crafting.h"       // recipes
#include "ecs/gameplay_economy.h"        // G5 vendors / wallet / transfer / harvest
#include "ecs/gameplay_interaction.h"    // G7 interactables / pickups
#include "ecs/gameplay_quests.h"         // G6 quests (event-driven objectives)
#include "ecs/gameplay_npc.h"            // G8 factions / aggro / spawners
#include "ecs/gameplay_enemy_body.h"     // what an enemy type gives its objects
#include "enemy_types.h"
#include "ecs/gameplay_savegame.h"       // G9 save/load + world flags
#include "ecs/gameplay_social.h"         // G10 parties / guilds / chat / trade
#include "ecs/gameplay_weapons.h"        // G12 weapons / ammo / projectiles
#include "ecs/gameplay_vehicles.h"       // G13 vehicles / racing
#include "ecs/gameplay_building.h"       // G14 building / automation
#include "ecs/gameplay_survival.h"       // G15 needs / sanity / light / fear
#include "ecs/gameplay_stealth.h"        // G16 vision cones / awareness / hearing
#include "ecs/parallel.h"
#include "ecs/snapshot.h"
#include "ecs/render_collect.h"
#include "reflection/reflection.h"       // generic field (de)serialization

#include "scene.h"
#include "entity.h"
#include "transform.h"
#include "mesh_renderer_component.h"
#include "mesh_component.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <cstdint>
#include "profiler/live_switches.h"   // debug switches, changeable live

namespace schizo::editor {

namespace {

using ecs::flag_get;
using ecs::flag_set;

// ---- OOP -> ECS converters ------------------------------------------------
// One per mirrored kind: a fresh ECS value built from the scene component --
// fresh, because World::add replaces the whole component, so the in-place path
// in sync_and_run must too. Pure reads of the scene, which is what lets them
// run on the job system; the serial path below uses the same functions, so the
// two paths cannot disagree about a field.
ecs::LightComponent to_ecs(const scene::LightComponent& lc) {
    ecs::LightComponent l{};
    l.type      = static_cast<uint32_t>(lc.GetType());
    l.color     = lc.GetColor();
    l.intensity = lc.GetIntensity();
    l.range     = lc.GetRange();
    l.flags     = flag_set(flag_set(0u, 0, lc.GetCastShadow()), 1, lc.IsEnabled());
    return l;
}
ecs::Collider to_ecs(const scene::ColliderComponent& cc) {
    ecs::Collider c{};
    c.shape  = static_cast<uint32_t>(cc.GetShape());
    c.radius = cc.GetRadius();
    c.height = cc.GetHeight();
    c.layer  = static_cast<uint32_t>(cc.GetMask());
    return c;
}
ecs::CameraComponent to_ecs(const scene::CameraComponent& cam) {
    ecs::CameraComponent c{};
    c.projection = static_cast<uint32_t>(cam.GetProjection());
    c.fov        = cam.GetFOV();
    c.ortho_size = cam.GetOrthographicSize();
    c.near_plane = cam.GetNearPlane();
    return c;
}
ecs::WaterComponent to_ecs(const scene::WaterComponent& w) {
    ecs::WaterComponent c{};
    c.wave_height  = w.GetWaveHeight();
    c.wave_speed   = w.GetWaveSpeed();
    c.wave_scale   = w.GetWaveScale();
    c.clarity      = w.GetClarity();
    c.reflectivity = w.GetReflectivity();
    c.flags        = flag_set(0u, 0, w.IsPhysical());
    return c;
}
ecs::TerrainComponent to_ecs(const scene::TerrainComponent& t) {
    ecs::TerrainComponent c{};
    c.size         = t.GetSize();
    c.height_scale = t.GetHeightScale();
    c.water_level  = t.GetWaterLevel();
    return c;
}
ecs::ScriptComponent to_ecs(const scene::ScriptComponent& sc) {
    ecs::ScriptComponent c{};
    // The path is a string and reflected fields must be trivially
    // copyable, so the ECS side carries a hash of it. Enough to ask "is
    // this the same script"; not enough to load one, which stays the OOP
    // side's job until the asset system hands out real ids.
    const std::string& path = sc.GetScriptPath();
    uint64_t h = 1469598103934665603ull;
    for (char ch : path) { h ^= static_cast<uint8_t>(ch); h *= 1099511628211ull; }
    c.script_asset = path.empty() ? 0ull : h;
    c.flags        = flag_set(0u, 0, sc.IsEnabled());
    return c;
}
ecs::AudioSource to_ecs(const scene::AudioSourceComponent& a) {
    ecs::AudioSource c{};
    c.volume = a.GetVolume();
    c.pitch  = a.GetPitch();
    c.radius = a.GetRadius();
    c.flags  = flag_set(flag_set(flag_set(0u, 0, a.IsLooping()),
                                 1, a.IsSpatial()),
                        2, a.IsPlaying());
    return c;
}
// The three below are mirrored only while enabled/active; callers check that.
ecs::ParticleEmitter to_ecs(const scene::ParticleEmitterComponent& pe) {
    ecs::ParticleEmitter c{};
    c.spawn_rate    = pe.spawn_rate;
    c.max_particles = pe.max_particles;
    c.color_start   = pe.color_start;
    c.color_end     = pe.color_end;
    c.flags         = flag_set(flag_set(0u, 0, pe.enabled), 1, pe.emitting);
    return c;
}
ecs::NpcAgent to_ecs(const scene::NpcAgentComponent& na) {
    ecs::NpcAgent c{};
    c.sight_range   = na.sight_range;
    c.sight_fov_deg = na.sight_fov_deg;
    c.move_speed    = na.move_speed;
    c.patrol_radius = na.patrol_radius;
    c.attack_range  = na.attack_range;
    c.ability_index = na.ability_index;
    c.flags         = flag_set(0u, 0, na.enabled);
    return c;
}
ecs::SkinnedMesh to_ecs(const scene::SkinnedMeshComponent& sm) {
    ecs::SkinnedMesh c{};
    c.clip_index     = sm.clip_index;
    c.idle_clip      = sm.idle_clip;
    c.move_clip      = sm.move_clip;
    c.speed          = sm.speed;
    c.move_threshold = sm.move_threshold;
    c.flags          = flag_set(flag_set(0u, 0, sm.playing), 1, sm.drive_from_motion);
    return c;
}

// Mirror every non-Transform component kind between the OOP entity and its ECS
// entity.
//
// `ecs_authoritative` picks the direction, per entity, exactly as the Transform
// sync does. Writing OOP -> ECS unconditionally is what made the ECS a shadow;
// writing ECS -> OOP unconditionally would break the editor. One flag, both
// behaviours, chosen per entity.
//
// Components are added only when the OOP entity HAS them, so an ECS query for
// "everything with a light" returns the lights rather than every entity in the
// scene carrying a default-constructed one.
void sync_scene_components(ecs::World& world, ecs::Entity e,
                           scene::Entity* oent, bool ecs_authoritative) {
    if (!oent) return;

    // ---- Light ----------------------------------------------------------
    if (auto lc = oent->GetComponent<scene::LightComponent>()) {
        if (ecs_authoritative) {
            if (const auto* l = world.try_get<ecs::LightComponent>(e)) {
                lc->SetIntensity(l->intensity);
                lc->SetRange(l->range);
                lc->SetColor(l->color);
                lc->SetEnabled(flag_get(l->flags, 1));
                lc->SetCastShadow(flag_get(l->flags, 0));
            }
        } else {
            world.add<ecs::LightComponent>(e, to_ecs(*lc));
        }
    }

    // ---- Collider -------------------------------------------------------
    if (auto cc = oent->GetComponent<scene::ColliderComponent>()) {
        if (ecs_authoritative) {
            if (const auto* c = world.try_get<ecs::Collider>(e)) {
                cc->SetRadius(c->radius);
                cc->SetHeight(c->height);
            }
        } else {
            world.add<ecs::Collider>(e, to_ecs(*cc));
        }
    }

    // ---- Camera ---------------------------------------------------------
    if (auto cam = oent->GetComponent<scene::CameraComponent>()) {
        if (ecs_authoritative) {
            if (const auto* c = world.try_get<ecs::CameraComponent>(e)) {
                cam->SetFOV(c->fov);
                cam->SetNearPlane(c->near_plane);
            }
        } else {
            world.add<ecs::CameraComponent>(e, to_ecs(*cam));
        }
    }

    // ---- Water ----------------------------------------------------------
    if (auto w = oent->GetComponent<scene::WaterComponent>()) {
        if (ecs_authoritative) {
            if (const auto* c = world.try_get<ecs::WaterComponent>(e)) {
                w->SetWaveHeight(c->wave_height);
                w->SetWaveSpeed(c->wave_speed);
                w->SetClarity(c->clarity);
            }
        } else {
            world.add<ecs::WaterComponent>(e, to_ecs(*w));
        }
    }

    // ---- Terrain --------------------------------------------------------
    // One direction only, and deliberately: the heightfield is megabytes with
    // its own editing tools, so an ECS write cannot meaningfully describe it.
    // A half-supported reverse path would be worse than none.
    if (auto t = oent->GetComponent<scene::TerrainComponent>()) {
        world.add<ecs::TerrainComponent>(e, to_ecs(*t));
    }

    // ---- Script ---------------------------------------------------------
    if (auto sc = oent->GetComponent<scene::ScriptComponent>()) {
        world.add<ecs::ScriptComponent>(e, to_ecs(*sc));
    }

    // ---- Audio ----------------------------------------------------------
    if (auto a = oent->GetComponent<scene::AudioSourceComponent>()) {
        if (ecs_authoritative) {
            if (const auto* c = world.try_get<ecs::AudioSource>(e)) {
                a->SetVolume(c->volume);
                a->SetPitch(c->pitch);
            }
        } else {
            world.add<ecs::AudioSource>(e, to_ecs(*a));
        }
    }

    // ---- Particle emitter (POD on both sides) ---------------------------
    if (const auto* cpe = std::as_const(*oent).GetParticleEmitterComponent()) {
        if (ecs_authoritative) {
            auto* pe = oent->GetParticleEmitterComponent();   // writes below: stamps
            if (const auto* c = world.try_get<ecs::ParticleEmitter>(e)) {
                pe->spawn_rate    = c->spawn_rate;
                pe->max_particles = c->max_particles;
                pe->color_start   = c->color_start;
                pe->color_end     = c->color_end;
                pe->enabled       = flag_get(c->flags, 0);
                pe->emitting      = flag_get(c->flags, 1);
            }
        } else if (cpe->enabled) {
            world.add<ecs::ParticleEmitter>(e, to_ecs(*cpe));
        }
    }

    // ---- NPC agent ------------------------------------------------------
    if (const auto* cna = std::as_const(*oent).GetNpcAgentComponent()) {
        if (ecs_authoritative) {
            auto* na = oent->GetNpcAgentComponent();
            if (const auto* c = world.try_get<ecs::NpcAgent>(e)) {
                na->sight_range   = c->sight_range;
                na->sight_fov_deg = c->sight_fov_deg;
                na->move_speed    = c->move_speed;
                na->attack_range  = c->attack_range;
                na->ability_index = c->ability_index;
                na->enabled       = flag_get(c->flags, 0);
            }
        } else if (cna->enabled) {
            world.add<ecs::NpcAgent>(e, to_ecs(*cna));
        }
    }

    // ---- Skinned mesh ---------------------------------------------------
    if (const auto* csm = std::as_const(*oent).GetSkinnedMeshComponent()) {
        if (ecs_authoritative) {
            auto* sm = oent->GetSkinnedMeshComponent();
            if (const auto* c = world.try_get<ecs::SkinnedMesh>(e)) {
                sm->clip_index        = c->clip_index;
                sm->idle_clip         = c->idle_clip;
                sm->move_clip         = c->move_clip;
                sm->speed             = c->speed;
                sm->move_threshold    = c->move_threshold;
                sm->playing           = flag_get(c->flags, 0);
                sm->drive_from_motion = flag_get(c->flags, 1);
            }
        } else if (csm->active()) {
            world.add<ecs::SkinnedMesh>(e, to_ecs(*csm));
        }
    }
}

// The entity's drawable info as an ECS MeshRenderer; false when it has none.
bool mesh_renderer_of(scene::Entity* oent, ecs::MeshRenderer& mr) {
    mr = ecs::MeshRenderer{};
    bool drawable = false;
    if (auto m = oent->GetComponent<scene::MeshRendererComponent>()) {
        mr.primitive = static_cast<uint32_t>(m->GetMeshType());
        drawable = true;
    }
    if (const auto* mc = std::as_const(*oent).GetMeshComponent()) {
        if (!mc->mesh_path.empty()) {
            mr.mesh = static_cast<uint64_t>(std::hash<std::string>{}(mc->mesh_path));
            drawable = true;
        }
    }
    return drawable;
}

// ---- The in-place mirror (sync_and_run's parallel path) -------------------
template <typename T>
using PoolOf = std::remove_reference_t<
    decltype(std::declval<entt::registry&>().template storage<T>())>;

// Every pool the in-place mirror touches, fetched ONCE on the calling thread:
// registry::storage<T>() creates a missing pool, and creating one is a
// mutation. The workers then only call contains() and get() on these, which
// read the pools' existing arrays.
struct MirrorPools {
    PoolOf<ecs::EcsAuthoritative>& authoritative;
    PoolOf<ecs::Transform>&        transform;
    PoolOf<ecs::LightComponent>&   light;
    PoolOf<ecs::Collider>&         collider;
    PoolOf<ecs::CameraComponent>&  camera;
    PoolOf<ecs::WaterComponent>&   water;
    PoolOf<ecs::TerrainComponent>& terrain;
    PoolOf<ecs::ScriptComponent>&  script;
    PoolOf<ecs::AudioSource>&      audio;
    PoolOf<ecs::ParticleEmitter>&  particle;
    PoolOf<ecs::NpcAgent>&         npc;
    PoolOf<ecs::SkinnedMesh>&      skinned;
    PoolOf<ecs::MeshRenderer>&     mesh;

    static MirrorPools fetch(entt::registry& r) {
        return MirrorPools{
            r.storage<ecs::EcsAuthoritative>(), r.storage<ecs::Transform>(),
            r.storage<ecs::LightComponent>(),   r.storage<ecs::Collider>(),
            r.storage<ecs::CameraComponent>(),  r.storage<ecs::WaterComponent>(),
            r.storage<ecs::TerrainComponent>(), r.storage<ecs::ScriptComponent>(),
            r.storage<ecs::AudioSource>(),      r.storage<ecs::ParticleEmitter>(),
            r.storage<ecs::NpcAgent>(),         r.storage<ecs::SkinnedMesh>(),
            r.storage<ecs::MeshRenderer>()};
    }
};

// Mirror one entity OOP -> ECS by overwriting components it ALREADY has, which
// is every component of every entity in a scene that is not changing shape.
// Overwriting an existing component is a write to that entity's slot and
// nothing else, so different entities can do it on different threads -- and
// it is exactly what World::add does for an existing component (EnTT's
// emplace_or_replace), with no update listeners anywhere in this codebase to
// skip.
//
// Returns false, having possibly written some components, when the entity
// needs anything else: an ECS-authoritative tag (the other direction), a
// component the ECS does not have yet, or a MeshRenderer to remove -- every
// one a structural change. The caller then runs the original serial code for
// that entity, which rewrites the same values through World::add.
bool mirror_in_place(MirrorPools& P, ecs::Entity e, scene::Entity* o,
                     const scene::Transform* tf) {
    if (P.authoritative.contains(e) || !P.transform.contains(e)) return false;
    {
        ecs::Transform t;
        t.position = tf->GetLocalPosition();
        t.rotation = tf->GetLocalRotation();
        t.scale    = tf->GetLocalScale();
        P.transform.get(e) = t;
    }
    const auto put = [e](auto& pool, const auto& value) {
        if (!pool.contains(e)) return false;
        pool.get(e) = value;
        return true;
    };
    if (auto c = o->GetComponent<scene::LightComponent>())
        if (!put(P.light, to_ecs(*c))) return false;
    if (auto c = o->GetComponent<scene::ColliderComponent>())
        if (!put(P.collider, to_ecs(*c))) return false;
    if (auto c = o->GetComponent<scene::CameraComponent>())
        if (!put(P.camera, to_ecs(*c))) return false;
    if (auto c = o->GetComponent<scene::WaterComponent>())
        if (!put(P.water, to_ecs(*c))) return false;
    if (auto c = o->GetComponent<scene::TerrainComponent>())
        if (!put(P.terrain, to_ecs(*c))) return false;
    if (auto c = o->GetComponent<scene::ScriptComponent>())
        if (!put(P.script, to_ecs(*c))) return false;
    if (auto c = o->GetComponent<scene::AudioSourceComponent>())
        if (!put(P.audio, to_ecs(*c))) return false;
    const scene::Entity& co = *o;   // reads only: the mutable accessors stamp the entity
    if (const auto* pe = co.GetParticleEmitterComponent(); pe && pe->enabled)
        if (!put(P.particle, to_ecs(*pe))) return false;
    if (const auto* na = co.GetNpcAgentComponent(); na && na->enabled)
        if (!put(P.npc, to_ecs(*na))) return false;
    if (const auto* sm = co.GetSkinnedMeshComponent(); sm && sm->active())
        if (!put(P.skinned, to_ecs(*sm))) return false;

    ecs::MeshRenderer mr;
    if (mesh_renderer_of(o, mr)) {
        if (!put(P.mesh, mr)) return false;
    } else if (P.mesh.contains(e)) {
        return false;   // a removal is structural
    }
    return true;
}

// Below this many entities, fanning out costs more than it spreads.
constexpr size_t kParallelMirrorMin = 1024;

// What an object can have besides its authorable components; no file holds it.
//
// `waits`: goes along when the object is switched off. Effects and statuses take
// their bonus off the attributes again when they end, so they have to stay with
// them: without its effect, a bonus is there for good.
// `from_play`: the running game put it on, so Stop takes it off -- a fire still
// burning would go on hurting the enemies Stop has just healed. (The ability set
// is the test dummy's, made in the editor.)
struct UnsavedComponent {
    ecs::AuthorableComponent type;
    bool                     waits;
    bool                     from_play;
};
const std::vector<UnsavedComponent>& unsaved_components() {
    static const std::vector<UnsavedComponent> list = {
        {ecs::make_authorable_custom<ecs::ActiveEffects>("Active Effects", nullptr, nullptr), true, true},
        {ecs::make_authorable_custom<ecs::Statuses>("Statuses", nullptr, nullptr), true, true},
        {ecs::make_authorable_custom<ecs::TimedWeaponRatings>("Timed Weapon Ratings", nullptr, nullptr), true, true},
        {ecs::make_authorable_custom<ecs::DamageReceiver>("Damage Receiver", nullptr, nullptr), true, true},
        {ecs::make_authorable_custom<ecs::AbilityObjectPart>("Ability Object Part", nullptr, nullptr), true, true},
        {ecs::make_authorable_custom<ecs::EnemyBody>("Enemy Body", nullptr, nullptr), true, true},
        {ecs::make_authorable_custom<ecs::AbilitySet>("Ability Set", nullptr, nullptr), true, false},
        {ecs::make_authorable_custom<ecs::AbilityZones>("Ability Zones", nullptr, nullptr), false, true},
        {ecs::make_authorable_custom<ecs::AbilityShots>("Ability Shots", nullptr, nullptr), false, true},
        {ecs::make_authorable_custom<ecs::AbilityRequests>("Ability Requests", nullptr, nullptr), false, true},
        {ecs::make_authorable_custom<ecs::GearMemory>("Gear Memory", nullptr, nullptr), false, true},
        {ecs::make_authorable_custom<ecs::DamageLog>("Damage Log", nullptr, nullptr), false, true},
    };
    return list;
}

}  // namespace


// Shadow-only component: which shadow entity is this one's parent (or
// null_entity for a root). Kept editor-local so it doesn't touch core
// components.h until the migration goes authoritative.
struct ShadowParent {
    ecs::Entity value = ecs::null_entity;
};

// Whose this entity is, for object_of().
struct ShadowObject {
    std::weak_ptr<const scene::Entity> value;
};

// Pimpl: owns the shadow world. Constructed once, cleared+refilled per frame.
struct EcsSceneBridge::Impl {
    ecs::World world;
    // Parallel arrays in creation order. Keeping the OOP Transform* and a
    // resolved parent index alongside each shadow entity lets us build the
    // hierarchy and verify against the OOP world matrix without relying on
    // EnTT's internal storage iteration order.
    // Persistent, one slot per active OOP Transform, kept ACROSS frames and
    // reconciled each sync (create new / reuse existing / destroy gone) so an
    // entity keeps its identity and components frame to frame.
    //
    // This used to be three maps: this one (Transform* -> entity), a
    // Transform* -> index map rebuilt from scratch every sync, and the
    // Transform* -> world-matrix map rendering reads, cleared and refilled
    // every sync. At 20k entities that was ~4.5 ms a frame of hashing and of
    // allocating and freeing 40k map nodes to describe a scene that had not
    // changed. One slot holds all three facts, so a steady-state sync does one
    // lookup per entity and allocates nothing. unordered_map never moves an
    // element on insert, so a Slot* stays valid for the whole sync.
    struct Slot {
        ecs::Entity entity = ecs::null_entity;
        int         index  = -1;     // position in this sync's active arrays
        uint64_t    stamp  = 0;      // the last sync that saw it active
        glm::mat4   world{1.0f};     // ECS-computed world matrix, this sync
        glm::mat4   local{1.0f};     // its local matrix: both survive index shifts
        // Whose slot this is. Also what makes the key safe: a Transform sits in
        // its Entity, both places that make one use make_shared, and that block
        // is not reused while anything still points at it. Without this, an
        // object made in the frame another was freed could get its address, and
        // with it that object's gameplay components.
        std::weak_ptr<const scene::Entity> owner;
    };
    // What the last sync saw when it began, and whether it found nothing to do.
    struct Seen {
        const scene::Scene* scene = nullptr;
        uint64_t list = 0, components = 0, tree = 0, stamps = 0;
        bool operator==(const Seen&) const = default;
    } seen;
    bool still = false;

    std::unordered_map<scene::Transform*, Slot> slots;
    uint64_t                                    sync_stamp = 0;

    // The gameplay components of objects without a slot: switched off, or
    // deleted while the undo history still holds them. An object's ECS entity is
    // the only place that has them, and it goes when the object does -- which
    // used to be the end of them: one click on Active, or a save meanwhile, and
    // they were lost. So they are moved here, where no system runs, and back.
    struct Waiting {
        ecs::Entity                        entity = ecs::null_entity;   // in waiting_world
        std::weak_ptr<const scene::Entity> owner;
    };
    ecs::World                                     waiting_world;
    std::unordered_map<scene::Transform*, Waiting> waiting;
    size_t                                         waiting_sweep_at = 64;
    std::weak_ptr<scene::Scene>                    scene;   // the last one synced

    Waiting& waiting_place(scene::Transform* tf, const std::weak_ptr<const scene::Entity>& owner) {
        // Objects freed meanwhile: dropped once the table has doubled.
        if (waiting.size() >= waiting_sweep_at) {
            for (auto it = waiting.begin(); it != waiting.end();) {
                if (it->second.owner.expired()) {
                    waiting_world.destroy(it->second.entity);
                    it = waiting.erase(it);
                } else {
                    ++it;
                }
            }
            waiting_sweep_at = std::max<size_t>(64, waiting.size() * 2);
        }
        Waiting& w = waiting[tf];
        if (w.entity == ecs::null_entity) w = {waiting_world.create(), owner};
        return w;
    }
    bool in_use(const ecs::AuthorableComponent& ct) { return ct.in_use(world) || ct.in_use(waiting_world); }
    // The authorable types some object has, in the registry's order.
    std::vector<const ecs::AuthorableComponent*> types_in_use() {
        std::vector<const ecs::AuthorableComponent*> types;
        for (const auto& ct : ecs::authorable_components())
            if (in_use(ct)) types.push_back(&ct);
        return types;
    }
    template <typename Fn>
    static void each_kept_type(Fn&& fn) {
        for (const auto& ct : ecs::authorable_components()) fn(ct);
        for (const auto& u : unsaved_components())
            if (u.waits) fn(u.type);
    }
    // An object is active now: its ECS entity, with what waited for it.
    void open_slot(Slot& sl, scene::Transform* tf, const scene::Entity* object) {
        sl.entity = world.create();
        world.add<ecs::LocalToWorld>(sl.entity, ecs::LocalToWorld{});
        world.add<ShadowParent>(sl.entity, ShadowParent{});
        sl.owner = object->weak_from_this();
        world.add<ShadowObject>(sl.entity, ShadowObject{sl.owner});
        if (waiting.empty()) return;
        if (auto it = waiting.find(tf); it != waiting.end()) {
            each_kept_type([&](const ecs::AuthorableComponent& ct) { ct.move(waiting_world, it->second.entity, world, sl.entity); });
            waiting_world.destroy(it->second.entity);
            waiting.erase(it);
        }
    }
    // An object is not active any more: switched off, deleted, or freed.
    void close_slot(Slot& sl, scene::Transform* tf) {
        if (!sl.owner.expired()) {
            ecs::Entity to = ecs::null_entity;
            each_kept_type([&](const ecs::AuthorableComponent& ct) {
                if (!ct.has(world, sl.entity)) return;
                if (to == ecs::null_entity) to = waiting_place(tf, sl.owner).entity;
                ct.move(world, sl.entity, waiting_world, to);
            });
        }
        world.destroy(sl.entity);
    }
    // The slot first: the object's flag can be a frame ahead of the sync that
    // moves its components.
    Place find(const scene::Transform* tf) {
        auto* key = const_cast<scene::Transform*>(tf);
        if (auto it = slots.find(key); it != slots.end()) return {&world, entt::to_integral(it->second.entity)};
        if (auto it = waiting.find(key); it != waiting.end()) return {&waiting_world, entt::to_integral(it->second.entity)};
        return {};
    }

    // line(name, bytes in hex, those of fields a newer version has added) for each
    // component of an object: what it has of `types`, then what we do not know (`kept`).
    template <typename Fn>
    void each_line(const scene::Entity& object, const std::vector<const ecs::AuthorableComponent*>& types,
                   const scene::KeptText* kept, Fn&& line) {
        if (const Place at = find(object.GetTransform())) {
            const ecs::Entity ee = static_cast<ecs::Entity>(at.entity);
            for (const auto* ct : types) {
                void* comp = ct->has(*at.world, ee) ? ct->get(*at.world, ee) : nullptr;
                if (!comp) continue;
                std::string_view rest;
                if (kept) for (const auto& [name, bytes] : kept->component_ends) if (name == ct->name) rest = bytes;
                line(std::string_view(ct->name), std::string_view(ecs::to_hex(ecs::serialize_authorable(*ct, comp))), rest);
            }
        }
        if (!kept) return;
        for (const std::string_view c : kept->components) line(c.substr(0, c.find('\t')), c.substr(c.find('\t') + 1), std::string_view());
    }

    // Per-sync working arrays (active entities this sync, in iteration
    // order). Members rather than locals so their capacity survives: at scene
    // scale, re-growing them every frame is its own cost.
    std::vector<ecs::Entity>       shadow;
    std::vector<scene::Transform*> oop_tf;
    std::vector<scene::Entity*>    oop_ent;     // parallel to oop_tf (for components)
    std::vector<Slot*>             slot_of;     // parallel to oop_tf
    // The previous sync's gathered transforms and their parents, index-aligned
    // with slot_of/parent_idx as that sync left them. See the reconcile and
    // parents passes: when this sync gathers the same list, both reuse them.
    std::vector<scene::Transform*> prev_tf;
    std::vector<scene::Transform*> oop_parent, prev_parent;
    std::vector<int>               parent_idx;  // -1 == root
    std::vector<glm::mat4>         local, world_mat;
    std::vector<char>              done;
    std::vector<int>               chain;
    std::vector<char>              needs_serial;   // sync.entities: 1 = original path
    size_t                         verify_cursor = 0;

    // Incremental transforms (see the local_trs pass). oop_stamp is parallel
    // to oop_tf: each Transform's ChangeStamp() as gathered. local/world_mat
    // above persist across syncs and hold the previous sync's complete result
    // when have_prev_matrices is set.
    std::vector<uint64_t>          oop_stamp;
    std::vector<uint64_t>          oop_cstamp;     // parallel to oop_tf: Entity::ContentStamp()
    std::vector<uint8_t>           created_at;     // parallel to oop_tf: slot made by this sync
    std::vector<Slot*>             prev_slot_of;   // last sync's slot_of (two-pointer reconcile)
    std::vector<scene::Transform*> removal_candidates;
    bool                           have_prev_mirror = false;   // last sync mirrored every entity
    std::vector<uint8_t>           wstate;         // 0 unknown, 1 world changed, 2 unchanged
    std::vector<uint32_t>          changed;        // indices whose world matrix is recomputed
    uint64_t                       prev_sync_begin = 0;
    bool                           have_prev_matrices = false;

    // G0 gameplay services, one per world. Ticked/flushed by tick_gameplay().
    ecs::GameplayEventBus event_bus;
    ecs::TimerManager     timer_mgr;
    ecs::SocialState      social_state;          // G10 parties/guilds/trades/leaderboard
    ecs::Entity           world_flags_entity = ecs::null_entity;   // holds WorldFlags
    float                 combat_accum = 0.0f;   // fixed 60 Hz accumulator for frame-data combat
    bool                  playing = false;       // as of the last update_gameplay()

    // The agents of a scene that name an enemy type take over what its file says now, also
    // those that are switched off.
    uint32_t types_followed = 0;                 // the reading of the types they have
    const scene::Scene* types_scene = nullptr;   // the scene that was
    void follow_types(const scene::Scene& of) {
        types_followed = ecs::definitions_version();
        types_scene    = &of;
        for (const auto& e : of.GetEntities())
            if (e && type_is_newer(*std::as_const(*e).GetNpcAgentComponent())) follow_type(*e->GetNpcAgentComponent());
    }
    // What their type gives them in the running game, once for each.
    void give_enemy_bodies() {
        auto& reg = world.registry();
        std::vector<std::pair<ecs::Entity, std::string>> fresh;
        for (const auto e : reg.view<ecs::NpcAgent, ShadowObject>(entt::exclude<ecs::EnemyBody>))
            if (const auto object = reg.get<ShadowObject>(e).value.lock())
                if (const auto& type = std::as_const(*object).GetNpcAgentComponent()->type; !type.empty()) fresh.emplace_back(e, type);
        for (const auto& [e, type] : fresh) {
            const ecs::EnemyDef* def = ecs::find_enemy(type);
            if (!def) spdlog::warn("[gameplay] there is no enemy type '{}': '{}' has only its own values", type, reg.get<ShadowObject>(e).value.lock()->GetName());
            ecs::give_enemy_body(world, e, def);
        }
    }
};

// TRS compose (defined below; forward-declared for draw_benchmark above the def).
static glm::mat4 compose_trs(const ecs::Transform& t);

const glm::mat4* EcsSceneBridge::world_matrix(
    const schizo::scene::Transform* tf) const {
    auto it = impl_->slots.find(const_cast<scene::Transform*>(tf));
    return it == impl_->slots.end() ? nullptr : &it->second.world;
}

ecs::World& EcsSceneBridge::world() { return impl_->world; }

void EcsSceneBridge::tick_gameplay(float dt) {
    // Delegates to the shared frame so the headless runner (gws run) ticks
    // exactly what play mode ticks. See engine/core/ecs/gameplay_tick.h.
    ecs::tick_all_gameplay(impl_->world, impl_->event_bus, impl_->timer_mgr,
                           impl_->combat_accum, dt);
}

void EcsSceneBridge::update_gameplay(bool playing, bool paused, float dt) {
    impl_->playing = playing;
    if (playing) {
        impl_->give_enemy_bodies();
        tick_gameplay(paused ? 0.0f : dt);
    } else {
        impl_->event_bus.flush();
    }
}

void EcsSceneBridge::clear_play() {
    ecs::clear_gameplay_run(impl_->world, impl_->event_bus, impl_->timer_mgr, impl_->combat_accum);
    ecs::ability_detail::ability_spread_state() = ecs::ability_detail::kAbilitySpreadStart;      // each Play scatters its shots the same way

    // Entities no object stands for. The flags' own is kept: the logic graph and a
    // saved game know it.
    auto& reg = impl_->world.registry();
    reg.clear<ecs::OutOfHarm>();
    std::vector<uint8_t> has_object;
    auto mark = [&](ecs::Entity e) {
        const auto at = static_cast<size_t>(entt::to_entity(e));
        if (at >= has_object.size()) has_object.resize(at + 1, 0);
        has_object[at] = 1;
    };
    for (const auto& [tf, sl] : impl_->slots) if (reg.valid(sl.entity)) mark(sl.entity);
    if (reg.valid(impl_->world_flags_entity)) mark(impl_->world_flags_entity);
    std::vector<ecs::Entity> alone;
    for (const auto e : reg.view<ecs::Entity>()) {
        const auto at = static_cast<size_t>(entt::to_entity(e));
        if (at >= has_object.size() || !has_object[at]) alone.push_back(e);
    }
    for (const auto e : alone) impl_->world.destroy(e);

    if (reg.valid(impl_->world_flags_entity))
        if (auto* wf = impl_->world.try_get<ecs::WorldFlags>(impl_->world_flags_entity)) *wf = ecs::WorldFlags{};
}

void EcsSceneBridge::number_anew(const std::shared_ptr<schizo::scene::Scene>& scene) {
    clear_play();
    sync_and_run(nullptr);        // the components of the objects wait
    impl_->world.clear();
    impl_->world.registry().storage<ecs::Entity>().clear();     // from 0 on again
    impl_->world_flags_entity = ecs::null_entity;
    sync_and_run(scene);
}

ecs::GameplayEventBus& EcsSceneBridge::events() { return impl_->event_bus; }
ecs::TimerManager&     EcsSceneBridge::timers() { return impl_->timer_mgr; }
ecs::SocialState&      EcsSceneBridge::social() { return impl_->social_state; }

int EcsSceneBridge::world_flag(const std::string& key) {
    if (impl_->world_flags_entity == ecs::null_entity ||
        !impl_->world.has<ecs::WorldFlags>(impl_->world_flags_entity))
        return 0;
    return ecs::world_flag(impl_->world.get<ecs::WorldFlags>(impl_->world_flags_entity), key);
}
void EcsSceneBridge::set_world_flag(const std::string& key, int value) {
    if (impl_->world_flags_entity == ecs::null_entity) {   // ensure the persistent holder
        impl_->world_flags_entity = impl_->world.create();
        impl_->world.add<ecs::WorldFlags>(impl_->world_flags_entity, ecs::WorldFlags{});
    } else if (!impl_->world.has<ecs::WorldFlags>(impl_->world_flags_entity)) {
        impl_->world.add<ecs::WorldFlags>(impl_->world_flags_entity, ecs::WorldFlags{});
    }
    ecs::set_world_flag(impl_->world.get<ecs::WorldFlags>(impl_->world_flags_entity), key, value);
}

uint32_t EcsSceneBridge::world_flags_holder() {
    if (impl_->world_flags_entity == ecs::null_entity || !impl_->world.valid(impl_->world_flags_entity)) {
        impl_->world_flags_entity = impl_->world.create();
        impl_->world.add<ecs::WorldFlags>(impl_->world_flags_entity, ecs::WorldFlags{});
    } else if (!impl_->world.has<ecs::WorldFlags>(impl_->world_flags_entity)) {
        impl_->world.add<ecs::WorldFlags>(impl_->world_flags_entity, ecs::WorldFlags{});
    }
    return static_cast<uint32_t>(impl_->world_flags_entity);
}

void EcsSceneBridge::seed_demo_content() {
    static bool seeded = false;
    if (seeded) return;
    seeded = true;
    using namespace ecs;
    { ItemDef d; d.id = "potion_hp"; d.name = "Health Potion"; d.kind = ItemKind::Consumable;
      d.max_stack = 10; d.weight = 0.1f; d.value = 15.0f; d.on_use.push_back(make_instant("Heal", "Health", +40.0f)); register_item(d); }
    { ItemDef d; d.id = "sword_iron"; d.name = "Iron Sword"; d.kind = ItemKind::Weapon;
      d.equip_slot = "weapon"; d.weight = 3.0f; d.value = 60.0f; d.modifiers.push_back({"AttackPower", 12.0f});
      d.affix_pool.push_back({"of Might", "AttackPower", 3.0f, 5.0f}); register_item(d); }
    { ItemDef d; d.id = "helm_set"; d.name = "Guardian Helm"; d.kind = ItemKind::Armor;
      d.equip_slot = "head"; d.weight = 2.0f; d.value = 40.0f; d.modifiers.push_back({"Armor", 5.0f}); d.set_id = "guardian"; register_item(d); }
    { ItemDef d; d.id = "chest_set"; d.name = "Guardian Chest"; d.kind = ItemKind::Armor;
      d.equip_slot = "chest"; d.weight = 6.0f; d.value = 80.0f; d.modifiers.push_back({"Armor", 10.0f}); d.set_id = "guardian"; register_item(d); }
    register_set_bonus({"guardian", 2, {{"Armor", 20.0f}}, {"set.guardian"}});

    // G5 demo materials + recipes so crafting/economy are testable.
    { ItemDef d; d.id = "iron_ore";  d.name = "Iron Ore";  d.kind = ItemKind::Material; d.max_stack = 50; d.weight = 0.5f; d.value = 3.0f;  register_item(d); }
    { ItemDef d; d.id = "iron_ingot"; d.name = "Iron Ingot"; d.kind = ItemKind::Material; d.max_stack = 50; d.weight = 0.6f; d.value = 8.0f; register_item(d); }
    register_recipe({"smelt_iron", "Smelt Iron Ingot", {{"iron_ore", 2}}, {{"iron_ingot", 1}}, "", "", ""});
    register_recipe({"forge_sword", "Forge Iron Sword", {{"iron_ingot", 3}}, {{"sword_iron", 1}}, "station.forge", "", ""});
    register_recipe({"melt_sword", "Melt Iron Sword", {{"sword_iron", 1}}, {{"iron_ingot", 1}}, "station.forge", "", ""});

    // G12 demo weapons (a hitscan rifle + a projectile launcher).
    { WeaponDef d; d.id = "rifle"; d.name = "Assault Rifle"; d.fire_mode = FireMode::Auto;
      d.damage = 18.0f; d.damage_type = "kinetic"; d.rpm = 600.0f; d.mag_size = 30; d.spread_deg = 0.8f; d.range = 120.0f;
      d.spread_bloom = 0.35f; d.spread_max = 5.0f; d.recoil_pitch = 0.6f; d.recoil_yaw = 0.35f; d.ads_fov_scale = 0.72f; d.ads_spread = 0.35f;
      d.muzzle_flash = true; d.tracer_every = 3; d.impact_size = 0.12f; register_weapon(d); }
    { WeaponDef d; d.id = "launcher"; d.name = "Rocket Launcher"; d.fire_mode = FireMode::Semi;
      d.damage = 90.0f; d.damage_type = "explosive"; d.rpm = 40.0f; d.mag_size = 1; d.projectile_speed = 30.0f; d.range = 150.0f; d.reload_time = 2.5f;
      d.recoil_pitch = 4.0f; d.recoil_yaw = 1.0f; d.ads_fov_scale = 0.8f; d.muzzle_flash = true; register_weapon(d); }

    // G13 demo vehicle + a simple square track.
    { VehicleDef d; d.id = "hatchback"; d.name = "Hatchback"; d.max_speed = 45.0f; d.accel = 16.0f;
      d.turn_rate = 100.0f; d.boost_mult = 1.6f; register_vehicle(d); }
    { RaceTrack t; t.id = "loop"; t.name = "Loop"; t.laps = 3; register_track(t); }

    // For a Machine: ore into ingots.
    register_recipe({"smelt", "Smelt", {{"iron_ore", 1}}, {{"iron_ingot", 1}}, "machine", "", "", 2.0f});
}

int EcsSceneBridge::load_gameplay_data(const std::string& dir) {
    std::vector<std::string> warnings;
    const int n = ecs::load_items_dir(dir, &warnings);
    for (const std::string& w : warnings) spdlog::warn("[gameplay] {}: {}", dir, w);
    if (const auto scene = impl_->scene.lock()) impl_->follow_types(*scene);
    return n;
}

bool EcsSceneBridge::make_gameplay_dummy(const scene::Transform* tf) {
    seed_demo_content();
    const uint32_t id = ecs_entity_id(tf);
    if (id == kNoEcsEntity) return false;
    using namespace ecs;
    World& w = impl_->world;
    const Entity e = static_cast<Entity>(id);

    AttributeSet attrs;
    attrs.define("Health", 100, 0, 100);
    attrs.define("Stamina", 100, 0, 100);
    attrs.define("Strength", 10, 0, 999);
    attrs.define("Vitality", 10, 0, 999);
    attrs.define("AttackPower", 0, 0, 999);
    attrs.define("Armor", 0, 0, 999);
    attrs.define("resist.fire", 0.25f, 0, 1);
    w.add<AttributeSet>(e, attrs);

    DerivedStats ds; ds.stats.push_back({"AttackPower", 0.0f, {{"Strength", 2.0f}}, false});
    w.add<DerivedStats>(e, ds);

    Regeneration rg; rg.entries.push_back({"Stamina", 15.0f}); rg.entries.push_back({"Health", 2.0f});
    w.add<Regeneration>(e, rg);

    Progression prog; prog.curve = {100.0f, 0.0f, 0.0f}; prog.points_per_level = 1; prog.skill_points = 3;
    prog.per_level_growth.push_back({"Strength", 1.0f});
    w.add<Progression>(e, prog);

    SkillTree tree;
    tree.nodes.push_back({"might1", "Might I",  1, {},         {{"Strength", 5.0f}}, {}});
    tree.nodes.push_back({"might2", "Might II", 2, {"might1"}, {{"Strength", 5.0f}}, {"ability.power_strike"}});
    w.add<SkillTree>(e, tree);
    w.add<UnlockedSkills>(e, UnlockedSkills{});

    GameplayTags tags; tags.add("faction.player");
    w.add<GameplayTags>(e, tags);

    StateMachine sm;
    sm.states = { {"idle", {"state.idle"}, 0.0f, ""}, {"move", {"state.move"}, 0.0f, ""},
                  {"dodge", {"state.dodge", "state.iframe"}, 0.4f, "dodge.end"}, {"dead", {"state.dead"}, 0.0f, ""} };
    sm.transitions = { {"idle", "move", "input.move", {}, {}}, {"move", "idle", "input.stop", {}, {}},
                       {"", "dodge", "input.dodge", {}, {"state.dodge"}}, {"dodge", "idle", "dodge.end", {}, {}},
                       {"", "dead", "died", {}, {}} };
    sm.initial = "idle";
    w.add<StateMachine>(e, sm);

    CombatActor ca; ca.damage_type = "physical";
    w.add<CombatActor>(e, ca);

    AbilitySet abil;
    Ability dash; dash.name = "Dash"; dash.cost_attribute = "Stamina"; dash.cost = 30.0f; dash.cooldown = 3.0f;
    { GameplayEffect fx; fx.name = "Dashing"; fx.duration_type = EffectDurationType::Duration;
      fx.duration = 0.3f; fx.granted_tags = {"state.dashing"}; dash.effects_self.push_back(fx); }
    abil.abilities.push_back({dash, 0.0f});
    w.add<AbilitySet>(e, abil);

    Inventory inv; inv.max_slots = 20;
    inventory_add(inv, ItemInstance{"potion_hp", 5, 0, {}});
    inventory_add(inv, ItemInstance{"sword_iron", 1, 0, {}});
    inventory_add(inv, ItemInstance{"helm_set", 1, 0, {}});
    inventory_add(inv, ItemInstance{"chest_set", 1, 0, {}});
    w.add<Inventory>(e, inv);
    w.add<Equipment>(e, Equipment{});

    recompute_derived(w, e);
    return true;
}

uint32_t EcsSceneBridge::ecs_entity_id(const schizo::scene::Transform* tf) const {
    auto it = impl_->slots.find(const_cast<scene::Transform*>(tf));
    if (it == impl_->slots.end()) return kNoEcsEntity;
    return entt::to_integral(it->second.entity);
}

std::shared_ptr<scene::Scene> EcsSceneBridge::scene() const { return impl_->scene.lock(); }

std::shared_ptr<scene::Entity> EcsSceneBridge::object_of(uint32_t ecs_id) const {
    const auto e = static_cast<ecs::Entity>(ecs_id);
    const auto* its = impl_->world.valid(e) ? impl_->world.try_get<ShadowObject>(e) : nullptr;
    const auto object = its ? its->value.lock() : nullptr;
    const auto scene  = object ? impl_->scene.lock() : nullptr;
    if (!scene) return nullptr;
    auto there = scene->GetEntityById(object->GetId());      // (deleted, but undo still has it: no)
    return there == object ? there : nullptr;
}

EcsSceneBridge::Place EcsSceneBridge::components_of(const schizo::scene::Entity& object, bool make) {
    const Place at = impl_->find(object.GetTransform());
    if (at.world == &impl_->world) return at;
    // Deleted, or its scene is closed: undo must not write to it unseen.
    const auto scene = impl_->scene.lock();
    if (!scene || scene->GetEntityById(object.GetId()).get() != &object) return {};
    if (at || !make) return at;
    auto* tf = const_cast<scene::Transform*>(object.GetTransform());
    return {&impl_->waiting_world, entt::to_integral(impl_->waiting_place(tf, object.weak_from_this()).entity)};
}

size_t EcsSceneBridge::waiting_count() const { return impl_->waiting.size(); }

// Generic reflection-driven component (de)serialization lives in
// ecs/component_serialize.h (shared with prefabs); used via ecs:: below.

bool EcsSceneBridge::save_gameplay(
    const std::shared_ptr<schizo::scene::Scene>& scene, const std::string& path, bool for_play) {
    if (!scene) return false;
    std::ofstream out(scene::disk_path(path), std::ios::trunc);
    if (!out) return false;
    write_gameplay(out, scene, for_play);
    out.close();
    return !out.fail();
}

void EcsSceneBridge::write_gameplay(
    std::ostream& out, const std::shared_ptr<schizo::scene::Scene>& scene, bool for_play) {
    if (!scene) return;
    if (for_play) out << "# Play's snapshot: gameplay components by object number\n";
    else          out << "# The gameplay components of a scene's objects, by their permanent ID\nGAMEPLAY_VERSION=" << SceneSerializer::kSceneFormat << "\n";
    const auto types = impl_->types_in_use();
    for (const auto& e : scene->GetEntities()) {
        if (!e) continue;
        bool header = false;
        impl_->each_line(*e, types, for_play ? nullptr : e->GetKeptText(), [&](std::string_view name, std::string_view bytes, std::string_view rest) {
            if (!header) {
                if (for_play) out << "ENTITY @" << e->GetId() << "\n";
                else          out << "OBJECT " << gws::assets::permanent_id_text(e->EnsurePermanentId()) << (e->IsSwitchedOn() ? "\n" : " off\n");
                header = true;
            }
            out << name << '\t' << bytes << rest << "\n";
        });
    }
}

std::vector<std::string> EcsSceneBridge::components(const schizo::scene::Entity& object) {
    std::vector<std::string> lines;
    impl_->each_line(object, impl_->types_in_use(), object.GetKeptText(),
                     [&](std::string_view name, std::string_view bytes, std::string_view rest) {
                         std::string& line = lines.emplace_back(name);
                         line += '\t';
                         line += bytes;
                         line += rest;
                     });
    return lines;
}

void EcsSceneBridge::put_component(schizo::scene::Entity& object, const std::string& line, bool keep) {
    const size_t tab = line.find('\t');
    if (tab == std::string::npos) return;
    const std::string name = line.substr(0, tab);
    const ecs::AuthorableComponent* ct = ecs::find_authorable(name.c_str());
    const Place at = ct ? components_of(object, /*make=*/true) : Place{};
    if (!at) {
        if (!keep) return;
        auto& kept = object.KeepText().components;
        std::erase_if(kept, [&](const std::string& c) { return c.compare(0, tab + 1, line, 0, tab + 1) == 0; });
        kept.push_back(line);
        return;
    }
    const ecs::Entity ee = static_cast<ecs::Entity>(at.entity);
    ct->add(*at.world, ee);       // default-construct, then overwrite from bytes
    void* comp = ct->get(*at.world, ee);
    if (!comp) return;
    const std::vector<uint8_t> bytes = ecs::from_hex(line.substr(tab + 1));
    ecs::deserialize_authorable(*ct, comp, bytes.data(), bytes.size());
    if (!keep) return;
    // A newer version puts a new field behind the ones we know.
    const std::vector<uint8_t> known = ecs::serialize_authorable(*ct, comp);
    if (bytes.size() > known.size() && std::equal(known.begin(), known.end(), bytes.begin()))
        object.KeepText().component_ends.emplace_back(name, ecs::to_hex({bytes.begin() + static_cast<std::ptrdiff_t>(known.size()), bytes.end()}));
}

void EcsSceneBridge::give(const std::vector<Components>& all, bool copies) {
    for (const auto& [object, lines] : all)
        for (const std::string& line : lines) put_component(*object, line, /*keep=*/true);
    if (!copies) return;

    // A saved game finds an object by its Save Id, so a copy needs another one. A copy
    // that was made in Play gets none: loading that game later would bring back its
    // components without the object.
    uint64_t last = 0;
    for (const auto& c : all) {
        const Place at = components_of(*c.object);
        const ecs::Entity ee = static_cast<ecs::Entity>(at.entity);
        if (!at || !at.world->has<ecs::SaveId>(ee)) continue;
        if (impl_->playing) { at.world->remove<ecs::SaveId>(ee); continue; }
        if (last == 0) {
            last = ecs::kSaveKeyPlayer;      // up to there they are the engine's
            for (ecs::World* w : {&impl_->world, &impl_->waiting_world})
                w->each<ecs::SaveId>([&](ecs::Entity, ecs::SaveId& id) { last = std::max(last, id.value); });
        }
        at.world->get<ecs::SaveId>(ee).value = ++last;
    }
}

bool EcsSceneBridge::load_gameplay(
    const std::shared_ptr<schizo::scene::Scene>& scene, const std::string& path) {
    if (!scene) return false;
    // What the scene file itself has: 0.9.49 put it there when a prefab of a newer
    // version was placed, as lines it did not know.
    std::vector<Components> in_scene;
    for (const auto& e : scene->GetEntities())
        if (auto* kept = e ? e->GetKeptText() : nullptr; kept && !kept->components.empty())
            in_scene.push_back({e, std::exchange(kept->components, {})});
    std::ifstream in(scene::disk_path(path));
    if (!in && in_scene.empty()) return true;   // nothing to restore (not an error)
    sync_and_run(scene);              // create ECS entities for the freshly-loaded scene
    const auto& ents = scene->GetEntities();
    // Only what the file says. Stop loads over what Play left: an enemy that
    // died in Play has the tag state.dead, and an effect still running would
    // take its bonus off the value from before Play.
    auto old = impl_->types_in_use();
    for (const auto& u : unsaved_components())
        if (u.from_play && impl_->in_use(u.type)) old.push_back(&u.type);
    for (const auto& e : ents) {
        if (!e) continue;
        const Place at = impl_->find(e->GetTransform());
        if (!at) continue;
        for (const auto* ct : old) ct->remove(*at.world, static_cast<ecs::Entity>(at.entity));
    }
    give(in_scene, /*copies=*/false);
    std::string line;
    scene::Entity* object = nullptr;
    bool ours = false;              // a file of format 2: what it says and we do not know is kept
    while (scene::read_line(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        if (line.compare(0, 7, "OBJECT ") == 0) {
            object = scene->GetEntityByPermanentId(gws::assets::read_permanent_id(line.substr(7))).get();
            ours = true;
            if (!object) spdlog::warn("[gameplay] {}: {} is not in the scene, its components are left out", path, line);
            else if (auto* kept = object->GetKeptText()) kept->component_ends.clear();
            continue;
        }
        if (line.compare(0, 7, "ENTITY ") == 0) {      // up to 0.9.48: by its place in the scene
            ours = false;
            const char* key = line.c_str() + 7;
            if (*key == '@') {      // Play's snapshot; an object Play destroyed is not there
                object = scene->GetEntityById(static_cast<uint32_t>(std::strtoul(key + 1, nullptr, 10))).get();
            } else {
                const int idx = std::atoi(key);
                object = idx >= 0 && idx < static_cast<int>(ents.size()) ? ents[idx].get() : nullptr;
            }
            continue;
        }
        if (object) put_component(*object, line, /*keep=*/ours);
    }
    return true;
}

bool EcsSceneBridge::snapshot_selfcheck(
    size_t& out_bytes, size_t& out_reloaded_entities) const {
    ecs::World& world = impl_->world;

    std::vector<uint8_t> buf;
    gws::serialize::BinaryWriter w(buf);
    ecs::save_world<ecs::Transform, ecs::LocalToWorld,
                    ecs::Velocity, ecs::Name>(w, world);
    out_bytes = buf.size();

    ecs::World tmp;
    gws::serialize::BinaryReader r(buf.data(), buf.size());
    const bool ok = ecs::load_world<ecs::Transform, ecs::LocalToWorld,
                                    ecs::Velocity, ecs::Name>(r, tmp);
    out_reloaded_entities = tmp.count<ecs::Transform>();

    return ok
        && tmp.count<ecs::Transform>()    == world.count<ecs::Transform>()
        && tmp.count<ecs::LocalToWorld>() == world.count<ecs::LocalToWorld>();
}

size_t EcsSceneBridge::collect_scene_draws(double& out_ms) const {
    std::vector<ecs::DrawRecord> draws;
    const auto t0 = std::chrono::steady_clock::now();
    const size_t n = ecs::collect_draws(impl_->world, draws);
    out_ms = std::chrono::duration<double, std::milli>(
                 std::chrono::steady_clock::now() - t0).count();
    return n;
}

size_t EcsSceneBridge::draw_benchmark(size_t n, double& out_ms) {
    ecs::World w;
    for (size_t i = 0; i < n; ++i) {
        ecs::Entity e = w.create();
        ecs::Transform t;
        t.position = {static_cast<float>(i % 1000),
                      static_cast<float>((i / 1000) % 1000), 0.0f};
        w.add<ecs::Transform>(e, t);
        w.add<ecs::LocalToWorld>(e, ecs::LocalToWorld{compose_trs(t)});
        ecs::MeshRenderer mr;
        mr.mesh     = (i % 8) + 1;
        mr.material = static_cast<int32_t>(i % 4);
        w.add<ecs::MeshRenderer>(e, mr);
    }
    std::vector<ecs::DrawRecord> draws;
    const auto t0 = std::chrono::steady_clock::now();
    const size_t got = ecs::collect_draws(w, draws);
    out_ms = std::chrono::duration<double, std::milli>(
                 std::chrono::steady_clock::now() - t0).count();
    return got;
}

EcsSceneBridge::EcsSceneBridge() : impl_(std::make_unique<Impl>()) {
    // ONE registration entry point, shared with tools/gameplay_check and the
    // generated component reference (tools/docgen). The list used to be
    // duplicated here and in gameplay_check, so a new module could silently
    // be missing from one of them. See engine/core/ecs/register_all.h.
    ecs::register_all_components();

    // G6: route every gameplay event into quest progress (deferred flush = safe).
    impl_->event_bus.subscribe("*", [impl = impl_.get()](const ecs::GameplayEvent& ev) {
        ecs::advance_quests(impl->world, ev, &impl->event_bus);
        ecs::boards_hear(impl->social_state, ev);
    });
    // G16: a gunshot is loud — alert guards within earshot of the shooter.
    impl_->event_bus.subscribe("weapon.fire", [impl = impl_.get()](const ecs::GameplayEvent& ev) {
        if (const auto* t = impl->world.try_get<ecs::Transform>(ev.instigator))
            ecs::emit_noise(impl->world, t->position, 25.0f, &impl->event_bus, ev.instigator);
    });
}

EcsSceneBridge::~EcsSceneBridge() = default;

// TRS compose — how a flat LocalToWorld system turns a Transform into its
// LOCAL matrix (the world matrix for a root; combined with parents below).
static glm::mat4 compose_trs(const ecs::Transform& t) {
    glm::mat4 m = glm::translate(glm::mat4(1.0f), t.position);
    m = m * glm::mat4_cast(t.rotation);
    m = glm::scale(m, t.scale);
    return m;
}

void EcsSceneBridge::sync_and_run(
    const std::shared_ptr<schizo::scene::Scene>& scene) {

    entity_count_ = matrices_written_ = checked_ = verified_ = 0;
    created_ = reused_ = destroyed_ = 0;
    if (scene && (impl_->types_followed != ecs::definitions_version() || impl_->types_scene != scene.get())) impl_->follow_types(*scene);

    // Nothing at all has changed since the last sync began: no object and no transform has
    // been stamped, none came, went, or hangs elsewhere, and none is moved from the ECS.
    // Then everything here is as it was, and nobody has to look at a single object.
    // (The switches that force or check something want the long way.)
    const Impl::Seen now = scene ? Impl::Seen{scene.get(), scene->EntityListVersion(), scene::detail::component_set_generation(),
                                              scene::detail::hierarchy_generation(), scene::Transform::ChangeStampCounter()} : Impl::Seen{};
    const bool long_way = ::gws::live::on(::gws::live::EcsVerifyAll) || ::gws::live::on(::gws::live::EcsFullReconcile) ||
                          ::gws::live::on(::gws::live::EcsFullMirror) || ::gws::live::on(::gws::live::EcsFullTransforms);
    if (scene && impl_->still && now == impl_->seen && !long_way && impl_->scene.lock() == scene &&
        impl_->world.registry().storage<ecs::EcsAuthoritative>().empty()) {
        entity_count_ = reused_ = impl_->shadow.size();
        return;
    }
    impl_->seen  = now;
    impl_->still = false;

    impl_->scene = scene;
    auto& world        = impl_->world;
    auto& slots        = impl_->slots;
    auto& shadow       = impl_->shadow;
    auto& oop_tf       = impl_->oop_tf;
    auto& oop_stamp    = impl_->oop_stamp;
    // Any Transform stamped from here on counts as changed at the next sync.
    const uint64_t sync_begin = scene::Transform::ChangeStampCounter();
    auto& oop_ent      = impl_->oop_ent;
    auto& slot_of      = impl_->slot_of;
    auto& parent_idx   = impl_->parent_idx;
    const uint64_t stamp = ++impl_->sync_stamp;

    // One profiler zone per pass, back to back. This runs over every entity in
    // the scene every frame, so it is where scene size turns into milliseconds
    // -- at 20k entities it was a third of a 100 ms frame -- and a single zone
    // around the whole call could not say which pass. The passes share locals,
    // so scoped blocks do not fit; an optional zone that is reset and
    // re-emplaced gives each pass exactly its own span.
    std::optional<gws::profile::ScopedZone> lap;
    auto next = [&](const char* t) { lap.reset(); lap.emplace(t); };
    next("sync.clear");
    shadow.clear();
    std::swap(impl_->prev_tf, oop_tf);               // last sync's list, kept
    std::swap(impl_->prev_parent, impl_->oop_parent);
    oop_tf.clear();
    oop_ent.clear();
    oop_stamp.clear();
    impl_->oop_cstamp.clear();
    impl_->oop_parent.clear();
    if (!scene) {
        impl_->have_prev_matrices = false;
        impl_->have_prev_mirror   = false;
        // Scene gone: tear down all persistent shadow entities.
        for (auto& kv : slots) impl_->close_slot(kv.second, kv.first);
        destroyed_ = slots.size();
        slots.clear();
        impl_->prev_tf.clear();      // nothing from before may be reused
        impl_->prev_parent.clear();
        return;
    }

    next("sync.gather");
    // --- Pass 1: gather active entities (active-in-hierarchy implies every
    // ancestor is also active, so the parent map below resolves for non-roots).
    //
    // Each entity's reads (active up the hierarchy, its transform, parent and
    // change stamps) are a few cache misses on a large scattered object, so
    // they go wide into index-aligned scratch; a serial pass then compacts the
    // active ones in scene order. Serial, this loop was ~0.5-1.5 ms at 20k.
    {
        const auto& ents = scene->GetEntities();
        const size_t ne = ents.size();
        struct Gathered {
            scene::Entity*    ent;
            scene::Transform* tf;
            scene::Transform* parent;
            uint64_t          tstamp, cstamp;
        };
        static std::vector<Gathered> g;   // persistent scratch
        g.resize(ne);
        auto read = [&](size_t i) {
            Gathered& r = g[i];
            r.ent = nullptr;
            const auto& ent = ents[i];
            if (!ent || !ent->IsActiveInHierarchy()) return;
            scene::Transform* tf = ent->GetTransform();
            if (!tf) return;
            r.ent    = ent.get();
            r.tf     = tf;
            r.parent = tf->GetParent();
            r.tstamp = tf->ChangeStamp();
            r.cstamp = ent->ContentStamp();
        };
        auto& gjs = gws::jobs::JobSystem::instance();
        if (gjs.initialized() && ne >= kParallelMirrorMin)
            gjs.parallel_for(0, ne, [&read](size_t i) { read(i); });
        else
            for (size_t i = 0; i < ne; ++i) read(i);
        for (size_t i = 0; i < ne; ++i) {
            const Gathered& r = g[i];
            if (!r.ent) continue;
            oop_tf.push_back(r.tf);
            oop_ent.push_back(r.ent);
            impl_->oop_parent.push_back(r.parent);
            oop_stamp.push_back(r.tstamp);
            impl_->oop_cstamp.push_back(r.cstamp);
        }
    }

    next("sync.reconcile");
    // --- Pass 2: reconcile the persistent slots. Create entities for new
    // transforms, reuse the rest (keeping their identity + components across
    // frames), destroy the ones no longer active. One lookup per entity, and
    // in steady state no allocation.
    //
    // Unless nothing changed shape. If this sync gathered exactly the same
    // transforms in the same order as the last one, every slot_of pointer,
    // index and entity from the last sync is still right: slots are only
    // erased by the sweep below, and that sweep never erases a slot the last
    // sync used. So the per-entity lookup -- a scattered cache miss for every
    // entity, every frame, ~1 ms at 20k -- is skipped. Stamps go stale while
    // nothing changes, which is safe: the next sync that does change something
    // stamps every active slot, so anything stale still sweeps.
    const bool same_list = impl_->prev_tf.size() == oop_tf.size() &&
                           slots.size() == oop_tf.size() &&
                           std::equal(oop_tf.begin(), oop_tf.end(), impl_->prev_tf.begin());
    auto& created_at = impl_->created_at;   // 1 = slot made by this sync
    created_at.assign(oop_tf.size(), 0);
    const bool force_full_reconcile = ::gws::live::on(::gws::live::EcsFullReconcile);
    bool reconciled = false;
    if (same_list) {
        reused_ = oop_tf.size();
        reconciled = true;
    } else if (!force_full_reconcile && impl_->have_prev_mirror && !impl_->prev_tf.empty() &&
               slot_of.size() == impl_->prev_tf.size()) {
        // The list changed -- something spawned, despawned, (de)activated --
        // but almost always only a little. Walk it against last sync's list:
        // a run that matches reuses last sync's slot pointer with no lookup.
        // A mismatch costs one lookup; a reused slot still carries its index
        // from the last sync, which resynchronises the walk. Last-sync entries
        // walked past are the only removal candidates, so the whole table is
        // no longer swept. Every lookup used to run for every entity on such a
        // frame (~1.4-1.9 ms at 20k), plus the sweep.
        auto& prev_slot = impl_->prev_slot_of;
        prev_slot.swap(slot_of);
        const auto& ptf = impl_->prev_tf;
        auto& cand = impl_->removal_candidates;
        cand.clear();
        slot_of.resize(oop_tf.size());
        size_t j = 0;
        for (size_t i = 0; i < oop_tf.size(); ++i) {
            if (j < ptf.size() && oop_tf[i] == ptf[j]) {
                slot_of[i] = prev_slot[j++];
                ++reused_;
                continue;
            }
            auto [it, inserted] = slots.try_emplace(oop_tf[i]);
            Impl::Slot& sl = it->second;
            if (inserted) {
                impl_->open_slot(sl, oop_tf[i], oop_ent[i]);
                created_at[i] = 1;
                ++created_;
            } else {
                ++reused_;
                const size_t k = static_cast<size_t>(sl.index);   // its place last sync
                if (sl.index >= 0 && k < ptf.size() && k >= j && ptf[k] == oop_tf[i]) {
                    for (size_t m = j; m < k; ++m) cand.push_back(ptf[m]);
                    j = k + 1;
                }
            }
            slot_of[i] = &sl;
        }
        for (; j < ptf.size(); ++j) cand.push_back(ptf[j]);
        // Index and stamp every active slot (the same-list path leaves them
        // as the last sync that changed something set them). Scattered writes,
        // so wide.
        {
            auto mark = [&](size_t i) {
                slot_of[i]->index = static_cast<int>(i);
                slot_of[i]->stamp = stamp;
                oop_tf[i]->SetMirrorIndex(static_cast<int>(i));
            };
            auto& rjs = gws::jobs::JobSystem::instance();
            if (rjs.initialized() && oop_tf.size() >= kParallelMirrorMin)
                rjs.parallel_for(0, oop_tf.size(), [&mark](size_t i) { mark(i); });
            else
                for (size_t i = 0; i < oop_tf.size(); ++i) mark(i);
        }
        // A candidate seen anywhere in this sync's list (it moved) is stamped.
        for (scene::Transform* key : cand) {
            auto it = slots.find(key);
            if (it != slots.end() && it->second.stamp != stamp) {
                impl_->close_slot(it->second, key);
                slots.erase(it);
                ++destroyed_;
            }
        }
        reconciled = true;
    }
    if (!reconciled) {
    slot_of.resize(oop_tf.size());
    for (size_t i = 0; i < oop_tf.size(); ++i) {
        auto [it, inserted] = slots.try_emplace(oop_tf[i]);
        Impl::Slot& sl = it->second;
        if (inserted) {
            impl_->open_slot(sl, oop_tf[i], oop_ent[i]);
            created_at[i] = 1;
            ++created_;
        } else {
            ++reused_;
        }
        sl.index   = static_cast<int>(i);
        sl.stamp   = stamp;
        slot_of[i] = &sl;
        oop_tf[i]->SetMirrorIndex(static_cast<int>(i));
    }
    }
    // Every active transform now has a slot stamped this sync, so a stale slot
    // exists exactly when there are more slots than active transforms. Only
    // then is the table walked -- not every frame, which is what the old
    // per-frame "build a map, diff it against the other map" did.
    if (slots.size() != oop_tf.size()) {
        for (auto it = slots.begin(); it != slots.end();) {
            if (it->second.stamp != stamp) {
                impl_->close_slot(it->second, it->first);
                it = slots.erase(it);
                ++destroyed_;
            } else {
                ++it;
            }
        }
    }

    next("sync.entities");
    // Two passes. The first mirrors, on the job system, every entity whose ECS
    // components all exist already -- in a scene that is not changing shape,
    // all of them -- by overwriting them in place (see mirror_in_place). It is
    // worth it because this loop is memory-bound: each entity is a cache miss
    // on the Entity, its component list and every component, and more cores
    // keep more of those misses in flight. At 20k entities it was ~7 ms on one
    // thread.
    //
    // The second pass is the original code, run for whatever the first could
    // not do: authoritative entities, components the ECS does not have yet,
    // removals. With few entities the first goes over all of them by itself, in every
    // frame: that costs next to nothing, and what the ECS side wrote where the scene
    // decides is put right again. (What the second pass touches counts as moved.)
    shadow.resize(oop_tf.size());
    auto& serial = impl_->needs_serial;
    serial.assign(oop_tf.size(), 1);
    {
        auto& js = gws::jobs::JobSystem::instance();
        MirrorPools pools = MirrorPools::fetch(world.registry());
        // Change-driven: with the same entities as last sync (which
        // mirrored all of them), an entity whose Transform and content
        // stamps both predate that sync already has exactly these values
        // in the ECS -- nothing that could change them has run. It is
        // skipped without touching its components: at 20k entities the
        // per-entity misses are the whole cost of this pass. ECS-
        // authoritative entities always take the serial path.
        const bool force_full_mirror = ::gws::live::on(::gws::live::EcsFullMirror);
        // Per entity, so a frame where the list changed still skips every
        // entity that kept its slot: a reused slot was mirrored by the
        // last sync, and its ECS entity and components persisted.
        const bool may_skip = !force_full_mirror && impl_->have_prev_mirror && oop_tf.size() >= kParallelMirrorMin &&
                              impl_->oop_cstamp.size() == oop_tf.size();
        const uint64_t since = impl_->prev_sync_begin;
        const auto& cst = impl_->oop_cstamp;
        auto in_place = [&](size_t i) {
            const ecs::Entity e = slot_of[i]->entity;
            shadow[i] = e;
            if (may_skip && !created_at[i] && oop_stamp[i] < since && cst[i] < since &&
                !pools.authoritative.contains(e)) {
                serial[i] = 0;
                return;
            }
            serial[i] = mirror_in_place(pools, e, oop_ent[i], oop_tf[i]) ? 0 : 1;
        };
        if (js.initialized() && oop_tf.size() >= kParallelMirrorMin)
            js.parallel_for(0, oop_tf.size(), [&in_place](size_t i) { in_place(i); });
        else
            for (size_t i = 0; i < oop_tf.size(); ++i) in_place(i);
    }
    for (size_t i = 0; i < oop_tf.size(); ++i) {
        if (!serial[i]) continue;
        scene::Transform* tf = oop_tf[i];
        const ecs::Entity e = slot_of[i]->entity;
        // Transform sync. Normally OOP -> ECS: the scene is authoritative and
        // the ECS is a per-frame mirror.
        //
        // An entity tagged EcsAuthoritative syncs the OTHER WAY (Phase 3.6).
        // Without that, an ECS system writing a Transform has its work
        // overwritten here before anything can see it, which is precisely why
        // gameplay cannot move anything without going through the OOP scene.
        // Per-entity rather than a global switch: flipping everything at once
        // would change the gizmo, physics, playback and serialization in one
        // step, and a half-finished authority flip leaves the editor subtly
        // wrong rather than obviously broken.
        if (world.has<ecs::EcsAuthoritative>(e) && world.has<ecs::Transform>(e)) {
            const auto& t = *world.try_get<ecs::Transform>(e);
            // Write back only on a real difference. Unconditional writes would
            // dirty the scene every frame and defeat the editor's
            // unsaved-changes tracking.
            if (t.position != tf->GetLocalPosition()) tf->SetLocalPosition(t.position);
            if (t.rotation != tf->GetLocalRotation()) tf->SetLocalRotation(t.rotation);
            if (t.scale    != tf->GetLocalScale())    tf->SetLocalScale(t.scale);
        } else {
            ecs::Transform t;
            t.position = tf->GetLocalPosition();
            t.rotation = tf->GetLocalRotation();
            t.scale    = tf->GetLocalScale();
            world.add<ecs::Transform>(e, t);  // emplace_or_replace
        }
        // ---- every OTHER component kind, both directions (3.6) ----------
        //
        // Four of thirteen kinds used to reach the ECS. A gameplay system could
        // not see a light, could not tell whether an entity had a collider, and
        // could not read a camera's FOV -- so gameplay had to be written
        // against the editor's object model instead. This closes that.
        //
        // Same rule as Transform: tagged entities flow ECS -> OOP, everything
        // else keeps the existing OOP -> ECS direction, so nothing that works
        // today changes behaviour.
        sync_scene_components(world, e, oop_ent[i],
                              world.has<ecs::EcsAuthoritative>(e));

        shadow[i] = e;

        // Mirror the OOP entity's drawable info into an ECS MeshRenderer so the
        // scene's drawables live in the ECS (Stage 1.4) and collect_draws()
        // runs on the real scene. Non-authoritative: rendering still uses the
        // OOP path; this proves the data-oriented draw hand-off on real data.
        ecs::MeshRenderer mr;
        const bool drawable = mesh_renderer_of(oop_ent[i], mr);
        if (drawable) world.add<ecs::MeshRenderer>(e, mr);
        else if (world.has<ecs::MeshRenderer>(e)) world.remove<ecs::MeshRenderer>(e);
    }
    entity_count_ = shadow.size();
    impl_->have_prev_mirror = true;

    next("sync.parents");
    // --- Pass 3: wire parents (resolve OOP parent -> shadow index / entity).
    //
    // With the same list as last sync, an entity whose parent pointer is also
    // unchanged keeps last sync's parent_idx and ShadowParent -- indices and
    // entities are the same, so the resolution would come out the same. Only
    // a re-parented entity is resolved again. The parent pointers were read in
    // the gather pass, while each entity was already in cache.
    const auto& opar = impl_->oop_parent;
    const auto& ppar = impl_->prev_parent;
    const bool reuse_parents = same_list && ppar.size() == opar.size() &&
                               parent_idx.size() == opar.size();
    if (!reuse_parents) parent_idx.assign(shadow.size(), -1);
    for (size_t i = 0; i < shadow.size(); ++i) {
        scene::Transform* p = opar[i];
        if (reuse_parents && p == ppar[i]) continue;
        parent_idx[i] = -1;
        if (!p) continue;
        // The parent's index from its Transform, checked against this sync's
        // list before it is trusted; a hash lookup only when the hint is stale.
        // After a list change every child used to hash its parent.
        int k = p->MirrorIndex();
        if (k < 0 || static_cast<size_t>(k) >= oop_tf.size() || oop_tf[k] != p) {
            auto it = slots.find(p);   // every remaining slot is active this sync
            k = (it != slots.end()) ? it->second.index : -1;
        }
        if (k >= 0) {
            parent_idx[i] = k;
            auto& sp = world.get<ShadowParent>(shadow[i]);
            if (sp.value != shadow[k]) sp.value = shadow[k];
        }
    }

    // ---- Transforms: incremental when the scene kept its shape ----------
    //
    // Recomputing every entity's local and world matrix every frame is what a
    // static scene paid for nothing: ~1 ms at 20k entities. When this sync has
    // the same entities in the same order with the same parents as the last
    // one (reuse_parents), and the last one left a complete result, only the
    // transforms stamped since the last sync began -- plus any entity on the
    // serial path (ECS-authoritative write-back, new components) -- get a new
    // local matrix; "world changed" then propagates from parent to child, and
    // only those chains are multiplied and published. Everything else keeps
    // last sync's matrices, which were computed from the same inputs.
    //
    // GWS_ECS_FULL_TRANSFORMS=1 forces the full path (A/B, bisecting). The
    // verify pass below compares the result with the scene's own matrices
    // every frame for a rotating slice (GWS_ECS_VERIFY_ALL=1: all of them).
    const bool force_full_tf = ::gws::live::on(::gws::live::EcsFullTransforms);
    // Every world matrix (re)computed by this sync is marked with one stamp
    // on its Transform, for world-space caches downstream (the draw list). It
    // is taken only when there is one: while nothing changes at all the counter
    // stands still, and who remembered it need not look at a single object.
    //
    // Also across a change of the list itself: every slot keeps its own local
    // and world matrix, so after entities were added, removed or shifted the
    // index-aligned arrays are gathered back from the slots (below) and only
    // the new slots, the stamped transforms and their descendants are redone.
    const bool incremental = !force_full_tf && impl_->have_prev_matrices &&
                             oop_stamp.size() == shadow.size();
    if (!incremental) {
        next("sync.local_trs");
        // --- System phase A (PARALLEL): LocalToWorld.value = local matrix.
        ecs::parallel_each<ecs::Transform, ecs::LocalToWorld>(
            world, [](ecs::Entity, ecs::Transform& t, ecs::LocalToWorld& l) {
                l.value = compose_trs(t);
            });

        next("sync.hierarchy");
        // --- System phase B (hierarchy resolve): world = parent_world * local.
        // Dependency-ordered, so serial with memoisation here; the real engine
        // parallelises this by depth-wave (noted for step 2). Reads the local
        // matrices written above, writes world matrices back into LocalToWorld.
        //
        // The scratch arrays persist in Impl. This allocated three scene-sized
        // vectors per sync plus a fresh chain vector PER ENTITY -- 20k heap
        // allocations a frame at 20k entities to walk, usually, a chain of one.
        auto& local     = impl_->local;
        auto& world_mat = impl_->world_mat;
        auto& done      = impl_->done;
        auto& chain     = impl_->chain;
        auto& ltw_pool = world.registry().storage<ecs::LocalToWorld>();   // fetched once
        local.resize(shadow.size());
        for (size_t i = 0; i < shadow.size(); ++i)
            local[i] = ltw_pool.get(shadow[i]).value;

        world_mat.resize(shadow.size());
        done.assign(shadow.size(), 0);
        // Iterative resolve up the parent chain (no recursion depth limit risk).
        for (size_t i = 0; i < shadow.size(); ++i) {
            if (done[i]) continue;
            // Walk up to the highest unresolved ancestor, recording the chain.
            chain.clear();
            int cur = static_cast<int>(i);
            // Bounded: a chain longer than the entity count can only be a parent
            // cycle, and an unbounded walk around one never ends -- the editor
            // hangs with no error. A cycle cannot come from a well-formed scene,
            // but a bug that corrupts parent_idx (or a scene that parents A under
            // B under A) should show up as wrong matrices and a warning, not as a
            // frozen editor. The cycle's top is treated as a root.
            bool cycle = false;
            while (cur != -1 && !done[cur]) {
                if (chain.size() > shadow.size()) { cycle = true; break; }
                chain.push_back(cur);
                cur = parent_idx[cur];
            }
            if (cycle) {
                static bool warned = false;
                if (!warned) {
                    warned = true;
                    spdlog::warn("[ecs] parent cycle in the scene hierarchy; resolving it as a root "
                                 "(reported once)");
                }
                cur = -1;
            }
            glm::mat4 acc = (cur == -1) ? glm::mat4(1.0f) : world_mat[cur];
            // Apply from the top of the chain down.
            for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                acc = acc * local[*it];
                world_mat[*it] = acc;
                done[*it] = 1;
            }
        }
        next("sync.publish");
        // Independent per entity -- its own LocalToWorld element, its own slot --
        // and each write a cache miss, so it goes on the job system above the
        // threshold. The pool was fetched once above; workers only call get().
        {
            const uint64_t world_stamp = scene::Transform::NextChangeStamp();
            auto publish = [&](size_t i) {
                ltw_pool.get(shadow[i]).value = world_mat[i];
                slot_of[i]->world = world_mat[i];
                slot_of[i]->local = local[i];
                oop_tf[i]->SetWorldStamp(world_stamp);
            };
            auto& js = gws::jobs::JobSystem::instance();
            if (js.initialized() && shadow.size() >= kParallelMirrorMin)
                js.parallel_for(0, shadow.size(), [&publish](size_t i) { publish(i); });
            else
                for (size_t i = 0; i < shadow.size(); ++i) publish(i);
        }
        matrices_written_ = shadow.size();
        impl_->have_prev_matrices = true;
    } else {
        next("sync.local_trs");
        const size_t n = shadow.size();
        auto& local     = impl_->local;
        auto& world_mat = impl_->world_mat;
        auto& wst       = impl_->wstate;
        auto& changed   = impl_->changed;
        auto& js = gws::jobs::JobSystem::instance();
        if (!reuse_parents || local.size() != n || world_mat.size() != n) {
            // The list changed shape: re-align last sync's matrices from the
            // slots (a new slot's are recomputed below anyway).
            local.resize(n);
            world_mat.resize(n);
            auto realign = [&](size_t i) {
                local[i]     = slot_of[i]->local;
                world_mat[i] = slot_of[i]->world;
            };
            if (js.initialized() && n >= kParallelMirrorMin)
                js.parallel_for(0, n, [&realign](size_t i) { realign(i); });
            else
                for (size_t i = 0; i < n; ++i) realign(i);
        }
        wst.assign(n, 0);
        changed.clear();
        for (size_t i = 0; i < n; ++i) {
            if (oop_stamp[i] >= impl_->prev_sync_begin || serial[i] || created_at[i]) {
                wst[i] = 1;                        // own transform changed
                changed.push_back(static_cast<uint32_t>(i));
            }
        }
        auto& tf_pool  = world.registry().storage<ecs::Transform>();
        auto& ltw_pool = world.registry().storage<ecs::LocalToWorld>();
        {
            auto compose = [&](size_t k) {
                const size_t i = changed[k];
                local[i] = compose_trs(tf_pool.get(shadow[i]));
                slot_of[i]->local = local[i];
            };
            if (js.initialized() && changed.size() >= kParallelMirrorMin)
                js.parallel_for(0, changed.size(), [&compose](size_t k) { compose(k); });
            else
                for (size_t k = 0; k < changed.size(); ++k) compose(k);
        }

        next("sync.hierarchy");
        // Nothing changed at all (a still scene): every matrix stands.
        if (changed.empty()) {
            matrices_written_ = 0;
        } else {
        // An entity's WORLD matrix changed iff its own transform did or an
        // ancestor's world did. Resolved with the same memoised upward walk
        // as the full path, bounded the same way against a parent cycle.
        auto& chain = impl_->chain;
        for (size_t i = 0; i < n; ++i) {
            if (wst[i] != 0) continue;
            chain.clear();
            int cur = static_cast<int>(i);
            while (cur != -1 && wst[cur] == 0 && chain.size() <= n) {
                chain.push_back(cur);
                cur = parent_idx[cur];
            }
            const uint8_t v = (cur == -1 || chain.size() > n) ? 2 : wst[cur];
            for (int c : chain) wst[c] = v;
        }
        // Recompute, parent before child: every unchanged entity is "done"
        // with last sync's world matrix.
        auto& done = impl_->done;
        done.resize(n);
        changed.clear();
        for (size_t i = 0; i < n; ++i) {
            done[i] = (wst[i] == 2) ? 1 : 0;
            if (wst[i] == 1) changed.push_back(static_cast<uint32_t>(i));
        }
        for (uint32_t i : changed) {
            if (done[i]) continue;
            chain.clear();
            int cur = static_cast<int>(i);
            while (cur != -1 && !done[cur] && chain.size() <= n) {
                chain.push_back(cur);
                cur = parent_idx[cur];
            }
            if (chain.size() > n) cur = -1;          // cycle: resolve as a root
            glm::mat4 acc = (cur == -1) ? glm::mat4(1.0f) : world_mat[cur];
            for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                acc = acc * local[*it];
                world_mat[*it] = acc;
                done[*it] = 1;
            }
        }

        next("sync.publish");
        {
            const uint64_t world_stamp = scene::Transform::NextChangeStamp();
            auto publish = [&](size_t k) {
                const size_t i = changed[k];
                ltw_pool.get(shadow[i]).value = world_mat[i];
                slot_of[i]->world = world_mat[i];
                oop_tf[i]->SetWorldStamp(world_stamp);
            };
            if (js.initialized() && changed.size() >= kParallelMirrorMin)
                js.parallel_for(0, changed.size(), [&publish](size_t k) { publish(k); });
            else
                for (size_t k = 0; k < changed.size(); ++k) publish(k);
        }
        matrices_written_ = changed.size();
        }   // !changed.empty()
    }
    impl_->prev_sync_begin = sync_begin;
    // (An object on the serial path is mirrored in every frame.)
    impl_->still = incremental && shadow.size() >= kParallelMirrorMin && created_ == 0 && destroyed_ == 0 && matrices_written_ == 0 && std::find(serial.begin(), serial.end(), 1) == serial.end();

    next("sync.verify");
    // --- Verify: the ECS world matrix must equal the OOP one. A match
    // validates components + storage + parallel TRS + hierarchy.
    //
    // Every entity when the set changed (including the first sync), otherwise
    // a rotating 1/32 slice: every entity is still checked every 32 frames.
    // A full pass is also recorded in full_checked_/full_verified_, which is
    // what the editor's one-time "ECS shadow live" log reports -- that log
    // runs on whatever frame first reaches it, not necessarily the first sync.
    // Checking all of them every frame cost 2-2.5 ms at 20k entities, in
    // release, to re-confirm a result that only changes when the set or the
    // math does.
    //
    // "The set changed" means a LARGE change (an eighth of the scene or more,
    // which includes the first sync). A scene that spawns and despawns every
    // frame used to re-verify all of it every frame -- 1.2-2.7 ms at 20k --
    // for a few new entities; a small change checks those new entities on
    // top of the usual slice.
    const bool verify_all = ::gws::live::on(::gws::live::EcsVerifyAll);
    const size_t n_ent  = shadow.size();
    const size_t churn  = created_ + destroyed_;
    const bool   full   = churn > 0 && churn * 8 >= n_ent;
    const size_t stride = (full || verify_all) ? 1 : 32;
    const size_t start  = (full || n_ent == 0) ? 0 : (impl_->verify_cursor++ % stride);
    auto verify_one = [&](size_t i) {
        ++checked_;
        const glm::mat4 expected = oop_tf[i]->GetWorldMatrix();
        const float* a = &impl_->world_mat[i][0][0];
        const float* b = &expected[0][0];
        float max_diff = 0.0f;
        for (int k = 0; k < 16; ++k)
            max_diff = std::max(max_diff, std::fabs(a[k] - b[k]));
        if (max_diff < 1e-3f) ++verified_;
    };
    for (size_t i = start; i < n_ent; i += stride) verify_one(i);
    if (!full && stride > 1 && created_ > 0) {
        for (size_t i = 0; i < n_ent; ++i)
            if (created_at[i] && (i % stride) != start) verify_one(i);
    }
    if (full) {
        full_checked_  = checked_;
        full_verified_ = verified_;
    }
    if (verify_all && verified_ != checked_)
        spdlog::warn("[ecs] verify: {} of {} world matrices differ from the scene's "
                     "(incremental transforms {})",
                     checked_ - verified_, checked_, incremental ? "on" : "off");
}

}  // namespace schizo::editor
