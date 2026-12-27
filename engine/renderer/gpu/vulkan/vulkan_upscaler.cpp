/**
 * @file vulkan_upscaler.cpp
 * @brief A full-size picture out of a smaller one and the frames before it -- see the header.
 */

#include "vulkan_upscaler.h"
#include "upscale_spirv.h"
#include "vulkan_device.h"

#include "profiler/profiler.h"

#include <glm/gtc/packing.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace gws::renderer::gpu {

namespace {

// What a step reads and writes, by the binding numbers of third_party/fsr3/*_pass.glsl.
enum What : uint8_t {
    // the ones that are always the same
    Colour, Depth, Motion, Between, Shading, Locks, Mips, Far, Reactive, DilatedMotion, DilatedDepth, BeforeDepth, Atomic, Lut, Nothing, Info, Output,
    Mip0, Mip1, Mip2, Mip3, Mip4, Mip5,
    // the ones that change places from frame to frame
    AccumulationRead, AccumulationWrite, LumaNow, LumaBefore, HistoryRead, HistoryWrite, BigRead, BigWrite,
    // numbers
    Constants, SpdConstants, RcasConstants,
};
struct Bind {
    What what;
    bool write;
};
constexpr bool W = true, R = false;

constexpr Bind kPrepareInputs[] = {{Motion, R}, {Depth, R}, {Colour, R}, {DilatedMotion, W}, {DilatedDepth, W}, {BeforeDepth, W}, {Between, W}, {LumaNow, W}, {Constants, R}};
constexpr Bind kLumaPyramid[] = {{LumaNow, R}, {Between, R}, {Atomic, W}, {Info, W}, {Mip0, W}, {Mip1, W}, {Mip2, W}, {Mip3, W}, {Mip4, W}, {Mip5, W},
                                 {Far, W}, {Constants, R}, {SpdConstants, R}};
constexpr Bind kShadingPyramid[] = {{LumaNow, R}, {LumaBefore, R}, {DilatedMotion, R}, {Info, R}, {Atomic, W}, {Mip0, W}, {Mip1, W}, {Mip2, W}, {Mip3, W},
                                    {Mip4, W}, {Mip5, W}, {Constants, R}, {SpdConstants, R}};
constexpr Bind kShadingChange[] = {{Mips, R}, {Shading, W}, {Constants, R}};
constexpr Bind kPrepareReactivity[] = {{BeforeDepth, R}, {DilatedMotion, R}, {DilatedDepth, R}, {Nothing, R}, {Nothing, R}, {AccumulationRead, R}, {Shading, R},
                                       {LumaNow, R}, {Info, R}, {Reactive, W}, {Locks, W}, {AccumulationWrite, W}, {Constants, R}};
constexpr Bind kLumaInstability[] = {{Info, R}, {Reactive, R}, {DilatedMotion, R}, {Info, R}, {HistoryRead, R}, {Far, R}, {LumaNow, R}, {HistoryWrite, W},
                                     {Between, W}, {Constants, R}};
constexpr Bind kAccumulate[] = {{Info, R}, {Reactive, R}, {DilatedMotion, R}, {BigRead, R}, {Lut, R}, {Far, R}, {LumaNow, R}, {Between, R}, {Colour, R},
                                {BigWrite, W}, {Output, W}, {Locks, W}, {Constants, R}};
constexpr Bind kSharpen[] = {{Info, R}, {BigWrite, R}, {Output, W}, {Constants, R}, {RcasConstants, R}};

struct Step {
    std::span<const Bind> binds;
    const uint32_t*       code;
    size_t                bytes;
};
const std::array<Step, 8>& steps() {
    static const std::array<Step, 8> all{{
        {kPrepareInputs, kUpscalePrepareInputsSpv, kUpscalePrepareInputsSpv_size},
        {kLumaPyramid, kUpscaleLumaPyramidSpv, kUpscaleLumaPyramidSpv_size},
        {kShadingPyramid, kUpscaleShadingChangePyramidSpv, kUpscaleShadingChangePyramidSpv_size},
        {kShadingChange, kUpscaleShadingChangeSpv, kUpscaleShadingChangeSpv_size},
        {kPrepareReactivity, kUpscalePrepareReactivitySpv, kUpscalePrepareReactivitySpv_size},
        {kLumaInstability, kUpscaleLumaInstabilitySpv, kUpscaleLumaInstabilitySpv_size},
        {kAccumulate, kUpscaleAccumulateSpv, kUpscaleAccumulateSpv_size},
        {kSharpen, kUpscaleRcasSpv, kUpscaleRcasSpv_size},
    }};
    return all;
}

constexpr uint32_t kPointSampler = 1000, kLinearSampler = 1001;      // their bindings
constexpr VkDeviceSize kSpdAt = 256, kRcasAt = 512, kConstantBytes = 768;
constexpr uint32_t kLutWidth = 128;

struct Spd {                     // cbSPD_t
    uint32_t mips = 0, groups = 0;
    glm::uvec2 offset{0}, size{0};
    uint32_t pad[2]{};
};

VkDescriptorType type_of(const Bind& b) {
    if (b.what >= Constants) return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    return b.write ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
}

/// What was written before is there for what comes after.
void between(VkCommandBuffer cmd, VkPipelineStageFlags from, VkAccessFlags wrote, VkPipelineStageFlags to, VkAccessFlags reads) {
    const VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, wrote, reads};
    vkCmdPipelineBarrier(cmd, from, to, 0, 1, &b, 0, nullptr, 0, nullptr);
}

