/**
 * @file vulkan_sun_rays.cpp
 * @brief How much of the sun each pixel sees -- see the header.
 */

#include "vulkan_sun_rays.h"
#include "drawn_part.h"
#include "sun_rays_seek_spirv.h"
#include "sun_rays_spirv.h"
#include "vulkan_device.h"
#include "vulkan_inline_update.h"

#include "profiler/profiler.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cstdint>

namespace gws::renderer::gpu {

namespace {

struct Block {                   // sun_rays.glsl
    glm::mat4  from_screen, before;
    glm::vec4  eye, gone, to_sun;
    glm::ivec4 size, turn;
};
static_assert(sizeof(Block) == 208);

constexpr VkFormat kFound = VK_FORMAT_R8_UINT, kKnown = VK_FORMAT_R16G16_SFLOAT, kSun = VK_FORMAT_R8_UNORM;
constexpr VkPipelineStageFlags kCompute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

VkPipeline make_pipeline(VkDevice vk, VkPipelineLayout layout, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = bytes;
    mi.pCode    = code;
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(vk, &mi, nullptr, &module) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo pi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pi.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pi.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    pi.stage.module = module;
    pi.stage.pName  = "main";
    pi.layout       = layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &pi, nullptr, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
    vkDestroyShaderModule(vk, module, nullptr);
    return p;
}

}  // namespace

bool SunRays::make() {
    if (look_) return true;
    GWS_PROFILE_ZONE("SunRays::make");
    VkDevice vk = device_->get_device();
    constexpr std::array<VkDescriptorType, 8> types{
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    std::array<VkDescriptorSetLayoutBinding, types.size()> b{};
    for (uint32_t i = 0; i < b.size(); ++i) b[i] = {i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = static_cast<uint32_t>(b.size());
    li.pBindings    = b.data();
    if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &set_layout_) != VK_SUCCESS) return false;

    constexpr uint32_t n = static_cast<uint32_t>(std::tuple_size_v<decltype(sets_)>);
    const std::array<VkDescriptorPoolSize, 4> sizes{{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * n},
                                                     {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3 * n},
                                                     {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n},
                                                     {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, n}}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets       = n;
    pi.poolSizeCount = static_cast<uint32_t>(sizes.size());
    pi.pPoolSizes    = sizes.data();
    if (vkCreateDescriptorPool(vk, &pi, nullptr, &pool_) != VK_SUCCESS) return false;
    std::array<VkDescriptorSetLayout, n> layouts;
    layouts.fill(set_layout_);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool     = pool_;
    ai.descriptorSetCount = n;
    ai.pSetLayouts        = layouts.data();
    if (vkAllocateDescriptorSets(vk, &ai, sets_.data()) != VK_SUCCESS) return false;

    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts    = &set_layout_;
    if (vkCreatePipelineLayout(vk, &pl, nullptr, &layout_) != VK_SUCCESS) return false;

    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};      // (only texelFetch)
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(vk, &si, nullptr, &sampler_) != VK_SUCCESS) return false;

    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = sizeof(Block);
    bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(vk, &bi, nullptr, &block_) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    vkGetBufferMemoryRequirements(vk, block_, &need);
    VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mi.allocationSize  = need.size;
    mi.memoryTypeIndex = device_->find_memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &mi, nullptr, &block_memory_) != VK_SUCCESS || vkBindBufferMemory(vk, block_, block_memory_, 0) != VK_SUCCESS) return false;

    seek_ = make_pipeline(vk, layout_, kSunRaysSeekSpv, kSunRaysSeekSpv_size);
    look_ = make_pipeline(vk, layout_, kSunRaysSpv, kSunRaysSpv_size);
    return seek_ && look_;
}

bool SunRays::make_picture(Picture& p, VkFormat format, uint32_t width, uint32_t height) {
    VkDevice vk = device_->get_device();
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = format;
    ii.extent      = {width, height, 1};
    ii.mipLevels   = ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (vkCreateImage(vk, &ii, nullptr, &p.image) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    vkGetImageMemoryRequirements(vk, p.image, &need);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = need.size;
    ai.memoryTypeIndex = device_->find_memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &p.memory) != VK_SUCCESS || vkBindImageMemory(vk, p.image, p.memory, 0) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = p.image;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return vkCreateImageView(vk, &vi, nullptr, &p.view) == VK_SUCCESS;
}

void SunRays::drop(Picture& p) {
    VkDevice vk = device_->get_device();
    vkDestroyImageView(vk, p.view, nullptr);
    vkDestroyImage(vk, p.image, nullptr);
    vkFreeMemory(vk, p.memory, nullptr);
    p = {};
}

void SunRays::drop_pictures() {
    drop(found_);
    drop(sun_);
    for (Picture& p : known_) drop(p);
    width_ = height_ = 0;
    knows_ = false;
}

bool SunRays::ready(VulkanDevice* device, uint32_t width, uint32_t height) {
    if (failed_ || (width == width_ && height == height_) || width == 0 || height == 0) return false;
    device_ = device;
    const bool had = sun_.view != VK_NULL_HANDLE;
    device->wait_idle();
    drop_pictures();
    if (!make() || !make_picture(found_, kFound, (width + 1) / 2, (height + 1) / 2) || !make_picture(sun_, kSun, width, height) ||
        !make_picture(known_[0], kKnown, width, height) || !make_picture(known_[1], kKnown, width, height)) {
        spdlog::warn("The sun's shadow rays cannot be spread over the frames: the lighting traces them all");
        drop_pictures();
        failed_ = true;
        return had;
    }
    width_  = width;
    height_ = height;
    fresh_  = true;
    return true;
}

