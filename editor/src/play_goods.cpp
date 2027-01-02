#include "game_texts.h"
#include "ecs/gameplay_map.h"
#include "ecs/gameplay_dialogue.h"
#include "play_goods.h"

#include "ecs/gameplay_building.h"
#include "ecs/gameplay_crafting.h"
#include "ecs/gameplay_factions.h"
#include "ecs/gameplay_economy.h"
#include "ecs/gameplay_interaction.h"
#include "ecs/gameplay_quests.h"
#include "ecs/gameplay_vehicles.h"
#include "play_building.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <filesystem>

namespace schizo::editor {

namespace {

std::string number(float v) {
    char b[32];
    std::snprintf(b, sizeof b, v == static_cast<float>(static_cast<long long>(v)) ? "%.0f" : "%.2f", v);
    return b;
}
std::string item_name(const std::string& id) {
    const auto* d = ecs::find_item(id);
    return d && !d->name.empty() ? d->name : id;
}
std::string item_icon(const std::string& id) {
    const auto* d = ecs::find_item(id);
    return d ? d->icon : std::string();
}
int in_bag(ecs::World& w, ecs::Entity e, const std::string& id) {
    const auto* inv = w.try_get<ecs::Inventory>(e);
    return inv ? ecs::inventory_count(*inv, id) : 0;
}
/// "3 / 5  Iron Ingot", red while there is not enough.
std::string needs_line(const std::string& text, int have, int need) {
    return std::string(have < need ? "<c=1,0.55,0.5>" : "<c=0.6,0.95,0.65>") + std::to_string(std::min(have, need)) + " / " +
           std::to_string(need) + "</>  " + text;
}
/// The quest the HUD shows: the first one under way.
const ecs::QuestProgress* followed(ecs::World& w, ecs::Entity e) {
    const auto* log = w.try_get<ecs::QuestLog>(e);
    return log && !log->active.empty() ? &log->active.front() : nullptr;
}
std::string goal_lines(const ecs::QuestDef& d, const ecs::QuestProgress& p) {
    std::string out;
    const auto goals = d.goals_of(p.stage);
    for (size_t i = 0; i < goals.size(); ++i)
        out += "\n" + needs_line(goals[i]->text, i < p.counts.size() ? p.counts[i] : 0, goals[i]->count);
    return out;
}
std::string reward_lines(const ecs::QuestDef& d) {
    std::string out;
    if (d.money > 0.0f) out += "\n" + number(d.money) + " {text.engine.gold}";
    if (d.xp > 0.0f) out += "\n" + ui::engine_says("engine.quest.xp", {number(d.xp)});
    for (const auto& r : d.reputation) {
        const auto* f = ecs::find_faction(r.faction);
        out += "\n" + std::string(r.points > 0.0f ? "+" : "") + number(r.points) + " " + (f && !f->name.empty() ? f->name : r.faction);
    }
    for (const auto& i : d.items) out += "\n" + (i.quantity > 1 ? std::to_string(i.quantity) + " x " : std::string()) + item_name(i.item_id);
    return out.empty() ? out : "\n\n<b>{text.engine.quest.reward}</b>" + out;
}
ecs::Entity vendor_of(ecs::World& w, ecs::Entity player) {
    const auto* d = w.try_get<ecs::DealsWith>(player);
    return d && w.valid(d->other) && w.has<ecs::Vendor>(d->other) ? d->other : ecs::null_entity;
}

/// The chest or the machine the player has open.
ecs::Entity store_of(ecs::World& w, ecs::Entity player) {
    const auto* d = w.try_get<ecs::DealsWith>(player);
    return d && w.valid(d->other) && !w.has<ecs::Vendor>(d->other) && !w.has<ecs::CraftingStation>(d->other) && ecs::has_store(w, d->other) ? d->other : ecs::null_entity;
}
std::string store_state(ecs::World& w, ecs::Entity store) {
    const auto* m = w.try_get<ecs::Machine>(store);
    if (!m) return " ";
    const auto* r = ecs::find_recipe(m->recipe_id);
    if (!r) return "{text.engine.store.no_recipe}";
    if (!ecs::factory_powered(w)) return "<c=1,0.55,0.5>{text.engine.store.no_power}</>";
    if (m->crafting && m->progress >= r->time) return "<c=1,0.8,0.4>{text.engine.store.full}</>";
    if (m->crafting) return "<c=0.6,0.95,0.65>" + ui::engine_says("engine.store.at_work", {number(std::floor(100.0f * m->progress / std::max(0.05f, r->time)))}) + "</>";
    std::string out;
    for (const auto& in : r->inputs)
        if (const int have = in_bag(w, store, in.item_id); have < in.quantity) out += (out.empty() ? "" : ", ") + std::to_string(in.quantity - have) + " " + item_name(in.item_id);
    return out.empty() ? " " : ui::engine_says("engine.store.needs", {out});
}
/// All of one kind from one bag into another, with rarity and all.
bool hand_over(ecs::World& w, ecs::Entity from, ecs::Entity to, const std::string& id, int most) {
    if (!w.has<ecs::Inventory>(from)) return false;
    if (!w.has<ecs::Inventory>(to)) w.add<ecs::Inventory>(to, ecs::Inventory{});
    auto& a = w.get<ecs::Inventory>(from);
    auto& b = w.get<ecs::Inventory>(to);
    bool any = false;
    for (auto& i : a.items) {
        if (i.def_id != id || most <= 0) continue;
        auto part = i;
        part.quantity = std::min(i.quantity, most);
        const int moved = part.quantity - ecs::inventory_add(b, part);
        i.quantity -= moved;
        most -= moved;
        any |= moved > 0;
    }
    std::erase_if(a.items, [](const ecs::ItemInstance& i) { return i.quantity <= 0; });
    return any;
}
/// The bag as rows, a line for each kind of thing.
void bag_rows(ecs::World& w, ecs::Entity e, std::vector<ui::UiSlot>& out, const std::function<bool(const std::string&)>& can) {
    const auto* inv = w.try_get<ecs::Inventory>(e);
    if (!inv) return;
    for (const auto& i : inv->items) {
        const auto seen = std::find_if(out.begin(), out.end(), [&](const ui::UiSlot& s) { return s.id == i.def_id; });
        if (seen != out.end()) { seen->count += i.quantity; continue; }
        const auto* d = ecs::find_item(i.def_id);
        ui::UiSlot s;
        s.id    = i.def_id;
        s.name  = item_name(i.def_id);
        s.count = i.quantity;
        s.icon  = item_icon(i.def_id);
        s.tier  = i.rarity;
        s.can   = can(i.def_id);
        if (d) s.info = d->description;
        out.push_back(std::move(s));
    }
}

}  // namespace

bool goods_value(ecs::World& w, ecs::Entity player, const std::string& source, ui::UiValue& out) {
    if (source == "talk.name" || source == "talk.text") {
        const auto* t = w.try_get<ecs::Talking>(player);
        const auto* d = t ? ecs::find_dialogue(t->dialogue) : nullptr;
        const auto* l = d ? d->line(t->line) : nullptr;
        out.found = true;
        out.text = !l ? "" : game_texts().shown(source == "talk.text" ? l->says : l->speaker.empty() ? d->name : l->speaker);
        if (out.text.empty()) out.text = " ";
        return true;
    }
    if (source.rfind("quest.", 0) == 0) {
        std::string id = source.substr(6), what;
        for (const char* part : {".name", ".about"})
            if (id.size() > std::string(part).size() && id.ends_with(part)) { what = part; id.resize(id.size() - what.size()); break; }
        const auto* d = ecs::find_quest(id);
        if (!d) return true;
        out.found = true;
        if (what == ".name") out.text = d->name;
        else if (what == ".about") out.text = d->about.empty() ? " " : d->about;
        else if (const auto* log = w.try_get<ecs::QuestLog>(player)) out.value = ecs::find_progress(*log, id) ? 1 : ecs::quest_done(*log, id) ? 2 : 0;
        return true;
    }
    if (source == "player.quest" || source == "player.quest_about" || source == "player.quest_goals") {
        const auto* p = followed(w, player);
        const auto* d = p ? ecs::find_quest(p->quest_id) : nullptr;
        out.found = true;
        out.text  = !d ? " " : source == "player.quest" ? d->name : source == "player.quest_about" ? d->about : goal_lines(*d, *p);
        if (d && source == "player.quest_goals" && !out.text.empty()) out.text.erase(0, 1);      // its first \n
        if (out.text.empty()) out.text = " ";
        out.value = d ? 1 : 0;
        return true;
    }
    if (source == "station") {
        out.found = true;
        out.text  = ecs::station_of(w, player);
        if (out.text.empty()) out.text = "{text.engine.craft.by_hand}";
        else out.text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out.text[0])));
        return true;
    }
    if (source == "store.name" || source == "store.state") {
        const auto store = store_of(w, player);
        const auto* b = store != ecs::null_entity ? w.try_get<ecs::Building>(store) : nullptr;
        const auto* d = b ? ecs::find_buildable(b->def_id) : nullptr;
        out.found = true;
        if (store == ecs::null_entity) out.text = " ";
        else if (source == "store.state") out.text = store_state(w, store);
        else out.text = d && !d->name.empty() ? d->name : w.has<ecs::Storage>(store) ? "{text.engine.store.storage}" : w.has<ecs::Machine>(store) ? "{text.engine.store.machine}" : "{text.engine.store.store}";
        return true;
    }
    if (source == "shop.name" || source == "shop.money") {
        const auto  shop = vendor_of(w, player);
        const auto* v = shop != ecs::null_entity ? ecs::open_vendor(w, shop) : nullptr;
        out.found = true;
        if (source == "shop.money") out.text = number(ecs::wallet_balance(w, player, v ? v->currency : "Gold")) + " " + (v ? v->currency : "Gold");
        else {
            const auto* d = v ? ecs::find_shop(v->shop) : nullptr;
            out.text = d && !d->name.empty() ? d->name : "{text.engine.shop.title}";
        }
        return true;
    }
    return false;
}

