#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

#include <vulkan/vulkan.h>

typedef struct VmaAllocation_T* VmaAllocation;   // as vk_mem_alloc.h declares it

namespace gws::renderer::gpu {

class Texture;
class VulkanDevice;

/// Puts the data of meshes and pictures on the graphics card, of many at once.
///
/// Both live in the card's own memory, where only the card writes. So the bytes go into staging
/// memory, and the card copies them from there: those of a whole batch with one submit and one wait
/// (flush), or with the commands of the frame that is being recorded, and then nobody waits (record).
/// A submit and a wait for each mesh would be hundreds of them for a scene.
///
/// Several threads may put things into one batch at the same time. flush() and record() come after
/// all of them. A batch that goes out of scope with neither flushes itself.
class UploadBatch {
public:
    explicit UploadBatch(VulkanDevice* device) : device_(device) {}
    ~UploadBatch();

    UploadBatch(const UploadBatch&)            = delete;
    UploadBatch& operator=(const UploadBatch&) = delete;

    /// `size` bytes from `src` will be copied into `dst`. They are taken over now, so `src` may go
    /// afterwards. False: there is no memory for them. `tail`: more bytes, which follow them.
    bool stage(VkBuffer dst, const void* src, VkDeviceSize size, const void* tail = nullptr, VkDeviceSize tail_size = 0);
    /// The same for a part of a picture (Texture::create_empty) that fragment shaders read: where to
    /// write its dots, four bytes each, row by row. The first time it has to be all of the picture.
    /// Null: there is no memory. The picture has to live until flush() or record().
    uint8_t* stage(Texture& dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
    /// `size` bytes, and what the card does with them: `copy` gets the commands, the memory they are
    /// in and where they begin there. For what is not simply copied, a picture with its smaller ones.
    /// It has to leave everything as shaders read it.
    using CopyFn = std::function<void(VkCommandBuffer cmd, VkBuffer from, VkDeviceSize at)>;
    bool stage(const void* src, VkDeviceSize size, CopyFn copy);
    /// Room for this many bytes more, in one piece: for a caller that knows how many there will be.
    void reserve(size_t more_bytes);

    /// Upload everything queued and wait for it. False when that was not possible: what was made
    /// through this batch holds nothing then. With nothing queued it does nothing.
    bool flush();

    /// The staging memory of copies that were recorded. It has to live until the card has done them.
    class Memory {
    public:
        Memory() = default;
        ~Memory() { release(); }
        Memory(Memory&& o) noexcept;
        Memory& operator=(Memory&& o) noexcept;
    private:
        friend class UploadBatch;
        struct Block {
            VkBuffer      buffer = VK_NULL_HANDLE;
            VmaAllocation memory = nullptr;
            uint8_t*      at     = nullptr;
            VkDeviceSize  size   = 0, used = 0;
            void take(VkDeviceSize bytes) { used = (used + bytes + 15) / 16 * 16; if (used > size) used = size; }
        };
        void release();
        VulkanDevice*      device_ = nullptr;
        std::vector<Block> blocks_;
    };
    /// Upload everything queued with these commands, which must not be within a render pass. All that
    /// comes after it sees the new content.
    Memory record(VkCommandBuffer cmd);

    /// Forgets everything queued: what it was for is not wanted any more, or could not be made.
    void drop();

    /// How many copies are waiting. Used by tests and diagnostics.
    size_t pending() const { return copies_.size() + pictures_.size() + others_.size(); }
    /// How many bytes they are.
    VkDeviceSize bytes() const;

private:
    struct Copy {
        VkBuffer     dst    = VK_NULL_HANDLE;
        VkBuffer     from   = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        VkDeviceSize size   = 0;
    };
    struct Picture {
        Texture*     dst    = nullptr;
        VkBuffer     from   = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        VkRect2D     part{};
    };
    struct Other {
        CopyFn       copy;
        VkBuffer     from   = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
    };
    Memory::Block* make_room(VkDeviceSize size);
    void copy_with(VkCommandBuffer cmd);
    void copy_buffers(VkCommandBuffer cmd);

    VulkanDevice*        device_ = nullptr;
    std::mutex           mutex_;
    Memory               memory_;
    std::vector<Copy>    copies_;
    std::vector<Picture> pictures_;
    std::vector<Other>   others_;
};

}  // namespace gws::renderer::gpu