void change(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags before, VkAccessFlags wrote, VkPipelineStageFlags after,
            VkAccessFlags reads) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask       = wrote;
    b.dstAccessMask       = reads;
    b.oldLayout           = from;
    b.newLayout           = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image               = image;
    b.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
    vkCmdPipelineBarrier(cmd, before, after, 0, 0, nullptr, 0, nullptr, 1, &b);
}

}  // namespace

bool VulkanUpscaler::make() {
    if (pipelines_[kSteps - 1]) return true;
    GWS_PROFILE_ZONE("VulkanUpscaler::make");
    VkDevice vk = device_->get_device();

    VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.maxLod = VK_LOD_CLAMP_NONE;
    if (!point_ && vkCreateSampler(vk, &sc, nullptr, &point_) != VK_SUCCESS) return false;
    sc.magFilter = sc.minFilter = VK_FILTER_LINEAR;
    if (!linear_ && vkCreateSampler(vk, &sc, nullptr, &linear_) != VK_SUCCESS) return false;

    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = kConstantBytes;
    bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateBuffer(vk, &bi, nullptr, &constants_) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    vkGetBufferMemoryRequirements(vk, constants_, &need);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = need.size;
    ai.memoryTypeIndex = device_->find_memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &constants_memory_) != VK_SUCCESS || vkBindBufferMemory(vk, constants_, constants_memory_, 0) != VK_SUCCESS) return false;

    const std::array<VkDescriptorPoolSize, 4> sizes{{{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * 48},
                                                     {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * 48},
                                                     {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * 16},
                                                     {VK_DESCRIPTOR_TYPE_SAMPLER, 2 * 2 * kSteps}}};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets       = 2 * kSteps;
    pc.poolSizeCount = static_cast<uint32_t>(sizes.size());
    pc.pPoolSizes    = sizes.data();
    if (vkCreateDescriptorPool(vk, &pc, nullptr, &pool_) != VK_SUCCESS) return false;

    for (uint32_t s = 0; s < kSteps; ++s) {
        const Step& step = steps()[s];
        std::vector<VkDescriptorSetLayoutBinding> b;
        for (uint32_t i = 0; i < step.binds.size(); ++i) b.push_back({i, type_of(step.binds[i]), 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        b.push_back({kPointSampler, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &point_});
        b.push_back({kLinearSampler, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &linear_});
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount = static_cast<uint32_t>(b.size());
        sl.pBindings    = b.data();
        if (vkCreateDescriptorSetLayout(vk, &sl, nullptr, &set_layouts_[s]) != VK_SUCCESS) return false;
        for (auto& turn : sets_) {
            VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            da.descriptorPool     = pool_;
            da.descriptorSetCount = 1;
            da.pSetLayouts        = &set_layouts_[s];
            if (vkAllocateDescriptorSets(vk, &da, &turn[s]) != VK_SUCCESS) return false;
        }
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts    = &set_layouts_[s];
        if (vkCreatePipelineLayout(vk, &pl, nullptr, &layouts_[s]) != VK_SUCCESS) return false;
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = step.bytes;
        mi.pCode    = step.code;
        VkShaderModule module = VK_NULL_HANDLE;
        if (vkCreateShaderModule(vk, &mi, nullptr, &module) != VK_SUCCESS) return false;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = module;
        ci.stage.pName  = "main";
        ci.layout       = layouts_[s];
        const VkResult r = vkCreateComputePipelines(vk, device_->get_pipeline_cache(), 1, &ci, nullptr, &pipelines_[s]);
        vkDestroyShaderModule(vk, module, nullptr);
        if (r != VK_SUCCESS) return false;
    }
    return true;
}

bool VulkanUpscaler::make_image(Img which, VkFormat format, uint32_t w, uint32_t h, uint32_t levels) {
    VkDevice vk = device_->get_device();
    Image&   im = images_[which];
    im.levels   = levels;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = format;
    ii.extent      = {std::max(w, 1u), std::max(h, 1u), 1};
    ii.mipLevels   = levels;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (which != kLut && which != kNothing) ii.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (vkCreateImage(vk, &ii, nullptr, &im.image) != VK_SUCCESS) return false;
    VkMemoryRequirements need{};
    vkGetImageMemoryRequirements(vk, im.image, &need);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = need.size;
    ai.memoryTypeIndex = device_->find_memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &im.memory) != VK_SUCCESS || vkBindImageMemory(vk, im.image, im.memory, 0) != VK_SUCCESS) return false;
    bytes_ += need.size;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = im.image;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
    if (vkCreateImageView(vk, &vi, nullptr, &im.view) != VK_SUCCESS) return false;
    if (which != kMips) return true;
    for (uint32_t l = 0; l < levels_.size(); ++l) {
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, l, 1, 0, 1};
        if (vkCreateImageView(vk, &vi, nullptr, &levels_[l]) != VK_SUCCESS) return false;
    }
    return true;
}

