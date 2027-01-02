/**
 * @file vulkan_environment_map.cpp
 * @brief Implementation of the HDR environment cubemap.
 */

#include "vulkan_environment_map.h"
#include "gpu_memory.h"
#include "vulkan_device.h"
#include "bc6h_encode_spirv.h"
#include "equirect_to_cubemap_spirv.h"
#include "ibl_irradiance_spirv.h"
#include "ibl_prefilter_env_spirv.h"
#include "ibl_brdf_lut_spirv.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <stb_image.h>

#include <spdlog/spdlog.h>
#include "profiler/profiler.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <vector>
#include <cstdint>

namespace gws::renderer::gpu {

namespace {

constexpr VkFormat kCubemapFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

// One-time-submit helper: allocate primary cmd, beginRecording, run lambda,
// submit, wait, free. Mirrors the same pattern as `vulkan_texture.cpp` so
// we don't introduce yet another command-buffer lifetime style.
template <typename Fn>
void run_one_time_command(VulkanDevice* device, Fn&& fn) {
    VkDevice      vk   = device->get_device();
    VkCommandPool pool = device->get_command_pool();
    VkQueue       queue = device->get_graphics_queue();

    VkCommandBufferAllocateInfo alloc{};
    alloc.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool        = pool;
    alloc.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(vk, &alloc, &cmd) != VK_SUCCESS) {
        throw std::runtime_error("EnvironmentMap: failed to allocate one-time command buffer");
    }
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    fn(cmd);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo submit{};
    submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers    = &cmd;
    vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue);
    vkFreeCommandBuffers(vk, pool, 1, &cmd);
}

// Match the palette of the gradient fragment shader so the procedural
// fallback cubemap is visually identical to "session 1's" inline sky.
glm::vec3 gradient_for_dir(const glm::vec3& d) {
    const float t = glm::clamp(d.y * 0.5f + 0.5f, 0.0f, 1.0f);
    const float s = t * t * (3.0f - 2.0f * t);
    const glm::vec3 horizon{0.55f, 0.65f, 0.78f};
    const glm::vec3 zenith {0.12f, 0.24f, 0.50f};
    return glm::mix(horizon, zenith, s);
}

} // namespace

// ---- Construction helpers --------------------------------------------------

std::unique_ptr<VulkanEnvironmentMap> VulkanEnvironmentMap::empty(VulkanDevice* device) {
    if (device == nullptr) return nullptr;
    auto em = std::unique_ptr<VulkanEnvironmentMap>(new VulkanEnvironmentMap());
    em->device_ = device;
    VkFormatProperties can{};
    vkGetPhysicalDeviceFormatProperties(device->get_physical_device(), VK_FORMAT_BC6H_UFLOAT_BLOCK, &can);
    constexpr VkFormatFeatureFlags kNeeded = VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    em->packed_    = (can.optimalTilingFeatures & kNeeded) == kNeeded;
    em->face_size_ = em->packed_ ? kFace : kPlainFace;
    if (!em->create_cubemap_image() || !em->create_sampler()) return nullptr;
    return em;
}

std::unique_ptr<VulkanEnvironmentMap> VulkanEnvironmentMap::create_procedural(VulkanDevice* device) {
    GWS_PROFILE_ZONE("env_map.procedural");
    auto em = empty(device);
    if (!em || !em->fill_with_gradient()) return nullptr;
    spdlog::info("VulkanEnvironmentMap: procedural sky built");
    return em;
}

std::unique_ptr<VulkanEnvironmentMap> VulkanEnvironmentMap::create_from_hdr(VulkanDevice* device, const std::string& path) {
    GWS_PROFILE_ZONE("env_map.load_hdr");
    auto em = empty(device);
    return em && em->fill(path) ? std::move(em) : nullptr;
}

bool VulkanEnvironmentMap::fill(const std::string& path) {
    int w = 0, h = 0, n = 0;
    float* data = stbi_loadf(path.c_str(), &w, &h, &n, 4);
    if (data == nullptr || w <= 0 || h <= 0) {
        spdlog::warn("VulkanEnvironmentMap: failed to load {}", path);
        if (data != nullptr) stbi_image_free(data);
        return false;
    }
    const bool ok = build_from_equirect_buffer(data, w, h);
    stbi_image_free(data);
    if (ok) spdlog::info("VulkanEnvironmentMap: sky built from {} ({}x{}, {}^2 per face{})", path, w, h, face_size_, packed_ ? ", BC6H" : "");
    return ok;
}

// The gradient goes by height alone: a picture of one column says all of it.
bool VulkanEnvironmentMap::fill_with_gradient() {
    constexpr int kWidth = 4, kHeight = 1024;
    std::vector<float> rgba(static_cast<size_t>(kWidth) * kHeight * 4);
    for (int y = 0; y < kHeight; ++y) {
        const float     up = std::cos((static_cast<float>(y) + 0.5f) / kHeight * glm::pi<float>());
        const glm::vec3 c  = gradient_for_dir(glm::vec3(0.0f, up, 0.0f));
        for (int x = 0; x < kWidth; ++x) {
            float* to = &rgba[(static_cast<size_t>(y) * kWidth + static_cast<size_t>(x)) * 4];
            to[0] = c.r; to[1] = c.g; to[2] = c.b; to[3] = 1.0f;
        }
    }
    return build_from_equirect_buffer(rgba.data(), kWidth, kHeight);
}

