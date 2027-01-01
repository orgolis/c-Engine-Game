#pragma once

// ============================================================================
// Factions: who is whose enemy, what they think of somebody, and whom they are angry with.
// ============================================================================
//
//   faction bandits
//     name Bandits
//     about Take what they can get on the old road.
//     others hostile            what somebody of no faction (the player) is to them at first
//     hostile town              one line each
//     friendly smugglers
//     killed -5                 reputation with them for killing one of them
//     killed_for town 3         and with others
//     hates_below -50           from here on somebody is their enemy, whatever `others` says
//     likes_above 50            and from here on a friend
//   end
//
// Files: assets/gameplay/factions/*.faction. Who has a Faction belongs to one; the others are
// judged by their reputation, the attribute "rep.<faction>": it is saved, and a quest can give it.
//
// standing(w, a, b) is the one answer to "friend or enemy": a common `team.` tag, then the
// factions, then (both have a team, and not the same) enemies. Abilities, blades, agents and
// scripts all ask it. Friends are not hit; Neutral ones can be, and are angry then: Aggro.

#include "world.h"
#include "authorable_components.h"
#include "component_serialize.h"
#include "definition_text.h"
#include "gameplay_attributes.h"
#include "gameplay_tags.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace schizo::ecs {

enum class Standing : uint32_t { Hostile = 0, Neutral = 1, Friendly = 2 };
struct Faction { std::string faction; };

struct FactionName  { std::string faction; bool operator==(const FactionName&) const = default; };
struct FactionShare { std::string faction; float points = 0.0f; bool operator==(const FactionShare&) const = default; };

struct FactionDef {
    std::string id, name, about, icon;
    Standing others = Standing::Neutral;
    std::vector<FactionName> hostile, friendly;
    float killed = 0.0f;
    std::vector<FactionShare> killed_for;
    float hates_below = -50.0f, likes_above = 50.0f;
    bool operator==(const FactionDef&) const = default;
};

inline const def::Fields& faction_share_fields() {
    using D = FactionShare;
    using def::field;
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        field<&D::faction>("", "faction").names("faction"),
        field<&D::points>("", "points").range(-100000, 100000),
    });
    return f;
}
inline const def::Fields& faction_name_fields() {
    static const def::Fields f = def::describe<FactionName>("", std::vector<def::Field>{ def::field<&FactionName::faction>("", "faction").names("faction") });
    return f;
}
inline const def::Fields& faction_fields() {
    using D = FactionDef;
    using def::field;
    static const def::Fields f = def::describe<D>("faction", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::about>("about", "about").text(),
            field<&D::icon>("icon", "icon").names("image"),
        }),
        def::under("Who is what to them", {
            field<&D::others>("others", "those of no faction").one_of({{"hostile", "enemies"}, {"neutral", "none of their business"}, {"friendly", "friends"}})
                .hint("The player, as long as the reputation does not say otherwise."),
            def::list<&D::hostile>("hostile", "enemies", &faction_name_fields),
            def::list<&D::friendly>("friendly", "friends", &faction_name_fields),
        }),
        def::under("Reputation", {
            field<&D::killed>("killed", "for killing one of them").range(-100000, 100000),
            def::list<&D::killed_for>("killed_for", "and with others", &faction_share_fields),
            field<&D::hates_below>("hates_below", "an enemy below").range(-100000, 100000),
            field<&D::likes_above>("likes_above", "a friend from").range(-100000, 100000),
        }),
    });
    return f;
}
inline std::vector<FactionDef> parse_factions_text(const std::string& text) { return def::read_blocks<FactionDef>(faction_fields(), text); }

inline std::vector<FactionDef>& faction_registry() { static std::vector<FactionDef> r; return r; }
inline void register_faction(const FactionDef& d) {
    for (auto& e : faction_registry()) if (e.id == d.id) { e = d; return; }
    faction_registry().push_back(d);
}
inline const FactionDef* find_faction(const std::string& id) {
    for (const auto& e : faction_registry()) if (e.id == id) return &e;
    return nullptr;
}

