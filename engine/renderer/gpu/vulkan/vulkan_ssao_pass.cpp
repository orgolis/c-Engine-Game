/**
 * @file vulkan_ssao_pass.cpp
 * @brief Implementation of the SSAO compute pass.
 */

#include "vulkan_ssao_pass.h"
#include "drawn_part.h"
#include "vulkan_device.h"
#include "vulkan_g_buffer.h"
#include "ssao_spirv.h"
#include "ssao_blur_spirv.h"
#include "ssao_rt_spirv.h"
#include "ao_techniques_spirv.h" // HBAO / HDAO / GTAO
#include "gpu_zones.h"

#include <spdlog/spdlog.h>
#include <array>
#include <cstring>
#include <cstdint>
#include <optional>
#include <string>
#include "profiler/profiler.h"

namespace gws::renderer::gpu {

namespace {
constexpr VkFormat kOcclusionFormat = VK_FORMAT_R8_UNORM;

// Zone names carry the technique, because which one is running is not
// otherwise visible in a profile -- and the technique is chosen in code, not
// by any setting the user can see.
const char* technique_name(AoTechnique t) {
    switch (t) {
        case AoTechnique::SSAO: return "SSAO";
        case AoTechnique::HBAO: return "HBAO";
        case AoTechnique::HDAO: return "HDAO";
        case AoTechnique::GTAO: return "GTAO";
        case AoTechnique::VXAO: return "VXAO";
        case AoTechnique::RT:   return "RT";
    }
    return "Unknown";
}
}

std::unique_ptr<VulkanSsaoPass> VulkanSsaoPass::create(VulkanDevice* device,
                                                        VulkanGBuffer* g_buffer,
                                                        uint32_t width,
                                                        uint32_t height,
                                                        bool use_rt) {
    GWS_PROFILE_ZONE("VulkanSsaoPass::create");
    if (device == nullptr || g_buffer == nullptr || width == 0 || height == 0) {
        spdlog::error("VulkanSsaoPass::create: bad args");
        return nullptr;
    }
    auto pass = std::unique_ptr<VulkanSsaoPass>(new VulkanSsaoPass());
    pass->rt_available_ = device->has_ray_tracing();
    // Default to GTAO: an ANALYTIC (horizon-based) AO that is smooth by
    // construction — no Monte-Carlo ray noise, no temporal accumulation, no
    // flowing, and cheaper than ray-traced AO. RT AO is inherently grainy
    // without a full denoiser, so it's opt-in via set_technique() only.
    (void)use_rt;
    pass->technique_ = AoTechnique::GTAO;
    if (!pass->initialize(device, g_buffer, width, height)) {
        return nullptr;
    }
    spdlog::info("VulkanSsaoPass created ({}x{}, technique={})", width, height,
                 static_cast<int>(pass->technique_));
    return pass;
}

VulkanSsaoPass::~VulkanSsaoPass() { destroy(); }

void VulkanSsaoPass::destroy() {
    if (device_ == nullptr) return;
    VkDevice vk = device_->get_device();
    if (blur_pipeline_ != VK_NULL_HANDLE) { vkDestroyPipeline(vk, blur_pipeline_, nullptr); blur_pipeline_ = VK_NULL_HANDLE; }
    if (blur_layout_   != VK_NULL_HANDLE) { vkDestroyPipelineLayout(vk, blur_layout_, nullptr); blur_layout_ = VK_NULL_HANDLE; }
    if (blur_pool_     != VK_NULL_HANDLE) { vkDestroyDescriptorPool(vk, blur_pool_, nullptr); blur_pool_ = VK_NULL_HANDLE; blur_set_ = VK_NULL_HANDLE; }
    if (blur_dsl_      != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(vk, blur_dsl_, nullptr); blur_dsl_ = VK_NULL_HANDLE; }
    if (pipeline_  != VK_NULL_HANDLE) { vkDestroyPipeline(vk, pipeline_, nullptr); pipeline_ = VK_NULL_HANDLE; }
    if (layout_    != VK_NULL_HANDLE) { vkDestroyPipelineLayout(vk, layout_, nullptr); layout_ = VK_NULL_HANDLE; }
    if (pool_      != VK_NULL_HANDLE) { vkDestroyDescriptorPool(vk, pool_, nullptr); pool_ = VK_NULL_HANDLE; set_ = VK_NULL_HANDLE; }
    if (dsl_       != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(vk, dsl_, nullptr); dsl_ = VK_NULL_HANDLE; }
    if (sampler_   != VK_NULL_HANDLE) { vkDestroySampler(vk, sampler_, nullptr); sampler_ = VK_NULL_HANDLE; }
    if (gbuffer_sampler_ != VK_NULL_HANDLE) { vkDestroySampler(vk, gbuffer_sampler_, nullptr); gbuffer_sampler_ = VK_NULL_HANDLE; }
    if (rt_params_        != VK_NULL_HANDLE) { vkDestroyBuffer(vk, rt_params_, nullptr); rt_params_ = VK_NULL_HANDLE; }
    if (rt_params_memory_ != VK_NULL_HANDLE) { vkFreeMemory(vk, rt_params_memory_, nullptr); rt_params_memory_ = VK_NULL_HANDLE; }
    destroy_output_image();
    device_ = nullptr;
}

void VulkanSsaoPass::destroy_output_image() {
    if (device_ == nullptr) return;
    VkDevice vk = device_->get_device();
    if (output_view_   != VK_NULL_HANDLE) { vkDestroyImageView(vk, output_view_, nullptr); output_view_ = VK_NULL_HANDLE; }
    if (output_image_  != VK_NULL_HANDLE) { vkDestroyImage(vk, output_image_, nullptr); output_image_ = VK_NULL_HANDLE; }
    if (output_memory_ != VK_NULL_HANDLE) { vkFreeMemory(vk, output_memory_, nullptr); output_memory_ = VK_NULL_HANDLE; }
    if (blurred_view_   != VK_NULL_HANDLE) { vkDestroyImageView(vk, blurred_view_, nullptr); blurred_view_ = VK_NULL_HANDLE; }
    if (blurred_image_  != VK_NULL_HANDLE) { vkDestroyImage(vk, blurred_image_, nullptr); blurred_image_ = VK_NULL_HANDLE; }
    if (blurred_memory_ != VK_NULL_HANDLE) { vkFreeMemory(vk, blurred_memory_, nullptr); blurred_memory_ = VK_NULL_HANDLE; }
    if (history_view_   != VK_NULL_HANDLE) { vkDestroyImageView(vk, history_view_, nullptr); history_view_ = VK_NULL_HANDLE; }
    if (history_image_  != VK_NULL_HANDLE) { vkDestroyImage(vk, history_image_, nullptr); history_image_ = VK_NULL_HANDLE; }
    if (history_memory_ != VK_NULL_HANDLE) { vkFreeMemory(vk, history_memory_, nullptr); history_memory_ = VK_NULL_HANDLE; }
}

bool VulkanSsaoPass::initialize(VulkanDevice* device, VulkanGBuffer* g_buffer,
                                 uint32_t width, uint32_t height) {
    device_   = device;
    g_buffer_ = g_buffer;
    full_w_   = width;
    full_h_   = height;
    fit_size();

    // Sampler for reading G-Buffer inputs.
    {
        VkSamplerCreateInfo si{};
        si.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        si.magFilter    = VK_FILTER_NEAREST;
        si.minFilter    = VK_FILTER_NEAREST;
        si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(device_->get_device(), &si, nullptr, &gbuffer_sampler_) != VK_SUCCESS) return false;
    }
    // Sampler for downstream lighting pass reading our occlusion.
    {
        VkSamplerCreateInfo si{};
        si.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        si.magFilter    = VK_FILTER_LINEAR;
        si.minFilter    = VK_FILTER_LINEAR;
        si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(device_->get_device(), &si, nullptr, &sampler_) != VK_SUCCESS) return false;
    }

    if (!create_output_image()) return false;
    {
        // RT AO parameter UBO (see the header). Tiny and created once.
        VkDevice vk = device_->get_device();
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size        = 3 * sizeof(glm::mat4) + sizeof(glm::vec4);
        bi.usage       = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(vk, &bi, nullptr, &rt_params_) != VK_SUCCESS) return false;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(vk, rt_params_, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize  = req.size;
        ai.memoryTypeIndex = device_->find_memory_type(req.memoryTypeBits,
                                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vkAllocateMemory(vk, &ai, nullptr, &rt_params_memory_) != VK_SUCCESS) return false;
        vkBindBufferMemory(vk, rt_params_, rt_params_memory_, 0);
    }
    if (!build_compute_for_technique()) return false;
    if (!create_blur_pipeline()) return false;
    if (!create_blur_descriptor_resources()) return false;
    write_blur_descriptor_set();
    return true;
}