void SunRays::bind(VkDescriptorSet set, const Frame& f) const {
    const Picture& now = known_[turn_ & 1u];
    const Picture& last = known_[(turn_ & 1u) ^ 1u];
    const std::array<VkDescriptorImageInfo, 6> images{{{sampler_, f.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
                                                       {sampler_, f.normal, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                                       {VK_NULL_HANDLE, found_.view, VK_IMAGE_LAYOUT_GENERAL},
                                                       {sampler_, last.view, VK_IMAGE_LAYOUT_GENERAL},
                                                       {VK_NULL_HANDLE, now.view, VK_IMAGE_LAYOUT_GENERAL},
                                                       {VK_NULL_HANDLE, sun_.view, VK_IMAGE_LAYOUT_GENERAL}}};
    const VkDescriptorBufferInfo block{block_, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSetAccelerationStructureKHR scene{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    scene.accelerationStructureCount = 1;
    scene.pAccelerationStructures    = &f.scene;
    std::array<VkWriteDescriptorSet, 8> w{};
    size_t image = 0;
    for (uint32_t i = 0; i < w.size(); ++i) {
        w[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet          = set;
        w[i].dstBinding      = i;
        w[i].descriptorCount = 1;
        if (i == 2) {
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
            w[i].pNext          = &scene;
        } else if (i == 3) {
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            w[i].pBufferInfo    = &block;
        } else {
            w[i].descriptorType = i == 4 || i > 5 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[i].pImageInfo     = &images[image++];
        }
    }
    vkUpdateDescriptorSets(device_->get_device(), static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
}

bool SunRays::run(VkCommandBuffer cmd, const Frame& f) {
    if (!sun_.view || !f.scene || !f.depth || !f.normal || f.width != width_ || f.height != height_) {
        knows_ = false;
        return false;
    }
    GWS_PROFILE_ZONE("SunRays::run");
    ++turn_;
    const VkExtent2D part = drawn(width_, height_);
    const glm::ivec2 size(part.width, part.height);
    const glm::mat4  through = f.proj * glm::mat4(glm::mat3(f.view));
    Block b{};
    b.from_screen = glm::inverse(through);
    b.before      = before_;
    b.eye         = glm::vec4(f.eye, f.reach);
    b.gone        = glm::vec4(f.eye - eye_, knows_ ? 1.0f : 0.0f);
    b.to_sun      = glm::vec4(glm::normalize(f.to_sun), f.softness > 0.001f ? f.softness * 0.08f : 0.0f);   // shadow_cone()
    b.size        = glm::ivec4(size, knows_ ? drawn_ : size);
    b.turn        = glm::ivec4(static_cast<int>(turn_ & 0xffffu), std::clamp(f.rays, 1, 8), 0, 0);
    before_ = through;
    eye_    = f.eye;
    drawn_  = size;
    knows_  = true;

    const VkDescriptorSet set = sets_[turn_ % sets_.size()];
    bind(set, f);
    cmd_update_uniform(cmd, block_, &b, sizeof b);

    // The last frame's lighting and this pass's own work on the pictures are done.
    std::array<VkImageMemoryBarrier, 4> to{};
    const std::array<VkImage, 4> images{found_.image, sun_.image, known_[0].image, known_[1].image};
    for (size_t i = 0; i < to.size(); ++i) {
        to[i].sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to[i].srcAccessMask       = VK_ACCESS_SHADER_WRITE_BIT;
        to[i].dstAccessMask       = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        to[i].oldLayout           = fresh_ ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
        to[i].newLayout           = VK_IMAGE_LAYOUT_GENERAL;
        to[i].srcQueueFamilyIndex = to[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to[i].image               = images[i];
        to[i].subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    fresh_ = false;
    // The depth and the normals were just drawn, the scene of the rays was just built.
    VkMemoryBarrier drawn_now{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    drawn_now.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                              VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    drawn_now.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | kCompute | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         kCompute, 0, 1, &drawn_now, 0, nullptr, static_cast<uint32_t>(to.size()), to.data());

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, seek_);
    vkCmdDispatch(cmd, (part.width + 15) / 16, (part.height + 15) / 16, 1);
    VkMemoryBarrier done{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    done.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    done.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, kCompute, kCompute, 0, 1, &done, 0, nullptr, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, look_);
    vkCmdDispatch(cmd, (part.width + 7) / 8, (part.height + 7) / 8, 1);
    vkCmdPipelineBarrier(cmd, kCompute, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | kCompute, 0, 1, &done, 0, nullptr, 0, nullptr);
    return true;
}

void SunRays::destroy() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    drop_pictures();
    vkDestroyPipeline(vk, seek_, nullptr);
    vkDestroyPipeline(vk, look_, nullptr);
    vkDestroyPipelineLayout(vk, layout_, nullptr);
    vkDestroyDescriptorPool(vk, pool_, nullptr);
    vkDestroyDescriptorSetLayout(vk, set_layout_, nullptr);
    vkDestroySampler(vk, sampler_, nullptr);
    vkDestroyBuffer(vk, block_, nullptr);
    vkFreeMemory(vk, block_memory_, nullptr);
    seek_ = look_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    set_layout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
    block_ = VK_NULL_HANDLE;
    block_memory_ = VK_NULL_HANDLE;
    device_ = nullptr;
}

}  // namespace gws::renderer::gpu
