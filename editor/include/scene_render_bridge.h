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
#include "terrain_materials.h"
#include "terrain_meshes.h"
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
#include "mesh_tangents.h"                 // tangents for a file without any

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
        gws::renderer::gpu::MaterialPool* mat_pool,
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
                [this, key, disk_path, parsed, device, mat_pool, textures]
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
                        device, mat_pool, disk_path, *parsed, textures);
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
                [this, key, disk_path, parsed, device, mat_pool, textures](const gws::tasks::TaskInfo& info) {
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
                                                      device, mat_pool, textures);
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
                    device, mat_pool, disk_path, textures);
            } else {
                spdlog::error("[AssetMeshCache] Device is null for {}", path);
            }
        } else if (model_file) {
            if (device) {
                scene = load_model_scene(disk_path, device, mat_pool, textures);
            } else {
                spdlog::error("[AssetMeshCache] Device is null for {}", path);
            }
        } else if (ext == ".pak") {
            // Cooked bundle: mmap + zero-parse load (the Stage 2 fast path).
            if (device) {
                scene = load_cooked_pak_scene(disk_path, device, mat_pool);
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
        gws::renderer::gpu::MaterialPool* mat_pool,
        gws::renderer::gpu::TextureManager* textures)
    {
        schizo::assets::ImportedScene imp;
        std::string why;
        if (!schizo::assets::import_model(path, imp, &why)) {
            spdlog::error("[AssetMeshCache] '{}': {}", path, why);
            return nullptr;
        }
        return build_imported_scene(imp, path, device, mat_pool, textures);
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
        gws::renderer::gpu::MaterialPool* mat_pool,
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
        gws::renderer::generate_tangents(verts, idx);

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
            auto mat = Material::create(mat_pool, params,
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

private:
    std::unordered_map<std::string, std::unique_ptr<gws::renderer::gpu::Scene>> entries_;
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
    gws::renderer::gpu::MaterialPool* mat_pool,
    std::vector<gws::renderer::gpu::DrawItem>& out_opaque,
    std::vector<gws::renderer::gpu::DrawItem>& out_transparent,
    gws::renderer::gpu::TextureManager* textures = nullptr,
    const schizo::editor::EcsSceneBridge* ecs = nullptr,
    MaterialAssetCache* material_assets = nullptr,
    gws::renderer::gpu::MaterialPool* terrain_pool = nullptr)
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
                    terrain_pool, mat_pool,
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
                    proxy = mat_cache.get_or_create(fallback, mat_pool, textures);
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
                mc->mesh_path, device, mat_pool, textures);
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
                        resolve_entity_material(mr, material_assets), mat_pool, textures);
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
            mat = mat_cache.get_or_create(resolve_entity_material(mr, material_assets), mat_pool, textures);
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
