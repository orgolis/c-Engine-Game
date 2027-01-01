#pragma once

// ============================================================================
// What players can build, and machines that work by themselves.
// ============================================================================
//
//   building smelter
//     name Smelter
//     about Melts ore into ingots.
//     kind Machines
//     prefab assets/prefabs/smelter.prefab
//     costs iron_ingot 2
//     grid 1                    placed at whole metres
//     turn 90                   a press of the key turns it so far
//     known skill.engineer      only with this tag
//   end
//
// Files: assets/gameplay/buildings/*.building. What the building does, its prefab says:
// an Extractor digs something up, a Machine runs a recipe (with `time`), a Generator gives
// power to all machines, a Conveyor takes things from what stands behind it to what stands
// in front, a Storage keeps them. Placing one is the editor's part (play_building.h).

#include "world.h"
#include "components.h"           // Transform, LocalToWorld
#include "definition_text.h"
#include "gameplay_events.h"
#include "gameplay_items.h"
#include "gameplay_inventory.h"
#include "gameplay_economy.h"     // transfer_item
#include "gameplay_crafting.h"    // ItemStack, RecipeDef
#include "authorable_components.h"
#include "component_serialize.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::ecs {

// ---------------- what can be built ----------------
struct BuildableDef {
    std::string id, name, about;
    std::string kind;              // its heading in the build screen
    std::string icon;
    std::string prefab;            // what stands there then
    std::vector<ItemStack> cost;
    float gives_back = 1.0f;       // the share of the cost that taking it down returns
    float grid  = 1.0f;            // metres; 0: anywhere
    float turn  = 90.0f;           // degrees a press turns it
    float reach = 8.0f;            // metres from the player
    std::string require_tag;       // "": everyone can build it
    bool operator==(const BuildableDef&) const = default;
};
inline const def::Fields& building_fields() {
    using D = BuildableDef;
    using def::field;
    static const auto some = [](const void* p) { return !static_cast<const ItemStack*>(p)->item_id.empty(); };
    static const def::Fields f = def::describe<D>("building", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::about>("about", "about").text(),
            field<&D::kind>("kind", "kind").text().hint("Its heading in the build screen: Machines, Walls."),
            field<&D::icon>("icon", "icon").text().names("image"),
            field<&D::prefab>("prefab", "prefab").text().names("prefab").hint("What stands there once it is built."),
        }),
        def::under("Costs", {
            def::list<&D::cost>("costs", "item", &item_stack_fields).only_if(some),
            field<&D::gives_back>("gives_back", "given back").range(0, 1).hint("The share of the cost that taking it down returns."),
        }),
        def::under("Placing", {
            field<&D::grid>("grid", "grid").unit("m").range(0, 100).hint("Placed at multiples of this. 0: anywhere."),
            field<&D::turn>("turn", "turn").unit("deg").range(0, 180).hint("How far one press of the key turns it."),
            field<&D::reach>("reach", "reach").unit("m").range(1, 100).hint("How far from the player it can stand."),
            field<&D::require_tag>("known", "only with the tag").hint("A gameplay tag that a skill, a perk or a quest gives. Empty: everyone."),
        }),
    });
    return f;
}
inline std::vector<BuildableDef> parse_buildings_text(const std::string& text) { return def::read_blocks<BuildableDef>(building_fields(), text); }

inline std::vector<BuildableDef>& buildable_registry() { static std::vector<BuildableDef> r; return r; }
inline void register_buildable(const BuildableDef& d) {
    for (auto& e : buildable_registry()) if (e.id == d.id) { e = d; return; }
    buildable_registry().push_back(d);
}
inline const BuildableDef* find_buildable(const std::string& id) {
    for (const auto& e : buildable_registry()) if (e.id == id) return &e;
    return nullptr;
}

