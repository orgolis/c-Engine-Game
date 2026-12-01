#pragma once

// ============================================================================
// Weapon loadout -- the guns a player carries; one of them is in hand.
// ============================================================================
//
// WeaponState is the gun in hand (its magazine, cooldown, recoil). The
// WeaponLoadout lists the guns carried, each in its slot, with the rounds left
// in each magazine, so switching back finds a gun as it was left. Switching
// puts the gun in hand away and draws another: it fires once its draw time
// (`draw` in its weapon block) has passed.
//
// Weapon slots: `max_slots` limits how many guns are carried (0: any number).
// A slot keeps its place when it is emptied, so the keys for slots 1, 2, 3
// stay with them. Guns beyond the slots go into the bag (the Inventory) as
// items with the gun's id; using one there (Use Item, Equip Weapon) puts it
// into a slot -- the first empty one, or in place of the gun in hand -- and
// what was there goes into the bag. A gun's magazine goes into and comes out
// of the bag as its ammunition, so no rounds are made or lost on the way.
//
// An entity with a WeaponState and no loadout carries just that gun; the
// loadout is made the first time it is needed.
//
// Picking up a gun (a Pickup whose item is a weapon's id): receive_weapon.
// Checked by tools/gameplay_check.

#include "world.h"
#include "gameplay_events.h"
#include "gameplay_inventory.h"
#include "gameplay_weapons.h"
#include "authorable_components.h"
#include "component_serialize.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace schizo::ecs {

struct LoadoutSlot {
    std::string weapon_id;         // "": an empty slot
    int         ammo_in_mag = 0;   // while it is put away
    ItemInstance item;
};
struct WeaponLoadout {
    std::vector<LoadoutSlot> slots;
    int current = 0;               // the one in hand (-1: the hand is empty)
    int last = -1;                 // the one in hand before (Last Weapon)
    int max_slots = 0;             // how many guns can be carried (0: any number)
};

inline bool slot_filled(const WeaponLoadout& l, int i) {
    return i >= 0 && i < static_cast<int>(l.slots.size()) && !l.slots[static_cast<size_t>(i)].weapon_id.empty();
}
inline int loadout_index(const WeaponLoadout& l, const std::string& id) {
    if (id.empty()) return -1;
    for (size_t i = 0; i < l.slots.size(); ++i)
        if (l.slots[i].weapon_id == id) return static_cast<int>(i);
    return -1;
}
inline int loadout_count(const WeaponLoadout& l) {
    int n = 0;
    for (const auto& s : l.slots) n += s.weapon_id.empty() ? 0 : 1;
    return n;
}
/// Where another gun would go: the first empty slot, or a new one while there
/// is room. -1 when every slot is full.
inline int loadout_free_slot(const WeaponLoadout& l) {
    const int n = static_cast<int>(l.slots.size());
    for (int i = 0; i < n && (l.max_slots <= 0 || i < l.max_slots); ++i)
        if (l.slots[static_cast<size_t>(i)].weapon_id.empty()) return i;
    return l.max_slots <= 0 || n < l.max_slots ? n : -1;
}

/// What to call an item or a gun in the bag: its name, else its id.
inline std::string carried_name(const std::string& id) {
    if (const ItemDef* d = find_item(id)) return d->name;
    if (const WeaponDef* d = find_weapon(id)) return d->name;
    return id;
}
/// A gun in a line: "24 damage, 12 rounds, 400 rpm" (x pellets for a shotgun).
inline std::string weapon_summary(const WeaponDef& d) {
    if (!d.ratings.empty()) {
        std::string line;
        for (size_t i = 0; i < d.ratings.size(); ++i) {
            const auto& r = d.ratings[i];
            const auto end = d.ratings.begin() + i;
            if (std::any_of(d.ratings.begin(), end, [&](const WeaponRating& earlier) { return earlier.label == r.label; })) continue;
            if (!line.empty()) line += "   ";
            line += r.label + " " + std::to_string(r.points);
        }
        if (!d.melee) line += "   RPM " + std::to_string(int(d.rpm)) + "   Magazine " + std::to_string(d.mag_size);
        return line;
    }
    return std::to_string(static_cast<int>(d.damage)) + " damage" +
           (d.pellets > 1 ? " x" + std::to_string(d.pellets) : std::string()) + ", " + std::to_string(d.mag_size) +
           " rounds, " + std::to_string(static_cast<int>(d.rpm)) + " rpm";
}

