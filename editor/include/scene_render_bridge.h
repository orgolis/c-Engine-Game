#pragma once

#include "primitive_meshes.h"
#include "material_cache.h"       // .mat assets -> MaterialDesc -> gpu::Material
#include "vulkan/vulkan_scene_material.h"
#include "vulkan/vulkan_render_graph.h"
#include "vulkan/vulkan_gltf_loader.h"
#include "vulkan/two_sided.h"
#include "vulkan/vulkan_texture.h"
#include "vulkan/vulkan_texture_manager.h"   // managed texture loading (Stage 2)
#include "cooked_mesh_loader.h"   // cooked .pak bundles (Stage 2 cook->runtime loop)
#include "asset_path_util.h"      // utf8_path / resolve_asset_path (shared w/ physics)
#include "mesh_renderer_component.h"
#include "assets/asset_watcher.h"   // shared hot-reload file watching
#include "jobs/task_runner.h"       // background model parsing
#include "profiler/profiler.h"      // the asset.load zone
#include <cstdlib>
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
/// cooked. A file that cannot be read is not tried again before it changes.
class AssetMeshCache {
public:
    /// What is known of a file. Its place stays until clear(): whoever draws the model keeps
    /// a reference, and sees by itself when it is there, or another one after a change.
    struct Model {
        std::unique_ptr<gws::renderer::gpu::Scene> scene;   // none: being read, or it cannot be
        std::vector<uint8_t> through;      // of each draw item: is seen through, blended or by its material
        uint32_t n_through = 0;            // how many of them
        uint32_t n_blend   = 0;            // how many are blended
        gws::renderer::gpu::AABB box;      // round all of it
        /// Nobody has asked for it since the file changed: ask model() again.
        bool wanted() const { return state == State::Wanted; }
    private:
        friend class AssetMeshCache;
        enum class State : uint8_t { Wanted, Reading, Done } state = State::Wanted;
    };

    /// The model in a file. The first time it is read, on a worker when there is one.
    const Model& model(
        const std::string& path,
        gws::renderer::gpu::VulkanDevice* device,
        gws::renderer::gpu::MaterialPool* mat_pool,
        gws::renderer::gpu::TextureManager* textures = nullptr)
    {
        Model& m = models_[path];
        if (m.wanted()) load(path, m, device, mat_pool, textures);
        return m;
    }

    /// Its scene, or nullptr: not there yet, or not to be read.
    const gws::renderer::gpu::Scene* get_or_load(
        const std::string& path,
        gws::renderer::gpu::VulkanDevice* device,
        gws::renderer::gpu::MaterialPool* mat_pool,
        gws::renderer::gpu::TextureManager* textures = nullptr)
    {
        return model(path, device, mat_pool, textures).scene.get();
    }

private:
    /// Where every way to load one ends: what was read, or nothing.
    void fill(Model& m, std::unique_ptr<gws::renderer::gpu::Scene> scene) {
        ++changes_;
        m = Model{};
        m.state = Model::State::Done;
        if (!scene || scene->draw_items.empty() || scene->meshes.empty()) return;
        m.through.reserve(scene->draw_items.size());
        for (const auto& item : scene->draw_items) {
            // A transmissive material (0.9.3) refracts what is behind it, so it is drawn with
            // the transparent surfaces whatever its alpha mode.
            const bool see = item.is_blend || (item.material && item.material->params().transmission.x > 0.0f);
            m.through.push_back(see ? 1 : 0);
            m.n_through += see ? 1 : 0;
            m.n_blend   += item.is_blend ? 1 : 0;
        }
        bool first = true;
        for (const auto& item : scene->draw_items) {
            if (!item.mesh || item.mesh->bounding_box().is_degenerate()) continue;
            const auto b = item.mesh->bounding_box().transform(item.model);
            m.box = first ? b : gws::renderer::gpu::AABB(glm::min(m.box.min, b.min), glm::max(m.box.max, b.max));
            first = false;
        }
        m.scene = std::move(scene);
    }

