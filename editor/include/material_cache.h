#pragma once

// ============================================================================
// material_cache — .mat on disk → MaterialDesc → a GPU descriptor set.
//
// Two caches, because they are keyed on different things and that difference is
// the whole point:
//
//   MaterialAssetCache  path -> MaterialDesc.  Watches the file; an edit made in
//                       a text editor (or by another copy of this editor) shows
//                       up in the viewport without a reload, the same way meshes
//                       and textures already do.
//
//   MaterialGpuCache    content hash -> gpu::Material.  NOT keyed by entity.
//                       Fifty crates with one material share one descriptor set,
//                       and two entities that merely *happen* to match share it
//                       too.
//
// WHY A FRAME SWEEP RATHER THAN REFCOUNTS. The GPU cache cannot prune against
// the scene's entity list the way the old per-entity cache did: a material is no
// longer owned by an entity, and the same hash can arrive from an entity, a
// terrain layer, or an imported mesh in the same frame. Refcounting would mean
// every producer remembering to release, which is the shape that leaks when
// someone adds a third producer. Instead every lookup stamps the frame, and
// entries unused for a grace period are dropped. (The list of draws stays from
// frame to frame and does not look its materials up again: it has them, see Held,
// and that counts as use.) Dropping is safe only when the GPU is idle, so it
// happens through the same idle callback the mesh cache uses.
//
// SLOT sRGB IS NOT A DETAIL. Base colour and emissive are authored in sRGB;
// normal, metallic-roughness and occlusion are linear data that merely happen to
// be stored in an image. Loading a normal map as sRGB bends every normal toward
// the surface and reads as "the lighting is subtly wrong everywhere" — a bug
// that is nearly impossible to attribute after the fact. The per-slot flags
// below are the only place that decision is made.
// ============================================================================

#include "material_asset_cache.h"   // the Vulkan-free half: .mat -> MaterialDesc
#include "material_pictures.h"
#include "vulkan/vulkan_scene_material.h"
#include "vulkan/vulkan_texture.h"
#include "vulkan/vulkan_texture_manager.h"

#include <chrono>
#include <cstdint>
#include <utility>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <spdlog/spdlog.h>
#include "profiler/profiler.h"

namespace schizo::editor {

// ---------------------------------------------------------------------------
// MaterialGpuCache — MaterialDesc → gpu::Material, keyed by content
// ---------------------------------------------------------------------------

/// How many frames an unused GPU material is kept before it may be freed.
/// Long enough that an entity hidden for a moment does not pay a rebuild, and
/// far longer than the two or three frames this renderer keeps in flight — which
/// is what makes freeing safe without stalling the GPU (see end_frame).
inline constexpr uint64_t kMaterialGpuGraceFrames = 90;

/// Unused ones are looked for in one frame of this many: a large map has thousands in use.
inline constexpr uint64_t kMaterialGpuSweepFrames = 16;

class MaterialGpuCache {
    struct Entry;

public:
    /// A material that stays while somebody has this, also while nothing is drawn with it.
    /// For who draws the same thing in every frame, and need not ask for it again.
    class Held {
    public:
        gws::renderer::gpu::Material* get() const { return of_ ? of_->material.get() : nullptr; }
        gws::renderer::gpu::Material* operator->() const { return get(); }
        explicit operator bool() const { return of_ != nullptr; }
    private:
        friend class MaterialGpuCache;
        std::shared_ptr<const Entry> of_;
    };
    /// find() and get_or_create(), to keep.
    Held hold(uint64_t key) {
        Held h;
        if (find(key)) h.of_ = entries_.at(key);
        return h;
    }
    Held hold(const gws::assets::MaterialDesc& desc, gws::renderer::gpu::MaterialPool* pool, gws::renderer::gpu::TextureManager* textures) {
        Held h;
        if (get_or_create(desc, pool, textures)) h.of_ = entries_.at(desc.content_hash());
        return h;
    }

    /// The material get_or_create() would return for a desc whose
    /// content_hash() is `key`, if it is already built -- marked used this
    /// frame exactly as get_or_create's hit path marks it. Null if not built.
    ///
    /// For callers that computed the key elsewhere: draw building hashes each
    /// entity's material on the job system, where this cache (which is not
    /// thread-safe) cannot be touched, then resolves keys here in order.
    gws::renderer::gpu::Material* find(uint64_t key) {
        auto it = entries_.find(key);
        if (it == entries_.end()) return nullptr;
        it->second->last_used = frame_;
        return it->second->material.get();
    }

