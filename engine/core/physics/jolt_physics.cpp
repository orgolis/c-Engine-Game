// PhysicsWorld implementation over Jolt (Master Plan Stage 4). The only place
// Jolt headers appear — the engine-facing API (jolt_physics.h) is Jolt-free.

#include "profiler/profiler.h"
#include <string>   // the step as a zone (the tracking tool)
#include "jolt_physics.h"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Skeleton/Skeleton.h>
#include <atomic>
#include <unordered_map>
#include <Jolt/Geometry/IndexedTriangle.h>
#include <Jolt/Math/Float3.h>

#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>
#include <cstdint>

JPH_SUPPRESS_WARNINGS

namespace schizo::physics {

using namespace JPH;

namespace {
constexpr ObjectLayer     LAYER_STATIC   = 0;
constexpr ObjectLayer     LAYER_MOVING   = 1;
constexpr ObjectLayer     LAYER_RAGDOLL  = 2;   // limp bodies: the static world and each other only
constexpr uint            NUM_OBJ_LAYERS = 3;
const     BroadPhaseLayer BP_STATIC{0};
const     BroadPhaseLayer BP_MOVING{1};
constexpr uint            NUM_BP_LAYERS  = 2;

// Jolt's process-global state (allocator hooks + the type factory) is set up
// once, lazily, shared by every PhysicsWorld.
bool g_jolt_inited = false;
void ensure_jolt_globals() {
    if (g_jolt_inited) return;
    RegisterDefaultAllocator();
    Factory::sInstance = new Factory();
    RegisterTypes();
    g_jolt_inited = true;
}

EMotionType to_jph_motion(MotionType m) {
    switch (m) {
        case MotionType::Static:    return EMotionType::Static;
        case MotionType::Kinematic: return EMotionType::Kinematic;
        default:                    return EMotionType::Dynamic;
    }
}
// Single-precision build (DOUBLE_PRECISION OFF) so RVec3 == Vec3 — one overload
// covers both positions and velocities.
glm::vec3 to_glm(Vec3Arg v) { return glm::vec3(v.GetX(), v.GetY(), v.GetZ()); }
glm::quat to_glm(QuatArg q) { return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); }
}  // namespace

struct PhysicsWorld::Impl {
    std::unique_ptr<TempAllocatorImpl>   temp_alloc;
    std::unique_ptr<JobSystemThreadPool> jobs;
    // Layer config — referenced by PhysicsSystem, so these outlive it.
    BroadPhaseLayerInterfaceTable        bp_interface{ NUM_OBJ_LAYERS, NUM_BP_LAYERS };
    ObjectLayerPairFilterTable           obj_filter{ NUM_OBJ_LAYERS };
    std::unique_ptr<ObjectVsBroadPhaseLayerFilterTable> obj_vs_bp;
    PhysicsSystem                        system;
    std::vector<RefConst<Shape>>         shapes;   // keep shapes alive
    std::vector<Ref<CharacterVirtual>>   characters;
    std::vector<glm::vec2>               char_dims;  // per character: radius, cylinder height
    glm::vec3                            gravity{0.0f, -9.81f, 0.0f};
    size_t                               n_bodies = 0;
    std::unordered_map<uint32_t, Ref<Ragdoll>> ragdolls;   // after `system`: gone before it
    uint32_t                             next_ragdoll = 1;
    uint64_t                             serial = 0;
};

PhysicsWorld::PhysicsWorld() {
    // CRITICAL: Jolt's allocator + type factory must exist BEFORE any Jolt
    // object is constructed — Impl's members (BroadPhaseLayerInterfaceTable,
    // PhysicsSystem, …) allocate through Jolt's hooks at construction, so this
    // must run before make_unique<Impl>().
    ensure_jolt_globals();
    impl_ = std::make_unique<Impl>();
    static std::atomic<uint64_t> worlds{0};
    impl_->serial = ++worlds;
}
PhysicsWorld::~PhysicsWorld() {
    if (impl_)
        for (auto& [id, r] : impl_->ragdolls)
            if (r) r->RemoveFromPhysicsSystem();
}

