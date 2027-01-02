/**
 * @file vulkan_water_pass.cpp
 * @brief Animated water surfaces — see vulkan_water_pass.h.
 */

#include "vulkan_water_pass.h"
#include "target_formats.h"
#include "gpu_memory.h"
#include "drawn_part.h"
#include "hzb_view.h"
#include "vulkan_inline_update.h"   // per-frame UBO data in the command stream
#include "vulkan_device.h"
#include "vulkan_g_buffer.h"
#include "camera_depth.h"
#include "water_spirv.h"

#include <spdlog/spdlog.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <glm/gtc/packing.hpp>
#include <cstdint>
#include <stdexcept>
#include "jobs/background_for.h"
#include "jobs/job_system.h"
#include "jobs/task_runner.h"
#include "profiler/live_switches.h"   // debug switches, changeable live
#include "profiler/profiler.h"

namespace gws::renderer::gpu {

namespace {
constexpr int      kGrid     = 128;                      // quads per side of a caustic caster's grid

constexpr float kHorizon = 40000.0f;   // how far the sea goes on (W5.3)
constexpr float kShore = 5.0f;         // the ground is wet that far around water, at most (water_wet.frag)
constexpr float kCasterReach = 250.0f;  // ...and how far round the camera it throws caustics

VkShaderModule make_module(VkDevice dev, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{};
    ci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = bytes;
    ci.pCode    = code;
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &ci, nullptr, &m) != VK_SUCCESS) return VK_NULL_HANDLE;
    return m;
}

// The left, right, lower and upper side of what `vp` shows (Gribb-Hartmann).
void sides_of(const glm::mat4& vp, glm::vec4 out[4]) {
    for (int i = 0; i < 4; ++i) {
        const int axis = i / 2;
        const float sgn = (i & 1) ? -1.0f : 1.0f;
        out[i] = glm::vec4(vp[0][3] + sgn * vp[0][axis], vp[1][3] + sgn * vp[1][axis],
                           vp[2][3] + sgn * vp[2][axis], vp[3][3] + sgn * vp[3][axis]);
    }
}

// Whether something of a box may lie between them.
bool within(const glm::vec4 sides[4], const glm::vec3& lo, const glm::vec3& hi) {
    for (int i = 0; i < 4; ++i) {
        const glm::vec4& s = sides[i];
        const glm::vec3 p(s.x >= 0.0f ? hi.x : lo.x, s.y >= 0.0f ? hi.y : lo.y, s.z >= 0.0f ? hi.z : lo.z);
        if (glm::dot(glm::vec3(s), p) + s.w < 0.0f) return false;
    }
    return true;
}
}  // namespace

VulkanWaterPass::~VulkanWaterPass() { destroy(); }

std::unique_ptr<VulkanWaterPass> VulkanWaterPass::create(
    VulkanDevice* device, VulkanGBuffer* g_buffer,
    VkImageView hdr_color_view, VkFormat hdr_format,
    VkImageView env_view, VkSampler env_sampler,
    uint32_t width, uint32_t height) {
    GWS_PROFILE_ZONE("VulkanWaterPass::create");
    auto pass = std::make_unique<VulkanWaterPass>();
    if (!pass->initialize(device, g_buffer, hdr_color_view, hdr_format,
                          env_view, env_sampler, width, height)) {
        spdlog::error("VulkanWaterPass: initialization failed");
        return nullptr;
    }
    spdlog::info("VulkanWaterPass created ({}x{}, grid {}x{})", width, height, kGrid, kGrid);
    return pass;
}

