// ============================================================================
// scenedraws_check -- the list of draws that stays from frame to frame
// (editor/scene_draws.h) is the one a look at the whole scene gives.
//
// Runs the frame of the editor without its picture: finished loads, changed files, the ECS, the
// ground, the list. After every frame the list is compared, draw by draw and in its order, with
// one that a plain loop makes from nothing. First for one change at a time, then for hundreds of
// frames of random ones: objects moved, hung elsewhere, switched off, made and deleted, other
// models and materials, and their files written while they are in use.
//
//   scenedraws_check time     also says how long it takes with 36,000 objects
// ============================================================================
#include "scene_draws.h"

#include "ecs_bridge.h"
#include "scene_render_bridge.h"
#include "terrain_materials.h"
#include "terrain_meshes.h"

#include "jobs/job_system.h"
#include "jobs/task_runner.h"
#include "scene.h"
#include "terrain_component.h"
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_texture_manager.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

using namespace gws::renderer::gpu;
using namespace schizo::editor;
namespace fs = std::filesystem;
namespace sc = schizo::scene;

namespace {

int g_pass = 0, g_fail = 0;
void check(bool ok, const std::string& what) {
    if (ok) ++g_pass; else ++g_fail;
    std::printf("  [%s] %s\n", ok ? "OK" : "FAIL", what.c_str());
}

// ------------------------------------------------------------------ files

fs::path g_dir;
std::string file(const std::string& name) { return (g_dir / name).generic_string(); }

/// A glTF with a triangle for each letter: 'o' is solid, 'b' is blended. No letters: a file that cannot be read.
void write_model(const std::string& path, const std::string& parts) {
    const std::string bin = path + ".bin";
    if (!fs::exists(bin)) {
        const float    points[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
        const uint32_t corners[3] = {0, 1, 2};
        std::ofstream b(bin, std::ios::binary);
        b.write(reinterpret_cast<const char*>(points), sizeof points);
        b.write(reinterpret_cast<const char*>(corners), sizeof corners);
    }
    std::string nodes, meshes, materials, list;
    for (size_t i = 0; i < parts.size(); ++i) {
        const std::string n = std::to_string(i), comma = i ? "," : "";
        list      += comma + n;
        nodes     += comma + "{\"mesh\":" + n + ",\"translation\":[" + n + ",0,0]}";
        meshes    += comma + "{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1,\"material\":" + n + "}]}";
        materials += comma + "{\"alphaMode\":\"" + (parts[i] == 'b' ? "BLEND" : "OPAQUE") + "\"}";
    }
    std::ofstream f(path, std::ios::binary);
    if (parts.empty()) { f << "{ this is no model"; return; }
    f << "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[" << list << "]}],\"nodes\":[" << nodes << "],\"meshes\":[" << meshes
      << "],\"materials\":[" << materials << "],\"buffers\":[{\"uri\":\"" << fs::path(bin).filename().string() << "\",\"byteLength\":48}],"
      << "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36},{\"buffer\":0,\"byteOffset\":36,\"byteLength\":12}],"
      << "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,0]},"
      << "{\"bufferView\":1,\"componentType\":5125,\"count\":3,\"type\":\"SCALAR\"}]}";
}

gws::assets::MaterialDesc paint(float red, float through = 0.0f) {
    gws::assets::MaterialDesc d;
    d.base_color   = glm::vec4(red, 0.5f, 0.5f, 1.0f);
    d.transmission = through;
    return d;
}

// ------------------------------------------------------------------ the lists

struct Lists { std::vector<DrawItem> solid, through; };

/// The list the long way: every object, one after the other, from nothing.
void plain(const sc::Scene& scene, const SceneDraws::From& f, Lists& out) {
    out.solid.clear();
    out.through.clear();
    const auto clear = [](const Material* m) { return m && m->params().transmission.x > 0.0f; };
    const auto add = [&](DrawItem d, bool through) {
        d.is_blend = through;
        (through ? out.through : out.solid).push_back(d);
    };
    for (const auto& e : scene.GetEntities()) {
        if (!e || !e->IsActiveInHierarchy()) continue;
        const sc::Entity& o = *e;
        const glm::mat4* known = f.ecs->world_matrix(o.GetTransform());
        const glm::mat4 place = known ? *known : o.GetTransform()->GetWorldMatrix();

        if (o.GetComponent<sc::TerrainComponent>()) {
            const auto look = f.terrain_materials.of(o.GetId());
            gws::assets::MaterialDesc green;
            green.base_color = glm::vec4(0.42f, 0.48f, 0.34f, 1.0f);
            green.roughness  = 0.95f;
            DrawItem d;
            d.material         = look.plain ? look.plain : f.materials.get_or_create(green, f.pool, f.textures);
            d.terrain_material = look.ground;
            d.is_terrain       = look.ground != nullptr;
            d.model            = place;
            for (const Mesh* piece : f.terrains.of(o.GetId())) { d.mesh = piece; add(d, false); }
            continue;
        }

        const auto mr = o.GetComponent<sc::MeshRendererComponent>();
        const bool blend = mr && mr->GetAlphaMode() == sc::AlphaMode::Blend;
        const auto material = [&] { return f.materials.get_or_create(resolve_entity_material(mr.get(), &f.files), f.pool, f.textures); };
        const std::string& path = o.GetMeshComponent()->mesh_path;
        const auto too_far = [&](const AABB& box) {
            if (!mr || mr->GetMaxViewDistance() <= 0.0f) return false;
            const AABB b = box.transform(place);
            return glm::distance(glm::clamp(f.eye, b.min, b.max), f.eye) > mr->GetMaxViewDistance();
        };
        if (const Scene* model = path.empty() ? nullptr : f.models.get_or_load(path, f.device, f.pool, f.textures)) {
            const Material* own = mr && mr->GetOverrideAssetMaterial() ? material() : nullptr;
            if (too_far(f.models.model(path, f.device, f.pool, f.textures).box)) continue;
            for (DrawItem d : model->draw_items) {
                d.model = place * d.model;
                if (own) d.material = own;
                add(d, blend || d.is_blend || clear(d.material));
            }
        } else if (const Mesh* shape = mr ? f.shapes.get(mr->GetMeshType()) : nullptr) {
            DrawItem d;
            d.mesh     = shape;
            d.material = material();
            d.model    = place;
            if (d.material && !too_far(shape->bounding_box())) add(d, blend || clear(d.material));
        }
    }
}

bool same(const DrawItem& a, const DrawItem& b) {
    return a.mesh == b.mesh && a.material == b.material && a.model == b.model && a.submesh_index == b.submesh_index && a.is_blend == b.is_blend &&
           a.use_graph_material == b.use_graph_material && a.is_terrain == b.is_terrain && a.terrain_material == b.terrain_material &&
           a.casts_shadow == b.casts_shadow && a.no_near_clip == b.no_near_clip;
}
bool same(const std::vector<DrawItem>& a, const std::vector<DrawItem>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const DrawItem& x, const DrawItem& y) { return same(x, y); });
}

