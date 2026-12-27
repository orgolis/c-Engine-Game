/**
 * @file vulkan_caustics_pass.cpp
 * @brief The sun through what bends and mirrors light -- see vulkan_caustics_pass.h.
 */

#include "vulkan_caustics_pass.h"
#include "drawn_part.h"
#include "vulkan_inline_update.h"   // the block in the command stream
#include "vulkan_device.h"
#include "vulkan_scene_mesh.h"
#include "vulkan_scene_material.h"
#include "vulkan_shader_registry.h"
#include "vulkan_render_graph.h"    // DrawItem
#include "culling.h"                // AABB
#include "transparent_pass_spirv.h" // the casters' vertex stage (transparent_pass.vert)
#include "shadow_caster_spirv.h"    // the receivers (shadow_caster.vert/.frag: alpha-tested depth)
#include "caustics_spirv.h"

#include <spdlog/spdlog.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include "profiler/live_switches.h"   // debug switches, changeable live
#include "profiler/profiler.h"

namespace gws::renderer::gpu {

namespace {
constexpr VkFormat kColor = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr VkFormat kDepth = VK_FORMAT_D32_SFLOAT;
constexpr VkFormat kHit   = VK_FORMAT_R32G32B32A32_SFLOAT;
constexpr uint32_t kMaxGrid = 1024;
struct CasterPush { glm::mat4 mvp; glm::mat4 model; };              // transparent_pass.vert's
struct PhotonPush { int32_t grid; int32_t pad; glm::ivec2 origin; };
// The bounds buffer (caustic_photons.comp, caustic_splat_args.comp, caustic_splat.vert):
// lo[6], hi[6], 3 draws of 4 uints, origin[6].
constexpr VkDeviceSize kBoundsLo = 0, kBoundsHi = 24, kBoundsDraws = 48, kBoundsSize = 128;
struct SplatPush  { int32_t branch; int32_t grid; float map_size; float pad; glm::ivec4 rect; };
}  // namespace

std::unique_ptr<VulkanCausticsPass> VulkanCausticsPass::create(VulkanDevice* device, uint32_t resolution,
                                                               VkDescriptorSetLayout material_layout) {
    GWS_PROFILE_ZONE("VulkanCausticsPass::create");
    if (!device || resolution < 64 || material_layout == VK_NULL_HANDLE) return nullptr;
    auto pass = std::make_unique<VulkanCausticsPass>();
    if (!pass->initialize(device, resolution, material_layout)) {
        spdlog::error("VulkanCausticsPass: initialization failed");
        return nullptr;
    }
    spdlog::info("VulkanCausticsPass created ({0}x{0} casters and caustic map, {1}x{1} photons)",
                 resolution, pass->grid_);
    return pass;
}

VulkanCausticsPass::~VulkanCausticsPass() { destroy(); }

bool VulkanCausticsPass::initialize(VulkanDevice* device, uint32_t resolution,
                                    VkDescriptorSetLayout material_layout) {
    device_ = device;
    resolution_ = resolution;
    range_ = range_for(resolution);
    // Half the map: a triangle of photons then covers about two texels of it. At one photon
    // per texel the triangles were half a texel -- the rasterizer's worst case (it shades in
    // 2x2 quads and pays per triangle) -- and four times the photons, for a caustic no
    // sharper: each triangle's brightness is exact (an area ratio) whatever its size.
    grid_ = std::min(resolution / 2, kMaxGrid);
    shaders_ = std::make_unique<VulkanShaderRegistry>();
    if (!shaders_->initialize(device_)) return false;
    if (!create_targets(std::min(kStandIn, resolution)) || !create_buffers() || !create_render_passes() ||
        !create_framebuffers() || !create_descriptors())
        return false;
    write_descriptors();
    return create_pipelines(material_layout);
}

bool VulkanCausticsPass::make_room(bool thrown) {
    // Without a caster the full size is kept for a minute or two: who walks past a glass now and
    unused_ = thrown ? 0 : unused_ + 1;
    const bool full = !no_memory_ && (thrown || ::gws::live::on(::gws::live::KeepTargets) || (at_full_size() && unused_ < kUnusedFrames));
    const uint32_t size = full ? resolution_ : std::min(kStandIn, resolution_);
    if (no_memory_) active_ = false;
    if (size == made_) return false;
    GWS_PROFILE_ZONE("caustics.make_room");
    vkDeviceWaitIdle(device_->get_device());
    free_targets();
    if (!create_targets(size) || !create_framebuffers()) {
        spdlog::error("VulkanCausticsPass: no memory for its maps; no caustics");
        no_memory_ = true;   // not tried again on every frame
        active_ = false;
        free_targets();
        if (!create_targets(std::min(kStandIn, resolution_)) || !create_framebuffers()) return true;
    }
    write_descriptors();
    set_screen(scene_depth_, scene_w_, scene_h_);
    spdlog::info("[caustics] maps {0}x{0}{1}", made_, full ? "" : ": nothing throws any");
    return true;
}

void VulkanCausticsPass::free_target(Target& t) {
    VkDevice vk = device_->get_device();
    if (t.view)   vkDestroyImageView(vk, t.view, nullptr);
    if (t.image)  vkDestroyImage(vk, t.image, nullptr);
    if (t.memory) vkFreeMemory(vk, t.memory, nullptr);
    t = Target{};
}

void VulkanCausticsPass::free_targets() {
    VkDevice vk = device_->get_device();
    for (VkFramebuffer* f : {&caster_fb_, &back_fb_, &receiver_fb_, &splat_fb_, &screen_fb_})
        if (*f) { vkDestroyFramebuffer(vk, *f, nullptr); *f = VK_NULL_HANDLE; }
    for (Target* t : {&caster_normal_, &caster_tint_, &caster_absorb_, &caster_depth_, &back_normal_, &back_depth_,
                      &receiver_depth_, &caustic_, &refr_hit_, &refr_flux_, &refl_hit_, &refl_flux_, &screen_})
        free_target(*t);
    made_ = 0;
    readied_ = false;
}

void VulkanCausticsPass::destroy() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    for (VkPipeline* p : {&caster_pipeline_, &back_pipeline_, &receiver_pipeline_, &photon_pipeline_, &args_pipeline_,
                          &splat_pipeline_})
        if (*p) { vkDestroyPipeline(vk, *p, nullptr); *p = VK_NULL_HANDLE; }
    for (VkPipelineLayout* l : {&caster_layout_, &receiver_layout_, &photon_pipeline_layout_, &splat_pipeline_layout_})
        if (*l) { vkDestroyPipelineLayout(vk, *l, nullptr); *l = VK_NULL_HANDLE; }
    if (pool_) { vkDestroyDescriptorPool(vk, pool_, nullptr); pool_ = VK_NULL_HANDLE; }
    for (VkDescriptorSetLayout* l : {&ubo_layout_, &photon_layout_, &splat_layout_})
        if (*l) { vkDestroyDescriptorSetLayout(vk, *l, nullptr); *l = VK_NULL_HANDLE; }
    free_targets();
    for (VkRenderPass* r : {&caster_rp_, &back_rp_, &receiver_rp_, &splat_rp_})
        if (*r) { vkDestroyRenderPass(vk, *r, nullptr); *r = VK_NULL_HANDLE; }
    for (VkSampler* s : {&sampler_, &point_sampler_})
        if (*s) { vkDestroySampler(vk, *s, nullptr); *s = VK_NULL_HANDLE; }
    if (ubo_) { vkDestroyBuffer(vk, ubo_, nullptr); ubo_ = VK_NULL_HANDLE; }
    if (ubo_memory_) { vkFreeMemory(vk, ubo_memory_, nullptr); ubo_memory_ = VK_NULL_HANDLE; }
    if (bounds_) { vkDestroyBuffer(vk, bounds_, nullptr); bounds_ = VK_NULL_HANDLE; }
    if (bounds_memory_) { vkFreeMemory(vk, bounds_memory_, nullptr); bounds_memory_ = VK_NULL_HANDLE; }
    shaders_.reset();
    device_ = nullptr;
}

