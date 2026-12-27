/**
 * @file vulkan_shadow_map.h
 * @brief Vulkan implementation of shadow mapping for deferred rendering
 * 
 * Supports cascaded shadow mapping for directional lights and standard shadow mapping
 * for point and spot lights.
 */

#pragma once

#include "gpu_memory.h"

#include <vulkan/vulkan.h>
#include <array>
#include <vector>
#include <memory>
#include <cstdint>
#include <glm/glm.hpp>

namespace gws::renderer::gpu {

class VulkanDevice;
class VulkanShaderRegistry;
struct DrawItem;
class GpuInstances;

/**
 * @enum ShadowMapType
 * @brief Type of shadow mapping
 */
enum class ShadowMapType {
    Cascaded2D,    // Cascaded shadow maps for directional lights
    Cubemap,       // Cubemap for point lights
    Standard2D,    // Standard 2D shadow map for spot lights
};

/// Which LOD tier the shadow pass draws, given the tier the G-buffer chose for
/// the same submesh at the same distance.
///
/// Ordinary meshes drop one tier. A shadow silhouette tolerates far less detail
/// than a shaded surface, so this is a deliberate and worthwhile saving.
///
/// TERRAIN MUST NOT. A terrain LOD tier is not a decimated copy of the same
/// shape -- it is a DIFFERENT HEIGHTFIELD, with peaks cut off and hollows
/// filled in (scene/terrain_tree.h: every piece samples the heightmap at its own
/// step). Rendering a coarser tier into the
/// shadow map records depth for a surface that is not the surface being shaded,
/// and the depth comparison is then against the wrong height: false shadow
/// wherever the coarse tier rises above the fine one, light leaking wherever it
/// falls below. That reads as shadows sitting in the wrong place on terrain.
///
/// The bias itself predates terrain LOD by months and was harmless while every
/// terrain chunk had exactly one tier -- draw_submesh clamped the +1 away. It
/// only became a bug when terrain gained tiers.
///
/// NOR MAY THE ENGINE'S PRIMITIVES (Mesh::lod_error_bounded), which had one
/// tier until they gained LODs too. Their tiers switch in exactly where the
/// change reaches half a pixel on screen, so one tier coarser is past that: a
/// near sphere's shadow became a visible 16-gon. Their lower tiers also enclose
/// the surface, so a coarser caster would sit in front of the surface it
/// shadows. Drawing the G-buffer's tier never costs more than before -- they
/// used to cast LOD 0 at every distance.
inline size_t shadow_lod_for(size_t gbuffer_lod, bool same_tier) {
    return same_tier ? gbuffer_lod : gbuffer_lod + 1;
}

/**
 * @struct ShadowMapConfig
 * @brief Configuration for shadow map
 */
struct ShadowMapConfig {
    ShadowMapType type = ShadowMapType::Cascaded2D;
    uint32_t width = 2048;
    uint32_t height = 2048;
    uint32_t cascade_count = 3;      // For cascaded shadow maps
    float cascade_split_lambda = 0.95f;
    bool use_pcf = true;            // Percentage-closer filtering
    uint32_t pcf_samples = 9;       // 3x3 PCF

    /// Material descriptor-set layout (same one passed to the G-Buffer scene
    /// pipeline). Caster pipeline binds this at set=0 so its alpha-test
    /// fragment shader can sample the albedo texture and read the per-material
    /// alpha_cutoff (packed into emissive_factor.a). Pass VK_NULL_HANDLE to
    /// fall back to a pure depth-only caster (Cutout / Blend objects will
    /// then cast solid shadows).
    VkDescriptorSetLayout material_set_layout = VK_NULL_HANDLE;
};

/**
 * @class VulkanShadowMap
 * @brief Vulkan shadow map implementation
 */
class VulkanShadowMap {
public:
    VulkanShadowMap() = default;
    ~VulkanShadowMap();
    
    // Deleted copy operations
    VulkanShadowMap(const VulkanShadowMap&) = delete;
    VulkanShadowMap& operator=(const VulkanShadowMap&) = delete;
    
