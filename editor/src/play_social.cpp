// Players among themselves, on the screen (play_social.h).

#include "play_social.h"

#include "play_settings.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace schizo::editor {
namespace {

std::string number(float v) {
    char t[32];
    std::snprintf(t, sizeof t, "%.0f", static_cast<double>(v));
    return t;
}
std::string item_name(const std::string& id) {
    const auto* d = ecs::find_item(id);
    return d && !d->name.empty() ? d->name : id;
}
std::string chat_text(const ecs::ChatLine& l) {
    static const char* color[] = {"0.95,0.95,0.92", "1,0.95,0.7", "0.6,0.85,1", "0.6,0.95,0.65", "1,0.7,1", "1,0.84,0.32"};
    static const char* name[]  = {"", "(near) ", "(party) ", "(guild) ", "(whisper) ", ""};
    const auto c = static_cast<std::size_t>(l.channel);
    if (l.channel == ecs::ChatChannel::Game) return std::string("<c=") + color[c] + ">" + l.text + "</>";
    return std::string("<c=") + color[c] + ">" + name[c] + l.from + ":</> " + l.text;
}
bool for_me(const ecs::SocialState& s, const ecs::ChatLine& l) {
    return l.to.empty() || std::find(l.to.begin(), l.to.end(), s.me) != l.to.end();
}

}  // namespace

bool SocialScreens::deed(const std::string& what, const std::string& id) {
    if (!ecs::social_word(what) && what != "name" && what != "whisper") return false;
    asked_.emplace_back(what, id);
    return true;
}

void SocialScreens::write_scores(const ecs::SocialState& state, const std::string& file) {
    written_ = state.boards_version;
    if (file.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(file).parent_path(), ec);
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    if (!f || !(f << ecs::boards_text(state))) spdlog::warn("[social] the leaderboards could not be written to {}", file);
}

void SocialScreens::frame(PlayUi& ui, ecs::World& w, ecs::SocialState& s, const std::string& root, const std::string& scores,
                          float dt, const Keys& keys, Who who, ecs::GameplayEventBus& events, const GoodsDo& ask) {
    const auto file = [&](const char* name) { return (std::filesystem::path(root) / "ui" / name).generic_string(); };
    now_ += dt;
    if (!begun_) {
        begun_ = true;
        s = ecs::SocialState{};
        if (std::ifstream f(scores, std::ios::binary); f && !who.guest) {
            std::stringstream text;
            text << f.rdbuf();
            ecs::read_boards_text(s, text.str());
        }
        written_ = s.boards_version;
    }
    const bool several = who.networked || who.here.size() > 1;
    if (!who.guest) {
        s.me = who.me;
        ecs::social_tick(w, s, dt, std::move(who.here));
        if (written_ != s.boards_version) write_scores(s, scores);
    }
    const auto act = [&](const std::string& what, const std::string& id) {
        if (who.guest) { if (ask) (void)ask(what, id); }
        else ecs::social_do(w, s, s.me, what, id, &events);
    };

    for (const auto& [what, id] : std::exchange(asked_, {})) {
        if (what == "name") play_settings().set("player_name", id);
        else if (what == "whisper") {
            const auto* p = ecs::find_player(s, static_cast<ecs::PlayerId>(std::strtoul(id.c_str(), nullptr, 10)));
            if (!p) continue;
            ui.hide(file("players.ui"));
            ui.show(file("chat_input.ui"));
            ui.set_text(file("chat_input.ui"), "line", "/w " + p->name + " ");
        } else act(what, id);
    }

    // The keys. Not while somebody types: then they are letters. And Enter, which sent a line, does not open the next one.
    const bool typing = ui.typing();
    if (typing_ && !typing) closed_ = now_;
    typing_ = typing;
    const auto toggle = [&](const char* name) {
        if (ui.shown(file(name))) ui.hide(file(name));
        else if (!ui.modal()) ui.show(file(name));
    };
    if (!typing) {
        if (keys.players && (several || ui.shown(file("players.ui")))) toggle("players.ui");
        if (keys.boards && (!ecs::board_registry().empty() || ui.shown(file("boards.ui")))) toggle("boards.ui");
        if (keys.chat && several && !ui.modal() && now_ > closed_ + 0.25) ui.show(file("chat_input.ui"));
    }

    // Trade: its screen is there as long as the trade is. Closing the one ends the other.
    const bool trade = ecs::trade_of(s, s.me) != nullptr;
    if (trade && !trading_) { ui.hide(file("players.ui")); ui.show(file("trade.ui")); }
    else if (trade && !ui.shown(file("trade.ui"))) act("trade_close", "");
    else if (!trade && trading_) ui.hide(file("trade.ui"));
    trading_ = trade;

    // What shows by itself, unless the game's own HUD does it.
    const auto hud = [&](const char* name, const char* source, bool want) {
        want = want && !ui.binds(source, file(name));
        if (want != ui.shown(file(name))) want ? (void)ui.show(file(name)) : ui.hide(file(name));
    };
    uint32_t last = 0;
    for (const auto& l : s.chat) if (for_me(s, l)) last = l.number;
    if (last != line_) { line_ = last; spoken_ = now_; }
    hud("chat.ui", "chat.lines", last != 0 && (now_ < spoken_ + 12.0 || ui.shown(file("chat_input.ui"))));
    const bool asked = std::any_of(s.asked.begin(), s.asked.end(), [&](const auto& i) { return i.to == s.me; });
    hud("party_hud.ui", "social.party", asked || ecs::party_of(s, s.me) != nullptr);
}

