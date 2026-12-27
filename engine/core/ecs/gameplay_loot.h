#pragma once

// ============================================================================
// Loot tables: what the fallen drop, written once and named by who drops it.
// ============================================================================
//
//   loot soldier
//     rolls 2
//     drop ammo_rifle weight 3 count 10 30
//     drop medkit chance 0.5
//     drop rifle affixes 2
//   end
//
// Each roll picks one line: twice the weight, picked twice as often. `chance` is how
// often there is something in it once it is picked. A Mortal names a table
// (gameplay_life.h), and so does an enemy type (gameplay_enemy.h).

#include "definition_text.h"
#include "gameplay_items.h"

#include <string>
#include <vector>

namespace schizo::ecs {

struct LootDef {
    std::string id;
    std::string name;
    int         rolls = 1;
    std::vector<DropEntry> drops;
    bool operator==(const LootDef&) const = default;
};

inline const def::Fields& drop_fields() {
    using D = DropEntry;
    using def::field;
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        field<&D::item_id>("", "item").names("item").required(),
        field<&D::weight>("weight", "weight").range(0, 1000).drag(0.05f).at_least(0).hint("Each roll picks one line of the list. Twice the weight, picked twice as often."),
        field<&D::chance>("chance", "chance").drag(0.01f).keep_in(0, 1).hint("When this line is picked: how often there is something in it. 1: always."),
        field<&D::min_qty>("count", "how many").range(1, 9999).at_least(1),
        field<&D::max_qty>("count", "... to").range(1, 9999).as_before().at_least(1),
        field<&D::affixes>("affixes", "extra properties").range(0, 16).at_least(0).hint("So many are rolled for it, of those the item can have."),
    });
    return f;
}
inline const def::Fields& loot_fields() {
    using D = LootDef;
    using def::field;
    static const def::Fields f = def::describe<D>("loot", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::rolls>("rolls", "rolls").range(0, 100).at_least(0).hint("So many lines of the list are picked, one after another."),
        }),
        def::under("What it drops", {
            def::list<&D::drops>("drop", "drop", &drop_fields).in_parts().only_if([](const void* p) { return !static_cast<const DropEntry*>(p)->item_id.empty(); }),
        }),
    });
    return f;
}
inline std::vector<LootDef> parse_loot_text(const std::string& text) { return def::read_blocks<LootDef>(loot_fields(), text); }

inline std::vector<LootDef>& loot_def_registry() { static std::vector<LootDef> r; return r; }
inline const LootDef* find_loot(const std::string& id) {
    for (const LootDef& d : loot_def_registry()) if (d.id == id) return &d;
    return nullptr;
}

}  // namespace schizo::ecs
