#pragma once
// ============================================================================
// gameplay_status.h -- statuses: conditions put on a character that last a
// while, may stack, change its attributes and tags, hurt or heal it over time,
// shield it, and set things off at moments of their own.
// ============================================================================
//
// What a game makes of them is its own: a burn that stacks and bursts, a chill
// that freezes, a poison, a blessing, a mark that makes its bearer take more,
// a shield, a hidden player, a stun. A status is DATA (`status <id>` blocks in
// .items files):
//
//   status burning
//     name Burning
//     labels fire debuff        # free words the game's rules can look for (perks)
//     stacks 10                 # how many it holds at most (1: it does not stack)
//     duration 4                # seconds; every new application refreshes it (0: until cleared)
//     decay 1                   # a stack falls off every second (0: all go at the end)
//     tick 0.5 3 fire           # every 0.5 s, 3 fire damage per stack ("heal": heals)
//     mod MoveSpeed -5          # an attribute bonus while on, per stack
//     taken 15                  # it takes 15% more damage, per stack (DamageTaken)
//     dealt -20                 # it deals 20% less, per stack (Damage)
//     shield 60                 # a shield that takes damage first (Shield)
//     tag status.stunned        # tags while on
//     at 10 burst flare         # at 10 stacks: the action, then the status ends
//     hurt 40 burst shatter     # hit for 40 or more at once: the action (at most every 0.5 s)
//     death spread burning 3 6  # its bearer dies with it on
//     expire apply chilled 1    # it runs out
//     vfx burning               # its look on the bearer (vfx/effects.h, streamed)
//     about Burns; at 10 stacks it flares up.
//   end
//
// Actions -- the same words a perk's rules use (gameplay_perks.h runs them):
//   burst <ability>               the ability goes off around the bearer
//   apply <status> [stacks]       to the bearer
//   self <status> [stacks]        to the one who put the status on
//   spread <status> <stacks> <m>  to those on the bearer's side around it
//   chain <damage> <type> <n> <m> damage leaping to n others within m metres
//   damage <amount> [type]        to the bearer
//   heal <amount>                 the one who put it on
//   add <attribute> <amount> [per]  to that one's attribute (per: times the moment's amount)
//   recharge <label|all> <percent>  that one's abilities with the label cool down so much sooner
//   clear [status]                ends a status on the bearer (itself when none is named)
//
// Immune: a bearer with the tag immune.<status> or immune.<one of its labels>.
//
// This header keeps the statuses (apply, stack, decay, tick, expire, their
// bonuses, tags and shields) and QUEUES the actions their moments call for
// (PendingActions in the world's context); gameplay_perks.h runs them, so a
// chain of reactions travels a frame at a time and never recurses.
//
// Pure ECS: checked by tools/gameplay_check.

#include "world.h"
#include "definition_text.h"
#include "gameplay_attributes.h"
#include "gameplay_combat.h"
#include "gameplay_damage.h"
#include "gameplay_events.h"
#include "gameplay_tags.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace schizo::ecs {

// ---- actions ------------------------------------------------------------------------
struct TriggerAction {
    enum class Kind : uint8_t { Burst, Apply, Self, Spread, Chain, Damage, Heal, Add, Recharge, Clear };
    Kind        kind = Kind::Apply;
    std::string id;     // burst: ability; apply/self/spread/clear: status; add: attribute; recharge: label
    std::string type;   // chain/damage: damage type
    float a = 0.0f;     // apply/self/spread: stacks; chain/damage: damage; heal/add: amount; recharge: percent
    float b = 0.0f;     // chain: how many
    float c = 0.0f;     // spread/chain: radius (m)
    bool  per = false;  // add: times the moment's amount
    bool operator==(const TriggerAction&) const = default;
};