bool SocialScreens::value(const ecs::SocialState& s, const std::string& source, ui::UiValue& out) const {
    const bool chat = source.rfind("chat.", 0) == 0, social = source.rfind("social.", 0) == 0, trade = source.rfind("trade.", 0) == 0;
    if (!chat && !social && !trade) return false;
    out.found = true;
    const auto text = [&](std::string t) { out.text = t.empty() ? std::string(" ") : std::move(t); return true; };
    const auto flag = [&](bool on) { out.value = on ? 1.0 : 0.0; return true; };
    if (source == "chat.lines") {
        std::vector<std::string> lines;
        for (auto l = s.chat.rbegin(); l != s.chat.rend() && lines.size() < 8; ++l) if (for_me(s, *l)) lines.push_back(chat_text(*l));
        std::string all;
        for (auto l = lines.rbegin(); l != lines.rend(); ++l) all += (all.empty() ? "" : "\n") + *l;
        return text(all);
    }
    const auto* party = ecs::party_of(s, s.me);
    const auto* me    = ecs::find_player(s, s.me);
    const auto  ask   = std::find_if(s.asked.begin(), s.asked.end(), [&](const auto& i) { return i.to == s.me; });
    if (source == "social.me") return text(me ? me->name : "");
    if (source == "social.guild") return text(me ? me->guild : "");
    if (source == "social.in_party") return flag(party != nullptr);
    if (source == "social.in_guild") return flag(me && !me->guild.empty());
    if (source == "social.no_guild") return flag(me && me->guild.empty());
    if (source == "social.can_answer") return flag(ask != s.asked.end());
    if (source == "social.asked" || source == "social.asked_key") {
        if (ask == s.asked.end()) return text("");
        const std::string who = ecs::player_name(s, ask->from);
        const auto* from = ecs::find_player(s, ask->from);
        std::string t = ask->what == ecs::AskFor::Party ? ui::engine_says("engine.players.asks_party", {who})
                      : ask->what == ecs::AskFor::Guild ? ui::engine_says("engine.players.asks_guild", {who, from ? std::string_view(from->guild) : std::string_view()})
                                                        : ui::engine_says("engine.players.asks_trade", {who});
        if (source == "social.asked_key") t += "   <b>" + play_settings().button_name("players") + "</>";
        return text(t);
    }
    if (source == "social.party") {
        std::string all;
        if (party) for (const auto m : party->members) {
            if (m == s.me) continue;
            const auto* p = ecs::find_player(s, m);
            if (!p) continue;
            const char* c = p->health > 0.5f ? "0.6,0.95,0.65" : p->health > 0.25f ? "1,0.84,0.32" : "1,0.55,0.5";
            all += (all.empty() ? "" : "\n") + p->name + (party->leader == m ? " *" : "") + "  <c=" + c + ">" + (p->health > 0.0f ? number(p->health * 100.0f) + " %" : std::string("{text.engine.down}")) + "</>";
        }
        return text(all);
    }
    const auto* t = ecs::trade_of(s, s.me);
    const auto* mine   = t ? &t->side[t->side[0].who == s.me ? 0 : 1] : nullptr;
    const auto* theirs = t ? &t->side[t->side[0].who == s.me ? 1 : 0] : nullptr;
    if (source == "trade.with") return text(theirs ? ecs::player_name(s, theirs->who) : "");
    if (source == "trade.mine_money") return text(mine ? number(mine->money) : "0");
    if (source == "trade.their_money") return text(theirs ? number(theirs->money) : "0");
    if (source == "trade.can_agree") return flag(mine && !mine->agreed);
    if (source == "trade.state")
        return text(!t ? "" : theirs->agreed ? "<c=0.6,0.95,0.65>" + ui::engine_says("engine.trade.agrees", {ecs::player_name(s, theirs->who)}) + "</>" : mine->agreed ? ui::engine_says("engine.trade.waiting", {ecs::player_name(s, theirs->who)}) : "");
    out.found = false;
    return true;
}