inline std::string weapon_units(const WeaponDef& d, const AttributeSet* attrs) {
    if (d.ratings.empty()) return {};
    const float damage = d.damage * damage_bonus(attrs, "WeaponDamage");
    const float draw = d.draw_time / std::max(0.01f, 1.0f + bonus_stat(attrs, "DrawSpeed") / 100.0f);
    char line[220];
    if (d.melee) {
        std::snprintf(line, sizeof line, "%.1f base hit   %.2f m reach   %.2f s draw", damage, d.melee_reach, draw);
    } else {
        const float reload = d.reload_time / std::max(0.1f, 1.0f + bonus_stat(attrs, "ReloadSpeed") / 100.0f);
        const float aim = d.ads_time / std::max(0.01f, 1.0f + bonus_stat(attrs, "AimSpeed") / 100.0f);
        std::snprintf(line, sizeof line, "%.1f x%d hit   %.0f m   %.2f s reload   %.2f s draw   %.2f s aim   %.2f deg recoil   %.2fx zoom",
                      damage, d.pellets, d.range, reload, draw, aim, d.recoil_pitch, 1.0f / std::max(0.01f, d.ads_fov_scale));
    }
    return line;
}

inline ItemInstance carried_instance(const LoadoutSlot& s) {
    ItemInstance out=s.item;if(out.def_id.empty()){out.def_id=s.weapon_id;if(auto* d=find_item(out.def_id))out.rarity=d->rarity;}
    out.quantity=1;return out;
}
inline void restore_sockets(WeaponState& ws,const ItemInstance& item){
    ws.sockets.clear();
    for(auto& affix:item.affixes)if(affix.name=="@socket")ws.sockets.push_back(affix.attribute);
}
inline std::string weapon_change_error(const WeaponLoadout& l,int replacing,const std::string& id) {
    std::map<int,int> counts;
    for(int i=0;i<int(l.slots.size());++i)if(i!=replacing)if(auto* d=find_item(l.slots[i].weapon_id))++counts[d->rarity];
    if(auto* d=find_item(id))++counts[d->rarity];
    return rarity_error(counts,false);
}
/// The entity's loadout, made from the gun in hand when there is none yet,
/// and kept pointing at the gun in hand. Null when it has neither.
inline WeaponLoadout* ensure_loadout(World& w, Entity e) {
    const WeaponState* ws = w.try_get<WeaponState>(e);
    if (!w.has<WeaponLoadout>(e)) {
        if (!ws || ws->weapon_id.empty()) return nullptr;
        WeaponLoadout l;
        l.slots.push_back({ws->weapon_id, ws->ammo_in_mag});
        w.add<WeaponLoadout>(e, l);
        ws = w.try_get<WeaponState>(e);
    }
    WeaponLoadout& l = w.get<WeaponLoadout>(e);
    if (l.max_slots > 0 && static_cast<int>(l.slots.size()) < l.max_slots) l.slots.resize(static_cast<size_t>(l.max_slots));
    if (ws && !ws->weapon_id.empty()) {
        int i = slot_filled(l,l.current) && l.slots[l.current].weapon_id==ws->weapon_id ? l.current : loadout_index(l, ws->weapon_id);
        if (i < 0) {   // put in hand some other way (a script, an older save)
            i = loadout_free_slot(l);
            if (i < 0) i = static_cast<int>(l.slots.size());   // over the limit rather than lost
            if (i >= static_cast<int>(l.slots.size())) l.slots.resize(static_cast<size_t>(i) + 1);
            l.slots[static_cast<size_t>(i)] = {ws->weapon_id, ws->ammo_in_mag};
        }
        l.current = i;
        if(named_gear(ws->weapon_id))restore_sockets(w.get<WeaponState>(e),l.slots[i].item);
    } else {
        l.current = -1;
    }
    if (!slot_filled(l, l.last) || l.last == l.current) l.last = -1;
    return &l;
}

