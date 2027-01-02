#pragma once

// ============================================================================
// Players among themselves: names, parties, guilds, chat, trade, leaderboards.
// ============================================================================
//
// One SocialState per game. Whoever decides the game (alone: this computer; online: the
// host) keeps it: social_tick() says who is there, social_do() is the one way in for what a
// player asks. A guest is sent view_for(itself) and shows that. Players are numbers here, so a
// view means the same on every computer; only where the game is decided do they have bodies.
//
// What lasts lies with the player: their guild is a component of the character, saved with it.
// A party is a tag, `party.<n>`, so that everything that asks "friend or enemy" knows it.
//
// Leaderboards are files, assets/gameplay/boards/*.board:
//
//   board fastest_lap
//     name Fastest lap
//     best lowest           lowest | highest
//     shows time            number | time
//     keep 10
//     lap yard              every lap on this track counts by itself
//   end

#include "world.h"
#include "authorable_components.h"
#include "component_serialize.h"
#include "components.h"
#include "definition_text.h"
#include "gameplay_attributes.h"
#include "gameplay_economy.h"
#include "gameplay_events.h"
#include "gameplay_factions.h"
#include "gameplay_inventory.h"
#include "gameplay_tags.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace schizo::ecs {

using PlayerId = uint32_t;                       // 0: nobody
inline constexpr std::size_t kPartyMax = 8;
inline constexpr float kNearChat = 25.0f, kTradeReach = 6.0f;

/// The guild somebody is in, saved with them. Rank: 0 member, 1 officer (invites), 2 leader.
struct GuildMember { std::string guild; int rank = 0; };

// ---------------- leaderboards: files ----------------
enum class BoardOrder : uint32_t { Highest = 0, Lowest = 1 };
enum class BoardShows : uint32_t { Number = 0, Time = 1 };
struct BoardDef {
    std::string id, name, about;
    BoardOrder best = BoardOrder::Highest;
    BoardShows shows = BoardShows::Number;
    int  keep = 10;
    bool every_try = false;                      // false: only a player's best
    std::string lap, race;                       // a track whose laps or finishes count by themselves
    bool operator==(const BoardDef&) const = default;
};
inline const def::Fields& board_fields() {
    using D = BoardDef;
    using def::field;
    static const def::Fields f = def::describe<D>("board", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::about>("about", "about").text(),
        }),
        def::under("What it keeps", {
            field<&D::best>("best", "first is").one_of({{"highest", "the highest"}, {"lowest", "the lowest"}}),
            field<&D::shows>("shows", "shown as").one_of({{"number", "a number"}, {"time", "a time"}}),
            field<&D::keep>("keep", "places").range(1, 100),
            field<&D::every_try>("every_try", "every try").hint("Off: each player is in it once, with their best."),
        }),
        def::under("Filled by itself", {
            field<&D::lap>("lap", "each lap on").names("race_track"),
            field<&D::race>("race", "each finish on").names("race_track"),
        }),
    });
    return f;
}
inline std::vector<BoardDef> parse_boards_text(const std::string& text) { return def::read_blocks<BoardDef>(board_fields(), text); }
inline std::vector<BoardDef>& board_registry() { static std::vector<BoardDef> r; return r; }
inline const BoardDef* find_board(const std::string& id) {
    for (const auto& b : board_registry()) if (b.id == id) return &b;
    return nullptr;
}

// ---------------- state ----------------
struct PlayerCard {
    PlayerId    id = 0;
    std::string name, guild;
    int         rank = 0;
    float       health = 1.0f;                   // 0..1, in steps
    bool operator==(const PlayerCard&) const = default;
};
struct Party { uint32_t id = 0; PlayerId leader = 0; std::vector<PlayerId> members; };
enum class AskFor : uint32_t { Party = 0, Guild = 1, Trade = 2 };
struct Invitation { uint32_t id = 0; AskFor what = AskFor::Party; PlayerId from = 0, to = 0; float left = 60.0f; };
struct TradeSide { PlayerId who = 0; std::vector<ItemInstance> items; float money = 0.0f; bool agreed = false; };
struct Trade { uint32_t id = 0; TradeSide side[2]; };
enum class ChatChannel : uint32_t { All = 0, Near = 1, Party = 2, Guild = 3, Whisper = 4, Game = 5 };
struct ChatLine { uint32_t number = 0; ChatChannel channel = ChatChannel::All; std::string from, text; std::vector<PlayerId> to; };
struct Score { std::string name; float value = 0.0f; };
struct Board { std::string id; std::vector<Score> scores; };

/// Who is there, as the one that decides the game knows it.
struct PlayerBody { PlayerId id = 0; Entity entity = null_entity; std::string name; };

