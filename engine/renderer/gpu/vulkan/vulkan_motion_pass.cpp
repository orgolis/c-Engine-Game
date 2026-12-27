/**
 * @file vulkan_motion_pass.cpp
 * @brief How far each point of the picture has come since the last frame -- see the header.
 */

#include "vulkan_motion_pass.h"
#include "drawn_part.h"
#include "gbuffer_scene_spirv.h"
#include "motion_spirv.h"
#include "vulkan_device.h"
#include "vulkan_render_graph.h"
#include "vulkan_scene_mesh.h"

#include "profiler/profiler.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace gws::renderer::gpu {

namespace {

struct Push {                    // gbuffer_scene.vert, motion_object.frag. motion_camera.frag reads the first and a column
    glm::mat4 mvp;
    glm::mat4 model;
};
static_assert(sizeof(Push) == 128);
constexpr VkShaderStageFlags kBoth = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

VkShaderModule make_module(VkDevice vk, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode    = code;
    VkShaderModule m = VK_NULL_HANDLE;
    return vkCreateShaderModule(vk, &ci, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}

}  // namespace

bool VulkanMotionPass::make() {
    if (camera_) return true;
    GWS_PROFILE_ZONE("VulkanMotionPass::make");
    VkDevice vk = device_->get_device();

    VkAttachmentDescription att{};
    att.format         = kFormat;
    att.samples        = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp         = VK_ATTACHMENT_LOAD_OP_DONT_CARE;      // the camera's part covers all of it
    att.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp{};
    sp.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1;
    sp.pColorAttachments    = &ref;
    std::array<VkSubpassDependency, 2> dep{};
    // The depth is finished, and whoever read the motion of the frame before has done so.
    dep[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
    dep[0].srcStageMask  = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                           VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[0].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[0].dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    dep[1].dstSubpass    = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep[1].dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = 1;
    rp.pAttachments    = &att;
    rp.subpassCount    = 1;
    rp.pSubpasses      = &sp;
    rp.dependencyCount = static_cast<uint32_t>(dep.size());
    rp.pDependencies   = dep.data();
    if (vkCreateRenderPass(vk, &rp, nullptr, &pass_) != VK_SUCCESS) return false;

    VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};      // (only texelFetch)
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(vk, &sc, nullptr, &sampler_) != VK_SUCCESS) return false;

    std::array<VkDescriptorSetLayoutBinding, 2> b{};
    b[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = static_cast<uint32_t>(b.size());
    sl.pBindings    = b.data();
    if (vkCreateDescriptorSetLayout(vk, &sl, nullptr, &set_layout_) != VK_SUCCESS) return false;
    constexpr auto kSets = static_cast<uint32_t>(std::tuple_size_v<decltype(buffers_)>);
    const std::array<VkDescriptorPoolSize, 2> sizes{{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSets + 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSets + 1}}};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets       = kSets + 1;      // and the one of show()
    pc.poolSizeCount = static_cast<uint32_t>(sizes.size());
    pc.pPoolSizes    = sizes.data();
    if (vkCreateDescriptorPool(vk, &pc, nullptr, &pool_) != VK_SUCCESS) return false;
    for (Buffer& of : buffers_) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool     = pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts        = &set_layout_;
        if (vkAllocateDescriptorSets(vk, &ai, &of.set) != VK_SUCCESS) return false;
    }

    const VkPushConstantRange range{kBoth, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount         = 1;
    pl.pSetLayouts            = &set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges    = &range;
    if (vkCreatePipelineLayout(vk, &pl, nullptr, &layout_) != VK_SUCCESS) return false;
    objects_ = pipeline(What::Objects);
    skinned_ = pipeline(What::Skinned);
    if (device_->depth_clamp_enabled()) {
        objects_clamp_ = pipeline(What::ObjectsClamped);
        skinned_clamp_ = pipeline(What::SkinnedClamped);
    }
    camera_  = pipeline(What::Camera);
    return camera_ && objects_ && skinned_;
}

