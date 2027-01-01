#pragma once

// ============================================================================
// JointSet -- the joints of a PhysicsWorld (JointDesc), on Jolt's constraints.
// ============================================================================
//
// Jolt's constraints point at their bodies and know nothing of what happens to those:
// a body that goes, one that is made anew to be carried, a world that is moved. So each
// joint keeps where it sits on its two bodies and can be made again from that.
//
// Only for jolt_physics.cpp (it has Jolt's headers).

#include "jolt_physics.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Collision/GroupFilter.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::physics {

class JointSet {
public:
    explicit JointSet(JPH::PhysicsSystem& system) : system_(system), apart_(new Apart) {}
    ~JointSet() { for (auto& [id, j] : joints_) if (j.made) system_.RemoveConstraint(j.made); }

    JointId add(const JointDesc& d) {
        if (d.a == kInvalidBody || d.a == d.b) return kNoJoint;
        Joint j;
        j.d = d;
        const Pose b = pose(d.b), a = d.begun ? Pose{vec(d.began_at), JPH::Quat(d.began_turn.x, d.began_turn.y, d.began_turn.z, d.began_turn.w).Normalized()} : pose(d.a);
        const JPH::Vec3 axis = vec(d.axis).NormalizedOr(JPH::Vec3::sAxisY());
        j.on_a = {a.to_local(vec(d.point)), a.turn.Conjugated() * axis, a.turn.Conjugated() * axis.GetNormalizedPerpendicular()};
        j.on_b = {b.to_local(vec(d.kind == JointDesc::Spring ? d.far_end : d.point)), b.turn.Conjugated() * axis, b.turn.Conjugated() * axis.GetNormalizedPerpendicular()};
        if (j.d.length < 0.0f) j.d.length = (vec(d.point) - vec(d.far_end)).Length();
        if (!make(j)) return kNoJoint;
        const JointId id = ++last_;
        keep_apart(j.d, +1);
        joints_.emplace(id, std::move(j));
        return id;
    }
    void remove(JointId id) {
        const auto it = joints_.find(id);
        if (it == joints_.end()) return;
        drop(it->second);
        keep_apart(it->second.d, -1);
        wake(it->second.d);
        joints_.erase(it);
    }
    bool has(JointId id) const { return joints_.count(id) != 0; }
    size_t size() const { return joints_.size(); }

    void drive(JointId id, float speed, float force) {
        const auto it = joints_.find(id);
        if (it == joints_.end()) return;
        Joint& j = it->second;
        if (j.d.motor_speed == speed && j.d.motor_force == force) return;
        j.d.motor_speed = speed;
        j.d.motor_force = force;
        motor(j);
        wake(j.d);
    }

    JointState state(JointId id) const {
        JointState s;
        const auto it = joints_.find(id);
        if (it == joints_.end()) return s;
        const Joint& j = it->second;
        s.force = j.force;
        if (j.d.kind == JointDesc::Hinge) s.at = static_cast<const JPH::HingeConstraint*>(j.made.GetPtr())->GetCurrentAngle();
        if (j.d.kind == JointDesc::Slider) s.at = static_cast<const JPH::SliderConstraint*>(j.made.GetPtr())->GetCurrentPosition();
        if (j.d.kind == JointDesc::Spring) s.at = (pose(j.d.a).to_world(j.on_a.point) - pose(j.d.b).to_world(j.on_b.point)).Length();
        return s;
    }

    /// How hard each was pulled in this step of `dt`, and which of them that was too much for.
    void after_step(float dt, int parts) {
        if (joints_.empty() || dt <= 0.0f) return;
        const float per = static_cast<float>(std::max(parts, 1)) / dt;      // (Jolt tells of the last part of the step)
        for (auto it = joints_.begin(); it != joints_.end();) {
            Joint& j = it->second;
            j.force = j.made->IsActive() ? pull(j) * per : 0.0f;
            if (j.d.holds <= 0.0f || j.force <= j.d.holds) { ++it; continue; }
            broken_.push_back({it->first, j.force});
            drop(j);
            keep_apart(j.d, -1);
            wake(j.d);
            it = joints_.erase(it);
        }
    }
    std::vector<std::pair<JointId, float>> take_broken() { return std::exchange(broken_, {}); }

