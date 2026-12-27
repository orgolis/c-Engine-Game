/**
 * @file vulkan_g_buffer.h
 * @brief Vulkan implementation of G-Buffer for deferred rendering
 * 
 * Manages multiple render targets for geometry pass in deferred rendering pipeline.
 * Standard layout:
 * - Attachment 0: Position (world space) - RGBA16F
 * - Attachment 1: Normal (world space) + Roughness - RGBA16F
 * - Attachment 2: Albedo + Metallic - RGBA8
 * - Attachment 3: Material ID + AO + Emission + Depth - RGBA8
 * - Depth: Standard depth buffer - D32F
 */

#pragma once

#include <vulkan/vulkan.h>
#include <array>
#include <vector>
#include <memory>
#include <cstdint>
#include <glm/glm.hpp>
#include <algorithm>

namespace gws::renderer::gpu {

class VulkanImage;
class VulkanRenderPass;
class VulkanDevice;
class VulkanShaderRegistry;
class VulkanOcclusionCuller;
class VulkanHzbCuller;
struct DrawItem;
class Mesh;
class Material;
class GpuInstances;

/**
 * @enum GBufferFormat
 * @brief Storage format for G-Buffer textures
 */
enum class GBufferFormat {
    RGBA8,          // 8-bit RGBA
    RGBA16F,        // 16-bit float RGBA
    RGBA32F,        // 32-bit float RGBA
    RGB16F,         // 16-bit float RGB
    RG16F,          // 16-bit float RG
    R32F,           // 32-bit float R
    R8,             // 8-bit single channel
};

/**
 * @struct GBufferConfig
 * @brief Configuration for G-Buffer creation
 */
struct GBufferConfig {
    uint32_t width = 1920;
    uint32_t height = 1080;

    // Attachment formats
    GBufferFormat position_format = GBufferFormat::RGBA16F;      // World position + padding
    GBufferFormat normal_format = GBufferFormat::RGBA16F;        // Normal + roughness
    GBufferFormat albedo_format = GBufferFormat::RGBA8;          // Albedo + metallic
    GBufferFormat material_format = GBufferFormat::RGBA8;        // Material ID + AO + emission

    // Options
    bool use_msaa = false;
    uint32_t msaa_samples = 4;

    /// Optional per-material descriptor set layout (set=1) that the textured
    /// scene pipeline will be built against. Pass `Material::create_descriptor_set_layout(...)`
    /// and keep the layout alive for the G-Buffer's lifetime. When null,
    /// `draw_items` will be a no-op.
    VkDescriptorSetLayout material_set_layout = VK_NULL_HANDLE;

    /// Optional terrain material layout (set=1 of the terrain pipeline only).
    /// Pass `TerrainMaterial::create_descriptor_set_layout(...)`. Separate from
    /// the layout above because terrain needs fourteen bindings and every other
    /// pipeline needs six — sharing one would make every ordinary material carry
    /// eight sampler descriptors it never uses. When null the terrain pipeline
    /// is not built, and terrain draws fall back to the scene pipeline.
    VkDescriptorSetLayout terrain_set_layout = VK_NULL_HANDLE;

    /// The normals can be copied out of it (get_normal_image). For the checks.
    bool readable = false;
};

class VulkanIndirectDrawBuffer;

/**
 * @class VulkanGBuffer
 * @brief Vulkan G-Buffer implementation for deferred rendering
 * 
 * Manages 4 color attachments + 1 depth attachment for deferred rendering geometry pass.
 */
class VulkanGBuffer {
public:
    /// Normal, albedo, material, surface (depth is separate). Every G-buffer
    /// pipeline declares exactly this many colour blend states; the fragment
    /// shaders write locations 0..3 in that order. (A world-position target
    /// used to sit at location 0 -- F5 rebuilds positions from depth instead.)
    ///   0 normal   RGBA16F  xyz normal, w roughness
    ///   1 albedo   RGBA8    rgb base colour, a metallic
    ///   2 material RGBA16F  rgb emission (HDR: a surface can glow past white), a AO
    ///   3 surface  RGBA8    the shading model and its layer (pbr_brdf.glsl's
    ///                       pbr_pack_surface: reflectance, clearcoat, sheen)
    static constexpr uint32_t kColorAttachments = 4;