struct SocialState {
    PlayerId me = 0;                             // whose view this is
    std::vector<PlayerCard> players;
    std::vector<Party>      parties;
    std::vector<Invitation> asked;
    std::vector<Trade>      trades;
    std::vector<ChatLine>   chat;                // the last ones
    std::vector<Board>      boards;
    uint32_t version = 1;                        // changes with everything above
    // Only where the game is decided:
    std::vector<PlayerBody> bodies;
    std::vector<std::pair<PlayerId, float>> talked;   // against floods: lines of the last seconds
    uint32_t next = 1, line = 0;
    uint32_t boards_version = 1;                 // the scores changed: to be written
};

inline const PlayerCard* find_player(const SocialState& s, PlayerId id) {
    for (const auto& p : s.players) if (p.id == id) return &p;
    return nullptr;
}
inline std::string player_name(const SocialState& s, PlayerId id) { const auto* p = find_player(s, id); return p ? p->name : std::string("?"); }
inline Entity body_of(const SocialState& s, PlayerId id) {
    for (const auto& b : s.bodies) if (b.id == id) return b.entity;
    return null_entity;
}
inline PlayerId player_of(const SocialState& s, Entity e) {
    for (const auto& b : s.bodies) if (b.entity == e) return b.id;
    return 0;
}

// ---------------- text from players ----------------
/// What a player typed, safe to show: valid UTF-8, one line, no marks (<b>) and no {sources}.
inline std::string clean_words(const std::string& in, std::size_t max) {
    std::string out;
    for (std::size_t i = 0; i < in.size();) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        const std::size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        bool ok = n > 0 && i + n <= in.size();
        for (std::size_t k = 1; ok && k < n; ++k) ok = (static_cast<unsigned char>(in[i + k]) & 0xC0) == 0x80;
        if (!ok) { ++i; continue; }
        if (out.size() + n > max) break;
        if (n > 1) out.append(in, i, n);
        else if (c == '{') out += '(';
        else if (c == '}') out += ')';
        else if (c == '<' && i + 1 < in.size() && in[i + 1] != ' ' && !std::isdigit(static_cast<unsigned char>(in[i + 1]))) {}
        else if (c >= 32 && c != 127) out += static_cast<char>(c);
        i += n;
    }
    const auto from = out.find_first_not_of(' '), to = out.find_last_not_of(' ');
    return from == std::string::npos ? std::string() : out.substr(from, to - from + 1);
}

