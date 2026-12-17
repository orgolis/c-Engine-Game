/**
 * @file vulkan_water_pass.cpp
 * @brief Animated water surfaces — see vulkan_water_pass.h.
 */

#include "vulkan_water_pass.h"
#include "vulkan_inline_update.h"   // per-frame UBO data in the command stream
#include "vulkan_device.h"
#include "vulkan_g_buffer.h"
#include "water_spirv.h"

#include <spdlog/spdlog.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdint>

namespace gws::renderer::gpu {

namespace {
constexpr int      kGrid     = 128;                      // must match water.vert
constexpr uint32_t kVertices = kGrid * kGrid * 6;

VkShaderModule make_module(VkDevice dev, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{};
    ci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = bytes;
    ci.pCode    = code;
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &ci, nullptr, &m) != VK_SUCCESS) return VK_NULL_HANDLE;
    return m;
}
}  // namespace

VulkanWaterPass::~VulkanWaterPass() { destroy(); }

std::unique_ptr<VulkanWaterPass> VulkanWaterPass::create(
    VulkanDevice* device, VulkanGBuffer* g_buffer,
    VkImageView hdr_color_view, VkFormat hdr_format,
    VkImageView env_view, VkSampler env_sampler,
    uint32_t width, uint32_t height) {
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
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(vk, ubo_, &req);
        VkMemoryAllocateInfo ai{};
        ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize  = req.size;
        ai.memoryTypeIndex = device->find_memory_type(
            req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(vk, &ai, nullptr, &ubo_memory_) != VK_SUCCESS) return false;
        vkBindBufferMemory(vk, ubo_, ubo_memory_, 0);
        if (vkMapMemory(vk, ubo_memory_, 0, sizeof(FrameUBO), 0, &ubo_mapped_) != VK_SUCCESS)
            return false;
    }

    // ---- descriptor set: 0 = UBO, 1 = position tex, 2 = env cubemap ----
    {
        std::array<VkDescriptorSetLayoutBinding, 4> b{};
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
        ps[1] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6};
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
        std::array<VkWriteDescriptorSet, 3> w{};
        for (auto& x : w) x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[0].dstSet = set_; w[0].dstBinding = 0; w[0].descriptorCount = 1;
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;  w[0].pBufferInfo = &bi;
        w[1].dstSet = set_; w[1].dstBinding = 1; w[1].descriptorCount = 1;
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[1].pImageInfo = &pos;
        w[2].dstSet = set_; w[2].dstBinding = 2; w[2].descriptorCount = 1;
        w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[2].pImageInfo = &env;
        vkUpdateDescriptorSets(vk, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);

        // The sun's frame block and set (0.9.3: the water as a caustic caster).
        VkBufferCreateInfo cbi{};
        cbi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        cbi.size  = sizeof(FrameUBO);
        cbi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        cbi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(vk, &cbi, nullptr, &caster_ubo_) != VK_SUCCESS) return false;
        VkMemoryRequirements creq{};
        vkGetBufferMemoryRequirements(vk, caster_ubo_, &creq);
        VkMemoryAllocateInfo cai{};
        cai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        cai.allocationSize = creq.size;
        cai.memoryTypeIndex = device->find_memory_type(creq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vkAllocateMemory(vk, &cai, nullptr, &caster_ubo_memory_) != VK_SUCCESS) return false;
        vkBindBufferMemory(vk, caster_ubo_, caster_ubo_memory_, 0);
        if (vkAllocateDescriptorSets(vk, &si, &caster_set_) != VK_SUCCESS) return false;
        VkDescriptorBufferInfo cbinfo{caster_ubo_, 0, sizeof(FrameUBO)};
        for (auto& x : w) x.dstSet = caster_set_;
        w[0].pBufferInfo = &cbinfo;
        vkUpdateDescriptorSets(vk, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
    }
    if (!create_copy(width, height)) return false;
    write_copy_descriptor();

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

        if (!create_depth(width, height)) return false;
        const VkImageView views[2] = {hdr_color_view, depth_view_};
        VkFramebufferCreateInfo fb{};
        fb.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb.renderPass      = render_pass_;
        fb.attachmentCount = 2;
        fb.pAttachments    = views;
        fb.width           = width;
        fb.height          = height;
        fb.layers          = 1;
        if (vkCreateFramebuffer(vk, &fb, nullptr, &framebuffer_) != VK_SUCCESS) return false;
    }

    // ---- pipeline: procedural grid, alpha blend, no depth attachment ----
    {
        VkShaderModule vs = make_module(vk, kWaterVertSpv, kWaterVertSpv_size);
        VkShaderModule fs = make_module(vk, kWaterFragSpv, kWaterFragSpv_size);
        if (!vs || !fs) {
            if (vs) vkDestroyShaderModule(vk, vs, nullptr);
            if (fs) vkDestroyShaderModule(vk, fs, nullptr);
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
        dsd.depthCompareOp   = VK_COMPARE_OP_LESS;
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
            r = vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gd, nullptr, &depth_pipeline_);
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
            if (vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr, &river_pipeline_) != VK_SUCCESS ||
                vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gd, nullptr, &river_depth_pipeline_) != VK_SUCCESS) {
                spdlog::warn("VulkanWaterPass: river pipeline failed -- rivers will not draw");
                if (river_pipeline_) vkDestroyPipeline(vk, river_pipeline_, nullptr);
                river_pipeline_ = VK_NULL_HANDLE;
                river_depth_pipeline_ = VK_NULL_HANDLE;
            } else {
                // A river's joined end (0.9.26): over the shaded water, blended,
                // no depth test (the fragment stage still tests the scene).
                VkPipelineDepthStencilStateCreateInfo dso = ds;
                dso.depthTestEnable  = VK_FALSE;
                dso.depthWriteEnable = VK_FALSE;
                VkGraphicsPipelineCreateInfo go = gp;
                go.pDepthStencilState = &dso;
                if (vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &go, nullptr, &river_overlay_pipeline_) != VK_SUCCESS)
                    river_overlay_pipeline_ = VK_NULL_HANDLE;   // the ends then draw as the rest
            }
        }
        if (rvs) vkDestroyShaderModule(vk, rvs, nullptr);
        vkDestroyShaderModule(vk, vs, nullptr);
        vkDestroyShaderModule(vk, fs, nullptr);
        if (r != VK_SUCCESS) return false;
    }
    return true;
}

