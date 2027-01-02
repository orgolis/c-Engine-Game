/**
 * @file vulkan_transparent_pass.h
 * @brief Forward-shaded transparent pass with Weighted-Blended Order-
 *        Independent Transparency (McGuire-Bavoil 2013).
 *
 * Two internal sub-passes:
 *
 * 1. **Accumulation** — geometry rasterised into two extra render targets
 *    (accum RGBA16F + revealage R16F) using additive / multiplicative blend
 *    states. Reads the G-Buffer depth as a read-only attachment so opaque
 *    geometry still occludes transparent fragments. Order of submission
 *    does NOT matter — the weight function (depth-driven) handles
 *    compositing.
 *
 * 2. **Composite** — full-screen pass that samples accum + revealage and
 *    blends the weighted average over the lit HDR target.
 *
 * Caller (typically VulkanRenderGraph) is expected to invoke `execute`
 * inside a frame's command buffer. The caller no longer needs to sort —
 * the pass is order-independent — but pre-sorting back-to-front is still
 * harmless and slightly improves quality for non-intersecting content.
 */
#pragma once

#include "gpu_memory.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <memory>
#include <vector>
#include <cstdint>

namespace gws::renderer::gpu {

class VulkanDevice;
class VulkanShaderRegistry;
struct DrawItem;
struct CameraData;

class VulkanTransparentPass {
public:
    /// @param device           Vulkan device.
    /// @param hdr_color_view   The HDR colour image view from VulkanLightingPass.
    /// @param hdr_format       Format of that HDR image (R16G16B16A16_SFLOAT today).
    /// @param depth_view       The G-Buffer's depth image view.
    /// @param depth_format     Depth format (D32_SFLOAT today).
    /// @param width / height   Render extent.
    /// @param material_layout  Same descriptor-set layout used by the G-Buffer
    ///                         scene pipeline so existing Material instances
    ///                         can be re-bound here at set=1.
    static std::unique_ptr<VulkanTransparentPass> create(
        VulkanDevice* device,
        VkImageView   hdr_color_view,
        VkFormat      hdr_format,
        VkImageView   depth_view,
        VkFormat      depth_format,
        uint32_t      width,
        uint32_t      height,
        VkDescriptorSetLayout material_layout);

    VulkanTransparentPass() = default;
    ~VulkanTransparentPass();

    VulkanTransparentPass(const VulkanTransparentPass&) = delete;
    VulkanTransparentPass& operator=(const VulkanTransparentPass&) = delete;

    /// Begin the render pass, bind the pipeline, draw every item in `items`
    /// in iteration order (the caller is responsible for sorting), end the
    /// render pass. `items` is expected to contain *only* transparent
    /// (alpha-blend) draws.
    void execute(VkCommandBuffer cmd,
                 const std::vector<DrawItem>& items,
                 const CameraData& camera);

    /// Set the per-frame ambient term. The directional/point lights are
    /// pulled from the shared lighting SSBO bound via set_lighting_resources.
    void set_ambient(const glm::vec3& color, float intensity);
    /// The eye is in water with its surface at `level` and 1/clarity `per_clarity` (0: it is not):
    /// sun and sky reach a surface dimmed by the water above it.
    void set_dive(float level, float per_clarity) { dive_ = glm::vec2(level, per_clarity); }

    /// Wire up the shared resources from VulkanLightingPass so the forward
    /// shader can compute PBR + receive shadows from the same light list
    /// the deferred shader uses. Call once after both passes are created.
    /// Passing VK_NULL_HANDLE for any view falls back to a dummy texture
    /// (the lighting pass owns the dummies).
    void set_lighting_resources(VkBuffer    light_buffer,
                                uint32_t    max_lights,
                                VkImageView directional_shadow_view,
                                VkSampler   directional_shadow_sampler,
                                VkImageLayout directional_shadow_layout,  // the real map and the dummy differ
                                VkImageView point_shadow_view,
                                VkSampler   point_shadow_sampler,
                                VkImageLayout point_shadow_layout);

    /// Bind the IBL textures baked by VulkanEnvironmentMap::bake_ibl. Same
    /// data the deferred lighting pass uses. Pass VK_NULL_HANDLE for any
    /// view to disable IBL — the forward shader then uses the legacy
    /// constant-ambient term only.
    void set_ibl_textures(VkImageView irradiance_view, VkSampler irradiance_sampler,
                          VkImageView prefilter_view,  VkSampler prefilter_sampler,
                          VkImageView brdf_lut_view,   VkSampler brdf_lut_sampler,
                          uint32_t prefilter_mips);

