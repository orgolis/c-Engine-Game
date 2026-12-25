// ============================================================================
// vulkan_water_waves.cpp -- the sea's waves on the GPU (W5.2). See the header.
// ============================================================================
#include "vulkan_water_waves.h"
#include "vulkan_device.h"
#include "water_fft_spirv.h"

#include <spdlog/spdlog.h>

#include <array>
#include <glm/gtc/packing.hpp>
#include <cstdint>

namespace gws::renderer::gpu {

namespace {
constexpr uint32_t kN = schizo::scene::water::WaveSpectrum::kN;
constexpr uint32_t kLayers = schizo::scene::water::WaveSpectrum::kCascades;

VkShaderModule wave_module(VkDevice dev, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    return vkCreateShaderModule(dev, &ci, nullptr, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}
struct WavePush {
    glm::vec4 a;        // time, choppiness, unit scale, wind direction  (ifft: x = columns)
    glm::vec4 patch_m;  // metres per patch
    glm::vec4 b;        // wind speed, fetch, gamma
};
}  // namespace

bool VulkanWaterWaves::create_image(Image& im, VkFormat format, VkImageUsageFlags usage) {
    VkDevice vk = device_->get_device();
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = format;
    ii.extent = {kN, kN, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = kLayers;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ii, nullptr, &im.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(vk, im.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = device_->find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &im.memory) != VK_SUCCESS) return false;
    vkBindImageMemory(vk, im.image, im.memory, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = im.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vi.format = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, kLayers};
    return vkCreateImageView(vk, &vi, nullptr, &im.view) == VK_SUCCESS;
}

void VulkanWaterWaves::destroy_image(Image& im) {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    if (im.view) vkDestroyImageView(vk, im.view, nullptr);
    if (im.image) vkDestroyImage(vk, im.image, nullptr);
    if (im.memory) vkFreeMemory(vk, im.memory, nullptr);
    im = Image{};
}

bool VulkanWaterWaves::initialize(VulkanDevice* device) {
    device_ = device;
    VkDevice vk = device_->get_device();
    unit_scale_ = spec_.unit_scale();
    const VkImageUsageFlags work = VK_IMAGE_USAGE_STORAGE_BIT;
    const VkImageUsageFlags out = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!create_image(a_, VK_FORMAT_R32G32B32A32_SFLOAT, work) || !create_image(b_, VK_FORMAT_R32G32B32A32_SFLOAT, work) ||
        !create_image(disp_, VK_FORMAT_R16G16B16A16_SFLOAT, out) || !create_image(slope_, VK_FORMAT_R16G16B16A16_SFLOAT, out))
        return false;
    // The read-back ring (Play's surface): host-visible, persistently mapped.
    for (int i = 0; i < kReadback; ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = static_cast<VkDeviceSize>(kN) * kN * kLayers * 8;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(vk, &bi, nullptr, &rb_[i]) != VK_SUCCESS) return false;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(vk, rb_[i], &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = device_->find_memory_type(req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(vk, &ai, nullptr, &rb_mem_[i]) != VK_SUCCESS) return false;
        vkBindBufferMemory(vk, rb_[i], rb_mem_[i], 0);
        void* p = nullptr;
        if (vkMapMemory(vk, rb_mem_[i], 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) return false;
        rb_ptr_[i] = p;
    }
    {   // Tiled: the patches repeat over the water.
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.addressModeU = si.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(vk, &si, nullptr, &sampler_) != VK_SUCCESS) return false;
    }
    std::array<VkDescriptorSetLayoutBinding, 4> b{};
    for (uint32_t i = 0; i < 4; ++i) {
        b[i].binding = i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = static_cast<uint32_t>(b.size());
    li.pBindings = b.data();
    if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &dsl_) != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &ps;
    if (vkCreateDescriptorPool(vk, &pi, nullptr, &pool_) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo sai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    sai.descriptorPool = pool_;
    sai.descriptorSetCount = 1;
    sai.pSetLayouts = &dsl_;
    if (vkAllocateDescriptorSets(vk, &sai, &set_) != VK_SUCCESS) return false;
    const VkImageView views[4] = {a_.view, b_.view, disp_.view, slope_.view};
    std::array<VkDescriptorImageInfo, 4> ii{};
    std::array<VkWriteDescriptorSet, 4> w{};
    for (uint32_t i = 0; i < 4; ++i) {
        ii[i] = {VK_NULL_HANDLE, views[i], VK_IMAGE_LAYOUT_GENERAL};
        w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[i].dstSet = set_;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
        w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        w[i].pImageInfo = &ii[i];
    }
    vkUpdateDescriptorSets(vk, static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(WavePush)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &dsl_;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(vk, &pli, nullptr, &layout_) != VK_SUCCESS) return false;
    auto make = [&](const uint32_t* code, size_t bytes, VkPipeline& out) {
        VkShaderModule m = wave_module(vk, code, bytes);
        if (!m) return false;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = m;
        ci.stage.pName = "main";
        ci.layout = layout_;
        const bool ok = vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &ci, nullptr, &out) == VK_SUCCESS;
        vkDestroyShaderModule(vk, m, nullptr);
        return ok;
    };
    if (!make(kWaterFftSpectrumSpv, kWaterFftSpectrumSpv_size, spectrum_) ||
        !make(kWaterFftIfftSpv, kWaterFftIfftSpv_size, ifft_) ||
        !make(kWaterFftFinalSpv, kWaterFftFinalSpv_size, final_))
        return false;
    spdlog::info("[water] FFT waves: {} patches of {}x{} ({:.0f} / {:.0f} / {:.1f} m), unit scale {:.3g}",
                 kLayers, kN, kN, spec_.patch[0], spec_.patch[1], spec_.patch[2], unit_scale_);
    return true;
}

void VulkanWaterWaves::lay_out(VkCommandBuffer cmd) {
    if (laid_out_ || !disp_.view || !slope_.view) return;
    std::array<VkImageMemoryBarrier, 4> bs{};
    const VkImage images[4] = {a_.image, b_.image, disp_.image, slope_.image};
    for (size_t i = 0; i < bs.size(); ++i) {
        bs[i] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        bs[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        bs[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        bs[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        bs[i].srcQueueFamilyIndex = bs[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bs[i].image = images[i];
        bs[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, kLayers};
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, static_cast<uint32_t>(bs.size()), bs.data());
    laid_out_ = true;
}

void VulkanWaterWaves::update(VkCommandBuffer cmd, float time, const std::function<void(const char*)>& step) {
    if (!spectrum_ || time == last_time_) return;
    last_time_ = time;
    auto next = [&](const char* name) { if (step) step(name); };
    next("spectrum");
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, kLayers};
    auto barrier = [&](VkPipelineStageFlags src, VkAccessFlags sa, VkPipelineStageFlags dst, VkAccessFlags da,
                       std::initializer_list<VkImage> images, VkImageLayout from) {
        std::array<VkImageMemoryBarrier, 4> bs{};
        uint32_t n = 0;
        for (VkImage im : images) {
            VkImageMemoryBarrier& x = bs[n++];
            x = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            x.srcAccessMask = sa;
            x.dstAccessMask = da;
            x.oldLayout = from;
            x.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            x.srcQueueFamilyIndex = x.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            x.image = im;
            x.subresourceRange = range;
        }
        vkCmdPipelineBarrier(cmd, src, dst, 0, 0, nullptr, 0, nullptr, n, bs.data());
    };
    const VkPipelineStageFlags gfx = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    const VkPipelineStageFlags cs = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    if (!laid_out_) {
        lay_out(cmd);
    } else {
        // Last frame's water read the outputs; last frame's run left the work images.
        barrier(gfx | cs | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT, cs,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                {a_.image, b_.image, disp_.image, slope_.image}, VK_IMAGE_LAYOUT_GENERAL);
    }
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
    WavePush p{};
    p.a = glm::vec4(time, 1.0f, unit_scale_, spec_.wind_dir);
    p.patch_m = glm::vec4(spec_.patch[0], spec_.patch[1], spec_.patch[2], 0.0f);
    p.b = glm::vec4(spec_.wind_speed, spec_.fetch, spec_.gamma, 0.0f);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, spectrum_);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(p), &p);
    vkCmdDispatch(cmd, kN / 16, kN / 16, kLayers);
    auto between = [&] {
        barrier(cs, VK_ACCESS_SHADER_WRITE_BIT, cs, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                {a_.image, b_.image}, VK_IMAGE_LAYOUT_GENERAL);
    };
    next("ifft");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ifft_);
    for (int pass = 0; pass < 2; ++pass) {
        between();
        WavePush q{};
        q.a = glm::vec4(static_cast<float>(pass), 0.0f, 0.0f, 0.0f);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(q), &q);
        vkCmdDispatch(cmd, kN, kLayers, 1);
    }
    between();
    next("final");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, final_);
    vkCmdDispatch(cmd, kN / 16, kN / 16, kLayers);
    barrier(cs, VK_ACCESS_SHADER_WRITE_BIT, gfx | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, {disp_.image, slope_.image},
            VK_IMAGE_LAYOUT_GENERAL);
    // The shift, back to the CPU (Play's surface, two frames on) -- only while
    // something reads it (0.9.40).
    const uint64_t asked = asked_.load(std::memory_order_relaxed);
    if (readback_on_ || (asked != ~0ull && runs_ < asked + kKeepRuns)) {
        next("readback");
        const int slot = static_cast<int>(runs_ % kReadback);
        rb_run_[slot] = runs_;
        VkBufferImageCopy c{};
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, kLayers};
        c.imageExtent = {kN, kN, 1};
        vkCmdCopyImageToBuffer(cmd, disp_.image, VK_IMAGE_LAYOUT_GENERAL, rb_[slot], 1, &c);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    ++runs_;
    ready_ = true;
}