VulkanEnvironmentMap::~VulkanEnvironmentMap() { destroy(); }

void VulkanEnvironmentMap::destroy_ibl() {
    if (device_ == nullptr) return;
    VkDevice vk = device_->get_device();
    if (brdf_lut_sampler_ != VK_NULL_HANDLE) { vkDestroySampler  (vk, brdf_lut_sampler_, nullptr); brdf_lut_sampler_ = VK_NULL_HANDLE; }
    if (brdf_lut_view_    != VK_NULL_HANDLE) { vkDestroyImageView(vk, brdf_lut_view_,    nullptr); brdf_lut_view_    = VK_NULL_HANDLE; }
    if (brdf_lut_image_   != VK_NULL_HANDLE) { vkDestroyImage    (vk, brdf_lut_image_,   nullptr); brdf_lut_image_   = VK_NULL_HANDLE; }
    give_back(brdf_lut_memory_);
    if (prefiltered_view_    != VK_NULL_HANDLE) { vkDestroyImageView(vk, prefiltered_view_,    nullptr); prefiltered_view_    = VK_NULL_HANDLE; }
    if (prefiltered_image_   != VK_NULL_HANDLE) { vkDestroyImage    (vk, prefiltered_image_,   nullptr); prefiltered_image_   = VK_NULL_HANDLE; }
    give_back(prefiltered_memory_);
    if (irradiance_view_    != VK_NULL_HANDLE) { vkDestroyImageView(vk, irradiance_view_,    nullptr); irradiance_view_    = VK_NULL_HANDLE; }
    if (irradiance_image_   != VK_NULL_HANDLE) { vkDestroyImage    (vk, irradiance_image_,   nullptr); irradiance_image_   = VK_NULL_HANDLE; }
    give_back(irradiance_memory_);
    ibl_baked_      = false;
    prefilter_mips_ = 0;
}

void VulkanEnvironmentMap::destroy() {
    if (device_ == nullptr) return;
    VkDevice vk = device_->get_device();
    destroy_ibl();
    destroy_source();
    if (sampler_       != VK_NULL_HANDLE) { vkDestroySampler  (vk, sampler_,       nullptr); sampler_       = VK_NULL_HANDLE; }
    if (cubemap_view_  != VK_NULL_HANDLE) { vkDestroyImageView(vk, cubemap_view_,  nullptr); cubemap_view_  = VK_NULL_HANDLE; }
    if (cubemap_image_ != VK_NULL_HANDLE) { vkDestroyImage    (vk, cubemap_image_, nullptr); cubemap_image_ = VK_NULL_HANDLE; }
    give_back(cubemap_memory_);
    device_ = nullptr;
}

bool VulkanEnvironmentMap::reload(const std::string& hdr_path) {
    GWS_PROFILE_ZONE("env_map.reload");
    if (device_ == nullptr || cubemap_image_ == VK_NULL_HANDLE) return false;
    // No frame may be sampling the cubemap / IBL while we refill + rebuild them.
    device_->wait_idle();

    // Refill the BASE cubemap in place (same image/view handles → SSR/DDGI/water
    // descriptors stay valid). All the fill paths transition from UNDEFINED, so
    // re-running them over existing contents is legal (prior contents discarded).
    const bool from_hdr = !hdr_path.empty() && fill(hdr_path);
    if (!from_hdr) fill_with_gradient();

    // The IBL textures depend on the base cubemap, so rebuild them. Their view
    // handles change — the caller must re-push them to lighting/transparent.
    destroy_ibl();
    const bool ibl_ok = bake_ibl();
    spdlog::info("VulkanEnvironmentMap::reload: {} sky, IBL {}",
                 from_hdr ? "HDR" : "procedural", ibl_ok ? "rebaked" : "FAILED");
    return true;
}

// ---- Image / view / sampler creation --------------------------------------

bool VulkanEnvironmentMap::create_cubemap_image() {
    const VkFormat format = packed_ ? VK_FORMAT_BC6H_UFLOAT_BLOCK : kCubemapFormat;
    VkDevice vk = device_->get_device();
    VkImageCreateInfo ii{};
    ii.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType     = VK_IMAGE_TYPE_2D;
    ii.format        = format;
    ii.extent        = { face_size_, face_size_, 1 };
    ii.mipLevels     = 1;
    ii.arrayLayers   = 6;
    ii.samples       = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ii.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ii.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ii.flags         = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &cubemap_image_) != VK_SUCCESS) {
        spdlog::error("VulkanEnvironmentMap: vkCreateImage failed"); return false;
    }
    if (!memory_for(cubemap_image_, cubemap_memory_)) return false;

    VkImageViewCreateInfo vi{};
    vi.sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image                       = cubemap_image_;
    vi.viewType                    = VK_IMAGE_VIEW_TYPE_CUBE;
    vi.format                      = format;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 6;
    if (vkCreateImageView(vk, &vi, nullptr, &cubemap_view_) != VK_SUCCESS) return false;
    return true;
}

bool VulkanEnvironmentMap::create_sampler() {
    VkSamplerCreateInfo si{};
    si.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter    = VK_FILTER_LINEAR;
    si.minFilter    = VK_FILTER_LINEAR;
    si.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    return vkCreateSampler(device_->get_device(), &si, nullptr, &sampler_) == VK_SUCCESS;
}

// ---- What the projection, the packing and the light have in common --------

