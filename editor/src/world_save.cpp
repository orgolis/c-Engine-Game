#include "world_save.h"

#include "ability_objects.h"
#include "collider_component.h"
#include "ecs/gameplay_effects.h"
#include "ecs/gameplay_interaction.h"
#include "ecs/gameplay_life.h"
#include "ecs/gameplay_status.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "play_save.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "save_files.h"
#include "scene_playback_manager.h"
#include "scene_snapshot.h"
#include "terrain_component.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace schizo::editor {
namespace {

using Object = std::shared_ptr<scene::Entity>;

std::string line_of(const std::string& name, const std::vector<uint8_t>& bytes) { return name + "\t" + ecs::to_hex(bytes); }

ecs::Entity entity_of(EcsSceneBridge& bridge, const scene::Entity& object) {
    const uint32_t id = bridge.ecs_entity_id(object.GetTransform());
    const auto     e  = static_cast<ecs::Entity>(id);
    return id != kNoEcsEntity && bridge.world().valid(e) ? e : ecs::null_entity;
}

/// The object's components as text, without what only passes. In a fixed order.
std::vector<std::string> lines_of(EcsSceneBridge& bridge, const scene::Entity& object) {
    std::vector<std::string> lines = bridge.components(object);
    if (const auto at = bridge.components_of(object); at && !lines.empty()) {
        ecs::Prefab changed;
        without_what_passes(*at.world, static_cast<ecs::Entity>(at.entity), changed);
        for (const auto& [name, bytes] : changed.components)
            for (auto& line : lines)
                if (line.compare(0, name.size() + 1, name + "\t") == 0) line = line_of(name, bytes);
    }
    std::sort(lines.begin(), lines.end());
    return lines;
}

/// What the scene's file says its objects have, by permanent ID.
std::unordered_map<uint64_t, std::vector<std::string>> lines_in_file(const std::string& scene_file) {
    std::unordered_map<uint64_t, std::vector<std::string>> all;
    if (scene_file.empty()) return all;
    std::ifstream in(scene::disk_path(scene_file + ".gameplay"), std::ios::binary);
    if (!in) return all;
    std::stringstream text;
    text << in.rdbuf();
    const auto file = ecs::SaveGame::from_text(text.str());
    if (file.by != ecs::SaveGame::By::PermanentId) return all;
    for (const auto& entry : file.entries) {
        auto& lines = all[entry.key];
        for (const auto& [name, bytes] : entry.prefab.components) lines.push_back(line_of(name, bytes));
        std::sort(lines.begin(), lines.end());
    }
    return all;
}

/// One that is dead and lies there is gone after loading: it has dropped its loot already.
bool lies_dead(EcsSceneBridge& bridge, const scene::Entity& object) {
    const auto e = entity_of(bridge, object);
    if (e == ecs::null_entity) return false;
    const auto* m = bridge.world().try_get<ecs::Mortal>(e);
    return m && m->dead && !m->respawns;
}

/// Exactly these, whatever it had.
void set_lines(EcsSceneBridge& bridge, const Object& object, const std::vector<std::string>& lines) {
    if (const auto at = bridge.components_of(*object)) {
        const auto e = static_cast<ecs::Entity>(at.entity);
        for (const auto& type : ecs::authorable_components())
            if (type.has(*at.world, e)) type.remove(*at.world, e);
        at.world->remove<ecs::ActiveEffects>(e);
        at.world->remove<ecs::Statuses>(e);
    }
    if (auto* kept = object->GetKeptText()) kept->components.clear();
    bridge.give({{object, lines}}, /*copies=*/false);
}

bool same(const glm::vec3& a, const glm::vec3& b, float by) {
    return std::abs(a.x - b.x) <= by && std::abs(a.y - b.y) <= by && std::abs(a.z - b.z) <= by;
}

/// Its place in its parent, as the scene would have it: a world that has been moved nearer to
/// the camera (OriginShift) has moved what hangs on nothing.
void write_place(ecs::PlaySave::Object& out, const scene::Entity& object, const glm::vec3& shift, bool in_the_world) {
    const auto* t = object.GetTransform();
    out.placed    = true;
    out.position  = in_the_world ? t->GetWorldPosition() - shift : t->GetLocalPosition();
    out.rotation  = in_the_world ? t->GetWorldRotation() : t->GetLocalRotation();
    out.scale     = t->GetLocalScale();
}

void read_place(const ecs::PlaySave::Object& in, scene::Entity& object, const glm::vec3& shift) {
    auto* t = object.GetTransform();
    t->SetLocalPosition(object.GetParent() ? in.position : in.position + shift);
    t->SetLocalRotation(in.rotation);
    t->SetLocalScale(in.scale);
}

}  // namespace

