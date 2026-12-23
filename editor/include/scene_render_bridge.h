#pragma once

#include "primitive_meshes.h"
#include <utility>   // std::as_const: reads must not stamp the entity
#include "material_cache.h"       // .mat assets -> MaterialDesc -> gpu::Material
#include "vulkan/vulkan_scene_material.h"
#include "vulkan/vulkan_terrain_material.h"
#include "vulkan/vulkan_render_graph.h"
#include "vulkan/vulkan_gltf_loader.h"
#include "vulkan/vulkan_texture.h"
#include "vulkan/vulkan_texture_manager.h"   // managed texture loading (Stage 2)
#include "cooked_mesh_loader.h"   // cooked .pak bundles (Stage 2 cook->runtime loop)
#include "asset_path_util.h"      // utf8_path / resolve_asset_path (shared w/ physics)
#include "scene.h"
#include "entity.h"
#include "transform.h"
#include "mesh_component.h"
#include "mesh_renderer_component.h"
#include "terrain_component.h"
#include "terrain_layer_material.h"   // one place decides a layer's surface
#include "ecs_bridge.h"   // authoritative ECS world matrices (Stage 1.4 step 2)
#include "assets/asset_watcher.h"   // shared hot-reload file watching
#include "jobs/task_runner.h"       // background model parsing
#include "jobs/job_system.h"        // build_draw_items phase one
#include "profiler/profiler.h"      // draw.classify / draw.emit zones
#include <cstdlib>
#include <optional>
#include <utility>
#include <spdlog/spdlog.h>
#include "asset_pipeline/model_import.h"   // OBJ, FBX, USD (shared with the cooker and the physics)

#include <chrono>
#include <functional>
#include <unordered_set>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <spdlog/spdlog.h>
#include <cstdint>
#include "profiler/live_switches.h"   // debug switches, changeable live

namespace schizo::editor {

/// Build the surface description for an entity's MeshRendererComponent.
///
/// One resolution rule, in one place: an assigned `.mat` supplies EVERYTHING,
/// and the component's inline fields are used only when there is no material
/// asset (or it failed to load). Two half-materials competing for the same
/// surface — some fields from the asset, some from the component — is precisely
/// the confusion this replaces, so there is no blending between them.
///
/// Alpha mode always comes from the COMPONENT even when an asset is assigned:
/// it decides which render pass the entity is drawn in, which is a property of
/// this placement rather than of the material. The same glass material can be
/// legitimately cutout on one entity and blended on another.
inline gws::assets::MaterialDesc resolve_entity_material(
    const schizo::scene::MeshRendererComponent* mr,
    MaterialAssetCache* materials)
{
    gws::assets::MaterialDesc d;
    if (!mr) return d;

    const gws::assets::MaterialDesc* asset =
        (materials && mr->HasMaterial()) ? materials->get(mr->GetMaterialPath()) : nullptr;
    if (asset) {
        d = *asset;
        // Then this object's own values, for the fields it claims. Reading the
        // inline fields means an override needs no separate storage and
        // unticking one restores the asset's value with nothing to reset.
        using MR = schizo::scene::MeshRendererComponent;
        const uint32_t ov = mr->GetMaterialOverrides();
        if (ov & MR::kOverrideBaseColor) d.base_color = mr->GetColor();
        if (ov & MR::kOverrideMetallic)  d.metallic   = mr->GetMetallic();
        if (ov & MR::kOverrideRoughness) d.roughness  = mr->GetRoughness();
        if (ov & MR::kOverrideEmissive) {
            d.emissive           = mr->GetEmissive();
            d.emissive_intensity = mr->GetEmissiveIntensity();
        }
        if (ov & MR::kOverrideUv) {
            d.uv_scale  = mr->GetUvScale();
            d.uv_offset = mr->GetUvOffset();
        }
    } else {
        d.base_color         = mr->GetColor();
        d.metallic           = mr->GetMetallic();
        d.roughness          = mr->GetRoughness();
        d.occlusion          = mr->GetOcclusion();
        d.emissive           = mr->GetEmissive();
        d.emissive_intensity = mr->GetEmissiveIntensity();
        d.albedo_map         = mr->GetAlbedoTexturePath();
    }

    d.alpha_mode   = static_cast<gws::assets::MaterialAlphaMode>(mr->GetAlphaMode());
    d.alpha_cutoff = mr->GetAlphaCutoff();
    return d;
}

/// Lazily-loaded cache of mesh assets, keyed by file path. Dispatches on
/// extension: .gltf/.glb → tinygltf; .obj, .fbx and USD → import_model; .pak →
/// cooked. Failure is cached as nullptr so we don't retry every frame.
class AssetMeshCache {
public:
    const gws::renderer::gpu::Scene* get_or_load(
        const std::string& path,
        gws::renderer::gpu::VulkanDevice* device,
        VkDescriptorSetLayout mat_layout,
        VkDescriptorPool mat_pool,
        gws::renderer::gpu::TextureManager* textures = nullptr)
    {
        auto it = entries_.find(path);
        if (it != entries_.end()) {
            // Validate cached entry - check for nullptr before returning
            if (it->second) {
                return it->second.get();
            }
            // Cached as nullptr (failed load); don't retry
            return nullptr;
        }

        GWS_PROFILE_ZONE("asset.load");   // a miss: loaded (or its load started) now
        // Scene files carry repo-root-relative paths; resolve independent of
        // the launch CWD (build-editor/bin vs repo root). The CACHE stays
        // keyed on the original path so scene identity is stable.
        const std::string disk_path = resolve_asset_path(path);

        std::string ext;
        size_t dot = path.find_last_of('.');
        if (dot != std::string::npos) ext = path.substr(dot);
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c){ return std::tolower(c); });

        // ---- parse on a worker, upload here ------------------------------
        // Reading the file is pure CPU and is the expensive half for a large
        // model; Mesh::create / Material::create touch the device and must stay
        // on this thread. Splitting them is the whole reason the editor no
        // longer stalls on a big drop. .pak stays synchronous: it is already
        // the mmap zero-parse fast path.
        if ((ext == ".gltf" || ext == ".glb") && device && tasks_) {
            if (loading_.count(path)) return nullptr;
            loading_.insert(path);

            const std::string key = path;
            auto parsed = std::make_shared<std::shared_ptr<gws::renderer::gpu::ParsedGltfModel>>();

            tasks_->submit("Load " + std::filesystem::path(utf8_path(disk_path)).filename().string(),
                [disk_path, parsed](gws::tasks::TaskContext& ctx) {
                    ctx.set_progress(-1.0f, "parsing glTF");
                    auto m = gws::renderer::gpu::GltfLoader::parse(disk_path);
                    if (!ctx.cancelled()) *parsed = std::move(m);
                },
                [this, key, disk_path, parsed, device, mat_layout, mat_pool, textures]
                (const gws::tasks::TaskInfo& info) {
                    loading_.erase(key);
                    if (info.state != gws::tasks::TaskState::Succeeded || !*parsed) {
                        entries_[key] = nullptr;
                        std::error_code ec2;
                        const bool on_disk = std::filesystem::exists(utf8_path(disk_path), ec2);
                        spdlog::error("[AssetMeshCache] Failed to load '{}' (resolved '{}', file {})"
                                      " — the object keeps its primitive shape",
                                      key, disk_path,
                                      on_disk ? "present but parse failed" : "NOT FOUND on disk");
                        return;
                    }
                    // GPU work on the editor thread, per the TaskRunner contract.
                    auto built = gws::renderer::gpu::GltfLoader::build(
                        device, mat_layout, mat_pool, disk_path, *parsed, textures);
                    if (!built || built->draw_items.empty()) { entries_[key] = nullptr; return; }
                    spdlog::info("[AssetMeshCache] Loaded {} (async): {} draw items, {} meshes",
                                 key, built->draw_items.size(), built->meshes.size());
                    entries_[key] = std::move(built);
                    watch_file(key, disk_path);
                });
            return nullptr;
        }

        const bool model_file = schizo::assets::can_import_model(path);   // OBJ, FBX, USD
        if (model_file && device && tasks_) {
            if (loading_.count(path)) return nullptr;   // already in flight
            loading_.insert(path);

            const std::string key = path;
            auto parsed = std::make_shared<ParsedModel>();

            tasks_->submit("Load " + std::filesystem::path(utf8_path(disk_path)).filename().string(),
                [disk_path, parsed](gws::tasks::TaskContext& ctx) {
                    ctx.set_progress(-1.0f, "parsing");
                    parsed->ok = schizo::assets::import_model(disk_path, parsed->scene, &parsed->why);
                    if (ctx.cancelled()) parsed->ok = false;
                },
                [this, key, disk_path, parsed, device, mat_layout, mat_pool, textures](const gws::tasks::TaskInfo& info) {
                    using namespace gws::renderer::gpu;
                    loading_.erase(key);
                    if (info.state != gws::tasks::TaskState::Succeeded || !parsed->ok ||
                        parsed->scene.meshes.empty()) {
                        // Cache the failure so a broken file is not re-parsed
                        // every frame — the same reason the sync path does it.
                        entries_[key] = nullptr;
                        // Same diagnosis the synchronous path gives: "NOT FOUND"
                        // means a path problem, "present" means parse/upload.
                        // An error that does not say which is a bug report
                        // nobody can act on.
                        std::error_code ec2;
                        const bool on_disk = std::filesystem::exists(utf8_path(disk_path), ec2);
                        spdlog::error("[AssetMeshCache] Failed to load '{}' (resolved '{}', file {}): {}"
                                      " — the object keeps its primitive shape",
                                      key, disk_path,
                                      on_disk ? "present but parse failed" : "NOT FOUND on disk",
                                      parsed->why.empty() ? info.error : parsed->why);
                        return;
                    }
                    auto built = build_imported_scene(parsed->scene, disk_path,
                                                      device, mat_layout, mat_pool, textures);
                    if (!built) { entries_[key] = nullptr; return; }
                    spdlog::info("[AssetMeshCache] Loaded {} (async): {} draw items, {} meshes",
                                 key, built->draw_items.size(), built->meshes.size());
                    entries_[key] = std::move(built);
                    watch_file(key, disk_path);
                });

            // Null this frame: the caller already falls back to the entity's
            // primitive shape, so the model pops in when it is ready instead of
            // the editor freezing until it is.
            return nullptr;
        }