bool PhysicsWorld::init(glm::vec3 gravity, uint32_t max_bodies) {
    Impl& m = *impl_;

    m.temp_alloc = std::make_unique<TempAllocatorImpl>(16 * 1024 * 1024);
    const int threads = std::max(1, (int)std::thread::hardware_concurrency() - 1);
    m.jobs = std::make_unique<JobSystemThreadPool>();
    // Jolt's workers named in traces (the tracking tool).
    m.jobs->SetThreadInitFunction([](int i) {
        gws::profile::set_thread_name(("physics worker " + std::to_string(i)).c_str());
    });
    m.jobs->Init(cMaxPhysicsJobs, cMaxPhysicsBarriers, threads);

    m.bp_interface.MapObjectToBroadPhaseLayer(LAYER_STATIC, BP_STATIC);
    m.bp_interface.MapObjectToBroadPhaseLayer(LAYER_MOVING, BP_MOVING);
    m.bp_interface.MapObjectToBroadPhaseLayer(LAYER_RAGDOLL, BP_MOVING);
    // Moving collides with everything; static-vs-static never collides; a ragdoll
    // with the static world and other ragdolls only (not with the character it
    // was -- its capsule is still there -- nor with crates it would launch).
    m.obj_filter.EnableCollision(LAYER_MOVING, LAYER_STATIC);
    m.obj_filter.EnableCollision(LAYER_MOVING, LAYER_MOVING);
    m.obj_filter.EnableCollision(LAYER_RAGDOLL, LAYER_STATIC);
    m.obj_filter.EnableCollision(LAYER_RAGDOLL, LAYER_RAGDOLL);
    m.obj_filter.DisableCollision(LAYER_RAGDOLL, LAYER_MOVING);
    m.obj_filter.DisableCollision(LAYER_STATIC, LAYER_STATIC);
    m.obj_vs_bp = std::make_unique<ObjectVsBroadPhaseLayerFilterTable>(
        m.bp_interface, NUM_BP_LAYERS, m.obj_filter, NUM_OBJ_LAYERS);

    m.system.Init(max_bodies, /*numBodyMutexes*/ 0, /*maxBodyPairs*/ 65536,
                  /*maxContactConstraints*/ 20480, m.bp_interface, *m.obj_vs_bp, m.obj_filter);
    m.system.SetGravity(Vec3(gravity.x, gravity.y, gravity.z));
    m.gravity = gravity;
    return true;
}

BodyId PhysicsWorld::add_body(const BodyDesc& d) {
    Impl& m = *impl_;

    ShapeSettings::ShapeResult res;
    switch (d.shape) {
        case ShapeType::Box:
            res = BoxShapeSettings(Vec3(d.half_extents.x, d.half_extents.y, d.half_extents.z)).Create();
            break;
        case ShapeType::Sphere:
            res = SphereShapeSettings(d.radius).Create();
            break;
        case ShapeType::Capsule:
            // Jolt capsule = cylinder (half-height) + two hemispheres (radius).
            res = CapsuleShapeSettings(0.5f * d.height, d.radius).Create();
            break;
        case ShapeType::Cylinder:
            res = CylinderShapeSettings(0.5f * d.height, d.radius).Create();
            break;
    }
    if (res.HasError()) return kInvalidBody;
    RefConst<Shape> shape = res.Get();
    m.shapes.push_back(shape);

    const bool is_static = (d.motion == MotionType::Static);
    const ObjectLayer layer = is_static ? LAYER_STATIC : LAYER_MOVING;
    BodyCreationSettings bcs(shape,
                             RVec3(d.position.x, d.position.y, d.position.z),
                             Quat(d.rotation.x, d.rotation.y, d.rotation.z, d.rotation.w),
                             to_jph_motion(d.motion), layer);
    bcs.mFriction    = d.friction;
    bcs.mRestitution = d.restitution;
    if (!is_static) {
        bcs.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
        bcs.mMassPropertiesOverride.mMass = d.mass;
    }

    BodyInterface& bi = m.system.GetBodyInterface();
    BodyID id = bi.CreateAndAddBody(bcs, is_static ? EActivation::DontActivate : EActivation::Activate);
    if (id.IsInvalid()) return kInvalidBody;
    ++m.n_bodies;
    return id.GetIndexAndSequenceNumber();
}