bool VulkanUpscaler::resize(VulkanDevice* device, uint32_t width, uint32_t height, uint32_t full_width, uint32_t full_height) {
    device_ = device;
    const glm::ivec2 size(width, height), full(full_width, full_height);
    if (ready() && size == size_ && full == full_) return true;
    forget_images();
    // Six levels of half the size is what its pyramid writes.
    if (failed_ || std::max(width, height) < 64 || width > full_width || height > full_height) return false;
    GWS_PROFILE_ZONE("VulkanUpscaler::resize");
    size_ = size;
    full_ = full;
    const uint32_t hw = std::max(width / 2, 1u), hh = std::max(height / 2, 1u);
    const auto     levels = static_cast<uint32_t>(std::bit_width(std::max(hw, hh)));
    const bool ok = make() &&
        make_image(kAccumulation0, VK_FORMAT_R8_UNORM, width, height) && make_image(kAccumulation1, VK_FORMAT_R8_UNORM, width, height) &&
        make_image(kLuma0, VK_FORMAT_R16_SFLOAT, width, height) && make_image(kLuma1, VK_FORMAT_R16_SFLOAT, width, height) &&
        make_image(kHistory0, kFormat, width, height) && make_image(kHistory1, kFormat, width, height) &&
        make_image(kBig0, kFormat, full_width, full_height) && make_image(kBig1, kFormat, full_width, full_height) &&
        make_image(kBetween, VK_FORMAT_R16_SFLOAT, width, height) && make_image(kShading, VK_FORMAT_R8_UNORM, hw, hh) &&
        make_image(kLocks, VK_FORMAT_R8_UNORM, full_width, full_height) && make_image(kMips, VK_FORMAT_R16G16_SFLOAT, hw, hh, levels) &&
        make_image(kFar, VK_FORMAT_R16_SFLOAT, hw, hh) && make_image(kReactive, VK_FORMAT_R8G8B8A8_UNORM, width, height) &&
        make_image(kDilatedMotion, VK_FORMAT_R16G16_SFLOAT, width, height) && make_image(kDilatedDepth, VK_FORMAT_R32_SFLOAT, width, height) &&
        make_image(kBeforeDepth, VK_FORMAT_R32_UINT, width, height) && make_image(kAtomic, VK_FORMAT_R32_UINT, 1, 1) &&
        make_image(kLut, VK_FORMAT_R16_SNORM, kLutWidth, 1) && make_image(kNothing, VK_FORMAT_R8_UNORM, 1, 1) &&
        make_image(kInfo, VK_FORMAT_R32G32B32A32_SFLOAT, 1, 1) && make_image(kOutput, kFormat, full_width, full_height);
    if (!ok) {
        spdlog::error("VulkanUpscaler: could not be made for {}x{} -> {}x{}", width, height, full_width, full_height);
        forget_images();
        failed_ = true;
        return false;
    }
    fresh_   = true;
    turn_    = 0;
    numbers_ = {};
    spdlog::info("[upscaling] {}x{} -> {}x{}, {:.0f} MB on the card", width, height, full_width, full_height, static_cast<double>(bytes_) / 1048576.0);
    return true;
}