    /// Route meshlet draws through an indirect buffer (3.2).
    ///
    /// Optional and off by default: passing nullptr keeps the direct path
    /// exactly as it was, so the two can be compared on the same frame rather
    /// than on two builds. Comparability is the whole acceptance criterion for
    /// this item -- "it uses indirect draws" is not a result, "it draws the
    /// same triangles in fewer submissions" is.
    /// Build a G-Buffer pipeline whose FRAGMENT stage is the given SPIR-V,
    /// sharing every other piece of state with the stock scene pipeline (4.1).
    /// VK_NULL_HANDLE on failure, so callers keep the stock pipeline rather
    /// than drawing nothing. The caller owns the result and must destroy it
    /// before the device.
    VkPipeline create_material_graph_pipeline(const uint32_t* spirv, size_t bytes);

    /// When set, draws marked with DrawItem::use_graph_material use this
    /// pipeline instead of the stock one. Null restores stock shading.
    void set_graph_pipeline(VkPipeline p) { graph_pipeline_ = p; }
    VkPipeline graph_pipeline() const { return graph_pipeline_; }

    void set_indirect_draws(VulkanIndirectDrawBuffer* buf) { indirect_ = buf; }

    /// Leave out the clusters of a model that only show their backs (the render setting
    /// CLUSTER_BACKFACES). The card drops such triangles by itself, one by one, after it
    /// has worked out their corners; this saves that work for the price of a test per
    /// cluster here. The picture is the same. Only for models drawn from one side.
    void set_cull_cluster_backs(bool on) { cull_cluster_backs_ = on; }
    /// Triangles left out that way in the last pass.
    uint32_t last_back_triangles() const { return last_back_triangles_; }

    /// GPU submissions issued for meshlets last frame. With multi-draw this is
    /// one per submesh rather than one per meshlet.
    uint32_t last_indirect_submissions() const { return last_indirect_submissions_; }

    VulkanGBuffer() = default;
    ~VulkanGBuffer();
    
    // Deleted copy operations
    VulkanGBuffer(const VulkanGBuffer&) = delete;
    VulkanGBuffer& operator=(const VulkanGBuffer&) = delete;
    
    // Allow move operations
    VulkanGBuffer(VulkanGBuffer&&) = default;
    VulkanGBuffer& operator=(VulkanGBuffer&&) = default;
    
    /**
     * @brief Create G-Buffer with specified configuration
     * @param device Vulkan device
     * @param config G-Buffer configuration
     * @return Unique pointer to G-Buffer
     */
    static std::unique_ptr<VulkanGBuffer> create(VulkanDevice* device, 
                                                 const GBufferConfig& config);
    
    // Lifecycle
    /**
     * @brief Begin geometry pass (render to G-Buffer)
     */
    void begin_geometry_pass(VkCommandBuffer cmd);
    
    /**
     * @brief End geometry pass
     */
    void end_geometry_pass(VkCommandBuffer cmd);
    
    /**
     * @brief Begin lighting pass (read from G-Buffer)
     */
    void begin_lighting_pass(VkCommandBuffer cmd);
    
    /**
     * @brief End lighting pass
     */
    void end_lighting_pass(VkCommandBuffer cmd);
    
    /**
     * @brief Clear all G-Buffer attachments
     */
    void clear(VkCommandBuffer cmd, const glm::vec4& clear_color = glm::vec4(0.0f));
    
    /**
     * @brief Resize G-Buffer to new dimensions
     */
    void resize(VulkanDevice* device, uint32_t width, uint32_t height);
    
    // Attachment access
    /**
     * @brief Get position texture handle
     */
    
    /**
     * @brief Get normal texture handle
     */
    VkImageView get_normal_view() const { return normal_view_; }
    VkImage     get_normal_image() const { return normal_image_; }
    
    /**
     * @brief Get albedo texture handle
     */
    VkImageView get_albedo_view() const { return albedo_view_; }
    
