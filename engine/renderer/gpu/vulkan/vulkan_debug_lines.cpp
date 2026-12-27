/**
 * @file vulkan_debug_lines.cpp
 * @brief Lines in the world over the finished picture -- see vulkan_debug_lines.h.
 */

#include "vulkan_debug_lines.h"
#include "drawn_part.h"
#include "vulkan_device.h"
#include "debug_lines_spirv.h"

#include "profiler/profiler.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace gws::renderer::gpu {

namespace {

struct Push {                    // debug_lines.vert and .frag
    glm::mat4 view_proj;
    float     linear_out;
    float     unused;
    glm::vec2 one_over_size;      // from the picture to the part of the depth that is drawn
};
static_assert(offsetof(Push, one_over_size) == 72 && sizeof(Push) == 80);

VkShaderModule make_module(VkDevice vk, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode    = code;
    VkShaderModule m = VK_NULL_HANDLE;
    return vkCreateShaderModule(vk, &ci, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}

}  // namespace

bool VulkanDebugLines::make(VkFormat format) {
    GWS_PROFILE_ZONE("VulkanDebugLines::make");
    VkDevice vk = device_->get_device();
    format_ = format;

    VkAttachmentDescription att{};
    att.format         = format;
    att.samples        = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;
    att.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout  = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    att.finalLayout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp{};
    sp.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1;
    sp.pColorAttachments    = &ref;
    std::array<VkSubpassDependency, 2> dep{};
    dep[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
    dep[0].srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[0].dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    // It is shown in the viewport, and copied for a picture on disk.
    dep[1].dstSubpass    = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = 1;
    rp.pAttachments    = &att;
    rp.subpassCount    = 1;
    rp.pSubpasses      = &sp;
    rp.dependencyCount = static_cast<uint32_t>(dep.size());
    rp.pDependencies   = dep.data();
    if (vkCreateRenderPass(vk, &rp, nullptr, &pass_) != VK_SUCCESS) return false;

    VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};      // the nearest point: depths are not to be mixed
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(vk, &sc, nullptr, &sampler_) != VK_SUCCESS) return false;