bool VulkanUpscaler::write_sets(const Frame& f) {
    given_ = {f.colour, f.depth, f.motion};
    for (uint32_t turn = 0; turn < 2; ++turn) {
        const auto view = [&](What w) -> VkImageView {
            const auto two = [&](Img first, bool other) { return images_[first + ((turn != 0) != other ? 1 : 0)].view; };
            switch (w) {
                case Colour: return f.colour;
                case Depth: return f.depth;
                case Motion: return f.motion;
                case Between: return images_[kBetween].view;
                case Shading: return images_[kShading].view;
                case Locks: return images_[kLocks].view;
                case Mips: return images_[kMips].view;
                case Far: return images_[kFar].view;
                case Reactive: return images_[kReactive].view;
                case DilatedMotion: return images_[kDilatedMotion].view;
                case DilatedDepth: return images_[kDilatedDepth].view;
                case BeforeDepth: return images_[kBeforeDepth].view;
                case Atomic: return images_[kAtomic].view;
                case Lut: return images_[kLut].view;
                case Nothing: return images_[kNothing].view;
                case Info: return images_[kInfo].view;
                case Output: return images_[kOutput].view;
                case AccumulationRead: return two(kAccumulation0, false);
                case AccumulationWrite: return two(kAccumulation0, true);
                case LumaNow: return two(kLuma0, false);
                case LumaBefore: return two(kLuma0, true);
                case HistoryRead: return two(kHistory0, false);
                case HistoryWrite: return two(kHistory0, true);
                case BigRead: return two(kBig0, false);
                case BigWrite: return two(kBig0, true);
                default: return levels_[static_cast<size_t>(w - Mip0)];
            }
        };
        for (uint32_t s = 0; s < kSteps; ++s) {
            const auto binds = steps()[s].binds;
            std::vector<VkDescriptorImageInfo>  im(binds.size());
            std::vector<VkDescriptorBufferInfo> bu(binds.size());
            std::vector<VkWriteDescriptorSet>   w(binds.size());
            for (uint32_t i = 0; i < binds.size(); ++i) {
                const Bind& b = binds[i];
                w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                w[i].dstSet          = sets_[turn][s];
                w[i].dstBinding      = i;
                w[i].descriptorCount = 1;
                w[i].descriptorType  = type_of(b);
                if (b.what >= Constants) {
                    bu[i] = b.what == Constants      ? VkDescriptorBufferInfo{constants_, 0, sizeof(UpscaleConstants)}
                            : b.what == SpdConstants ? VkDescriptorBufferInfo{constants_, kSpdAt, sizeof(Spd)}
                                                     : VkDescriptorBufferInfo{constants_, kRcasAt, sizeof(glm::uvec4)};
                    w[i].pBufferInfo = &bu[i];
                } else {
                    im[i] = {VK_NULL_HANDLE, view(b.what),
                             b.what == Depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                             : b.what == Colour || b.what == Motion ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
                    w[i].pImageInfo = &im[i];
                }
            }
            vkUpdateDescriptorSets(device_->get_device(), static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
        }
    }
    return true;
}

void VulkanUpscaler::clear(VkCommandBuffer cmd, Img which, const VkClearColorValue& to) const {
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
    vkCmdClearColorImage(cmd, images_[which].image, VK_IMAGE_LAYOUT_GENERAL, &to, 1, &all);
}

bool VulkanUpscaler::run(VkCommandBuffer cmd, const Frame& f) {
    if (!ready() || !f.colour || !f.depth || !f.motion) return false;
    const std::array<VkImageView, 3> now{f.colour, f.depth, f.motion};
    if (given_ != now) {
        if (given_[0]) return false;      // a frame under way reads the old ones: resize() was forgotten
        write_sets(f);
    }
    const bool anew = f.anew || fresh_;
    constexpr VkPipelineStageFlags kCompute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, kCopy = VK_PIPELINE_STAGE_TRANSFER_BIT;
    constexpr VkAccessFlags kReadWrite = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    const VkClearColorValue zero{};

    // The frame before has read and written everything here, and the picture is finished.
    between(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, kCopy | kCompute, VK_ACCESS_TRANSFER_WRITE_BIT | kReadWrite | VK_ACCESS_UNIFORM_READ_BIT);
    if (fresh_)
        for (uint32_t i = 0; i < kImages; ++i)
            if (i != kOutput) change(cmd, images_[i].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, kCopy, 0, kCopy, VK_ACCESS_TRANSFER_WRITE_BIT);
    change(cmd, images_[kOutput].image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, kCompute, kReadWrite);

    if (fresh_) {
        // The weights of the filter that looks the last picture up (Lanczos 2).
        std::array<int16_t, kLutWidth> weights{};
        for (uint32_t i = 0; i < kLutWidth; ++i) {
            const float x = 2.0f * static_cast<float>(i) / static_cast<float>(kLutWidth - 1), p = 3.14159265358979f * x;
            weights[i] = static_cast<int16_t>(std::lround(32767.0f * (x < 1e-6f ? 1.0f : std::sin(p) / p * std::sin(0.5f * p) / (0.5f * p))));
        }
        vkCmdUpdateBuffer(cmd, constants_, 0, sizeof weights, weights.data());
        between(cmd, kCopy, VK_ACCESS_TRANSFER_WRITE_BIT, kCopy, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
        VkBufferImageCopy c{};
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageExtent      = {kLutWidth, 1, 1};
        vkCmdCopyBufferToImage(cmd, constants_, images_[kLut].image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        between(cmd, kCopy, VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT, kCopy, VK_ACCESS_TRANSFER_WRITE_BIT);
        clear(cmd, kNothing, zero);
    }
    if (anew) {
        for (const Img i : {kAccumulation0, kAccumulation1, kLuma0, kLuma1, kHistory0, kHistory1, kBig0, kBig1, kLocks}) clear(cmd, i, zero);
        clear(cmd, kInfo, {{-1.0f, 1.0f, 0.0f, 0.0f}});
    }
    clear(cmd, kBeforeDepth, zero);      // the far end
    clear(cmd, kAtomic, zero);
    clear(cmd, kMips, zero);

    const glm::ivec2 part = f.size.x == 0 || f.size.y == 0 ? size_ : glm::min(glm::ivec2(f.size), size_);
    next_frame(numbers_, part, size_, full_, f.proj, f.shift, f.seconds, anew);
    Spd spd;
    const glm::uvec2 size(part), full(full_);
    const glm::uvec2 tiles = (size - 1u) / 64u + 1u;
    spd.mips   = std::min(12u, static_cast<uint32_t>(std::bit_width(std::max(size.x, size.y))) - 1u);
    spd.groups = tiles.x * tiles.y;
    spd.size   = size;
    const float      sharp = std::exp2(-(2.0f - 2.0f * std::clamp(f.sharpness, 0.0f, 1.0f)));
    const glm::uvec4 rcas(std::bit_cast<uint32_t>(sharp), glm::packHalf2x16(glm::vec2(sharp)), 0u, 0u);
    vkCmdUpdateBuffer(cmd, constants_, 0, sizeof numbers_, &numbers_);
    vkCmdUpdateBuffer(cmd, constants_, kSpdAt, sizeof spd, &spd);
    vkCmdUpdateBuffer(cmd, constants_, kRcasAt, sizeof rcas, &rcas);
    between(cmd, kCopy, VK_ACCESS_TRANSFER_WRITE_BIT, kCompute, kReadWrite | VK_ACCESS_UNIFORM_READ_BIT);

    const auto of = [](const glm::uvec2& n, uint32_t by) { return (n + (by - 1u)) / by; };
    const std::array<glm::uvec2, kSteps> groups{of(size, 8), tiles, tiles, of(size / 2u, 8), of(size, 8), of(size, 8), of(full, 8), of(full, 16)};
    for (uint32_t s = 0; s < kSteps; ++s) {
        if (s > 0) between(cmd, kCompute, VK_ACCESS_SHADER_WRITE_BIT, kCompute, kReadWrite);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[s]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layouts_[s], 0, 1, &sets_[turn_][s], 0, nullptr);
        vkCmdDispatch(cmd, groups[s].x, groups[s].y, 1);
    }
    change(cmd, images_[kOutput].image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kCompute, VK_ACCESS_SHADER_WRITE_BIT,
           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | kCompute, VK_ACCESS_SHADER_READ_BIT);
    turn_ ^= 1u;
    fresh_ = false;
    return true;
}

void VulkanUpscaler::forget_images() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    for (VkImageView& v : levels_)
        if (v) { vkDestroyImageView(vk, v, nullptr); v = VK_NULL_HANDLE; }
    for (Image& i : images_) {
        if (i.view) vkDestroyImageView(vk, i.view, nullptr);
        if (i.image) vkDestroyImage(vk, i.image, nullptr);
        if (i.memory) vkFreeMemory(vk, i.memory, nullptr);
        i = {};
    }
    given_ = {};
    bytes_ = 0;
}

void VulkanUpscaler::destroy() {
    if (!device_) return;
    forget_images();
    VkDevice vk = device_->get_device();
    for (uint32_t s = 0; s < kSteps; ++s) {
        if (pipelines_[s]) vkDestroyPipeline(vk, pipelines_[s], nullptr);
        if (layouts_[s]) vkDestroyPipelineLayout(vk, layouts_[s], nullptr);
        if (set_layouts_[s]) vkDestroyDescriptorSetLayout(vk, set_layouts_[s], nullptr);
    }
    pipelines_ = {};
    layouts_   = {};
    set_layouts_ = {};
    if (pool_) vkDestroyDescriptorPool(vk, pool_, nullptr);
    if (constants_) vkDestroyBuffer(vk, constants_, nullptr);
    if (constants_memory_) vkFreeMemory(vk, constants_memory_, nullptr);
    if (linear_) vkDestroySampler(vk, linear_, nullptr);
    if (point_) vkDestroySampler(vk, point_, nullptr);
    pool_ = VK_NULL_HANDLE;
    constants_ = VK_NULL_HANDLE;
    constants_memory_ = VK_NULL_HANDLE;
    linear_ = point_ = VK_NULL_HANDLE;
    device_ = nullptr;
}

}  // namespace gws::renderer::gpu