    /**
     * @brief Get material texture handle
     */
    VkImageView get_material_view() const { return material_view_; }
    /// The surface target (0.9.2): the shading model and its layer.
    VkImageView get_surface_view() const { return surface_view_; }
    
    /**
     * @brief Get depth texture handle
     */
    VkImageView get_depth_view() const { return depth_view_; }
    /// Which size of their pictures materials read: 0 the one that fits the pixels, below it a
    /// finer one, for a picture that is upscaled afterwards.
    void set_texture_bias(float levels) { texture_bias_ = levels; }
    /// The time the wind is at (seconds): grass sways with it.
    void set_wind_time(float seconds) { wind_time_ = seconds; }
    /// The wind foliage moves with: `dir` on the ground (x, z; normalised here),
    /// `strength` (1 a breeze, 0 still, 3 a storm), `gust` 0 steady .. 1 in gusts.
    void set_wind(glm::vec2 dir, float strength, float gust = 1.0f) {
        const float l = glm::length(dir);
        wind_dir_ = l > 1e-5f ? dir / l : glm::vec2(1.0f, 0.0f);
        wind_strength_ = std::max(0.0f, strength);
        wind_gust_ = std::clamp(gust, 0.0f, 1.0f);
    }
    /// Things walking through grass this frame (xyz where, w how wide they part it, m);
    /// the first kMaxFoliagePushers count.
    static constexpr uint32_t kMaxFoliagePushers = 16;
    void set_foliage_pushers(const glm::vec4* p, size_t n) {
        pusher_count_ = static_cast<uint32_t>(std::min<size_t>(n, kMaxFoliagePushers));
        for (uint32_t i = 0; i < pusher_count_; ++i) pushers_[i] = p[i];
    }
    
    /**
     * @brief Get framebuffer handle
     */
    VkFramebuffer get_framebuffer() const { return framebuffer_; }

    /**
     * @brief Get render pass handle
     */
    VkRenderPass get_render_pass() const { return render_pass_; }

    /**
     * @brief Bind the textured scene pipeline and iterate the supplied
     *        DrawItems, binding each item's Material at set=1 and pushing
     *        its MVP. No-op if `material_set_layout` was null at create time.
     *
     * `camera_position` is used for per-draw LOD selection: the LOD tier
     * with the highest `distance_threshold` not exceeding the world-space
     * distance from camera to draw origin is chosen. Items are issued in
     * submission order — caller is responsible for sorting (front-to-back,
     * by-material, etc.) if it matters.
     */
    /// GPU-culled instances (vulkan_gpu_instances.h). enable once with the
    /// instances' draw-set layout (false: unavailable, keep the CPU path);
    /// draw_gpu_instances runs inside the geometry pass and draws view 0.
    bool enable_gpu_instances(VkDescriptorSetLayout draw_set_layout);
    void draw_gpu_instances(VkCommandBuffer cmd, const GpuInstances& gi, const glm::mat4& view_proj,
                            uint32_t* out_draw_calls = nullptr);

    void draw_items(VkCommandBuffer cmd,
                    const glm::mat4& view,
                    const glm::mat4& proj,
                    const glm::vec3& camera_position,
                    const DrawItem* draws,
                    size_t draw_count,
                    uint32_t* out_draw_calls = nullptr,
                    uint32_t* out_triangles  = nullptr,
                    /// Deprecated. Left for ABI compatibility; nullptr in
                    /// current builds (the per-query approach had a stall
                    /// hazard — replaced by VulkanHzbCuller).
                    VulkanOcclusionCuller* occlusion = nullptr,
                    /// HZB occlusion culler. When non-null, draws whose AABB
                    /// was reported occluded by the culler's previous-frame
                    /// HZB test are skipped entirely.
                    VulkanHzbCuller* hzb_culler = nullptr,
                    /// Optional view frustum (world-space planes). When
                    /// supplied, LOD 0 draws are split per-meshlet and each
                    /// meshlet's bounding sphere is frustum-tested before
                    /// submission — gives finer-grained culling than the
                    /// per-entity test in the render graph.
                    const class Frustum* meshlet_frustum = nullptr);
    