bool VulkanCausticsPass::make_target(Target& t, VkFormat fmt, uint32_t w, uint32_t h, VkImageUsageFlags usage,
                                     VkImageAspectFlags aspect) {
    VkDevice vk = device_->get_device();
    VkImageCreateInfo ii{};
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO; ii.imageType = VK_IMAGE_TYPE_2D; ii.format = fmt;
    ii.extent = {w, h, 1}; ii.mipLevels = 1; ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL; ii.usage = usage;
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &t.image) != VK_SUCCESS) return false;
    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(vk, t.image, &mr);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; ai.allocationSize = mr.size;
    ai.memoryTypeIndex = device_->find_memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &t.memory) != VK_SUCCESS) return false;
    vkBindImageMemory(vk, t.image, t.memory, 0);
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO; vi.image = t.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt; vi.subresourceRange = {aspect, 0, 1, 0, 1};
    return vkCreateImageView(vk, &vi, nullptr, &t.view) == VK_SUCCESS;
}

bool VulkanCausticsPass::create_targets(uint32_t resolution) {
    made_ = resolution;
    const VkImageUsageFlags color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const VkImageUsageFlags depth = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const VkImageUsageFlags store = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const uint32_t R = resolution, G = std::min(resolution / 2, kMaxGrid);
    return make_target(caster_normal_, kColor, R, R, color, VK_IMAGE_ASPECT_COLOR_BIT) &&
           make_target(caster_tint_,   kColor, R, R, color, VK_IMAGE_ASPECT_COLOR_BIT) &&
           make_target(caster_absorb_, kColor, R, R, color, VK_IMAGE_ASPECT_COLOR_BIT) &&
           make_target(caster_depth_,  kDepth, R, R, depth, VK_IMAGE_ASPECT_DEPTH_BIT) &&
           make_target(back_normal_,   kColor, R, R, color, VK_IMAGE_ASPECT_COLOR_BIT) &&
           make_target(back_depth_,    kDepth, R, R, depth, VK_IMAGE_ASPECT_DEPTH_BIT) &&
           make_target(receiver_depth_, kDepth, R, R, depth, VK_IMAGE_ASPECT_DEPTH_BIT) &&
           make_target(caustic_,       kColor, R, R, color, VK_IMAGE_ASPECT_COLOR_BIT) &&
           make_target(refr_hit_,  kHit,   G, G, store, VK_IMAGE_ASPECT_COLOR_BIT) &&
           make_target(refr_flux_, kColor, G, G, store, VK_IMAGE_ASPECT_COLOR_BIT) &&
           make_target(refl_hit_,  kHit,   G, G, store, VK_IMAGE_ASPECT_COLOR_BIT) &&
           make_target(refl_flux_, kColor, G, G, store, VK_IMAGE_ASPECT_COLOR_BIT);
}

bool VulkanCausticsPass::create_buffers() {
    VkDevice vk = device_->get_device();
    VkSamplerCreateInfo sa{};
    sa.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sa.magFilter = sa.minFilter = VK_FILTER_LINEAR;
    sa.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sa.addressModeU = sa.addressModeV = sa.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(vk, &sa, nullptr, &sampler_) != VK_SUCCESS) return false;
    sa.magFilter = sa.minFilter = VK_FILTER_NEAREST;
    if (vkCreateSampler(vk, &sa, nullptr, &point_sampler_) != VK_SUCCESS) return false;

    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size  = sizeof(CausticUniforms);
    bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk, &bi, nullptr, &ubo_) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk, ubo_, &req);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; ai.allocationSize = req.size;
    ai.memoryTypeIndex = device_->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &ubo_memory_) != VK_SUCCESS) return false;
    vkBindBufferMemory(vk, ubo_, ubo_memory_, 0);

    bi.size  = kBoundsSize;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
               VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(vk, &bi, nullptr, &bounds_) != VK_SUCCESS) return false;
    vkGetBufferMemoryRequirements(vk, bounds_, &req);
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = device_->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &bounds_memory_) != VK_SUCCESS) return false;
    vkBindBufferMemory(vk, bounds_, bounds_memory_, 0);
    return true;
}