        std::unique_ptr<gws::renderer::gpu::Scene> scene;
        if (ext == ".gltf" || ext == ".glb") {
            if (device) {
                // Pass the TextureManager so glTF textures are deduplicated,
                // mipped, per-slot-sRGB-correct, hot-reloadable, and use the
                // shared default textures (cooked `.ctex` when present).
                scene = gws::renderer::gpu::GltfLoader::load(
                    device, mat_layout, mat_pool, disk_path, textures);
            } else {
                spdlog::error("[AssetMeshCache] Device is null for {}", path);
            }
        } else if (model_file) {
            if (device) {
                scene = load_model_scene(disk_path, device, mat_layout, mat_pool, textures);
            } else {
                spdlog::error("[AssetMeshCache] Device is null for {}", path);
            }
        } else if (ext == ".pak") {
            // Cooked bundle: mmap + zero-parse load (the Stage 2 fast path).
            if (device) {
                scene = load_cooked_pak_scene(disk_path, device, mat_layout, mat_pool);
            } else {
                spdlog::error("[AssetMeshCache] Device is null for {}", path);
            }
        } else {
            spdlog::error("[AssetMeshCache] Unsupported mesh extension '{}' for '{}'", ext, path);
        }

        if (!scene) {
            // Report the ACTUAL cause: was the file found on disk, or did it parse
            // to nothing? "MISSING" => a path problem; "present" => a parse/upload
            // problem. This is what turns a silent "stays a cube" into a fixable log.
            std::error_code ec2;
            const bool on_disk = std::filesystem::exists(utf8_path(disk_path), ec2);
            spdlog::error("[AssetMeshCache] Failed to load '{}' (resolved '{}', file {}) — "
                          "the object keeps its primitive shape",
                          path, disk_path, on_disk ? "present but load failed" : "NOT FOUND on disk");
            entries_[path] = nullptr;  // Cache the failure
            return nullptr;
        }
        
        // Validate loaded scene before caching
        if (scene->draw_items.empty() || scene->meshes.empty()) {
            spdlog::warn("[AssetMeshCache] Loaded {} but has no draw items or meshes", path);
            entries_[path] = nullptr;
            return nullptr;
        }
        
        spdlog::info("[AssetMeshCache] Loaded {}: {} draw items, {} meshes",
                     path, scene->draw_items.size(), scene->meshes.size());

        watch_file(path, disk_path);
        const auto* raw = scene.get();
        entries_[path] = std::move(scene);
        return raw;
    }

    /// Drop cache entries whose source file changed on disk; the next
    /// get_or_load rebuilds them through the ordinary load path. Reloading by
    /// invalidation rather than in place means there is exactly ONE loader to
    /// keep correct, and a hot-reloaded mesh is byte-identical to one loaded at
    /// startup. Returns how many entries were dropped. Safe to call every frame.
    ///
    /// `idle_gpu` is called at most once, before the first entry is dropped:
    /// destroying a Scene frees GPU buffers that in-flight frames may still
    /// reference. Taken as a callback rather than a VulkanDevice* so this
    /// header keeps needing only a forward declaration of the device.
    size_t poll_reload(const std::function<void()>& idle_gpu) {
        using namespace std::chrono;
        watcher_.poll(duration<double>(steady_clock::now().time_since_epoch()).count());
        if (dirty_.empty()) return 0;

        std::vector<std::string> dirty;
        dirty.swap(dirty_);
        std::sort(dirty.begin(), dirty.end());
        dirty.erase(std::unique(dirty.begin(), dirty.end()), dirty.end());

        size_t dropped = 0;
        bool idled = false;
        for (const auto& key : dirty) {
            auto it = entries_.find(key);
            if (it == entries_.end()) continue;
            if (!idled) {
                if (!idle_gpu) return 0;    // cannot free GPU resources safely
                idle_gpu();
                idled = true;
            }
            entries_.erase(it);
            ++dropped;
            spdlog::info("[AssetMeshCache] '{}' changed on disk — reloading", key);
        }
        return dropped;
    }

    /// Files seen changing but not yet settled, for an honest "importing..."
    /// indicator rather than a UI that looks like it missed the edit.
    size_t reloads_pending() const { return watcher_.pending_count(); }

    /// Opt in to background parsing. Without this the cache is fully
    /// synchronous — which is what headless tools want, and keeps the async
    /// path from being a hidden dependency of merely constructing the cache.
    void set_task_runner(gws::tasks::TaskRunner* runner) { tasks_ = runner; }

    /// Meshes currently being parsed on a worker.
    size_t loads_in_flight() const { return loading_.size(); }

    /// Re-write descriptor sets of every cached scene's materials. Call after a
    /// texture one of them references was hot-reloaded in place (its
    /// VkImageView changed). The caller must ensure the GPU is idle.
    void rewrite_all_materials() {
        for (auto& [path, scene] : entries_) {
            (void)path;
            if (!scene) continue;
            for (auto& m : scene->materials)
                if (m) m->rewrite_textures();
        }
    }

    void clear() {
        entries_.clear();
        watcher_.clear();
        watched_.clear();
        dirty_.clear();
        loading_.clear();
    }

