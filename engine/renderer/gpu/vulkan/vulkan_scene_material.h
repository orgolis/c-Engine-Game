/**
 * @file vulkan_scene_material.h
 * @brief PBR material for the deferred scene pipeline (Phase 5 Week 1).
 *
 * Owns:
 *  - a small uniform buffer (`MaterialUniforms`, std140-friendly)
 *  - one descriptor set bound to set=1 of the geometry pipeline:
 *      - binding 0: uniform buffer (factors)
 *      - bindings 1-5: combined image samplers
 *        (baseColor, normal, metallicRoughness, occlusion, emissive)
 *
 * The descriptor-set *layout* and the *pool* belong to somebody else. Use
 * `Material::create_descriptor_set_layout()` for the first (the geometry pipeline needs
 * it too) and `Material::create_pool()` for the second; `Material::create()` takes its
 * place out of that pool, which grows with the scene.
 */

#pragma once

#include "vulkan_material_pool.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>

namespace gws::renderer::gpu {

class VulkanDevice;
class Texture;

/// std140-aligned uniform block for PBR material factors. 48 bytes;
/// fits comfortably under the 16 KiB minimum guarantee for UBOs.
///
/// emissive_factor.a is repurposed as `alpha_cutoff` for alpha-tested
/// transparency: when > 0, the G-Buffer fragment shader discards pixels
/// whose sampled alpha is below this threshold. 0 means "opaque, no
/// discard" — the previous behaviour.
struct MaterialUniforms {
    glm::vec4 base_color_factor    = glm::vec4(1.0f); // RGB + alpha
    // PBR convention: default = dielectric (non-metal), fully rough. The
    // previous metallic_factor=1.0 default made every untextured primitive
    // a perfect mirror, which is why surfaces looked uniformly reflective
    // even when the user expected "absolutely non-reflective".
    float     metallic_factor      = 0.0f;
    float     roughness_factor     = 1.0f;
    float     occlusion_strength   = 1.0f;
    float     normal_scale         = 1.0f;
    glm::vec4 emissive_factor      = glm::vec4(0.0f); // RGB + alpha_cutoff (a)
    /// UV transform: xy = scale (tiling), zw = offset. Identity by default, so
    /// every material authored before this samples exactly where it used to.
    ///
    /// Terrain has had per-layer tiling since it got materials; ordinary objects
    /// had none at all, so a wall and a floor sharing one brick material could
    /// not repeat it at different densities without duplicating the .mat.
    glm::vec4 uv_transform         = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
    /// Detail maps: x = tiling multiplier, y = albedo strength,
    /// z = normal strength, w unused.
    ///
    /// A tiled texture is sharp at its authored density and mush at arm's
    /// length. A detail map is the same surface at a much higher frequency,
    /// blended on top, so close-up detail exists without authoring the base at
    /// a density the whole terrain cannot afford.
    ///
    /// Both strengths default to 0, which makes the blend an exact identity --
    /// so a material without detail maps is bit-for-bit what it was.
    glm::vec4 detail               = glm::vec4(8.0f, 0.0f, 0.0f, 0.0f);
    /// Parallax: x = depth scale (0 disables); y = near fade in metres (the
    /// surface dithers away nearer than this to the camera; 0: never); z is
    /// reserved; w selects glTF multiplicative textured emission (1) versus
    /// the additive primitive convention (0).
    ///
    /// Depth 0 is an exact bypass, not a scale of zero -- the ray march is
    /// skipped entirely, so a material without a height map costs nothing.
    glm::vec4 parallax             = glm::vec4(0.0f);
    /// The surface model's layer (0.9.2; tools/pbr_brdf.glsl):
    /// x = reflectance -- a dielectric's F0 is 0.16 x^2, so the default 0.5 is
    ///     F0 0.04 (an IOR of 1.5); metals take their F0 from the base colour
    /// y = clearcoat (0 none .. 1), z = the clearcoat's roughness
    /// w = sheen roughness
    /// A clearcoat wins over a sheen when both are set.
    glm::vec4 pbr                  = glm::vec4(0.5f, 0.0f, 0.0f, 0.0f);
    /// rgb = sheen colour (black: no sheen -- cloth, velvet), w = 1: the surface has two
    /// sides, its backs are drawn too (two_sided.h).
    glm::vec4 sheen                = glm::vec4(0.0f);
    /// Light THROUGH the surface (0.9.3): x = transmission (0 .. 1), y = thickness
    /// (object units; 0 thin-walled), z = attenuation distance (m; 0 none),
    /// w = dispersion. A material with transmission is drawn in the transparent pass.
    glm::vec4 transmission         = glm::vec4(0.0f);
    /// rgb = attenuation colour (Beer-Lambert, at the distance above), w = caustics
    /// (0 auto: transmissive surfaces throw them, 1 on: also a mirror, 2 off).
    glm::vec4 attenuation          = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);

