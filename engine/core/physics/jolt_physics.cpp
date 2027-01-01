// PhysicsWorld implementation over Jolt (Master Plan Stage 4). The only place
// Jolt headers appear — the engine-facing API (jolt_physics.h) is Jolt-free.

#include "profiler/profiler.h"
#include <string>   // the step as a zone (the tracking tool)
#include "jolt_physics.h"
#include "joint_set.h"
#include "contact_watch.h"
#include "shape_cache.h"

#include <spdlog/spdlog.h>

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/StreamIn.h>
#include <Jolt/Core/StreamOut.h>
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
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Skeleton/Skeleton.h>
#include <atomic>
#include <unordered_map>
#include <Jolt/Geometry/IndexedTriangle.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Math/Float3.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>

JPH_SUPPRESS_WARNINGS

namespace schizo::physics {

using namespace JPH;

namespace {
constexpr ObjectLayer     LAYER_STATIC   = 0;
constexpr ObjectLayer     LAYER_MOVING   = 1;
constexpr ObjectLayer     LAYER_RAGDOLL  = 2;   // limp bodies: the static world and each other only
constexpr ObjectLayer     LAYER_SENSOR   = 3;   // triggers: nothing touches them
constexpr uint            NUM_OBJ_LAYERS = 4;
const     BroadPhaseLayer BP_STATIC{0};
const     BroadPhaseLayer BP_MOVING{1};
constexpr uint            NUM_BP_LAYERS  = 2;

// Jolt's process-global state (allocator hooks + the type factory) is set up
// once, lazily, shared by every PhysicsWorld.
// (From any thread: shapes are also prepared on a background worker.)
void ensure_jolt_globals() {
    static std::once_flag once;
    std::call_once(once, [] {
        RegisterDefaultAllocator();
        Factory::sInstance = new Factory();
        RegisterTypes();
    });
}

// Finished shapes, kept by what they were made of. A shape never changes once
// built and is counted by reference, so worlds share it: entering Play again
// (or for the first time, prepared while editing) places the terrain instead
// of compressing it anew (75 ms at 1024x1024).
struct KeptShapes {
    RefConst<Shape> shape;      // the field, the mesh, the hull
    RefConst<Shape> patch;      // a terrain's hole patch
};
class ShapeStore {
public:
    static ShapeStore& get() { static ShapeStore* s = new ShapeStore(); return *s; }   // never destroyed: Jolt's allocator outlives it
    KeptShapes find_or_build(const ContentHash& key, const std::function<KeptShapes()>& build) {
        {
            std::lock_guard<std::mutex> lk(m_);
            if (const auto e = entries_.find(key); e != entries_.end()) { e->second.used = ++clock_; return e->second.shapes; }
        }
        KeptShapes s = build();   // outside the lock: two threads building the same one is only wasted work
        if (!s.shape) return s;
        return keep(key, s);
    }
    KeptShapes keep(const ContentHash& key, const KeptShapes& s) {
        size_t bytes = s.shape->GetStats().mSizeBytes + (s.patch ? s.patch->GetStats().mSizeBytes : 0);
        std::lock_guard<std::mutex> lk(m_);
        const auto [mine, first] = entries_.try_emplace(key, Entry{s, bytes, ++clock_});
        if (!first) { mine->second.used = clock_; return mine->second.shapes; }
        bytes_ += bytes;
        while (entries_.size() > 1 && (entries_.size() > kMaxShapes || bytes_ > kMaxBytes)) {   // the longest unused goes
            const auto old = std::min_element(entries_.begin(), entries_.end(), [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
            bytes_ -= old->second.bytes;
            entries_.erase(old);
        }
        return s;
    }
    void clear() {
        std::lock_guard<std::mutex> lk(m_);
        entries_.clear();
        bytes_ = 0;
    }
private:
    static constexpr size_t kMaxShapes = 1024, kMaxBytes = 256u * 1024 * 1024;
    struct Entry { KeptShapes shapes; size_t bytes; uint64_t used; };
    struct Slot { size_t operator()(const ContentHash& k) const { return static_cast<size_t>(k.a); } };
    std::mutex m_;
    std::unordered_map<ContentHash, Entry, Slot> entries_;
    size_t bytes_ = 0;
    uint64_t clock_ = 0;
};

// A mesh shape as bytes, the way Jolt itself writes it down, and back again.
class BytesOut final : public StreamOut {
public:
    std::vector<unsigned char> bytes;
    void WriteBytes(const void* data, size_t n) override {
        const auto* p = static_cast<const unsigned char*>(data);
        bytes.insert(bytes.end(), p, p + n);
    }
    bool IsFailed() const override { return false; }
};
class BytesIn final : public StreamIn {
public:
    explicit BytesIn(const std::vector<unsigned char>& bytes) : bytes_(bytes) {}
    void ReadBytes(void* out, size_t n) override {
        if (n > bytes_.size() - at_) { past_ = true; std::memset(out, 0, n); return; }
        if (n) std::memcpy(out, bytes_.data() + at_, n);
        at_ += n;
    }
    bool IsEOF() const override { return past_; }
    bool IsFailed() const override { return past_; }
    bool all_read() const { return !past_ && at_ == bytes_.size(); }
private:
    const std::vector<unsigned char>& bytes_;
    size_t at_ = 0;
    bool   past_ = false;
};

// What a kept mesh shape depends on besides its triangles: Jolt, how Jolt is compiled, and
// what it is told. Whoever changes cook_mesh() in a way that these numbers do not show counts kRecipe up.
uint64_t mesh_version() {
    constexpr uint32_t kRecipe = 1;
    const MeshShapeSettings s;
    ContentHash h;
    h.value(kRecipe);
    h.value(static_cast<uint64_t>(JPH_VERSION_ID));
    h.value(static_cast<uint32_t>(s.mMaxTrianglesPerLeaf));
    h.value(s.mActiveEdgeCosThresholdAngle);
    h.value(static_cast<uint32_t>(s.mPerTriangleUserData));
    h.value(static_cast<uint32_t>(s.mBuildQuality));
    return h.a;
}

RefConst<Shape> cook_mesh(const std::vector<glm::vec3>& tris) {
    GWS_PROFILE_ZONE("physics.cook_mesh");
    // Made from a list of triangles, Jolt takes corners at the same place for one, and so
    // knows which triangles lie side by side. With corners of their own every edge of a
    // flat floor was the rim of something, and a person walking over it bobbed and was braked.
    auto corner = [&](size_t i) { return Float3(tris[i].x, tris[i].y, tris[i].z); };
    TriangleList list;
    list.reserve(tris.size() / 3);
    for (size_t i = 0; i + 2 < tris.size(); i += 3) list.push_back(Triangle(corner(i), corner(i + 1), corner(i + 2)));
    ShapeSettings::ShapeResult res = MeshShapeSettings(list).Create();
    return res.HasError() ? RefConst<Shape>() : RefConst<Shape>(res.Get());
}

RefConst<Shape> mesh_from_disk(const ContentHash& key) {
    GWS_PROFILE_ZONE("physics.mesh_from_disk");
    const std::vector<unsigned char> bytes = collider_cache().load(key, mesh_version());   // checked: Jolt believes what it reads
    if (bytes.empty()) return nullptr;
    BytesIn in(bytes);
    const ShapeSettings::ShapeResult res = Shape::sRestoreFromBinaryState(in);
    if (res.HasError() || !in.all_read() || res.Get()->GetSubType() != EShapeSubType::Mesh) return nullptr;
    return res.Get();
}

ContentHash mesh_key(const std::vector<glm::vec3>& tris) {
    ContentHash key;
    key.value(uint32_t(1));
    key.add(tris.data(), tris.size() * sizeof(glm::vec3));
    return key;
}

void mesh_to_disk(const ContentHash& key, const RefConst<Shape>& shape) {
    GWS_PROFILE_ZONE("physics.mesh_to_disk");
    BytesOut bytes;
    shape->SaveBinaryState(bytes);      // (it has no parts and no materials: this is all of it)
    collider_cache().save(key, mesh_version(), bytes.bytes);
}

// `on_disk`: for what comes from a model file. A terrain's hole patch is another one after
// every stroke of the brush. `to_disk`: see make_model_shape().
RefConst<Shape> mesh_shape(const std::vector<glm::vec3>& tris, const ContentHash& key, bool on_disk, std::function<void()>* to_disk = nullptr) {
    ensure_jolt_globals();
    return ShapeStore::get().find_or_build(key, [&] {
        const bool keep = on_disk && tris.size() >= PhysicsWorld::kWorthAFile && collider_cache().on();
        KeptShapes out;
        if (keep) out.shape = mesh_from_disk(key);
        if (out.shape) return out;
        out.shape = cook_mesh(tris);
        if (keep && out.shape) {
            if (to_disk) *to_disk = [key, shape = out.shape] { mesh_to_disk(key, shape); };
            else         mesh_to_disk(key, out.shape);
        }
        return out;
    }).shape;
}

RefConst<Shape> convex_shape(const std::vector<glm::vec3>& points) {
    ensure_jolt_globals();
    ContentHash key;
    key.value(uint32_t(2));
    key.add(points.data(), points.size() * sizeof(glm::vec3));
    return ShapeStore::get().find_or_build(key, [&] {
        Array<Vec3> pts;
        pts.reserve(points.size());
        for (const glm::vec3& p : points) pts.push_back(Vec3(p.x, p.y, p.z));
        ShapeSettings::ShapeResult res = ConvexHullShapeSettings(pts).Create();
        KeptShapes out;
        if (!res.HasError()) out.shape = res.Get();
        return out;
    }).shape;
}

KeptShapes terrain_shapes(const PhysicsWorld::TerrainGrid& g);

EMotionType to_jph_motion(MotionType m) {
    switch (m) {
        case MotionType::Static:    return EMotionType::Static;
        case MotionType::Kinematic: return EMotionType::Kinematic;
        default:                    return EMotionType::Dynamic;
    }
}
// Rays go through triggers.
struct NoSensors final : ObjectLayerFilter {
    bool ShouldCollide(ObjectLayer layer) const override { return layer != LAYER_SENSOR; }
};
// Single-precision build (DOUBLE_PRECISION OFF) so RVec3 == Vec3 — one overload
// covers both positions and velocities.
glm::vec3 to_glm(Vec3Arg v) { return glm::vec3(v.GetX(), v.GetY(), v.GetZ()); }
glm::quat to_glm(QuatArg q) { return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); }
}  // namespace

struct PhysicsWorld::ModelShape {
    RefConst<Shape> shape;
    RefConst<Shape> patch;      // a terrain's: what goes round its holes
};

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
    size_t                               refused = 0;      // found no room
    EPhysicsUpdateError                  too_much = EPhysicsUpdateError::None;   // what the log has already told
    std::unordered_map<uint32_t, Ref<Ragdoll>> ragdolls;   // after `system`: gone before it
    uint32_t                             next_ragdoll = 1;
    uint64_t                             serial = 0;
    std::unique_ptr<ContactWatch>        contacts;   // once a body asked for them
    std::unique_ptr<JointSet>            joints;     // once there is one
    bool                                 adding = false;   // begin_adding()
    BodyIDVector                         added;            // made since, not in the world yet
    struct Held { Vec3 linear, angular; float mass; };
    std::unordered_map<BodyId, Held>     held;             // what they go on with