// ---------------- between factions ----------------
struct FactionRelation { std::string a, b; Standing standing; };
/// What a game said while it runs (a script): it goes before the files.
inline std::vector<FactionRelation>& faction_relations() { static std::vector<FactionRelation> r; return r; }
inline void set_faction_standing(const std::string& a, const std::string& b, Standing s) {
    for (auto& r : faction_relations()) if ((r.a == a && r.b == b) || (r.a == b && r.b == a)) { r.standing = s; return; }
    faction_relations().push_back({a, b, s});
}
inline Standing faction_standing(const std::string& a, const std::string& b) {
    if (a == b) return Standing::Friendly;
    for (const auto& r : faction_relations())
        if ((r.a == a && r.b == b) || (r.a == b && r.b == a)) return r.standing;
    const auto lists = [](const std::vector<FactionName>& all, const std::string& id) {
        return std::any_of(all.begin(), all.end(), [&](const FactionName& f) { return f.faction == id; });
    };
    const FactionDef* da = find_faction(a);
    const FactionDef* db = find_faction(b);
    // An enemy of one of them is an enemy, though the other says nothing about it.
    if ((da && lists(da->hostile, b)) || (db && lists(db->hostile, a))) return Standing::Hostile;
    if ((da && lists(da->friendly, b)) || (db && lists(db->friendly, a))) return Standing::Friendly;
    return Standing::Neutral;
}

// ---------------- reputation (attribute "rep.<faction>") ----------------
inline float reputation(World& w, Entity e, const std::string& faction) {
    const AttributeSet* a = w.try_get<AttributeSet>(e);
    return a ? a->get("rep." + faction) : 0.0f;
}
inline void adjust_reputation(World& w, Entity e, const std::string& faction, float delta) {
    if (!w.has<AttributeSet>(e)) w.add<AttributeSet>(e, AttributeSet{});
    AttributeSet& a = w.get<AttributeSet>(e);
    const std::string key = "rep." + faction;
    if (!a.find(key)) a.define(key, 0.0f, -1e9f, 1e9f);
    a.adjust(key, delta);
}
/// What a faction thinks of somebody who belongs to none.
inline Standing faction_opinion(World& w, const std::string& faction, Entity of) {
    const FactionDef* d = find_faction(faction);
    if (!d) return Standing::Neutral;
    const float r = reputation(w, of, faction);
    return r < d->hates_below ? Standing::Hostile : r >= d->likes_above ? Standing::Friendly : d->others;
}

// ---------------- friend or enemy ----------------
/// The entity's team: its first `team.*` tag (empty: none).
inline std::string_view team_tag(World& w, Entity e) {
    if (const GameplayTags* t = w.valid(e) ? w.try_get<GameplayTags>(e) : nullptr)
        for (const auto& s : t->tags) if (s.rfind("team.", 0) == 0) return s;
    return {};
}
/// The party of somebody, `party.<n>` (gameplay_social.h; empty: none).
inline std::string_view party_tag(World& w, Entity e) {
    if (const GameplayTags* t = w.valid(e) ? w.try_get<GameplayTags>(e) : nullptr)
        for (const auto& s : t->tags) if (s.rfind("party.", 0) == 0) return s;
    return {};
}
inline Standing standing(World& w, Entity a, Entity b) {
    if (a == b) return Standing::Friendly;
    if (!w.valid(a) || !w.valid(b)) return Standing::Neutral;
    const std::string_view ta = team_tag(w, a), tb = team_tag(w, b);
    if (!ta.empty() && ta == tb) return Standing::Friendly;
    if (const std::string_view pa = party_tag(w, a); (ta.empty() || tb.empty()) && !pa.empty() && pa == party_tag(w, b)) return Standing::Friendly;   // (two teams in a duel stay two)
    const Faction* fa = w.try_get<Faction>(a);
    const Faction* fb = w.try_get<Faction>(b);
    if (fa && fa->faction.empty()) fa = nullptr;
    if (fb && fb->faction.empty()) fb = nullptr;
    if (fa && fb) return faction_standing(fa->faction, fb->faction);
    if (fa) return faction_opinion(w, fa->faction, b);
    if (fb) return faction_opinion(w, fb->faction, a);
    return !ta.empty() && !tb.empty() ? Standing::Hostile : Standing::Neutral;
}
inline Standing standing_between(World& w, Entity a, Entity b) { return standing(w, a, b); }
inline bool are_hostile(World& w, Entity a, Entity b) { return standing(w, a, b) == Standing::Hostile; }
/// On its side: not hit by what it does.
inline bool on_side_of(World& w, Entity a, Entity b) { return standing(w, a, b) == Standing::Friendly; }

