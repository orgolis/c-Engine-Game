#pragma once

// ============================================================================
// What a terrain's ground looks like on the graphics card: its paint, and the
// textures and numbers of its layers.
// ============================================================================

#include "material_asset_cache.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "terrain_component.h"
#include "terrain_layer_material.h"   // one place decides a layer's surface
#include "vulkan/vulkan_scene_material.h"
#include "vulkan/vulkan_terrain_material.h"
#include "vulkan/vulkan_texture.h"
#include "vulkan/vulkan_texture_manager.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <spdlog/spdlog.h>

namespace schizo::editor {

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
        gws::renderer::gpu::MaterialPool* terrain_pool,
        gws::renderer::gpu::MaterialPool* mat_pool,
        gws::renderer::gpu::TextureManager* textures,
        MaterialAssetCache* material_assets)
    {
        using namespace gws::renderer::gpu;
        if (!terrain_pool)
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
            terrain_pool, params,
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
            e.proxy = Material::create(mat_pool, p,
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

}  // namespace schizo::editor