BodyId PhysicsWorld::add_mesh_body(const std::vector<glm::vec3>& tris,
                                   const glm::vec3& pos, const glm::quat& rot) {
    Impl& m = *impl_;
    if (tris.size() < 3) return kInvalidBody;
    VertexList          verts;
    IndexedTriangleList itris;
    verts.reserve(tris.size());
    itris.reserve(tris.size() / 3);
    for (size_t i = 0; i + 2 < tris.size(); i += 3) {
        const uint32 base = static_cast<uint32>(verts.size());
        verts.push_back(Float3(tris[i + 0].x, tris[i + 0].y, tris[i + 0].z));
        verts.push_back(Float3(tris[i + 1].x, tris[i + 1].y, tris[i + 1].z));
        verts.push_back(Float3(tris[i + 2].x, tris[i + 2].y, tris[i + 2].z));
        itris.push_back(IndexedTriangle(base, base + 1, base + 2, 0));
    }
    ShapeSettings::ShapeResult res = MeshShapeSettings(verts, itris).Create();
    if (res.HasError()) return kInvalidBody;
    m.shapes.push_back(res.Get());

    BodyCreationSettings bcs(res.Get(), RVec3(pos.x, pos.y, pos.z),
                             Quat(rot.x, rot.y, rot.z, rot.w), EMotionType::Static, LAYER_STATIC);
    BodyID id = m.system.GetBodyInterface().CreateAndAddBody(bcs, EActivation::DontActivate);
    if (id.IsInvalid()) return kInvalidBody;
    ++m.n_bodies;
    return id.GetIndexAndSequenceNumber();
}

BodyId PhysicsWorld::add_terrain_body(const TerrainGrid& g, const glm::vec3& center, BodyId* patch) {
    GWS_PROFILE_ZONE("physics.terrain_heightfield");
    Impl& m = *impl_;
    if (patch) *patch = kInvalidBody;
    if (g.res < 1 || !g.height) return kInvalidBody;
    const int   res  = g.res;
    const uint32 n   = static_cast<uint32>(res + 1);
    const float half = 0.5f * static_cast<float>(res) * g.cell;
    auto carved = [&](int x, int z) { return g.hole && x >= 0 && z >= 0 && x < res && z < res && g.hole(x, z); };
    // A vertex is in the field when no carved cell touches it.
    auto valid = [&](int ix, int iz) {
        return !(carved(ix - 1, iz - 1) || carved(ix, iz - 1) || carved(ix - 1, iz) || carved(ix, iz));
    };
    // Turned +90 degrees about Y, field sample (a, b) -- local (a*cell, h, b*cell)
    // -- lands at world (b*cell, -a*cell) + (-half, +half): terrain vertex
    // (ix = b, iz = res - a). Its quad diagonal (a,b)-(a+1,b+1) is then ours,
    // (x+1,z)-(x,z+1).
    std::vector<float> samples(static_cast<size_t>(n) * n);
    bool any_hole = false;
    for (int b = 0; b <= res; ++b)
        for (int a = 0; a <= res; ++a) {
            const int ix = b, iz = res - a;
            const bool ok = valid(ix, iz);
            any_hole = any_hole || !ok;
            samples[static_cast<size_t>(b) * n + a] = ok ? g.height(ix, iz) : HeightFieldShapeConstants::cNoCollisionValue;
        }
    HeightFieldShapeSettings hs(samples.data(), Vec3::sZero(), Vec3(g.cell, g.height_scale, g.cell), n);
    if (g.height_scale > 0.0f)
        hs.mBitsPerSample = hs.CalculateBitsPerSampleForError(g.max_error / g.height_scale);
    ShapeSettings::ShapeResult r = hs.Create();
    if (r.HasError()) return kInvalidBody;
    m.shapes.push_back(r.Get());
    const Quat rot = Quat::sRotation(Vec3::sAxisY(), 0.5f * JPH_PI);
    BodyCreationSettings bcs(r.Get(), RVec3(center.x - half, center.y, center.z + half), rot,
                             EMotionType::Static, LAYER_STATIC);
    BodyID id = m.system.GetBodyInterface().CreateAndAddBody(bcs, EActivation::DontActivate);
    if (id.IsInvalid()) return kInvalidBody;
    ++m.n_bodies;
    // What the per-sample holes took that is not carved: the uncarved cells
    // with a corner out of the field -- and one ring of cells round them, so
    // that no edge between the field and the patch is a seam a ray (or a
    // fast contact) can slip through: the patch's outer edges lie inside the
    // field, where it is whole. The ring overlaps the field (the same
    // triangles, within its compression error).
    if (any_hole) {
        std::vector<uint8_t> want(static_cast<size_t>(res) * res, 0);
        for (int z = 0; z < res; ++z)
            for (int x = 0; x < res; ++x) {
                if (carved(x, z)) continue;
                if (valid(x, z) && valid(x + 1, z) && valid(x, z + 1) && valid(x + 1, z + 1)) continue;
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int cx = x + dx, cz = z + dz;
                        if (cx >= 0 && cz >= 0 && cx < res && cz < res && !carved(cx, cz))
                            want[static_cast<size_t>(cz) * res + cx] = 1;
                    }
            }
        std::vector<glm::vec3> tris;
        auto vert = [&](int ix, int iz) {
            return glm::vec3(-half + ix * g.cell, g.height(ix, iz) * g.height_scale, -half + iz * g.cell);
        };
        for (int z = 0; z < res; ++z)
            for (int x = 0; x < res; ++x) {
                if (!want[static_cast<size_t>(z) * res + x]) continue;
                tris.push_back(vert(x, z));     tris.push_back(vert(x, z + 1)); tris.push_back(vert(x + 1, z));
                tris.push_back(vert(x + 1, z)); tris.push_back(vert(x, z + 1)); tris.push_back(vert(x + 1, z + 1));
            }
        if (!tris.empty()) {
            const BodyId p = add_mesh_body(tris, center);
            if (patch) *patch = p;
        }
    }
    return id.GetIndexAndSequenceNumber();
}