/// An action's words: `burst flare`, `apply chilled 2` ... What stands behind the first
/// one depends on it.
inline const def::Fields& trigger_action_fields() {
    using D = TriggerAction;
    using K = TriggerAction::Kind;
    using def::field;
    static const auto is = [](const void* p, std::initializer_list<K> kinds) {
        for (const K k : kinds) if (static_cast<const D*>(p)->kind == k) return true;
        return false;
    };
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        field<&D::kind>("", "do").required().one_of({
            {"burst", "set an ability off around it"}, {"apply", "put a status on it"}, {"self", "put a status on the one responsible"},
            {"spread", "spread a status to those near it"}, {"chain", "damage that leaps on"}, {"damage", "hurt it"},
            {"heal", "heal the one responsible"}, {"add", "raise an attribute of the one responsible"},
            {"recharge", "cool abilities down sooner"}, {"clear", "end a status"}}),
        field<&D::id>("", "ability").names("ability").required().if_line([](const void* p, int) { return is(p, {K::Burst}); }),
        field<&D::id>("", "status").names("status").required().if_line([](const void* p, int) { return is(p, {K::Apply, K::Self, K::Spread}); }),
        field<&D::id>("", "status").names("status", "(this one)").if_line([](const void* p, int) { return is(p, {K::Clear}); }),
        field<&D::id>("", "attribute").names("attribute").required().if_line([](const void* p, int) { return is(p, {K::Add}); }),
        field<&D::id>("", "label").names("label or all").required().if_line([](const void* p, int) { return is(p, {K::Recharge}); }),
        field<&D::a>("", "stacks").range(1, 100).drag(0.1f).left_out(1).if_line([](const void* p, int) { return is(p, {K::Apply, K::Self}); }),
        field<&D::a>("", "stacks").range(1, 100).drag(0.1f).written().if_line([](const void* p, int) { return is(p, {K::Spread}); }),
        field<&D::a>("", "damage").range(0, 100000).drag(0.2f).written().if_line([](const void* p, int) { return is(p, {K::Chain, K::Damage}); }),
        field<&D::a>("", "amount").drag(0.2f).written().if_line([](const void* p, int) { return is(p, {K::Heal, K::Add}); }),
        field<&D::a>("", "percent").unit("%").range(0, 100).drag(0.5f).written().if_line([](const void* p, int) { return is(p, {K::Recharge}); }),
        field<&D::type>("", "damage type").names("damage type").if_line([](const void* p, int) { return is(p, {K::Chain, K::Damage}); }),
        field<&D::b>("", "others").range(0, 100).drag(0.1f).written().if_line([](const void* p, int) { return is(p, {K::Chain}); }),
        field<&D::c>("", "within").unit("m").range(0, 1000).drag(0.05f).written().if_line([](const void* p, int) { return is(p, {K::Spread, K::Chain}); }),
        field<&D::per>("", "times the moment's amount").by_word("per").hint("The damage of a hit.").if_line([](const void* p, int) { return is(p, {K::Add}); }),
    });
    return f;
}

// ---- definitions ---------------------------------------------------------------------
struct StatusMod {
    std::string attribute;
    float amount = 0.0f;
    bool operator==(const StatusMod&) const = default;
};

struct StatusTrigger {
    enum class When : uint8_t { Stacks, Hurt, Death, Expire };
    When          when = When::Stacks;
    float         value = 0.0f;   // stacks: how many; hurt: the least damage of one hit
    TriggerAction action;
    bool operator==(const StatusTrigger&) const = default;
};

struct StatusDef {
    bool report_break = false;
    std::string id, name, about, vfx;
    std::vector<std::string> labels;
    int   max_stacks = 1;
    float duration = 5.0f;          // 0: until cleared
    float decay = 0.0f;             // > 0: a stack falls off every so many seconds
    float tick_period = 0.0f, tick_amount = 0.0f;
    std::string tick_type;          // a damage type, or "heal"
    std::vector<StatusMod> mods;    // per stack
    float shield = 0.0f;
    std::vector<std::string> tags;
    std::vector<StatusTrigger> triggers;
    bool has_label(const std::string& l) const { return std::find(labels.begin(), labels.end(), l) != labels.end(); }
    bool operator==(const StatusDef&) const = default;
};

inline std::vector<StatusDef>& status_def_registry() { static std::vector<StatusDef> r; return r; }
inline void register_status_def(const StatusDef& d) {
    for (auto& e : status_def_registry()) if (e.id == d.id) { e = d; return; }
    status_def_registry().push_back(d);
}
inline const StatusDef* find_status_def(const std::string& id) {
    for (const auto& e : status_def_registry()) if (e.id == id) return &e;
    return nullptr;
}

