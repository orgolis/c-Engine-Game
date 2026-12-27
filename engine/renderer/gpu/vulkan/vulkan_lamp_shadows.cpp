#include "vulkan_lamp_shadows.h"

#include "culling.h"
#include "light_grid.h"
#include "profiler/profiler.h"
#include "vulkan_device.h"
#include "vulkan_lighting_pass.h"
#include "vulkan_render_graph.h"
#include "vulkan_scene_mesh.h"
#include "vulkan_shadow_map.h"

#include <glm/gtc/matrix_transform.hpp>
#include <spdlog/spdlog.h>

#include <cstdint>

namespace gws::renderer::gpu {

void LampShadows::destroy() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    vkDestroyFramebuffer(vk, frame_, nullptr);
    vkDestroyRenderPass(vk, pass_, nullptr);
    vkDestroySampler(vk, sampler_, nullptr);
    vkDestroyImageView(vk, view_, nullptr);
    vkDestroyImage(vk, image_, nullptr);
    vkFreeMemory(vk, memory_, nullptr);
    frame_ = VK_NULL_HANDLE; pass_ = VK_NULL_HANDLE; sampler_ = VK_NULL_HANDLE; view_ = VK_NULL_HANDLE;
    image_ = VK_NULL_HANDLE; memory_ = VK_NULL_HANDLE; device_ = nullptr;
}

bool LampShadows::ready(VulkanDevice* device) {
    if (device_ || failed_ || lamps_.empty()) return false;
    failed_ = true;   // until it is all there
    device_ = device;
    VkDevice vk = device->get_device();
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_D32_SFLOAT;
    ii.extent = {LampTiles::kSide, LampTiles::kSide, 1};
    ii.mipLevels = ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VkMemoryRequirements need{};
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    const bool image = vkCreateImage(vk, &ii, nullptr, &image_) == VK_SUCCESS &&
        (vkGetImageMemoryRequirements(vk, image_, &need), ai.allocationSize = need.size,
         ai.memoryTypeIndex = device->find_memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
         vkAllocateMemory(vk, &ai, nullptr, &memory_) == VK_SUCCESS) &&
        vkBindImageMemory(vk, image_, memory_, 0) == VK_SUCCESS;

    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image_;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ii.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

    // The same picture before and after: what a tile holds stays until it is drawn again.
    VkAttachmentDescription at{};
    at.format = ii.format;
    at.samples = VK_SAMPLE_COUNT_1_BIT;
    at.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    at.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    at.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at.initialLayout = at.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    const VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.pDepthStencilAttachment = &ref;
    const std::array<VkSubpassDependency, 2> dep = VulkanShadowMap::pass_dependencies();
    VkRenderPassCreateInfo pi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pi.attachmentCount = 1; pi.pAttachments = &at;
    pi.subpassCount = 1; pi.pSubpasses = &sub;
    pi.dependencyCount = static_cast<uint32_t>(dep.size()); pi.pDependencies = dep.data();

    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.width = fi.height = LampTiles::kSide;
    fi.layers = 1;
    fi.attachmentCount = 1;
    fi.pAttachments = &view_;
    if (!image || vkCreateImageView(vk, &vi, nullptr, &view_) != VK_SUCCESS || vkCreateSampler(vk, &si, nullptr, &sampler_) != VK_SUCCESS ||
        vkCreateRenderPass(vk, &pi, nullptr, &pass_) != VK_SUCCESS || (fi.renderPass = pass_, vkCreateFramebuffer(vk, &fi, nullptr, &frame_) != VK_SUCCESS)) {
        spdlog::warn("Lamps throw no shadow: no room for their shadow map");
        destroy();
        return false;
    }
    fresh_ = true;
    failed_ = false;
    return true;
}

void LampShadows::offer(uint32_t light, uint64_t id, const VulkanLightingPass& lighting, int detail) {
    if (light >= lighting.get_light_count()) return;   // there was no room for it
    const Light& l = lighting.get_light(light);
    if (l.casts_shadow == 0u || l.color_radius.w <= LampTiles::kNear) return;
    Lamp lamp;
    lamp.id        = id;
    lamp.spot      = l.position.w == 2.0f;
    lamp.at        = glm::vec3(l.position);
    lamp.reach     = l.color_radius.w * kLightReach;
    lamp.detail    = detail;
    if (lamp.spot) lamp.dir = glm::vec3(l.direction), lamp.outer_cos = l.attenuation.w;
    lamps_.push_back(lamp);
    lights_.push_back(light);
}

