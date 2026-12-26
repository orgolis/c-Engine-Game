#include "debug_shapes.h"

#include "collider_body.h"
#include "collider_component.h"
#include "entity.h"
#include "fog_volume_component.h"
#include "light_component.h"
#include "mesh_component.h"
#include "npc_agent_component.h"
#include "scene.h"
#include "terrain_component.h"
#include "transform.h"

#include "ai/navmesh.h"
#include "ecs/gameplay_triggers.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>

namespace schizo::editor {

namespace sc = schizo::scene;

namespace {

struct Word { const char* name; bool DebugShow::* on; };
constexpr Word kWords[] = {{"colliders", &DebugShow::colliders}, {"triggers", &DebugShow::triggers}, {"lights", &DebugShow::lights},
                           {"navmesh", &DebugShow::navmesh},     {"senses", &DebugShow::senses},     {"fog", &DebugShow::fog},
                           {"selected", &DebugShow::only_selected}};

}  // namespace

std::string show_to_text(const DebugShow& show) {
    std::string text;
    for (const Word& w : kWords)
        if (show.*w.on) text += (text.empty() ? "" : ",") + std::string(w.name);
    return text;
}

DebugShow show_from_text(std::string_view text) {
    DebugShow show;
    while (!text.empty()) {
        const size_t end = std::min(text.find(','), text.size());
        std::string_view word = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        while (!word.empty() && word.front() == ' ') word.remove_prefix(1);
        while (!word.empty() && word.back() == ' ') word.remove_suffix(1);
        for (const Word& w : kWords)
            if (word == w.name) show.*w.on = true;
    }
    return show;
}

// ---- the kinds ---------------------------------------------------------------

namespace lines {
namespace {

constexpr int kRound = 32;       // sides of a circle

/// (cos, sin) round the circle; the last one is the first again.
const std::array<glm::vec2, kRound + 1>& round_points() {
    static const auto points = [] {
        std::array<glm::vec2, kRound + 1> p{};
        for (int i = 0; i <= kRound; ++i) {
            const float a = glm::two_pi<float>() * static_cast<float>(i % kRound) / kRound;
            p[static_cast<size_t>(i)] = {std::cos(a), std::sin(a)};
        }
        return p;
    }();
    return points;
}

/// Part of a circle: from `x`, towards `y`, `angle` radians either way.
void arc(List& to, const glm::vec3& centre, const glm::vec3& x, const glm::vec3& y, float angle, uint32_t rgba) {
    const int n = std::max(4, static_cast<int>(std::ceil(static_cast<float>(kRound) * angle / glm::pi<float>())));
    glm::vec3 last(0.0f);
    for (int i = 0; i <= n; ++i) {
        const float a = angle * (2.0f * static_cast<float>(i) / static_cast<float>(n) - 1.0f);
        const glm::vec3 p = centre + x * std::cos(a) + y * std::sin(a);
        if (i > 0) to.push_back({last, p, rgba});
        last = p;
    }
}

uint32_t fainter(uint32_t rgba, uint32_t part_of_255) { return (rgba & 0x00FFFFFFu) | ((rgba >> 24) * part_of_255 / 255u) << 24; }

/// Two directions square to `along` and to each other.
void square_to(const glm::vec3& along, glm::vec3& side, glm::vec3& up) {
    side = glm::normalize(glm::cross(std::abs(along.y) > 0.99f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f), along));
    up   = glm::cross(along, side);
}

}  // namespace

void box(List& to, const glm::vec3& centre, const glm::mat3& half, uint32_t rgba) {
    glm::vec3 p[8];
    for (int i = 0; i < 8; ++i)
        p[i] = centre + (i & 1 ? half[0] : -half[0]) + (i & 2 ? half[1] : -half[1]) + (i & 4 ? half[2] : -half[2]);
    for (int i = 0; i < 8; ++i)
        for (int bit = 1; bit < 8; bit <<= 1)
            if (!(i & bit)) to.push_back({p[i], p[i | bit], rgba});
}

void circle(List& to, const glm::vec3& centre, const glm::vec3& x, const glm::vec3& y, uint32_t rgba) {
    const auto& at = round_points();
    for (size_t i = 0; i < kRound; ++i)
        to.push_back({centre + x * at[i].x + y * at[i].y, centre + x * at[i + 1].x + y * at[i + 1].y, rgba});
}

void sphere(List& to, const glm::vec3& centre, const glm::mat3& radii, uint32_t rgba) {
    circle(to, centre, radii[0], radii[1], rgba);
    circle(to, centre, radii[1], radii[2], rgba);
    circle(to, centre, radii[2], radii[0], rgba);
}

void cone(List& to, const glm::vec3& tip, const glm::vec3& along, float half_angle, float range, int spokes, uint32_t rgba) {
    const float length = glm::length(along);
    if (!(length > 0.0f) || !(range > 0.0f)) return;
    const glm::vec3 ahead = along / length;
    const float a = glm::radians(std::clamp(half_angle, 0.0f, 180.0f));
    glm::vec3 side, up;
    square_to(ahead, side, up);
    const glm::vec3 middle = tip + ahead * (range * std::cos(a));
    const float wide = range * std::sin(a);
    circle(to, middle, side * wide, up * wide, rgba);
    for (int i = 0; i < spokes; ++i) {
        const float t = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(spokes);
        to.push_back({tip, middle + (side * std::cos(t) + up * std::sin(t)) * wide, rgba});
    }
    arc(to, tip, ahead * range, side * range, a, rgba);
    arc(to, tip, ahead * range, up * range, a, rgba);
}

void body(List& to, const schizo::physics::BodyDesc& d, uint32_t rgba) {
    using schizo::physics::ShapeType;
    glm::mat3 half = glm::mat3_cast(d.rotation);
    if (d.shape == ShapeType::Box) {
        for (int i = 0; i < 3; ++i) half[i] *= d.half_extents[i];
        box(to, d.position, half, rgba);
        return;
    }
    half *= d.radius;
    if (d.shape == ShapeType::Sphere) {
        sphere(to, d.position, half, rgba);
        return;
    }
    const glm::vec3 up = glm::mat3_cast(d.rotation)[1] * (0.5f * d.height);
    for (const glm::vec3& end : {d.position + up, d.position - up}) circle(to, end, half[0], half[2], rgba);
    for (const glm::vec3& side : {half[0], -half[0], half[2], -half[2]}) to.push_back({d.position - up + side, d.position + up + side, rgba});
    if (d.shape != ShapeType::Capsule) return;
    for (const glm::vec3& side : {half[0], half[2]}) {
        arc(to, d.position + up, half[1], side, glm::half_pi<float>(), rgba);
        arc(to, d.position - up, -half[1], side, glm::half_pi<float>(), rgba);
    }
}

void light(List& to, const sc::LightComponent& light) {
    if (light.GetType() == sc::LightType::Directional) return;
    // Its own colour, as bright as it goes: a dim lamp is to be seen as well.
    const glm::vec3 c = light.GetColor();
    const float most = std::max({c.r, c.g, c.b});
    const glm::vec3 full = most > 0.01f ? c / most : glm::vec3(1.0f);
    const auto byte = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.15f, 1.0f) * 255.0f + 0.5f); };
    const uint32_t rgba = colour(byte(full.r), byte(full.g), byte(full.b));
    const glm::vec3 at = light.GetPosition();
    if (light.GetType() == sc::LightType::Spot) {
        const glm::vec2 angles = light.GetSpotAngles();
        cone(to, at, light.GetDirection(), angles.y, light.GetRange(), 8, rgba);
        cone(to, at, light.GetDirection(), angles.x, light.GetRange(), 4, fainter(rgba, 128));      // full light up to there
        return;
    }
    if (light.GetType() == sc::LightType::Area) {      // where it shines from: a thin box
        const glm::vec2 size = light.GetAreaSize() * 0.5f;
        const glm::mat3 turned = glm::mat3_cast(light.GetRotation());
        const glm::vec3 x = turned[0] * size.x, y = turned[1] * size.y;
        for (const glm::vec3& s : {x, -x}) to.push_back({at + s - y, at + s + y, rgba});
        for (const glm::vec3& s : {y, -y}) to.push_back({at + s - x, at + s + x, rgba});
        to.push_back({at, at + light.GetDirection() * std::max(size.x, size.y), rgba});
    }
    sphere(to, at, glm::mat3(light.GetRange()), rgba);
}