bool VulkanSsaoPass::build_compute_for_technique() {
    if (!create_pipeline())             return false;
    if (!create_descriptor_resources()) return false;
    write_descriptor_set();
    // A previously-bound TLAS must be re-written into the fresh descriptor
    // set when we (re)build into RT mode.
    if (technique_ == AoTechnique::RT && tlas_ != VK_NULL_HANDLE) {
        VkAccelerationStructureKHR t = tlas_;
        tlas_ = VK_NULL_HANDLE; // force set_tlas to perform the write
        set_tlas(t, tlas_gen_);
    }
    return true;
}

void VulkanSsaoPass::destroy_compute_resources() {
    VkDevice vk = device_->get_device();
    if (pipeline_ != VK_NULL_HANDLE) { vkDestroyPipeline(vk, pipeline_, nullptr); pipeline_ = VK_NULL_HANDLE; }
    if (layout_   != VK_NULL_HANDLE) { vkDestroyPipelineLayout(vk, layout_, nullptr); layout_ = VK_NULL_HANDLE; }
    if (pool_     != VK_NULL_HANDLE) { vkDestroyDescriptorPool(vk, pool_, nullptr); pool_ = VK_NULL_HANDLE; set_ = VK_NULL_HANDLE; }
    if (dsl_      != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(vk, dsl_, nullptr); dsl_ = VK_NULL_HANDLE; }
}

