/**
 * @file vulkan_render_graph.h
 * @brief Declarative render graph for the deferred pipeline (Phase 4 Week 3).
 *
 * Wires the existing Vulkan deferred-rendering components — G-Buffer, shadow
 * maps, lighting pass, post-processing — into an ordered execution graph and
 * inserts the layout / synchronisation barriers between them.
 *
 * The graph is intentionally simple: a fixed list of stages whose ordering and
 * resource accesses are known at construction time. It is *not* a generalised
 * frame graph in the Frostbite sense — that comes in Phase 5.
 */

#pragma once

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace engine::vulkan { class PassStats; }

namespace gws::renderer::gpu {

class VulkanDevice;
class VulkanGBuffer;
class VulkanLightingPass;
class VulkanShadowMap;
class VulkanPostProcessing;
class VulkanTransparentPass;
class VulkanOcclusionCuller;
class VulkanHzbCuller;
class Mesh;
class Material;
class TerrainMaterial;

/**
 * @struct DrawItem
 * @brief One renderable submission for the geometry / shadow stages.
 *
 * `mesh` and `material` are non-owning — the caller (typically a `Scene`
 * or test fixture) keeps them alive across the frame. `model` is the
 * world-space transform applied in the vertex shader.
 *
 * `submesh_index` selects which submesh within `mesh` to draw. Use
 * `Mesh::submeshes()` to enumerate available submeshes; pass 0 for
 * single-submesh meshes.
 */
struct DrawItem {
    const Mesh*     mesh          = nullptr;
    const Material* material      = nullptr;
    glm::mat4       model         = glm::mat4(1.0f);
    uint32_t        submesh_index = 0;
    /// True when this draw uses alpha blend (forward transparent pass) instead
    /// of the deferred G-Buffer path. Cutout-style alpha-test draws stay false
    /// (the G-Buffer fragment shader's `discard` handles them via the
    /// alpha_cutoff packed into `MaterialUniforms::emissive_factor.a`).
    bool            is_blend      = false;
    /// True when this draw should shade through the material graph's compiled
    /// pipeline (4.1) instead of the stock one. Per draw rather than global so
    /// a graph can be previewed on ONE object beside normally-shaded ones --
    /// which is also the only way to see whether the graph is doing anything.
    bool            use_graph_material = false;
    /// True for terrain draws: the G-Buffer pass binds the terrain splat
    /// pipeline and `terrain_material` (14 bindings: splat map + albedo, normal
    /// and metal/rough for each of 4 layers) instead of the standard PBR scene
    /// pipeline. The mesh / push-constant path is otherwise identical.
    bool            is_terrain    = false;
    /// The terrain surface description, required when `is_terrain` is set.
    ///
    /// A terrain draw carries BOTH this and an ordinary `material`, because the
    /// other consumers of a draw cannot read a fourteen-binding set: the shadow
    /// caster binds a material at set 0 to alpha-test, and the RT pass reads
    /// `Material::params()` to shade hit points. Giving terrain a small ordinary
    /// material for those two also fixes a latent bug — RT used to read a
    /// terrain material's `base_color_factor`, which for terrain held four
    /// per-layer TILING numbers, so terrain reflections were shaded with a
    /// "colour" made of the numbers 16, 16, 16, 16.
    const TerrainMaterial* terrain_material = nullptr;
    /// False keeps this draw out of the shadow map: light-giving effects
    /// (muzzle flashes, tracers), and foliage layers set not to cast.
    bool            casts_shadow  = true;
    /// True for the first-person gun and arms: drawn with depth clamping, so a
    /// part nearer the eye than the camera's near plane is drawn (at the nearest
    /// depth) instead of being cut away.
    bool            no_near_clip  = false;
    /// Which matrix of the frame's list of moves says where this stood a frame ago
    /// (SceneDraws::moves); 0: it did not move.
    uint32_t        moved         = 0;
};
static_assert(sizeof(DrawItem) == 104, "tens of thousands of these are copied in every frame");

/**
 * @enum RenderGraphStage
 * @brief Fixed pipeline stages of the deferred renderer, in execution order.
 */
enum class RenderGraphStage : uint32_t {
    Shadow = 0,        ///< Render shadow maps for shadow-casting lights
    Geometry,          ///< Geometry pass writes to the G-Buffer
    Lighting,          ///< Full-screen lighting reads G-Buffer + shadow maps; sky inline at empty pixels
    Transparent,       ///< Forward alpha-blended pass (reads lit HDR + depth)
    PostProcess,       ///< Post-processing chain (bloom / tonemap / TAA)
    StageCount
};

/**
 * @struct CameraData
 * @brief Per-frame view/projection state shared across stages.
 *
 * Geometry stage builds MVP from `view`/`proj`; lighting stage uses
 * `position` for view-direction reconstruction. Set via
 * `VulkanRenderGraph::set_camera` before each frame. `proj` is a projection
 * as camera_depth() makes it (camera_depth.h), with y pointing down.
 */
struct CameraData {
    glm::mat4 view     = glm::mat4(1.0f);
    glm::mat4 proj     = glm::mat4(1.0f);
    glm::vec3 position = glm::vec3(0.0f);
};

/**
 * @struct RenderGraphConfig
 * @brief Inputs required to build a deferred render graph.
 *
 * Pointers may be null for stages the caller wants to skip (e.g. shadows
 * disabled, or post-processing turned off for headless tests).
 */
struct RenderGraphConfig {
    VulkanDevice* device = nullptr;
    VulkanGBuffer* g_buffer = nullptr;
    VulkanLightingPass* lighting = nullptr;
    VulkanShadowMap* shadow_map = nullptr;
    VulkanPostProcessing* post_processing = nullptr;
    VulkanTransparentPass* transparent = nullptr;
    /// Optional. When set, the Geometry stage wraps each draw in an
    /// occlusion query and skips draws that were fully hidden last frame.
    VulkanOcclusionCuller* occlusion_culler = nullptr;
    /// Optional. HZB-based occlusion culling — draws whose previous-frame
    /// AABB test failed are skipped, and the HZB is rebuilt at the end of
    /// each frame's geometry stage from the current depth buffer.
    VulkanHzbCuller* hzb_culler = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
};

/**
 * @struct RenderGraphStats
 * @brief Per-frame execution statistics emitted by the graph.
 *
 * The `*_us` fields hold per-stage GPU time in microseconds, populated by
 * `resolve_timings()` after the frame's fence has been waited on. They
 * remain 0 for stages that were skipped or for frames where timing wasn't
 * resolved (e.g. when the device lacks timestampComputeAndGraphics).
 */
struct RenderGraphStats {
    uint32_t frame_index = 0;
    uint32_t shadow_passes_run = 0;
    uint32_t geometry_passes_run = 0;
    uint32_t lighting_passes_run = 0;
    uint32_t transparent_passes_run = 0;
    uint32_t post_process_passes_run = 0;