bool VulkanWaterPass::initialize(VulkanDevice* device, VulkanGBuffer* g_buffer,
                                 VkImageView hdr_color_view, VkFormat hdr_format,
                                 VkImageView env_view, VkSampler env_sampler,
                                 uint32_t width, uint32_t height) {
    device_   = device;
    g_buffer_ = g_buffer;
    width_    = width;
    height_   = height;
    hdr_view_ = hdr_color_view;
    VkDevice vk = device->get_device();

    // ---- nearest sampler for the position G-buffer tap ----
    {
        VkSamplerCreateInfo si{};
        si.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        si.magFilter    = VK_FILTER_NEAREST;
        si.minFilter    = VK_FILTER_NEAREST;
        si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(vk, &si, nullptr, &gbuffer_sampler_) != VK_SUCCESS) return false;
        si.magFilter = VK_FILTER_LINEAR;   // the scene copy: bent and reflected, so filtered
        si.minFilter = VK_FILTER_LINEAR;
        if (vkCreateSampler(vk, &si, nullptr, &linear_sampler_) != VK_SUCCESS) return false;
    }

    // ---- persistently mapped frame UBO ----
    {
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size  = sizeof(FrameUBO);
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(vk, &bi, nullptr, &ubo_) != VK_SUCCESS) return false;
        if (!memory_for(ubo_, ubo_memory_, MemoryFor::Writing, &ubo_mapped_)) return false;
    }

    // ---- descriptor set: 0 = UBO, 1 = position tex, 2 = env cubemap ----
    {
        if (!create_grid(map_grid_, schizo::scene::water::WaterMap::kSize, 3) ||
            !create_grid(field_grid_, schizo::scene::water::WaterField::kSize, 2)) return false;
        if (![&] { GWS_PROFILE_ZONE("water.fft_init"); return waves_.initialize(device_); }()) spdlog::warn("[water] FFT waves unavailable: the sea keeps its sines");
        std::array<VkDescriptorSetLayoutBinding, 9> b{};
        b[8].binding = 8; b[8].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;   // the sun's shadow map
        b[8].descriptorCount = 1; b[8].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        for (uint32_t i = 6; i < 8; ++i) {   // the FFT waves: shift, slope (W5.2)
            b[i].binding = i; b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            b[i].descriptorCount = 1; b[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        b[5].binding = 5; b[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;   // the water field
        b[5].descriptorCount = 1; b[5].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        b[4].binding = 4; b[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;   // the water map
        b[4].descriptorCount = 1; b[4].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        b[3].binding = 3; b[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;   // scene copy
        b[3].descriptorCount = 1; b[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        b[0].binding = 0; b[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        b[0].descriptorCount = 1;
        b[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        b[1].binding = 1; b[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[1].descriptorCount = 1; b[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        b[2].binding = 2; b[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[2].descriptorCount = 1; b[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo li{};
        li.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        li.bindingCount = static_cast<uint32_t>(b.size());
        li.pBindings    = b.data();
        if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &dsl_) != VK_SUCCESS) return false;

        // Two sets: the camera's, and the sun's for the caustics (0.9.3).
        std::array<VkDescriptorPoolSize, 2> ps{};
        ps[0] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2};
        ps[1] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16};
        VkDescriptorPoolCreateInfo pi{};
        pi.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pi.maxSets       = 2;
        pi.poolSizeCount = static_cast<uint32_t>(ps.size());
        pi.pPoolSizes    = ps.data();
        if (vkCreateDescriptorPool(vk, &pi, nullptr, &pool_) != VK_SUCCESS) return false;

        VkDescriptorSetAllocateInfo si{};
        si.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        si.descriptorPool     = pool_;
        si.descriptorSetCount = 1;
        si.pSetLayouts        = &dsl_;
        if (vkAllocateDescriptorSets(vk, &si, &set_) != VK_SUCCESS) return false;

        VkDescriptorBufferInfo bi{ubo_, 0, sizeof(FrameUBO)};
        // Depth, not the position target (F5).
        VkDescriptorImageInfo  pos{gbuffer_sampler_, g_buffer_->get_depth_view(),
                                   VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo  env{env_sampler, env_view,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo  wmap{linear_sampler_, map_grid_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo  wfield{linear_sampler_, field_grid_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        // The FFT waves; without them the field stands in (never sampled: waves.w = 0).
        VkDescriptorImageInfo  wdisp{waves_.sampler() ? waves_.sampler() : linear_sampler_,
                                     waves_.disp_view() ? waves_.disp_view() : field_grid_.view,
                                     waves_.disp_view() ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo  wslope{wdisp.sampler, waves_.slope_view() ? waves_.slope_view() : field_grid_.view, wdisp.imageLayout};
        std::array<VkWriteDescriptorSet, 8> w{};
        for (auto& x : w) x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[0].dstSet = set_; w[0].dstBinding = 0; w[0].descriptorCount = 1;
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;  w[0].pBufferInfo = &bi;
        w[1].dstSet = set_; w[1].dstBinding = 1; w[1].descriptorCount = 1;
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[1].pImageInfo = &pos;
        w[2].dstSet = set_; w[2].dstBinding = 2; w[2].descriptorCount = 1;
        w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[2].pImageInfo = &env;
        w[3].dstSet = set_; w[3].dstBinding = 4; w[3].descriptorCount = 1;
        w[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[3].pImageInfo = &wmap;
        w[4].dstSet = set_; w[4].dstBinding = 5; w[4].descriptorCount = 1;
        w[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[4].pImageInfo = &wfield;
        w[5].dstSet = set_; w[5].dstBinding = 6; w[5].descriptorCount = 1;
        w[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[5].pImageInfo = &wdisp;
        w[6].dstSet = set_; w[6].dstBinding = 7; w[6].descriptorCount = 1;
        w[6].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[6].pImageInfo = &wslope;
        // The sun's shadow map until set_sun_shadow: the waves stand in (never sampled: no maps).
        w[7].dstSet = set_; w[7].dstBinding = 8; w[7].descriptorCount = 1;
        w[7].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[7].pImageInfo = &wdisp;
        vkUpdateDescriptorSets(vk, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);

        // The sun's frame block and set (0.9.3: the water as a caustic caster).
        VkBufferCreateInfo cbi{};
        cbi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        cbi.size  = sizeof(FrameUBO);
        cbi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        cbi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(vk, &cbi, nullptr, &caster_ubo_) != VK_SUCCESS) return false;
        if (!memory_for(caster_ubo_, caster_ubo_memory_)) return false;
        if (vkAllocateDescriptorSets(vk, &si, &caster_set_) != VK_SUCCESS) return false;
        VkDescriptorBufferInfo cbinfo{caster_ubo_, 0, sizeof(FrameUBO)};
        for (auto& x : w) x.dstSet = caster_set_;
        w[0].pBufferInfo = &cbinfo;
        vkUpdateDescriptorSets(vk, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
    }

    // ---- render pass over the borrowed HDR view (LOAD, keep lit content) ----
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

        VkAttachmentReference ref{};
        ref.attachment = 0;
        ref.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

        // The water's own depth (cleared each frame, not kept).
        VkAttachmentDescription datt{};
        datt.format         = VK_FORMAT_D32_SFLOAT;
        datt.samples        = VK_SAMPLE_COUNT_1_BIT;
        datt.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
        datt.storeOp        = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        datt.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        datt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        datt.initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
        datt.finalLayout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        VkAttachmentReference dref{};
        dref.attachment = 1;
        dref.layout     = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

        VkSubpassDescription sp{};
        sp.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sp.colorAttachmentCount = 1;
        sp.pColorAttachments    = &ref;
        sp.pDepthStencilAttachment = &dref;

        VkSubpassDependency dep{};
        dep.srcSubpass    = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass    = 0;
        dep.srcStageMask  = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;   // last frame's water depth
        dep.dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        dep.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        dep.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

        const VkAttachmentDescription atts[2] = {att, datt};
        VkRenderPassCreateInfo rp{};
        rp.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rp.attachmentCount = 2;
        rp.pAttachments    = atts;
        rp.subpassCount    = 1;
        rp.pSubpasses      = &sp;
        rp.dependencyCount = 1;
        rp.pDependencies   = &dep;
        if (vkCreateRenderPass(vk, &rp, nullptr, &render_pass_) != VK_SUCCESS) return false;
        // Under the water (W6.1): the HDR target alone, later in the frame.
        {
            VkSubpassDescription usp = sp;
            usp.pDepthStencilAttachment = nullptr;
            VkSubpassDependency udep = dep;
            udep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_TRANSFER_BIT;
            udep.dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            udep.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
            udep.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            VkRenderPassCreateInfo urp = rp;
            urp.attachmentCount = 1;
            urp.pAttachments    = &att;
            urp.pSubpasses      = &usp;
            urp.pDependencies   = &udep;
            if (vkCreateRenderPass(vk, &urp, nullptr, &under_rp_) != VK_SUCCESS) under_rp_ = VK_NULL_HANDLE;
            else if (!create_under_framebuffer(hdr_color_view)) spdlog::warn("[water] no view from under the water");
        }

        if (!make_targets(false)) return false;
    }

    // ---- pipeline: procedural grid, alpha blend, no depth attachment ----
    {
        VkShaderModule vs = make_module(vk, kWaterVertSpv, kWaterVertSpv_size);
        VkShaderModule fs = make_module(vk, kWaterFragSpv, kWaterFragSpv_size);
        // The depth phase's (0.9.40): water.frag built with WATER_DEPTH_ONLY -- its
        // discards, then nothing; the full shading ran there for colour no one kept.
        VkShaderModule dfs = make_module(vk, kWaterDepthFragSpv, kWaterDepthFragSpv_size);
        if (!vs || !fs || !dfs) {
            if (vs) vkDestroyShaderModule(vk, vs, nullptr);
            if (fs) vkDestroyShaderModule(vk, fs, nullptr);
            if (dfs) vkDestroyShaderModule(vk, dfs, nullptr);
            return false;
        }

        VkPushConstantRange pcr{};
        pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pcr.offset     = 0;
        pcr.size       = sizeof(WaterDraw);

        VkPipelineLayoutCreateInfo pli{};
        pli.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pli.setLayoutCount         = 1;
        pli.pSetLayouts            = &dsl_;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges    = &pcr;
        if (vkCreatePipelineLayout(vk, &pli, nullptr, &layout_) != VK_SUCCESS) {
            vkDestroyShaderModule(vk, vs, nullptr);
            vkDestroyShaderModule(vk, fs, nullptr);
            vkDestroyShaderModule(vk, dfs, nullptr);
            return false;
        }

        std::array<VkPipelineShaderStageCreateInfo, 2> st{};
        st[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;   st[0].module = vs; st[0].pName = "main";
        st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vi{};   // no vertex buffers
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
        rs.cullMode    = VK_CULL_MODE_NONE;      // water visible from below too
        rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth   = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        // Shaded: only where this surface is the nearest water (its depth
        // equals the depth pass's), and the scene in front by the manual test
        // in the fragment stage.
        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds.depthTestEnable  = VK_TRUE;
        ds.depthWriteEnable = VK_FALSE;
        ds.depthCompareOp   = VK_COMPARE_OP_EQUAL;
        // Depth only: the nearest water per pixel, nothing written to colour.
        VkPipelineDepthStencilStateCreateInfo dsd = ds;
        dsd.depthWriteEnable = VK_TRUE;
        dsd.depthCompareOp   = VK_COMPARE_OP_GREATER;   // nearer is greater (camera_depth.h)
        VkPipelineColorBlendAttachmentState cbd{};
        cbd.colorWriteMask = 0;
        VkPipelineColorBlendStateCreateInfo cb_depth{};
        cb_depth.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb_depth.attachmentCount = 1;
        cb_depth.pAttachments    = &cbd;

        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                             VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        cba.blendEnable         = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        cba.colorBlendOp        = VK_BLEND_OP_ADD;
        cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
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
        gp.layout              = layout_;
        gp.renderPass          = render_pass_;
        gp.subpass             = 0;
        VkResult r = vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr,
                                                     &pipeline_);
        if (r == VK_SUCCESS) {
            VkGraphicsPipelineCreateInfo gd = gp;
            gd.pDepthStencilState = &dsd;
            gd.pColorBlendState   = &cb_depth;
            auto dst = st;
            dst[1].module = dfs;
            gd.pStages = dst.data();
            r = vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gd, nullptr, &depth_pipeline_);
        }
        // The wet shore (W3.4): one triangle over the screen, no depth test,
        // blended as colour + scene * (1 - alpha) -- alpha darkens the ground,
        // colour is its shine.
        if (r == VK_SUCCESS) {
            VkShaderModule wvs = make_module(vk, kWaterWetVertSpv, kWaterWetVertSpv_size);
            VkShaderModule wfs = make_module(vk, kWaterWetFragSpv, kWaterWetFragSpv_size);
            if (wvs && wfs) {
                std::array<VkPipelineShaderStageCreateInfo, 2> wst = st;
                wst[0].module = wvs;
                wst[1].module = wfs;
                VkPipelineDepthStencilStateCreateInfo wds = ds;
                wds.depthTestEnable  = VK_FALSE;
                wds.depthWriteEnable = VK_FALSE;
                VkPipelineColorBlendAttachmentState wba = cba;
                wba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                wba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                wba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
                wba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                VkPipelineColorBlendStateCreateInfo wcb = cb;
                wcb.pAttachments = &wba;
                VkGraphicsPipelineCreateInfo gw = gp;
                gw.pStages            = wst.data();
                gw.pDepthStencilState = &wds;
                gw.pColorBlendState   = &wcb;
                if (vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gw, nullptr, &wet_pipeline_) != VK_SUCCESS)
                    wet_pipeline_ = VK_NULL_HANDLE;   // no wet shore; the water draws as before
            }
            if (wvs) vkDestroyShaderModule(vk, wvs, nullptr);
            if (wfs) vkDestroyShaderModule(vk, wfs, nullptr);
        }
        // Under the water (W6.1): one triangle over the screen, no depth test,
        // no blending -- below the waterline it writes the view it reads from
        // the copy made after the water, seen through the water.
        if (r == VK_SUCCESS && under_rp_) {
            VkShaderModule uvs = make_module(vk, kWaterWetVertSpv, kWaterWetVertSpv_size);
            VkShaderModule ufs = make_module(vk, kWaterUnderFragSpv, kWaterUnderFragSpv_size);
            if (uvs && ufs) {
                std::array<VkPipelineShaderStageCreateInfo, 2> ust = st;
                ust[0].module = uvs;
                ust[1].module = ufs;
                VkPipelineDepthStencilStateCreateInfo uds = ds;
                uds.depthTestEnable  = VK_FALSE;
                uds.depthWriteEnable = VK_FALSE;
                VkPipelineColorBlendAttachmentState uba = cba;
                uba.blendEnable = VK_FALSE;
                VkPipelineColorBlendStateCreateInfo ucb = cb;
                ucb.pAttachments = &uba;
                VkGraphicsPipelineCreateInfo gu = gp;
                gu.pStages            = ust.data();
                gu.pDepthStencilState = &uds;
                gu.pColorBlendState   = &ucb;
                gu.renderPass         = under_rp_;
                if (vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gu, nullptr, &under_pipeline_) != VK_SUCCESS)
                    under_pipeline_ = VK_NULL_HANDLE;
            }
            if (uvs) vkDestroyShaderModule(vk, uvs, nullptr);
            if (ufs) vkDestroyShaderModule(vk, ufs, nullptr);
        }
        // Rivers: the same fragment stage over a ribbon from a vertex buffer.
        VkShaderModule rvs = make_module(vk, kWaterRiverVertSpv, kWaterRiverVertSpv_size);
        if (r == VK_SUCCESS && rvs != VK_NULL_HANDLE) {
            st[0].module = rvs;
            VkVertexInputBindingDescription bind{0, sizeof(RiverVertex), VK_VERTEX_INPUT_RATE_VERTEX};
            std::array<VkVertexInputAttributeDescription, 4> at{};
            at[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(RiverVertex, pos))};
            at[1] = {1, 0, VK_FORMAT_R32G32_SFLOAT,    static_cast<uint32_t>(offsetof(RiverVertex, flow))};
            at[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT,    static_cast<uint32_t>(offsetof(RiverVertex, along))};
            at[3] = {3, 0, VK_FORMAT_R32G32_SFLOAT,    static_cast<uint32_t>(offsetof(RiverVertex, blend))};
            VkPipelineVertexInputStateCreateInfo rvi{};
            rvi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            rvi.vertexBindingDescriptionCount   = 1;
            rvi.pVertexBindingDescriptions      = &bind;
            rvi.vertexAttributeDescriptionCount = static_cast<uint32_t>(at.size());
            rvi.pVertexAttributeDescriptions    = at.data();
            gp.pVertexInputState = &rvi;
            VkGraphicsPipelineCreateInfo gd = gp;
            gd.pDepthStencilState = &dsd;
            gd.pColorBlendState   = &cb_depth;
            auto rdst = st;
            rdst[1].module = dfs;
            gd.pStages = rdst.data();
            if (vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr, &river_pipeline_) != VK_SUCCESS ||
                vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gd, nullptr, &river_depth_pipeline_) != VK_SUCCESS) {
                spdlog::warn("VulkanWaterPass: river pipeline failed -- rivers will not draw");
                if (river_pipeline_) vkDestroyPipeline(vk, river_pipeline_, nullptr);
                river_pipeline_ = VK_NULL_HANDLE;
                river_depth_pipeline_ = VK_NULL_HANDLE;
            }
        }
        if (rvs) vkDestroyShaderModule(vk, rvs, nullptr);
        vkDestroyShaderModule(vk, vs, nullptr);
        vkDestroyShaderModule(vk, fs, nullptr);
        vkDestroyShaderModule(vk, dfs, nullptr);
        if (r != VK_SUCCESS) return false;
    }
    return true;
}

bool VulkanWaterPass::begin_surfaces(uint64_t stamp) {
    // GWS_TEST_WATER_STAMP=1: all of them again in every frame. update_rivers() says so when
    // something has changed and the stamp has not.
    static const bool test = std::getenv("GWS_TEST_WATER_STAMP") != nullptr;
    stamp_tested_ = test && stamp == surfaces_stamp_;
    if (stamp == surfaces_stamp_ && !test) return false;
    surfaces_stamp_ = stamp;
    surfaces_new_ = true;
    draws_.clear();
    lakes_in_.clear();
    rivers_in_.clear();
    lake_refs_.clear();
    return true;
}

void VulkanWaterPass::add_river(const std::vector<glm::vec4>& path,
                                const glm::vec3& deep_color, const glm::vec3& shallow_color,
                                float wave_height, float flow_speed, float wave_scale,
                                float clarity, float reflectivity) {
    if (path.size() < 2) return;
    RiverIn r;
    r.path = path;
    r.pc.center_sx    = glm::vec4(path[0].x, path[0].y, path[0].z, 0.0f);
    r.pc.p0           = glm::vec4(0.0f, wave_height, flow_speed, wave_scale);
    r.pc.deep_clarity = glm::vec4(deep_color, clarity);
    r.pc.shallow_refl = glm::vec4(shallow_color, reflectivity);
    r.pc.river        = glm::vec4(1.0f, flow_speed, 0.0f, 0.0f);
    rivers_in_.push_back(std::move(r));
}

// A river's ribbon, from its shape (scene/water_shape.h, shared with play):
// an end in other water eases into it and stops where it has reached that
// water's level; the other water carries its look and current on from the
// water map (W3.1: lakes, the sea and rivers alike).
void VulkanWaterPass::build_river(uint32_t river, const schizo::scene::water::ShapedRiver& s) {
    const std::vector<glm::vec4>& path = s.path;
    const std::vector<float>& calm = s.calm;
    const std::vector<float>& fade = s.fade;
    // GWS_WATER_LOG=1: what each river joined and over which points (the
    // first frames only) -- to check joins without reading pixels.
    const bool water_log = ::gws::live::on(::gws::live::WaterLog);
    static int logged = 0;
    if (water_log && logged < 16) {
        ++logged;
        int c0 = -1, c1 = -1, f0 = -1, f1 = -1;
        for (size_t i = 0; i < path.size(); ++i) {
            if (calm[i] < 0.999f) { if (c0 < 0) c0 = static_cast<int>(i); c1 = static_cast<int>(i); }
            if (fade[i] < 0.999f) { if (f0 < 0) f0 = static_cast<int>(i); f1 = static_cast<int>(i); }
        }
        spdlog::info("[water] river {} pts (was {}): end {} start {}, eased {}..{}, faded {}..{}",
                     path.size(), s.path_in, s.joined_end ? (s.end_kind ? s.end_kind : "?") : "free",
                     s.joined_start ? (s.start_kind ? s.start_kind : "?") : "free", c0, c1, f0, f1);
    }
    if (path.size() < 2) return;
    // An end in other water (a lake, the sea, another river) stops just inside
    // it (W2.0, rivers W3.1): that water carries on with this river's current
    // and look from the water map.
    const size_t np = path.size();
    const bool still_start = s.joined_start;
    const bool still_end = s.joined_end;
    size_t keep_lo = 0, keep_hi = np - 1;
    // Kept until it has eased all the way to that water's level (calm 0), so
    // the two meet at one height and one look: no step where it stops.
    if (still_start) {
        size_t i = 0;
        while (i + 1 < np && calm[i] < 0.001f) ++i;
        keep_lo = i > 0 ? i - 1 : 0;
    }
    if (still_end) {
        size_t i = np - 1;
        while (i > 0 && calm[i] < 0.001f) --i;
        keep_hi = std::min(np - 1, i + 1);
    }
    if (keep_hi <= keep_lo) { keep_lo = 0; keep_hi = np - 1; }

    constexpr int    kAcross = 4;    // strips across the river
    constexpr size_t kPiece  = 32;   // segments that are drawn, or left out, together
    // A row of vertices across the river at each point that is drawn. Its neighbours share it.
    const uint32_t first_vertex = static_cast<uint32_t>(river_verts_.size());
    float along = 0.0f;
    for (size_t i = 0; i <= keep_hi; ++i) {
        const glm::vec2 c(path[i].x, path[i].z);
        const glm::vec2 a(path[i > 0 ? i - 1 : 0].x, path[i > 0 ? i - 1 : 0].z);
        const glm::vec2 b(path[i + 1 < np ? i + 1 : np - 1].x, path[i + 1 < np ? i + 1 : np - 1].z);
        glm::vec2 dir = b - a;
        dir = glm::dot(dir, dir) > 1e-8f ? glm::normalize(dir) : glm::vec2(1.0f, 0.0f);
        if (i > 0) along += glm::length(c - glm::vec2(path[i - 1].x, path[i - 1].z));
        if (i < keep_lo) continue;       // in other water: the map carries it on
        const glm::vec2 v = s.flow[i];   // downstream, rapids, falls, joined water's drift
        const glm::vec2 side(-dir.y, dir.x);
        const glm::vec2 blend(1.0f, 0.0f);   // shows whole up to where it stops
        for (int k = 0; k <= kAcross; ++k) {
            const float s = -1.0f + 2.0f * static_cast<float>(k) / kAcross;
            const glm::vec2 p = c + side * (path[i].w * s);
            river_verts_.push_back({glm::vec3(p.x, path[i].y, p.y), v, glm::vec2(along, s), blend});
        }
    }
    const size_t segments = keep_hi - keep_lo;
    for (size_t from = 0; from < segments; from += kPiece) {
        const size_t to = std::min(segments, from + kPiece);
        RiverDraw piece;
        piece.pc    = rivers_in_[river].pc;
        piece.river = true;
        piece.of    = river;
        piece.first = static_cast<uint32_t>(river_indices_.size());
        for (size_t i = from; i < to; ++i) {
            const uint32_t row = first_vertex + static_cast<uint32_t>(i) * (kAcross + 1);
            for (uint32_t k = 0; k < kAcross; ++k) {
                const uint32_t a = row + k, b = a + 1, c = a + kAcross + 1, d = c + 1;
                river_indices_.insert(river_indices_.end(), {a, c, b, b, c, d});
            }
        }
        piece.count = static_cast<uint32_t>(river_indices_.size()) - piece.first;
        piece.lo = glm::vec3(1e30f);
        piece.hi = glm::vec3(-1e30f);
        for (size_t v = first_vertex + from * (kAcross + 1); v < first_vertex + (to + 1) * (kAcross + 1); ++v) {
            piece.lo = glm::min(piece.lo, river_verts_[v].pos);
            piece.hi = glm::max(piece.hi, river_verts_[v].pos);
        }
        rivers_.push_back(piece);
    }
}

void VulkanWaterPass::add_lake(const glm::vec3& center, const glm::vec2& size, int nx, int nz,
                               const std::vector<uint8_t>& mask,
                               const glm::vec3& deep_color, const glm::vec3& shallow_color,
                               float wave_height, float wave_speed, float wave_scale,
                               float clarity, float reflectivity, int priority) {
    if (nx <= 0 || nz <= 0 || mask.size() != static_cast<size_t>(nx) * nz) return;
    // A big lake over the terrains (W5.1): the morphing grid, as open water,
    // clipped per pixel to its shore by the water field (water.frag: river.y
    // = -1) -- fine near the camera, coarse far off, where a mesh of its
    // cells is the same everywhere. Smaller lakes keep their mesh (an exact
    // shore at any field resolution). GWS_WATER_GRID_LAKES=1: every lake on
    // the terrains on the grid; 0: none.
    static const int grid_lakes = [] { const char* v = std::getenv("GWS_WATER_GRID_LAKES"); return v ? std::atoi(v) : -1; }();
    const bool on_field = ground_rect_.z > ground_rect_.x &&
                          center.x - 0.5f * size.x >= ground_rect_.x && center.z - 0.5f * size.y >= ground_rect_.y &&
                          center.x + 0.5f * size.x <= ground_rect_.z && center.z + 0.5f * size.y <= ground_rect_.w;
    if (on_field && grid_lakes != 0 && (grid_lakes == 1 || big_water(size, false))) {
        lake_refs_.push_back({center, size, nx, nz, mask, priority});   // a river may end in it
        WaterDraw d;
        d.center_sx    = glm::vec4(center, size.x);
        d.p0           = glm::vec4(size.y, wave_height, wave_speed, wave_scale);
        d.deep_clarity = glm::vec4(deep_color, clarity);
        d.shallow_refl = glm::vec4(shallow_color, reflectivity);
        d.river        = glm::vec4(0.0f, -1.0f, big_water(size, false) ? 1.0f : 0.0f, static_cast<float>(lake_refs_.size()));
        draws_.push_back(d);
        return;
    }
    // The mesh only changes with the lake: keyed on where it is and its cells.
    uint64_t key = 1469598103934665603ull;
    auto mix = [&key](uint64_t v) { key ^= v; key *= 1099511628211ull; };
    auto fb = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return static_cast<uint64_t>(u); };
    mix(fb(center.x)); mix(fb(center.y)); mix(fb(center.z)); mix(fb(size.x)); mix(fb(size.y));
    mix(static_cast<uint64_t>(nx)); mix(static_cast<uint64_t>(nz)); mix(fb(wave_speed)); mix(fb(wave_scale));
    for (size_t i = 0; i < mask.size(); i += 8) {
        uint64_t w = 0;
        for (size_t b = 0; b < 8 && i + b < mask.size(); ++b) w |= static_cast<uint64_t>(mask[i + b] ? 1 : 0) << b;
        mix(w);
    }
    std::shared_ptr<const LakeMesh> mesh;
    for (const auto& m : lake_meshes_)
        if (m->key == key) { mesh = m; break; }
    if (!mesh) {
        const auto lm = std::make_shared<LakeMesh>();
        lm->key = key;
        // The outline by marching squares over the cells' centres (0.9.26):
        // an edge crosses midway between a wet and a dry centre -- the cell's
        // own edge on a straight shore -- and cuts a corner diagonally, where
        // whole cells left a staircase wherever the shore is lower than the
        // lake (an outflow into a river, a dam). Runs of all-wet squares are
        // one strip: the surface is flat (the vertex stage adds the swell).
        const glm::vec2 cell(size.x / nx, size.y / nz);
        const glm::vec2 lo(center.x - size.x * 0.5f, center.z - size.y * 0.5f);
        const glm::vec2 drift = glm::vec2(0.10f, 0.04f) * wave_speed;   // still water: a slow drift
        auto v = [&](float px, float pz) { return RiverVertex{glm::vec3(px, center.y, pz), drift, glm::vec2(px, pz)}; };
        // Samples at the centres, with a dry ring around the rect.
        auto wet = [&](int i, int j) {
            const int x = i - 1, z = j - 1;
            return x >= 0 && z >= 0 && x < nx && z < nz && mask[static_cast<size_t>(z) * nx + x] != 0;
        };
        auto at = [&](float i, float j) { return glm::vec2(lo.x + (i - 0.5f) * cell.x, lo.y + (j - 0.5f) * cell.y); };
        auto full = [&](int i, int j) {
            return i >= 0 && i <= nx && wet(i, j) && wet(i + 1, j) && wet(i + 1, j + 1) && wet(i, j + 1);
        };
        // Runs of all-wet squares along a row are merged, but every vertex a
        // neighbouring row puts on the line they share is put on the run's edge
        // too (0.9.27): a long edge with a vertex of the next row in its middle
        // is a T-junction, and the swell moving that vertex alone opened a crack
        // there. `on_line[j]` = the corners (integer i) used on line j.
        std::vector<std::vector<int>> on_line(static_cast<size_t>(nz) + 2);
        // And a vertex at least every quarter of the swell's length, so a lake
        // swells as a whole rect does -- but no more than about 64k quads.
        size_t wet_cells = 0;
        for (uint8_t m : mask) wet_cells += m ? 1 : 0;
        const int every = std::max({1, static_cast<int>(wave_scale * 0.25f / std::max(cell.x, 1e-3f)),
                                    static_cast<int>(std::ceil(std::sqrt(static_cast<double>(wet_cells) / 65536.0)))});
        for (int j = 0; j <= nz; ++j) {
            int run = -1;
            for (int i = 0; i <= nx + 1; ++i) {
                if (full(i, j)) { if (run < 0) run = i; continue; }
                if (run >= 0) {
                    for (int y = j; y <= j + 1; ++y) {
                        for (int k = run; k < i; k += every) on_line[y].push_back(k);
                        on_line[y].push_back(i);
                    }
                    run = -1;
                }
                if (i > nx) break;
                if (wet(i, j))         on_line[j].push_back(i);
                if (wet(i + 1, j))     on_line[j].push_back(i + 1);
                if (wet(i, j + 1))     on_line[j + 1].push_back(i);
                if (wet(i + 1, j + 1)) on_line[j + 1].push_back(i + 1);
            }
        }
        for (auto& l : on_line) { std::sort(l.begin(), l.end()); l.erase(std::unique(l.begin(), l.end()), l.end()); }
        auto between = [&](int line, int a, int b) {
            std::vector<int> out;
            const auto& l = on_line[static_cast<size_t>(line)];
            for (auto it = std::lower_bound(l.begin(), l.end(), a); it != l.end() && *it <= b; ++it) out.push_back(*it);
            return out;
        };
        for (int j = 0; j <= nz; ++j) {
            int run = -1;   // first square of a run of all-wet squares
            for (int i = 0; i <= nx + 1; ++i) {
                if (full(i, j)) { if (run < 0) run = i; continue; }
                if (run >= 0) {
                    // The run as a strip between its two edges' vertices (both
                    // include its ends), zipped into triangles.
                    const std::vector<int> b = between(j, run, i), t = between(j + 1, run, i);
                    auto bv = [&](size_t k) { const glm::vec2 q = at(static_cast<float>(b[k]), static_cast<float>(j)); return v(q.x, q.y); };
                    auto tv = [&](size_t k) { const glm::vec2 q = at(static_cast<float>(t[k]), static_cast<float>(j + 1)); return v(q.x, q.y); };
                    size_t ib = 0, it = 0;
                    while (ib + 1 < b.size() || it + 1 < t.size()) {
                        if (it + 1 >= t.size() || (ib + 1 < b.size() && b[ib + 1] <= t[it + 1])) {
                            lm->verts.insert(lm->verts.end(), {bv(ib), tv(it), bv(ib + 1)});
                            ++ib;
                        } else {
                            lm->verts.insert(lm->verts.end(), {bv(ib), tv(it), tv(it + 1)});
                            ++it;
                        }
                    }
                    run = -1;
                }
                if (i > nx) break;
                // A square on the shore: its wet corners and the midpoints of
                // its wet-dry edges, in order round it -- a convex polygon.
                const int ci[4] = {i, i + 1, i + 1, i}, cj[4] = {j, j, j + 1, j + 1};
                bool w[4];
                int nw = 0;
                for (int k = 0; k < 4; ++k) { w[k] = wet(ci[k], cj[k]); nw += w[k] ? 1 : 0; }
                if (nw == 0) continue;
                glm::vec2 poly[8];
                int np = 0;
                for (int k = 0; k < 4; ++k) {
                    const int k2 = (k + 1) & 3;
                    if (w[k]) poly[np++] = at(static_cast<float>(ci[k]), static_cast<float>(cj[k]));
                    if (w[k] != w[k2])
                        poly[np++] = at(0.5f * (ci[k] + ci[k2]), 0.5f * (cj[k] + cj[k2]));
                }
                for (int k = 1; k + 1 < np; ++k)
                    lm->verts.insert(lm->verts.end(), {v(poly[0].x, poly[0].y), v(poly[k].x, poly[k].y), v(poly[k + 1].x, poly[k + 1].y)});
            }
        }
        for (const RiverVertex& q : lm->verts) {
            lm->lo = glm::min(lm->lo, q.pos);
            lm->hi = glm::max(lm->hi, q.pos);
        }
        lake_meshes_.push_back(lm);
        mesh = lm;
    }
    lake_refs_.push_back({center, size, nx, nz, mask, priority});   // a river may end in it
    LakeIn lake;
    lake.pc.center_sx    = glm::vec4(center, size.x);
    lake.pc.p0           = glm::vec4(size.y, wave_height, wave_speed, wave_scale);
    lake.pc.deep_clarity = glm::vec4(deep_color, clarity);
    lake.pc.shallow_refl = glm::vec4(shallow_color, reflectivity);
    lake.pc.river        = glm::vec4(0.0f, 0.0f, big_water(size, false) ? 1.0f : 0.0f,
                                     static_cast<float>(lake_refs_.size()));   // still water; z: FFT waves; w: its body in the field
    lake.mesh = std::move(mesh);
    lakes_in_.push_back(std::move(lake));
}

bool VulkanWaterPass::ensure_river_buffer(uint32_t slot, VkDeviceSize bytes) {
    if (bytes <= river_cap_[slot] && river_mapped_[slot]) return true;
    VkDevice vk = device_->get_device();
    // Safe without waiting: nothing in flight draws from this one (kRiverRing).
    river_mapped_[slot] = nullptr;
    if (river_vbo_[slot]) { vkDestroyBuffer(vk, river_vbo_[slot], nullptr); river_vbo_[slot] = VK_NULL_HANDLE; }
    give_back(river_mem_[slot]);
    river_cap_[slot] = 0;
    const VkDeviceSize size = std::max<VkDeviceSize>(bytes + bytes / 2, 64 * 1024);
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size  = size;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk, &bi, nullptr, &river_vbo_[slot]) != VK_SUCCESS) return false;
    if (!memory_for(river_vbo_[slot], river_mem_[slot], MemoryFor::WritingOnCard, &river_mapped_[slot])) return false;
    river_cap_[slot] = size;
    return true;
}

const VulkanWaterPass::GridIndices* VulkanWaterPass::grid_indices(int q) {
    for (const GridIndices& g : grid_indices_) if (g.q == q) return &g;
    if (q <= 0 || (q + 1) * (q + 1) > 65535) return nullptr;   // 16-bit indices
    VkDevice vk = device_->get_device();
    GridIndices g;
    g.q = q;
    g.count = static_cast<uint32_t>(q * q * 6);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = g.count * sizeof(uint16_t);
    bi.usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk, &bi, nullptr, &g.buffer) != VK_SUCCESS) return nullptr;
    void* p = nullptr;
    if (!memory_for(g.buffer, g.memory, MemoryFor::Writing, &p)) {
        vkDestroyBuffer(vk, g.buffer, nullptr);
        return nullptr;
    }
    // The triangles the unindexed grid had, in its order: per quad (0,0)(0,1)(1,0)
    // and (1,0)(0,1)(1,1) -- the same rasterisation to the bit.
    auto* idx = static_cast<uint16_t*>(p);
    const int w = q + 1;
    static const int off[6][2] = {{0, 0}, {0, 1}, {1, 0}, {1, 0}, {0, 1}, {1, 1}};
    for (int cz = 0; cz < q; ++cz)
        for (int cx = 0; cx < q; ++cx)
            for (const auto& o : off) *idx++ = static_cast<uint16_t>((cz + o[1]) * w + cx + o[0]);
    grid_indices_.push_back(g);
    return &grid_indices_.back();
}

void VulkanWaterPass::draw_grid(VkCommandBuffer cmd, int q, int& bound) {
    const GridIndices* g = grid_indices(q);
    if (!g) return;
    if (bound != q) { vkCmdBindIndexBuffer(cmd, g->buffer, 0, VK_INDEX_TYPE_UINT16); bound = q; }
    vkCmdDrawIndexed(cmd, g->count, 1, 0, 0, 0);
}

void VulkanWaterPass::execute(VkCommandBuffer cmd,
                              const glm::mat4& view,
                              const glm::mat4& proj,
                              const glm::vec3& camera_position,
                              float time_seconds,
                              const std::function<void(const char*)>& step) {
    auto next = [&](const char* name) { if (step) step(name); };
    under_ = false;
    ++frame_count_;
    if (!enabled_ || no_water() || pipeline_ == VK_NULL_HANDLE || !full_ || !framebuffer_) return;
    update_rivers();
    // The body of water the eye is in, if any (W6.1): its waves may reach the
    // lens, so a little above its level counts (the shader decides per pixel).
    {
        float level = 0.0f;
        WaterDraw pc{};
        if (eye_in(camera_position, pc, level) && under_pipeline_ && under_fb_ && scene_src_ && copy_image_) {
            under_ = true;
            under_depth_ = level - camera_position.y;
            under_pc_ = pc;
            under_pc_.center_sx.y = level;
        }
    }
    FrameUBO u{};
    u.view       = view;
    // The water's own far plane (W5.3): it is drawn to the horizon although the
    // scene ends before it. The scene's depth is still read with the scene's own.
    u.proj       = camera_depth_reaching(proj, kHorizon * 1.5f);
    u.inv_view_proj = glm::inverse(proj * view);           // the scene's, to read its depth
    u.cam_time   = glm::vec4(camera_position, time_seconds);
    last_cam_    = camera_position;

    // Open water as morphing grids (W5.1): each body's nodes for this camera,
    // the dry ones and those out of view left out.
    node_draws_.clear();
    glm::vec4 sides[4];
    sides_of(u.proj * view, sides);
    bool shows = false;   // some water, or the ground that it wets
    choose_rivers(sides, true, shows);
    {
        namespace sw = schizo::scene::water;
        const sw::LodParams prm;
        for (const WaterDraw& d : draws_) {
            const float level = d.center_sx.y, amp = std::abs(d.p0.y) * 1.2f + 0.5f;
            const bool horizon = d.lod.z > 0.5f;
            const glm::vec2 c(d.center_sx.x, d.center_sx.z), half(d.center_sx.w * 0.5f, d.p0.x * 0.5f);
            const glm::vec2 lo = horizon ? glm::vec2(camera_position.x, camera_position.z) - glm::vec2(kHorizon) : c - half;
            const glm::vec2 hi = horizon ? glm::vec2(camera_position.x, camera_position.z) + glm::vec2(kHorizon) : c + half;
            auto seen = [&](const glm::vec2& a, const glm::vec2& b) {
                const glm::vec3 from(a.x, level - amp, a.y), to(b.x, level + amp, b.y);
                if (!within(sides, from - kShore, to + kShore) || hidden(from - kShore, to + kShore)) return false;
                shows = true;
                return within(sides, from, to);
            };
            auto wet = [&](const glm::vec2& a, const glm::vec2& b) { return field_wet(a, b); };
            for (const sw::LodNode& n : sw::select_water_lod(prm, lo, hi, camera_position, level, amp, wet, seen)) {
                WaterDraw nd = d;
                nd.node = glm::vec4(n.origin, n.cell, static_cast<float>(n.cells));
                nd.lod  = glm::vec4(n.morph_start, n.morph_end, d.lod.z, static_cast<float>(n.level));
                node_draws_.push_back(nd);
            }
        }
    }
    // Nothing of it in the picture, in a tunnel or behind a house: only its waves go on, which
    // Play reads. (The copy's image is made readable once in any case.)
    if (!shows && !under_ && copy_ready_ && debug_view_ == 0) {
        waves_on_ = false;
        if (fft_wanted()) { waves_.update(cmd, fft_clock(time_seconds)); waves_on_ = waves_.patches().w > 0.5f; }
        time_now_ = last_time_ = time_seconds;
        return;
    }
    u.sun_dir    = glm::vec4(sun_direction_, 0.0f);
    u.sun_color  = glm::vec4(sun_color_, 0.0f);
    // The scene before the water (0.9.22): copied, so the water can refract and
    // reflect it. Without the HDR image the copy is only made readable, and
    // resolution.z = 0 tells the shader to blend over the scene as before.
    const bool copy_scene = scene_src_ != VK_NULL_HANDLE && copy_image_ != VK_NULL_HANDLE;
    next("copy");
    if (copy_image_ && (copy_scene || !copy_ready_)) {
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageMemoryBarrier b[2]{};
        for (auto& x : b) {
            x.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            x.srcQueueFamilyIndex = x.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            x.subresourceRange = range;
        }
        b[0].image = copy_image_;
        b[0].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;   // last frame's copy is not needed
        b[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b[0].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b[1].image = scene_src_;
        b[1].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        b[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                             0, nullptr, 0, nullptr, copy_scene ? 2u : 1u, b);
        if (copy_scene) {
            VkImageCopy region{};
            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.dstSubresource = region.srcSubresource;
            region.extent = {drawn(width_, height_).width, drawn(width_, height_).height, 1};
            vkCmdCopyImage(cmd, scene_src_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           copy_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        }
        b[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b[1].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b[1].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                             VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                             0, nullptr, 0, nullptr, copy_scene ? 2u : 1u, b);
        copy_ready_ = true;
    }
    const VkExtent2D filled = drawn(width_, height_);
    // Below the ground there is no water to be seen from underneath (water.frag).
    const bool buried = below_ground(camera_position);
    // So deep that nothing of the surface comes through (e^-7.7 of its clearest colour).
    const bool no_surface = under_ && under_depth_ * kAbsorbLeast > 7.7f * std::max(under_pc_.deep_clarity.w, 0.05f);
    u.resolution = glm::vec4(static_cast<float>(filled.width), static_cast<float>(filled.height), copy_scene ? 1.0f : 0.0f,
                             buried ? 1.0f : 0.0f);
    time_now_ = time_seconds;
    for (uint32_t i = 0; i < kRipples; ++i) u.ripples[i] = ripples_[i];
    flush_grid(cmd, map_grid_);
    flush_grid(cmd, field_grid_);
    u.map_rect = map_grid_.ready ? map_rect_ : glm::vec4(0.0f);
    u.field_rect = field_grid_.ready ? field_rect_ : glm::vec4(0.0f);
    u.fine_rect = field_grid_.ready && field_rect_.z > 0.0f ? fine_rect_ : glm::vec4(0.0f);
    u.debug = glm::vec4(static_cast<float>(debug_view_), 0.0f, 0.0f, 0.0f);
    // The FFT waves (W5.2): outside the render pass, once a frame -- only
    // when some water has them (GWS_WATER_FFT=0: the sines everywhere).
    if (fft_wanted()) { waves_.update(cmd, fft_clock(time_seconds)); u.waves = waves_.patches(); }
    else { waves_.lay_out(cmd); u.waves = glm::vec4(0.0f); }
    waves_on_  = u.waves.w > 0.5f;
    last_time_ = time_seconds;
    u.dry_count = glm::vec4(static_cast<float>(dry_count_), 0.0f, 0.0f, 0.0f);
    for (uint32_t i = 0; i < kMaxDry * 4; ++i) u.dry[i] = dry_[i];
    u.sun = sun_maps_;
    cmd_update_uniform(cmd, ubo_, &u, sizeof(u));   // not a memcpy: a frame in flight may read it

    next("depth");
    VkClearValue clears[2]{};
    clears[1].depthStencil = {kFarDepth, 0};
    VkRenderPassBeginInfo rb{};
    rb.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rb.renderPass        = render_pass_;
    rb.framebuffer       = framebuffer_;
    rb.renderArea.extent = drawn(width_, height_);
    rb.clearValueCount   = 2;
    rb.pClearValues      = clears;
    vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);

    draw_into_part(cmd, width_, height_);

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_,
                            0, 1, &set_, 0, nullptr);
    // Twice: the depth of the nearest water, then each surface shaded where
    // it is that nearest one.
    int grid_bound = 0;   // the grid indices bound (draw_grid)
    for (int phase = 0; phase < 2; ++phase) {
        const bool depth_only = phase == 0;
        // The wet shore first, under the water drawn over it (W3.4).
        if (!depth_only) next("wet");
        if (!depth_only && wet_pipeline_ && field_grid_.ready && !buried) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, wet_pipeline_);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
        if (!depth_only) next("surface");
        if (no_surface) continue;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, depth_only ? depth_pipeline_ : pipeline_);
        for (const WaterDraw& d : node_draws_) {
            vkCmdPushConstants(cmd, layout_,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(WaterDraw), &d);
            draw_grid(cmd, static_cast<int>(d.node.w + 0.5f), grid_bound);
        }
        if (rivers_ok_ && river_pipeline_) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, depth_only ? river_depth_pipeline_ : river_pipeline_);
            draw_rivers(cmd);
            grid_bound = 0;
        }
    }
    vkCmdEndRenderPass(cmd);
    next("under");
    // Under the water (W6.1): the view now -- the scene and the water, before
    // the air's clouds, shafts and fog -- kept in the scene copy (its use for
    // the water's refraction is over) for execute_under.
    if (under_) {
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageMemoryBarrier b[2]{};
        for (auto& x : b) {
            x.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            x.srcQueueFamilyIndex = x.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            x.subresourceRange = range;
        }
        b[0].image = copy_image_;
        b[0].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b[0].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b[1].image = scene_src_;
        b[1].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        b[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
        VkImageCopy region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = region.srcSubresource;
        region.extent = {drawn(width_, height_).width, drawn(width_, height_).height, 1};
        vkCmdCopyImage(cmd, scene_src_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       copy_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        b[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b[1].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b[1].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                             VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
    }
}

void VulkanWaterPass::execute_under(VkCommandBuffer cmd) {
    if (!under_ || !under_pipeline_ || !under_fb_) return;
    VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass        = under_rp_;
    rb.framebuffer       = under_fb_;
    rb.renderArea.extent = drawn(width_, height_);
    vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    draw_into_part(cmd, width_, height_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set_, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, under_pipeline_);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(WaterDraw), &under_pc_);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
}

bool VulkanWaterPass::create_under_framebuffer(VkImageView hdr_color_view) {
    VkDevice vk = device_->get_device();
    if (under_fb_) { vkDestroyFramebuffer(vk, under_fb_, nullptr); under_fb_ = VK_NULL_HANDLE; }
    if (!under_rp_ || !hdr_color_view) return false;
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass      = under_rp_;
    fb.attachmentCount = 1;
    fb.pAttachments    = &hdr_color_view;
    fb.width           = width_;
    fb.height          = height_;
    fb.layers          = 1;
    if (vkCreateFramebuffer(vk, &fb, nullptr, &under_fb_) != VK_SUCCESS) { under_fb_ = VK_NULL_HANDLE; return false; }
    return true;
}

void VulkanWaterPass::set_sun_shadow(VkImageView view) {
    if (!device_ || !set_ || !view) return;
    VkDescriptorImageInfo info{gbuffer_sampler_, view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstBinding = 8; w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &info;
    for (VkDescriptorSet s : {set_, caster_set_}) {
        if (!s) continue;
        w.dstSet = s;
        vkUpdateDescriptorSets(device_->get_device(), 1, &w, 0, nullptr);
    }
    shadow_bound_ = true;
}

bool VulkanWaterPass::fft_wanted() const {
    const bool off = ::gws::live::on(::gws::live::WaterFftOff);
    if (off) return false;
    for (const WaterDraw& d : draws_) if (d.river.z > 0.5f) return true;
    for (const LakeIn& l : lakes_in_) if (l.pc.river.z > 0.5f) return true;
    return false;
}

float VulkanWaterPass::fft_clock(float t) {
    if (t == fft_in_) return fft_t_;
    float speed = 1.0f, biggest = -1.0f;
    auto consider = [&](const WaterDraw& d) {
        if (d.river.z < 0.5f) return;
        const float area = d.lod.z > 0.5f ? 1e30f : d.center_sx.w * d.p0.x;
        if (area > biggest) { biggest = area; speed = std::max(d.p0.z, 0.0f); }
    };
    for (const WaterDraw& d : draws_) consider(d);
    for (const LakeIn& l : lakes_in_) consider(l.pc);
    // Stepped, not scaled: a new speed carries on from where the waves are.
    fft_t_ = fft_in_ < 0.0f || t < fft_in_ ? t * speed : fft_t_ + (t - fft_in_) * speed;
    fft_in_ = t;
    return fft_t_;
}

float VulkanWaterPass::surface_offset(const glm::vec2& p) const {
    WaterDraw pc{};
    float level = 0.0f;
    if (!find_camera_water(glm::vec3(p.x, -1e30f, p.y), pc, level) || pc.river.x > 0.5f) return 0.0f;
    // Smaller in the shallows, flat at the shore (water_swell.glsl swell_shoal).
    float shoal = 1.0f;
    if (const auto& field = fine_copy_ && fine_copy_->index(p) >= 0 ? fine_copy_ : field_copy_) {
        const long i = field->index(p);
        if (i >= 0 && std::abs(static_cast<float>(field->body[static_cast<size_t>(i)]) - pc.river.w) < 0.5f) {
            const float d = field->depth[static_cast<size_t>(i)];
            auto smooth = [](float a, float b, float x) { const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); };
            shoal = smooth(0.0f, 0.35f, d) * glm::mix(0.45f, 1.0f, smooth(0.0f, 0.5f * std::max(pc.p0.w, 0.1f), d));
        }
    }
    if (pc.river.z > 0.5f && waves_on_) {
        // The FFT waves (fft_shift): the point drawn here was moved sideways
        // from its rest position -- one step back to it.
        auto smooth = [](float a, float b, float x) { const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f); return t * t * (3.0f - 2.0f * t); };
        const float s = std::clamp(pc.p0.w / 14.0f, 0.25f, 4.0f);
        const float dist = glm::length(glm::vec3(p.x, level, p.y) - last_cam_);
        const glm::vec3 w(1.0f, 1.0f - smooth(400.0f, 1200.0f, dist), 1.0f - smooth(40.0f, 160.0f, dist));
        glm::vec3 sh;
        if (!waves_.shift_at(p, s, w, sh)) return 0.0f;
        const float k = 2.0f * pc.p0.y * shoal;
        const glm::vec2 rest = p - glm::vec2(sh.x, sh.z) * k;
        if (!waves_.shift_at(rest, s, w, sh)) return 0.0f;
        return sh.y * k;
    }
    // A pond's three sines (wave_h).
    const float kk = 6.2831853f / std::max(pc.p0.w, 0.01f), sp = pc.p0.z, t = last_time_;
    const glm::vec2 d1 = glm::normalize(glm::vec2(1.0f, 0.15f)), d2 = glm::normalize(glm::vec2(-0.4f, 0.9f)),
                    d3 = glm::normalize(glm::vec2(0.7f, -0.7f));
    const float h = 0.55f * std::sin(glm::dot(p, d1) * kk + t * sp * 1.0f) +
                    0.30f * std::sin(glm::dot(p, d2) * kk * 1.9f + t * sp * 1.35f) +
                    0.15f * std::sin(glm::dot(p, d3) * kk * 3.7f + t * sp * 0.8f);
    return h * pc.p0.y * shoal;
}

