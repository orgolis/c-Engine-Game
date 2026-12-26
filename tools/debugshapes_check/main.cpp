// ============================================================================
// debugshapes_check -- the lines of View > Show say what the game goes by.
//
//   [1] colliders: known corners and lengths, and every line lies on the body that the
//       physics makes: rays at it hit there
//   [2] which ones: triggers in their own colour, far ones left out, the selected one alone
//   [3] kept from frame to frame: after a change they are what a new look at the scene gives
//   [4] in Play: where the body is, not where the object is
//   [5] lights, senses, navmesh, fog: cones and circles with known answers
//
// `debugshapes_check time` says how long it takes with 36,000 objects.
// ============================================================================
#include "debug_shapes.h"

#include "collider_body.h"
#include "collider_component.h"
#include "fog_volume_component.h"
#include "light_component.h"
#include "mesh_component.h"
#include "npc_agent_component.h"
#include "scene.h"
#include "transform.h"

#include "ai/navmesh.h"
#include "ecs/gameplay_stealth.h"
#include "ecs/gameplay_triggers.h"
#include "physics/jolt_physics.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

using namespace schizo::scene;
using schizo::editor::ColliderLines;
using schizo::editor::ModelEdges;
namespace lines = schizo::editor::lines;

namespace {

int g_passed = 0, g_failed = 0;
void check(bool ok, const std::string& what) {
    std::printf("  %s %s\n", ok ? "OK  " : "FAIL", what.c_str());
    (ok ? g_passed : g_failed)++;
}
bool near_to(const glm::vec3& a, const glm::vec3& b, float by = 1e-3f) { return glm::distance(a, b) <= by; }

/// How many of the lines' ends are at `p`.
int ends_at(const lines::List& list, const glm::vec3& p) {
    int n = 0;
    for (const auto& l : list) n += (near_to(l.a, p) ? 1 : 0) + (near_to(l.b, p) ? 1 : 0);
    return n;
}
/// How long the lines are along `dir`, all together.
float extent(const lines::List& list, const glm::vec3& dir) {
    float lo = 1e30f, hi = -1e30f;
    for (const auto& l : list)
        for (const glm::vec3& p : {l.a, l.b}) { lo = std::min(lo, glm::dot(p, dir)); hi = std::max(hi, glm::dot(p, dir)); }
    return hi - lo;
}
/// The same lines, in whatever order.
bool same(lines::List a, lines::List b) {
    const auto key = [](const gws::renderer::gpu::DebugLine& l) { return std::make_tuple(l.a.x, l.a.y, l.a.z, l.b.x, l.b.y, l.b.z, l.rgba); };
    const auto less = [&](const auto& x, const auto& y) { return key(x) < key(y); };
    std::sort(a.begin(), a.end(), less);
    std::sort(b.begin(), b.end(), less);
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](const auto& x, const auto& y) { return key(x) == key(y); });
}

std::shared_ptr<Entity> collider(Scene& scene, const std::string& name, ColliderShape shape, const glm::vec3& at) {
    auto e = scene.CreateEntity(name);
    e->GetTransform()->SetWorldPosition(at);
    e->AddComponent<ColliderComponent>(shape);
    return e;
}

/// Three-sided and lopsided: a mirrored or turned one is another one.
std::vector<glm::vec3> wedge() {
    const glm::vec3 a(-0.5f, 0.0f, -0.5f), b(1.5f, 0.0f, -0.5f), c(-0.5f, 0.0f, 0.7f), d(-0.5f, 1.0f, -0.5f);
    return {a, b, c, a, d, b, a, c, d, b, d, c};
}

