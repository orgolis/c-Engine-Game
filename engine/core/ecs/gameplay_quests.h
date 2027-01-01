#pragma once

// ============================================================================
// Quests: what to do, in steps, and what there is for it.
// ============================================================================
//
//   quest wolves
//     name Wolves at the door
//     about The farmer has not slept for a week.
//     goal Kill the wolves
//       on died
//       of enemy
//       count 5
//     goal Tell the farmer
//       step 2
//       on npc.farmer
//     reward potion 2
//     xp 100
//     money 50
//   end
//
// A goal counts gameplay events: something died, was picked up, crafted, bought, or
// whatever a script or an Interactable sends. The goals of one step are open together;
// the next step begins when all of them are done. The Quest Log on an entity remembers
// where it is and is saved with the game. Files: assets/gameplay/quests/*.quest.

#include "world.h"
#include "definition_text.h"
#include "gameplay_events.h"
#include "gameplay_tags.h"
#include "gameplay_items.h"
#include "gameplay_inventory.h"
#include "gameplay_life.h"          // DamageLog: who did it
#include "gameplay_progression.h"   // grant_xp
#include "gameplay_economy.h"       // wallet_add
#include "gameplay_factions.h"      // reputation
#include "gameplay_crafting.h"      // ItemStack
#include "authorable_components.h"
#include "component_serialize.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace schizo::ecs {

struct QuestGoal {
    std::string text;                // "Kill the wolves"
    std::string event;               // the gameplay event that counts
    std::string of;                  // only with this param, or of an entity with this tag ("": any)
    int         count = 1;
    int         step = 1;
    bool        anyone = false;      // whoever does it; else only the one who has the quest
    bool operator==(const QuestGoal&) const = default;
};
struct QuestDef {
    std::string id, name, about;
    std::string needs;               // another quest that has to be done before
    bool        again = false;       // can be taken again once it is done
    std::vector<QuestGoal> goals;
    std::vector<ItemStack> items;    // what there is for it
    float xp = 0.0f, money = 0.0f;
    std::string gives_tag, next;     // a tag, and a quest that begins at once
    std::vector<FactionShare> reputation;
    bool operator==(const QuestDef&) const = default;

    /// The steps there are, in order: 1, 2, 5 when nothing has step 3.
    std::vector<int> steps() const {
        std::vector<int> out;
        for (const QuestGoal& g : goals) out.push_back(g.step);
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }
    /// The goals of the nth step (from 0).
    std::vector<const QuestGoal*> goals_of(int nth) const {
        const std::vector<int> all = steps();
        std::vector<const QuestGoal*> out;
        if (nth < 0 || nth >= static_cast<int>(all.size())) return out;
        for (const QuestGoal& g : goals) if (g.step == all[static_cast<std::size_t>(nth)]) out.push_back(&g);
        return out;
    }
};

inline const def::Fields& quest_goal_fields() {
    using D = QuestGoal;
    using def::field;
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        field<&D::text>("", "goal").text().hint("Shown to the player."),
        field<&D::event>("on", "counts when").one_of({{"died", "something dies"}, {"pickup", "something is picked up"}, {"craft.done", "something is made"},
                                                      {"vendor.buy", "something is bought"}, {"vendor.sell", "something is sold"}, {"harvest.done", "something is gathered"},
                                                      {"item.used", "an item is used"}, {"level.up", "a level is reached"}})
            .hint("A gameplay event. An Interactable sends the one it names, a script any."),
        field<&D::of>("of", "of what").hint("The event's param (an item's id, a team), or a tag of the one it happens to. Empty: any."),
        field<&D::count>("count", "how often").range(1, 100000).at_least(1),
        field<&D::step>("step", "step").range(1, 100).at_least(1).hint("Goals of the same step are open together. The next step begins when they are done."),
        field<&D::anyone>("anyone", "whoever does it").hint("Off: only what the one with the quest does."),
    });
    return f;
}
inline const def::Fields& quest_fields() {
    using D = QuestDef;
    using def::field;
    static const def::Fields f = def::describe<D>("quest", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::about>("about", "about").text(),
            field<&D::needs>("needs", "only after").names("quest").hint("This quest has to be done before."),
            field<&D::again>("again", "can be taken again"),
        }),
        def::under("Goals", {
            def::list<&D::goals>("goal", "goal", &quest_goal_fields).opens([](const void*) { return true; }),
        }),
        def::under("What there is for it", {
            def::list<&D::items>("reward", "item", &item_stack_fields).only_if([](const void* p) { return !static_cast<const ItemStack*>(p)->item_id.empty(); }),
            field<&D::xp>("xp", "experience").range(0, 1000000).drag(1).at_least(0),
            field<&D::money>("money", "money").range(0, 1000000).drag(1).at_least(0),
            def::list<&D::reputation>("reputation", "reputation", &faction_share_fields),
            field<&D::gives_tag>("tag", "tag").hint("A gameplay tag, for example to open a door."),
            field<&D::next>("next", "then begins").names("quest"),
        }),
    });
    return f;
}
inline std::vector<QuestDef> parse_quests_text(const std::string& text) { return def::read_blocks<QuestDef>(quest_fields(), text); }