bool goods_rows(ecs::World& w, ecs::Entity player, const std::string& source, std::vector<ui::UiSlot>& out) {
    if (source == "talk.answers") {
        const auto* t = w.try_get<ecs::Talking>(player);
        const auto* d = t ? ecs::find_dialogue(t->dialogue) : nullptr;
        const auto* l = d ? d->line(t->line) : nullptr;
        if (!l) return true;
        for (const auto& a : t->answers) {
            if (a.at >= static_cast<int>(d->choices.size())) continue;
            ui::UiSlot s;
            s.id   = std::to_string(a.at);
            s.name = game_texts().shown(a.at >= 0 ? d->choices[static_cast<std::size_t>(a.at)].says : l->to.empty() ? "{text.engine.talk.goodbye}" : "{text.engine.talk.go_on}");
            s.can  = a.can;
            out.push_back(std::move(s));
        }
        return true;
    }
    if (source == "player.quests") {
        const auto* log = w.try_get<ecs::QuestLog>(player);
        if (!log) return true;
        for (const auto& p : log->active) {
            const auto* d = ecs::find_quest(p.quest_id);
            ui::UiSlot s;
            s.id   = p.quest_id;
            s.name = d && !d->name.empty() ? d->name : p.quest_id;
            s.can  = true;
            s.marked = &p == &log->active.front();
            if (d) {
                const auto goals = d->goals_of(p.stage);
                const size_t steps = d->steps().size();
                if (goals.size() == 1) s.detail = std::to_string(p.counts.empty() ? 0 : p.counts[0]) + " / " + std::to_string(goals[0]->count);
                else {
                    size_t done = 0;
                    for (size_t i = 0; i < goals.size() && i < p.counts.size(); ++i) done += p.counts[i] >= goals[i]->count;
                    s.detail = std::to_string(done) + " / " + std::to_string(goals.size());
                }
                if (steps > 1) s.stats = std::to_string(p.stage + 1) + " / " + std::to_string(steps);
                s.info = d->about + "\n" + goal_lines(*d, p) + reward_lines(*d);
            }
            out.push_back(std::move(s));
        }
        for (const auto& id : log->completed) {
            const auto* d = ecs::find_quest(id);
            ui::UiSlot s;
            s.id     = id;
            s.name   = d && !d->name.empty() ? d->name : id;
            s.detail = "{text.engine.quest.done}";
            if (d) s.info = d->about;
            out.push_back(std::move(s));
        }
        return true;
    }
    if (source == "player.factions") {
        for (const auto& f : ecs::faction_registry()) {
            const float r = ecs::reputation(w, player, f.id);
            const auto  how = ecs::faction_opinion(w, f.id, player);
            ui::UiSlot s;
            s.id     = f.id;
            s.name   = f.name.empty() ? f.id : f.name;
            s.icon   = f.icon;
            s.detail = how == ecs::Standing::Hostile ? "<c=1,0.55,0.5>{text.engine.faction.enemy}</>" : how == ecs::Standing::Friendly ? "<c=0.6,0.95,0.65>{text.engine.faction.friend}</>" : "{text.engine.faction.neutral}";
            s.stats  = number(r);
            s.can    = true;
            s.info   = f.about;
            const auto names = [&](const char* title, const std::vector<ecs::FactionName>& all) {
                if (all.empty()) return;
                s.info += std::string(s.info.empty() ? "" : "\n\n") + "<b>" + title + "</>";
                for (const auto& n : all) { const auto* o = ecs::find_faction(n.faction); s.info += "\n" + (o && !o->name.empty() ? o->name : n.faction); }
            };
            names("{text.engine.faction.enemies}", f.hostile);
            names("{text.engine.faction.friends}", f.friendly);
            out.push_back(std::move(s));
        }
        return true;
    }
    if (source == "player.goals") {
        const auto* p = followed(w, player);
        const auto* d = p ? ecs::find_quest(p->quest_id) : nullptr;
        if (!d) return true;
        const auto goals = d->goals_of(p->stage);
        for (size_t i = 0; i < goals.size(); ++i) {
            const int n = i < p->counts.size() ? p->counts[i] : 0;
            ui::UiSlot s;
            s.name   = goals[i]->text;
            s.count  = n;
            s.detail = std::to_string(n) + " / " + std::to_string(goals[i]->count);
            s.marked = n >= goals[i]->count;
            out.push_back(std::move(s));
        }
        return true;
    }
    if (source == "player.recipes") {
        const std::string at = ecs::station_of(w, player);
        for (const auto& r : ecs::recipe_registry()) {
            if (!ecs::recipe_open(w, player, r) || (!at.empty() && r.station_tag != at)) continue;
            ui::UiSlot s;
            s.id   = r.id;
            s.name = r.name.empty() ? r.id : r.name;
            s.can  = ecs::can_craft(w, player, r);
            s.info = r.about.empty() ? std::string() : r.about + "\n\n";
            s.info += "<b>{text.engine.craft.uses}</b>";
            int often = r.inputs.empty() ? 1 : 9999;
            for (const auto& i : r.inputs) {
                const int have = in_bag(w, player, i.item_id);
                often = std::min(often, have / std::max(1, i.quantity));
                s.info += "\n" + needs_line(item_name(i.item_id), have, i.quantity);
            }
            s.info += "\n\n<b>{text.engine.craft.makes}</b>";
            for (const auto& o : r.outputs) {
                s.info += "\n" + std::to_string(o.quantity) + " x " + item_name(o.item_id);
                if (s.icon.empty()) s.icon = item_icon(o.item_id);
            }
            s.count  = often;
            s.detail = often > 0 ? std::to_string(often) + " x" : "-";
            out.push_back(std::move(s));
        }
        std::stable_sort(out.begin(), out.end(), [](const ui::UiSlot& a, const ui::UiSlot& b) { return a.can > b.can; });
        return true;
    }
    if (source == "player.buildings") { building_rows(w, player, out); return true; }
    if (source == "store.items" || source == "store.bag") {
        const auto store = store_of(w, player);
        if (store == ecs::null_entity) return true;
        if (source == "store.items") bag_rows(w, store, out, [](const std::string&) { return true; });
        else bag_rows(w, player, out, [&](const std::string& id) { return ecs::factory_detail::wants(w, store, id) > 0; });
        return true;
    }
    if (source == "shop.goods" || source == "shop.bag") {
        const auto shop = vendor_of(w, player);
        const auto* v = shop != ecs::null_entity ? ecs::open_vendor(w, shop) : nullptr;
        if (!v) return true;
        if (source == "shop.goods") {
            const float money = ecs::wallet_balance(w, player, v->currency);
            for (const auto& g : v->entries) {
                const auto* d = ecs::find_item(g.item_id);
                const float price = ecs::price_of(g);
                ui::UiSlot s;
                s.id     = g.item_id;
                s.name   = item_name(g.item_id);
                s.count  = std::max(0, g.stock);
                s.detail = g.stock == 0 ? "{text.engine.shop.sold_out}" : number(price);
                s.stats  = g.stock > 0 ? ui::engine_says("engine.shop.left", {std::to_string(g.stock)}) : "";
                s.icon   = item_icon(g.item_id);
                s.can    = g.stock != 0 && price <= money;
                if (d) { s.info = d->description; s.tier = d->rarity; }
                if (const std::string line = ecs::compare_line(w, player, {g.item_id, 1, 0, {}}); !line.empty()) s.info += (s.info.empty() ? "" : "\n") + line;
                out.push_back(std::move(s));
            }
            return true;
        }
        if (const auto* inv = w.try_get<ecs::Inventory>(player))
            for (const auto& i : inv->items) {
                const float pay = ecs::pays_for(*v, i.def_id);
                const auto seen = std::find_if(out.begin(), out.end(), [&](const ui::UiSlot& s) { return s.id == i.def_id; });
                if (seen != out.end()) { seen->count += i.quantity; continue; }
                const auto* d = ecs::find_item(i.def_id);
                ui::UiSlot s;
                s.id     = i.def_id;
                s.name   = item_name(i.def_id);
                s.count  = i.quantity;
                s.detail = pay > 0.0f ? number(pay) : "-";
                s.icon   = item_icon(i.def_id);
                s.can    = pay > 0.0f;
                if (d) { s.info = d->description; s.tier = i.rarity; }
                out.push_back(std::move(s));
            }
        return true;
    }
    return false;
}