    void load(
        const std::string& path, Model& m,
        gws::renderer::gpu::VulkanDevice* device,
        gws::renderer::gpu::MaterialPool* mat_pool,
        gws::renderer::gpu::TextureManager* textures)
    {
        GWS_PROFILE_ZONE("asset.load");   // a miss: loaded (or its load started) now
        // Scene files carry repo-root-relative paths; resolve independent of
        // the launch CWD (build-editor/bin vs repo root). The CACHE stays
        // keyed on the original path so scene identity is stable.
        const std::string disk_path = resolve_asset_path(path);
        // Watched even when it cannot be read: a file that is mended or comes later is taken then.
        watch_file(path, disk_path);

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
            m.state = Model::State::Reading;
            ++reading_;

            const std::string key = path;
            auto parsed = std::make_shared<std::shared_ptr<gws::renderer::gpu::ParsedGltfModel>>();

            tasks_->submit("Load " + std::filesystem::path(utf8_path(disk_path)).filename().string(),
                [disk_path, parsed](gws::tasks::TaskContext& ctx) {
                    ctx.set_progress(-1.0f, "parsing glTF");
                    auto m = gws::renderer::gpu::GltfLoader::parse(disk_path);
                    if (!ctx.cancelled()) *parsed = std::move(m);
                },
                [this, key, disk_path, parsed, device, mat_pool, textures, epoch = epoch_]
                (const gws::tasks::TaskInfo& info) {
                    if (epoch != epoch_) return;      // clear() was called: nobody wants it
                    --reading_;
                    Model& m = models_[key];
                    if (info.state != gws::tasks::TaskState::Succeeded || !*parsed) {
                        fill(m, nullptr);
                        std::error_code ec2;
                        const bool on_disk = std::filesystem::exists(utf8_path(disk_path), ec2);
                        spdlog::error("[AssetMeshCache] Failed to load '{}' (resolved '{}', file {})"
                                      " — the object keeps its primitive shape",
                                      key, disk_path,
                                      on_disk ? "present but parse failed" : "NOT FOUND on disk");
                        return;
                    }
                    // GPU work on the editor thread, per the TaskRunner contract.
                    fill(m, gws::renderer::gpu::GltfLoader::build(device, mat_pool, disk_path, *parsed, textures));
                    if (m.scene)
                        spdlog::info("[AssetMeshCache] Loaded {} (async): {} draw items, {} meshes",
                                     key, m.scene->draw_items.size(), m.scene->meshes.size());
                });
            return;
        }