namespace loadout_detail {
/// The gun in hand's rounds into its slot (and what a reload took out of the bag).
inline void settle_hand(World& w, Entity e, WeaponLoadout& l) {
    WeaponState* ws = w.try_get<WeaponState>(e);
    if (!ws || !slot_filled(l, l.current) || l.slots[static_cast<size_t>(l.current)].weapon_id != ws->weapon_id) return;
    if (Inventory* inv = w.try_get<Inventory>(e)) sync_ammo_with_inventory(*ws, *inv);
    l.slots[static_cast<size_t>(l.current)].ammo_in_mag = ws->ammo_in_mag;
}
/// The gun at `index`, and the rounds in its magazine (as its ammunition),
/// into `inv`; the slot is emptied. Nothing changes when they do not fit.
inline bool into_bag(WeaponLoadout& l, int index, Inventory& inv) {
    if (!slot_filled(l, index)) return false;
    LoadoutSlot& s = l.slots[static_cast<size_t>(index)];
    Inventory trial = inv;
    ItemInstance item=carried_instance(s);
    const bool preserve=named_gear(s.weapon_id);
    if(preserve)item.affixes.push_back({"",float(s.ammo_in_mag),"@mag"});
    if (inventory_add(trial, item) > 0) return false;
    const WeaponDef* d = find_weapon(s.weapon_id);
    if (!preserve && d && !d->ammo_item.empty() && s.ammo_in_mag > 0 &&
        inventory_add(trial, ItemInstance{d->ammo_item, s.ammo_in_mag, 0, {}}) > 0)
        return false;
    inv = std::move(trial);
    s = LoadoutSlot{};
    if (l.last == index) l.last = -1;
    return true;
}
inline Inventory& bag_of(World& w, Entity e) {
    if (!w.has<Inventory>(e)) w.add<Inventory>(e, Inventory{});
    return w.get<Inventory>(e);
}
}  // namespace loadout_detail

/// Put the gun in hand away and draw the one at `index`. False when there is
/// no gun there or it is already in hand.
inline bool select_weapon(World& w, Entity e, int index, GameplayEventBus* bus = nullptr) {
    WeaponLoadout* l = ensure_loadout(w, e);
    if (!l || !slot_filled(*l, index)) return false;
    WeaponState* ws = w.try_get<WeaponState>(e);
    if (ws && index == l->current && ws->weapon_id == l->slots[static_cast<size_t>(index)].weapon_id) return false;
    loadout_detail::settle_hand(w, e, *l);   // rounds loaded since the last frame leave the bag first
    l->last = l->current;
    l->current = index;
    const LoadoutSlot& s = l->slots[static_cast<size_t>(index)];
    WeaponState drawn;
    drawn.weapon_id = s.weapon_id;
    restore_sockets(drawn,s.item);
    drawn.ammo_in_mag = s.ammo_in_mag;
    const WeaponDef* d = find_weapon(s.weapon_id);
    drawn.cooldown = d ? std::max(0.0f, d->draw_time) / std::max(0.01f, 1.0f + bonus_stat(w.try_get<AttributeSet>(e), "DrawSpeed") / 100.0f) : 0.0f;   // drawing it
    if(d && !drawn.sockets.empty()){auto adjusted=*d;socket_ratings(adjusted,drawn.sockets);if(d->draw_time>0)drawn.cooldown*=adjusted.draw_time/d->draw_time;}
    const auto* before=ws?find_weapon(ws->weapon_id):nullptr;
    if (ws) *ws = drawn;
    else w.add<WeaponState>(e, drawn);
    gear_signal(w,e,"draw",null_entity,bus);
    if(before && !before->melee && d && d->melee)gear_signal(w,e,"draw_melee_from_gun",null_entity,bus);
    if (bus) {
        GameplayEvent ev; ev.name = "weapon.switched"; ev.target = e; ev.param = s.weapon_id;
        ev.value = static_cast<float>(index);
        bus->publish(ev);
    }
    return true;
}

