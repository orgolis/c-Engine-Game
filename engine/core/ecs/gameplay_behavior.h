#pragma once

// ============================================================================
// Behaviours: what an agent does when, as a tree of steps in a text file.
// ============================================================================
//
//   behavior boss
//     name Boss
//     step rage
//       if health below 30
//       does ability rage_slam, event boss.angry
//     step fight
//       if senses, from_home below leash
//       does chase
//     step hunt
//       if alarmed
//       runs in_order
//     step trail
//       under hunt
//       does chase
//     step look
//       under hunt
//       does search 4 6
//     step back
//       under hunt
//       does go_home, calm
//     step idle
//       does patrol
//   end
//
// Steps without `under` are the root's. Of those the first one that can run has its turn, asked
// again every tick: what comes first matters most. A step with steps under it runs them `first`
// (the same way), `in_order` (one after the other) or `at_once`.
//
// `if` has to hold all the time, `begins_if` only when the step begins. `rests`: so many seconds
// before it can run again. What a step does, one thing after the other:
//
//   chase                  go for the target and fight it; over where its trail ends
//   attack                 fight it from where it stands; over when it is out of sight
//   search [from] [to]     look about where the target was last seen, for so many seconds
//   go_home | patrol       patrol goes on for ever
//   stand [seconds]        without a number for ever
//   flee [metres]          away from the target until it is that far
//   walk_to <object>       over when it is there
//   follow <object> [m]    for ever; stands when it is that near
//   at once: forget [s] (the target, and does not notice it for so long), calm, ability <id>
//   (attacks with this one from now on), event, flag, tag, untag as in a dialogue
//
// A step that does only things that are done at once does them once, and again when its `if` did
// not hold in between (or after `rests`); the ones after it have their turn in the same tick.
//
// Words in `if`, with a comma between them and `not` in front for the opposite:
//   senses | sees | hears | hurt | alarmed | target | home | chance <percent> |
//   health|distance|from_home above|below <number>, sight, reach, leash | flag and tag as in a dialogue
//
// The editor gives the senses and does what comes out (npc_agents.h). Files:
// assets/gameplay/behaviors/*.behavior. An agent without one has `default_behavior()`.