bool goods_do(ecs::World& w, ecs::Entity player, const std::string& what, const std::string& id, ecs::GameplayEventBus* bus) {
    if (!w.valid(player) || (id.empty() && what != "take_all")) return false;
    if (what == "buy")   return ecs::vendor_buy(w, vendor_of(w, player), player, id, 1, bus);
    if (what == "sell")  return ecs::vendor_sell(w, vendor_of(w, player), player, id, 1, bus);
    if (what == "craft") return ecs::craft(w, player, id, bus);
    if (what == "talk")  return ecs::talk_answer(w, player, std::atoi(id.c_str()), bus);
    if (what == "talk_end") { ecs::end_talk(w, player, bus); return true; }
    if (const auto store = store_of(w, player); what == "take" || what == "put" || what == "take_all") {
        if (store == ecs::null_entity) return false;
        if (what == "put") return hand_over(w, player, store, id, ecs::factory_detail::wants(w, store, id));
        if (what == "take") return hand_over(w, store, player, id, 1 << 30);
        std::vector<std::string> all;
        if (const auto* inv = w.try_get<ecs::Inventory>(store)) for (const auto& i : inv->items) all.push_back(i.def_id);
        bool any = false;
        for (const auto& i : all) any |= hand_over(w, store, player, i, 1 << 30);
        return any;
    }
    if (what == "drop")  return ecs::drop_quest(w, player, id, bus);
    if (what == "follow") {
        auto* log = w.try_get<ecs::QuestLog>(player);
        if (!log) return false;
        const auto it = std::find_if(log->active.begin(), log->active.end(), [&](const ecs::QuestProgress& p) { return p.quest_id == id; });
        if (it == log->active.end()) return false;
        std::rotate(log->active.begin(), it, it + 1);
        return true;
    }
    return false;
}