namespace {
// FNV-1a, eight bytes at a time.
void mix_bytes(uint64_t& h, const void* p, size_t n) {
    const auto* b = static_cast<const unsigned char*>(p);
    for (; n >= 8; b += 8, n -= 8) { uint64_t v; std::memcpy(&v, b, 8); h = (h ^ v) * 1099511628211ull; h ^= h >> 32; }
    for (; n > 0; ++b, --n) h = (h ^ *b) * 1099511628211ull;
}
}  // namespace

// The colours and the waves of every surface, and where an open one is.
uint64_t VulkanWaterPass::looks_key() const {
    uint64_t h = 1469598103934665603ull;
    for (const WaterDraw& d : draws_)  mix_bytes(h, &d, sizeof(d));
    for (const LakeIn& l : lakes_in_)  mix_bytes(h, &l.pc, sizeof(l.pc));
    for (const RiverIn& r : rivers_in_) mix_bytes(h, &r.pc, sizeof(r.pc));
    return h;
}

// Everything that the rivers' shapes and the vertices come from.
uint64_t VulkanWaterPass::shape_key() const {
    uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](const void* p, size_t n) { mix_bytes(h, p, n); };
    for (const RiverIn& r : rivers_in_) {
        const size_t n = r.path.size();
        mix(&n, sizeof(n));
        mix(r.path.data(), n * sizeof(glm::vec4));
        mix(&r.pc.river.y, sizeof(float));   // how fast it flows
    }
    for (const LakeIn& l : lakes_in_) mix(&l.mesh->key, sizeof(l.mesh->key));
    for (const auto& l : lake_refs_) {
        mix(&l.center, sizeof(l.center));
        mix(&l.size, sizeof(l.size));
        mix(&l.priority, sizeof(l.priority));
        mix(&l.nx, sizeof(l.nx));
        mix(&l.nz, sizeof(l.nz));
        if (!l.mask.empty()) mix(l.mask.data(), l.mask.size());
    }
    mix(&ground_version_, sizeof(ground_version_));
    return h;
}