// ------------------------------------------------------------------ the editor's frame

/// What lives as long as the program.
struct Card {
    VulkanDevice    device;
    VkDescriptorSetLayout of_grounds = VK_NULL_HANDLE, of_materials = VK_NULL_HANDLE;
    std::unique_ptr<MaterialPool> grounds, pool;
    VkCommandBuffer cmd[2]{};
    VkFence         done[2]{};
    uint64_t        frame = 0;
    PrimitiveMeshCache shapes;

    void open() {
        VkDevice vk = device.get_device();
        of_grounds   = TerrainMaterial::create_descriptor_set_layout(vk);
        of_materials = Material::create_descriptor_set_layout(vk);
        grounds = TerrainMaterial::create_pool(device, of_grounds);
        pool    = Material::create_pool(device, of_materials);
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = device.get_command_pool();
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 2;
        vkAllocateCommandBuffers(vk, &ai, cmd);
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (VkFence& f : done) vkCreateFence(vk, &fi, nullptr, &f);
        shapes.initialize(&device);
    }
    void close() {
        VkDevice vk = device.get_device();
        vkDeviceWaitIdle(vk);
        shapes = {};
        for (VkFence f : done) vkDestroyFence(vk, f, nullptr);
        vkFreeCommandBuffers(vk, device.get_command_pool(), 2, cmd);
        grounds.reset();
        pool.reset();
        vkDestroyDescriptorSetLayout(vk, of_grounds, nullptr);
        vkDestroyDescriptorSetLayout(vk, of_materials, nullptr);
    }
    template <class F> void record(F&& what) {
        const size_t i = frame++ % 2;
        vkWaitForFences(device.get_device(), 1, &done[i], VK_TRUE, UINT64_MAX);
        vkResetFences(device.get_device(), 1, &done[i]);
        vkResetCommandBuffer(cmd[i], 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd[i], &bi);
        what(cmd[i]);
        vkEndCommandBuffer(cmd[i]);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd[i];
        vkQueueSubmit(device.get_graphics_queue(), 1, &si, done[i]);
    }
};

