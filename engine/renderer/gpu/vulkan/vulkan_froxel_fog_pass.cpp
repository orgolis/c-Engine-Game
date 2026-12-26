/**
 * @file vulkan_froxel_fog_pass.cpp
 * @brief Froxel volumetric fog — see vulkan_froxel_fog_pass.h.
 */

#include "vulkan_froxel_fog_pass.h"
#include "vulkan_inline_update.h"   // per-frame UBO data in the command stream
#include "vulkan_device.h"
#include "vulkan_g_buffer.h"
#include "froxel_fog_spirv.h"

#include <spdlog/spdlog.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <cstdint>
#include "profiler/profiler.h"
#include "profiler/live_switches.h"   // debug switches, changeable live

namespace gws::renderer::gpu {

namespace {
constexpr uint32_t kFroxelX = 160;
constexpr uint32_t kFroxelY = 90;
constexpr uint32_t kFroxelZ = 64;
constexpr uint32_t kMaxVolumes = 16;   // froxel_scatter.comp's MAX_VOLUMES

// Must match froxel_scatter.comp's FroxelUBO (std140); the integrate and composite
// stages read its first eight members.
struct FroxelUBO {
    glm::mat4 inv_view_proj;
    glm::mat4 prev_view_proj;
    glm::mat4 shadow_matrix;
    glm::vec4 cam_pos;       // xyz + light_count
    glm::vec4 prev_cam_pos;  // xyz + history weight (0: none)
    glm::vec4 sun_dir;       // xyz + anisotropy
    glm::vec4 sun_color;     // rgb + sun_intensity
    glm::vec4 fog;           // density, height_base, height_falloff, far
    glm::vec4 ambient;       // rgb + local_intensity
    glm::vec4 albedo;        // rgb + back-scatter share
    glm::vec4 noise;         // amount, scale, time, jitter
    glm::vec4 wind;          // xyz + shadow bias
    glm::vec4 cloud;         // centre x, z, half extent, on
    glm::vec4 counts;        // volumes
    glm::vec4 volumes[kMaxVolumes * 6];
};

VkShaderModule make_module(VkDevice dev, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{};
    ci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = bytes;
    ci.pCode    = code;
    VkShaderModule m = VK_NULL_HANDLE;
    return vkCreateShaderModule(dev, &ci, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}

// The radical inverse in base 2: an even spread of depths inside a froxel over frames.
float halton2(uint32_t i) {
    float f = 1.0f, r = 0.0f;
    for (++i; i > 0; i >>= 1) { f *= 0.5f; if (i & 1u) r += f; }
    return r;
}
}  // namespace

VulkanFroxelFogPass::~VulkanFroxelFogPass() { destroy(); }

std::unique_ptr<VulkanFroxelFogPass> VulkanFroxelFogPass::create(
    VulkanDevice* device, VulkanGBuffer* g_buffer,
    VkImageView hdr_color_view, VkFormat hdr_format,
    VkImageView shadow_view, VkSampler shadow_sampler,
    VkBuffer light_buffer, uint32_t width, uint32_t height) {
    GWS_PROFILE_ZONE("VulkanFroxelFogPass::create");
    auto pass = std::make_unique<VulkanFroxelFogPass>();
    if (!pass->initialize(device, g_buffer, hdr_color_view, hdr_format,
                          shadow_view, shadow_sampler, light_buffer, width, height)) {
        spdlog::error("VulkanFroxelFogPass: initialization failed");
        return nullptr;
    }
    spdlog::info("VulkanFroxelFogPass created ({}x{}, froxels {}x{}x{})",
                 width, height, kFroxelX, kFroxelY, kFroxelZ);
    return pass;
}

bool VulkanFroxelFogPass::create_volume(VkImage& img, VkDeviceMemory& mem,
                                        VkImageView& view) {
    VkDevice vk = device_->get_device();
    VkImageCreateInfo ii{};
    ii.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType     = VK_IMAGE_TYPE_3D;
    ii.format        = VK_FORMAT_R16G16B16A16_SFLOAT;
    if (full_) ii.extent = {kFroxelX, kFroxelY, kFroxelZ};
    else       ii.extent = {1, 1, 1};
    ii.mipLevels     = 1;
    ii.arrayLayers   = 1;
    ii.samples       = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ii.usage         = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ii.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &img) != VK_SUCCESS) return false;

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(vk, img, &req);
    VkMemoryAllocateInfo ai{};
    ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = device_->find_memory_type(
        req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &mem) != VK_SUCCESS) return false;
    vkBindImageMemory(vk, img, mem, 0);

    VkImageViewCreateInfo vi{};
    vi.sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image                       = img;
    vi.viewType                    = VK_IMAGE_VIEW_TYPE_3D;
    vi.format                      = VK_FORMAT_R16G16B16A16_SFLOAT;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    return vkCreateImageView(vk, &vi, nullptr, &view) == VK_SUCCESS;
}