inline bool knows_building(World& w, Entity builder, const BuildableDef& d) {
    const auto* tags = w.try_get<GameplayTags>(builder);
    return d.require_tag.empty() || (tags && tags->has(d.require_tag));
}
/// Known, and paid for by what is in the bag.
inline bool can_build(World& w, Entity builder, const std::string& id) {
    const BuildableDef* d = find_buildable(id);
    if (!d || !knows_building(w, builder, *d)) return false;
    const Inventory* inv = w.try_get<Inventory>(builder);
    for (const auto& c : d->cost) if (!inv || inventory_count(*inv, c.item_id) < c.quantity) return false;
    return true;
}
/// Takes the cost out of the bag. False, and nothing is taken: it cannot be built.
inline bool pay_for_building(World& w, Entity builder, const std::string& id) {
    return can_build(w, builder, id) && exchange_items(w, builder, find_buildable(id)->cost, {});
}
/// What stands in the world and was built: by which definition.
struct Building {
    std::string def_id;
    Entity      placed_by = null_entity;       // while nobody was told yet: tick_factory says building.placed
};
/// Gives back its share of the cost, and all that lies in it. What does not fit into the bag is
/// returned (it falls to the ground).
inline std::vector<ItemInstance> take_down_building(World& w, Entity builder, Entity building, GameplayEventBus* bus = nullptr) {
    std::vector<ItemInstance> left;
    const Building* b = w.try_get<Building>(building);
    if (!b) return left;
    const std::string id = b->def_id;
    std::vector<ItemInstance> all;
    if (const auto* d = find_buildable(id))
        for (const auto& c : d->cost)
            if (const int n = static_cast<int>(std::floor(static_cast<float>(c.quantity) * d->gives_back + 0.001f)); n > 0)
                all.push_back(ItemInstance{c.item_id, n, 0, {}});
    if (auto* in = w.try_get<Inventory>(building)) {
        all.insert(all.end(), in->items.begin(), in->items.end());
        in->items.clear();
    }
    if (!w.has<Inventory>(builder)) w.add<Inventory>(builder, Inventory{});
    auto& bag = w.get<Inventory>(builder);
    for (auto& i : all) {
        i.quantity = inventory_add(bag, i);
        if (i.quantity > 0) left.push_back(i);
    }
    if (bus) { GameplayEvent ev; ev.name = "building.removed"; ev.instigator = builder; ev.target = building; ev.param = id; bus->publish(ev); }
    return left;
}

// ---------------- what works by itself ----------------
struct Extractor { std::string item_id; float rate = 1.0f; float accum = 0.0f; };   // things a second, into its own store
struct Machine   { std::string recipe_id; float progress = 0.0f; bool crafting = false; int power_use = 10; };
struct Generator { int power = 20; };
/// From what stands behind it to what stands in front (its own +Z). `from` and `to` name them instead.
struct Conveyor  {
    uint32_t from = 0xFFFFFFFFu, to = 0xFFFFFFFFu;
    std::string item_id;          // "": everything that is wanted in front
    float rate = 2.0f; float accum = 0.0f;
    float length = 1.0f;          // metres; what it joins is looked for this side of its ends
    uint32_t behind = 0xFFFFFFFFu, ahead = 0xFFFFFFFFu;    // found
};
struct Storage { int slots = 20; };

inline int factory_power(World& w) {
    int gen = 0, use = 0;
    w.each<Generator>([&](Entity, Generator& g) { gen += g.power; });
    w.each<Machine>([&](Entity, Machine& m) { use += m.power_use; });
    return gen - use;
}
inline bool factory_powered(World& w) { return factory_power(w) >= 0; }

