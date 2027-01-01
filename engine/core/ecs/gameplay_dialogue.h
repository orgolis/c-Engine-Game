#pragma once

// ============================================================================
// Dialogue: what somebody says, what can be answered, and what comes of it.
// ============================================================================
//
//   dialogue farmer
//     name Old farmer
//     line back
//       if quest wolves done
//       says You did it! Take what you like.
//     line hello
//       says The wolves are back. Will you help?
//       sound assets/audio/farmer_hello.wav
//     choice hello
//       says I will.
//       if not quest wolves
//       does quest wolves, flag farmer.met
//       to thanks
//     choice hello
//       says Not today.
//     line thanks
//       says Come back when it is done.
//   end
//
// A talk begins with the first line whose `if` holds, so what is said later comes first. A
// line goes to the choices with its id. Without any it goes on with `to`, and without that it
// ends. `to` can name several lines: the first one whose `if` holds.
//
// `if` and `does` are rules in words, with a comma between them:
//   if    [not] flag <name> [<number>] | item <id> [<number>] | quest <id> [open|done|new] |
//         tag <tag> | level <number> | money <number> | faction <id> <points>
//   does  quest <id> | flag <name> [<number>|+<n>|-<n>] | give <item> [<n>] | take <item> [<n>] |
//         money <n> | xp <n> | tag <tag> | untag <tag> | faction <id> <points> |
//         event <name> [<words>] | trade
//
// Whoever decides the game runs the talk: `Talking` on the player says where it is, and a
// guest is told. Files: assets/gameplay/dialogues/*.dialogue.

#include "world.h"
#include "authorable_components.h"
#include "component_serialize.h"
#include "components.h"
#include "definition_text.h"
#include "gameplay_crafting.h"
#include "gameplay_economy.h"
#include "gameplay_events.h"
#include "gameplay_factions.h"
#include "gameplay_inventory.h"
#include "gameplay_progression.h"
#include "gameplay_quests.h"
#include "gameplay_savegame.h"      // world flags
#include "gameplay_tags.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace schizo::ecs {

struct DialogueLine {
    std::string id, says, speaker, sound, when, does, to;
    bool operator==(const DialogueLine&) const = default;
};
struct DialogueChoice {
    std::string line, says, when, does, to;
    bool grey = false;               // shown, but not to be chosen, when `if` does not hold
    bool operator==(const DialogueChoice&) const = default;
};
struct DialogueDef {
    std::string id, name;
    std::vector<DialogueLine>   lines;
    std::vector<DialogueChoice> choices;
    bool operator==(const DialogueDef&) const = default;

    const DialogueLine* line(const std::string& which) const {
        for (const auto& l : lines) if (l.id == which) return &l;
        return nullptr;
    }
};

inline constexpr const char* kDialogueIfHint =
    "All of them, with a comma between: flag met.farmer, item key 2, quest wolves done, tag guild.smith, level 5, money 100, faction village 20. With \"not\" in front: the opposite.";
inline constexpr const char* kDialogueDoesHint =
    "With a comma between: quest wolves, flag met.farmer, give potion 2, take key, money 50, xp 100, tag guild.smith, faction village 5, event gate.open, trade.";

inline const def::Fields& dialogue_line_fields() {
    using D = DialogueLine;
    using def::field;
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        field<&D::id>("", "line").hint("A name for it. Choices belong to it by this name, and others go to it."),
        field<&D::says>("says", "says").text(),
        field<&D::speaker>("speaker", "who says it").text().hint("Empty: who the talk is with."),
        field<&D::sound>("sound", "sound").names("sound"),
        field<&D::when>("if", "only if").text().hint(kDialogueIfHint),
        field<&D::does>("does", "then happens").text().hint(kDialogueDoesHint),
        field<&D::to>("to", "goes on with").text().hint("A line, or several with a space between: the first one that can be said. Empty: the talk ends. Not used when there are choices."),
    });
    return f;
}
inline const def::Fields& dialogue_choice_fields() {
    using D = DialogueChoice;
    using def::field;
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        field<&D::line>("", "answers").hint("The line it is an answer to."),
        field<&D::says>("says", "says").text(),
        field<&D::when>("if", "only if").text().hint(kDialogueIfHint),
        field<&D::grey>("grey", "else shown grey").hint("Off: it is not there at all while its rule does not hold."),
        field<&D::does>("does", "then happens").text().hint(kDialogueDoesHint),
        field<&D::to>("to", "goes on with").text().hint("A line, or several with a space between: the first one that can be said. Empty: the talk ends."),
    });
    return f;
}
inline const def::Fields& dialogue_fields() {
    using D = DialogueDef;
    using def::field;
    static const def::Fields f = def::describe<D>("dialogue", {
        def::under(nullptr, { field<&D::name>("name", "name").text().hint("Over the text, unless a line says who speaks.") }),
        def::under("What is said", {
            def::list<&D::lines>("line", "line", &dialogue_line_fields).opens([](const void*) { return true; }),
        }),
        def::under("What can be answered", {
            def::list<&D::choices>("choice", "choice", &dialogue_choice_fields).opens([](const void*) { return true; }),
        }),
    });
    return f;
}
inline std::vector<DialogueDef> parse_dialogues_text(const std::string& text) { return def::read_blocks<DialogueDef>(dialogue_fields(), text); }
inline std::vector<DialogueDef>& dialogue_registry() { static std::vector<DialogueDef> r; return r; }
inline const DialogueDef* find_dialogue(const std::string& id) {
    for (const auto& d : dialogue_registry()) if (d.id == id) return &d;
    return nullptr;
}