    // Allow move operations
    VulkanShadowMap(VulkanShadowMap&&) = default;
    VulkanShadowMap& operator=(VulkanShadowMap&&) = default;
    
    /**
     * @brief Create shadow map
     * @param device Vulkan device
     * @param config Shadow map configuration
     * @return Unique pointer to shadow map
     */
    static std::unique_ptr<VulkanShadowMap> create(VulkanDevice* device, 
                                                   const ShadowMapConfig& config);
    
    /**
     * @brief Begin shadow pass for directional light
     */
    void begin_directional_pass(VkCommandBuffer cmd, uint32_t cascade_index);
    
    /// What a pass that draws with these pipelines waits for. It has to be the same in all of
    /// them (the lamps have a pass of their own), so it is what any of them needs.
    static std::array<VkSubpassDependency, 2> pass_dependencies();

    /// A second picture for each cascade: what stands still. What moves is drawn over a copy
    /// of it, instead of drawing everything again. Made when it is first asked for (as large
    /// as the map itself); false: no memory for it.
    bool keep_still();
    /// Draw what stands still in `cascade_index`. Close it with end_pass().
    void begin_still_pass(VkCommandBuffer cmd, uint32_t cascade_index);
    /// Puts the kept picture into the map. The pass is open afterwards, for what moves.
    void begin_pass_over_still(VkCommandBuffer cmd, uint32_t cascade_index);

    /**
     * @brief End shadow pass
     */
    void end_pass(VkCommandBuffer cmd);
    
    /**
     * @brief Begin cubemap shadow pass for point light
     */
    void begin_cubemap_pass(VkCommandBuffer cmd, uint32_t face_index);
    
    /**
     * @brief Begin spot light shadow pass
     */
    void begin_spot_pass(VkCommandBuffer cmd);

    /**
     * @brief Iterate the supplied draw list with the depth-only pipeline,
     *        binding each item's mesh and pushing its MVP. Caller must have
     *        already called `begin_directional_pass` (or similar).
     *
     * Shadow stage uses one LOD coarser than the camera selection (an LOD
     * "bias" of +1) since shadow detail loss is much less visible than
     * primary-view detail loss. `light_position` drives the distance
     * heuristic (pass the camera position for now if you don't track a
     * separate shadow caster origin).
     */
    void draw_items(VkCommandBuffer cmd,
                    const glm::mat4& view,
                    const glm::mat4& proj,
                    const glm::vec3& light_position,
                    const DrawItem* draws,
                    size_t draw_count,
                    uint32_t* out_draw_calls = nullptr,
                    uint32_t* out_triangles  = nullptr,
                    const VkRect2D* area     = nullptr);   // the part of the picture to draw into; null: all of it

    /// GPU-culled instances (vulkan_gpu_instances.h). enable once with the
    /// instances' draw-set layout; false means the pipeline is unavailable
    /// and the caller should keep drawing those objects through draw_items.
    /// draw_gpu_instances runs inside the shadow pass.
    bool enable_gpu_instances(VkDescriptorSetLayout draw_set_layout);
    /// `view`: the list of GpuInstances::record_cull that belongs to this map (1: the first).
    void draw_gpu_instances(VkCommandBuffer cmd, const GpuInstances& gi, const glm::mat4& light_view_proj, uint32_t view = 1);

    /**
     * @brief Get shadow map view for sampling
     */
    VkImageView get_shadow_view() const { return shadow_view_; }
    
    /**
     * @brief Get shadow map sampler
     */
    VkSampler get_shadow_sampler() const { return shadow_sampler_; }
    
    /**
     * @brief Get render pass handle
     */
    VkRenderPass get_render_pass() const { return render_pass_; }
    
    /**
     * @brief Get light view-projection matrix for cascade
     */
    glm::mat4 get_light_vp_matrix(uint32_t cascade_index) const;
    
    /**
     * @brief Update cascade splits
     */
    void update_cascade_splits(const std::vector<float>& splits);
    
