#pragma once

// ============================================================================
// Money, shops, and things to gather.
// ============================================================================
//
//   shop smith
//     name The Smith
//     sells sword_iron price 60
//     sells iron_ingot price 8 stock 20
//     buys 0.5                  he pays half of an item's value; 0: he buys nothing
//   end
//
// Money is an attribute ("Gold", or the shop's own `money`), so a HUD shows it as
// {player.Gold}. The Vendor component on an object names its shop, or lists its goods
// itself; what is left of each stays with the object and is saved with the game.
// Files: assets/gameplay/shops/*.shop.
// transfer_item moves things between two bags. A Harvest Node gives items when it is
// used, and again after a while.

#include "world.h"
#include "definition_text.h"
#include "gameplay_attributes.h"
#include "gameplay_items.h"
#include "gameplay_inventory.h"
#include "gameplay_events.h"
#include "gameplay_crafting.h"     // ItemStack, exchange_items
#include "authorable_components.h"
#include "component_serialize.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace schizo::ecs {

// ---------------- currency wallet (an attribute) ----------------
inline float wallet_balance(World& w, Entity e, const std::string& cur = "Gold") {
    const AttributeSet* a = w.try_get<AttributeSet>(e);
    return a ? a->get(cur) : 0.0f;
}
inline void wallet_add(World& w, Entity e, float amount, const std::string& cur = "Gold") {
    if (!w.has<AttributeSet>(e)) w.add<AttributeSet>(e, AttributeSet{});
    AttributeSet& a = w.get<AttributeSet>(e);
    if (!a.find(cur)) a.define(cur, 0.0f, 0.0f, 1e9f);
    a.adjust(cur, amount);
}
inline bool wallet_spend(World& w, Entity e, float amount, const std::string& cur = "Gold") {
    AttributeSet* a = w.try_get<AttributeSet>(e);
    if (!a || a->get(cur) < amount) return false;
    a->adjust(cur, -amount);
    return true;
}

// ---------------- shops ----------------
struct VendorEntry {
    std::string item_id;
    float price = -1.0f;             // below 0: what the item is worth
    int   stock = -1;                // below 0: never runs out
    bool operator==(const VendorEntry&) const = default;
};
struct ShopDef {
    std::string id, name;
    std::vector<VendorEntry> goods;
    float       buys = 0.5f;         // so much of an item's value it pays
    std::string money = "Gold";
    bool operator==(const ShopDef&) const = default;
};
inline const def::Fields& vendor_entry_fields() {
    using D = VendorEntry;
    using def::field;
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        field<&D::item_id>("", "item").names("item").required(),
        field<&D::price>("price", "price").range(-1, 1000000).drag(1).hint("Below 0: what the item is worth."),
        field<&D::stock>("stock", "how many there are").range(-1, 100000).hint("-1: never runs out."),
    });
    return f;
}
inline const def::Fields& shop_fields() {
    using D = ShopDef;
    using def::field;
    static const def::Fields f = def::describe<D>("shop", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::buys>("buys", "pays for things").range(0, 10).drag(0.01f).at_least(0).zero("buys nothing").hint("So much of an item's value: 0.5 is half."),
            field<&D::money>("money", "money").hint("The attribute that is paid with."),
        }),
        def::under("Sells", {
            def::list<&D::goods>("sells", "item", &vendor_entry_fields).in_parts().only_if([](const void* p) { return !static_cast<const VendorEntry*>(p)->item_id.empty(); }),
        }),
    });
    return f;
}
inline std::vector<ShopDef> parse_shops_text(const std::string& text) { return def::read_blocks<ShopDef>(shop_fields(), text); }
inline std::vector<ShopDef>& shop_registry() { static std::vector<ShopDef> r; return r; }
inline const ShopDef* find_shop(const std::string& id) {
    for (const auto& e : shop_registry()) if (e.id == id) return &e;
    return nullptr;
}