// ---- data: `status <id>` blocks --------------------------------------------------------
/// The words of an attribute that raises something: `mod Armor 3`.
template <class T> const def::Fields& attribute_amount_fields() {
    static const def::Fields f = def::describe<T>("", std::vector<def::Field>{
        def::field<&T::attribute>("", "attribute").names("attribute").required(),
        def::field<&T::amount>("", "amount").drag(0.1f).written(),
    });
    return f;
}
inline const def::Fields& status_mod_fields() {
    using M = StatusMod;
    static const def::Fields f = def::describe<M>("", std::vector<def::Field>{
        def::field<&M::attribute>("", "attribute").names("attribute").required().if_line([](const void*, int word) { return word == 0; }),
        def::field<&M::amount>("", "amount").drag(0.1f).written(),
    });
    return f;
}
/// `mod MoveSpeed -5`; `taken 15` and `dealt -20` are short for two of them.
inline int status_mod_word(const void* p) {
    const std::string& a = static_cast<const StatusMod*>(p)->attribute;
    return a == "DamageTaken" ? 1 : a == "Damage" ? 2 : 0;
}
inline void status_mod_begin(void* p, int word) {
    if (word > 0) static_cast<StatusMod*>(p)->attribute = word == 1 ? "DamageTaken" : "Damage";
}
inline const def::Fields& status_trigger_fields() {
    using D = StatusTrigger;
    using W = StatusTrigger::When;
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        def::field<&D::value>("", "stacks").range(1, 1000).drag(0.1f).written().if_line([](const void*, int word) { return word == static_cast<int>(W::Stacks); }),
        def::field<&D::value>("", "damage at least").range(0, 100000).drag(0.5f).written().if_line([](const void*, int word) { return word == static_cast<int>(W::Hurt); }),
        def::part<&D::action>("", "", &trigger_action_fields),
    });
    return f;
}

inline const def::Fields& status_fields() {
    using D = StatusDef;
    using def::field;
    static const def::Fields f = def::describe<D>("status", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::about>("about", "about").text().hint("What it does, in a sentence."),
        }),
        def::under("Labels", {
            field<&D::labels>("labels", "label").called_too("label").in_one_line().names("label").hint("Free words the game's rules look for (perks)."),
        }),
        def::under("How long", {
            field<&D::max_stacks>("stacks", "stacks at most").range(1, 1000).at_least(1).hint("1: it does not stack."),
            field<&D::duration>("duration", "duration").unit("s").range(0, 3600).drag(0.05f).zero("until cleared")
                .hint("Every time it is put on again begins it anew."),
            field<&D::decay>("decay", "a stack falls off every").unit("s").range(0, 3600).drag(0.05f).zero("all go at the end"),
        }),
        def::under("What it does, per stack", {
            field<&D::tick_period>("tick", "ticks every").unit("s").range(0, 3600).drag(0.05f).zero("never"),
            field<&D::tick_amount>("tick", "tick amount").must_be().range(0, 100000).drag(0.1f).show_if([](const void* p) { return static_cast<const D*>(p)->tick_period > 0.0f; }),
            field<&D::tick_type>("tick", "tick type").left_out(0).names("damage type or heal").hint("A type of damage, or heal.")
                .show_if([](const void* p) { return static_cast<const D*>(p)->tick_period > 0.0f; }),
            def::list<&D::mods>("mod", "bonus", &status_mod_fields).words({"mod", "taken", "dealt"}, &status_mod_word, &status_mod_begin)
                .hint("DamageTaken: % more damage taken. Damage: % more dealt. MoveSpeed ..."),
            field<&D::shield>("shield", "shield").range(0, 100000).drag(0.5f).zero("none").hint("Takes damage before health."),
        }),
        def::under("Tags while on", {field<&D::tags>("tag", "tag").names("tag").hint("status.stunned, status.disarmed, status.hidden, or the game's own.")}),
        def::under("Moments of its own", {
            def::list<&D::triggers>("at", "moment", &status_trigger_fields).words({"at", "hurt", "death", "expire"},
                [](const void* p) { return static_cast<int>(static_cast<const StatusTrigger*>(p)->when); },
                [](void* p, int word) { static_cast<StatusTrigger*>(p)->when = static_cast<StatusTrigger::When>(word); })
                .word_labels({"at so many stacks (it ends then)", "hit hard at once", "its bearer dies", "it runs out"}),
            field<&D::report_break>("report_break", "reports a broken shield").hint("Sends the event status.shield_broken."),
        }),
        def::under(nullptr, {
            field<&D::vfx>("vfx", "vfx").names("effect on").hint("Its look on the bearer: the effect of this name, or <vfx>_on."),
        }),
    });
    return f;
}
inline std::vector<StatusDef> parse_statuses_text(const std::string& text) { return def::read_blocks<StatusDef>(status_fields(), text); }

