/**
 * @file vulkan_terrain_material.h
 * @brief Per-layer PBR material for the terrain splat pipeline.
 *
 * WHY THIS IS NOT `Material`. The scene material is six bindings: a UBO and five
 * samplers. Terrain needs a splat map plus THREE maps for each of four layers —
 * fourteen bindings — and there is no way to fold that into five samplers. The
 * alternatives were both worse:
 *
 *   - Widen the shared layout to fourteen. The scene pipeline, the transparent
 *     pass and the shadow caster all build against it, so every ordinary
 *     material in the project would carry eight sampler descriptors it never
 *     uses, and the descriptor pool would size for the worst case everywhere.
 *
 *   - Keep reinterpreting the five slots. That is what the previous terrain did
 *     ([splat, 4×albedo]), and it is exactly why a terrain layer could not have
 *     surface relief and why every terrain in the engine had roughness 0.95.
 *
 * So terrain owns its own layout, its own pool and its own pipeline layout. The
 * cost is one more descriptor-set layout to keep in step with one more shader;
 * the benefit is that neither side constrains the other.
 *
 * THE SHADOW AND RAY-TRACING PROBLEM. Terrain draws also reach the shadow caster
 * (which binds a material at set 0 to alpha-test) and the RT instance buffer
 * (which reads `Material::params()` to shade hit points). Neither can consume a
 * fourteen-binding set. Rather than teach both about terrain, a terrain draw
 * carries a small ORDINARY `Material` alongside this one — see
 * `DrawItem::terrain_material`. That also fixes a latent bug: the RT pass used
 * to read a terrain material's `base_color_factor`, which for terrain held four
 * per-layer TILING numbers, so terrain reflections were shaded with a colour
 * made of the numbers 16, 16, 16, 16.
 */

#pragma once

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <memory>

namespace gws::renderer::gpu {

class VulkanDevice;
class Texture;

/// Blendable terrain layers. Four because the splat map is RGBA and each channel
/// is one layer's weight; going beyond four means a second splat texture, which
/// is a different feature.
inline constexpr int kTerrainMaterialLayers = 8;   // 4 before 0.9.23

/// std140-compatible uniform block for terrain surface parameters.
///
/// Everything is vec4-shaped on purpose: std140 pads a `float[4]` to a 16-byte
/// stride, so an array of floats costs exactly as much as an array of vec4s
/// while hiding three quarters of itself as invisible padding. Packing four
/// related values into each vec4 makes the same bytes readable from both sides.
struct TerrainMaterialUniforms {
    /// Per-layer UV tiling — how many times layer i repeats across the terrain.
    /// x = layer 0 … w = layer 3.
    std::array<glm::vec4, 2> tiling{glm::vec4(16.0f), glm::vec4(16.0f)};   // [0] layers 0-3, [1] 4-7

    /// Per-layer base colour, multiplying that layer's albedo texture.
    std::array<glm::vec4, kTerrainMaterialLayers> tint{
        glm::vec4(1.0f), glm::vec4(1.0f), glm::vec4(1.0f), glm::vec4(1.0f),
        glm::vec4(1.0f), glm::vec4(1.0f), glm::vec4(1.0f), glm::vec4(1.0f)};

    /// Per-layer (metallic, roughness, normal_scale, occlusion).
    /// Defaults are dielectric and fully rough — bare ground, not wet stone.
    std::array<glm::vec4, kTerrainMaterialLayers> mrno{
        glm::vec4(0.0f, 1.0f, 1.0f, 1.0f), glm::vec4(0.0f, 1.0f, 1.0f, 1.0f),
        glm::vec4(0.0f, 1.0f, 1.0f, 1.0f), glm::vec4(0.0f, 1.0f, 1.0f, 1.0f),
        glm::vec4(0.0f, 1.0f, 1.0f, 1.0f), glm::vec4(0.0f, 1.0f, 1.0f, 1.0f),
        glm::vec4(0.0f, 1.0f, 1.0f, 1.0f), glm::vec4(0.0f, 1.0f, 1.0f, 1.0f)};

    /// Triplanar projection: x = on/off, y = blend sharpness, z = terrain world
    /// size, w unused.
    ///
    /// A heightfield is UV-mapped from directly above, so the steeper a slope
    /// gets the further its texture is stretched -- a cliff face is a smear of
    /// the few texels the top-down projection gave it. Triplanar samples the
    /// same texture down all three world axes and blends by the normal, which
    /// costs three samples where the blend is active and none of the stretch.
    ///
    /// The world size is here because the tiling numbers are "repeats across
    /// the whole terrain" while triplanar needs a world-space frequency; the
    /// shader divides one by the other rather than needing a second set of
    /// authored numbers that could disagree.
    glm::vec4 triplanar{0.0f, 4.0f, 100.0f, 0.0f};   // w (0.9.4): the tiling's variation, 0..1