bool VulkanFroxelFogPass::create_volumes(bool full) {
    full_ = full;
    volumes_initialized_ = false;
    history_valid_ = false;
    for (int i = 0; i < 2; ++i)
        if (!create_volume(scatter_image_[i], scatter_memory_[i], scatter_view_[i])) return false;
    return create_volume(integrated_image_, integrated_memory_, integrated_view_);
}

void VulkanFroxelFogPass::destroy_volumes() {
    VkDevice vk = device_->get_device();
    for (int i = 0; i < 2; ++i) {
        if (scatter_view_[i])   vkDestroyImageView(vk, scatter_view_[i], nullptr);
        if (scatter_image_[i])  vkDestroyImage(vk, scatter_image_[i], nullptr);
        if (scatter_memory_[i]) vkFreeMemory(vk, scatter_memory_[i], nullptr);
        scatter_view_[i] = VK_NULL_HANDLE; scatter_image_[i] = VK_NULL_HANDLE; scatter_memory_[i] = VK_NULL_HANDLE;
    }
    if (integrated_view_)   vkDestroyImageView(vk, integrated_view_, nullptr);
    if (integrated_image_)  vkDestroyImage(vk, integrated_image_, nullptr);
    if (integrated_memory_) vkFreeMemory(vk, integrated_memory_, nullptr);
    integrated_view_ = VK_NULL_HANDLE; integrated_image_ = VK_NULL_HANDLE; integrated_memory_ = VK_NULL_HANDLE;
}

// The volumes in the sets. Parity i writes scatter i and reads the other as its history.
void VulkanFroxelFogPass::write_volumes() {
    const VkDescriptorImageInfo integrated{VK_NULL_HANDLE, integrated_view_, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorImageInfo sampled{volume_sampler_, integrated_view_, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo scatter[2], history[2];
    std::array<VkWriteDescriptorSet, 9> w{};
    uint32_t n = 0;
    const auto add = [&](VkDescriptorSet set, uint32_t binding, VkDescriptorType type, const VkDescriptorImageInfo* image) {
        w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[n].dstSet = set; w[n].dstBinding = binding;
        w[n].descriptorCount = 1; w[n].descriptorType = type; w[n].pImageInfo = image;
        ++n;
    };
    for (int i = 0; i < 2; ++i) {
        scatter[i] = {VK_NULL_HANDLE, scatter_view_[i], VK_IMAGE_LAYOUT_GENERAL};
        history[i] = {volume_sampler_, scatter_view_[1 - i], VK_IMAGE_LAYOUT_GENERAL};
        add(scatter_set_[i], 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &scatter[i]);
        add(scatter_set_[i], 4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &history[i]);
        add(integrate_set_[i], 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &scatter[i]);
        add(integrate_set_[i], 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &integrated);
    }
    add(composite_set_, 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &sampled);
    vkUpdateDescriptorSets(device_->get_device(), n, w.data(), 0, nullptr);
}

bool VulkanFroxelFogPass::make_room(bool runs) {
    constexpr uint32_t kIdleFrames = 1200;
    runs = runs || ::gws::live::on(::gws::live::KeepTargets);
    idle_frames_ = runs ? 0 : idle_frames_ + 1;
    const bool full = runs || (full_ && idle_frames_ < kIdleFrames);
    if (full == full_) return false;
    GWS_PROFILE_ZONE("froxel_fog.make_room");
    vkDeviceWaitIdle(device_->get_device());
    destroy_volumes();
    if (!create_volumes(full)) spdlog::error("VulkanFroxelFogPass: its volumes could not be made");
    write_volumes();
    spdlog::info("[fog] volumes {}", full ? "made" : "let go: no fog");
    return true;
}

bool VulkanFroxelFogPass::create_dummy() {
    VkDevice vk = device_->get_device();
    VkImageCreateInfo ii{};
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO; ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM; ii.extent = {1, 1, 1}; ii.mipLevels = 1; ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &dummy_image_) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(vk, dummy_image_, &req);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; ai.allocationSize = req.size;
    ai.memoryTypeIndex = device_->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &dummy_memory_) != VK_SUCCESS) return false;
    vkBindImageMemory(vk, dummy_image_, dummy_memory_, 0);
    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO; vi.image = dummy_image_;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return vkCreateImageView(vk, &vi, nullptr, &dummy_view_) == VK_SUCCESS;
}

