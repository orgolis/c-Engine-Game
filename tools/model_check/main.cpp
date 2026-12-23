// ====================
// model_check — headless custom-model load + culling verification
// ====================
//
// Reproduces the editor's model path end-to-end without a window:
//   1. Loads each given model file through the editor's OWN AssetMeshCache
//      (the same code build_draw_items uses), reporting meshes / draw items /
//      materials / bounding boxes — a null here is exactly the "model falls
//      back to a cube" bug.
//   2. Runs the NEW cull_draw_items_frustum (sphere fast-path + compaction)
//      over each model's draw list from a typical editor camera and reports
//      kept/culled — a full cull of an on-screen model = false-cull bug.
//   3. Loads the plate of modelimport_check in every format (OBJ, glTF, FBX,
//      USD, USDZ), on this thread and on a worker as the editor does: its size,
//      its picture on the graphics card, and that it follows its file. A Mesh
//      collider of the same file has the same shape, and a file that is cut
//      off is refused by both.
//
//   model_check [model files...]        (default: scans assets/models)

#include "scene_render_bridge.h"   // AssetMeshCache + build path (editor header)
#include "asset_path_util.h"       // utf8_path
#include "collider_mesh.h"         // the triangles a Mesh collider takes from a file
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_scene_material.h"
#include "vulkan/culling.h"
#include "asset_pipeline/model_import.h"
#include "jobs/job_system.h"
#include "../modelimport_check/test_models.h"   // the plate in every format

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

using namespace gws::renderer::gpu;
namespace fs = std::filesystem;

/// How many triangles a Mesh collider made of this file has.
static size_t collider_tris(const std::string& path) {
    std::vector<glm::vec3> corners;
    return schizo::editor::collider_triangles(path, corners) ? corners.size() / 3 : 0;
}