void colliders_as_solid() {
    std::printf("[1] colliders\n");
    namespace ph = schizo::physics;
    Scene scene("colliders");
    const glm::quat turned = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    ColliderLines::From from;
    const ModelEdges model = schizo::editor::model_edges(wedge());
    from.model = [&](const std::string&) { return &model; };

    // A box 1 m a side, twice as wide and three times as deep, turned by 30 degrees. Its offset
    // is along the world's axes: that is how the physics takes it.
    auto box = collider(scene, "Box", ColliderShape::Box, {10.0f, 2.0f, -3.0f});
    box->GetTransform()->SetLocalScale({2.0f, 1.0f, 3.0f});
    box->GetTransform()->SetWorldRotation(turned);
    box->GetComponent<ColliderComponent>()->SetOffset({1.0f, 0.5f, 0.0f});
    ColliderLines kept;
    kept.update(scene, from);
    const float c = std::cos(glm::radians(30.0f)), s = std::sin(glm::radians(30.0f));
    int corners = 0;
    for (const float x : {-1.0f, 1.0f})
        for (const float y : {-0.5f, 0.5f})
            for (const float z : {-1.5f, 1.5f}) corners += ends_at(kept.all(), {11.0f + c * x + s * z, 2.5f + y, -3.0f - s * x + c * z}) == 3;
    check(kept.all().size() == 12 && corners == 8, "a turned and stretched box: its 12 sides meet in its 8 corners");

    scene.RemoveEntity(box);
    auto capsule = collider(scene, "Capsule", ColliderShape::Capsule, {0.0f, 0.0f, 0.0f});
    capsule->GetComponent<ColliderComponent>()->SetHeight(2.0f);
    capsule->GetTransform()->SetLocalScale({1.0f, 2.0f, 1.0f});
    kept.update(scene, from);
    check(std::abs(extent(kept.all(), {0, 1, 0}) - 5.0f) < 1e-3f && std::abs(extent(kept.all(), {1, 0, 0}) - 1.0f) < 1e-3f,
          "a capsule, 2 m between its ends and twice as high: 5 m long and 1 m thick");
    scene.RemoveEntity(capsule);

    // Every kind at once, turned, stretched and moved: a ray from outside at the middle of
    // each line hits the body there.
    struct Kind { const char* name; ColliderShape shape; };
    for (const Kind& k : {Kind{"box", ColliderShape::Box}, Kind{"sphere", ColliderShape::Sphere}, Kind{"capsule", ColliderShape::Capsule},
                          Kind{"cylinder", ColliderShape::Cylinder}, Kind{"mirrored model", ColliderShape::Mesh}}) {
        auto e = collider(scene, k.name, k.shape, {3.0f, 4.0f, 5.0f});
        e->SetMesh("wedge");
        e->GetTransform()->SetLocalScale(k.shape == ColliderShape::Mesh ? glm::vec3(-1.5f, 2.0f, 1.0f) : glm::vec3(1.5f, 2.0f, 1.0f));
        e->GetTransform()->SetWorldRotation(glm::normalize(glm::quat(0.8f, 0.3f, -0.4f, 0.2f)));
        const auto col = e->GetComponent<ColliderComponent>();
        col->SetOffset({0.2f, 0.7f, -0.4f});
        kept.update(scene, from);

        ph::PhysicsWorld world;
        world.init();
        ph::BodyDesc d;
        const bool shaped = schizo::editor::collider_body(*col, *e->GetTransform(), false, d);
        const ph::BodyId id = shaped ? world.add_body(d)
            : world.add_model_body(ph::PhysicsWorld::make_model_shape(wedge()), schizo::editor::mirrored_size(*e->GetTransform()), d);
        world.optimize();
        glm::vec3 middle(0.0f);
        for (const auto& l : kept.all()) middle += (l.a + l.b) * 0.5f;
        middle /= static_cast<float>(std::max<size_t>(kept.all().size(), 1));
        float worst = 0.0f;
        for (const auto& l : kept.all()) {
            const glm::vec3 p = (l.a + l.b) * 0.5f, out = glm::normalize(p - middle);
            const auto hit = world.raycast(p + out * 3.0f, -out, 6.0f);
            worst = std::max(worst, hit.hit ? glm::distance(hit.position, p) : 99.0f);
        }
        check(id != ph::kInvalidBody && !kept.all().empty() && worst < 0.04f,
              std::string("a turned ") + k.name + ": its lines lie on the body, at most " + std::to_string(worst) + " m off");
        scene.RemoveEntity(e);
    }

    auto many = wedge();
    while (many.size() <= 3 * ModelEdges::kMostTriangles) many.insert(many.end(), many.begin(), many.begin() + 12);
    check(model.sides.size() == 6 && schizo::editor::model_edges(many).sides.empty(), "a model's sides are drawn once, and none of one with too many triangles");
}

