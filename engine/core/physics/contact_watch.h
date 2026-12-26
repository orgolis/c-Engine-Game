#pragma once

// ============================================================================
// ContactWatch -- what touches what, for the bodies that asked to be told.
// ============================================================================
//
// Jolt reports contacts from its worker threads, one for each pair of parts, and
// forgets one when a body falls asleep on it. This makes a list from it that is the
// same in every run: one `begin` when two things meet and one `end` when they part,
// however many triangles they meet with, and none for falling asleep or waking up.
//
// Only for jolt_physics.cpp (it has Jolt's headers).

#include "jolt_physics.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <tuple>
#include <utility>
#include <vector>

namespace schizo::physics {

class ContactWatch final : public JPH::ContactListener {
public:
    explicit ContactWatch(JPH::PhysicsSystem& system) : system_(system), asked_(system.GetMaxBodies(), 0) {}

    bool asks(BodyId id) const { return asked(JPH::BodyID(id)) != 0; }
    bool any() const { return n_asked_ > 0; }
    void ask(BodyId id, bool on) {
        uint8_t& a = asked_[JPH::BodyID(id).GetIndex()];
        if ((a != 0) == on) return;
        a = on ? kNew : 0;
        if (on) { ++n_asked_; news_ = true; return; }
        --n_asked_;
        for (auto it = touches_.begin(); it != touches_.end();)   // without a word, unless the other one asked as well
            it = involves(it->first, id) && !asks(it->first.first == id ? it->first.second : it->first.first) ? touches_.erase(it) : std::next(it);
    }
    /// It goes away: what it touched is told so now.
    void gone(BodyId id) {
        for (auto it = touches_.begin(); it != touches_.end();) {
            if (!involves(it->first, id)) { ++it; continue; }
            tell(it->first, it->second, false);
            it = touches_.erase(it);
        }
        if (asks(id)) ask(id, false);
    }

    void OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& m, JPH::ContactSettings&) override {
        if (asked(a.GetID()) || asked(b.GetID())) see(a, b, m);
    }
    void OnContactPersisted(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& m, JPH::ContactSettings&) override {
        // One that asks for the first time may touch something already.
        if (news_ && (asked(a.GetID()) == kNew || asked(b.GetID()) == kNew)) see(a, b, m);
    }
    void OnContactRemoved(const JPH::SubShapeIDPair& p) override {
        if (!asked(p.GetBody1ID()) && !asked(p.GetBody2ID())) return;
        Seen s;
        s.pair = {p.GetBody1ID().GetIndexAndSequenceNumber(), p.GetBody2ID().GetIndexAndSequenceNumber()};
        s.part = part(p.GetSubShapeID1(), p.GetSubShapeID2());
        std::lock_guard<std::mutex> lk(m_);
        seen_.push_back(s);
    }

    /// After a step: what its threads saw becomes begins and ends.
    void after_step() {
        std::sort(seen_.begin(), seen_.end(), [](const Seen& a, const Seen& b) { return std::tie(a.pair, a.part, a.added) < std::tie(b.pair, b.part, b.added); });
        for (size_t i = 0; i < seen_.size();) {
            const Pair pair = seen_[i].pair;
            const auto known = touches_.find(pair);
            const Seen* hardest = nullptr;
            Touch now = known != touches_.end() ? known->second : Touch{};
            for (; i < seen_.size() && seen_[i].pair == pair; ++i) {
                const Seen& s = seen_[i];
                const auto at = std::lower_bound(now.parts.begin(), now.parts.end(), s.part);
                const bool has = at != now.parts.end() && *at == s.part;
                if (s.added && !has) now.parts.insert(at, s.part);
                if (!s.added && has) now.parts.erase(at);
                if (s.added && (!hardest || s.speed > hardest->speed)) hardest = &s;
            }
            if (known != touches_.end()) {
                known->second.parts = std::move(now.parts);
            } else if (hardest && !now.parts.empty()) {
                now.point = hardest->point;
                now.normal = hardest->normal;
                now.speed = hardest->speed;
                tell(pair, now, true);
                touches_.emplace(pair, std::move(now));
            }
        }
        seen_.clear();
        // Nothing left between two: they parted, unless both lie asleep. One that has just
        // woken up is only looked at in the step after.
        const JPH::BodyInterface& bodies = system_.GetBodyInterfaceNoLock();
        for (auto it = touches_.begin(); it != touches_.end();) {
            Touch& t = it->second;
            if (!t.parts.empty()) { t.awake = 0; ++it; continue; }
            const bool active = bodies.IsActive(JPH::BodyID(it->first.first)) || bodies.IsActive(JPH::BodyID(it->first.second));
            if (!active) { t.awake = 0; t.slept = true; ++it; continue; }
            if (t.slept && ++t.awake < 2) { ++it; continue; }
            tell(it->first, t, false);
            it = touches_.erase(it);
        }
        if (news_) {
            for (uint8_t& a : asked_) if (a == kNew) a = kKnown;
            news_ = false;
        }
    }