namespace {

// Cube image with N mips, usage = sampled + storage + transfer_dst.
struct CubeAlloc {
    VkImage        image  = VK_NULL_HANDLE;
    GpuMemory      memory = VK_NULL_HANDLE;
};

bool create_cube_storage(VulkanDevice* device, uint32_t face_size, uint32_t mips,
                          VkFormat format, CubeAlloc& out, VkImageUsageFlags also = 0) {
    VkDevice vk = device->get_device();
    VkImageCreateInfo ii{};
    ii.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType     = VK_IMAGE_TYPE_2D;
    ii.format        = format;
    ii.extent        = { face_size, face_size, 1 };
    ii.mipLevels     = mips;
    ii.arrayLayers   = 6;
    ii.samples       = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ii.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | also;
    ii.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ii.flags         = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &out.image) != VK_SUCCESS) return false;
    if (!memory_for(out.image, out.memory)) return false;
    return true;
}

VkImageView create_cube_view(VkDevice vk, VkImage img, VkFormat format,
                              uint32_t base_mip, uint32_t mip_count, VkImageViewType type = VK_IMAGE_VIEW_TYPE_CUBE) {
    VkImageViewCreateInfo vi{};
    vi.sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image                       = img;
    vi.viewType                    = type;
    vi.format                      = format;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.baseMipLevel = base_mip;
    vi.subresourceRange.levelCount   = mip_count;
    vi.subresourceRange.layerCount   = 6;
    VkImageView v = VK_NULL_HANDLE;
    vkCreateImageView(vk, &vi, nullptr, &v);
    return v;
}

void transition_cube(VkCommandBuffer cmd, VkImage img,
                     uint32_t base_mip, uint32_t mip_count,
                     VkImageLayout from, VkImageLayout to,
                     VkAccessFlags src_access, VkAccessFlags dst_access,
                     VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage) {
    VkImageMemoryBarrier b{};
    b.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout                   = from;
    b.newLayout                   = to;
    b.image                       = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.baseMipLevel = base_mip;
    b.subresourceRange.levelCount   = mip_count;
    b.subresourceRange.layerCount   = 6;
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    vkCmdPipelineBarrier(cmd, src_stage, dst_stage,
                         0, 0, nullptr, 0, nullptr, 1, &b);
}

// Compute pipeline owning the descriptor set layout + pool + pipeline.
struct ComputeBake {
    VkDescriptorSetLayout dsl  = VK_NULL_HANDLE;
    VkPipelineLayout      pl   = VK_NULL_HANDLE;
    VkPipeline            pipe = VK_NULL_HANDLE;
    VkDescriptorPool      pool = VK_NULL_HANDLE;

    bool build(VulkanDevice* device, const uint32_t* spv, uint32_t spv_size,
               VkDescriptorSetLayoutBinding* bindings, uint32_t binding_count,
               uint32_t push_constant_size, uint32_t max_sets) {
        VkDevice vk = device->get_device();
        VkDescriptorSetLayoutCreateInfo li{};
        li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        li.bindingCount = binding_count;
        li.pBindings    = bindings;
        if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &dsl) != VK_SUCCESS) return false;
        VkPushConstantRange pr{};
        pr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        pr.size       = push_constant_size;
        VkPipelineLayoutCreateInfo pli{};
        pli.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pli.setLayoutCount         = 1;
        pli.pSetLayouts            = &dsl;
        pli.pushConstantRangeCount = push_constant_size > 0 ? 1 : 0;
        pli.pPushConstantRanges    = push_constant_size > 0 ? &pr : nullptr;
        if (vkCreatePipelineLayout(vk, &pli, nullptr, &pl) != VK_SUCCESS) return false;
        VkShaderModuleCreateInfo smi{};
        smi.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smi.codeSize = spv_size;
        smi.pCode    = spv;
        VkShaderModule sm = VK_NULL_HANDLE;
        if (vkCreateShaderModule(vk, &smi, nullptr, &sm) != VK_SUCCESS) return false;
        VkComputePipelineCreateInfo cpi{};
        cpi.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpi.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpi.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        cpi.stage.module = sm;
        cpi.stage.pName  = "main";
        cpi.layout       = pl;
        VkResult r = vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &cpi, nullptr, &pipe);
        vkDestroyShaderModule(vk, sm, nullptr);
        if (r != VK_SUCCESS) return false;

        // One pool sized for max_sets sets across all binding types we need.
        std::array<VkDescriptorPoolSize, 2> ps{};
        ps[0].type            = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        ps[0].descriptorCount = max_sets * 2;
        ps[1].type            = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        ps[1].descriptorCount = max_sets * 2;
        VkDescriptorPoolCreateInfo pi{};
        pi.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pi.maxSets       = max_sets;
        pi.poolSizeCount = static_cast<uint32_t>(ps.size());
        pi.pPoolSizes    = ps.data();
        return vkCreateDescriptorPool(vk, &pi, nullptr, &pool) == VK_SUCCESS;
    }

    VkDescriptorSet allocate(VkDevice vk) const {
        VkDescriptorSetAllocateInfo ai{};
        ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool     = pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts        = &dsl;
        VkDescriptorSet s = VK_NULL_HANDLE;
        vkAllocateDescriptorSets(vk, &ai, &s);
        return s;
    }

    void destroy(VkDevice vk) {
        if (pool != VK_NULL_HANDLE) vkDestroyDescriptorPool(vk, pool, nullptr);
        if (pipe != VK_NULL_HANDLE) vkDestroyPipeline(vk, pipe, nullptr);
        if (pl   != VK_NULL_HANDLE) vkDestroyPipelineLayout(vk, pl, nullptr);
        if (dsl  != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(vk, dsl, nullptr);
        *this = {};
    }
};