    /// The body goes, and every joint on it.
    void gone(BodyId body) {
        for (auto it = joints_.begin(); it != joints_.end();) {
            if (it->second.d.a != body && it->second.d.b != body) { ++it; continue; }
            drop(it->second);
            keep_apart(it->second.d, -1);
            wake(it->second.d);
            it = joints_.erase(it);
        }
    }
    /// The same thing under another number.
    void is_now(BodyId before, BodyId body) {
        for (auto& [id, j] : joints_) {
            if (j.d.a != before && j.d.b != before) continue;
            keep_apart(j.d, -1);
            if (j.d.a == before) j.d.a = body;
            if (j.d.b == before) j.d.b = body;
            keep_apart(j.d, +1);
            drop(j);
            make(j);
        }
    }
    /// Every body was moved by `d`, and the places in the world itself go along.
    void moved(const JPH::Vec3& d) {
        for (auto& [id, j] : joints_) {
            if (j.d.b != kInvalidBody) continue;
            j.on_b.point += d;
            drop(j);
            make(j);
        }
    }

private:
    struct Pose {
        JPH::Vec3 at;
        JPH::Quat turn;
        JPH::Vec3 to_local(const JPH::Vec3& p) const { return turn.Conjugated() * (p - at); }
        JPH::Vec3 to_world(const JPH::Vec3& p) const { return at + turn * p; }
    };
    struct End { JPH::Vec3 point, axis, across; };         // on its body
    struct Joint {
        JointDesc d;
        End       on_a{JPH::Vec3::sZero(), JPH::Vec3::sAxisY(), JPH::Vec3::sAxisX()}, on_b = on_a;
        float     force = 0.0f;
        JPH::Ref<JPH::TwoBodyConstraint> made;
    };

    /// Two that are joined do not push each other away.
    struct Apart final : public JPH::GroupFilter {
        std::unordered_map<uint64_t, int> pairs;           // changes between steps only
        static uint64_t key(uint32_t a, uint32_t b) { return a < b ? (static_cast<uint64_t>(a) << 32) | b : (static_cast<uint64_t>(b) << 32) | a; }
        bool CanCollide(const JPH::CollisionGroup& a, const JPH::CollisionGroup& b) const override {
            return a.GetGroupFilter() != b.GetGroupFilter() || pairs.find(key(a.GetSubGroupID(), b.GetSubGroupID())) == pairs.end();
        }
    };

    static JPH::Vec3 vec(const glm::vec3& v) { return {v.x, v.y, v.z}; }
    Pose pose(BodyId id) const {
        if (id == kInvalidBody) return {JPH::Vec3::sZero(), JPH::Quat::sIdentity()};
        JPH::RVec3 p;
        JPH::Quat  q;
        system_.GetBodyInterface().GetPositionAndRotation(JPH::BodyID(id), p, q);
        return {JPH::Vec3(p), q};
    }

    void keep_apart(const JointDesc& d, int by) {
        if (d.collide || d.b == kInvalidBody) return;
        int& n = apart_->pairs[Apart::key(d.a, d.b)];
        if ((n += by) <= 0) { apart_->pairs.erase(Apart::key(d.a, d.b)); return; }
        for (const BodyId id : {d.a, d.b}) {
            JPH::BodyLockWrite lock(system_.GetBodyLockInterface(), JPH::BodyID(id));
            if (!lock.Succeeded()) continue;
            auto& group = lock.GetBody().GetCollisionGroup();
            if (group.GetGroupFilter() && group.GetGroupFilter() != apart_.GetPtr()) continue;      // (a part of a ragdoll has its own)
            group = JPH::CollisionGroup(apart_.GetPtr(), 0, id);
        }
    }