// ---- on an entity ------------------------------------------------------------------------
struct StatusInstance {
    std::string id;
    size_t ignore_prior_hits = 0;
    int    stacks = 0;
    float  remaining = 0.0f;       // seconds left (duration > 0)
    float  decay_timer = 0.0f, tick_timer = 0.0f, hurt_cooldown = 0.0f;
    Entity by = null_entity;       // who put it on (last)
    float  shield_left = 0.0f;
    std::vector<std::pair<std::string, float>> applied;   // the bonuses as applied (exact undo)
};
/// The statuses on an entity (runtime; not saved).
struct Statuses { std::vector<StatusInstance> list; };
struct ShieldBreaks { std::vector<GameplayEvent> events; };
inline void spend_tracked_shields(World& w, Entity e, float amount) {
    auto* statuses = w.try_get<Statuses>(e);
    if (!statuses) return;
    for (auto& s : statuses->list) {
        if (amount <= 0) break;
        if (s.shield_left <= 0) continue;
        const auto* d = find_status_def(s.id);
        if (!d || !d->report_break) continue;
        const float used = std::min(amount, s.shield_left);
        amount -= used;
        s.shield_left -= used;
        if (s.shield_left == 0) {
            GameplayEvent ev;
            ev.name = "status.shield_broken";
            ev.instigator = s.by;
            ev.target = e;
            ev.param = s.id;
            w.registry().ctx().emplace<ShieldBreaks>().events.push_back(std::move(ev));
        }
    }
}

/// An action a status (or a perk) calls for, waiting for gameplay_perks.h to run it.
struct PendingAction {
    TriggerAction action;
    Entity      subject = null_entity;   // the bearer (status), the one hit (perk)
    Entity      by = null_entity;        // the one responsible (who put the status on; the perk's owner)
    glm::vec3   at{0.0f};
    std::string from;                    // "status:<id>" or "perk:<id>"
    float       amount = 0.0f;           // the moment's amount (damage dealt ...), for `add ... per`
};
struct PendingActions { std::vector<PendingAction> list; };

inline PendingActions& pending_actions(World& w) { return w.registry().ctx().emplace<PendingActions>(); }

/// Where an entity is, for what goes off around it: its hurtbox's middle (else a little above its feet).
inline glm::vec3 status_point(World& w, Entity e) {
    const Transform* t = w.valid(e) ? w.try_get<Transform>(e) : nullptr;
    if (!t) return glm::vec3(0.0f);
    if (const auto* ca = w.try_get<CombatActor>(e)) return combat_hurtbox(*ca, t->position).center;
    return t->position + glm::vec3(0.0f, 0.9f, 0.0f);
}

