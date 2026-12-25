/**
 * @file vulkan_shader_registry.h
 * @brief Shader registry and caching system for deferred rendering
 */

#pragma once

#include <vulkan/vulkan.h>
#include <string>
#include <unordered_map>
#include <memory>
#include <vector>
#include <cstdint>

namespace gws::renderer::gpu {

class VulkanDevice;

/**
 * @enum ShaderStage
 * @brief Shader stage types
 */
enum class ShaderStage {
    Vertex,
    Fragment,
    Geometry,
    Compute,
    TessControl,
    TessEval,
};

/**
 * @struct ShaderModule
 * @brief Compiled shader module
 */
struct ShaderModule {
    VkShaderModule handle = VK_NULL_HANDLE;
    std::string name;
    ShaderStage stage;
    std::vector<uint32_t> spirv_code;
};

/**
 * @struct PipelineShaders
 * @brief Collection of shaders for a graphics pipeline
 */
struct PipelineShaders {
    std::shared_ptr<ShaderModule> vertex;
    std::shared_ptr<ShaderModule> fragment;
    std::shared_ptr<ShaderModule> geometry;
};

/**
 * @class VulkanShaderRegistry
 * @brief Makes shader modules from the shipped SPIR-V, caches them, and makes pipelines
 */
class VulkanShaderRegistry {
public:
    VulkanShaderRegistry() = default;
    ~VulkanShaderRegistry();
    
    // Deleted copy operations
    VulkanShaderRegistry(const VulkanShaderRegistry&) = delete;
    VulkanShaderRegistry& operator=(const VulkanShaderRegistry&) = delete;
    
    // Allow move operations
    VulkanShaderRegistry(VulkanShaderRegistry&&) = default;
    VulkanShaderRegistry& operator=(VulkanShaderRegistry&&) = default;
    
    /**
     * @brief Initialize shader registry
     * @param device Vulkan device
     * @return True if successful
     */
    bool initialize(VulkanDevice* device);
    
    /**
     * @brief Get cached shader
     * @param name Shader name
     * @return Cached shader module or nullptr
     */
    std::shared_ptr<ShaderModule> get_shader(const std::string& name);
    
    /**
     * @brief Create graphics pipeline
     * @param shaders Pipeline shaders
     * @param layout Pipeline layout
     * @param render_pass Render pass
     * @return Created graphics pipeline
     */
    VkPipeline create_graphics_pipeline(const PipelineShaders& shaders,
                                       VkPipelineLayout layout,
                                       VkRenderPass render_pass);
    
    /**
     * @brief Create shader module from pre-compiled SPIR-V data.
     * The words come from a *_spirv.h header, made from the GLSL in tools/ by
     * tools/regen_spirv.py; shader_table.h lists them all.
     */
    std::shared_ptr<ShaderModule> create_from_spirv(const uint32_t* data,
                                                    uint32_t size_bytes,
                                                    ShaderStage stage,
                                                    const std::string& name);

    /**
     * @brief Clear shader cache
     */
    void clear_cache();

private:
    VulkanDevice* device_ = nullptr;
    std::unordered_map<std::string, std::shared_ptr<ShaderModule>> shader_cache_;
    
    // Helper functions
    VkShaderStageFlagBits stage_to_vk(ShaderStage stage);
    
    void cleanup_cache();
};

} // namespace gws::renderer::gpu