private:
    // Background parsing. Optional: without a runner the cache stays fully
    // synchronous, which is what the headless tools want.
    gws::tasks::TaskRunner*         tasks_ = nullptr;
    std::unordered_set<std::string> loading_;   // in flight, do not resubmit

    // Hot reload: one shared watcher, same settling behaviour as every other
    // reloadable asset type.
    gws::assets::AssetWatcher watcher_;
    std::unordered_set<std::string> watched_;   // paths already registered
    std::vector<std::string>        dirty_;     // cache keys to drop next poll

    // Watch the file a model came from. Re-export the model from Blender and
    // the viewport follows. Keyed on the ORIGINAL path so cache identity stays
    // stable, but the RESOLVED path is what gets watched, since that is the real
    // file.
    void watch_file(const std::string& key, const std::string& disk_path) {
        if (!watched_.insert(key).second) return;
        watcher_.watch(disk_path, [this, key](const std::string&) { dirty_.push_back(key); });
    }

    // CPU-side result of a parse, handed from a worker to the editor thread.
    struct ParsedModel {
        schizo::assets::ImportedScene scene;
        std::string why;       // when it failed
        bool ok = false;
    };

    static std::unique_ptr<gws::renderer::gpu::Scene> load_model_scene(
        const std::string& path,
        gws::renderer::gpu::VulkanDevice* device,
        VkDescriptorSetLayout mat_layout,
        VkDescriptorPool mat_pool,
        gws::renderer::gpu::TextureManager* textures)
    {
        schizo::assets::ImportedScene imp;
        std::string why;
        if (!schizo::assets::import_model(path, imp, &why)) {
            spdlog::error("[AssetMeshCache] '{}': {}", path, why);
            return nullptr;
        }
        return build_imported_scene(imp, path, device, mat_layout, mat_pool, textures);
    }

    // Everything after the parse. Device-touching, so it runs on the editor
    // thread in both the sync and async paths — one implementation, so an
    // async-loaded mesh is byte-identical to a synchronously loaded one.
    //
    // The importers (OBJ, FBX, USD) are the ones the cooker uses, so a model
    // looks the same in the viewport as it will after cooking, and there is one
    // parser for each format to keep correct instead of two that disagree.
    static std::unique_ptr<gws::renderer::gpu::Scene> build_imported_scene(
        const schizo::assets::ImportedScene& imp,
        const std::string& source_path,
        gws::renderer::gpu::VulkanDevice* device,
        VkDescriptorSetLayout mat_layout,
        VkDescriptorPool mat_pool,
        gws::renderer::gpu::TextureManager* textures)
    {
        using namespace gws::renderer::gpu;
        if (imp.meshes.empty()) return nullptr;

        // The OBJ importer emits one ImportedMeshData per material bucket, each
        // carrying a COPY of the shared vertex pool (the offline cook drops the
        // unused vertices per mesh; nothing does that here). Uploading N copies
        // of the same pool would multiply a large model's VRAM by its material
        // count, so identical pools are detected and shared, and only genuinely
        // different ones are appended. Detected rather than assumed: if the
        // importer ever stops sharing, this still produces correct geometry.
        const auto& first = imp.meshes[0];
        const uint32_t stride = first.vertex_stride;
        if (stride != sizeof(schizo::assets::ImportedVertex) || first.vertices.empty()) {
            spdlog::error("[AssetMeshCache] '{}': unexpected vertex stride {} — expected {}",
                          source_path, stride, sizeof(schizo::assets::ImportedVertex));
            return nullptr;
        }
        bool pools_identical = true;
        for (size_t i = 1; i < imp.meshes.size() && pools_identical; ++i)
            pools_identical = imp.meshes[i].vertices.size() == first.vertices.size() &&
                              0 == std::memcmp(imp.meshes[i].vertices.data(),
                                               first.vertices.data(), first.vertices.size());

        std::vector<SceneVertex> verts;
        std::vector<uint32_t>    idx;
        // Submesh i corresponds to imp.meshes[i]; the DrawItem for a node picks
        // its submesh by the node's mesh index, so materials stay attached to
        // the geometry the file assigned them to.
        std::vector<Submesh>     submeshes;

        auto append_pool = [&](const schizo::assets::ImportedMeshData& m) -> uint32_t {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            const auto* src = reinterpret_cast<const schizo::assets::ImportedVertex*>(m.vertices.data());
            const size_t count = m.vertices.size() / sizeof(schizo::assets::ImportedVertex);
            verts.reserve(verts.size() + count);
            for (size_t i = 0; i < count; ++i) {
                SceneVertex v{};
                v.position = glm::vec3(src[i].px, src[i].py, src[i].pz);
                v.normal   = glm::vec3(src[i].nx, src[i].ny, src[i].nz);
                v.uv       = glm::vec2(src[i].u, src[i].v);
                v.tangent  = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);  // filled in below
                verts.push_back(v);
            }
            return base;
        };

        if (pools_identical) append_pool(first);
        for (size_t mi = 0; mi < imp.meshes.size(); ++mi) {
            const auto& m = imp.meshes[mi];
            const uint32_t base = pools_identical ? 0u : append_pool(m);
            Submesh sm{};
            sm.material_index = static_cast<uint32_t>(mi);   // rewritten from nodes below
            const uint32_t first_index = static_cast<uint32_t>(idx.size());
            idx.reserve(idx.size() + m.indices.size());
            for (uint32_t i : m.indices) idx.push_back(i + base);
            sm.lods.push_back({first_index, static_cast<uint32_t>(m.indices.size()), 0.0f});
            submeshes.push_back(std::move(sm));
        }
        if (verts.empty() || idx.empty()) return nullptr;

        // Tangents. The importers give none, and a constant (1,0,0,1) in every
        // vertex is fine while nothing samples a normal map and silently wrong
        // the moment something does, because the TBN basis then bears no
        // relation to the UV layout.
        generate_tangents(verts, idx);

        auto mesh = Mesh::create(device, verts, idx, submeshes);
        if (!mesh) return nullptr;

        // OBJ has no standardised winding. Drawing both faces of every triangle
        // is the right default only when the winding is genuinely unknowable; it
        // usually is not. Vote: compare each triangle's geometric normal against the
        // normals the file supplied. If they agree overwhelmingly, the winding
        // is trustworthy and back-face culling is safe.
        //
        // Conservative on purpose — anything short of near-total agreement keeps
        // cull-none, because a wrongly-culled model renders with holes in it and
        // that is far worse than drawing some extra triangles.
        size_t agree = 0, disagree = 0;
        for (size_t i = 0; i + 2 < idx.size(); i += 3) {
            const auto& v0 = verts[idx[i]];
            const auto& v1 = verts[idx[i + 1]];
            const auto& v2 = verts[idx[i + 2]];
            const glm::vec3 geom = glm::cross(v1.position - v0.position,
                                              v2.position - v0.position);
            const glm::vec3 supplied = v0.normal + v1.normal + v2.normal;
            if (glm::dot(supplied, supplied) < 1e-12f) continue;   // no usable normal
            const float d = glm::dot(geom, supplied);
            if (d > 0.0f) ++agree; else if (d < 0.0f) ++disagree;
        }
        const size_t voted = agree + disagree;
        const bool trustworthy = voted > 0 &&
                                 agree >= static_cast<size_t>(voted * 0.99);
        mesh->set_double_sided(!trustworthy);
        spdlog::info("[AssetMeshCache] '{}': winding {} ({} agree / {} disagree) — {}",
                     source_path, trustworthy ? "consistent" : "MIXED or unknown",
                     agree, disagree,
                     trustworthy ? "back-face culling ON" : "drawn double-sided");

        auto out = std::make_unique<Scene>();
        out->meshes.push_back(std::move(mesh));

        // One gpu::Material per CookedMaterial, including its base colour picture.
        // One on disk goes through the TextureManager, so it is mipped,
        // sRGB-correct, deduplicated and hot-reloadable like every other texture
        // in the editor. One inside the model file belongs to this scene alone.
        const Texture* dw = textures ? textures->white()  : nullptr;
        const Texture* dn = textures ? textures->normal() : nullptr;
        const Texture* db = textures ? textures->black()  : nullptr;
        std::vector<std::shared_ptr<Texture>> kept_textures;
        std::vector<std::shared_ptr<Texture>> inside(imp.images.size());
        for (size_t mi = 0; mi < imp.materials.size(); ++mi) {
            const auto& cm = imp.materials[mi];
            MaterialUniforms params{};
            params.base_color_factor = glm::vec4(cm.base_color[0], cm.base_color[1],
                                                 cm.base_color[2], cm.base_color[3]);
            params.metallic_factor   = cm.metallic;
            params.roughness_factor  = std::clamp(cm.roughness, 0.04f, 1.0f);

            std::shared_ptr<Texture> albedo;
            const int         image   = mi < imp.albedo.size() ? imp.albedo[mi].image : -1;
            const std::string picture = schizo::assets::albedo_path(imp, mi);
            if (image >= 0 && image < static_cast<int>(imp.images.size())) {
                auto& tex = inside[static_cast<size_t>(image)];
                const auto& im = imp.images[static_cast<size_t>(image)];
                if (!tex)
                    tex = Texture::create_from_memory(device, im.bytes.data(), im.bytes.size(),
                                                      /*srgb=*/true, /*gen_mips=*/true,
                                                      textures ? textures->sampler({}) : VK_NULL_HANDLE);
                if (!tex)
                    spdlog::warn("[AssetMeshCache] '{}': the picture '{}' inside it cannot be read",
                                 source_path, im.name);
                albedo = tex;
            } else if (textures && !picture.empty()) {
                TextureImportSettings st;
                st.srgb = true; st.gen_mips = true;
                albedo = textures->load(picture, st);
                if (albedo && albedo.get() == textures->white()) {
                    // The manager substitutes shared white on failure, which as
                    // an albedo map is indistinguishable from success. Say so:
                    // a model pointing at a texture that did not ship with it
                    // is the single most common import complaint.
                    spdlog::warn("[AssetMeshCache] '{}': material '{}' references "
                                 "texture '{}' which failed to load",
                                 source_path, cm.name, picture);
                    albedo.reset();
                }
            }
            auto mat = Material::create(device, mat_layout, mat_pool, params,
                                        albedo.get(), nullptr, nullptr, nullptr, nullptr,
                                        dw, dn, db);
            if (!mat) {
                spdlog::error("[AssetMeshCache] '{}': could not create material '{}'",
                              source_path, cm.name);
                return nullptr;
            }
            if (albedo) kept_textures.push_back(std::move(albedo));
            out->materials.push_back(std::move(mat));
        }
        if (out->materials.empty()) return nullptr;
        out->textures = std::move(kept_textures);

        // One DrawItem per node: node.mesh selects the submesh, node.material
        // selects the material the file assigned to it.
        for (const auto& node : imp.nodes) {
            if (node.mesh < 0 || node.mesh >= static_cast<int>(submeshes.size())) continue;
            const int mi = (node.material >= 0 &&
                            node.material < static_cast<int>(out->materials.size()))
                         ? node.material : 0;
            DrawItem di;
            di.mesh          = out->meshes[0].get();
            di.material      = out->materials[mi].get();
            di.model         = glm::mat4(1.0f);
            di.submesh_index = static_cast<uint32_t>(node.mesh);
            out->draw_items.push_back(di);
        }
        if (out->draw_items.empty()) return nullptr;
        spdlog::info("[AssetMeshCache] '{}': {} submesh(es), {} material(s), {} textured",
                     source_path, submeshes.size(), out->materials.size(),
                     out->textures.size());
        return out;
    }

public:
    /// Per-vertex tangents from the UV layout (Lengyel's method): accumulate each
    /// triangle's tangent onto its three vertices, then Gram-Schmidt against the
    /// normal. Degenerate UVs (a face whose texture coordinates are collinear)
    /// contribute nothing rather than a NaN — one such face would otherwise
    /// poison an entire smoothing group with black shading.
    /// The bitangent points UP in the picture, where v gets smaller: glTF's rule,
    /// so a normal map lights an imported model like the same model as glTF.
    static void generate_tangents(std::vector<gws::renderer::gpu::SceneVertex>& verts,
                                  const std::vector<uint32_t>& idx) {
        std::vector<glm::vec3> tan(verts.size(), glm::vec3(0.0f));
        std::vector<glm::vec3> bitan(verts.size(), glm::vec3(0.0f));
        for (size_t i = 0; i + 2 < idx.size(); i += 3) {
            const uint32_t i0 = idx[i], i1 = idx[i + 1], i2 = idx[i + 2];
            if (i0 >= verts.size() || i1 >= verts.size() || i2 >= verts.size()) continue;
            const glm::vec3 e1 = verts[i1].position - verts[i0].position;
            const glm::vec3 e2 = verts[i2].position - verts[i0].position;
            const glm::vec2 d1 = verts[i1].uv - verts[i0].uv;
            const glm::vec2 d2 = verts[i2].uv - verts[i0].uv;
            const float det = d1.x * d2.y - d2.x * d1.y;
            if (std::abs(det) < 1e-12f) continue;      // degenerate UVs
            const float r = 1.0f / det;
            const glm::vec3 t = (e1 * d2.y - e2 * d1.y) * r;
            const glm::vec3 b = (e1 * d2.x - e2 * d1.x) * r;
            tan[i0] += t; tan[i1] += t; tan[i2] += t;
            bitan[i0] += b; bitan[i1] += b; bitan[i2] += b;
        }
        for (size_t v = 0; v < verts.size(); ++v) {
            const glm::vec3 n = verts[v].normal;
            glm::vec3 t = tan[v] - n * glm::dot(n, tan[v]);      // Gram-Schmidt
            if (glm::dot(t, t) < 1e-12f) {
                // No usable UV gradient here (unwrapped seam, untextured face).
                // Any tangent perpendicular to the normal is as good as another;
                // pick one deterministically so the mesh is reproducible.
                const glm::vec3 axis = std::abs(n.x) < 0.9f ? glm::vec3(1, 0, 0)
                                                            : glm::vec3(0, 1, 0);
                t = glm::normalize(glm::cross(axis, n));
            } else {
                t = glm::normalize(t);
            }
            // Handedness: which way the bitangent runs, so mirrored UV islands
            // light correctly instead of inverting.
            const float w = (glm::dot(glm::cross(n, t), bitan[v]) < 0.0f) ? -1.0f : 1.0f;
            verts[v].tangent = glm::vec4(t, w);
        }
    }

private:
    std::unordered_map<std::string, std::unique_ptr<gws::renderer::gpu::Scene>> entries_;
};

/// Cells per side of one terrain CHUNK. Terrains are meshed as a grid of
/// chunk meshes so a sculpt edit only rebuilds the chunks it touched — the
/// key to scaling terrains up (a 1024² terrain is 256 chunks; a brush stroke
/// touches a handful). Also gives per-chunk frustum culling for free.
inline constexpr int kTerrainChunkCells = 64;

/// Build ONE chunk of a terrain heightmap as a GPU mesh. The chunk covers
/// cells [cx0, cx0+cells) x [cz0, cz0+cells); vertices are world-local to the
/// terrain entity (same space as the old full-terrain mesh). Cells flagged as
/// HOLES are skipped (carved out of the surface — caves go through here).
/// Returns nullptr when every cell in the chunk is a hole.
/// The FARTHEST a chunk's next coarser tier may switch in, in multiples of its own
/// world size: 3.0 (0.9.5; was 2.0) means a 128 m chunk drops to half density at
/// 384 m at the latest, quarter at 768 m. Since 0.9.38 this is only the cap: each
/// tier switches in where its measured error on screen falls under half a pixel
/// (primitive_lod's bound: 1440 px tall, 45 degree FOV), counted from the chunk's
/// nearest point -- so a flat or gentle chunk goes coarse much sooner, and a rough
/// one keeps exactly the distances it had. The rule used to be distance alone:
/// from 170 m up with Detail distance x2.5, 1.19 M of the shadow pass's 1.25 M
/// triangles were terrain at full density, flat ground included. The player's
/// detail distance still scales both (Mesh::set_lod_distance_scale); the skirts
/// hide the seams.
inline constexpr float kTerrainLodDistanceFactor = 3.0f;