void which_ones() {
    std::printf("[2] which ones\n");
    Scene scene("which");
    auto solid   = collider(scene, "Wall", ColliderShape::Box, {0.0f, 0.0f, 0.0f});
    auto trigger = collider(scene, "Trap", ColliderShape::Box, {5.0f, 0.0f, 0.0f});
    trigger->GetComponent<ColliderComponent>()->SetTrigger(true);
    auto crate = collider(scene, "Crate", ColliderShape::Box, {0.0f, 0.0f, 5.0f});
    crate->GetComponent<ColliderComponent>()->SetDynamic(true);
    auto off = collider(scene, "Off", ColliderShape::Box, {0.0f, 0.0f, 9.0f});
    off->SetActive(false);
    auto far = collider(scene, "Far", ColliderShape::Box, {400.0f, 0.0f, 0.0f});
    auto wide = collider(scene, "Wide", ColliderShape::Box, {400.0f, 0.0f, 50.0f});      // its middle is as far, its edge is not
    wide->GetComponent<ColliderComponent>()->SetHalfExtents({390.0f, 1.0f, 1.0f});
    const auto of = [](const lines::List& list, uint32_t rgba) { return std::count_if(list.begin(), list.end(), [&](const auto& l) { return l.rgba == rgba; }); };

    ColliderLines kept;
    ColliderLines::From from;
    kept.update(scene, from);
    check(of(kept.all(), lines::kStill) == 24 && of(kept.all(), lines::kTrigger) == 12 && of(kept.all(), lines::kMoving) == 12 && kept.all().size() == 48,
          "solid ones, a trigger and a crate have colours of their own; one that is off or far away is left out");
    from.solid = false;
    kept.update(scene, from);
    check(of(kept.all(), lines::kTrigger) == 12 && kept.all().size() == 12, "the triggers alone");
    from.solid = true;
    from.triggers = false;
    kept.update(scene, from);
    check(of(kept.all(), lines::kTrigger) == 0 && kept.all().size() == 36, "and all but the triggers");
    from.eye = {395.0f, 0.0f, 0.0f};
    kept.update(scene, from);
    check(ends_at(kept.all(), {400.5f, 0.5f, 0.5f}) == 3, "the far one is there when the camera is");

    crate->SetParent(solid);
    from.only = solid->GetId();
    kept.update(scene, from);
    check(kept.all().size() == 24, "the selected object alone, with what belongs to it, however far away");

    schizo::editor::DebugShow show = schizo::editor::show_from_text("lights, fog,nonsense,,selected");
    check(show.lights && show.fog && show.only_selected && !show.colliders && !show.senses && schizo::editor::show_to_text(show) == "lights,fog,selected",
          "the switches as text");
}

void kept_lines() {
    std::printf("[3] kept from frame to frame\n");
    Scene scene("kept");
    std::vector<std::shared_ptr<Entity>> all;
    for (int i = 0; i < 3000; ++i)
        all.push_back(collider(scene, "C" + std::to_string(i), i % 3 == 0 ? ColliderShape::Sphere : ColliderShape::Box, {static_cast<float>(i % 60) * 10.0f, 0.0f, static_cast<float>(i / 60) * 10.0f}));
    ColliderLines kept;
    ColliderLines::From from;
    const auto as_new = [&] {
        ColliderLines fresh;
        fresh.update(scene, from);
        return same(kept.all(), fresh.all());
    };
    kept.update(scene, from);
    check(!kept.update(scene, from) && !kept.update(scene, from), "nothing has changed: nothing is done");

    auto parent = scene.CreateEntity("Parent");
    all[1]->SetParent(parent);
    kept.update(scene, from);
    parent->GetTransform()->SetWorldPosition({0.0f, 3.0f, 0.0f});
    check(kept.update(scene, from) && as_new(), "a parent moves, and its child's lines with it");
    all[1]->GetComponent<ColliderComponent>()->SetHalfExtents({2.0f, 1.0f, 1.0f});
    check(kept.update(scene, from) && as_new(), "another size");
    all[4]->GetComponent<ColliderComponent>()->SetShape(ColliderShape::Sphere);
    check(kept.update(scene, from) && as_new(), "another shape, with another number of lines");
    scene.RemoveEntity(all[2]);
    check(kept.update(scene, from) && as_new(), "one is taken away");
    all[2999]->GetTransform()->SetWorldPosition({20.0f, 5.0f, 20.0f});      // the last one of all, from far away
    int frames = 0;
    while (!kept.update(scene, from) && frames < 10) ++frames;
    check(frames < 10 && as_new(), "one comes from far away: there after " + std::to_string(frames + 1) + " frames, with nothing else moving");
}