    BodyId add(const RefConst<Shape>& shape, const BodyDesc& d, MotionType motion) {
        shapes.push_back(shape);
        const bool is_static = motion == MotionType::Static;
        BodyCreationSettings bcs(shape, RVec3(d.position.x, d.position.y, d.position.z),
                                 Quat(d.rotation.x, d.rotation.y, d.rotation.z, d.rotation.w), to_jph_motion(motion),
                                 d.sensor ? LAYER_SENSOR : is_static ? LAYER_STATIC : LAYER_MOVING);
        bcs.mFriction    = d.friction;
        bcs.mRestitution = d.restitution;
        bcs.mIsSensor    = d.sensor;
        bcs.mEnhancedInternalEdgeRemoval = shape->MustBeStatic();   // triangles, in any size: as in add_terrain_body
        if (!is_static) {
            bcs.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
            bcs.mMassPropertiesOverride.mMass = d.mass;
        }
        return place(bcs, is_static ? EActivation::DontActivate : EActivation::Activate);
    }
    BodyId place(const BodyCreationSettings& bcs, EActivation activation) {
        BodyInterface& bi = system.GetBodyInterface();
        BodyID id;
        if (adding && activation == EActivation::DontActivate) {
            if (const Body* body = bi.CreateBody(bcs)) added.push_back(id = body->GetID());
        } else {
            id = bi.CreateAndAddBody(bcs, activation);
        }
        if (id.IsInvalid()) {      // the only reason there is
            if (refused++ == 0)
                spdlog::error("[physics] no room for another body: this world was made for {}. Nothing collides with what comes from here on.", system.GetMaxBodies());
            return kInvalidBody;
        }
        ++n_bodies;
        return id.GetIndexAndSequenceNumber();
    }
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
    m.bp_interface.MapObjectToBroadPhaseLayer(LAYER_SENSOR, BP_STATIC);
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
    return impl_->add(res.Get(), d, d.motion);
}

size_t PhysicsWorld::refused() const { return impl_->refused; }

void PhysicsWorld::optimize() {
    GWS_PROFILE_ZONE("physics.optimize");
    impl_->system.OptimizeBroadPhase();
}

BodyId PhysicsWorld::add_mesh_body(const std::vector<glm::vec3>& tris, const BodyDesc& d) {
    return add_model_body(make_model_shape(tris), glm::vec3(1.0f), d);
}

void PhysicsWorld::begin_adding() { impl_->adding = true; }

void PhysicsWorld::finish_adding() {
    Impl& m = *impl_;
    m.adding = false;
    if (m.added.empty()) return;
    BodyInterface& bi = m.system.GetBodyInterface();
    const int n = static_cast<int>(m.added.size());
    const BodyInterface::AddState state = bi.AddBodiesPrepare(m.added.data(), n);
    bi.AddBodiesFinalize(m.added.data(), n, state, EActivation::DontActivate);
    m.added.clear();
}

void PhysicsWorld::hold(BodyId id) {
    BodyInterface& bi = impl_->system.GetBodyInterface();
    const BodyID body(id);
    if (id == kInvalidBody || held(id) || bi.GetMotionType(body) != EMotionType::Dynamic) return;
    Impl::Held keep{Vec3::sZero(), Vec3::sZero(), 0.0f};
    bi.GetLinearAndAngularVelocity(body, keep.linear, keep.angular);
    {
        BodyLockRead lock(impl_->system.GetBodyLockInterface(), body);
        if (lock.Succeeded()) keep.mass = 1.0f / std::max(1.0e-6f, lock.GetBody().GetMotionProperties()->GetInverseMass());
    }
    impl_->held.emplace(id, keep);
    bi.SetMotionType(body, EMotionType::Static, EActivation::DontActivate);      // (in the layer of what moves, as before)
}

void PhysicsWorld::let_go(BodyId id) {
    const auto it = impl_->held.find(id);
    if (it == impl_->held.end()) return;
    BodyInterface& bi = impl_->system.GetBodyInterface();
    bi.SetMotionType(BodyID(id), EMotionType::Dynamic, EActivation::Activate);
    bi.SetLinearAndAngularVelocity(BodyID(id), it->second.linear, it->second.angular);
    impl_->held.erase(it);
}

bool PhysicsWorld::held(BodyId id) const { return impl_->held.count(id) != 0; }

bool PhysicsWorld::body_box(BodyId id, glm::vec3& lo, glm::vec3& hi) const {
    if (id == kInvalidBody) return false;
    BodyLockRead lock(impl_->system.GetBodyLockInterface(), BodyID(id));
    if (!lock.Succeeded()) return false;
    const AABox& box = lock.GetBody().GetWorldSpaceBounds();
    lo = to_glm(box.mMin);
    hi = to_glm(box.mMax);
    return true;
}

PhysicsWorld::ModelShapeRef PhysicsWorld::make_model_shape(const std::vector<glm::vec3>& tris, std::function<void()>* to_disk, ContentHash* key) {
    GWS_PROFILE_ZONE("physics.model_shape");
    if (tris.size() < 3) return nullptr;
    const ContentHash known_by = mesh_key(tris);
    if (key) *key = known_by;
    auto made = std::make_shared<ModelShape>();
    made->shape = mesh_shape(tris, known_by, /*on_disk*/ true, to_disk);
    return made->shape ? made : nullptr;
}

PhysicsWorld::ModelShapeRef PhysicsWorld::kept_model_shape(const ContentHash& key) {
    ensure_jolt_globals();
    auto kept = std::make_shared<ModelShape>();
    kept->shape = ShapeStore::get().find_or_build(key, [&] { KeptShapes s; s.shape = mesh_from_disk(key); return s; }).shape;
    return kept->shape ? kept : nullptr;
}

BodyId PhysicsWorld::add_model_body(const ModelShapeRef& model, const glm::vec3& scale, const BodyDesc& d) {
    if (!model) return kInvalidBody;
    const Vec3 asked(scale.x, scale.y, scale.z);
    if (asked.IsClose(Vec3::sOne(), 1.0e-12f)) return impl_->add(model->shape, d, MotionType::Static);
    // Jolt takes no size of zero, and a ground plate has one now and then: it is as flat either way.
    const Vec3 size = asked.GetSign() * Vec3::sMax(asked.Abs(), Vec3::sReplicate(1.0e-4f));
    return impl_->add(new ScaledShape(model->shape, size), d, MotionType::Static);
}

namespace {
// A terrain's field and its hole patch, both about the terrain's centre.
KeptShapes build_terrain_shapes(const PhysicsWorld::TerrainGrid& g) {
    KeptShapes out;
    const int   res  = g.res;
    const uint32 n   = static_cast<uint32>(res + 1);
    const float half = 0.5f * static_cast<float>(res) * g.cell;
    const bool  arrays = g.heights != nullptr;
    auto height_at = [&](int ix, int iz) {
        return arrays ? g.heights[static_cast<size_t>(iz) * n + static_cast<size_t>(ix)] : g.height(ix, iz);
    };
    auto carved = [&](int x, int z) {
        if (x < 0 || z < 0 || x >= res || z >= res) return false;
        if (arrays) return g.holes && g.holes[static_cast<size_t>(z) * res + x] != 0;
        return g.hole && g.hole(x, z);
    };
    // Nothing carved anywhere (most terrains): no vertex needs its cells looked at.
    const bool no_holes = arrays && (!g.holes || std::none_of(g.holes, g.holes + static_cast<size_t>(res) * res,
                                                              [](uint8_t v) { return v != 0; }));
    // A vertex is in the field when no carved cell touches it.
    auto valid = [&](int ix, int iz) {
        return no_holes || !(carved(ix - 1, iz - 1) || carved(ix, iz - 1) || carved(ix - 1, iz) || carved(ix, iz));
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
            samples[static_cast<size_t>(b) * n + a] = ok ? height_at(ix, iz) : HeightFieldShapeConstants::cNoCollisionValue;
        }
    HeightFieldShapeSettings hs(samples.data(), Vec3::sZero(), Vec3(g.cell, g.height_scale, g.cell), n);
    if (g.height_scale > 0.0f)
        hs.mBitsPerSample = hs.CalculateBitsPerSampleForError(g.max_error / g.height_scale);
    ShapeSettings::ShapeResult r = hs.Create();
    if (r.HasError()) return out;
    out.shape = r.Get();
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
            return glm::vec3(-half + ix * g.cell, height_at(ix, iz) * g.height_scale, -half + iz * g.cell);
        };
        for (int z = 0; z < res; ++z)
            for (int x = 0; x < res; ++x) {
                if (!want[static_cast<size_t>(z) * res + x]) continue;
                tris.push_back(vert(x, z));     tris.push_back(vert(x, z + 1)); tris.push_back(vert(x + 1, z));
                tris.push_back(vert(x + 1, z)); tris.push_back(vert(x, z + 1)); tris.push_back(vert(x + 1, z + 1));
            }
        if (!tris.empty()) out.patch = mesh_shape(tris, mesh_key(tris), /*on_disk*/ false);
    }
    return out;
}

