#pragma once

// ============================================================================
// Quests, recipes and shops while playing: what a .ui document shows of them, what
// its buttons do, and the screens that come up when a project has none of its own.
// ============================================================================
//
// Lists (`list bind=...`): player.quests, player.goals, player.recipes, player.buildings, shop.goods,
// shop.bag, store.items, store.bag.
// Values: player.quest, player.quest_about, player.quest_goals, quest.<id> (1 under way, 2 done), quest.<id>.name,
// quest.<id>.about, shop.name, shop.money, station,
// store.name, store.state (build.* are in play_building.h), talk.name, talk.text; the list talk.answers.
// Buttons (`button does="buy goods"`): buy, sell, craft, drop, follow, take, take_all, put, build, each with the id of the
// list whose picked line it is about; and close.
//
// The rules are ecs/gameplay_quests.h, gameplay_crafting.h and gameplay_economy.h.

#include "ecs/gameplay_events.h"
#include "ecs/world.h"
#include "ui/ui_document.h"

#include <functional>
#include <string>
#include <vector>

namespace schizo::editor {

/// False: the source is about something else.
bool goods_value(ecs::World& w, ecs::Entity player, const std::string& source, ui::UiValue& out);
bool goods_rows(ecs::World& w, ecs::Entity player, const std::string& source, std::vector<ui::UiSlot>& out);

/// What a button does to one thing: "buy" with an item's id, "craft" with a recipe's ...
bool goods_do(ecs::World& w, ecs::Entity player, const std::string& what, const std::string& id, ecs::GameplayEventBus* bus);
/// The same, or who else does it (a guest asks the host).
using GoodsDo = std::function<bool(const std::string& what, const std::string& id)>;

/// Vendors, stations, givers of quests and things to gather can be used without an
/// Interactable of their own. A Play frame, before somebody uses something.
void goods_can_be_used(ecs::World& w);

/// The engine's own ui/shop.ui, ui/crafting.ui, ui/storage.ui, ui/build.ui, ui/build_hud.ui, ui/journal.ui, ui/quest_hud.ui, ui/map.ui and ui/minimap.ui (goods_screens.h, play_map.h); "" for any other path.
std::string own_screen(const std::string& path);

}  // namespace schizo::editor