/// Most LOD tiers a chunk may have, counting full density as tier 0. Four tiers
/// takes a 64-cell chunk down to 8 cells a side, which is already 64x fewer
/// triangles; past that the saving is rounding error and the popping is not.
inline constexpr int kTerrainMaxLods = 4;

/// Build ONE chunk of a terrain heightmap as a GPU mesh, with LOD tiers.
///
/// WHY TIERS COST ALMOST NOTHING HERE. A `MeshLod` is an index RANGE into the
/// mesh's shared buffers, and a terrain chunk is a regular grid — so a
/// half-density tier is just an index list that visits every second vertex of
/// the SAME vertex buffer. No decimation, no meshoptimizer, no extra vertices:
/// coarser tiers add index data only. That is why terrain LOD is cheap here and
/// would not be for an arbitrary mesh.
///
/// Terrain previously had exactly one tier, so a chunk four kilometres away drew
/// all 8192 of its triangles. `Mesh::select_lod` and the shadow pass's
/// `base_lod + 1` were both already implemented and simply had nothing to pick
/// from.
///
/// CRACKS, AND WHY SKIRTS. Neighbouring chunks at different tiers disagree along
/// their shared edge, leaving pinholes you can see the sky through. The two
/// standard fixes are stitching the coarse edge (index gymnastics at every
/// boundary, times four neighbours, times every tier combination) and skirts —
/// a vertical apron hanging under the chunk rim, which covers any gap without
/// knowing anything about the neighbour. Skirts win here on simplicity alone:
/// the apron is hidden by the terrain itself from every angle that matters.
///
/// The apron drops by the chunk's own height range, so it cannot be shorter than
/// the worst disagreement possible within the chunk.
///
/// Cells flagged as HOLES are skipped; at a coarse tier a merged quad is skipped
/// if ANY cell it covers is a hole, so caves never seal over with distance.
/// Returns nullptr when every cell in the chunk is a hole.
/// One chunk's geometry, built on the CPU (any thread: it only reads the
/// terrain) -- uploaded by upload_terrain_chunk on the render thread.
struct TerrainChunkGeometry {
    std::vector<gws::renderer::gpu::SceneVertex> verts;
    std::vector<uint32_t>                        idx;
    std::vector<gws::renderer::gpu::MeshLod>     lods;   // empty: every cell a hole
};

inline TerrainChunkGeometry build_terrain_chunk_geometry(
    const schizo::scene::TerrainComponent* tc, int cx0, int cz0, int cells)
{
    using namespace gws::renderer::gpu;
    TerrainChunkGeometry out;
    const int   res   = tc->GetResolution();
    const float half  = tc->GetSize() * 0.5f;
    const float cell  = tc->CellSize();
    const float scale = tc->GetHeightScale();
    const int   cx1   = std::min(cx0 + cells, res);   // exclusive cell bounds
    const int   cz1   = std::min(cz0 + cells, res);
    const int   ncx   = cx1 - cx0;                    // cells in this chunk (x)
    const int   ncz   = cz1 - cz0;
    const int   nx    = ncx + 1;                      // verts per side (x)
    const int   nz    = ncz + 1;
    if (ncx <= 0 || ncz <= 0) return out;

    // ---- Grid vertices (shared by every tier) ------------------------------
    std::vector<SceneVertex>& verts = out.verts;
    // Room for the skirts too, and for every tier's indices (each a quarter of
    // the one before, plus its skirt): no regrowing copies of either.
    verts.reserve(static_cast<size_t>(nx) * nz + 2u * static_cast<size_t>(nx + nz));
    verts.resize(static_cast<size_t>(nx) * nz);
    out.idx.reserve(static_cast<size_t>(ncx) * ncz * 6u * 4u / 3u + 48u * static_cast<size_t>(ncx + ncz));
    float h_min = 1e30f, h_max = -1e30f;
    for (int z = 0; z < nz; ++z) {
        for (int x = 0; x < nx; ++x) {
            const int gx = cx0 + x, gz = cz0 + z;     // global grid coords
            const float hl = tc->HeightAt(gx - 1, gz) * scale;
            const float hr = tc->HeightAt(gx + 1, gz) * scale;
            const float hd = tc->HeightAt(gx, gz - 1) * scale;
            const float hu = tc->HeightAt(gx, gz + 1) * scale;
            const float h  = tc->HeightAt(gx, gz) * scale;
            h_min = std::min(h_min, h);
            h_max = std::max(h_max, h);
            SceneVertex v{};
            v.position = glm::vec3(-half + gx * cell, h, -half + gz * cell);
            v.normal   = glm::normalize(glm::vec3(hl - hr, 2.0f * cell, hd - hu));
            v.uv       = glm::vec2(static_cast<float>(gx) / res,
                                   static_cast<float>(gz) / res);
            v.tangent  = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
            verts[static_cast<size_t>(z) * nx + x] = v;
        }
    }

    auto grid_at = [nx](int x, int z) -> uint32_t {
        return static_cast<uint32_t>(z) * nx + x;
    };
    auto cell_is_hole = [&](int lx, int lz) {
        return tc->HasHole(cx0 + lx, cz0 + lz);
    };

    // ---- Skirt vertices: one dropped copy per PERIMETER grid vertex --------
    // Indexed by the same (x,z), so a coarse tier that visits every s-th rim
    // vertex automatically visits every s-th skirt vertex.
    const float skirt_drop = (h_max - h_min) + cell;
    std::unordered_map<uint32_t, uint32_t> skirt_of;   // grid index -> skirt index
    auto skirt_for = [&](int x, int z) -> uint32_t {
        const uint32_t g = grid_at(x, z);
        auto it = skirt_of.find(g);
        if (it != skirt_of.end()) return it->second;
        SceneVertex v = verts[g];
        v.position.y -= skirt_drop;
        verts.push_back(v);
        const uint32_t s_idx = static_cast<uint32_t>(verts.size() - 1);
        skirt_of.emplace(g, s_idx);
        return s_idx;
    };

    // ---- Tiers -------------------------------------------------------------
    std::vector<uint32_t>& idx = out.idx;
    std::vector<MeshLod>   lods;
    const float chunk_world = static_cast<float>(std::max(ncx, ncz)) * cell;
    // Half the chunk box's diagonal, its height range included (thresholds are
    // measured from the box's centre).
    const float chunk_radius = 0.5f * std::sqrt(static_cast<float>(ncx * ncx + ncz * ncz) * cell * cell +
                                                (h_max - h_min) * (h_max - h_min));
    bool has_hole = false;
    for (int z = 0; z < ncz && !has_hole; ++z)
        for (int x = 0; x < ncx && !has_hole; ++x)
            if (cell_is_hole(x, z)) has_hole = true;

    for (int lod = 0; lod < kTerrainMaxLods; ++lod) {
        const int step = 1 << lod;
        // Only emit a tier that divides the chunk evenly. Edge chunks can be an
        // awkward size (a 650-cell terrain ends in a 10-cell chunk), and a
        // partial quad at the rim would leave a real gap rather than a seam a
        // skirt can hide.
        if (step > 1 && (ncx % step != 0 || ncz % step != 0)) break;
        if (ncx / step < 1 || ncz / step < 1) break;

        const uint32_t first_index = static_cast<uint32_t>(idx.size());
        // The tier's error: the farthest any full-density vertex lies from this
        // tier's surface (on the triangle it is drawn with, the same diagonal).
        // Tier vertices are full-density vertices, so checking those is exact up
        // to where the two meshes' edges cross.
        float tier_err = 0.0f;

        for (int z = 0; z < ncz; z += step) {
            for (int x = 0; x < ncx; x += step) {
                // A merged quad is skipped if ANY cell under it is carved.
                bool holed = false;
                for (int dz = 0; dz < step && !holed; ++dz)
                    for (int dx = 0; dx < step && !holed; ++dx)
                        if (cell_is_hole(x + dx, z + dz)) holed = true;
                if (holed) continue;

                const uint32_t i0 = grid_at(x,        z);
                const uint32_t i1 = grid_at(x + step, z);
                const uint32_t i2 = grid_at(x,        z + step);
                const uint32_t i3 = grid_at(x + step, z + step);
                // CCW from +Y (same winding convention as gen_plane). Split
                // along the diagonal whose ends differ least in height (0.9.26):
                // one fixed diagonal made a steep bank running the other way
                // a row of alternating facets -- a sawtooth wall, and a
                // stepped line where a flat water surface cut through it.
                const float d03 = std::abs(verts[i0].position.y - verts[i3].position.y);
                const float d12 = std::abs(verts[i1].position.y - verts[i2].position.y);
                if (d12 < d03) idx.insert(idx.end(), {i0, i2, i1, i1, i2, i3});
                else           idx.insert(idx.end(), {i0, i3, i1, i0, i2, i3});
                if (step > 1) {
                    const float h0 = verts[i0].position.y, h1 = verts[i1].position.y;
                    const float h2 = verts[i2].position.y, h3 = verts[i3].position.y;
                    const float inv = 1.0f / static_cast<float>(step);
                    for (int dz = 0; dz <= step; ++dz)
                        for (int dx = 0; dx <= step; ++dx) {
                            const float u = dx * inv, v = dz * inv;   // u along x (i0->i1), v along z (i0->i2)
                            float h;
                            if (d12 < d03)   // triangles i0 i2 i1 (u + v <= 1) and i1 i2 i3
                                h = (u + v <= 1.0f) ? h0 + u * (h1 - h0) + v * (h2 - h0)
                                                    : h3 + (1.0f - u) * (h2 - h3) + (1.0f - v) * (h1 - h3);
                            else             // triangles i0 i3 i1 (u >= v) and i0 i2 i3
                                h = (u >= v) ? h0 + u * (h1 - h0) + v * (h3 - h1)
                                             : h0 + v * (h2 - h0) + u * (h3 - h2);
                            tier_err = std::max(tier_err, std::abs(h - verts[grid_at(x + dx, z + dz)].position.y));
                        }
                }
            }
        }

        // Skirt ring for this tier. Each rim segment becomes a quad joining two
        // rim vertices to their dropped copies. Winding matches the surface so
        // the same back-face culling decision applies.
        auto skirt_edge = [&](int ax, int az, int bx, int bz) {
            const uint32_t a  = grid_at(ax, az);
            const uint32_t b  = grid_at(bx, bz);
            const uint32_t as = skirt_for(ax, az);
            const uint32_t bs = skirt_for(bx, bz);
            idx.insert(idx.end(), {a, as, b, b, as, bs});
        };
        for (int x = 0; x < ncx; x += step) {          // z = 0 edge
            if (!cell_is_hole(x, 0)) skirt_edge(x + step, 0, x, 0);
        }
        for (int x = 0; x < ncx; x += step) {          // z = ncz edge
            if (!cell_is_hole(x, ncz - 1)) skirt_edge(x, ncz, x + step, ncz);
        }
        for (int z = 0; z < ncz; z += step) {          // x = 0 edge
            if (!cell_is_hole(0, z)) skirt_edge(0, z, 0, z + step);
        }
        for (int z = 0; z < ncz; z += step) {          // x = ncx edge
            if (!cell_is_hole(ncx - 1, z)) skirt_edge(ncx, z + step, ncx, z);
        }

        const uint32_t count = static_cast<uint32_t>(idx.size()) - first_index;
        if (count == 0) {
            if (lod == 0) { out.idx.clear(); return out; }   // fully carved chunk
            break;
        }
        MeshLod tier{};
        tier.index_offset = first_index;
        tier.index_count  = count;
        if (lod == 0) {
            tier.distance_threshold = 0.0f;
        } else {
            // A coarse tier drops a whole quad when any cell under it is a hole:
            // the hole's rim moves sideways by up to (step - 1) cells.
            if (has_hole) tier_err = std::max(tier_err, static_cast<float>(step - 1) * cell);
            // Where that error is under half a pixel, from the chunk's NEAREST
            // point: every caller measures to the chunk's centre, so add the
            // radius. Never later than the distance rule (a rough chunk keeps
            // it), never before the tier above.
            const float by_error = primitive_lod::switch_distance(tier_err) + chunk_radius;
            const float by_size  = chunk_world * kTerrainLodDistanceFactor * static_cast<float>(step);
            tier.distance_threshold = std::max(std::min(by_error, by_size), lods.back().distance_threshold);
        }
        lods.push_back(tier);
    }
    out.lods = std::move(lods);
    return out;
}