struct Vendor {
    std::vector<VendorEntry> entries;
    float       sell_ratio = 0.5f;   // so much of an item's value it pays
    std::string currency   = "Gold";
    std::string shop;                // a shop file: the rest comes from there when it is first used
};
/// The vendor with its goods: the first time they come from its shop file.
inline Vendor* open_vendor(World& w, Entity e) {
    Vendor* v = w.valid(e) ? w.try_get<Vendor>(e) : nullptr;
    if (const ShopDef* d = v && v->entries.empty() && !v->shop.empty() ? find_shop(v->shop) : nullptr) {
        v->entries    = d->goods;
        v->sell_ratio = d->buys;
        v->currency   = d->money;
    }
    return v;
}
inline float price_of(const VendorEntry& e) {
    const ItemDef* d = e.price < 0.0f ? find_item(e.item_id) : nullptr;
    return e.price >= 0.0f ? e.price : d ? d->value : 0.0f;
}
/// What a vendor pays for one of these; 0: it does not want it.
inline float pays_for(const Vendor& v, const std::string& item_id) {
    const ItemDef* d = find_item(item_id);
    return d ? d->value * v.sell_ratio : 0.0f;
}
inline void tell_trade(GameplayEventBus* bus, const char* what, Entity who, Entity vendor, const std::string& item, float money) {
    if (!bus) return;
    GameplayEvent ev;
    ev.name = what; ev.instigator = who; ev.target = vendor; ev.value = money; ev.param = item;
    bus->publish(ev);
}
/// All of it or nothing: false when it is sold out, too dear, or there is no room in the bag.
inline bool vendor_buy(World& w, Entity vendor, Entity buyer, const std::string& item_id,
                       int qty = 1, GameplayEventBus* bus = nullptr) {
    Vendor* v = open_vendor(w, vendor);
    if (!v || qty <= 0) return false;
    const auto it = std::find_if(v->entries.begin(), v->entries.end(), [&](const VendorEntry& e) { return e.item_id == item_id; });
    if (it == v->entries.end() || (it->stock >= 0 && it->stock < qty)) return false;
    const std::size_t at = static_cast<std::size_t>(it - v->entries.begin());
    const float cost = price_of(*it) * static_cast<float>(qty);
    const std::string money = v->currency;
    if (wallet_balance(w, buyer, money) < cost || !exchange_items(w, buyer, {}, {{item_id, qty}})) return false;
    if (cost > 0.0f) wallet_spend(w, buyer, cost, money);
    if (int& stock = w.get<Vendor>(vendor).entries[at].stock; stock >= 0) stock -= qty;   // (the bag may have moved it)
    tell_trade(bus, "vendor.buy", buyer, vendor, item_id, cost);
    return true;
}
inline bool vendor_sell(World& w, Entity vendor, Entity seller, const std::string& item_id,
                        int qty = 1, GameplayEventBus* bus = nullptr) {
    const Vendor* v = open_vendor(w, vendor);
    if (!v || qty <= 0) return false;
    const float pay = pays_for(*v, item_id) * static_cast<float>(qty);
    const std::string money = v->currency;
    if (pay <= 0.0f || !w.has<Inventory>(seller) || !exchange_items(w, seller, {{item_id, qty}}, {})) return false;
    wallet_add(w, seller, pay, money);
    tell_trade(bus, "vendor.sell", seller, vendor, item_id, pay);
    return true;
}

// ---------------- item transfer (containers / trade basis) ----------------
// Move up to `qty` of item from one inventory to another. Returns how many moved.
inline int transfer_item(World& w, Entity from, Entity to, const std::string& item_id, int qty) {
    Inventory* fi = w.try_get<Inventory>(from);
    if (!fi || qty <= 0) return 0;
    const int move = std::min(qty, inventory_count(*fi, item_id));
    if (move <= 0) return 0;
    if (!w.has<Inventory>(to)) w.add<Inventory>(to, Inventory{});
    const int leftover = inventory_add(w.get<Inventory>(to), ItemInstance{item_id, move, 0, {}});
    const int moved = move - leftover;
    inventory_remove(*fi, item_id, moved);
    return moved;
}

// ---------------- harvest / gathering node ----------------
struct HarvestNode {
    std::string item_id;
    int   min_qty = 1, max_qty = 1;
    float respawn = 5.0f;    // seconds until it can be harvested again
    float cooldown = 0.0f;   // runtime: >0 = depleted
    uint32_t times = 0;      // runtime: how often, for another amount each time
};