    /**
     * @brief Get width
     */
    uint32_t get_width() const { return config_.width; }
    
    /**
     * @brief Get height
     */
    uint32_t get_height() const { return config_.height; }

private:
    VulkanDevice* device_ = nullptr;
    ShadowMapConfig config_;
    
    // Shadow depth image
    VkImage shadow_image_ = VK_NULL_HANDLE;
    VkImageView shadow_view_ = VK_NULL_HANDLE;       // sampled: 2D_ARRAY over every layer
    std::vector<VkImageView> attachment_views_;      // rendered into: one 2D view a layer
    GpuMemory shadow_memory_ = VK_NULL_HANDLE;
    VkSampler shadow_sampler_ = VK_NULL_HANDLE;
    
    // Render pass and framebuffer
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> framebuffers_;        // one a layer

    // What stands still (keep_still)
    VkImage                    still_image_  = VK_NULL_HANDLE;
    GpuMemory             still_memory_ = VK_NULL_HANDLE;
    VkRenderPass               still_pass_   = VK_NULL_HANDLE;   // leaves it ready to be copied
    VkRenderPass               over_pass_    = VK_NULL_HANDLE;   // begins with what was copied
    std::vector<VkImageView>   still_views_;
    std::vector<VkFramebuffer> still_framebuffers_;
    bool                       still_failed_ = false;
    void drop_still();
    void begin_pass(VkCommandBuffer cmd, VkRenderPass pass, VkFramebuffer framebuffer);
    VkRenderPass make_pass(VkAttachmentLoadOp load, VkImageLayout from, VkImageLayout to);
    void make_framebuffers(VkImage image, VkRenderPass pass, std::vector<VkImageView>& views, std::vector<VkFramebuffer>& framebuffers);
    
    // Cascade data
    std::vector<glm::mat4> cascade_view_matrices_;
    std::vector<glm::mat4> cascade_proj_matrices_;
    std::vector<float> cascade_splits_;

    // Depth-only caster pipeline. Reuses the SceneVertex layout, binds no
    // descriptor sets, and pushes a single mat4 (light-space MVP).
    std::unique_ptr<VulkanShaderRegistry> shader_registry_;
    VkPipeline       caster_pipeline_         = VK_NULL_HANDLE;   // alpha-tested casters (a fragment shader that discards)
    /// Opaque casters: no fragment shader at all. Every caster used to run the
    /// alpha-test shader, opaque ones included -- 13.4 M pixel shader runs a
    /// frame for nothing, and a shader that can discard also keeps the GPU from
    /// testing depth before it.
    VkPipeline       caster_depth_pipeline_   = VK_NULL_HANDLE;
    VkPipelineLayout caster_pipeline_layout_  = VK_NULL_HANDLE;
    VkShaderModule   caster_frag_module_      = VK_NULL_HANDLE;
    std::shared_ptr<void> caster_frag_keepalive_;
    VkPipeline       gpu_caster_pipeline_     = VK_NULL_HANDLE;
    VkPipeline       gpu_depth_pipeline_      = VK_NULL_HANDLE;   // GPU instances, opaque materials
    VkPipeline       gpu_voxel_pipeline_      = VK_NULL_HANDLE;   // voxel bricks (Bucket::voxel)
    std::shared_ptr<void> gpu_voxel_keepalive_[2];
    VkPipelineLayout gpu_caster_layout_       = VK_NULL_HANDLE;
    std::shared_ptr<void> gpu_caster_vert_keepalive_;
    bool             gpu_caster_failed_       = false;
    VkPipeline build_caster(VkShaderModule vert, VkShaderModule frag, VkPipelineLayout layout, bool shape_only = false);

    // Helper functions
    void create_shadow_image();
    void create_shadow_sampler();
    void create_render_pass();
    void create_framebuffer();
    void create_cascade_matrices();
    void create_caster_pipeline();
    void cleanup();
};

} // namespace gws::renderer::gpu
