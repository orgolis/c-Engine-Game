#include "vulkan_light_list.h"

#include "light_cells_spirv.h"
#include "light_grid.h"
#include "vulkan_device.h"
#include "vulkan_inline_update.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace gws::renderer::gpu {
namespace {

constexpr VkDeviceSize kSunAt    = sizeof(LightGrid);
constexpr VkDeviceSize kBallsAt  = kSunAt + sizeof(SunMapSet);
constexpr VkDeviceSize kLightsAt = kBallsAt + VulkanLightList::kMost * sizeof(glm::vec4);
constexpr VkDeviceSize kBitsAt   = kLightsAt + VulkanLightList::kMost * sizeof(Light);
constexpr VkDeviceSize kSize     = kBitsAt + LightGrid::kCells * (VulkanLightList::kMost / 32 + 1) * sizeof(uint32_t);
static_assert(sizeof(Light) == 144, "Light in light_list.glsl");

}  // namespace

bool VulkanLightList::create(VulkanDevice* device) {
    destroy();
    device_ = device;
    VkDevice vk = device->get_device();

    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = kSize;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(vk, &bi, nullptr, &buffer_) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk, buffer_, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = device->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &memory_) != VK_SUCCESS || vkBindBufferMemory(vk, buffer_, memory_, 0) != VK_SUCCESS) return false;

    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1;
    li.pBindings    = &binding;
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets       = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes    = &size;
    VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    si.codeSize = kLightCellsSpv_size;
    si.pCode    = kLightCellsSpv;
    VkShaderModule shader = VK_NULL_HANDLE;
    const bool ok = [&] {
        if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &set_layout_) != VK_SUCCESS) return false;
        if (vkCreateDescriptorPool(vk, &pi, nullptr, &pool_) != VK_SUCCESS) return false;
        VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        sai.descriptorPool     = pool_;
        sai.descriptorSetCount = 1;
        sai.pSetLayouts        = &set_layout_;
        if (vkAllocateDescriptorSets(vk, &sai, &set_) != VK_SUCCESS) return false;
        const VkDescriptorBufferInfo whole{buffer_, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet          = set_;
        w.descriptorCount = 1;
        w.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo     = &whole;
        vkUpdateDescriptorSets(vk, 1, &w, 0, nullptr);
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1;
        pli.pSetLayouts    = &set_layout_;
        if (vkCreatePipelineLayout(vk, &pli, nullptr, &layout_) != VK_SUCCESS) return false;
        if (vkCreateShaderModule(vk, &si, nullptr, &shader) != VK_SUCCESS) return false;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = shader;
        ci.stage.pName  = "main";
        ci.layout       = layout_;
        return vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline_) == VK_SUCCESS;
    }();
    if (shader != VK_NULL_HANDLE) vkDestroyShaderModule(vk, shader, nullptr);
    if (!ok) spdlog::warn("[lights] the pass that sorts them could not be made: every pixel goes through all of them");
    return true;
}

void VulkanLightList::destroy() {
    if (device_ == nullptr) return;
    VkDevice vk = device_->get_device();
    vkDestroyPipeline(vk, pipeline_, nullptr);
    vkDestroyPipelineLayout(vk, layout_, nullptr);
    vkDestroyDescriptorPool(vk, pool_, nullptr);
    vkDestroyDescriptorSetLayout(vk, set_layout_, nullptr);
    vkDestroyBuffer(vk, buffer_, nullptr);
    vkFreeMemory(vk, memory_, nullptr);
    pipeline_ = VK_NULL_HANDLE; layout_ = VK_NULL_HANDLE; pool_ = VK_NULL_HANDLE; set_ = VK_NULL_HANDLE;
    set_layout_ = VK_NULL_HANDLE; buffer_ = VK_NULL_HANDLE; memory_ = VK_NULL_HANDLE; device_ = nullptr;
}

void VulkanLightList::record(VkCommandBuffer cmd, const std::vector<Light>& lights, const glm::mat4& view, const glm::mat4& proj, const glm::vec3& eye,
                             const SunMapSet& sun) {
    if (buffer_ == VK_NULL_HANDLE || cmd == VK_NULL_HANDLE) return;
    // GWS_TEST_ALL_LIGHTS=1: every pixel goes through every light. The picture must be the same.
    static const bool all = std::getenv("GWS_TEST_ALL_LIGHTS") != nullptr;
    const uint32_t n = static_cast<uint32_t>(std::min<size_t>(lights.size(), kMost));
    const bool ends = std::any_of(lights.begin(), lights.begin() + n, [](const Light& l) { return light_ball(l).w >= 0.0f; });
    const bool sort = ends && !all && pipeline_ != VK_NULL_HANDLE;
    const LightGrid grid = sort ? LightGrid::of(view, proj, eye, n) : LightGrid::whole(n);

    // In the command stream: with two frames in flight, a write from here would change the
    // lights the frame before is still lit with.
    head_.resize(kBallsAt + n * sizeof(glm::vec4));
    std::memcpy(head_.data(), &grid, sizeof grid);
    std::memcpy(head_.data() + kSunAt, &sun, sizeof sun);
    for (uint32_t i = 0; i < n; ++i) {
        const glm::vec4 ball = seen_ball(grid, light_ball(lights[i]));
        std::memcpy(head_.data() + kBallsAt + i * sizeof ball, &ball, sizeof ball);
    }
    cmd_update_storage(cmd, buffer_, head_.data(), head_.size());
    cmd_update_storage(cmd, buffer_, lights.data(), n * sizeof(Light), kLightsAt);
    if (!sort) {
        uint32_t bits[1 + kMost / 32] = {};
        for (uint32_t i = 0; i < n; ++i) bits[1 + i / 32] |= 1u << (i % 32), bits[0] |= 1u << (i / 32);
        cmd_update_storage(cmd, buffer_, bits, (1 + grid.cells.w) * sizeof(uint32_t), kBitsAt);
        return;
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
    vkCmdDispatch(cmd, (LightGrid::kCells + 63) / 64, 1, 1);
    VkMemoryBarrier done{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    done.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    done.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &done, 0, nullptr, 0, nullptr);
}

}  // namespace gws::renderer::gpu