KeptShapes terrain_shapes(const PhysicsWorld::TerrainGrid& g) {
    ensure_jolt_globals();
    if (!g.heights) return build_terrain_shapes(g);   // functions: nothing to know it by
    ContentHash key;
    key.value(uint32_t(3));
    key.value(g.res);
    key.value(g.cell);
    key.value(g.height_scale);
    key.value(g.max_error);
    key.add(g.heights, static_cast<size_t>(g.res + 1) * static_cast<size_t>(g.res + 1) * sizeof(float));
    if (g.holes) key.add(g.holes, static_cast<size_t>(g.res) * static_cast<size_t>(g.res));
    return ShapeStore::get().find_or_build(key, [&] { return build_terrain_shapes(g); });
}
}  // namespace

PhysicsWorld::ModelShapeRef PhysicsWorld::make_terrain_shape(const TerrainGrid& g) {
    GWS_PROFILE_ZONE("physics.terrain_heightfield");
    if (g.res < 1 || (!g.height && !g.heights)) return nullptr;
    const KeptShapes s = terrain_shapes(g);
    return s.shape ? std::make_shared<ModelShape>(ModelShape{s.shape, s.patch}) : nullptr;
}

BodyId PhysicsWorld::add_terrain_body(const TerrainGrid& g, const glm::vec3& center, BodyId* patch) {
    return add_terrain_body(make_terrain_shape(g), g, center, patch);
}