void in_play() {
    std::printf("[4] in Play\n");
    Scene scene("play");
    auto door   = collider(scene, "Door", ColliderShape::Box, {0.0f, 0.0f, 0.0f});
    auto ghost  = collider(scene, "Ghost", ColliderShape::Box, {5.0f, 0.0f, 0.0f});
    auto player = collider(scene, "Player", ColliderShape::Box, {0.0f, 0.0f, 9.0f});
    player->GetTransform()->SetWorldRotation(glm::angleAxis(1.0f, glm::vec3(1.0f, 0.0f, 0.0f)));      // the capsule stays upright
    ColliderLines kept;
    ColliderLines::From from;
    float crouched = 1.0f;
    from.body = [&](const Entity& e) {
        ColliderLines::Body b;
        b.there = &e != ghost.get();
        b.position = &e == player.get() ? glm::vec3(0.0f, 0.0f, 9.0f) : glm::vec3(0.0f);
        if (&e == player.get()) b.height = crouched;
        return b;
    };
    kept.update(scene, from);
    door->GetTransform()->SetWorldPosition({0.0f, 20.0f, 0.0f});      // a script moves it, the physics does not know
    kept.update(scene, from);
    check(ends_at(kept.all(), {0.5f, 0.5f, 0.5f}) == 3 && ends_at(kept.all(), {0.5f, 20.5f, 0.5f}) == 0, "a door that a script has moved is drawn where one runs into it");
    check(std::count_if(kept.all().begin(), kept.all().end(), [](const auto& l) { return l.rgba == lines::kNoBody; }) == 12, "one without a body is grey");
    const auto height = [&] {
        lines::List of_player;
        for (const auto& l : kept.all()) if (l.a.z > 5.0f) of_player.push_back(l);
        return extent(of_player, {0, 1, 0});
    };
    const float standing = height();
    crouched = 0.4f;
    kept.update(scene, from);
    check(std::abs(standing - 2.0f) < 1e-3f && std::abs(height() - 1.4f) < 1e-3f, "the player is an upright capsule, and a shorter one when they crouch");
}

void the_others() {
    std::printf("[5] lights, senses, navmesh, fog\n");
    Scene scene("others");
    auto lamp = scene.CreateEntity("Spot");
    lamp->GetTransform()->SetWorldPosition({1.0f, 5.0f, 2.0f});
    lamp->AddComponent<LightComponent>(LightType::Spot);
    const auto light = lamp->GetComponent<LightComponent>();
    light->SetRange(12.0f);
    light->SetSpotAngles(20.0f, 40.0f);
    lines::List list;
    lines::light(list, *light);
    const glm::vec3 at(1.0f, 5.0f, 2.0f);
    float widest = 0.0f, farthest = 0.0f;
    int on_outer = 0, on_inner = 0;
    for (const auto& l : list) {
        const float r = glm::distance(l.b, at), a = glm::degrees(std::acos(std::clamp(glm::dot((l.b - at) / r, light->GetDirection()), -1.0f, 1.0f)));
        widest = std::max(widest, a);
        farthest = std::max(farthest, r);
        on_outer += std::abs(a - 40.0f) < 0.05f;
        on_inner += std::abs(a - 20.0f) < 0.05f;
    }
    check(std::abs(widest - 40.0f) < 0.05f && std::abs(farthest - 12.0f) < 1e-3f && on_outer >= 32 && on_inner >= 32,
          "a spot's two cones: 40 and 20 degrees to each side, 12 m long");

    // What lies just inside the lines is seen, what lies just outside is not.
    NpcAgentComponent agent;
    agent.sight_range = 15.0f;
    agent.sight_fov_deg = 100.0f;
    const glm::mat4 where = glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, 1.0f, -2.0f)) * glm::rotate(glm::mat4(1.0f), 0.7f, glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::vec3 eye(where[3]), ahead(where[2]);
    list.clear();
    lines::senses(list, agent, where, lines::Aware::Sees);
    int wrong = 0, rim = 0;
    for (const auto& l : list) {
        if (l.rgba != lines::kSees || std::abs(glm::distance(l.b, eye) - 15.0f) > 0.01f) continue;
        ++rim;
        const glm::vec3 to = l.b - eye;
        const auto sees = [&](const glm::vec3& p) { return schizo::ecs::can_see(eye, ahead, agent.sight_fov_deg, agent.sight_range, eye + p); };
        if (!sees(to * 0.99f + ahead * 0.1f) || sees(to * 1.01f)) ++wrong;
    }
    check(rim > 50 && wrong == 0, "an agent's sight ends where can_see() says (" + std::to_string(rim) + " points, " + std::to_string(wrong) + " wrong)");
    check(std::abs(extent(list, {1, 0, 0}) - 70.0f) < 1e-2f, "and its hearing 35 m all round");

    schizo::ecs::TriggerVolume volume;
    volume.half_extents = {1.0f, 2.0f, 3.0f};
    list.clear();
    lines::trigger(list, volume, {1.0f, 1.0f, 1.0f});
    check(list.size() == 12 && ends_at(list, {2.0f, 3.0f, 4.0f}) == 3 && list[0].rgba == lines::kTrigger, "a Trigger Volume's box");

    // Ground of 8 x 8 cells of 1 m, one of them closed, and a plate of two triangles beside it.
    schizo::ai::NavTerrain ground;
    ground.res = 8;
    ground.size = 8.0f;
    ground.heights.assign(81, 0.0f);
    ground.closed.assign(64, 0);
    ground.closed[3 * 8 + 3] = 3;
    schizo::ai::NavMesh nav;
    const uint64_t never = nav.version();
    nav.build({{20, 0, 0}, {20, 0, 1}, {21, 0, 0}, {21, 0, 0}, {20, 0, 1}, {21, 0, 1}}, 0.02f, {ground});
    list.clear();
    lines::navmesh(list, nav, glm::vec3(0.0f), 60.0f);
    const auto borders = std::count_if(list.begin(), list.end(), [](const auto& l) { return l.rgba == lines::kNavEdge; });
    check(borders == 32 + 4 + 4 && list.size() == static_cast<size_t>(8 * 9 * 2 + 64 - 1 + 5), "the navmesh: every side once, 40 of them at a border");
    list.clear();
    lines::navmesh(list, nav, {20.5f, 0.0f, 0.5f}, 3.0f);
    check(list.size() == 5, "only what is near");
    const uint64_t built = nav.version();
    nav.translate({1.0f, 0.0f, 0.0f});
    check(never == 0 && built != 0 && nav.version() != built, "and it says when it is another one");

    auto mist = scene.CreateEntity("Mist");
    mist->GetTransform()->SetWorldPosition({0.0f, 1.0f, 0.0f});
    mist->GetTransform()->SetLocalScale({2.0f, 1.0f, 1.0f});
    mist->AddComponent<FogVolumeComponent>();
    mist->GetComponent<FogVolumeComponent>()->SetSize({8.0f, 3.0f, 6.0f});
    mist->GetComponent<FogVolumeComponent>()->SetEdge(0.25f);
    list.clear();
    lines::fog_volume(list, *mist->GetComponent<FogVolumeComponent>(), mist->GetTransform()->GetWorldMatrix());
    check(list.size() == 24 && ends_at(list, {8.0f, 2.5f, 3.0f}) == 3 && ends_at(list, {6.0f, 2.125f, 2.25f}) == 3, "a fog volume, and the part of it that is thick");
    list.clear();
    lines::froxels(list, glm::lookAt(glm::vec3(0, 2, 0), glm::vec3(0, 2, -1), glm::vec3(0, 1, 0)), glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 1000.0f), 150.0f);
    const float corner = 150.0f / std::sqrt(3.0f);
    check(ends_at(list, {corner, 2.0f + corner, -corner}) >= 2, "the fog of a camera ends 150 m from it, also in the corners");
}

