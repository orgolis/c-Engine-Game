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

#include "gpu_memory.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <functional>

#include "sun_maps.h"
#include "water_shape.h"
#include "water_map.h"
#include "water_lod.h"
#include "vulkan_water_waves.h"
#include <memory>
#include <vector>
#include <cstdint>

namespace gws::tasks { class TaskRunner; }

namespace gws::renderer::gpu {

class VulkanDevice;
class VulkanGBuffer;
class HzbView;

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

    /// The surfaces stay until something about them changes. `stamp` is a number for all that
    /// would be added now, the ground and the settled flow included. When it is the same as last
    /// time there is nothing to do; when it returns true, all of them have to be added again.
    bool begin_surfaces(uint64_t stamp);

    /// One water surface.
    void add_water(const glm::vec3& center, const glm::vec2& size,
                   const glm::vec3& deep_color, const glm::vec3& shallow_color,
                   float wave_height, float wave_speed, float wave_scale,
                   float clarity, float reflectivity, int priority = 0, bool horizon = false) {
        WaterDraw d;
        d.center_sx    = glm::vec4(center, size.x);
        d.p0           = glm::vec4(size.y, wave_height, wave_speed, wave_scale);
        d.deep_clarity = glm::vec4(deep_color, clarity);
        d.shallow_refl = glm::vec4(shallow_color, reflectivity);
        lake_refs_.push_back({center, size, 0, 0, {}, priority});   // a river may end in it
        d.river        = glm::vec4(0.0f, 0.0f, 0.0f, static_cast<float>(lake_refs_.size()));   // w: its body in the field
        d.lod          = glm::vec4(0.0f, 0.0f, horizon ? 1.0f : 0.0f, 0.0f);   // z: on to the horizon (W5.3)
        d.river.z      = big_water(size, horizon) ? 1.0f : 0.0f;              // the sea's waves (W5.2)
        draws_.push_back(d);
    }