bool VulkanWaterWaves::shift_at(const glm::vec2& xz, float size, const glm::vec3& w, glm::vec3& out) const {
    asked_.store(runs_, std::memory_order_relaxed);
    if (runs_ < 3) return false;
    const uint64_t run = runs_ - 3;                                // finished: two frames in flight
    const int slot = static_cast<int>(run % kReadback);
    if (rb_run_[slot] != run) return false;                        // not copied back (nothing asked)
    const auto* px = static_cast<const uint16_t*>(rb_ptr_[slot]);
    if (!px) return false;
    out = glm::vec3(0.0f);
    for (int c = 0; c < static_cast<int>(kLayers); ++c) {
        if (w[c] <= 0.0f) continue;
        // Bilinear, tiled, texel centres at half a texel (as the sampler).
        const glm::vec2 uv = xz / (spec_.patch[c] * size) * static_cast<float>(kN) - 0.5f;
        const glm::vec2 f0 = glm::floor(uv), f = uv - f0;
        const int x0 = static_cast<int>(f0.x), y0 = static_cast<int>(f0.y);
        auto tap = [&](int x, int y) {
            x = ((x % static_cast<int>(kN)) + static_cast<int>(kN)) % static_cast<int>(kN);
            y = ((y % static_cast<int>(kN)) + static_cast<int>(kN)) % static_cast<int>(kN);
            const uint16_t* t = px + ((static_cast<size_t>(c) * kN + y) * kN + x) * 4;
            return glm::vec3(glm::unpackHalf1x16(t[0]), glm::unpackHalf1x16(t[1]), glm::unpackHalf1x16(t[2]));
        };
        const glm::vec3 v = glm::mix(glm::mix(tap(x0, y0), tap(x0 + 1, y0), f.x),
                                     glm::mix(tap(x0, y0 + 1), tap(x0 + 1, y0 + 1), f.x), f.y);
        out += v * w[c];
    }
    return true;
}

