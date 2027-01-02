/**
 * @file vulkan_caustics_pass.h
 * @brief The sun through what bends and mirrors light: caustics (0.9.3).
 *
 * Glass, liquids, gems and water refract sunlight; mirrors and polished metal
 * reflect it. Where the light lands it is focused into bright lines and spread
 * into dim pools, and coloured by what it passed through -- the caustic. This
 * pass makes them for the deferred lighting (and the volumetric fog) to read:
 *
 *  1. Fit (CPU, before the shadow stage). A square box around the casters near
 *     the camera, in the light space the sun's shadow map uses (its view and
 *     depth range), snapped to its texels so a still caster's caustic does not
 *     shimmer. With a fit, the casters light passes THROUGH are left out of the
 *     shadow map (main.cpp): this pass gives their shadow -- and their light.
 *  2. Casters (caustic_caster.frag; water: VulkanWaterPass, water_caustic.frag).
 *     What the sun sees of them: normal and IOR, what passes (tint) or what a
 *     mirror reflects, the absorption inside, and the nearest one's depth.
 *  3. Backs (caustic_back.frag). The far side of each transmissive volume, where
 *     the light it refracted leaves it.
 *  4. Receivers. What the photons can land on: the opaque scene in the box,
 *     from the sun, at the box's resolution and WITHOUT the shadow map's depth
 *     bias -- a shadow map pushes a steep face back by its slope (a pool's wall
 *     by more than half its thickness), and light walked through such a wall.
 *  5. Photons (caustic_photons.comp). One per grid texel, once: refracted and
 *     reflected, each walked to the first receiver -- or, reflected where the
 *     sun's map has no receiver (under a bridge, a wall in shade), along the
 *     eye's depth to what the eye sees.
 *  6. Splats (caustic_splat.vert/.frag). Neighbouring photons as triangles,
 *     drawn additively -- into the caustic map (the sun's light space) and a
 *     half-resolution screen buffer -- each as bright as it shrank. Smooth,
 *     sharp, without noise.
 *
 * Steps 2-6 record after the G-buffer (the screen march reads its depth) and
 * before the lighting (caustics.glsl), which gives a point behind a caster the
 * caustic instead of the sun and adds the rest.
 */
#pragma once

#include "gpu_memory.h"

#include "vulkan_sun_shadows.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace gws::renderer::gpu {

class VulkanDevice;
class VulkanShaderRegistry;
struct DrawItem;
struct AABB;

/// The caustics block (caustic_photons.comp, caustic_splat.vert; caustics.glsl
/// reads its first 240 bytes).
struct CausticUniforms {
    glm::mat4 caster_vp{1.0f};       // world -> the casters' light space (clip, depth 0..1)
    glm::mat4 caster_inv_vp{1.0f};
    glm::mat4 shadow_vp{1.0f};       // world -> the sun's shadow map
    glm::vec4 sun_dir{0.0f};         // xyz = the direction the light travels
    glm::vec4 params{0.0f};          // x = on, y = map size, z = metres per unit of depth, w = debug view
    glm::vec4 params2{0.0f};         // x = photon range (m), y = covered bias, z = receiver tolerance,
                                     // w = the depth of the highest receiver (nearest the sun)
    glm::mat4 cam_vp{1.0f};          // the eye (the screen)
    glm::mat4 cam_inv_vp{1.0f};
    glm::vec4 cam_pos{0.0f};
    glm::vec4 drawn{1.0f};      // xy: the part of the eye's depth that is drawn (drawn_part.h);
                                // z, w: the level and 1 / clarity of the water the eye is in
};
static_assert(sizeof(CausticUniforms) == 400, "CausticUniforms must match caustic_photons.comp");

class VulkanCausticsPass {
public:
    /// Without a caster the full size is kept for so many frames: one at the edge of the range
    /// comes and goes.
    static constexpr uint32_t kUnusedFrames = 7200;

    /// `resolution`: the caster and caustic maps' texels per side (512 / 1024 / 2048);
    /// the photon grid is half that. `material_layout`: the scene materials'
    /// descriptor-set layout (set 1 of the casters, set 0 of the receivers).
    static std::unique_ptr<VulkanCausticsPass> create(VulkanDevice* device, uint32_t resolution,
                                                      VkDescriptorSetLayout material_layout);
    VulkanCausticsPass() = default;
    ~VulkanCausticsPass();
    VulkanCausticsPass(const VulkanCausticsPass&) = delete;
    VulkanCausticsPass& operator=(const VulkanCausticsPass&) = delete;

    /// The sun's light space as its shadow map has it, and the eye.
    struct SunSpace {
        glm::mat4 view{1.0f};            // the shadow's light view
        glm::mat4 view_proj{1.0f};       // the shadow map's view-projection
        float     half_extent = 30.0f;   // its ortho half-size
        float     near_z = 0.1f, far_z = 150.0f;
        glm::vec3 direction{0.0f, -1.0f, 0.0f};   // light -> scene
        glm::vec3 camera{0.0f};                   // the eye: receivers take the G-buffer's LOD tier
        glm::mat4 camera_view_proj{1.0f};         // and what it sees (the screen)
        float     time = 0.0f;                    // the water's clock (s)
    };