BodyId PhysicsWorld::add_convex_body(const std::vector<glm::vec3>& points, const BodyDesc& d) {
    Impl& m = *impl_;
    if (points.size() < 4) return kInvalidBody;   // need a non-degenerate 3D hull
    Array<Vec3> pts;
    pts.reserve(points.size());
    for (const glm::vec3& p : points) pts.push_back(Vec3(p.x, p.y, p.z));

    ShapeSettings::ShapeResult res = ConvexHullShapeSettings(pts).Create();
    if (res.HasError()) return kInvalidBody;
    m.shapes.push_back(res.Get());

    const bool is_static = (d.motion == MotionType::Static);
    const ObjectLayer layer = is_static ? LAYER_STATIC : LAYER_MOVING;
    BodyCreationSettings bcs(res.Get(),
                             RVec3(d.position.x, d.position.y, d.position.z),
                             Quat(d.rotation.x, d.rotation.y, d.rotation.z, d.rotation.w),
                             to_jph_motion(d.motion), layer);
    bcs.mFriction    = d.friction;
    bcs.mRestitution = d.restitution;
    if (!is_static) {
        bcs.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
        bcs.mMassPropertiesOverride.mMass = d.mass;
    }
    BodyID id = m.system.GetBodyInterface().CreateAndAddBody(
        bcs, is_static ? EActivation::DontActivate : EActivation::Activate);
    if (id.IsInvalid()) return kInvalidBody;
    ++m.n_bodies;
    return id.GetIndexAndSequenceNumber();
}

void PhysicsWorld::remove_body(BodyId id) {
    if (id == kInvalidBody) return;
    BodyInterface& bi = impl_->system.GetBodyInterface();
    BodyID bid(id);
    bi.RemoveBody(bid);
    bi.DestroyBody(bid);
    if (impl_->n_bodies) --impl_->n_bodies;
}

void PhysicsWorld::step(float dt, int collision_steps) {
    GWS_PROFILE_ZONE("physics.step");
    impl_->system.Update(dt, collision_steps, impl_->temp_alloc.get(), impl_->jobs.get());
}

BodyState PhysicsWorld::get_state(BodyId id) const {
    BodyState s;
    if (id == kInvalidBody) return s;
    const BodyInterface& bi = impl_->system.GetBodyInterface();
    BodyID bid(id);
    s.position        = to_glm(bi.GetPosition(bid));
    s.rotation        = to_glm(bi.GetRotation(bid));
    s.linear_velocity = to_glm(bi.GetLinearVelocity(bid));
    return s;
}