BodyId PhysicsWorld::add_terrain_body(const ModelShapeRef& ground, const TerrainGrid& g, const glm::vec3& center, BodyId* patch) {
    Impl& m = *impl_;
    if (patch) *patch = kInvalidBody;
    if (!ground || g.res < 1) return kInvalidBody;
    const ModelShape& s = *ground;
    m.shapes.push_back(s.shape);
    const float half = 0.5f * static_cast<float>(g.res) * g.cell;
    const Quat rot = Quat::sRotation(Vec3::sAxisY(), 0.5f * JPH_PI);
    BodyCreationSettings bcs(s.shape, RVec3(center.x - half, center.y, center.z + half), rot,
                             EMotionType::Static, LAYER_STATIC);
    // A ball that lands beside the edge between two triangles touches both, and the second one
    // kicked it aside, on flat ground too: half of them, up to two metres. With this Jolt leaves
    // out the edge of a triangle when the one beside it is touched from above.
    bcs.mEnhancedInternalEdgeRemoval = true;
    const BodyId id = m.place(bcs, EActivation::DontActivate);
    if (id == kInvalidBody) return kInvalidBody;
    if (s.patch) {
        m.shapes.push_back(s.patch);
        BodyCreationSettings pcs(s.patch, RVec3(center.x, center.y, center.z), Quat::sIdentity(),
                                 EMotionType::Static, LAYER_STATIC);
        pcs.mEnhancedInternalEdgeRemoval = true;
        const BodyId pid = m.place(pcs, EActivation::DontActivate);
        if (patch) *patch = pid;
    }
    return id;
}