void goods_can_be_used(ecs::World& w) {
    std::vector<std::pair<ecs::Entity, const char*>> to_add;      // (adding while walking could move what is walked over)
    const auto want = [&]<class C>(const char* prompt, C*) {
        for (const auto e : w.view<C>()) if (!w.has<ecs::Interactable>(e)) to_add.emplace_back(e, prompt);
    };
    want("Talk", static_cast<ecs::Talker*>(nullptr));       // (the first word counts)
    want("Trade", static_cast<ecs::Vendor*>(nullptr));
    want("Craft", static_cast<ecs::CraftingStation*>(nullptr));
    want("Talk", static_cast<ecs::QuestGiver*>(nullptr));
    want("Gather", static_cast<ecs::HarvestNode*>(nullptr));
    want("Drive", static_cast<ecs::Vehicle*>(nullptr));
    want("Open", static_cast<ecs::Storage*>(nullptr));
    want("Open", static_cast<ecs::Machine*>(nullptr));
    want("Open", static_cast<ecs::Extractor*>(nullptr));
    for (const auto& [e, prompt] : to_add)
        if (!w.has<ecs::Interactable>(e)) {
            ecs::Interactable use;
            use.prompt = prompt;
            w.add<ecs::Interactable>(e, use);
        }
}

std::string own_screen(const std::string& path) {
    const std::string name = std::filesystem::path(path).filename().string();
    // One look for all three: a list at the left, what is picked at the right.
    const auto screen = [](const std::string& title, const std::string& right, const std::string& body) {
        return "ui modal layer=50\n"
               "panel id=dim anchor=fill color=0,0,0,0.55\n"
               "panel id=back anchor=center x=0 y=0 w=1320 h=820 color=0.045,0.06,0.085,0.97 radius=10 border=1,0.85,0.55,0.35 shadow=1\n"
               "label id=title anchor=center x=-330 y=-360 w=600 h=60 size=36 bold=1 text=\"" + title + "\"\n"
               "label id=side anchor=center x=300 y=-360 w=560 h=40 size=24 align=right text=\"" + right + "\"\n"
               "button id=close anchor=center x=620 y=-368 w=44 h=44 size=24 text=\"x\" name=\"{text.engine.use.close}\" does=close color=0.12,0.15,0.2,0.9 hover=0.45,0.2,0.2,1 radius=8\n" + body;
    };
    const std::string list = "color=0.02,0.03,0.045,0.8 selected=0.3,0.24,0.13,1 hover=0.14,0.16,0.2,1 radius=8 row=46 size=22 ";
    const std::string button = "h=56 size=24 bold=1 color=0.3,0.23,0.1,0.98 hover=0.45,0.34,0.14,1 radius=8 border=1,0.85,0.55,0.4 ";
    const auto card = [](const std::string& of) {
        return "label id=" + of + "_name anchor=center x=360 y=-270 w=520 h=46 size=30 bold=1 text=\"{" + of + ".name}\"\n"
               "label id=" + of + "_info anchor=center x=360 y=20 w=520 h=500 size=21 wrap=1 color=0.82,0.86,0.92,1 text=\"{" + of + ".info}\"\n";
    };
    if (name == "shop.ui")
        return screen("{shop.name}", "<c=1,0.84,0.32>{shop.money}</>",
                      "list id=goods first=1 bind=shop.goods anchor=center x=-325 y=5 w=590 h=600 " + list + "columns=\"name={text.engine.shop.goods}; stats=:110:right; detail={text.engine.shop.price}:110:right\"\n"
                      "button id=buy does=\"buy goods\" enabled=goods.can anchor=center x=-325 y=354 w=590 " + button + "text=\"{text.engine.shop.buy}\"\n"
                      "list id=bag first=1 bind=shop.bag anchor=center x=325 y=-95 w=590 h=400 " + list + "columns=\"name={text.engine.bag}; count=:80:right; detail={text.engine.shop.pays}:110:right\"\n"
                      "label id=goods_info anchor=center x=325 y=205 w=570 h=160 size=20 wrap=1 color=0.82,0.86,0.92,1 text=\"{goods.info}\"\n"
                      "button id=sell does=\"sell bag\" enabled=bag.can anchor=center x=325 y=354 w=590 " + button + "text=\"{text.engine.shop.sell}\"\n");
    if (name == "crafting.ui")
        return screen("{station}", "", "list id=recipes first=1 bind=player.recipes anchor=center x=-280 y=60 w=680 h=640 " + list + "columns=\"name={text.engine.craft.recipe}; detail={text.engine.craft.can_make}:140:right\"\n" + card("recipes") +
                      "button id=craft does=\"craft recipes\" enabled=recipes.can anchor=center x=360 y=350 w=520 " + button + "text=\"{text.engine.craft.make}\"\n");
    if (name == "journal.ui")
        return screen("{text.engine.quest.title}", "", "list id=quests first=1 bind=player.quests anchor=center x=-280 y=60 w=680 h=640 " + list + "columns=\"name={text.engine.quest.quest}; stats={text.engine.quest.step}:110:right; detail=:130:right\"\n" + card("quests") +
                      "button id=follow does=\"follow quests\" enabled=quests.can anchor=center x=230 y=350 w=250 " + button + "text=\"{text.engine.quest.follow}\"\n"
                      "button id=drop does=\"drop quests\" enabled=quests.can anchor=center x=495 y=350 w=250 " + button + "text=\"{text.engine.quest.drop}\"\n");
    if (name == "storage.ui")
        return screen("{store.name}", "{store.state}",
                      "list id=inside first=1 bind=store.items anchor=center x=-325 y=5 w=590 h=600 " + list + "columns=\"name={text.engine.store.inside}; count=:110:right\"\n"
                      "button id=take does=\"take inside\" enabled=inside.can anchor=center x=-475 y=354 w=290 " + button + "text=\"{text.engine.store.take}\"\n"
                      "button id=take_all does=\"take_all inside\" enabled=inside.can anchor=center x=-175 y=354 w=290 " + button + "text=\"{text.engine.store.take_all}\"\n"
                      "list id=bag first=1 bind=store.bag anchor=center x=325 y=5 w=590 h=600 " + list + "columns=\"name={text.engine.bag}; count=:110:right\"\n"
                      "button id=put does=\"put bag\" enabled=bag.can anchor=center x=325 y=354 w=590 " + button + "text=\"{text.engine.store.put}\"\n");
    if (name == "build.ui")
        return screen("{text.engine.build.title}", "", "list id=buildings first=1 bind=player.buildings anchor=center x=-280 y=60 w=680 h=640 " + list + "columns=\"name={text.engine.build.building}; detail=:200; stats={text.engine.build.have_all}:130:right\"\n" + card("buildings") +
                      "button id=build does=\"build buildings\" enabled=buildings.can anchor=center x=360 y=350 w=520 " + button + "text=\"{text.engine.build.choose}\"\n");
    if (name == "build_hud.ui")
        return "ui layer=2\n"
               "label id=what anchor=bottom y=-284 w=900 h=40 size=28 bold=1 shadow=1 align=center color=1,0.92,0.7,1 text=\"{build.name}\"\n"
               "label id=why anchor=bottom y=-246 w=900 h=34 size=22 shadow=1 align=center color=1,0.55,0.5,1 text=\"{build.why}\"\n"
               "label id=keys anchor=bottom y=-208 w=900 h=34 size=22 shadow=1 align=center text=\"{build.keys}\"\n";
    if (name == "vehicle_hud.ui")
        return "ui layer=1\n"
               "label id=speed anchor=bottom_right x=-150 y=-120 w=260 h=100 size=84 bold=1 shadow=1 align=right text=\"{vehicle.speed}\"\n"
               "label id=unit anchor=bottom_right x=-60 y=-128 w=80 h=40 size=24 shadow=1 align=left color=0.75,0.8,0.86,1 text=\"{text.engine.drive.unit}\"\n"
               "bar id=boost anchor=bottom_right x=-60 y=-92 w=340 h=14 bind=vehicle.boost color=1,0.72,0.2,1\n"
               "label id=keys anchor=bottom_right x=-60 y=-50 w=700 h=34 size=20 shadow=1 align=right text=\"{vehicle.keys}\"\n";
    if (name == "race_hud.ui")
        return "ui layer=1\n"
               "label id=track anchor=top y=24 w=700 h=36 size=24 shadow=1 align=center color=1,0.92,0.7,1 text=\"{race.name}\"\n"
               "label id=time anchor=top y=58 w=700 h=60 size=48 bold=1 shadow=1 align=center text=\"{race.time}\"\n"
               "label id=lap anchor=top y=122 w=700 h=34 size=24 shadow=1 align=center text=\"{text.engine.race.lap}\"\n"
               "label id=rank anchor=top y=160 w=700 h=44 size=34 bold=1 shadow=1 align=center text=\"{race.rank}\"\n"
               "label id=state anchor=center y=-160 w=1000 h=80 size=60 bold=1 shadow=1 align=center color=1,0.86,0.4,1 text=\"{race.state}\"\n";
    if (name == "factions.ui")
        return screen("{text.engine.faction.title}", "", "list id=factions first=1 bind=player.factions anchor=center x=-280 y=60 w=680 h=640 " + list + "columns=\"name={text.engine.faction.faction}; stats={text.engine.faction.reputation}:140:right; detail=:130:right\"\n" + card("factions"));
    const std::string field = "h=46 size=21 radius=8 border=1,0.85,0.55,0.3 ";
    if (name == "players.ui") {
        const auto two = [&](int y, const std::string& a, const std::string& ta, const std::string& on_a, const std::string& b, const std::string& tb, const std::string& on_b) {
            const auto one = [&](int x, const std::string& does, const std::string& text, const std::string& on) {
                return "button id=" + does.substr(0, does.find(' ')) + " does=\"" + does + "\" enabled=" + on + " anchor=center x=" + std::to_string(x) + " y=" + std::to_string(y) + " w=252 " + button + "text=\"" + text + "\"\n";
            };
            return one(226, a, ta, on_a) + (b.empty() ? std::string() : one(494, b, tb, on_b));
        };
        return screen("{text.engine.players.title}", "", "list id=players first=1 bind=social.players anchor=center x=-280 y=60 w=680 h=640 " + list + "columns=\"name={text.engine.players.name}; detail={text.engine.players.guild}:220; stats=:170:right\"\n"
                      "label id=who anchor=center x=360 y=-278 w=520 h=40 size=28 bold=1 text=\"{players.name}\"\n"
                      "label id=who_info anchor=center x=360 y=-244 w=520 h=30 size=20 color=0.82,0.86,0.92,1 text=\"{players.info}\"\n" +
                      two(-194, "trade players", "{text.engine.use.trade}", "players.can_trade", "whisper players", "{text.engine.players.whisper}", "players.can_whisper") +
                      two(-130, "party_invite players", "{text.engine.players.party_invite}", "players.can_party", "party_kick players", "{text.engine.players.party_kick}", "players.can_party_kick") +
                      two(-66, "guild_invite players", "{text.engine.players.guild_invite}", "players.can_guild", "guild_kick players", "{text.engine.players.guild_kick}", "players.can_guild_kick") +
                      two(-2, "guild_rank players", "{text.engine.players.guild_rank}", "players.can_guild_rank", "", "", "") +
                      "label id=asked anchor=center x=360 y=62 w=520 h=34 size=21 color=1,0.92,0.7,1 text=\"{social.asked}\"\n" +
                      two(112, "accept", "{text.engine.players.yes}", "social.can_answer", "decline", "{text.engine.players.no}", "social.can_answer") +
                      two(196, "party_leave", "{text.engine.players.party_leave}", "social.in_party", "guild_leave", "{text.engine.players.guild_leave}", "social.in_guild") +
                      "label id=name_title anchor=center x=180 y=270 w=160 h=40 size=21 text=\"{text.engine.players.your_name}\"\n"
                      "input id=my_name anchor=center x=440 y=270 w=360 max=24 keep=1 bind=setting.player_name hint=\"{text.engine.players.type_name}\" does=name " + field + "\n"
                      "label id=guild_title anchor=center x=180 y=326 w=160 h=40 size=21 text=\"{text.engine.players.new_guild}\"\n"
                      "input id=new_guild anchor=center x=440 y=326 w=360 max=24 hint=\"{text.engine.players.its_name}\" does=guild_found " + field + "\n");
    }
    if (name == "trade.ui")
        return screen("{text.engine.trade.title}", "{trade.state}",
                      "list id=bag first=1 bind=trade.bag anchor=center x=-432 y=5 w=400 h=600 " + list + "columns=\"name={text.engine.bag}; count=:80:right\"\n"
                      "button id=put does=\"trade_put bag\" enabled=bag.can anchor=center x=-534 y=354 w=196 " + button + "text=\"{text.engine.trade.offer_all}\"\n"
                      "button id=one does=\"trade_one bag\" enabled=bag.can anchor=center x=-330 y=354 w=196 " + button + "text=\"{text.engine.trade.offer_one}\"\n"
                      "list id=mine first=1 bind=trade.mine anchor=center x=0 y=-35 w=400 h=520 " + list + "columns=\"name={text.engine.trade.give}; count=:80:right\"\n"
                      "label id=money_title anchor=center x=-120 y=258 w=160 h=40 size=21 text=\"{text.engine.trade.my_money}\"\n"
                      "input id=money numbers=1 max=9 anchor=center x=90 y=258 w=220 hint=\"{text.engine.trade.how_much}\" does=trade_money " + field + "\n"
                      "button id=back does=\"trade_back mine\" enabled=mine.can anchor=center x=0 y=354 w=400 " + button + "text=\"{text.engine.trade.back}\"\n"
                      "list id=theirs first=1 bind=trade.theirs anchor=center x=432 y=-35 w=400 h=520 " + list + "columns=\"name={text.engine.trade.get}; count=:80:right\"\n"
                      "label id=their_money anchor=center x=432 y=258 w=380 h=40 size=21 text=\"{text.engine.trade.their_money}\"\n"
                      "button id=agree does=trade_agree enabled=trade.can_agree anchor=center x=432 y=354 w=400 " + button + "text=\"{text.engine.trade.agree}\"\n");
    if (name == "boards.ui")
        return screen("{text.engine.boards.title}", "", "list id=boards first=1 bind=social.boards anchor=center x=-280 y=60 w=680 h=640 " + list + "columns=\"name={text.engine.boards.board}; detail={text.engine.boards.best}:170:right\"\n" + card("boards"));
    if (name == "chat.ui")
        return "ui layer=3\n"
               "label id=lines anchor=bottom_left x=28 y=-150 w=720 h=250 size=21 wrap=1 shadow=1 text=\"{chat.lines}\"\n";
    if (name == "chat_input.ui")
        return "ui modal layer=60\n"
               "input id=line anchor=bottom_left x=28 y=-90 w=720 max=200 focus=1 closes=1 does=say hint=\"{text.engine.chat.hint}\" " + field + "\n"
               "label id=help anchor=bottom_left x=30 y=-60 w=720 h=26 size=17 shadow=1 color=0.8,0.83,0.88,1 text=\"{text.engine.chat.help}\"\n";
    if (name == "party_hud.ui")
        return "ui layer=1\n"
               "label id=party anchor=left x=28 y=-120 w=420 h=220 size=22 wrap=1 shadow=1 text=\"{social.party}\"\n"
               "label id=asked anchor=top y=120 w=900 h=40 size=24 shadow=1 align=center color=1,0.92,0.7,1 text=\"{social.asked_key}\"\n";
    if (name == "talk.ui")
        return "ui modal layer=40\n"
               "panel id=back anchor=bottom y=-40 w=1240 h=400 color=0.045,0.06,0.085,0.94 radius=10 border=1,0.85,0.55,0.35 shadow=1\n"
               "label id=name anchor=bottom x=-20 y=-384 w=1140 h=40 size=27 bold=1 color=1,0.92,0.7,1 text=\"{talk.name}\"\n"
               "label id=text anchor=bottom x=0 y=-252 w=1180 h=116 size=24 wrap=1 text=\"{talk.text}\"\n"
               "list id=answers bind=talk.answers does=talk anchor=bottom x=0 y=-56 w=1180 h=184 " + list + "columns=\"name=\"\n"
               "button id=leave anchor=bottom x=588 y=-392 w=40 h=40 size=22 text=\"x\" name=\"{text.engine.use.close}\" does=close color=0.12,0.15,0.2,0.9 hover=0.45,0.2,0.2,1 radius=8\n";
    if (name == "map.ui")
        return "ui modal layer=45\n"
               "panel id=dim anchor=fill color=0,0,0,0.6\n"
               "map id=map anchor=center x=0 y=8 w=1680 h=900 range=whole names=1 icon=26 color=0.05,0.065,0.09,0.97 radius=10 border=1,0.85,0.55,0.35\n"
               "label id=title anchor=center x=-540 y=-476 w=600 h=50 size=32 bold=1 shadow=1 text=\"{text.engine.map.title}\"\n"
               "label id=hint anchor=center x=370 y=-474 w=820 h=40 size=20 align=right color=0.8,0.84,0.9,1 text=\"{text.engine.map.help}\"\n"
               "button id=close anchor=center x=816 y=-476 w=44 h=44 size=24 text=\"x\" name=\"{text.engine.use.close}\" does=close color=0.12,0.15,0.2,0.9 hover=0.45,0.2,0.2,1 radius=8\n";
    if (name == "minimap.ui")
        return "ui layer=1\n"
               "map id=minimap anchor=top_right x=-24 y=24 w=236 h=236 round=1 turn=1 icon=20 color=0.05,0.065,0.09,0.8 border=1,0.85,0.55,0.55\n";
    if (name == "quest_hud.ui")
        return "ui layer=1\n"
               "label id=quest anchor=right x=-28 y=-150 w=420 h=36 size=26 bold=1 shadow=1 align=right color=1,0.92,0.7,1 text=\"{player.quest}\"\n"
               "label id=goals anchor=right x=-28 y=-50 w=420 h=150 size=22 wrap=1 shadow=1 align=right text=\"{player.quest_goals}\"\n";
    return {};
}

}  // namespace schizo::editor