    /**
     * @brief Get width
     */
    uint32_t get_width() const { return config_.width; }
    
    /**
     * @brief Get height
     */
    uint32_t get_height() const { return config_.height; }

private:
    // Configuration
    GBufferConfig config_;
    VulkanDevice* device_ = nullptr;
    
    // Images
    VkImage normal_image_ = VK_NULL_HANDLE;
    VkImage albedo_image_ = VK_NULL_HANDLE;
    VkImage material_image_ = VK_NULL_HANDLE;
    VkImage surface_image_ = VK_NULL_HANDLE;
    VkImage depth_image_ = VK_NULL_HANDLE;
    
    // Image views
    VkImageView normal_view_ = VK_NULL_HANDLE;
    VkImageView albedo_view_ = VK_NULL_HANDLE;
    VkImageView material_view_ = VK_NULL_HANDLE;
    VkImageView surface_view_ = VK_NULL_HANDLE;
    VkImageView depth_view_ = VK_NULL_HANDLE;
    
    // Memory
    VkDeviceMemory normal_memory_ = VK_NULL_HANDLE;
    VkDeviceMemory albedo_memory_ = VK_NULL_HANDLE;
    VkDeviceMemory material_memory_ = VK_NULL_HANDLE;
    VkDeviceMemory surface_memory_ = VK_NULL_HANDLE;
    VkDeviceMemory depth_memory_ = VK_NULL_HANDLE;
    
    // Render pass and framebuffer
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    VkFramebuffer framebuffer_ = VK_NULL_HANDLE;

    std::unique_ptr<VulkanShaderRegistry> shader_registry_;
    /// Two scene pipelines sharing layout / render pass / shaders — only
    /// the rasterizer's `cullMode` differs. `scene_pipeline_back_` culls
    /// back-faces (trusted CCW meshes: primitives, glTF), while
    /// `scene_pipeline_none_` renders both sides (untrusted-winding meshes:
    /// OBJ). draw_items picks per draw based on `Mesh::is_double_sided`.
    VkPipeline       scene_pipeline_back_        = VK_NULL_HANDLE;
    VkPipeline       scene_pipeline_none_        = VK_NULL_HANDLE;
    /// The same two with depth clamping, for DrawItem::no_near_clip (the
    /// first-person gun). Null when the device has no depthClamp; such draws
    /// then use the ordinary pair.
    VkPipeline       scene_pipeline_back_clamp_  = VK_NULL_HANDLE;
    VkPipeline       scene_pipeline_none_clamp_  = VK_NULL_HANDLE;
    /// For materials with two sides (two_sided.h): both are drawn, and the normal of a back
    /// is turned round. The turning is compiled in, so the others know nothing of it.
    VkPipeline       scene_pipeline_turned_       = VK_NULL_HANDLE;
    VkPipeline       scene_pipeline_turned_clamp_ = VK_NULL_HANDLE;
    VkPipeline       scene_pipeline_mirrored_     = VK_NULL_HANDLE;   // of a mirrored object
    VkPipelineLayout scene_pipeline_layout_      = VK_NULL_HANDLE;