void VulkanWaterPass::add_river(const std::vector<glm::vec4>& path,
                                const glm::vec3& deep_color, const glm::vec3& shallow_color,
                                float wave_height, float flow_speed, float wave_scale,
                                float clarity, float reflectivity) {
    if (path.size() < 2) return;
    PendingRiver r;
    r.path = path;
    r.pc.center_sx    = glm::vec4(path[0].x, path[0].y, path[0].z, 0.0f);
    r.pc.p0           = glm::vec4(0.0f, wave_height, flow_speed, wave_scale);
    r.pc.deep_clarity = glm::vec4(deep_color, clarity);
    r.pc.shallow_refl = glm::vec4(shallow_color, reflectivity);
    r.pc.river        = glm::vec4(1.0f, flow_speed, 0.0f, 0.0f);
    pending_rivers_.push_back(std::move(r));
}

bool VulkanWaterPass::LakeRef::water_near(const glm::vec2& p, float reach) const {
    const glm::vec2 lo(center.x - size.x * 0.5f, center.z - size.y * 0.5f);
    if (p.x < lo.x - reach || p.y < lo.y - reach || p.x > lo.x + size.x + reach || p.y > lo.y + size.y + reach)
        return false;
    if (mask.empty()) return true;   // an open surface: all of its rect
    const glm::vec2 cell(size.x / nx, size.y / nz);
    const int x0 = static_cast<int>(std::floor((p.x - reach - lo.x) / cell.x));
    const int x1 = static_cast<int>(std::floor((p.x + reach - lo.x) / cell.x));
    const int z0 = static_cast<int>(std::floor((p.y - reach - lo.y) / cell.y));
    const int z1 = static_cast<int>(std::floor((p.y + reach - lo.y) / cell.y));
    for (int z = std::max(z0, 0); z <= std::min(z1, nz - 1); ++z)
        for (int x = std::max(x0, 0); x <= std::min(x1, nx - 1); ++x)
            if (mask[static_cast<size_t>(z) * nx + x]) return true;
    return false;
}

namespace {
// The nearest point of a river's centre line to p (xz): how far, and the
// river's level, direction and half width there.
struct PathHit { float dist = 1e9f; float level = 0.0f; glm::vec2 dir{1.0f, 0.0f}; float half = 0.0f; glm::vec2 point{0.0f}; float steep = 0.0f; };
PathHit nearest_on_path(const std::vector<glm::vec4>& path, const glm::vec2& p) {
    PathHit h;
    for (size_t i = 0; i + 1 < path.size(); ++i) {
        const glm::vec2 a(path[i].x, path[i].z), b(path[i + 1].x, path[i + 1].z);
        const glm::vec2 ab = b - a;
        const float l2 = glm::dot(ab, ab);
        const float t = l2 > 1e-8f ? glm::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
        const float d = glm::length(p - (a + ab * t));
        if (d < h.dist) {
            h.dist  = d;
            h.level = path[i].y + (path[i + 1].y - path[i].y) * t;
            h.half  = path[i].w + (path[i + 1].w - path[i].w) * t;
            h.dir   = l2 > 1e-8f ? ab / std::sqrt(l2) : glm::vec2(1.0f, 0.0f);
            h.point = a + ab * t;
            h.steep = std::max(0.0f, path[i].y - path[i + 1].y) / std::max(std::sqrt(l2), 0.1f);   // drop per metre
        }
    }
    return h;
}
}  // namespace