namespace factory_detail {
inline bool among(const std::vector<ItemStack>& all, const std::string& id) {
    return std::any_of(all.begin(), all.end(), [&](const ItemStack& s) { return s.item_id == id; });
}
/// How many more of an item it wants. A machine: what its recipe uses, for three rounds.
inline int wants(World& w, Entity e, const std::string& id) {
    const Machine* m = w.try_get<Machine>(e);
    if (!m) return w.has<Extractor>(e) ? 0 : 9999;
    const RecipeDef* r = find_recipe(m->recipe_id);
    const Inventory* inv = w.try_get<Inventory>(e);
    int n = 0;
    if (r) for (const auto& in : r->inputs) if (in.item_id == id) n = std::max(n, in.quantity * 3 - (inv ? inventory_count(*inv, id) : 0));
    return n;
}
/// A machine gives away what it has made, not what it still needs.
inline bool gives(World& w, Entity e, const std::string& id) {
    const Machine* m = w.try_get<Machine>(e);
    const RecipeDef* r = m ? find_recipe(m->recipe_id) : nullptr;
    return !r || among(r->outputs, id) || !among(r->inputs, id);
}
struct Links { float wait = 0.0f; };       // seconds until what the conveyors join is looked for again

inline void find_links(World& w) {
    struct Stand { Entity e; glm::vec3 at; };
    std::unordered_map<int64_t, std::vector<Stand>> near_;
    constexpr float kCell = 4.0f;
    const auto key = [](int x, int z) { return (static_cast<int64_t>(x) << 32) ^ static_cast<uint32_t>(z); };
    const auto cell = [](float v) { return static_cast<int>(std::floor(v / kCell)); };
    w.each<Inventory, LocalToWorld>([&](Entity e, Inventory&, LocalToWorld& at) {
        if (!w.has<Building>(e) && !w.has<Machine>(e) && !w.has<Extractor>(e) && !w.has<Storage>(e) && !w.has<Conveyor>(e)) return;
        const glm::vec3 p(at.value[3]);
        near_[key(cell(p.x), cell(p.z))].push_back({e, p});
    });
    w.each<Conveyor, LocalToWorld>([&](Entity e, Conveyor& c, LocalToWorld& at) {
        const glm::vec3 p(at.value[3]);
        glm::vec3 fwd(at.value[2]);
        fwd = glm::length(fwd) > 1e-4f ? glm::normalize(fwd) : glm::vec3(0, 0, 1);
        const auto find = [&](const glm::vec3& end) {
            uint32_t best = 0xFFFFFFFFu;
            float best_d = 2.0f;                               // metres past its end
            for (int x = cell(end.x) - 1; x <= cell(end.x) + 1; ++x)
                for (int z = cell(end.z) - 1; z <= cell(end.z) + 1; ++z) {
                    const auto it = near_.find(key(x, z));
                    if (it == near_.end()) continue;
                    for (const auto& s : it->second) {
                        const float d = glm::distance(s.at, end);
                        // (of two as near, always the same one)
                        if (s.e != e && (d < best_d || (d == best_d && static_cast<uint32_t>(s.e) < best))) { best = static_cast<uint32_t>(s.e); best_d = d; }
                    }
                }
            return best;
        };
        c.behind = find(p - fwd * (0.5f * c.length + 0.5f));
        c.ahead  = find(p + fwd * (0.5f * c.length + 0.5f));
        if (c.behind == c.ahead) c.behind = 0xFFFFFFFFu;
    });
}
/// Up to `n` things of `from` that `to` wants, one kind after the other.
inline int carry(World& w, Entity from, Entity to, const std::string& only, int n) {
    const Inventory* inv = w.valid(from) && w.valid(to) ? w.try_get<Inventory>(from) : nullptr;
    if (!inv || n <= 0) return 0;
    std::vector<std::string> kinds;
    if (!only.empty()) kinds.push_back(only);
    else for (const auto& i : inv->items) if (std::find(kinds.begin(), kinds.end(), i.def_id) == kinds.end()) kinds.push_back(i.def_id);
    int moved = 0;
    for (const auto& id : kinds)
        if (moved < n && gives(w, from, id)) moved += transfer_item(w, from, to, id, std::min(n - moved, wants(w, to, id)));
    return moved;
}
}  // namespace factory_detail