// ---------------- parties ----------------
inline Party* party_of(SocialState& s, PlayerId p) {
    for (auto& pt : s.parties) if (std::find(pt.members.begin(), pt.members.end(), p) != pt.members.end()) return &pt;
    return nullptr;
}
inline const Party* party_of(const SocialState& s, PlayerId p) { return party_of(const_cast<SocialState&>(s), p); }
inline bool leave_party(SocialState& s, PlayerId p) {
    Party* pt = party_of(s, p);
    if (!pt) return false;
    std::erase(pt->members, p);
    if (pt->leader == p && !pt->members.empty()) pt->leader = pt->members.front();
    if (pt->members.size() < 2) std::erase_if(s.parties, [id = pt->id](const Party& x) { return x.id == id; });   // one is no party
    ++s.version;
    return true;
}
inline bool join_party(SocialState& s, PlayerId with, PlayerId p) {
    if (with == p || !find_player(s, with) || !find_player(s, p)) return false;
    Party* pt = party_of(s, with);
    if (pt && (pt->members.size() >= kPartyMax || std::find(pt->members.begin(), pt->members.end(), p) != pt->members.end())) return false;
    const uint32_t id = pt ? pt->id : 0;
    leave_party(s, p);
    pt = nullptr;
    for (auto& x : s.parties) if (id && x.id == id) pt = &x;
    if (!pt) {
        s.parties.push_back({s.next++, with, {with}});
        pt = &s.parties.back();
    }
    pt->members.push_back(p);
    ++s.version;
    return true;
}
inline bool kick_from_party(SocialState& s, PlayerId leader, PlayerId target) {
    const Party* pt = party_of(s, leader);
    return pt && pt->leader == leader && target != leader && party_of(s, target) == pt && leave_party(s, target);
}
// ---------------- chat ----------------
/// (The engine's own texts go out as `{text.engine.chat.<name>}`: each player reads them in their language.)
inline void game_says(SocialState& s, std::vector<PlayerId> to, const std::string& text) {
    s.chat.push_back({++s.line, ChatChannel::Game, {}, text, std::move(to)});
    if (s.chat.size() > 200) s.chat.erase(s.chat.begin(), s.chat.begin() + 50);
    ++s.version;
}
inline std::vector<PlayerId> chat_recipients(World& w, const SocialState& s, PlayerId sender, ChatChannel channel, PlayerId whisper_to) {
    std::vector<PlayerId> to;
    if (channel == ChatChannel::Whisper) return {sender, whisper_to};
    if (channel == ChatChannel::Party) { const Party* pt = party_of(s, sender); return pt ? pt->members : std::vector<PlayerId>{}; }
    const PlayerCard* me = find_player(s, sender);
    if (channel == ChatChannel::Guild && (!me || me->guild.empty())) return {};
    const auto at = [&](PlayerId p) { const Entity e = body_of(s, p); return w.valid(e) ? w.try_get<LocalToWorld>(e) : nullptr; };
    const LocalToWorld* here = channel == ChatChannel::Near ? at(sender) : nullptr;
    for (const auto& p : s.players) {
        if (channel == ChatChannel::Guild && p.guild != me->guild) continue;
        if (channel == ChatChannel::Near && p.id != sender) {
            const LocalToWorld* there = at(p.id);
            if (!here || !there || glm::distance(glm::vec3(here->value[3]), glm::vec3(there->value[3])) > kNearChat) continue;
        }
        to.push_back(p.id);
    }
    return to;
}
/// A line as typed: "/p", "/g", "/n", "/a" and "/w <name>" say to whom; any other "/word" is
/// for the game: the event `chat.command`.
inline bool say(World& w, SocialState& s, PlayerId who, const std::string& typed, GameplayEventBus* bus) {
    std::string text = clean_words(typed, 200);
    if (text.empty() || !find_player(s, who)) return false;
    const auto told = std::find_if(s.talked.begin(), s.talked.end(), [&](const auto& t) { return t.first == who; });
    if (told != s.talked.end() && told->second > 5.0f) return false;
    if (told != s.talked.end()) told->second += 1.0f; else s.talked.emplace_back(who, 1.0f);
    ChatChannel channel = ChatChannel::All;
    PlayerId    whisper_to = 0;
    if (text[0] == '/') {
        const auto space = text.find(' ');
        const std::string word = text.substr(1, space == std::string::npos ? std::string::npos : space - 1);
        std::string rest = space == std::string::npos ? std::string() : clean_words(text.substr(space), 200);
        if (word == "a") channel = ChatChannel::All;
        else if (word == "n") channel = ChatChannel::Near;
        else if (word == "p") channel = ChatChannel::Party;
        else if (word == "g") channel = ChatChannel::Guild;
        else if (word == "w") {
            channel = ChatChannel::Whisper;
            std::size_t len = 0;                                       // (a name can have a space: the longest that fits)
            for (const auto& p : s.players)
                if (p.id != who && p.name.size() > len && rest.rfind(p.name, 0) == 0 && (rest.size() == p.name.size() || rest[p.name.size()] == ' ')) { whisper_to = p.id; len = p.name.size(); }
            if (!whisper_to) { game_says(s, {who}, "{text.engine.chat.no_name}"); return false; }
            rest = clean_words(rest.substr(len), 200);
        } else {
            if (bus) { GameplayEvent ev; ev.name = "chat.command"; ev.instigator = ev.target = body_of(s, who); ev.param = text.substr(1); bus->publish(ev); }
            return true;
        }
        text = rest;
        if (text.empty()) return false;
    }
    auto to = chat_recipients(w, s, who, channel, whisper_to);
    if (to.empty()) { game_says(s, {who}, channel == ChatChannel::Party ? "{text.engine.chat.no_party}" : "{text.engine.chat.no_guild}"); return false; }
    s.chat.push_back({++s.line, channel, player_name(s, who) + (whisper_to ? " > " + player_name(s, whisper_to) : std::string()), text, std::move(to)});
    if (s.chat.size() > 200) s.chat.erase(s.chat.begin(), s.chat.begin() + 50);
    ++s.version;
    if (bus) { GameplayEvent ev; ev.name = "chat"; ev.instigator = ev.target = body_of(s, who); ev.value = static_cast<float>(channel); ev.param = text; bus->publish(ev); }
    return true;
}