/// The next (+1) or previous (-1) gun carried, round the slots (empty ones skipped).
inline bool cycle_weapon(World& w, Entity e, int step, GameplayEventBus* bus = nullptr) {
    WeaponLoadout* l = ensure_loadout(w, e);
    if (!l || step == 0 || l->slots.empty()) return false;
    const int n = static_cast<int>(l->slots.size()), dir = step > 0 ? 1 : -1;
    int i = l->current >= 0 ? l->current : (dir > 0 ? -1 : n);
    for (int k = 0; k < n; ++k) {
        i = ((i + dir) % n + n) % n;
        if (i != l->current && slot_filled(*l, i)) return select_weapon(w, e, i, bus);
    }
    return false;
}

/// Back to the gun in hand before this one.
inline bool last_weapon(World& w, Entity e, GameplayEventBus* bus = nullptr) {
    WeaponLoadout* l = ensure_loadout(w, e);
    return l && slot_filled(*l, l->last) && select_weapon(w, e, l->last, bus);
}

/// Carry a gun from now on (with a full magazine), in the first empty slot.
/// An empty hand takes it. False when it is unknown, already carried, or
/// every slot is full.
inline bool give_weapon(World& w, Entity e, const std::string& id, GameplayEventBus* bus = nullptr) {
    const WeaponDef* d = find_weapon(id);
    if (!d) return false;
    WeaponLoadout* l = ensure_loadout(w, e);
    if (!l) {
        WeaponState ws;
        ws.weapon_id = id;
        ws.ammo_in_mag = d->mag_size;
        if (w.has<WeaponState>(e)) w.get<WeaponState>(e) = ws;
        else w.add<WeaponState>(e, ws);
        ensure_loadout(w, e);
    } else {
        if (loadout_index(*l, id) >= 0) return false;
        const int at = loadout_free_slot(*l);
        if (at < 0 || gear_denied(bus,e,weapon_change_error(*l,at,id))) return false;
        if (at >= static_cast<int>(l->slots.size())) l->slots.resize(static_cast<size_t>(at) + 1);
        l->slots[static_cast<size_t>(at)] = {id, d->mag_size};
        if (l->current < 0) select_weapon(w, e, at, bus);
    }
    if (bus) { GameplayEvent ev; ev.name = "weapon.given"; ev.target = e; ev.param = id; bus->publish(ev); }
    return true;
}

/// Put the gun at `index` into the bag (the rounds in its magazine go back
/// to its ammunition). When it was in hand, the gun in hand before it is
/// drawn, or another one, or the hand stays empty. False when there is no gun
/// there or the bag has no room.
inline bool stow_weapon(World& w, Entity e, int index, GameplayEventBus* bus = nullptr) {
    WeaponLoadout* l = ensure_loadout(w, e);
    if (!l || !slot_filled(*l, index)) return false;
    loadout_detail::settle_hand(w, e, *l);
    const std::string id = l->slots[static_cast<size_t>(index)].weapon_id;
    const bool was_in_hand = index == l->current;
    const int before = l->last;
    if (!loadout_detail::into_bag(*l, index, loadout_detail::bag_of(w, e))) return false;
    if (was_in_hand) {
        if (WeaponState* ws = w.try_get<WeaponState>(e)) *ws = WeaponState{};
        l->current = -1;
        l->last = -1;
        int next = slot_filled(*l, before) ? before : -1;
        for (int i = 0; next < 0 && i < static_cast<int>(l->slots.size()); ++i)
            if (slot_filled(*l, i)) next = i;
        if (next >= 0) select_weapon(w, e, next, bus);
    }
    if (bus) {
        GameplayEvent ev; ev.name = "weapon.stowed"; ev.target = e; ev.param = id; ev.value = static_cast<float>(index);
        bus->publish(ev);
    }
    return true;
}