    bool two_sided() const { return sheen.w > 0.5f; }

    /// True when the surface throws caustics in sunlight (0.9.3): a transmissive
    /// surface unless turned off, or one turned on (a mirror, polished metal).
    bool casts_caustics() const {
        const int mode = static_cast<int>(attenuation.w + 0.5f);
        return mode == 1 || (mode == 0 && transmission.x > 0.0f);
    }
};
static_assert(sizeof(MaterialUniforms) == 160, "MaterialUniforms layout drift");

class Material {
public:
    Material() = default;
    ~Material();

    Material(const Material&) = delete;
    Material& operator=(const Material&) = delete;

    /// One-shot helper to build the descriptor-set layout used by every
    /// Material instance and by the geometry pipeline. Caller owns the
    /// returned layout (destroy with `vkDestroyDescriptorSetLayout`).
    static VkDescriptorSetLayout create_descriptor_set_layout(VkDevice device);

    /// The pool materials of this layout come from, as many as a scene has. It has to
    /// outlive them.
    static std::unique_ptr<MaterialPool> create_pool(VulkanDevice& device, VkDescriptorSetLayout layout);

    /// Build a material. Any null texture pointer falls back to a default:
    /// if the matching `default_*` (shared, engine-wide — from the
    /// TextureManager) is supplied it is used; otherwise the material mints its
    /// own 1×1 default (white for color/MR/AO, flat-blue normal, black for
    /// emissive). Passing the shared defaults avoids one 1×1 texture + sampler
    /// per material.
    static std::unique_ptr<Material> create(MaterialPool* pool,
                                            const MaterialUniforms& params,
                                            const Texture* base_color,
                                            const Texture* normal,
                                            const Texture* metallic_roughness,
                                            const Texture* occlusion,
                                            const Texture* emissive,
                                            const Texture* default_white  = nullptr,
                                            const Texture* default_normal = nullptr,
                                            const Texture* default_black  = nullptr,
                                            // Appended with defaults so the
                                            // fourteen existing call sites keep
                                            // compiling unchanged; only the
                                            // material cache passes them.
                                            const Texture* detail_albedo  = nullptr,
                                            const Texture* detail_normal  = nullptr,
                                            const Texture* height         = nullptr);

    /// Re-write the 8 image-sampler bindings from the textures this material
    /// currently references. Call after a bound texture was hot-reloaded in
    /// place (its `view()` changed but the object identity did not). The caller
    /// must ensure the GPU is idle. No-op if the material bound only defaults.
    void rewrite_textures();

    /// Other numbers, and other pictures where one is given (8, in binding order; null: as before),
    /// from the next bind() on. Pictures on their way still use what it had: it comes back, to be
    /// kept until they are done. Null: there is no memory, and nothing has changed.
    std::unique_ptr<Material> change(const MaterialUniforms& params, const Texture* const pictures[8]);

    /// Bind this material's descriptor set. The pipeline layout must have
    /// been built with the same layout returned by `create_descriptor_set_layout`.
    void bind(VkCommandBuffer cmd, VkPipelineLayout pipeline_layout, uint32_t set_index) const;

    /// The 8 textures this material references (base, normal, MR, AO, emissive,
    /// detail albedo, detail normal, height), in binding order. Entries may point at
    /// shared defaults. For hot-reload dependency checks.
    const Texture* const* bound_textures() const { return tex_; }

    VkDescriptorSet descriptor_set() const { return place_.set; }

    /// CPU-side copy of the PBR factors this material was built with.
    /// Used by the RT reflection pass to shade hit points (which can't
    /// read the GPU UBO conveniently in a ray query).
    const MaterialUniforms& params() const { return params_; }

private:
    static constexpr uint32_t kPictures = 8;   // bindings 1 to 8
    MaterialPool*       pool_ = nullptr;       // not its own
    MaterialPool::Place place_;
    MaterialUniforms    params_{};

    // Default fallback textures owned by the material when the caller
    // didn't supply one AND no shared default was provided. We keep them on
    // the material so the descriptor set's image-sampler bindings stay live.
    std::unique_ptr<Texture> fallback_white_;
    std::unique_ptr<Texture> fallback_normal_;
    std::unique_ptr<Texture> fallback_black_;

    // Resolved textures bound to slots 1..8, in the order of bound_textures().
    // Non-owning — may point at supplied textures, shared defaults, or the
    // fallbacks above. Used by rewrite_textures()/bound_textures().
    const Texture* tex_[kPictures] = {};
};

} // namespace gws::renderer::gpu