void without_what_passes(ecs::World& world, ecs::Entity entity, ecs::Prefab& captured) {
    const auto* effects  = world.try_get<ecs::ActiveEffects>(entity);
    const auto* statuses = world.try_get<ecs::Statuses>(entity);
    const bool  passing  = (effects && !effects->effects.empty()) || (statuses && !statuses->list.empty());
    if (!passing) return;
    // They end in a world of their own.
    ecs::World  w;
    const auto  e = w.create();
    if (const auto* a = world.try_get<ecs::AttributeSet>(entity)) w.add<ecs::AttributeSet>(e, *a);
    if (const auto* g = world.try_get<ecs::GameplayTags>(entity)) w.add<ecs::GameplayTags>(e, *g);
    if (statuses) {
        w.add<ecs::Statuses>(e, *statuses);
        ecs::clear_all_statuses(w, e);
    }
    if (effects) {
        w.add<ecs::ActiveEffects>(e, *effects);
        for (auto& fx : w.get<ecs::ActiveEffects>(e).effects) fx.remaining = 0.0f;
        ecs::tick_effects(w, 0.0f);
    }
    for (auto& now : ecs::Prefab::capture(w, e).components) {
        const auto at = std::find_if(captured.components.begin(), captured.components.end(), [&](const auto& c) { return c.first == now.first; });
        if (at != captured.components.end()) at->second = std::move(now.second);
        else captured.components.push_back(std::move(now));
    }
}

ecs::PlaySave save_world(ScenePlaybackManager& play, EcsSceneBridge& bridge, const std::shared_ptr<scene::Scene>& scene,
                         const std::string& scene_file, const std::function<std::string(uint32_t)>& script) {
    GWS_PROFILE_ZONE("play.save_world");
    ecs::PlaySave s;
    play_save_detail::ensure_keys(play, bridge);
    const glm::vec3 shift  = play.OriginShift();
    auto*           player = play.GetPlayerEntity();
    auto*           camera = play.GetPlaybackCamera();
    s.has_world = true;
    s.scene     = scene_file;
    s.play_time = play.GetPlaybackTime();
    if (player) {
        s.has_player = true;
        s.position   = player->GetTransform()->GetWorldPosition() - shift;
        s.rotation   = player->GetTransform()->GetWorldRotation();
        if (play.GetPlaybackCamera()) s.camera = play.OwnCameraRotation();
    }

    // The world flags, the player, and what the game keeps of its own.
    s.game = ecs::SaveGame::capture(bridge.world());
    std::erase_if(s.game.entries, [&](ecs::SaveGame::Entry& entry) {
        ecs::Entity e = ecs::null_entity;
        bridge.world().each<ecs::SaveId>([&](ecs::Entity x, ecs::SaveId& id) { if (id.value == entry.key) e = x; });
        if (e == ecs::null_entity) return false;
        const auto object = bridge.object_of(static_cast<uint32_t>(e));
        if (object && object.get() != player) return true;        // below, with everything else about it
        without_what_passes(bridge.world(), e, entry.prefab);
        return false;
    });

    const auto file = lines_in_file(scene_file);
    std::unordered_set<const scene::Entity*> there;
    there.reserve(scene->GetEntities().size());
    for (const auto& e : scene->GetEntities()) there.insert(e.get());
    static const std::vector<std::string> kNothing;
    for (const auto& was : play.BeforePlay().objects()) {
        const auto& object = *was.entity;
        const uint64_t id  = object.GetPermanentId();
        if (id == 0) continue;
        ecs::PlaySave::Object o;
        o.id = id;
        if (!there.count(&object)) {
            o.gone = true;
            s.objects.push_back(std::move(o));
            continue;
        }
        const bool mine = &object == player || &object == camera;     // these have lines of their own
        if (!mine) {
            const auto parent = object.GetParent();
            const uint64_t hangs_on = parent ? parent->GetPermanentId() : 0;
            o.hung = parent != was.parent;
            const auto* t  = object.GetTransform();
            const glm::vec3 at = parent ? t->GetLocalPosition() : t->GetLocalPosition() - shift;
            const float far = std::max({std::abs(shift.x), std::abs(shift.y), std::abs(shift.z), std::abs(at.x), std::abs(at.y), std::abs(at.z), 1.0f});
            if (o.hung || !same(at, was.position, far * 1e-6f) || !same(t->GetLocalScale(), was.scale, 1e-5f) ||
                std::abs(glm::dot(t->GetLocalRotation(), was.rotation)) < 0.9999999f) {
                // On something the file cannot name, it stays where it is in the world.
                write_place(o, object, shift, !parent || hangs_on == 0);
                if (o.hung) o.parent = hangs_on;
            }
            const bool on = object.IsActive() && !lies_dead(bridge, object);
            if (on != was.active) o.on = on;
        }
        if (&object != player) {
            const auto  in_file = file.find(id);
            const auto& before  = in_file == file.end() ? kNothing : in_file->second;
            if (auto now = lines_of(bridge, object); now != before) {
                o.gameplay   = true;
                o.components = std::move(now);
            }
        }
        if (script) o.script = script(object.GetId());
        if (o.says_something()) s.objects.push_back(std::move(o));
    }

    for (const auto& p : placed_prefabs(bridge)) {
        ecs::PlaySave::Placed placed;
        placed.prefab = p.prefab;
        if (const auto from = p.spawner == ecs::null_entity ? nullptr : bridge.object_of(static_cast<uint32_t>(p.spawner))) placed.spawner = from->GetPermanentId();
        if (p.parts.empty() || lies_dead(bridge, *p.parts.front())) continue;
        for (const auto& part : p.parts) {
            auto& o = placed.parts.emplace_back();
            if (!there.count(part.get())) { o.gone = true; continue; }
            write_place(o, *part, shift, part == p.parts.front());
            o.on         = part->IsActive();
            o.gameplay   = true;
            o.components = lines_of(bridge, *part);
            if (script) o.script = script(part->GetId());
        }
        s.placed.push_back(std::move(placed));
    }

    // What the dead have dropped, and nobody has picked up.
    bridge.world().each<ecs::Pickup>([&](ecs::Entity e, ecs::Pickup& p) {
        const auto object = bridge.object_of(static_cast<uint32_t>(e));
        if (!object || !play.BeforePlay().newer(*object) || object->GetName().rfind("loot_", 0) != 0 || !object->IsActiveInHierarchy()) return;
        std::vector<uint8_t> bytes;
        ecs::serialize_pickup(&p, bytes);
        s.loot.push_back({object->GetTransform()->GetWorldPosition() - shift, ecs::to_hex(bytes)});
    });
    return s;
}