    // ---- Per-frame uniforms (set 0) -------------------------------------
    // Set 0 used to be an EMPTY layout: created, handed to the pipeline layout
    // so the material could sit at set 1, and destroyed on the next line. It is
    // real now, because two features need a value that is neither per-material
    // nor expressible in push constants.
    //
    // The vertex push block is { mat4 mvp; mat4 model; } -- exactly 128 bytes,
    // Vulkan's guaranteed minimum maxPushConstantsSize. There is no room for a
    // camera position, and without one a fragment shader cannot compute a view
    // vector. That blocks parallax occlusion mapping outright and costs detail
    // maps their distance fade.
    //
    // ONE buffer, not one per frame in flight. The GPU may still be reading
    // last frame's copy while this frame writes it, which is a genuine
    // write-after-read hazard -- and the payload is a camera position used for
    // a distance fade. One frame of staleness there is imperceptible, and
    // triple-buffering it would add three allocations and an index to thread
    // through every call site to fix something nobody can see. Revisit if
    // anything latency-sensitive ever moves into this block.
    float                 wind_time_        = 0.0f;   // seconds, in the frame block's w (grass sways)
    glm::vec2             wind_dir_{0.944f, 0.330f};  // the old fixed direction (1, 0.35)
    float                 wind_strength_    = 1.0f;
    float                 wind_gust_        = 1.0f;
    glm::vec4             pushers_[kMaxFoliagePushers]{};
    uint32_t              pusher_count_     = 0;
    VkDescriptorSetLayout frame_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool      frame_pool_       = VK_NULL_HANDLE;
    VkDescriptorSet       frame_set_        = VK_NULL_HANDLE;
    float                 texture_bias_     = 0.0f;
    VkBuffer              frame_buffer_     = VK_NULL_HANDLE;
    VkDeviceMemory        frame_memory_     = VK_NULL_HANDLE;
    void*                 frame_mapped_     = nullptr;
    bool create_frame_resources(VkDevice vk_device);

    /// Terrain splat pipeline, with its OWN pipeline layout: the terrain
    /// fragment shader declares fourteen bindings at set=1 where the scene
    /// shader declares six, so the two cannot share a layout. Push constants are
    /// identical (ScenePushConstants), so the vertex stage is unaffected.
    /// Cull-none (terrain is viewed from above but the brim can be grazed from
    /// below). Selected for `DrawItem::is_terrain` draws. VK_NULL_HANDLE when no
    /// terrain layout was supplied — such draws then take the scene pipeline,
    /// which renders the terrain untextured rather than not at all.
    /// Two variants, chosen per draw from `Mesh::is_double_sided()`, exactly as
    /// the scene pipelines are. A heightfield cannot have overhangs, so a
    /// terrain with no holes is only ever seen from above and its back faces are
    /// pure waste. A terrain WITH holes can legitimately be viewed from
    /// underneath (that is what a cave is), so those keep cull-none.
    VkPipeline       terrain_pipeline_           = VK_NULL_HANDLE;  // cull back
    VkPipeline       terrain_pipeline_none_      = VK_NULL_HANDLE;  // cull none
    VkPipelineLayout terrain_pipeline_layout_    = VK_NULL_HANDLE;

    // Helper functions
    VkFormat format_to_vk(GBufferFormat fmt);
    void create_render_pass();
    void create_framebuffer();
    void create_scene_pipeline();
    void create_terrain_pipeline();
    void cleanup();

    VulkanIndirectDrawBuffer* indirect_ = nullptr;   // not owned; nullptr = direct path
    VkPipeline     graph_pipeline_    = VK_NULL_HANDLE;   // not owned
    VkShaderModule scene_vert_module_ = VK_NULL_HANDLE;   // shared vertex stage
    // Holds the registry's ShaderModule alive so the handle above stays valid.
    // Typed as void because ShaderModule lives in vulkan_shader_registry.h,
    // which this header deliberately does not include.
    std::shared_ptr<void> scene_vert_keepalive_;
    VkPipeline build_scene_variant(VkShaderModule vert, VkShaderModule frag,
                                   VkCullModeFlags cull,
                                   VkPipelineLayout layout = VK_NULL_HANDLE,
                                   bool depth_clamp = false,
                                   uint32_t turn_backs = 0);   // kTurnBacks in gbuffer_scene.frag

    bool     cull_cluster_backs_  = false;
    uint32_t last_back_triangles_ = 0;
    uint32_t last_indirect_submissions_ = 0;