    double shadow_us = 0.0;
    double geometry_us = 0.0;
    double lighting_us = 0.0;
    double transparent_us = 0.0;
    double post_process_us = 0.0;

    // CPU-side per-frame draw / culling counters. Populated by the default
    // geometry and shadow recorders when they iterate the draw list.
    uint32_t geometry_draw_calls = 0;
    uint32_t geometry_triangles  = 0;
    uint32_t shadow_draw_calls   = 0;
    uint32_t shadow_triangles    = 0;

    // Frustum-culling counters (geometry stage). Zero when culling is off.
    uint32_t frustum_input_items   = 0;
    uint32_t frustum_visible_items = 0;
    uint32_t frustum_culled_items  = 0;
};

/**
 * @class VulkanRenderGraph
 * @brief Orchestrates the deferred pipeline and inserts inter-stage barriers.
 *
 * Typical use per frame:
 *
 * @code
 *   graph.begin_frame(cmd);
 *   graph.execute_stage(cmd, RenderGraphStage::Shadow,   record_shadow_geometry);
 *   graph.execute_stage(cmd, RenderGraphStage::Geometry, record_scene_geometry);
 *   graph.execute_stage(cmd, RenderGraphStage::Lighting,  {});  // built-in fullscreen draw
 *   graph.execute_stage(cmd, RenderGraphStage::PostProcess, {});
 *   graph.end_frame(cmd);
 * @endcode
 */
class VulkanRenderGraph {
public:
    using StageRecorder = std::function<void(VkCommandBuffer)>;

    VulkanRenderGraph() = default;
    ~VulkanRenderGraph();

    VulkanRenderGraph(const VulkanRenderGraph&) = delete;
    VulkanRenderGraph& operator=(const VulkanRenderGraph&) = delete;
    VulkanRenderGraph(VulkanRenderGraph&&) = default;
    VulkanRenderGraph& operator=(VulkanRenderGraph&&) = default;