// ---------------- trade ----------------
inline Trade* trade_of(SocialState& s, PlayerId p) {
    for (auto& t : s.trades) if (t.side[0].who == p || t.side[1].who == p) return &t;
    return nullptr;
}
inline const Trade* trade_of(const SocialState& s, PlayerId p) { return trade_of(const_cast<SocialState&>(s), p); }
inline bool same_item(const ItemInstance& a, const ItemInstance& b) {
    return a.def_id == b.def_id && a.rarity == b.rarity && a.affixes.size() == b.affixes.size() &&
           std::equal(a.affixes.begin(), a.affixes.end(), b.affixes.begin(), [](const RolledAffix& x, const RolledAffix& y) {
               return x.attribute == y.attribute && x.amount == y.amount && x.name == y.name; });
}
/// Take exactly this one out of a bag; false (and nothing taken) when there are not as many.
inline bool take_instance(Inventory& bag, const ItemInstance& it) {
    int there = 0;
    for (const auto& i : bag.items) if (same_item(i, it)) there += i.quantity;
    if (it.quantity <= 0 || there < it.quantity) return false;
    int left = it.quantity;
    for (auto& i : bag.items) if (left > 0 && same_item(i, it)) { const int n = std::min(left, i.quantity); i.quantity -= n; left -= n; }
    std::erase_if(bag.items, [](const ItemInstance& i) { return i.quantity <= 0; });
    return true;
}
/// A line of the bag, by what a screen calls it: "<place>:<item>".
inline std::string bag_key(std::size_t at, const ItemInstance& it) { return std::to_string(at) + ":" + it.def_id; }
inline bool offer_item(World& w, SocialState& s, PlayerId who, const std::string& key, bool all) {
    Trade* t = trade_of(s, who);
    const Entity e = body_of(s, who);
    const Inventory* bag = t && w.valid(e) ? w.try_get<Inventory>(e) : nullptr;
    const auto colon = key.find(':');
    if (!bag || colon == std::string::npos) return false;
    const std::size_t at = static_cast<std::size_t>(std::strtoul(key.c_str(), nullptr, 10));
    if (at >= bag->items.size() || bag->items[at].def_id != key.substr(colon + 1)) return false;
    TradeSide& mine = t->side[t->side[0].who == who ? 0 : 1];
    ItemInstance it = bag->items[at];
    int free = 0;
    for (const auto& i : bag->items) if (same_item(i, it)) free += i.quantity;
    ItemInstance* there = nullptr;
    for (auto& o : mine.items) if (same_item(o, it)) { free -= o.quantity; there = &o; }
    it.quantity = std::min(free, all ? it.quantity : 1);
    if (it.quantity <= 0 || (!there && mine.items.size() >= 24)) return false;
    if (there) there->quantity += it.quantity; else mine.items.push_back(it);
    t->side[0].agreed = t->side[1].agreed = false;                     // what one agreed to has changed
    ++s.version;
    return true;
}
inline bool take_back(SocialState& s, PlayerId who, const std::string& key) {
    Trade* t = trade_of(s, who);
    if (!t) return false;
    auto& mine = t->side[t->side[0].who == who ? 0 : 1].items;
    const std::size_t at = static_cast<std::size_t>(std::strtoul(key.c_str(), nullptr, 10));
    if (at >= mine.size() || key != bag_key(at, mine[at])) return false;
    mine.erase(mine.begin() + static_cast<std::ptrdiff_t>(at));
    t->side[0].agreed = t->side[1].agreed = false;
    ++s.version;
    return true;
}
inline bool offer_money(World& w, SocialState& s, PlayerId who, float money) {
    Trade* t = trade_of(s, who);
    const Entity e = body_of(s, who);
    if (!t || !w.valid(e) || !std::isfinite(money)) return false;
    t->side[t->side[0].who == who ? 0 : 1].money = std::floor(std::clamp(money, 0.0f, std::max(0.0f, wallet_balance(w, e))));
    t->side[0].agreed = t->side[1].agreed = false;
    ++s.version;
    return true;
}
inline void close_trade(SocialState& s, uint32_t id) { std::erase_if(s.trades, [&](const Trade& t) { return t.id == id; }); ++s.version; }
/// One side agrees; when both do, everything changes hands at once or nothing does.
inline bool agree_to_trade(World& w, SocialState& s, PlayerId who, GameplayEventBus* bus = nullptr) {
    Trade* t = trade_of(s, who);
    if (!t) return false;
    t->side[t->side[0].who == who ? 0 : 1].agreed = true;
    ++s.version;
    if (!t->side[0].agreed || !t->side[1].agreed) return true;
    const Entity e[2] = {body_of(s, t->side[0].who), body_of(s, t->side[1].who)};
    const auto fails = [&](const std::string& why) {
        t->side[0].agreed = t->side[1].agreed = false;
        game_says(s, {t->side[0].who, t->side[1].who}, why);
        return false;
    };
    if (!w.valid(e[0]) || !w.valid(e[1])) return fails("The trade did not work.");
    Inventory bag[2];
    for (int i = 0; i < 2; ++i) {
        if (const Inventory* b = w.try_get<Inventory>(e[i])) bag[i] = *b;
        if (wallet_balance(w, e[i]) < t->side[i].money) return fails(player_name(s, t->side[i].who) + " no longer has that much money.");
        for (const auto& it : t->side[i].items) if (!take_instance(bag[i], it)) return fails(player_name(s, t->side[i].who) + " no longer has all of it.");
    }
    for (int i = 0; i < 2; ++i)
        for (const auto& it : t->side[1 - i].items) if (inventory_add(bag[i], it) > 0) return fails(player_name(s, t->side[i].who) + " has no room for it.");
    for (int i = 0; i < 2; ++i) {
        if (w.has<Inventory>(e[i])) w.get<Inventory>(e[i]) = std::move(bag[i]); else w.add<Inventory>(e[i], std::move(bag[i]));
    }
    for (int i = 0; i < 2; ++i) if (t->side[i].money > 0.0f) { wallet_spend(w, e[i], t->side[i].money); wallet_add(w, e[1 - i], t->side[i].money); }
    if (bus) for (int i = 0; i < 2; ++i) { GameplayEvent ev; ev.name = "trade.done"; ev.instigator = e[i]; ev.target = e[1 - i]; bus->publish(ev); }
    game_says(s, {t->side[0].who, t->side[1].who}, "{text.engine.chat.trade_done}");
    close_trade(s, t->id);
    return true;
}