/// Somebody to talk to, and the talk.
struct Talker { std::string dialogue; };
/// One answer as it can be seen: `at` is its place in the file, -1 what goes on without one.
struct DialogueAnswer {
    int at = -1;
    bool can = true;
    bool operator==(const DialogueAnswer&) const = default;
};
/// A talk under way, on the player. Never saved.
struct Talking {
    std::string dialogue, line;
    Entity      other = null_entity;
    uint32_t    turn = 0;            // another one with every line: the same line said again is news, too
    std::vector<DialogueAnswer> answers;     // what is open now, as whoever decides the game sees it
};

inline constexpr float kTalkReach = 6.0f;

namespace dialogue_detail {
/// "a b, c" as {{"a", "b"}, {"c"}}.
inline std::vector<std::vector<std::string>> rules(const std::string& text) {
    std::vector<std::vector<std::string>> all;
    std::istringstream in(text);
    for (std::string one; std::getline(in, one, ',');) {
        std::istringstream words(one);
        std::vector<std::string> r;
        for (std::string w; words >> w;) r.push_back(w);
        if (!r.empty()) all.push_back(std::move(r));
    }
    return all;
}
inline float number(const std::vector<std::string>& r, std::size_t i, float otherwise) {
    if (i >= r.size()) return otherwise;
    char* end = nullptr;
    const float v = std::strtof(r[i].c_str(), &end);
    return end != r[i].c_str() ? v : otherwise;
}
inline int whole(const std::vector<std::string>& r, std::size_t i, int otherwise) {
    return static_cast<int>(std::clamp(number(r, i, static_cast<float>(otherwise)), -1e9f, 1e9f));
}
inline WorldFlags* flags(World& w) {
    WorldFlags* found = nullptr;
    w.each<WorldFlags>([&](Entity, WorldFlags& f) { if (!found) found = &f; });
    return found;
}
inline bool holds_one(World& w, Entity who, std::vector<std::string> r) {
    const bool opposite = r.front() == "not";
    if (opposite) r.erase(r.begin());
    if (r.size() < 2) return false;
    const std::string &kind = r[0], &what = r[1];
    bool is = false;
    if (kind == "flag") {
        const WorldFlags* f = flags(w);
        const int v = f ? world_flag(*f, what) : 0;
        is = r.size() > 2 ? v >= whole(r, 2, 1) : v != 0;
    } else if (kind == "item") {
        const Inventory* bag = w.try_get<Inventory>(who);
        is = bag && inventory_count(*bag, what) >= std::max(1, whole(r, 2, 1));
    } else if (kind == "quest") {
        const QuestLog* log = w.try_get<QuestLog>(who);
        const std::string how = r.size() > 2 ? r[2] : "";
        is = how == "new"    ? can_start_quest(w, who, what)
           : how == "open"   ? log && find_progress(*log, what)
           : how == "done"   ? log && quest_done(*log, what)
                             : log && has_quest(*log, what);
    } else if (kind == "tag") {
        const GameplayTags* tags = w.try_get<GameplayTags>(who);
        is = tags && tags->has(what);
    } else if (kind == "level") {
        const Progression* p = w.try_get<Progression>(who);
        is = (p ? p->level : 1) >= whole(r, 1, 1);
    } else if (kind == "faction") {
        is = reputation(w, who, what) >= number(r, 2, 0.0f);
    } else if (kind == "money") {
        is = wallet_balance(w, who) >= number(r, 1, 0.0f);
    } else {
        return false;                // (dialogue_problems says so when the file is read)
    }
    return is != opposite;
}
/// What it takes is there. (Two rules can take the same thing.)
inline bool can_pay(World& w, Entity who, const std::string& does) {
    std::vector<ItemStack> all;
    float money = 0.0f;
    for (const auto& r : rules(does)) {
        if (r[0] == "money") money += std::min(0.0f, number(r, 1, 0.0f));
        if (r[0] != "take" || r.size() < 2) continue;
        const int n = std::max(1, whole(r, 2, 1));
        const auto same = std::find_if(all.begin(), all.end(), [&](const ItemStack& s) { return s.item_id == r[1]; });
        if (same != all.end()) same->quantity += n; else all.push_back({r[1], n});
    }
    const Inventory* bag = w.try_get<Inventory>(who);
    for (const auto& s : all) if (!bag || inventory_count(*bag, s.item_id) < s.quantity) return false;
    return money >= 0.0f || wallet_balance(w, who) >= -money;
}
inline void tell(GameplayEventBus* bus, const char* name, Entity who, Entity other, const std::string& param) {
    if (!bus) return;
    GameplayEvent ev;
    ev.name = name; ev.instigator = who; ev.target = other; ev.param = param;
    bus->publish(ev);
}
}  // namespace dialogue_detail