// A river's ribbon. An end in other water -- a lake or an open surface of
// this frame, or another river (0.9.26), within 2.5 m of its level -- is
// joined to it: the last metres ease to that water's level and flow, the
// ribbon runs on into it, and that whole end is drawn after the water is
// shaded (RiverDraw::overlay), fading out over the run-on and at its sides.
// Before, the end took part in the nearest-water depth test, and the lake's
// swell rising and falling through the river's calm surface left a ragged
// patchwork of the two where they met.
void VulkanWaterPass::build_river(PendingRiver& r, const std::vector<PendingRiver>& all) {
    std::vector<glm::vec4>& path = r.path;
    const float flow_speed = r.pc.river.y;
    std::vector<float> calm(path.size(), 1.0f);   // 1 = the river's own flow, 0 = the water it joins
    std::vector<float> fade(path.size(), 1.0f);   // how much of the ribbon shows
    std::vector<float> soft(path.size(), 0.0f);   // how soft its sides are (in the joined water)
    std::vector<glm::vec2> still(path.size(), glm::vec2(0.10f, 0.04f) * flow_speed);   // the joined water's drift
    auto lake_for = [&](const glm::vec4& pt, float reach) -> const LakeRef* {
        for (const LakeRef& l : lake_refs_)
            if (std::abs(l.center.y - pt.y) < 2.5f && l.water_near(glm::vec2(pt.x, pt.z), reach)) return &l;
        return nullptr;
    };
    auto join = [&](bool at_end) -> bool {
        const size_t n = path.size();
        const size_t e = at_end ? n - 1 : 0, f = at_end ? n - 2 : 1;
        const glm::vec2 E(path[e].x, path[e].z);
        const float width = std::max(path[e].w, 0.5f);
        const LakeRef* lake = lake_for(path[e], width + 1.0f);
        const std::vector<glm::vec4>* other =
            (!lake && at_end && r.join_river >= 0 && r.join_river < static_cast<int>(all.size()))
                ? &all[static_cast<size_t>(r.join_river)].path : nullptr;
        if (!lake && !other) return false;
        const float other_flow = other ? all[static_cast<size_t>(r.join_river)].pc.river.y : 0.0f;
        // The water joined at a point: its level (just under it) and its drift.
        auto target = [&](const glm::vec2& q, float& level, glm::vec2& drift) {
            if (lake) {
                level = lake->center.y - 0.02f;
                drift = glm::vec2(0.10f, 0.04f) * flow_speed;
            } else {
                const PathHit h = nearest_on_path(*other, q);
                level = h.level - 0.02f;
                // As fast as that river runs there (its ribbon's rule), rapids and all.
                drift = h.dir * other_flow * (0.6f + std::min(4.0f, std::sqrt(h.steep) * 9.0f));
            }
        };
        glm::vec2 dir = E - glm::vec2(path[f].x, path[f].z);
        dir = glm::dot(dir, dir) > 1e-8f ? glm::normalize(dir) : glm::vec2(1.0f, 0.0f);
        // Ease the last metres to the joined water: at least as far back as
        // that water reaches up the channel, so none of it is left fighting.
        // (Into a river only over the stretch in its water: before that the
        // river is in its own bed, and lowered to the other's level it would
        // sink under its banks.)
        float ease = other ? std::max(3.0f, width) : std::max(8.0f, width * 4.0f);
        {
            float back = 0.0f;
            for (size_t k = 1; k < n; ++k) {
                const size_t i = at_end ? n - 1 - k : k, j = at_end ? i + 1 : i - 1;
                back += glm::length(glm::vec2(path[i].x - path[j].x, path[i].z - path[j].z));
                bool wet;
                if (lake) wet = lake_for(path[i], path[i].w) != nullptr;
                else {
                    const PathHit h = nearest_on_path(*other, glm::vec2(path[i].x, path[i].z));
                    wet = h.dist < h.half + path[i].w;
                }
                if (!wet || back > 80.0f) break;
                ease = std::max(ease, back + width * (other ? 1.0f : 2.0f));
            }
        }
        float d = 0.0f;
        for (size_t k = 0; k < n; ++k) {
            const size_t i = at_end ? n - 1 - k : k;
            if (k > 0) {
                const size_t j = at_end ? i + 1 : i - 1;
                d += glm::length(glm::vec2(path[i].x - path[j].x, path[i].z - path[j].z));
            }
            if (d >= ease) break;
            const float w = 1.0f - d / ease;                    // 1 at the mouth
            const float s = w * w * (3.0f - 2.0f * w);
            float level; glm::vec2 drift;
            target(glm::vec2(path[i].x, path[i].z), level, drift);
            path[i].y = path[i].y + (level - path[i].y) * s;
            calm[i] = std::min(calm[i], 1.0f - s);
            still[i] = drift;
        }
        // Run on into it, widening a little as a mouth does -- or, into a
        // river, turning with its current and kept between its banks.
        const float run = other ? std::max(4.0f, std::min(width * 3.0f, nearest_on_path(*other, E).half * 2.0f))
                                : std::max(6.0f, width * 3.0f);
        const int steps = std::max(3, static_cast<int>(run / 1.5f));
        std::vector<glm::vec4> more;
        std::vector<glm::vec2> more_still;
        glm::vec2 q = E, qdir = dir;
        for (int k = 1; k <= steps; ++k) {
            const float a = static_cast<float>(k) / steps;
            float level; glm::vec2 drift;
            float w = path[e].w * (1.0f + 0.5f * a);
            if (other) {
                const PathHit h = nearest_on_path(*other, q);
                qdir = glm::normalize(glm::mix(qdir, h.dir, 0.6f));
                q += qdir * (run / steps);
                const PathHit h2 = nearest_on_path(*other, q);
                const float keep = std::max(0.0f, h2.half - path[e].w * 0.5f);
                if (h2.dist > keep && h2.dist > 1e-4f) q = h2.point + (q - h2.point) * (keep / h2.dist);
                w = std::min(path[e].w, h2.half);
            } else {
                q += qdir * (run / steps);
            }
            target(q, level, drift);
            more.push_back(glm::vec4(q.x, level, q.y, w));
            more_still.push_back(drift);
        }
        if (at_end) {
            path.insert(path.end(), more.begin(), more.end());
            calm.insert(calm.end(), more.size(), 0.0f);
            fade.insert(fade.end(), more.size(), 1.0f);
            soft.insert(soft.end(), more.size(), 0.0f);
            still.insert(still.end(), more_still.begin(), more_still.end());
        } else {
            path.insert(path.begin(), more.rbegin(), more.rend());
            calm.insert(calm.begin(), more.size(), 0.0f);
            fade.insert(fade.begin(), more.size(), 1.0f);
            soft.insert(soft.begin(), more.size(), 0.0f);
            still.insert(still.begin(), more_still.rbegin(), more_still.rend());
        }
        // Fade from where it enters the other water to the end of the run-on,
        // its sides softening as soon as they are in that water.
        {
            const size_t m = path.size();
            const size_t ei = at_end ? m - more.size() - 1 : more.size();   // E's index now
            auto inside = [&](size_t i) {
                if (lake) return lake_for(path[i], 0.0f) != nullptr;
                const PathHit h = nearest_on_path(*other, glm::vec2(path[i].x, path[i].z));
                return h.dist < h.half;
            };
            // Walk up from E while the centre line is in the other water.
            size_t entry = ei;
            for (size_t k = 1; k < m; ++k) {
                const size_t i = at_end ? ei - std::min(ei, k) : ei + k;
                if ((at_end && k > ei) || (!at_end && i >= m) || !inside(i)) break;
                entry = i;
            }
            // Distances along the path from the entry to the far end.
            std::vector<float> dd(m, 0.0f);
            float total = 0.0f;
            for (size_t k = 1; k < m; ++k) {
                const size_t i = at_end ? entry + k : entry - std::min(entry, k);
                if ((at_end && i >= m) || (!at_end && k > entry)) break;
                const size_t j = at_end ? i - 1 : i + 1;
                total += glm::length(glm::vec2(path[i].x - path[j].x, path[i].z - path[j].z));
                dd[i] = total;
            }
            total = std::max(total, 1e-3f);
            for (size_t i = 0; i < m; ++i) {
                const bool past = at_end ? i >= entry : i <= entry;
                if (!past) continue;
                const float u = dd[i] / total;
                fade[i] = 1.0f - u * u * (3.0f - 2.0f * u);
                soft[i] = std::min(1.0f, u * 4.0f);
            }
        }
        return true;
    };
    const bool joined_end = join(true), joined_start = join(false);
    // A free end (a spring, or where a stretch stops) narrows to a rounded
    // tip over its last metres instead of stopping in a straight cut. Not a
    // start on another river's water: it flows on from there.
    auto taper = [&](bool at_end) {
        const size_t n = path.size();
        const float len = std::max(6.0f, path[at_end ? n - 1 : 0].w * 3.0f);
        float d = 0.0f;
        for (size_t k = 0; k < n; ++k) {
            const size_t i = at_end ? n - 1 - k : k;
            if (k > 0) {
                const size_t j = at_end ? i + 1 : i - 1;
                d += glm::length(glm::vec2(path[i].x - path[j].x, path[i].z - path[j].z));
            }
            if (d >= len) break;
            const float w = d / len;                                  // 0 at the tip
            path[i].w *= 0.15f + 0.85f * std::sqrt(w * (2.0f - w));   // a round end
        }
    };
    if (!joined_end) taper(true);
    if (!joined_start && !r.start_on_river) taper(false);

    // Waterfalls: where the path drops more than it runs, the water keeps its
    // level to a lip just before the foot and falls there as a near-upright
    // sheet, fast and white; below it the pool churns white for a while.
    std::vector<float> churn(path.size(), 0.0f);   // extra speed at the foot, world m/s
    {
        constexpr float kFall = 0.7f;   // drop per metre of run that counts as a fall
        std::vector<glm::vec4> fp;
        std::vector<float> fc, fm, ff, fso;
        std::vector<glm::vec2> fs;
        fp.reserve(path.size() + 8);
        for (size_t i = 0; i < path.size(); ++i) {
            if (i > 0) {
                const glm::vec4 a = path[i - 1], b = path[i];
                const glm::vec2 d(b.x - a.x, b.z - a.z);
                const float run = glm::length(d), drop = a.y - b.y;
                if (drop > 0.5f && drop > kFall * run && run > 1e-3f) {
                    const float sheet = std::min(run * 0.5f, 0.12f * drop + 0.15f);
                    glm::vec4 lip = b;
                    lip.x -= d.x / run * sheet;
                    lip.z -= d.y / run * sheet;
                    lip.y = a.y;
                    fp.push_back(lip);
                    fc.push_back(0.0f);
                    fm.push_back(calm[i - 1]);
                    ff.push_back(fade[i - 1]);
                    fso.push_back(soft[i - 1]);
                    fs.push_back(still[i - 1]);
                    // The churn below: as long as the fall is high, fading out.
                    const float len = std::max(3.0f, 1.5f * drop);
                    float dist = 0.0f;
                    for (size_t k = i; k < path.size(); ++k) {
                        if (k > i) dist += glm::length(glm::vec2(path[k].x - path[k - 1].x, path[k].z - path[k - 1].z));
                        if (dist >= len) break;
                        churn[k] = std::max(churn[k], 3.2f * (1.0f - dist / len));
                    }
                }
            }
            fp.push_back(path[i]);
            fc.push_back(churn[i]);
            fm.push_back(calm[i]);
            ff.push_back(fade[i]);
            fso.push_back(soft[i]);
            fs.push_back(still[i]);
        }
        path.swap(fp);
        churn.swap(fc);
        calm.swap(fm);
        fade.swap(ff);
        soft.swap(fso);
        still.swap(fs);
    }

    const size_t n = path.size();
    constexpr int kAcross = 4;   // strips across the river
    // Rows of vertices across the river at each point.
    std::vector<RiverVertex> rows;
    rows.reserve(n * (kAcross + 1));
    float along = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        const glm::vec2 c(path[i].x, path[i].z);
        const glm::vec2 a(path[i > 0 ? i - 1 : 0].x, path[i > 0 ? i - 1 : 0].z);
        const glm::vec2 b(path[i + 1 < n ? i + 1 : n - 1].x, path[i + 1 < n ? i + 1 : n - 1].z);
        glm::vec2 dir = b - a;
        dir = glm::dot(dir, dir) > 1e-8f ? glm::normalize(dir) : glm::vec2(1.0f, 0.0f);
        if (i > 0) along += glm::length(c - glm::vec2(path[i - 1].x, path[i - 1].z));
        // Faster where it falls steeply.
        const size_t j0 = i > 0 ? i - 1 : 0, j1 = i + 1 < n ? i + 1 : n - 1;
        const float run  = glm::length(glm::vec2(path[j1].x - path[j0].x, path[j1].z - path[j0].z));
        const float drop = path[j0].y - path[j1].y;
        const float speed = flow_speed * (0.6f + std::min(4.0f, std::sqrt(std::max(0.0f, drop) / std::max(run, 0.1f)) * 9.0f));
        // Joined water moves as that water does (a lake's drift, a river's current).
        const glm::vec2 v = dir * std::max(speed, churn[i]) * calm[i] + still[i] * (1.0f - calm[i]);
        const glm::vec2 side(-dir.y, dir.x);
        const glm::vec2 blend(fade[i], soft[i]);   // fades into the water it joins
        for (int k = 0; k <= kAcross; ++k) {
            const float s = -1.0f + 2.0f * static_cast<float>(k) / kAcross;
            const glm::vec2 p = c + side * (path[i].w * s);
            rows.push_back({glm::vec3(p.x, path[i].y, p.y), v, glm::vec2(along, s), blend});
        }
    }
    // The river itself, then its joined ends (drawn over what they join).
    for (int pass = 0; pass < 2; ++pass) {
        const bool over = pass == 1;
        RiverDraw rd;
        rd.pc = r.pc;
        rd.overlay = over;
        rd.first = static_cast<uint32_t>(river_verts_.size());
        for (size_t i = 0; i + 1 < n; ++i) {
            const bool joined = calm[i] < 0.999f || calm[i + 1] < 0.999f;
            if (joined != over) continue;
            for (int k = 0; k < kAcross; ++k) {
                const RiverVertex& a = rows[i * (kAcross + 1) + k];
                const RiverVertex& b = rows[i * (kAcross + 1) + k + 1];
                const RiverVertex& c = rows[(i + 1) * (kAcross + 1) + k];
                const RiverVertex& d = rows[(i + 1) * (kAcross + 1) + k + 1];
                river_verts_.insert(river_verts_.end(), {a, c, b, b, c, d});
            }
        }
        rd.count = static_cast<uint32_t>(river_verts_.size()) - rd.first;
        if (rd.count) rivers_.push_back(rd);
    }
}