inline void tick_factory(World& w, float dt, GameplayEventBus* bus = nullptr) {
    if (bus)
        w.each<Building>([&](Entity e, Building& b) {
            if (b.placed_by == null_entity) return;
            GameplayEvent ev;
            ev.name = "building.placed"; ev.instigator = std::exchange(b.placed_by, null_entity); ev.target = e; ev.param = b.def_id;
            bus->publish(ev);
        });
    // Each has a store of its own.
    std::vector<std::pair<Entity, int>> bare;
    const auto store = [&]<class C>(C*, int slots) { for (const auto e : w.view<C>()) if (!w.has<Inventory>(e)) bare.emplace_back(e, slots); };
    store(static_cast<Extractor*>(nullptr), 4);
    store(static_cast<Machine*>(nullptr), 8);
    store(static_cast<Conveyor*>(nullptr), 1);
    for (const auto e : w.view<Storage>()) if (!w.has<Inventory>(e)) bare.emplace_back(e, w.get<Storage>(e).slots);
    for (const auto& [e, slots] : bare) if (!w.has<Inventory>(e)) { Inventory inv; inv.max_slots = slots; w.add<Inventory>(e, inv); }

    const bool powered = factory_powered(w);

    w.each<Extractor, Inventory>([&](Entity, Extractor& ex, Inventory& inv) {
        ex.accum += ex.rate * dt;
        if (const int n = static_cast<int>(ex.accum); n > 0) { ex.accum -= static_cast<float>(n); inventory_add(inv, ItemInstance{ex.item_id, n, 0, {}}); }
    });

    if (powered)
        w.each<Machine, Inventory>([&](Entity e, Machine& m, Inventory& inv) {
            const RecipeDef* r = find_recipe(m.recipe_id);
            if (!r) return;
            const float time = std::max(0.05f, r->time);
            m.progress += m.crafting ? dt : 0.0f;
            for (int rounds = 0; rounds < 64; ++rounds) {              // (a long step can be several of a quick recipe)
                if (!m.crafting) {
                    for (const auto& in : r->inputs) if (inventory_count(inv, in.item_id) < in.quantity) { m.progress = 0.0f; return; }
                    for (const auto& in : r->inputs) inventory_remove(inv, in.item_id, in.quantity);
                    m.crafting = true;
                    if (rounds == 0) m.progress = dt;
                }
                if (m.progress < time) return;
                Inventory next = inv;                                  // no room for what it made: it waits
                for (const auto& out : r->outputs)
                    if (inventory_add(next, ItemInstance{out.item_id, out.quantity, 0, {}}) > 0) { m.progress = time; return; }
                inv = std::move(next);
                m.crafting = false;
                m.progress -= time;
                if (bus) { GameplayEvent ev; ev.name = "machine.produce"; ev.target = e; ev.param = m.recipe_id; bus->publish(ev); }
            }
        });

    auto& links = w.registry().ctx().emplace<factory_detail::Links>();
    if ((links.wait -= dt) <= 0.0f) { links.wait = 0.5f; factory_detail::find_links(w); }
    std::vector<Entity> belts;                                         // (a store can be added on the way)
    for (const auto e : w.view<Conveyor>()) belts.push_back(e);
    std::sort(belts.begin(), belts.end());
    for (const auto e : belts) {
        Conveyor& c = w.get<Conveyor>(e);
        c.accum = std::min(c.accum + c.rate * dt, std::max(1.0f, c.rate * 0.5f + c.rate * dt));
        const int n = static_cast<int>(c.accum);
        if (n <= 0) continue;
        const std::string only = c.item_id;
        int moved = 0;
        if (c.from != 0xFFFFFFFFu && c.to != 0xFFFFFFFFu) {
            moved = transfer_item(w, static_cast<Entity>(c.from), static_cast<Entity>(c.to), only, n);
        } else {
            const auto behind = static_cast<Entity>(c.behind), ahead = static_cast<Entity>(c.ahead);
            const bool has_ahead = c.ahead != 0xFFFFFFFFu && w.valid(ahead), has_behind = c.behind != 0xFFFFFFFFu && w.valid(behind);
            // What it carries goes on; then it takes as much again. A belt behind it hands over by itself.
            if (has_ahead) moved = factory_detail::carry(w, e, ahead, {}, n);
            const auto* on_it = w.try_get<Inventory>(e);
            int room = on_it ? 2 * std::max(1, static_cast<int>(c.rate)) : 0;
            if (on_it) for (const auto& i : on_it->items) room -= i.quantity;
            if (has_behind && !w.has<Conveyor>(behind) && room > 0) {
                // Only what is wanted in front, so that a belt never stops for the wrong thing.
                std::vector<std::string> kinds;
                if (const auto* inv = w.try_get<Inventory>(behind))
                    for (const auto& i : inv->items)
                        if ((only.empty() || i.def_id == only) && std::find(kinds.begin(), kinds.end(), i.def_id) == kinds.end()) kinds.push_back(i.def_id);
                int taken = 0;
                for (const auto& id : kinds)
                    if (taken < n && (!has_ahead || factory_detail::wants(w, ahead, id) > 0)) taken += factory_detail::carry(w, behind, e, id, std::min(n - taken, room - taken));
                moved = std::max(moved, taken);
            }
        }
        w.get<Conveyor>(e).accum -= static_cast<float>(moved);
    }
}