/// Whether a line or a choice is open to `who`.
inline bool dialogue_holds(World& w, Entity who, const std::string& rules) {
    for (const auto& r : dialogue_detail::rules(rules)) if (!dialogue_detail::holds_one(w, who, r)) return false;
    return true;
}

/// What a line or a choice does. `trade`: with the one they talk to.
inline void dialogue_does(World& w, Entity who, Entity other, const std::string& does, GameplayEventBus* bus) {
    using namespace dialogue_detail;
    for (const auto& r : rules(does)) {
        const std::string& kind = r[0];
        if (kind == "trade") { if (w.valid(other)) deal_with(w, who, other); continue; }
        if (r.size() < 2) continue;
        const std::string& what = r[1];
        const int n = std::max(1, whole(r, 2, 1));
        if (kind == "quest") start_quest(w, who, what, bus);
        else if (kind == "flag") {
            WorldFlags* f = flags(w);
            if (!f) { const Entity e = w.create(); w.add<WorldFlags>(e, WorldFlags{}); f = &w.get<WorldFlags>(e); }
            const bool more = r.size() > 2 && (r[2][0] == '+' || r[2][0] == '-');
            set_world_flag(*f, what, more ? world_flag(*f, what) + whole(r, 2, 0) : whole(r, 2, 1));
        }
        else if (kind == "give") {
            // What does not fit is owed, as a quest's reward is.
            if (!exchange_items(w, who, {}, {ItemStack{what, n}})) {
                if (!w.has<QuestLog>(who)) w.add<QuestLog>(who, QuestLog{});
                w.get<QuestLog>(who).owed.push_back(ItemStack{what, n});
            }
        }
        else if (kind == "take") exchange_items(w, who, {ItemStack{what, n}}, {});
        else if (kind == "faction") adjust_reputation(w, who, what, number(r, 2, 0.0f));
        else if (kind == "money") wallet_add(w, who, number(r, 1, 0.0f));
        else if (kind == "xp") grant_xp(w, who, std::max(0.0f, number(r, 1, 0.0f)));
        else if (kind == "tag" || kind == "untag") {
            if (!w.has<GameplayTags>(who)) w.add<GameplayTags>(who, GameplayTags{});
            auto& tags = w.get<GameplayTags>(who);
            if (kind == "tag") tags.add(what); else tags.remove_exact(what);
        }
        else if (kind == "event") {
            std::string words;
            for (std::size_t i = 2; i < r.size(); ++i) words += (i > 2 ? " " : "") + r[i];
            tell(bus, what.c_str(), who, other, words);
        }
    }
}

/// What can be answered to a line. -1 alone: nothing, it goes on by itself.
inline std::vector<DialogueAnswer> dialogue_answers(World& w, Entity who, const DialogueDef& d, const std::string& line) {
    std::vector<DialogueAnswer> out;
    for (std::size_t i = 0; i < d.choices.size(); ++i) {
        const DialogueChoice& c = d.choices[i];
        if (c.line != line) continue;
        const bool can = dialogue_holds(w, who, c.when) && dialogue_detail::can_pay(w, who, c.does);
        if (can || c.grey) out.push_back({static_cast<int>(i), can});
    }
    // (When nothing can be answered, the talk must not be stuck.)
    if (std::none_of(out.begin(), out.end(), [](const DialogueAnswer& a) { return a.can; })) out.push_back({});
    return out;
}

