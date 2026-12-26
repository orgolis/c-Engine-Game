#include "ability_objects.h"
#include "ecs_bridge.h"
#include "ecs/gameplay_ability_cast.h"
#include "ecs/gameplay_damage.h"
#include "ecs/gameplay_life.h"
#include "ecs/gameplay_npc.h"
#include "game_session_protocol.h"
#include "scene_serializer.h"
#include "scene_playback_manager.h"
#include "project_paths.h"
#include "collider_component.h"
#include "script_component.h"
#include "physics/jolt_physics.h"
#include <cstdint>
#include <spdlog/spdlog.h>
#include <filesystem>
#include <set>
#include <utility>

namespace schizo::editor {
namespace {
using Object = std::shared_ptr<scene::Entity>;
using Scene = std::shared_ptr<scene::Scene>;
/// Before the path, where an ability would have its id: placed by a script or a Spawner.
constexpr std::string_view kPlain = "prefab:";
struct Instance {
    std::string ability;                        // or kPlain and the prefab
    ecs::Entity owner = ecs::null_entity;
    float remaining = 0;
    std::vector<Object> parts;
    std::vector<uint32_t> host_ids;
    bool initialized = false;
    float replicated_health = 0;
    std::string team;
    ecs::Entity spawner = ecs::null_entity;
    bool plain() const { return ability.starts_with(kPlain); }
};
struct Instances {
    std::vector<Instance> list;
    bool needs_nav = false;                     // somebody who walks was placed since the last tick
};

std::string prefab_of(const std::string& what) {
    if (what.starts_with(kPlain)) return what.substr(kPlain.size());
    const auto* def = ecs::find_ability_def(what);
    return def ? def->spawn_prefab : std::string();
}

bool instantiate(const Scene& scene, const std::string& what, EcsSceneBridge& bridge, Instance& instance) {
    const std::filesystem::path path(prefab_of(what));
    if (path.empty() || path.has_root_path() || path.extension() != ".prefab" ||
        std::find(path.begin(), path.end(), "..") != path.end()) return false;
    instance.ability = what;
    return bool(SceneSerializer::LoadPrefab((project_root() / path).string(), scene, &bridge, &instance.parts));
}

void remove_instance(const Scene& scene, ScenePlaybackManager& play, const Instance& obj) {
    for (const auto& part : obj.parts) play.RemoveBodyForEntity(part->GetId());
    if (!scene) return;
    // And what was hung on them since, a script's sword on a summoned knight.
    for (const auto& o : scene->RemoveEntities(obj.parts).objects) play.RemoveBodyForEntity(o.entity->GetId());
}

ecs::Entity shadow(EcsSceneBridge& bridge, const Object& obj) {
    return static_cast<ecs::Entity>(bridge.ecs_entity_id(obj->GetTransform()));
}

bool walks(const Instance& obj) {
    for (const auto& member : obj.parts)
        if (const auto* npc = std::as_const(*member).GetNpcAgentComponent(); npc && npc->enabled && npc->move_speed > 0) return true;
    return false;
}

bool dead(ecs::World& w, ecs::Entity e) {
    const auto* attrs = w.valid(e) ? w.try_get<ecs::AttributeSet>(e) : nullptr;
    return attrs && attrs->get("Health", 1) <= 0;
}

void initialize(Instance& obj, const ecs::AbilityDef& def, EcsSceneBridge& bridge) {
    auto& w = bridge.world();
    const auto& root = obj.parts.front();
    const auto e = shadow(bridge, root);
    if (!w.valid(e)) return;
    if (obj.host_ids.empty()) obj.team = ecs::ability_detail::team_of(w, obj.owner);
    for (const auto& part : obj.parts) {
        const auto id = shadow(bridge, part);
        if (!w.valid(id)) continue;
        w.add<ecs::AbilityObjectPart>(id, ecs::AbilityObjectPart{obj.owner, root->GetId()});
        if (!obj.team.empty()) {                        // the caster's side, and not that of the prefab as well
            if (!w.has<ecs::GameplayTags>(id)) w.add<ecs::GameplayTags>(id, ecs::GameplayTags{});
            auto& tags = w.get<ecs::GameplayTags>(id);
            std::erase_if(tags.tags, [](const std::string& t) { return t.rfind("team.", 0) == 0; });
            tags.add(obj.team);
        }
    }
    if (def.spawn_health > 0) {
        if (!w.has<ecs::AttributeSet>(e)) w.add<ecs::AttributeSet>(e, ecs::AttributeSet{});
        w.get<ecs::AttributeSet>(e).define("Health", def.spawn_health, 0, def.spawn_health);
        if (!w.has<ecs::CombatActor>(e)) w.add<ecs::CombatActor>(e, ecs::CombatActor{});
        auto& actor = w.get<ecs::CombatActor>(e);
        actor.hurt_radius = std::max(.01f, def.spawn_hurt_radius);
        actor.hurt_height = def.spawn_hurt_height;
    }
    obj.initialized = true;
    if (obj.host_ids.empty())
        ecs::ability_detail::publish(&bridge.events(), "ability.spawned", obj.owner, e, 0, obj.ability);
}

// Static colliders can belong to a scripted object or a walking NPC. Keep their
// physical location attached to the live hierarchy as well as their visual mesh.
void sync_bodies(const Instance& obj, ScenePlaybackManager& play, bool remote) {
    for (const auto& part : obj.parts) {
        auto col = part->GetComponent<scene::ColliderComponent>();
        if (!col) continue;
        if (!part->IsActiveInHierarchy()) { play.RemoveBodyForEntity(part->GetId()); continue; }
        auto body = play.BodyForEntity(part->GetId());
        if (body == physics::kInvalidBody) { play.AddRuntimeBody(part); continue; }
        if (col->IsSimulated() && !remote) continue;
        auto* physics = play.GetPhysicsWorld();
        if (!physics) continue;
        const auto* t = part->GetTransform();
        const auto p = t->GetWorldPosition() + col->GetOffset();
        const auto q = t->GetWorldRotation();
        const auto state = physics->get_state(body);
        if (glm::distance(p,state.position) > .0001f || std::abs(glm::dot(q,state.rotation)) < .999999f)
            physics->set_transform(body, p, q);
    }
}
}

namespace {
/// Its place in the scene, its bodies, and from here on it is looked after. (`it` is the last one.)
Object place(const Scene& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play, const std::string& prefab,
             const glm::vec3& at, const glm::quat& turn, ecs::Entity spawner) {
    Instance obj;
    if (!instantiate(scene, std::string(kPlain) + prefab, bridge, obj)) {
        spdlog::warn("The prefab '{}' cannot be placed: it has to be a .prefab of this project that can be read", prefab);
        return nullptr;
    }
    obj.spawner = spawner;
    obj.initialized = true;                     // that is for what an ability gives its objects
    const Object root = obj.parts.front();
    root->SetActive(true);
    auto* t = root->GetTransform();
    t->SetWorldPosition(at);
    t->SetWorldRotation(turn * t->GetWorldRotation());
    for (const auto& part : obj.parts) bridge.components_of(*part, /*make=*/true);     // a script may give it health right away
    sync_bodies(obj, play, false);
    auto& live = bridge.world().registry().ctx().emplace<Instances>();
    live.needs_nav |= walks(obj);
    live.list.push_back(std::move(obj));
    return root;
}

/// What the Spawners have asked for, and how many of theirs are alive.
void tick_spawners(const Scene& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play) {
    auto& w = bridge.world();
    std::vector<ecs::Entity> asking;
    w.each<ecs::Spawner>([&](ecs::Entity e, ecs::Spawner& s) {
        if (!s.places_prefab()) return;
        s.alive = 0;
        if (s.wanted > 0) asking.push_back(e);
    });
    for (const auto e : asking) {
        const auto* place_of = w.try_get<ecs::LocalToWorld>(e);
        const glm::mat4 m = place_of ? place_of->value : glm::mat4(1.0f);
        const glm::vec3 middle(m[3]);
        auto s = w.get<ecs::Spawner>(e);        // (placing makes entities, and those can move this one)
        // The ground is not what it has placed already, nor the Spawner itself.
        std::vector<physics::BodyId> not_ground;
        const auto leave_out = [&](const Object& object) {
            const auto body = object ? play.BodyForEntity(object->GetId()) : physics::kInvalidBody;
            if (body != physics::kInvalidBody) not_ground.push_back(body);
        };
        leave_out(bridge.object_of(static_cast<uint32_t>(e)));
        if (const auto* live = w.registry().ctx().find<Instances>())
            for (const auto& obj : live->list)
                if (obj.spawner == e) for (const auto& part : obj.parts) leave_out(part);
        for (s.wanted = std::min(s.wanted, 64); s.wanted > 0 && !s.failed; --s.wanted) {
            // Spread evenly over the circle, always in the same way. As high above the ground as the Spawner.
            const float n = static_cast<float>(s.made++), angle = n * 2.39996f;
            const float out = std::max(0.0f, s.radius) * std::sqrt(glm::fract(n * 0.618034f));
            glm::vec3 at = middle + glm::vec3(std::cos(angle), 0.0f, std::sin(angle)) * out;
            if (const auto* physics = play.GetPhysicsWorld(); physics && out > 0.0f) {
                const auto ground = [&](const glm::vec3& p) { return physics->raycast(p + glm::vec3(0, 2, 0), {0, -1, 0}, 50.0f, not_ground); };
                const auto here = ground(middle), there = ground(at);
                if (here.hit && there.hit) at.y += there.position.y - here.position.y;
            }
            const glm::vec3 ahead(m[2]);
            const glm::quat turn = glm::angleAxis(std::atan2(ahead.x, ahead.z), glm::vec3(0, 1, 0));
            const Object root = place(scene, bridge, play, s.spawn_id, at, turn, e);
            s.failed = !root;
            if (root) for (const auto& part : w.registry().ctx().get<Instances>().list.back().parts) leave_out(part);
        }
        s.wanted = 0;
        if (auto* now = w.try_get<ecs::Spawner>(e)) *now = s;
    }
    if (const auto* live = w.registry().ctx().find<Instances>())
        for (const auto& obj : live->list)
            if (auto* s = w.valid(obj.spawner) ? w.try_get<ecs::Spawner>(obj.spawner) : nullptr)
                if (scene->GetEntityById(obj.parts.front()->GetId()) && !dead(w, shadow(bridge, obj.parts.front()))) ++s->alive;
}
}  // namespace

std::shared_ptr<scene::Entity> place_prefab(const Scene& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play,
                                            const std::string& prefab, const glm::vec3& at, const glm::quat& turn) {
    if (!scene || !play.IsPlaying()) return nullptr;
    if (const auto* policy = bridge.world().registry().ctx().find<ecs::DamageAuthority>(); policy && !policy->authoritative) return nullptr;
    return place(scene, bridge, play, prefab, at, turn, ecs::null_entity);
}

std::vector<PlacedPrefab> placed_prefabs(EcsSceneBridge& bridge) {
    std::vector<PlacedPrefab> all;
    if (const auto* live = bridge.world().registry().ctx().find<Instances>())
        for (const auto& obj : live->list)
            if (obj.plain()) all.push_back({obj.ability.substr(kPlain.size()), obj.spawner, obj.parts});
    return all;
}

std::vector<Object> put_prefab(const Scene& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play,
                               const std::string& prefab, ecs::Entity spawner) {
    if (!place(scene, bridge, play, prefab, glm::vec3(0.0f), glm::quat(1, 0, 0, 0), spawner)) return {};
    return bridge.world().registry().ctx().get<Instances>().list.back().parts;
}

void clear_ability_objects(const Scene& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play) {
    auto& ctx = bridge.world().registry().ctx();
    if (auto* live = ctx.find<Instances>())
        for (const auto& instance : live->list) remove_instance(scene, play, instance);
    ctx.erase<Instances>();
    ctx.erase<ecs::AbilityObjectRequests>();
}

ecs::WorldRayFn ability_object_ray(ecs::Entity caster, EcsSceneBridge& bridge, ScenePlaybackManager& play) {
    auto& w = bridge.world();
    const auto* part = w.try_get<ecs::AbilityObjectPart>(caster);
    if (!part || !play.GetPhysicsWorld()) return {};
    const auto* live = w.registry().ctx().find<Instances>();
    if (!live) return {};
    for (const auto& obj : live->list) {
        if (obj.parts.front()->GetId() != part->root) continue;
        std::vector<physics::BodyId> ignore;
        for (const auto& member : obj.parts) {
            const auto body = play.BodyForEntity(member->GetId());
            if (body != physics::kInvalidBody) ignore.push_back(body);
        }
        if (ignore.empty()) break;
        return [pw = play.GetPhysicsWorld(), ignore = std::move(ignore)](const glm::vec3& o, const glm::vec3& d, float max,
                                                                      float& distance, glm::vec3& normal) {
            const auto hit = pw->raycast(o, d, max, ignore);
            if (!hit.hit) return false;
            distance = hit.distance;
            normal = glm::dot(hit.normal,d) < 0.f ? hit.normal : -hit.normal;
            return true;
        };
    }
    return {};
}

bool tick_ability_objects(const Scene& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play, float dt) {
    auto& w = bridge.world();
    auto& ctx = w.registry().ctx();
    if (!scene) return false;
    tick_spawners(scene, bridge, play);
    auto* requests = ctx.find<ecs::AbilityObjectRequests>();
    if ((!requests || requests->pending.empty()) && !ctx.contains<Instances>()) return false;
    auto& live = ctx.emplace<Instances>().list;
    for (auto it = live.begin(); it != live.end();) {
        const auto& root = it->parts.front();
        const auto id = shadow(bridge, root);
        if (it->plain()) {
            // It stays until a script destroys it. A Spawner's own goes when it is dead: one that is
            // Mortal lies there for a while first.
            const bool over = w.valid(it->spawner) && (!root->IsActive() || (dead(w, id) && !w.has<ecs::Mortal>(id)));
            if (scene->GetEntityById(root->GetId()) && !over) {
                sync_bodies(*it, play, false);
                ++it;
            } else {
                remove_instance(scene, play, *it);
                it = live.erase(it);
            }
            continue;
        }
        const auto* attrs = w.valid(id) ? w.try_get<ecs::AttributeSet>(id) : nullptr;
        // One that is Mortal dies like any enemy: with its loot, and it lies there for a while.
        const bool gone = attrs && attrs->get("Health", 1) <= 0 && !w.has<ecs::Mortal>(id);
        const bool expired = it->remaining > 0 && (it->remaining -= dt) <= 0;
        if (expired || !w.valid(it->owner) || !scene->GetEntityById(root->GetId()) || !root->IsActive() || gone) {
            remove_instance(scene, play, *it);
            it = live.erase(it);
        } else {
            for (const auto& part : it->parts)
                if (part->IsActive() && !scene->GetEntityById(part->GetId())) part->SetActive(false);
            sync_bodies(*it, play, false);
            ++it;
        }
    }
    bool needs_nav = std::exchange(ctx.get<Instances>().needs_nav, false);
    if (!requests || requests->pending.empty()) return needs_nav;
    auto pending = std::exchange(requests->pending, {});
    bool created = false;
    for (const auto& request : pending) {
        const auto* def = ecs::find_ability_def(request.ability);
        if (!def || !w.valid(request.caster)) continue;
        Instance obj;
        if (!instantiate(scene, def->id, bridge, obj)) {
            spdlog::warn("Ability '{}' could not instantiate '{}'", def->id, def->spawn_prefab);
            continue;
        }
        obj.owner = request.caster;
        obj.remaining = def->spawn_lifetime;
        const auto& root = obj.parts.front();
        root->SetActive(true);
        auto* t = root->GetTransform();
        t->SetWorldPosition(request.position);
        t->SetWorldRotation(glm::angleAxis(std::atan2(request.facing.x,request.facing.z), glm::vec3(0,1,0)) * t->GetWorldRotation());
        const auto same = [&](const Instance& old) { return old.owner == obj.owner && old.ability == obj.ability; };
        if (def->spawn_limit > 0) {
            int count = static_cast<int>(std::count_if(live.begin(), live.end(), same));
            while (count-- >= def->spawn_limit) {
                auto oldest = std::find_if(live.begin(), live.end(), same);
                remove_instance(scene, play, *oldest);
                live.erase(oldest);
            }
        }
        sync_bodies(obj, play, false);
        needs_nav |= walks(obj);
        live.push_back(std::move(obj));
        created = true;
    }
    if (created) {
        bridge.sync_and_run(scene);
        for (auto& obj : live)
            if (!obj.initialized) initialize(obj, *ecs::find_ability_def(obj.ability), bridge);
    }
    return needs_nav;
}

namespace {
using engine::network::game::Reader;
using engine::network::game::Writer;
void write_vec(Writer& out, glm::vec3 p) { out.pod(p.x); out.pod(p.y); out.pod(p.z); }
glm::vec3 read_vec(Reader& in) { return {in.number(), in.number(), in.number()}; }
}

std::unordered_set<uint32_t> ability_object_part_ids(EcsSceneBridge& bridge) {
    std::unordered_set<uint32_t> ids;
    if (const auto* live = bridge.world().registry().ctx().find<Instances>())
        for (const auto& obj : live->list)
            for (const auto& part : obj.parts) ids.insert(part->GetId());
    return ids;
}

void write_ability_objects(Writer& out, EcsSceneBridge& bridge, glm::vec3 origin) {
    const auto* objects = bridge.world().registry().ctx().find<Instances>();
    out.pod(uint32_t(objects ? objects->list.size() : 0));
    if (!objects) return;
    for (const auto& obj : objects->list) {
        out.str(obj.ability);
        out.str(obj.team);
        const auto root = shadow(bridge, obj.parts.front());
        const auto* attrs = bridge.world().try_get<ecs::AttributeSet>(root);
        out.pod(attrs ? attrs->get("Health") : 0.f);
        out.pod(uint32_t(obj.parts.size()));
        for (const auto& part : obj.parts) {
            out.pod(part->GetId());
            out.pod(uint8_t(part->IsActive()));
            const auto* t = part->GetTransform();
            write_vec(out, t->GetLocalPosition() - (part == obj.parts.front() ? origin : glm::vec3(0)));
            const auto q = t->GetLocalRotation();
            out.pod(q.w); out.pod(q.x); out.pod(q.y); out.pod(q.z);
            write_vec(out, t->GetLocalScale());
        }
    }
}

void read_ability_objects(Reader& in, const Scene& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play,
                          glm::vec3 origin, std::map<uint32_t,uint32_t>& replica) {
    const auto count = in.pod<uint32_t>();
    auto& ctx = bridge.world().registry().ctx();
    if (!count && !ctx.contains<Instances>()) return;
    auto& live = ctx.emplace<Instances>().list;
    std::set<uint32_t> seen;
    bool created = false;
    if (count > 2048) throw std::runtime_error("Too many ability objects");
    for (uint32_t i = 0; i < count; ++i) {
        const auto ability = in.str(256);
        const auto team = in.str(256);
        const auto health = in.number();
        const auto size = in.pod<uint32_t>();
        if (!size || size > 2048) throw std::runtime_error("Invalid ability prefab size");
        Instance* obj = nullptr;
        for (uint32_t j = 0; j < size; ++j) {
            const auto host = in.pod<uint32_t>();
            const bool active = in.pod<uint8_t>() != 0;
            auto p = read_vec(in);
            const glm::quat q{in.number(),in.number(),in.number(),in.number()};
            const auto scale = read_vec(in);
            if (!j) {
                p += origin;
                if (!host || !seen.insert(host).second) throw std::runtime_error("Invalid ability object id");
                auto it = std::find_if(live.begin(), live.end(), [host](const Instance& old) {
                    return !old.host_ids.empty() && old.host_ids.front() == host;
                });
                if (it != live.end()) {
                    if (it->ability != ability || it->parts.size() != size) throw std::runtime_error("Ability prefab changed");
                    obj = &*it;
                } else if (!prefab_of(ability).empty()) {
                    // The peer names an ability or a prefab. Only files of the local project are read.
                    Instance fresh;
                    if (instantiate(scene, ability, bridge, fresh)) {
                        if (fresh.parts.size() != size) { remove_instance(scene, play, fresh); continue; }
                        for (const auto& part : fresh.parts)
                            if (auto sc = part->GetComponent<scene::ScriptComponent>()) sc->SetEnabled(false);
                        fresh.host_ids.resize(size);
                        fresh.team = team;
                        live.push_back(std::move(fresh));
                        obj = &live.back();
                        created = true;
                    }
                }
            }
            if (!obj) continue;
            auto& part = obj->parts[j];
            obj->host_ids[j] = host;
            replica[host] = part->GetId();
            part->SetActive(active);
            auto* t = part->GetTransform();
            t->SetLocalPosition(p); t->SetLocalRotation(q); t->SetLocalScale(scale);
        }
        if (obj) {
            obj->replicated_health = health;
            sync_bodies(*obj, play, true);
        }
    }
    for (auto it = live.begin(); it != live.end();) {
        if (!it->host_ids.empty() && !seen.count(it->host_ids.front())) {
            for (auto host : it->host_ids) replica.erase(host);
            remove_instance(scene, play, *it);
            it = live.erase(it);
        } else ++it;
    }
    if (created) bridge.sync_and_run(scene);
    for (auto& obj : live) {
        if (!obj.initialized) {
            if (const auto* def = ecs::find_ability_def(obj.ability)) initialize(obj, *def, bridge);
            else obj.initialized = obj.plain();
        }
        const auto root = shadow(bridge, obj.parts.front());
        auto& w = bridge.world();
        auto* attrs = w.try_get<ecs::AttributeSet>(root);
        if (!attrs || !attrs->find("Health")) continue;
        attrs->set("Health", obj.replicated_health);
        // Only the host runs tick_life. Here a Mortal is dead when the host says it has no health.
        if (obj.host_ids.empty() || !w.has<ecs::Mortal>(root)) continue;
        if (!w.has<ecs::GameplayTags>(root)) w.add<ecs::GameplayTags>(root, ecs::GameplayTags{});
        auto& tags = w.get<ecs::GameplayTags>(root);
        if (obj.replicated_health > 0) tags.remove_exact("state.dead");
        else                           tags.add("state.dead");
    }
}
} // namespace schizo::editor