/// Take a gun out of the bag into a weapon slot: `slot` (from 0), or with -1
/// the first empty one -- and with every slot full, the gun in hand's. What
/// was in that slot goes into the bag. Its magazine is loaded from the bag's
/// rounds (a gun without an ammunition item comes full). It is drawn when it
/// took the place of the gun in hand or the hand was empty. False when it is
/// not in the bag, not a gun, already carried, or there is no room in the bag
/// for what it replaces.
inline bool equip_weapon_from_inventory(World& w, Entity e, const std::string& id, int slot = -1,
                                        GameplayEventBus* bus = nullptr,int bag_index=-1) {
    const WeaponDef* d = find_weapon(id);
    Inventory* inv = w.try_get<Inventory>(e);
    if (!d || !inv || inventory_count(*inv, id) <= 0) return false;
    WeaponLoadout* l = ensure_loadout(w, e);
    if (!l) {
        w.add<WeaponLoadout>(e, WeaponLoadout{});
        l = ensure_loadout(w, e);
        inv = w.try_get<Inventory>(e);
    }
    if (!named_gear(id) && loadout_index(*l, id) >= 0) return false;
    if (slot >= 0 && l->max_slots > 0 && slot >= l->max_slots) return false;
    int at = slot >= 0 ? slot : loadout_free_slot(*l);
    if (at < 0) at = l->current >= 0 ? l->current : 0;
    const bool to_hand = at == l->current || l->current < 0;
    loadout_detail::settle_hand(w, e, *l);
    Inventory trial = *inv;
    if(gear_denied(bus,e,weapon_change_error(*l,at,id)))return false;
    if(bag_index<0)for(size_t i=0;i<trial.items.size();++i)if(trial.items[i].def_id==id){bag_index=int(i);break;}
    if(bag_index<0 || bag_index>=int(trial.items.size()) || trial.items[bag_index].def_id!=id)return false;
    ItemInstance chosen=trial.items[bag_index];chosen.quantity=1;
    if(--trial.items[bag_index].quantity<=0)trial.items.erase(trial.items.begin()+bag_index);
    if (slot_filled(*l, at) && !loadout_detail::into_bag(*l, at, trial)) return false;
    int mag=-1;
    for(auto it=chosen.affixes.begin();it!=chosen.affixes.end();++it)if(it->name=="@mag"){
        mag=std::clamp(int(it->amount),0,d->mag_size);chosen.affixes.erase(it);break;
    }
    if(mag<0)mag=d->ammo_item.empty()?d->mag_size:inventory_remove(trial,d->ammo_item,d->mag_size);
    *inv = std::move(trial);
    if (at >= static_cast<int>(l->slots.size())) l->slots.resize(static_cast<size_t>(at) + 1);
    l->slots[static_cast<size_t>(at)] = {id, mag,chosen};
    if (to_hand) {
        if (WeaponState* ws = w.try_get<WeaponState>(e))
            if (at == l->current) *ws = WeaponState{};   // the gun it replaced has left the hand
        select_weapon(w, e, at, bus);
    }
    if (bus) {
        GameplayEvent ev; ev.name = "weapon.equipped"; ev.target = e; ev.param = id; ev.value = static_cast<float>(at);
        bus->publish(ev);
    }
    return true;
}

/// A gun found or given. Carried when a slot is free; with every slot full it
/// goes into the bag, with a magazine of its rounds. One already carried or in
/// the bag gives a magazine of its rounds instead (when `ammo_if_had`).
enum class GunReceived { None, Carried, Bagged, Ammo };
inline GunReceived receive_weapon(World& w, Entity e, const std::string& id, GameplayEventBus* bus = nullptr,
                                  bool ammo_if_had = true) {
    const WeaponDef* d = find_weapon(id);
    if (!d) return GunReceived::None;
    const WeaponLoadout* l = ensure_loadout(w, e);
    const bool carried = l && loadout_index(*l, id) >= 0;
    Inventory& inv = loadout_detail::bag_of(w, e);
    const ItemInstance rounds{d->ammo_item, std::max(1, d->mag_size), 0, {}};
    if (!named_gear(id) && (carried || inventory_count(inv, id) > 0)) {
        if (!ammo_if_had || d->ammo_item.empty()) return GunReceived::None;
        inventory_add(inv, rounds);
        return GunReceived::Ammo;
    }
    if (give_weapon(w, e, id, bus)) return GunReceived::Carried;
    Inventory& bag = loadout_detail::bag_of(w, e);
    Inventory trial = bag;
    ItemInstance incoming{id,1,find_item(id)?find_item(id)->rarity:0,{}};
    if(named_gear(id))incoming.affixes.push_back({"",float(d->mag_size),"@mag"});
    if (inventory_add(trial,incoming)>0)return GunReceived::None;
    if (!named_gear(id) && !d->ammo_item.empty()) inventory_add(trial, rounds);
    bag = std::move(trial);
    if (bus) { GameplayEvent ev; ev.name = "weapon.bagged"; ev.target = e; ev.param = id; bus->publish(ev); }
    return GunReceived::Bagged;
}