inline std::vector<QuestDef>& quest_registry() { static std::vector<QuestDef> r; return r; }
inline const QuestDef* find_quest(const std::string& id) {
    for (const auto& e : quest_registry()) if (e.id == id) return &e;
    return nullptr;
}

struct QuestProgress {
    std::string quest_id;
    int stage = 0;                   // which step, from 0
    std::vector<int> counts;         // for each goal of it
    bool complete = false;
};
struct QuestLog {
    std::vector<QuestProgress> active;
    std::vector<std::string>   completed;
    std::vector<ItemStack>     owed;     // given for a quest while the bag was full: it comes when there is room
};
/// On somebody: using them (an Interactable) begins the quest, if it can begin.
struct QuestGiver { std::string quest; };

inline bool quest_done(const QuestLog& log, const std::string& id) {
    return std::find(log.completed.begin(), log.completed.end(), id) != log.completed.end();
}
inline const QuestProgress* find_progress(const QuestLog& log, const std::string& id) {
    for (const auto& q : log.active) if (q.quest_id == id) return &q;
    return nullptr;
}
inline bool has_quest(const QuestLog& log, const std::string& id) { return find_progress(log, id) || quest_done(log, id); }

inline void tell_quest(GameplayEventBus* bus, const char* what, Entity e, const std::string& id, int value = 0) {
    if (!bus) return;
    GameplayEvent ev;
    ev.name  = what;
    ev.target = e;
    ev.param = id;
    ev.value = static_cast<float>(value);
    bus->publish(ev);
}

/// Whether it can be taken now: it is there, not taken yet, and what it needs is done.
inline bool can_start_quest(World& w, Entity e, const std::string& id) {
    const QuestDef* d = find_quest(id);
    if (!d || d->goals.empty()) return false;
    const QuestLog* log = w.try_get<QuestLog>(e);
    if (!log) return d->needs.empty();
    return !find_progress(*log, id) && (d->again || !quest_done(*log, id)) && (d->needs.empty() || quest_done(*log, d->needs));
}
inline bool start_quest(World& w, Entity e, const std::string& id, GameplayEventBus* bus = nullptr) {
    if (!can_start_quest(w, e, id)) return false;
    if (!w.has<QuestLog>(e)) w.add<QuestLog>(e, QuestLog{});
    QuestProgress p;
    p.quest_id = id;
    p.counts.assign(find_quest(id)->goals_of(0).size(), 0);
    w.get<QuestLog>(e).active.push_back(std::move(p));
    tell_quest(bus, "quest.start", e, id);
    return true;
}
/// Given up: it can be taken again, from the beginning.
inline bool drop_quest(World& w, Entity e, const std::string& id, GameplayEventBus* bus = nullptr) {
    QuestLog* log = w.try_get<QuestLog>(e);
    if (!log || !std::erase_if(log->active, [&](const QuestProgress& q) { return q.quest_id == id; })) return false;
    tell_quest(bus, "quest.dropped", e, id);
    return true;
}