bool VulkanWaterPass::below_ground(const glm::vec3& at) const {
    float ground = 0.0f;
    return ground_height_ && ground_height_(at.x, at.z, ground) && at.y < ground;
}

bool VulkanWaterPass::eye_in(const glm::vec3& eye, WaterDraw& pc, float& level) const {
    // Not inside a dry volume (W6.2: a cabin, a diving bell): no water there.
    for (uint32_t i = 0; i < dry_count_; ++i) {
        const glm::vec4 P(eye, 1.0f);
        const glm::vec3 q(glm::dot(dry_[i * 4], P), glm::dot(dry_[i * 4 + 1], P), glm::dot(dry_[i * 4 + 2], P));
        if (dry_[i * 4 + 3].x > 0.5f ? glm::dot(q, q) < 1.0f
                                     : (std::abs(q.x) < 1.0f && std::abs(q.y) < 1.0f && std::abs(q.z) < 1.0f))
            return false;
    }
    // Nor under the bed: that is ground, whatever lies over it.
    return find_camera_water(eye, pc, level) && eye.y < level + 2.0f * std::abs(pc.p0.y) + 0.2f && !below_ground(eye);
}

VulkanWaterPass::Dive VulkanWaterPass::dive(const glm::vec3& eye) const {
    Dive d;
    WaterDraw pc{};
    if (!enabled_ || no_water() || !eye_in(eye, pc, d.level) || eye.y >= d.level) return d;
    d.in = true;
    d.clarity = std::max(pc.deep_clarity.w, 0.05f);
    return d;
}