bool VulkanCausticsPass::create_render_passes() {
    VkDevice vk = device_->get_device();
    auto color_att = [](VkAttachmentDescription& a) {
        a = {};
        a.format = kColor; a.samples = VK_SAMPLE_COUNT_1_BIT;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; a.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    };
    auto depth_att = [](VkAttachmentDescription& a) {
        a = {};
        a.format = kDepth; a.samples = VK_SAMPLE_COUNT_1_BIT;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; a.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    };
    // In: last frame's readers are done (the photons' compute, the splats' vertex stage,
    // the lighting's fragments, the fog's compute) before this frame writes. Out: this
    // frame's writes are visible to the same readers.
    std::array<VkSubpassDependency, 2> dep{};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                          VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep[0].srcAccessMask = 0;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[1].srcSubpass = 0; dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    // colors 0: a depth-only pass (the receivers).
    auto make_rp = [&](uint32_t colors, bool with_depth, VkRenderPass& out) -> bool {
        std::array<VkAttachmentDescription, 4> at{};
        std::array<VkAttachmentReference, 3> refs{};
        for (uint32_t i = 0; i < colors; ++i) {
            color_att(at[i]);
            refs[i] = {i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        }
        VkAttachmentReference dref{colors, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        if (with_depth) depth_att(at[colors]);
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = colors; sub.pColorAttachments = refs.data();
        sub.pDepthStencilAttachment = with_depth ? &dref : nullptr;
        VkRenderPassCreateInfo rpi{};
        rpi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rpi.attachmentCount = colors + (with_depth ? 1u : 0u); rpi.pAttachments = at.data();
        rpi.subpassCount = 1; rpi.pSubpasses = &sub;
        rpi.dependencyCount = static_cast<uint32_t>(dep.size()); rpi.pDependencies = dep.data();
        return vkCreateRenderPass(vk, &rpi, nullptr, &out) == VK_SUCCESS;
    };
    if (!make_rp(3, true, caster_rp_) || !make_rp(1, true, back_rp_) || !make_rp(0, true, receiver_rp_) ||
        !make_rp(1, false, splat_rp_)) return false;
    return true;
}

bool VulkanCausticsPass::create_framebuffers() {
    VkDevice vk = device_->get_device();
    auto make_fb = [&](VkRenderPass rp, std::initializer_list<VkImageView> views, VkFramebuffer& out) -> bool {
        std::vector<VkImageView> v(views);
        VkFramebufferCreateInfo fbi{};
        fbi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO; fbi.renderPass = rp;
        fbi.attachmentCount = static_cast<uint32_t>(v.size()); fbi.pAttachments = v.data();
        fbi.width = made_; fbi.height = made_; fbi.layers = 1;
        return vkCreateFramebuffer(vk, &fbi, nullptr, &out) == VK_SUCCESS;
    };
    return make_fb(caster_rp_, {caster_normal_.view, caster_tint_.view, caster_absorb_.view, caster_depth_.view}, caster_fb_) &&
           make_fb(back_rp_, {back_normal_.view, back_depth_.view}, back_fb_) &&
           make_fb(receiver_rp_, {receiver_depth_.view}, receiver_fb_) &&
           make_fb(splat_rp_, {caustic_.view}, splat_fb_);
}

bool VulkanCausticsPass::create_descriptors() {
    VkDevice vk = device_->get_device();
    const VkShaderStageFlags all = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutBinding ub{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, all, nullptr};
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 1; li.pBindings = &ub;
    if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &ubo_layout_) != VK_SUCCESS) return false;
    // Photons: the block, 8 maps (casters 4, backs 2, receivers, the eye's depth), 4 images out,
    // where they landed (also the splats' draws: caustic_splat_args.comp).
    std::array<VkDescriptorSetLayoutBinding, 14> pb{};
    pb[0] = ub;
    for (uint32_t i = 1; i < 9; ++i)
        pb[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    for (uint32_t i = 9; i < 13; ++i)
        pb[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    pb[13] = {13, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    li.bindingCount = static_cast<uint32_t>(pb.size()); li.pBindings = pb.data();
    if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &photon_layout_) != VK_SUCCESS) return false;
    // Splats: the block, the photons' 4 images, and the corner of what they are drawn over.
    std::array<VkDescriptorSetLayoutBinding, 6> sb{};
    sb[0] = ub;
    for (uint32_t i = 1; i < 5; ++i)
        sb[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    sb[5] = {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    li.bindingCount = static_cast<uint32_t>(sb.size()); li.pBindings = sb.data();
    if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &splat_layout_) != VK_SUCCESS) return false;

    std::array<VkDescriptorPoolSize, 4> ps{};
    ps[0] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 3};
    ps[1] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 12};
    ps[2] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4};
    ps[3] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    VkDescriptorPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO; pi.maxSets = 3;
    pi.poolSizeCount = static_cast<uint32_t>(ps.size()); pi.pPoolSizes = ps.data();
    if (vkCreateDescriptorPool(vk, &pi, nullptr, &pool_) != VK_SUCCESS) return false;
    VkDescriptorSetLayout layouts[3] = {ubo_layout_, photon_layout_, splat_layout_};
    VkDescriptorSet sets[3] = {};
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO; ai.descriptorPool = pool_;
    ai.descriptorSetCount = 3; ai.pSetLayouts = layouts;
    if (vkAllocateDescriptorSets(vk, &ai, sets) != VK_SUCCESS) return false;
    ubo_set_ = sets[0]; photon_set_ = sets[1]; splat_set_ = sets[2];
    return true;
}