void PhysicsWorld::prepare_terrain(const TerrainGrid& g) {
    GWS_PROFILE_ZONE("physics.prepare_terrain");
    if (g.res >= 1 && g.heights) terrain_shapes(g);
}
void PhysicsWorld::prepare_convex(const std::vector<glm::vec3>& points) {
    GWS_PROFILE_ZONE("physics.prepare_convex");
    if (points.size() >= 4) convex_shape(points);
}

void PhysicsWorld::forget_shapes() { ShapeStore::get().clear(); }

float PhysicsWorld::lowest_point() const {
    // Body by body: the broad phase's own bounds are endless until its tree
    // is rebuilt, so for a world just made they say nothing.
    BodyIDVector ids;
    impl_->system.GetBodies(ids);
    float y = FLT_MAX;
    for (const BodyID& id : ids) {
        BodyLockRead lock(impl_->system.GetBodyLockInterface(), id);
        if (lock.Succeeded()) y = std::min(y, lock.GetBody().GetWorldSpaceBounds().mMin.GetY());
    }
    return y < FLT_MAX ? y : 0.0f;
}

PhysicsWorld::ModelShapeRef PhysicsWorld::make_hull_shape(const std::vector<glm::vec3>& points) {
    if (points.size() < 4) return nullptr;   // need a non-degenerate 3D hull
    auto made = std::make_shared<ModelShape>();
    made->shape = convex_shape(points);
    return made->shape ? made : nullptr;
}