LoadedWorld load_world(const ecs::PlaySave& save, ScenePlaybackManager& play, EcsSceneBridge& bridge,
                       const std::shared_ptr<scene::Scene>& scene) {
    GWS_PROFILE_ZONE("play.load_world");
    LoadedWorld out;
    const glm::vec3 shift = play.OriginShift();
    auto& world = bridge.world();
    std::vector<std::pair<Object, const ecs::PlaySave::Object*>> all;   // the scene's, then the parts of what was placed
    std::vector<Object> moved, gone;
    if (save.has_world) {
        clear_ability_objects(scene, bridge, play);                      // what on_start and the Spawners placed just now
        for (const auto& o : save.objects) {
            const auto object = scene->GetEntityByPermanentId(o.id);
            if (!object) { out.missing += !o.gone; continue; }
            if (o.gone) gone.push_back(object);
            else all.emplace_back(object, &o);
        }
        for (const auto& o : scene->RemoveEntities(gone).objects) play.RemoveBodyForEntity(o.entity->GetId());
        std::erase_if(all, [&](const auto& x) { return !scene->GetEntityById(x.first->GetId()); });   // below one that is gone
        for (const auto& [object, o] : all)
            if (o->hung) object->SetParent(o->parent ? scene->GetEntityByPermanentId(o->parent) : nullptr);
        for (const auto& [object, o] : all) {
            if (o->placed) read_place(*o, *object, shift);
            if (o->on >= 0) object->SetActive(o->on != 0);
            if (o->placed || o->hung || o->on >= 0) moved.push_back(object);
        }
        for (const auto& p : save.placed) {
            const auto spawner = p.spawner ? scene->GetEntityByPermanentId(p.spawner) : nullptr;
            const auto parts   = put_prefab(scene, bridge, play, p.prefab, spawner ? entity_of(bridge, *spawner) : ecs::null_entity);
            if (parts.empty()) { ++out.missing; continue; }
            std::vector<Object> dropped;
            for (size_t i = 0; i < parts.size() && i < p.parts.size(); ++i) {
                const auto& o = p.parts[i];
                if (o.gone) { dropped.push_back(parts[i]); continue; }
                read_place(o, *parts[i], shift);
                parts[i]->SetActive(o.on != 0);
                all.emplace_back(parts[i], &o);
            }
            moved.push_back(parts.front());
            for (const auto& o : scene->RemoveEntities(dropped).objects) play.RemoveBodyForEntity(o.entity->GetId());
        }
        bridge.sync_and_run(scene);            // what was switched on has its entity now
        for (const auto& [object, o] : all) {
            if (o->gameplay) set_lines(bridge, object, o->components);
            if (!o->script.empty()) out.scripts.emplace(object->GetId(), o->script);
        }
        // What moved takes its body along, and that of everything below it.
        auto* player = play.GetPlayerEntity();
        const Object of_player = player ? player->shared_from_this() : nullptr;
        std::unordered_set<const scene::Entity*> no_body;
        if (of_player) for (const auto& o : scene->WithAllBelow({of_player}).objects) no_body.insert(o.entity.get());
        for (const auto& o : scene->WithAllBelow(moved).objects) {
            if (no_body.count(o.entity.get())) continue;
            const bool there = o.entity->IsActiveInHierarchy();
            // The ground of a terrain has no collider to make it from again: it stays.
            if (there && (o.entity->GetComponent<scene::TerrainComponent>() || !o.entity->GetComponent<scene::ColliderComponent>())) continue;
            play.RemoveBodyForEntity(o.entity->GetId());
            if (there) play.AddRuntimeBody(o.entity);
        }
        for (const auto& l : save.loot) {
            ecs::Pickup p;
            const auto  bytes = ecs::from_hex(l.pickup);
            ecs::deserialize_pickup(&p, bytes.data(), bytes.size());
            ecs::ItemInstance item;
            item.def_id   = p.item_id;
            item.quantity = p.quantity;
            item.rarity   = p.rarity;
            item.affixes  = p.affixes;
            out.loot.push_back({l.position + shift, std::move(item)});
        }
    }

    play_save_detail::ensure_keys(play, bridge);
    auto*      player = play.GetPlayerEntity();
    const auto pe     = player ? entity_of(bridge, *player) : ecs::null_entity;
    with_new_attributes(world, pe, [&] {
        if (player && save.has_world)
            for (const auto& entry : save.game.entries)
                if (entry.key == ecs::kSaveKeyPlayer && pe != ecs::null_entity) {
                    std::vector<std::string> lines;
                    for (const auto& [name, bytes] : entry.prefab.components) lines.push_back(line_of(name, bytes));
                    set_lines(bridge, player->shared_from_this(), lines);
                }
        save.game.apply(world);
    });
    if (save.has_player) play.TeleportPlayer(save.position + shift, save.rotation, &save.camera);
    // A game saved with no health left still goes on alive.
    if (pe != ecs::null_entity)
        if (auto* m = world.try_get<ecs::Mortal>(pe))
            if (auto* a = world.try_get<ecs::AttributeSet>(pe))
                if (const auto* h = a->find(m->health); h && h->current <= 0.0f) ecs::revive(world, pe, *m, *a);
    if (out.missing) spdlog::warn("Loading: the scene '{}' has {} object(s) less than when the game was saved", save.scene, out.missing);
    return out;
}

bool write_play_save(const std::string& slot, const ecs::PlaySave& save, std::string* where) {
    // Beside the old one first: a computer that goes off now still has that.
    const std::filesystem::path path = scene::disk_path(play_save_path(slot));
    std::filesystem::path       next = path;
    next += ".new";
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    {
        std::ofstream f(next, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << save.to_text();
        if (!f.flush()) return false;
    }
    std::filesystem::rename(next, path, ec);
    if (ec) return false;
    if (where) *where = play_save_path(slot);
    return true;
}

bool read_play_save(const std::string& slot, ecs::PlaySave& save, std::string* where) {
    std::ifstream f(scene::disk_path(play_save_path(slot)), std::ios::binary);
    if (!f) return false;
    std::stringstream text;
    text << f.rdbuf();
    if (where) *where = play_save_path(slot);
    return ecs::PlaySave::from_text(text.str(), save);
}

}  // namespace schizo::editor