void VulkanCausticsPass::write_descriptors() {
    VkDevice vk = device_->get_device();
    VkDescriptorBufferInfo bi{ubo_, 0, sizeof(CausticUniforms)};
    const VkImageLayout ro = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkImageLayout dro = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    const VkImageLayout gen = VK_IMAGE_LAYOUT_GENERAL;
    // binding 8 (the eye's depth) waits for set_screen.
    std::array<VkDescriptorImageInfo, 7> maps{};
    maps[0] = {point_sampler_, caster_normal_.view, ro};
    maps[1] = {point_sampler_, caster_tint_.view, ro};
    maps[2] = {point_sampler_, caster_absorb_.view, ro};
    maps[3] = {point_sampler_, caster_depth_.view, dro};
    maps[4] = {point_sampler_, back_normal_.view, ro};
    maps[5] = {point_sampler_, back_depth_.view, dro};
    maps[6] = {point_sampler_, receiver_depth_.view, dro};
    std::array<VkDescriptorImageInfo, 4> out{};
    out[0] = {VK_NULL_HANDLE, refr_hit_.view, gen};
    out[1] = {VK_NULL_HANDLE, refr_flux_.view, gen};
    out[2] = {VK_NULL_HANDLE, refl_hit_.view, gen};
    out[3] = {VK_NULL_HANDLE, refl_flux_.view, gen};
    std::array<VkDescriptorImageInfo, 4> fetch{};
    for (uint32_t i = 0; i < 4; ++i) fetch[i] = {point_sampler_, out[i].imageView, gen};

    std::vector<VkWriteDescriptorSet> w;
    auto write = [&](VkDescriptorSet set, uint32_t binding, VkDescriptorType type,
                     const VkDescriptorImageInfo* img, const VkDescriptorBufferInfo* buf) {
        VkWriteDescriptorSet x{};
        x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; x.dstSet = set; x.dstBinding = binding;
        x.descriptorCount = 1; x.descriptorType = type; x.pImageInfo = img; x.pBufferInfo = buf;
        w.push_back(x);
    };
    write(ubo_set_, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &bi);
    write(photon_set_, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &bi);
    for (uint32_t i = 0; i < 7; ++i) write(photon_set_, 1 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &maps[i], nullptr);
    for (uint32_t i = 0; i < 4; ++i) write(photon_set_, 9 + i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &out[i], nullptr);
    write(splat_set_, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &bi);
    for (uint32_t i = 0; i < 4; ++i) write(splat_set_, 1 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &fetch[i], nullptr);
    VkDescriptorBufferInfo bb{bounds_, 0, kBoundsSize};
    write(photon_set_, 13, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bb);
    write(splat_set_, 5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bb);
    vkUpdateDescriptorSets(vk, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
}

bool VulkanCausticsPass::create_pipelines(VkDescriptorSetLayout material_layout) {
    VkDevice vk = device_->get_device();
    auto vert   = shaders_->create_from_spirv(kTransparentVertSpv, kTransparentVertSpv_size, ShaderStage::Vertex, "caustic_caster.vert");
    auto caster = shaders_->create_from_spirv(kCausticCasterFragSpv, kCausticCasterFragSpv_size, ShaderStage::Fragment, "caustic_caster.frag");
    auto back   = shaders_->create_from_spirv(kCausticBackFragSpv, kCausticBackFragSpv_size, ShaderStage::Fragment, "caustic_back.frag");
    auto svert  = shaders_->create_from_spirv(kCausticSplatVertSpv, kCausticSplatVertSpv_size, ShaderStage::Vertex, "caustic_splat.vert");
    auto sfrag  = shaders_->create_from_spirv(kCausticSplatFragSpv, kCausticSplatFragSpv_size, ShaderStage::Fragment, "caustic_splat.frag");
    auto rvert  = shaders_->create_from_spirv(kShadowCasterVertSpv, kShadowCasterVertSpv_size, ShaderStage::Vertex, "caustic_receiver.vert");
    auto rfrag  = shaders_->create_from_spirv(kShadowCasterFragSpv, kShadowCasterFragSpv_size, ShaderStage::Fragment, "caustic_receiver.frag");
    auto comp   = shaders_->create_from_spirv(kCausticPhotonsCompSpv, kCausticPhotonsCompSpv_size, ShaderStage::Compute, "caustic_photons.comp");
    auto args   = shaders_->create_from_spirv(kCausticSplatArgsCompSpv, kCausticSplatArgsCompSpv_size, ShaderStage::Compute, "caustic_splat_args.comp");
    if (!vert || !caster || !back || !svert || !sfrag || !rvert || !rfrag || !comp || !args) return false;

    // Layouts: the casters (the block, the material), the receivers (the material, an mvp),
    // the photons (their set, the grid), the splats (their set, branch and sizes).
    VkPipelineLayoutCreateInfo pli{};
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkDescriptorSetLayout caster_sets[2] = {ubo_layout_, material_layout};
    VkPushConstantRange cpr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(CasterPush)};
    pli.setLayoutCount = 2; pli.pSetLayouts = caster_sets; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &cpr;
    if (vkCreatePipelineLayout(vk, &pli, nullptr, &caster_layout_) != VK_SUCCESS) return false;
    VkPushConstantRange rpr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(glm::mat4)};
    pli.setLayoutCount = 1; pli.pSetLayouts = &material_layout; pli.pPushConstantRanges = &rpr;
    if (vkCreatePipelineLayout(vk, &pli, nullptr, &receiver_layout_) != VK_SUCCESS) return false;
    VkPushConstantRange ppr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PhotonPush)};
    pli.pSetLayouts = &photon_layout_; pli.pPushConstantRanges = &ppr;
    if (vkCreatePipelineLayout(vk, &pli, nullptr, &photon_pipeline_layout_) != VK_SUCCESS) return false;
    VkPushConstantRange spr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(SplatPush)};
    pli.pSetLayouts = &splat_layout_; pli.pPushConstantRanges = &spr;
    if (vkCreatePipelineLayout(vk, &pli, nullptr, &splat_pipeline_layout_) != VK_SUCCESS) return false;

    VkComputePipelineCreateInfo cpi{};
    cpi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cpi.stage.module = comp->handle; cpi.stage.pName = "main";
    cpi.layout = photon_pipeline_layout_;
    if (vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &cpi, nullptr, &photon_pipeline_) != VK_SUCCESS) return false;
    cpi.stage.module = args->handle;   // the photons' set and push range (a rectangle: 16 bytes)
    if (vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &cpi, nullptr, &args_pipeline_) != VK_SUCCESS) return false;

    const Mesh::ColoredInput input(*device_);   // the casters' vertex stage takes the colours too
    const VkPipelineVertexInputStateCreateInfo& mesh_vi = input.info;
    VkPipelineVertexInputStateCreateInfo no_vi{};
    no_vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo tris{};
    tris.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    tris.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineInputAssemblyStateCreateInfo strip = tris;
    strip.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    std::array<VkDynamicState, 2> dyn_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2; dyn.pDynamicStates = dyn_states.data();
    std::vector<VkDynamicState> mesh_states(dyn_states.begin(), dyn_states.end());
    mesh_states.insert(mesh_states.end(), input.stride_state.begin(), input.stride_state.end());
    VkPipelineDynamicStateCreateInfo mesh_dyn = dyn;
    mesh_dyn.dynamicStateCount = static_cast<uint32_t>(mesh_states.size()); mesh_dyn.pDynamicStates = mesh_states.data();
    VkPipelineViewportStateCreateInfo vp{};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO; vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO; rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = VK_TRUE; depth.depthWriteEnable = VK_TRUE; depth.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineDepthStencilStateCreateInfo no_depth{};
    no_depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    VkPipelineColorBlendAttachmentState opaque{};
    opaque.colorWriteMask = 0xF;
    std::array<VkPipelineColorBlendAttachmentState, 3> three{opaque, opaque, opaque};
    VkPipelineColorBlendStateCreateInfo cb3{};
    cb3.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO; cb3.attachmentCount = 3; cb3.pAttachments = three.data();
    VkPipelineColorBlendStateCreateInfo cb1 = cb3;
    cb1.attachmentCount = 1;
    VkPipelineColorBlendStateCreateInfo cb0 = cb3;
    cb0.attachmentCount = 0; cb0.pAttachments = nullptr;
    VkPipelineColorBlendAttachmentState add{};
    add.colorWriteMask = 0xF; add.blendEnable = VK_TRUE;
    add.srcColorBlendFactor = add.dstColorBlendFactor = VK_BLEND_FACTOR_ONE; add.colorBlendOp = VK_BLEND_OP_ADD;
    add.srcAlphaBlendFactor = add.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE; add.alphaBlendOp = VK_BLEND_OP_ADD;
    VkPipelineColorBlendStateCreateInfo cb_add = cb1;
    cb_add.pAttachments = &add;

    auto stages = [](VkShaderModule v, VkShaderModule f) {
        std::array<VkPipelineShaderStageCreateInfo, 2> st{};
        st[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = v; st[0].pName = "main";
        st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = f; st[1].pName = "main";
        return st;
    };
    VkGraphicsPipelineCreateInfo gp{};
    gp.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp.stageCount = 2; gp.pViewportState = &vp; gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms; gp.pDynamicState = &dyn; gp.subpass = 0;

    auto st = stages(vert->handle, caster->handle);
    gp.pStages = st.data(); gp.pVertexInputState = &mesh_vi; gp.pInputAssemblyState = &tris; gp.pDynamicState = &mesh_dyn;
    gp.pDepthStencilState = &depth; gp.pColorBlendState = &cb3;
    gp.layout = caster_layout_; gp.renderPass = caster_rp_;
    if (vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr, &caster_pipeline_) != VK_SUCCESS) return false;

    st = stages(vert->handle, back->handle);
    gp.pStages = st.data(); gp.pColorBlendState = &cb1; gp.renderPass = back_rp_;
    if (vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr, &back_pipeline_) != VK_SUCCESS) return false;

    // The receivers: the shadow caster's depth, no colour, and no depth bias -- the
    // photons need where the surfaces ARE. Depth only (0.9.39): no fragment shader --
    // cut-out surfaces are never receivers (record), so its alpha test had nothing to
    // test, and it ran 6-9 million times a frame at 2048.
    st = stages(rvert->handle, rfrag->handle);
    gp.stageCount = 1;
    gp.pStages = st.data(); gp.pColorBlendState = &cb0;
    gp.layout = receiver_layout_; gp.renderPass = receiver_rp_;
    const VkResult rr = vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr, &receiver_pipeline_);
    gp.stageCount = 2;
    if (rr != VK_SUCCESS) return false;

    st = stages(svert->handle, sfrag->handle);
    gp.pStages = st.data(); gp.pVertexInputState = &no_vi; gp.pInputAssemblyState = &strip; gp.pDynamicState = &dyn;
    gp.pDepthStencilState = &no_depth; gp.pColorBlendState = &cb_add;
    gp.layout = splat_pipeline_layout_; gp.renderPass = splat_rp_;
    return vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr, &splat_pipeline_) == VK_SUCCESS;
}