BodyId PhysicsWorld::add_hull_body(const ModelShapeRef& hull, const BodyDesc& d) {
    return hull ? impl_->add(hull->shape, d, d.motion) : kInvalidBody;
}

BodyId PhysicsWorld::add_convex_body(const std::vector<glm::vec3>& points, const BodyDesc& d) {
    return add_hull_body(make_hull_shape(points), d);
}

void PhysicsWorld::remove_body(BodyId id) {
    if (id == kInvalidBody) return;
    impl_->held.erase(id);
    BodyInterface& bi = impl_->system.GetBodyInterface();
    BodyID bid(id);
    AABox around = bi.GetTransformedShape(bid).GetWorldSpaceBounds();
    if (impl_->contacts) impl_->contacts->gone(id);
    if (impl_->joints) impl_->joints->gone(id);
    bi.RemoveBody(bid);
    bi.DestroyBody(bid);
    if (impl_->n_bodies) --impl_->n_bodies;
    // Jolt lets what was at rest on it sleep on, in the air.
    around.ExpandBy(Vec3::sReplicate(0.1f));
    bi.ActivateBodiesInAABox(around, BroadPhaseLayerFilter(), ObjectLayerFilter());
}

void PhysicsWorld::watch_contacts(BodyId id, bool on) {
    if (id == kInvalidBody || (!on && !impl_->contacts)) return;
    Impl& m = *impl_;
    if (!m.contacts) m.contacts = std::make_unique<ContactWatch>(m.system);
    if (m.contacts->asks(id) == on) return;
    {
        BodyLockWrite lock(m.system.GetBodyLockInterface(), BodyID(id));
        if (!lock.Succeeded()) return;
        // A lift that asks is told when it reaches a wall, too.
        lock.GetBody().SetCollideKinematicVsNonDynamic(on);
    }
    m.contacts->ask(id, on);
    m.system.SetContactListener(m.contacts->any() ? m.contacts.get() : nullptr);
}

bool PhysicsWorld::watches_contacts(BodyId id) const { return id != kInvalidBody && impl_->contacts && impl_->contacts->asks(id); }