void navmesh(List& to, const schizo::ai::NavMesh& nav, const glm::vec3& eye, float radius) {
    const glm::vec3 lift(0.0f, 0.05f, 0.0f);
    nav.sides_near(eye, radius, [&](const glm::vec3& a, const glm::vec3& b, bool border) {
        to.push_back({a + lift, b + lift, border ? kNavEdge : kNav});
    });
}

void senses(List& to, const sc::NpcAgentComponent& agent, const glm::mat4& world, Aware aware) {
    const uint32_t rgba = aware == Aware::Sees ? kSees : aware == Aware::Alert ? kAlert : kCalm;
    const glm::vec3 at(world[3]), ahead(world[2]);            // it looks along +z
    cone(to, at, ahead, agent.sight_fov_deg * 0.5f, agent.sight_range, 4, rgba);
    // It hears all round. Flat circles, or a camp would be a ball of wool.
    const auto ring = [&](float r, uint32_t c) { if (r > 0.0f) circle(to, at, glm::vec3(r, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, r), c); };
    ring(agent.hears_target_within(), rgba);
    ring(agent.hearing_range, kHears);                        // a shot
}

void trigger(List& to, const schizo::ecs::TriggerVolume& v, const glm::vec3& at) {
    // Neither turned nor scaled: point_in_volume() does not know of that.
    if (v.shape == 1) { sphere(to, at, glm::mat3(v.radius), kTrigger); return; }
    glm::mat3 half(0.0f);
    for (int i = 0; i < 3; ++i) half[i][i] = v.half_extents[i];
    box(to, at, half, kTrigger);
}