void VulkanWaterPass::add_lake(const glm::vec3& center, const glm::vec2& size, int nx, int nz,
                               const std::vector<uint8_t>& mask,
                               const glm::vec3& deep_color, const glm::vec3& shallow_color,
                               float wave_height, float wave_speed, float wave_scale,
                               float clarity, float reflectivity) {
    if (nx <= 0 || nz <= 0 || mask.size() != static_cast<size_t>(nx) * nz) return;
    // The mesh only changes with the lake: keyed on where it is and its cells.
    uint64_t key = 1469598103934665603ull;
    auto mix = [&key](uint64_t v) { key ^= v; key *= 1099511628211ull; };
    auto fb = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return static_cast<uint64_t>(u); };
    mix(fb(center.x)); mix(fb(center.y)); mix(fb(center.z)); mix(fb(size.x)); mix(fb(size.y));
    mix(static_cast<uint64_t>(nx)); mix(static_cast<uint64_t>(nz)); mix(fb(wave_speed));
    for (size_t i = 0; i < mask.size(); i += 8) {
        uint64_t w = 0;
        for (size_t b = 0; b < 8 && i + b < mask.size(); ++b) w |= static_cast<uint64_t>(mask[i + b] ? 1 : 0) << b;
        mix(w);
    }
    LakeMesh* lm = nullptr;
    for (LakeMesh& m : lake_meshes_)
        if (m.key == key) { lm = &m; break; }
    if (!lm) {
        lake_meshes_.push_back(LakeMesh{});
        lm = &lake_meshes_.back();
        lm->key = key;
        // The outline by marching squares over the cells' centres (0.9.26):
        // an edge crosses midway between a wet and a dry centre -- the cell's
        // own edge on a straight shore -- and cuts a corner diagonally, where
        // whole cells left a staircase wherever the shore is lower than the
        // lake (an outflow into a river, a dam). Runs of all-wet squares are
        // one quad: the surface is flat (the vertex stage adds the swell).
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
        for (int j = 0; j <= nz; ++j) {
            int run = -1;   // first square of a run of all-wet squares
            for (int i = 0; i <= nx + 1; ++i) {
                const bool full = i <= nx && wet(i, j) && wet(i + 1, j) && wet(i + 1, j + 1) && wet(i, j + 1);
                if (full) { if (run < 0) run = i; continue; }
                if (run >= 0) {
                    const glm::vec2 p0 = at(static_cast<float>(run), static_cast<float>(j));
                    const glm::vec2 p1 = at(static_cast<float>(i), static_cast<float>(j + 1));
                    const RiverVertex A = v(p0.x, p0.y), B = v(p1.x, p0.y), C = v(p0.x, p1.y), D = v(p1.x, p1.y);
                    lm->verts.insert(lm->verts.end(), {A, C, B, B, C, D});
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
    }
    lm->used = 0;
    lake_refs_.push_back(LakeRef{center, size, nx, nz, mask});   // a river may end in it
    RiverDraw rd;
    rd.pc.center_sx    = glm::vec4(center, size.x);
    rd.pc.p0           = glm::vec4(size.y, wave_height, wave_speed, wave_scale);
    rd.pc.deep_clarity = glm::vec4(deep_color, clarity);
    rd.pc.shallow_refl = glm::vec4(shallow_color, reflectivity);
    rd.pc.river        = glm::vec4(0.0f);   // shaded as still water
    rd.first = static_cast<uint32_t>(river_verts_.size());
    river_verts_.insert(river_verts_.end(), lm->verts.begin(), lm->verts.end());
    rd.count = static_cast<uint32_t>(lm->verts.size());
    if (rd.count) rivers_.push_back(rd);
}

bool VulkanWaterPass::ensure_river_buffer(uint32_t slot, VkDeviceSize bytes) {
    if (bytes <= river_cap_[slot] && river_mapped_[slot]) return true;
    VkDevice vk = device_->get_device();
    // Safe without waiting: this slot was last read three frames ago.
    if (river_mapped_[slot]) { vkUnmapMemory(vk, river_mem_[slot]); river_mapped_[slot] = nullptr; }
    if (river_vbo_[slot]) { vkDestroyBuffer(vk, river_vbo_[slot], nullptr); river_vbo_[slot] = VK_NULL_HANDLE; }
    if (river_mem_[slot]) { vkFreeMemory(vk, river_mem_[slot], nullptr); river_mem_[slot] = VK_NULL_HANDLE; }
    river_cap_[slot] = 0;
    const VkDeviceSize size = std::max<VkDeviceSize>(bytes + bytes / 2, 64 * 1024);
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size  = size;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk, &bi, nullptr, &river_vbo_[slot]) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk, river_vbo_[slot], &req);
    VkMemoryAllocateInfo ai{};
    ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = device_->find_memory_type(
        req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &river_mem_[slot]) != VK_SUCCESS) return false;
    vkBindBufferMemory(vk, river_vbo_[slot], river_mem_[slot], 0);
    if (vkMapMemory(vk, river_mem_[slot], 0, size, 0, &river_mapped_[slot]) != VK_SUCCESS) return false;
    river_cap_[slot] = size;
    return true;
}