    /// Build a graph from the supplied configuration. Returns nullptr on
    /// invalid configuration (no device, no G-Buffer, mismatched extents).
    static std::unique_ptr<VulkanRenderGraph> create(const RenderGraphConfig& config);

    /// Validate a config without constructing the graph. Useful for tests.
    /// @return Empty string when valid; otherwise a human-readable reason.
    static std::string validate_config(const RenderGraphConfig& config);

    /// Set the per-frame camera state. Forwarded to the lighting pass on
    /// `begin_frame` and consumed by the geometry stage's default
    /// recorder. Caller may also read `get_camera()` from a custom recorder.
    void set_camera(const CameraData& camera);
    const CameraData& get_camera() const { return camera_; }

    /// Set the per-frame draw list. The default geometry and shadow
    /// recorders iterate this list; bind material descriptor sets at set=1
    /// for geometry; bind only mesh+MVP for shadows. Pass an empty vector
    /// to fall back to the legacy demo-triangle behaviour (smoke tests).
    ///
    /// Copied into the graph's own list, which keeps its capacity. This took
    /// the vector BY VALUE and moved it in, so every frame paid an allocation
    /// and a full copy into the parameter and freed the previous buffer --
    /// 1.5 MB a frame at 15k draws.
    void set_draw_items(const std::vector<DrawItem>& draws);
    /// The same, without a copy: `draws` becomes this frame's list and
    /// receives the previous one, for the caller to reuse as scratch.
    void swap_draw_items(std::vector<DrawItem>& draws) { draw_items_.swap(draws); }
    const std::vector<DrawItem>& get_draw_items() const { return draw_items_; }

    /// Recorded inside the geometry pass after the draw list, every frame
    /// until replaced (an empty function clears it). For draws that are not
    /// DrawItems, such as GPU-culled instances.
    void set_geometry_extra(StageRecorder r) { geometry_extra_ = std::move(r); }

    /// Enable/disable frustum culling on the CPU before submission.
    /// Default is disabled (false) for backward compatibility. When enabled,
    /// draw items are tested against the view frustum and removed if
    /// entirely outside the view.
    void set_frustum_culling_enabled(bool enable) { frustum_culling_enabled_ = enable; }
    bool is_frustum_culling_enabled() const { return frustum_culling_enabled_; }

    /// Light-space view-proj used to cull SHADOW casters. The shadow stage
    /// previously culled with the CAMERA frustum — wrong: an off-screen object
    /// whose shadow falls into view lost its shadow. Set this to the shadow
    /// map's light view-proj each frame; when unset the shadow stage skips
    /// frustum culling entirely (conservative, never wrong).
    void set_shadow_cull_view_proj(const glm::mat4& vp) {
        shadow_cull_view_proj_ = vp;
        has_shadow_cull_view_proj_ = true;
    }
    void clear_shadow_cull_view_proj() { has_shadow_cull_view_proj_ = false; }

    /// Mark the start of a new frame. Resets per-frame stats.
    void begin_frame(VkCommandBuffer cmd);

    /// Execute a stage. The recorder is invoked between begin/end of that
    /// stage's render pass; pass an empty function to use the stage's default
    /// behaviour (for stages that own their draw commands, like Lighting).
    void execute_stage(VkCommandBuffer cmd,
                       RenderGraphStage stage,
                       const StageRecorder& recorder);

    /// Mark the end of the frame (final layout transitions for presentation).
    void end_frame(VkCommandBuffer cmd);

    /// Read back GPU timestamp queries written during the most recent frame
    /// and populate the per-stage `*_us` fields of `get_stats()`. The
    /// caller MUST have waited on the frame's submission fence before
    /// calling this — otherwise the queries may not yet be available.
    /// No-op (and returns false) if the device doesn't support timestamps
    /// or if no frame has run yet.
    bool resolve_timings();

    /// Pull the previous frame's per-draw occlusion query results from the
    /// GPU into the culler. Call after waiting on the previous frame's fence.
    void resolve_occlusion_queries();

    /// Feed resolved GPU timings to the GPUProfiler for display.
    /// Call this after resolve_timings() to push the resolved stage times
    /// to the profiler. No-op if timestamps aren't supported.
    void update_gpu_profiler();

    /// The tracking tool (trace.h): each stage's begin and end GPU timestamps
    /// (ticks, not ns) from the last resolve_timings(), each frame once --
    /// GpuZones::trace_ticks puts them on the CPU's clock. Empties the list.
    struct StageTicks {
        const char* name; uint64_t begin, end;
        bool has_stats = false; uint64_t stats[7] = {};   // pipeline statistics (GWS_GPU_STATS), trace.h's order
    };
    std::vector<StageTicks> take_stage_ticks();