void fog_volume(List& to, const sc::FogVolumeComponent& fog, const glm::mat4& world) {
    const FogPlace place = fog_place(fog, world);
    const auto outline = [&](float part, uint32_t rgba) {
        glm::mat3 half = place.axes;
        for (int i = 0; i < 3; ++i) half[i] *= place.half_size[i] * part;
        fog.GetShape() == sc::FogVolumeComponent::Shape::Sphere ? sphere(to, place.centre, half, rgba) : box(to, place.centre, half, rgba);
    };
    outline(1.0f, kFog);
    if (const float thick = 1.0f - fog.GetEdge(); thick > 0.02f && thick < 0.98f) outline(thick, fainter(kFog, 110));
}

void froxels(List& to, const glm::mat4& view, const glm::mat4& proj, float range) {
    constexpr float kNear = 0.5f;           // froxel_scatter.comp
    constexpr int   kEvery = 8, kSlices = 64, kParts = 6;
    if (!(range > kNear)) return;
    const glm::vec3 eye(glm::inverse(view)[3]);
    const glm::mat4 back = glm::inverse(proj * view);
    // The slices lie at a distance from the camera, not at a depth: they are parts of spheres.
    const auto ray = [&](float x, float y) {
        const glm::vec4 a = back * glm::vec4(x, y, -1.0f, 1.0f), b = back * glm::vec4(x, y, 1.0f, 1.0f);
        return glm::normalize(glm::vec3(b) * a.w - glm::vec3(a) * b.w);
    };
    constexpr glm::vec2 kCorners[5] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}, {-1, -1}};
    for (int c = 0; c < 4; ++c) {
        const glm::vec3 edge = ray(kCorners[c].x, kCorners[c].y);
        to.push_back({eye + edge * kNear, eye + edge * range, kFroxels});
        for (int s = 0; s <= kSlices; s += kEvery) {
            const float far = kNear * std::pow(range / kNear, static_cast<float>(s) / kSlices);
            glm::vec3 last = eye + edge * far;
            for (int i = 1; i <= kParts; ++i) {
                const glm::vec2 at = glm::mix(kCorners[c], kCorners[c + 1], static_cast<float>(i) / kParts);
                const glm::vec3 p = eye + ray(at.x, at.y) * far;
                to.push_back({last, p, s == kSlices ? kFroxels : fainter(kFroxels, 130)});
                last = p;
            }
        }
    }
}

void fog_end(List& to, const glm::vec3& eye, float range, float height_base) {
    const float down = eye.y - height_base, r2 = range * range - down * down;
    if (!(r2 > 0.0f)) return;               // too high up: it ends before it gets there
    const float r = std::sqrt(r2);
    circle(to, {eye.x, height_base, eye.z}, {r, 0.0f, 0.0f}, {0.0f, 0.0f, r}, kFog);
}

}  // namespace lines

bool belongs_to(const sc::Entity& object, const std::optional<uint32_t>& to) {
    if (!to) return true;
    const sc::Entity* up = &object;
    std::shared_ptr<sc::Entity> parent;
    while (up && up->GetId() != *to) {
        parent = up->GetParent();
        up     = parent.get();
    }
    return up != nullptr;
}

FogPlace fog_place(const sc::FogVolumeComponent& fog, const glm::mat4& world) {
    FogPlace p;
    p.centre = glm::vec3(world[3]);
    for (int a = 0; a < 3; ++a) {
        const glm::vec3 col(world[a]);
        const float len = glm::length(col);
        glm::vec3 unit(0.0f);
        unit[a] = 1.0f;
        p.axes[a]      = len > 1e-6f ? col / len : unit;
        p.half_size[a] = std::max(0.025f, 0.5f * fog.GetSize()[a] * len);
    }
    return p;
}