    // ---- Instanced scene draws (draw_items) --------------------------------
    // Draws sharing a mesh, material, LOD and cull mode go out as ONE
    // vkCmdDrawIndexed with instanceCount = N. Each instance's {mvp, model}
    // -- the same 128 bytes the push constants carry -- sits in a storage
    // buffer at set 2, read by gbuffer_scene_instanced.vert at
    // gl_InstanceIndex. One per-object draw cost ~190 ns of CPU per object.
    //
    // Three buffers in a ring, one per frame: draw_items runs once a frame
    // and two frames are in flight, so the slot written now was last read
    // three frames ago and is free -- which is also what makes growing it in
    // place safe. The instanced pipeline layout matches the scene layout for
    // sets 0-1 and the push range, so sets bound under one stay valid under
    // the other. All of it is optional: if any piece fails to build, the
    // pipelines stay null and every draw takes the per-object path.
    static constexpr uint32_t kInstanceRing = 3;
    struct InstanceSlot {
        VkBuffer        buffer   = VK_NULL_HANDLE;
        VkDeviceMemory  memory   = VK_NULL_HANDLE;
        void*           mapped   = nullptr;
        VkDescriptorSet set      = VK_NULL_HANDLE;
        VkDeviceSize    capacity = 0;
    };
    VkDescriptorSetLayout instance_set_layout_       = VK_NULL_HANDLE;
    VkDescriptorPool      instance_pool_             = VK_NULL_HANDLE;
    std::array<InstanceSlot, kInstanceRing> instance_slots_{};
    uint32_t              instance_frame_            = 0;
    VkPipelineLayout      instanced_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline            instanced_pipeline_back_   = VK_NULL_HANDLE;
    VkPipeline            instanced_pipeline_none_   = VK_NULL_HANDLE;
    VkPipeline            instanced_pipeline_turned_ = VK_NULL_HANDLE;   // two sides (scene_pipeline_turned_)
    std::shared_ptr<void> instanced_vert_keepalive_;
    bool create_instancing(VkDevice vk_device, VkShaderModule scene_frag);
    // GPU-culled instances (enable_gpu_instances): the same scene fragment
    // stage, set 2 = the instances' pool + visible list.
    VkShaderModule        scene_frag_module_ = VK_NULL_HANDLE;
    std::shared_ptr<void> scene_frag_keepalive_;
    VkPipelineLayout      gpu_inst_layout_   = VK_NULL_HANDLE;
    VkPipeline            gpu_inst_back_     = VK_NULL_HANDLE;
    VkPipeline            gpu_inst_none_     = VK_NULL_HANDLE;
    VkPipeline            gpu_inst_turned_   = VK_NULL_HANDLE;   // two sides (scene_pipeline_turned_)
    VkPipeline            gpu_inst_voxel_    = VK_NULL_HANDLE;   // voxel bricks (Bucket::voxel)
    std::shared_ptr<void> gpu_voxel_keepalive_[2];
    std::shared_ptr<void> gpu_inst_vert_keepalive_;
    std::shared_ptr<void> gpu_inst_frag_keepalive_;   // gbuffer_scene.frag with LOD fade
    bool                  gpu_inst_failed_   = false;
    VkDescriptorSetLayout gpu_inst_set_layout_ = VK_NULL_HANDLE;   // kept to rebuild on resize (not owned)
    bool ensure_instance_capacity(InstanceSlot& slot, VkDeviceSize bytes);
    void destroy_instancing(VkDevice vk_device);

    // Per-frame batching scratch, kept so a frame allocates nothing.
    struct InstanceCandidate {
        uint32_t draw;      // index into draw_items' list
        uint32_t group;     // batch it joins
        uint32_t lod;       // clamped LOD tier
        uint32_t fade;      // the code for gbuffer_scene.frag, 0: none
    };
    std::vector<InstanceCandidate> inst_candidates_;
    // Per-draw instancing classification, filled in parallel before the
    // serial grouping/recording loop (see draw_items).
    struct DrawClass { VkPipeline pipeline; uint32_t lod; uint8_t instanceable; uint8_t fade; };
    std::vector<DrawClass>         draw_class_;
    std::vector<uint32_t>          inst_group_count_, inst_group_first_, inst_order_;
    struct InstanceGroupKey {
        VkPipeline pipeline; const Material* material; const Mesh* mesh;
        uint32_t submesh; uint32_t lod;
    };
    std::vector<InstanceGroupKey>  inst_groups_;
};

} // namespace gws::renderer::gpu