    /// Editing overlay (0.9.23), drawn over the ground's colour: x = which
    /// (bit 1 slope, bit 2 height lines, 0 off), y = metres between height
    /// lines (every fifth is drawn bolder), z = the slope in degrees that shows
    /// fully red (half of it is green, between is yellow), w unused. Off in a
    /// game; the editor sets it while a terrain tool asks for it.
    glm::vec4 overlay{0.0f, 2.0f, 35.0f, 0.0f};
};
static_assert(sizeof(TerrainMaterialUniforms) == 320, "TerrainMaterialUniforms layout drift");

/// Textures for one terrain layer. A null slot binds the engine default for
/// that map — shared white for albedo and metal/rough, flat blue for normal —
/// which is the identity in each case, so "this layer has no normal map" costs
/// nothing and needs no shader branch.
struct TerrainLayerTextures {
    const Texture* albedo             = nullptr;
    const Texture* normal             = nullptr;
    const Texture* metallic_roughness = nullptr;
};

class TerrainMaterial {
public:
    TerrainMaterial() = default;
    ~TerrainMaterial();

    TerrainMaterial(const TerrainMaterial&)            = delete;
    TerrainMaterial& operator=(const TerrainMaterial&) = delete;
    TerrainMaterial(TerrainMaterial&&) noexcept;
    TerrainMaterial& operator=(TerrainMaterial&&) noexcept;

    /// Descriptor-set layout used by every TerrainMaterial and by the terrain
    /// pipeline. Fourteen bindings: UBO, splat map, then 4 albedo, 4 normal and
    /// 4 metal/rough samplers. Caller owns the result.
    static VkDescriptorSetLayout create_descriptor_set_layout(VkDevice device);

    /// Pool sized for `max_materials` terrain materials. Terrain materials are
    /// far rarer than scene materials (one per terrain entity, not one per
    /// object), but each consumes thirteen image descriptors — so this pool is
    /// deliberately separate from the scene one rather than sharing a budget
    /// where one terrain costs as much as thirteen objects.
    static VkDescriptorPool create_descriptor_pool(VkDevice device, uint32_t max_materials);

    /// Build a terrain material. `splat` is required — without per-texel weights
    /// there is nothing to blend, and defaulting it to white would silently make
    /// every layer fully present everywhere.
    static std::unique_ptr<TerrainMaterial> create(
        VulkanDevice* device,
        VkDescriptorSetLayout layout,
        VkDescriptorPool pool,
        const TerrainMaterialUniforms& params,
        const Texture* splat,
        const Texture* splat2,   // layers 4-7 (0.9.23)
        const std::array<TerrainLayerTextures, kTerrainMaterialLayers>& layers,
        const Texture* default_white,
        const Texture* default_normal);

    /// Overwrite the uniform block without rebuilding the descriptor set.
    ///
    /// This is what makes tuning a terrain layer's roughness cheap: only the
    /// TEXTURES decide the descriptor set, so changing a factor is a 144-byte
    /// memcpy into a host-coherent buffer rather than a new allocation. Safe to
    /// call while frames are in flight — the buffer is coherent and the worst
    /// case is one frame rendering with the new value a frame early.
    void update_uniforms(const TerrainMaterialUniforms& params);

    /// Re-write the fourteen bindings from the textures this material currently
    /// references. Call after one of them was hot-reloaded in place (its view()
    /// changed but its identity did not). The caller must ensure the GPU is idle.
    void rewrite_textures();

    void bind(VkCommandBuffer cmd, VkPipelineLayout pipeline_layout, uint32_t set_index) const;

    VkDescriptorSet descriptor_set() const { return descriptor_set_; }
    const TerrainMaterialUniforms& params() const { return params_; }

private:
    VulkanDevice*    device_         = nullptr;
    VkDescriptorPool pool_           = VK_NULL_HANDLE;  // not owned
    VkDescriptorSet  descriptor_set_ = VK_NULL_HANDLE;
    VkBuffer         ubo_            = VK_NULL_HANDLE;
    VkDeviceMemory   ubo_memory_     = VK_NULL_HANDLE;
    void*            ubo_mapped_     = nullptr;   // persistently mapped, host-coherent
    TerrainMaterialUniforms params_{};

    /// Resolved textures for bindings 1..13, in binding order:
    /// [0] splat, [1..4] albedo, [5..8] normal, [9..12] metal/rough.
    /// Non-owning — they point at the caller's textures or shared defaults.
    static constexpr int kBindingCount = 2 + kTerrainMaterialLayers * 3;   // two splats + 3 maps a layer
    const Texture* tex_[kBindingCount] = {};

    void destroy();
};

}  // namespace gws::renderer::gpu