    /// The water the eye is in (`per_clarity` 1 / its clarity in metres, 0: in none): what lies in
    /// it gets less of the sun and the sky the deeper it is, with caustics or without. Before
    /// `record`, each frame; `sun` the way its light goes.
    void set_dive(float level, float per_clarity, const glm::vec3& sun) {
        dive_ = glm::vec2(level, per_clarity);
        if (glm::dot(sun, sun) > 1e-6f) dive_sun_ = glm::normalize(sun);
    }

    /// Step 1. Fit the box around `casters` (draws whose material throws caustics)
    /// and `extra_bounds` (world boxes of casters drawn by `record`'s callback: water),
    /// near the camera. False when there is nothing to throw caustics this frame --
    /// `record` then only marks the caustics off.
    bool fit(const std::vector<DrawItem>& casters, const std::vector<AABB>& extra_bounds,
             const SunSpace& sun);

    /// After a true fit: the caustics of a frame or two ago are used once more, and nothing has
    /// to be drawn for them (`record` does nothing, the box stays as it was). They are made
    /// again some thirty times a second or more, which no eye tells from every frame -- at once
    /// when a caster moves, the sun turns or the eye jumps.
    bool resting() const { return resting_; }

    /// The maps are as large as `resolution` says only while something throws caustics, and
    /// for some 20 seconds after (260 MB at 2048); else a few texels stand in for them. Call
    /// once a frame, before anything of it is recorded, with what `fit` said. True when they
    /// were made again (it waited for the card): give the readers the new views.
    bool make_room(bool thrown);
    /// Are they at their full size now?
    bool at_full_size() const { return made_ == resolution_; }

    /// Whether a caster's light falls inside this frame's box (after a true fit): the
    /// casters light passes through leave the shadow map only then -- glass beyond the
    /// box keeps its plain shadow.
    bool in_box(const DrawItem& d) const;
    /// How far from the camera (in the sun's view, metres) the box reaches: caustics
    /// farther off are lost in murk and grazing reflection, and the box would only thin
    /// out the photons (and re-draw a whole landscape as receivers). 0.9.5: by the map's
    /// size -- 16 m at 512, 24 at 1024, 36 at 2048 (it was 16 at every size); a texel is
    /// then 6, 4.7 and 3.5 cm (the box is twice the range across).
    static float range_for(uint32_t resolution) {
        return resolution >= 2048 ? 36.0f : resolution >= 1024 ? 24.0f : 16.0f;
    }
    float range() const { return range_; }

    /// The fitted box's view and projection (valid after a true fit): for a caster
    /// drawn by someone else (VulkanWaterPass::prepare_casters).
    const glm::mat4& caster_view() const { return caster_view_; }
    const glm::mat4& caster_proj() const { return caster_proj_; }
    /// The casters' render pass: three colour targets and a depth -- for a pipeline
    /// drawing into it. What they hold: tools/caustic_maps.glsl.
    VkRenderPass caster_render_pass() const { return caster_rp_; }

    /// The eye's depth and the scene's size (which the screen's caustics take once there are any). Call after create and after every resize
    /// (the device idle); before it nothing is recorded.
    void set_screen(VkImageView scene_depth, uint32_t width, uint32_t height);

    /// Steps 2-6, outside a render pass, after the G-buffer and before the lighting.
    /// `extra` draws more casters inside the caster render pass (viewport set).
    /// `receivers`: the opaque draws photons may land on (the shadow casters; those
    /// outside the box are skipped). Without a fit it writes "off" for the readers.
    /// `step` (optional) is called as each step begins -- "casters", "backs",
    /// "receivers", "photons", "splats" -- outside any render pass: the caller times
    /// them as GPU zones of their own (main.cpp).
    void record(VkCommandBuffer cmd, const std::vector<DrawItem>& casters,
                const SunShadows::Casters& receivers,
                const std::function<void(VkCommandBuffer)>& extra,
                const std::function<void(const char*)>& step = {});

    bool active() const { return active_; }
    uint32_t resolution() const { return resolution_; }

    // For the readers (VulkanLightingPass::set_caustics; the fog).
    VkImageView  caustic_view() const        { return caustic_.view; }
    VkImageView  caster_depth_view() const   { return caster_depth_.view; }
    VkImageView  receiver_depth_view() const { return receiver_depth_.view; }
    VkImageView  screen_view() const         { return screen_.view; }
    VkImageView  caster_tint_view() const    { return caster_tint_.view; }
    VkSampler    sampler() const             { return sampler_; }
    VkBuffer     ubo() const                 { return ubo_; }
    VkDeviceSize ubo_size() const            { return sizeof(CausticUniforms); }

private:
    struct Target {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        GpuMemory memory = VK_NULL_HANDLE;
    };

