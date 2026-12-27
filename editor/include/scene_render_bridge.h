#pragma once

#include "primitive_meshes.h"
#include "material_cache.h"       // .mat assets -> MaterialDesc -> gpu::Material
#include "vulkan/vulkan_scene_material.h"
#include "vulkan/vulkan_render_graph.h"
#include "vulkan/vulkan_gltf_loader.h"
#include "vulkan/two_sided.h"
#include "vulkan/vulkan_texture.h"
#include "vulkan/vulkan_texture_manager.h"   // managed texture loading (Stage 2)
#include "read_model.h"           // a file of any kind, ready for the card
#include "asset_path_util.h"      // utf8_path / resolve_asset_path (shared w/ physics)
#include "mesh_renderer_component.h"
#include "assets/asset_watcher.h"   // shared hot-reload file watching
#include "jobs/task_runner.h"       // background model parsing
#include "profiler/profiler.h"      // the asset.load zone
#include <cstdlib>
#include <utility>
#include <spdlog/spdlog.h>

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
///
/// With frame() in every frame the models come near first and as far as the graphics card has
/// room, and go again (model_stream.cpp). Without it, for tools, or with the switch "All models
/// at once", each is read when it is asked for and stays.
class AssetMeshCache {
public:
    /// What is known of a file. Its place stays until clear(): whoever draws the model keeps
    /// a reference, and sees by itself when it is there, or another one after a change, or gone
    /// because others are nearer. What is in the scene lives for some frames more then, so that
    /// a frame the card still draws keeps it; the next list has to be made without it.
    struct Model {
        std::unique_ptr<gws::renderer::gpu::Scene> scene;   // none: being read, or it cannot be
        std::vector<uint8_t> through;      // of each draw item: is seen through, blended or by its material
        uint32_t n_through = 0;            // how many of them
        uint32_t n_blend   = 0;            // how many are blended
        gws::renderer::gpu::AABB box;      // round all of it
        /// Nobody has asked for it since the file changed: ask model() again.
        bool wanted() const { return state == State::Wanted; }
        /// It is on its way, or there is no room for it: nothing is drawn where it stands. (One
        /// that cannot be read shows the object's own shape.)
        bool coming() const { return state == State::Streamed && !scene; }
        /// changes() when it came, went or turned out not to be readable.
        uint64_t changed() const { return stamp; }
    private:
        friend class AssetMeshCache;
        enum class State : uint8_t { Wanted, Reading, Done, Streamed } state = State::Wanted;
        static constexpr uint32_t kNone = ~0u;
        uint32_t nr = kNone;               // its place in the stream
        uint64_t stamp = 0;
    };

    /// The model in a file. The first time it is read, on a worker when there is one.
    const Model& model(
        const std::string& path,
        gws::renderer::gpu::VulkanDevice* device,
        gws::renderer::gpu::MaterialPool* mat_pool,
        gws::renderer::gpu::TextureManager* textures = nullptr)
    {
        Model& m = models_[path];
        if (m.wanted()) {
            if (streams_) enter(path, m);
            else          load(path, m, device, mat_pool, textures);
        }
        return m;
    }

    /// The model in a file that somebody has asked for before, or nullptr.
    const Model* known(const std::string& path) const {
        const auto it = models_.find(path);
        return it != models_.end() ? &it->second : nullptr;
    }

    /// Its scene, or nullptr: not there yet, or not to be read. For who does not say where it
    /// stands (users() below): it counts as the nearest of all as long as it is asked for.
    const gws::renderer::gpu::Scene* get_or_load(
        const std::string& path,
        gws::renderer::gpu::VulkanDevice* device,
        gws::renderer::gpu::MaterialPool* mat_pool,
        gws::renderer::gpu::TextureManager* textures = nullptr)
    {
        const Model& m = model(path, device, mat_pool, textures);
        if (streams_) asked_for(m);
        return m.scene.get();
    }

    // ---- Near first, and only as many as there is room for (model_stream.cpp) ----

    /// What the frame knows. The device and the other two are the ones model() gets.
    struct View {
        gws::renderer::gpu::VulkanDevice*   device;
        gws::renderer::gpu::MaterialPool*   pool;
        gws::renderer::gpu::TextureManager* textures;
        glm::vec3 eye{0.0f}, ahead{0.0f, 0.0f, -1.0f};
        std::vector<glm::vec3> others;      ///< more points that count: the players
        uint64_t  budget = 0;               ///< in bytes; 0: what the driver gives, without a reserve
        bool      rays = false;             ///< ray tracing keeps something for each model as well
        double    patience = 15.0;          ///< seconds until one goes that nobody uses
    };
    /// Once in every frame, before the list of draws is made, with the commands of the frame. What
    /// it takes away is not to be drawn any more from here on, and what it brings can be.
    void frame(VkCommandBuffer cmd, const View& view);

