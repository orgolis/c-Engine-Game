// ============================================================================
// vulkan_water_waves.h -- the sea's waves on the GPU (W5.2, 0.9.31).
//
// Three patches of ocean (250 m, 37 m, 5.3 m), each 256 x 256, from a JONSWAP
// spectrum (water_fft.h): every frame the spectrum is turned to the time,
// summed by an inverse FFT (rows, then columns) and written as two tiled
// images the water samples -- the shift (x, height, z) and the slope (x, z).
// Compute only, outside any render pass; run once per frame, before the water
// and its caustics draw. The images stay in GENERAL (written by compute, read
// by the water's vertex and fragment stages).
// ============================================================================
#pragma once

#include "gpu_memory.h"

#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <atomic>
#include <cstdint>
#include <functional>

#include "water_fft.h"

namespace gws::renderer::gpu {

class VulkanDevice;

class VulkanWaterWaves {
public:
    VulkanWaterWaves() = default;
    ~VulkanWaterWaves() { destroy(); }
    VulkanWaterWaves(const VulkanWaterWaves&) = delete;
    VulkanWaterWaves& operator=(const VulkanWaterWaves&) = delete;

    bool initialize(VulkanDevice* device);
    void destroy();
    /// The waves at `time` (s); nothing when this time was already done. `step`
    /// (optional) is called as each step begins -- "spectrum", "ifft", "final",
    /// "readback" -- for the caller's GPU zones (main.cpp).
    void update(VkCommandBuffer cmd, float time, const std::function<void(const char*)>& step = {});
    bool ready() const { return ready_; }

    /// The water's shaders are handed these pictures even where no water has the FFT waves:
    /// gives them the layout those shaders expect. Outside a render pass; does nothing twice.
    void lay_out(VkCommandBuffer cmd);
    VkImageView disp_view() const { return disp_.view; }
    VkImageView slope_view() const { return slope_.view; }
    VkSampler   sampler() const { return sampler_; }
    /// Metres per patch (xyz), w = 1 once the images hold waves.
    glm::vec4 patches() const {
        return glm::vec4(spec_.patch[0], spec_.patch[1], spec_.patch[2], ready_ ? 1.0f : 0.0f);
    }
    /// For Play (floating, swimming): the shift (x, height, z) of the waves at
    /// `xz`, in the images' units (times 2 x wave height, as water.vert), with
    /// the patches stretched by `size` and weighted by `w` -- as the GPU drew
    /// them two frames ago (read back each frame). False until one is back.
    bool shift_at(const glm::vec2& xz, float size, const glm::vec3& w, glm::vec3& out) const;
    /// Copy the shift back every run while `on` (Play: 0.9.40). Off, it is copied
    /// only for a while after shift_at last asked -- it cost 0.27 ms of GPU a frame
    /// (1.5 MB to the CPU) for nothing in the editor.
    void set_readback(bool on) { readback_on_ = on; }

private:
    struct Image { VkImage image = VK_NULL_HANDLE; GpuMemory memory = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; };
    bool create_image(Image& im, VkFormat format, VkImageUsageFlags usage);
    void destroy_image(Image& im);

    VulkanDevice* device_ = nullptr;
    schizo::scene::water::WaveSpectrum spec_;
    float unit_scale_ = 1.0f;
    Image a_, b_, disp_, slope_;
    VkSampler             sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl_ = VK_NULL_HANDLE;
    VkDescriptorPool      pool_ = VK_NULL_HANDLE;
    VkDescriptorSet       set_ = VK_NULL_HANDLE;
    VkPipelineLayout      layout_ = VK_NULL_HANDLE;
    VkPipeline            spectrum_ = VK_NULL_HANDLE, ifft_ = VK_NULL_HANDLE, final_ = VK_NULL_HANDLE;
    bool  ready_ = false, laid_out_ = false;
    float last_time_ = -1e30f;
    // The shift images copied back for the CPU (a ring: frames in flight
    // read two runs back).
    static constexpr int kReadback = 3;
    VkBuffer       rb_[kReadback] = {};
    GpuMemory      rb_mem_[kReadback] = {};
    const void*    rb_ptr_[kReadback] = {};
    uint64_t       rb_run_[kReadback] = {~0ull, ~0ull, ~0ull};   // the run each slot holds
    uint64_t       runs_ = 0;
    bool           readback_on_ = false;
    static constexpr uint64_t kKeepRuns = 240;            // copied this long after an ask
    mutable std::atomic<uint64_t> asked_{~0ull};          // the run shift_at last asked at
};

}  // namespace gws::renderer::gpu