static int check_plates(VulkanDevice& device, VkDescriptorSetLayout layout, VkDescriptorPool pool) {
    int failures = 0;
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / "gws_model_check" / fs::path(std::u8string(u8"Папка с моделями"));
    fs::remove_all(dir, ec);
    TextureManager textures(&device);
    const auto is_size = [](const Scene* s, float depth) {
        if (!s) return false;
        const Mesh* m = nullptr;                        // a mesh without triangles has an empty place
        for (const auto& x : s->meshes) if (x) { if (m) return false; m = x.get(); }
        if (!m) return false;
        const AABB& b = m->bounding_box();
        return glm::length(b.min - glm::vec3(-0.5f, 0, 0)) < 1e-3f && glm::length(b.max - glm::vec3(0.5f, 2, depth)) < 1e-3f;
    };
    for (const bool worker : {false, true}) {
        std::vector<std::string> files = testmodels::write_plates(dir);
        for (std::string& more : testmodels::write_gltf_ways(dir)) files.push_back(std::move(more));
        gws::tasks::TaskRunner tasks;
        tasks.start(4);
        schizo::editor::AssetMeshCache cache;
        if (worker) cache.set_task_runner(&tasks);
        const auto load = [&](const std::string& file) {
            const Scene* s = cache.get_or_load(file, &device, layout, pool, &textures);
            while (cache.loads_in_flight()) {
                tasks.poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return worker ? cache.get_or_load(file, &device, layout, pool, &textures) : s;
        };
        for (const std::string& file : files) {
            const Scene* s = load(file);
            const bool picture = s && s->textures.size() == 1 && s->textures[0] && s->textures[0].get() != textures.white();
            const bool ok = is_size(s, 0.0f) && s->draw_items.size() == 1 && s->draw_items[0].model == glm::mat4(1.0f) && picture;
            std::printf("[%s] %s, read on %s: %s\n", ok ? "OK  " : "FAIL", file.substr(file.find_last_of('/') + 1).c_str(), worker ? "a worker" : "this thread",
                        !s ? "NOT READ (the editor would show a cube)" : !is_size(s, 0.0f) ? "the wrong size" : !picture ? "WITHOUT ITS PICTURE" : !ok ? "IN THE WRONG PLACE" : "1 x 2 m with its picture");
            failures += ok ? 0 : 1;
        }
        const std::vector<std::string> broken = testmodels::write_gltf_broken(dir);
        for (const std::string& file : broken) {
            const bool ok = load(file) == nullptr;
            std::printf("[%s] %s, read on %s: %s\n", ok ? "OK  " : "FAIL", file.substr(file.find_last_of('/') + 1).c_str(), worker ? "a worker" : "this thread", ok ? "refused" : "TAKEN FOR A MODEL");
            failures += ok ? 0 : 1;
        }
        if (!worker) {      // what collides is what is drawn
            int wrong = 0;
            for (const std::string& file : files) {
                std::vector<glm::vec3> at;
                glm::vec3 lo(1e9f), hi(-1e9f);
                schizo::editor::collider_triangles(file, at);
                for (const glm::vec3& p : at) { lo = glm::min(lo, p); hi = glm::max(hi, p); }
                if (at.size() == 6 && glm::length(lo - glm::vec3(-0.5f, 0, 0)) < 1e-3f && glm::length(hi - glm::vec3(0.5f, 2, 0)) < 1e-3f) continue;
                std::printf("[FAIL] a collider of %s has %zu corners, or stands elsewhere\n", file.substr(file.find_last_of('/') + 1).c_str(), at.size());
                ++wrong;
            }
            for (const std::string& file : broken)
                if (collider_tris(file) != 0) { std::printf("[FAIL] a collider of %s\n", file.substr(file.find_last_of('/') + 1).c_str()); ++wrong; }
            if (wrong == 0) std::printf("[OK  ] a Mesh collider has the same shape in %zu files, and none in %zu that are cut off\n", files.size(), broken.size());
            failures += wrong;
        }
        // Exported again with another shape: the picture on the screen follows.
        for (const size_t i : {size_t{1}, size_t{2}, size_t{4}}) {   // OBJ, FBX, USD
            testmodels::How h;
            h.face = &testmodels::kSlanted;
            if (i == 2) h.unit = 0.01;
            testmodels::write(schizo::editor::utf8_path(files[i]), i == 1 ? testmodels::obj(h, "plate.mtl") : i == 2 ? testmodels::fbx(h) : testmodels::usda(h));
            size_t dropped = 0;
            for (int wait = 0; wait < 200 && dropped == 0; ++wait) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                dropped = cache.poll_reload([&] { vkDeviceWaitIdle(device.get_device()); });
            }
            const bool ok = dropped == 1 && is_size(load(files[i]), 1.0f);
            std::printf("[%s] %s written again, read on %s: %s\n", ok ? "OK  " : "FAIL", files[i].substr(files[i].find_last_of('/') + 1).c_str(), worker ? "a worker" : "this thread",
                        dropped == 0 ? "NOTHING NOTICED" : ok ? "the new shape" : "NOT THE NEW SHAPE");
            failures += ok ? 0 : 1;
        }
        tasks.stop();
        cache.clear();
    }
    // A normal map lights the plate the same as OBJ and as glTF: the tangent along
    // the picture, and cross(normal, tangent) * w up in it.
    schizo::assets::ImportedScene plate;
    bool ok = schizo::assets::import_model(testmodels::write_plates(dir)[1], plate);
    if (ok) {
        std::vector<SceneVertex> v(plate.meshes[0].vertices.size() / sizeof(schizo::assets::ImportedVertex));
        const auto* from = reinterpret_cast<const schizo::assets::ImportedVertex*>(plate.meshes[0].vertices.data());
        for (size_t i = 0; i < v.size(); ++i) {
            v[i].position = {from[i].px, from[i].py, from[i].pz};
            v[i].normal = {from[i].nx, from[i].ny, from[i].nz};
            v[i].uv = {from[i].u, from[i].v};
        }
        schizo::editor::AssetMeshCache::generate_tangents(v, plate.meshes[0].indices);
        for (const SceneVertex& x : v) ok = ok && glm::length(x.tangent - glm::vec4(1, 0, 0, 1)) < 1e-3f;
    }
    std::printf("[%s] a normal map stands the right way up on an imported model\n", ok ? "OK  " : "FAIL");
    failures += ok ? 0 : 1;
    fs::remove_all(dir, ec);
    return failures;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== model_check: custom-model load + culling + collider ===\n");

    std::vector<std::string> paths;
    for (int i = 1; i < argc; ++i) paths.push_back(argv[i]);
    if (paths.empty()) {
        std::error_code ec;
        auto is_model = [](std::string x) {
            for (char& c : x) c = static_cast<char>(::tolower(c));
            return x.ends_with(".glb") || x.ends_with(".gltf") || schizo::assets::can_import_model(x);
        };
        for (const char* folder : {"assets/models", "assets/test_fbx", "assets/test_usd"})
            for (const auto& e : fs::directory_iterator(folder, ec))
                if (e.is_regular_file() && is_model(e.path().string()))
                    paths.push_back(e.path().string());
        if (paths.empty()) {
            std::printf("model_check: no inputs and assets/models not found (run from repo root)\n");
            return 1;
        }
    }

    VulkanDevice device;
    RenderConfig cfg{};
    cfg.window_width = 64; cfg.window_height = 64;
    cfg.enable_validation = true;
    cfg.app_name = "model_check";
    try { device.initialize(cfg); }
    catch (const std::exception& e) {
        std::printf("model_check: device init failed: %s\n", e.what());
        return 1;
    }

    VkDescriptorSetLayout layout = Material::create_descriptor_set_layout(device.get_device());
    VkDescriptorPool      pool   = Material::create_descriptor_pool(device.get_device(), 64);

    // Typical editor camera: a few units up/back, looking at the origin.
    const glm::mat4 view = glm::lookAt(glm::vec3(6.0f, 5.0f, 10.0f),
                                       glm::vec3(0.0f, 0.0f, 0.0f),
                                       glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 proj = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 1000.0f);
    const Frustum frustum = Frustum::from_matrix(proj * view);
    // The cull fans out across the job system above 2048 items; without it
    // only the serial path would ever be exercised here.
    gws::jobs::JobSystem::instance().init();

    schizo::editor::AssetMeshCache cache;
    int failures = argc > 1 ? 0 : check_plates(device, layout, pool);

    for (const std::string& path : paths) {
        const auto* scene = cache.get_or_load(path, &device, layout, pool);
        if (!scene) {
            std::printf("[LOAD FAIL] %s  -> get_or_load returned null (editor would show a CUBE)\n",
                        path.c_str());
            ++failures;
            continue;
        }

        // Report geometry + bounds.
        size_t total_lods = 0;
        const Mesh* first = nullptr;
        for (const auto& m : scene->meshes) {
            if (!m) continue;
            if (!first) first = m.get();
            for (const auto& sm : m->submeshes()) total_lods += sm.lods.size();
        }
        const AABB bb0 = first ? first->bounding_box() : AABB{};
        std::printf("[OK]   %-40s meshes=%zu draws=%zu mats=%zu lods=%zu bb=(%.1f,%.1f,%.1f)..(%.1f,%.1f,%.1f)\n",
                    fs::path(path).filename().string().c_str(),
                    scene->meshes.size(), scene->draw_items.size(),
                    scene->materials.size(), total_lods,
                    bb0.min.x, bb0.min.y, bb0.min.z, bb0.max.x, bb0.max.y, bb0.max.z);

        // Cull the model's draws at the origin with the editor-style camera.
        // A model sitting at the origin must never be fully culled.
        std::vector<DrawItem> draws = scene->draw_items;
        // Normalize: recenter + scale the model to a ~4-unit box at origin so
        // huge city models and tiny props all sit in view identically.
        if (first) {
            const AABB& bb = bb0;
            const glm::vec3 c = bb.center();
            const float r = glm::max(bb.bounding_radius(), 1e-3f);
            const float s = 2.0f / r;
            const glm::mat4 norm =
                glm::scale(glm::mat4(1.0f), glm::vec3(s)) *
                glm::translate(glm::mat4(1.0f), -c);
            for (auto& d : draws) d.model = norm * d.model;
        }
        CullingStats stats{};
        cull_draw_items_frustum(draws, frustum, &stats);
        const bool all_culled = (stats.input_items > 0 && stats.output_items == 0);
        std::printf("       cull: %u -> %u (culled %u)%s\n",
                    stats.input_items, stats.output_items, stats.culled_frustum,
                    all_culled ? "   <-- FALSE CULL (model is on-screen!)" : "");
        if (all_culled) ++failures;

        // cull_draw_items_frustum_into (what the render graph and the editor's
        // shadow list use) must keep exactly what copy-then-cull keeps, in the
        // same order, on both sides of the parallel threshold, and append
        // rather than overwrite. A grid of copies, many off-screen.
        if (!draws.empty()) {
            for (const size_t target : {size_t{300}, size_t{6000}}) {
                std::vector<DrawItem> grid;
                grid.reserve(target);
                for (size_t k = 0; grid.size() < target; ++k) {
                    const glm::mat4 t = glm::translate(glm::mat4(1.0f),
                        glm::vec3(float(k % 41) * 3.0f - 60.0f, float((k / 41) % 7) * 3.0f - 9.0f,
                                  -float(k / 287) * 3.0f));
                    for (const auto& d : draws) {
                        if (grid.size() == target) break;
                        DrawItem g = d;
                        g.model = t * d.model;
                        grid.push_back(g);
                    }
                }
                std::vector<DrawItem> ref = grid;
                cull_draw_items_frustum(ref, frustum);
                std::vector<DrawItem> into;
                CullingStats s1{}, s2{};
                cull_draw_items_frustum_into(grid.data(), grid.size(), into, frustum, &s1);
                cull_draw_items_frustum_into(grid.data(), grid.size(), into, frustum, &s2);  // appends
                bool same = into.size() == ref.size() * 2 && s1.output_items == ref.size() &&
                            s2.output_items == ref.size() &&
                            s1.culled_frustum == grid.size() - ref.size();
                for (size_t i = 0; same && i < into.size(); ++i) {
                    const DrawItem& r = ref[i % ref.size()];
                    same = into[i].mesh == r.mesh && into[i].submesh_index == r.submesh_index &&
                           into[i].model == r.model;
                }
                std::printf("       cull_into n=%zu: %zu kept%s\n", grid.size(), ref.size(),
                            same ? " (matches copy-then-cull, appends)" : "   <-- MISMATCH with copy-then-cull");
                if (!same || ref.empty() || ref.size() == grid.size()) ++failures;
            }
        }

        // Physics mesh-collider load: must read the SAME file the renderer just
        // loaded, the same way — a mismatch = model renders but has no collider.
        std::string low = path; for (char& ch : low) ch = static_cast<char>(::tolower(ch));
        if (!low.ends_with(".pak")) {
            const size_t tris = collider_tris(path);
            if (tris == 0) {
                std::printf("       collider: LOAD FAIL (renders but NO collider!)\n");
                ++failures;
            } else {
                std::printf("       collider: %zu triangles\n", tris);
            }

            // The renderer and the physics each read the file. If they ever disagree,
            // colliders stand somewhere the model is not, and nothing errors -- the
            // player just collides with thin air. Counted from index buffers, so this
            // compares what the renderer actually holds.
            size_t renderer_tris = 0;
            for (const auto& m : scene->meshes)
                if (m) for (const auto& sm : m->submeshes())
                    if (!sm.lods.empty()) renderer_tris += sm.lods[0].index_count / 3;
            if (renderer_tris != tris) {
                std::printf("       collider: MISMATCH — renderer %zu tris vs collider %zu tris\n"
                            "                 (it would not match the visible mesh)\n",
                            renderer_tris, tris);
                ++failures;
            } else {
                std::printf("       collider: the same %zu triangles as the renderer\n",
                            renderer_tris);
            }
        }
    }

    // Destroy all loaded scenes (their Vulkan meshes/materials/textures) BEFORE
    // the device — otherwise their destructors run at function-scope exit after
    // shutdown() and hit a dead VkDevice ("Invalid device" loader error).
    cache.clear();
    vkDestroyDescriptorPool(device.get_device(), pool, nullptr);
    vkDestroyDescriptorSetLayout(device.get_device(), layout, nullptr);
    device.shutdown();

    std::printf(failures == 0 ? "model_check: ALL OK\n"
                              : "model_check: %d FAILURES\n", failures);
    return failures == 0 ? 0 : 1;
}
