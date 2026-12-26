/**
 * @file vulkan_froxel_fog_pass.h
 * @brief Froxel volumetric fog -- three stages (rebuilt for 0.9.3).
 *
 *   1. Scatter (compute): a camera-frustum-aligned 160x90x64 froxel grid;
 *      each froxel gets the medium there (height fog, drifting noise, the scene's
 *      fog volumes) x the light arriving: the sun (filtered shadow, clouds, the
 *      glass and water in its way), every point and spot light from the SAME
 *      light buffer the deferred pass uses (cones, cookies, falloff), the sky.
 *      Temporal: a jittered depth each frame, blended with last frame's volume
 *      reprojected -- smooth, without the slices and blocks.
 *   2. Integrate (compute): per screen column, front-to-back accumulation so
 *      every slice holds the in-scatter + transmittance up to its distance.
 *   3. Composite: fullscreen triangle, one trilinear tap at each pixel's
 *      depth, blended out = inscatter + hdr * transmittance. The transparent
 *      surfaces read the same volume (integrated_view) and fog themselves.
 *
 * Runs after the cloud/shaft composites (nearest medium last), before the
 * Transparent stage.
 */
#pragma once

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <memory>
#include <cstdint>
#include <vector>

namespace gws::renderer::gpu {

class VulkanDevice;
class VulkanGBuffer;

struct FroxelFogConfig {
    // Defaults retuned 2026-07-23: the original density 0.012 + ambient floor
    // ~0.4 washed the whole frame into a flat grey-blue haze. A subtler base
    // (fog should READ as atmosphere, not paint) — crank per-scene as needed.
    float density        = 0.006f;  // base extinction at height_base (per meter)
    float height_base    = 0.0f;    // fog is densest at/below this world Y
    float height_falloff = 0.10f;   // exponential thinning above height_base
    float max_distance   = 150.0f;  // froxel far plane (fog range)
    float anisotropy     = 0.6f;    // HG g for the sun (forward scattering)
    float sun_intensity  = 1.0f;
    float local_intensity = 1.0f;   // point/spot in-scatter scale
    glm::vec3 ambient    = glm::vec3(0.10f, 0.12f, 0.16f);  // the sky's light into the fog
    // 0.9.3
    glm::vec3 albedo     = glm::vec3(1.0f);   // what the fog scatters: its colour (1 = white, grey: dark smoke)
    float back_scatter   = 0.2f;    // share scattered back toward the light (0 forward only)
    float noise          = 0.0f;    // drifting wisps: 0 smooth .. 1 broken up
    float noise_scale    = 8.0f;    // their size (m)
    glm::vec3 wind       = glm::vec3(1.2f, 0.0f, 0.4f);   // how they drift (m/s)
    bool  temporal       = true;    // blend with last frame (smooth; a light that flashes lags a little)
};

/// A fog volume (0.9.3): a box or sphere of its own fog, placed by the scene.
struct FroxelFogVolume {
    glm::vec3 center{0.0f};
    bool      sphere = false;
    glm::mat3 axes{1.0f};          // its rotation (columns: the box's x, y, z)
    glm::vec3 half_size{1.0f};     // half extents (a sphere: its radii)
    glm::vec3 color{1.0f};         // what it scatters
    float     density = 0.05f;     // extinction per metre inside
    glm::vec3 glow{0.0f};          // light of its own (rgb)
    float     edge = 0.3f;         // how soft its boundary is (0 hard .. 1 all fade)
};

class VulkanFroxelFogPass {
public:
    static std::unique_ptr<VulkanFroxelFogPass> create(VulkanDevice* device,
                                                       VulkanGBuffer* g_buffer,
                                                       VkImageView hdr_color_view,
                                                       VkFormat    hdr_format,
                                                       VkImageView shadow_view,
                                                       VkSampler   shadow_sampler,
                                                       VkBuffer    light_buffer,
                                                       uint32_t    width,
                                                       uint32_t    height);
    VulkanFroxelFogPass() = default;
    ~VulkanFroxelFogPass();
    VulkanFroxelFogPass(const VulkanFroxelFogPass&) = delete;
    VulkanFroxelFogPass& operator=(const VulkanFroxelFogPass&) = delete;

    /// Record scatter + integrate + composite.
    void execute(VkCommandBuffer cmd,
                 const glm::mat4& view,
                 const glm::mat4& proj,
                 const glm::vec3& camera_position);
    /// The volumes (21 MB) are as large as the fog needs only while it runs, and for some 20
    /// seconds after; else one cell stands in for each. Once a frame before the fog is
    /// recorded. True when they were made again (it waited for the card): give the readers
    /// the new view.
    bool make_room(bool runs);
    /// In a frame the fog does not run: its volumes into the layout the readers (the
    /// transparent pass) expect, once. Nothing after that.
    void prime(VkCommandBuffer cmd);

    void set_sun(const glm::vec3& direction, const glm::vec3& color) {
        sun_direction_ = direction; sun_color_ = color;
    }
    void set_shadow_matrix(const glm::mat4& m) { shadow_matrix_ = m; }
    void set_light_count(uint32_t n) { light_count_ = n; }
    /// The clouds' top-down sun transmittance (VulkanCloudPass) and where it lies
    /// (centre x, z, half extent, on).
    void set_cloud_shadow(VkImageView view, VkSampler sampler);
    void set_cloud_shadow_params(const glm::vec4& p) { cloud_params_ = p; }
    /// The spot cookie the lighting uses (VulkanLightingPass::set_cookie's).
    void set_cookie(VkImageView view, VkSampler sampler);
    /// The sun through glass and water (VulkanCausticsPass; caustics.glsl bindings 7-12).
    void set_caustics(VkImageView caustic_map, VkImageView caster_depth, VkImageView receiver_depth,
                      VkImageView screen, VkImageView caster_tint, VkSampler sampler,
                      VkBuffer ubo, VkDeviceSize ubo_range);
    /// This frame's fog volumes (at most 16 are used).
    void set_volumes(const std::vector<FroxelFogVolume>& v) { volumes_ = v; }