void VulkanSsaoPass::set_technique(AoTechnique t) {
    // Resolve unavailable techniques to a sensible fallback.
    if (t == AoTechnique::RT && !rt_available_) t = AoTechnique::SSAO;
    if (t == technique_) return;
    vkDeviceWaitIdle(device_->get_device());
    technique_ = t;
    history_valid_ = false;   // technique change → AO history no longer valid
    // Into or out of RT the image's size changes (0.9.21): a new image, so the
    // caller hands the new view to the lighting (apply_ao_technique does).
    const uint32_t old_w = width_, old_h = height_;
    fit_size();
    const bool resized = old_w != width_ || old_h != height_;
    if (resized) { destroy_output_image(); create_output_image(); }
    destroy_compute_resources();
    build_compute_for_technique();
    if (resized) write_blur_descriptor_set();
    spdlog::info("SSAO pass: switched to AO technique {}", static_cast<int>(technique_));
}

bool VulkanSsaoPass::create_output_image() {
    VkDevice vk = device_->get_device();
    auto make_r8 = [&](VkImage& img, VkDeviceMemory& mem, VkImageView& view) -> bool {
        VkImageCreateInfo ii{};
        ii.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ii.imageType     = VK_IMAGE_TYPE_2D;
        ii.format        = kOcclusionFormat;
        ii.extent        = { width_, height_, 1 };
        ii.mipLevels     = 1;
        ii.arrayLayers   = 1;
        ii.samples       = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling        = VK_IMAGE_TILING_OPTIMAL;
        // + TRANSFER bits: output is copied into history each frame (RT temporal
        // reprojection accumulation).
        ii.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ii.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
        ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(vk, &ii, nullptr, &img) != VK_SUCCESS) return false;
        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(vk, img, &mr);
        VkMemoryAllocateInfo ai{};
        ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize  = mr.size;
        ai.memoryTypeIndex = device_->find_memory_type(
            mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vkAllocateMemory(vk, &ai, nullptr, &mem) != VK_SUCCESS) return false;
        vkBindImageMemory(vk, img, mem, 0);
        VkImageViewCreateInfo vi{};
        vi.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image            = img;
        vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
        vi.format           = kOcclusionFormat;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vi.subresourceRange.levelCount = 1;
        vi.subresourceRange.layerCount = 1;
        return vkCreateImageView(vk, &vi, nullptr, &view) == VK_SUCCESS;
    };
    if (!make_r8(output_image_,  output_memory_,  output_view_))  return false;
    if (!make_r8(blurred_image_, blurred_memory_, blurred_view_)) return false;
    if (!make_r8(history_image_, history_memory_, history_view_)) return false;
    return true;
}