void PhysicsWorld::set_transform(BodyId id, const glm::vec3& pos, const glm::quat& rot) {
    if (id == kInvalidBody) return;
    impl_->system.GetBodyInterface().SetPositionAndRotation(
        BodyID(id), RVec3(pos.x, pos.y, pos.z), Quat(rot.x, rot.y, rot.z, rot.w),
        EActivation::Activate);
}

void PhysicsWorld::translate_world(const glm::vec3& d) {
    if (d == glm::vec3(0.0f)) return;
    const RVec3 off(d.x, d.y, d.z);

    BodyIDVector ids;
    impl_->system.GetBodies(ids);
    BodyInterface& bi = impl_->system.GetBodyInterface();
    for (const BodyID& id : ids)
        bi.SetPosition(id, bi.GetPosition(id) + off, EActivation::DontActivate);

    // CharacterVirtual is not a body and is not in that list -- the player
    // would be the one thing left behind.
    for (Ref<CharacterVirtual>& c : impl_->characters)
        if (c) c->SetPosition(c->GetPosition() + off);
}

void PhysicsWorld::move_kinematic(BodyId id, const glm::vec3& pos, const glm::quat& rot, float dt) {
    if (id == kInvalidBody || dt <= 0.0f) return;
    impl_->system.GetBodyInterface().MoveKinematic(
        BodyID(id), RVec3(pos.x, pos.y, pos.z), Quat(rot.x, rot.y, rot.z, rot.w), dt);
}

void PhysicsWorld::set_linear_velocity(BodyId id, const glm::vec3& v) {
    if (id == kInvalidBody) return;
    impl_->system.GetBodyInterface().SetLinearVelocity(BodyID(id), Vec3(v.x, v.y, v.z));
}

glm::vec3 PhysicsWorld::get_linear_velocity(BodyId id) const {
    if (id == kInvalidBody) return glm::vec3(0.0f);
    return to_glm(impl_->system.GetBodyInterface().GetLinearVelocity(BodyID(id)));
}

void PhysicsWorld::add_impulse(BodyId id, const glm::vec3& impulse) {
    if (id == kInvalidBody) return;
    impl_->system.GetBodyInterface().AddImpulse(
        BodyID(id), Vec3(impulse.x, impulse.y, impulse.z));
}

RayHit PhysicsWorld::raycast(const glm::vec3& origin, const glm::vec3& direction,
                             float max_distance, const std::vector<BodyId>& ignore) const {
    return raycast_filtered(origin, direction, max_distance, false, ignore);
}

RayHit PhysicsWorld::raycast_static(const glm::vec3& origin, const glm::vec3& direction,
                                    float max_distance) const {
    return raycast_filtered(origin, direction, max_distance, true);
}

RayHit PhysicsWorld::raycast_filtered(const glm::vec3& origin, const glm::vec3& direction,
                                      float max_distance, bool static_only, const std::vector<BodyId>& ignore) const {
    RayHit out;
    const float len = glm::length(direction);
    if (len < 1e-6f || max_distance <= 0.0f) return out;
    const glm::vec3 dir = direction / len;                 // unit
    const Vec3 seg(dir.x * max_distance, dir.y * max_distance, dir.z * max_distance);

    // RRayCast = origin + the full segment vector; result fraction is along it.
    RRayCast ray(RVec3(origin.x, origin.y, origin.z), seg);
    RayCastResult result;
    const SpecifiedBroadPhaseLayerFilter bp_static(BP_STATIC);
    const SpecifiedObjectLayerFilter obj_static(LAYER_STATIC);
    const auto& query = impl_->system.GetNarrowPhaseQuery();
    bool any;
    if (ignore.empty()) {
        any = static_only ? query.CastRay(ray, result, bp_static, obj_static) : query.CastRay(ray, result);
    } else {
        IgnoreMultipleBodiesFilter filter;
        for (auto id : ignore) filter.IgnoreBody(BodyID(id));
        any = query.CastRay(ray, result, {}, {}, filter);
    }
    if (any) {
        out.hit      = true;
        out.distance = result.mFraction * max_distance;
        out.position = origin + dir * out.distance;
        out.body     = static_cast<BodyId>(result.mBodyID.GetIndexAndSequenceNumber());
        BodyLockRead lock(impl_->system.GetBodyLockInterface(), result.mBodyID);
        if (lock.Succeeded()) {
            const Vec3 n = lock.GetBody().GetWorldSpaceSurfaceNormal(
                result.mSubShapeID2, ray.GetPointOnRay(result.mFraction));
            out.normal = glm::vec3(n.GetX(), n.GetY(), n.GetZ());
        }
    }
    return out;
}