    /// Blend factor between the constant ambient and the IBL ambient.
    /// 0 = constant only, 1 = IBL only. Default 1.
    void set_ibl_intensity(float intensity) { ibl_intensity_ = intensity; }

    /// Recreate the framebuffer for a new HDR view / depth view at new
    /// extents. The render pass is reusable across resizes; only the
    /// framebuffer and stored dimensions change.
    void resize(VkImageView hdr_color_view,
                VkImageView depth_view,
                uint32_t width, uint32_t height);

    /// The targets (33 bytes for each pixel of the scene: 65 MB at 1920 x 1080) are as
    /// large as the scene only while it has something see-through, and for some 20 seconds
    /// after; else one texel stands in for each. Once a frame before this pass is recorded; it
    /// waits for the card when that changes.
    void make_room(bool any);

    /// The image the lit scene is in (VulkanLightingPass::get_output_image). A
    /// transmissive surface (0.9.3) refracts a copy of it taken at the start of this
    /// pass, mip-mapped so a rough one sees it blurred. Call after create and after
    /// every resize; without it, transmissive surfaces see nothing behind them.
    void set_scene_source(VkImage hdr_image) { scene_source_ = hdr_image; }

    /// The volumetric fog's integrated volume (VulkanFroxelFogPass::integrated_view, GENERAL
    /// layout) and its sampler (0.9.3): a transparent surface drawn after the fog fogs
    /// itself. Binding 10; call once after create.
    void set_fog(VkImageView integrated, VkSampler sampler);
    /// The fog's far distance this frame (VulkanFroxelFogPass::far_distance), or 0 when the
    /// fog does not run.
    void set_fog_far(float far_distance) { fog_far_ = far_distance; }

private:
    bool initialize(VulkanDevice* device,
                    VkImageView hdr_color_view, VkFormat hdr_format,
                    VkImageView depth_view,     VkFormat depth_format,
                    uint32_t width, uint32_t height,
                    VkDescriptorSetLayout material_layout);

    bool create_light_env_resources();
    bool create_wboit_targets();
    bool create_composite_resources(VkImageView hdr_color_view, VkFormat hdr_format);
    void upload_light_env(VkCommandBuffer cmd, const glm::vec3& camera_position);
    void destroy_wboit_targets();
    void destroy();
    // The scene behind transmissive surfaces (0.9.3).
    bool create_scene_copy();
    void destroy_scene_copy();
    void write_scene_descriptors();
    void copy_scene(VkCommandBuffer cmd);
    // The backs of transmissive volumes (0.9.3): where a refracted eye ray leaves.
    bool create_back_targets();
    void destroy_back_targets();
    bool create_back_pipeline(VkShaderModule vert);
    void draw_backs(VkCommandBuffer cmd, const std::vector<DrawItem>& items, const glm::mat4& view_proj);

    VulkanDevice* device_ = nullptr;
    std::unique_ptr<VulkanShaderRegistry> shader_registry_;

    // ---- Accumulation sub-pass (geometry) ----------------------------
    VkRenderPass     accum_render_pass_      = VK_NULL_HANDLE;
    VkFramebuffer    accum_framebuffer_      = VK_NULL_HANDLE;
    VkPipeline       accum_pipeline_         = VK_NULL_HANDLE;
    /// The same with depth clamping, for DrawItem::no_near_clip (the glass of a sight held
    /// up to the eye). Null where the device cannot; then it is cut off at the near plane.
    VkPipeline       accum_pipeline_clamp_   = VK_NULL_HANDLE;
    VkPipelineLayout accum_pipeline_layout_  = VK_NULL_HANDLE;

    // Two extra render targets owned by the pass.
    VkImage        accum_image_     = VK_NULL_HANDLE;
    VkImageView    accum_view_      = VK_NULL_HANDLE;
    GpuMemory      accum_memory_    = VK_NULL_HANDLE;
    VkImage        reveal_image_    = VK_NULL_HANDLE;
    VkImageView    reveal_view_     = VK_NULL_HANDLE;
    GpuMemory      reveal_memory_   = VK_NULL_HANDLE;

