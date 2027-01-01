#pragma once

// ============================================================================
// G7 · World interaction — interactables, pickups, containers.
// ============================================================================
//
// An Interactable marks an entity the player can use (a lever, NPC, chest, item
// on the ground) with a prompt + the event it fires when used and a proximity
// range. A Pickup grants an item to the interactor. Containers are just an entity
// with an Inventory + an Interactable (open it, then transfer_item between the
// player and the container). Everything is proximity + events over G0/G4/G5 — no
// genre-specific interaction baked in.

#include "gameplay_building.h"       // stores
#include "gameplay_dialogue.h"       // somebody to talk to
#include "gameplay_vehicles.h"
#include "gameplay_quests.h"         // a Quest Giver, shops, things to gather
#include "world.h"
#include "components.h"           // Transform
#include "gameplay_items.h"
#include "gameplay_inventory.h"
#include "gameplay_loadout.h"     // a picked-up gun joins the ones carried
#include "gameplay_events.h"
#include "authorable_components.h"
#include "component_serialize.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cstdint>
#include <string>

namespace schizo::ecs {

struct Interactable {
    std::string prompt = "Interact";     // "Open", "Talk", "Pick up", …
    std::string event  = "interact";     // fired on the bus when used
    float range   = 2.5f;
    bool  enabled = true;
    bool  consume_on_use = false;        // disable after one use (e.g. ground pickups)
};
struct Pickup { std::string item_id; int quantity = 1; int rarity = 0; std::vector<RolledAffix> affixes; };

// The nearest ENABLED interactable within its own range of `from` (or null_entity).
inline Entity nearest_interactable(World& w, const glm::vec3& from) {
    Entity best = null_entity;
    float  best_d2 = 0.0f;
    w.each<Interactable, Transform>([&](Entity e, Interactable& it, Transform& t) {
        if (!it.enabled) return;
        const glm::vec3 d = t.position - from;
        const float d2 = glm::dot(d, d);
        if (d2 <= it.range * it.range && (best == null_entity || d2 < best_d2)) { best = e; best_d2 = d2; }
    });
    return best;
}

/// It has a screen of its own when it is used: a shop, a station, a chest, a machine.
inline bool has_store(World& w, Entity e) { return w.has<Storage>(e) || w.has<Machine>(e) || w.has<Extractor>(e); }
inline bool can_deal_with(World& w, Entity e) { return w.has<Vendor>(e) || w.has<CraftingStation>(e) || has_store(w, e); }

// Use `target`: fire its event, grant its Pickup (if any) to the interactor, and
// disable it if consume_on_use. Returns false if it isn't an enabled interactable.
inline bool interact(World& w, Entity interactor, Entity target, GameplayEventBus* bus = nullptr) {
    Interactable* it = w.try_get<Interactable>(target);
    if (!it || !it->enabled) return false;
    if (Pickup* p = w.try_get<Pickup>(target)) {
        if (!w.has<Inventory>(interactor)) w.add<Inventory>(interactor, Inventory{});
        if (const WeaponDef* wd = find_weapon(p->item_id)) {
            // A gun: carried (a slot free), into the bag (every slot full), or
            // -- one already had -- a magazine of its ammunition.
            if(receive_weapon(w,interactor,wd->id,bus)==GunReceived::None && named_gear(wd->id))return false;
        } else {
            const int left = inventory_add(w.get<Inventory>(interactor), ItemInstance{p->item_id, p->quantity, p->rarity, p->affixes});
            if (left > 0) {
                p->quantity = left;
                return false;
            }
        }
        if (bus) { GameplayEvent ev; ev.name = "pickup"; ev.instigator = interactor; ev.target = target;
                   ev.value = static_cast<float>(p->quantity); ev.param = p->item_id; bus->publish(ev); }
    }
    // Who is its enemy gets nothing here, and drives nothing.
    if (w.has<Faction>(target) && are_hostile(w, target, interactor)) {
        if (bus) { GameplayEvent ev; ev.name = "refused"; ev.instigator = interactor; ev.target = target; ev.param = w.get<Faction>(target).faction; bus->publish(ev); }
        return false;
    }
    if (w.has<HarvestNode>(target) && !harvest(w, target, interactor, bus)) return false;
    // (These can add components: what is read of the target is read before.)
    const std::string event = it->event, prompt = it->prompt;
    // Who has something to say says it; quests and trade come from the dialogue then.
    if (!(w.has<Talker>(target) && start_talk(w, interactor, target, {}, bus))) {
        if (const QuestGiver* g = w.try_get<QuestGiver>(target)) { const std::string quest = g->quest; start_quest(w, interactor, quest, bus); }
        if (can_deal_with(w, target)) deal_with(w, interactor, target);
        if (w.has<Vehicle>(target) && !enter_vehicle(w, interactor, target, bus)) return false;
    }
    it = w.try_get<Interactable>(target);
    if (bus) { GameplayEvent ev; ev.name = event; ev.instigator = interactor; ev.target = target;
               ev.param = prompt; bus->publish(ev); }
    if (it->consume_on_use) it->enabled = false;
    return true;
}

// Interact with the nearest interactable in range of the interactor's Transform.
inline bool try_interact(World& w, Entity interactor, GameplayEventBus* bus = nullptr) {
    Transform* t = w.try_get<Transform>(interactor);
    if (!t) return false;
    const Entity tgt = nearest_interactable(w, t->position);
    return tgt != null_entity && interact(w, interactor, tgt, bus);
}

// ---------------- custom serialization ----------------
inline void serialize_interactable(const void* obj, std::vector<uint8_t>& out) {
    const auto& it = *static_cast<const Interactable*>(obj);
    detail::put_str(out, it.prompt);
    detail::put_str(out, it.event);
    detail::put_f32(out, it.range);
    const uint8_t en = it.enabled ? 1 : 0;        detail::put_bytes(out, &en, 1);
    const uint8_t co = it.consume_on_use ? 1 : 0; detail::put_bytes(out, &co, 1);
}
inline void deserialize_interactable(void* obj, const uint8_t* data, size_t n) {
    auto& it = *static_cast<Interactable*>(obj);
    const uint8_t* p = data; const uint8_t* e = data + n;
    if (!detail::get_str(p, e, it.prompt)) return;
    if (!detail::get_str(p, e, it.event))  return;
    detail::get_f32(p, e, it.range);
    uint8_t en = 1, co = 0;
    if (detail::get_bytes(p, e, &en, 1)) it.enabled = en != 0;
    if (detail::get_bytes(p, e, &co, 1)) it.consume_on_use = co != 0;
}
inline void serialize_pickup(const void* obj, std::vector<uint8_t>& out) {
    const auto& p = *static_cast<const Pickup*>(obj);
    detail::put_str(out, p.item_id);
    detail::put_i32(out, p.quantity);
    if (p.rarity || !p.affixes.empty())
        put_item_instance(out, ItemInstance{p.item_id, p.quantity, p.rarity, p.affixes});
}
inline void deserialize_pickup(void* obj, const uint8_t* data, size_t n) {
    auto& pk = *static_cast<Pickup*>(obj);
    const uint8_t* p = data; const uint8_t* e = data + n;
    if (!detail::get_str(p, e, pk.item_id)) return;
    detail::get_i32(p, e, pk.quantity);
    ItemInstance item;
    if (p < e && get_item_instance(p, e, item) && item.def_id == pk.item_id) {
        pk.rarity = item.rarity;
        pk.affixes = std::move(item.affixes);
    } else {
        pk.rarity = 0;
        pk.affixes.clear();
    }
}

inline void register_interaction_components() {
    register_authorable(with_names<Interactable>(make_authorable_custom<Interactable>("Interactable", &serialize_interactable, &deserialize_interactable)));
    register_authorable(make_authorable_custom<Pickup>("Pickup", &serialize_pickup, &deserialize_pickup));
}

}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::Interactable)
    GWS_REFLECT_FIELD(prompt)
    GWS_REFLECT_FIELD(event)
    GWS_REFLECT_FIELD(range)
    GWS_REFLECT_FIELD(enabled)
    GWS_REFLECT_FIELD(consume_on_use)
GWS_REFLECT_END()