ModelEdges model_edges(const std::vector<glm::vec3>& corners) {
    ModelEdges m;
    m.triangles = corners.size() / 3;
    if (m.triangles == 0) return m;
    m.min = m.max = corners[0];
    for (const glm::vec3& p : corners) { m.min = glm::min(m.min, p); m.max = glm::max(m.max, p); }
    if (m.triangles > ModelEdges::kMostTriangles) return m;

    // Corners in the same place are one, and a side between two of them is drawn once.
    struct Hash {
        size_t operator()(const glm::vec3& p) const {
            uint32_t bits[3];
            const glm::vec3 q = p + 0.0f;      // (-0 is 0)
            std::memcpy(bits, &q, sizeof bits);
            size_t h = 1469598103934665603ull;
            for (const uint32_t b : bits) h = (h ^ b) * 1099511628211ull;
            return h ^ h >> 29;
        }
    };
    std::unordered_map<glm::vec3, uint32_t, Hash> number;
    std::unordered_map<uint64_t, bool> done;
    number.reserve(corners.size());
    done.reserve(corners.size());
    for (size_t t = 0; t < m.triangles; ++t) {
        uint32_t n[3];
        for (size_t i = 0; i < 3; ++i) n[i] = number.try_emplace(corners[t * 3 + i], static_cast<uint32_t>(number.size())).first->second;
        for (size_t i = 0; i < 3; ++i) {
            const uint32_t a = n[i], b = n[(i + 1) % 3];
            if (a != b && done.try_emplace(static_cast<uint64_t>(std::min(a, b)) << 32 | std::max(a, b), true).second)
                m.sides.emplace_back(corners[t * 3 + i], corners[t * 3 + (i + 1) % 3]);
        }
    }
    return m;
}

// ---- the colliders, kept -----------------------------------------------------

struct ColliderLines::Placed {
    schizo::physics::BodyDesc d;
    const ModelEdges* model = nullptr;      // a mesh: this, in this size, instead of the body's shape
    glm::vec3 size{1.0f};
    float     reach = 0.0f;                 // no part of it is farther from d.position
    uint32_t  rgba = 0;
    Body      body;
};

/// How its body is, or would be. False: there is nothing to draw.
bool ColliderLines::place(const sc::Entity& e, const From& from, Placed& p) const {
    const auto col = e.GetComponent<sc::ColliderComponent>();
    const auto* at = e.GetTransform();
    if (!col || !at || !(col->IsTrigger() ? from.triggers : from.solid)) return false;
    if (!belongs_to(e, from.only)) return false;
    if (from.body) p.body = from.body(e);
    if (!p.body.there && !e.IsActiveInHierarchy()) return false;
    if (e.GetComponent<sc::TerrainComponent>()) return false;      // it is solid as the ground, not as this

    using schizo::physics::ShapeType;
    if (&e == player_) {
        const auto c = player_capsule(*col, *at);
        p.d.shape    = ShapeType::Capsule;
        p.d.position = c.position;
        p.d.radius   = c.radius;
        p.d.height   = p.body.height >= 0.0f ? p.body.height : c.height;
    } else if (!collider_body(*col, *at, /*net_client=*/false, p.d)) {
        const auto* mesh = e.GetMeshComponent();
        if (!mesh || mesh->mesh_path.empty() || !from.model) return false;
        // Its size is not known before it is read, and not every model of a map is to be read for this.
        if (!from.only && glm::distance(from.eye, p.d.position) > 3.0f * kFar) return false;
        p.model = from.model(mesh->mesh_path);
        if (!p.model || p.model->triangles == 0) return false;
        p.size = mirrored_size(*at);
    }
    if (p.body.there) {
        p.d.position = p.body.position;
        p.d.rotation = p.body.rotation;
    }
    p.reach = p.model ? glm::length(glm::max(glm::abs(p.model->min * p.size), glm::abs(p.model->max * p.size)))
            : p.d.shape == ShapeType::Box ? glm::length(p.d.half_extents)
            : p.d.radius + (p.d.shape == ShapeType::Sphere ? 0.0f : 0.5f * p.d.height);
    p.rgba = from.body && !p.body.there ? lines::kNoBody
           : col->IsTrigger()           ? lines::kTrigger
           : col->IsSimulated() || &e == player_ ? lines::kMoving : lines::kStill;
    return true;
}