    /// A character's step: the bodies it touches now, with how hard.
    void character(CharacterId id, std::vector<Contact> now) {
        std::sort(now.begin(), now.end(), [](const Contact& a, const Contact& b) { return std::tie(a.a, b.speed) < std::tie(b.a, a.speed); });
        now.erase(std::unique(now.begin(), now.end(), [](const Contact& a, const Contact& b) { return a.a == b.a; }), now.end());
        for (Contact& c : now) {
            c.character = id;
            c.begin = true;
            const auto same = [&](const Contact& o) { return o.character == id && o.a == c.a; };
            const auto before = std::find_if(character_touches_.begin(), character_touches_.end(), same);
            if (before != character_touches_.end()) { *before = c; continue; }
            if (c.speed < 0.0f) continue;   // near it, and not touched yet
            character_touches_.push_back(c);
            out_.push_back(c);
        }
        for (auto it = character_touches_.begin(); it != character_touches_.end();) {
            const bool still = it->character != id || std::any_of(now.begin(), now.end(), [&](const Contact& c) { return c.a == it->a; });
            if (still && asks(it->a)) { ++it; continue; }
            Contact c = *it;
            c.begin = false;
            c.speed = 0.0f;
            out_.push_back(c);
            it = character_touches_.erase(it);
        }
    }

    std::vector<Contact> take() { return std::exchange(out_, {}); }

private:
    using Pair = std::pair<BodyId, BodyId>;
    static constexpr uint8_t kNew = 1, kKnown = 2;
    struct Seen {
        Pair      pair;
        uint64_t  part = 0;
        bool      added = false;
        float     speed = 0.0f;
        glm::vec3 point{0.0f}, normal{0.0f, 1.0f, 0.0f};
    };
    struct Touch {
        std::vector<uint64_t> parts;   // the pairs of parts that touch, in order
        glm::vec3 point{0.0f}, normal{0.0f, 1.0f, 0.0f};
        float     speed = 0.0f;
        bool      slept = false;
        int       awake = 0;           // steps since one of the two woke up
    };

    uint8_t asked(const JPH::BodyID& id) const { return asked_[id.GetIndex()]; }
    static bool involves(const Pair& p, BodyId id) { return p.first == id || p.second == id; }
    static uint64_t part(const JPH::SubShapeID& a, const JPH::SubShapeID& b) { return (static_cast<uint64_t>(a.GetValue()) << 32) | b.GetValue(); }
    void tell(const Pair& p, const Touch& t, bool begin) {
        Contact c;
        c.a = p.first;
        c.b = p.second;
        c.begin = begin;
        c.point = t.point;
        c.normal = t.normal;
        c.speed = begin ? t.speed : 0.0f;
        out_.push_back(c);
    }
    void see(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& m) {
        Seen s;
        s.pair = {a.GetID().GetIndexAndSequenceNumber(), b.GetID().GetIndexAndSequenceNumber()};
        s.part = part(m.mSubShapeID1, m.mSubShapeID2);
        s.added = true;
        JPH::Vec3 middle = JPH::Vec3::sZero();
        for (const JPH::Vec3& p : m.mRelativeContactPointsOn1) middle += p;
        if (!m.mRelativeContactPointsOn1.empty()) middle /= static_cast<float>(m.mRelativeContactPointsOn1.size());
        const JPH::RVec3 at = m.mBaseOffset + middle;
        const JPH::Vec3 n = m.mWorldSpaceNormal;
        s.speed = std::max(0.0f, (a.GetPointVelocity(at) - b.GetPointVelocity(at)).Dot(n));
        s.point = {static_cast<float>(at.GetX()), static_cast<float>(at.GetY()), static_cast<float>(at.GetZ())};
        s.normal = {n.GetX(), n.GetY(), n.GetZ()};
        std::lock_guard<std::mutex> lk(m_);
        seen_.push_back(s);
    }

    JPH::PhysicsSystem&   system_;
    std::vector<uint8_t>  asked_;   // by body index; written between steps only
    size_t                n_asked_ = 0;
    bool                  news_ = false;
    std::mutex            m_;
    std::vector<Seen>     seen_;    // this step's, from any thread
    std::map<Pair, Touch> touches_;
    std::vector<Contact>  character_touches_;
    std::vector<Contact>  out_;
};

}  // namespace schizo::physics