    /// A river: one continuous ribbon along `path` -- world (x, level, z,
    /// half width) points downstream -- its ripples flowing at `flow_speed`
    /// (faster where it falls steeply). Built once all the lakes and seas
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
    /// or another lake inside its bounding box. The mesh is kept while the
    /// lake does not change.
    void add_lake(const glm::vec3& center, const glm::vec2& size, int nx, int nz, const std::vector<uint8_t>& mask,
                  const glm::vec3& deep_color, const glm::vec3& shallow_color,
                  float wave_height, float wave_speed, float wave_scale,
                  float clarity, float reflectivity, int priority = 0);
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
                 float time_seconds,
                 const std::function<void(const char*)>& step = {});   // "copy", "depth", "wet", "surface", "under"

    void set_enabled(bool e) { enabled_ = e; }
    /// What an earlier frame showed (hzb_view.h): water behind it is not drawn, nor its wet
    /// shore, and it throws no caustics on what cannot be seen. Null: all in the picture is drawn.
    void set_earlier_view(const HzbView* view) { earlier_ = view; }
    /// The ground's height at world (x, z) -- false where none is known. Open
    /// water (a rect without a shape: the terrain's sea, a placed rect) is only
    /// water where the ground lies below it; without this a river anywhere near
    /// the sea's level counted as "in the sea" over the whole rect (0.9.27).
    void set_ground_height(std::function<bool(float, float, float&)> f) { ground_height_ = std::move(f); }
    /// The ground's extent (world x0, z0, x1, z1) and a number that changes
    /// whenever it does: the water field (0.9.28) covers it and is rebuilt
    /// when it or the water changes.
    void set_ground_extent(const glm::vec4& rect, uint64_t version) { ground_rect_ = rect; ground_version_ = version; }
    /// GWS_WATER_DEBUG / a view mode: 0 off, 1 current, 2 shore distance, 3 depth, 4 which body.
    void set_debug_view(int mode) { debug_view_ = mode; }
    /// Dry volumes (W6.2: a boat's hull, a cave): each a world -> unit-shape
    /// matrix (box -1..1, or the unit sphere); the surface is not drawn inside.
    /// The first kMaxDry (the caller sends the nearest).
    void set_dry_volumes(const std::vector<glm::mat4>& to_unit, const std::vector<bool>& ellipsoid) {
        dry_count_ = static_cast<uint32_t>(std::min<size_t>({to_unit.size(), ellipsoid.size(), kMaxDry}));
        for (uint32_t i = 0; i < dry_count_; ++i) {
            const glm::mat4& m = to_unit[i];
            for (int r = 0; r < 3; ++r) dry_[i * 4 + r] = glm::vec4(m[0][r], m[1][r], m[2][r], m[3][r]);
            dry_[i * 4 + 3] = glm::vec4(ellipsoid[i] ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
        }
    }
    static constexpr uint32_t kMaxDry = 8;   // must match water.frag
    /// How far under the water the camera was at the last execute (W6.1): its
    /// metres below the level of the body it is in; < 0 above (or in none).
    /// Air effects (clouds, shafts, fog) are for above it.
    float camera_depth() const { return under_ ? under_depth_ : -1e30f; }
    /// The water the eye is in: really in it, not in the ground below its bed. Known before
    /// execute().
    struct Dive { bool in = false; float level = 0.0f; float clarity = 1.0f; };
    Dive dive(const glm::vec3& eye) const;
    /// How many metres of water of this clarity caustics still show through (as caustics.glsl).
    static float caustic_depth(float clarity) { return std::min(6.0f * clarity, 38.0f); }
    /// The eye is so far under that no wave reaches the lens: the air's
    /// clouds, shafts and fog would not show anywhere, so they can be skipped.
    /// Nearer the surface they run, and execute_under puts the water back
    /// over them below the waterline.
    bool air_hidden() const { return under_ && under_depth_ > 2.0f * std::abs(under_pc_.p0.y) + 0.3f; }
    /// Under the water (W6.1): below the waterline, the view as it was when
    /// the water was drawn (no clouds, air shafts or air fog), seen through
    /// the water. After the air's effects, before the transparent pass. A
    /// no-op unless the eye was under at the last execute.
    void execute_under(VkCommandBuffer cmd);
    /// The sun's shadow maps (2D array) and where they lie: the
    /// light shafts under the water are cut off where a bank, a rock or a
    /// swimmer stands between them and the sun.
    void set_sun_shadow(VkImageView view);
    void set_sun_maps(const SunMapSet& m) { sun_maps_ = shadow_bound_ ? m : SunMapSet{}; }
    /// Play's surface (W5.2): how far the drawn waves lift still water at
    /// `xz` above its level -- the FFT waves (as the GPU drew them two frames
    /// ago) or a pond's swell, smaller in the shallows, as water.vert moves
    /// it. 0 for rivers, dry places and before the first frame.
    float surface_offset(const glm::vec2& xz) const;
    /// The FFT waves for this time (W5.2), if any water this frame has them:
    /// call after the frame's water is added, before anything draws it (the
    /// draws run it themselves otherwise; once per time either way).
    /// Play reads the waves back (surface_offset): copy them every run (0.9.40).
    void set_wave_readback(bool on) { waves_.set_readback(on); }
    /// `step`: VulkanWaterWaves::update's, for GPU zones per step.
    void update_waves(VkCommandBuffer cmd, float time_seconds,
                      const std::function<void(const char*)>& step = {}) {
        if (enabled_ && fft_wanted()) waves_.update(cmd, fft_clock(time_seconds), step);
    }
    /// A Settle water run's current (W4.6), baked into the terrains, and a
    /// number that changes when it does: the field takes it where there is water.
    void set_settled_flow(schizo::scene::water::SettledAt f, uint64_t version) {
        settled_at_ = std::move(f); settled_version_ = version;
    }
    /// The field as last built (the editor's overlays and Settle water read
    /// it, W4.5); null before the first build. Bumps `field_serial()`.
    std::shared_ptr<const schizo::scene::water::WaterField> field() const { return field_copy_; }
    uint64_t field_serial() const { return field_serial_; }
    /// The field takes 100 ms and more. With this it is built beside the picture, which has the one
    /// before until then (none for the first); without, whoever feeds the water waits for it.
    void build_field_beside();
    /// One is being built.
    bool field_coming() const { return field_coming_ || fine_coming_ || fine_work_; }

    // ---- Water as a caustic caster (0.9.3) ----
    /// The world box around the water; false when there is none, or when none of it throws light
    /// on anything that is seen. The sun's map reaches `reach` metres around the eye, across the
    /// way the light goes (`sun_view`).
    bool water_bounds(glm::vec3& lo, glm::vec3& hi, const glm::vec3& eye, const glm::mat4& sun_view, float reach);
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
    /// The depth and the copy of the scene are as large as the scene only while there is water,
    /// and for some 20 seconds after; else one texel stands in for each. Once a frame, when
    /// the frame's water is known and nothing of this pass is recorded yet; it waits for the
    /// card when that changes.
    void make_room();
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
    int bounds_wanted_ = 0;   // frames for which the water still counts as seen (water_bounds)
    // Must match the shaders' push-constant block (112 bytes).
    struct WaterDraw {
        glm::vec4 center_sx;     // center.xyz, size.x
        glm::vec4 p0;            // size.y, wave_height, wave_speed, wave_scale
        glm::vec4 deep_clarity;  // deep rgb, clarity
        glm::vec4 shallow_refl;  // shallow rgb, reflectivity
        glm::vec4 river;         // x = 1 for a river, y = flow speed
        // Open water's grid (W5.1, water_lod.h): one node of it per draw.
        glm::vec4 node{0.0f};    // xz = corner, z = quad size, w = quads per side
        glm::vec4 lod{0.0f};     // x, y = slide from / to (distance), z = 1: on to the horizon, w = level
    };
    struct RiverVertex {
        glm::vec3 pos;           // world position on the surface
        glm::vec2 flow;          // downstream x speed (world xz per second)
        glm::vec2 along;         // metres along, -1..1 across
        glm::vec2 blend{1.0f, 0.0f};   // x = how much of it shows, y = how soft its sides are (0.9.26)
    };
    // What is drawn from the vertex buffer: a lake's mesh, or a piece of a river.
    struct RiverDraw {
        WaterDraw pc;
        uint32_t  first = 0, count = 0;      // of the indices for a river, of the vertices for a lake
        bool      river = false;
        uint32_t  of = 0;                    // which of rivers_in_ or lakes_in_
        glm::vec3 lo{0.0f}, hi{0.0f};        // the box around its vertices
    };
    struct LakeMesh {
        uint64_t key = 0;
        std::vector<RiverVertex> verts;
        glm::vec3 lo{1e30f}, hi{-1e30f};
    };
    // As added: begin_surfaces().
    struct LakeIn {
        WaterDraw pc;
        std::shared_ptr<const LakeMesh> mesh;
    };
    struct RiverIn {
        std::vector<glm::vec4> path;   // world x, level, z, half width
        WaterDraw pc;
    };
    uint64_t             surfaces_stamp_ = 0;
    bool                 surfaces_new_   = false;   // added again, and update_rivers() has not seen them yet
    bool                 stamp_tested_   = false;   // GWS_TEST_WATER_STAMP: added again although it was the same
    std::vector<LakeIn>  lakes_in_;
    std::vector<RiverIn> rivers_in_;
    // Still water a river can end in: a shaped lake (mask) or a whole rect (an open surface,
    // mask empty).
    std::vector<schizo::scene::water::StillWater> lake_refs_;
    bool no_water() const { return draws_.empty() && lakes_in_.empty() && rivers_in_.empty(); }

    // Made of them by update_rivers(): the rivers joined and shaped, and what is drawn. On a map
    // of 16 km that is a few hundred kilometres of river, so it is done only when one of them, a
    // lake or the ground has changed (NEW-20: before, the finished rivers were compared and
    // copied in every frame).
    uint64_t shape_key_ = 0, looks_key_ = 0;
    std::vector<schizo::scene::water::ShapedRiver> shaped_;
    std::vector<RiverDraw>   rivers_;        // the lakes, then the rivers' pieces
    std::vector<RiverVertex> river_verts_;
    std::vector<uint32_t>    river_indices_;
    std::vector<std::shared_ptr<const LakeMesh>> lake_meshes_;   // kept: a lake that has not changed has its mesh already
    void     update_rivers();
    void     shape_rivers();
    void     build_river(uint32_t river, const schizo::scene::water::ShapedRiver& s);
    void     update_map();
    void     update_field();
    struct FieldWork;
    void     show_field(FieldWork& work);
    void     drop_field();
    void     update_fine();
    void     show_fine(FieldWork& work);
    void     drop_fine();
    std::shared_ptr<FieldWork> field_work(const glm::vec4& rect) const;
    uint64_t shape_key() const, looks_key() const;
    // What of rivers_ is to be drawn: `sides` of the picture; `look`: and not behind something.
    void     choose_rivers(const glm::vec4 sides[4], bool look, bool& shore);
    void     draw_rivers(VkCommandBuffer cmd) const;
    std::vector<uint32_t> chosen_;
    bool     hidden(const glm::vec3& lo, const glm::vec3& hi) const;
    const HzbView* earlier_ = nullptr;
    bool fft_wanted() const;   // some water this frame has the FFT waves (W5.2)
    // The FFT waves' own clock: the frame's time, run at the Wave speed of
    // the biggest water that has them (one set of waves serves all of it).
    float fft_clock(float time_seconds);
    float fft_in_ = -1.0f, fft_t_ = 0.0f;
    float last_time_ = 0.0f;     // the last frame's time (the ponds' swell for Play)
    bool  waves_on_ = false;     // the last frame drew the FFT waves
    // Under the water (W6.1): the body the eye is in, its look and level.
    bool      under_ = false;
    float     under_depth_ = 0.0f;
    WaterDraw under_pc_{};
    VkPipeline under_pipeline_ = VK_NULL_HANDLE;
    // Its own pass over the HDR target alone (the water's depth is not kept).
    VkRenderPass  under_rp_ = VK_NULL_HANDLE;
    VkFramebuffer under_fb_ = VK_NULL_HANDLE;
    bool create_under_framebuffer(VkImageView hdr_color_view);
    SunMapSet sun_maps_;
    bool      shadow_bound_ = false;
    bool find_camera_water(const glm::vec3& cam, WaterDraw& pc, float& level) const;
    bool eye_in(const glm::vec3& eye, WaterDraw& pc, float& level) const;
    bool below_ground(const glm::vec3& at) const;
    static constexpr float kAbsorbLeast = 0.55f;   // blue goes last: water.frag's absorption times the clarity
    std::function<bool(float, float, float&)> ground_height_;
    static constexpr uint32_t kRipples = 24;   // must match water.frag
    glm::vec4 ripples_[kRipples] = {};         // x, z, start time, strength
    uint32_t  ripple_next_ = 0;
    float     time_now_ = 0.0f;
    // The rivers' vertices, and their indices behind them. Three buffers: a change goes into
    // the next one, which nothing has drawn since the last change but one, so for two frames
    // at least. No more than two are in flight, so it is free.
    static constexpr uint32_t kRiverRing = 3;
    // The procedural grids' indices (0.9.40, water.vert): a grid of q x q quads as
    // (q + 1)^2 lattice points, each shaded once and shared by its six triangles --
    // drawn without indices every corner was shaded again (6 vertices a quad). One
    // per grid size (the LOD nodes', the caustic casters'), made the first time.
    struct GridIndices { int q = 0; VkBuffer buffer = VK_NULL_HANDLE; GpuMemory memory = VK_NULL_HANDLE; uint32_t count = 0; };
    std::vector<GridIndices> grid_indices_;
    const GridIndices* grid_indices(int q);
    /// Draw a q x q grid (water.vert) with its indices bound (`bound`: the size bound now).
    void draw_grid(VkCommandBuffer cmd, int q, int& bound);
    VkBuffer       river_vbo_[kRiverRing]    = {};
    GpuMemory      river_mem_[kRiverRing]    = {};
    void*          river_mapped_[kRiverRing] = {};
    VkDeviceSize   river_cap_[kRiverRing]    = {};
    VkDeviceSize   river_indices_at_ = 0;      // in the buffer drawn now
    VkPipeline     river_pipeline_ = VK_NULL_HANDLE;
    bool ensure_river_buffer(uint32_t slot, VkDeviceSize bytes);
    bool     rivers_ok_ = false;
    uint32_t river_slot_ = 0;
    // The caster side (0.9.3): the sun's frame block and set, and pipelines for the
    // caustics pass's caster render pass.
    VkBuffer         caster_ubo_ = VK_NULL_HANDLE;
    GpuMemory        caster_ubo_memory_ = VK_NULL_HANDLE;
    VkDescriptorSet  caster_set_ = VK_NULL_HANDLE;
    VkRenderPass     caster_rp_ = VK_NULL_HANDLE;   // not owned: the pipelines below were made for it
    VkPipeline       caster_pipeline_ = VK_NULL_HANDLE;
    VkPipeline       caster_river_pipeline_ = VK_NULL_HANDLE;
    bool             caster_prepared_ = false;
    glm::vec4        caster_sides_[4]{};   // of the box that the casters are drawn into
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
        glm::vec4 map_rect;            // the water map: xy = world corner, zw = 1 / extent (z = 0: none)
        glm::vec4 field_rect;          // the water field: the same (0.9.28)
        glm::vec4 fine_rect;           // the fine level of both, round the camera: the same (0.9.76)
        glm::vec4 debug;               // x = debug view (0 off)
        glm::vec4 waves;               // the FFT waves (W5.2): metres per patch, w = 1 when they are there
        glm::vec4 dry_count;           // x = dry volumes (W6.2)
        glm::vec4 dry[kMaxDry * 4];    // per volume: 3 rows of world -> unit shape, then x = 1 an ellipsoid
        SunMapSet sun;                 // the sun's shadow maps (water_under.frag's shafts)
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
    VkImageView hdr_view_ = VK_NULL_HANDLE;   // the target of the size above
    bool     full_   = false;    // the depth and the copy are that large
    uint32_t dry_frames_ = 0;    // in a row without water
    bool make_targets(bool full);
    bool enabled_    = true;

    glm::vec3 sun_direction_ = glm::vec3(0.3f, -1.0f, 0.2f);
    glm::vec3 sun_color_     = glm::vec3(1.0f, 0.95f, 0.85f);
    std::vector<WaterDraw> draws_;

    VkSampler gbuffer_sampler_ = VK_NULL_HANDLE;   // nearest, for position tex

    VkBuffer       ubo_        = VK_NULL_HANDLE;   // persistently mapped
    GpuMemory      ubo_memory_ = VK_NULL_HANDLE;
    void*          ubo_mapped_ = nullptr;

    VkRenderPass          render_pass_ = VK_NULL_HANDLE;
    VkFramebuffer         framebuffer_ = VK_NULL_HANDLE;
    // The water's own depth: every surface is drawn depth-only first, then
    // shaded where it is the nearest water -- so a surface under another (a
    // river running on under a lake, two ribbons where rivers meet) is not
    // blended through the one on top.
    VkImage               depth_image_  = VK_NULL_HANDLE;
    GpuMemory        depth_memory_ = VK_NULL_HANDLE;
    VkImageView           depth_view_   = VK_NULL_HANDLE;
    VkPipeline            depth_pipeline_       = VK_NULL_HANDLE;   // the grid, depth only
    VkPipeline            river_depth_pipeline_ = VK_NULL_HANDLE;   // rivers and shaped lakes, depth only
    VkPipeline            wet_pipeline_ = VK_NULL_HANDLE;   // the wet shore over the ground (W3.4)
    bool create_depth(uint32_t width, uint32_t height);
    void destroy_depth();
    // The scene as it was before the water (0.9.22): copied from scene_src_
    // each frame there is water, read for refraction and reflection (binding 3).
    VkImage               scene_src_    = VK_NULL_HANDLE;   // not owned
    VkImage               copy_image_   = VK_NULL_HANDLE;
    GpuMemory        copy_memory_  = VK_NULL_HANDLE;
    VkImageView           copy_view_    = VK_NULL_HANDLE;
    VkSampler             linear_sampler_ = VK_NULL_HANDLE;
    bool                  copy_ready_   = false;            // in SHADER_READ_ONLY at least once
    // GPU grids from the CPU (0.9.28): a fixed-size layered RGBA16F image,
    // written from a ring of staging buffers when it changes.
    struct GpuGrid {
        uint32_t       n = 0, layers = 0;      // the layers of one level
        VkImage        image = VK_NULL_HANDLE;
        GpuMemory      memory = VK_NULL_HANDLE;
        VkImageView    view = VK_NULL_HANDLE;
        // Two levels, 0 over everything and 1 the fine one, each written by itself. Both may be
        // written in one frame, and the frame before is still being drawn.
        static constexpr uint32_t kLevels = 2, kStages = 4;
        VkBuffer       stage[kStages] = {};
        GpuMemory      stage_mem[kStages] = {};
        void*          stage_ptr[kStages] = {};
        uint32_t       next = 0;
        int            pending[kLevels] = {-1, -1};   // the staging slot to copy from, -1: none
        bool           ready = false;
        uint16_t* begin_write(uint32_t level = 0) {
            const uint32_t s = pending[level] >= 0 ? static_cast<uint32_t>(pending[level]) : next++ % kStages;
            pending[level] = static_cast<int>(s);
            return static_cast<uint16_t*>(stage_ptr[s]);
        }
    };
    bool create_grid(GpuGrid& g, uint32_t n, uint32_t layers);
    void flush_grid(VkCommandBuffer cmd, GpuGrid& g);
    void destroy_grid(GpuGrid& g);
    // The water map (W2.0, water_map.h): where rivers run into still water,
    // their current and look, for the still water to take on.
    GpuGrid   map_grid_;
    uint64_t  map_key_ = 0;
    glm::vec4 map_rect_{0.0f};
    // The water field (W2.1, water_map.h): every body over the terrains --
    // (level, current x, current z, shore distance), (depth, body, river, 0).
    GpuGrid   field_grid_;
    uint64_t  field_key_ = 0;
    bool      field_stale_ = false;      // the water or the ground has changed since it was compared
    bool      field_coming_ = false;     // it is being built beside the picture
    uint32_t  field_built_frame_ = 0;
    uint32_t  frame_count_ = 0;
    glm::vec4 field_rect_{0.0f};
    glm::vec4 ground_rect_{0.0f};
    uint64_t  ground_version_ = 0;
    int       debug_view_ = 0;
    uint32_t  dry_count_ = 0;
    glm::vec4 dry_[kMaxDry * 4] = {};
    schizo::scene::water::SettledAt settled_at_;
    uint64_t  settled_version_ = 0;
    std::shared_ptr<const schizo::scene::water::WaterField> field_copy_;
    uint64_t  field_serial_ = 0;
    std::unique_ptr<gws::tasks::TaskRunner> field_builder_;     // null: at once
    // Open water as morphing grids (W5.1): the nodes drawn this frame (each a
    // body's push constants with its node), and the field's wet texels summed
    // (an (N+1)^2 table) to skip dry nodes.
    std::vector<WaterDraw> node_draws_;
    /// The sea and big water (150 m both ways, or on to the horizon) take the
    /// FFT waves (W5.2); ponds keep the swell's three sines.
    static bool big_water(const glm::vec2& size, bool horizon) { return horizon || (size.x >= 150.0f && size.y >= 150.0f); }
    VulkanWaterWaves waves_;
    std::vector<uint32_t>  field_wet_sum_;
    glm::vec2 field_wet_origin_{0.0f}, field_wet_extent_{0.0f};
    glm::vec3 last_cam_{0.0f};
    bool field_wet(const glm::vec2& lo, const glm::vec2& hi) const;
    // The fine level (0.9.76): water_map.h, fine_water_rect().
    glm::vec4 fine_rect_{0.0f};             // for the shaders, as field_rect_
    glm::vec4 fine_at_{0.0f};               // where it is wanted: world x0, z0, x1, z1
    uint64_t  fine_key_ = 0;
    std::shared_ptr<FieldWork> fine_work_;  // its ground is being read, a few rows a frame
    size_t    fine_row_ = 0;
    bool      fine_coming_ = false;         // it is being built beside the picture
    std::shared_ptr<const schizo::scene::water::WaterField> fine_copy_;
    std::vector<uint32_t> fine_wet_sum_;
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