bool SocialScreens::rows(ecs::World& w, ecs::Entity player, const ecs::SocialState& s, const std::string& source, std::vector<ui::UiSlot>& out) const {
    if (source == "social.players") {
        const auto* party = ecs::party_of(s, s.me);
        const auto* me    = ecs::find_player(s, s.me);
        for (const auto& p : s.players) {
            const bool mine = p.id == s.me, together = party && ecs::party_of(s, p.id) == party, leads = !party || party->leader == s.me;
            const bool ours = me && !me->guild.empty() && p.guild == me->guild;
            ui::UiSlot r;
            r.id     = std::to_string(p.id);
            r.name   = p.name;
            r.detail = p.guild;
            r.stats  = mine ? "{text.engine.players.you}" : together ? (party->leader == p.id ? "{text.engine.players.leads}" : "{text.engine.players.party}") : "";
            r.marked = mine;
            r.can    = !mine;
            if (!p.guild.empty()) r.info = ui::engine_says(p.rank >= 2 ? "engine.players.leader" : p.rank == 1 ? "engine.players.officer" : "engine.players.member", {p.guild});
            if (!mine) {
                r.allows = {"trade", "whisper"};
                if (!together && leads) r.allows.push_back("party");
                if (together && leads) r.allows.push_back("party_kick");
                if (me && me->rank >= 1 && p.guild.empty() && !me->guild.empty()) r.allows.push_back("guild");
                if (ours && me->rank > p.rank && me->rank >= 1) r.allows.push_back("guild_kick");
                if (ours && me->rank >= 2) r.allows.push_back("guild_rank");
            }
            out.push_back(std::move(r));
        }
        return true;
    }
    if (source == "social.boards") {
        for (const auto& d : ecs::board_registry()) {
            ui::UiSlot r;
            r.id = d.id;
            r.name = d.name.empty() ? d.id : d.name;
            r.info = d.about;
            const auto* b = ecs::scores_of(s, d.id);
            const auto* me = ecs::find_player(s, s.me);
            r.detail = b && !b->scores.empty() ? ecs::shown_score(&d, b->scores.front().value) : std::string("-");
            if (!r.info.empty()) r.info += "\n";
            int place = 0;
            if (b) for (const auto& x : b->scores)
                r.info += "\n" + std::to_string(++place) + ".  " + (me && x.name == me->name ? "<b>" + x.name + "</>" : x.name) + "   <c=1,0.84,0.32>" + ecs::shown_score(&d, x.value) + "</>";
            if (!place) r.info += "\n{text.engine.boards.nobody}";
            out.push_back(std::move(r));
        }
        return true;
    }
    if (source.rfind("trade.", 0) != 0) return false;
    const auto* t = ecs::trade_of(s, s.me);
    if (!t) return true;
    const int  mine = t->side[0].who == s.me ? 0 : 1;
    const auto add  = [&](std::size_t at, const ecs::ItemInstance& it, int count) {
        const auto* d = ecs::find_item(it.def_id);
        ui::UiSlot r;
        r.id = ecs::bag_key(at, it);
        r.name = item_name(it.def_id);
        r.count = count;
        r.tier = it.rarity;
        r.can = count > 0;
        if (d) { r.icon = d->icon; r.info = d->description; }
        out.push_back(std::move(r));
    };
    if (source == "trade.bag") {
        const auto* bag = w.valid(player) ? w.try_get<ecs::Inventory>(player) : nullptr;
        if (bag) for (std::size_t i = 0; i < bag->items.size(); ++i) {
            int offered = 0;
            for (const auto& o : t->side[mine].items) if (ecs::same_item(o, bag->items[i])) offered = o.quantity;
            for (std::size_t k = 0; k < i && offered > 0; ++k) if (ecs::same_item(bag->items[k], bag->items[i])) offered -= bag->items[k].quantity;
            add(i, bag->items[i], bag->items[i].quantity - std::clamp(offered, 0, bag->items[i].quantity));
        }
        return true;
    }
    const auto& items = t->side[source == "trade.mine" ? mine : 1 - mine].items;
    for (std::size_t i = 0; i < items.size(); ++i) add(i, items[i], items[i].quantity);
    return true;
}

}  // namespace schizo::editor
