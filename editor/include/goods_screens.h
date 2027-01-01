#pragma once

// The screens of shops, stations and quests over the game: a shop's opens when the player uses
// the shop and closes when they walk away, the journal on its key. A project's own ui/shop.ui,
// ui/crafting.ui, ui/storage.ui, ui/journal.ui and ui/quest_hud.ui take the place of the engine's.

#include "ecs/gameplay_economy.h"
#include "ecs/gameplay_interaction.h"
#include "ecs/gameplay_factions.h"
#include "ecs/gameplay_quests.h"
#include "play_goods.h"
#include "play_save.h"
#include "play_ui.h"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace schizo::editor {

class GoodsScreens {
public:
    /// A Play frame. `root`: the project's folder. `far`: how far the player is from a thing.
    /// `journal`, `factions`: their key was pressed. `ask`: who does what a button says, when not this computer.
    void frame(PlayUi& ui, ecs::World& w, ecs::Entity player, const std::string& root, double now, bool journal, bool factions,
               ecs::GameplayEventBus& events, const std::function<float(ecs::Entity)>& far, const GoodsDo& ask) {
        ui.built_in = &own_screen;
        const auto file = [&](const char* name) { return (std::filesystem::path(root) / "ui" / name).generic_string(); };
        for (const PlayUi::Deed& d : ui.take_deeds()) {
            if (d.what == "close") ui.hide(d.id);
            else if (!(ask && ask(d.what, d.id))) goods_do(w, player, d.what, d.id, &events);
        }
        if (!w.valid(player)) return;
        const auto* log = w.try_get<ecs::QuestLog>(player);
        if (journal && (log || ui.shown(file("journal.ui")))) {
            if (ui.shown(file("journal.ui"))) ui.hide(file("journal.ui"));
            else if (!ui.modal()) ui.show(file("journal.ui"));
        }
        if (factions && (!ecs::faction_registry().empty() || ui.shown(file("factions.ui")))) {
            if (ui.shown(file("factions.ui"))) ui.hide(file("factions.ui"));
            else if (!ui.modal()) ui.show(file("factions.ui"));
        }
        tell_quests(log, now);
        // The quest under way, unless the game's own HUD shows it.
        const bool want = log && !log->active.empty() && !ui.binds("player.quest", file("quest_hud.ui")) && !ui.binds("player.goals", file("quest_hud.ui"));
        if (want != ui.shown(file("quest_hud.ui"))) want ? (void)ui.show(file("quest_hud.ui")) : ui.hide(file("quest_hud.ui"));

        const auto* d = w.try_get<ecs::DealsWith>(player);
        const ecs::Entity other = d && w.valid(d->other) ? d->other : ecs::null_entity;
        if (other != with_) {
            if (!open_.empty()) ui.hide(open_);
            open_.clear();
            with_ = other;
            if (other != ecs::null_entity) {
                open_ = file(w.has<ecs::Vendor>(other) ? "shop.ui" : w.has<ecs::CraftingStation>(other) ? "crafting.ui" : "storage.ui");
                ui.show(open_);
            }
        }
        if (with_ == ecs::null_entity) return;
        const auto* use = w.try_get<ecs::Interactable>(with_);
        if (ui.shown(open_) && far(with_) <= (use ? use->range : 2.5f) + 1.5f) return;
        ui.hide(open_);                                            // closed by a button or a script, or walked away
        w.remove<ecs::DealsWith>(player);
        open_.clear();
        with_ = ecs::null_entity;
    }
    void reset() { *this = GoodsScreens{}; }

private:
    /// A quest that began or is done, across the top of the view.
    void tell_quests(const ecs::QuestLog* log, double now) {
        std::vector<std::string> active;
        if (log) for (const auto& q : log->active) active.push_back(q.quest_id);
        const std::vector<std::string> done = log ? log->completed : std::vector<std::string>{};
        const auto tell = [&](const char* what, const std::string& id) {
            const auto* d = ecs::find_quest(id);
            play_message().text  = std::string(what) + (d && !d->name.empty() ? d->name : id);
            play_message().until = now + 4.0;
        };
        const auto had = [](const std::vector<std::string>& all, const std::string& id) { return std::find(all.begin(), all.end(), id) != all.end(); };
        if (known_) {                                              // (what a loaded game brings along is not news)
            for (const auto& id : active) if (!had(active_, id)) tell("New quest: ", id);
            for (const auto& id : done) if (!had(done_, id) && had(active_, id)) tell("Quest done: ", id);
        }
        known_  = true;
        active_ = std::move(active);
        done_   = done;
    }

    std::string open_;                       // the document of a shop or a station that is shown
    ecs::Entity with_ = ecs::null_entity;
    bool        known_ = false;
    std::vector<std::string> active_, done_;
};

}  // namespace schizo::editor