void VulkanWaterPass::execute(VkCommandBuffer cmd,
                              const glm::mat4& view,
                              const glm::mat4& proj,
                              const glm::vec3& camera_position,
                              float time_seconds) {
    // Lake meshes no lake has asked for in a while (a lake removed or changed).
    for (LakeMesh& m : lake_meshes_) ++m.used;
    lake_meshes_.erase(std::remove_if(lake_meshes_.begin(), lake_meshes_.end(),
                                      [](const LakeMesh& m) { return m.used > 120; }),
                       lake_meshes_.end());
    if (!enabled_ || (draws_.empty() && rivers_.empty() && pending_rivers_.empty()) || pipeline_ == VK_NULL_HANDLE) return;
    // The rivers' vertices, into this frame's slot of the ring (once: the caustics may
    // have put them there already).
    upload_rivers();
    const uint32_t slot = river_slot_;
    const bool rivers_ok = rivers_ok_;

    FrameUBO u{};
    u.view       = view;
    u.proj       = proj;
    u.inv_view_proj = glm::inverse(proj * view);
    u.cam_time   = glm::vec4(camera_position, time_seconds);
    u.sun_dir    = glm::vec4(sun_direction_, 0.0f);
    u.sun_color  = glm::vec4(sun_color_, 0.0f);
    // The scene before the water (0.9.22): copied, so the water can refract and
    // reflect it. Without the HDR image the copy is only made readable, and
    // resolution.z = 0 tells the shader to blend over the scene as before.
    const bool copy_scene = scene_src_ != VK_NULL_HANDLE && copy_image_ != VK_NULL_HANDLE;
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
            region.extent = {std::max(1u, width_), std::max(1u, height_), 1};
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
    u.resolution = glm::vec4(static_cast<float>(width_), static_cast<float>(height_), copy_scene ? 1.0f : 0.0f, 0);
    time_now_ = time_seconds;
    for (uint32_t i = 0; i < kRipples; ++i) u.ripples[i] = ripples_[i];
    cmd_update_uniform(cmd, ubo_, &u, sizeof(u));   // not a memcpy: a frame in flight may read it

    VkClearValue clears[2]{};
    clears[1].depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo rb{};
    rb.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rb.renderPass        = render_pass_;
    rb.framebuffer       = framebuffer_;
    rb.renderArea.extent = {width_, height_};
    rb.clearValueCount   = 2;
    rb.pClearValues      = clears;
    vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp{};
    vp.width    = static_cast<float>(width_);
    vp.height   = static_cast<float>(height_);
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);
    VkRect2D sc{{0, 0}, {width_, height_}};
    vkCmdSetScissor(cmd, 0, 1, &sc);

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_,
                            0, 1, &set_, 0, nullptr);
    if (rivers_ok) {
        const VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &river_vbo_[slot], &off);
    }
    // Twice: the depth of the nearest water, then each surface shaded where
    // it is that nearest one.
    for (int phase = 0; phase < 2; ++phase) {
        const bool depth_only = phase == 0;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, depth_only ? depth_pipeline_ : pipeline_);
        for (const WaterDraw& d : draws_) {
            vkCmdPushConstants(cmd, layout_,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(WaterDraw), &d);
            vkCmdDraw(cmd, kVertices, 1, 0, 0);
        }
        if (rivers_ok) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, depth_only ? river_depth_pipeline_ : river_pipeline_);
            for (const RiverDraw& r : rivers_) {
                if (r.overlay && river_overlay_pipeline_) continue;   // drawn below, over the rest
                vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                   0, sizeof(WaterDraw), &r.pc);
                vkCmdDraw(cmd, r.count, 1, r.first, 0);
            }
        }
    }
    // Rivers' joined ends, faded over the water they run into (0.9.26).
    if (rivers_ok && river_overlay_pipeline_) {
        bool bound = false;
        for (const RiverDraw& r : rivers_) {
            if (!r.overlay) continue;
            if (!bound) { vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, river_overlay_pipeline_); bound = true; }
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(WaterDraw), &r.pc);
            vkCmdDraw(cmd, r.count, 1, r.first, 0);
        }
    }
    vkCmdEndRenderPass(cmd);
}