        const bool model_file = schizo::assets::can_import_model(path);   // OBJ, FBX, USD
        if (model_file && device && tasks_) {
            m.state = Model::State::Reading;
            ++reading_;

            const std::string key = path;
            auto parsed = std::make_shared<ParsedModel>();

            tasks_->submit("Load " + std::filesystem::path(utf8_path(disk_path)).filename().string(),
                [disk_path, parsed](gws::tasks::TaskContext& ctx) {
                    ctx.set_progress(-1.0f, "parsing");
                    parsed->ok = schizo::assets::import_model(disk_path, parsed->scene, &parsed->why);
                    if (ctx.cancelled()) parsed->ok = false;
                },
                [this, key, disk_path, parsed, device, mat_pool, textures, epoch = epoch_](const gws::tasks::TaskInfo& info) {
                    if (epoch != epoch_) return;      // clear() was called: nobody wants it
                    --reading_;
                    Model& m = models_[key];
                    if (info.state != gws::tasks::TaskState::Succeeded || !parsed->ok ||
                        parsed->scene.meshes.empty()) {
                        fill(m, nullptr);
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
                    fill(m, build_imported_scene(parsed->scene, disk_path, device, mat_pool, textures));
                    if (m.scene)
                        spdlog::info("[AssetMeshCache] Loaded {} (async): {} draw items, {} meshes",
                                     key, m.scene->draw_items.size(), m.scene->meshes.size());
                });

            // Nothing this frame: the caller already falls back to the entity's
            // primitive shape, so the model pops in when it is ready instead of
            // the editor freezing until it is.
            return;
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
        } else if (scene->draw_items.empty() || scene->meshes.empty()) {
            spdlog::warn("[AssetMeshCache] Loaded {} but has no draw items or meshes", path);
        } else {
            spdlog::info("[AssetMeshCache] Loaded {}: {} draw items, {} meshes",
                         path, scene->draw_items.size(), scene->meshes.size());
        }
        fill(m, std::move(scene));
    }

public:
    /// Empty the places of models whose source file changed on disk; the next
    /// model() fills them through the ordinary load path. Reloading by
    /// invalidation rather than in place means there is exactly ONE loader to
    /// keep correct, and a hot-reloaded mesh is byte-identical to one loaded at
    /// startup. Returns how many were emptied. Safe to call every frame.
    ///
    /// `idle_gpu` is called at most once, before the first scene is dropped:
    /// destroying a Scene frees GPU buffers that in-flight frames may still
    /// reference. Taken as a callback rather than a VulkanDevice* so this
    /// header keeps needing only a forward declaration of the device.
    size_t poll_reload(const std::function<void()>& idle_gpu) {
        using namespace std::chrono;
        watcher_.poll_behind(duration<double>(steady_clock::now().time_since_epoch()).count());
        if (dirty_.empty()) return 0;

        std::vector<std::string> dirty;
        dirty.swap(dirty_);
        std::sort(dirty.begin(), dirty.end());
        dirty.erase(std::unique(dirty.begin(), dirty.end()), dirty.end());

        size_t dropped = 0;
        bool idled = false;
        for (const auto& key : dirty) {
            auto it = models_.find(key);
            if (it == models_.end() || it->second.wanted()) continue;
            Model& m = it->second;
            if (m.state == Model::State::Reading) { dirty_.push_back(key); continue; }   // the old file is on its way: after that
            if (m.scene && !idled) {
                if (!idle_gpu) return 0;    // cannot free GPU resources safely
                idle_gpu();
                idled = true;
            }
            m = Model{};
            ++changes_;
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
    size_t loads_in_flight() const { return reading_; }

    /// Re-write descriptor sets of every cached scene's materials. Call after a
    /// texture one of them references was hot-reloaded in place (its
    /// VkImageView changed). The caller must ensure the GPU is idle.
    void rewrite_all_materials() {
        for (auto& [path, model] : models_) {
            (void)path;
            if (!model.scene) continue;
            for (auto& m : model.scene->materials)
                if (m) m->rewrite_textures();
        }
    }

    /// References from model() are worth nothing after this.
    void clear() {
        ++epoch_;
        models_.clear();
        watcher_.clear();
        watched_.clear();
        dirty_.clear();
        reading_ = 0;
    }
    /// Counts the calls of clear().
    uint64_t epoch() const { return epoch_; }
    /// Another number whenever a model came, went or could not be read.
    uint64_t changes() const { return changes_; }

private:
    // Background parsing. Optional: without a runner the cache stays fully
    // synchronous, which is what the headless tools want.
    gws::tasks::TaskRunner* tasks_   = nullptr;
    size_t                  reading_ = 0;      // on a worker now
    uint64_t                epoch_   = 0;
    uint64_t                changes_ = 0;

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

        // Materials with two sides: which parts are closed bodies, whose backs no one sees?
        const auto two_sided = [&imp](int m) { return m >= 0 && m < static_cast<int>(imp.two_sided.size()) && imp.two_sided[m]; };
        if (std::any_of(imp.nodes.begin(), imp.nodes.end(), [&](const auto& n) { return two_sided(n.material); })) {
            std::vector<bool> open(submeshes.size(), false);
            for (const auto& n : imp.nodes)
                if (n.mesh >= 0 && n.mesh < static_cast<int>(open.size()) && n.material >= 0 && n.material < static_cast<int>(imp.materials.size()))
                    open[n.mesh] = imp.materials[n.material].base_color[3] < 1.0f;
            mark_closed_parts(verts, idx, submeshes, open);
        }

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
            params.sheen.w           = two_sided(static_cast<int>(mi)) ? 1.0f : 0.0f;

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
    std::unordered_map<std::string, Model> models_;      // (its places stay when it grows)
};

} // namespace schizo::editor
