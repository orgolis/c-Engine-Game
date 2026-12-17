/**
 * @file vulkan_water_pass.h
 * @brief Animated water surfaces (terrain expansion).
 *
 * Renders each registered water rect as a procedural grid (no vertex buffer)
 * displaced by directional waves, shaded with fresnel environment-cubemap
 * reflection, sun glint, and depth-based shallow->deep color + shoreline
 * softness. Alpha-blends into the lighting pass's HDR target via its own
 * single-attachment LOAD render pass (the volumetrics/clouds pattern) and
 * depth-tests MANUALLY against the G-buffer world position — no depth
 * attachment, no barrier surgery.
 *
 * Records between SSR and the cloud/shaft composites (water is a surface;
 * atmospherics layer on top). Per-frame data goes through a persistently
 * mapped UBO; per-surface data through 64-byte push constants.
 */
#pragma once

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <functional>

#include "water_shape.h"
#include <memory>
#include <vector>
#include <cstdint>

namespace gws::renderer::gpu {

class VulkanDevice;
class VulkanGBuffer;

class VulkanWaterPass {
public:
    static std::unique_ptr<VulkanWaterPass> create(VulkanDevice* device,
                                                   VulkanGBuffer* g_buffer,
                                                   VkImageView hdr_color_view,
                                                   VkFormat    hdr_format,
                                                   VkImageView env_view,
                                                   VkSampler   env_sampler,
                                                   uint32_t    width,
                                                   uint32_t    height);

    VulkanWaterPass() = default;
    ~VulkanWaterPass();
    VulkanWaterPass(const VulkanWaterPass&) = delete;
    VulkanWaterPass& operator=(const VulkanWaterPass&) = delete;

    /// Reset the per-frame surface list (call once per frame before add_water).
    void begin_frame() { draws_.clear(); rivers_.clear(); river_verts_.clear(); pending_rivers_.clear(); lake_refs_.clear(); rivers_uploaded_ = false; }

    /// Register one water surface for this frame.
    void add_water(const glm::vec3& center, const glm::vec2& size,
                   const glm::vec3& deep_color, const glm::vec3& shallow_color,
                   float wave_height, float wave_speed, float wave_scale,
                   float clarity, float reflectivity) {
        WaterDraw d;
        d.center_sx    = glm::vec4(center, size.x);
        d.p0           = glm::vec4(size.y, wave_height, wave_speed, wave_scale);
        d.deep_clarity = glm::vec4(deep_color, clarity);
        d.shallow_refl = glm::vec4(shallow_color, reflectivity);
        d.river        = glm::vec4(0.0f);
        draws_.push_back(d);
        lake_refs_.push_back({center, size, 0, 0, {}});   // a river may end in it
    }

    /// A river: one continuous ribbon along `path` -- world (x, level, z,
    /// half width) points downstream -- its ripples flowing at `flow_speed`
    /// (faster where it falls steeply). Built once the frame's lakes and seas
    /// are known: an end that lies in one eases to its level, runs on a little
    /// under its surface and calms to still water, so the river and the lake
    /// meet without a seam (0.9.22).
    void add_river(const std::vector<glm::vec4>& path,
                   const glm::vec3& deep_color, const glm::vec3& shallow_color,
                   float wave_height, float flow_speed, float wave_scale,
                   float clarity, float reflectivity);

    /// A lake with a shape: the rect at `center` (world; y = level) of `size`,
    /// water only where `mask` (nz rows of nx) is set. Drawn as a mesh over
    /// those cells, not the whole rect -- so it does not flood a river valley
    /// or another lake inside its bounding box. The mesh is kept between
    /// frames while the lake does not change.
    void add_lake(const glm::vec3& center, const glm::vec2& size, int nx, int nz, const std::vector<uint8_t>& mask,
                  const glm::vec3& deep_color, const glm::vec3& shallow_color,
                  float wave_height, float wave_speed, float wave_scale,
                  float clarity, float reflectivity);
    /// A ring spreading on the water from `at` (a step, a round going in, a
    /// blast): `strength` about 0.2 to 2. The latest few dozen show at once.
    void add_ripple(const glm::vec3& at, float strength) {
        ripples_[ripple_next_++ % kRipples] = glm::vec4(at.x, at.z, time_now_, strength);
    }
    /// Sun direction (light -> scene) + colour, for the specular glint.
    void set_sun(const glm::vec3& direction, const glm::vec3& color) {
        sun_direction_ = direction; sun_color_ = color;
    }

    /// Record all registered surfaces into the HDR target. No-op when the
    /// frame has no water or the pass is disabled.
    void execute(VkCommandBuffer cmd,
                 const glm::mat4& view,
                 const glm::mat4& proj,
                 const glm::vec3& camera_position,
                 float time_seconds);