bool VulkanWaterPass::find_camera_water(const glm::vec3& cam, WaterDraw& pc, float& level) const {
    const glm::vec2 p(cam.x, cam.z);
    // A river as drawn: the nearest within its half width.
    auto in_river = [&](WaterDraw& out) {
        float best = 1e30f;
        for (const RiverIn& r : rivers_in_)
            for (size_t i = 0; i + 1 < r.path.size(); ++i) {
                const glm::vec2 a(r.path[i].x, r.path[i].z), b(r.path[i + 1].x, r.path[i + 1].z);
                const glm::vec2 ab = b - a;
                const float t = glm::dot(ab, ab) > 1e-8f ? std::clamp(glm::dot(p - a, ab) / glm::dot(ab, ab), 0.0f, 1.0f) : 0.0f;
                const float d = glm::length(p - (a + ab * t));
                const float hw = glm::mix(r.path[i].w, r.path[i + 1].w, t);
                if (d <= hw && d < best) { best = d; out = r.pc; }
            }
        return best < 1e30f;
    };
    // Over the terrains the field knows: which still body is here, or a river,
    // and its level; dry is dry.
    if (field_copy_) {
        const long i = field_copy_->index(p);
        if (i >= 0) {
            const size_t k = static_cast<size_t>(i);
            level = field_copy_->level[k];
            if (level < -1e29f) return false;
            const int body = field_copy_->body[k];
            if (body > 0) {
                for (const WaterDraw& d : draws_)
                    if (std::abs(d.river.w - static_cast<float>(body)) < 0.5f) { pc = d; return true; }
                for (const LakeIn& l : lakes_in_)
                    if (std::abs(l.pc.river.w - static_cast<float>(body)) < 0.5f) { pc = l.pc; return true; }
            }
            if (field_copy_->river[k] && in_river(pc)) return true;
            return false;
        }
    }
    // Off the terrains: open water whose rect (or the sea to the horizon) is
    // here, over ground below it; the highest.
    bool found = false;
    for (const WaterDraw& d : draws_) {
        const bool horizon = d.lod.z > 0.5f;
        if (!horizon && (std::abs(p.x - d.center_sx.x) > 0.5f * d.center_sx.w || std::abs(p.y - d.center_sx.z) > 0.5f * d.p0.x))
            continue;
        float g = 0.0f;
        if (ground_height_ && ground_height_(p.x, p.y, g) && g >= d.center_sx.y) continue;
        if (!found || d.center_sx.y > level) { level = d.center_sx.y; pc = d; found = true; }
    }
    return found;
}

// After begin_surfaces() has let all surfaces be added again: their shapes and vertices when
// something about those is new, and only the looks when a colour or a wave has changed.
void VulkanWaterPass::update_rivers() {
    if (field_builder_) field_builder_->poll();       // show_field()
    if (surfaces_new_) {
        GWS_PROFILE_ZONE("water.rivers");
        surfaces_new_ = false;
        std::erase_if(lake_meshes_, [](const auto& mesh) { return mesh.use_count() == 1; });   // no lake has it any more
        const uint64_t key = shape_key(), looks = looks_key();
        if (stamp_tested_ && (key != shape_key_ || looks != looks_key_))
            spdlog::error("[water] {} changed and the stamp of the surfaces did not", key != shape_key_ ? "a shape" : "a look");
        looks_key_ = looks;
        if (key != shape_key_) {
            shape_key_ = key;
            shape_rivers();
        } else {
            for (RiverDraw& d : rivers_) d.pc = d.river ? rivers_in_[d.of].pc : lakes_in_[d.of].pc;
        }
        update_map();
        field_stale_ = true;
    }
    if (field_stale_) update_field();
    update_fine();
}

// Which river each one runs into, then each shaped (scene/water_shape.h), after those it joins;
// and the vertices of them all into the next buffer.
void VulkanWaterPass::shape_rivers() {
    GWS_PROFILE_ZONE("water.rivers_shape");
    namespace sw = schizo::scene::water;
    const auto t0 = std::chrono::steady_clock::now();
    rivers_.clear();
    for (uint32_t i = 0; i < lakes_in_.size(); ++i) {
        const LakeMesh& mesh = *lakes_in_[i].mesh;
        if (mesh.verts.empty()) continue;
        RiverDraw d;
        d.pc    = lakes_in_[i].pc;
        d.first = static_cast<uint32_t>(river_verts_.size());
        d.count = static_cast<uint32_t>(mesh.verts.size());
        d.of    = i;
        d.lo    = mesh.lo;
        d.hi    = mesh.hi;
        rivers_.push_back(d);
        river_verts_.insert(river_verts_.end(), mesh.verts.begin(), mesh.verts.end());
    }
    sw::WaterSet set;
    set.still = lake_refs_;
    set.ground = ground_height_;
    std::vector<sw::RiverIn> ins;
    ins.reserve(rivers_in_.size());
    for (const RiverIn& r : rivers_in_) ins.push_back({r.path, r.pc.river.y});
    const std::vector<sw::RiverLink> links = sw::link_rivers(set, ins);
    std::vector<size_t> order(ins.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return links[a].order < links[b].order; });
    shaped_.assign(ins.size(), {});
    for (size_t i : order) {
        shaped_[i] = sw::shape_river(set, ins, i, links[i]);
        build_river(static_cast<uint32_t>(i), shaped_[i]);
    }

    const VkDeviceSize verts = river_verts_.size() * sizeof(RiverVertex), indices = river_indices_.size() * sizeof(uint32_t);
    river_slot_ = (river_slot_ + 1) % kRiverRing;
    river_indices_at_ = verts;
    rivers_ok_ = !rivers_.empty() && ensure_river_buffer(river_slot_, verts + indices);
    if (rivers_ok_) {
        auto* to = static_cast<unsigned char*>(river_mapped_[river_slot_]);
        std::memcpy(to, river_verts_.data(), verts);
        if (indices) std::memcpy(to + verts, river_indices_.data(), indices);
    }
    if (::gws::live::on(::gws::live::WaterLog))
        spdlog::info("[water] {} rivers and {} lakes shaped in {:.2f} ms: {} pieces, {} vertices, {} indices", ins.size(), lakes_in_.size(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), rivers_.size(),
                     river_verts_.size(), river_indices_.size());
    std::vector<RiverVertex>().swap(river_verts_);   // the buffer has them now
    std::vector<uint32_t>().swap(river_indices_);
}

namespace {
// The map as the card has it.
void pack_map(const schizo::scene::water::WaterMap& m, uint16_t* to) {
    constexpr size_t layer = static_cast<size_t>(schizo::scene::water::WaterMap::kSize) * schizo::scene::water::WaterMap::kSize;
    if (m.empty()) { std::memset(to, 0, layer * 3 * 4 * sizeof(uint16_t)); return; }
    const std::vector<glm::vec4>* layers[3] = {&m.a, &m.b, &m.c};
    for (size_t l = 0; l < 3; ++l)
        for (size_t i = 0; i < layer; ++i)
            for (int k = 0; k < 4; ++k) to[(l * layer + i) * 4 + static_cast<size_t>(k)] = glm::packHalf1x16((*layers[l])[i][k]);
}
}  // namespace