    FroxelFogConfig& mutable_config() { return config_; }
    const FroxelFogConfig& config() const { return config_; }
    void set_enabled(bool e) { if (e != enabled_) history_valid_ = false; enabled_ = e; }
    /// Start the temporal blend over (the pass did not run last frame, or another scene).
    void reset_history() { history_valid_ = false; }
    bool is_enabled() const { return enabled_; }
    /// The integrated volume (rgb in-scatter, a transmittance; GENERAL layout) and its
    /// sampler, for a surface drawn after the fog to fog itself.
    VkImageView integrated_view() const { return integrated_view_; }
    VkSampler   volume_sampler() const { return volume_sampler_; }
    float       far_distance() const { return config_.max_distance; }

    /// Follow a resized scene (F1): the froxel volumes are fixed-size; the
    /// composite framebuffer over the lighting pass's new HDR view and the
    /// G-buffer depth binding are rebuilt. The caller has waited for the
    /// device to go idle.
    void resize(VkImageView hdr_color_view, uint32_t width, uint32_t height);

private:
    bool initialize(VulkanDevice* device, VulkanGBuffer* g_buffer,
                    VkImageView hdr_color_view, VkFormat hdr_format,
                    VkImageView shadow_view, VkSampler shadow_sampler,
                    VkBuffer light_buffer, uint32_t width, uint32_t height);
    bool create_volume(VkImage& img, VkDeviceMemory& mem, VkImageView& view);
    bool create_volumes(bool full);
    void destroy_volumes();
    void write_volumes();
    bool     full_ = false;     // the volumes are at their size
    uint32_t idle_frames_ = 0;  // in a row without fog
    bool create_dummy();
    void write_image(int set_pair, uint32_t binding, VkImageView view, VkSampler sampler, VkImageLayout layout);
    void destroy();

    VulkanDevice*  device_   = nullptr;
    VulkanGBuffer* g_buffer_ = nullptr;
    uint32_t width_  = 0;
    uint32_t height_ = 0;
    bool enabled_    = true;
    bool volumes_initialized_ = false;   // UNDEFINED->GENERAL done?
    FroxelFogConfig config_{};
    std::vector<FroxelFogVolume> volumes_;

    glm::vec3 sun_direction_ = glm::vec3(0.3f, -1.0f, 0.2f);
    glm::vec3 sun_color_     = glm::vec3(1.0f, 0.95f, 0.85f);
    glm::mat4 shadow_matrix_ = glm::mat4(1.0f);
    uint32_t  light_count_   = 0;
    glm::vec4 cloud_params_  = glm::vec4(0.0f);

    // The history.
    uint32_t  frame_ = 0;
    bool      history_valid_ = false;
    glm::mat4 prev_view_proj_ = glm::mat4(1.0f);
    glm::vec3 prev_camera_ = glm::vec3(0.0f);

    VkSampler gbuffer_sampler_ = VK_NULL_HANDLE;   // nearest (depth)
    VkSampler volume_sampler_  = VK_NULL_HANDLE;   // trilinear (integrated, history)

    VkBuffer       ubo_        = VK_NULL_HANDLE;
    VkDeviceMemory ubo_memory_ = VK_NULL_HANDLE;

    // 3D volumes (rgba16f, kept in GENERAL layout): two scatter (this frame's and the
    // history, alternating) and the integrated one.
    VkImage        scatter_image_[2]  = {};
    VkDeviceMemory scatter_memory_[2] = {};
    VkImageView    scatter_view_[2]   = {};
    VkImage        integrated_image_  = VK_NULL_HANDLE;
    VkDeviceMemory integrated_memory_ = VK_NULL_HANDLE;
    VkImageView    integrated_view_   = VK_NULL_HANDLE;

    // A 1x1 white image: the cloud shadow and the cookie until real ones are bound.
    VkImage        dummy_image_  = VK_NULL_HANDLE;
    VkDeviceMemory dummy_memory_ = VK_NULL_HANDLE;
    VkImageView    dummy_view_   = VK_NULL_HANDLE;
    bool           dummy_ready_  = false;

    // Compute: scatter + integrate, one set each per parity (which scatter volume is
    // written this frame).
    VkDescriptorSetLayout scatter_dsl_        = VK_NULL_HANDLE;
    VkDescriptorSet       scatter_set_[2]     = {};
    VkPipelineLayout      scatter_layout_     = VK_NULL_HANDLE;
    VkPipeline            scatter_pipeline_   = VK_NULL_HANDLE;
    VkDescriptorSetLayout integrate_dsl_      = VK_NULL_HANDLE;
    VkDescriptorSet       integrate_set_[2]   = {};
    VkPipelineLayout      integrate_layout_   = VK_NULL_HANDLE;
    VkPipeline            integrate_pipeline_ = VK_NULL_HANDLE;
    // Composite.
    VkRenderPass          composite_render_pass_ = VK_NULL_HANDLE;
    VkFramebuffer         composite_framebuffer_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout composite_dsl_         = VK_NULL_HANDLE;
    VkDescriptorSet       composite_set_         = VK_NULL_HANDLE;
    VkPipelineLayout      composite_layout_      = VK_NULL_HANDLE;
    VkPipeline            composite_pipeline_    = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;   // shared by all the sets
};

} // namespace gws::renderer::gpu