/// A chunk's geometry as a GPU mesh (nullptr: every cell a hole).
inline std::unique_ptr<gws::renderer::gpu::Mesh> upload_terrain_chunk(
    const TerrainChunkGeometry& g,
    gws::renderer::gpu::VulkanDevice* device,
    gws::renderer::gpu::MeshUploadBatch* batch,
    bool has_holes)
{
    using namespace gws::renderer::gpu;
    if (g.lods.empty()) return nullptr;
    Submesh sm{};
    sm.material_index = 0;
    sm.lods = g.lods;
    // Geometry is device-local now, so it arrives through a staging copy. The
    // batch matters here more than anywhere else in the engine: a full terrain
    // rebuild creates up to 256 of these, and one queue wait each would be far
    // worse than the bandwidth problem device-local memory was fixing.
    // No meshlet baking: a chunk under a sculpt brush is rebuilt every frame the
    // mouse is held, and baking was the single largest cost in that loop. Terrain
    // already culls per chunk, and a flat 64-cell chunk gains little from
    // per-cluster culling inside it.
    auto mesh = Mesh::create(device, g.verts, g.idx, {sm}, /*extra_vbo_usage=*/0, batch,
                             /*bake_meshlets=*/false);
    // Reuse the double-sided flag to pick the terrain pipeline variant. A
    // heightfield has no overhangs, so a terrain with no holes can only show its
    // back faces to a camera under the surface — rasterising them is pure waste.
    // Holes are the one case where being under the terrain is the point (that is
    // what a cave is), so those keep cull-none.
    if (mesh) mesh->set_double_sided(has_holes);
    // The thresholds are in the terrain's own units (screen error, 0.9.38): a
    // scaled terrain entity has its camera distance divided by the scale.
    if (mesh) mesh->set_lod_error_bounded(true);
    return mesh;
}

inline std::unique_ptr<gws::renderer::gpu::Mesh> build_terrain_chunk_mesh(
    const schizo::scene::TerrainComponent* tc,
    gws::renderer::gpu::VulkanDevice* device,
    int cx0, int cz0, int cells,
    gws::renderer::gpu::MeshUploadBatch* batch = nullptr,
    bool has_holes = true)
{
    return upload_terrain_chunk(build_terrain_chunk_geometry(tc, cx0, cz0, cells), device, batch, has_holes);
}

/// Per-terrain-entity CHUNKED GPU mesh cache. On version change, rebuilds
/// only the chunks intersecting the component's accumulated dirty rect
/// (sculpt brushes report their bounds; Resize/Flatten dirty everything).
class TerrainMeshCache {
public:
    /// Chunk meshes for this terrain (nullptr entries = fully-holed chunks).
    const std::vector<std::unique_ptr<gws::renderer::gpu::Mesh>>& get_or_build(
        uint32_t entity_id,
        schizo::scene::TerrainComponent* tc,
        gws::renderer::gpu::VulkanDevice* device)
    {
        ++frame_;
        collect_retired();

        Entry& e = entries_[entity_id];
        const int res = tc->GetResolution();
        const int chunks = (res + kTerrainChunkCells - 1) / kTerrainChunkCells;

        const bool layout_changed = (e.chunks != chunks);
        if (layout_changed) {
            // Retire, do NOT clear. A resolution change replaces the entire grid
            // — up to hundreds of meshes — and destroying them here freed
            // buffers that in-flight frames were still drawing from. That is the
            // most likely cause of the crash reported when raising resolution to
            // 800 on a terrain that was fine at 650: more chunks in flight, more
            // chance the free lands under a frame that is still reading them.
            for (auto& m : e.meshes) retire(m);
            e.meshes.clear();
            e.meshes.resize(static_cast<size_t>(chunks) * chunks);
            e.chunks = chunks;
        }
        if (e.version != tc->Version() || layout_changed) {
            GWS_PROFILE_ZONE("terrain.build_chunks");
            int x0, z0, x1, z1;
            const bool have_rect = tc->ConsumeDirtyRect(x0, z0, x1, z1);
            const bool full = layout_changed || !have_rect;
            const int c_x0 = full ? 0 : std::max(0, (x0 - 1) / kTerrainChunkCells);
            const int c_z0 = full ? 0 : std::max(0, (z0 - 1) / kTerrainChunkCells);
            const int c_x1 = full ? chunks - 1
                                  : std::min(chunks - 1, (x1 + 1) / kTerrainChunkCells);
            const int c_z1 = full ? chunks - 1
                                  : std::min(chunks - 1, (z1 + 1) / kTerrainChunkCells);
            // One batch for the whole rebuild: every touched chunk's vertex and
            // index data is staged into a single buffer and copied in one
            // submit. The batch flushes when it leaves this scope, so the
            // meshes are fully uploaded before get_or_build returns them.
            {
                const auto t_begin = std::chrono::steady_clock::now();
                int rebuilt = 0;
                // Computed once per rebuild, not per chunk: AnyHoles walks the
                // whole cell mask.
                const bool has_holes = tc->AnyHoles();
                // The geometry of every touched chunk, on the job workers when
                // there are several (a whole terrain's first build: 129 ms on
                // one thread for 256 chunks); the uploads on this thread.
                const int span_x = c_x1 - c_x0 + 1;
                const size_t n_build = static_cast<size_t>(span_x) * static_cast<size_t>(c_z1 - c_z0 + 1);
                std::vector<TerrainChunkGeometry> geo(n_build);
                auto make = [&](size_t k) {
                    const int cx = c_x0 + static_cast<int>(k % static_cast<size_t>(span_x));
                    const int cz = c_z0 + static_cast<int>(k / static_cast<size_t>(span_x));
                    geo[k] = build_terrain_chunk_geometry(tc, cx * kTerrainChunkCells, cz * kTerrainChunkCells,
                                                          kTerrainChunkCells);
                };
                {
                    GWS_PROFILE_ZONE("terrain.chunk_geometry");
                    auto& js = gws::jobs::JobSystem::instance();
                    if (js.initialized() && n_build >= 4) js.parallel_for(0, n_build, make, 1);
                    else for (size_t k = 0; k < n_build; ++k) make(k);
                }
                GWS_PROFILE_ZONE("terrain.chunk_upload");
                gws::renderer::gpu::MeshUploadBatch batch(device);
                {
                    size_t bytes = 0;
                    for (const auto& g : geo)
                        bytes += g.verts.size() * sizeof(gws::renderer::gpu::SceneVertex) + g.idx.size() * sizeof(uint32_t);
                    batch.reserve(bytes);
                }
                for (size_t k = 0; k < n_build; ++k) {
                    const int cx = c_x0 + static_cast<int>(k % static_cast<size_t>(span_x));
                    const int cz = c_z0 + static_cast<int>(k / static_cast<size_t>(span_x));
                    auto& slot = e.meshes[static_cast<size_t>(cz) * chunks + cx];
                    // Retire the outgoing chunk rather than letting the
                    // assignment destroy it: during a sculpt stroke this
                    // path runs every frame, on geometry the GPU is still
                    // reading from the frames already submitted.
                    retire(slot);
                    slot = upload_terrain_chunk(geo[k], device, &batch, has_holes);
                    ++rebuilt;
                }
                const double build_ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t_begin).count();
                // Report the LOD tiers of one rebuilt chunk. Terrain LOD is the
                // kind of feature that can look implemented while selecting
                // tier 0 forever; the tier list is the evidence that it is not.
                std::string tiers;
                for (const auto& m : e.meshes) {
                    if (!m || m->submeshes().empty()) continue;
                    for (const auto& l : m->submeshes()[0].lods) {
                        if (!tiers.empty()) tiers += ", ";
                        tiers += std::to_string(l.index_count / 3) + " tris @" +
                                 std::to_string(static_cast<int>(l.distance_threshold)) + "m";
                    }
                    break;
                }
                spdlog::debug("[Terrain {}] rebuilt {} of {} chunks in {:.2f} ms "
                              "(chunk rect {},{}..{},{}{}) | LODs: {}",
                              entity_id, rebuilt, chunks * chunks, build_ms,
                              c_x0, c_z0, c_x1, c_z1, full ? ", FULL" : "", tiers);
            }
            e.version = tc->Version();
        }
        return e.meshes;
    }

    void prune(const std::shared_ptr<schizo::scene::Scene>& scene) {
        if (!scene) { entries_.clear(); return; }
        std::unordered_map<uint32_t, Entry> kept;
        for (const auto& ent : scene->GetEntities())
            if (ent) {
                auto it = entries_.find(ent->GetId());
                if (it != entries_.end()) kept.emplace(it->first, std::move(it->second));
            }
        entries_ = std::move(kept);
    }
    /// Drop everything, including anything still retired. Only safe when the
    /// caller has already idled the device (editor shutdown does).
    void clear() { entries_.clear(); retiring_.clear(); }

