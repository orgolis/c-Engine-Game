#include "vulkan_upload_batch.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>

#include <spdlog/spdlog.h>

#include "profiler/profiler.h"
#include "vk_mem_alloc.h"
#include "vulkan_device.h"
#include "vulkan_texture.h"

namespace gws::renderer::gpu {

UploadBatch::~UploadBatch() {
    // Flushing here is what makes the scoped use safe: a caller that builds
    // meshes and lets the batch expire gets a correct upload without having to
    // remember. A caller that flushed already pays nothing — flush() is a no-op
    // with an empty queue.
    if (pending() > 0) flush();
}

UploadBatch::Memory::Memory(Memory&& o) noexcept
    : device_(std::exchange(o.device_, nullptr)), blocks_(std::exchange(o.blocks_, {})) {}

UploadBatch::Memory& UploadBatch::Memory::operator=(Memory&& o) noexcept {
    if (this != &o) {
        release();
        device_ = std::exchange(o.device_, nullptr);
        blocks_ = std::exchange(o.blocks_, {});
    }
    return *this;
}

void UploadBatch::Memory::release() {
    for (const Block& b : blocks_) vmaDestroyBuffer(device_->allocator(), b.buffer, b.memory);
    blocks_.clear();
}

// The block that has room for `size` bytes. The caller holds the lock.
UploadBatch::Memory::Block* UploadBatch::make_room(VkDeviceSize size) {
    std::vector<Memory::Block>& blocks = memory_.blocks_;
    if (!blocks.empty() && blocks.back().size - blocks.back().used >= size) return &blocks.back();
    if (!device_) return nullptr;
    // Each block is twice as large as the one before, so that many small meshes do not need many.
    constexpr VkDeviceSize kLargest = 64ull << 20;
    if (!blocks.empty()) size = std::max(size, std::min(blocks.back().size * 2, kLargest));

    Memory::Block b;
    VkBufferCreateInfo bi{};
    bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size        = size;
    bi.usage       = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    const bool got = vmaCreateBuffer(device_->allocator(), &bi, &ai, &b.buffer, &b.memory, &info) == VK_SUCCESS;
    if (!got || info.pMappedData == nullptr) {
        if (got) vmaDestroyBuffer(device_->allocator(), b.buffer, b.memory);
        spdlog::error("UploadBatch: no staging memory of {:.1f} MB", static_cast<double>(size) / 1048576.0);
        return nullptr;
    }
    b.at   = static_cast<uint8_t*>(info.pMappedData);
    b.size = size;
    memory_.device_ = device_;
    blocks.push_back(b);
    return &blocks.back();
}

void UploadBatch::reserve(size_t more_bytes) {
    if (more_bytes == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);
    make_room(static_cast<VkDeviceSize>(more_bytes));
}

bool UploadBatch::stage(VkBuffer dst, const void* src, VkDeviceSize size, const void* tail, VkDeviceSize tail_size) {
    if (dst == VK_NULL_HANDLE || src == nullptr || size == 0) return false;
    uint8_t* to = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Memory::Block* b = make_room(size + tail_size);
        if (!b) return false;
        to = b->at + b->used;
        copies_.push_back({dst, b->buffer, b->used, size + tail_size});
        b->take(size + tail_size);
    }
    std::memcpy(to, src, static_cast<size_t>(size));      // side by side: everyone has room of their own
    if (tail_size) std::memcpy(to + size, tail, static_cast<size_t>(tail_size));
    return true;
}

uint8_t* UploadBatch::stage(Texture& dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    if (!dst.is_valid() || width == 0 || height == 0) return nullptr;
    const VkDeviceSize size = VkDeviceSize{4} * width * height;
    std::lock_guard<std::mutex> lock(mutex_);
    Memory::Block* b = make_room(size);
    if (!b) return nullptr;
    uint8_t* const to = b->at + b->used;
    pictures_.push_back({&dst, b->buffer, b->used, {{static_cast<int32_t>(x), static_cast<int32_t>(y)}, {width, height}}});
    b->take(size);
    return to;
}

bool UploadBatch::stage(const void* src, VkDeviceSize size, CopyFn copy) {
    if (src == nullptr || size == 0) return false;
    uint8_t* to = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Memory::Block* b = make_room(size);
        if (!b) return false;
        to = b->at + b->used;
        others_.push_back({std::move(copy), b->buffer, b->used});
        b->take(size);
    }
    std::memcpy(to, src, static_cast<size_t>(size));
    return true;
}