bool VulkanSsaoPass::create_pipeline() {
    VkDevice vk = device_->get_device();

    std::array<VkDescriptorSetLayoutBinding, 7> b{};
    b[0].binding = 0; b[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b[0].descriptorCount = 1; b[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    b[1].binding = 1; b[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b[1].descriptorCount = 1; b[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    b[2].binding = 2; b[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b[2].descriptorCount = 1; b[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    b[3].binding = 3; b[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    b[3].descriptorCount = 1; b[3].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    b[4].binding = 4; b[4].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    b[4].descriptorCount = 1; b[4].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    b[5].binding = 5; b[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; // RT history
    b[5].descriptorCount = 1; b[5].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    b[6].binding = 6; b[6].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;          // RT matrices
    b[6].descriptorCount = 1; b[6].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = (technique_ == AoTechnique::RT) ? 7u : 4u;   // RT adds accel(4) + history(5) + UBO(6)
    li.pBindings    = b.data();
    if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &dsl_) != VK_SUCCESS) return false;

    // Push constants: screen-space techniques use 1 mat4 + scalars = 96B. RT
    // keeps only its scalars here (32B); its matrices are in the binding-6 UBO
    // -- as push constants they were 156B, over the 128B Vulkan guarantees.
    VkPushConstantRange pr{};
    pr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pr.size       = (technique_ == AoTechnique::RT) ? 32u : 96u;
    VkPipelineLayoutCreateInfo pli{};
    pli.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount         = 1;
    pli.pSetLayouts            = &dsl_;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges    = &pr;
    if (vkCreatePipelineLayout(vk, &pli, nullptr, &layout_) != VK_SUCCESS) return false;

    VkShaderModuleCreateInfo smi{};
    smi.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    // Select the compute shader for the active technique. VXAO has no
    // screen-space shader here (handled by the voxel pass in Stage 2); it
    // falls back to SSAO until then.
    switch (technique_) {
        case AoTechnique::HBAO: smi.codeSize = kHbaoSpv_size;    smi.pCode = kHbaoSpv;    break;
        case AoTechnique::HDAO: smi.codeSize = kHdaoSpv_size;    smi.pCode = kHdaoSpv;    break;
        case AoTechnique::GTAO: smi.codeSize = kGtaoSpv_size;    smi.pCode = kGtaoSpv;    break;
        case AoTechnique::RT:   smi.codeSize = kSsaoRtSpv_size;  smi.pCode = kSsaoRtSpv;  break;
        case AoTechnique::SSAO:
        case AoTechnique::VXAO:
        default:                smi.codeSize = kSsaoSpv_size;    smi.pCode = kSsaoSpv;    break;
    }
    VkShaderModule sm = VK_NULL_HANDLE;
    if (vkCreateShaderModule(vk, &smi, nullptr, &sm) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo cpi{};
    cpi.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpi.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = sm;
    cpi.stage.pName  = "main";
    cpi.layout       = layout_;
    VkResult r = vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &cpi, nullptr, &pipeline_);
    vkDestroyShaderModule(vk, sm, nullptr);
    return r == VK_SUCCESS;
}

bool VulkanSsaoPass::create_descriptor_resources() {
    VkDevice vk = device_->get_device();
    std::array<VkDescriptorPoolSize, 4> ps{};
    // RT mode has a 4th combined sampler (binding 5 = reprojection history).
    ps[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    ps[0].descriptorCount = (technique_ == AoTechnique::RT) ? 4u : 3u;
    ps[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;              ps[1].descriptorCount = 1;
    ps[2].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR; ps[2].descriptorCount = 1;
    ps[3].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;             ps[3].descriptorCount = 1;
    VkDescriptorPoolCreateInfo pi{};
    pi.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets       = 1;
    pi.poolSizeCount = (technique_ == AoTechnique::RT) ? 4u : 2u;
    pi.pPoolSizes    = ps.data();
    if (vkCreateDescriptorPool(vk, &pi, nullptr, &pool_) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo dai{};
    dai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dai.descriptorPool     = pool_;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts        = &dsl_;
    return vkAllocateDescriptorSets(vk, &dai, &set_) == VK_SUCCESS;
}

void VulkanSsaoPass::write_descriptor_set() {
    if (set_ == VK_NULL_HANDLE || g_buffer_ == nullptr) return;
    VkDevice vk = device_->get_device();

    std::array<VkDescriptorImageInfo, 5> infos{};
    infos[0].sampler     = gbuffer_sampler_;
    infos[0].imageView   = g_buffer_->get_depth_view();   // unused since F5 (positions come from depth); bound to depth until the binding is retired
    infos[0].imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    infos[1].sampler     = gbuffer_sampler_;
    infos[1].imageView   = g_buffer_->get_normal_view();
    infos[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    infos[2].sampler     = gbuffer_sampler_;
    infos[2].imageView   = g_buffer_->get_depth_view();
    infos[2].imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    infos[3].imageView   = output_view_;
    infos[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    infos[4].sampler     = sampler_;             // RT reprojection history
    infos[4].imageView   = history_view_;
    infos[4].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

    std::array<VkWriteDescriptorSet, 6> ws{};
    VkDescriptorBufferInfo rt_bi{rt_params_, 0, VK_WHOLE_SIZE};
    for (uint32_t i = 0; i < 3; ++i) {
        ws[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        ws[i].dstSet          = set_;
        ws[i].dstBinding      = i;
        ws[i].descriptorCount = 1;
        ws[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        ws[i].pImageInfo      = &infos[i];
    }
    ws[3].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    ws[3].dstSet          = set_;
    ws[3].dstBinding      = 3;
    ws[3].descriptorCount = 1;
    ws[3].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    ws[3].pImageInfo      = &infos[3];
    uint32_t write_count = 4;
    if (technique_ == AoTechnique::RT) {     // binding 5 only exists in RT layout
        ws[4].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        ws[4].dstSet          = set_;
        ws[4].dstBinding      = 5;
        ws[4].descriptorCount = 1;
        ws[4].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        ws[4].pImageInfo      = &infos[4];
        ws[5].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        ws[5].dstSet          = set_;
        ws[5].dstBinding      = 6;
        ws[5].descriptorCount = 1;
        ws[5].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        ws[5].pBufferInfo     = &rt_bi;
        write_count = 6;
    }
    vkUpdateDescriptorSets(vk, write_count, ws.data(), 0, nullptr);
}

void VulkanSsaoPass::set_tlas(VkAccelerationStructureKHR tlas, uint64_t generation) {
    if (technique_ != AoTechnique::RT) return;
    if ((tlas == tlas_ && generation == tlas_gen_) || tlas == VK_NULL_HANDLE) { tlas_ = tlas; tlas_gen_ = generation; return; }
    tlas_ = tlas;
    tlas_gen_ = generation;
    VkWriteDescriptorSetAccelerationStructureKHR as_write{};
    as_write.sType                      = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    as_write.accelerationStructureCount = 1;
    as_write.pAccelerationStructures    = &tlas_;
    VkWriteDescriptorSet w{};
    w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.pNext           = &as_write;
    w.dstSet          = set_;
    w.dstBinding      = 4;
    w.descriptorCount = 1;
    w.descriptorType  = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    vkUpdateDescriptorSets(device_->get_device(), 1, &w, 0, nullptr);
}

bool VulkanSsaoPass::create_blur_pipeline() {
    VkDevice vk = device_->get_device();
    // Bindings: 0 raw SSAO, 1 normal, 2 depth, 3 storage image (blurred out).
    std::array<VkDescriptorSetLayoutBinding, 4> b{};
    for (uint32_t i = 0; i < 3; ++i) {
        b[i].binding         = i;
        b[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[i].descriptorCount = 1;
        b[i].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    b[3].binding         = 3;
    b[3].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    b[3].descriptorCount = 1;
    b[3].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = static_cast<uint32_t>(b.size());
    li.pBindings    = b.data();
    if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &blur_dsl_) != VK_SUCCESS) return false;

    // Push constants: ivec2 + 4 floats + 1 int = 32 bytes.
    VkPushConstantRange pr{};
    pr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pr.size       = 32;
    VkPipelineLayoutCreateInfo pli{};
    pli.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount         = 1;
    pli.pSetLayouts            = &blur_dsl_;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges    = &pr;
    if (vkCreatePipelineLayout(vk, &pli, nullptr, &blur_layout_) != VK_SUCCESS) return false;

    VkShaderModuleCreateInfo smi{};
    smi.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smi.codeSize = kSsaoBlurSpv_size;
    smi.pCode    = kSsaoBlurSpv;
    VkShaderModule sm = VK_NULL_HANDLE;
    if (vkCreateShaderModule(vk, &smi, nullptr, &sm) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo cpi{};
    cpi.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpi.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = sm;
    cpi.stage.pName  = "main";
    cpi.layout       = blur_layout_;
    VkResult r = vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &cpi, nullptr, &blur_pipeline_);
    vkDestroyShaderModule(vk, sm, nullptr);
    return r == VK_SUCCESS;
}

bool VulkanSsaoPass::create_blur_descriptor_resources() {
    VkDevice vk = device_->get_device();
    std::array<VkDescriptorPoolSize, 2> ps{};
    ps[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; ps[0].descriptorCount = 3;
    ps[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;          ps[1].descriptorCount = 1;
    VkDescriptorPoolCreateInfo pi{};
    pi.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets       = 1;
    pi.poolSizeCount = static_cast<uint32_t>(ps.size());
    pi.pPoolSizes    = ps.data();
    if (vkCreateDescriptorPool(vk, &pi, nullptr, &blur_pool_) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo dai{};
    dai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dai.descriptorPool     = blur_pool_;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts        = &blur_dsl_;
    return vkAllocateDescriptorSets(vk, &dai, &blur_set_) == VK_SUCCESS;
}

void VulkanSsaoPass::write_blur_descriptor_set() {
    if (blur_set_ == VK_NULL_HANDLE || g_buffer_ == nullptr) return;
    VkDevice vk = device_->get_device();

    std::array<VkDescriptorImageInfo, 4> infos{};
    infos[0].sampler     = sampler_;
    infos[0].imageView   = output_view_; // raw SSAO output
    infos[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    infos[1].sampler     = gbuffer_sampler_;
    infos[1].imageView   = g_buffer_->get_normal_view();
    infos[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    infos[2].sampler     = gbuffer_sampler_;
    infos[2].imageView   = g_buffer_->get_depth_view();
    infos[2].imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    infos[3].imageView   = blurred_view_;
    infos[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

    std::array<VkWriteDescriptorSet, 4> ws{};
    for (uint32_t i = 0; i < 3; ++i) {
        ws[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        ws[i].dstSet          = blur_set_;
        ws[i].dstBinding      = i;
        ws[i].descriptorCount = 1;
        ws[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        ws[i].pImageInfo      = &infos[i];
    }
    ws[3].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    ws[3].dstSet          = blur_set_;
    ws[3].dstBinding      = 3;
    ws[3].descriptorCount = 1;
    ws[3].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    ws[3].pImageInfo      = &infos[3];
    vkUpdateDescriptorSets(vk, static_cast<uint32_t>(ws.size()), ws.data(), 0, nullptr);
}

void VulkanSsaoPass::resize(uint32_t width, uint32_t height) {
    if (width == full_w_ && height == full_h_) return;
    full_w_ = width;
    full_h_ = height;
    fit_size();
    destroy_output_image();
    create_output_image();
    write_descriptor_set();
    write_blur_descriptor_set();
    history_valid_ = false;   // recreated image → no valid AO history
}

void VulkanSsaoPass::execute(VkCommandBuffer cmd,
                              const glm::mat4& view,
                              const glm::mat4& proj,
                              engine::vulkan::GpuZones* zones) {
    if (!enabled_) {
        // When disabled, do nothing — the image holds whatever value it
        // had before. The lighting pass should fall back to its own AO
        // term via descriptor swap or a config flag.
        return;
    }
    if (pipeline_ == VK_NULL_HANDLE || cmd == VK_NULL_HANDLE) return;
    // RT mode: don't dispatch until a TLAS is bound (binding 4 would be an
    // unbound acceleration structure → driver hang).
    if (technique_ == AoTechnique::RT && tlas_ == VK_NULL_HANDLE) return;

    // Temporal accumulation (RT AO): accumulate whenever a valid history exists.
    // The shader reprojects the history by world position (convention-proof), so
    // it keeps converging while the camera MOVES — no static gate.
    const glm::mat4 vp = proj * view;
    const bool accumulate = (technique_ == AoTechnique::RT) && history_valid_;

    // Output is written fresh each frame (history is a separate image) → discard.
    VkImageMemoryBarrier b{};
    b.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout                   = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout                   = VK_IMAGE_LAYOUT_GENERAL;
    b.image                       = output_image_;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    b.srcAccessMask = 0;
    b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &b);

    // First-ever frame: bring history into GENERAL so binding-5's layout is valid
    // (contents unused until history_valid_). Later frames leave it GENERAL.
    if (technique_ == AoTechnique::RT && !history_valid_) {
        VkImageMemoryBarrier hb{};
        hb.sType            = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        hb.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
        hb.newLayout        = VK_IMAGE_LAYOUT_GENERAL;
        hb.image            = history_image_;
        hb.subresourceRange = b.subresourceRange;
        hb.srcAccessMask    = 0;
        hb.dstAccessMask    = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &hb);
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                            layout_, 0, 1, &set_, 0, nullptr);
    // Opened here and closed right after the dispatch, so the zone covers the
    // technique alone -- not the barriers and not the blur.
    std::optional<engine::vulkan::ScopedGpuZone> ao_zone;
    if (zones) ao_zone.emplace(zones, cmd, std::string("AO.") + technique_name(technique_));

    // Per-technique AO radius. RT now relies on temporal accumulation, so a
    // medium radius (6) gives presence + converges smooth. Screen-space
    // techniques want a small/medium world radius.
    float radius_val;
    switch (technique_) {
        case AoTechnique::RT:   radius_val = 6.0f;           break;
        case AoTechnique::HBAO:
        case AoTechnique::HDAO:
        case AoTechnique::GTAO: radius_val = 3.0f;           break;
        default:                radius_val = config_.radius; break;
    }
    const VkExtent2D filled = drawn(width_, height_);
    const int32_t frame_idx = static_cast<int32_t>(frame_counter_ & 0xFFFu); // small for fract()

    if (technique_ == AoTechnique::RT) {
        // RT: current + previous view_proj for convention-proof reprojection,
        // and the current inverse to rebuild world positions from depth (F5).
        // Written into the binding-6 UBO in-line: after the previous frame's
        // reads of it, before this dispatch's.
        const struct { glm::mat4 now, before, back; glm::vec4 share_before; } mats{ vp, prev_view_proj_, glm::inverse(vp), glm::vec4(drawn_part().before, 0.0f, 0.0f) };
        VkMemoryBarrier pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        pre.srcAccessMask = VK_ACCESS_UNIFORM_READ_BIT;
        pre.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 1, &pre, 0, nullptr, 0, nullptr);
        vkCmdUpdateBuffer(cmd, rt_params_, 0, sizeof(mats), &mats);
        VkMemoryBarrier post{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        post.dstAccessMask = VK_ACCESS_UNIFORM_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &post, 0, nullptr, 0, nullptr);
        struct RtPC {
            int32_t output_w, output_h;
            float   radius, bias, intensity;
            int32_t frame, accumulate;
            int32_t pad;
        } pc{};
        static_assert(sizeof(RtPC) == 32, "matches the 32-byte push range");
        pc.output_w   = static_cast<int32_t>(filled.width);
        pc.output_h   = static_cast<int32_t>(filled.height);
        pc.radius     = radius_val;
        pc.bias       = config_.bias;
        pc.intensity  = config_.intensity;
        pc.frame      = frame_idx;
        pc.accumulate = accumulate ? 1 : 0;
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    } else {
        // Screen-space techniques: single (current) view_proj.
        struct PC {
            float   view_proj[16];
            int32_t output_w, output_h;
            float   radius, bias, intensity;
            int32_t frame, accumulate;
        } pc{};
        // proj * view-ROTATION: the shaders reconstruct camera-relative
        // positions from depth with its inverse (F5).
        const glm::mat4 vp_rot = proj * glm::mat4(glm::mat3(view));
        std::memcpy(pc.view_proj, &vp_rot[0][0], sizeof(pc.view_proj));
        pc.output_w   = static_cast<int32_t>(filled.width);
        pc.output_h   = static_cast<int32_t>(filled.height);
        pc.radius     = radius_val;
        pc.bias       = config_.bias;
        pc.intensity  = config_.intensity;
        pc.frame      = frame_idx;
        pc.accumulate = 0;
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    }

    const uint32_t gx = (filled.width + 7) / 8;
    const uint32_t gy = (filled.height + 7) / 8;
    vkCmdDispatch(cmd, gx, gy, 1);
    ao_zone.reset();   // close before the barriers; the blur gets its own zone

    // Transition raw output to SHADER_READ_ONLY so the blur compute can
    // sample it; transition the blurred image to GENERAL for compute write.
    b.image         = output_image_;
    b.oldLayout     = VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &b);

    b.image         = blurred_image_;
    b.oldLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout     = VK_IMAGE_LAYOUT_GENERAL;
    b.srcAccessMask = 0;
    b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &b);

    // Bilateral blur pass.
    if (blur_pipeline_ != VK_NULL_HANDLE) {
        std::optional<engine::vulkan::ScopedGpuZone> blur_zone;
        if (zones) blur_zone.emplace(zones, cmd, "AO.Blur");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, blur_pipeline_);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                                blur_layout_, 0, 1, &blur_set_, 0, nullptr);
        struct BlurPC {
            int32_t output_w, output_h;
            float   depth_sigma;
            float   normal_sigma;
            int32_t radius;
            float   _pad0, _pad1, _pad2;
        } bpc{};
        bpc.output_w     = static_cast<int32_t>(filled.width);
        bpc.output_h     = static_cast<int32_t>(filled.height);
        // The denoise is sized to the NOISE, which is a property of the
        // technique — not a constant.
        //
        // RT AO is stochastic: it needs the wide kernel and loose sigmas, or
        // the grain survives (tight sigmas were preserving it). Every other
        // technique here is analytic. Their only noise is the per-pixel hash
        // rotation, which a 5x5 clears completely.
        //
        // Those RT values were applied to ALL techniques, and the cost of that
        // is not small: this kernel is O(r^2) with three texture fetches per
        // tap, so 7x7 is 49 taps against 5x5's 25 — nearly double — and it ran
        // on the default path, every frame, for every user. Measured on a
        // 2-draw / 734-triangle scene at 1920x1032, AO.Blur cost 14-18 ms
        // against AO.GTAO's 8.8-9.8 ms: the denoise cost roughly twice the AO
        // it was cleaning, to remove noise that technique does not produce.
        const AoBlurParams bp = ao_blur_params_for(technique_);
        bpc.depth_sigma  = bp.depth_sigma;
        bpc.normal_sigma = bp.normal_sigma;
        bpc.radius       = bp.radius;
        vkCmdPushConstants(cmd, blur_layout_, VK_SHADER_STAGE_COMPUTE_BIT,
                           0, sizeof(bpc), &bpc);
        // 16x16 groups: each reads its pixels once into shared memory
        // (ssao_blur.comp), where the technique above dispatches 8x8.
        vkCmdDispatch(cmd, (filled.width + 15) / 16, (filled.height + 15) / 16, 1);
    }

    // Transition blurred to SHADER_READ_ONLY for the lighting pass.
    b.image         = blurred_image_;
    b.oldLayout     = VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &b);

    // RT temporal reprojection: copy this frame's accumulated AO into the
    // history image so next frame can reproject + blend against it.
    if (technique_ == AoTechnique::RT) {
        VkImageMemoryBarrier cb{};
        cb.sType            = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        cb.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

        cb.image         = output_image_;   // SHADER_READ_ONLY (blur read) -> TRANSFER_SRC
        cb.oldLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        cb.newLayout     = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        cb.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        cb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &cb);

        cb.image         = history_image_;  // GENERAL (RT sampled it) -> TRANSFER_DST
        cb.oldLayout     = VK_IMAGE_LAYOUT_GENERAL;
        cb.newLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        cb.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        cb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &cb);

        VkImageCopy region{};
        region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.extent         = { filled.width, filled.height, 1 };
        vkCmdCopyImage(cmd, output_image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       history_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        cb.image         = history_image_;  // TRANSFER_DST -> GENERAL (next frame's RT sample)
        cb.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        cb.newLayout     = VK_IMAGE_LAYOUT_GENERAL;
        cb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        cb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &cb);
    }

    // Advance temporal state: this frame's vp becomes next frame's "previous"
    // (for reprojection), and the history is now valid so we accumulate.
    prev_view_proj_ = vp;
    history_valid_  = true;
    ++frame_counter_;
}

} // namespace gws::renderer::gpu