private:
    struct Entry {
        std::vector<std::unique_ptr<gws::renderer::gpu::Mesh>> meshes;  // chunks*chunks
        int      chunks  = 0;
        uint64_t version = 0;
    };
    std::unordered_map<uint32_t, Entry> entries_;

    /// Chunk meshes waiting to be destroyed, with the frame they were replaced.
    ///
    /// A rebuilt chunk used to be destroyed the instant its replacement was
    /// assigned — freeing GPU buffers that in-flight command buffers were still
    /// reading. That is undefined behaviour, and it happened on EVERY frame of a
    /// sculpt stroke and on every resolution change (where the whole grid is
    /// replaced at once). It usually survived, which is the worst property a bug
    /// of this kind can have.
    ///
    /// Retiring instead of destroying costs a few frames of extra VRAM and makes
    /// the hazard impossible.
    struct Retired {
        std::unique_ptr<gws::renderer::gpu::Mesh> mesh;
        uint64_t frame = 0;
    };
    std::vector<Retired> retiring_;
    uint64_t             frame_ = 0;

    /// Frames a replaced mesh is kept before being freed. Comfortably above the
    /// two or three frames this renderer keeps in flight.
    static constexpr uint64_t kRetireFrames = 8;

    /// Move `slot`'s current mesh onto the retirement list instead of destroying
    /// it, then hand back the empty slot for the new mesh.
    void retire(std::unique_ptr<gws::renderer::gpu::Mesh>& slot) {
        if (slot) retiring_.push_back(Retired{std::move(slot), frame_});
    }

    void collect_retired() {
        if (retiring_.empty()) return;
        const uint64_t cutoff = (frame_ > kRetireFrames) ? frame_ - kRetireFrames : 0;
        retiring_.erase(std::remove_if(retiring_.begin(), retiring_.end(),
                                       [cutoff](const Retired& r) { return r.frame <= cutoff; }),
                        retiring_.end());
    }
};

/// Per-terrain-entity GPU cache: the splat texture, the per-layer materials and
/// the TerrainMaterial descriptor set built from them.
///
/// WHAT CHANGED. This used to build an ordinary 6-binding `Material` whose five
/// sampler slots the terrain shader reinterpreted as [splatmap, layer0..3
/// albedo]. A terrain layer was therefore one colour texture and a tiling
/// number, and terrain roughness was hardcoded at 0.95 for every square metre of
/// every terrain in the engine. Layers now reference `.mat` assets and get
/// albedo, normal and metal/rough maps plus their own tint and PBR factors,
/// through a terrain-specific 14-binding layout.
///
/// TWO MATERIALS PER TERRAIN, on purpose. `terrain` is what the G-Buffer binds.
/// `proxy` is an ordinary 6-binding material that the SHADOW pass binds (it
/// alpha-tests at set 0) and the RT pass reads (`Material::params()`), neither
/// of which can consume a 14-binding set. The proxy is opaque white so the
/// shadow alpha test always passes — terrain is never cut out — and carries a
/// representative roughness so ray-traced reflections of terrain are plausible
/// rather than nonsense. It is an approximation, and a stated one: a single
/// proxy cannot represent four spatially varying layers.
class TerrainGpuCache {
public:
    /// What the G-Buffer binds, plus the proxy the shadow and RT passes need.
    /// Either pointer may be null if the build failed, in which case the caller
    /// falls back to rendering the terrain untextured.
    struct Built {
        gws::renderer::gpu::TerrainMaterial* terrain = nullptr;
        gws::renderer::gpu::Material*        proxy   = nullptr;
    };

    Built get_or_build(
        uint32_t entity_id,
        const schizo::scene::TerrainComponent* tc,
        gws::renderer::gpu::VulkanDevice* device,
        VkDescriptorSetLayout terrain_layout,
        VkDescriptorPool terrain_pool,
        VkDescriptorSetLayout mat_layout,
        VkDescriptorPool mat_pool,
        gws::renderer::gpu::TextureManager* textures,
        MaterialAssetCache* material_assets)
    {
        using namespace gws::renderer::gpu;
        if (terrain_layout == VK_NULL_HANDLE || terrain_pool == VK_NULL_HANDLE)
            return {};

        // Earthy base for layers with no albedo (UNORM so the bytes are sampled
        // as linear directly): the same green the pre-splat terrain material
        // used, so a freshly-added terrain still looks like ground rather than
        // stark white.
        if (!base_tex_) {
            const uint8_t earth[4] = { 107, 122, 87, 255 };
            base_tex_ = Texture::create_from_pixels(device, earth, 1, 1, /*srgb=*/false);
        }

        Entry& e = entries_[entity_id];

        // Resolve every layer to a description FIRST, so what gets rebuilt is
        // decided against resolved content rather than against paths. A .mat
        // edited on disk changes no path at all — keying the rebuild on paths is
        // exactly how "I changed the material and nothing happened" happens.
        std::array<gws::assets::MaterialDesc, schizo::scene::kTerrainLayers> descs;
        for (int i = 0; i < schizo::scene::kTerrainLayers; ++i)
            descs[i] = resolve_terrain_layer_material(*tc, i, material_assets);

        // The descriptor set depends only on the TEXTURES; the factors live in
        // the UBO. Splitting the two is what makes dragging a layer's roughness
        // slider a 144-byte memcpy instead of a descriptor-set rebuild.
        uint64_t tex_key = 1469598103934665603ull;
        auto mix = [&tex_key](const std::string& str) {
            for (unsigned char c : str) tex_key = (tex_key ^ c) * 1099511628211ull;
            tex_key = (tex_key ^ 0xFFu) * 1099511628211ull;
        };
        for (const auto& d : descs) {
            mix(d.albedo_map); mix(d.normal_map); mix(d.metallic_roughness_map);
        }

        TerrainMaterialUniforms params{};
        params.tiling[0] = glm::vec4(tc->GetTiling(0), tc->GetTiling(1), tc->GetTiling(2), tc->GetTiling(3));
        params.tiling[1] = glm::vec4(tc->GetTiling(4), tc->GetTiling(5), tc->GetTiling(6), tc->GetTiling(7));
        // The world size travels with the toggle because tiling is authored as
        // "repeats across the terrain" while triplanar needs repeats per world
        // unit. Deriving one from the other in the shader keeps a single set of
        // authored numbers; a second set would drift.
        params.triplanar = glm::vec4(tc->GetTriplanar() ? 1.0f : 0.0f,
                                     tc->GetTriplanarSharpness(),
                                     tc->GetSize(), tc->GetTilingVariation());
        params.overlay = terrain_overlay();
        for (int i = 0; i < schizo::scene::kTerrainLayers; ++i) {
            params.tint[i] = descs[i].base_color;
            params.mrno[i] = glm::vec4(descs[i].metallic, descs[i].roughness,
                                       descs[i].normal_scale, descs[i].occlusion);
        }

        const bool splat_changed = (e.splat_version != tc->SplatVersion());
        const bool tex_changed   = (e.texture_key != tex_key);
        if (e.terrain && !tex_changed && !splat_changed) {
            // Cheap path: factors only, no descriptor work.
            const uint64_t pk = params_hash(params);
            if (e.params_key != pk) {
                e.terrain->update_uniforms(params);
                e.params_key = pk;
            }
            return { e.terrain.get(), e.proxy.get() };
        }
        GWS_PROFILE_ZONE("terrain.build_material");

        // Free the old descriptor set before allocating the new one, so peak set
        // count stays at one per terrain rather than two.
        e.terrain.reset();

        if (splat_changed || !e.splat_tex || !e.splat2_tex) {
            // Two RGBA maps (0.9.23): layers 0-3 and 4-7.
            const auto res = static_cast<uint32_t>(tc->SplatResolution());
            const std::vector<uint8_t> lo = tc->SplatRGBA(0), hi = tc->SplatRGBA(4);
            e.splat_tex  = Texture::create_from_pixels(device, lo.data(), res, res, /*srgb=*/false);
            e.splat2_tex = Texture::create_from_pixels(device, hi.data(), res, res, /*srgb=*/false);
        }
        if (!e.splat_tex || !e.splat2_tex) return {};

        // Load each layer's three maps with the colour space its DATA needs.
        // A normal map decoded as sRGB still renders — with every normal bent
        // toward the surface, which reads as "the terrain lighting is subtly
        // wrong everywhere" and is near-impossible to attribute afterwards.
        auto load = [&](const std::string& path, bool srgb)
            -> std::shared_ptr<Texture> {
            if (path.empty()) return nullptr;
            if (!textures)
                return Texture::create_from_file(device, path, srgb);
            TextureImportSettings st;
            st.srgb = srgb; st.gen_mips = true;
            auto sp = textures->load(path, st);
            // The manager substitutes shared white on failure, which as an
            // albedo map is indistinguishable from success. Map it back to
            // "no texture" so the earthy base shows instead of a white terrain.
            if (sp && sp.get() == textures->white()) return nullptr;
            return sp;
        };

        std::array<TerrainLayerTextures, schizo::scene::kTerrainLayers> layer_tex{};
        for (int i = 0; i < schizo::scene::kTerrainLayers; ++i) {
            e.layer_albedo[i] = load(descs[i].albedo_map,             /*srgb=*/true);
            e.layer_normal[i] = load(descs[i].normal_map,             /*srgb=*/false);
            e.layer_mr[i]     = load(descs[i].metallic_roughness_map, /*srgb=*/false);
            layer_tex[i].albedo = e.layer_albedo[i] ? e.layer_albedo[i].get()
                                                    : base_tex_.get();
            layer_tex[i].normal = e.layer_normal[i] ? e.layer_normal[i].get() : nullptr;
            layer_tex[i].metallic_roughness = e.layer_mr[i] ? e.layer_mr[i].get() : nullptr;
        }

        e.terrain = TerrainMaterial::create(
            device, terrain_layout, terrain_pool, params,
            e.splat_tex.get(), e.splat2_tex.get(), layer_tex,
            textures ? textures->white()  : nullptr,
            textures ? textures->normal() : nullptr);
        if (!e.terrain) return {};

        // The shadow / RT proxy. Built once and reused for the terrain's life:
        // it carries no per-layer detail, so nothing about a layer edit can
        // change it.
        if (!e.proxy) {
            MaterialUniforms p{};
            p.base_color_factor = glm::vec4(1.0f);   // opaque: shadow alpha test passes
            p.metallic_factor   = 0.0f;
            p.roughness_factor  = 0.95f;             // representative ground
            p.emissive_factor   = glm::vec4(0.0f);   // .a = 0 -> no discard
            e.proxy = Material::create(device, mat_layout, mat_pool, p,
                                       nullptr, nullptr, nullptr, nullptr, nullptr,
                                       textures ? textures->white()  : nullptr,
                                       textures ? textures->normal() : nullptr,
                                       textures ? textures->black()  : nullptr);
        }

        e.texture_key   = tex_key;
        e.params_key    = params_hash(params);
        e.splat_version = tc->SplatVersion();

        // Say what each layer actually resolved to, once per rebuild rather than
        // per frame. Without this the terrain path is completely silent: whether
        // a layer picked up its material, fell back to a texture, or found
        // neither is invisible, and "my terrain material did nothing" has no
        // evidence to work from. This is also the line that would have shown a
        // terrain silently rendering through the fallback scene pipeline.
        {
            std::string summary;
            for (int i = 0; i < schizo::scene::kTerrainLayers; ++i) {
                if (i) summary += ", ";
                summary += std::to_string(i) + "=";
                if (tc->HasLayerMaterial(i)) {
                    summary += "mat:" + tc->GetLayerMaterial(i);
                    if (descs[i].albedo_map.empty() && descs[i].normal_map.empty())
                        summary += "(no maps)";
                } else if (!descs[i].albedo_map.empty()) {
                    summary += "tex:" + descs[i].albedo_map;
                } else {
                    summary += "base";
                }
            }
            spdlog::info("[Terrain {}] material rebuilt — layers: {}", entity_id, summary);
        }
        return { e.terrain.get(), e.proxy.get() };
    }

