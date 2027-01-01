#pragma once

// ============================================================================
// Recipes: some items become others.
// ============================================================================
//
//   recipe forge_sword
//     name Iron Sword
//     uses iron_ingot 3
//     uses wood 1
//     makes sword_iron 1
//     at forge                  only at a Crafting Station of this kind
//     known recipe.sword        only with this tag
//     time 4                    seconds, in a Machine (gameplay_building.h)
//   end
//
// Taking something apart is a recipe too: it uses the thing and makes the parts.
// Files: assets/gameplay/recipes/*.recipe.

#include "world.h"
#include "definition_text.h"
#include "gameplay_items.h"
#include "gameplay_inventory.h"
#include "gameplay_tags.h"
#include "gameplay_events.h"

#include <string>
#include <utility>
#include <vector>

namespace schizo::ecs {

/// So many of an item: what a recipe uses, what a quest gives.
struct ItemStack {
    std::string item_id;
    int         quantity = 1;
    bool operator==(const ItemStack&) const = default;
};
inline const def::Fields& item_stack_fields() {
    using D = ItemStack;
    using def::field;
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        field<&D::item_id>("", "item").names("item").required(),
        field<&D::quantity>("", "how many").range(1, 9999).at_least(1).written(),
    });
    return f;
}

/// Gives `out` for `in`. All of it or nothing: false when something is missing, or
/// there is no room for what comes.
inline bool exchange_items(World& w, Entity e, const std::vector<ItemStack>& in, const std::vector<ItemStack>& out) {
    if (!w.has<Inventory>(e)) w.add<Inventory>(e, Inventory{});
    Inventory next = w.get<Inventory>(e);
    for (const auto& i : in) {
        if (inventory_count(next, i.item_id) < i.quantity) return false;
        inventory_remove(next, i.item_id, i.quantity);
    }
    for (const auto& o : out) if (inventory_add(next, ItemInstance{o.item_id, o.quantity, 0, {}}) > 0) return false;
    w.get<Inventory>(e) = std::move(next);
    return true;
}

struct RecipeDef {
    std::string id, name;
    std::vector<ItemStack> inputs, outputs;
    std::string station_tag;      // "": anywhere; else at a Crafting Station that says this
    std::string require_tag;      // "": everyone knows it
    std::string about;
    float       time = 2.0f;      // seconds a Machine takes for it; by hand it is made at once
    bool operator==(const RecipeDef&) const = default;
};
inline const def::Fields& recipe_fields() {
    using D = RecipeDef;
    using def::field;
    static const auto some = [](const void* p) { return !static_cast<const ItemStack*>(p)->item_id.empty(); };
    static const def::Fields f = def::describe<D>("recipe", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::about>("about", "about").text(),
        }),
        def::under("Uses", { def::list<&D::inputs>("uses", "item", &item_stack_fields).only_if(some) }),
        def::under("Makes", { def::list<&D::outputs>("makes", "item", &item_stack_fields).only_if(some) }),
        def::under("Who can", {
            field<&D::station_tag>("at", "only at").hint("A Crafting Station of this kind has to be there. Empty: anywhere."),
            field<&D::require_tag>("known", "only with the tag").hint("A gameplay tag that a skill, a perk or a quest gives. Empty: everyone."),
        }),
        def::under("In a Machine", {
            field<&D::time>("time", "time").unit("s").range(0, 3600).hint("How long a Machine takes for it. Made by hand it is there at once."),
        }),
    });
    return f;
}
inline std::vector<RecipeDef> parse_recipes_text(const std::string& text) { return def::read_blocks<RecipeDef>(recipe_fields(), text); }

inline std::vector<RecipeDef>& recipe_registry() { static std::vector<RecipeDef> r; return r; }
inline void register_recipe(const RecipeDef& d) {
    for (auto& e : recipe_registry()) if (e.id == d.id) { e = d; return; }
    recipe_registry().push_back(d);
}
inline const RecipeDef* find_recipe(const std::string& id) {
    for (const auto& e : recipe_registry()) if (e.id == id) return &e;
    return nullptr;
}

/// Where recipes with `at` are made: a forge, a workbench.
struct CraftingStation { std::string kind = "workbench"; };
/// Whom somebody deals with now: a shop, a station or a store they used. Gone with the Play.
struct DealsWith { Entity other = null_entity; };
inline void deal_with(World& w, Entity e, Entity other) {
    if (other == null_entity) w.remove<DealsWith>(e);
    else if (w.has<DealsWith>(e)) w.get<DealsWith>(e).other = other;
    else w.add<DealsWith>(e, DealsWith{other});
}
/// The station somebody is at ("": none).
inline std::string station_of(World& w, Entity e) {
    const DealsWith* d = w.try_get<DealsWith>(e);
    const CraftingStation* s = d && w.valid(d->other) ? w.try_get<CraftingStation>(d->other) : nullptr;
    return s ? s->kind : std::string();
}

/// Known, and at the right place (or with its tag). What it uses is another matter.
inline bool recipe_open(World& w, Entity e, const RecipeDef& r) {
    const GameplayTags* tags = w.try_get<GameplayTags>(e);
    if (!r.require_tag.empty() && (!tags || !tags->has(r.require_tag))) return false;
    return r.station_tag.empty() || station_of(w, e) == r.station_tag || (tags && tags->has(r.station_tag));
}
inline bool can_craft(World& w, Entity e, const RecipeDef& r) {
    const Inventory* inv = w.try_get<Inventory>(e);
    if (!recipe_open(w, e, r) || (!inv && !r.inputs.empty())) return false;
    for (const auto& in : r.inputs) if (inventory_count(*inv, in.item_id) < in.quantity) return false;
    return true;
}
/// False: something is missing, or there is no room for what it makes.
inline bool craft(World& w, Entity e, const std::string& recipe_id, GameplayEventBus* bus = nullptr) {
    const RecipeDef* r = find_recipe(recipe_id);
    if (!r || !can_craft(w, e, *r) || !exchange_items(w, e, r->inputs, r->outputs)) return false;
    if (bus) {
        GameplayEvent ev;
        ev.name = "craft.done"; ev.target = e; ev.param = recipe_id; ev.value = 1.0f;
        bus->publish(ev);
    }
    return true;
}

}  // namespace schizo::ecs