VkPipeline VulkanMotionPass::pipeline(What what) {
    VkDevice vk = device_->get_device();
    const bool objects = what == What::Objects || what == What::ObjectsClamped;
    const bool skinned = what == What::Skinned || what == What::SkinnedClamped;
    std::array<VkPipelineShaderStageCreateInfo, 2> st{};
    st[0].sType  = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    st[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[0].module = objects ? make_module(vk, kGBufferSceneVertSpv, kGBufferSceneVertSpv_size)
                   : skinned ? make_module(vk, kMotionSkinnedVertSpv, kMotionSkinnedVertSpv_size) : make_module(vk, kMotionVertSpv, kMotionVertSpv_size);
    st[1].module = objects               ? make_module(vk, kMotionObjectFragSpv, kMotionObjectFragSpv_size)
                   : skinned             ? make_module(vk, kMotionSkinnedFragSpv, kMotionSkinnedFragSpv_size)
                   : what == What::Camera ? make_module(vk, kMotionCameraFragSpv, kMotionCameraFragSpv_size)
                                          : make_module(vk, kMotionViewFragSpv, kMotionViewFragSpv_size);
    st[0].pName  = st[1].pName = "main";

    const Mesh::ColoredInput input(*device_);
    const VkPipelineVertexInputStateCreateInfo none{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    std::array<VkVertexInputBindingDescription, 2> poses{Mesh::vertex_binding(), Mesh::vertex_binding()};      // now, and before
    poses[1].binding = 1;
    std::array<VkVertexInputAttributeDescription, 2> corners{Mesh::vertex_attributes()[0], Mesh::vertex_attributes()[0]};
    corners[1].location = corners[1].binding = 1;
    VkPipelineVertexInputStateCreateInfo both{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    both.vertexBindingDescriptionCount   = static_cast<uint32_t>(poses.size());
    both.pVertexBindingDescriptions      = poses.data();
    both.vertexAttributeDescriptionCount = static_cast<uint32_t>(corners.size());
    both.pVertexAttributeDescriptions    = corners.data();
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    std::vector<VkDynamicState> dyn{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    if (objects) dyn.insert(dyn.end(), input.stride_state.begin(), input.stride_state.end());
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = static_cast<uint32_t>(dyn.size());
    ds.pDynamicStates    = dyn.data();
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount  = 1;
    // Both sides, whatever the G-buffer drew of it: the shader keeps what has the depth that is seen.
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode      = VK_POLYGON_MODE_FILL;
    rs.cullMode         = VK_CULL_MODE_NONE;
    rs.depthClampEnable = what == What::ObjectsClamped || what == What::SkinnedClamped ? VK_TRUE : VK_FALSE;
    rs.lineWidth        = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
    if (what == What::Show) ba.colorWriteMask |= VK_COLOR_COMPONENT_B_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments    = &ba;

    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.stageCount          = static_cast<uint32_t>(st.size());
    gp.pStages             = st.data();
    gp.pVertexInputState   = objects ? &input.info : skinned ? &both : &none;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState      = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState   = &ms;
    gp.pColorBlendState    = &cb;
    gp.pDynamicState       = &ds;
    gp.layout              = layout_;
    gp.renderPass          = what == What::Show ? show_pass_ : pass_;
    VkPipeline out = VK_NULL_HANDLE;
    if (!st[0].module || !st[1].module || vkCreateGraphicsPipelines(vk, VK_NULL_HANDLE, 1, &gp, nullptr, &out) != VK_SUCCESS) out = VK_NULL_HANDLE;
    for (const auto& s : st)
        if (s.module) vkDestroyShaderModule(vk, s.module, nullptr);
    return out;
}

bool VulkanMotionPass::make_target(const Depth& depth) {
    if (framebuffer_ && width_ == depth.width && height_ == depth.height) return true;
    if (framebuffer_) return false;      // forget_target() was forgotten
    VkDevice vk = device_->get_device();
    width_  = depth.width;
    height_ = depth.height;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = kFormat;
    ii.extent      = {width_, height_, 1};
    ii.mipLevels   = 1;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateImage(vk, &ii, nullptr, &image_) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    vkGetImageMemoryRequirements(vk, image_, &need);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = need.size;
    ai.memoryTypeIndex = device_->find_memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &memory_) != VK_SUCCESS || vkBindImageMemory(vk, image_, memory_, 0) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = image_;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = kFormat;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(vk, &vi, nullptr, &view_) != VK_SUCCESS) return false;
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass      = pass_;
    fb.attachmentCount = 1;
    fb.pAttachments    = &view_;
    fb.width           = width_;
    fb.height          = height_;
    fb.layers          = 1;
    return vkCreateFramebuffer(vk, &fb, nullptr, &framebuffer_) == VK_SUCCESS;
}

/// The camera and the ways, and the set that names them and the depth.
bool VulkanMotionPass::fill(Buffer& b, const Depth& depth, const LastView& camera, const std::vector<glm::mat4>& moves) {
    VkDevice vk = device_->get_device();
    const std::array<glm::mat4, 2> head{camera.now(), camera.before()};
    const VkDeviceSize bytes = sizeof(head) + moves.size() * sizeof(glm::mat4);
    const bool larger = bytes > b.room;
    if (larger) {
        if (b.buffer) vkDestroyBuffer(vk, b.buffer, nullptr);
        if (b.memory) vkFreeMemory(vk, b.memory, nullptr);      // no longer mapped, either
        b.buffer = VK_NULL_HANDLE;
        b.memory = VK_NULL_HANDLE;
        b.at     = nullptr;
        b.room   = 0;
        const VkDeviceSize room = std::max<VkDeviceSize>(bytes + bytes / 2, 16 * 1024);
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size  = room;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if (vkCreateBuffer(vk, &bi, nullptr, &b.buffer) != VK_SUCCESS) return false;
        VkMemoryRequirements need{};
        vkGetBufferMemoryRequirements(vk, b.buffer, &need);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize  = need.size;
        ai.memoryTypeIndex = device_->find_memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(vk, &ai, nullptr, &b.memory) != VK_SUCCESS || vkBindBufferMemory(vk, b.buffer, b.memory, 0) != VK_SUCCESS ||
            vkMapMemory(vk, b.memory, 0, VK_WHOLE_SIZE, 0, &b.at) != VK_SUCCESS)
            return false;
        b.room = room;
    }
    std::memcpy(b.at, head.data(), sizeof(head));
    std::memcpy(static_cast<std::byte*>(b.at) + sizeof(head), moves.data(), moves.size() * sizeof(glm::mat4));
    if (larger || b.depth != depth.view) {
        const VkDescriptorImageInfo  seen{sampler_, depth.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        const VkDescriptorBufferInfo ways{b.buffer, 0, VK_WHOLE_SIZE};
        std::array<VkWriteDescriptorSet, 2> w{};
        for (uint32_t i = 0; i < w.size(); ++i) {
            w[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet          = b.set;
            w[i].dstBinding      = i;
            w[i].descriptorCount = 1;
        }
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[0].pImageInfo     = &seen;
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w[1].pBufferInfo    = &ways;
        vkUpdateDescriptorSets(vk, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
        b.depth = depth.view;
    }
    return true;
}

bool VulkanMotionPass::run(VulkanDevice* device, VkCommandBuffer cmd, const Depth& depth, const LastView& camera, const glm::vec2& shift, const glm::vec3& eye,
                           const std::vector<DrawItem>& draws, const std::vector<glm::mat4>& moves) {
    drawn_ = 0;
    if (!device || !depth.view || depth.width == 0 || depth.height == 0 || moves.empty()) return false;
    if (failed_) return false;
    GWS_PROFILE_ZONE("VulkanMotionPass::run");
    device_ = device;
    turn_ = (turn_ + 1) % buffers_.size();
    Buffer& b = buffers_[turn_];
    if (!make() || !make_target(depth) || !fill(b, depth, camera, moves)) {
        spdlog::error("VulkanMotionPass: could not be made, nothing knows how the picture moves");
        failed_ = true;      // what there is of it stays until destroy(): a frame under way may still read it
        return false;
    }

    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass        = pass_;
    rp.framebuffer       = framebuffer_;
    rp.renderArea.extent = gpu::drawn(width_, height_);
    vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
    draw_into_part(cmd, width_, height_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &b.set, 0, nullptr);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, camera_);
    Push push{};
    // Worked out exactly: a camera that stands gives no motion, however far it is from the middle of the world.
    glm::dmat4 drawn(1.0);
    drawn[3] = glm::dvec4(shift, 0.0, 1.0);
    drawn    = drawn * glm::dmat4(camera.now());
    if (camera.goes_on()) {
        push.mvp      = glm::mat4(glm::dmat4(camera.before()) * glm::inverse(drawn));
        push.model[0] = glm::vec4(shift, 0.0f, 0.0f);
    }
    push.model[0].z = static_cast<float>(rp.renderArea.extent.width);
    push.model[0].w = static_cast<float>(rp.renderArea.extent.height);
    vkCmdPushConstants(cmd, layout_, kBoth, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);

    if (moves.size() > 1 && camera.goes_on()) {
        const glm::mat4 seen(drawn);
        VkPipeline  last_pipeline = VK_NULL_HANDLE;
        const Mesh* last_mesh = nullptr;
        for (const DrawItem& d : draws) {
            if (d.moved == 0 || d.moved >= moves.size() || !d.mesh) continue;
            const VkBuffer   pose = d.mesh->shape_before();
            const bool       clamped = d.no_near_clip && objects_clamp_ && skinned_clamp_;
            const VkPipeline with = pose ? (clamped ? skinned_clamp_ : skinned_) : clamped ? objects_clamp_ : objects_;
            if (with != last_pipeline) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, last_pipeline = with);
            if (d.mesh != last_mesh) {
                last_mesh = d.mesh;
                if (pose) {
                    const VkDeviceSize from = 0;
                    d.mesh->bind_shape(cmd);
                    vkCmdBindVertexBuffers(cmd, 1, 1, &pose, &from);
                } else {
                    d.mesh->bind(cmd);
                }
            }
            push.mvp         = seen * d.model;
            push.model       = d.model;
            push.model[1][3] = static_cast<float>(d.moved);
            vkCmdPushConstants(cmd, layout_, kBoth, 0, sizeof(push), &push);
            // The levels the G-buffer has drawn: two where one goes over into the next.
            const float  far_off = d.mesh->lod_distance_from(eye, d.model);
            const size_t lod     = d.mesh->select_lod(d.submesh_index, far_off);
            d.mesh->draw_submesh(cmd, d.submesh_index, lod);
            if (d.mesh->lod_fade(d.submesh_index, far_off) != 0) d.mesh->draw_submesh(cmd, d.submesh_index, lod + 1);
            ++drawn_;
        }
    }
    vkCmdEndRenderPass(cmd);
    return true;
}

bool VulkanMotionPass::make_show(VkImageView picture, uint32_t width, uint32_t height) {
    if (show_framebuffer_) return true;
    VkDevice vk = device_->get_device();
    if (!show_pass_) {
        VkAttachmentDescription att{};
        att.format         = VK_FORMAT_R16G16B16A16_SFLOAT;
        att.samples        = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;      // its alpha stays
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
        dep[0].srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dep[0].dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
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
        if (vkCreateRenderPass(vk, &rp, nullptr, &show_pass_) != VK_SUCCESS) return false;
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool     = pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts        = &set_layout_;
        if (vkAllocateDescriptorSets(vk, &ai, &show_set_) != VK_SUCCESS) return false;
        show_ = pipeline(What::Show);
    }
    if (!show_) return false;
    const VkDescriptorImageInfo motion{sampler_, view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet          = show_set_;
    w.descriptorCount = 1;
    w.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo      = &motion;
    vkUpdateDescriptorSets(vk, 1, &w, 0, nullptr);
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass      = show_pass_;
    fb.attachmentCount = 1;
    fb.pAttachments    = &picture;
    fb.width           = width;
    fb.height          = height;
    fb.layers          = 1;
    return vkCreateFramebuffer(vk, &fb, nullptr, &show_framebuffer_) == VK_SUCCESS;
}

void VulkanMotionPass::show(VkCommandBuffer cmd, VkImageView picture, uint32_t width, uint32_t height) {
    if (!view_ || failed_ || !picture || width == 0 || height == 0) return;
    if (!make_show(picture, width, height)) {
        spdlog::error("VulkanMotionPass: the motion cannot be shown");
        failed_ = true;
        return;
    }
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass        = show_pass_;
    rp.framebuffer       = show_framebuffer_;
    rp.renderArea.extent = {width, height};
    vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {width, height}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, show_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &show_set_, 0, nullptr);
    // 32 points of the G-buffer are the strongest colour.
    const glm::vec2 share = drawn_part().share();
    const glm::vec4 push{share.x / static_cast<float>(width), share.y / static_cast<float>(height), static_cast<float>(width_) / 64.0f, static_cast<float>(height_) / 64.0f};
    vkCmdPushConstants(cmd, layout_, kBoth, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
}

void VulkanMotionPass::forget_target() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    if (show_framebuffer_) vkDestroyFramebuffer(vk, show_framebuffer_, nullptr);
    show_framebuffer_ = VK_NULL_HANDLE;
    if (framebuffer_) vkDestroyFramebuffer(vk, framebuffer_, nullptr);
    if (view_)        vkDestroyImageView(vk, view_, nullptr);
    if (image_)       vkDestroyImage(vk, image_, nullptr);
    if (memory_)      vkFreeMemory(vk, memory_, nullptr);
    framebuffer_ = VK_NULL_HANDLE; view_ = VK_NULL_HANDLE; image_ = VK_NULL_HANDLE; memory_ = VK_NULL_HANDLE;
    for (Buffer& b : buffers_) b.depth = VK_NULL_HANDLE;      // another one may get the same number
}

void VulkanMotionPass::destroy() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    forget_target();
    for (Buffer& b : buffers_) {
        if (b.buffer) vkDestroyBuffer(vk, b.buffer, nullptr);
        if (b.memory) vkFreeMemory(vk, b.memory, nullptr);
        b = Buffer{};
    }
    for (VkPipeline* p : {&camera_, &objects_, &objects_clamp_, &skinned_, &skinned_clamp_, &show_}) {
        if (*p) vkDestroyPipeline(vk, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    if (layout_)     vkDestroyPipelineLayout(vk, layout_, nullptr);
    if (pool_)       vkDestroyDescriptorPool(vk, pool_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(vk, set_layout_, nullptr);
    if (sampler_)    vkDestroySampler(vk, sampler_, nullptr);
    if (pass_)       vkDestroyRenderPass(vk, pass_, nullptr);
    if (show_pass_)  vkDestroyRenderPass(vk, show_pass_, nullptr);
    show_pass_ = VK_NULL_HANDLE; show_set_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE; pool_ = VK_NULL_HANDLE; set_layout_ = VK_NULL_HANDLE; sampler_ = VK_NULL_HANDLE; pass_ = VK_NULL_HANDLE;
    failed_ = false;
    device_ = nullptr;
}

}  // namespace gws::renderer::gpu
