// ============================================================================
// playphysics_check -- what has a collider collides, however large the map is.
//
// Play builds a physics world out of the scene. On a large map two things went wrong in
// there without a word. Its trees took every place that world had, and the houses that came
// after them were air. And every house made the shape of its model anew, in its own size,
// so that a city of eight thousand of them took a quarter of a minute to start.
//
// The editor's own play manager is started here, without a window:
//   [1] a wood with more trees than there used to be places, and houses behind it
//   [2] one model in two thousand sizes, turned and mirrored: rays hit each of them where
//       its triangles are, and its file is read once
//   [3] a crate that a game throws: there at once, and new when its file has changed
//   [4] a model that is missing is said, one without any height is as solid as the others
//   [5] an object that is mirrored, by itself or by a parent, has a turn that is one
//   [6] many models got ready while somebody edits: stopped halfway, and Play begun meanwhile
//   [7] prefabs placed while playing: solid, by a script and by a Spawner, and gone after Stop
//   [8] a saved game: everything is changed, the scene starts again, and loading brings it back
//   [9] a large map begins with what is near: the rest comes while it runs, nobody falls
//       through what is missing, and in the end it is the same world as all at once
// ============================================================================
#include "ability_objects.h"
#include "ecs_bridge.h"
#include "project_paths.h"
#include "scene_playback_manager.h"
#include "scene_serializer.h"
#include "world_save.h"

#include "collider_component.h"
#include "entity.h"
#include "foliage.h"
#include "mesh_component.h"
#include "scene.h"
#include "terrain_component.h"
#include "transform.h"

#include "ecs/gameplay_attributes.h"
#include "ecs/gameplay_effects.h"
#include "ecs/gameplay_savegame.h"
#include "ecs/gameplay_npc.h"
#include "jobs/job_system.h"
#include "physics/jolt_physics.h"
#include "physics/shape_cache.h"
#include "profiler/live_switches.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace schizo::scene;
using schizo::editor::ScenePlaybackManager;
namespace fs = std::filesystem;

namespace {

int g_passed = 0, g_failed = 0;
void check(bool ok, const std::string& what) {
    std::printf("  %s %s\n", ok ? "OK  " : "FAIL", what.c_str());
    (ok ? g_passed : g_failed)++;
}

double ms_since(std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); }

constexpr int kSide = 40;      // squares a side of the hilly roof below

float roof(int x, int z) { return 0.6f + 0.1f * std::sin(0.7f * static_cast<float>(x)) * std::cos(0.9f * static_cast<float>(z)); }

/// A box one metre wide with a hilly roof of 3,200 triangles, its floor at y = 0.
void write_house(const fs::path& file, float height = 1.0f) {
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    for (int z = 0; z <= kSide; ++z)
        for (int x = 0; x <= kSide; ++x)
            f << "v " << static_cast<float>(x) / kSide - 0.5f << ' ' << roof(x, z) * height << ' ' << static_cast<float>(z) / kSide - 0.5f << '\n';
    const auto at = [](int x, int z) { return z * (kSide + 1) + x + 1; };
    for (int z = 0; z < kSide; ++z)
        for (int x = 0; x < kSide; ++x)
            f << "f " << at(x, z) << ' ' << at(x, z + 1) << ' ' << at(x + 1, z + 1) << ' ' << at(x + 1, z) << '\n';
    f << "v -0.5 0 -0.5\nv 0.5 0 -0.5\nv 0.5 0 0.5\nv -0.5 0 0.5\nf -4 -3 -2 -1\n";
}

/// A hilly plate of 5,000 triangles and 30 m, as a .glb that says how large it is. Its middle
/// is at `at` in the model itself, as the tiles of a city have it.
constexpr float kPlate = 30.0f;
void write_plate(const fs::path& file, const glm::vec3& at, float hill) {
    constexpr int n = 50;
    std::vector<glm::vec3> points;
    std::vector<uint32_t>  corners;
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (int z = 0; z <= n; ++z)
        for (int x = 0; x <= n; ++x) {
            points.push_back(at + glm::vec3((static_cast<float>(x) / n - 0.5f) * kPlate, hill * std::sin(0.3f * static_cast<float>(x)), (static_cast<float>(z) / n - 0.5f) * kPlate));
            lo = glm::min(lo, points.back());
            hi = glm::max(hi, points.back());
        }
    for (uint32_t z = 0; z < n; ++z)
        for (uint32_t x = 0; x < n; ++x) {
            const uint32_t a = z * (n + 1) + x, b = a + n + 1;
            for (const uint32_t c : {a, b, a + 1, a + 1, b, b + 1}) corners.push_back(c);
        }
    const size_t p = points.size() * sizeof(glm::vec3), c = corners.size() * sizeof(uint32_t);
    char json[1024];
    std::snprintf(json, sizeof json, R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
                  R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],"buffers":[{"byteLength":%zu}],)"
                  R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":%zu},{"buffer":0,"byteOffset":%zu,"byteLength":%zu}],)"
                  R"("accessors":[{"bufferView":0,"componentType":5126,"count":%zu,"type":"VEC3","min":[%.9g,%.9g,%.9g],"max":[%.9g,%.9g,%.9g]},)"
                  R"({"bufferView":1,"componentType":5125,"count":%zu,"type":"SCALAR"}]})",
                  p + c, p, p, c, points.size(), lo.x, lo.y, lo.z, hi.x, hi.y, hi.z, corners.size());
    std::string text = json;
    while (text.size() % 4) text += ' ';
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    const auto put32 = [&](size_t v) { const uint32_t w = static_cast<uint32_t>(v); f.write(reinterpret_cast<const char*>(&w), 4); };
    put32(0x46546C67); put32(2); put32(12 + 8 + text.size() + 8 + p + c);
    put32(text.size()); put32(0x4E4F534A); f << text;
    put32(p + c); put32(0x004E4942);
    f.write(reinterpret_cast<const char*>(points.data()), static_cast<std::streamsize>(p));
    f.write(reinterpret_cast<const char*>(corners.data()), static_cast<std::streamsize>(c));
}