    void set_enabled(bool e) { enabled_ = e; }
    /// The ground's height at world (x, z) -- false where none is known. Open
    /// water (a rect without a shape: the terrain's sea, a placed rect) is only
    /// water where the ground lies below it; without this a river anywhere near
    /// the sea's level counted as "in the sea" over the whole rect (0.9.27).
    void set_ground_height(std::function<bool(float, float, float&)> f) { ground_height_ = std::move(f); }

    // ---- Water as a caustic caster (0.9.3) ----
    /// The world box around this frame's water; false when there is none.
    bool water_bounds(glm::vec3& lo, glm::vec3& hi) const;
    /// Before the caustics pass draws its casters, outside a render pass: the sun's
    /// view and projection of its fitted box, and this frame's water time (the one
    /// execute() will be given, so the caustic moves with the surface).
    void prepare_casters(VkCommandBuffer cmd, const glm::mat4& view, const glm::mat4& proj, float time_seconds);
    /// Inside the caustics pass's caster render pass (three colour targets and a
    /// depth, viewport set): every surface, as water_caustic.frag. The pipelines are
    /// made for `caster_rp` the first time.
    void record_casters(VkCommandBuffer cmd, VkRenderPass caster_rp);

    /// Follow a resized scene (F1): the HDR target this pass draws into and
    /// the G-buffer depth it reads were recreated. The caller has waited for
    /// the device to go idle.
    void resize(VkImageView hdr_color_view, uint32_t width, uint32_t height);
    /// The HDR image this pass draws into (the one behind `hdr_color_view`).
    /// With it, the lit scene is copied before the water is drawn, so the
    /// water can show what lies under it bent by its surface (refraction) and
    /// reflect the scene around it (screen-space reflection). Without it the
    /// water is blended over the scene and reflects only the sky. Set again
    /// after every resize.
    void set_scene_image(VkImage hdr_image) { scene_src_ = hdr_image; }
    bool is_enabled() const { return enabled_; }
    size_t surface_count() const { return draws_.size(); }

private:
    // Must match the shader's push-constant block (64 bytes).
    struct WaterDraw {
        glm::vec4 center_sx;     // center.xyz, size.x
        glm::vec4 p0;            // size.y, wave_height, wave_speed, wave_scale
        glm::vec4 deep_clarity;  // deep rgb, clarity
        glm::vec4 shallow_refl;  // shallow rgb, reflectivity
        glm::vec4 river;         // x = 1 for a river, y = flow speed
    };
    struct RiverVertex {
        glm::vec3 pos;           // world position on the surface
        glm::vec2 flow;          // downstream x speed (world xz per second)
        glm::vec2 along;         // metres along, -1..1 across
        glm::vec2 blend{1.0f, 0.0f};   // x = how much of it shows, y = how soft its sides are (0.9.26)
    };
    struct RiverDraw {
        WaterDraw pc;
        uint32_t  first = 0, count = 0;
        // Where a river runs into other water (0.9.26): its last metres are
        // drawn after all the water is shaded, faded into what it joins,
        // instead of fighting the lake's swell for the nearest-water depth.
        bool      overlay = false;
    };
    std::vector<RiverDraw>   rivers_;
    std::vector<RiverVertex> river_verts_;
    struct LakeMesh {
        uint64_t key = 0;
        std::vector<RiverVertex> verts;
        uint32_t used = 0;   // frames since it was last asked for
    };
    std::vector<LakeMesh> lake_meshes_;
    // This frame's rivers, built in upload_rivers() once the lakes and seas
    // they may run into are known (0.9.22).
    struct PendingRiver {
        std::vector<glm::vec4> path;   // world x, level, z, half width
        WaterDraw pc;
    };
    std::vector<PendingRiver> pending_rivers_;
    // This frame's still water a river can end in: a shaped lake (mask) or a
    // whole rect (an open surface, mask empty).
    std::vector<schizo::scene::water::StillWater> lake_refs_;
    std::function<bool(float, float, float&)> ground_height_;
    void build_river(const PendingRiver& r, const schizo::scene::water::ShapedRiver& s);
    static constexpr uint32_t kRipples = 24;   // must match water.frag
    glm::vec4 ripples_[kRipples] = {};         // x, z, start time, strength
    uint32_t  ripple_next_ = 0;
    float     time_now_ = 0.0f;
    // Vertex buffers for the rivers, a ring of three: the one written this
    // frame was last read three frames ago (two in flight), so it is free.
    static constexpr uint32_t kRiverRing = 3;
    VkBuffer       river_vbo_[kRiverRing]    = {};
    VkDeviceMemory river_mem_[kRiverRing]    = {};
    void*          river_mapped_[kRiverRing] = {};
    VkDeviceSize   river_cap_[kRiverRing]    = {};
    uint32_t       river_frame_ = 0;
    VkPipeline     river_pipeline_ = VK_NULL_HANDLE;
    bool ensure_river_buffer(uint32_t slot, VkDeviceSize bytes);
    // This frame's rivers go into the ring once, for the casters and the shading alike.
    bool     rivers_uploaded_ = false;
    bool     rivers_ok_ = false;
    uint32_t river_slot_ = 0;
    void upload_rivers();
    // The caster side (0.9.3): the sun's frame block and set, and pipelines for the
    // caustics pass's caster render pass.
    VkBuffer         caster_ubo_ = VK_NULL_HANDLE;
    VkDeviceMemory   caster_ubo_memory_ = VK_NULL_HANDLE;
    VkDescriptorSet  caster_set_ = VK_NULL_HANDLE;
    VkRenderPass     caster_rp_ = VK_NULL_HANDLE;   // not owned: the pipelines below were made for it
    VkPipeline       caster_pipeline_ = VK_NULL_HANDLE;
    VkPipeline       caster_river_pipeline_ = VK_NULL_HANDLE;
    bool             caster_prepared_ = false;
    bool create_caster_pipelines(VkRenderPass rp);
    // Must match the shader's FrameUBO (std140, 192 bytes).
    struct FrameUBO {
        glm::mat4 view;
        glm::mat4 proj;
        glm::vec4 cam_time;
        glm::vec4 sun_dir;
        glm::vec4 sun_color;
        glm::vec4 resolution;
        glm::mat4 inv_view_proj;   // scene position from depth (F5)
        glm::vec4 ripples[kRipples];   // x, z, start time, strength (0: none)
    };