// ---------------- leaderboards ----------------
/// Its place (from 1), or 0 when it is not among the ones kept. A board needs no file: then the highest is first.
inline int submit_score(SocialState& s, const std::string& id, const std::string& name, float value) {
    if (id.empty() || name.empty() || !std::isfinite(value)) return 0;
    static const BoardDef plain;
    const BoardDef* f = find_board(id);
    const BoardDef& d = f ? *f : plain;
    const auto better = [&](float a, float b) { return d.best == BoardOrder::Lowest ? a < b : a > b; };
    auto it = std::find_if(s.boards.begin(), s.boards.end(), [&](const Board& b) { return b.id == id; });
    if (it == s.boards.end()) { if (s.boards.size() >= 256) return 0; s.boards.push_back({id, {}}); it = s.boards.end() - 1; }
    auto& all = it->scores;
    if (!d.every_try) {
        const auto had = std::find_if(all.begin(), all.end(), [&](const Score& x) { return x.name == name; });
        if (had != all.end()) {
            if (!better(value, had->value)) return static_cast<int>(had - all.begin()) + 1;
            all.erase(had);
        }
    }
    const auto at = std::find_if(all.begin(), all.end(), [&](const Score& x) { return better(value, x.value); });   // (a tie: who was first stays first)
    const int place = static_cast<int>(at - all.begin()) + 1;
    if (place > d.keep) return 0;
    all.insert(at, {name, value});
    if (all.size() > static_cast<std::size_t>(d.keep)) all.resize(static_cast<std::size_t>(d.keep));
    ++s.boards_version;
    ++s.version;
    return place;
}
inline const Board* scores_of(const SocialState& s, const std::string& id) {
    for (const auto& b : s.boards) if (b.id == id) return &b;
    return nullptr;
}
inline std::string shown_score(const BoardDef* d, float v) {
    char t[48];
    if (d && d->shows == BoardShows::Time) {
        const int ms = static_cast<int>(std::lround(std::clamp(v, 0.0f, 359999.0f) * 1000.0f));
        std::snprintf(t, sizeof t, "%d:%02d.%03d", ms / 60000, ms / 1000 % 60, ms % 1000);
    } else if (v == std::floor(v) && std::abs(v) < 1e9f) std::snprintf(t, sizeof t, "%.0f", static_cast<double>(v));
    else std::snprintf(t, sizeof t, "%.2f", static_cast<double>(v));
    return t;
}
/// As a file: `<board> <value> <name>`, a line each.
inline std::string boards_text(const SocialState& s) {
    std::ostringstream out;
    out.precision(9);
    for (const auto& b : s.boards) for (const auto& x : b.scores) out << b.id << " " << x.value << " " << x.name << "\n";
    return out.str();
}
inline void read_boards_text(SocialState& s, const std::string& text) {
    s.boards.clear();
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        std::istringstream l(line);
        std::string id, name;
        float v = 0.0f;
        if (l >> id >> v && std::getline(l >> std::ws, name)) submit_score(s, id, clean_words(name, 24), v);
    }
}