    // (Jolt measures body 2 against body 1: `b` is the first, so an angle is that of `a`.)
    bool make(Joint& j) {
        const Pose a = pose(j.d.a), b = pose(j.d.b);
        const auto at = [](const Pose& p, const JPH::Vec3& v) { return JPH::RVec3(p.to_world(v)); };
        JPH::Ref<JPH::TwoBodyConstraintSettings> made;
        switch (j.d.kind) {
            case JointDesc::Hinge: {
                auto* s = new JPH::HingeConstraintSettings;
                s->mPoint2 = at(a, j.on_a.point);
                s->mPoint1 = at(b, j.on_b.point);
                s->mHingeAxis2 = a.turn * j.on_a.axis;
                s->mHingeAxis1 = b.turn * j.on_b.axis;
                s->mNormalAxis2 = a.turn * j.on_a.across;
                s->mNormalAxis1 = b.turn * j.on_b.across;
                if (j.d.limited) { s->mLimitsMin = std::clamp(j.d.least, -JPH::JPH_PI, 0.0f); s->mLimitsMax = std::clamp(j.d.most, 0.0f, JPH::JPH_PI); }
                s->mMaxFrictionTorque = std::max(j.d.brake, 0.0f);
                made = s;
                break;
            }
            case JointDesc::Slider: {
                auto* s = new JPH::SliderConstraintSettings;
                s->mPoint2 = at(a, j.on_a.point);
                s->mPoint1 = at(b, j.on_b.point);
                s->mSliderAxis2 = a.turn * j.on_a.axis;
                s->mSliderAxis1 = b.turn * j.on_b.axis;
                s->mNormalAxis2 = a.turn * j.on_a.across;
                s->mNormalAxis1 = b.turn * j.on_b.across;
                if (j.d.limited) { s->mLimitsMin = std::min(j.d.least, 0.0f); s->mLimitsMax = std::max(j.d.most, 0.0f); }
                s->mMaxFrictionForce = std::max(j.d.brake, 0.0f);
                made = s;
                break;
            }
            case JointDesc::Spring: {
                auto* s = new JPH::DistanceConstraintSettings;
                s->mPoint2 = at(a, j.on_a.point);
                s->mPoint1 = at(b, j.on_b.point);
                s->mMinDistance = s->mMaxDistance = j.d.length;
                s->mLimitsSpringSettings = JPH::SpringSettings(JPH::ESpringMode::FrequencyAndDamping, std::max(j.d.swings, 0.0f), std::max(j.d.damping, 0.0f));
                made = s;
                break;
            }
            case JointDesc::Ball: {
                auto* s = new JPH::PointConstraintSettings;
                s->mPoint2 = at(a, j.on_a.point);
                s->mPoint1 = at(b, j.on_b.point);
                made = s;
                break;
            }
            default: {
                auto* s = new JPH::FixedConstraintSettings;
                s->mPoint2 = at(a, j.on_a.point);
                s->mPoint1 = at(b, j.on_b.point);
                s->mAxisX2 = a.turn * j.on_a.axis;
                s->mAxisY2 = a.turn * j.on_a.across;
                s->mAxisX1 = b.turn * j.on_b.axis;
                s->mAxisY1 = b.turn * j.on_b.across;
                made = s;
                break;
            }
        }
        {
            const JPH::BodyID ids[] = {JPH::BodyID(j.d.a), JPH::BodyID(j.d.b)};
            const bool world = j.d.b == kInvalidBody;
            JPH::BodyLockMultiWrite lock(system_.GetBodyLockInterface(), ids, world ? 1 : 2);
            JPH::Body* body_a = lock.GetBody(0);
            JPH::Body* body_b = world ? &JPH::Body::sFixedToWorld : lock.GetBody(1);
            if (!body_a || !body_b) return false;
            j.made = made->Create(*body_b, *body_a);
        }
        system_.AddConstraint(j.made);
        motor(j);
        return true;
    }
    void drop(Joint& j) {
        if (j.made) system_.RemoveConstraint(j.made);
        j.made = nullptr;
    }

    void motor(Joint& j) {
        const auto how = j.d.motor_force > 0.0f ? JPH::EMotorState::Velocity : JPH::EMotorState::Off;
        if (j.d.kind == JointDesc::Hinge) {
            auto* h = static_cast<JPH::HingeConstraint*>(j.made.GetPtr());
            h->GetMotorSettings().SetTorqueLimit(j.d.motor_force);
            h->SetTargetAngularVelocity(j.d.motor_speed);
            h->SetMotorState(how);
        } else if (j.d.kind == JointDesc::Slider) {
            auto* s = static_cast<JPH::SliderConstraint*>(j.made.GetPtr());
            s->GetMotorSettings().SetForceLimit(j.d.motor_force);
            s->SetTargetVelocity(j.d.motor_speed);
            s->SetMotorState(how);
        }
    }

    static float pull(const Joint& j) {
        const JPH::TwoBodyConstraint* c = j.made.GetPtr();
        switch (j.d.kind) {
            case JointDesc::Hinge:  return static_cast<const JPH::HingeConstraint*>(c)->GetTotalLambdaPosition().Length();
            case JointDesc::Ball:   return static_cast<const JPH::PointConstraint*>(c)->GetTotalLambdaPosition().Length();
            case JointDesc::Spring: return std::fabs(static_cast<const JPH::DistanceConstraint*>(c)->GetTotalLambdaPosition());
            case JointDesc::Slider: {
                const auto* s = static_cast<const JPH::SliderConstraint*>(c);
                const auto  across = s->GetTotalLambdaPosition();
                const float along = s->GetTotalLambdaPositionLimits();
                return std::sqrt(across[0] * across[0] + across[1] * across[1] + along * along);
            }
            default: return static_cast<const JPH::FixedConstraint*>(c)->GetTotalLambdaPosition().Length();
        }
    }

    void wake(const JointDesc& d) {
        auto& bodies = system_.GetBodyInterface();
        for (const BodyId id : {d.a, d.b})
            if (id != kInvalidBody && bodies.IsAdded(JPH::BodyID(id)) && bodies.GetMotionType(JPH::BodyID(id)) == JPH::EMotionType::Dynamic) bodies.ActivateBody(JPH::BodyID(id));
    }

    JPH::PhysicsSystem&    system_;
    JPH::Ref<Apart>        apart_;
    std::map<JointId, Joint> joints_;                       // in the order they were made, so a run repeats
    JointId                last_ = kNoJoint;
    std::vector<std::pair<JointId, float>> broken_;
};

}  // namespace schizo::physics