std::vector<Contact> PhysicsWorld::take_contacts() { return impl_->contacts ? impl_->contacts->take() : std::vector<Contact>{}; }

void PhysicsWorld::step(float dt, int collision_steps) {
    GWS_PROFILE_ZONE("physics.step");
    const EPhysicsUpdateError error = impl_->system.Update(dt, collision_steps, impl_->temp_alloc.get(), impl_->jobs.get());
    if (impl_->contacts) impl_->contacts->after_step();
    if (impl_->joints) impl_->joints->after_step(dt, collision_steps);
    if (error != EPhysicsUpdateError::None && (impl_->too_much | error) != impl_->too_much) {
        impl_->too_much |= error;
        spdlog::warn("[physics] too much touches at once ({}{}{}): some contacts were left out of this step",
                     (error & EPhysicsUpdateError::BodyPairCacheFull) != EPhysicsUpdateError::None ? "pairs of bodies " : "",
                     (error & EPhysicsUpdateError::ManifoldCacheFull) != EPhysicsUpdateError::None ? "places where they touch " : "",
                     (error & EPhysicsUpdateError::ContactConstraintsFull) != EPhysicsUpdateError::None ? "contacts" : "");
    }
}

BodyState PhysicsWorld::get_state(BodyId id) const {
    BodyState s;
    if (id == kInvalidBody) return s;
    const BodyInterface& bi = impl_->system.GetBodyInterface();
    BodyID bid(id);
    s.position        = to_glm(bi.GetPosition(bid));
    s.rotation        = to_glm(bi.GetRotation(bid));
    s.linear_velocity = get_linear_velocity(id);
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
    if (impl_->joints) impl_->joints->moved(Vec3(d.x, d.y, d.z));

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

bool PhysicsWorld::is_carried(BodyId id) const {
    if (id == kInvalidBody) return false;
    BodyLockRead lock(impl_->system.GetBodyLockInterface(), BodyID(id));
    return lock.Succeeded() && lock.GetBody().IsKinematic();
}

bool PhysicsWorld::is_dynamic(BodyId id) const {
    if (id == kInvalidBody) return false;
    BodyLockRead lock(impl_->system.GetBodyLockInterface(), BodyID(id));
    return lock.Succeeded() && lock.GetBody().IsDynamic();
}

BodyId PhysicsWorld::make_carried(BodyId id) {
    if (id == kInvalidBody) return id;
    Impl& m = *impl_;
    BodyCreationSettings bcs;
    {
        BodyLockRead lock(m.system.GetBodyLockInterface(), BodyID(id));
        if (!lock.Succeeded() || !lock.GetBody().IsStatic() || held(id)) return id;
        bcs = lock.GetBody().GetBodyCreationSettings();
    }
    // In the layer it was in. Nothing pushes a kinematic body, so what it weighs says nothing --
    // but Jolt asks, and a mesh has no answer of its own.
    bcs.mMotionType = EMotionType::Kinematic;
    bcs.mOverrideMassProperties = EOverrideMassProperties::MassAndInertiaProvided;
    bcs.mMassPropertiesOverride.mMass = 1.0f;
    bcs.mMassPropertiesOverride.mInertia = Mat44::sIdentity();
    const bool   watched = watches_contacts(id);
    const BodyId now = m.place(bcs, EActivation::DontActivate);
    if (now == kInvalidBody) return id;
    if (m.joints) m.joints->is_now(id, now);
    remove_body(id);
    if (watched) watch_contacts(now);
    return now;
}

JointId PhysicsWorld::add_joint(const JointDesc& desc) {
    if (!impl_->joints) impl_->joints = std::make_unique<JointSet>(impl_->system);
    return impl_->joints->add(desc);
}
void PhysicsWorld::remove_joint(JointId id) { if (impl_->joints) impl_->joints->remove(id); }
bool PhysicsWorld::has_joint(JointId id) const { return impl_->joints && impl_->joints->has(id); }
JointState PhysicsWorld::joint_state(JointId id) const { return impl_->joints ? impl_->joints->state(id) : JointState{}; }
void PhysicsWorld::drive_joint(JointId id, float speed, float force) { if (impl_->joints) impl_->joints->drive(id, speed, force); }
std::vector<std::pair<JointId, float>> PhysicsWorld::take_broken_joints() {
    return impl_->joints ? impl_->joints->take_broken() : std::vector<std::pair<JointId, float>>{};
}

void PhysicsWorld::set_linear_velocity(BodyId id, const glm::vec3& v) {
    if (id == kInvalidBody) return;
    if (const auto it = impl_->held.find(id); it != impl_->held.end()) { it->second.linear = Vec3(v.x, v.y, v.z); return; }
    impl_->system.GetBodyInterface().SetLinearVelocity(BodyID(id), Vec3(v.x, v.y, v.z));
}

glm::vec3 PhysicsWorld::get_linear_velocity(BodyId id) const {
    if (id == kInvalidBody) return glm::vec3(0.0f);
    if (const auto it = impl_->held.find(id); it != impl_->held.end()) return to_glm(it->second.linear);
    return to_glm(impl_->system.GetBodyInterface().GetLinearVelocity(BodyID(id)));
}

void PhysicsWorld::add_impulse(BodyId id, const glm::vec3& impulse) {
    if (id == kInvalidBody) return;
    if (const auto it = impl_->held.find(id); it != impl_->held.end()) {
        it->second.linear += Vec3(impulse.x, impulse.y, impulse.z) / it->second.mass;
        return;
    }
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
    const NoSensors solid;
    const auto& query = impl_->system.GetNarrowPhaseQuery();
    bool any;
    if (ignore.empty()) {
        any = static_only ? query.CastRay(ray, result, bp_static, obj_static) : query.CastRay(ray, result, {}, solid);
    } else {
        IgnoreMultipleBodiesFilter filter;
        for (auto id : ignore) filter.IgnoreBody(BodyID(id));
        any = query.CastRay(ray, result, {}, solid, filter);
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

bool PhysicsWorld::overlaps_box(const glm::vec3& middle, const glm::vec3& half, const glm::quat& turn) const {
    const glm::vec3 h = glm::max(half, glm::vec3(0.001f));
    BoxShape box(Vec3(h.x, h.y, h.z), 0.0f);
    box.SetEmbedded();
    CollideShapeSettings how;
    how.mBackFaceMode = EBackFaceMode::CollideWithBackFaces;
    AnyHitCollisionCollector<CollideShapeCollector> any;
    const glm::quat q = glm::normalize(turn);
    impl_->system.GetNarrowPhaseQuery().CollideShape(&box, Vec3::sReplicate(1.0f),
        RMat44::sRotationTranslation(Quat(q.x, q.y, q.z, q.w), RVec3(middle.x, middle.y, middle.z)), how, RVec3::sZero(), any, {}, NoSensors{});
    return any.HadHit();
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
    Vec3 v(velocity.x, velocity.y, velocity.z);
    if (ch->GetGroundState() == CharacterBase::EGroundState::OnGround) {
        BodyLockRead lock(m.system.GetBodyLockInterface(), ch->GetGroundBodyID());
        const bool carries = lock.Succeeded() && lock.GetBody().IsKinematic();
        lock.ReleaseLock();
        if (carries) {
            ch->UpdateGroundVelocity();
            v += ch->GetGroundVelocity();
        }
    }
    ch->SetLinearVelocity(v);
    CharacterVirtual::ExtendedUpdateSettings settings;
    ch->ExtendedUpdate(dt, Vec3(m.gravity.x, m.gravity.y, m.gravity.z), settings,
                       m.system.GetDefaultBroadPhaseLayerFilter(LAYER_MOVING),
                       m.system.GetDefaultLayerFilter(LAYER_MOVING),
                       BodyFilter{}, ShapeFilter{}, *m.temp_alloc);
    if (!m.contacts) return;
    // The bodies it touches now, of those that asked. A gap of up to its skin still counts as touching;
    // one it is only near (a speed below 0) keeps what has begun, and begins nothing.
    std::vector<Contact> now;
    for (const CharacterContact& c : ch->GetActiveContacts()) {
        if (c.mBodyB.IsInvalid() || !m.contacts->asks(c.mBodyB.GetIndexAndSequenceNumber())) continue;
        const Vec3 n = -c.mContactNormal;   // from the character towards the body
        Contact t;
        t.a = c.mBodyB.GetIndexAndSequenceNumber();
        t.point = {static_cast<float>(c.mPosition.GetX()), static_cast<float>(c.mPosition.GetY()), static_cast<float>(c.mPosition.GetZ())};
        t.normal = {-n.GetX(), -n.GetY(), -n.GetZ()};
        const float speed = (Vec3(velocity.x, velocity.y, velocity.z) - c.mLinearVelocity).Dot(n);
        t.speed = c.mHadCollision || c.mDistance <= ch->GetCharacterPadding() + 0.01f ? std::max(0.0f, speed) : -1.0f;
        now.push_back(t);
    }
    m.contacts->character(id, std::move(now));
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