    /// One object that shows a model, and its box in the world (a point: the model's is not known).
    struct User {
        const Model*             model = nullptr;
        gws::renderer::gpu::AABB box;
        bool                     asleep = false;      ///< switched off: the model may stay, but is not fetched
    };
    /// True when it is time to say it again: now and then, more often while something is missing, and
    /// at once for another scene.
    bool ask_for_users(const void* scene) const;
    /// All of them. A model without any goes after a while. `scene`: another one is a new beginning.
    void users(const std::vector<User>& all, const void* scene);

    /// Something is missing that is wanted and has room, or it is not known yet whether.
    bool still_loading() const;
    /// The same for what is within kSurroundings of a point that counts.
    bool surroundings_loading() const;
    static constexpr float kSurroundings = 300.0f;      // metres

    struct Numbers {
        bool     streams = false;            ///< false: all at once, and nothing below is known
        uint64_t on_card = 0, budget = 0;    ///< bytes; the budget is UINT64_MAX when nobody knows it
        size_t   there = 0, wanted = 0, in_use = 0, on_the_way = 0;      ///< models
        float    reach = 0.0f;               ///< metres to the furthest one that is wanted
        bool     all_fit = true;
    };
    Numbers numbers() const;

private:
    struct Stream;
    std::shared_ptr<Stream> stream_;         // made by the first frame()
    bool                    streams_ = false;
    void enter(const std::string& path, Model& m);
    void asked_for(const Model& m);
    void adopt(const std::string& path, Model& m);      // one that was loaded the other way
    bool changed_on_disk(Model& m);
    void leave_stream();                                // back to all at once
    void drop_stream();

    /// Where every way to load one ends: what was read, or nothing.
    void fill(Model& m, std::unique_ptr<gws::renderer::gpu::Scene> scene) {
        const uint32_t nr = m.nr;
        m = Model{};
        m.nr    = nr;
        m.stamp = ++changes_;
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

        const ModelKind kind = kind_of_model(path);

        // ---- parse on a worker, upload here ------------------------------
        // Reading the file is pure CPU and is the expensive half for a large
        // model; Mesh::create / Material::create touch the device and must stay
        // on this thread. Splitting them is the whole reason the editor no
        // longer stalls on a big drop. .pak stays synchronous: it is already
        // the mmap zero-parse fast path.
        if (kind == ModelKind::Gltf && device && tasks_) {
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
                        spdlog::error("[AssetMeshCache] Failed to load '{}' (resolved '{}', file {})"
                                      " — the object keeps its primitive shape",
                                      key, disk_path, why_not_read(disk_path));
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

        if (kind == ModelKind::Imported && device && tasks_) {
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
                        spdlog::error("[AssetMeshCache] Failed to load '{}' (resolved '{}', file {}): {}"
                                      " — the object keeps its primitive shape",
                                      key, disk_path, why_not_read(disk_path),
                                      parsed->why.empty() ? info.error : parsed->why);
                        return;
                    }
                    const auto ready = ready_imported(parsed->scene, disk_path, textures);
                    fill(m, ready ? gws::renderer::gpu::build_scene(*ready, device, mat_pool, textures) : nullptr);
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
        std::string why;
        if (!device) {
            why = "no graphics device";
        } else if (const auto ready = read_model(disk_path, textures, why)) {
            // (A cooked one has had its pictures packed: none of the manager's defaults are needed.)
            scene = gws::renderer::gpu::build_scene(*ready, device, mat_pool, kind == ModelKind::Cooked ? nullptr : textures);
        }

        if (!scene) {
            // Report the ACTUAL cause: was the file found on disk, or did it parse
            // to nothing? "MISSING" => a path problem; "present" => a parse/upload
            // problem. This is what turns a silent "stays a cube" into a fixable log.
            spdlog::error("[AssetMeshCache] Failed to load '{}' (resolved '{}', file {}){}{} — "
                          "the object keeps its primitive shape",
                          path, disk_path, why_not_read(disk_path), why.empty() ? "" : ": ", why);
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
            if (changed_on_disk(m)) {      // (the stream keeps the old one until no frame needs it)
                ++dropped;
                spdlog::info("[AssetMeshCache] '{}' changed on disk — reloading", key);
                continue;
            }
            if (m.state == Model::State::Reading) { dirty_.push_back(key); continue; }   // the old file is on its way: after that
            if (m.scene && !idled) {
                if (!idle_gpu) return 0;    // cannot free GPU resources safely
                idle_gpu();
                idled = true;
            }
            m = Model{};
            m.stamp = ++changes_;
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

    /// Models that are being read without the stream. still_loading() counts all of them.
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

    /// References from model() are worth nothing after this. The graphics card has to be idle.
    void clear() {
        ++epoch_;
        drop_stream();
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

private:
    std::unordered_map<std::string, Model> models_;      // (its places stay when it grows)
};

} // namespace schizo::editor