// The water map (W2.0): rebuilt only when the rivers change.
void VulkanWaterPass::update_map() {
    if (!map_grid_.image) return;
    namespace sw = schizo::scene::water;
    std::vector<sw::RiverLook> looks;
    looks.reserve(rivers_in_.size());
    for (const RiverIn& r : rivers_in_)
        looks.push_back({glm::vec3(r.pc.deep_clarity), r.pc.deep_clarity.w, glm::vec3(r.pc.shallow_refl), r.pc.p0.w});
    const uint64_t key = sw::water_map_key(shaped_, looks);
    if (key == map_key_) return;
    map_key_ = key;
    GWS_PROFILE_ZONE("water.map");
    const sw::WaterMap m = sw::build_water_map(shaped_, looks);
    pack_map(m, map_grid_.begin_write());
    map_rect_ = m.empty() ? glm::vec4(0.0f) : glm::vec4(m.origin, 1.0f / m.extent.x, 1.0f / m.extent.y);
}

// The water field (W2.1), being built: what it is made of, copied, and then the field as the card
// and the picture want it. Any thread may do it.
struct VulkanWaterPass::FieldWork {
    static constexpr int    N     = schizo::scene::water::WaterField::kSize;
    static constexpr size_t kAll  = static_cast<size_t>(N) * N;
    static constexpr float  kNone = -1e30f;

    schizo::scene::water::WaterSet                 set;
    std::vector<schizo::scene::water::ShapedRiver> rivers;
    glm::vec4              rect{0.0f};
    std::vector<float>     ground;      // in the middle of each texel; kNone: there is none
    std::vector<glm::vec2> settled;     // the same for a Settle water run's current; empty: there was none

    // The fine level: the field over everything, and the rivers' looks for its part of the map.
    std::shared_ptr<const schizo::scene::water::WaterField> over;
    std::vector<schizo::scene::water::RiverLook>            looks;

    std::shared_ptr<schizo::scene::water::WaterField> field;
    std::vector<uint16_t>  packed;      // the two layers of the picture
    std::vector<uint16_t>  map;         // the fine level: the map's three
    std::vector<uint32_t>  wet_sum;     // wet texels summed, to skip dry grid nodes (W5.1)
    double                 ms = 0.0;

    glm::vec2 middle(size_t x, size_t z) const {
        return glm::vec2(rect) + (glm::vec2(x, z) + 0.5f) * ((glm::vec2(rect.z, rect.w) - glm::vec2(rect)) / static_cast<float>(N));
    }
    /// The ground and the settled current in some rows.
    void read(const VulkanWaterPass& pass, size_t from, size_t to) {
        if (ground.empty()) {
            ground.assign(kAll, kNone);
            if (pass.settled_at_) settled.assign(kAll, glm::vec2(kNone));
        }
        const auto row = [&pass, this, from](size_t i) {
            const size_t z = from + i;
            for (size_t x = 0; x < static_cast<size_t>(N); ++x) {
                const glm::vec2 p = middle(x, z);
                float h = 0.0f;
                if (pass.ground_height_ && pass.ground_height_(p.x, p.y, h)) ground[z * N + x] = h;
                glm::vec2 v;
                if (!settled.empty() && pass.settled_at_ && pass.settled_at_(p, v)) settled[z * N + x] = v;
            }
        };
        if (auto& jobs = gws::jobs::JobSystem::instance(); jobs.initialized()) jobs.parallel_for(0, to - from, [&row](size_t i) { row(i); });
        else for (size_t i = 0; i < to - from; ++i) row(i);
    }
    size_t at(const glm::vec2& p) const {
        const glm::vec2 t = (p - glm::vec2(rect)) / (glm::vec2(rect.z, rect.w) - glm::vec2(rect)) * static_cast<float>(N);
        return static_cast<size_t>(std::clamp(static_cast<int>(t.y), 0, N - 1)) * N + static_cast<size_t>(std::clamp(static_cast<int>(t.x), 0, N - 1));
    }
    void build() {
        GWS_PROFILE_ZONE("water.field_build");
        namespace sw = schizo::scene::water;
        const auto t0 = std::chrono::steady_clock::now();
        set.ground = [this](float x, float z, float& h) { h = ground[at({x, z})]; return h > -1e29f; };
        sw::SettledAt current;
        if (!settled.empty()) current = [this](const glm::vec2& p, glm::vec2& v) { v = settled[at(p)]; return v.x > -1e29f; };
        field = std::make_shared<sw::WaterField>(sw::build_water_field(set, rivers, rect, {}, current, over.get()));
        const sw::WaterField& f = *field;
        if (over) {
            map.resize(kAll * 3 * 4);
            pack_map(sw::build_water_map(rivers, looks, &rect), map.data());
        }
        packed.resize(kAll * 2 * 4);
        for (size_t i = 0; i < kAll; ++i) {
            const bool wet = f.level[i] > -1e29f;
            // Shore: metres to the shore, signed -- in the water +, on land - (W3.4).
            const float a[4] = {wet ? f.level[i] : -60000.0f, f.flow[i].x, f.flow[i].y,
                                wet ? f.shore[i] : -std::min(f.land[i], 60000.0f)};
            const float near = f.near_level[i] > -1e29f ? f.near_level[i] : -60000.0f;   // the nearest water's level
            // River: 1, 2 where its current is a Settle water run's (W4.6).
            const float rv = f.river[i] ? (f.settled[i] ? 2.0f : 1.0f) : 0.0f;
            const float b[4] = {f.depth[i], static_cast<float>(f.body[i]), rv, near};
            for (size_t k = 0; k < 4; ++k) {
                packed[i * 4 + k] = glm::packHalf1x16(a[k]);
                packed[(kAll + i) * 4 + k] = glm::packHalf1x16(b[k]);
            }
        }
        constexpr size_t W = N + 1;
        wet_sum.assign(W * W, 0u);
        for (size_t z = 0; z < N; ++z)
            for (size_t x = 0; x < N; ++x)
                wet_sum[(z + 1) * W + (x + 1)] = (f.level[z * N + x] > -1e29f ? 1u : 0u) + wet_sum[z * W + (x + 1)] + wet_sum[(z + 1) * W + x] - wet_sum[z * W + x];
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
};

void VulkanWaterPass::build_field_beside() {
    field_builder_ = std::make_unique<gws::tasks::TaskRunner>();
    field_builder_->start(1);
}

void VulkanWaterPass::drop_fine() {
    fine_rect_ = fine_at_ = glm::vec4(0.0f);
    fine_key_ = 0;
    fine_work_.reset();
    fine_copy_.reset();
    fine_wet_sum_.clear();
}

void VulkanWaterPass::drop_field() {
    drop_fine();
    field_rect_ = glm::vec4(0.0f);
    field_wet_sum_.clear();
    if (field_copy_) { field_copy_.reset(); ++field_serial_; }
}

// Rebuilt when the water or the ground has changed, but at most every ten frames (sculpting).
void VulkanWaterPass::update_field() {
    if (!field_grid_.image || ground_rect_.z <= ground_rect_.x) {
        // No terrain: no field, and not the one of the scene that was open before.
        field_stale_ = false;
        field_key_ = 0;
        drop_field();
        return;
    }
    if (field_coming_) return;
    if (field_key_ != 0 && frame_count_ - field_built_frame_ < 10) return;
    field_stale_ = false;
    namespace sw = schizo::scene::water;
    const auto work = std::make_shared<FieldWork>();
    work->set.still = lake_refs_;
    const uint64_t key = sw::water_field_key(work->set, shaped_, ground_rect_, ground_version_) ^
                         (settled_version_ * 0xC2B2AE3D27D4EB4Full);
    if (key == field_key_) return;
    field_key_ = key;
    field_built_frame_ = frame_count_;
    GWS_PROFILE_ZONE("water.field");
    work->rivers = shaped_;
    work->rect   = ground_rect_;
    // The ground changes under a brush, so it is read here and now. The rest needs only this.
    work->read(*this, 0, FieldWork::N);

    if (!field_builder_ || ::gws::live::on(::gws::live::LoadAtOnce)) {
        work->build();
        show_field(*work);
        return;
    }
    if (field_copy_ && (field_copy_->origin != glm::vec2(work->rect) || field_copy_->extent != glm::vec2(work->rect.z, work->rect.w) - glm::vec2(work->rect)))
        drop_field();       // of another ground: worse than none
    field_coming_ = true;
    field_builder_->submit("Water field", [work](gws::tasks::TaskContext&) {
        gws::tasks::give_way();
        work->build();
    }, [this, work](const gws::tasks::TaskInfo& info) {
        field_coming_ = false;
        if (info.state == gws::tasks::TaskState::Succeeded && work->rect == ground_rect_) return show_field(*work);
        if (info.state == gws::tasks::TaskState::Failed) spdlog::error("[water] the field could not be built: {}", info.error);
        else if (field_key_ != 0) { field_key_ = 0; field_stale_ = true; }      // the ground is another one by now
    });
}

void VulkanWaterPass::show_field(FieldWork& work) {
    if (::gws::live::on(::gws::live::WaterLog))
        spdlog::info("[water] field rebuilt over {:.0f} x {:.0f} m in {:.1f} ms", work.field->extent.x, work.field->extent.y, work.ms);
    std::memcpy(field_grid_.begin_write(), work.packed.data(), work.packed.size() * sizeof(uint16_t));
    field_wet_origin_ = work.field->origin;
    field_wet_extent_ = work.field->extent;
    field_rect_ = glm::vec4(field_wet_origin_, 1.0f / field_wet_extent_.x, 1.0f / field_wet_extent_.y);
    field_wet_sum_ = std::move(work.wet_sum);
    field_copy_ = std::move(work.field);
    ++field_serial_;
}

// The fine level round the camera: made again when the field or the map over everything is another
// one, or when the eye has gone a good way. What is there stays until the new one is done.
void VulkanWaterPass::update_fine() {
    namespace sw = schizo::scene::water;
    // GWS_WATER_NO_FINE=1: without it, to compare.
    static const bool never = std::getenv("GWS_WATER_NO_FINE") != nullptr;
    if (!field_copy_ || never) { if (fine_at_ != glm::vec4(0.0f)) drop_fine(); return; }
    if (fine_coming_) return;
    const bool at_once = !field_builder_ || ::gws::live::on(::gws::live::LoadAtOnce);
    if (!fine_work_) {
        fine_at_ = sw::fine_water_rect(glm::vec4(field_copy_->origin, field_copy_->origin + field_copy_->extent), glm::vec2(last_cam_.x, last_cam_.z), fine_at_);
        if (fine_at_ == glm::vec4(0.0f)) { if (fine_copy_) drop_fine(); return; }
        uint64_t key = 1469598103934665603ull;
        for (const uint64_t part : {field_serial_, map_key_, uint64_t(int64_t(std::floor(fine_at_.x))), uint64_t(int64_t(std::floor(fine_at_.y)))})
            key = (key ^ part) * 1099511628211ull;
        if (key == fine_key_) return;
        fine_key_ = key;
        fine_work_ = std::make_shared<FieldWork>();
        fine_work_->set.still = lake_refs_;
        fine_work_->rivers = shaped_;
        fine_work_->rect   = fine_at_;
        fine_work_->over   = field_copy_;
        fine_work_->looks.reserve(rivers_in_.size());
        for (const RiverIn& r : rivers_in_)
            fine_work_->looks.push_back({glm::vec3(r.pc.deep_clarity), r.pc.deep_clarity.w, glm::vec3(r.pc.shallow_refl), r.pc.p0.w});
        fine_row_ = 0;
    }
    {
        // All its rows in one frame would be seen as a jerk in a flight.
        GWS_PROFILE_ZONE("water.fine_ground");
        const size_t to = at_once ? size_t(FieldWork::N) : std::min<size_t>(FieldWork::N, fine_row_ + 32);
        fine_work_->read(*this, fine_row_, to);
        fine_row_ = to;
    }
    if (fine_row_ < FieldWork::N) return;
    const std::shared_ptr<FieldWork> work = std::move(fine_work_);
    fine_work_.reset();
    if (at_once) { work->build(); show_fine(*work); return; }
    fine_coming_ = true;
    field_builder_->submit("Water near the camera", [work](gws::tasks::TaskContext&) {
        gws::tasks::give_way();
        work->build();
    }, [this, work](const gws::tasks::TaskInfo& info) {
        fine_coming_ = false;
        // (Of a field that is gone, or another ground by now: not shown.)
        if (info.state == gws::tasks::TaskState::Succeeded && field_copy_ && fine_key_ != 0 && work->over->origin == field_copy_->origin &&
            work->over->extent == field_copy_->extent) show_fine(*work);
        else if (info.state == gws::tasks::TaskState::Failed) spdlog::error("[water] the fine field could not be built: {}", info.error);
    });
}

void VulkanWaterPass::show_fine(FieldWork& work) {
    if (::gws::live::on(::gws::live::WaterLog))
        spdlog::info("[water] fine field at ({:.0f}, {:.0f}) in {:.1f} ms", work.rect.x, work.rect.y, work.ms);
    std::memcpy(field_grid_.begin_write(1), work.packed.data(), work.packed.size() * sizeof(uint16_t));
    std::memcpy(map_grid_.begin_write(1), work.map.data(), work.map.size() * sizeof(uint16_t));
    fine_rect_ = glm::vec4(work.rect.x, work.rect.y, 1.0f / (work.rect.z - work.rect.x), 1.0f / (work.rect.w - work.rect.y));
    fine_wet_sum_ = std::move(work.wet_sum);
    fine_copy_ = std::move(work.field);
}

// The lakes and the rivers' pieces that can be seen between `sides`. Pieces of one river that
// follow each other are one draw.
bool VulkanWaterPass::hidden(const glm::vec3& lo, const glm::vec3& hi) const { return earlier_ && earlier_->hides(lo, hi); }

void VulkanWaterPass::choose_rivers(const glm::vec4 sides[4], bool look, bool& shore) {
    // GWS_WATER_NO_CULL=1: all of them, to see whether one is left out wrongly.
    static const bool all = std::getenv("GWS_WATER_NO_CULL") != nullptr;
    chosen_.clear();
    for (uint32_t i = 0; i < rivers_.size(); ++i) {
        const RiverDraw& r = rivers_[i];
        const glm::vec3  room(6.0f * std::abs(r.pc.p0.y) + 1.0f);   // the waves move it out of its box
        const glm::vec3  lo = r.lo - room, hi = r.hi + room;
        if (!all) {
            if (!within(sides, lo - kShore, hi + kShore) || (look && hidden(lo - kShore, hi + kShore))) continue;
            shore = true;
            if (!within(sides, lo, hi)) continue;
        }
        shore = true;
        chosen_.push_back(i);
    }
}

void VulkanWaterPass::draw_rivers(VkCommandBuffer cmd) const {
    if (chosen_.empty()) return;
    const VkDeviceSize start = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &river_vbo_[river_slot_], &start);
    vkCmdBindIndexBuffer(cmd, river_vbo_[river_slot_], river_indices_at_, VK_INDEX_TYPE_UINT32);
    for (size_t i = 0; i < chosen_.size();) {
        const RiverDraw& r = rivers_[chosen_[i]];
        uint32_t count = r.count;   // with the pieces of the same river that go on where it ends
        for (++i; r.river && i < chosen_.size(); ++i) {
            const RiverDraw& next = rivers_[chosen_[i]];
            if (!next.river || next.of != r.of || r.first + count != next.first) break;
            count += next.count;
        }
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(WaterDraw), &r.pc);
        if (r.river) vkCmdDrawIndexed(cmd, count, 1, r.first, 0, 0);
        else         vkCmdDraw(cmd, count, 1, r.first, 0);
    }
}