// ---------------- what a player asks for ----------------
inline bool leave_guild(World& w, SocialState& s, PlayerId who) {
    const Entity e = body_of(s, who);
    const GuildMember* g = w.valid(e) ? w.try_get<GuildMember>(e) : nullptr;
    if (!g) return false;
    const std::string guild = g->guild;
    const bool led = g->rank >= 2;
    w.remove<GuildMember>(e);
    ++s.version;
    // The highest of those that are here leads it now, if nobody else does.
    if (!led) return true;
    GuildMember* next = nullptr;
    for (const auto& b : s.bodies)
        if (GuildMember* o = b.id != who && w.valid(b.entity) ? w.try_get<GuildMember>(b.entity) : nullptr; o && o->guild == guild && (!next || o->rank > next->rank)) next = o;
    if (next) next->rank = 2;
    return true;
}
inline bool invite(World& w, SocialState& s, PlayerId from, PlayerId to, AskFor what) {
    if (from == to || !find_player(s, from) || !find_player(s, to)) return false;
    const Entity a = body_of(s, from), b = body_of(s, to);
    if (what == AskFor::Party) {
        const Party* p = party_of(s, from);
        if (p && (p->leader != from || p->members.size() >= kPartyMax || party_of(s, to) == p)) return false;
    } else if (what == AskFor::Guild) {
        const GuildMember* g = w.valid(a) ? w.try_get<GuildMember>(a) : nullptr;
        if (!g || g->rank < 1 || (w.valid(b) && w.has<GuildMember>(b))) return false;
    } else {
        const LocalToWorld* x = w.valid(a) ? w.try_get<LocalToWorld>(a) : nullptr;
        const LocalToWorld* y = w.valid(b) ? w.try_get<LocalToWorld>(b) : nullptr;
        if (!x || !y || trade_of(s, from) || trade_of(s, to)) return false;
        if (glm::distance(glm::vec3(x->value[3]), glm::vec3(y->value[3])) > kTradeReach) { game_says(s, {from}, player_name(s, to) + " {text.engine.chat.is_far}"); return false; }
    }
    for (const auto& i : s.asked) if (i.from == from && i.to == to && i.what == what) return true;
    s.asked.push_back({s.next++, what, from, to});
    ++s.version;
    return true;
}
inline bool answer(World& w, SocialState& s, PlayerId who, uint32_t id, bool yes) {
    const auto it = std::find_if(s.asked.begin(), s.asked.end(), [&](const Invitation& i) { return i.to == who && (i.id == id || id == 0); });
    if (it == s.asked.end()) return false;
    const Invitation i = *it;
    s.asked.erase(it);
    ++s.version;
    if (!yes) { game_says(s, {i.from}, player_name(s, who) + " {text.engine.chat.says_no}"); return true; }
    if (i.what == AskFor::Party) return join_party(s, i.from, who);
    if (i.what == AskFor::Guild) {
        const Entity a = body_of(s, i.from), b = body_of(s, who);
        const GuildMember* g = w.valid(a) ? w.try_get<GuildMember>(a) : nullptr;
        if (!g || !w.valid(b) || w.has<GuildMember>(b)) return false;
        const std::string guild = g->guild;
        w.add<GuildMember>(b, GuildMember{guild, 0});
        return true;
    }
    if (trade_of(s, i.from) || trade_of(s, who)) return false;
    Trade t;
    t.id = s.next++;
    t.side[0].who = i.from;
    t.side[1].who = who;
    s.trades.push_back(std::move(t));
    return true;
}
/// What a player asks for, by the word a button `does`: the one way in, for this computer's
/// player and for a guest's. False: not a word of this, or it could not be done.
inline bool social_word(const std::string& what) {
    static const char* k[] = {"say", "party_invite", "party_kick", "party_leave", "guild_found", "guild_invite", "guild_leave", "guild_kick", "guild_rank",
                              "trade", "trade_put", "trade_one", "trade_back", "trade_money", "trade_agree", "trade_close", "accept", "decline"};
    return std::any_of(std::begin(k), std::end(k), [&](const char* x) { return what == x; });
}
inline bool social_do(World& w, SocialState& s, PlayerId who, const std::string& what, const std::string& arg, GameplayEventBus* bus = nullptr) {
    if (!find_player(s, who)) return false;
    const auto other = static_cast<PlayerId>(std::strtoul(arg.c_str(), nullptr, 10));
    const Entity e = body_of(s, who), o = body_of(s, other);
    const auto rank = [&](Entity x) { const GuildMember* g = w.valid(x) ? w.try_get<GuildMember>(x) : nullptr; return g ? g->rank : -1; };
    const auto one_guild = [&] { return rank(e) >= 0 && rank(o) >= 0 && w.get<GuildMember>(e).guild == w.get<GuildMember>(o).guild; };
    if (what == "say") return say(w, s, who, arg, bus);
    if (what == "party_invite") return invite(w, s, who, other, AskFor::Party);
    if (what == "party_kick") return kick_from_party(s, who, other);
    if (what == "party_leave") return leave_party(s, who);
    if (what == "guild_invite") return invite(w, s, who, other, AskFor::Guild);
    if (what == "guild_leave") return leave_guild(w, s, who);
    if (what == "guild_kick") return who != other && one_guild() && rank(e) >= 1 && rank(e) > rank(o) && leave_guild(w, s, other);
    if (what == "guild_rank") {                                        // a member becomes an officer, an officer a member
        if (who == other || !one_guild() || rank(e) < 2) return false;
        w.get<GuildMember>(o).rank = rank(o) == 0 ? 1 : 0;
        ++s.version;
        return true;
    }
    if (what == "guild_found") {
        const std::string name = clean_words(arg, 24);
        if (name.empty() || !w.valid(e) || w.has<GuildMember>(e)) return false;
        for (const auto& p : s.players) if (p.guild == name) { game_says(s, {who}, "{text.engine.chat.guild_taken}"); return false; }
        w.add<GuildMember>(e, GuildMember{name, 2});
        ++s.version;
        return true;
    }
    if (what == "trade") return invite(w, s, who, other, AskFor::Trade);
    if (what == "trade_put" || what == "trade_one") return offer_item(w, s, who, arg, what == "trade_put");
    if (what == "trade_back") return take_back(s, who, arg);
    if (what == "trade_money") return offer_money(w, s, who, static_cast<float>(std::atof(arg.c_str())));
    if (what == "trade_agree") return agree_to_trade(w, s, who, bus);
    if (what == "trade_close") {
        const Trade* t = trade_of(s, who);
        if (!t) return false;
        game_says(s, {t->side[0].who, t->side[1].who}, "{text.engine.chat.no_trade}");
        close_trade(s, t->id);
        return true;
    }
    if (what == "accept" || what == "decline") return answer(w, s, who, other, what == "accept");
    return false;
}