    /// Re-write descriptor sets of every terrain material. Call after a layer
    /// texture was hot-reloaded in place (its VkImageView changed). The caller
    /// must ensure the GPU is idle.
    void rewrite_all_materials() {
        for (auto& [id, e] : entries_) {
            (void)id;
            if (e.terrain) e.terrain->rewrite_textures();
            if (e.proxy)   e.proxy->rewrite_textures();
        }
    }

    void prune(const std::shared_ptr<schizo::scene::Scene>& scene) {
        if (!scene) { entries_.clear(); return; }
        std::unordered_map<uint32_t, Entry> kept;
        for (const auto& ent : scene->GetEntities())
            if (ent) {
                auto it = entries_.find(ent->GetId());
                if (it != entries_.end()) kept.emplace(it->first, std::move(it->second));
            }
        entries_ = std::move(kept);
    }
    void clear() { entries_.clear(); base_tex_.reset(); }

private:
    /// Hash of the uniform block, so a frame that needs no descriptor work can
    /// still tell whether the 144 bytes actually changed.
public:
    /// The terrain editing overlay every terrain draws with (see
    /// TerrainMaterialUniforms::overlay); the editor sets it, zero is off.
    static glm::vec4& terrain_overlay() {
        static glm::vec4 o{0.0f, 2.0f, 35.0f, 0.0f};
        return o;
    }
private:
    static uint64_t params_hash(const gws::renderer::gpu::TerrainMaterialUniforms& p) {
        uint64_t h = 1469598103934665603ull;
        const auto* b = reinterpret_cast<const unsigned char*>(&p);
        for (size_t i = 0; i < sizeof(p); ++i) h = (h ^ b[i]) * 1099511628211ull;
        return h;
    }

    struct Entry {
        std::unique_ptr<gws::renderer::gpu::Texture> splat_tex;
        std::unique_ptr<gws::renderer::gpu::Texture> splat2_tex;   // layers 4-7
        // shared_ptr: layer textures may be owned by the TextureManager and
        // shared with other terrains and meshes.
        std::array<std::shared_ptr<gws::renderer::gpu::Texture>, schizo::scene::kTerrainLayers> layer_albedo;
        std::array<std::shared_ptr<gws::renderer::gpu::Texture>, schizo::scene::kTerrainLayers> layer_normal;
        std::array<std::shared_ptr<gws::renderer::gpu::Texture>, schizo::scene::kTerrainLayers> layer_mr;
        std::unique_ptr<gws::renderer::gpu::TerrainMaterial> terrain;
        std::unique_ptr<gws::renderer::gpu::Material>        proxy;
        uint64_t texture_key   = 0;
        uint64_t params_key    = 0;
        uint64_t splat_version = 0;
    };
    std::unordered_map<uint32_t, Entry> entries_;
    std::unique_ptr<gws::renderer::gpu::Texture> base_tex_;  // earthy fallback albedo
};

/// Walk the scene's entities and build a draw list from those with renderable
/// components. Priority: if `MeshComponent::mesh_path` is set, load that
/// asset; else fall back to `MeshRendererComponent`'s primitive type.
/// Entities with neither (lights, empty parents) are skipped.
///
/// Output is split by alpha mode: AlphaMode::Blend entities go to
/// `out_transparent` (rendered by the forward transparent pass), everything
/// else goes to `out_opaque` (rendered by the deferred G-Buffer pass).
namespace detail_draw {

/// What phase one of build_draw_items learned about one entity, using only
/// reads that are safe on any thread. Phase two acts on it in scene order.
struct EntityDraw {
    enum Kind : uint8_t { kSkip, kTerrain, kAsset, kPrimitive };
    const schizo::scene::MeshRendererComponent* mr = nullptr;   // the entity owns it
    gws::renderer::gpu::Mesh* mesh   = nullptr;   // primitive mesh, if any
    uint64_t  material_key = 0;      // content hash of the inline material
    glm::mat4 model{1.0f};
    Kind      kind      = kSkip;
    schizo::scene::AlphaMode am = schizo::scene::AlphaMode::Opaque;
    bool      has_key   = false;     // false: resolve the material in phase two
    bool      has_model = false;     // false: compute the OOP matrix in phase two
};

/// Below this, phase one runs on the calling thread: fanning out costs more
/// than the work it spreads. Same reasoning, and order of magnitude, as
/// culling.cpp's kParallelCullMin.
inline constexpr size_t kParallelDrawBuildMin = 1024;

}  // namespace detail_draw