inline void end_talk(World& w, Entity who, GameplayEventBus* bus = nullptr) {
    const Talking* t = w.try_get<Talking>(who);
    if (!t) return;
    dialogue_detail::tell(bus, "talk.end", who, t->other, t->dialogue);
    w.remove<Talking>(who);
}

namespace dialogue_detail {
/// The first of these lines that can be said; without any the talk ends.
inline bool say_first(World& w, Entity who, const std::vector<const DialogueLine*>& lines, GameplayEventBus* bus) {
    Talking* t = w.try_get<Talking>(who);
    if (!t) return false;
    for (const DialogueLine* l : lines) {
        if (!l || !dialogue_holds(w, who, l->when) || !can_pay(w, who, l->does)) continue;
        t->line = l->id;
        ++t->turn;
        const Entity other = t->other;
        tell(bus, "talk.line", who, other, t->dialogue + "." + l->id);
        dialogue_does(w, who, other, l->does, bus);      // (from here on `t` can have moved)
        t = w.try_get<Talking>(who);
        if (const DialogueDef* d = t ? find_dialogue(t->dialogue) : nullptr) {
            auto answers = dialogue_answers(w, who, *d, t->line);
            w.get<Talking>(who).answers = std::move(answers);
        }
        return true;
    }
    end_talk(w, who, bus);
    return false;
}
inline bool go_to(World& w, Entity who, const DialogueDef& d, const std::string& to, GameplayEventBus* bus) {
    std::vector<const DialogueLine*> lines;
    std::istringstream in(to);
    for (std::string id; in >> id;) lines.push_back(d.line(id));
    return say_first(w, who, lines, bus);
}
}  // namespace dialogue_detail

/// Begins to talk. `id` empty: what the other one's Talker says. False: there is nothing to say.
inline bool start_talk(World& w, Entity who, Entity other, std::string id = {}, GameplayEventBus* bus = nullptr) {
    if (!w.valid(who)) return false;
    if (id.empty() && w.valid(other)) if (const Talker* t = w.try_get<Talker>(other)) id = t->dialogue;
    const DialogueDef* d = find_dialogue(id);
    if (!d) return false;
    end_talk(w, who, bus);
    w.add<Talking>(who, Talking{id, {}, other, 0, {}});
    dialogue_detail::tell(bus, "talk.start", who, other, id);
    std::vector<const DialogueLine*> lines;
    for (const auto& l : d->lines) lines.push_back(&l);
    return dialogue_detail::say_first(w, who, lines, bus);
}

/// The answer at this place of the file, or -1 to go on. False: not now.
inline bool talk_answer(World& w, Entity who, int at, GameplayEventBus* bus = nullptr) {
    const Talking* t = w.try_get<Talking>(who);
    const DialogueDef* d = t ? find_dialogue(t->dialogue) : nullptr;
    const DialogueLine* l = d ? d->line(t->line) : nullptr;
    if (!l) { end_talk(w, who, bus); return false; }
    const auto answers = dialogue_answers(w, who, *d, l->id);
    if (std::none_of(answers.begin(), answers.end(), [&](const DialogueAnswer& a) { return a.at == at && a.can; })) return false;
    if (at < 0) {
        dialogue_detail::go_to(w, who, *d, l->to, bus);
        return true;
    }
    const DialogueChoice c = d->choices[static_cast<std::size_t>(at)];
    const Entity other = t->other;
    dialogue_detail::tell(bus, "talk.answer", who, other, d->id + "." + c.line + "." + std::to_string(at));
    dialogue_does(w, who, other, c.does, bus);
    dialogue_detail::go_to(w, who, *d, c.to, bus);
    return true;
}

/// Every step, where the game is decided: what can be answered changes, and who walks away
/// (or whose other one is gone) is done talking.
inline void tick_talks(World& w, GameplayEventBus* bus = nullptr) {
    std::vector<Entity> over;
    for (const Entity who : w.view<Talking>()) {
        Talking& t = w.get<Talking>(who);
        const DialogueDef* d = find_dialogue(t.dialogue);
        const auto* here = w.try_get<LocalToWorld>(who);
        const auto* there = w.valid(t.other) ? w.try_get<LocalToWorld>(t.other) : nullptr;
        const bool gone = t.other != null_entity && !w.valid(t.other);
        const bool away = here && there && glm::distance(glm::vec3(here->value[3]), glm::vec3(there->value[3])) > kTalkReach;
        if (!d || !d->line(t.line) || gone || away) { over.push_back(who); continue; }
        auto now = dialogue_answers(w, who, *d, t.line);
        if (now != t.answers) t.answers = std::move(now);
    }
    for (const Entity who : over) end_talk(w, who, bus);
}

