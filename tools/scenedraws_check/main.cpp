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
// The last part has room for a few models only (AssetMeshCache::frame): the nearest are there,
// however the camera moves, never more than there is room for, and the card reads every one that is
// in the list in every frame -- with the validation layers watching what is freed.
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
#include "profiler/live_switches.h"
#include "scene.h"
#include "terrain_component.h"
#include "vulkan/lens_numbers.h"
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
#include <unordered_map>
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

/// A glTF with a triangle for each letter: 'o' is solid, 'b' is blended, 'p' has a picture. No letters: a file that cannot be read.
void write_model(const std::string& path, const std::string& parts) {
    const std::string bin = path + ".bin";
    if (!fs::exists(bin)) {
        const float    points[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
        const uint32_t corners[3] = {0, 1, 2};
        std::ofstream b(bin, std::ios::binary);
        b.write(reinterpret_cast<const char*>(points), sizeof points);
        b.write(reinterpret_cast<const char*>(corners), sizeof corners);
    }
    // The last model has a picture of 5 x 5 dots: its smaller levels are made on the card.
    static const char* const kPicture = "iVBORw0KGgoAAAANSUhEUgAAAAUAAAAFCAIAAAACDbGyAAAANUlEQVR42g3HMQEAAAzCMDShCSFVgSZkbfkiCYuIignJ2MTUzP/gkNCw/ItLSsv6Hx4ZHRsHRYQgCZqFerIAAAAASUVORK5CYII=";
    std::string nodes, meshes, materials, list;
    for (size_t i = 0; i < parts.size(); ++i) {
        const std::string n = std::to_string(i), comma = i ? "," : "";
        list      += comma + n;
        nodes     += comma + "{\"mesh\":" + n + ",\"translation\":[" + n + ",0,0]}";
        meshes    += comma + "{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1,\"material\":" + n + "}]}";
        materials += comma + "{\"name\":\"" + (i % 2 ? "odd" : "even") + "\",\"alphaMode\":\"" + (parts[i] == 'b' ? "BLEND" : "OPAQUE") + "\"" +
                     (parts[i] == 'p' ? ",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0}}}" : "}");
    }
    std::ofstream f(path, std::ios::binary);
    if (parts.empty()) { f << "{ this is no model"; return; }
    f << "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[" << list << "]}],\"nodes\":[" << nodes << "],\"meshes\":[" << meshes
      << "],\"materials\":[" << materials << "],";
    if (parts.find('p') != std::string::npos) f << "\"textures\":[{\"source\":0}],\"images\":[{\"uri\":\"data:image/png;base64," << kPicture << "\"}],";
    f << "\"buffers\":[{\"uri\":\"" << fs::path(bin).filename().string() << "\",\"byteLength\":48}],"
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

struct Lists {
    std::vector<DrawItem>  solid, through;
    std::vector<glm::mat4> moves;                               // SceneDraws::moves
    std::unordered_map<uint32_t, glm::mat4> places;             // plain(): where the objects were the last time
};

/// The list the long way: every object, one after the other, from nothing.
void plain(const sc::Scene& scene, const SceneDraws::From& f, Lists& out) {
    out.solid.clear();
    out.through.clear();
    out.moves.assign(1, glm::mat4(1.0f));
    const auto before = std::exchange(out.places, {});
    uint32_t moved = 0;
    const auto clear = [](const Material* m) { return m && m->params().transmission.x > 0.0f; };
    const auto add = [&](DrawItem d, bool through) {
        d.is_blend = through;
        d.moved    = moved;
        (through ? out.through : out.solid).push_back(d);
    };
    for (const auto& e : scene.GetEntities()) {
        if (!e || !e->IsActiveInHierarchy()) continue;
        const sc::Entity& o = *e;
        const glm::mat4* known = f.ecs->world_matrix(o.GetTransform());
        const glm::mat4 place = known ? *known : o.GetTransform()->GetWorldMatrix();
        moved = 0;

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
        if (!path.empty() || (mr && f.shapes.get(mr->GetMeshType()))) {
            out.places[o.GetId()] = place;
            if (const auto was = before.find(o.GetId()); was != before.end() && was->second != place) {
                moved = static_cast<uint32_t>(out.moves.size());
                out.moves.push_back(was->second * glm::inverse(place));
            }
        }
        const auto too_far = [&](const AABB& box) {
            if (!mr || mr->GetMaxViewDistance() <= 0.0f) return false;
            const AABB b = box.transform(place);
            return glm::distance(glm::clamp(f.eye, b.min, b.max), f.eye) > mr->GetMaxViewDistance();
        };
        const AssetMeshCache::Model* m = path.empty() ? nullptr : &f.models.model(path, f.device, f.pool, f.textures);
        if (m && m->coming()) continue;      // on its way, or no room: nothing is there
        if (const Scene* model = m ? m->scene.get() : nullptr) {
            const Material* own = mr && mr->GetOverrideAssetMaterial() ? material() : nullptr;
            if (too_far(m->box)) continue;
            for (DrawItem d : model->draw_items) {
                d.model = place * d.model;
                bool see = d.is_blend || clear(d.material);
                if (own) {
                    d.material = own;
                    see = d.is_blend || clear(own);
                } else if (mr) {
                    for (size_t i = 0; i < model->materials.size(); ++i) {
                        if (model->materials[i].get() != d.material) continue;
                        const auto* file = f.files.get(mr->GetSlotMaterial(model->material_names[i]));
                        if (!file) break;
                        d.material = f.materials.get_or_create(*file, f.pool, f.textures);
                        see = clear(d.material);
                        break;
                    }
                }
                add(d, blend || see);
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

/// What moved is said to come from where it was, and what did not from where it is.
bool same_moves(const std::vector<DrawItem>& a, const std::vector<glm::mat4>& moves, const std::vector<DrawItem>& b, const std::vector<glm::mat4>& want) {
    for (size_t i = 0; i < a.size(); ++i) {
        if ((a[i].moved != 0) != (b[i].moved != 0) || a[i].moved >= moves.size()) return false;
        const glm::vec4 at = a[i].model * glm::vec4(1.0f, 2.0f, 3.0f, 1.0f);
        const glm::vec3 is = glm::vec3(moves[a[i].moved] * at), should = glm::vec3(want[b[i].moved] * at);
        if (glm::distance(is, should) > 1e-3f * (1.0f + glm::length(should))) return false;
    }
    return true;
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
    VkBuffer        seen[2]{};      // the second corner of what is in the list, as the card reads it
    VkDeviceMemory  seen_memory[2]{};
    const float*    seen_at[2]{};
    uint32_t        n_seen[2]{};
    static constexpr uint32_t kSeen = 4096;
    size_t          read_right = 0, read_wrong = 0;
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
        for (int i = 0; i < 2; ++i) {
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bi.size  = kSeen * 12;
            bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            vkCreateBuffer(vk, &bi, nullptr, &seen[i]);
            VkMemoryRequirements need{};
            vkGetBufferMemoryRequirements(vk, seen[i], &need);
            VkPhysicalDeviceMemoryProperties types{};
            vkGetPhysicalDeviceMemoryProperties(device.get_physical_device(), &types);
            constexpr VkMemoryPropertyFlags kRead = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mi.allocationSize = need.size;
            while (!(need.memoryTypeBits >> mi.memoryTypeIndex & 1) || (types.memoryTypes[mi.memoryTypeIndex].propertyFlags & kRead) != kRead) ++mi.memoryTypeIndex;
            vkAllocateMemory(vk, &mi, nullptr, &seen_memory[i]);
            vkBindBufferMemory(vk, seen[i], seen_memory[i], 0);
            void* at = nullptr;
            vkMapMemory(vk, seen_memory[i], 0, VK_WHOLE_SIZE, 0, &at);
            seen_at[i] = static_cast<const float*>(at);
        }
    }
    /// The card reads the second corner of every model in the list: (1, 0, 0) in all of them.
    void read(VkCommandBuffer commands, const std::vector<DrawItem>& list) {
        const size_t i = (frame - 1) % 2;
        for (const DrawItem& d : list) {
            if (d.is_terrain || d.mesh->vertex_count() != 3 || n_seen[i] == kSeen) continue;
            const VkBufferCopy part{sizeof(CardVertex), VkDeviceSize{12} * n_seen[i]++, 12};
            vkCmdCopyBuffer(commands, d.mesh->get_vertex_buffer(), seen[i], 1, &part);
        }
    }
    void look_at_read(size_t i) {
        for (uint32_t k = 0; k < n_seen[i]; ++k) {
            const float* p = seen_at[i] + 3 * k;
            ++(p[0] == 1.0f && p[1] == 0.0f && p[2] == 0.0f ? read_right : read_wrong);
        }
        n_seen[i] = 0;
    }
    void close() {
        VkDevice vk = device.get_device();
        vkDeviceWaitIdle(vk);
        shapes = {};
        for (VkFence f : done) vkDestroyFence(vk, f, nullptr);
        for (int i = 0; i < 2; ++i) { vkDestroyBuffer(vk, seen[i], nullptr); vkFreeMemory(vk, seen_memory[i], nullptr); }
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
        look_at_read(i);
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
    uint64_t  room = 0;                  // for models, in bytes; 0: all of them, at once
    bool      automatic = false;         // ... as many as the driver has room for
    double    patience = 15.0;
    std::vector<glm::vec3> others;       // points that count besides the eye
    uint64_t  most_on_card = 0;
    Lists     list, want;
    size_t    frames = 0, wrong = 0;
    double    sync_ms = 0.0, list_ms = 0.0, models_ms = 0.0;

    explicit Editor(Card& c, bool workers = false) : card(c), textures(&c.device) {
        if (!workers) return;
        tasks.start(2);
        models.set_task_runner(&tasks);
        materials.set_task_runner(&tasks);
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
        const auto begin = clock::now();
        tasks.poll();
        models_ms = ms(begin, clock::now());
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
            materials.frame(cmd, &card.device, &textures);
            if (!room) return;
            const auto t1 = clock::now();
            models.frame(cmd, {&card.device, card.pool.get(), &textures, eye, {0, 0, -1}, others, automatic ? 0 : room, false, patience});
            most_on_card = std::max(most_on_card, models.numbers().on_card);
            draws.build(scene, from(), list.solid, list.through);
            models_ms += ms(t1, clock::now());
            card.read(cmd, list.solid);
            card.read(cmd, list.through);
        });
        // The kept list first: what the loop asks for is there afterwards, also for a list that forgot to ask.
        const auto t1 = clock::now();
        if (how == Plain) plain(*scene, from(), want);
        else if (!room)   draws.build(scene, from(), list.solid, list.through);
        list_ms = ms(t1, clock::now());
        bool right = true;
        if (how == Compare) {
            plain(*scene, from(), want);
            right = same(list.solid, want.solid) && same(list.through, want.through) &&
                    same_moves(list.solid, draws.moves(), want.solid, want.moves) && same_moves(list.through, draws.moves(), want.through, want.moves);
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
    check(ed.frame() && ed.draws.moves().size() == 3, "a parent that is drawn as nothing itself takes along what is below it: two have moved");
    check(ed.frame() && ed.draws.moves().size() == 1 && std::none_of(ed.want.solid.begin(), ed.want.solid.end(), [](const DrawItem& d) { return d.moved != 0; }),
          "and stand still in the next frame");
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

    renderer(house)->SetAlphaMode(sc::AlphaMode::Opaque);
    check(ed.frame() && counts() == Counts{5, 5}, "a model is as its own materials say again");
    renderer(house)->SetSlotMaterial("odd", file("wall.mat"));
    check(ed.frame() && counts() == Counts{4, 6}, "one material of a model is replaced, by its name: glass");
    write_model(file("house.gltf"), "bobo");
    check(ed.until([&] { return counts() == Counts{3, 9}; }), "the model is saved with other parts, and still has it");
    renderer(house)->SetSlotMaterial("odd", file("nothing.mat"));
    check(ed.frame() && counts() == Counts{5, 7}, "one that cannot be read: the model's own");
    renderer(house)->SetSlotMaterial("odd", "");
    check(ed.frame() && counts() == Counts{5, 7}, "and taken away again");
    renderer(house)->SetAlphaMode(sc::AlphaMode::Blend);
    check(ed.frame() && counts() == Counts{3, 9}, "blended as a whole again");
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

void at_random(Card& card, uint32_t seed, bool workers, uint64_t room = 0) {
    std::printf("\nAt random, models are read %s:\n", room ? "near first, and not all of them have room" : workers ? "on workers" : "at once");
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
    ed.room     = room;
    ed.patience = 0.3;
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
    bool right = ed.until([&] { return !ed.models.still_loading(); });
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
            case 26: if (mr) mr->SetSlotMaterial(dice(2) ? "odd" : "even", dice(3) ? mat() : ""); break;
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
                const int c = static_cast<int>(dice(27));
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
        check(ed.until([&] { return !ed.models.still_loading(); }), "and until the last model is there");
    }
    if (room) {
        const auto n = ed.models.numbers();
        check(ed.most_on_card <= room && n.on_card > 0, "never more on the card than there is room for (" + std::to_string(ed.most_on_card) + " of " + std::to_string(room) + " bytes)");
    }
    check(looked < kFrames * ed.scene->GetEntities().size() / 2, "with " + std::to_string(looked / kFrames) + " objects looked at in a frame on average");
}

// ------------------------------------------------------------------ near first

void near_first(Card& card) {
    std::printf("\nForty models 50 m apart, and room for ten:\n");
    constexpr int kModels = 40, kRoom = 10;
    for (int i = 0; i < kModels; ++i) write_model(file("n" + std::to_string(i) + ".gltf"), "o");
    write_model(file("broken.gltf"), "");
    write_model(file("painted.gltf"), "p");
    Editor ed(card, true);
    ed.eye = {0, 0, 0};
    std::vector<std::shared_ptr<sc::Entity>> row;
    for (int i = 0; i < kModels; ++i) {
        // (Not in their order, so that the order cannot be right by accident.)
        row.push_back(ed.object(file("n" + std::to_string(i * 17 % kModels) + ".gltf")));
        row.back()->GetTransform()->SetLocalPosition({static_cast<float>(i * 17 % kModels) * 50.0f, 0, 0});
    }
    constexpr uint64_t kOne = 3 * 28 + 8 + 3 * 2;      // three points, one white, three corners
    ed.room = kOne * kRoom + kOne / 2;
    /// Which of the row are in the list, by their place.
    const auto there = [&] {
        std::vector<int> at;
        for (const DrawItem& d : ed.want.solid) at.push_back(static_cast<int>(d.model[3][0] / 50.0f + 0.5f));
        std::sort(at.begin(), at.end());
        return at;
    };
    const auto from_to = [](int a, int b) { std::vector<int> v; for (int i = a; i <= b; ++i) v.push_back(i); return v; };
    // (Who uses what is looked at every half second, a jump of the camera at once.)
    const auto rest = [&] { return ed.until([&] { return !ed.models.still_loading(); }); };
    const auto soon = [&] { for (int i = 0; i < 60; ++i) { ed.frame(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); } return rest(); };

    check(ed.frame() && ed.want.solid.empty() && ed.models.still_loading(), "in the first frame there is nothing, and no cube either");
    check(rest() && there() == from_to(0, kRoom - 1), "the ten nearest are there");
    ed.eye.x = 500.0f;
    ed.frame();
    check(ed.models.still_loading() && rest() && there() == from_to(5, 14), "a jump to the tenth: the five on each side, said to be missing at once");
    bool right = true;
    size_t fewest = 100;
    for (int i = 0; i < 400; ++i) {      // 1000 m further, 2.5 m a frame
        ed.eye.x += 2.5f;
        right  = ed.frame() && right;
        fewest = std::min(fewest, ed.want.solid.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    check(right && fewest >= 5, "a flight along the row: the list is right in every frame, and never has less than " + std::to_string(fewest));
    check(soon() && there() == from_to(25, 34), "and the ten nearest at its end");
    ed.others = {{0, 0, 0}};
    right = soon();
    // (At 150 m two are there already, and they stay before the one at the start.)
    check(right && there() == std::vector<int>{0, 1, 2, 27, 28, 29, 30, 31, 32, 33}, "somebody else at the start of the row: the nearest three there, and seven here");
    ed.others.clear();
    check(ed.most_on_card <= ed.room, "never more than there is room for");

    const auto broken = ed.object(file("broken.gltf")), painted = ed.object(file("painted.gltf"));
    broken->GetTransform()->SetLocalPosition({1500, 0, 0});
    painted->GetTransform()->SetLocalPosition({1500, 0, 0});
    ed.room += 1000;      // (the picture is four times 25 dots, a third more, and a triangle)
    ed.frame();
    check(soon() && ed.want.solid.size() > 2 && std::count_if(ed.want.solid.begin(), ed.want.solid.end(), [&](const DrawItem& d) { return d.mesh == card.shapes.get(sc::MeshType::Cube); }) == 1,
          "one that cannot be read is a cube, and one with a picture is there");
    write_model(file("broken.gltf"), "oo");
    check(ed.until([&] { return !ed.models.still_loading() && std::none_of(ed.want.solid.begin(), ed.want.solid.end(), [&](const DrawItem& d) { return d.mesh == card.shapes.get(sc::MeshType::Cube); }); }),
          "mended, it comes");

    ed.room = kOne * 100;
    check(soon() && ed.models.numbers().all_fit && ed.models.numbers().there == kModels + 2, "with room for all, all are there");
    ed.eye.x = 0.0f;
    for (int i = 0; i < 30; ++i) ed.frame();
    check(ed.models.numbers().there == kModels + 2, "and stay when the camera goes away");
    ed.patience = 0.2;
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    for (int i = 0; i < 5; ++i) ed.frame();
    check(ed.models.numbers().there == kModels + 2, "nor does one go after a while without a picture");
    bool quiet = rest();
    for (int i = 0; i < 120; ++i) { ed.frame(); quiet = quiet && !ed.models.still_loading(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    check(quiet, "once all are there, nothing is said to be missing in any frame");
    for (int i = 0; i < 12; ++i) ed.scene->RemoveEntity(row[static_cast<size_t>(i)]);
    check(ed.until([&] { return ed.models.numbers().there == kModels - 10; }), "of twelve that are deleted nothing stays after a while");
    row[20]->SetActive(false);
    soon();
    check(ed.models.numbers().there == kModels - 10, "that of one that is switched off does");

    ed.room = kOne * kRoom;
    check(soon() && ed.models.numbers().there <= kRoom, "less room: the furthest go");
    ::gws::live::set(::gws::live::ModelsAtOnce, true);
    check(ed.until([&] { return !ed.models.still_loading() && ed.want.solid.size() >= kModels - 11; }), "with the switch all are there at once, as they used to be");
    ::gws::live::set(::gws::live::ModelsAtOnce, false);
    check(soon() && ed.models.numbers().there <= kRoom && ed.models.numbers().there > 0, "and without it again as many as there is room for");
    ed.automatic = true;
    right = soon();
    const auto n = ed.models.numbers();
    check(right && n.all_fit && n.there == n.in_use && n.there == kModels - 11 && n.budget > (64ull << 20) && n.budget < (1ull << 42),
          "as much as the driver has room for: " + std::to_string(n.budget >> 20) + " MB, and all are there");

    // Another scene is opened: the same files, each somewhere else.
    ed.automatic = false;
    ed.room      = kOne * kRoom + kOne / 2;
    ed.scene     = std::make_shared<sc::Scene>();
    for (int i = 0; i < kModels; ++i) ed.object(file("n" + std::to_string(i * 7 % kModels) + ".gltf"))->GetTransform()->SetLocalPosition({static_cast<float>(i) * 50.0f, 0, 0});
    ed.frame();
    check(ed.models.still_loading() && ed.models.surroundings_loading(), "another scene: in its first frame it is known that something near is missing");
    // (The tenth may be one 50 m further that was there already: it counts as a little nearer.)
    right = rest();
    auto of_it = there();
    const bool ten = of_it.size() == kRoom && of_it.back() <= kRoom;
    std::string which;
    for (const auto k : of_it) which += " " + std::to_string(k);
    of_it.resize(kRoom - 1);
    check(right && ten && of_it == from_to(0, kRoom - 2), "and then the nearest of that one are there (" + std::string(right ? "at rest:" : "not at rest:") + which + "; " + std::to_string(ed.models.numbers().on_card) + " of " + std::to_string(ed.room) + " bytes)");
    check(ed.wrong == 0, "every list was right (" + std::to_string(ed.frames) + " frames)");
}

// ------------------------------------------------------------------ pictures that come later

void pictures_later(Card& card) {
    std::printf("\nPictures of materials, read on workers:\n");
    const auto picture = [](const std::string& path) {          // 64 x 64 dots, as a .tga
        std::string b(18, '\0');
        b[2] = 2; b[12] = 64; b[14] = 64; b[16] = 24;
        std::ofstream(path, std::ios::binary) << b + std::string(64 * 64 * 3, '\x40');
    };
    picture(file("bricks.tga"));
    picture(file("grain.tga"));
    auto wall = paint(0.3f), other = paint(0.6f), broken = paint(0.9f);
    wall.albedo_map          = other.albedo_map = file("bricks.tga");
    wall.detail_albedo_map   = broken.detail_albedo_map = file("grain.tga");
    wall.detail_albedo_strength = broken.detail_albedo_strength = 0.5f;
    broken.albedo_map        = file("no_such.tga");
    broken.detail_albedo_map = file("nor_this.tga");

    Editor ed(card, true);
    const auto get = [&](const gws::assets::MaterialDesc& d) { return ed.materials.get_or_create(d, card.pool.get(), &ed.textures); };
    Material* const a = get(wall); Material* const b = get(other); Material* const c = get(broken);
    const Texture* const white = ed.textures.white();
    check(a && b && c && a->bound_textures()[0] == white && a->params().detail.y == 0.0f && ed.materials.still_loading(),
          "at first a material has its plain colours, and no strength for a picture that is not there");
    check(ed.until([&] { get(wall); get(other); get(broken); return !ed.materials.still_loading(); }) && get(wall) == a && get(other) == b, "they come, and the materials stay the same ones");
    check(a->bound_textures()[0] != white && a->bound_textures()[0] == b->bound_textures()[0] && a->params().detail.y == 0.5f, "both show the one picture, and the detail has its strength");
    check(get(broken) == c && c->bound_textures()[0] == white && c->params().detail.y == 0.0f, "where there is none it stays plain");
    auto third = paint(0.1f);
    third.albedo_map = wall.albedo_map;
    check(get(third)->bound_textures()[0] == a->bound_textures()[0] && !ed.materials.still_loading(), "a third one with it has it at once");
    ::gws::live::set(::gws::live::ModelsAtOnce, true);
    picture(file("tiles.tga"));
    third.albedo_map = file("tiles.tga");
    check(get(third)->bound_textures()[0] != white, "with the switch it is read at once, as it used to be");
    ::gws::live::set(::gws::live::ModelsAtOnce, false);
    picture(file("late.tga"));
    third.albedo_map = file("late.tga");
    get(third);                          // and the editor is closed before it is there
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

void many_models(Card& card) {
    constexpr int kModels = 9000;
    std::printf("\n%d models are asked for in one frame, and there is room for half of them:\n", kModels);
    for (int i = 0; i < kModels; ++i) write_model(file("m" + std::to_string(i) + ".gltf"), "o");
    Editor ed(card, true);
    ed.room = kModels * 164 / 2;
    for (int i = 0; i < kModels; ++i)
        ed.object(file("m" + std::to_string(i) + ".gltf"))->GetTransform()->SetLocalPosition({static_cast<float>(i % 95) * 20.0f, 0, static_cast<float>(i / 95) * 20.0f});
    const auto begin = std::chrono::steady_clock::now();
    std::vector<double> took;
    do {
        ed.frame(Editor::Alone);
        took.push_back(ed.models_ms);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (ed.models.still_loading() && took.size() < 20000);
    const double first = took[0], all = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    std::sort(took.begin(), took.end());
    std::printf("  the main thread, for the models and the list: first frame %.2f ms, middle %.2f ms, 99 of 100 below %.2f ms, longest %.2f ms (%zu frames, %.1f s)\n",
                first, took[took.size() / 2], took[took.size() * 99 / 100], took.back(), took.size(), all);
    const auto n = ed.models.numbers();
    check(!ed.models.still_loading() && n.there > kModels / 3 && n.on_card <= ed.room, std::to_string(n.there) + " of them are there");
}

}  // namespace

/// The lens (depth of field, motion blur) in numbers; needs no card.
void lens() {
    std::printf("\n[lens]\n");
    const float n = 0.1f, f = 1000.0f;      // the camera's own depth: 1 near, 0 far
    glm::mat4   proj(0.0f);
    proj[0][0] = proj[1][1] = 1.0f;
    proj[2][2] = n / (f - n);
    proj[3][2] = n * f / (f - n);
    proj[2][3] = -1.0f;
    const glm::vec2 k = near_from_depth(proj);
    bool right = true;
    for (const float d : {0.2f, 2.0f, 30.0f, 900.0f}) {
        const float z = (proj[2][2] * -d + proj[3][2]) / d;
        right = right && std::abs((z + k.x) * k.y - 1.0f / d) < 2e-3f / d;
    }
    check(right, "a distance comes back out of the depth");
    LensLook look;
    look.focus = true; look.strength = 1.0f; look.distance = 8.0f; look.strength_front = 0.0f;
    const glm::uvec2 size(1920, 1080);
    const auto at = [&](float seconds) { return lens_numbers(look, size, glm::vec2(1.0f), proj, glm::vec2(0.0f), seconds, false); };
    const LensNumbers full = at(1.0f / 60.0f);
    check(full.blur.x * full.blur.w >= full.blur.z * 0.999f, "at full strength a far wall behind somebody at 8 m is as blurred as it gets");
    check(full.blur.y == 0.0f, "without blur in front what is near stays sharp");
    look.strength = 0.0f;
    check(at(1.0f / 60.0f).blur.x == 0.0f, "no strength, no blur");
    look.motion = true; look.shutter = 0.5f;
    check(std::abs(at(1.0f / 30.0f).move.x / 30.0f - at(1.0f / 120.0f).move.x / 120.0f) < 1e-4f, "motion is smeared over the same time at 30 and at 120 pictures a second");
    check(at(0.0f).move.x == 0.0f, "no motion while time stands still");
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== scenedraws_check ===\n\n");
    lens();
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
    near_first(card);
    pictures_later(card);
    at_random(card, 13, true, 1100);
    check(card.read_right > 1000 && card.read_wrong == 0, "the card read every model in the list of its frame: " + std::to_string(card.read_right) + " right, " + std::to_string(card.read_wrong) + " wrong");
    if (argc > 1 && std::string(argv[1]) == "time") { how_long(card); many_models(card); }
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