bool VulkanCausticsPass::fit(const std::vector<DrawItem>& casters, const std::vector<AABB>& extra_bounds,
                             const SunSpace& sun) {
    resting_ = may_rest(casters, extra_bounds, sun);
    if (resting_) {
        ++rested_;
        return true;
    }
    rested_ = 0;
    made_at_ = sun.time;
    made_of_ = casters.size();
    sun_ = sun;
    active_ = false;
    uniforms_ = CausticUniforms{};
    if (casters.empty() && extra_bounds.empty()) return false;

    // The casters in the sun's light space.
    glm::vec2 lo(1e30f), hi(-1e30f);
    auto add = [&](const AABB& b) {
        if (b.is_degenerate()) return;
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 c((i & 1) ? b.max.x : b.min.x, (i & 2) ? b.max.y : b.min.y, (i & 4) ? b.max.z : b.min.z);
            const glm::vec3 v = glm::vec3(sun.view * glm::vec4(c, 1.0f));
            lo = glm::min(lo, glm::vec2(v)); hi = glm::max(hi, glm::vec2(v));
        }
    };
    for (const DrawItem& d : casters)
        if (d.mesh) add(d.mesh->bounding_box().transform(d.model));
    for (const AABB& b : extra_bounds) add(b);
    if (hi.x < lo.x) return false;
    only_water_ = casters.empty();
    water_top_ = -1e30f;
    for (const AABB& b : extra_bounds) water_top_ = std::max(water_top_, b.max.y);
    // Near the camera only (range_).
    const glm::vec2 eye = glm::vec2(sun.view * glm::vec4(sun.camera, 1.0f));
    lo = glm::max(lo, eye - range_);
    hi = glm::min(hi, eye + range_);
    if (hi.x <= lo.x || hi.y <= lo.y) return false;
    const glm::vec2 caster_lo = lo, caster_hi = hi;
    // What they bend or throw lands beside them; and the receivers are what the shadow sees.
    // (Water bends light toward straight down: its own footprint and a little.)
    const float margin = only_water_ ? 2.0f : std::max(2.0f, 0.15f * std::max(hi.x - lo.x, hi.y - lo.y));
    lo = glm::max(lo - margin, glm::vec2(-sun.half_extent));
    hi = glm::min(hi + margin, glm::vec2(sun.half_extent));
    if (hi.x <= lo.x || hi.y <= lo.y) return false;

    // Square, in whole 2 m steps (a box that grows a little does not rescale the map),
    // its centre on its own texels (a still caster's caustic keeps to the same texels).
    float side = std::max({hi.x - lo.x, hi.y - lo.y, 4.0f});
    side = std::min(std::ceil(side / 2.0f) * 2.0f, 2.0f * sun.half_extent);
    side_ = side;
    const float texel = side / static_cast<float>(resolution_);
    glm::vec2 c = 0.5f * (lo + hi);
    c = glm::floor(c / texel) * texel;
    // The casters' cells in the photon grid, a cell of border around them: only these send
    // photons (a lone glass on a wide box is a sliver of the grid).
    {
        const glm::vec2 box_lo = c - 0.5f * side;
        const float g = static_cast<float>(grid_);
        const glm::ivec2 a = glm::ivec2(glm::floor((caster_lo - box_lo) / side * g)) - 1;
        const glm::ivec2 b = glm::ivec2(glm::ceil((caster_hi - box_lo) / side * g)) + 1;
        const glm::ivec2 top(static_cast<int>(grid_) - 1);
        rect_ = glm::ivec4(glm::clamp(a, glm::ivec2(0), top), glm::clamp(b, glm::ivec2(0), top));
    }
    box_lo_ = c - 0.5f * side;
    box_hi_ = c + 0.5f * side;
    caster_view_ = sun.view;
    caster_proj_ = glm::orthoZO(c.x - 0.5f * side, c.x + 0.5f * side, c.y - 0.5f * side, c.y + 0.5f * side,
                                sun.near_z, sun.far_z);
    const glm::mat4 vp = caster_proj_ * caster_view_;
    const float depth_m = sun.far_z - sun.near_z;
    // w: GWS_CAUSTICS_DEBUG (1 the screen's caustics, 2 the sun's through the casters).
    const float debug_view = static_cast<float>(::gws::live::int_or(::gws::live::CausticsDebug, 0));
    uniforms_.caster_vp     = vp;
    uniforms_.caster_inv_vp = glm::inverse(vp);
    uniforms_.shadow_vp     = sun.view_proj;
    uniforms_.sun_dir       = glm::vec4(glm::normalize(sun.direction), 0.0f);
    uniforms_.params        = glm::vec4(1.0f, static_cast<float>(resolution_), depth_m, debug_view);
    uniforms_.params2       = glm::vec4(40.0f, 0.02f / depth_m, 0.1f / depth_m, 0.0f);
    uniforms_.cam_vp        = sun.camera_view_proj;
    uniforms_.cam_inv_vp    = glm::inverse(sun.camera_view_proj);
    uniforms_.cam_pos       = glm::vec4(sun.camera, 1.0f);
    active_ = true;
    return true;
}