std::shared_ptr<Scene> new_scene(const char* name) {
    auto scene = std::make_shared<Scene>(name);
    auto player = scene->CreateEntity("Player");
    player->GetTransform()->SetWorldPosition({0.0f, 200.0f, 0.0f});
    player->AddComponent<ColliderComponent>(ColliderShape::Capsule);
    return scene;
}

std::shared_ptr<Entity> put(Scene& scene, const std::string& name, const glm::vec3& at, ColliderShape shape, const std::string& model = {}) {
    auto e = scene.CreateEntity(name);
    e->GetTransform()->SetWorldPosition(at);
    e->AddComponent<ColliderComponent>(shape);
    if (!model.empty()) e->GetMeshComponent()->mesh_path = model;
    return e;
}

/// Whose is what a ray straight down meets, and how high up?
struct Below { uint32_t whose = 0; float y = 0.0f; };
Below below(ScenePlaybackManager& play, const glm::vec3& from) {
    const auto hit = play.GetPhysicsWorld()->raycast(from, {0.0f, -1.0f, 0.0f}, 2000.0f);
    return hit.hit ? Below{play.EntityForBody(hit.body), hit.position.y} : Below{};
}

}  // namespace

int main() {
    gws::jobs::JobSystem::instance().init();
    const fs::path folder = fs::temp_directory_path() / "gws_playphysics_check";
    std::error_code ec;
    fs::remove_all(folder, ec);
    fs::create_directories(folder);
    const std::string house = (folder / "house.obj").generic_string(), crate = (folder / "crate.obj").generic_string();
    write_house(folder / "house.obj");
    write_house(folder / "crate.obj");

    std::printf("playphysics_check\n[1] a wood, and houses behind it\n");
    {
        auto scene = new_scene("Wood");
        auto ground = scene->CreateEntity("Ground");
        auto terrain = ground->AddComponent<TerrainComponent>(64, 1000.0f);
        auto wood = ground->AddComponent<FoliageComponent>();
        FoliageLayer trees;
        trees.density = 8.0f;
        wood->MutableLayers().assign(1, trees);
        const size_t count = wood->Scatter(*terrain)[0].count;
        std::vector<std::shared_ptr<Entity>> houses;
        for (int i = 0; i < 100; ++i) {
            houses.push_back(put(*scene, "House", {(i % 10) * 90.0f - 405.0f, 30.0f, (i / 10) * 90.0f - 405.0f}, ColliderShape::Box));
            houses.back()->GetComponent<ColliderComponent>()->SetHalfExtents(glm::vec3(10.0f));
        }
        ScenePlaybackManager play;
        const auto t = std::chrono::steady_clock::now();
        const bool started = play.StartPlayback(scene);
        std::printf("     %zu trees, ready to play after %.0f ms\n", count, ms_since(t));
        size_t solid = 0, trunks = 0, tried = 0;
        for (const auto& h : houses) solid += started && below(play, h->GetTransform()->GetWorldPosition() + glm::vec3(3.0f, 50.0f, 2.0f)).whose == h->GetId();
        if (started) for (const auto& cell : wood->Scatter(*terrain)[0].cells)
            for (size_t i = 0; i < cell.items.size(); i += 97, ++tried)     // a ray into the side of some trunks
                trunks += play.GetPhysicsWorld()->raycast(cell.items[i].pos + glm::vec3(3.0f, 1.0f, 0.0f), {-1.0f, 0.0f, 0.0f}, 3.0f).hit;
        check(started && count > 66000, "there are more trees than the 65,536 places there used to be");
        check(solid == houses.size(), std::to_string(solid) + " of 100 houses stop a ray");
        check(tried > 500 && trunks == tried, std::to_string(trunks) + " of " + std::to_string(tried) + " trunks stop one");
        check(started && play.WithoutCollision() == 0, "nothing was left without a place");
        const auto late = put(*scene, "Late", {0.0f, 80.0f, 0.0f}, ColliderShape::Box);
        check(started && play.AddRuntimeBody(late) && below(play, {0.1f, 100.0f, 0.1f}).whose == late->GetId(), "and there is one for what the game makes");
        play.StopPlayback();
    }

    std::printf("[2] one model in two thousand sizes\n");
    {
        auto scene = new_scene("City");
        std::vector<std::shared_ptr<Entity>> houses;
        for (int i = 0; i < 2000; ++i) {
            auto h = put(*scene, "House", {(i % 50) * 30.0f, 0.01f * static_cast<float>(i % 7), (i / 50) * 30.0f}, ColliderShape::Mesh, house);
            const float mirrored = i % 5 == 4 ? -1.0f : 1.0f;
            h->GetTransform()->SetLocalScale({mirrored * (3.0f + 0.005f * static_cast<float>(i)), 2.0f + 0.01f * static_cast<float>(i % 900), 15.0f - 0.004f * static_cast<float>(i)});
            h->GetTransform()->SetWorldRotation(glm::angleAxis(0.37f * static_cast<float>(i), glm::vec3(0.0f, 1.0f, 0.0f)));
            if (i % 11 == 0) h->GetTransform()->SetLocalScale(glm::vec3(1.0f));
            houses.push_back(h);
        }
        ScenePlaybackManager play;
        const auto look = [&](ScenePlaybackManager& playing, const char* when) {
            size_t rays = 0, right = 0;
            float worst = 0.0f;
            for (size_t i = 0; i < houses.size(); ++i)
                for (int k = 0; k < 3; ++k) {
                    const int x = 1 + static_cast<int>((i * 7 + static_cast<size_t>(k) * 13) % (kSide - 1)), z = 1 + static_cast<int>((i * 3 + static_cast<size_t>(k) * 17) % (kSide - 1));
                    // A hair beside the corner of the roof: exactly there a ray may find the gap between its triangles.
                    const glm::vec3 want(houses[i]->GetTransform()->GetWorldMatrix() * glm::vec4((static_cast<float>(x) + 0.002f) / kSide - 0.5f, roof(x, z), (static_cast<float>(z) + 0.003f) / kSide - 0.5f, 1.0f));
                    const Below b = below(playing, {want.x, 100.0f, want.z});
                    ++rays;
                    right += b.whose == houses[i]->GetId() && std::fabs(b.y - want.y) < 0.01f;
                    if (b.whose == houses[i]->GetId()) worst = std::max(worst, std::fabs(b.y - want.y));
                }
            check(right == rays, std::string(when) + ": " + std::to_string(right) + " of " + std::to_string(rays) + " rays end on the roof they should (" + std::to_string(worst) + " m off at most)");
        };
        auto t = std::chrono::steady_clock::now();
        const bool started = play.StartPlayback(scene);
        const double first = ms_since(t);
        check(started && play.ModelsRead() == 1 && play.ModelsKept() == 0, "its file is read once");
        if (started) look(play, "the first Play");
        play.StopPlayback();
        t = std::chrono::steady_clock::now();
        const bool again = play.StartPlayback(scene);
        const double second = ms_since(t);
        check(again && play.ModelsRead() == 0 && play.ModelsKept() == 1, "and not again for the next Play");
        if (again) look(play, "the second");
        play.StopPlayback();
        // Each house's own copy of the 3,200 triangles took 1.7 ms and more: about four seconds.
        std::printf("     ready to play after %.0f ms, the second time after %.0f ms\n", first, second);
        check(first < 1500.0 && second < 1500.0, "in a moment both times");

        // Got ready while somebody edits.
        ScenePlaybackManager other;
        const uint64_t sign = ScenePlaybackManager::PhysicsPrepareSignature(*scene);
        houses[3]->GetTransform()->SetLocalScale(glm::vec3(4.0f));
        check(ScenePlaybackManager::PhysicsPrepareSignature(*scene) == sign, "another size of a house is nothing to get ready for");
        if (auto work = other.PreparePhysics(scene)) work({});
        other.MergePreparedColliders();
        const bool ready = other.StartPlayback(scene);
        check(ready && other.ModelsRead() == 0 && other.ModelsKept() == 1, "what was got ready before is not read in Play");
        if (ready) look(other, "got ready before");
        other.StopPlayback();
    }

    std::printf("[3] a crate that is thrown\n");
    {
        auto scene = new_scene("Hall");
        put(*scene, "Floor", {0.0f, -10.0f, 0.0f}, ColliderShape::Box)->GetComponent<ColliderComponent>()->SetHalfExtents({50.0f, 10.0f, 50.0f});
        put(*scene, "Still crate", {20.0f, 0.0f, 0.0f}, ColliderShape::Mesh, crate);
        ScenePlaybackManager play;
        const bool started = play.StartPlayback(scene);
        const auto thrown = [&](float x, float size) {      // how high up is its middle when it lies still?
            auto c = put(*scene, "Crate", {x, 6.0f, 0.0f}, ColliderShape::Mesh, crate);
            c->GetTransform()->SetLocalScale(glm::vec3(size));
            c->GetComponent<ColliderComponent>()->SetDynamic(true);
            c->GetComponent<ColliderComponent>()->SetBounce(0.0f);
            if (!started || !play.AddRuntimeBody(c)) return -1.0f;
            for (int i = 0; i < 240; ++i) play.GetPhysicsWorld()->step(1.0f / 60.0f);
            return play.GetPhysicsWorld()->get_state(play.BodyForEntity(c->GetId())).position.y;
        };
        const float small = thrown(0.0f, 1.0f), large = thrown(5.0f, 3.0f);
        check(std::fabs(small) < 0.05f && std::fabs(large) < 0.05f, "it falls and lies on its floor, in two sizes");
        const Below on_large = below(play, {5.0f, 20.0f, 0.0f});
        check(on_large.y > 1.5f && on_large.y < 2.2f, "three times the size is three times as high (" + std::to_string(on_large.y) + " m)");
        write_house(folder / "crate.obj", 3.0f);
        fs::last_write_time(folder / "crate.obj", fs::last_write_time(folder / "crate.obj") + std::chrono::seconds(3), ec);
        thrown(10.0f, 1.0f);
        const Below tall = below(play, {10.0f, 20.0f, 0.0f});
        check(tall.y > 1.5f && tall.y < 2.2f, "after its file has changed the next one is the new crate (" + std::to_string(tall.y) + " m high)");
        play.StopPlayback();
    }

    std::printf("[4] a model that is missing, and one without any height\n");
    {
        auto scene = new_scene("Odd");
        put(*scene, "Missing", {0.0f, 0.0f, 0.0f}, ColliderShape::Mesh, (folder / "not_there.obj").generic_string());
        put(*scene, "No model", {5.0f, 0.0f, 0.0f}, ColliderShape::Mesh);
        const auto flat = put(*scene, "Flat", {10.0f, 0.0f, 0.0f}, ColliderShape::Mesh, house);
        flat->GetTransform()->SetLocalScale({1.0f, 0.0f, 1.0f});
        const auto good = put(*scene, "Good", {15.0f, 0.0f, 0.0f}, ColliderShape::Mesh, house);
        ScenePlaybackManager play;
        const bool started = play.StartPlayback(scene);
        check(started && below(play, {15.0f, 20.0f, 0.0f}).whose == good->GetId() && below(play, {0.0f, 20.0f, 0.0f}).whose == 0, "the one beside them is there, and Play goes on");
        check(started && play.WithoutCollision() == 2, std::to_string(play.WithoutCollision()) + " are said to have no collision (2: the two without a model)");
        const Below plate = started ? below(play, {10.0f, 20.0f, 0.0f}) : Below{};
        check(plate.whose == flat->GetId() && std::fabs(plate.y) < 0.01f, "the flat one is something to stand on");
        play.StopPlayback();
    }

    std::printf("[5] the turn of what is mirrored\n");
    {
        // The turn, and along its axes the size with its signs: together they are the matrix.
        const auto off = [](const Transform& t) {
            const glm::mat3 is(t.GetWorldMatrix()), turned = glm::mat3_cast(t.GetWorldRotation());
            float worst = std::fabs(glm::determinant(turned) - 1.0f);
            for (int i = 0; i < 3; ++i) worst = std::max(worst, glm::length(is[i] - turned[i] * glm::dot(is[i], turned[i])));
            return worst;
        };
        auto scene = new_scene("Mirrors");
        float own = 0.0f, parents = 0.0f, back = 0.0f, flat = 0.0f;
        for (int i = 0; i < 64; ++i) {
            const auto sign = [&](int bit) { return (i >> bit) & 1 ? -1.0f : 1.0f; };
            const auto turn = [&](float k) { return glm::angleAxis(k * static_cast<float>(i + 1), glm::normalize(glm::vec3(std::sin(k * 7.0f), 0.4f, std::cos(k * 3.0f)))); };
            const auto parent = scene->CreateEntity("Parent"), child = scene->CreateEntity("Child");
            parent->GetTransform()->SetLocalScale(glm::vec3(sign(3), sign(4), sign(5)) * 2.0f);      // (as large along each axis: no shear)
            parent->GetTransform()->SetLocalRotation(turn(0.7f));
            child->GetTransform()->SetLocalScale({sign(0) * 0.5f, sign(1) * 3.0f, sign(2) * 1.5f});
            child->GetTransform()->SetLocalRotation(turn(1.3f));
            own = std::max(own, off(*child->GetTransform()));
            // Given its own turn again, an object that is mirrored along one axis stays as it is.
            if ((i & 7) == 0 || (i & 7) == 1 || (i & 7) == 2 || (i & 7) == 4 || (i & 7) == 7) {
                const glm::mat4 was = child->GetTransform()->GetWorldMatrix();
                child->GetTransform()->SetWorldRotation(child->GetTransform()->GetWorldRotation());
                for (int c = 0; c < 3; ++c) back = std::max(back, glm::length(was[c] - child->GetTransform()->GetWorldMatrix()[c]));
            }
            child->SetParent(parent);
            parents = std::max(parents, off(*child->GetTransform()));
            child->GetTransform()->SetLocalScale({1.0f, 0.0f, 1.0f});
            const glm::quat q = child->GetTransform()->GetWorldRotation();
            flat = std::max(flat, std::isfinite(q.w) ? std::fabs(glm::dot(q, q) - 1.0f) : 1.0f);
        }
        check(own < 1e-4f, "eight ways to be mirrored (" + std::to_string(own) + " off at most)");
        check(back < 1e-4f, "and none is changed by being given its own turn (" + std::to_string(back) + ")");
        check(parents < 1e-4f, "by a parent as well (" + std::to_string(parents) + ")");
        check(flat < 1e-4f, "one without any height has one too");
    }

    std::printf("[6] many models, got ready while somebody edits\n");
    {
        constexpr size_t kModels = 40;
        auto scene = new_scene("Street");
        std::vector<std::shared_ptr<Entity>> street;
        const auto tall = [](size_t i) { return 1.0f + 0.1f * static_cast<float>(i); };
        for (size_t i = 0; i < kModels; ++i) {
            const fs::path file = folder / ("street" + std::to_string(i) + ".obj");
            write_house(file, tall(i));
            street.push_back(put(*scene, "House", {3.0f * static_cast<float>(i), 0.0f, 0.0f}, ColliderShape::Mesh, file.generic_string()));
        }
        const auto look = [&](ScenePlaybackManager& playing) {      // each house by its own height
            size_t right = 0;
            for (size_t i = 0; i < kModels; ++i) {
                const Below b = below(playing, {3.0f * static_cast<float>(i) + 0.002f / kSide, 100.0f, 0.003f / kSide});
                right += b.whose == street[i]->GetId() && std::fabs(b.y - roof(kSide / 2, kSide / 2) * tall(i)) < 0.01f;
            }
            return right;
        };
        ScenePlaybackManager all, some, none, during;
        if (auto work = all.PreparePhysics(scene)) work({});
        all.MergePreparedColliders();
        check(all.StartPlayback(scene) && all.ModelsKept() == kModels && look(all) == kModels, "all of them are ready, each with its own shape");
        all.StopPlayback();

        // Asked before a model and after its file was read: at the thirtieth time fifteen are done at most.
        std::atomic<int> asked{0};
        if (auto work = some.PreparePhysics(scene)) work([&] { return ++asked > 30; });
        some.MergePreparedColliders();
        const bool played = some.StartPlayback(scene);
        check(played && some.ModelsKept() > 0 && some.ModelsKept() <= 15 && some.ModelsKept() + some.ModelsRead() == kModels,
              "stopped on the way: " + std::to_string(some.ModelsKept()) + " are ready, and Play reads the others");
        check(played && look(some) == kModels, "and all of them are solid");
        some.StopPlayback();

        if (auto work = none.PreparePhysics(scene)) { none.StopPreparing(); work({}); }
        none.MergePreparedColliders();
        check(none.StartPlayback(scene) && none.ModelsKept() == 0, "stopped before it began, it does nothing");
        none.StopPlayback();

        // Play while it runs: the one takes what is ready, the other ends.
        auto work = during.PreparePhysics(scene);
        std::atomic<bool> begun{false}, go{false};
        std::thread behind([&] { work([&] { begun = true; while (!go) std::this_thread::yield(); return false; }); });
        while (!begun) std::this_thread::yield();
        const bool meanwhile = during.StartPlayback(scene);      // says stop; only then do the others go on
        go = true;
        behind.join();
        during.MergePreparedColliders();
        check(meanwhile && during.ModelsRead() == kModels && look(during) == kModels, "Play that begins meanwhile has all of them");
        during.StopPlayback();
        const bool again = during.StartPlayback(scene);
        check(again && during.ModelsKept() == kModels && look(during) == kModels, "and the next one too");
        during.StopPlayback();
    }

    std::printf("[7] prefabs placed while playing\n");
    {
        namespace ecs = schizo::ecs;
        using namespace schizo::editor;
        const fs::path before = project_root();
        set_project_root(folder);
        EcsSceneBridge bridge;
        ScenePlaybackManager play;
        auto scene = new_scene("Farm");
        put(*scene, "Floor", {0.0f, -10.0f, 0.0f}, ColliderShape::Box)->GetComponent<ColliderComponent>()->SetHalfExtents({50.0f, 10.0f, 50.0f});
        {   // A post one metre thick and two high, with health.
            auto drawing = std::make_shared<Scene>("Drawing");
            auto post = put(*drawing, "Post", {}, ColliderShape::Box);
            post->GetComponent<ColliderComponent>()->SetHalfExtents({0.5f, 1.0f, 0.5f});
            bridge.sync_and_run(drawing);
            bridge.world().add<ecs::AttributeSet>(static_cast<ecs::Entity>(bridge.components_of(*post).entity)).define("Health", 10.0f);
            SceneSerializer::SavePrefab((folder / "post.prefab").string(), post, &bridge);
        }
        auto nest = scene->CreateEntity("Nest");
        nest->GetTransform()->SetWorldPosition({20.0f, 1.0f, 0.0f});
        auto& w = bridge.world();
        bridge.sync_and_run(scene);
        w.add<ecs::Spawner>(static_cast<ecs::Entity>(bridge.components_of(*nest).entity), ecs::Spawner{"post.prefab", 3, 0.1f, 6.0f, 0.0f, 0});
        const size_t from_the_start = scene->GetEntities().size();
        const auto posts = [&] {
            std::vector<std::shared_ptr<Entity>> all;
            for (const auto& e : scene->GetEntities()) if (e && e->GetName().starts_with("Post")) all.push_back(e);
            return all;
        };
        const auto run = [&](int frames) {
            for (int i = 0; i < frames; ++i) {
                bridge.sync_and_run(scene);
                ecs::tick_spawners(w, 0.05f);
                tick_ability_objects(scene, bridge, play, 0.05f);
            }
        };
        check(!place_prefab(scene, bridge, play, "post.prefab", {}, glm::quat(1, 0, 0, 0)), "while nobody plays nothing is placed");
        const bool started = play.StartPlayback(scene);
        const auto post = place_prefab(scene, bridge, play, "post.prefab", {-20.0f, 1.0f, 0.0f}, glm::quat(1, 0, 0, 0));
        const Below on_top = started ? below(play, {-20.0f, 50.0f, 0.0f}) : Below{};
        check(post && on_top.whose == post->GetId() && std::fabs(on_top.y - 2.0f) < 0.01f, "one placed by a script is there and solid at once");
        check(!place_prefab(scene, bridge, play, "../post.prefab", {}, glm::quat(1, 0, 0, 0)) &&
              !place_prefab(scene, bridge, play, "none.prefab", {}, glm::quat(1, 0, 0, 0)), "none from outside the project, and none that is missing");
        run(40);
        auto all = posts();
        bool spread = true, solid = true;
        for (size_t i = 0; i < all.size(); ++i) {
            const glm::vec3 p = all[i]->GetTransform()->GetWorldPosition();
            solid = solid && below(play, p + glm::vec3(0.0f, 20.0f, 0.0f)).whose == all[i]->GetId();
            for (size_t k = 0; k < i; ++k) spread = spread && glm::distance(p, all[k]->GetTransform()->GetWorldPosition()) > 1.0f;
        }
        check(all.size() == 4 && spread && solid, "a Spawner places three, each in a place of its own, and stops (" + std::to_string(all.size() - 1) + ")");
        const uint32_t killed = all.back()->GetId();
        w.get<ecs::AttributeSet>(static_cast<ecs::Entity>(bridge.components_of(*all.back(), true).entity)).set("Health", 0.0f);
        run(1);
        const bool gone = !scene->GetEntityById(killed) && posts().size() == 3;
        run(10);
        check(gone && posts().size() == 4, "one that is killed goes, and another one comes");
        clear_ability_objects(scene, bridge, play);
        play.StopPlayback();
        check(scene->GetEntities().size() == from_the_start, "after Stop the scene is what it was");
        set_project_root(before);
    }

    std::printf("\n[8] a saved game holds the world\n");
    {
        namespace ecs = schizo::ecs;
        using namespace schizo::editor;
        const fs::path before = project_root();
        set_project_root(folder);                       // post.prefab is there from [7]
        EcsSceneBridge bridge;
        ScenePlaybackManager play;
        auto scene = new_scene("Village");
        auto& w = bridge.world();
        const auto named = [&](const char* name) { return scene->GetEntityByName(name); };
        const auto entity = [&](const std::shared_ptr<Entity>& e) { return static_cast<ecs::Entity>(bridge.components_of(*e, true).entity); };
        const auto health = [&](const char* name) {
            const auto e = named(name);
            const auto* a = e ? w.try_get<ecs::AttributeSet>(entity(e)) : nullptr;
            return a ? a->get("Health", -1.0f) : -1.0f;
        };
        put(*scene, "Floor", {0.0f, -10.0f, 0.0f}, ColliderShape::Box)->GetComponent<ColliderComponent>()->SetHalfExtents({50.0f, 10.0f, 50.0f});
        for (const char* name : {"Crate", "Wall", "Door", "Lamp", "Still"}) {
            const float x = name[0] == 'C' ? 4.0f : name[0] == 'W' ? 8.0f : name[0] == 'D' ? 12.0f : name[0] == 'L' ? 16.0f : 20.0f;
            put(*scene, name, {x, 0.5f, 0.0f}, ColliderShape::Box)->GetComponent<ColliderComponent>()->SetHalfExtents({0.5f, 0.5f, 0.5f});
        }
        named("Lamp")->SetActive(false);
        for (const auto& e : scene->GetEntities()) e->EnsurePermanentId();
        bridge.sync_and_run(scene);
        w.add<ecs::AttributeSet>(entity(named("Crate"))).define("Health", 100.0f);
        w.add<ecs::AttributeSet>(entity(named("Still"))).define("Health", 100.0f);
        const std::string file = (folder / "village.scene").string();
        bridge.save_gameplay(scene, file + ".gameplay");

        // A game: a crate is pushed and hit, a wall falls, a door opens, a lamp goes on, a post is set.
        check(play.StartPlayback(scene), "the scene plays");
        auto* player = play.GetPlayerEntity();
        w.add<ecs::AttributeSet>(entity(player->shared_from_this())).define("Health", 100.0f);
        named("Crate")->GetTransform()->SetLocalPosition({4.0f, 0.5f, 10.0f});
        named("Crate")->GetTransform()->SetLocalRotation(glm::quat(0, 0, 1, 0));     // half a turn: exact as text
        w.get<ecs::AttributeSet>(entity(named("Crate"))).set("Health", 40.0f);
        ecs::GameplayEffect ward;                                   // for ten seconds: a saved game is without it
        ward.name = "ward";
        ward.duration_type = ecs::EffectDurationType::Duration;
        ward.duration = 10.0f;
        ward.revert_on_end = true;
        ward.modifiers.push_back({"Health", ecs::EffectOp::Add, 25.0f});
        ecs::apply_effect(w, entity(named("Crate")), ward);
        scene->RemoveEntity(named("Wall"));
        named("Door")->SetActive(false);
        named("Lamp")->SetActive(true);
        named("Lamp")->SetParent(named("Crate"));
        const auto post = place_prefab(scene, bridge, play, "post.prefab", {-20.0f, 1.0f, 3.0f}, glm::quat(1, 0, 0, 0));
        bridge.sync_and_run(scene);
        w.get<ecs::AttributeSet>(entity(post)).set("Health", 3.0f);
        w.get<ecs::AttributeSet>(entity(player->shared_from_this())).set("Health", 55.0f);
        bridge.set_world_flag("bridge.down", 3);
        play.TeleportPlayer({5.0f, 2.0f, -7.0f}, glm::quat(1, 0, 0, 0));
        const glm::vec3 lamp = named("Lamp")->GetTransform()->GetWorldPosition();
        const uint32_t  crate_id = named("Crate")->GetId();
        const auto keeps = [&](uint32_t id) { return id == crate_id ? std::string("opened\ttwice") : std::string(); };
        const std::string text = save_world(play, bridge, scene, file, keeps).to_text();
        check(text.find("Still") == std::string::npos &&
              text.find("OBJECT x" + std::to_string(named("Still")->GetPermanentId())) == std::string::npos,
              "what is as the scene has it is not in the file");

        // The game goes on, and then its scene begins again.
        named("Crate")->GetTransform()->SetLocalPosition({0.0f, 30.0f, 0.0f});
        bridge.set_world_flag("bridge.down", 9);
        clear_ability_objects(scene, bridge, play);
        play.StopPlayback();
        bridge.clear_play();
        bridge.load_gameplay(scene, file + ".gameplay");
        check(named("Wall") && !named("Lamp")->IsActive() && health("Crate") == 100.0f, "started again, the scene is what its file says");
        play.StartPlayback(scene);
        bridge.sync_and_run(scene);

        ecs::PlaySave save;
        const bool read = ecs::PlaySave::from_text(text, save);
        const auto loaded = load_world(save, play, bridge, scene);
        bridge.sync_and_run(scene);
        const auto near_to = [](const glm::vec3& a, const glm::vec3& b) { return glm::distance(a, b) < 1e-3f; };
        const auto& crate = *named("Crate")->GetTransform();
        check(read && near_to(crate.GetWorldPosition(), {4.0f, 0.5f, 10.0f}) &&
              below(play, {4.0f, 20.0f, 10.0f}).whose == named("Crate")->GetId() && below(play, {4.0f, 20.0f, 0.0f}).whose != named("Crate")->GetId(),
              "what was pushed is where it was pushed to, and solid there and nowhere else");
        check(!named("Wall") && below(play, {8.0f, 20.0f, 0.0f}).whose == named("Floor")->GetId(), "what was destroyed is gone, and its body too");
        check(!named("Door")->IsActive() && below(play, {12.0f, 20.0f, 0.0f}).whose == named("Floor")->GetId() && named("Lamp")->IsActive() &&
              named("Lamp")->GetParent() == named("Crate") && near_to(named("Lamp")->GetTransform()->GetWorldPosition(), lamp),
              "what was switched off or on, or hung under something else, is again");
        check(health("Crate") == 40.0f && health("Still") == 100.0f, "health is what it was, without the bonus that was about to end (" + std::to_string(health("Crate")) + ")");
        const auto again = named("Post");
        check(again && near_to(again->GetTransform()->GetWorldPosition(), {-20.0f, 1.0f, 3.0f}) && health("Post") == 3.0f &&
              below(play, {-20.0f, 50.0f, 3.0f}).whose == again->GetId(), "a prefab that was placed stands there again, as it was");
        auto* me = play.GetPlayerEntity();
        check(near_to(me->GetTransform()->GetWorldPosition(), {5.0f, 2.0f, -7.0f}) &&
              w.get<ecs::AttributeSet>(entity(me->shared_from_this())).get("Health") == 55.0f && bridge.world_flag("bridge.down") == 3,
              "the player and the world flags are as they were");
        check(loaded.scripts.size() == 1 && loaded.scripts.begin()->second == "opened\ttwice" && loaded.missing == 0, "and the scripts get back what they kept");
        const std::string twice = save_world(play, bridge, scene, file, keeps).to_text();
        check(twice == text, "saved again, it is the same file");
        if (twice != text) std::printf("---- first\n%s---- again\n%s", text.c_str(), twice.c_str());
        clear_ability_objects(scene, bridge, play);
        play.StopPlayback();
        check(named("Wall") && named("Door")->IsActive() && !named("Lamp")->IsActive() && !named("Post"), "after Stop the scene is what it was");
        set_project_root(before);
    }

    std::printf("\n[9] a large map: Play begins with what is near\n");
    {
        // Sixty tiles in a row, one every 40 m, each a file of its own with its origin at 0, 0, 0.
        // Behind them a terrain with a wood, two kilometres away. A crate hangs over each.
        constexpr int   kTiles = 60;
        constexpr float kFar = 2000.0f, kStep = 1.0f / 60.0f;
        auto scene = new_scene("Large");
        scene->GetEntityByName("Player")->GetTransform()->SetWorldPosition({0.0f, 1.5f, 0.0f});
        std::vector<std::shared_ptr<Entity>> tiles;
        for (int i = 0; i < kTiles; ++i) {
            const fs::path file = folder / ("tile" + std::to_string(i) + ".glb");
            write_plate(file, {40.0f * static_cast<float>(i), 0.0f, 0.0f}, 0.001f * static_cast<float>(i));
            tiles.push_back(put(*scene, "Tile", glm::vec3(0.0f), ColliderShape::Mesh, file.generic_string()));
        }
        auto ground = scene->CreateEntity("Far ground");
        ground->GetTransform()->SetWorldPosition({0.0f, 0.0f, kFar});
        auto terrain = ground->AddComponent<TerrainComponent>(1024, 1024.0f);
        FoliageLayer trees;
        trees.density = 0.5f;
        ground->AddComponent<FoliageComponent>()->MutableLayers().assign(1, trees);
        const auto crate_over = [&](const char* name, const glm::vec3& at) {
            auto c = put(*scene, name, at, ColliderShape::Box);
            c->GetComponent<ColliderComponent>()->SetDynamic(true);
            c->GetComponent<ColliderComponent>()->SetBounce(0.0f);
            return c;
        };
        // (over the far ground where no tree is in the way)
        glm::vec3 clear(0.0f, 5.0f, kFar);
        for (bool free = false; !free; clear.x += 7.0f) {
            free = true;
            for (const auto& cell : ground->GetComponent<FoliageComponent>()->Scatter(*terrain)[0].cells)
                for (const auto& in : cell.items) free = free && glm::distance(glm::vec2(in.pos.x, in.pos.z), glm::vec2(clear.x + 7.0f, 0.0f)) > 12.0f;
        }
        const auto far_crate = crate_over("Far crate", clear), near_crate = crate_over("Near crate", {4.0f, 5.0f, 0.0f});

        // What is solid, by object: where, and how large. The trees by their number.
        struct World { std::map<uint32_t, std::pair<glm::vec3, glm::vec3>> bodies; size_t count = 0; };
        const auto world_of = [&](ScenePlaybackManager& play) {
            World w;
            for (const auto& e : scene->GetEntities()) {
                glm::vec3 lo, hi;
                if (e && play.GetPhysicsWorld()->body_box(play.BodyForEntity(e->GetId()), lo, hi)) w.bodies[e->GetId()] = {lo, hi};
            }
            w.count = play.GetPhysicsWorld()->body_count();
            return w;
        };
        const auto same = [](const World& a, const World& b, const glm::vec3& moved = glm::vec3(0.0f)) {
            if (a.count != b.count || a.bodies.size() != b.bodies.size()) return false;
            for (const auto& [id, box] : a.bodies) {
                const auto at = b.bodies.find(id);
                if (at == b.bodies.end() || glm::distance(box.first + moved, at->second.first) > 0.01f || glm::distance(box.second + moved, at->second.second) > 0.01f) return false;
            }
            return true;
        };
        const auto tile_is_solid = [&](ScenePlaybackManager& play, int i) { return below(play, {40.0f * static_cast<float>(i) + 0.31f, 30.0f, 0.17f}).whose == tiles[static_cast<size_t>(i)]->GetId(); };
        World all;
        {
            ScenePlaybackManager play;
            const bool started = play.StartPlayback(scene);
            check(started && play.CollidersToCome() == 0, "as it is, it counts as small: everything is there when Play begins");
            all = world_of(play);
            check(all.bodies.size() == kTiles + 3 && all.count > all.bodies.size() + 1000, std::to_string(all.count) + " bodies, trees among them");
            play.StopPlayback();
        }
        {
            ScenePlaybackManager play;
            play.SetSmallScene(0.0, 0.0);      // one piece a frame: how fast the machine is does not matter
            const bool started = play.StartPlayback(scene);
            int solid = 0;
            for (int i = 0; i < kTiles; ++i) solid += tile_is_solid(play, i);
            // 64 m round the player: the tiles at 0, 40 and 80 m (that one begins at 65), no other.
            check(started && solid == 2 && tile_is_solid(play, 0) && tile_is_solid(play, 1), "told that it is large, it begins with " + std::to_string(solid) + " of 60 tiles, the two near ones");
            check(play.CollidersToCome() > 58 && play.PlaceReady({0.0f, 0.0f, 0.0f}) && !play.PlaceReady({2000.0f, 0.0f, 0.0f}) && play.PlaceReady({0.0f, 0.0f, 900.0f}),
                  "and says which places are ready (where nothing is to come, it is)");
            play.RemoveBodyForEntity(tiles[59]->GetId());
            check(play.AddRuntimeBody(tiles[58]) && play.BodyForEntity(tiles[58]->GetId()) == schizo::physics::kInvalidBody, "an object whose collider is on its way gets no second one");

            // Moved while its collider is on its way, as a loaded game does it: taken out and added again, or only added.
            const auto to = [&](int i, float z) { tiles[static_cast<size_t>(i)]->GetTransform()->SetWorldPosition({0.0f, 0.0f, z}); };
            const size_t to_come = play.CollidersToCome();
            to(56, -300.0f);
            play.RemoveBodyForEntity(tiles[56]->GetId());
            const bool taken_out = play.CollidersToCome() == to_come - 1;
            const bool again = play.AddRuntimeBody(tiles[56]);
            to(57, -400.0f);
            const bool only = play.AddRuntimeBody(tiles[57]) && play.AddRuntimeBody(tiles[57]);
            check(taken_out && again && only && play.CollidersToCome() == to_come && play.BodyForEntity(tiles[56]->GetId()) == schizo::physics::kInvalidBody &&
                  !play.PlaceReady({40.0f * 56.0f, 0.0f, -300.0f}) && play.PlaceReady({40.0f * 56.0f, 0.0f, 0.0f}), "two that were moved meanwhile go on waiting, at their new places");

            // Pushed while it is held, and let go: the push is not lost.
            const float hung = far_crate->GetTransform()->GetWorldPosition().y;
            play.Update(kStep);
            play.GetPhysicsWorld()->set_linear_velocity(play.BodyForEntity(far_crate->GetId()), {1.5f, 0.0f, 0.0f});
            int held = 0, early = 0;
            for (int i = 0; i < 4000 && play.CollidersToCome(); ++i) {
                const float was = far_crate->GetTransform()->GetWorldPosition().y;
                play.Update(kStep);
                if (play.PlaceReady(far_crate->GetTransform()->GetWorldPosition(), 0.4f)) continue;
                ++held;
                early += far_crate->GetTransform()->GetWorldPosition().y != was || was != hung;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            check(play.CollidersToCome() == 0 && held > 0 && early == 0, "the crate over the far ground hangs there until that is made (" + std::to_string(held) + " frames)");
            for (int i = 0; i < 240; ++i) play.Update(kStep);
            const glm::vec3 lies = far_crate->GetTransform()->GetWorldPosition(), near_lies = near_crate->GetTransform()->GetWorldPosition();
            check(std::fabs(lies.y - 0.5f) < 0.05f && lies.x > clear.x + 0.3f, "then it falls with the push it was given, and lies on it (" + std::to_string(lies.y) + " m up)");
            check(std::fabs(near_lies.y - 0.5f) < 0.05f, "the near one never had to wait");
            check(!tile_is_solid(play, 59) && tile_is_solid(play, 58), "an object that is gone before its collider came gets none");
            const auto at = [&](int i, float z) { return below(play, {40.0f * static_cast<float>(i) + 0.31f, 30.0f, z + 0.17f}).whose == tiles[static_cast<size_t>(i)]->GetId(); };
            check(at(56, -300.0f) && at(57, -400.0f) && !at(56, 0.0f) && !at(57, 0.0f), "those that were moved are solid where they are now, and not where they were");
            // And once more, now that everything is there.
            to(56, -500.0f);
            play.RemoveBodyForEntity(tiles[56]->GetId());
            check(play.AddRuntimeBody(tiles[56]) && at(56, -500.0f) && !at(56, -300.0f), "moved after that, one is solid there at once");
            to(56, 0.0f);
            to(57, 0.0f);
            play.StopPlayback();
        }
        {
            // The player is put somewhere that is not there yet.
            ScenePlaybackManager play;
            play.SetSmallScene(0.0, 0.0);
            const bool started = play.StartPlayback(scene);
            const glm::vec3 there(clear.x + 3.0f, 4.0f, kFar);
            play.TeleportPlayer(there, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            const auto y = [&] { return scene->GetEntityByName("Player")->GetTransform()->GetWorldPosition().y; };
            int waited = 0, fell = 0;
            for (int i = 0; i < 4000; ++i) {
                play.Update(kStep);
                if (!play.IsPlayerHeld()) break;
                ++waited;
                fell += std::fabs(y() - there.y) > 1e-4f;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const size_t left = play.CollidersToCome();
            for (int i = 0; i < 240; ++i) play.Update(kStep);
            const Below foot = below(play, {there.x + 2.0f, 50.0f, there.z});
            check(started && waited > 0 && fell == 0 && left > 0 && foot.whose == ground->GetId() && y() > 0.3f && y() < 2.0f,
                  "a player sent there waits " + std::to_string(waited) + " frames in the air, and lands (" + std::to_string(y()) + " m up)");
            std::printf("     %zu pieces were still to come then\n", left);
            play.StopPlayback();
        }
        {
            // Stop in the middle, and the next Play at once; the world moved under the camera meanwhile.
            ScenePlaybackManager play;
            play.SetSmallScene(0.0);
            bool good = true;
            for (int i = 0; i < 5; ++i) {
                good = good && play.StartPlayback(scene) && play.CollidersToCome() > 0;
                play.Update(kStep);
                play.StopPlayback();
                good = good && play.CollidersToCome() == 0 && !play.GetPhysicsWorld();
            }
            check(good, "Stop while they come, five times");
            good = play.StartPlayback(scene);
            play.FinishColliders();
            check(good && play.CollidersToCome() == 0 && same(all, world_of(play)), "in the end it is the same world as with everything at once");
            play.StopPlayback();
            ScenePlaybackManager moved;
            moved.SetSmallScene(0.0);
            const glm::vec3 by(100.0f, 0.0f, -50.0f);
            good = moved.StartPlayback(scene) && moved.CollidersToCome() > 0;
            moved.ApplyOriginShift(by);
            moved.FinishColliders();
            check(good && same(all, world_of(moved), by), "and when the world was moved meanwhile, all of it is where it should be");
            moved.StopPlayback();
            gws::live::set(gws::live::PlayAllAtOnce, true);
            check(play.StartPlayback(scene) && play.CollidersToCome() == 0 && same(all, world_of(play)), "the switch for the old way has everything there at once");
            gws::live::set(gws::live::PlayAllAtOnce, false);
            play.StopPlayback();
            ScenePlaybackManager closing;      // gone while they come
            closing.SetSmallScene(0.0);
            closing.StartPlayback(scene);
        }
        {
            // The next start of the program: the shapes are on the disk, found by the bytes of the files.
            auto& disk = schizo::physics::collider_cache();
            disk.use(folder / "shapes");
            const auto begin = [&](ScenePlaybackManager& play) {
                schizo::physics::PhysicsWorld::forget_shapes();
                play.SetSmallScene(0.0);
                const bool started = play.StartPlayback(scene);
                play.FinishColliders();
                return started && same(all, world_of(play));
            };
            const auto before = disk.counts();
            ScenePlaybackManager first, second;
            const bool one = begin(first);
            const auto t = std::chrono::steady_clock::now();
            while (disk.counts().written < before.written + 2 * kTiles && ms_since(t) < 20000.0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            first.StopPlayback();
            const auto written = disk.counts();
            const bool two = begin(second);
            check(one && written.written == before.written + 2 * kTiles, "every shape is written to the disk after it is there");
            check(two && disk.counts().found == written.found + 2 * kTiles && disk.counts().written == written.written, "and the next start takes them from there without reading the models");
            second.StopPlayback();
            disk.use({});
        }
    }

    fs::remove_all(folder, ec);
    gws::jobs::JobSystem::instance().shutdown();
    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