#include "ai/behavior_tree.h"
#include "gameplay_dialogue.h"      // rules, flags, tags, events

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace schizo::ecs {

struct BehaviorStep {
    enum Runs { First = 0, InOrder = 1, AtOnce = 2 };
    std::string id, under, when, begins, does;
    int   runs = First;
    float rests = 0.0f;
    bool operator==(const BehaviorStep&) const = default;
};
struct BehaviorDef {
    std::string id, name, about;
    std::vector<BehaviorStep> steps;
    bool operator==(const BehaviorDef&) const = default;
};

inline const def::Fields& behavior_step_fields() {
    using D = BehaviorStep;
    using def::field;
    static const auto leaf = [](const void* p) { return static_cast<const D*>(p)->does.empty(); };
    static const def::Fields f = def::describe<D>("", std::vector<def::Field>{
        field<&D::id>("", "step").hint("A name for it. Other steps can be under it by this name."),
        field<&D::under>("under", "under").hint("The step it is a part of. Empty: one of the tree's own, the most important first."),
        field<&D::when>("if", "while").text().hint("Has to hold all the time: senses, sees, hears, hurt, alarmed, target, home, health below 30, distance above 12, from_home below leash, flag gate.open, tag boss.angry. With \"not\" in front: the opposite. With a comma between: all of them."),
        field<&D::begins>("begins_if", "begins only if").text().hint("Has to hold when it begins, not after that. As above, and chance 30: once a second, 30 times in a hundred."),
        field<&D::does>("does", "does").text().hint("One after the other, with a comma between: chase, attack, search 4 6, go_home, patrol, stand 3, flee 20, walk_to Gate, follow Player 3, forget 4, calm, ability <id>, event <name>, flag <name>, tag <tag>. Empty: what is under it."),
        field<&D::runs>("runs", "runs what is under it").only({{"first", "the first that can"}, {"in_order", "one after the other"}, {"at_once", "all at once"}}).show_if(leaf),
        field<&D::rests>("rests", "then rests").unit("s").range(0, 100000).drag(0.1f),
    });
    return f;
}
inline const def::Fields& behavior_fields() {
    using D = BehaviorDef;
    using def::field;
    static const def::Fields f = def::describe<D>("behavior", {
        def::under(nullptr, {
            field<&D::name>("name", "name").text(),
            field<&D::about>("about", "about").text(),
        }),
        def::under("What it does, the most important first", {
            def::list<&D::steps>("step", "step", &behavior_step_fields).opens([](const void*) { return true; }),
        }),
    });
    return f;
}
inline std::vector<BehaviorDef> parse_behaviors_text(const std::string& text) { return def::read_blocks<BehaviorDef>(behavior_fields(), text); }
inline std::vector<BehaviorDef>& behavior_registry() { static std::vector<BehaviorDef> r; return r; }
inline const BehaviorDef* find_behavior(const std::string& id) {
    for (const auto& d : behavior_registry()) if (d.id == id) return &d;
    return nullptr;
}

/// What an agent does that has no file of its own: patrol, chase what it notices, look about
/// where it lost it, go home; and home as well when a chase took it beyond its leash.
inline const char* default_behavior_text() {
    return "behavior fighter\n"
           "  name Fighter\n"
           "  about What every agent does that has no behaviour of its own.\n"
           "  step fight\n    if senses, from_home below leash\n    does chase\n"
           "  step too_far\n    begins_if alarmed, from_home above leash\n    does forget 4, go_home, calm\n"
           "  step hunt\n    if alarmed\n    does chase, search 4 6, go_home, calm\n"
           "  step idle\n    does patrol\n"
           "end\n";
}
inline const BehaviorDef& default_behavior() {
    static const BehaviorDef d = parse_behaviors_text(default_behavior_text()).front();
    return d;
}

// ---- one agent -----------------------------------------------------------------

/// What it notices this tick.
struct AgentSenses {
    bool  target = false, sees = false, hears = false, hurt = false;
    bool  senses = false;              // any way, or called by another; not while it has forgotten
    bool  alarmed = false;             // since then, until it is calm again
    bool  trail_ends = false;          // where it last noticed the target nobody is
    bool  home = false;                // there where it started
    float health = 100.0f;             // percent
    float distance = 1e9f, from_home = 0.0f;
    float sight = 0.0f, reach = 0.0f, leash = 0.0f;     // its values, as words
    float dice = 0.5f;                 // 0 to 1, its own
    World* world = nullptr;            // for flags, tags and events
    Entity self = null_entity, other = null_entity;
    GameplayEventBus* bus = nullptr;
    /// How far an object of this name is (a huge number: there is none).
    std::function<float(const std::string&)> far_to;
};
/// What it is to do.
struct AgentWish {
    enum class Do : std::uint8_t { Stand, Patrol, Chase, Attack, Search, GoHome, Flee, WalkTo, Follow };
    Do          doing = Do::Stand;
    std::string object;                // WalkTo, Follow
    float       left = 0.0f;           // Search: seconds
    bool        near_enough = false;   // Follow: stands
    // Told once:
    float       forget = -1.0f;
    bool        calm = false;
    std::string ability;
};

/// The tree of one agent, built from its file, and where it is in it.
class AgentMind {
public:
    /// A tick. `version`: another number when the files were read again.
    const AgentWish& think(const BehaviorDef& def, std::uint32_t version, const AgentSenses& senses, float dt) {
        if (!root_ || version != version_ || def.id != built_) {
            at_.clear();
            wish_ = {};
            root_ = group(def, "", BehaviorStep::First, 0);
            built_ = def.id;
            version_ = version;
        }
        now_ += dt;
        senses_ = &senses;
        wish_.forget = -1.0f;
        wish_.calm = false;
        if (root_->tick(board_, dt) == Status::Failure) { wish_.doing = AgentWish::Do::Stand; at_.clear(); }   // nothing it could do
        senses_ = nullptr;
        return wish_;
    }
    /// The step it is at, for whoever looks.
    const std::string& at() const { return at_; }

private:
    using Status = ai::BtStatus;
    using Rule = std::vector<std::string>;

    /// A step: its rules around what it does.
    class Step final : public ai::BtNode {
    public:
        Step(AgentMind& m, const BehaviorStep& s, ai::BtNodePtr does, bool at_once, bool lets_on, std::uint32_t number)
            : m_(m), id_(s.id), while_(dialogue_detail::rules(s.when)), begins_(dialogue_detail::rules(s.begins)), does_(std::move(does)),
              rests_(s.rests), leaf_(!s.does.empty()), at_once_(at_once), lets_on_(lets_on), number_(number) {}
        Status tick(ai::Blackboard& bb, float dt) override {
            if (!m_.hold(while_, number_)) {
                done_ = false;
                if (on_) reset();
                return Status::Failure;
            }
            if (!on_) {
                if (m_.now_ < until_ || (at_once_ && done_) || !m_.hold(begins_, number_)) return lets_on_ ? Status::Failure : at_once_ && done_ ? Status::Success : Status::Failure;
                on_ = true;
            }
            const Status s = does_->tick(bb, dt);
            if (s == Status::Running) { if (leaf_) m_.at_ = id_; return s; }
            on_ = false;
            if (rests_ > 0.0f) until_ = m_.now_ + rests_;
            else done_ = at_once_;
            return s == Status::Success && at_once_ && lets_on_ ? Status::Failure : s;
        }
        void reset() override { on_ = false; does_->reset(); }
    private:
        AgentMind& m_;
        std::string id_;
        std::vector<Rule> while_, begins_;
        ai::BtNodePtr does_;
        float rests_ = 0.0f;
        double until_ = 0.0;
        bool leaf_ = false, at_once_ = false, lets_on_ = false, on_ = false, done_ = false;
        std::uint32_t number_ = 0;
    };
    /// One thing it does.
    class Deed final : public ai::BtNode {
    public:
        Deed(AgentMind& m, Rule r) : m_(m), r_(std::move(r)) {}
        Status tick(ai::Blackboard&, float dt) override { const Status s = m_.act(r_, left_, dt); if (s != Status::Running) left_ = -1.0f; return s; }
        void reset() override { left_ = -1.0f; }
    private:
        AgentMind& m_;
        Rule r_;
        float left_ = -1.0f;           // below 0: has not begun
    };

    ai::BtNodePtr group(const BehaviorDef& def, const std::string& under, int runs, int deep) {
        auto first = std::make_unique<ai::ReactiveSelector>();
        auto order = std::make_unique<ai::Sequence>();
        auto all   = std::make_unique<ai::Parallel>(0);
        for (const auto& s : def.steps) {
            if (s.under != under || deep > 16) continue;       // (a step under itself is nobody's)
            ai::BtNodePtr does;
            bool at_once = false;
            if (const auto deeds = dialogue_detail::rules(s.does); !deeds.empty()) {
                at_once = std::all_of(deeds.begin(), deeds.end(), [](const Rule& r) { return done_at_once(r[0]); });
                auto line = std::make_unique<ai::Sequence>();
                for (const auto& r : deeds) line->add(std::make_unique<Deed>(*this, r));
                does = std::move(line);
            } else {
                does = s.id.empty() ? std::make_unique<ai::Sequence>() : group(def, s.id, s.runs, deep + 1);
            }
            auto step = std::make_unique<Step>(*this, s, std::move(does), at_once, runs == BehaviorStep::First, ++steps_);
            if (runs == BehaviorStep::First) first->add(std::move(step));
            else if (runs == BehaviorStep::InOrder) order->add(std::move(step));
            else all->add(std::move(step));
        }
        if (runs == BehaviorStep::InOrder) return order;
        if (runs == BehaviorStep::AtOnce) return all;
        return first;
    }

public:
    static bool done_at_once(const std::string& what) {
        for (const char* w : {"forget", "calm", "ability", "event", "flag", "tag", "untag"}) if (what == w) return true;
        return false;
    }

private:
    float value(const std::string& word, float otherwise) const {
        if (word == "sight") return senses_->sight;
        if (word == "reach") return senses_->reach;
        if (word == "leash") return senses_->leash;
        char* end = nullptr;
        const float v = std::strtof(word.c_str(), &end);
        return end != word.c_str() ? v : otherwise;
    }
    bool hold(const std::vector<Rule>& rules, std::uint32_t number) const {
        for (const Rule& r : rules) if (!holds(r, number)) return false;
        return true;
    }
    bool holds(const Rule& r, std::uint32_t number) const {
        const AgentSenses& s = *senses_;
        const std::size_t at = r[0] == "not" ? 1 : 0;
        if (at >= r.size()) return false;
        const std::string& what = r[at];
        bool is = false;
        if (what == "senses") is = s.senses;
        else if (what == "sees") is = s.sees;
        else if (what == "hears") is = s.hears;
        else if (what == "hurt") is = s.hurt;
        else if (what == "alarmed") is = s.alarmed;
        else if (what == "target") is = s.target;
        else if (what == "home") is = s.home;
        else if (what == "chance") {
            // (Thrown once a second, so that it does not matter how often it is asked.)
            const float n = std::floor(static_cast<float>(now_)) * 12.9898f + static_cast<float>(number) * 78.233f + s.dice * 311.7f;
            const float v = std::sin(n) * 43758.5453f;
            is = (v - std::floor(v)) * 100.0f < (at + 1 < r.size() ? value(r[at + 1], 0.0f) : 0.0f);
        } else if ((what == "health" || what == "distance" || what == "from_home") && at + 2 < r.size()) {
            const float v = what == "health" ? s.health : what == "distance" ? s.distance : s.from_home;
            const float than = value(r[at + 2], 0.0f);
            is = r[at + 1] == "above" ? v > than : v <= than;
        } else if (s.world) {
            return dialogue_detail::holds_one(*s.world, s.self, r);
        }
        return is != (at == 1);
    }
    /// `left`: the deed's own clock, below 0 when it begins.
    Status act(const Rule& r, float& left, float dt) {
        const AgentSenses& s = *senses_;
        const std::string& what = r[0];
        const auto number = [&](std::size_t i, float otherwise) { return i < r.size() ? value(r[i], otherwise) : otherwise; };
        using Do = AgentWish::Do;
        const auto go = [&](Do d, bool over, const std::string& object = {}) {
            if (over) return Status::Success;
            wish_.doing = d;
            wish_.object = object;
            return Status::Running;
        };
        if (what == "chase")   return go(Do::Chase, s.trail_ends && !s.senses);
        if (what == "attack")  return go(Do::Attack, !s.sees);
        if (what == "patrol")  return go(Do::Patrol, false);
        if (what == "go_home") return go(Do::GoHome, s.home);
        if (what == "flee")    return go(Do::Flee, !s.target || s.distance >= number(1, 20.0f));
        if (what == "search" || what == "stand") {
            if (left < 0.0f) {
                const float from = number(1, what == "stand" ? 1e9f : 4.0f), to = std::max(from, number(2, from));
                left = from + (to - from) * s.dice;
            } else left -= dt;
            if (left <= 0.0f) return Status::Success;
            wish_.left = left;
            return go(what == "search" ? Do::Search : Do::Stand, false);
        }
        if (what == "walk_to" || what == "follow") {
            // (The name can have spaces; a number at the end is the distance.)
            std::size_t words = r.size();
            float near_by = what == "follow" ? 3.0f : 1.5f;
            if (words > 2) if (const float n = value(r[words - 1], -1.0f); n > 0.0f) { near_by = n; --words; }
            std::string object;
            for (std::size_t i = 1; i < words; ++i) object += (i > 1 ? " " : "") + r[i];
            const float far = s.far_to ? s.far_to(object) : 1e9f;
            if (far > 1e8f) return Status::Failure;
            wish_.near_enough = far <= near_by;
            return what == "walk_to" ? go(Do::WalkTo, far <= near_by, object) : go(Do::Follow, false, object);
        }
        if (what == "forget")       wish_.forget = std::max(0.0f, number(1, 4.0f));
        else if (what == "calm")    wish_.calm = true;
        else if (what == "ability") wish_.ability = r.size() > 1 ? r[1] : std::string();
        else if (s.world) {
            std::string rule;
            for (const auto& w : r) rule += (rule.empty() ? "" : " ") + w;
            dialogue_does(*s.world, s.self, s.other, rule, s.bus);
        }
        return Status::Success;
    }

    ai::BtNodePtr      root_;
    ai::Blackboard     board_;
    std::uint32_t      steps_ = 0, version_ = 0;
    std::string        built_, at_;
    const AgentSenses* senses_ = nullptr;
    AgentWish          wish_;
    double             now_ = 0.0;
};

/// What a file says that cannot be: for the Console and the form.
inline std::vector<std::string> behavior_problems(const BehaviorDef& d) {
    std::vector<std::string> out;
    const auto one_of = [](const std::string& w, std::initializer_list<const char*> all) { return std::find(all.begin(), all.end(), w) != all.end(); };
    const auto step = [&](const std::string& id) { return std::find_if(d.steps.begin(), d.steps.end(), [&](const BehaviorStep& s) { return s.id == id; }); };
    if (d.steps.empty()) out.push_back("it has no step");
    for (std::size_t i = 0; i < d.steps.size(); ++i) {
        const BehaviorStep& s = d.steps[i];
        const std::string at = "step '" + (s.id.empty() ? std::to_string(i + 1) : s.id) + "': ";
        if (!s.id.empty() && step(s.id) != d.steps.begin() + static_cast<std::ptrdiff_t>(i)) out.push_back(at + "there is another one of that name");
        if (!s.under.empty() && step(s.under) == d.steps.end()) out.push_back(at + "under '" + s.under + "', which there is not");
        else if (!s.under.empty() && !step(s.under)->does.empty()) out.push_back(at + "'" + s.under + "' does something itself, so nothing under it runs");
        std::string up = s.under;
        std::size_t far = 0;
        while (!up.empty() && far <= d.steps.size()) { const auto p = step(up); up = p == d.steps.end() ? std::string() : p->under; ++far; }
        if (far > d.steps.size()) out.push_back(at + "it is under itself");
        if (s.does.empty() && std::none_of(d.steps.begin(), d.steps.end(), [&](const BehaviorStep& o) { return !s.id.empty() && o.under == s.id; }))
            out.push_back(at + "it does nothing and has nothing under it");
        for (const auto* rules : {&s.when, &s.begins})
            for (const auto& r : dialogue_detail::rules(*rules)) {
                const std::size_t k = r[0] == "not" ? 1 : 0;
                const std::string w = k < r.size() ? r[k] : std::string();
                if (one_of(w, {"senses", "sees", "hears", "hurt", "alarmed", "target", "home"})) continue;
                if (one_of(w, {"chance", "flag", "tag", "item", "level", "faction", "quest", "money"}) && k + 1 < r.size()) continue;
                if (one_of(w, {"health", "distance", "from_home"})) {
                    if (k + 2 >= r.size() || !one_of(r[k + 1], {"above", "below"})) out.push_back(at + "'" + w + "' needs above or below and a number");
                    continue;
                }
                out.push_back(at + "no rule '" + w + "'");
            }
        for (const auto& r : dialogue_detail::rules(s.does)) {
            if (one_of(r[0], {"chase", "attack", "search", "go_home", "patrol", "stand", "flee", "forget", "calm"})) continue;
            if (!one_of(r[0], {"walk_to", "follow", "ability", "event", "flag", "tag", "untag"})) out.push_back(at + "nobody can '" + r[0] + "'");
            else if (r.size() < 2) out.push_back(at + "'" + r[0] + "' needs a name");
        }
    }
    return out;
}

}  // namespace schizo::ecs