/// Somebody was killed: what the factions think of it.
inline void reputation_for_kill(World& w, Entity victim, Entity killer) {
    const Faction* f = w.valid(victim) ? w.try_get<Faction>(victim) : nullptr;
    const FactionDef* d = f ? find_faction(f->faction) : nullptr;
    if (!d || !w.valid(killer) || killer == victim) return;
    // (One of a faction has no reputation: its faction speaks for it.)
    if (const Faction* own = w.try_get<Faction>(killer); own && !own->faction.empty()) return;
    if (d->killed != 0.0f) adjust_reputation(w, killer, d->id, d->killed);
    for (const auto& s : d->killed_for) if (!s.faction.empty() && s.points != 0.0f) adjust_reputation(w, killer, s.faction, s.points);
}

// ---------------- threat ----------------
struct ThreatEntry { uint32_t source; float threat; };
/// Whom it is angry with: who hurt it, the most first.
struct Aggro {
    float leash = 20.0f;                   // authored: it calms down when they are farther away than this
    std::vector<ThreatEntry> table;        // while playing
    uint32_t target = 0xFFFFFFFFu;         // while playing (0xFFFFFFFF = none)
    float calms = 5.0f;                    // authored: of the damage a second; 0: it never forgets
};
namespace threat_detail {
inline void choose(Aggro& ag) {
    float best = 0.0f; ag.target = 0xFFFFFFFFu;
    for (const auto& t : ag.table) if (t.threat > best) { best = t.threat; ag.target = t.source; }
}
}  // namespace threat_detail
inline void add_threat(World& w, Entity npc, Entity source, float amount) {
    Aggro* ag = w.try_get<Aggro>(npc);
    if (!ag || source == npc || amount <= 0.0f) return;
    const uint32_t sid = static_cast<uint32_t>(source);
    const auto it = std::find_if(ag->table.begin(), ag->table.end(), [&](const ThreatEntry& t) { return t.source == sid; });
    if (it == ag->table.end()) ag->table.push_back({sid, amount});
    else it->threat += amount;
    threat_detail::choose(*ag);
}
inline Entity aggro_target(World& w, Entity npc) {
    const Aggro* ag = w.try_get<Aggro>(npc);
    return (ag && ag->target != 0xFFFFFFFFu) ? static_cast<Entity>(ag->target) : null_entity;
}
inline void clear_threat(World& w, Entity npc) {
    if (Aggro* ag = w.try_get<Aggro>(npc)) { ag->table.clear(); ag->target = 0xFFFFFFFFu; }
}
/// Threat fades, and the dead, the gone and the far away are forgotten.
inline void tick_aggro(World& w, float dt) {
    w.each<Aggro>([&](Entity e, Aggro& ag) {
        if (ag.table.empty()) return;
        const LocalToWorld* at = w.try_get<LocalToWorld>(e);
        std::erase_if(ag.table, [&](ThreatEntry& t) {
            const Entity s = static_cast<Entity>(t.source);
            if (!w.valid(s)) return true;
            if (const AttributeSet* a = w.try_get<AttributeSet>(s); a && a->find("Health") && a->get("Health") <= 0.0f) return true;
            if (const LocalToWorld* from = w.try_get<LocalToWorld>(s); at && from && ag.leash > 0.0f &&
                glm::distance(glm::vec3(at->value[3]), glm::vec3(from->value[3])) > ag.leash) return true;
            t.threat -= ag.calms * dt;
            return t.threat <= 0.0f;
        });
        threat_detail::choose(ag);
    });
}

// ---------------- saved ----------------
inline void serialize_faction(const void* obj, std::vector<uint8_t>& out) { detail::put_str(out, static_cast<const Faction*>(obj)->faction); }
inline void deserialize_faction(void* obj, const uint8_t* data, size_t n) {
    const uint8_t* p = data; const uint8_t* e = data + n;
    detail::get_str(p, e, static_cast<Faction*>(obj)->faction);
}
inline void serialize_aggro(const void* obj, std::vector<uint8_t>& out) {
    const auto& a = *static_cast<const Aggro*>(obj);
    detail::put_f32(out, a.leash);
    detail::put_f32(out, a.calms);
}
inline void deserialize_aggro(void* obj, const uint8_t* data, size_t n) {
    const uint8_t* p = data; const uint8_t* e = data + n;
    auto& ag = *static_cast<Aggro*>(obj);
    if (detail::get_f32(p, e, ag.leash)) detail::get_f32(p, e, ag.calms);
    ag.table.clear(); ag.target = 0xFFFFFFFFu;
}

}  // namespace schizo::ecs