/// The caches, and one frame after the other in the order of the editor's.
struct Editor {
    Card&              card;
    TextureManager     textures;
    MaterialAssetCache files;
    MaterialGpuCache   materials;
    AssetMeshCache     models;
    TerrainMeshes      terrains;
    TerrainMaterials   terrain_materials;
    EcsSceneBridge     ecs;
    SceneDraws         draws;
    gws::tasks::TaskRunner tasks;
    std::shared_ptr<sc::Scene> scene = std::make_shared<sc::Scene>();
    glm::vec3 eye{0.0f, 30.0f, 0.0f};
    bool      with_grounds = true;
    Lists     list, want;
    size_t    frames = 0, wrong = 0;
    double    sync_ms = 0.0, list_ms = 0.0;

    explicit Editor(Card& c, bool workers = false) : card(c), textures(&c.device) {
        if (!workers) return;
        tasks.start(2);
        models.set_task_runner(&tasks);
    }
    ~Editor() {
        tasks.stop();
        vkDeviceWaitIdle(card.device.get_device());
        draws.clear();
        materials.clear();
        files.clear();
        models.clear();
        terrains.clear();
        terrain_materials.clear();
    }

    SceneDraws::From from() {
        return {card.shapes, materials, models, terrains, terrain_materials, files, &ecs, &card.device, card.pool.get(), &textures, eye};
    }