void VulkanWaterWaves::destroy() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    for (VkPipeline* p : {&spectrum_, &ifft_, &final_})
        if (*p) { vkDestroyPipeline(vk, *p, nullptr); *p = VK_NULL_HANDLE; }
    if (layout_) { vkDestroyPipelineLayout(vk, layout_, nullptr); layout_ = VK_NULL_HANDLE; }
    if (pool_) { vkDestroyDescriptorPool(vk, pool_, nullptr); pool_ = VK_NULL_HANDLE; set_ = VK_NULL_HANDLE; }
    if (dsl_) { vkDestroyDescriptorSetLayout(vk, dsl_, nullptr); dsl_ = VK_NULL_HANDLE; }
    if (sampler_) { vkDestroySampler(vk, sampler_, nullptr); sampler_ = VK_NULL_HANDLE; }
    destroy_image(a_); destroy_image(b_); destroy_image(disp_); destroy_image(slope_);
    for (int i = 0; i < kReadback; ++i) {
        if (rb_mem_[i]) { vkUnmapMemory(vk, rb_mem_[i]); vkFreeMemory(vk, rb_mem_[i], nullptr); rb_mem_[i] = VK_NULL_HANDLE; }
        if (rb_[i]) { vkDestroyBuffer(vk, rb_[i], nullptr); rb_[i] = VK_NULL_HANDLE; }
        rb_ptr_[i] = nullptr;
    }
    runs_ = 0;
    for (uint64_t& r : rb_run_) r = ~0ull;
    ready_ = laid_out_ = false;
    device_ = nullptr;
}

}  // namespace gws::renderer::gpu