/// What is wrong with it, for whoever writes it.
inline std::vector<std::string> dialogue_problems(const DialogueDef& d) {
    std::vector<std::string> out;
    const auto lines = [&](const std::string& to, const std::string& where) {
        std::istringstream in(to);
        for (std::string id; in >> id;) if (!d.line(id)) out.push_back(where + " goes to '" + id + "', which is no line of it");
    };
    const auto words = [&](const std::string& text, bool deeds, const std::string& where) {
        static const std::vector<std::string> asks = {"flag", "item", "quest", "tag", "level", "money", "faction"},
                                              does = {"quest", "flag", "give", "take", "money", "xp", "tag", "untag", "faction", "event", "trade"};
        for (auto r : dialogue_detail::rules(text)) {
            if (!deeds && r.front() == "not") r.erase(r.begin());
            const auto& known = deeds ? does : asks;
            if (r.empty() || std::find(known.begin(), known.end(), r[0]) == known.end())
                out.push_back(where + ": '" + (r.empty() ? std::string("not") : r[0]) + "' is no word for " + (deeds ? "'does'" : "'if'"));
            else if (r.size() < 2 && r[0] != "trade") out.push_back(where + ": '" + r[0] + "' needs to say which");
            else if (r[0] == "faction" && !find_faction(r[1])) out.push_back(where + ": there is no faction '" + r[1] + "'");
            else if (r[0] == "quest" && !find_quest(r[1])) out.push_back(where + ": there is no quest '" + r[1] + "'");
            else if ((r[0] == "give" || r[0] == "take" || r[0] == "item") && !find_item(r[1])) out.push_back(where + ": there is no item '" + r[1] + "'");
        }
    };
    if (d.lines.empty()) out.push_back("nothing is said");
    for (std::size_t i = 0; i < d.lines.size(); ++i) {
        const auto& l = d.lines[i];
        const std::string where = "line " + l.id;
        for (std::size_t j = 0; j < i; ++j) if (d.lines[j].id == l.id) out.push_back(where + " is there twice");
        lines(l.to, where); words(l.when, false, where); words(l.does, true, where);
    }
    for (const auto& c : d.choices) {
        const std::string where = "choice \"" + c.says + "\"";
        if (!d.line(c.line)) out.push_back(where + " answers '" + c.line + "', which is no line of it");
        lines(c.to, where); words(c.when, false, where); words(c.does, true, where);
    }
    return out;
}

// ---------------- components ----------------
inline void serialize_talker(const void* o, std::vector<uint8_t>& out) { detail::put_str(out, static_cast<const Talker*>(o)->dialogue); }
inline void deserialize_talker(void* o, const uint8_t* d, std::size_t n) { const uint8_t* p = d; detail::get_str(p, d + n, static_cast<Talker*>(o)->dialogue); }
/// (For a guest: who it is with only the host knows.)
inline void serialize_talking(const void* o, std::vector<uint8_t>& out) {
    const auto& t = *static_cast<const Talking*>(o);
    detail::put_str(out, t.dialogue); detail::put_str(out, t.line); detail::put_i32(out, static_cast<int32_t>(t.turn));
    detail::put_i32(out, static_cast<int32_t>(t.answers.size()));
    for (const auto& a : t.answers) { detail::put_i32(out, a.at); detail::put_i32(out, a.can ? 1 : 0); }
}
inline void deserialize_talking(void* o, const uint8_t* d, std::size_t n) {
    auto& t = *static_cast<Talking*>(o);
    const uint8_t *p = d, *e = d + n;
    int32_t turn = 0, many = 0;
    if (!detail::get_str(p, e, t.dialogue) || !detail::get_str(p, e, t.line) || !detail::get_i32(p, e, turn) || !detail::get_i32(p, e, many)) return;
    t.turn = static_cast<uint32_t>(turn);
    t.answers.clear();
    for (int32_t i = 0, at = 0, can = 0; i < many && detail::get_i32(p, e, at) && detail::get_i32(p, e, can); ++i) t.answers.push_back({at, can != 0});
}
inline void register_dialogue_components() {
    register_authorable(with_names<Talker>(make_authorable_custom<Talker>("Talker", &serialize_talker, &deserialize_talker)));
}

}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::Talker)
    GWS_REFLECT_FIELD(dialogue)
GWS_REFLECT_END()