    /// Build (or fetch) the GPU material for `desc`. Materials with equal
    /// content share one descriptor set.
    ///
    /// Returns nullptr only when the card has no memory for more of them — the
    /// caller must skip the draw rather than bind garbage.
    gws::renderer::gpu::Material* get_or_create(
        const gws::assets::MaterialDesc& desc,
        gws::renderer::gpu::MaterialPool* pool,
        gws::renderer::gpu::TextureManager* textures)
    {
        using namespace gws::renderer::gpu;
        const uint64_t key = desc.content_hash();

        if (Material* made = find(key)) return made;

        GWS_PROFILE_ZONE("material.create");
        // ---- The maps, each with the colour space its DATA needs.
        // Getting this wrong is silent: an sRGB-decoded normal map still
        // renders, just with every normal pulled toward the surface.
        auto made = std::make_shared<Entry>();
        Entry& e = *made;
        const auto map = [&](int slot, const std::string& path, bool srgb) {
            if (path.empty() || !textures) return;
            if ((e.tex[slot] = textures->known(path))) return;
            if (pictures_.on()) {
                e.coming[slot] = pictures_.want(path, srgb);       // drawn without it until it is there
                return;
            }
            TextureImportSettings st;
            st.srgb     = srgb;
            st.gen_mips = true;
            auto sp = textures->load(path, st);
            // The manager substitutes its shared white on failure. Mapping that
            // back to "no texture" matters: bound as an albedo map, shared white
            // is indistinguishable from success, so a broken path would silently
            // render as an untextured surface with the right tint.
            if (sp && sp.get() == textures->white()) {
                spdlog::warn("[MaterialCache] texture '{}' failed to load — slot "
                             "falls back to the engine default", path);
                return;
            }
            e.tex[slot] = std::move(sp);
        };
        map(0, desc.albedo_map,             /*srgb=*/true);
        map(1, desc.normal_map,             /*srgb=*/false);
        map(2, desc.metallic_roughness_map, /*srgb=*/false);
        map(3, desc.occlusion_map,          /*srgb=*/false);
        map(4, desc.emissive_map,           /*srgb=*/true);
        map(5, desc.detail_albedo_map,      /*srgb=*/true);
        map(6, desc.detail_normal_map,      /*srgb=*/false);
        map(7, desc.height_map,             /*srgb=*/false);

        const MaterialUniforms params = numbers(desc, e);
        e.material = Material::create(
            pool, params,
            e.tex[0].get(), e.tex[1].get(), e.tex[2].get(), e.tex[3].get(), e.tex[4].get(),
            textures ? textures->white()  : nullptr,
            textures ? textures->normal() : nullptr,
            textures ? textures->black()  : nullptr,
            e.tex[5].get(), e.tex[6].get(), e.tex[7].get());
        if (!e.material) {
            // Do NOT cache the failure. Unlike a bad file path, no memory is
            // transient — the next sweep frees some — and caching it would
            // make one bad frame permanent.
            spdlog::error("[MaterialCache] could not build GPU material '{}'", desc.name);
            return nullptr;
        }

        e.last_used = frame_;
        for (const auto& c : e.coming) if (c) {
            e.desc = desc;
            waiting_.push_back(made);
            break;
        }
        entries_.emplace(key, std::move(made));
        return e.material.get();
    }

    /// Pictures are read on workers from now on (material_pictures.h).
    void set_task_runner(gws::tasks::TaskRunner* tasks) { pictures_.set_task_runner(tasks); }
    MaterialPictures& pictures() { return pictures_; }     // for who else has materials

    /// Once a frame, before the draw list is built and outside a render pass: materials whose
    /// pictures have come get them. The pointers to them stay what they are.
    void frame(VkCommandBuffer cmd, gws::renderer::gpu::VulkanDevice* device, gws::renderer::gpu::TextureManager* textures) {
        pictures_.frame(cmd, device, textures);
        std::erase_if(waiting_, [&](const std::weak_ptr<Entry>& w) {
            const std::shared_ptr<Entry> e = w.lock();
            if (!e) return true;
            const gws::renderer::gpu::Texture* now[8] = {};
            for (int i = 0; i < 8; ++i) {
                if (e->coming[i] && !e->coming[i]->here) return false;
                if (e->coming[i]) e->tex[i] = e->coming[i]->texture;
                now[i] = e->tex[i].get();
            }
            auto old = e->material->change(numbers(e->desc, *e), now);
            if (!old) return false;         // no memory for it now: it stays plain until there is
            pictures_.keep(std::move(old));
            for (auto& c : e->coming) c.reset();
            return true;
        });
    }

    /// A material is drawn without a picture that it should have.
    bool still_loading() const { return pictures_.loading() || !waiting_.empty(); }

