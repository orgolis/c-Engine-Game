/**
 * @file vulkan_environment_map.h
 * @brief HDR cubemap environment map — owned by the engine, sampled by the
 *        sky pass and (eventually) the IBL precompute passes.
 *
 * Two creation paths:
 *   - `create_procedural`: builds a simple zenith/horizon gradient cubemap
 *     on the CPU and uploads it. Default fallback when no `.hdr` asset
 *     exists. Cheap and lets the engine boot without external content.
 *   - `create_from_hdr`: loads an equirectangular HDR file via stb_image,
 *     uploads it as a 2D source texture, then dispatches a compute shader
 *     to project each face of the cubemap from that source.
 */
#pragma once

#include "gpu_memory.h"

#include <vulkan/vulkan.h>
#include <memory>
#include <string>
#include <cstdint>

namespace gws::renderer::gpu {

class VulkanDevice;

class VulkanEnvironmentMap {
public:
    /// The sky has this many dots along each side of its six faces, whatever it was made of, so
    /// another sky can take its place (reload). As BC6H that is 6 MB. A card without block
    /// compression gets kPlainFace as half floats, 12 MB.
    static constexpr uint32_t kFace = 1024, kPlainFace = 512;

    /// Build a procedural-gradient cubemap.
    static std::unique_ptr<VulkanEnvironmentMap> create_procedural(VulkanDevice* device);

    /// Load an equirectangular HDR file (any format stb_image supports —
    /// `.hdr`, `.exr` via add-on, etc.) and project it onto a cubemap.
    /// Returns nullptr on failure (file missing, decode error). The caller
    /// can fall back to `create_procedural`.
    static std::unique_ptr<VulkanEnvironmentMap> create_from_hdr(
        VulkanDevice* device,
        const std::string& path);

    VulkanEnvironmentMap() = default;
    ~VulkanEnvironmentMap();
    VulkanEnvironmentMap(const VulkanEnvironmentMap&) = delete;
    VulkanEnvironmentMap& operator=(const VulkanEnvironmentMap&) = delete;

    VkImageView get_view() const    { return cubemap_view_; }
    VkSampler   get_sampler() const { return sampler_; }
    uint32_t    get_face_size() const { return face_size_; }

    /// Bake the three IBL precompute textures from the base cubemap:
    ///   1. Diffuse-IBL irradiance cubemap (small, low-frequency convolution).
    ///   2. Prefiltered specular environment (GGX-importance-sampled, mip
    ///      chain encodes the roughness sweep).
    ///   3. BRDF integration LUT (Karis split-sum specular term).
    /// Idempotent — calling more than once does nothing after the first.
    /// Returns false if the bake failed (e.g. the cubemap was never built).
    bool bake_ibl(uint32_t irradiance_size   = 32,
                  uint32_t prefilter_size    = 256,
                  uint32_t prefilter_mips    = 5,
                  uint32_t brdf_lut_size     = 256);

    /// Live-swap the sky WITHOUT recreating the object: refills the base
    /// cubemap in place (so the same `get_view()`/`get_sampler()` handles stay
    /// valid — passes that bound them at create time, e.g. SSR/DDGI/water,
    /// need no rebind) and re-bakes the IBL textures. `hdr_path` empty (or a
    /// load failure) falls back to the procedural gradient. The IBL view
    /// handles DO change, so callers must re-push them to any pass that
    /// samples IBL (lighting/transparent) via their set_ibl_textures().
    /// Waits for device idle internally. Returns false only if the object was
    /// never constructed.
    bool reload(const std::string& hdr_path);

    bool        ibl_ready() const     { return ibl_baked_; }
    VkImageView get_irradiance_view() const  { return irradiance_view_; }
    VkImageView get_prefiltered_view() const { return prefiltered_view_; }
    VkImageView get_brdf_lut_view() const    { return brdf_lut_view_; }
    VkSampler   get_brdf_lut_sampler() const { return brdf_lut_sampler_; }
    uint32_t    get_prefilter_mips() const   { return prefilter_mips_; }

private:
    static std::unique_ptr<VulkanEnvironmentMap> empty(VulkanDevice* device);
    bool create_cubemap_image();
    bool create_source();       // the cube the light is made from, and the sky is packed from
    void destroy_source();
    bool finish_sky();          // source -> cubemap_image_
    bool fill(const std::string& hdr_path);      // false: it cannot be read, and nothing is changed
    bool create_sampler();
    bool build_from_equirect_buffer(const float* rgba_data,
                                     int src_width,
                                     int src_height);
    bool fill_with_gradient();
    bool bake_irradiance(uint32_t size);
    bool bake_prefiltered(uint32_t size, uint32_t mips);
    bool bake_brdf_lut(uint32_t size);
    void destroy();
    void destroy_ibl();   // tears down just the IBL images/views (for reload re-bake)

    VulkanDevice* device_   = nullptr;
    uint32_t      face_size_ = 0;

    VkImage        cubemap_image_  = VK_NULL_HANDLE;
    GpuMemory      cubemap_memory_ = VK_NULL_HANDLE;
    VkImageView    cubemap_view_   = VK_NULL_HANDLE;  // viewType = CUBE
    VkSampler      sampler_        = VK_NULL_HANDLE;
    bool           packed_         = false;           // cubemap_image_ is BC6H

    // Half floats, kFace and a level of half that size. Only there until the light is baked.
    VkImage        source_image_  = VK_NULL_HANDLE;
    GpuMemory      source_memory_ = VK_NULL_HANDLE;
    VkImageView    source_light_  = VK_NULL_HANDLE;   // viewType = CUBE, its second level

    // ---- IBL precompute outputs ------------------------------------
    bool ibl_baked_ = false;
    uint32_t prefilter_mips_ = 0;

    VkImage        irradiance_image_   = VK_NULL_HANDLE;
    GpuMemory      irradiance_memory_  = VK_NULL_HANDLE;
    VkImageView    irradiance_view_    = VK_NULL_HANDLE; // viewType = CUBE

    VkImage        prefiltered_image_  = VK_NULL_HANDLE;
    GpuMemory      prefiltered_memory_ = VK_NULL_HANDLE;
    VkImageView    prefiltered_view_   = VK_NULL_HANDLE; // viewType = CUBE, all mips

    VkImage        brdf_lut_image_     = VK_NULL_HANDLE;
    GpuMemory      brdf_lut_memory_    = VK_NULL_HANDLE;
    VkImageView    brdf_lut_view_      = VK_NULL_HANDLE; // viewType = 2D
    VkSampler      brdf_lut_sampler_   = VK_NULL_HANDLE;
};

} // namespace gws::renderer::gpu