void ColliderLines::draw(const Placed& p, lines::List& to) {
    if (!p.model) { lines::body(to, p.d, p.rgba); return; }
    glm::mat3 m = glm::mat3_cast(p.d.rotation);
    for (int i = 0; i < 3; ++i) m[i] *= p.size[i];
    if (p.model->sides.empty()) {
        const glm::vec3 half = (p.model->max - p.model->min) * 0.5f;
        const glm::vec3 centre = p.d.position + m * (p.model->min + half);
        for (int i = 0; i < 3; ++i) m[i] *= half[i];
        lines::box(to, centre, m, p.rgba);
        return;
    }
    for (const auto& [a, b] : p.model->sides) to.push_back({p.d.position + m * a, p.d.position + m * b, p.rgba});
}

void ColliderLines::choose(sc::Scene& scene, const From& from) {
    const auto& list = scene.EntitiesWithAny<sc::ColliderComponent>();
    lines_.clear();
    near_.clear();
    is_near_.assign(list.size(), 0);
    left_out_ = 0;
    player_   = scene.GetEntityByName("Player").get();      // as Play finds it

    struct Found { float away; uint32_t which; Placed p; };
    std::vector<Found> found;
    for (uint32_t i = 0; i < list.size(); ++i) {
        Placed p;
        if (!list[i] || !place(*list[i], from, p)) continue;
        const float away = glm::distance(from.eye, p.d.position) - p.reach;
        if (from.only || away <= kFar + kAgain) found.push_back({away, i, p});
    }
    std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.away != b.away ? a.away < b.away : a.which < b.which; });
    for (const Found& f : found) {
        is_near_[f.which] = 1;
        if (lines_.size() >= kMostLines) { ++left_out_; continue; }
        const sc::Entity& e = *list[f.which];
        Near n;
        n.who     = &e;
        n.which   = f.which;
        n.first   = static_cast<uint32_t>(lines_.size());
        n.content = e.ContentStamp();
        n.at      = e.GetTransform()->GetWorldMatrix();
        n.body    = f.p.body;
        draw(f.p, lines_);
        n.count   = static_cast<uint32_t>(lines_.size()) - n.first;
        near_.push_back(n);
    }
}

/// False: some of them have come, gone or got other shapes, and all are to be chosen again.
bool ColliderLines::redraw_moved(sc::Scene& scene, const From& from, bool& changed) {
    const auto& list = scene.EntitiesWithAny<sc::ColliderComponent>();
    if (list.size() != is_near_.size()) return false;
    for (Near& n : near_) {
        if (list[n.which].get() != n.who) return false;
        const sc::Entity& e = *n.who;
        const glm::mat4 at = e.GetTransform()->GetWorldMatrix();
        if (at == n.at && e.ContentStamp() == n.content && (!from.body || from.body(e) == n.body)) continue;
        Placed p;
        if (!place(e, from, p)) return false;
        one_.clear();
        draw(p, one_);
        if (one_.size() != n.count) return false;
        std::copy(one_.begin(), one_.end(), lines_.begin() + n.first);
        n.at      = at;
        n.content = e.ContentStamp();
        n.body    = p.body;
        changed   = true;
    }
    constexpr size_t kEachFrame = 1024;
    for (size_t k = 0; k < kEachFrame && to_ask_ > 0; ++k, --to_ask_) {
        turn_ = (turn_ + 1) % list.size();
        Placed p;
        if (!is_near_[turn_] && list[turn_] && place(*list[turn_], from, p) && glm::distance(from.eye, p.d.position) - p.reach <= kFar) return false;
    }
    return true;
}

bool ColliderLines::update(sc::Scene& scene, const From& from) {
    const uint64_t now = sc::Transform::ChangeStampCounter();      // what changes from here on is looked at the next time
    const bool playing = static_cast<bool>(from.body);
    const bool same = scene_ == &scene && solid_ == from.solid && triggers_ == from.triggers && playing_ == playing && only_ == from.only &&
                      models_ == from.models && glm::distance(from.eye, centre_) <= kAgain;
    bool changed = false;
    const size_t n = scene.EntitiesWithAny<sc::ColliderComponent>().size();
    if (now != looked_ || playing) to_ask_ = n;       // any of the far ones may have come near
    if (same && to_ask_ == 0 && n == is_near_.size()) return false;
    looked_ = now;
    if (same && redraw_moved(scene, from, changed)) return changed;

    scene_    = &scene;
    solid_    = from.solid;
    triggers_ = from.triggers;
    playing_  = playing;
    only_     = from.only;
    models_   = from.models;
    centre_   = from.eye;
    to_ask_   = 0;
    choose(scene, from);
    return true;
}

void ColliderLines::clear() { *this = ColliderLines{}; }

}  // namespace schizo::editor