    /// Advance the frame counter and free materials nothing has referenced for
    /// the grace period. Call once per frame, after the draw list is built.
    ///
    /// NO DEVICE IDLE, deliberately. Freeing a descriptor set an in-flight
    /// command buffer still references is undefined behaviour, and the obvious
    /// guard is a vkDeviceWaitIdle before the first free — but the grace period
    /// already provides that guarantee far more cheaply: an entry is freed only
    /// after `kMaterialGpuGraceFrames` consecutive frames without a single
    /// lookup (one sweep less for what somebody held), which is more than an order of magnitude beyond the two or three
    /// frames this renderer keeps in flight. Idling instead would stall the
    /// whole GPU every time a slider drag aged out, which is precisely the
    /// moment the user is watching for smooth feedback.
    size_t end_frame() {
        ++frame_;
        size_t freed = 0;

        // (Dragging a colour slider makes a new material every frame: the grace period
        // is also how many of them there are at most.)
        if (frame_ % kMaterialGpuSweepFrames == 0) {
            for (auto it = entries_.begin(); it != entries_.end();) {
                // Somebody has it (Held), and may let go of it before the next sweep: it is in
                // use now. From the first frame on, not only when something is old enough to go.
                if (it->second.use_count() > 1) it->second->last_used = frame_;
                if (it->second->last_used + kMaterialGpuGraceFrames > frame_) { ++it; continue; }
                it = entries_.erase(it);
                ++freed;
            }
        }
        return freed;
    }

    /// Re-write the image bindings of every cached material. Call after a
    /// texture one of them references was hot-reloaded in place (same object,
    /// new VkImageView). The caller must ensure the GPU is idle.
    void rewrite_all_materials() {
        for (auto& [key, e] : entries_) {
            (void)key;
            if (e->material) e->material->rewrite_textures();
        }
    }

    size_t size() const { return entries_.size(); }
    void   clear() { waiting_.clear(); entries_.clear(); pictures_.clear(); }

private:
    struct Entry {
        // shared_ptr: these may be owned by the TextureManager and shared with
        // other materials. Held here so they outlive the descriptor set.
        std::shared_ptr<gws::renderer::gpu::Texture> tex[8];   // 5 PBR + 2 detail + height
        std::unique_ptr<gws::renderer::gpu::Material> material;
        uint64_t last_used = 0;
        std::shared_ptr<MaterialPictures::Coming> coming[8];   // those that are not there yet
        gws::assets::MaterialDesc desc;                        // while some are not
    };

    /// What the shader gets, with the pictures that are there.
    static gws::renderer::gpu::MaterialUniforms numbers(const gws::assets::MaterialDesc& desc, const Entry& e) {
        using namespace gws::renderer::gpu;
        MaterialUniforms params{};
        params.base_color_factor  = desc.base_color;
        params.metallic_factor    = desc.metallic;
        params.roughness_factor   = desc.roughness;
        params.occlusion_strength = desc.occlusion;
        params.normal_scale       = desc.normal_scale;
        params.uv_transform       = glm::vec4(desc.uv_scale.x,  desc.uv_scale.y,
                                              desc.uv_offset.x, desc.uv_offset.y);
        // Strength is forced to 0 when the corresponding map is absent, or not there yet. The
        // slot then holds a shared default (white / flat blue) whose blend
        // would NOT be neutral -- white detail albedo doubles to 2.0 and would
        // blow the surface out. Zeroing here makes "no map" mean "no effect"
        // rather than "a bright surprise".
        params.detail = glm::vec4(
            desc.detail_scale,
            !e.tex[5] ? 0.0f : desc.detail_albedo_strength,
            !e.tex[6] ? 0.0f : desc.detail_normal_strength,
            0.0f);
        // Depth 0 whenever there is no height map, so the shader's bypass is
        // taken and the ray march never runs against a flat white default.
        params.parallax = glm::vec4(
            !e.tex[7] ? 0.0f : desc.parallax_depth, desc.near_fade, 0.0f, 0.0f);
        // emissive_factor.a doubles as the G-Buffer's alpha_cutoff (see
        // MaterialUniforms). Cutoff 0 means "opaque, no discard"; Blend needs a
        // non-zero cutoff anyway so it casts a binarised shadow, since it skips
        // the G-Buffer entirely and only the shadow pipeline sees it.
        const float cutoff =
            (desc.alpha_mode == gws::assets::MaterialAlphaMode::Cutout) ? desc.alpha_cutoff
          : (desc.alpha_mode == gws::assets::MaterialAlphaMode::Blend)  ? 0.5f
          : 0.0f;
        params.emissive_factor = glm::vec4(desc.emissive_linear(), cutoff);
        // The surface model's layer (0.9.2): reflectance, clearcoat, sheen.
        params.pbr   = glm::vec4(desc.reflectance, desc.clearcoat, desc.clearcoat_roughness, desc.sheen_roughness);
        params.sheen = glm::vec4(desc.sheen_color, desc.double_sided ? 1.0f : 0.0f);
        // Light through the surface (0.9.3).
        params.transmission = glm::vec4(desc.transmission, desc.thickness,
                                        desc.attenuation_distance, desc.dispersion);
        params.attenuation  = glm::vec4(desc.attenuation_color,
                                        static_cast<float>(static_cast<int>(desc.caustics)));
        return params;
    }
    std::unordered_map<uint64_t, std::shared_ptr<Entry>> entries_;
    std::vector<std::weak_ptr<Entry>> waiting_;     // for their pictures
    MaterialPictures pictures_;
    uint64_t frame_ = 0;
};

}  // namespace schizo::editor