    bool initialize(VulkanDevice* device, uint32_t resolution, VkDescriptorSetLayout material_layout);
    bool make_target(Target& t, VkFormat fmt, uint32_t w, uint32_t h, VkImageUsageFlags usage,
                     VkImageAspectFlags aspect);
    void free_target(Target& t);
    bool create_targets(uint32_t resolution);
    bool create_framebuffers();
    void write_descriptors();
    void free_targets();
    bool create_buffers();
    bool create_render_passes();
    bool create_descriptors();
    bool create_pipelines(VkDescriptorSetLayout material_layout);
    void destroy();

    VulkanDevice* device_ = nullptr;
    uint32_t resolution_ = 1024;
    uint32_t made_ = 0;             // the maps' size now: resolution_, or kStandIn
    uint32_t unused_ = 0;           // frames in a row without a caster
    static constexpr uint32_t kStandIn = 64;
    bool     no_memory_ = false;
    float    range_ = 24.0f;   // range_for(resolution_)
    uint32_t grid_ = 1024;          // photons per side
    bool     active_ = false;
    bool     resting_ = false;
    uint32_t rested_ = 0;           // frames in a row
    float    made_at_ = 0.0f;       // SunSpace::time of what the maps hold
    size_t   made_of_ = 0;          // how many casters, water not among them
    bool may_rest(const std::vector<DrawItem>& casters, const std::vector<AABB>& extra_bounds, const SunSpace& sun) const;
    bool     readied_ = false;      // the readers' images in their layouts at least once

    // The fitted box (step 1).
    SunSpace  sun_{};
    glm::mat4 caster_view_{1.0f}, caster_proj_{1.0f};
    float     side_ = 0.0f;         // its side (m)
    glm::vec2 box_lo_{0.0f}, box_hi_{0.0f};   // its light-view xy
    bool      only_water_ = false;            // no mesh casters: light only goes down into water
    float     water_top_ = -1e30f;            // the highest water surface (world y)
    glm::ivec4 rect_{0};            // the casters' cells in the photon grid (x0, y0, x1, y1)
    CausticUniforms uniforms_{};
    glm::vec2 dive_{0.0f};
    glm::vec3 dive_sun_{0.0f, -1.0f, 0.0f};

    Target caster_normal_, caster_tint_, caster_absorb_, caster_depth_;
    Target back_normal_, back_depth_;
    Target receiver_depth_;
    Target caustic_;
    Target refracted_, reflected_;                         // the photons (grid x grid, GENERAL)
    Target screen_;                                        // half the scene's size
    uint32_t screen_w_ = 0, screen_h_ = 0;
    VkImageView scene_depth_ = VK_NULL_HANDLE;             // what set_screen was given
    uint32_t scene_w_ = 0, scene_h_ = 0;

    VkRenderPass  caster_rp_ = VK_NULL_HANDLE, back_rp_ = VK_NULL_HANDLE, receiver_rp_ = VK_NULL_HANDLE;
    VkRenderPass  splat_rp_ = VK_NULL_HANDLE;
    VkFramebuffer caster_fb_ = VK_NULL_HANDLE, back_fb_ = VK_NULL_HANDLE, receiver_fb_ = VK_NULL_HANDLE;
    VkFramebuffer splat_fb_ = VK_NULL_HANDLE, screen_fb_ = VK_NULL_HANDLE;

    VkSampler sampler_ = VK_NULL_HANDLE;           // linear, clamped (the readers)
    VkSampler point_sampler_ = VK_NULL_HANDLE;     // nearest

    VkBuffer       ubo_ = VK_NULL_HANDLE;
    GpuMemory      ubo_memory_ = VK_NULL_HANDLE;
    // Where each branch's photons landed and the splats' draws from it (0.9.39,
    // caustic_photons.comp -> caustic_splat_args.comp -> vkCmdDrawIndirect).
    VkBuffer       bounds_ = VK_NULL_HANDLE;
    GpuMemory      bounds_memory_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout ubo_layout_ = VK_NULL_HANDLE;      // casters: the block
    VkDescriptorSetLayout photon_layout_ = VK_NULL_HANDLE;   // photons: the block, 8 maps, 4 images
    VkDescriptorSetLayout splat_layout_ = VK_NULL_HANDLE;    // splats: the block, the 4 photon images
    VkDescriptorPool      pool_ = VK_NULL_HANDLE;
    VkDescriptorSet       ubo_set_ = VK_NULL_HANDLE;
    VkDescriptorSet       photon_set_ = VK_NULL_HANDLE;
    VkDescriptorSet       splat_set_ = VK_NULL_HANDLE;

    VkPipelineLayout caster_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout receiver_layout_ = VK_NULL_HANDLE;    // the shadow caster's: material at set 0
    VkPipelineLayout photon_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout splat_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline       caster_pipeline_ = VK_NULL_HANDLE;
    VkPipeline       back_pipeline_ = VK_NULL_HANDLE;
    VkPipeline       receiver_pipeline_ = VK_NULL_HANDLE;
    VkPipeline       photon_pipeline_ = VK_NULL_HANDLE;
    VkPipeline       args_pipeline_ = VK_NULL_HANDLE;      // the splats' draws (photon layout)
    VkPipeline       splat_pipeline_ = VK_NULL_HANDLE;

    std::unique_ptr<VulkanShaderRegistry> shaders_;
};

}  // namespace gws::renderer::gpu