// --- Character controller ---

CharacterId PhysicsWorld::add_character(const CharacterDesc& d) {
    Impl& m = *impl_;
    ShapeSettings::ShapeResult res = CapsuleShapeSettings(0.5f * d.height, d.radius).Create();
    if (res.HasError()) return kInvalidBody;
    m.shapes.push_back(res.Get());

    CharacterVirtualSettings cs;
    cs.mShape         = res.Get();
    cs.mMaxSlopeAngle = DegreesToRadians(d.max_slope_deg);
    cs.mUp            = Vec3::sAxisY();
    Ref<CharacterVirtual> ch = new CharacterVirtual(
        &cs, RVec3(d.position.x, d.position.y, d.position.z), Quat::sIdentity(), &m.system);
    m.characters.push_back(ch);
    m.char_dims.push_back(glm::vec2(d.radius, d.height));
    return static_cast<CharacterId>(m.characters.size() - 1);
}

void PhysicsWorld::update_character(CharacterId id, const glm::vec3& velocity, float dt) {
    Impl& m = *impl_;
    if (id >= m.characters.size()) return;
    CharacterVirtual* ch = m.characters[id];
    // Caller owns the full velocity (gravity + jump in .y); we just move it and
    // resolve collisions (collide-and-slide + stair-step + stick-to-floor).
    ch->SetLinearVelocity(Vec3(velocity.x, velocity.y, velocity.z));
    CharacterVirtual::ExtendedUpdateSettings settings;
    ch->ExtendedUpdate(dt, Vec3(m.gravity.x, m.gravity.y, m.gravity.z), settings,
                       m.system.GetDefaultBroadPhaseLayerFilter(LAYER_MOVING),
                       m.system.GetDefaultLayerFilter(LAYER_MOVING),
                       BodyFilter{}, ShapeFilter{}, *m.temp_alloc);
}

void PhysicsWorld::set_character_position(CharacterId id, const glm::vec3& pos) {
    if (id >= impl_->characters.size()) return;
    impl_->characters[id]->SetPosition(RVec3(pos.x, pos.y, pos.z));
}

glm::vec3 PhysicsWorld::character_position(CharacterId id) const {
    if (id >= impl_->characters.size()) return glm::vec3(0.0f);
    return to_glm(impl_->characters[id]->GetPosition());
}

bool PhysicsWorld::character_on_ground(CharacterId id) const {
    if (id >= impl_->characters.size()) return false;
    return impl_->characters[id]->GetGroundState() == CharacterBase::EGroundState::OnGround;
}

glm::vec3 PhysicsWorld::character_ground_normal(CharacterId id) const {
    if (id >= impl_->characters.size()) return glm::vec3(0.0f, 1.0f, 0.0f);
    const CharacterVirtual* ch = impl_->characters[id];
    if (ch->GetGroundState() == CharacterBase::EGroundState::InAir) return glm::vec3(0.0f, 1.0f, 0.0f);
    const Vec3 n = ch->GetGroundNormal();
    return glm::vec3(n.GetX(), n.GetY(), n.GetZ());
}

float PhysicsWorld::character_height(CharacterId id) const {
    return id < impl_->char_dims.size() ? impl_->char_dims[id].y : 0.0f;
}