bool VulkanCausticsPass::may_rest(const std::vector<DrawItem>& casters, const std::vector<AABB>& extra_bounds,
                                  const SunSpace& sun) const {
    constexpr float    kEvery = 0.018f;   // s: every other frame at 60 a second, each one at 50
    constexpr uint32_t kMost  = 3;        // a clock that stands still, or very many frames
    if (!active_ || !readied_ || made_ != resolution_ || rested_ >= kMost) return false;
    if (sun.time < made_at_ || sun.time - made_at_ > kEvery) return false;
    if (casters.size() != made_of_ || extra_bounds.empty() != (water_top_ < -1e29f)) return false;
    if (glm::dot(glm::normalize(sun.direction), glm::normalize(sun_.direction)) < 0.9999999f) return false;
    if (glm::distance(sun.camera, sun_.camera) > 1.0f) return false;
    for (const DrawItem& d : casters)
        if (d.moved != 0 || (d.mesh && d.mesh->shape_changes())) return false;
    return true;
}

bool VulkanCausticsPass::in_box(const DrawItem& d) const {
    if (!active_ || !d.mesh) return false;
    const AABB& bb = d.mesh->bounding_box();
    const glm::vec3 half = (bb.max - bb.min) * 0.5f;
    const float scale = std::max({glm::length(glm::vec3(d.model[0])), glm::length(glm::vec3(d.model[1])),
                                  glm::length(glm::vec3(d.model[2]))});
    const float r = glm::length(half) * scale;
    const glm::vec2 v(caster_view_ * (d.model * glm::vec4((bb.min + bb.max) * 0.5f, 1.0f)));
    // Wholly inside: a caster half out of the box would lose the half of its shadow
    // outside it.
    return v.x - r >= box_lo_.x && v.x + r <= box_hi_.x && v.y - r >= box_lo_.y && v.y + r <= box_hi_.y;
}