inline void grant_quest_reward(World& w, Entity e, const QuestDef& d) {
    for (const ItemStack& it : d.items)
        if (!exchange_items(w, e, {}, {it})) w.get<QuestLog>(e).owed.push_back(it);
    if (d.xp > 0.0f)    grant_xp(w, e, d.xp);
    if (d.money > 0.0f) wallet_add(w, e, d.money);
    for (const FactionShare& r : d.reputation) if (!r.faction.empty()) adjust_reputation(w, e, r.faction, r.points);
    if (!d.gives_tag.empty()) {
        if (!w.has<GameplayTags>(e)) w.add<GameplayTags>(e, GameplayTags{});
        w.get<GameplayTags>(e).add(d.gives_tag);
    }
}

/// How often an event counts: three arrows picked up at once are three.
inline int times(const GameplayEvent& ev) {
    return ev.name == "pickup" || ev.name == "harvest.done" ? std::max(1, static_cast<int>(ev.value)) : 1;
}
/// Does this event count for a goal of the one who has the quest?
inline bool counts_for(World& w, const QuestGoal& g, const GameplayEvent& ev, Entity owner) {
    if (g.event.empty() || g.event != ev.name) return false;
    if (!g.of.empty() && g.of != ev.param) {
        const GameplayTags* tags = w.valid(ev.target) ? w.try_get<GameplayTags>(ev.target) : nullptr;
        if (!tags || !tags->has(g.of)) return false;
    }
    // What one of a party does counts for all of it; what one gathers or makes is their own.
    const auto ours = [&](Entity who) {
        if (who == owner) return true;
        if (ev.name == "pickup" || ev.name == "harvest.done") return false;
        const std::string_view p = party_tag(w, owner);
        return !p.empty() && p == party_tag(w, who);
    };
    if (g.anyone || ours(ev.instigator)) return true;
    if (ev.instigator != null_entity) return false;
    if (ev.name == "died") {                                 // the event does not say who did it, the dead one does
        const DamageLog* hurt = w.valid(ev.target) ? w.try_get<DamageLog>(ev.target) : nullptr;
        return hurt && ours(hurt->last_by);
    }
    return ev.target == owner;                               // "craft.done", "item.used": it happened to them
}

/// One gameplay event, for every Quest Log.
inline void advance_quests(World& w, const GameplayEvent& ev, GameplayEventBus* bus = nullptr) {
    if (ev.name.rfind("quest.", 0) == 0) return;
    std::vector<std::pair<Entity, std::string>> done;        // rewarded after the walk: a reward can add components
    std::vector<Entity> owed;
    w.each<QuestLog>([&](Entity e, QuestLog& log) {
        if (!log.owed.empty()) owed.push_back(e);
        for (QuestProgress& p : log.active) {
            const QuestDef* d = find_quest(p.quest_id);
            if (!d) continue;
            const auto goals = d->goals_of(p.stage);
            p.counts.resize(goals.size(), 0);                // the file may have changed since the game was saved
            bool more = false, all = !goals.empty();
            for (std::size_t i = 0; i < goals.size(); ++i) {
                if (p.counts[i] < goals[i]->count && counts_for(w, *goals[i], ev, e)) { p.counts[i] = std::min(goals[i]->count, p.counts[i] + times(ev)); more = true; }
                all &= p.counts[i] >= goals[i]->count;
            }
            if (more && !all) tell_quest(bus, "quest.progress", e, p.quest_id);
            if (!more || !all) continue;
            const auto next = d->goals_of(p.stage + 1);
            if (next.empty()) { p.complete = true; done.emplace_back(e, p.quest_id); continue; }
            ++p.stage;
            p.counts.assign(next.size(), 0);
            tell_quest(bus, "quest.stage", e, p.quest_id, p.stage);
        }
    });
    for (const Entity e : owed) {
        std::vector<ItemStack> all = std::exchange(w.get<QuestLog>(e).owed, {});
        std::erase_if(all, [&](const ItemStack& it) { return exchange_items(w, e, {}, {it}); });
        w.get<QuestLog>(e).owed = std::move(all);
    }
    for (const auto& [e, id] : done) {
        QuestLog& log = w.get<QuestLog>(e);
        std::erase_if(log.active, [&, id = id](const QuestProgress& q) { return q.quest_id == id; });
        if (!quest_done(log, id)) log.completed.push_back(id);
        const QuestDef d = *find_quest(id);
        grant_quest_reward(w, e, d);
        tell_quest(bus, "quest.complete", e, id);
        if (!d.next.empty()) start_quest(w, e, d.next, bus);
    }
}