    // ---- Composite sub-pass (full-screen over HDR) -------------------
    VkRenderPass          composite_render_pass_     = VK_NULL_HANDLE;
    VkFramebuffer         composite_framebuffer_     = VK_NULL_HANDLE;
    VkPipeline            composite_pipeline_        = VK_NULL_HANDLE;
    VkPipelineLayout      composite_pipeline_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout composite_set_layout_      = VK_NULL_HANDLE;
    VkDescriptorPool      composite_pool_            = VK_NULL_HANDLE;
    VkDescriptorSet       composite_set_             = VK_NULL_HANDLE;
    VkSampler             composite_sampler_         = VK_NULL_HANDLE;

    // ---- Per-frame lighting env UBO (set=0 of the accum pipeline) ----
    VkBuffer              light_env_buffer_  = VK_NULL_HANDLE;
    GpuMemory        light_env_memory_  = VK_NULL_HANDLE;
    void*                 light_env_mapped_  = nullptr;
    VkDescriptorSetLayout light_env_layout_  = VK_NULL_HANDLE;
    VkDescriptorPool      light_env_pool_    = VK_NULL_HANDLE;
    VkDescriptorSet       light_env_set_     = VK_NULL_HANDLE;

    glm::vec3 ambient_color_     = glm::vec3(1.0f);
    float     ambient_intensity_ = 0.3f;
    glm::vec2 dive_{0.0f};
    uint32_t  ibl_prefilter_mips_ = 0;
    // Match the deferred lighting default — keeps blend-mode and opaque
    // surfaces visually consistent under the same env map.
    float     ibl_intensity_      = 0.4f;

    // ---- The scene behind transmissive surfaces (0.9.3) ----
    VkImage        scene_source_      = VK_NULL_HANDLE;   // the lit HDR image (not owned)
    VkImage        scene_copy_image_  = VK_NULL_HANDLE;   // its copy, with mips
    VkImageView    scene_copy_view_   = VK_NULL_HANDLE;
    GpuMemory      scene_copy_memory_ = VK_NULL_HANDLE;
    uint32_t       scene_copy_mips_   = 1;
    VkFormat       scene_copy_format_ = VK_FORMAT_UNDEFINED;   // the lit image's, where the card can blit into it
    float          fog_far_           = 0.0f;   // 0: no fog over the transparent surfaces
    bool           scene_copy_ready_  = false;            // in SHADER_READ_ONLY at least once
    VkSampler      scene_sampler_     = VK_NULL_HANDLE;   // linear, mip-mapped, clamped
    VkSampler      depth_sampler_     = VK_NULL_HANDLE;   // nearest
    VkImageView    depth_view_        = VK_NULL_HANDLE;   // the G-buffer depth (not owned)
    glm::mat4      view_proj_         = glm::mat4(1.0f);
    VkImage        back_image_        = VK_NULL_HANDLE;   // outward normal + eye distance
    VkImageView    back_view_         = VK_NULL_HANDLE;
    GpuMemory      back_memory_       = VK_NULL_HANDLE;
    VkImage        back_depth_image_  = VK_NULL_HANDLE;   // its own depth: the nearest back face
    VkImageView    back_depth_view_   = VK_NULL_HANDLE;
    GpuMemory      back_depth_memory_ = VK_NULL_HANDLE;
    VkRenderPass   back_render_pass_  = VK_NULL_HANDLE;
    VkFramebuffer  back_framebuffer_  = VK_NULL_HANDLE;
    VkPipeline     back_pipeline_     = VK_NULL_HANDLE;
    VkPipeline     back_pipeline_clamp_ = VK_NULL_HANDLE; // as accum_pipeline_clamp_
    bool           back_ready_        = false;            // in SHADER_READ_ONLY at least once

    VkFormat hdr_format_   = VK_FORMAT_UNDEFINED;
    VkFormat depth_format_ = VK_FORMAT_UNDEFINED;
    // The scene's size, and what the targets have of it (one texel while nothing is see-through).
    VkImageView hdr_view_ = VK_NULL_HANDLE;
    uint32_t scene_w_ = 0, scene_h_ = 0;
    bool     full_ = false;
    uint32_t unused_ = 0;      // frames in a row without a see-through draw
    void remake();
    uint32_t width_  = 0;
    uint32_t height_ = 0;
};

} // namespace gws::renderer::gpu