    bool initialize(VulkanDevice* device, VulkanGBuffer* g_buffer,
                    VkImageView hdr_color_view, VkFormat hdr_format,
                    VkImageView env_view, VkSampler env_sampler,
                    uint32_t width, uint32_t height);
    void destroy();

    VulkanDevice*  device_   = nullptr;
    VulkanGBuffer* g_buffer_ = nullptr;
    uint32_t width_  = 0;
    uint32_t height_ = 0;
    bool enabled_    = true;

    glm::vec3 sun_direction_ = glm::vec3(0.3f, -1.0f, 0.2f);
    glm::vec3 sun_color_     = glm::vec3(1.0f, 0.95f, 0.85f);
    std::vector<WaterDraw> draws_;

    VkSampler gbuffer_sampler_ = VK_NULL_HANDLE;   // nearest, for position tex

    VkBuffer       ubo_        = VK_NULL_HANDLE;   // persistently mapped
    VkDeviceMemory ubo_memory_ = VK_NULL_HANDLE;
    void*          ubo_mapped_ = nullptr;

    VkRenderPass          render_pass_ = VK_NULL_HANDLE;
    VkFramebuffer         framebuffer_ = VK_NULL_HANDLE;
    // The water's own depth: every surface is drawn depth-only first, then
    // shaded where it is the nearest water -- so a surface under another (a
    // river running on under a lake, two ribbons where rivers meet) is not
    // blended through the one on top.
    VkImage               depth_image_  = VK_NULL_HANDLE;
    VkDeviceMemory        depth_memory_ = VK_NULL_HANDLE;
    VkImageView           depth_view_   = VK_NULL_HANDLE;
    VkPipeline            depth_pipeline_       = VK_NULL_HANDLE;   // the grid, depth only
    VkPipeline            river_depth_pipeline_ = VK_NULL_HANDLE;   // rivers and shaped lakes, depth only
    VkPipeline            river_overlay_pipeline_ = VK_NULL_HANDLE; // a river's end over what it joins (no depth test)
    bool create_depth(uint32_t width, uint32_t height);
    void destroy_depth();
    // The scene as it was before the water (0.9.22): copied from scene_src_
    // each frame there is water, read for refraction and reflection (binding 3).
    VkImage               scene_src_    = VK_NULL_HANDLE;   // not owned
    VkImage               copy_image_   = VK_NULL_HANDLE;
    VkDeviceMemory        copy_memory_  = VK_NULL_HANDLE;
    VkImageView           copy_view_    = VK_NULL_HANDLE;
    VkSampler             linear_sampler_ = VK_NULL_HANDLE;
    bool                  copy_ready_   = false;            // in SHADER_READ_ONLY at least once
    bool create_copy(uint32_t width, uint32_t height);
    void destroy_copy();
    void write_copy_descriptor();
    VkDescriptorSetLayout dsl_         = VK_NULL_HANDLE;
    VkDescriptorPool      pool_        = VK_NULL_HANDLE;
    VkDescriptorSet       set_         = VK_NULL_HANDLE;
    VkPipelineLayout      layout_      = VK_NULL_HANDLE;
    VkPipeline            pipeline_    = VK_NULL_HANDLE;
};

} // namespace gws::renderer::gpu