// ---------------- custom serialization (persist the journal for G9) ----------------
inline void serialize_quest_log(const void* obj, std::vector<uint8_t>& out) {
    const auto& log = *static_cast<const QuestLog*>(obj);
    uint32_t na = static_cast<uint32_t>(log.active.size()); detail::put_bytes(out, &na, 4);
    for (const auto& p : log.active) {
        detail::put_str(out, p.quest_id);
        detail::put_i32(out, p.stage);
        uint32_t nc = static_cast<uint32_t>(p.counts.size()); detail::put_bytes(out, &nc, 4);
        for (int c : p.counts) detail::put_i32(out, c);
        const uint8_t cm = p.complete ? 1 : 0; detail::put_bytes(out, &cm, 1);
    }
    detail::put_str_vec(out, log.completed);
    const uint32_t no = static_cast<uint32_t>(log.owed.size()); detail::put_bytes(out, &no, 4);
    for (const ItemStack& o : log.owed) { detail::put_str(out, o.item_id); detail::put_i32(out, o.quantity); }
}
inline void deserialize_quest_log(void* obj, const uint8_t* data, size_t n) {
    auto& log = *static_cast<QuestLog*>(obj); log = {};
    const uint8_t* p = data; const uint8_t* e = data + n;
    uint32_t na = 0; if (!detail::get_bytes(p, e, &na, 4)) return;
    for (uint32_t i = 0; i < na; ++i) {
        QuestProgress qp;
        if (!detail::get_str(p, e, qp.quest_id)) return;
        if (!detail::get_i32(p, e, qp.stage))    return;
        uint32_t nc = 0; if (!detail::get_bytes(p, e, &nc, 4)) return;
        for (uint32_t j = 0; j < nc; ++j) { int32_t c = 0; if (!detail::get_i32(p, e, c)) return; qp.counts.push_back(c); }
        uint8_t cm = 0; if (!detail::get_bytes(p, e, &cm, 1)) return; qp.complete = cm != 0;
        log.active.push_back(std::move(qp));
    }
    if (!detail::get_str_vec(p, e, log.completed)) return;
    uint32_t no = 0; if (!detail::get_bytes(p, e, &no, 4)) return;      // (before 0.9.63 there is none)
    for (uint32_t i = 0; i < no; ++i) {
        ItemStack o; int32_t q = 1;
        if (!detail::get_str(p, e, o.item_id) || !detail::get_i32(p, e, q)) return;
        o.quantity = q;
        log.owed.push_back(std::move(o));
    }
}
inline void serialize_quest_giver(const void* obj, std::vector<uint8_t>& out) { detail::put_str(out, static_cast<const QuestGiver*>(obj)->quest); }
inline void deserialize_quest_giver(void* obj, const uint8_t* data, size_t n) {
    const uint8_t* p = data;
    detail::get_str(p, data + n, static_cast<QuestGiver*>(obj)->quest);
}
inline void register_quest_component() {
    register_authorable(set_by_the_game(make_authorable_custom<QuestLog>("Quest Log", &serialize_quest_log, &deserialize_quest_log)));
    register_authorable(with_names<QuestGiver>(make_authorable_custom<QuestGiver>("Quest Giver", &serialize_quest_giver, &deserialize_quest_giver)));
}

}  // namespace schizo::ecs

GWS_REFLECT_BEGIN(schizo::ecs::QuestGiver)
    GWS_REFLECT_FIELD(quest)
GWS_REFLECT_END()