/// Who is there now. Called each frame where the game is decided.
inline void social_tick(World& w, SocialState& s, float dt, std::vector<PlayerBody> here) {
    for (auto& t : s.talked) t.second = std::max(0.0f, t.second - dt);
    std::vector<PlayerCard> cards;
    for (auto& b : here) {
        PlayerCard c;
        c.id   = b.id;
        c.name = clean_words(b.name, 24);
        if (c.name.empty()) c.name = "Player " + std::to_string(cards.size() + 1);
        for (int n = 2; std::any_of(cards.begin(), cards.end(), [&](const PlayerCard& o) { return o.name == c.name; }); ++n)
            c.name = clean_words(b.name, 20) + " " + std::to_string(n);
        if (w.valid(b.entity)) {
            if (const auto* g = w.try_get<GuildMember>(b.entity)) { c.guild = g->guild; c.rank = g->rank; }
            if (const auto* a = w.try_get<AttributeSet>(b.entity))
                if (const auto* h = a->find("Health"); h && h->max > 0.0f) c.health = std::ceil(std::clamp(h->current / h->max, 0.0f, 1.0f) * 20.0f) / 20.0f;
        }
        cards.push_back(std::move(c));
    }
    for (const auto& old : s.players)
        if (std::none_of(cards.begin(), cards.end(), [&](const PlayerCard& c) { return c.id == old.id; })) {
            leave_party(s, old.id);
            if (const Trade* t = trade_of(s, old.id)) close_trade(s, t->id);
            std::erase_if(s.asked, [&](const Invitation& i) { return i.from == old.id || i.to == old.id; });
        }
    if (cards != s.players) { s.players = std::move(cards); ++s.version; }
    s.bodies = std::move(here);
    if (std::erase_if(s.asked, [&](Invitation& i) { return (i.left -= dt) <= 0.0f; }) > 0) ++s.version;
    const auto at = [&](PlayerId p) { const Entity e = body_of(s, p); return w.valid(e) ? w.try_get<LocalToWorld>(e) : nullptr; };
    for (std::size_t i = 0; i < s.trades.size(); ++i) {
        const auto *a = at(s.trades[i].side[0].who), *b = at(s.trades[i].side[1].who);
        if (a && b && glm::distance(glm::vec3(a->value[3]), glm::vec3(b->value[3])) <= kTradeReach + 3.0f) continue;
        game_says(s, {s.trades[i].side[0].who, s.trades[i].side[1].who}, "{text.engine.chat.trade_far}");
        close_trade(s, s.trades[i--].id);
    }
    // The party as a tag, for who is a friend.
    for (const auto& b : s.bodies) {
        if (!w.valid(b.entity)) continue;
        const Party* p = party_of(s, b.id);
        const std::string want = p ? "party." + std::to_string(p->id) : std::string(), has(party_tag(w, b.entity));
        if (want == has) continue;
        if (!w.has<GameplayTags>(b.entity)) w.add<GameplayTags>(b.entity, GameplayTags{});
        auto& tags = w.get<GameplayTags>(b.entity);
        if (!has.empty()) tags.remove_exact(has);
        if (!want.empty()) tags.add(want);
    }
}
/// A lap or a finish that a board counts by itself.
inline void boards_hear(SocialState& s, const GameplayEvent& ev) {
    const bool lap = ev.name == "race.lap", finish = ev.name == "race.finish";
    if (!lap && !finish) return;
    const PlayerId who = player_of(s, ev.instigator);
    if (!who) return;
    for (const auto& d : board_registry())
        if (const std::string& track = lap ? d.lap : d.race; !track.empty() && track == ev.param) submit_score(s, d.id, player_name(s, who), ev.value);
}