// Bindings for the cubemap-source compute shaders (binding 0 = source
// cubemap sampler, binding 1 = destination storage cube view).
std::array<VkDescriptorSetLayoutBinding, 2> cube_in_cube_out_bindings() {
    std::array<VkDescriptorSetLayoutBinding, 2> b{};
    b[0].binding         = 0;
    b[0].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b[0].descriptorCount = 1;
    b[0].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    b[1].binding         = 1;
    b[1].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    b[1].descriptorCount = 1;
    b[1].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    return b;
}

} // anonymous namespace

// ---- The cube everything is made from, and the sky packed out of it --------

bool VulkanEnvironmentMap::create_source() {
    destroy_source();
    CubeAlloc img;
    if (!create_cube_storage(device_, kFace, 2, kCubemapFormat, img, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;
    source_image_  = img.image;
    source_memory_ = img.memory;
    source_light_  = create_cube_view(device_->get_device(), source_image_, kCubemapFormat, 1, 1);
    return source_light_ != VK_NULL_HANDLE;
}

void VulkanEnvironmentMap::destroy_source() {
    VkDevice vk = device_->get_device();
    if (source_light_ != VK_NULL_HANDLE) { vkDestroyImageView(vk, source_light_, nullptr); source_light_ = VK_NULL_HANDLE; }
    if (source_image_ != VK_NULL_HANDLE) { vkDestroyImage(vk, source_image_, nullptr); source_image_ = VK_NULL_HANDLE; }
    give_back(source_memory_);
}

bool VulkanEnvironmentMap::finish_sky() {
    GWS_PROFILE_ZONE("env_map.pack_sky");
    VkDevice vk = device_->get_device();
    constexpr VkPipelineStageFlags kReaders = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    VkImageCopy copy{};
    copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 6};
    if (!packed_) {      // its second level, as it is
        copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 6};
        copy.extent         = {kPlainFace, kPlainFace, 1};
        run_one_time_command(device_, [&](VkCommandBuffer cmd) {
            transition_cube(cmd, source_image_, 1, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            0, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            transition_cube(cmd, cubemap_image_, 0, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            vkCmdCopyImage(cmd, source_image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, cubemap_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            transition_cube(cmd, source_image_, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            0, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, kReaders);
            transition_cube(cmd, cubemap_image_, 0, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, kReaders);
        });
        return true;
    }

    // The blocks as a picture of four numbers a dot, a quarter as wide; then copied as they are.
    constexpr VkFormat kBlocks = VK_FORMAT_R32G32B32A32_UINT;
    constexpr uint32_t kAcross = kFace / 4;
    CubeAlloc blocks;
    VkImageView from = VK_NULL_HANDLE, to = VK_NULL_HANDLE;
    ComputeBake cb;
    auto bindings = cube_in_cube_out_bindings();
    const bool ready = create_cube_storage(device_, kAcross, 1, kBlocks, blocks, VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
                       (from = create_cube_view(vk, source_image_, kCubemapFormat, 0, 1, VK_IMAGE_VIEW_TYPE_2D_ARRAY)) != VK_NULL_HANDLE &&
                       (to = create_cube_view(vk, blocks.image, kBlocks, 0, 1, VK_IMAGE_VIEW_TYPE_2D_ARRAY)) != VK_NULL_HANDLE &&
                       cb.build(device_, kBc6hEncodeSpv, kBc6hEncodeSpv_size, bindings.data(), 2, sizeof(int32_t), 1);
    if (ready) {
        const VkDescriptorSet set = cb.allocate(vk);
        VkDescriptorImageInfo src_info{sampler_, from, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorImageInfo dst_info{VK_NULL_HANDLE, to, VK_IMAGE_LAYOUT_GENERAL};
        std::array<VkWriteDescriptorSet, 2> ws{};
        for (uint32_t i = 0; i < 2; ++i) {
            ws[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            ws[i].dstSet = set;
            ws[i].dstBinding = i;
            ws[i].descriptorCount = 1;
            ws[i].descriptorType = bindings[i].descriptorType;
            ws[i].pImageInfo = i ? &dst_info : &src_info;
        }
        vkUpdateDescriptorSets(vk, 2, ws.data(), 0, nullptr);
        copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 6};
        copy.extent         = {kAcross, kAcross, 1};      // in dots of the picture it is copied from: blocks
        run_one_time_command(device_, [&](VkCommandBuffer cmd) {
            transition_cube(cmd, blocks.image, 0, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                            0, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cb.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cb.pl, 0, 1, &set, 0, nullptr);
            const int32_t across = static_cast<int32_t>(kAcross);
            vkCmdPushConstants(cmd, cb.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof across, &across);
            vkCmdDispatch(cmd, (kAcross + 7) / 8, (kAcross + 7) / 8, 6);
            transition_cube(cmd, blocks.image, 0, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            transition_cube(cmd, cubemap_image_, 0, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            vkCmdCopyImage(cmd, blocks.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, cubemap_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            transition_cube(cmd, cubemap_image_, 0, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, kReaders);
        });
    }
    cb.destroy(vk);
    if (from != VK_NULL_HANDLE) vkDestroyImageView(vk, from, nullptr);
    if (to != VK_NULL_HANDLE) vkDestroyImageView(vk, to, nullptr);
    if (blocks.image != VK_NULL_HANDLE) vkDestroyImage(vk, blocks.image, nullptr);
    give_back(blocks.memory);
    return ready;
}

// ---- HDR equirectangular → cubemap (compute) ------------------------------

bool VulkanEnvironmentMap::build_from_equirect_buffer(const float* rgba_data,
                                                       int src_width,
                                                       int src_height) {
    GWS_PROFILE_ZONE("env_map.equirect_to_cube");
    VkDevice vk = device_->get_device();

    // Stage the equirectangular texture as a 2D R32G32B32A32_SFLOAT image
    // we can sample from in the compute shader.
    VkImage        src_image  = VK_NULL_HANDLE;
    GpuMemory      src_memory = VK_NULL_HANDLE;
    VkImageView    src_view   = VK_NULL_HANDLE;
    VkSampler      src_sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl  = VK_NULL_HANDLE;
    VkPipelineLayout      pl   = VK_NULL_HANDLE;
    VkPipeline            pipe = VK_NULL_HANDLE;
    VkDescriptorPool      pool = VK_NULL_HANDLE;
    VkImageView    writable_cube_view = VK_NULL_HANDLE;
    bool ok = false;
    if (!create_source()) return false;

    auto cleanup = [&]() {
        if (writable_cube_view != VK_NULL_HANDLE) vkDestroyImageView(vk, writable_cube_view, nullptr);
        if (pool      != VK_NULL_HANDLE) vkDestroyDescriptorPool(vk, pool, nullptr);
        if (pipe      != VK_NULL_HANDLE) vkDestroyPipeline(vk, pipe, nullptr);
        if (pl        != VK_NULL_HANDLE) vkDestroyPipelineLayout(vk, pl, nullptr);
        if (dsl       != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(vk, dsl, nullptr);
        if (src_sampler != VK_NULL_HANDLE) vkDestroySampler(vk, src_sampler, nullptr);
        if (src_view  != VK_NULL_HANDLE) vkDestroyImageView(vk, src_view, nullptr);
        if (src_image != VK_NULL_HANDLE) vkDestroyImage(vk, src_image, nullptr);
        give_back(src_memory);
    };

    // -- create the equirect source image --
    VkImageCreateInfo ii{};
    ii.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType     = VK_IMAGE_TYPE_2D;
    ii.format        = VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    ii.extent        = { static_cast<uint32_t>(src_width),
                         static_cast<uint32_t>(src_height), 1 };
    ii.mipLevels     = 1;
    ii.arrayLayers   = 1;
    ii.samples       = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ii.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ii.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &src_image) != VK_SUCCESS) { cleanup(); return false; }

    if (!memory_for(src_image, src_memory)) { cleanup(); return false; }

    VkImageViewCreateInfo vi{};
    vi.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image            = src_image;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    if (vkCreateImageView(vk, &vi, nullptr, &src_view) != VK_SUCCESS) { cleanup(); return false; }

    // -- upload the equirectangular data --
    {
        const VkDeviceSize bytes =
            static_cast<VkDeviceSize>(src_width) * src_height * sizeof(uint32_t);
        VkBuffer       sb  = VK_NULL_HANDLE;
        GpuMemory      sbm = VK_NULL_HANDLE;
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size  = bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        vkCreateBuffer(vk, &bi, nullptr, &sb);
        void* mapped = nullptr;
        if (!memory_for(sb, sbm, MemoryFor::Writing, &mapped)) {
            vkDestroyBuffer(vk, sb, nullptr);
            cleanup();
            return false;
        }
        auto* to = static_cast<uint32_t*>(mapped);
        for (size_t i = 0, dots = static_cast<size_t>(src_width) * src_height; i < dots; ++i)
            to[i] = glm::packF3x9_E1x5(glm::clamp(glm::vec3(rgba_data[i * 4], rgba_data[i * 4 + 1], rgba_data[i * 4 + 2]), 0.0f, 65408.0f));

        run_one_time_command(device_, [&](VkCommandBuffer cmd) {
            VkImageMemoryBarrier b{};
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.image = src_image;
            b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            b.subresourceRange.levelCount = 1;
            b.subresourceRange.layerCount = 1;
            b.srcAccessMask = 0;
            b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &b);
            VkBufferImageCopy r{};
            r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            r.imageSubresource.layerCount = 1;
            r.imageExtent = { static_cast<uint32_t>(src_width),
                              static_cast<uint32_t>(src_height), 1 };
            vkCmdCopyBufferToImage(cmd, sb, src_image,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
            b.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &b);
        });
        vkDestroyBuffer(vk, sb, nullptr);
        give_back(sbm);
    }

    // -- compute pipeline for the projection --
    VkSamplerCreateInfo si{};
    si.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter    = VK_FILTER_LINEAR;
    si.minFilter    = VK_FILTER_LINEAR;
    si.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;        // wrap horizontally
    si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; // clamp at poles
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(vk, &si, nullptr, &src_sampler) != VK_SUCCESS) { cleanup(); return false; }

    std::array<VkDescriptorSetLayoutBinding, 2> b{};
    b[0].binding         = 0;
    b[0].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b[0].descriptorCount = 1;
    b[0].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    b[1].binding         = 1;
    b[1].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    b[1].descriptorCount = 1;
    b[1].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 2;
    li.pBindings    = b.data();
    if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &dsl) != VK_SUCCESS) { cleanup(); return false; }

    VkPushConstantRange pr{};
    pr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pr.size       = sizeof(int32_t) * 4;
    VkPipelineLayoutCreateInfo pli{};
    pli.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount         = 1;
    pli.pSetLayouts            = &dsl;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges    = &pr;
    if (vkCreatePipelineLayout(vk, &pli, nullptr, &pl) != VK_SUCCESS) { cleanup(); return false; }

    VkShaderModuleCreateInfo smi{};
    smi.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smi.codeSize = kEquirectToCubemapSpv_size;
    smi.pCode    = kEquirectToCubemapSpv;
    VkShaderModule sm = VK_NULL_HANDLE;
    if (vkCreateShaderModule(vk, &smi, nullptr, &sm) != VK_SUCCESS) { cleanup(); return false; }
    VkComputePipelineCreateInfo cpi{};
    cpi.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpi.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = sm;
    cpi.stage.pName  = "main";
    cpi.layout       = pl;
    VkResult pres = vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &cpi, nullptr, &pipe);
    vkDestroyShaderModule(vk, sm, nullptr);
    if (pres != VK_SUCCESS) { cleanup(); return false; }

    std::array<VkDescriptorPoolSize, 2> ps{};
    ps[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    ps[0].descriptorCount = 1;
    ps[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    ps[1].descriptorCount = 1;
    VkDescriptorPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets       = 1;
    pi.poolSizeCount = static_cast<uint32_t>(ps.size());
    pi.pPoolSizes    = ps.data();
    if (vkCreateDescriptorPool(vk, &pi, nullptr, &pool) != VK_SUCCESS) { cleanup(); return false; }
    VkDescriptorSetAllocateInfo dai{};
    dai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dai.descriptorPool     = pool;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts        = &dsl;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(vk, &dai, &set) != VK_SUCCESS) { cleanup(); return false; }

    // Storage-image view of the cubemap.
    VkImageViewCreateInfo wvi{};
    wvi.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    wvi.image            = source_image_;
    wvi.viewType         = VK_IMAGE_VIEW_TYPE_CUBE;
    wvi.format           = kCubemapFormat;
    wvi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    wvi.subresourceRange.levelCount = 1;
    wvi.subresourceRange.layerCount = 6;
    if (vkCreateImageView(vk, &wvi, nullptr, &writable_cube_view) != VK_SUCCESS) { cleanup(); return false; }

    VkDescriptorImageInfo s_info{};
    s_info.sampler     = src_sampler;
    s_info.imageView   = src_view;
    s_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo d_info{};
    d_info.imageView   = writable_cube_view;
    d_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    std::array<VkWriteDescriptorSet, 2> ws{};
    ws[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; ws[0].dstSet = set;
    ws[0].dstBinding = 0; ws[0].descriptorCount = 1;
    ws[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; ws[0].pImageInfo = &s_info;
    ws[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; ws[1].dstSet = set;
    ws[1].dstBinding = 1; ws[1].descriptorCount = 1;
    ws[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; ws[1].pImageInfo = &d_info;
    vkUpdateDescriptorSets(vk, 2, ws.data(), 0, nullptr);

    // -- dispatch once per face --
    run_one_time_command(device_, [&](VkCommandBuffer cmd) {
        VkImageMemoryBarrier ib{};
        ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.image = source_image_;
        ib.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ib.subresourceRange.levelCount = 1;
        ib.subresourceRange.layerCount = 6;
        ib.srcAccessMask = 0;
        ib.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &ib);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                                pl, 0, 1, &set, 0, nullptr);
        const uint32_t groups = (kFace + 7) / 8;
        const int32_t  looks  = std::clamp((src_width / 4 + static_cast<int>(kFace) - 1) / static_cast<int>(kFace), 1, 8);
        for (int32_t face = 0; face < 6; ++face) {
            int32_t pc[4] = {
                static_cast<int32_t>(kFace),
                static_cast<int32_t>(kFace),
                face,
                looks
            };
            vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT,
                               0, sizeof(pc), pc);
            vkCmdDispatch(cmd, groups, groups, 1);
        }

        // Its second level, a quarter of the dots: what the light is baked from.
        ib.oldLayout     = VK_IMAGE_LAYOUT_GENERAL;
        ib.newLayout     = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        ib.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        ib.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        VkImageMemoryBarrier half = ib;
        half.oldLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
        half.newLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        half.srcAccessMask = 0;
        half.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        half.subresourceRange.baseMipLevel = 1;
        const VkImageMemoryBarrier both[2] = {ib, half};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, both);
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 6};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 6};
        blit.srcOffsets[1]  = {static_cast<int32_t>(kFace), static_cast<int32_t>(kFace), 1};
        blit.dstOffsets[1]  = {static_cast<int32_t>(kFace / 2), static_cast<int32_t>(kFace / 2), 1};
        vkCmdBlitImage(cmd, source_image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, source_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        transition_cube(cmd, source_image_, 0, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        0, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        transition_cube(cmd, source_image_, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    });

    ok = finish_sky();
    cleanup();
    return ok;
}

// ---- IBL bake -------------------------------------------------------------

bool VulkanEnvironmentMap::bake_ibl(uint32_t irradiance_size,
                                    uint32_t prefilter_size,
                                    uint32_t prefilter_mips,
                                    uint32_t brdf_lut_size) {
    if (ibl_baked_) return true;
    if (source_image_ == VK_NULL_HANDLE) {
        spdlog::error("VulkanEnvironmentMap::bake_ibl: base cubemap not built");
        return false;
    }
    if (!bake_irradiance(irradiance_size)) return false;
    if (!bake_prefiltered(prefilter_size, prefilter_mips)) return false;
    if (!bake_brdf_lut(brdf_lut_size)) return false;
    destroy_source();      // 60 MB, and nobody needs it any more
    prefilter_mips_ = prefilter_mips;
    ibl_baked_ = true;
    spdlog::info("VulkanEnvironmentMap: IBL baked (irradiance={}^2, prefilter={}^2 x {} mips, brdf_lut={}^2)",
                 irradiance_size, prefilter_size, prefilter_mips, brdf_lut_size);
    return true;
}

bool VulkanEnvironmentMap::bake_irradiance(uint32_t size) {
    GWS_PROFILE_ZONE("env_map.ibl_irradiance");
    VkDevice vk = device_->get_device();
    CubeAlloc img;
    if (!create_cube_storage(device_, size, 1, kCubemapFormat, img)) return false;
    irradiance_image_  = img.image;
    irradiance_memory_ = img.memory;
    irradiance_view_   = create_cube_view(vk, img.image, kCubemapFormat, 0, 1);
    if (irradiance_view_ == VK_NULL_HANDLE) return false;

    auto bindings = cube_in_cube_out_bindings();
    ComputeBake cb;
    if (!cb.build(device_, kIblIrradianceSpv, kIblIrradianceSpv_size,
                  bindings.data(), 2, sizeof(int32_t) * 3, 1)) {
        cb.destroy(vk); return false;
    }
    VkDescriptorSet set = cb.allocate(vk);
    VkDescriptorImageInfo src_info{};
    src_info.sampler     = sampler_;
    src_info.imageView   = source_light_;
    src_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo dst_info{};
    dst_info.imageView   = irradiance_view_;
    dst_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    std::array<VkWriteDescriptorSet, 2> ws{};
    ws[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; ws[0].dstSet = set;
    ws[0].dstBinding = 0; ws[0].descriptorCount = 1;
    ws[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; ws[0].pImageInfo = &src_info;
    ws[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; ws[1].dstSet = set;
    ws[1].dstBinding = 1; ws[1].descriptorCount = 1;
    ws[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; ws[1].pImageInfo = &dst_info;
    vkUpdateDescriptorSets(vk, 2, ws.data(), 0, nullptr);

    run_one_time_command(device_, [&](VkCommandBuffer cmd) {
        transition_cube(cmd, irradiance_image_, 0, 1,
                        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                        0, VK_ACCESS_SHADER_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cb.pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                                cb.pl, 0, 1, &set, 0, nullptr);
        const uint32_t groups = (size + 7) / 8;
        for (int32_t face = 0; face < 6; ++face) {
            int32_t pc[3] = {
                static_cast<int32_t>(size),
                static_cast<int32_t>(size),
                face
            };
            vkCmdPushConstants(cmd, cb.pl, VK_SHADER_STAGE_COMPUTE_BIT,
                               0, sizeof(pc), pc);
            vkCmdDispatch(cmd, groups, groups, 1);
        }
        transition_cube(cmd, irradiance_image_, 0, 1,
                        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    });
    cb.destroy(vk);
    return true;
}

bool VulkanEnvironmentMap::bake_prefiltered(uint32_t size, uint32_t mips) {
    GWS_PROFILE_ZONE("env_map.ibl_prefilter");
    VkDevice vk = device_->get_device();
    CubeAlloc img;
    if (!create_cube_storage(device_, size, mips, kCubemapFormat, img)) return false;
    prefiltered_image_  = img.image;
    prefiltered_memory_ = img.memory;
    prefiltered_view_   = create_cube_view(vk, img.image, kCubemapFormat, 0, mips);
    if (prefiltered_view_ == VK_NULL_HANDLE) return false;

    // Per-mip writable views (each compute dispatch writes one mip layer).
    std::vector<VkImageView> mip_views(mips, VK_NULL_HANDLE);
    for (uint32_t m = 0; m < mips; ++m) {
        mip_views[m] = create_cube_view(vk, img.image, kCubemapFormat, m, 1);
    }

    auto bindings = cube_in_cube_out_bindings();
    ComputeBake cb;
    if (!cb.build(device_, kIblPrefilterEnvSpv, kIblPrefilterEnvSpv_size,
                  bindings.data(), 2, sizeof(int32_t) * 3 + sizeof(float), mips)) {
        for (auto v : mip_views) if (v != VK_NULL_HANDLE) vkDestroyImageView(vk, v, nullptr);
        cb.destroy(vk); return false;
    }

    std::vector<VkDescriptorSet> sets(mips, VK_NULL_HANDLE);
    for (uint32_t m = 0; m < mips; ++m) {
        sets[m] = cb.allocate(vk);
        VkDescriptorImageInfo src_info{};
        src_info.sampler     = sampler_;
        src_info.imageView   = source_light_;
        src_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkDescriptorImageInfo dst_info{};
        dst_info.imageView   = mip_views[m];
        dst_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        std::array<VkWriteDescriptorSet, 2> ws{};
        ws[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; ws[0].dstSet = sets[m];
        ws[0].dstBinding = 0; ws[0].descriptorCount = 1;
        ws[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; ws[0].pImageInfo = &src_info;
        ws[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; ws[1].dstSet = sets[m];
        ws[1].dstBinding = 1; ws[1].descriptorCount = 1;
        ws[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; ws[1].pImageInfo = &dst_info;
        vkUpdateDescriptorSets(vk, 2, ws.data(), 0, nullptr);
    }

    run_one_time_command(device_, [&](VkCommandBuffer cmd) {
        transition_cube(cmd, prefiltered_image_, 0, mips,
                        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                        0, VK_ACCESS_SHADER_WRITE_BIT,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cb.pipe);
        for (uint32_t m = 0; m < mips; ++m) {
            const uint32_t mip_size = std::max(1u, size >> m);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                                    cb.pl, 0, 1, &sets[m], 0, nullptr);
            const float roughness = (mips > 1) ? float(m) / float(mips - 1) : 0.0f;
            const uint32_t groups = (mip_size + 7) / 8;
            for (int32_t face = 0; face < 6; ++face) {
                struct PC {
                    int32_t w, h, face_idx;
                    float roughness;
                } pc;
                pc.w = static_cast<int32_t>(mip_size);
                pc.h = static_cast<int32_t>(mip_size);
                pc.face_idx = face;
                pc.roughness = roughness;
                vkCmdPushConstants(cmd, cb.pl, VK_SHADER_STAGE_COMPUTE_BIT,
                                   0, sizeof(pc), &pc);
                vkCmdDispatch(cmd, groups, groups, 1);
            }
        }
        transition_cube(cmd, prefiltered_image_, 0, mips,
                        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    });
    for (auto v : mip_views) if (v != VK_NULL_HANDLE) vkDestroyImageView(vk, v, nullptr);
    cb.destroy(vk);
    return true;
}

bool VulkanEnvironmentMap::bake_brdf_lut(uint32_t size) {
    GWS_PROFILE_ZONE("env_map.ibl_brdf_lut");
    VkDevice vk = device_->get_device();

    // 2D image, R16G16B16A16_SFLOAT, storage + sampled.
    VkImageCreateInfo ii{};
    ii.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType     = VK_IMAGE_TYPE_2D;
    ii.format        = VK_FORMAT_R16G16B16A16_SFLOAT;   // x, y split sum; z sheen albedo (0.9.2)
    ii.extent        = { size, size, 1 };
    ii.mipLevels     = 1;
    ii.arrayLayers   = 1;
    ii.samples       = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ii.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    ii.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &brdf_lut_image_) != VK_SUCCESS) return false;
    if (!memory_for(brdf_lut_image_, brdf_lut_memory_)) return false;

    VkImageViewCreateInfo vi{};
    vi.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image            = brdf_lut_image_;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = VK_FORMAT_R16G16B16A16_SFLOAT;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    if (vkCreateImageView(vk, &vi, nullptr, &brdf_lut_view_) != VK_SUCCESS) return false;

    // Linear-clamp sampler for the LUT.
    VkSamplerCreateInfo si{};
    si.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter    = VK_FILTER_LINEAR;
    si.minFilter    = VK_FILTER_LINEAR;
    si.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(vk, &si, nullptr, &brdf_lut_sampler_) != VK_SUCCESS) return false;

    // Compute pipeline — only 1 storage-image binding.
    VkDescriptorSetLayoutBinding lb{};
    lb.binding         = 0;
    lb.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    lb.descriptorCount = 1;
    lb.stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    ComputeBake cb;
    if (!cb.build(device_, kIblBrdfLutSpv, kIblBrdfLutSpv_size,
                  &lb, 1, sizeof(int32_t) * 2, 1)) {
        cb.destroy(vk); return false;
    }
    VkDescriptorSet set = cb.allocate(vk);
    VkDescriptorImageInfo dst_info{};
    dst_info.imageView   = brdf_lut_view_;
    dst_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet w{};
    w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet          = set;
    w.dstBinding      = 0;
    w.descriptorCount = 1;
    w.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w.pImageInfo      = &dst_info;
    vkUpdateDescriptorSets(vk, 1, &w, 0, nullptr);

    run_one_time_command(device_, [&](VkCommandBuffer cmd) {
        VkImageMemoryBarrier b{};
        b.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout                   = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout                   = VK_IMAGE_LAYOUT_GENERAL;
        b.image                       = brdf_lut_image_;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange.levelCount = 1;
        b.subresourceRange.layerCount = 1;
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cb.pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                                cb.pl, 0, 1, &set, 0, nullptr);
        int32_t pc[2] = { static_cast<int32_t>(size), static_cast<int32_t>(size) };
        vkCmdPushConstants(cmd, cb.pl, VK_SHADER_STAGE_COMPUTE_BIT,
                           0, sizeof(pc), pc);
        const uint32_t groups = (size + 7) / 8;
        vkCmdDispatch(cmd, groups, groups, 1);
        b.oldLayout     = VK_IMAGE_LAYOUT_GENERAL;
        b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
    });
    cb.destroy(vk);
    return true;
}

} // namespace gws::renderer::gpu