    /// Resize all owned attachments. No-op if dimensions match. `full_...`: post-processing's,
    /// larger than the scene's when the picture is upscaled before it (picture_upscale.h).
    void resize(uint32_t width, uint32_t height, uint32_t full_width, uint32_t full_height);
    void resize(uint32_t width, uint32_t height) { resize(width, height, width, height); }

    /// Check whether the graph contains a given stage (some stages are
    /// skipped when their component is null).
    bool has_stage(RenderGraphStage stage) const;

    /// Read the human-readable label for a stage (debug / profiling labels).
    static const char* stage_name(RenderGraphStage stage);

    const RenderGraphStats& get_stats() const { return stats_; }
    uint32_t get_width() const { return config_.width; }
    uint32_t get_height() const { return config_.height; }

    /// Output image view of the final composited frame. Sourced from
    /// post-processing if present, otherwise from the lighting pass.
    VkImageView get_final_output_view() const;

private:
    /// Bookkeeping for a single stage entry in the graph.
    struct StageEntry {
        RenderGraphStage stage = RenderGraphStage::StageCount;
        bool enabled = false;
        const char* debug_label = "";
    };

    void insert_barrier_between(VkCommandBuffer cmd,
                                RenderGraphStage previous,
                                RenderGraphStage next);

    void record_geometry(VkCommandBuffer cmd, const StageRecorder& recorder);
    StageRecorder geometry_extra_;
    void record_shadow(VkCommandBuffer cmd, const StageRecorder& recorder);
    void record_lighting(VkCommandBuffer cmd, const StageRecorder& recorder);
    void record_transparent(VkCommandBuffer cmd, const StageRecorder& recorder);
    void record_post_process(VkCommandBuffer cmd, const StageRecorder& recorder);

    void destroy_query_pool();

    RenderGraphConfig config_{};
    CameraData camera_{};
    std::vector<DrawItem> draw_items_{};
    // The geometry stage's frustum-culled working copy of draw_items_. A
    // member so its capacity survives: as a local it was a fresh 1.5 MB
    // allocation every frame at 15k draws.
    std::vector<DrawItem> geometry_scratch_{};
    std::vector<DrawItem> shadow_scratch_{};    // shadow stage's culled list (capacity reused)
    std::vector<StageEntry> stages_{};
    RenderGraphStats stats_{};
    RenderGraphStage last_executed_ = RenderGraphStage::StageCount;
    bool frame_in_flight_ = false;
    bool frustum_culling_enabled_ = false;
    glm::mat4 shadow_cull_view_proj_{1.0f};
    bool has_shadow_cull_view_proj_ = false;

    // GPU timestamp profiling. Two slots per stage (start, end), indexed by
    // (stage * 2) and (stage * 2 + 1). `timestamp_period_ns_` is the GPU's
    // tick-to-nanosecond conversion factor (queried from the physical
    // device). Disabled (pool == NULL_HANDLE) when the GPU/queue doesn't
    // support timestamps.
    VkQueryPool timestamp_pool_ = VK_NULL_HANDLE;
    /// Which ring of timestamp slots the frame being recorded writes into.
    /// Slots are ringed over frames in flight so the CPU can read a frame's
    /// results before a later frame resets them.
    uint32_t    write_ring_ = 0;
    /// Which rings have been reset+written at least once. Probing a ring that
    /// never was is undefined behaviour, and this driver answers it with
    /// VK_ERROR_DEVICE_LOST rather than VK_NOT_READY.
    bool        ring_written_[4] = {false, false, false, false};
    /// Last good per-stage times, carried forward when a frame has no fresh
    /// result — an overlay that flickers to zero reads as "the pass vanished".
    double last_shadow_us_       = 0.0;
    double last_geometry_us_     = 0.0;
    double last_lighting_us_     = 0.0;
    double last_transparent_us_  = 0.0;
    double last_post_process_us_ = 0.0;
    std::vector<StageTicks> stage_ticks_;
    std::unique_ptr<engine::vulkan::PassStats> pass_stats_;   // each stage's work (GWS_GPU_STATS)
    uint64_t last_traced_begin_[8] = {};   // per stage: a ring read twice is not traced twice
    double timestamp_period_ns_ = 0.0;
    bool timestamps_supported_ = false;
};

} // namespace gws::renderer::gpu
