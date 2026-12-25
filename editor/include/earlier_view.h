#pragma once
/**
 * @file earlier_view.h
 * @brief What the camera saw a frame or two ago, and so what is behind something now.
 *
 * Every frame leaves a small picture of how far one could see in it (VulkanHzbCuller), one
 * for each frame in flight. The card finishes it a little later. A frame takes the newest
 * finished one, with the camera it was made with, before it collects anything to draw:
 * plants, water and solid things are asked by the same picture.
 */

#include "vulkan/hzb_test.h"
#include "vulkan/hzb_view.h"
#include "vulkan/vulkan_hzb_culler.h"
#include "vulkan/vulkan_render_graph.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <memory>

namespace schizo::editor {

class EarlierView {
public:
    using Culler = gws::renderer::gpu::VulkanHzbCuller;
    static constexpr uint32_t kSlots = Culler::kReadbackSlots;

    struct Camera {
        glm::mat4 view{1.0f}, proj{1.0f};
        glm::vec3 position{0.0f};
        bool      valid = false;
        glm::mat4 view_proj() const { return proj * view; }
    };

    /// None of the pictures says anything any more: another scene, another size.
    void forget() { for (Camera& c : kept_) c.valid = false; }
    /// The frame that has this slot makes no picture.
    void forget(uint32_t slot) { kept_[slot % kSlots].valid = false; }
    /// The frame that has this slot makes one, with this camera.
    void keep(uint32_t slot, const gws::renderer::gpu::CameraData& cam) { kept_[slot % kSlots] = {cam.view, cam.proj, cam.position, true}; }

    /// At the start of a frame: the picture of the frame before when the card has finished it
    /// (`last_done`), else the one before that, which this frame's own slot (`now`) still holds.
    /// `off`: nothing is to count as hidden (to compare). What was seen of another `scene` says
    /// nothing about this one.
    void choose(const std::shared_ptr<const void>& scene, Culler* culler, uint32_t last, bool last_done, uint32_t now, const gws::renderer::gpu::CameraData& cam, bool off = false) {
        if (scene_.lock() != scene) { forget(); scene_ = scene; }
        slot_ = -1;
        metres_ = 0.0f;
        from_ = {};
        moved_ = {};
        view_ = {};
        if (!culler) return;
        if (kept_[last % kSlots].valid && last_done) slot_ = static_cast<int>(last % kSlots);
        else if (kept_[now % kSlots].valid)          slot_ = static_cast<int>(now % kSlots);
        if (slot_ < 0) return;
        culler->pull_readback(static_cast<uint32_t>(slot_));
        // What it hid is still hidden however the camera has turned since; where it has moved to
        // says what may have come out (HzbMoved). It used to be left aside after a metre or 5
        // degrees, and flying over a map or looking round quickly drew everything. A jump is
        // another matter: that may be another scene.
        const Camera& was = kept_[static_cast<size_t>(slot_)];
        metres_ = glm::distance(cam.position, was.position);
        if (metres_ > 50.0f || !culler->cpu_hzb_valid() || off) return;
        from_ = was;
        moved_ = gws::renderer::gpu::hzb_moved(was.view, was.proj, cam.position);
        view_ = gws::renderer::gpu::HzbView(culler->cpu_hzb().data(), culler->readback_width(), culler->readback_height(),
                                            was.view, was.proj, cam.view, cam.proj);
    }

    /// The camera of the chosen picture; null when there is nothing to go by.
    const Camera* camera() const { return from_.valid ? &from_ : nullptr; }
    /// The picture asked for whole stretches: a block of plants, a river, a tile of a city.
    const gws::renderer::gpu::HzbView& view() const { return view_; }
    const gws::renderer::gpu::HzbMoved& moved() const { return moved_; }
    /// Its slot (-1: none), and how far the camera has come since.
    int   slot() const { return slot_; }
    float metres() const { return metres_; }
    /// The camera of a slot, valid or not.
    const Camera& of(int slot) const { return kept_[static_cast<size_t>(slot)]; }

private:
    std::array<Camera, kSlots>    kept_{};
    int                           slot_ = -1;
    float                         metres_ = 0.0f;
    std::weak_ptr<const void>     scene_;
    Camera                        from_;
    gws::renderer::gpu::HzbMoved  moved_;
    gws::renderer::gpu::HzbView   view_;
};

}  // namespace schizo::editor