bool VulkanWaterPass::field_wet(const glm::vec2& lo, const glm::vec2& hi) const {
    // Any wet texel in lo..hi; places off the field (no terrain) count as wet.
    namespace sw = schizo::scene::water;
    constexpr int N = sw::WaterField::kSize;
    if (field_wet_sum_.empty() || field_wet_extent_.x <= 0.0f) return true;
    const auto covers = [&](const glm::vec2& from, const glm::vec2& size) {
        return lo.x >= from.x && lo.y >= from.y && hi.x <= from.x + size.x && hi.y <= from.y + size.y;
    };
    const auto any = [&](const std::vector<uint32_t>& sum, const glm::vec2& from, const glm::vec2& size) {
        const glm::vec2 t = size / static_cast<float>(N);
        const int x0 = std::clamp(static_cast<int>(std::floor((lo.x - from.x) / t.x)) - 1, 0, N);
        const int z0 = std::clamp(static_cast<int>(std::floor((lo.y - from.y) / t.y)) - 1, 0, N);
        const int x1 = std::clamp(static_cast<int>(std::ceil((hi.x - from.x) / t.x)) + 1, 0, N);
        const int z1 = std::clamp(static_cast<int>(std::ceil((hi.y - from.y) / t.y)) + 1, 0, N);
        if (x1 <= x0 || z1 <= z0) return false;
        const auto S = [&](int x, int z) { return sum[static_cast<size_t>(z) * (N + 1) + static_cast<size_t>(x)]; };
        return S(x1, z1) - S(x0, z1) - S(x1, z0) + S(x0, z0) > 0u;
    };
    if (!covers(field_wet_origin_, field_wet_extent_)) return true;
    // The fine level sees a pond that lies between two points of the other one.
    if (fine_copy_ && !fine_wet_sum_.empty()) {
        if (any(fine_wet_sum_, fine_copy_->origin, fine_copy_->extent)) return true;
        if (covers(fine_copy_->origin, fine_copy_->extent)) return false;
    }
    return any(field_wet_sum_, field_wet_origin_, field_wet_extent_);
}

bool VulkanWaterPass::water_bounds(glm::vec3& lo, glm::vec3& hi, const glm::vec3& eye, const glm::mat4& sun_view, float reach) {
    if (!enabled_ || no_water()) return false;
    // So deep in it that no caustic is left on anything near enough to be made out through the
    // water (caustics.glsl has the same depths): none are made.
    if (const Dive d = dive(eye); d.in && d.level - eye.y - std::min(5.0f * d.clarity, reach) > caustic_depth(d.clarity)) {
        bounds_wanted_ = 0;
        return false;
    }
    update_rivers();
    lo = glm::vec3(1e30f);
    hi = glm::vec3(-1e30f);
    // The box is that of all of it, whatever can be seen now: a caustic must not change its
    // place on the ground when the camera turns. What is seen only says whether there is one.
    bool wanted = false;
    const glm::mat3 to_world = glm::transpose(glm::mat3(sun_view));   // across, up, against the light
    const glm::vec3 back = to_world[2];
    const auto add = [&](const glm::vec3& mn, const glm::vec3& mx) {
        lo = glm::min(lo, mn);
        hi = glm::max(hi, mx);
        if (wanted) return;
        // Where the light that the map holds goes through its level.
        glm::vec2 from(1e30f), to(-1e30f);
        for (int c = 0; c < 8 && std::abs(back.y) > 0.02f; ++c) {
            const glm::vec3 p = eye + to_world[0] * ((c & 1) ? reach : -reach) + to_world[1] * ((c & 2) ? reach : -reach);
            const glm::vec3 at = p + back * ((((c & 4) ? mx.y : mn.y) - p.y) / back.y);
            from = glm::min(from, glm::vec2(at.x, at.z));
            to   = glm::max(to, glm::vec2(at.x, at.z));
        }
        if (from.x > to.x) { from = glm::vec2(-1e9f); to = glm::vec2(1e9f); }   // a sun on the horizon
        const glm::vec3 a = glm::max(mn, glm::vec3(from.x - 2.0f, mn.y, from.y - 2.0f)), b = glm::min(mx, glm::vec3(to.x + 2.0f, mx.y, to.y + 2.0f));
        constexpr float kThrow = 42.0f;   // it is followed for 40 m (caustic_photons.comp)
        wanted = a.x <= b.x && a.z <= b.z && !hidden(a - kThrow, b + kThrow);
    };
    for (const WaterDraw& d : draws_) {
        glm::vec3 c(d.center_sx), half(d.center_sx.w * 0.5f, std::abs(d.p0.y) + 0.1f, d.p0.x * 0.5f);
        if (d.lod.z > 0.5f) {   // the sea to the horizon: only near the camera throws caustics
            c = glm::vec3(last_cam_.x, d.center_sx.y, last_cam_.z);
            half = glm::vec3(kCasterReach, half.y, kCasterReach);
        }
        add(c - half, c + half);
    }
    for (const RiverDraw& r : rivers_) add(r.lo - glm::vec3(0.0f, 0.5f, 0.0f), r.hi + glm::vec3(0.0f, 0.5f, 0.0f));
    // Water at the edge of what is hidden is seen in one frame and not in the next. The box
    // with and without it are not the same, and all that is in it would be drawn again each time.
    bounds_wanted_ = wanted ? 60 : std::max(0, bounds_wanted_ - 1);
    return bounds_wanted_ > 0;
}

void VulkanWaterPass::prepare_casters(VkCommandBuffer cmd, const glm::mat4& view, const glm::mat4& proj,
                                      float time_seconds) {
    caster_prepared_ = false;
    if (!enabled_ || no_water() || caster_ubo_ == VK_NULL_HANDLE) return;
    update_rivers();
    sides_of(proj * view, caster_sides_);
    FrameUBO u{};
    u.view = view;
    u.proj = proj;
    u.inv_view_proj = glm::inverse(proj * view);
    // The eye (last frame's): the FFT waves' fine patches fade with distance from it,
    // so the caustic is thrown by the surface the eye sees (W5.2).
    u.cam_time = glm::vec4(last_cam_, time_seconds);
    u.sun_dir = glm::vec4(sun_direction_, 0.0f);
    u.sun_color = glm::vec4(sun_color_, 0.0f);
    time_now_ = time_seconds;
    for (uint32_t i = 0; i < kRipples; ++i) u.ripples[i] = ripples_[i];
    flush_grid(cmd, map_grid_);
    flush_grid(cmd, field_grid_);
    u.map_rect = map_grid_.ready ? map_rect_ : glm::vec4(0.0f);
    u.field_rect = field_grid_.ready ? field_rect_ : glm::vec4(0.0f);
    u.fine_rect = field_grid_.ready && field_rect_.z > 0.0f ? fine_rect_ : glm::vec4(0.0f);
    u.debug = glm::vec4(static_cast<float>(debug_view_), 0.0f, 0.0f, 0.0f);
    if (fft_wanted()) { waves_.update(cmd, fft_clock(time_seconds)); u.waves = waves_.patches(); }
    else { waves_.lay_out(cmd); u.waves = glm::vec4(0.0f); }
    u.dry_count = glm::vec4(static_cast<float>(dry_count_), 0.0f, 0.0f, 0.0f);
    for (uint32_t i = 0; i < kMaxDry * 4; ++i) u.dry[i] = dry_[i];
    cmd_update_uniform(cmd, caster_ubo_, &u, sizeof(u));
    caster_prepared_ = true;
}

bool VulkanWaterPass::create_caster_pipelines(VkRenderPass rp) {
    VkDevice vk = device_->get_device();
    if (caster_pipeline_) { vkDestroyPipeline(vk, caster_pipeline_, nullptr); caster_pipeline_ = VK_NULL_HANDLE; }
    if (caster_river_pipeline_) { vkDestroyPipeline(vk, caster_river_pipeline_, nullptr); caster_river_pipeline_ = VK_NULL_HANDLE; }
    caster_rp_ = rp;
    VkShaderModule vs  = make_module(vk, kWaterVertSpv, kWaterVertSpv_size);
    VkShaderModule rvs = make_module(vk, kWaterRiverVertSpv, kWaterRiverVertSpv_size);
    VkShaderModule fs  = make_module(vk, kWaterCausticFragSpv, kWaterCausticFragSpv_size);
    bool ok = vs && rvs && fs;
    if (ok) {
        std::array<VkPipelineShaderStageCreateInfo, 2> st{};
        st[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs; st[0].pName = "main";
        st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";
        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        std::array<VkDynamicState, 2> dyn{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dsi{};
        dsi.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dsi.dynamicStateCount = static_cast<uint32_t>(dyn.size()); dsi.pDynamicStates = dyn.data();
        VkPipelineViewportStateCreateInfo vp{};
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO; vp.viewportCount = 1; vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO; rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds.depthTestEnable = VK_TRUE; ds.depthWriteEnable = VK_TRUE; ds.depthCompareOp = VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState opaque{};
        opaque.colorWriteMask = 0xF;
        std::array<VkPipelineColorBlendAttachmentState, 3> three{opaque, opaque, opaque};
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 3; cb.pAttachments = three.data();
        VkGraphicsPipelineCreateInfo gp{};
        gp.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gp.stageCount = 2; gp.pStages = st.data(); gp.pVertexInputState = &vi; gp.pInputAssemblyState = &ia;
        gp.pViewportState = &vp; gp.pRasterizationState = &rs; gp.pMultisampleState = &ms;
        gp.pDepthStencilState = &ds; gp.pColorBlendState = &cb; gp.pDynamicState = &dsi;
        gp.layout = layout_; gp.renderPass = rp; gp.subpass = 0;
        ok = vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr, &caster_pipeline_) == VK_SUCCESS;
        if (ok) {
            st[0].module = rvs;
            VkVertexInputBindingDescription bind{0, sizeof(RiverVertex), VK_VERTEX_INPUT_RATE_VERTEX};
            std::array<VkVertexInputAttributeDescription, 4> at{};
            at[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(RiverVertex, pos))};
            at[1] = {1, 0, VK_FORMAT_R32G32_SFLOAT,    static_cast<uint32_t>(offsetof(RiverVertex, flow))};
            at[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT,    static_cast<uint32_t>(offsetof(RiverVertex, along))};
            at[3] = {3, 0, VK_FORMAT_R32G32_SFLOAT,    static_cast<uint32_t>(offsetof(RiverVertex, blend))};
            VkPipelineVertexInputStateCreateInfo rvi{};
            rvi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            rvi.vertexBindingDescriptionCount = 1; rvi.pVertexBindingDescriptions = &bind;
            rvi.vertexAttributeDescriptionCount = static_cast<uint32_t>(at.size()); rvi.pVertexAttributeDescriptions = at.data();
            gp.pVertexInputState = &rvi;
            ok = vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr, &caster_river_pipeline_) == VK_SUCCESS;
        }
    }
    if (vs) vkDestroyShaderModule(vk, vs, nullptr);
    if (rvs) vkDestroyShaderModule(vk, rvs, nullptr);
    if (fs) vkDestroyShaderModule(vk, fs, nullptr);
    if (!ok) spdlog::warn("VulkanWaterPass: no caster pipelines -- water throws no caustics");
    return ok;
}