    VkDescriptorSetLayoutBinding b{};
    b.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b.descriptorCount = 1;
    b.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = 1;
    sl.pBindings    = &b;
    if (vkCreateDescriptorSetLayout(vk, &sl, nullptr, &set_layout_) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets       = 1;
    pc.poolSizeCount = 1;
    pc.pPoolSizes    = &size;
    if (vkCreateDescriptorPool(vk, &pc, nullptr, &pool_) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool     = pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts        = &set_layout_;
    if (vkAllocateDescriptorSets(vk, &ai, &set_) != VK_SUCCESS) return false;

    const VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount         = 1;
    pl.pSetLayouts            = &set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges    = &range;
    if (vkCreatePipelineLayout(vk, &pl, nullptr, &layout_) != VK_SUCCESS) return false;
    return make_pipeline();
}

bool VulkanDebugLines::make_pipeline() {
    VkDevice vk = device_->get_device();
    std::array<VkPipelineShaderStageCreateInfo, 2> st{};
    st[0].sType  = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    st[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[0].module = make_module(vk, kDebugLinesVertSpv, kDebugLinesVertSpv_size);
    st[1].module = make_module(vk, kDebugLinesFragSpv, kDebugLinesFragSpv_size);
    st[0].pName  = st[1].pName = "main";

    // A line is an instance: its two ends share the colour.
    const VkVertexInputBindingDescription binding{0, sizeof(DebugLine), VK_VERTEX_INPUT_RATE_INSTANCE};
    const std::array<VkVertexInputAttributeDescription, 3> attributes{{
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(DebugLine, a)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(DebugLine, b)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(DebugLine, rgba)},
    }};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount   = 1;
    vi.pVertexBindingDescriptions      = &binding;
    vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributes.size());
    vi.pVertexAttributeDescriptions    = attributes.data();
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    const std::array<VkDynamicState, 2> dyn{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = static_cast<uint32_t>(dyn.size());
    ds.pDynamicStates    = dyn.data();
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount  = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode    = VK_CULL_MODE_NONE;
    rs.lineWidth   = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    ba.blendEnable         = VK_TRUE;
    ba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;                    // the picture's own alpha stays
    ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments    = &ba;

    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount          = static_cast<uint32_t>(st.size());
    gp.pStages             = st.data();
    gp.pVertexInputState   = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState      = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState   = &ms;
    gp.pColorBlendState    = &cb;
    gp.pDynamicState       = &ds;
    gp.layout              = layout_;
    gp.renderPass          = pass_;
    const bool ok = st[0].module && st[1].module && vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr, &pipeline_) == VK_SUCCESS;
    for (const auto& s : st)
        if (s.module) vkDestroyShaderModule(vk, s.module, nullptr);
    return ok;
}

bool VulkanDebugLines::aim(const Target& target) {
    if (framebuffer_) return true;
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass      = pass_;
    fb.attachmentCount = 1;
    fb.pAttachments    = &target.picture;
    fb.width           = target.width;
    fb.height          = target.height;
    fb.layers          = 1;
    if (vkCreateFramebuffer(device_->get_device(), &fb, nullptr, &framebuffer_) != VK_SUCCESS) return false;
    const VkDescriptorImageInfo depth{sampler_, target.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet          = set_;
    w.descriptorCount = 1;
    w.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo      = &depth;
    vkUpdateDescriptorSets(device_->get_device(), 1, &w, 0, nullptr);
    return true;
}

bool VulkanDebugLines::grow(Buffer& b, size_t lines) {
    if (lines <= b.room) return true;
    const size_t room = std::max<size_t>(lines + lines / 2, 1024);
    release(b);
    VkDevice vk = device_->get_device();
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = room * sizeof(DebugLine);
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (vkCreateBuffer(vk, &bi, nullptr, &b.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    vkGetBufferMemoryRequirements(vk, b.buffer, &need);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = need.size;
    ai.memoryTypeIndex = device_->find_memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &b.memory) != VK_SUCCESS || vkBindBufferMemory(vk, b.buffer, b.memory, 0) != VK_SUCCESS ||
        vkMapMemory(vk, b.memory, 0, VK_WHOLE_SIZE, 0, &b.at) != VK_SUCCESS) {
        release(b);
        return false;
    }
    b.room = room;
    return true;
}

bool VulkanDebugLines::draw(VulkanDevice* device, VkCommandBuffer cmd, const Target& target, const glm::mat4& view_proj,
                            const std::vector<DebugLine>& lines, uint64_t version) {
    if (lines.empty() || !device || !target.picture || !target.depth || target.width == 0 || target.height == 0) return true;
    if (failed_) return false;
    GWS_PROFILE_ZONE("VulkanDebugLines::draw");
    device_ = device;
    turn_ = (turn_ + 1) % buffers_.size();
    Buffer& b = buffers_[turn_];
    if ((!pipeline_ && !make(target.format)) || !aim(target) || !grow(b, lines.size())) {
        spdlog::error("VulkanDebugLines: could not be made, the lines of View > Show are missing");
        failed_ = true;      // what there is of it stays until destroy(): a frame under way may still read it
        return false;
    }
    if (!b.filled || b.version != version) {
        std::memcpy(b.at, lines.data(), lines.size() * sizeof(DebugLine));
        b.version = version;
        b.filled  = true;
    }

    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass        = pass_;
    rp.framebuffer       = framebuffer_;
    rp.renderArea.extent = {target.width, target.height};
    vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(target.width), static_cast<float>(target.height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {target.width, target.height}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set_, 0, nullptr);
    const Push push{view_proj, target.linear ? 1.0f : 0.0f, 0.0f, drawn_part().share() / glm::vec2(target.width, target.height)};
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    const VkDeviceSize from = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &b.buffer, &from);
    vkCmdDraw(cmd, 2, static_cast<uint32_t>(lines.size()), 0, 0);
    vkCmdEndRenderPass(cmd);
    return true;
}

void VulkanDebugLines::release(Buffer& b) {
    VkDevice vk = device_->get_device();
    if (b.buffer) vkDestroyBuffer(vk, b.buffer, nullptr);
    if (b.memory) vkFreeMemory(vk, b.memory, nullptr);      // no longer mapped, either
    b = Buffer{};
}

void VulkanDebugLines::forget_target() {
    if (framebuffer_) vkDestroyFramebuffer(device_->get_device(), framebuffer_, nullptr);
    framebuffer_ = VK_NULL_HANDLE;
}

void VulkanDebugLines::destroy() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    forget_target();
    for (Buffer& b : buffers_) release(b);
    if (pipeline_)   vkDestroyPipeline(vk, pipeline_, nullptr);
    if (layout_)     vkDestroyPipelineLayout(vk, layout_, nullptr);
    if (pool_)       vkDestroyDescriptorPool(vk, pool_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(vk, set_layout_, nullptr);
    if (sampler_)    vkDestroySampler(vk, sampler_, nullptr);
    if (pass_)       vkDestroyRenderPass(vk, pass_, nullptr);
    pipeline_ = VK_NULL_HANDLE; layout_ = VK_NULL_HANDLE; pool_ = VK_NULL_HANDLE; set_ = VK_NULL_HANDLE;
    set_layout_ = VK_NULL_HANDLE; sampler_ = VK_NULL_HANDLE; pass_ = VK_NULL_HANDLE;
    device_ = nullptr;
}

}  // namespace gws::renderer::gpu