void UploadBatch::drop() {
    copies_.clear();
    pictures_.clear();
    others_.clear();
    memory_ = {};
}

VkDeviceSize UploadBatch::bytes() const {
    VkDeviceSize all = 0;
    for (const Memory::Block& b : memory_.blocks_) all += b.used;
    return all;
}

// All the buffers, and one barrier for them: whatever reads vertices, indices or, for ray tracing,
// both, comes after it. So does the skinning, which writes into a mesh.
void UploadBatch::copy_buffers(VkCommandBuffer cmd) {
    for (const Copy& c : copies_) {
        VkBufferCopy region{};
        region.srcOffset = c.offset;
        region.size      = c.size;
        vkCmdCopyBuffer(cmd, c.from, c.dst, 1, &region);
    }
    VkMemoryBarrier mb{};
    mb.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                       VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

// Everything. A picture has to be turned around for its copies, and back again.
void UploadBatch::copy_with(VkCommandBuffer cmd) {
    for (const Memory::Block& b : memory_.blocks_)
        vmaFlushAllocation(device_->allocator(), b.memory, 0, b.used);      // needed only where memory is not coherent
    if (!copies_.empty()) copy_buffers(cmd);
    copies_.clear();
    if (!others_.empty()) {
        for (const Other& o : others_) o.copy(cmd, o.from, o.offset);
        others_.clear();
        VkMemoryBarrier seen{};      // by every kind of shader, not only by those they thought of
        seen.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        seen.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        seen.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 1, &seen, 0, nullptr, 0, nullptr);
    }
    if (pictures_.empty()) return;

    std::vector<VkImageMemoryBarrier> turn;              // each picture once, however many parts of it there are
    for (const Picture& p : pictures_) {
        if (std::any_of(turn.begin(), turn.end(), [&](const VkImageMemoryBarrier& b) { return b.image == p.dst->image_; })) continue;
        VkImageMemoryBarrier b{};
        b.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout           = p.dst->filled_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image               = p.dst->image_;
        b.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        turn.push_back(b);
        p.dst->filled_ = true;
    }
    const auto count = static_cast<uint32_t>(turn.size());
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, count, turn.data());
    for (const Picture& p : pictures_) {
        VkBufferImageCopy region{};
        region.bufferOffset     = p.offset;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset      = {p.part.offset.x, p.part.offset.y, 0};
        region.imageExtent      = {p.part.extent.width, p.part.extent.height, 1};
        vkCmdCopyBufferToImage(cmd, p.from, p.dst->image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    for (VkImageMemoryBarrier& b : turn) {
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, count, turn.data());
    pictures_.clear();
}

UploadBatch::Memory UploadBatch::record(VkCommandBuffer cmd) {
    if (pending() > 0) copy_with(cmd);
    return std::exchange(memory_, Memory{});
}

bool UploadBatch::flush() {
    if (pending() == 0) return true;
    GWS_PROFILE_ZONE("mesh.upload_flush");
    const size_t copies = pending();
    VkDevice     vkdev  = device_->get_device();

    VkCommandBufferAllocateInfo ca{};
    ca.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ca.commandPool        = device_->get_command_pool();
    ca.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ca.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    const bool      ok  = vkAllocateCommandBuffers(vkdev, &ca, &cmd) == VK_SUCCESS;
    if (ok) {
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &begin);
        copy_with(cmd);
        vkEndCommandBuffer(cmd);

        VkSubmitInfo submit{};
        submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers    = &cmd;
        vkQueueSubmit(device_->get_graphics_queue(), 1, &submit, VK_NULL_HANDLE);
        { GWS_PROFILE_ZONE("mesh.upload_wait"); vkQueueWaitIdle(device_->get_graphics_queue()); }
        vkFreeCommandBuffers(vkdev, device_->get_command_pool(), 1, &cmd);
        spdlog::debug("UploadBatch: {} copies, 1 submit", copies);
    } else {
        spdlog::error("UploadBatch: no command buffer for {} copies -- what this batch was for holds nothing", copies);
        drop();
    }
    memory_ = {};
    return ok;
}

}  // namespace gws::renderer::gpu
