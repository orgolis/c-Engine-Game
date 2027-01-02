/**
 * @file vulkan_lens.cpp
 * @brief Out of focus and in motion -- see the header. The steps are tools/lens_*.comp.
 */

#include "vulkan_lens.h"
#include "lens_spirv.h"
#include "vulkan_device.h"

#include "profiler/profiler.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace gws::renderer::gpu {

namespace {

enum Step : uint8_t { Focus, Spread, SpreadTiles, SpreadAround, Blur, Mix, MoveTiles, MoveAround, Move };
// What a step reads and writes: the images of VulkanLens::Img in their order, then the ones of the scene.
enum What : uint8_t { InFocus, Small, TilesA, AroundA, Behind, Front, TilesB, AroundB, Result, Picture, Depth, Motion };

struct Bind {
    What what;
    bool write;
};
constexpr bool W = true, R = false;
constexpr Bind kFocusBinds[]        = {{Depth, R}, {InFocus, W}};
constexpr Bind kSpreadBinds[]       = {{Picture, R}, {Depth, R}, {InFocus, R}, {Small, W}};
constexpr Bind kSpreadTilesBinds[]  = {{Small, R}, {TilesA, W}};
constexpr Bind kSpreadAroundBinds[] = {{TilesA, R}, {AroundA, W}};
constexpr Bind kBlurBinds[]         = {{Small, R}, {AroundA, R}, {Behind, W}, {Front, W}};
constexpr Bind kMixBinds[]          = {{Picture, R}, {Depth, R}, {InFocus, R}, {Behind, R}, {Front, R}, {Result, W}};
constexpr Bind kMoveTilesBinds[]    = {{Motion, R}, {TilesB, W}};
constexpr Bind kMoveAroundBinds[]   = {{TilesB, R}, {AroundB, W}};
constexpr Bind kMoveBinds[]         = {{Picture, R}, {Depth, R}, {Motion, R}, {AroundB, R}, {Result, W}};

struct Code {
    std::span<const Bind> binds;
    const uint32_t*       code;
    size_t                bytes;
};
const Code& code_of(uint32_t step) {
    static const Code all[] = {
        {kFocusBinds, kLensFocusSpv, kLensFocusSpv_size},
        {kSpreadBinds, kLensSpreadSpv, kLensSpreadSpv_size},
        {kSpreadTilesBinds, kLensSpreadTilesSpv, kLensSpreadTilesSpv_size},
        {kSpreadAroundBinds, kLensSpreadAroundSpv, kLensSpreadAroundSpv_size},
        {kBlurBinds, kLensBlurSpv, kLensBlurSpv_size},
        {kMixBinds, kLensMixSpv, kLensMixSpv_size},
        {kMoveTilesBinds, kLensMoveTilesSpv, kLensMoveTilesSpv_size},
        {kMoveAroundBinds, kLensMoveAroundSpv, kLensMoveAroundSpv_size},
        {kMoveBinds, kLensMoveSpv, kLensMoveSpv_size},
    };
    return all[step];
}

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
    b.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, before, after, 0, 0, nullptr, 0, nullptr, 1, &b);
}

constexpr VkPipelineStageFlags kCompute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, kCopy = VK_PIPELINE_STAGE_TRANSFER_BIT;

}  // namespace