void VulkanCausticsPass::set_screen(VkImageView scene_depth, uint32_t width, uint32_t height) {
    if (!device_ || scene_depth == VK_NULL_HANDLE || width == 0 || height == 0) return;
    VkDevice vk = device_->get_device();
    if (screen_fb_) { vkDestroyFramebuffer(vk, screen_fb_, nullptr); screen_fb_ = VK_NULL_HANDLE; }
    free_target(screen_);
    readied_ = false;
    scene_depth_ = scene_depth;
    scene_w_ = width;
    scene_h_ = height;
    const bool full = at_full_size() && resolution_ > kStandIn;   // a pass that is off is never more than that
    screen_w_ = full ? std::max(1u, width / 2) : 1u;
    screen_h_ = full ? std::max(1u, height / 2) : 1u;
    if (!make_target(screen_, kColor, screen_w_, screen_h_,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
        return;
    // The splats' render pass, on a screen-sized target: same format, compatible.
    VkFramebufferCreateInfo fbi{};
    fbi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO; fbi.renderPass = splat_rp_;
    fbi.attachmentCount = 1; fbi.pAttachments = &screen_.view;
    fbi.width = screen_w_; fbi.height = screen_h_; fbi.layers = 1;
    if (vkCreateFramebuffer(vk, &fbi, nullptr, &screen_fb_) != VK_SUCCESS) return;

    VkDescriptorImageInfo info{point_sampler_, scene_depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w.dstSet = photon_set_; w.dstBinding = 8;
    w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &info;
    vkUpdateDescriptorSets(vk, 1, &w, 0, nullptr);
}

void VulkanCausticsPass::record(VkCommandBuffer cmd, const std::vector<DrawItem>& casters,
                                const SunShadows::Casters& receivers,
                                const std::function<void(VkCommandBuffer)>& extra,
                                const std::function<void(const char*)>& step) {
    if (!device_ || cmd == VK_NULL_HANDLE || screen_fb_ == VK_NULL_HANDLE) return;   // set_screen first
    if (std::exchange(resting_, false)) return;
    const glm::mat4 vp = caster_proj_ * caster_view_;

    // The receivers in the box (in the light's xy), and the highest of them: a photon
    // heading for the sun above that can land on nothing.
    static std::vector<const DrawItem*> in_box;
    in_box.clear();
    float top_depth = 1.0f;
    if (active_) {
        const glm::mat4 inv_proj = glm::inverse(caster_proj_);
        const glm::vec2 a = glm::vec2(inv_proj * glm::vec4(-1.0f, -1.0f, 0.0f, 1.0f));
        const glm::vec2 b = glm::vec2(inv_proj * glm::vec4(1.0f, 1.0f, 0.0f, 1.0f));
        const glm::vec2 box_lo = glm::min(a, b), box_hi = glm::max(a, b);
        // A sphere per draw (its box's centre and half-diagonal, scaled): one transform,
        // not eight -- this runs over every shadow caster, thousands with foliage.
        const glm::mat4 lv_model_base = caster_view_;
        for (const auto& list : receivers.lists) for (const DrawItem& d : list) {
            if (!d.mesh || !d.casts_shadow) continue;
            // Cut-out and blended surfaces (grass, leaves, cards) are not where caustics
            // land -- what they hide from the sun their shadow already hides -- and they are
            // most of a landscape's draws.
            if (d.is_blend || (d.material && d.material->params().emissive_factor.a > 0.0f)) continue;
            const AABB& bb = d.mesh->bounding_box();
            // Only water throws caustics: its light goes DOWN into it, so a receiver wholly
            // above the highest water surface can catch none of it (and the lighting's test
            // of what is first under the casters does not need it either) -- the trees,
            // rocks and walls on land, most of a landscape.
            if (only_water_ && d.mesh->bounding_box().transform(d.model).min.y > water_top_ + 0.1f) continue;
            const glm::vec3 half = (bb.max - bb.min) * 0.5f;
            const float scale = std::max({glm::length(glm::vec3(d.model[0])), glm::length(glm::vec3(d.model[1])),
                                          glm::length(glm::vec3(d.model[2]))});
            const float radius = glm::length(half) * scale;
            const glm::vec3 v(lv_model_base * (d.model * glm::vec4((bb.min + bb.max) * 0.5f, 1.0f)));
            if (v.x + radius < box_lo.x || v.x - radius > box_hi.x || v.y + radius < box_lo.y || v.y - radius > box_hi.y)
                continue;
            if (receivers.leave_out && receivers.leave_out(d)) continue;
            in_box.push_back(&d);
            // view z is negative: the nearest the sun is the largest
            top_depth = std::min(top_depth, (-(v.z + radius) - sun_.near_z) / (sun_.far_z - sun_.near_z));
        }
    }
    uniforms_.params2.w = std::clamp(top_depth, 0.0f, 1.0f) - uniforms_.params2.y;
    {
        static uint32_t n = 0;
        if (active_ && (n++ % 300) == 0)
            spdlog::debug("[caustics] {} caster draw(s), {} receiver draw(s), {} in the box ({:.0f} m)",
                          casters.size(), receivers.lists[0].size(), in_box.size(), side_);
    }
    if (!active_) uniforms_.params.x = 0.0f;
    uniforms_.drawn = glm::vec4(drawn_part().share(), 0.0f, 0.0f);
    cmd_update_uniform(cmd, ubo_, &uniforms_, sizeof(uniforms_));
    // Off: the readers only need the images in their layouts, which the first run left.
    if (!active_ && readied_) return;

    auto begin = [&](VkRenderPass rp, VkFramebuffer fb, uint32_t colors, bool depth, uint32_t w, uint32_t h) {
        std::array<VkClearValue, 4> clears{};
        for (uint32_t i = 0; i < colors; ++i) clears[i].color = {{0.0f, 0.0f, 0.0f, 0.0f}};
        if (depth) clears[colors].depthStencil = {1.0f, 0};
        VkRenderPassBeginInfo rb{};
        rb.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO; rb.renderPass = rp; rb.framebuffer = fb;
        rb.renderArea.extent = {w, h};
        rb.clearValueCount = colors + (depth ? 1u : 0u); rb.pClearValues = clears.data();
        vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport v{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
        VkRect2D s{{0, 0}, {w, h}};
        vkCmdSetViewport(cmd, 0, 1, &v);
        vkCmdSetScissor(cmd, 0, 1, &s);
    };
    auto draw_meshes = [&](bool volumes_only) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, caster_layout_, 0, 1, &ubo_set_, 0, nullptr);
        const Material* last_mat = nullptr;
        const Mesh* last_mesh = nullptr;
        for (const DrawItem& d : casters) {
            if (!d.mesh || !d.material) continue;
            if (volumes_only && (d.material->params().transmission.x <= 0.0f ||
                                 d.material->params().transmission.y <= 0.0f)) continue;
            if (d.material != last_mat) { d.material->bind(cmd, caster_layout_, 1); last_mat = d.material; }
            if (d.mesh != last_mesh) { d.mesh->bind(cmd); last_mesh = d.mesh; }
            CasterPush pc{vp * d.model, d.model};
            vkCmdPushConstants(cmd, caster_layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
            d.mesh->draw_submesh(cmd, d.submesh_index, 0);
        }
    };
    const uint32_t R = made_;   // the full size when something throws caustics (make_room)
    // GWS_CAUSTICS_SKIP=casters|receivers|photons|splats (measurement): a stage records
    // nothing (its render pass still clears, so the readers stay valid).
    static const std::string skip = [] { const char* e = std::getenv("GWS_CAUSTICS_SKIP"); return std::string(e ? e : ""); }();
    const bool do_casters = skip.find("casters") == std::string::npos;
    const bool do_receivers = skip.find("receivers") == std::string::npos;
    const bool do_photons = skip.find("photons") == std::string::npos;
    const bool do_splats = skip.find("splats") == std::string::npos;

    auto next = [&](const char* name) { if (step) step(name); };
    // 2. What the sun sees of the casters.
    next("casters");
    begin(caster_rp_, caster_fb_, 3, true, R, R);
    if (active_ && do_casters) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, caster_pipeline_);
        draw_meshes(false);
        if (extra) extra(cmd);
    }
    vkCmdEndRenderPass(cmd);
    // 3. The backs of the volumes.
    next("backs");
    begin(back_rp_, back_fb_, 1, true, R, R);
    if (active_) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, back_pipeline_);
        draw_meshes(true);
    }
    vkCmdEndRenderPass(cmd);
    // 4. The receivers: the opaque scene in the box, from the sun -- each draw at the
    // G-buffer's LOD tier, so it is the surface the eye sees.
    next("receivers");
    begin(receiver_rp_, receiver_fb_, 0, true, R, R);
    if (active_ && do_receivers) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, receiver_pipeline_);
        const Mesh* last_mesh = nullptr;
        for (const DrawItem* dp : in_box) {
            const DrawItem& d = *dp;
            // No material: depth only (no fragment shader reads it).
            if (d.mesh != last_mesh) { d.mesh->bind(cmd); last_mesh = d.mesh; }
            const glm::mat4 mvp = vp * d.model;
            vkCmdPushConstants(cmd, receiver_layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(mvp), &mvp);
            const AABB& bb = d.mesh->bounding_box();
            const glm::vec3 centre = glm::vec3(d.model * glm::vec4((bb.min + bb.max) * 0.5f, 1.0f));
            const size_t lod = d.mesh->select_lod(d.submesh_index,
                                                  d.mesh->lod_distance(glm::length(centre - sun_.camera), d.model));
            d.mesh->draw_submesh(cmd, d.submesh_index, lod);
        }
    }
    vkCmdEndRenderPass(cmd);

    // 5. The photons, once each. Their four images live in GENERAL: written here, read
    // by the splats' vertex stage. The eye's depth was written by the G-buffer.
    next("photons");
    {
        // Where the photons land, reset: the last frame's splats read its draws first.
        VkBufferMemoryBarrier war{};
        war.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        war.srcAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
        war.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        war.srcQueueFamilyIndex = war.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        war.buffer = bounds_; war.offset = 0; war.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &war, 0, nullptr);
        vkCmdFillBuffer(cmd, bounds_, kBoundsLo, 24, 0xFFFFFFFFu);
        vkCmdFillBuffer(cmd, bounds_, kBoundsHi, 24, 0u);
        VkBufferMemoryBarrier raw = war;
        raw.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        raw.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 1, &raw, 0, nullptr);
    }
    {
        std::array<VkImageMemoryBarrier, 4> ib{};
        const Target* photon_images[4] = {&refr_hit_, &refr_flux_, &refl_hit_, &refl_flux_};
        for (uint32_t i = 0; i < 4; ++i) {
            ib[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            ib[i].oldLayout = readied_ ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
            ib[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ib[i].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            ib[i].dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            ib[i].srcQueueFamilyIndex = ib[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ib[i].image = photon_images[i]->image;
            ib[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        }
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr,
                             static_cast<uint32_t>(ib.size()), ib.data());
    }
    if (active_ && do_photons) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, photon_pipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, photon_pipeline_layout_, 0, 1, &photon_set_, 0, nullptr);
        PhotonPush pp{static_cast<int32_t>(grid_), 0, glm::ivec2(rect_.x, rect_.y)};
        vkCmdPushConstants(cmd, photon_pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pp), &pp);
        const uint32_t w = static_cast<uint32_t>(rect_.z - rect_.x + 1), h = static_cast<uint32_t>(rect_.w - rect_.y + 1);
        vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
    }
    {
        // The splats' draws from where the photons landed (empty when none did).
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, args_pipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, photon_pipeline_layout_, 0, 1, &photon_set_, 0, nullptr);
        const glm::ivec4 rect = rect_;
        vkCmdPushConstants(cmd, photon_pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rect), &rect);
        vkCmdDispatch(cmd, 1, 1, 1);
    }
    {
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    // 6. The splats: what passed through and what was reflected onto what the sun sees,
    // into the caustic map; what was reflected where it cannot see, onto the screen.
    next("splats");
    auto splat = [&](VkFramebuffer fb, uint32_t w, uint32_t h, std::initializer_list<int32_t> branches, float size) {
        begin(splat_rp_, fb, 1, false, w, h);
        if (active_ && do_splats) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, splat_pipeline_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, splat_pipeline_layout_, 0, 1, &splat_set_, 0, nullptr);
            // A strip of 2 vertices per photon along each row, one instance per row -- over
            // the rectangle where this branch's photons landed (0.9.39: it was the whole
            // casters' box, 2 million vertices a branch, most of them landing nowhere).
            // caustic_splat_args.comp wrote the draw; the vertex shader adds its corner.
            for (int32_t branch : branches) {
                SplatPush pc{branch, static_cast<int32_t>(grid_), size, 0.0f, rect_};
                vkCmdPushConstants(cmd, splat_pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                   0, sizeof(pc), &pc);
                vkCmdDrawIndirect(cmd, bounds_, kBoundsDraws + 16u * static_cast<VkDeviceSize>(branch), 1, 16);
            }
        }
        vkCmdEndRenderPass(cmd);
    };
    // Reflected onto what the sun sees: only something other than water does that (water's
    // reflection goes to the screen) -- skipped, it would run every photon for nothing.
    const bool other_reflects = !casters.empty();
    if (other_reflects) splat(splat_fb_, R, R, {0, 1}, static_cast<float>(R));
    else                splat(splat_fb_, R, R, {0}, static_cast<float>(R));
    const VkExtent2D filled = drawn(screen_w_, screen_h_);
    splat(screen_fb_, filled.width, filled.height, {2}, side_);
    readied_ = true;
}

}  // namespace gws::renderer::gpu