inline void build_draw_items(
    const std::shared_ptr<schizo::scene::Scene>& scene,
    const PrimitiveMeshCache& meshes,
    MaterialGpuCache& mat_cache,
    AssetMeshCache& asset_cache,
    TerrainMeshCache& terrain_cache,
    TerrainGpuCache& terrain_gpu_cache,
    gws::renderer::gpu::VulkanDevice* device,
    VkDescriptorSetLayout mat_layout,
    VkDescriptorPool mat_pool,
    std::vector<gws::renderer::gpu::DrawItem>& out_opaque,
    std::vector<gws::renderer::gpu::DrawItem>& out_transparent,
    gws::renderer::gpu::TextureManager* textures = nullptr,
    const schizo::editor::EcsSceneBridge* ecs = nullptr,
    MaterialAssetCache* material_assets = nullptr,
    VkDescriptorSetLayout terrain_layout = VK_NULL_HANDLE,
    VkDescriptorPool terrain_pool = VK_NULL_HANDLE)
{
    out_opaque.clear();
    out_transparent.clear();
    if (!scene) return;

    // Two phases, because almost all of the per-entity cost is WAITING ON
    // MEMORY -- the active check, the world matrix, the component lookups, the
    // material hash, each a cache miss on a large Entity or a component -- and
    // waiting on memory is what more cores do well. At 20k entities this loop
    // was ~8 ms on one thread.
    //
    // Phase one runs on the job system and only reads: nothing it calls
    // mutates shared state. Phase two runs here, in scene order, and does
    // everything that touches a cache (materials, mesh assets, terrain), none
    // of which is thread-safe. Phase two visiting entities in the same order as
    // the old single loop is what keeps the output identical.
    using detail_draw::EntityDraw;
    const auto& ents = scene->GetEntities();
    const size_t n_ents = ents.size();
    static std::vector<EntityDraw> pending;   // persistent: no per-frame allocation
    pending.resize(n_ents);

    // Change-driven: last frame's record for the same entity at the same index
    // is reused when nothing it was derived from can have changed since that
    // build began -- its components and active flag (Entity::ContentStamp),
    // its transform (ChangeStamp) and its WORLD matrix, which the ECS mirror
    // stamps whenever it recomputes it, for this or any ancestor's change
    // (WorldStamp). A record that used the OOP fallback matrix (an entity the
    // ECS has not seen) is always rebuilt. Classifying an entity is several
    // cache misses (the entity, its components, the ECS matrix lookup); the
    // check is one. GWS_DRAW_FULL=1 rebuilds every record; GWS_DRAW_VERIFY=1
    // also rebuilds the reused ones and reports any that differ.
    static std::vector<const schizo::scene::Entity*> record_of;
    static std::vector<uint8_t> reused;
    static uint64_t last_build_begin = 0;
    static uint64_t last_hierarchy_gen = 0;
    static bool     have_records = false;
    const bool draw_full = ::gws::live::on(::gws::live::DrawFull);
    const bool draw_verify = ::gws::live::on(::gws::live::DrawVerify);
    const uint64_t build_begin = schizo::scene::Transform::ChangeStampCounter();
    // Any re-parent anywhere invalidates every record. It is rare at runtime; a
    // frame of full rebuild is the price.
    const uint64_t hierarchy_gen = schizo::scene::detail::hierarchy_generation();
    const bool may_reuse = ecs != nullptr && have_records && !draw_full &&
                           hierarchy_gen == last_hierarchy_gen;
    record_of.resize(n_ents, nullptr);
    reused.assign(n_ents, 0);

    auto classify = [&](size_t i) {
        EntityDraw& r = pending[i];
        const auto& ent = ents[i];
        if (may_reuse && ent && record_of[i] == ent.get() && r.has_model) {
            const auto* tf = std::as_const(*ent).GetTransform();
            if (ent->ContentStamp() < last_build_begin && tf->ChangeStamp() < last_build_begin &&
                tf->WorldStamp() < last_build_begin) {
                reused[i] = 1;
                return;
            }
        }
        record_of[i] = ent.get();
        r = EntityDraw{};
        if (!ent || !ent->IsActiveInHierarchy()) return;

        // Authoritative: read the world matrix the ECS transform system
        // computed this frame. These are verified equal to the OOP ones, so
        // this changes the data path, not the pixels. NOT the OOP fallback
        // here: Transform::GetWorldMatrix() recomputes into a mutable cache,
        // and two threads doing that for a shared dirty parent race. An entity
        // the ECS has not seen yet (created after this frame's sync) gets its
        // OOP matrix in phase two instead.
        const glm::mat4* ecs_model = ecs ? ecs->world_matrix(ent->GetTransform()) : nullptr;
        if (ecs_model) { r.model = *ecs_model; r.has_model = true; }

        if (ent->GetComponent<schizo::scene::TerrainComponent>()) {
            r.kind = EntityDraw::kTerrain;
            return;
        }
        auto mr = ent->GetComponent<schizo::scene::MeshRendererComponent>();
        r.mr = mr.get();
        r.am = mr ? mr->GetAlphaMode() : schizo::scene::AlphaMode::Opaque;
        if (mr) {
            r.mesh = meshes.get(mr->GetMeshType());
            // An inline material reads only the component, so its key can be
            // hashed here. An assigned .mat goes through MaterialAssetCache,
            // which loads files on a miss -- phase two only.
            if (r.mesh && !mr->HasMaterial()) {
                r.material_key = resolve_entity_material(mr.get(), nullptr).content_hash();
                r.has_key = true;
            }
        }
        const auto* mc = std::as_const(*ent).GetMeshComponent();
        if (mc && !mc->mesh_path.empty()) r.kind = EntityDraw::kAsset;
        else if (mr && r.mesh)            r.kind = EntityDraw::kPrimitive;
    };
    std::optional<gws::profile::ScopedZone> lap; lap.emplace("draw.classify");   // one zone per phase
    auto& js = gws::jobs::JobSystem::instance();
    if (js.initialized() && n_ents >= detail_draw::kParallelDrawBuildMin)
        js.parallel_for(0, n_ents, [&classify](size_t i) { classify(i); });
    else
        for (size_t i = 0; i < n_ents; ++i) classify(i);
    if (draw_verify && may_reuse) {
        // Rebuild every reused record from scratch and compare.
        static std::vector<EntityDraw> saved;
        saved.assign(pending.begin(), pending.end());
        size_t checked = 0, differ = 0;
        for (size_t i = 0; i < n_ents; ++i) {
            if (!reused[i]) continue;
            ++checked;
            record_of[i] = nullptr;           // forces the rebuild path
            classify(i);
            const EntityDraw& a = saved[i];
            const EntityDraw& b = pending[i];
            if (a.kind != b.kind || a.mr != b.mr || a.mesh != b.mesh ||
                a.material_key != b.material_key || a.has_key != b.has_key ||
                a.has_model != b.has_model || a.am != b.am || a.model != b.model)
                ++differ;
        }
        if (differ)
            spdlog::warn("[draw] verify: {} of {} reused draw records differ from a rebuild",
                         differ, checked);
    }
    last_build_begin = build_begin;
    last_hierarchy_gen = hierarchy_gen;
    have_records = true;
    lap.reset(); lap.emplace("draw.emit");

    // Consecutive entities very often share a material; remember the last.
    // Pointers stay valid all frame: the cache only evicts in end_frame().
    gws::renderer::gpu::Material* last_mat = nullptr;
    uint64_t last_key = 0;

    for (size_t i = 0; i < n_ents; ++i) {
        const EntityDraw& r = pending[i];
        if (r.kind == EntityDraw::kSkip) continue;
        const auto& ent = ents[i];
        const glm::mat4 model = r.has_model ? r.model : ent->GetTransform()->GetWorldMatrix();

        // Terrain takes precedence over mesh/primitive components. Chunked:
        // one DrawItem per (non-fully-holed) chunk mesh.
        if (r.kind == EntityDraw::kTerrain) {
            auto tc = ent->GetComponent<schizo::scene::TerrainComponent>();
            const auto& chunk_meshes =
                terrain_cache.get_or_build(ent->GetId(), tc.get(), device);
            if (!chunk_meshes.empty()) {
                // The terrain material drives the splat pipeline; the proxy is
                // what the shadow caster binds and the RT pass reads, neither of
                // which can consume a 14-binding set.
                const TerrainGpuCache::Built built = terrain_gpu_cache.get_or_build(
                    ent->GetId(), tc.get(), device,
                    terrain_layout, terrain_pool, mat_layout, mat_pool,
                    textures, material_assets);

                // Without a terrain material — no terrain layout on this device,
                // or the splat texture failed to build — fall back to a plain
                // green surface on the ordinary scene pipeline. The terrain is
                // then untextured but present, castable and walkable, which is a
                // far better failure than terrain that vanishes.
                gws::renderer::gpu::Material* proxy = built.proxy;
                const bool is_terrain = (built.terrain != nullptr && proxy != nullptr);
                if (!proxy) {
                    gws::assets::MaterialDesc fallback;
                    fallback.name       = "Terrain (fallback)";
                    fallback.base_color = glm::vec4(0.42f, 0.48f, 0.34f, 1.0f);
                    fallback.roughness  = 0.95f;
                    proxy = mat_cache.get_or_create(fallback, device, mat_layout,
                                                    mat_pool, textures);
                }
                if (proxy) {
                    for (const auto& cm : chunk_meshes) {
                        if (!cm) continue;   // fully carved chunk
                        gws::renderer::gpu::DrawItem di;
                        di.mesh             = cm.get();
                        di.material         = proxy;
                        di.terrain_material = is_terrain ? built.terrain : nullptr;
                        di.model            = model;
                        di.submesh_index    = 0;
                        di.is_blend         = false;
                        di.is_terrain       = is_terrain;
                        out_opaque.push_back(di);
                    }
                }
            }
            continue;   // terrain entity handled
        }

        // The entity's alpha mode for the primitive path, resolved in phase
        // one. For the asset path we route per-DrawItem based on the loaded
        // glTF's per-material alphaMode (see below).
        const schizo::scene::MeshRendererComponent* mr = r.mr;
        const schizo::scene::AlphaMode am = r.am;

        if (r.kind == EntityDraw::kAsset) {
            const auto* mc = std::as_const(*ent).GetMeshComponent();
            const auto* loaded = asset_cache.get_or_load(
                mc->mesh_path, device, mat_layout, mat_pool, textures);
            if (loaded && !loaded->draw_items.empty()) {
                // Entity material override. An imported model ships its own
                // materials and they are usually why it looks right, so this is
                // OPT-IN: without it, tinting an entity would silently discard
                // whatever the artist authored in the source file. With it, one
                // material replaces every submesh's — which is what "put this
                // texture on that object" means for a model that arrived with
                // no usable material at all (every OBJ, before the .mtl path).
                gws::renderer::gpu::Material* override_mat = nullptr;
                if (mr && mr->GetOverrideAssetMaterial()) {
                    override_mat = mat_cache.get_or_create(
                        resolve_entity_material(mr, material_assets),
                        device, mat_layout, mat_pool, textures);
                }

                // If the entity has an explicit MeshRendererComponent with
                // AlphaMode::Blend, treat every sub-draw as blend (manual
                // override). Otherwise honour the per-material flag the
                // GltfLoader stamped onto each DrawItem.
                const bool entity_force_blend =
                    (am == schizo::scene::AlphaMode::Blend);
                for (const auto& src : loaded->draw_items) {
                    gws::renderer::gpu::DrawItem di = src;
                    di.model = model * src.model;
                    if (override_mat) di.material = override_mat;
                    // A transmissive material (0.9.3) refracts what is behind it, so it is
                    // drawn with the transparent surfaces whatever its alpha mode.
                    const bool blend = entity_force_blend || src.is_blend ||
                                       (di.material && di.material->params().transmission.x > 0.0f);
                    auto& target = blend ? out_transparent : out_opaque;
                    di.is_blend = blend;
                    target.push_back(di);
                }
                continue; // asset path takes precedence over primitive
            }
            // Fall through if load failed.
        }

        // Primitive path uses the entity-level AlphaMode (no per-submesh) -- or a
        // transmissive material (0.9.3), which is drawn with the transparent surfaces.
        // Primitive-driven mesh (hierarchy "+ Add Entity").
        if (!mr) continue;

        gws::renderer::gpu::Mesh* mesh = r.mesh;
        if (!mesh) continue;

        // One resolution rule for both paths: an assigned .mat wins, otherwise
        // the component's inline fields. The alpha cutoff the G-Buffer and the
        // shadow caster need is derived inside the cache from the alpha mode,
        // so it cannot drift between the two call sites the way it used to.
        //
        // An inline material was hashed in phase one, so a built one is found
        // by key -- the same entry get_or_create() would return for the same
        // desc. Only a miss, or an assigned .mat, resolves the desc here.
        gws::renderer::gpu::Material* mat = nullptr;
        if (r.has_key)
            mat = (last_mat && r.material_key == last_key) ? last_mat
                                                            : mat_cache.find(r.material_key);
        if (!mat)
            mat = mat_cache.get_or_create(resolve_entity_material(mr, material_assets),
                                          device, mat_layout, mat_pool, textures);
        if (!mat) continue;
        if (r.has_key) { last_key = r.material_key; last_mat = mat; }

        const bool blend = (am == schizo::scene::AlphaMode::Blend) ||
                           mat->params().transmission.x > 0.0f;
        gws::renderer::gpu::DrawItem di;
        di.mesh          = mesh;
        di.material      = mat;
        di.model         = model;
        di.submesh_index = 0;
        di.is_blend      = blend;
        (blend ? out_transparent : out_opaque).push_back(di);
    }
}

} // namespace schizo::editor