namespace status_detail {
inline float clampf(float v, float lo, float hi) { return std::max(lo, std::min(hi, v)); }
/// The status's bonuses for its stacks now (undoing what it had before).
inline void set_bonuses(World& w, Entity e, StatusInstance& s, const StatusDef& d) {
    AttributeSet* a = w.try_get<AttributeSet>(e);
    if (a)
        for (const auto& [name, amt] : s.applied)
            if (Attribute* at = a->find(name)) at->current = clampf(at->current - amt, at->min, at->max);
    s.applied.clear();
    if (!a) return;
    for (const auto& m : d.mods) {
        Attribute* at = ensure_bonus_stat(*a, m.attribute);
        if (!at) continue;
        const float before = at->current;
        at->current = clampf(before + m.amount * static_cast<float>(s.stacks), at->min, at->max);
        s.applied.push_back({m.attribute, at->current - before});
    }
}
inline void queue(World& w, const TriggerAction& act, Entity subject, Entity by, const std::string& status) {
    pending_actions(w).list.push_back({act, subject, by, status_point(w, subject), "status:" + status, 0.0f});
}
inline void publish(GameplayEventBus* bus, const char* name, Entity by, Entity target, float value, const std::string& id) {
    if (!bus) return;
    GameplayEvent ev;
    ev.name = name;
    ev.instigator = by;
    ev.target = target;
    ev.value = value;
    ev.param = id;
    bus->publish(ev);
}
/// Undo everything the status does on its bearer (bonuses, tags, its shield).
inline void undo(World& w, Entity e, StatusInstance& s, const StatusDef* d) {
    s.stacks = 0;
    if (d) set_bonuses(w, e, s, *d);
    else s.applied.clear();
    if (d && !d->tags.empty())
        if (GameplayTags* g = w.try_get<GameplayTags>(e)) {
            for (const auto& t : d->tags) {
                // Another status may hold the same tag: keep it then.
                bool held = false;
                if (const Statuses* st = w.try_get<Statuses>(e))
                    for (const auto& o : st->list) {
                        if (&o == &s || o.stacks <= 0) continue;
                        if (const StatusDef* od = find_status_def(o.id))
                            held = held || std::find(od->tags.begin(), od->tags.end(), t) != od->tags.end();
                    }
                if (!held) g->remove_exact(t);
            }
        }
    if (s.shield_left > 0.0f)
        if (AttributeSet* a = w.try_get<AttributeSet>(e))
            if (Attribute* sh = a->find("Shield")) sh->current = std::max(0.0f, sh->current - std::min(sh->current, s.shield_left));
    s.shield_left = 0.0f;
}
inline bool bearer_dead(World& w, Entity e) {
    if (const GameplayTags* g = w.try_get<GameplayTags>(e); g && g->has("state.dead")) return true;
    if (const AttributeSet* a = w.try_get<AttributeSet>(e))
        if (const Attribute* h = a->find("Health")) return h->current <= 0.0f;
    return false;
}
}  // namespace status_detail

/// How many stacks of a status an entity has (0: none).
inline int status_stacks(World& w, Entity e, const std::string& id) {
    if (const Statuses* s = w.valid(e) ? w.try_get<Statuses>(e) : nullptr)
        for (const auto& i : s->list)
            if (i.id == id) return i.stacks;
    return 0;
}
inline bool has_status(World& w, Entity e, const std::string& id) { return status_stacks(w, e, id) > 0; }

/// Put `stacks` of a status on `e` (more of it, if it has it already: up to its
/// most, its time refreshed). Reaching a stack count with an `at` moment queues
/// its action, and the status ends. Returns the stacks it has now (0: refused --
/// no such status, a dead bearer, or immune).
inline int apply_status(World& w, Entity e, const std::string& id, int stacks, Entity by = null_entity,
                        GameplayEventBus* bus = nullptr) {
    const StatusDef* d = find_status_def(id);
    if (!d || stacks <= 0 || !w.valid(e) || status_detail::bearer_dead(w, e)) return 0;
    if (const GameplayTags* g = w.try_get<GameplayTags>(e)) {
        if (g->has("immune." + id)) return 0;
        for (const auto& l : d->labels) if (g->has("immune." + l)) return 0;
    }
    if (!w.has<Statuses>(e)) w.add<Statuses>(e, Statuses{});
    Statuses& st = w.get<Statuses>(e);
    StatusInstance* s = nullptr;
    for (auto& i : st.list) if (i.id == id) { s = &i; break; }
    if (!s) {
        st.list.push_back(StatusInstance{});
        s = &st.list.back();
        s->id = id;
    }
    const bool fresh = s->stacks <= 0;
    if(fresh) if(auto* log=w.try_get<DamageLog>(e))s->ignore_prior_hits=log->hits.size();
    s->stacks = std::min(d->max_stacks, s->stacks + stacks);
    s->remaining = d->duration;
    s->decay_timer = 0.0f;
    if (w.valid(by)) s->by = by;
    status_detail::set_bonuses(w, e, *s, *d);
    if (fresh && !d->tags.empty()) {
        if (!w.has<GameplayTags>(e)) w.add<GameplayTags>(e, GameplayTags{});
        for (const auto& t : d->tags) w.get<GameplayTags>(e).add(t);
    }
    if (d->shield > 0.0f)
        if (AttributeSet* a = w.try_get<AttributeSet>(e)) {
            Attribute* sh = a->find("Shield");
            if (!sh) sh = &a->define("Shield", 0.0f, 0.0f, 100000.0f);
            // Topped up to its full shield (what was used of it is not given twice).
            const float left = std::min(s->shield_left, sh->current);
            sh->current += d->shield - left;
            s->shield_left = d->shield;
            if (d->report_break) w.registry().ctx().emplace<ShieldObserver>().spent = &spend_tracked_shields;
        }
    if (fresh) status_detail::publish(bus,"status.started",s->by,e,float(s->stacks),id);
    status_detail::publish(bus, "status.applied", s->by, e, static_cast<float>(s->stacks), id);
    // Enough stacks: it goes off.
    bool fired = false;
    for (const auto& t : d->triggers)
        if (t.when == StatusTrigger::When::Stacks && s->stacks >= static_cast<int>(t.value)) {
            status_detail::queue(w, t.action, e, s->by, id);
            fired = true;
        }
    if (fired) {
        const int now = s->stacks;
        status_detail::publish(bus, "status.triggered", s->by, e, static_cast<float>(now), id);
        status_detail::undo(w, e, *s, d);
        auto& list = w.get<Statuses>(e).list;
        list.erase(std::remove_if(list.begin(), list.end(), [](const StatusInstance& i) { return i.stacks <= 0; }), list.end());
        return now;
    }
    return s->stacks;
}