/// Into the harvester's bag, once per respawn. False: nothing there yet, or no room at all.
inline bool harvest(World& w, Entity node, Entity harvester, GameplayEventBus* bus = nullptr) {
    HarvestNode* n = w.try_get<HarvestNode>(node);
    if (!n || n->cooldown > 0.0f) return false;
    Rng rng((static_cast<uint64_t>(node) << 20) + ++n->times);
    const int wanted = rng.range_i(n->min_qty, n->max_qty);
    if (!w.has<Inventory>(harvester)) w.add<Inventory>(harvester, Inventory{});
    const int qty = wanted - inventory_add(w.get<Inventory>(harvester), ItemInstance{n->item_id, wanted, 0, {}});
    if (qty <= 0) return false;
    n->cooldown = n->respawn;
    if (bus) { GameplayEvent ev; ev.name = "harvest.done"; ev.instigator = harvester; ev.target = node;
               ev.value = static_cast<float>(qty); ev.param = n->item_id; bus->publish(ev); }
    return true;
}
inline void tick_harvest(World& w, float dt) {
    w.each<HarvestNode>([&](Entity, HarvestNode& n) {
        if (n.cooldown > 0.0f) n.cooldown = std::max(0.0f, n.cooldown - dt);
    });
}

// ---------------- custom serialization (authorable components) ----------------
inline void serialize_vendor(const void* obj, std::vector<uint8_t>& out) {
    const auto& v = *static_cast<const Vendor*>(obj);
    uint32_t n = static_cast<uint32_t>(v.entries.size()); detail::put_bytes(out, &n, 4);
    for (const auto& en : v.entries) { detail::put_str(out, en.item_id); detail::put_f32(out, en.price); detail::put_i32(out, en.stock); }
    detail::put_f32(out, v.sell_ratio);
    detail::put_str(out, v.currency);
    detail::put_str(out, v.shop);
}
inline void deserialize_vendor(void* obj, const uint8_t* data, size_t n) {
    auto& v = *static_cast<Vendor*>(obj); v.entries.clear();
    const uint8_t* p = data; const uint8_t* e = data + n;
    uint32_t ne = 0; if (!detail::get_bytes(p, e, &ne, 4)) return;
    for (uint32_t i = 0; i < ne; ++i) {
        VendorEntry en;
        if (!detail::get_str(p, e, en.item_id)) return;
        if (!detail::get_f32(p, e, en.price))   return;
        if (!detail::get_i32(p, e, en.stock))   return;
        v.entries.push_back(std::move(en));
    }
    detail::get_f32(p, e, v.sell_ratio);
    detail::get_str(p, e, v.currency);
    detail::get_str(p, e, v.shop);           // (before 0.9.63 there is none)
}
inline void serialize_station(const void* obj, std::vector<uint8_t>& out) { detail::put_str(out, static_cast<const CraftingStation*>(obj)->kind); }
inline void deserialize_station(void* obj, const uint8_t* data, size_t n) {
    const uint8_t* p = data;
    detail::get_str(p, data + n, static_cast<CraftingStation*>(obj)->kind);
}
inline void serialize_harvest(const void* obj, std::vector<uint8_t>& out) {
    const auto& h = *static_cast<const HarvestNode*>(obj);
    detail::put_str(out, h.item_id);
    detail::put_i32(out, h.min_qty);
    detail::put_i32(out, h.max_qty);
    detail::put_f32(out, h.respawn);
}
inline void deserialize_harvest(void* obj, const uint8_t* data, size_t n) {
    auto& h = *static_cast<HarvestNode*>(obj);
    const uint8_t* p = data; const uint8_t* e = data + n;
    if (!detail::get_str(p, e, h.item_id)) return;
    detail::get_i32(p, e, h.min_qty);
    detail::get_i32(p, e, h.max_qty);
    detail::get_f32(p, e, h.respawn);
    h.cooldown = 0.0f;
}

inline void register_economy_components() {
    register_authorable(with_names<Vendor>(make_authorable_custom<Vendor>("Vendor", &serialize_vendor, &deserialize_vendor)));
    register_authorable(with_names<CraftingStation>(make_authorable_custom<CraftingStation>("Crafting Station", &serialize_station, &deserialize_station)));
    register_authorable(with_names<HarvestNode>(make_authorable_custom<HarvestNode>("Harvest Node", &serialize_harvest, &deserialize_harvest)));
}

}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::Vendor)
    GWS_REFLECT_FIELD(shop)
    GWS_REFLECT_FIELD(sell_ratio)
    GWS_REFLECT_FIELD(currency)
GWS_REFLECT_END()
GWS_REFLECT_BEGIN(schizo::ecs::CraftingStation)
    GWS_REFLECT_FIELD(kind)
GWS_REFLECT_END()
GWS_REFLECT_BEGIN(schizo::ecs::HarvestNode)
    GWS_REFLECT_FIELD(item_id)
    GWS_REFLECT_FIELD(min_qty)
    GWS_REFLECT_FIELD(max_qty)
    GWS_REFLECT_FIELD(respawn)
GWS_REFLECT_END()