namespace {

/// What of `casters` lies in a lamp's light; nothing smaller than `least` metres.
void collect(const glm::mat4& view_proj, const SunShadows::Casters& casters, float least, std::vector<DrawItem>& out) {
    const Frustum frustum = Frustum::from_matrix(view_proj);
    out.clear();
    for (const auto& list : casters.lists) cull_draw_items_frustum_into(list.data(), list.size(), out, frustum);
    std::erase_if(out, [&](const DrawItem& d) {
        if (!d.mesh || !d.casts_shadow || (casters.leave_out && casters.leave_out(d))) return true;
        const AABB& b = d.mesh->bounding_box();
        const float scale = std::max({glm::length(glm::vec3(d.model[0])), glm::length(glm::vec3(d.model[1])), glm::length(glm::vec3(d.model[2]))});
        return glm::length(b.max - b.min) * scale < least;
    });
}

}  // namespace

void LampShadows::choose(const SunShadows::Casters& casters, VulkanLightingPass& lighting, const glm::vec3& eye, uint64_t frame) {
    job_count_ = 0;
    if (!device_ || lamps_.empty()) return;
    GWS_PROFILE_ZONE("lamp_shadow_casters");
    eye_ = eye;
    plan_.choose(lamps_, eye);
    for (const LampPlan::Due& d : plan_.due(lamps_, frame)) {
        const Lamp& l = lamps_[d.lamp];
        if (jobs_.size() <= job_count_) jobs_.emplace_back();
        Job& job = jobs_[job_count_];
        // Everything in the box around its light. Smaller than a hand: nobody misses it.
        const glm::mat4 around = glm::orthoZO(-l.reach, l.reach, -l.reach, l.reach, 0.0f, 2.0f * l.reach) *
                                 glm::translate(glm::mat4(1.0f), glm::vec3(-l.at.x, -l.at.y, -l.at.z - l.reach));
        collect(around, casters, 0.05f, job.draws);
        uint64_t content = 0;
        bool     moving  = false;
        SunShadows::describe(job.draws, content, moving);
        if (!plan_.look(l, d.must, content, moving, frame)) continue;
        job.lamp  = l;
        job.first = plan_.first_tile(l.id);
        ++job_count_;
    }
    for (size_t i = 0; i < lamps_.size(); ++i) {
        const uint32_t tile = plan_.first_tile(lamps_[i].id);
        lighting.set_shadow_tile(lights_[i], tile == LampPlan::kNone ? 0u : tile + 1u);
    }
}

void LampShadows::record(VkCommandBuffer cmd, VulkanShadowMap& shapes) {
    if (!device_ || (!fresh_ && job_count_ == 0)) return;
    if (fresh_) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image_;
        b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        b.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        fresh_ = false;
        if (job_count_ == 0) return;
    }
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = pass_;
    bi.framebuffer = frame_;
    bi.renderArea.extent = {LampTiles::kSide, LampTiles::kSide};
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    for (uint32_t j = 0; j < job_count_; ++j) {
        const Job& job = jobs_[j];
        for (uint32_t t = 0; t < job.lamp.tiles(); ++t) {
            const LampTiles::Rect r = LampTiles::rect(job.first + t);
            const VkRect2D area{{static_cast<int32_t>(r.x), static_cast<int32_t>(r.y)}, {r.side, r.side}};
            VkClearAttachment clear{};
            clear.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            clear.clearValue.depthStencil = {1.0f, 0};
            const VkClearRect where{area, 0, 1};
            vkCmdClearAttachments(cmd, 1, &clear, 1, &where);
            const glm::mat4 view_proj = lamp_view_proj(job.lamp, t, r.side);
            face_.clear();
            cull_draw_items_frustum_into(job.draws.data(), job.draws.size(), face_, Frustum::from_matrix(view_proj));
            shapes.draw_items(cmd, glm::mat4(1.0f), view_proj, eye_, face_.data(), face_.size(), nullptr, nullptr, &area);
        }
    }
    vkCmdEndRenderPass(cmd);
}

}  // namespace gws::renderer::gpu