// ---------------- what one player may see, over the net ----------------
inline std::vector<uint8_t> view_for(const SocialState& s, PlayerId who) {
    using namespace detail;
    std::vector<uint8_t> out;
    const auto num = [&](std::size_t n) { put_i32(out, static_cast<int>(n)); };
    num(who);
    num(s.players.size());
    for (const auto& p : s.players) { num(p.id); put_str(out, p.name); put_str(out, p.guild); num(static_cast<std::size_t>(p.rank)); put_f32(out, p.health); }
    const Party* pt = party_of(s, who);
    num(pt ? pt->id : 0); num(pt ? pt->leader : 0); num(pt ? pt->members.size() : 0);
    if (pt) for (const PlayerId m : pt->members) num(m);
    const auto mine = [&](const Invitation& i) { return i.to == who || i.from == who; };
    num(static_cast<std::size_t>(std::count_if(s.asked.begin(), s.asked.end(), mine)));
    for (const auto& i : s.asked) if (mine(i)) { num(i.id); num(static_cast<std::size_t>(i.what)); num(i.from); num(i.to); }
    const Trade* t = trade_of(s, who);
    num(t ? t->id : 0);
    if (t) for (const auto& side : t->side) {
        num(side.who); put_f32(out, side.money); num(side.agreed ? 1 : 0); num(side.items.size());
        for (const auto& it : side.items) put_item_instance(out, it);
    }
    std::vector<const ChatLine*> lines;
    for (const auto& c : s.chat) if (std::find(c.to.begin(), c.to.end(), who) != c.to.end()) lines.push_back(&c);
    if (lines.size() > 40) lines.erase(lines.begin(), lines.end() - 40);
    num(lines.size());
    for (const auto* c : lines) { num(c->number); num(static_cast<std::size_t>(c->channel)); put_str(out, c->from); put_str(out, c->text); }
    std::size_t boards = std::min<std::size_t>(s.boards.size(), 32);
    num(boards);
    for (std::size_t i = 0; i < boards; ++i) {
        const auto& b = s.boards[i];
        const std::size_t n = std::min<std::size_t>(b.scores.size(), 20);
        put_str(out, b.id); num(n);
        for (std::size_t k = 0; k < n; ++k) { put_str(out, b.scores[k].name); put_f32(out, b.scores[k].value); }
    }
    return out;
}
/// Read what the host sent. False: it is broken, and nothing changed.
inline bool read_view(SocialState& out, const std::vector<uint8_t>& data) {
    using namespace detail;
    SocialState s;
    const uint8_t* p = data.data();
    const uint8_t* e = p + data.size();
    bool ok = true;
    const auto num = [&](int max = 0x7FFFFFFF) { int v = 0; ok = ok && get_i32(p, e, v) && v >= 0 && v <= max; return ok ? v : 0; };
    const auto text = [&] { std::string t; ok = ok && get_str(p, e, t); return t; };
    const auto real = [&] { float v = 0.0f; ok = ok && get_f32(p, e, v) && std::isfinite(v); return v; };
    s.me = static_cast<PlayerId>(num());
    for (int n = num(256); ok && n > 0; --n) { PlayerCard c; c.id = static_cast<PlayerId>(num()); c.name = text(); c.guild = text(); c.rank = num(9); c.health = real(); s.players.push_back(std::move(c)); }
    { Party pt; pt.id = static_cast<uint32_t>(num()); pt.leader = static_cast<PlayerId>(num());
      for (int n = num(256); ok && n > 0; --n) pt.members.push_back(static_cast<PlayerId>(num()));
      if (pt.id) s.parties.push_back(std::move(pt)); }
    for (int n = num(1024); ok && n > 0; --n) { Invitation i; i.id = static_cast<uint32_t>(num()); i.what = static_cast<AskFor>(num(2)); i.from = static_cast<PlayerId>(num()); i.to = static_cast<PlayerId>(num()); s.asked.push_back(i); }
    if (const int id = num(); ok && id) {
        Trade t; t.id = static_cast<uint32_t>(id);
        for (auto& side : t.side) {
            side.who = static_cast<PlayerId>(num()); side.money = real(); side.agreed = num(1) == 1;
            for (int n = num(64); ok && n > 0; --n) { ItemInstance it; ok = get_item_instance(p, e, it); side.items.push_back(std::move(it)); }
        }
        s.trades.push_back(std::move(t));
    }
    for (int n = num(64); ok && n > 0; --n) { ChatLine c; c.number = static_cast<uint32_t>(num()); c.channel = static_cast<ChatChannel>(num(5)); c.from = text(); c.text = text(); s.chat.push_back(std::move(c)); }
    for (int n = num(32); ok && n > 0; --n) { Board b; b.id = text(); for (int k = num(20); ok && k > 0; --k) { Score x; x.name = text(); x.value = real(); b.scores.push_back(std::move(x)); } s.boards.push_back(std::move(b)); }
    if (!ok) return false;
    s.version = out.version + 1;
    out = std::move(s);
    return true;
}

// ---------------- saved ----------------
inline void serialize_guild_member(const void* o, std::vector<uint8_t>& out) {
    const auto& g = *static_cast<const GuildMember*>(o);
    detail::put_str(out, g.guild); detail::put_i32(out, g.rank);
}
inline void deserialize_guild_member(void* o, const uint8_t* d, size_t n) {
    auto& g = *static_cast<GuildMember*>(o);
    const uint8_t* p = d;
    if (detail::get_str(p, d + n, g.guild)) detail::get_i32(p, d + n, g.rank);
}
inline void register_social_components() {
    register_authorable(make_authorable_custom<GuildMember>("Guild Member", &serialize_guild_member, &deserialize_guild_member));
}

}  // namespace schizo::ecs