void how_long() {
    std::printf("[time] 36,000 objects\n");
    Scene scene("large");
    std::vector<std::shared_ptr<Entity>> all;
    for (int i = 0; i < 36000; ++i) all.push_back(collider(scene, "C", ColliderShape::Box, {static_cast<float>(i % 190) * 8.0f, 0.0f, static_cast<float>(i / 190) * 8.0f}));
    ColliderLines kept;
    ColliderLines::From from;
    from.eye = {760.0f, 2.0f, 760.0f};
    const auto ms = [&](auto&& what, int times) {
        const auto t = std::chrono::steady_clock::now();
        for (int i = 0; i < times; ++i) what(i);
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count() / times;
    };
    kept.update(scene, from);
    const size_t n = kept.all().size();
    std::printf("  choose all anew   %.3f ms (%zu lines)\n", ms([&](int i) { from.eye.x += i % 2 ? 30.0f : -30.0f; kept.update(scene, from); }, 20), n);
    std::printf("  nothing changed   %.4f ms\n", ms([&](int) { kept.update(scene, from); }, 1000));
    std::printf("  one moves         %.3f ms\n", ms([&](int i) { all[18000]->GetTransform()->SetLocalPosition({760.0f, static_cast<float>(i % 10), 752.0f}); kept.update(scene, from); }, 200));
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== debugshapes_check ===\n");
    if (argc > 1 && std::string(argv[1]) == "time") { how_long(); return 0; }
    colliders_as_solid();
    which_ones();
    kept_lines();
    in_play();
    the_others();
    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    if (g_failed) std::printf("FAIL debugshapes_check\n");
    return g_failed ? 1 : 0;
}