void VulkanWaterPass::upload_rivers() {
    if (rivers_uploaded_) return;
    rivers_uploaded_ = true;
    // Which river each one runs into (0.9.26): its last point on another's
    // water, near that water's level -- unless a lake takes it first. And
    // which start on another's water (no tapered tip there).
    const size_t nr = pending_rivers_.size();
    for (size_t i = 0; i < nr; ++i) {
        PendingRiver& r = pending_rivers_[i];
        if (r.path.size() < 2) continue;
        const glm::vec4 e = r.path.back(), s0 = r.path.front();
        bool in_lake = false;
        for (const LakeRef& l : lake_refs_)
            if (std::abs(l.center.y - e.y) < 2.5f && l.water_near(glm::vec2(e.x, e.z), std::max(e.w, 0.5f) + 1.0f)) { in_lake = true; break; }
        float best = 1e9f;
        for (size_t j = 0; j < nr; ++j) {
            if (j == i || pending_rivers_[j].path.size() < 2) continue;
            const PathHit h = nearest_on_path(pending_rivers_[j].path, glm::vec2(e.x, e.z));
            if (!in_lake && h.dist <= h.half + std::max(0.5f, e.w * 0.5f) && std::abs(h.level - e.y) < 2.5f && h.dist < best) {
                best = h.dist;
                r.join_river = static_cast<int>(j);
            }
            const PathHit hs = nearest_on_path(pending_rivers_[j].path, glm::vec2(s0.x, s0.z));
            if (hs.dist <= hs.half + 0.5f && std::abs(hs.level - s0.y) < 2.5f) r.start_on_river = true;
        }
    }
    // Drawn after what they run into; a loop (two rivers into each other) is cut.
    for (size_t i = 0; i < nr; ++i) {
        int depth = 0, j = pending_rivers_[i].join_river;
        while (j >= 0 && depth <= static_cast<int>(nr)) {
            if (j == static_cast<int>(i)) { pending_rivers_[i].join_river = -1; depth = 0; break; }
            ++depth;
            j = pending_rivers_[static_cast<size_t>(j)].join_river;
        }
        pending_rivers_[i].order = depth;
    }
    std::vector<size_t> order(nr);
    for (size_t i = 0; i < nr; ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return pending_rivers_[a].order < pending_rivers_[b].order;
    });
    {
        const std::vector<PendingRiver> all = pending_rivers_;   // as given: what the others join
        for (size_t i : order) build_river(pending_rivers_[i], all);
    }
    pending_rivers_.clear();
    river_slot_ = river_frame_++ % kRiverRing;
    rivers_ok_ = !rivers_.empty() && river_pipeline_ != VK_NULL_HANDLE &&
        ensure_river_buffer(river_slot_, river_verts_.size() * sizeof(RiverVertex));
    if (rivers_ok_)
        std::memcpy(river_mapped_[river_slot_], river_verts_.data(), river_verts_.size() * sizeof(RiverVertex));
}

