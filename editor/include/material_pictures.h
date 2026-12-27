#pragma once

// The pictures of materials, read, unpacked and put into staging memory on workers.
//
// A 4K picture takes 100 ms or more to unpack. Done when its first object is drawn, a large map
// stood still for up to a second. So a material is drawn with its plain colours first, and gets
// its pictures when they are there, all of them at once (material_cache.h).

#include "vulkan/vulkan_scene_material.h"
#include "vulkan/vulkan_texture.h"
#include "vulkan/vulkan_texture_manager.h"
#include "vulkan/vulkan_upload_batch.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace gws::tasks { class TaskRunner; }

namespace schizo::editor {

class MaterialPictures {
public:
    /// One picture on its way. Whoever wants it holds it; when nobody does any more, it is not read.
    struct Coming {
        bool here = false;                                          ///< nothing more happens to it
        std::shared_ptr<gws::renderer::gpu::Texture> texture;       ///< with `here`: null when it cannot be read
    private:
        friend class MaterialPictures;
        std::string path;
        bool        srgb = false;
    };

    /// Without one everything is read at once, by whoever asks.
    void set_task_runner(gws::tasks::TaskRunner* tasks) { tasks_ = tasks; }
    bool on() const;

    std::shared_ptr<Coming> want(const std::string& path, bool srgb);

    /// Once a frame, outside a render pass and before anything is drawn: what the workers have
    /// finished goes to the card with these commands, and the next ones are read.
    void frame(VkCommandBuffer cmd, gws::renderer::gpu::VulkanDevice* device, gws::renderer::gpu::TextureManager* textures);

    /// What the pictures on their way to the screen may still need: it goes some frames later.
    void keep(std::unique_ptr<gws::renderer::gpu::Material> old);

    bool loading() const { return !next_.empty() || !reading_.empty(); }
    void clear();

private:
    struct Job;
    struct Gone {
        gws::renderer::gpu::UploadBatch::Memory               staging;
        std::shared_ptr<gws::renderer::gpu::Texture>          texture, other;
        std::unique_ptr<gws::renderer::gpu::Material>         material;
        uint64_t                                              frame = 0;
    };
    gws::tasks::TaskRunner* tasks_ = nullptr;
    std::unordered_map<std::string, std::weak_ptr<Coming>> known_;      // by path: one is read once
    std::deque<std::weak_ptr<Coming>>  next_;
    std::vector<std::shared_ptr<Job>>  reading_;
    std::deque<Gone>                   gone_;
    uint64_t                           frame_ = 0;
};

}  // namespace schizo::editor