/// How many guns can be carried (0: any number). Guns beyond the new number
/// go into the bag, the last ones first (never the one in hand), and those
/// left beyond the slots move into empty ones.
inline void set_weapon_slots(World& w, Entity e, int count) {
    count = std::max(0, count);
    WeaponLoadout* l = ensure_loadout(w, e);
    if (!l) {
        w.add<WeaponLoadout>(e, WeaponLoadout{});
        l = &w.get<WeaponLoadout>(e);
        l->current = -1;
    }
    l->max_slots = count;
    if (count > 0) {
        loadout_detail::settle_hand(w, e, *l);
        Inventory& inv = loadout_detail::bag_of(w, e);
        for (int i = static_cast<int>(l->slots.size()) - 1; i >= 0 && loadout_count(*l) > count; --i)
            if (i != l->current) loadout_detail::into_bag(*l, i, inv);
        for (int i = count; i < static_cast<int>(l->slots.size()); ++i) {
            if (!slot_filled(*l, i)) continue;
            for (int j = 0; j < count; ++j)
                if (!slot_filled(*l, j)) {
                    l->slots[static_cast<size_t>(j)] = l->slots[static_cast<size_t>(i)];
                    l->slots[static_cast<size_t>(i)] = LoadoutSlot{};
                    if (l->current == i) l->current = j;
                    if (l->last == i) l->last = j;
                    break;
                }
        }
        while (static_cast<int>(l->slots.size()) > count && l->slots.back().weapon_id.empty()) l->slots.pop_back();
    }
    ensure_loadout(w, e);
}

// ---- the component ------------------------------------------------------------------------
inline void serialize_loadout(const void* obj, std::vector<uint8_t>& out) {
    const auto& l = *static_cast<const WeaponLoadout*>(obj);
    detail::put_i32(out, 3);
    detail::put_i32(out, static_cast<int32_t>(l.slots.size()));
    for (const auto& s : l.slots) { detail::put_str(out, s.weapon_id); detail::put_i32(out, s.ammo_in_mag); }
    detail::put_i32(out, l.current);
    detail::put_i32(out, l.last);
    detail::put_i32(out, l.max_slots);
    for(auto& slot:l.slots)put_item_instance(out,carried_instance(slot));
}
inline void deserialize_loadout(void* obj, const uint8_t* data, size_t n) {
    auto& l = *static_cast<WeaponLoadout*>(obj);
    l = WeaponLoadout{};
    const uint8_t* p = data;
    const uint8_t* e = data + n;
    int32_t version = 0, count = 0;
    if (!detail::get_i32(p, e, version) || !detail::get_i32(p, e, count)) return;
    for (int32_t i = 0; i < count; ++i) {
        LoadoutSlot s;
        if (!detail::get_str(p, e, s.weapon_id) || !detail::get_i32(p, e, s.ammo_in_mag)) return;
        l.slots.push_back(std::move(s));
    }
    int32_t cur = 0, last = -1, max_slots = 0;
    if (detail::get_i32(p, e, cur)) l.current = cur;
    if (detail::get_i32(p, e, last)) l.last = last;
    if (version >= 2 && detail::get_i32(p, e, max_slots)) l.max_slots = std::max(0, max_slots);
    if(version>=3)for(auto& slot:l.slots)if(!get_item_instance(p,e,slot.item))break;
}

// Using a gun in the bag (Use Item) puts it into a weapon slot.
inline const bool kWeaponItemUse = [] {
    weapon_item_use() = [](World& w, Entity e,size_t index, GameplayEventBus* bus) {
        auto* bag=w.try_get<Inventory>(e);
        if(!bag || index>=bag->items.size())return false;
        const std::string id=bag->items[index].def_id;
        return equip_weapon_from_inventory(w,e,id,-1,bus,int(index));
    };
    return true;
}();

inline void register_loadout_components() {
    (void)kWeaponItemUse;
    register_authorable(make_authorable_custom<WeaponLoadout>("Weapon Loadout", &serialize_loadout, &deserialize_loadout));
}

}  // namespace schizo::ecs