bool VulkanWaterPass::water_bounds(glm::vec3& lo, glm::vec3& hi) const {
    if (!enabled_ || (draws_.empty() && rivers_.empty() && pending_rivers_.empty())) return false;
    lo = glm::vec3(1e30f);
    hi = glm::vec3(-1e30f);
    for (const WaterDraw& d : draws_) {
        const glm::vec3 half(d.center_sx.w * 0.5f, std::abs(d.p0.y) + 0.1f, d.p0.x * 0.5f);
        lo = glm::min(lo, glm::vec3(d.center_sx) - half);
        hi = glm::max(hi, glm::vec3(d.center_sx) + half);
    }
    for (const RiverVertex& v : river_verts_) {
        lo = glm::min(lo, v.pos - glm::vec3(0.0f, 0.5f, 0.0f));
        hi = glm::max(hi, v.pos + glm::vec3(0.0f, 0.5f, 0.0f));
    }
    for (const PendingRiver& r : pending_rivers_)   // not built yet: their points, widened
        for (const glm::vec4& q : r.path) {
            const glm::vec3 half(q.w * 1.5f + 6.0f, 0.5f, q.w * 1.5f + 6.0f);
            lo = glm::min(lo, glm::vec3(q) - half);
            hi = glm::max(hi, glm::vec3(q) + half);
        }
    return hi.x >= lo.x;
}

void VulkanWaterPass::prepare_casters(VkCommandBuffer cmd, const glm::mat4& view, const glm::mat4& proj,
                                      float time_seconds) {
    caster_prepared_ = false;
    if (!enabled_ || (draws_.empty() && rivers_.empty() && pending_rivers_.empty()) || caster_ubo_ == VK_NULL_HANDLE) return;
    upload_rivers();
    FrameUBO u{};
    u.view = view;
    u.proj = proj;
    u.inv_view_proj = glm::inverse(proj * view);
    u.cam_time = glm::vec4(0.0f, 0.0f, 0.0f, time_seconds);
    u.sun_dir = glm::vec4(sun_direction_, 0.0f);
    u.sun_color = glm::vec4(sun_color_, 0.0f);
    time_now_ = time_seconds;
    for (uint32_t i = 0; i < kRipples; ++i) u.ripples[i] = ripples_[i];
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
    for (const WaterDraw& d : draws_) {
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(WaterDraw), &d);
        vkCmdDraw(cmd, kVertices, 1, 0, 0);
    }
    if (rivers_ok_ && caster_river_pipeline_) {
        const VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &river_vbo_[river_slot_], &off);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, caster_river_pipeline_);
        for (const RiverDraw& r : rivers_) {
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(WaterDraw), &r.pc);
            vkCmdDraw(cmd, r.count, 1, r.first, 0);
        }
    }
}