// ---------------- saved ----------------
inline void serialize_building(const void* o, std::vector<uint8_t>& out) { detail::put_str(out, static_cast<const Building*>(o)->def_id); }
inline void deserialize_building(void* o, const uint8_t* d, size_t n) { const uint8_t* p = d; detail::get_str(p, d + n, static_cast<Building*>(o)->def_id); }
inline void serialize_extractor(const void* o, std::vector<uint8_t>& out) {
    const auto& e = *static_cast<const Extractor*>(o); detail::put_str(out, e.item_id); detail::put_f32(out, e.rate);
}
inline void deserialize_extractor(void* o, const uint8_t* d, size_t n) {
    auto& e = *static_cast<Extractor*>(o); const uint8_t* p = d; const uint8_t* end = d + n;
    if (!detail::get_str(p, end, e.item_id)) return; detail::get_f32(p, end, e.rate); e.accum = 0.0f;
}
inline void serialize_machine(const void* o, std::vector<uint8_t>& out) {
    const auto& m = *static_cast<const Machine*>(o); detail::put_str(out, m.recipe_id); detail::put_i32(out, m.power_use);
    // What it is at: what it used is not in its store any more.
    detail::put_i32(out, m.crafting ? 1 : 0); detail::put_f32(out, m.progress);
}
inline void deserialize_machine(void* o, const uint8_t* d, size_t n) {
    auto& m = *static_cast<Machine*>(o); const uint8_t* p = d; const uint8_t* end = d + n;
    m.progress = 0.0f; m.crafting = false;
    if (!detail::get_str(p, end, m.recipe_id)) return; detail::get_i32(p, end, m.power_use);
    int32_t at_it = 0;
    if (detail::get_i32(p, end, at_it) && detail::get_f32(p, end, m.progress)) m.crafting = at_it != 0;
}
inline void serialize_generator(const void* o, std::vector<uint8_t>& out) { detail::put_i32(out, static_cast<const Generator*>(o)->power); }
inline void deserialize_generator(void* o, const uint8_t* d, size_t n) { const uint8_t* p = d; detail::get_i32(p, d + n, static_cast<Generator*>(o)->power); }
inline void serialize_conveyor(const void* o, std::vector<uint8_t>& out) {
    const auto& c = *static_cast<const Conveyor*>(o); detail::put_str(out, c.item_id); detail::put_f32(out, c.rate);   // from/to are found
    detail::put_f32(out, c.length);
}
inline void deserialize_conveyor(void* o, const uint8_t* d, size_t n) {
    auto& c = *static_cast<Conveyor*>(o); const uint8_t* p = d; const uint8_t* end = d + n;
    if (!detail::get_str(p, end, c.item_id)) return; detail::get_f32(p, end, c.rate); c.accum = 0.0f;
    detail::get_f32(p, end, c.length);
}
inline void serialize_storage(const void* o, std::vector<uint8_t>& out) { detail::put_i32(out, static_cast<const Storage*>(o)->slots); }
inline void deserialize_storage(void* o, const uint8_t* d, size_t n) { const uint8_t* p = d; detail::get_i32(p, d + n, static_cast<Storage*>(o)->slots); }
}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::Extractor)
    GWS_REFLECT_FIELD(item_id)
    GWS_REFLECT_FIELD(rate)
GWS_REFLECT_END()
GWS_REFLECT_BEGIN(schizo::ecs::Machine)
    GWS_REFLECT_FIELD(recipe_id)
    GWS_REFLECT_FIELD(power_use)
GWS_REFLECT_END()
GWS_REFLECT_BEGIN(schizo::ecs::Generator)
    GWS_REFLECT_FIELD(power)
GWS_REFLECT_END()
GWS_REFLECT_BEGIN(schizo::ecs::Conveyor)
    GWS_REFLECT_FIELD(item_id)
    GWS_REFLECT_FIELD(rate)
    GWS_REFLECT_FIELD(length)
GWS_REFLECT_END()
GWS_REFLECT_BEGIN(schizo::ecs::Storage)
    GWS_REFLECT_FIELD(slots)
GWS_REFLECT_END()

namespace schizo::ecs {
inline void register_building_components() {
    register_authorable(set_by_the_game(make_authorable_custom<Building>("Building", &serialize_building, &deserialize_building)));
    register_authorable(with_names<Extractor>(make_authorable_custom<Extractor>("Extractor", &serialize_extractor, &deserialize_extractor)));
    register_authorable(with_names<Machine>(make_authorable_custom<Machine>("Machine", &serialize_machine, &deserialize_machine)));
    register_authorable(with_names<Generator>(make_authorable_custom<Generator>("Generator", &serialize_generator, &deserialize_generator)));
    register_authorable(with_names<Conveyor>(make_authorable_custom<Conveyor>("Conveyor", &serialize_conveyor, &deserialize_conveyor)));
    register_authorable(with_names<Storage>(make_authorable_custom<Storage>("Storage", &serialize_storage, &deserialize_storage)));
}

}  // namespace schizo::ecs