    enum How { Compare, Alone, Plain };      // Plain: only the loop makes a list
    /// `late`: what happens between the ECS and the list. True when the list is right.
    bool frame(How how = Compare, const std::function<void()>& late = {}) {
        using clock = std::chrono::steady_clock;
        const auto ms = [](clock::time_point a, clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        tasks.poll();
        models.poll_reload([&] { vkDeviceWaitIdle(card.device.get_device()); });
        files.poll_reload();
        const auto t0 = clock::now();
        ecs.sync_and_run(scene);
        sync_ms = ms(t0, clock::now());
        if (late) late();
        card.record([&](VkCommandBuffer cmd) {
            terrains.frame(*scene, card.device, cmd, eye, [&](const sc::Entity& e) {
                const glm::mat4* place = ecs.world_matrix(e.GetTransform());
                return place ? *place : e.GetTransform()->GetWorldMatrix();
            });
            terrain_materials.frame(*scene, {card.device, with_grounds ? card.grounds.get() : nullptr, card.pool.get(), textures, files}, cmd);
        });
        // The kept list first: what the loop asks for is there afterwards, also for a list that forgot to ask.
        const auto t1 = clock::now();
        if (how == Plain) plain(*scene, from(), want);
        else              draws.build(scene, from(), list.solid, list.through);
        list_ms = ms(t1, clock::now());
        bool right = true;
        if (how == Compare) {
            plain(*scene, from(), want);
            right = same(list.solid, want.solid) && same(list.through, want.through);
            if (!right) ++wrong;
        }
        ++frames;
        materials.end_frame();
        // The renderer does with the lists what it likes.
        if (how == Compare) {
            std::reverse(list.solid.begin(), list.solid.end());
            for (DrawItem& d : list.through) d.use_graph_material = true;
            list.solid.emplace_back();
        }
        return right;
    }
    /// Frames until something is so: a file has changed, a model is there. All of them have to be right.
    bool until(const std::function<bool()>& so) {
        bool right = true;
        for (int i = 0; i < 500; ++i) {
            right = frame() && right;
            if (so()) return right;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }

    std::shared_ptr<sc::Entity> object(const std::string& model, const std::string& mat = "", bool replaces = false) {
        const auto e = scene->CreateEntity("Object");
        if (!model.empty()) e->SetMesh(model);
        const auto mr = e->AddComponent<sc::MeshRendererComponent>();
        mr->SetMaterialPath(mat);
        mr->SetOverrideAssetMaterial(replaces);
        return e;
    }
};

// ------------------------------------------------------------------ one change at a time

void one_by_one(Card& card) {
    std::printf("One change at a time:\n");
    write_model(file("house.gltf"), "oob");
    write_model(file("tree.gltf"), "o");
    write_model(file("later.gltf"), "");
    gws::assets::save_material(file("wall.mat"), paint(0.1f));
    Editor ed(card);
    const auto renderer = [](const std::shared_ptr<sc::Entity>& e) { return e->GetComponent<sc::MeshRendererComponent>(); };
    const auto counts = [&] { return std::pair{ed.want.solid.size(), ed.want.through.size()}; };
    using Counts = std::pair<size_t, size_t>;

    const auto town  = ed.scene->CreateEntity("Town");      // is not drawn itself
    const auto house = ed.object(file("house.gltf")), tree = ed.object(file("tree.gltf"));
    const auto shed  = ed.object(file("house.gltf"), file("wall.mat"), true);
    const auto box   = ed.object("", file("wall.mat")), ball = ed.object("");
    const auto later = ed.object(file("later.gltf"));
    house->SetParent(town);
    tree->SetParent(house);
    renderer(ball)->SetMeshType(sc::MeshType::Sphere);
    check(ed.frame() && counts() == Counts{8, 2}, "the first list");
    check(ed.frame(), "and the second, in which nothing has changed");

    town->GetTransform()->SetLocalPosition({5, 0, 0});
    check(ed.frame(), "a parent that is drawn as nothing itself takes along what is below it");
    tree->SetParent(ball);
    check(ed.frame(), "hung elsewhere");
    ball->SetActive(false);
    check(ed.frame() && counts() == Counts{6, 2}, "switched off, with what is below it");
    tree->SetParent(nullptr);
    check(ed.frame() && counts() == Counts{7, 2}, "taken from below one that is off it is there again");
    ball->SetActive(true);
    check(ed.frame() && counts() == Counts{8, 2}, "and on again");

    std::shared_ptr<sc::Entity> late;
    check(ed.frame(Editor::Compare, [&] { late = ed.object(file("tree.gltf")); late->SetParent(town); }) && counts() == Counts{9, 2},
          "one that is made after the ECS has run is there in the same frame");
    check(ed.frame(), "and in the next");
    ed.scene->RemoveEntity(tree);
    check(ed.frame() && counts() == Counts{8, 2}, "deleted, from the middle of the scene");

    renderer(house)->SetAlphaMode(sc::AlphaMode::Blend);
    check(ed.frame() && counts() == Counts{6, 4}, "a model that is blended as a whole");
    renderer(box)->SetMaterialOverrides(sc::MeshRendererComponent::kOverrideBaseColor);
    renderer(box)->SetColor(1, 0, 0);
    check(ed.frame(), "a colour of its own over the material's");
    ed.files.set(file("wall.mat"), paint(0.2f));
    check(ed.frame(), "a material that is being edited");
    ed.files.set(file("wall.mat"), paint(0.2f, 0.7f));
    check(ed.frame() && counts() == Counts{3, 7}, "and becomes glass: what it is on is seen through");
    // (Longer than it was: the time of a file goes in steps of a second here and there.)
    gws::assets::save_material(file("wall.mat"), paint(0.3125f));
    check(ed.until([&] { return counts() == Counts{6, 4}; }), "its file is written by somebody else");
    fs::remove(file("wall.mat"));
    ed.files.invalidate(file("wall.mat"));
    check(ed.frame() && ed.files.failed(file("wall.mat")), "its file is gone: they have their own colours");
    gws::assets::save_material(file("wall.mat"), paint(0.4f, 0.5f));
    check(ed.until([&] { return counts() == Counts{3, 7}; }), "and is there again");

    write_model(file("house.gltf"), "bobo");
    check(ed.until([&] { return counts() == Counts{3, 9}; }), "a model that is saved with other parts");
    write_model(file("later.gltf"), "oooo");
    check(ed.until([&] { return counts() == Counts{6, 9}; }), "a model that could not be read, and is mended");
    ed.models.clear();
    check(ed.frame(), "all models anew");

    // The loop asks for every material in every frame, and so keeps it. The list has to do that by having it.
    for (int i = 0; i < 130; ++i) ed.frame(Editor::Alone);
    const size_t in_use = ed.materials.size();
    check(ed.frame() && ed.materials.size() == in_use && in_use == 3, "after 130 frames in which nobody asked for a material those in use are there, and no others (" + std::to_string(in_use) + ")");
    box->SetActive(false);
    for (int i = 0; i < 130; ++i) ed.frame(Editor::Alone);
    const size_t less = ed.materials.size();
    box->SetActive(true);
    check(ed.frame() && less + 1 == ed.materials.size(), "one that is off for as long lets go of its own, and gets it again");

    // Seen only up to a distance. The shed is a model 1 m deep and 3 m wide, the box a cube of 1 m.
    const auto lone = ed.object("", ""), wide = ed.object(file("house.gltf"));
    lone->GetTransform()->SetLocalPosition({0, 0, -100});
    wide->GetTransform()->SetLocalPosition({0, 0, -200});
    ed.eye = {0, 0, 0};
    ed.frame();
    const Counts near_by = counts();
    renderer(lone)->SetMaxViewDistance(99.0f);
    check(ed.frame() && counts() == Counts{near_by.first - 1, near_by.second}, "too far off by half a metre: it is not in the list");
    ed.frame();      // (the last change is looked at twice: it could have been made while looking)
    ed.eye = {0, 0, -0.6f};
    check(ed.frame() && counts() == near_by && ed.draws.looked_at() == 0, "a step nearer it is there, and no object is looked at for it (" + std::to_string(ed.draws.looked_at()) + " were)");
    renderer(wide)->SetMaxViewDistance(50.0f);
    check(ed.frame() && counts() == Counts{near_by.first - 2, near_by.second - 2}, "a model goes with all its parts");
    wide->GetTransform()->SetLocalPosition({0, 0, -40});
    check(ed.frame() && counts() == near_by, "and is there when it comes nearer itself");
    ed.eye = {0, 0, -500};
    renderer(wide)->SetMaxViewDistance(0.0f);
    check(ed.frame() && counts() == Counts{near_by.first - 1, near_by.second}, "0 is any distance");
    ed.scene->RemoveEntity(box);
    check(ed.frame(), "one before it in the scene is deleted");
    ed.eye = {0, 0, -100};
    ed.frame();
    check(ed.wrong == 0, "and it is still the right one that comes and goes");
    ed.scene->RemoveEntity(lone);
    ed.scene->RemoveEntity(wide);
    ed.object("", file("wall.mat"));      // (for what was the box)
    ed.frame();
    const Counts before = counts();

    const auto first = std::exchange(ed.scene, std::make_shared<sc::Scene>());
    ed.object(file("tree.gltf"));
    check(ed.frame() && counts() == Counts{1, 0}, "another scene");
    ed.scene = first;
    check(ed.frame() && counts() == before, "and back");
    check(ed.wrong == 0, "every one of these frames was right");

    // A material that somebody had until now may still be needed by the picture on its way.
    // Also when that is in the first frames of the cache, which have not freed anything yet.
    size_t least = 1000;
    for (int release : {5, 91, 95, 96, 111, 200}) {
        MaterialGpuCache cache;
        MaterialGpuCache::Held held = cache.hold(paint(static_cast<float>(release)), card.pool.get(), &ed.textures);
        for (int i = 0; i < release; ++i) cache.end_frame();
        held = {};
        size_t stays = 0;
        while (cache.size() && stays < 1000) { cache.end_frame(); ++stays; }
        least = std::min(least, stays);
        vkDeviceWaitIdle(card.device.get_device());
    }
    check(least >= 60 && least < 1000, "a material stays a while after the last one lets go of it (" + std::to_string(least) + " frames at least)");
}

// ------------------------------------------------------------------ at random

struct Dice {
    uint32_t state;
    uint32_t operator()(uint32_t n) { state = state * 1664525u + 1013904223u; return (state >> 8) % n; }
    float    real() { return static_cast<float>((*this)(1000)) * 0.001f; }
};

void at_random(Card& card, uint32_t seed, bool workers) {
    std::printf("\nAt random, models are read %s:\n", workers ? "on workers" : "at once");
    constexpr int kModels = 14, kMaterials = 9, kFrames = 500;
    static const char* const kParts[] = {"o", "b", "oo", "ob", "bo", "obbo", ""};
    Dice dice{seed};
    const auto model = [&] { return dice(6) == 0 ? std::string() : file("m" + std::to_string(dice(kModels)) + ".gltf"); };
    const auto mat   = [&] { return file("p" + std::to_string(dice(kMaterials)) + ".mat"); };
    const auto colour = [&] { return paint(dice.real(), dice(4) == 0 ? 0.5f : 0.0f); };
    for (int i = 0; i < kModels; ++i) write_model(file("m" + std::to_string(i) + ".gltf"), kParts[i % 7]);
    for (int i = 0; i < kMaterials - 2; ++i) gws::assets::save_material(file("p" + std::to_string(i) + ".mat"), colour());      // two are missing

    Editor ed(card, workers);
    ed.with_grounds = !workers;
    const auto make = [&] {
        const auto e = ed.object(model(), dice(2) ? mat() : "", dice(3) == 0);
        const auto mr = e->GetComponent<sc::MeshRendererComponent>();
        mr->SetColor(dice.real(), 0, 0);
        mr->SetMeshType(static_cast<sc::MeshType>(dice(6)));
        const auto& all = ed.scene->GetEntities();
        if (dice(3) == 0) e->SetParent(all[dice(static_cast<uint32_t>(all.size()))]);
        return e;
    };
    for (int i = 0; i < 1500; ++i) make();
    for (int i : {200, 201, 1400}) {
        ed.scene->GetEntities()[static_cast<size_t>(i)]->AddComponent<sc::TerrainComponent>(128, 500.0f);
    }
    // First at rest.
    bool right = ed.until([&] { return ed.models.loads_in_flight() == 0; });
    for (int i = 0; i < 3; ++i) right = ed.frame() && right;
    const uint64_t stamps = sc::Transform::ChangeStampCounter();
    right = ed.frame() && right;
    check(right && ed.draws.looked_at() == 0, "at rest the list is the same, and no object is looked at");
    check(sc::Transform::ChangeStampCounter() == stamps, "and the ECS does not say that something changed, so nobody has to search for it");
    ed.scene->GetEntities()[1300]->GetTransform()->SetLocalPosition({1, 2, 3});
    right = ed.frame();
    check(right && ed.draws.looked_at() > 0 && ed.draws.looked_at() < 60, "one is moved: it is looked at, and what hangs on it (" + std::to_string(ed.draws.looked_at()) + ")");

    std::vector<sc::Scene::Removed> gone;
    int told = 0;
    size_t most = 0, least = SIZE_MAX, looked = 0;
    const auto change = [&](int what) {
        const auto& all = ed.scene->GetEntities();
        const auto e = all[dice(static_cast<uint32_t>(all.size()))];
        const auto mr = e->GetComponent<sc::MeshRendererComponent>();
        auto* tf = e->GetTransform();
        switch (what) {
            case 0: tf->SetLocalPosition({dice.real() * 90, 0, dice.real() * 90}); break;
            case 1: tf->SetLocalRotation(glm::angleAxis(dice.real(), glm::vec3(0, 1, 0))); break;
            case 2: tf->SetLocalScale(glm::vec3(0.5f + dice.real())); break;
            case 3: e->SetParent(dice(3) ? all[dice(static_cast<uint32_t>(all.size()))] : nullptr); break;
            case 4: e->SetActive(!e->IsActive()); break;
            case 5: e->SetStreamedOut(dice(2) == 0); break;
            case 6: make(); break;
            case 7: gone.push_back(ed.scene->RemoveEntities({e})); break;
            case 8: if (!gone.empty()) { ed.scene->PutBack(gone.back()); gone.pop_back(); } break;
            case 9: e->SetMesh(model()); break;
            case 10: e->GetMeshComponent()->mesh_path = model(); break;
            case 11: if (mr) mr->SetColor(dice.real(), 0, 0); break;
            case 12: if (mr) mr->SetMaterialPath(dice(3) ? mat() : ""); break;
            case 13: if (mr) mr->SetOverrideAssetMaterial(!mr->GetOverrideAssetMaterial()); break;
            case 14: if (mr) mr->SetAlphaMode(static_cast<sc::AlphaMode>(dice(3))); break;
            case 15: if (mr) mr->SetMeshType(static_cast<sc::MeshType>(dice(6))); break;
            case 16: if (mr) mr->SetMaterialOverrides(dice(2) ? sc::MeshRendererComponent::kOverrideBaseColor : 0); break;
            case 17: if (mr) e->RemoveComponent(mr); else e->AddComponent<sc::MeshRendererComponent>(); break;
            case 18:
                if (const auto t = e->GetComponent<sc::TerrainComponent>()) e->RemoveComponent(t);
                else if (dice(8) == 0) e->AddComponent<sc::TerrainComponent>(64, 200.0f);
                break;
            case 19: ed.files.set(mat(), colour()); break;
            case 20: ed.files.save(mat(), colour()); break;
            case 21: gws::assets::save_material(mat(), colour()); break;
            case 22: { const std::string m = mat(); fs::remove(m); if (dice(2)) ed.files.invalidate(m); break; }
            case 23: write_model(file("m" + std::to_string(dice(kModels)) + ".gltf"), kParts[dice(7)]); break;
            case 25: if (mr) mr->SetMaxViewDistance(dice(3) ? 10.0f + dice.real() * 100 : 0.0f); break;
            case 24: ed.eye = {dice.real() * 200, 20, dice.real() * 200}; break;
            default: break;
        }
    };
    for (int i = 0; i < kFrames; ++i) {
        // Some frames of rest, some with one change, some with many, and some changes come after the ECS has run.
        std::string what;
        const auto some = [&](uint32_t n) {
            for (uint32_t k = 0; k < n; ++k) {
                const int c = static_cast<int>(dice(26));
                what += " " + std::to_string(c);
                change(c);
            }
        };
        const uint32_t kind = dice(10);
        some(kind < 3 ? 0 : kind < 8 ? 1 : 12);
        const bool ok = ed.frame(Editor::Compare, [&] { if (dice(5) == 0) { what += " |"; some(2); } });
        if (!ok && told++ < 3) std::printf("    frame %d is wrong, after the changes%s\n", i, what.c_str());
        most  = std::max(most, ed.want.solid.size() + ed.want.through.size());
        least = std::min(least, ed.want.solid.size() + ed.want.through.size());
        looked += ed.draws.looked_at();
        if (i % 2 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(6));      // the files are looked at a few times a second
    }
    check(ed.wrong == 0, std::to_string(kFrames) + " frames, " + std::to_string(least) + " to " + std::to_string(most) + " draws: " + std::to_string(ed.wrong) + " of them wrong");
    if (workers) {
        check(ed.until([&] { return ed.models.loads_in_flight() == 0; }), "and until the last model is there");
    }
    check(looked < kFrames * ed.scene->GetEntities().size() / 2, "with " + std::to_string(looked / kFrames) + " objects looked at in a frame on average");
}

// ------------------------------------------------------------------ how long it takes

void how_long(Card& card) {
    constexpr int kObjects = 36000, kModels = 300, kMaterials = 100;
    std::printf("\nHow long it takes with %d objects, %d models and %d materials (the middle one of 200 frames):\n", kObjects, kModels, kMaterials);
    for (int i = 0; i < kModels; ++i) write_model(file("t" + std::to_string(i) + ".gltf"), i % 10 ? "o" : "oob");
    for (int i = 0; i < kMaterials; ++i) gws::assets::save_material(file("q" + std::to_string(i) + ".mat"), paint(static_cast<float>(i) * 0.01f));
    Editor ed(card);
    for (int i = 0; i < kObjects; ++i) {
        const auto e = ed.object(file("t" + std::to_string(i * 7 % kModels) + ".gltf"), i % 3 ? "" : file("q" + std::to_string(i * 11 % kMaterials) + ".mat"), i % 3 == 0);
        e->GetTransform()->SetLocalPosition({static_cast<float>(i % 190), 0, static_cast<float>(i / 190)});
    }
    int at = 0;
    const auto objects = [&]() -> const auto& { return ed.scene->GetEntities(); };
    const auto rest  = [] {};
    const auto move  = [&] { for (int k = 0; k < 100; ++k) { auto* t = objects()[static_cast<size_t>(at = (at + 353) % 30000)]->GetTransform(); t->SetLocalPosition(t->GetLocalPosition() + glm::vec3(0, 0.1f, 0)); } };
    const auto spawn = [&] { ed.scene->RemoveEntity(objects()[static_cast<size_t>(at = (at + 353) % 30000)]); ed.object(file("t5.gltf")); };
    const auto drag  = [&] { ed.files.set(file("q5.mat"), paint(static_cast<float>(at++ % 1000) * 0.001f)); };
    const auto measure = [&](const char* what, Editor::How how, const std::function<void()>& before) {
        std::vector<double> list, sync;
        for (int i = 0; i < 220; ++i) {
            before();
            ed.frame(how);
            if (i < 20) continue;
            list.push_back(ed.list_ms);
            sync.push_back(ed.sync_ms);
        }
        const auto middle = [](std::vector<double>& v) { std::nth_element(v.begin(), v.begin() + 100, v.end()); return v[100]; };
        std::printf("  %-34s %7.3f ms   (the ECS before it %.3f ms)\n", what, middle(list), middle(sync));
    };
    measure("at rest", Editor::Alone, rest);
    measure("100 moved", Editor::Alone, move);
    measure("one made, one deleted", Editor::Alone, spawn);
    measure("a material's slider is dragged", Editor::Alone, drag);
    measure("a plain loop, at rest", Editor::Plain, rest);
    check(ed.frame(), "and the list is right afterwards");
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== scenedraws_check ===\n\n");
    spdlog::set_level(spdlog::level::off);      // files that cannot be read are part of it
    Card card;
    RenderConfig cfg{};
    cfg.window_width = 64; cfg.window_height = 64;
    cfg.enable_validation = argc < 2;           // (they would be measured as well)
    cfg.app_name = "scenedraws_check";
    try { card.device.initialize(cfg); }
    catch (const std::exception& e) {
        std::printf("SKIP scenedraws_check: no Vulkan device (%s)\n", e.what());
        return 0;
    }
    g_dir = fs::temp_directory_path() / "scenedraws_check";
    std::error_code ec;
    fs::remove_all(g_dir, ec);
    fs::create_directories(g_dir);
    const uint32_t before = VulkanDevice::validation_message_count();
    gws::jobs::JobSystem::instance().init();
    card.open();
    one_by_one(card);
    at_random(card, 7, false);
    at_random(card, 11, true);
    if (argc > 1 && std::string(argv[1]) == "time") how_long(card);
    card.close();

    const uint32_t said = VulkanDevice::validation_message_count() - before;
    if (card.device.validation_enabled()) check(said == 0, "the validation layers had nothing to say (" + std::to_string(said) + " messages)");
    else std::printf("  NOTE validation layers not on: what they would say is not checked\n");
    card.device.shutdown();
    gws::jobs::JobSystem::instance().shutdown();
    fs::remove_all(g_dir, ec);
    std::printf("\n%d passed, %d failed\n%s scenedraws_check\n", g_pass, g_fail, g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