void VulkanWaterPass::resize(VkImageView hdr_color_view, uint32_t width, uint32_t height) {
    if (!device_ || render_pass_ == VK_NULL_HANDLE) return;
    VkDevice vk = device_->get_device();
    if (framebuffer_) { vkDestroyFramebuffer(vk, framebuffer_, nullptr); framebuffer_ = VK_NULL_HANDLE; }
    width_ = width; height_ = height;
    destroy_depth();
    if (!create_depth(width, height)) spdlog::error("VulkanWaterPass::resize: depth creation failed");
    destroy_copy();
    if (!create_copy(width, height)) spdlog::error("VulkanWaterPass::resize: scene copy creation failed");
    write_copy_descriptor();
    scene_src_ = VK_NULL_HANDLE;   // the caller hands the new HDR image again
    const VkImageView views[2] = {hdr_color_view, depth_view_};
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass      = render_pass_;
    fb.attachmentCount = 2;
    fb.pAttachments    = views;
    fb.width           = width;
    fb.height          = height;
    fb.layers          = 1;
    if (vkCreateFramebuffer(vk, &fb, nullptr, &framebuffer_) != VK_SUCCESS)
        spdlog::error("VulkanWaterPass::resize: framebuffer creation failed");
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
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(vk, depth_image_, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = device_->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &depth_memory_) != VK_SUCCESS) return false;
    vkBindImageMemory(vk, depth_image_, depth_memory_, 0);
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
    ii.format      = VK_FORMAT_R16G16B16A16_SFLOAT;   // as the HDR target
    ii.extent      = {std::max(1u, width), std::max(1u, height), 1};
    ii.mipLevels   = 1;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &copy_image_) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(vk, copy_image_, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = device_->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &copy_memory_) != VK_SUCCESS) return false;
    vkBindImageMemory(vk, copy_image_, copy_memory_, 0);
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
    if (copy_memory_) vkFreeMemory(vk, copy_memory_, nullptr);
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
    if (depth_memory_) vkFreeMemory(vk, depth_memory_, nullptr);
    depth_view_ = VK_NULL_HANDLE; depth_image_ = VK_NULL_HANDLE; depth_memory_ = VK_NULL_HANDLE;
}

void VulkanWaterPass::destroy() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    if (pipeline_)        vkDestroyPipeline(vk, pipeline_, nullptr);
    if (layout_)          vkDestroyPipelineLayout(vk, layout_, nullptr);
    if (pool_)            vkDestroyDescriptorPool(vk, pool_, nullptr);
    if (dsl_)             vkDestroyDescriptorSetLayout(vk, dsl_, nullptr);
    if (framebuffer_)     vkDestroyFramebuffer(vk, framebuffer_, nullptr);
    if (render_pass_)     vkDestroyRenderPass(vk, render_pass_, nullptr);
    if (ubo_mapped_)      vkUnmapMemory(vk, ubo_memory_);
    for (uint32_t s = 0; s < kRiverRing; ++s) {
        if (river_mapped_[s]) vkUnmapMemory(vk, river_mem_[s]);
        if (river_vbo_[s])    vkDestroyBuffer(vk, river_vbo_[s], nullptr);
        if (river_mem_[s])    vkFreeMemory(vk, river_mem_[s], nullptr);
        river_mapped_[s] = nullptr; river_vbo_[s] = VK_NULL_HANDLE; river_mem_[s] = VK_NULL_HANDLE; river_cap_[s] = 0;
    }
    if (river_pipeline_) { vkDestroyPipeline(vk, river_pipeline_, nullptr); river_pipeline_ = VK_NULL_HANDLE; }
    if (river_depth_pipeline_) { vkDestroyPipeline(vk, river_depth_pipeline_, nullptr); river_depth_pipeline_ = VK_NULL_HANDLE; }
    if (river_overlay_pipeline_) { vkDestroyPipeline(vk, river_overlay_pipeline_, nullptr); river_overlay_pipeline_ = VK_NULL_HANDLE; }
    if (depth_pipeline_) { vkDestroyPipeline(vk, depth_pipeline_, nullptr); depth_pipeline_ = VK_NULL_HANDLE; }
    if (caster_pipeline_) { vkDestroyPipeline(vk, caster_pipeline_, nullptr); caster_pipeline_ = VK_NULL_HANDLE; }
    if (caster_river_pipeline_) { vkDestroyPipeline(vk, caster_river_pipeline_, nullptr); caster_river_pipeline_ = VK_NULL_HANDLE; }
    if (caster_ubo_) { vkDestroyBuffer(vk, caster_ubo_, nullptr); caster_ubo_ = VK_NULL_HANDLE; }
    if (caster_ubo_memory_) { vkFreeMemory(vk, caster_ubo_memory_, nullptr); caster_ubo_memory_ = VK_NULL_HANDLE; }
    destroy_depth();
    destroy_copy();
    if (linear_sampler_) { vkDestroySampler(vk, linear_sampler_, nullptr); linear_sampler_ = VK_NULL_HANDLE; }
    if (ubo_)             vkDestroyBuffer(vk, ubo_, nullptr);
    if (ubo_memory_)      vkFreeMemory(vk, ubo_memory_, nullptr);
    if (gbuffer_sampler_) vkDestroySampler(vk, gbuffer_sampler_, nullptr);
    pipeline_ = VK_NULL_HANDLE; layout_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE; dsl_ = VK_NULL_HANDLE;
    framebuffer_ = VK_NULL_HANDLE; render_pass_ = VK_NULL_HANDLE;
    ubo_mapped_ = nullptr; ubo_ = VK_NULL_HANDLE; ubo_memory_ = VK_NULL_HANDLE;
    gbuffer_sampler_ = VK_NULL_HANDLE;
    device_ = nullptr;
}

} // namespace gws::renderer::gpu