bool PhysicsWorld::set_character_height(CharacterId id, float cylinder_height) {
    Impl& m = *impl_;
    if (id >= m.characters.size() || cylinder_height < 0.01f) return false;
    const float old_h = m.char_dims[id].y;
    if (std::abs(cylinder_height - old_h) < 1e-4f) return true;
    ShapeSettings::ShapeResult res = CapsuleShapeSettings(0.5f * cylinder_height, m.char_dims[id].x).Create();
    if (res.HasError()) return false;
    CharacterVirtual* ch = m.characters[id];
    // The capsule is centred on the character's position: move the centre by
    // half the change so the feet stay on the ground.
    const RVec3 old_pos = ch->GetPosition();
    ch->SetPosition(old_pos + Vec3(0.0f, 0.5f * (cylinder_height - old_h), 0.0f));
    const float slop = 1.5f * m.system.GetPhysicsSettings().mPenetrationSlop;
    if (!ch->SetShape(res.Get(), slop,
                      m.system.GetDefaultBroadPhaseLayerFilter(LAYER_MOVING),
                      m.system.GetDefaultLayerFilter(LAYER_MOVING),
                      BodyFilter{}, ShapeFilter{}, *m.temp_alloc)) {
        ch->SetPosition(old_pos);
        return false;
    }
    m.char_dims[id].y = cylinder_height;
    return true;
}

size_t PhysicsWorld::body_count() const { return impl_->n_bodies; }


// --- Ragdolls ---

