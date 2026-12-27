#pragma once

#include "gpu_memory.h"
// ============================================================================
// VulkanParticlePass — draws the CPU particle simulation's billboards (3.9).
//
// The simulation half of 3.9 has been done for a while: emitters are entities,
// seeded per entity, honouring the floating-origin rebase, producing a
// world-space triangle list of BillboardVertex. Nothing drew it, so particles
// existed entirely in memory and the feature was invisible.
//
// WHERE THIS SITS, and why it is not negotiable: AFTER the transparent pass has
// composited, not between Lighting and Transparent. The transparent pass is
// WBOIT and owns its own accumulation targets; a pass inserted between them
// breaks it, and this engine has a recorded instance of exactly that mistake.
// This one loads the HDR colour that Transparent already wrote and adds to it.
//
// Depth TEST on, depth WRITE off. Particles must be occluded by geometry in
// front of them but must not occlude each other -- writing depth would make
// whichever quad drew first punch a hole in the ones behind it, which reads as
// flickering squares rather than as a depth bug.
//
// No sorting. These are additively-blended sprites where draw order does not
// change the result. If a future emitter needs alpha-over blending, sorting
// becomes a real requirement rather than an oversight -- saying so here so the
// absence is not mistaken for completeness.
// ============================================================================

#include "vfx/particle_system.h"      // BillboardVertex

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace gws::renderer::gpu {

class VulkanDevice;
class VulkanShaderRegistry;
class Texture;

class VulkanParticlePass {
public:
    /// @param hdr_color_view  HDR colour view the transparent pass composited into.
    /// @param depth_view      G-Buffer depth, sampled for occlusion, never written.
    static std::unique_ptr<VulkanParticlePass> create(
        VulkanDevice* device,
        VkImageView   hdr_color_view,
        VkFormat      hdr_format,
        VkImageView   depth_view,
        VkFormat      depth_format,
        uint32_t      width,
        uint32_t      height);

    VulkanParticlePass() = default;
    ~VulkanParticlePass();

    VulkanParticlePass(const VulkanParticlePass&)            = delete;
    VulkanParticlePass& operator=(const VulkanParticlePass&) = delete;

    /// Upload `verts` and draw them. A no-op when there is nothing to draw, so
    /// the common case of a scene without emitters costs one branch.
    /// `proj`: the camera's projection, for soft particles (where they meet the scene).
    void execute(VkCommandBuffer cmd,
                 const std::vector<schizo::vfx::BillboardVertex>& verts,
                 const glm::mat4& view_proj, const glm::mat4& proj);

    /// Follow a resized scene (F1): the HDR target and the depth it tests
    /// against were recreated. The caller has waited for the device to go idle.
    void resize(VkImageView hdr_color_view, VkImageView depth_view,
                uint32_t width, uint32_t height);

    /// Indices drawn last frame. build_billboards emits FOUR corner vertices
    /// per particle with no indices, so this pass supplies the two triangles.
    uint32_t last_index_count() const { return last_index_count_; }

    /// Vertices drawn last frame. Exposed because "the pass ran" and "the pass
    /// drew something" are different claims, and only the second one means the
    /// feature works -- a render path can pass validation and draw nothing.
    uint32_t last_vertex_count() const { return last_vertex_count_; }
    uint32_t draw_calls()        const { return draw_calls_; }

    /// The sun, for lighting covering smoke: the direction its light travels, its
    /// colour and the ambient share in the smoke's shadow. Unset: smoke is unlit.
    void set_sun(const glm::vec3& direction, const glm::vec3& color, float ambient) {
        const float l = glm::length(direction);
        sun_dir_ = l > 1e-5f ? direction / l : glm::vec3(0.0f, -1.0f, 0.0f);
        sun_color_ = color; ambient_ = ambient; sun_set_ = true;
    }

    /// The effects' images (flipbook sheets, motion-vector sheets), in the order of
    /// their indices: packed into one atlas the shader samples. Returns how many
    /// loaded. The caller has waited for the device to go idle.
    size_t set_images(const std::vector<std::filesystem::path>& files);
    static constexpr size_t kMaxImages = 128;

private:
    std::unique_ptr<Texture> atlas_;
    VkBuffer       rects_        = VK_NULL_HANDLE;
    GpuMemory      rects_memory_ = VK_NULL_HANDLE;
    void*          rects_mapped_ = nullptr;
    void write_atlas_descriptor();
    glm::vec3 sun_dir_{0.0f, -1.0f, 0.0f}, sun_color_{1.0f};
    float ambient_ = 0.35f;
    bool sun_set_ = false;
    bool init(VulkanDevice* device, VkImageView hdr_color_view, VkFormat hdr_format,
              VkImageView depth_view, VkFormat depth_format,
              uint32_t width, uint32_t height);
    bool create_render_pass(VkFormat hdr_format, VkFormat depth_format);
    bool create_framebuffer(VkImageView hdr_color_view, VkImageView depth_view);
    bool create_pipeline();
    bool create_depth_descriptor(VkImageView depth_view);
    void write_depth_descriptor(VkImageView depth_view);

    VulkanDevice* device_ = nullptr;
    VkDevice      vk_     = VK_NULL_HANDLE;

    VkRenderPass     render_pass_     = VK_NULL_HANDLE;
    VkFramebuffer    framebuffer_     = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline       pipeline_        = VK_NULL_HANDLE;
    // The scene's depth, sampled for soft particles.
    VkSampler             depth_sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout depth_dsl_     = VK_NULL_HANDLE;
    VkDescriptorPool      depth_pool_    = VK_NULL_HANDLE;
    VkDescriptorSet       depth_set_     = VK_NULL_HANDLE;

    // The particles' vertices and indices, a ring of three: the slot written
    // this frame was last read three frames ago (two in flight), so writing it
    // -- or replacing it with a bigger one -- cannot touch a buffer the GPU is
    // still drawing from. With one buffer, a frame with more particles than
    // ever destroyed the buffer the previous frame was drawing (and every
    // frame overwrote what the last one might still be reading).
    struct Slot {
        VkBuffer       ibo        = VK_NULL_HANDLE;
        GpuMemory      ibo_memory = VK_NULL_HANDLE;
        void*          ibo_mapped = nullptr;
        uint32_t       ibo_quads  = 0;
        VkBuffer       vbo        = VK_NULL_HANDLE;
        GpuMemory      vbo_memory = VK_NULL_HANDLE;
        void*          vbo_mapped = nullptr;
        size_t         vbo_bytes  = 0;
    };
    static constexpr uint32_t kRing = 3;
    Slot     slots_[kRing];
    uint32_t frame_ = 0;
    bool ensure_vertex_capacity(Slot& s, size_t bytes);
    bool ensure_index_capacity(Slot& s, uint32_t quads);

    std::unique_ptr<VulkanShaderRegistry> shader_registry_;

    uint32_t width_  = 0;
    uint32_t height_ = 0;
    uint32_t last_vertex_count_ = 0;
    uint32_t last_index_count_  = 0;
    uint32_t draw_calls_        = 0;
};

}  // namespace gws::renderer::gpu