void VulkanWaterPass::record_casters(VkCommandBuffer cmd, VkRenderPass caster_rp) {
    if (!caster_prepared_ || caster_rp == VK_NULL_HANDLE) return;
    if (caster_rp != caster_rp_ && !create_caster_pipelines(caster_rp)) return;
    if (!caster_pipeline_) return;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &caster_set_, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, caster_pipeline_);
    int grid_bound = 0;
    for (const WaterDraw& d : draws_) {
        // One grid over the body (over the sea near the camera), not slid.
        WaterDraw cd = d;
        glm::vec2 lo(d.center_sx.x - d.center_sx.w * 0.5f, d.center_sx.z - d.p0.x * 0.5f);
        glm::vec2 hi(d.center_sx.x + d.center_sx.w * 0.5f, d.center_sx.z + d.p0.x * 0.5f);
        if (d.lod.z > 0.5f) {
            lo = glm::vec2(last_cam_.x, last_cam_.z) - glm::vec2(kCasterReach);
            hi = glm::vec2(last_cam_.x, last_cam_.z) + glm::vec2(kCasterReach);
        }
        const float side = std::max(hi.x - lo.x, hi.y - lo.y);
        cd.node = glm::vec4(lo, side / static_cast<float>(kGrid), static_cast<float>(kGrid));
        cd.lod  = glm::vec4(1e30f, 1e30f, d.lod.z, 0.0f);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(WaterDraw), &cd);
        draw_grid(cmd, kGrid, grid_bound);
    }
    if (rivers_ok_ && caster_river_pipeline_) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, caster_river_pipeline_);
        bool any = false;
        choose_rivers(caster_sides_, false, any);
        draw_rivers(cmd);
    }
}

void VulkanWaterPass::resize(VkImageView hdr_color_view, uint32_t width, uint32_t height) {
    if (!device_ || render_pass_ == VK_NULL_HANDLE) return;
    VkDevice vk = device_->get_device();
    width_ = width; height_ = height;
    hdr_view_ = hdr_color_view;
    if (!make_targets(full_)) spdlog::error("VulkanWaterPass::resize: its targets could not be made");
    scene_src_ = VK_NULL_HANDLE;   // the caller hands the new HDR image again
    if (under_rp_ && !create_under_framebuffer(hdr_color_view))
        spdlog::error("VulkanWaterPass::resize: under-water framebuffer creation failed");
    // The G-buffer depth this pass tests against is a new image too.
    VkDescriptorImageInfo depth{gbuffer_sampler_, g_buffer_->get_depth_view(),
                                VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = set_; w.dstBinding = 1; w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &depth;
    vkUpdateDescriptorSets(vk, 1, &w, 0, nullptr);
    if (caster_set_) {
        w.dstSet = caster_set_;
        vkUpdateDescriptorSets(vk, 1, &w, 0, nullptr);
    }
}

bool VulkanWaterPass::make_targets(bool full) {
    VkDevice vk = device_->get_device();
    if (framebuffer_) { vkDestroyFramebuffer(vk, framebuffer_, nullptr); framebuffer_ = VK_NULL_HANDLE; }
    destroy_depth();
    destroy_copy();
    full_ = full;
    const uint32_t width = full ? width_ : 1u, height = full ? height_ : 1u;
    if (!create_depth(width, height) || !create_copy(width, height)) return false;
    write_copy_descriptor();
    const VkImageView views[2] = {hdr_view_, depth_view_};
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass      = render_pass_;
    fb.attachmentCount = 2;
    fb.pAttachments    = views;
    fb.width           = width;
    fb.height          = height;
    fb.layers          = 1;
    return vkCreateFramebuffer(vk, &fb, nullptr, &framebuffer_) == VK_SUCCESS;
}

void VulkanWaterPass::make_room() {
    if (!device_ || render_pass_ == VK_NULL_HANDLE) return;
    constexpr uint32_t kDryFrames = 1200;
    const bool wet = !no_water() || ::gws::live::on(::gws::live::KeepTargets);
    dry_frames_ = wet ? 0 : dry_frames_ + 1;
    const bool full = wet || (full_ && dry_frames_ < kDryFrames);
    if (full == full_) return;
    GWS_PROFILE_ZONE("water.make_room");
    vkDeviceWaitIdle(device_->get_device());
    if (!make_targets(full)) spdlog::error("VulkanWaterPass: its targets could not be made");
    spdlog::info("[water] targets {}", full ? "made" : "let go: no water");
}

bool VulkanWaterPass::create_depth(uint32_t width, uint32_t height) {
    VkDevice vk = device_->get_device();
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = VK_FORMAT_D32_SFLOAT;
    ii.extent      = {std::max(1u, width), std::max(1u, height), 1};
    ii.mipLevels   = 1;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &depth_image_) != VK_SUCCESS) return false;
    if (!memory_for(depth_image_, depth_memory_)) return false;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image    = depth_image_;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format   = VK_FORMAT_D32_SFLOAT;
    vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    return vkCreateImageView(vk, &vi, nullptr, &depth_view_) == VK_SUCCESS;
}

bool VulkanWaterPass::create_copy(uint32_t width, uint32_t height) {
    VkDevice vk = device_->get_device();
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = kLitFormat;   // copied from the lit scene
    ii.extent      = {std::max(1u, width), std::max(1u, height), 1};
    ii.mipLevels   = 1;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &copy_image_) != VK_SUCCESS) return false;
    if (!memory_for(copy_image_, copy_memory_)) return false;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image    = copy_image_;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format   = ii.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    copy_ready_ = false;
    return vkCreateImageView(vk, &vi, nullptr, &copy_view_) == VK_SUCCESS;
}

void VulkanWaterPass::destroy_copy() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    if (copy_view_)   vkDestroyImageView(vk, copy_view_, nullptr);
    if (copy_image_)  vkDestroyImage(vk, copy_image_, nullptr);
    give_back(copy_memory_);
    copy_view_ = VK_NULL_HANDLE; copy_image_ = VK_NULL_HANDLE; copy_memory_ = VK_NULL_HANDLE;
    copy_ready_ = false;
}

void VulkanWaterPass::write_copy_descriptor() {
    if (!copy_view_) return;
    VkDescriptorImageInfo img{linear_sampler_, copy_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstBinding = 3; w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &img;
    for (VkDescriptorSet s : {set_, caster_set_}) {
        if (!s) continue;
        w.dstSet = s;
        vkUpdateDescriptorSets(device_->get_device(), 1, &w, 0, nullptr);
    }
}

void VulkanWaterPass::destroy_depth() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    if (depth_view_)   vkDestroyImageView(vk, depth_view_, nullptr);
    if (depth_image_)  vkDestroyImage(vk, depth_image_, nullptr);
    give_back(depth_memory_);
    depth_view_ = VK_NULL_HANDLE; depth_image_ = VK_NULL_HANDLE; depth_memory_ = VK_NULL_HANDLE;
}

bool VulkanWaterPass::create_grid(GpuGrid& g, uint32_t n, uint32_t layers) {
    VkDevice vk = device_->get_device();
    g.n = n;
    g.layers = layers;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    ii.extent = {n, n, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = layers * GpuGrid::kLevels;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &g.image) != VK_SUCCESS) return false;
    if (!memory_for(g.image, g.memory)) return false;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = g.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vi.format = ii.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers * GpuGrid::kLevels};
    if (vkCreateImageView(vk, &vi, nullptr, &g.view) != VK_SUCCESS) return false;
    const VkDeviceSize bytes = VkDeviceSize(n) * n * layers * 4 * sizeof(uint16_t);
    for (uint32_t s = 0; s < GpuGrid::kStages; ++s) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(vk, &bi, nullptr, &g.stage[s]) != VK_SUCCESS) return false;
        if (!memory_for(g.stage[s], g.stage_mem[s], MemoryFor::Writing, &g.stage_ptr[s])) return false;
    }
    // Empty (all zero) until something is written.
    for (uint32_t level = 0; level < GpuGrid::kLevels; ++level) std::memset(g.begin_write(level), 0, static_cast<size_t>(bytes));
    return true;
}

void VulkanWaterPass::flush_grid(VkCommandBuffer cmd, GpuGrid& g) {
    if (!g.image) return;
    for (uint32_t level = 0; level < GpuGrid::kLevels; ++level) {
        if (g.pending[level] < 0) continue;
        const uint32_t first = level * g.layers;
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = g.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, first, g.layers};
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;   // all of the level is rewritten
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, first, g.layers};
        region.imageExtent = {g.n, g.n, 1};
        vkCmdCopyBufferToImage(cmd, g.stage[g.pending[level]], g.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
        g.pending[level] = -1;
        g.ready = true;
    }
}

void VulkanWaterPass::destroy_grid(GpuGrid& g) {
    VkDevice vk = device_->get_device();
    for (uint32_t s = 0; s < GpuGrid::kStages; ++s) {
        if (g.stage[s]) vkDestroyBuffer(vk, g.stage[s], nullptr);
        give_back(g.stage_mem[s]);
    }
    if (g.view) vkDestroyImageView(vk, g.view, nullptr);
    if (g.image) vkDestroyImage(vk, g.image, nullptr);
    give_back(g.memory);
    g = GpuGrid{};
}

void VulkanWaterPass::destroy() {
    field_builder_.reset();
    if (!device_) return;
    VkDevice vk = device_->get_device();
    destroy_grid(map_grid_);
    destroy_grid(field_grid_);
    waves_.destroy();
    map_key_ = field_key_ = fine_key_ = 0;
    fine_work_.reset();
    if (pipeline_)        vkDestroyPipeline(vk, pipeline_, nullptr);
    if (layout_)          vkDestroyPipelineLayout(vk, layout_, nullptr);
    if (pool_)            vkDestroyDescriptorPool(vk, pool_, nullptr);
    if (dsl_)             vkDestroyDescriptorSetLayout(vk, dsl_, nullptr);
    if (framebuffer_)     vkDestroyFramebuffer(vk, framebuffer_, nullptr);
    if (render_pass_)     vkDestroyRenderPass(vk, render_pass_, nullptr);
    for (uint32_t s = 0; s < kRiverRing; ++s) {
        if (river_vbo_[s])    vkDestroyBuffer(vk, river_vbo_[s], nullptr);
        give_back(river_mem_[s]);
        river_mapped_[s] = nullptr; river_vbo_[s] = VK_NULL_HANDLE; river_mem_[s] = VK_NULL_HANDLE; river_cap_[s] = 0;
    }
    if (river_pipeline_) { vkDestroyPipeline(vk, river_pipeline_, nullptr); river_pipeline_ = VK_NULL_HANDLE; }
    if (river_depth_pipeline_) { vkDestroyPipeline(vk, river_depth_pipeline_, nullptr); river_depth_pipeline_ = VK_NULL_HANDLE; }
    if (wet_pipeline_) { vkDestroyPipeline(vk, wet_pipeline_, nullptr); wet_pipeline_ = VK_NULL_HANDLE; }
    if (under_pipeline_) { vkDestroyPipeline(vk, under_pipeline_, nullptr); under_pipeline_ = VK_NULL_HANDLE; }
    if (under_fb_) { vkDestroyFramebuffer(vk, under_fb_, nullptr); under_fb_ = VK_NULL_HANDLE; }
    if (under_rp_) { vkDestroyRenderPass(vk, under_rp_, nullptr); under_rp_ = VK_NULL_HANDLE; }
    if (depth_pipeline_) { vkDestroyPipeline(vk, depth_pipeline_, nullptr); depth_pipeline_ = VK_NULL_HANDLE; }
    if (caster_pipeline_) { vkDestroyPipeline(vk, caster_pipeline_, nullptr); caster_pipeline_ = VK_NULL_HANDLE; }
    if (caster_river_pipeline_) { vkDestroyPipeline(vk, caster_river_pipeline_, nullptr); caster_river_pipeline_ = VK_NULL_HANDLE; }
    if (caster_ubo_) { vkDestroyBuffer(vk, caster_ubo_, nullptr); caster_ubo_ = VK_NULL_HANDLE; }
    give_back(caster_ubo_memory_);
    destroy_depth();
    destroy_copy();
    if (linear_sampler_) { vkDestroySampler(vk, linear_sampler_, nullptr); linear_sampler_ = VK_NULL_HANDLE; }
    if (ubo_)             vkDestroyBuffer(vk, ubo_, nullptr);
    give_back(ubo_memory_);
    for (GridIndices& g : grid_indices_) {
        if (g.buffer) vkDestroyBuffer(vk, g.buffer, nullptr);
        give_back(g.memory);
    }
    grid_indices_.clear();
    if (gbuffer_sampler_) vkDestroySampler(vk, gbuffer_sampler_, nullptr);
    pipeline_ = VK_NULL_HANDLE; layout_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE; dsl_ = VK_NULL_HANDLE;
    framebuffer_ = VK_NULL_HANDLE; render_pass_ = VK_NULL_HANDLE;
    ubo_mapped_ = nullptr; ubo_ = VK_NULL_HANDLE; ubo_memory_ = VK_NULL_HANDLE;
    gbuffer_sampler_ = VK_NULL_HANDLE;
    device_ = nullptr;
}

} // namespace gws::renderer::gpu