bool VulkanFroxelFogPass::initialize(VulkanDevice* device, VulkanGBuffer* g_buffer,
                                     VkImageView hdr_color_view, VkFormat hdr_format,
                                     VkImageView shadow_view, VkSampler shadow_sampler,
                                     VkBuffer light_buffer,
                                     uint32_t width, uint32_t height) {
    device_   = device;
    g_buffer_ = g_buffer;
    width_    = width;
    height_   = height;
    VkDevice vk = device->get_device();

    // ---- samplers ----
    {
        VkSamplerCreateInfo si{};
        si.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        si.magFilter    = VK_FILTER_NEAREST;
        si.minFilter    = VK_FILTER_NEAREST;
        si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(vk, &si, nullptr, &gbuffer_sampler_) != VK_SUCCESS) return false;
        si.magFilter = VK_FILTER_LINEAR;
        si.minFilter = VK_FILTER_LINEAR;
        if (vkCreateSampler(vk, &si, nullptr, &volume_sampler_) != VK_SUCCESS) return false;
    }

    // ---- UBO (device-local, written in the command stream) ----
    {
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size  = sizeof(FroxelUBO);
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(vk, &bi, nullptr, &ubo_) != VK_SUCCESS) return false;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(vk, ubo_, &req);
        VkMemoryAllocateInfo ai{};
        ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize  = req.size;
        ai.memoryTypeIndex = device->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vkAllocateMemory(vk, &ai, nullptr, &ubo_memory_) != VK_SUCCESS) return false;
        vkBindBufferMemory(vk, ubo_, ubo_memory_, 0);
    }

    if (!create_volumes(false) || !create_dummy()) return false;

    // ---- shared descriptor pool: 2 scatter + 2 integrate + 1 composite ----
    {
        std::array<VkDescriptorPoolSize, 4> ps{};
        ps[0] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * 2 + 2 + 1};          // + the caustics block per scatter set
        ps[1] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * 1 + 2 * 2};
        ps[2] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * 9 + 2};
        ps[3] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
        VkDescriptorPoolCreateInfo pi{};
        pi.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pi.maxSets       = 5;
        pi.poolSizeCount = static_cast<uint32_t>(ps.size());
        pi.pPoolSizes    = ps.data();
        if (vkCreateDescriptorPool(vk, &pi, nullptr, &pool_) != VK_SUCCESS) return false;
    }

    auto make_layout = [&](std::initializer_list<VkDescriptorSetLayoutBinding> binds,
                           VkDescriptorSetLayout& dsl) -> bool {
        std::vector<VkDescriptorSetLayoutBinding> b(binds);
        VkDescriptorSetLayoutCreateInfo li{};
        li.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        li.bindingCount = static_cast<uint32_t>(b.size());
        li.pBindings    = b.data();
        return vkCreateDescriptorSetLayout(vk, &li, nullptr, &dsl) == VK_SUCCESS;
    };
    auto alloc = [&](VkDescriptorSetLayout dsl, VkDescriptorSet& set) -> bool {
        VkDescriptorSetAllocateInfo si{};
        si.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        si.descriptorPool     = pool_;
        si.descriptorSetCount = 1;
        si.pSetLayouts        = &dsl;
        return vkAllocateDescriptorSets(vk, &si, &set) == VK_SUCCESS;
    };
    auto binding = [](uint32_t i, VkDescriptorType t, VkShaderStageFlags s) {
        VkDescriptorSetLayoutBinding b{};
        b.binding = i; b.descriptorType = t; b.descriptorCount = 1; b.stageFlags = s;
        return b;
    };

    const VkShaderStageFlags CS = VK_SHADER_STAGE_COMPUTE_BIT;
    const VkShaderStageFlags FS = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorType CIS = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    if (!make_layout({binding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, CS),
                      binding(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, CS),
                      binding(2, CIS, CS),                                   // shadow map
                      binding(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, CS),     // lights
                      binding(4, CIS, CS),                                   // history
                      binding(5, CIS, CS),                                   // cloud shadow
                      binding(6, CIS, CS),                                   // cookie
                      binding(7, CIS, CS), binding(8, CIS, CS),              // caustics: map, casters' depth,
                      binding(9, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, CS),     //   block,
                      binding(10, CIS, CS), binding(11, CIS, CS),            //   receivers, screen,
                      binding(12, CIS, CS)},                                 //   casters' tint
                     scatter_dsl_)) return false;
    if (!make_layout({binding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, CS),
                      binding(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, CS),
                      binding(2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, CS)},
                     integrate_dsl_)) return false;
    if (!make_layout({binding(0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, FS),
                      binding(1, CIS, FS),
                      binding(2, CIS, FS)},
                     composite_dsl_)) return false;
    for (int i = 0; i < 2; ++i)
        if (!alloc(scatter_dsl_, scatter_set_[i]) || !alloc(integrate_dsl_, integrate_set_[i])) return false;
    if (!alloc(composite_dsl_, composite_set_)) return false;

    // ---- descriptor writes ----
    {
        VkDescriptorBufferInfo ubo_bi{ubo_, 0, sizeof(FroxelUBO)};
        VkDescriptorBufferInfo light_bi{light_buffer, 0, VK_WHOLE_SIZE};
        VkDescriptorImageInfo shadow_ci{shadow_sampler, shadow_view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo dummy_ci{volume_sampler_, dummy_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        // The composite reads depth (F5), not the position target.
        VkDescriptorImageInfo depth_ci{gbuffer_sampler_, g_buffer_->get_depth_view(),
                                       VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};

        std::vector<VkWriteDescriptorSet> w;
        auto add = [&](VkDescriptorSet set, uint32_t bind, VkDescriptorType t,
                       const VkDescriptorImageInfo* img, const VkDescriptorBufferInfo* buf) {
            VkWriteDescriptorSet x{};
            x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; x.dstSet = set; x.dstBinding = bind;
            x.descriptorCount = 1; x.descriptorType = t; x.pImageInfo = img; x.pBufferInfo = buf;
            w.push_back(x);
        };
        for (int i = 0; i < 2; ++i) {
            add(scatter_set_[i], 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo_bi);
            add(scatter_set_[i], 2, CIS, &shadow_ci, nullptr);
            add(scatter_set_[i], 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &light_bi);
            add(scatter_set_[i], 5, CIS, &dummy_ci, nullptr);
            add(scatter_set_[i], 6, CIS, &dummy_ci, nullptr);
            add(integrate_set_[i], 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo_bi);
        }
        add(composite_set_, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo_bi);
        add(composite_set_, 1, CIS, &depth_ci, nullptr);
        vkUpdateDescriptorSets(vk, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
        write_volumes();
    }

    // ---- compute pipelines ----
    auto make_compute = [&](const uint32_t* spv, size_t bytes,
                            VkDescriptorSetLayout dsl,
                            VkPipelineLayout& layout, VkPipeline& pipe) -> bool {
        VkShaderModule sm = make_module(vk, spv, bytes);
        if (!sm) return false;
        VkPipelineLayoutCreateInfo pli{};
        pli.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pli.setLayoutCount = 1;
        pli.pSetLayouts    = &dsl;
        if (vkCreatePipelineLayout(vk, &pli, nullptr, &layout) != VK_SUCCESS) {
            vkDestroyShaderModule(vk, sm, nullptr);
            return false;
        }
        VkComputePipelineCreateInfo ci{};
        ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = sm;
        ci.stage.pName  = "main";
        ci.layout       = layout;
        const VkResult r = vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
        vkDestroyShaderModule(vk, sm, nullptr);
        return r == VK_SUCCESS;
    };
    if (!make_compute(kFroxelScatterSpv, kFroxelScatterSpv_size,
                      scatter_dsl_, scatter_layout_, scatter_pipeline_)) return false;
    if (!make_compute(kFroxelIntegrateSpv, kFroxelIntegrateSpv_size,
                      integrate_dsl_, integrate_layout_, integrate_pipeline_)) return false;

    // ---- composite render pass over the borrowed HDR view (LOAD) ----
    {
        VkAttachmentDescription att{};
        att.format         = hdr_format;
        att.samples        = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;
        att.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout  = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        att.finalLayout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sp{};
        sp.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sp.colorAttachmentCount = 1;
        sp.pColorAttachments    = &ref;
        VkSubpassDependency dep{};
        dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass    = 0;
        dep.srcStageMask  = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dep.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo rp{};
        rp.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rp.attachmentCount = 1;
        rp.pAttachments    = &att;
        rp.subpassCount    = 1;
        rp.pSubpasses      = &sp;
        rp.dependencyCount = 1;
        rp.pDependencies   = &dep;
        if (vkCreateRenderPass(vk, &rp, nullptr, &composite_render_pass_) != VK_SUCCESS)
            return false;
        VkFramebufferCreateInfo fb{};
        fb.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb.renderPass      = composite_render_pass_;
        fb.attachmentCount = 1;
        fb.pAttachments    = &hdr_color_view;
        fb.width           = width;
        fb.height          = height;
        fb.layers          = 1;
        if (vkCreateFramebuffer(vk, &fb, nullptr, &composite_framebuffer_) != VK_SUCCESS)
            return false;
    }

    // ---- composite pipeline (fullscreen, out = src*1 + hdr*srcAlpha) ----
    {
        VkShaderModule vs = make_module(vk, kFroxelCompositeVertSpv, kFroxelCompositeVertSpv_size);
        VkShaderModule fs = make_module(vk, kFroxelCompositeFragSpv, kFroxelCompositeFragSpv_size);
        if (!vs || !fs) {
            if (vs) vkDestroyShaderModule(vk, vs, nullptr);
            if (fs) vkDestroyShaderModule(vk, fs, nullptr);
            return false;
        }
        VkPipelineLayoutCreateInfo pli{};
        pli.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pli.setLayoutCount = 1;
        pli.pSetLayouts    = &composite_dsl_;
        if (vkCreatePipelineLayout(vk, &pli, nullptr, &composite_layout_) != VK_SUCCESS) {
            vkDestroyShaderModule(vk, vs, nullptr);
            vkDestroyShaderModule(vk, fs, nullptr);
            return false;
        }
        std::array<VkPipelineShaderStageCreateInfo, 2> st{};
        st[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;   st[0].module = vs; st[0].pName = "main";
        st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        std::array<VkDynamicState, 2> dyn{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dsi{};
        dsi.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dsi.dynamicStateCount = static_cast<uint32_t>(dyn.size());
        dsi.pDynamicStates    = dyn.data();
        VkPipelineViewportStateCreateInfo vp{};
        vp.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = 1;
        vp.scissorCount  = 1;
        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode    = VK_CULL_MODE_NONE;
        rs.lineWidth   = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                             VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        cba.blendEnable         = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;            // + in-scatter
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;      // hdr * transmittance
        cba.colorBlendOp        = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.alphaBlendOp        = VK_BLEND_OP_ADD;
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1;
        cb.pAttachments    = &cba;

        VkGraphicsPipelineCreateInfo gp{};
        gp.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gp.stageCount          = static_cast<uint32_t>(st.size());
        gp.pStages             = st.data();
        gp.pVertexInputState   = &vi;
        gp.pInputAssemblyState = &ia;
        gp.pViewportState      = &vp;
        gp.pRasterizationState = &rs;
        gp.pMultisampleState   = &ms;
        gp.pDepthStencilState  = &ds;
        gp.pColorBlendState    = &cb;
        gp.pDynamicState       = &dsi;
        gp.layout              = composite_layout_;
        gp.renderPass          = composite_render_pass_;
        gp.subpass             = 0;
        const VkResult r = vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp,
                                                     nullptr, &composite_pipeline_);
        vkDestroyShaderModule(vk, vs, nullptr);
        vkDestroyShaderModule(vk, fs, nullptr);
        if (r != VK_SUCCESS) return false;
    }
    return true;
}

void VulkanFroxelFogPass::write_image(int set_pair, uint32_t binding, VkImageView view, VkSampler sampler,
                                      VkImageLayout layout) {
    (void)set_pair;
    VkDescriptorImageInfo info{sampler, view, layout};
    std::array<VkWriteDescriptorSet, 2> w{};
    for (int i = 0; i < 2; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstSet = scatter_set_[i]; w[i].dstBinding = binding;
        w[i].descriptorCount = 1; w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[i].pImageInfo = &info;
    }
    vkUpdateDescriptorSets(device_->get_device(), static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
}

void VulkanFroxelFogPass::set_cloud_shadow(VkImageView view, VkSampler sampler) {
    if (!device_ || !view || !sampler) return;
    write_image(-1, 5, view, sampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void VulkanFroxelFogPass::set_cookie(VkImageView view, VkSampler sampler) {
    if (!device_) return;
    if (!view || !sampler) { write_image(-1, 6, dummy_view_, volume_sampler_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); return; }
    write_image(-1, 6, view, sampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void VulkanFroxelFogPass::set_caustics(VkImageView caustic_map, VkImageView caster_depth, VkImageView receiver_depth,
                                       VkImageView screen, VkImageView caster_tint, VkSampler sampler,
                                       VkBuffer ubo, VkDeviceSize ubo_range) {
    if (!device_ || !caustic_map || !caster_depth || !receiver_depth || !screen || !caster_tint || !sampler || !ubo) return;
    const VkImageLayout ro = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkImageLayout dro = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    write_image(-1, 7, caustic_map, sampler, ro);
    write_image(-1, 8, caster_depth, sampler, dro);
    write_image(-1, 10, receiver_depth, sampler, dro);
    write_image(-1, 11, screen, sampler, ro);
    write_image(-1, 12, caster_tint, sampler, ro);
    VkDescriptorBufferInfo buf{ubo, 0, ubo_range};
    std::array<VkWriteDescriptorSet, 2> w{};
    for (int i = 0; i < 2; ++i) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstSet = scatter_set_[i]; w[i].dstBinding = 9;
        w[i].descriptorCount = 1; w[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; w[i].pBufferInfo = &buf;
    }
    vkUpdateDescriptorSets(device_->get_device(), static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
}

void VulkanFroxelFogPass::prime(VkCommandBuffer cmd) {
    if (volumes_initialized_ && dummy_ready_) return;
    std::vector<VkImageMemoryBarrier> bs;
    auto to_general = [&](VkImage img) {
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        bs.push_back(b);
    };
    if (!volumes_initialized_) {
        to_general(scatter_image_[0]);
        to_general(scatter_image_[1]);
        to_general(integrated_image_);
    }
    if (!bs.empty())
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, static_cast<uint32_t>(bs.size()), bs.data());
    if (!volumes_initialized_) {
        // An empty fog (no in-scatter, all light through) until the first run.
        VkClearColorValue clear{};
        clear.float32[3] = 1.0f;
        VkImageSubresourceRange r{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, integrated_image_, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &r);
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        volumes_initialized_ = true;
    }
    if (!dummy_ready_) {
        // The white 1x1 (a clear cloud shadow, a white cookie).
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = dummy_image_; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
        VkClearColorValue white{};
        white.float32[0] = white.float32[1] = white.float32[2] = white.float32[3] = 1.0f;
        vkCmdClearColorImage(cmd, dummy_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &white, 1, &b.subresourceRange);
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
        dummy_ready_ = true;
    }
}

void VulkanFroxelFogPass::execute(VkCommandBuffer cmd,
                                  const glm::mat4& view,
                                  const glm::mat4& proj,
                                  const glm::vec3& camera_position) {
    if (!enabled_ || scatter_pipeline_ == VK_NULL_HANDLE) return;
    prime(cmd);

    const glm::mat4 view_proj = proj * view;
    const uint32_t parity = frame_ & 1u;
    // A history from far away, or from before the fog was last off, is no history.
    if (glm::length(camera_position - prev_camera_) > 8.0f) history_valid_ = false;
    const float history = (config_.temporal && history_valid_) ? 0.9f : 0.0f;

    FroxelUBO u{};
    u.inv_view_proj  = glm::inverse(view_proj);
    u.prev_view_proj = prev_view_proj_;
    u.shadow_matrix  = shadow_matrix_;
    u.cam_pos        = glm::vec4(camera_position, static_cast<float>(light_count_));
    u.prev_cam_pos   = glm::vec4(prev_camera_, history);
    u.sun_dir        = glm::vec4(sun_direction_, config_.anisotropy);
    u.sun_color      = glm::vec4(sun_color_, config_.sun_intensity);
    u.fog            = glm::vec4(config_.density, config_.height_base,
                                 config_.height_falloff, config_.max_distance);
    u.ambient        = glm::vec4(config_.ambient, config_.local_intensity);
    u.albedo         = glm::vec4(config_.albedo, config_.back_scatter);
    static float time_s = 0.0f;
    time_s += 1.0f / 60.0f;   // the wisps' drift: a steady clock is enough for fog
    u.noise          = glm::vec4(config_.noise, config_.noise_scale, time_s,
                                 config_.temporal ? halton2(frame_ % 16u) : 0.5f);
    u.wind           = glm::vec4(config_.wind, 0.0015f);
    u.cloud          = cloud_params_;
    const uint32_t n = static_cast<uint32_t>(std::min<size_t>(volumes_.size(), kMaxVolumes));
    u.counts         = glm::vec4(static_cast<float>(n), 0.0f, 0.0f, 0.0f);
    for (uint32_t i = 0; i < n; ++i) {
        const FroxelFogVolume& v = volumes_[i];
        u.volumes[i * 6 + 0] = glm::vec4(v.center, v.sphere ? 1.0f : 0.0f);
        u.volumes[i * 6 + 1] = glm::vec4(v.axes[0], v.half_size.x);
        u.volumes[i * 6 + 2] = glm::vec4(v.axes[1], v.half_size.y);
        u.volumes[i * 6 + 3] = glm::vec4(v.axes[2], v.half_size.z);
        u.volumes[i * 6 + 4] = glm::vec4(v.color, v.density);
        u.volumes[i * 6 + 5] = glm::vec4(v.glow, v.edge);
    }
    cmd_update_uniform(cmd, ubo_, &u, sizeof(u));   // not a memcpy: a frame in flight may read it

    auto barrier = [&](VkImage img, VkAccessFlags src, VkAccessFlags dst,
                       VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage) {
        VkImageMemoryBarrier b{};
        b.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout           = VK_IMAGE_LAYOUT_GENERAL;
        b.newLayout           = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image               = img;
        b.srcAccessMask       = src;
        b.dstAccessMask       = dst;
        b.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
    };
    const VkPipelineStageFlags readers = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    // This frame's scatter volume (last read as the history, the frame before) and the
    // history (written last frame).
    barrier(scatter_image_[parity], VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            readers, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    barrier(scatter_image_[1 - parity], VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    barrier(integrated_image_, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            readers, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    // Pass 1: per-froxel scattering.
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, scatter_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, scatter_layout_,
                            0, 1, &scatter_set_[parity], 0, nullptr);
    vkCmdDispatch(cmd, (kFroxelX + 7) / 8, (kFroxelY + 7) / 8, kFroxelZ);

    // Scatter results -> integrate reads.
    barrier(scatter_image_[parity], VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

    // Pass 2: front-to-back integration.
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, integrate_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, integrate_layout_,
                            0, 1, &integrate_set_[parity], 0, nullptr);
    vkCmdDispatch(cmd, (kFroxelX + 7) / 8, (kFroxelY + 7) / 8, 1);

    // Integration results -> composite (and the transparent pass) fragment reads.
    barrier(integrated_image_, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    // Pass 3: composite onto HDR.
    VkRenderPassBeginInfo rb{};
    rb.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rb.renderPass        = composite_render_pass_;
    rb.framebuffer       = composite_framebuffer_;
    rb.renderArea.extent = {width_, height_};
    vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{};
    vp.width    = static_cast<float>(width_);
    vp.height   = static_cast<float>(height_);
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);
    VkRect2D sc{{0, 0}, {width_, height_}};
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, composite_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, composite_layout_,
                            0, 1, &composite_set_, 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);

    prev_view_proj_ = view_proj;
    prev_camera_ = camera_position;
    history_valid_ = true;
    ++frame_;
}

void VulkanFroxelFogPass::resize(VkImageView hdr_color_view, uint32_t width, uint32_t height) {
    if (!device_ || composite_render_pass_ == VK_NULL_HANDLE || composite_set_ == VK_NULL_HANDLE) return;
    VkDevice vk = device_->get_device();
    if (composite_framebuffer_) { vkDestroyFramebuffer(vk, composite_framebuffer_, nullptr); composite_framebuffer_ = VK_NULL_HANDLE; }
    width_ = width; height_ = height;
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass      = composite_render_pass_;
    fb.attachmentCount = 1;
    fb.pAttachments    = &hdr_color_view;
    fb.width           = width;
    fb.height          = height;
    fb.layers          = 1;
    if (vkCreateFramebuffer(vk, &fb, nullptr, &composite_framebuffer_) != VK_SUCCESS)
        spdlog::error("VulkanFroxelFogPass::resize: composite framebuffer failed");
    VkDescriptorImageInfo depth{gbuffer_sampler_, g_buffer_->get_depth_view(),
                                VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = composite_set_; w.dstBinding = 1; w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &depth;
    vkUpdateDescriptorSets(vk, 1, &w, 0, nullptr);
    history_valid_ = false;
}

void VulkanFroxelFogPass::destroy() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    auto destroy_pipe = [&](VkPipeline& p, VkPipelineLayout& l, VkDescriptorSetLayout& d) {
        if (p) vkDestroyPipeline(vk, p, nullptr);
        if (l) vkDestroyPipelineLayout(vk, l, nullptr);
        if (d) vkDestroyDescriptorSetLayout(vk, d, nullptr);
        p = VK_NULL_HANDLE; l = VK_NULL_HANDLE; d = VK_NULL_HANDLE;
    };
    destroy_pipe(scatter_pipeline_, scatter_layout_, scatter_dsl_);
    destroy_pipe(integrate_pipeline_, integrate_layout_, integrate_dsl_);
    destroy_pipe(composite_pipeline_, composite_layout_, composite_dsl_);
    if (composite_framebuffer_) vkDestroyFramebuffer(vk, composite_framebuffer_, nullptr);
    if (composite_render_pass_) vkDestroyRenderPass(vk, composite_render_pass_, nullptr);
    if (pool_) vkDestroyDescriptorPool(vk, pool_, nullptr);
    destroy_volumes();
    if (dummy_view_)        vkDestroyImageView(vk, dummy_view_, nullptr);
    if (dummy_image_)       vkDestroyImage(vk, dummy_image_, nullptr);
    if (dummy_memory_)      vkFreeMemory(vk, dummy_memory_, nullptr);
    if (ubo_)               vkDestroyBuffer(vk, ubo_, nullptr);
    if (ubo_memory_)        vkFreeMemory(vk, ubo_memory_, nullptr);
    if (gbuffer_sampler_)   vkDestroySampler(vk, gbuffer_sampler_, nullptr);
    if (volume_sampler_)    vkDestroySampler(vk, volume_sampler_, nullptr);
    composite_framebuffer_ = VK_NULL_HANDLE;
    composite_render_pass_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    integrated_view_ = VK_NULL_HANDLE; integrated_image_ = VK_NULL_HANDLE; integrated_memory_ = VK_NULL_HANDLE;
    dummy_view_ = VK_NULL_HANDLE; dummy_image_ = VK_NULL_HANDLE; dummy_memory_ = VK_NULL_HANDLE;
    ubo_ = VK_NULL_HANDLE; ubo_memory_ = VK_NULL_HANDLE;
    gbuffer_sampler_ = VK_NULL_HANDLE; volume_sampler_ = VK_NULL_HANDLE;
    device_ = nullptr;
}

} // namespace gws::renderer::gpu