namespace {
Vec3 to_jph(const glm::vec3& v) { return Vec3(v.x, v.y, v.z); }
Quat to_jph(const glm::quat& q) { return Quat(q.x, q.y, q.z, q.w); }
// Any unit vector square to `a`.
glm::vec3 square_to(const glm::vec3& a) {
    const glm::vec3 t = std::abs(a.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    return glm::normalize(glm::cross(a, t));
}
}  // namespace

RagdollId PhysicsWorld::add_ragdoll(const std::vector<RagdollPart>& parts, const glm::vec3& velocity) {
    Impl& m = *impl_;
    if (parts.empty() || parts.size() > 64) return 0;
    Ref<RagdollSettings> settings = new RagdollSettings;
    settings->mSkeleton = new JPH::Skeleton;
    settings->mParts.resize(parts.size());
    for (size_t i = 0; i < parts.size(); ++i) {
        const RagdollPart& p = parts[i];
        if (p.parent >= static_cast<int>(i)) return 0;   // parents first
        settings->mSkeleton->AddJoint("part" + std::to_string(i), p.parent);
        // The capsule from the pivot to the tip, in the part's own frame (the bone's).
        const glm::quat q = glm::normalize(p.rotation);
        glm::vec3 local = glm::inverse(q) * (p.tip - p.joint);
        float len = glm::length(local);
        if (len < 1e-3f) { local = glm::vec3(0.0f, 1.0f, 0.0f) * (p.radius * 2.0f); len = glm::length(local); }
        const float half = std::max(0.005f, 0.5f * len - p.radius * 0.5f);
        const glm::vec3 dir = local / len;
        const glm::vec3 y(0.0f, 1.0f, 0.0f);
        const float cosine = glm::dot(y, dir);   // the shortest turn from +Y onto the capsule's line
        const glm::quat along = cosine < -0.9999f ? glm::angleAxis(3.14159265f, glm::vec3(1.0f, 0.0f, 0.0f))
                                                  : glm::normalize(glm::quat(1.0f + cosine, glm::cross(y, dir)));
        RotatedTranslatedShapeSettings shape(to_jph(local * 0.5f), to_jph(along), new CapsuleShapeSettings(half, p.radius));
        auto made = shape.Create();
        if (made.HasError()) return 0;
        RagdollSettings::Part& part = settings->mParts[i];
        part.SetShape(made.Get());
        part.mPosition = RVec3(p.joint.x, p.joint.y, p.joint.z);
        part.mRotation = to_jph(q);
        part.mMotionType = EMotionType::Dynamic;
        part.mObjectLayer = LAYER_RAGDOLL;
        part.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
        part.mMassPropertiesOverride.mMass = std::max(0.5f, p.mass);
        part.mLinearDamping = 0.1f;
        part.mAngularDamping = 0.6f;
        part.mFriction = 0.8f;
        part.mRestitution = 0.0f;
        if (p.parent < 0) continue;
        const RVec3 pivot(p.joint.x, p.joint.y, p.joint.z);
        if (p.hinge) {
            const glm::vec3 axis = glm::normalize(p.hinge_axis);
            Ref<HingeConstraintSettings> h = new HingeConstraintSettings;
            h->mSpace = EConstraintSpace::WorldSpace;
            h->mPoint1 = h->mPoint2 = pivot;
            h->mHingeAxis1 = h->mHingeAxis2 = to_jph(axis);
            h->mNormalAxis1 = h->mNormalAxis2 = to_jph(square_to(axis));
            h->mLimitsMin = std::min(p.hinge_min, 0.0f);
            h->mLimitsMax = std::max(p.hinge_max, 0.0f);
            part.mToParent = h;
        } else {
            glm::vec3 twist = p.tip - p.joint;
            twist = glm::length(twist) > 1e-4f ? glm::normalize(twist) : q * glm::vec3(0.0f, 1.0f, 0.0f);
            Ref<SwingTwistConstraintSettings> c = new SwingTwistConstraintSettings;
            c->mSpace = EConstraintSpace::WorldSpace;
            c->mPosition1 = c->mPosition2 = pivot;
            c->mTwistAxis1 = c->mTwistAxis2 = to_jph(twist);
            c->mPlaneAxis1 = c->mPlaneAxis2 = to_jph(square_to(twist));
            c->mNormalHalfConeAngle = c->mPlaneHalfConeAngle = std::clamp(p.cone, 0.0f, 3.0f);
            c->mTwistMinAngle = -std::clamp(p.twist, 0.0f, 3.0f);
            c->mTwistMaxAngle = std::clamp(p.twist, 0.0f, 3.0f);
            part.mToParent = c;
        }
    }
    settings->Stabilize();
    settings->DisableParentChildCollisions();
    settings->CalculateBodyIndexToConstraintIndex();
    const uint32_t id = m.next_ragdoll++;
    Ref<Ragdoll> r = settings->CreateRagdoll(static_cast<CollisionGroup::GroupID>(id), 0, &m.system);
    if (!r) return 0;
    r->AddToPhysicsSystem(EActivation::Activate);
    r->SetLinearVelocity(to_jph(velocity));
    m.ragdolls[id] = r;
    return id;
}

void PhysicsWorld::ragdoll_impulse(RagdollId id, int part, const glm::vec3& impulse) {
    auto it = impl_->ragdolls.find(id);
    if (it == impl_->ragdolls.end() || part < 0 || part >= static_cast<int>(it->second->GetBodyCount())) return;
    impl_->system.GetBodyInterface().AddImpulse(it->second->GetBodyID(part), to_jph(impulse));
}

bool PhysicsWorld::ragdoll_pose(RagdollId id, std::vector<glm::vec3>& positions, std::vector<glm::quat>& rotations) const {
    auto it = impl_->ragdolls.find(id);
    if (it == impl_->ragdolls.end()) return false;
    const auto& r = it->second;
    const size_t n = r->GetBodyCount();
    positions.resize(n);
    rotations.resize(n);
    const BodyInterface& bi = impl_->system.GetBodyInterface();
    for (size_t i = 0; i < n; ++i) {
        RVec3 pos;
        Quat rot;
        bi.GetPositionAndRotation(r->GetBodyID(static_cast<int>(i)), pos, rot);
        positions[i] = glm::vec3(static_cast<float>(pos.GetX()), static_cast<float>(pos.GetY()), static_cast<float>(pos.GetZ()));
        rotations[i] = glm::quat(rot.GetW(), rot.GetX(), rot.GetY(), rot.GetZ());
    }
    return true;
}

bool PhysicsWorld::ragdoll_asleep(RagdollId id) const {
    auto it = impl_->ragdolls.find(id);
    if (it == impl_->ragdolls.end()) return true;
    return !it->second->IsActive();
}

void PhysicsWorld::remove_ragdoll(RagdollId id) {
    auto it = impl_->ragdolls.find(id);
    if (it == impl_->ragdolls.end()) return;
    it->second->RemoveFromPhysicsSystem();
    impl_->ragdolls.erase(it);
}

size_t PhysicsWorld::ragdoll_count() const { return impl_->ragdolls.size(); }
uint64_t PhysicsWorld::instance_serial() const { return impl_->serial; }

}  // namespace schizo::physics