/// End a status on `e` (its bonuses, tags and shield undone). True when it had it.
inline bool clear_status(World& w, Entity e, const std::string& id) {
    Statuses* st = w.valid(e) ? w.try_get<Statuses>(e) : nullptr;
    if (!st) return false;
    bool had = false;
    for (auto& i : st->list)
        if (i.id == id && i.stacks > 0) { status_detail::undo(w, e, i, find_status_def(id)); had = true; }
    st->list.erase(std::remove_if(st->list.begin(), st->list.end(), [](const StatusInstance& i) { return i.stacks <= 0; }),
                   st->list.end());
    return had;
}
/// End every status on `e`.
inline void clear_all_statuses(World& w, Entity e) {
    Statuses* st = w.valid(e) ? w.try_get<Statuses>(e) : nullptr;
    if (!st) return;
    for (auto& i : st->list) status_detail::undo(w, e, i, find_status_def(i.id));
    st->list.clear();
}

/// One frame of every status: damage or healing over time, stacks falling off,
/// time running out, what hits do to them (`hurt`), and their bearers' deaths
/// (`death`; a dead bearer keeps none). Their actions are queued (above).
/// Then the frame's damage records are cleared.
inline void tick_statuses(World& w, float dt, GameplayEventBus* bus = nullptr) {
    if (auto* q = w.registry().ctx().find<ShieldBreaks>(); q && !q->events.empty()) {
        if (bus) for (const auto& ev : q->events) bus->publish(ev);
        q->events.clear();
    }
    using namespace status_detail;
    std::vector<Entity> bearers;
    w.each<Statuses>([&](Entity e, Statuses& s) { if (!s.list.empty()) bearers.push_back(e); });
    for (Entity e : bearers) {
        if (!w.valid(e) || !w.has<Statuses>(e)) continue;
        // Dead: its `death` moments, and nothing stays on it.
        if (bearer_dead(w, e)) {
            {
                if (!w.has<DamageLog>(e)) w.add<DamageLog>(e, DamageLog{});
                auto& with = w.get<DamageLog>(e).died_with;
                with.clear();
                for (const auto& s : w.get<Statuses>(e).list) if (s.stacks > 0) with.push_back(s.id);
            }
            for (auto& s : w.get<Statuses>(e).list)
                if (s.stacks > 0)
                    if (const StatusDef* d = find_status_def(s.id))
                        for (const auto& t : d->triggers)
                            if (t.when == StatusTrigger::When::Death) queue(w, t.action, e, s.by, s.id);
            clear_all_statuses(w, e);
            continue;
        }
        // Hits taken this frame (DamageLog): `hurt` moments.
        if (const DamageLog* log = w.try_get<DamageLog>(e); log && !log->hits.empty()) {
            const std::vector<DamageRecord> hits = log->hits;
            for (size_t hi=0;hi<hits.size();++hi) {
                const auto& h=hits[hi];
                if (!w.has<Statuses>(e)) break;
                std::vector<std::pair<TriggerAction, Entity>> go;
                std::vector<std::string> from;
                for (auto& s : w.get<Statuses>(e).list) {
                    const StatusDef* d = s.stacks > 0 ? find_status_def(s.id) : nullptr;
                    if (!d || hi<s.ignore_prior_hits || s.hurt_cooldown > 0.0f) continue;
                    bool any = false;
                    for (const auto& t : d->triggers)
                        if (t.when == StatusTrigger::When::Hurt && h.amount >= t.value) {
                            if(t.action.kind==TriggerAction::Kind::Burst)
                                publish(bus,("hit.triggered_burst."+t.action.id).c_str(),h.by,e,h.amount,h.source);
                            go.push_back({t.action, s.by});
                            from.push_back(s.id);
                            any = true;
                        }
                    if (any) s.hurt_cooldown = 0.5f;
                }
                for (size_t k = 0; k < go.size(); ++k) queue(w, go[k].first, e, go[k].second, from[k]);
            }
        }
        // Time: ticks, decay, the end.
        std::vector<std::string> ended;
        struct Tick { float amount; std::string type, id; Entity by; };
        std::vector<Tick> ticks;
        for (auto& s : w.get<Statuses>(e).list) {
            s.ignore_prior_hits=0;
            const StatusDef* d = find_status_def(s.id);
            if (!d || s.stacks <= 0) { ended.push_back(s.id); continue; }
            s.hurt_cooldown = std::max(0.0f, s.hurt_cooldown - dt);
            if (d->tick_period > 0.0f && d->tick_amount != 0.0f) {
                s.tick_timer += dt;
                while (s.tick_timer >= d->tick_period) {
                    s.tick_timer -= d->tick_period;
                    ticks.push_back({d->tick_amount * static_cast<float>(s.stacks), d->tick_type, s.id, s.by});
                }
            }
            if (d->decay > 0.0f) {
                s.decay_timer += dt;
                while (s.decay_timer >= d->decay && s.stacks > 0) {
                    s.decay_timer -= d->decay;
                    --s.stacks;
                    set_bonuses(w, e, s, *d);
                }
                if (s.stacks <= 0) { ended.push_back(s.id); continue; }
            }
            if (d->duration > 0.0f) {
                s.remaining -= dt;
                if (s.remaining <= 0.0f) ended.push_back(s.id);
            }
        }
        // Damage over time (by whoever put it on), healing over time.
        for (const auto& t : ticks) {
            if (!w.valid(e)) break;
            if (t.type == "heal") {
                if (AttributeSet* a = w.try_get<AttributeSet>(e)) {
                    const float before=a->get("Health");
                    a->adjust("Health",t.amount);
                    const float restored=a->get("Health")-before;
                    if (restored>0) publish(bus,"status.healed",t.by,e,restored,t.id);
                }
            } else {
                DamageInfo di{t.amount, t.type, "Health", w.valid(t.by) ? t.by : null_entity};
                di.source = "status:" + t.id;
                apply_damage(w, e, di);
            }
        }
        // Ran out: its `expire` moment, then gone.
        for (const auto& id : ended) {
            if (!w.has<Statuses>(e)) break;
            Entity by = null_entity;
            for (auto& s : w.get<Statuses>(e).list)
                if (s.id == id) by = s.by;
            if (const StatusDef* d = find_status_def(id))
                for (const auto& t : d->triggers)
                    if (t.when == StatusTrigger::When::Expire) queue(w, t.action, e, by, id);
            clear_status(w, e, id);
            publish(bus, "status.ended", by, e, 0.0f, id);
        }
    }
    // This frame's hits have been heard -- the damage over time dealt above too, so
    // a status never hears its own ticks (its actions' damage lands next frame,
    // inside the 0.5 s a `hurt` moment waits).
    w.each<DamageLog>([&](Entity target, DamageLog& log) {
        if(bus && log.shield_broken_by!=null_entity){GameplayEvent ev;ev.name="shield.broken";ev.instigator=log.shield_broken_by;ev.target=target;bus->publish(ev);}
        log.shield_broken_by=null_entity;log.hits.clear();
    });
}

}  // namespace schizo::ecs