bool VulkanLens::make() {
    if (pipelines_[kSteps - 1]) return true;
    GWS_PROFILE_ZONE("VulkanLens::make");
    VkDevice vk = device_->get_device();

    VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!point_ && vkCreateSampler(vk, &sc, nullptr, &point_) != VK_SUCCESS) return false;
    sc.magFilter = sc.minFilter = VK_FILTER_LINEAR;
    if (!linear_ && vkCreateSampler(vk, &sc, nullptr, &linear_) != VK_SUCCESS) return false;

    const std::array<VkDescriptorPoolSize, 2> sizes{{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 16}}};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets       = kSteps;
    pc.poolSizeCount = static_cast<uint32_t>(sizes.size());
    pc.pPoolSizes    = sizes.data();
    if (!pool_ && vkCreateDescriptorPool(vk, &pc, nullptr, &pool_) != VK_SUCCESS) return false;

    for (uint32_t s = 0; s < kSteps; ++s) {
        const Code& step = code_of(s);
        std::vector<VkDescriptorSetLayoutBinding> b;
        for (uint32_t i = 0; i < step.binds.size(); ++i)
            b.push_back({i, step.binds[i].write ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount = static_cast<uint32_t>(b.size());
        sl.pBindings    = b.data();
        if (vkCreateDescriptorSetLayout(vk, &sl, nullptr, &set_layouts_[s]) != VK_SUCCESS) return false;
        VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        da.descriptorPool     = pool_;
        da.descriptorSetCount = 1;
        da.pSetLayouts        = &set_layouts_[s];
        if (vkAllocateDescriptorSets(vk, &da, &sets_[s]) != VK_SUCCESS) return false;
        const VkPushConstantRange  push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(LensNumbers)};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount         = 1;
        pl.pSetLayouts            = &set_layouts_[s];
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges    = &push;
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

bool VulkanLens::make_image(Img which, VkFormat format, const glm::uvec2& size) {
    VkDevice vk = device_->get_device();
    Image&   im = images_[which];
    im.size     = glm::max(size, glm::uvec2(1));
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = format;
    ii.extent      = {im.size.x, im.size.y, 1};
    ii.mipLevels   = 1;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateImage(vk, &ii, nullptr, &im.image) != VK_SUCCESS) return false;
    if (!memory_for(im.image, im.memory)) return false;
    bytes_ += bytes_of(im.memory);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = im.image;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return vkCreateImageView(vk, &vi, nullptr, &im.view) == VK_SUCCESS;
}

bool VulkanLens::make_images(const glm::uvec2& size) {
    GWS_PROFILE_ZONE("VulkanLens::make_images");
    size_ = size;
    const LensNumbers n = lens_numbers({}, size, glm::vec2(1.0f), glm::mat4(1.0f), glm::vec2(0.0f), 0.0f, true);
    const glm::uvec2  half = glm::max(size / 2u, glm::uvec2(1));
    const auto        tiles = [](const glm::uvec2& s, float tile) { return (s - 1u) / static_cast<uint32_t>(tile) + 1u; };
    constexpr VkFormat kLight = VK_FORMAT_R16G16B16A16_SFLOAT, kTwo = VK_FORMAT_R16G16_SFLOAT;
    const bool ok = make_image(kFocus, VK_FORMAT_R32_SFLOAT, glm::uvec2(1)) && make_image(kSmall, kLight, half) &&
                    make_image(kSpreadTiles, kTwo, tiles(half, n.share.z)) && make_image(kSpreadAround, kTwo, tiles(half, n.share.z)) &&
                    make_image(kBehind, kLight, half) && make_image(kFront, kLight, half) && make_image(kMoveTiles, kTwo, tiles(size, n.share.w)) &&
                    make_image(kMoveAround, kTwo, tiles(size, n.share.w)) && make_image(kResult, kLight, size);
    if (ok) spdlog::info("[lens] {}x{}, {:.0f} MB on the card", size.x, size.y, static_cast<double>(bytes_) / 1048576.0);
    fresh_ = true;
    return ok;
}

void VulkanLens::write_sets(const Frame& f) {
    for (uint32_t s = 0; s < kSteps; ++s) {
        const auto binds = code_of(s).binds;
        std::vector<VkDescriptorImageInfo> im(binds.size());
        std::vector<VkWriteDescriptorSet>  w;
        for (uint32_t i = 0; i < binds.size(); ++i) {
            const Bind& b = binds[i];
            switch (b.what) {
                case Picture: im[i] = {linear_, f.picture_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}; break;
                case Depth: im[i] = {point_, f.depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL}; break;
                case Motion: im[i] = {point_, f.motion, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}; break;
                default: im[i] = {b.write ? VK_NULL_HANDLE : b.what == InFocus ? point_ : linear_, images_[b.what].view, VK_IMAGE_LAYOUT_GENERAL}; break;
            }
            if (!im[i].imageView) continue;      // no motion yet: those steps don't run
            VkWriteDescriptorSet d{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            d.dstSet          = sets_[s];
            d.dstBinding      = i;
            d.descriptorCount = 1;
            d.descriptorType  = b.write ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            d.pImageInfo      = &im[i];
            w.push_back(d);
        }
        vkUpdateDescriptorSets(device_->get_device(), static_cast<uint32_t>(w.size()), w.data(), 0, nullptr);
    }
    given_ = {f.picture_view, f.depth, f.motion};
}

void VulkanLens::step(VkCommandBuffer cmd, uint32_t which, const glm::uvec2& size) const {
    constexpr uint32_t kGroup = 8;
    const glm::uvec2 groups = which == Focus ? glm::uvec2(1) : (size + (kGroup - 1u)) / kGroup;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[which]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layouts_[which], 0, 1, &sets_[which], 0, nullptr);
    vkCmdDispatch(cmd, groups.x, groups.y, 1);
    between(cmd, kCompute, VK_ACCESS_SHADER_WRITE_BIT, kCompute | kCopy, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT);
}

void VulkanLens::put_back(VkCommandBuffer cmd, const Frame& f) const {
    change(cmd, f.picture, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kCompute, VK_ACCESS_SHADER_READ_BIT, kCopy,
           VK_ACCESS_TRANSFER_WRITE_BIT);
    // A blit: the lit picture has four bytes a pixel (target_formats.h), the upscaled one eight.
    VkImageBlit b{};
    b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.srcOffsets[1] = b.dstOffsets[1] = {static_cast<int32_t>(size_.x), static_cast<int32_t>(size_.y), 1};
    vkCmdBlitImage(cmd, images_[kResult].image, VK_IMAGE_LAYOUT_GENERAL, f.picture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    change(cmd, f.picture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kCopy, VK_ACCESS_TRANSFER_WRITE_BIT,
           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | kCompute, VK_ACCESS_SHADER_READ_BIT);
    between(cmd, kCopy, VK_ACCESS_TRANSFER_READ_BIT, kCompute, VK_ACCESS_SHADER_WRITE_BIT);
}

bool VulkanLens::run(VulkanDevice* device, VkCommandBuffer cmd, const Frame& f, const LensLook& look) {
    if (failed_) return false;
    const glm::vec2 near = near_from_depth(f.proj);
    const bool focus = look.focus && near.y != 0.0f, move = look.motion && f.motion;
    if (!f.picture || !f.depth || f.size.x < 64 || f.size.y < 64 || !(focus || move)) return true;
    device_ = device;
    if (!images_[kResult].view || size_ != f.size) {
        // A size that came without forget_images(): a frame under way may still read the old ones.
        if (images_[kResult].view) return true;
        VkFormatProperties can{};
        vkGetPhysicalDeviceFormatProperties(device_->get_physical_device(), f.format, &can);
        if (!(can.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) || !make() || !make_images(f.size)) {
            spdlog::error("[lens] could not be made for {}x{}", f.size.x, f.size.y);
            failed_ = true;
            return false;
        }
    }
    const std::array<VkImageView, 3> now{f.picture_view, f.depth, f.motion ? f.motion : given_[2]};
    if (given_ != now) {
        // The first motion comes later than the rest. Its steps have not run, but a set that is
        // being read may not be written, so the card finishes first -- once.
        if (given_[0]) vkDeviceWaitIdle(device_->get_device());
        write_sets(f);
    }

    const LensNumbers n = lens_numbers(look, f.size, f.share, f.proj, f.shift, f.seconds, f.anew || fresh_ || !focused_);
    for (const VkPipelineLayout l : layouts_) vkCmdPushConstants(cmd, l, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof n, &n);
    between(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, kCompute, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    if (fresh_)
        for (const Image& i : images_) change(cmd, i.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, kCompute, 0, kCompute, VK_ACCESS_SHADER_WRITE_BIT);
    fresh_   = false;
    focused_ = focus;
    if (focus) {
        for (const uint32_t s : {Focus, Spread, SpreadTiles, SpreadAround, Blur, Mix}) step(cmd, s, images_[code_of(s).binds.back().what].size);
        put_back(cmd, f);
    }
    if (move) {
        for (const uint32_t s : {MoveTiles, MoveAround, Move}) step(cmd, s, images_[code_of(s).binds.back().what].size);
        put_back(cmd, f);
    }
    return true;
}

void VulkanLens::forget_images() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    for (Image& i : images_) {
        if (i.view) vkDestroyImageView(vk, i.view, nullptr);
        if (i.image) vkDestroyImage(vk, i.image, nullptr);
        give_back(i.memory);
        i = {};
    }
    given_   = {};
    size_    = glm::uvec2(0);
    bytes_   = 0;
    focused_ = false;
}

void VulkanLens::destroy() {
    if (!device_) return;
    forget_images();
    VkDevice vk = device_->get_device();
    for (uint32_t s = 0; s < kSteps; ++s) {
        if (pipelines_[s]) vkDestroyPipeline(vk, pipelines_[s], nullptr);
        if (layouts_[s]) vkDestroyPipelineLayout(vk, layouts_[s], nullptr);
        if (set_layouts_[s]) vkDestroyDescriptorSetLayout(vk, set_layouts_[s], nullptr);
    }
    pipelines_   = {};
    layouts_     = {};
    set_layouts_ = {};
    if (pool_) vkDestroyDescriptorPool(vk, pool_, nullptr);
    if (linear_) vkDestroySampler(vk, linear_, nullptr);
    if (point_) vkDestroySampler(vk, point_, nullptr);
    pool_   = VK_NULL_HANDLE;
    linear_ = point_ = VK_NULL_HANDLE;
    device_ = nullptr;
}

}  // namespace gws::renderer::gpu
