/**
 * @file vulkan_g_buffer.cpp
 * @brief Vulkan G-Buffer implementation
 */

#include "vulkan_g_buffer.h"
#include "vulkan_indirect_draws.h"
#include "vulkan_device.h"
#include "vulkan_shader_registry.h"
#include "vulkan_scene_mesh.h"
#include "vulkan_scene_material.h"
#include "vulkan_terrain_material.h"
#include "vulkan_render_graph.h" // for DrawItem
#include "gbuffer_demo_spirv.h"   // pre-compiled SPIR-V fallback for GCC builds
#include "gbuffer_scene_spirv.h"  // pre-compiled SPIR-V fallback for GCC builds
#include "gbuffer_scene_instanced_spirv.h"  // instanced vertex stage (draw_items)
#include "gbuffer_scene_gpu_instances_spirv.h"  // GPU-culled instances
#include "vulkan_gpu_instances.h"
#include "foliage_voxel_spirv.h"         // far trees as voxel bricks
#include "gbuffer_terrain_spirv.h" // terrain splat-blend pipeline (SPIR-V)
#include "vulkan_occlusion_culler.h"
#include "vulkan_hzb_culler.h"
#include "culling.h" // Frustum for per-meshlet culling
#include "jobs/job_system.h"
#include "profiler/profiler.h"
#include <optional>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <array>
#include <unordered_map>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include "profiler/live_switches.h"   // debug switches, changeable live

namespace gws::renderer::gpu {

VulkanGBuffer::~VulkanGBuffer() {
    cleanup();
}

std::unique_ptr<VulkanGBuffer> VulkanGBuffer::create(VulkanDevice* device, 
                                                     const GBufferConfig& config) {
    GWS_PROFILE_ZONE("VulkanGBuffer::create");
    auto gbuffer = std::make_unique<VulkanGBuffer>();
    gbuffer->device_ = device;
    gbuffer->config_ = config;
    
    VkDevice vk_device = device->get_device();
    VkPhysicalDevice physical_device = device->get_physical_device();
    
    try {
        // The RGBA16F image template (the normal target copies it). There is no
        // position target any more: every reader rebuilds positions from depth (F5).
        VkImageCreateInfo pos_info{};
        pos_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        pos_info.imageType = VK_IMAGE_TYPE_2D;
        pos_info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        pos_info.extent = {config.width, config.height, 1};
        pos_info.mipLevels = 1;
        pos_info.arrayLayers = 1;
        pos_info.samples = VK_SAMPLE_COUNT_1_BIT;
        pos_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        pos_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        pos_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        
        
        // Create image view for position
        VkImageViewCreateInfo pos_view_info{};
        pos_view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        pos_view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        pos_view_info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        pos_view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        pos_view_info.subresourceRange.baseMipLevel = 0;
        pos_view_info.subresourceRange.levelCount = 1;
        pos_view_info.subresourceRange.baseArrayLayer = 0;
        pos_view_info.subresourceRange.layerCount = 1;
        
        
        // Create normal image (RGBA16F)
        VkImageCreateInfo norm_info = pos_info;
        if (vkCreateImage(vk_device, &norm_info, nullptr, &gbuffer->normal_image_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to create normal image");
        }
        
        VkMemoryRequirements norm_mem_reqs;
        vkGetImageMemoryRequirements(vk_device, gbuffer->normal_image_, &norm_mem_reqs);
        
        VkMemoryAllocateInfo norm_alloc{};
        norm_alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        norm_alloc.allocationSize = norm_mem_reqs.size;
        norm_alloc.memoryTypeIndex = device->find_memory_type(
            norm_mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        
        if (vkAllocateMemory(vk_device, &norm_alloc, nullptr, &gbuffer->normal_memory_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to allocate memory for normal image");
        }
        
        vkBindImageMemory(vk_device, gbuffer->normal_image_, gbuffer->normal_memory_, 0);
        
        VkImageViewCreateInfo norm_view_info = pos_view_info;
        norm_view_info.image = gbuffer->normal_image_;
        
        if (vkCreateImageView(vk_device, &norm_view_info, nullptr, &gbuffer->normal_view_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to create normal image view");
        }
        
        // Create albedo image (RGBA8)
        VkImageCreateInfo alb_info = pos_info;
        alb_info.format = VK_FORMAT_R8G8B8A8_UNORM;
        
        if (vkCreateImage(vk_device, &alb_info, nullptr, &gbuffer->albedo_image_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to create albedo image");
        }
        
        VkMemoryRequirements alb_mem_reqs;
        vkGetImageMemoryRequirements(vk_device, gbuffer->albedo_image_, &alb_mem_reqs);
        
        VkMemoryAllocateInfo alb_alloc{};
        alb_alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alb_alloc.allocationSize = alb_mem_reqs.size;
        alb_alloc.memoryTypeIndex = device->find_memory_type(
            alb_mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        
        if (vkAllocateMemory(vk_device, &alb_alloc, nullptr, &gbuffer->albedo_memory_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to allocate memory for albedo image");
        }
        
        vkBindImageMemory(vk_device, gbuffer->albedo_image_, gbuffer->albedo_memory_, 0);
        
        VkImageViewCreateInfo alb_view_info = pos_view_info;
        alb_view_info.image = gbuffer->albedo_image_;
        alb_view_info.format = VK_FORMAT_R8G8B8A8_UNORM;
        
        if (vkCreateImageView(vk_device, &alb_view_info, nullptr, &gbuffer->albedo_view_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to create albedo image view");
        }
        
        // Create material image (RGBA16F: emission is HDR -- an emissive surface
        // glows past white, which an 8-bit target clipped at 1.0)
        VkImageCreateInfo mat_info = alb_info;
        mat_info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        
        if (vkCreateImage(vk_device, &mat_info, nullptr, &gbuffer->material_image_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to create material image");
        }
        
        VkMemoryRequirements mat_mem_reqs;
        vkGetImageMemoryRequirements(vk_device, gbuffer->material_image_, &mat_mem_reqs);
        
        VkMemoryAllocateInfo mat_alloc{};
        mat_alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mat_alloc.allocationSize = mat_mem_reqs.size;
        mat_alloc.memoryTypeIndex = device->find_memory_type(
            mat_mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        
        if (vkAllocateMemory(vk_device, &mat_alloc, nullptr, &gbuffer->material_memory_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to allocate memory for material image");
        }
        
        vkBindImageMemory(vk_device, gbuffer->material_image_, gbuffer->material_memory_, 0);
        
        VkImageViewCreateInfo mat_view_info = alb_view_info;
        mat_view_info.image = gbuffer->material_image_;
        mat_view_info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        
        if (vkCreateImageView(vk_device, &mat_view_info, nullptr, &gbuffer->material_view_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to create material image view");
        }

        // Create the surface image (RGBA8): the shading model and its layer (0.9.2).
        {
            VkImageCreateInfo sur_info = alb_info;
            if (vkCreateImage(vk_device, &sur_info, nullptr, &gbuffer->surface_image_) != VK_SUCCESS)
                throw std::runtime_error("Failed to create surface image");
            VkMemoryRequirements sur_reqs;
            vkGetImageMemoryRequirements(vk_device, gbuffer->surface_image_, &sur_reqs);
            VkMemoryAllocateInfo sur_alloc{};
            sur_alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            sur_alloc.allocationSize = sur_reqs.size;
            sur_alloc.memoryTypeIndex = device->find_memory_type(sur_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (vkAllocateMemory(vk_device, &sur_alloc, nullptr, &gbuffer->surface_memory_) != VK_SUCCESS)
                throw std::runtime_error("Failed to allocate memory for surface image");
            vkBindImageMemory(vk_device, gbuffer->surface_image_, gbuffer->surface_memory_, 0);
            VkImageViewCreateInfo sur_view = alb_view_info;
            sur_view.image = gbuffer->surface_image_;
            if (vkCreateImageView(vk_device, &sur_view, nullptr, &gbuffer->surface_view_) != VK_SUCCESS)
                throw std::runtime_error("Failed to create surface image view");
        }
        
        // Create depth image
        VkImageCreateInfo depth_info = pos_info;
        depth_info.format = VK_FORMAT_D32_SFLOAT;
        depth_info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        
        if (vkCreateImage(vk_device, &depth_info, nullptr, &gbuffer->depth_image_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to create depth image");
        }
        
        VkMemoryRequirements depth_mem_reqs;
        vkGetImageMemoryRequirements(vk_device, gbuffer->depth_image_, &depth_mem_reqs);
        
        VkMemoryAllocateInfo depth_alloc{};
        depth_alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        depth_alloc.allocationSize = depth_mem_reqs.size;
        depth_alloc.memoryTypeIndex = device->find_memory_type(
            depth_mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        
        if (vkAllocateMemory(vk_device, &depth_alloc, nullptr, &gbuffer->depth_memory_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to allocate memory for depth image");
        }
        
        vkBindImageMemory(vk_device, gbuffer->depth_image_, gbuffer->depth_memory_, 0);
        
        VkImageViewCreateInfo depth_view_info = pos_view_info;
        depth_view_info.image = gbuffer->depth_image_;
        depth_view_info.format = VK_FORMAT_D32_SFLOAT;
        depth_view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        
        if (vkCreateImageView(vk_device, &depth_view_info, nullptr, &gbuffer->depth_view_) != VK_SUCCESS) {
            throw std::runtime_error("Failed to create depth image view");
        }
        
        // Create render pass
        gbuffer->create_render_pass();

        // Create framebuffer
        gbuffer->create_framebuffer();

        // Geometry pipelines + demo vertex buffer.
        gbuffer->shader_registry_ = std::make_unique<VulkanShaderRegistry>();
        if (!gbuffer->shader_registry_->initialize(device)) {
            throw std::runtime_error("Failed to initialize geometry shader registry");
        }
        gbuffer->create_demo_pipeline();
        gbuffer->create_demo_vertex_buffer();

        // Build the textured scene pipeline only when the caller supplied a
        // material descriptor set layout — without it the pipeline can't
        // bind material textures, so there's no point creating it.
        if (config.material_set_layout != VK_NULL_HANDLE) {
            gbuffer->create_scene_pipeline();
            // Terrain splat pipeline reuses the scene pipeline layout, so it
            // must be built after create_scene_pipeline().
            gbuffer->create_terrain_pipeline();
        }

        spdlog::info("VulkanGBuffer created: {}x{} (scene pipeline: {})",
                     config.width, config.height,
                     config.material_set_layout != VK_NULL_HANDLE ? "yes" : "no");
        return gbuffer;
        
    } catch (const std::exception& e) {
        spdlog::error("Failed to create VulkanGBuffer: {}", e.what());
        gbuffer->cleanup();
        return nullptr;
    }
}

void VulkanGBuffer::create_render_pass() {
    VkDevice vk_device = device_->get_device();

    // Normal, albedo, material, depth. There used to be a world-position
    // target in front (RGBA16F, 8 bytes a pixel written and read back by a
    // dozen passes); every reader now rebuilds positions from depth (F5).
    std::vector<VkAttachmentDescription> attachments(5);

    // Normal attachment
    attachments[0].format = VK_FORMAT_R16G16B16A16_SFLOAT;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // Albedo attachment
    attachments[1] = attachments[0];
    attachments[1].format = VK_FORMAT_R8G8B8A8_UNORM;

    // Material attachment (HDR emission)
    attachments[2] = attachments[1];
    attachments[2].format = VK_FORMAT_R16G16B16A16_SFLOAT;

    // Surface attachment (the shading model and its layer)
    attachments[3] = attachments[1];

    // Depth attachment
    attachments[4].format = VK_FORMAT_D32_SFLOAT;
    attachments[4].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[4].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[4].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[4].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[4].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[4].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[4].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

    VkAttachmentReference depth_ref{};
    depth_ref.attachment = 4;
    depth_ref.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference color_attachment_refs[kColorAttachments];
    for (uint32_t i = 0; i < kColorAttachments; ++i) {
        color_attachment_refs[i].attachment = i;
        color_attachment_refs[i].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = kColorAttachments;
    subpass.pColorAttachments = color_attachment_refs;
    subpass.pDepthStencilAttachment = &depth_ref;

    // Subpass dependency in. The targets are one set for both frames in
    // flight: this frame's clear must wait for the previous frame's writes to
    // them (its depth store at the late fragment tests) and for its reads of
    // them (the lighting pass, and compute -- reflections, the occlusion
    // pyramid -- which COLOR_ATTACHMENT_OUTPUT does not cover). Sync
    // validation: SYNC-HAZARD-WRITE-AFTER-WRITE on the depth layout transition.
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;

    VkRenderPassCreateInfo render_pass_info{};
    render_pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    render_pass_info.attachmentCount = static_cast<uint32_t>(attachments.size());
    render_pass_info.pAttachments = attachments.data();
    // And out: everything after this pass samples these targets (lighting,
    // AO, SSR, volumetrics, soft particles, the HZB build) or tests against
    // the depth. Without this, the implicit dependency ends at BOTTOM_OF_PIPE
    // with no memory access, so nothing after was ordered after the final
    // layout transitions (synchronization validation: read-after-write).
    VkSubpassDependency dependency_out{};
    dependency_out.srcSubpass = 0;
    dependency_out.dstSubpass = VK_SUBPASS_EXTERNAL;
    dependency_out.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependency_out.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                                  VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependency_out.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependency_out.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                   VK_ACCESS_TRANSFER_READ_BIT;
    const VkSubpassDependency dependencies[2] = {dependency, dependency_out};

    render_pass_info.subpassCount = 1;
    render_pass_info.pSubpasses = &subpass;
    render_pass_info.dependencyCount = 2;
    render_pass_info.pDependencies = dependencies;

    if (vkCreateRenderPass(vk_device, &render_pass_info, nullptr, &render_pass_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create G-Buffer render pass");
    }
}

void VulkanGBuffer::create_framebuffer() {
    VkDevice vk_device = device_->get_device();
    
    std::vector<VkImageView> attachments = {
        normal_view_,
        albedo_view_,
        material_view_,
        surface_view_,
        depth_view_
    };
    
    VkFramebufferCreateInfo framebuffer_info{};
    framebuffer_info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    framebuffer_info.renderPass = render_pass_;
    framebuffer_info.attachmentCount = static_cast<uint32_t>(attachments.size());
    framebuffer_info.pAttachments = attachments.data();
    framebuffer_info.width = config_.width;
    framebuffer_info.height = config_.height;
    framebuffer_info.layers = 1;
    
    if (vkCreateFramebuffer(vk_device, &framebuffer_info, nullptr, &framebuffer_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create G-Buffer framebuffer");
    }
}

void VulkanGBuffer::begin_geometry_pass(VkCommandBuffer cmd) {
    VkRenderPassBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin_info.renderPass = render_pass_;
    begin_info.framebuffer = framebuffer_;
    begin_info.renderArea.offset = {0, 0};
    begin_info.renderArea.extent = {config_.width, config_.height};
    
    std::vector<VkClearValue> clear_values(5);
    clear_values[0].color = {{0.0f, 0.0f, 1.0f, 0.0f}};  // Normal default (0, 0, 1)
    clear_values[1].color = {{0.04f, 0.04f, 0.04f, 0.0f}};  // Dark gray background
    // Layout per the scene fragment shader: (emissive.rgb, ao). emissive
    // must clear to 0 so the lighting pass doesn't add a phantom glow on
    // background pixels; ao clears to 1 so ambient * albedo still shows
    // through the un-drawn region (instead of multiplying to black).
    clear_values[2].color = {{0.0f, 0.0f, 0.0f, 1.0f}};  // (emissive=0, ao=1)
    clear_values[3].color = {{0.0f, 0.0f, 0.0f, 0.0f}};  // (a standard surface; every G-buffer shader writes it)
    clear_values[4].depthStencil = {1.0f, 0};
    
    begin_info.clearValueCount = static_cast<uint32_t>(clear_values.size());
    begin_info.pClearValues = clear_values.data();
    
    vkCmdBeginRenderPass(cmd, &begin_info, VK_SUBPASS_CONTENTS_INLINE);
}

void VulkanGBuffer::end_geometry_pass(VkCommandBuffer cmd) {
    vkCmdEndRenderPass(cmd);
}

namespace {

// Geometry-pass shaders. Vertex layout: pos (vec3), normal (vec3),
// albedo (vec3) — interleaved, packed tightly. The shader writes to all
// 4 G-Buffer color attachments; depth is implicit.
constexpr const char* kGeomVertSrc = R"GLSL(
#version 450
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inAlbedo;
layout(push_constant) uniform Constants {
    mat4 mvp;
    vec4 albedoMetallic; // overrides per-vertex albedo with this if alpha > 0; metallic = .a
} pc;
layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec3 outAlbedo;
layout(location = 3) out float outMetallic;
void main() {
    gl_Position = pc.mvp * vec4(inPosition, 1.0);
    outWorldPos = inPosition;
    outNormal   = inNormal;
    outAlbedo   = (pc.albedoMetallic.r + pc.albedoMetallic.g + pc.albedoMetallic.b > 0.0)
                     ? pc.albedoMetallic.rgb : inAlbedo;
    outMetallic = pc.albedoMetallic.a;
}
)GLSL";

constexpr const char* kGeomFragSrc = R"GLSL(
#version 450
layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inAlbedo;
layout(location = 3) in float inMetallic;
layout(location = 0) out vec4 outNormal;
layout(location = 1) out vec4 outAlbedo;
layout(location = 2) out vec4 outMaterial;
layout(location = 3) out vec4 outSurface;
void main() {
    outNormal   = vec4(normalize(inNormal), 0.5); // .a = roughness 0.5
    outAlbedo   = vec4(inAlbedo, inMetallic);
    outMaterial = vec4(0.0, 1.0, 0.0, 0.0);        // ID, AO, emission, reserved
    outSurface  = vec4(0.0, 0.0, 0.0, 128.0 / 255.0);  // a standard surface, reflectance 0.5
}
)GLSL";

// Hardcoded triangle: position + normal (facing camera) + per-vertex
// color so the smoke test gets a recognisable RGB pattern in the G-Buffer.
struct DemoVertex {
    float position[3];
    float normal[3];
    float albedo[3];
};

constexpr DemoVertex kDemoTriangle[3] = {
    {{ 0.0f,  0.6f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}},
    {{-0.6f, -0.6f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}},
    {{ 0.6f, -0.6f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}},
};

// ---------------- Scene pipeline shaders ----------------
// Vertex: position (vec3) + normal (vec3) + uv (vec2) + tangent (vec4).
// Fragment samples 5 per-material textures (set=1) and writes them into
// the G-Buffer attachments. World position comes through unchanged from
// the model matrix multiplication of the input position.
constexpr const char* kSceneVertSrc = R"GLSL(
#version 450
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec4 inTangent;
layout(push_constant) uniform PC {
    mat4 mvp;
    mat4 model;
} pc;
layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUV;
layout(location = 3) out vec3 outTangent;
layout(location = 4) out vec3 outBitangent;
void main() {
    vec4 wp     = pc.model * vec4(inPosition, 1.0);
    outWorldPos = wp.xyz;
    // Cheap normal-matrix approximation: use the model matrix's rotational
    // part. Fine for uniformly-scaled meshes; non-uniform scales need a
    // proper inverse-transpose, which we'll add when the scene system
    // tracks transform hierarchies.
    mat3 nrm    = mat3(pc.model);
    outNormal   = normalize(nrm * inNormal);
    outTangent  = normalize(nrm * inTangent.xyz);
    outBitangent = normalize(cross(outNormal, outTangent) * inTangent.w);
    outUV       = inUV;
    gl_Position = pc.mvp * vec4(inPosition, 1.0);
}
)GLSL";

constexpr const char* kSceneFragSrc = R"GLSL(
#version 450
layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec3 inTangent;
layout(location = 4) in vec3 inBitangent;

layout(set = 1, binding = 0) uniform MaterialUBO {
    vec4  base_color_factor;
    float metallic_factor;
    float roughness_factor;
    float occlusion_strength;
    float normal_scale;
    vec4  emissive_factor;
} mat;
layout(set = 1, binding = 1) uniform sampler2D albedoMap;
layout(set = 1, binding = 2) uniform sampler2D normalMap;
layout(set = 1, binding = 3) uniform sampler2D mrMap; // green=R, blue=M (glTF)
layout(set = 1, binding = 4) uniform sampler2D aoMap;
layout(set = 1, binding = 5) uniform sampler2D emissiveMap;

layout(location = 0) out vec4 outNormalRoughness;
layout(location = 1) out vec4 outAlbedoMetallic;
layout(location = 2) out vec4 outMaterial;
layout(location = 3) out vec4 outSurface;   // (the shipped tools/gbuffer_scene.frag packs the material's layer)

void main() {
    vec4 base = texture(albedoMap, inUV) * mat.base_color_factor;

    // Alpha cutout. emissive_factor.a doubles as alpha_cutoff (set on the
    // CPU side via EntityMaterialCache when the MeshRendererComponent has
    // its "Transparent" flag on). Cutoff == 0 means "opaque, no discard"
    // so opaque materials are unaffected.
    float alpha_cutoff = mat.emissive_factor.a;
    if (alpha_cutoff > 0.0 && base.a < alpha_cutoff) discard;

    vec3 nmap = texture(normalMap, inUV).xyz * 2.0 - 1.0;
    nmap.xy *= mat.normal_scale;
    mat3 TBN = mat3(normalize(inTangent), normalize(inBitangent), normalize(inNormal));
    vec3 N   = normalize(TBN * nmap);

    vec3 mr  = texture(mrMap, inUV).rgb;
    float roughness = clamp(mr.g * mat.roughness_factor, 0.04, 1.0);
    float metallic  = clamp(mr.b * mat.metallic_factor, 0.0, 1.0);

    // AO and emissive use additive / multiplier combine so the per-material
    // factors are visible without an asset texture (default textures are
    // white / black respectively, which would otherwise zero either signal
    // out via the strict glTF combine).
    float ao   = texture(aoMap, inUV).r * mat.occlusion_strength;
    vec3  emis = mat.emissive_factor.rgb + texture(emissiveMap, inUV).rgb;

    outNormalRoughness  = vec4(N, roughness);
    outAlbedoMetallic   = vec4(base.rgb, metallic);
    // Pack emissive RGB + AO into the 4th attachment. Previously this
    // stored emissive *luminance* only, so coloured glows were impossible
    // and the lighting pass never sampled it anyway.
    outMaterial         = vec4(emis, ao);
    outSurface          = vec4(0.0, 0.0, 0.0, 128.0 / 255.0);
}
)GLSL";

// 80-byte push constant block: mat4 mvp + mat4 model. Under 128-byte spec
// guarantee. Vertex stage only — fragment reads from the material UBO.
struct ScenePushConstants {
    glm::mat4 mvp;
    glm::mat4 model;
};

} // namespace

void VulkanGBuffer::create_demo_pipeline() {
    VkDevice vk_device = device_->get_device();

    auto vert = shader_registry_->compile_glsl(kGeomVertSrc, ShaderStage::Vertex,   "gbuffer_demo.vert");
    if (!vert) {
        vert = shader_registry_->create_from_spirv(kGBufferDemoVertSpv, kGBufferDemoVertSpv_size,
                                                   ShaderStage::Vertex, "gbuffer_demo.vert");
    }
    auto frag = shader_registry_->compile_glsl(kGeomFragSrc, ShaderStage::Fragment, "gbuffer_demo.frag");
    if (!frag) {
        frag = shader_registry_->create_from_spirv(kGBufferDemoFragSpv, kGBufferDemoFragSpv_size,
                                                   ShaderStage::Fragment, "gbuffer_demo.frag");
    }
    if (!vert || !frag) {
        throw std::runtime_error("Failed to compile geometry-pass shaders");
    }

    VkPushConstantRange push_range{};
    push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    push_range.offset     = 0;
    push_range.size       = sizeof(GeometryPushConstants);

    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount         = 0;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges    = &push_range;
    if (vkCreatePipelineLayout(vk_device, &layout_info, nullptr, &demo_pipeline_layout_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create geometry pipeline layout");
    }

    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert->handle;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag->handle;
    stages[1].pName  = "main";

    VkVertexInputBindingDescription binding{};
    binding.binding   = 0;
    binding.stride    = sizeof(DemoVertex);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    std::array<VkVertexInputAttributeDescription, 3> attrs{};
    attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(DemoVertex, position)};
    attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(DemoVertex, normal)};
    attrs[2] = {2, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(DemoVertex, albedo)};

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount   = 1;
    vi.pVertexBindingDescriptions      = &binding;
    vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(attrs.size());
    vi.pVertexAttributeDescriptions    = attrs.data();

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    std::array<VkDynamicState, 2> dyn_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = static_cast<uint32_t>(dyn_states.size());
    dyn.pDynamicStates    = dyn_states.data();

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount  = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode    = VK_CULL_MODE_NONE;     // Demo triangle's winding can vary
    rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable  = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp   = VK_COMPARE_OP_LESS;

    // 4 color attachments, no blending.
    std::array<VkPipelineColorBlendAttachmentState, kColorAttachments> cbas{};
    for (auto& cba : cbas) {
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                             VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        cba.blendEnable    = VK_FALSE;
    }
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = static_cast<uint32_t>(cbas.size());
    cb.pAttachments    = cbas.data();

    VkGraphicsPipelineCreateInfo info{};
    info.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount          = static_cast<uint32_t>(stages.size());
    info.pStages             = stages.data();
    info.pVertexInputState   = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState      = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState   = &ms;
    info.pDepthStencilState  = &ds;
    info.pColorBlendState    = &cb;
    info.pDynamicState       = &dyn;
    info.layout              = demo_pipeline_layout_;
    info.renderPass          = render_pass_;
    info.subpass             = 0;
    if (vkCreateGraphicsPipelines(vk_device, VK_NULL_HANDLE, 1, &info, nullptr,
                                  &demo_pipeline_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create geometry pipeline");
    }
}

void VulkanGBuffer::create_scene_pipeline() {
    VkDevice vk_device = device_->get_device();

    auto vert = shader_registry_->compile_glsl(kSceneVertSrc, ShaderStage::Vertex,   "gbuffer_scene.vert");
    if (!vert) {
        vert = shader_registry_->create_from_spirv(kGBufferSceneVertSpv, kGBufferSceneVertSpv_size,
                                                   ShaderStage::Vertex, "gbuffer_scene.vert");
    }
    auto frag = shader_registry_->compile_glsl(kSceneFragSrc, ShaderStage::Fragment, "gbuffer_scene.frag");
    if (!frag) {
        frag = shader_registry_->create_from_spirv(kGBufferSceneFragSpv, kGBufferSceneFragSpv_size,
                                                   ShaderStage::Fragment, "gbuffer_scene.frag");
    }
    if (!vert || !frag) {
        throw std::runtime_error("Failed to compile scene-pass shaders");
    }

    VkPushConstantRange push_range{};
    push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    push_range.offset     = 0;
    push_range.size       = sizeof(ScenePushConstants);

    // set=0 unused, set=1 = per-material descriptor set (caller-supplied layout).
    // The pipeline layout requires set=0 to exist if we want to bind set=1, so
    // we declare a single layout slot at index 1. Vulkan accepts a layout with
    // any leading sets unset *as long as we don't reference them in shaders*.
    // We do: shaders only reference set=1, so we pass a 2-entry array with
    // set=0 = per-frame uniforms, set=1 = the material layout.
    //
    // Set 0 was an empty placeholder until v0.7.11: created only so the
    // material could sit at set 1, then destroyed on the next line. It carries
    // the camera position now, which the vertex push block has no room for --
    // that block is { mat4 mvp; mat4 model; }, exactly Vulkan's 128-byte floor.
    if (!create_frame_resources(vk_device)) {
        throw std::runtime_error("Failed to create per-frame descriptor resources for scene pipeline");
    }

    std::array<VkDescriptorSetLayout, 2> set_layouts = { frame_set_layout_, config_.material_set_layout };

    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount         = static_cast<uint32_t>(set_layouts.size());
    layout_info.pSetLayouts            = set_layouts.data();
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges    = &push_range;
    if (vkCreatePipelineLayout(vk_device, &layout_info, nullptr, &scene_pipeline_layout_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create scene pipeline layout");
    }
    // frame_set_layout_ is NOT destroyed here. The old empty layout could be,
    // because a pipeline layout copies what it needs; this one is still needed
    // to allocate and bind the set every frame.

    scene_pipeline_back_ = build_scene_variant(vert->handle, frag->handle,
                                               VK_CULL_MODE_BACK_BIT);
    if (scene_pipeline_back_ == VK_NULL_HANDLE)
        throw std::runtime_error("Failed to create scene pipeline (back-cull)");

    scene_pipeline_none_ = build_scene_variant(vert->handle, frag->handle,
                                               VK_CULL_MODE_NONE);
    if (scene_pipeline_none_ == VK_NULL_HANDLE)
        throw std::runtime_error("Failed to create scene pipeline (no-cull)");

    if (device_->depth_clamp_enabled()) {
        scene_pipeline_back_clamp_ = build_scene_variant(vert->handle, frag->handle, VK_CULL_MODE_BACK_BIT,
                                                         VK_NULL_HANDLE, true);
        scene_pipeline_none_clamp_ = build_scene_variant(vert->handle, frag->handle, VK_CULL_MODE_NONE,
                                                         VK_NULL_HANDLE, true);
    }

    // Kept so a material-graph variant reuses the EXACT vertex stage. A graph
    // only ever replaces the fragment shader; a different vertex stage would
    // change the interface the fragment stage expects.
    scene_vert_module_    = vert->handle;
    scene_vert_keepalive_ = std::static_pointer_cast<void>(vert);
    scene_frag_module_    = frag->handle;
    scene_frag_keepalive_ = std::static_pointer_cast<void>(frag);

    // Optional: without it every draw takes the per-object path, as before.
    if (!create_instancing(vk_device, frag->handle)) {
        spdlog::warn("[gbuffer] instanced scene pipeline unavailable; drawing per object");
        destroy_instancing(vk_device);
    }
}

bool VulkanGBuffer::create_instancing(VkDevice vk_device, VkShaderModule scene_frag) {
    VkDescriptorSetLayoutBinding b{};
    b.binding         = 0;
    b.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    b.descriptorCount = 1;
    b.stageFlags      = VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 1;
    li.pBindings    = &b;
    if (vkCreateDescriptorSetLayout(vk_device, &li, nullptr, &instance_set_layout_) != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize ps{};
    ps.type            = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    ps.descriptorCount = kInstanceRing;
    VkDescriptorPoolCreateInfo pi{};
    pi.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets       = kInstanceRing;
    pi.poolSizeCount = 1;
    pi.pPoolSizes    = &ps;
    if (vkCreateDescriptorPool(vk_device, &pi, nullptr, &instance_pool_) != VK_SUCCESS) return false;
    for (auto& slot : instance_slots_) {
        VkDescriptorSetAllocateInfo ai{};
        ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool     = instance_pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts        = &instance_set_layout_;
        if (vkAllocateDescriptorSets(vk_device, &ai, &slot.set) != VK_SUCCESS) return false;
    }

    // Sets 0 and 1 and the push range exactly as the scene layout: that is
    // what keeps the frame and material sets valid across a switch between
    // the per-object and instanced pipelines.
    VkPushConstantRange push_range{};
    push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    push_range.offset     = 0;
    push_range.size       = sizeof(ScenePushConstants);
    const std::array<VkDescriptorSetLayout, 3> set_layouts = {
        frame_set_layout_, config_.material_set_layout, instance_set_layout_ };
    VkPipelineLayoutCreateInfo lci{};
    lci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    lci.setLayoutCount         = static_cast<uint32_t>(set_layouts.size());
    lci.pSetLayouts            = set_layouts.data();
    lci.pushConstantRangeCount = 1;
    lci.pPushConstantRanges    = &push_range;
    if (vkCreatePipelineLayout(vk_device, &lci, nullptr, &instanced_pipeline_layout_) != VK_SUCCESS)
        return false;

    // Precompiled only: tools/gbuffer_scene_instanced.vert is its one source,
    // pinned to this SPIR-V by shadersource_check.
    auto vert = shader_registry_->create_from_spirv(
        kGBufferSceneInstancedVertSpv, kGBufferSceneInstancedVertSpv_size,
        ShaderStage::Vertex, "gbuffer_scene_instanced.vert");
    if (!vert) return false;
    instanced_vert_keepalive_ = std::static_pointer_cast<void>(vert);

    instanced_pipeline_back_ = build_scene_variant(vert->handle, scene_frag, VK_CULL_MODE_BACK_BIT,
                                                   instanced_pipeline_layout_);
    instanced_pipeline_none_ = build_scene_variant(vert->handle, scene_frag, VK_CULL_MODE_NONE,
                                                   instanced_pipeline_layout_);
    return instanced_pipeline_back_ != VK_NULL_HANDLE && instanced_pipeline_none_ != VK_NULL_HANDLE;
}

bool VulkanGBuffer::ensure_instance_capacity(InstanceSlot& slot, VkDeviceSize bytes) {
    if (bytes <= slot.capacity && slot.mapped != nullptr) return true;
    VkDevice vk_device = device_->get_device();
    // Safe without waiting: this slot was last read three frames ago (see the
    // header), and only this frame's slot is ever replaced.
    if (slot.mapped)            { vkUnmapMemory(vk_device, slot.memory); slot.mapped = nullptr; }
    if (slot.buffer)            { vkDestroyBuffer(vk_device, slot.buffer, nullptr); slot.buffer = VK_NULL_HANDLE; }
    if (slot.memory)            { vkFreeMemory(vk_device, slot.memory, nullptr);    slot.memory = VK_NULL_HANDLE; }
    slot.capacity = 0;

    const VkDeviceSize size = std::max<VkDeviceSize>(bytes + bytes / 2, 64 * 1024);
    VkBufferCreateInfo bi{};
    bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size        = size;
    bi.usage       = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk_device, &bi, nullptr, &slot.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk_device, slot.buffer, &req);
    VkMemoryAllocateInfo mi{};
    mi.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mi.allocationSize  = req.size;
    mi.memoryTypeIndex = device_->find_memory_type(
        req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(vk_device, &mi, nullptr, &slot.memory) != VK_SUCCESS) return false;
    vkBindBufferMemory(vk_device, slot.buffer, slot.memory, 0);
    if (vkMapMemory(vk_device, slot.memory, 0, size, 0, &slot.mapped) != VK_SUCCESS) return false;
    slot.capacity = size;

    VkDescriptorBufferInfo bufi{};
    bufi.buffer = slot.buffer;
    bufi.offset = 0;
    bufi.range  = VK_WHOLE_SIZE;
    VkWriteDescriptorSet w{};
    w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet          = slot.set;
    w.dstBinding      = 0;
    w.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w.descriptorCount = 1;
    w.pBufferInfo     = &bufi;
    vkUpdateDescriptorSets(vk_device, 1, &w, 0, nullptr);
    return true;
}

bool VulkanGBuffer::enable_gpu_instances(VkDescriptorSetLayout draw_set_layout) {
    if (gpu_inst_back_ && gpu_inst_none_) return true;
    if (gpu_inst_failed_ || draw_set_layout == VK_NULL_HANDLE || scene_frag_module_ == VK_NULL_HANDLE) return false;
    gpu_inst_failed_ = true;   // until it fully succeeds
    VkDevice vk_device = device_->get_device();
    // Sets 0 and 1 and the push range as the scene layout (see create_instancing).
    VkPushConstantRange push_range{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(ScenePushConstants)};
    const std::array<VkDescriptorSetLayout, 3> set_layouts = {
        frame_set_layout_, config_.material_set_layout, draw_set_layout };
    VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    lci.setLayoutCount = static_cast<uint32_t>(set_layouts.size());
    lci.pSetLayouts = set_layouts.data();
    lci.pushConstantRangeCount = 1;
    lci.pPushConstantRanges = &push_range;
    if (vkCreatePipelineLayout(vk_device, &lci, nullptr, &gpu_inst_layout_) != VK_SUCCESS) return false;
    auto vert = shader_registry_->create_from_spirv(
        kGBufferSceneGpuInstancesVertSpv, kGBufferSceneGpuInstancesVertSpv_size,
        ShaderStage::Vertex, "gbuffer_scene_instanced.vert (GWS_GPU_INSTANCES)");
    if (!vert) return false;
    gpu_inst_vert_keepalive_ = std::static_pointer_cast<void>(vert);
    // Its fragment stage dissolves an instance across a LOD switch (0.9.15).
    auto frag = shader_registry_->create_from_spirv(
        kGBufferSceneGpuInstancesFragSpv, kGBufferSceneGpuInstancesFragSpv_size,
        ShaderStage::Fragment, "gbuffer_scene.frag (GWS_GPU_INSTANCES)");
    if (!frag) return false;
    gpu_inst_frag_keepalive_ = std::static_pointer_cast<void>(frag);
    gpu_inst_back_ = build_scene_variant(vert->handle, frag->handle, VK_CULL_MODE_BACK_BIT, gpu_inst_layout_);
    gpu_inst_none_ = build_scene_variant(vert->handle, frag->handle, VK_CULL_MODE_NONE, gpu_inst_layout_);
    if (!gpu_inst_back_ || !gpu_inst_none_) return false;
    // Voxel bricks (0.9.15): their own stages, the same state; drawn from both sides.
    auto vvert = shader_registry_->create_from_spirv(kFoliageVoxelVertSpv, kFoliageVoxelVertSpv_size,
                                                     ShaderStage::Vertex, "foliage_voxel.vert");
    auto vfrag = shader_registry_->create_from_spirv(kFoliageVoxelFragSpv, kFoliageVoxelFragSpv_size,
                                                     ShaderStage::Fragment, "foliage_voxel.frag");
    if (vvert && vfrag) {
        gpu_voxel_keepalive_[0] = std::static_pointer_cast<void>(vvert);
        gpu_voxel_keepalive_[1] = std::static_pointer_cast<void>(vfrag);
        gpu_inst_voxel_ = build_scene_variant(vvert->handle, vfrag->handle, VK_CULL_MODE_NONE, gpu_inst_layout_);
    }
    if (!gpu_inst_voxel_) spdlog::warn("[gbuffer] the voxel brick pipeline could not be built; far voxel trees are not drawn");
    gpu_inst_failed_ = false;
    gpu_inst_set_layout_ = draw_set_layout;
    return true;
}

void VulkanGBuffer::draw_gpu_instances(VkCommandBuffer cmd, const GpuInstances& gi, const glm::mat4& view_proj,
                                       uint32_t* out_draw_calls) {
    if (!gpu_inst_back_ || !gpu_inst_none_ || !gi.has_draws()) return;
    VkDescriptorSet ds = gi.draw_set();
    VkPipeline last_pipeline = VK_NULL_HANDLE;
    const Material* last_material = nullptr;
    const Mesh* last_mesh = nullptr;
    for (uint32_t i = 0; i < gi.bucket_count(); ++i) {
        const uint32_t base = gi.base(0, i);
        if (base == UINT32_MAX) continue;
        const auto& b = gi.bucket(i);
        if (!b.mesh || !b.material) continue;
        VkPipeline pipe = b.voxel ? gpu_inst_voxel_ : b.double_sided ? gpu_inst_none_ : gpu_inst_back_;
        if (pipe == VK_NULL_HANDLE) continue;
        if (pipe != last_pipeline) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            if (last_pipeline == VK_NULL_HANDLE) {
                if (frame_set_ != VK_NULL_HANDLE)
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu_inst_layout_, 0, 1, &frame_set_, 0, nullptr);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gpu_inst_layout_, 2, 1, &ds, 0, nullptr);
            }
            last_pipeline = pipe;
        }
        if (b.material != last_material) { b.material->bind(cmd, gpu_inst_layout_, 1); last_material = b.material; }
        if (b.mesh != last_mesh) { b.mesh->bind(cmd); last_mesh = b.mesh; }
        glm::mat4 pcs[2];
        GpuInstances::push_constants(view_proj, b, base, pcs);
        vkCmdPushConstants(cmd, gpu_inst_layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pcs, pcs);
        vkCmdDrawIndexedIndirect(cmd, gi.commands(), gi.command_offset(0, i), 1, sizeof(VkDrawIndexedIndirectCommand));
        if (out_draw_calls) ++(*out_draw_calls);
    }
}

void VulkanGBuffer::destroy_instancing(VkDevice vk_device) {
    if (gpu_inst_back_) vkDestroyPipeline(vk_device, gpu_inst_back_, nullptr);
    if (gpu_inst_none_) vkDestroyPipeline(vk_device, gpu_inst_none_, nullptr);
    if (gpu_inst_voxel_) vkDestroyPipeline(vk_device, gpu_inst_voxel_, nullptr);
    gpu_inst_voxel_ = VK_NULL_HANDLE;
    if (gpu_inst_layout_) vkDestroyPipelineLayout(vk_device, gpu_inst_layout_, nullptr);
    gpu_inst_back_ = gpu_inst_none_ = VK_NULL_HANDLE;
    gpu_inst_layout_ = VK_NULL_HANDLE;
    if (instanced_pipeline_back_) vkDestroyPipeline(vk_device, instanced_pipeline_back_, nullptr);
    if (instanced_pipeline_none_) vkDestroyPipeline(vk_device, instanced_pipeline_none_, nullptr);
    if (instanced_pipeline_layout_) vkDestroyPipelineLayout(vk_device, instanced_pipeline_layout_, nullptr);
    instanced_pipeline_back_ = instanced_pipeline_none_ = VK_NULL_HANDLE;
    instanced_pipeline_layout_ = VK_NULL_HANDLE;
    for (auto& slot : instance_slots_) {
        if (slot.mapped) vkUnmapMemory(vk_device, slot.memory);
        if (slot.buffer) vkDestroyBuffer(vk_device, slot.buffer, nullptr);
        if (slot.memory) vkFreeMemory(vk_device, slot.memory, nullptr);
        slot = InstanceSlot{};
    }
    if (instance_pool_)       vkDestroyDescriptorPool(vk_device, instance_pool_, nullptr);
    if (instance_set_layout_) vkDestroyDescriptorSetLayout(vk_device, instance_set_layout_, nullptr);
    instance_pool_       = VK_NULL_HANDLE;
    instance_set_layout_ = VK_NULL_HANDLE;
    instanced_vert_keepalive_.reset();
}

// The stock pipelines and any material-graph variant are built from the SAME
// state. Extracted rather than copied: a graph pipeline differing from the
// stock one in depth compare, blend state or vertex layout would render
// subtly differently for a reason nobody would think to look for, and a copy
// drifts the first time either side is touched.
VkPipeline VulkanGBuffer::build_scene_variant(VkShaderModule vert, VkShaderModule frag,
                                              VkCullModeFlags cull, VkPipelineLayout layout,
                                              bool depth_clamp) {
    VkDevice vk_device = device_->get_device();

    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName  = "main";

    auto binding = Mesh::vertex_binding();
    auto attrs   = Mesh::vertex_attributes();

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount   = 1;
    vi.pVertexBindingDescriptions      = &binding;
    vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(attrs.size());
    vi.pVertexAttributeDescriptions    = attrs.data();

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    std::array<VkDynamicState, 2> dyn_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = static_cast<uint32_t>(dyn_states.size());
    dyn.pDynamicStates    = dyn_states.data();

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount  = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    // cullMode is overridden per-variant below (back / none).
    rs.cullMode    = VK_CULL_MODE_BACK_BIT;
    rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable  = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp   = VK_COMPARE_OP_LESS;

    std::array<VkPipelineColorBlendAttachmentState, kColorAttachments> cbas{};
    for (auto& cba : cbas) {
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                             VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        cba.blendEnable    = VK_FALSE;
    }
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = static_cast<uint32_t>(cbas.size());
    cb.pAttachments    = cbas.data();

    VkGraphicsPipelineCreateInfo info{};
    info.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount          = static_cast<uint32_t>(stages.size());
    info.pStages             = stages.data();
    info.pVertexInputState   = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState      = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState   = &ms;
    info.pDepthStencilState  = &ds;
    info.pColorBlendState    = &cb;
    info.pDynamicState       = &dyn;
    info.layout              = layout != VK_NULL_HANDLE ? layout : scene_pipeline_layout_;
    info.renderPass          = render_pass_;
    info.subpass             = 0;

    rs.cullMode = cull;
    rs.depthClampEnable = depth_clamp ? VK_TRUE : VK_FALSE;

    VkPipeline out = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(vk_device, VK_NULL_HANDLE, 1, &info, nullptr, &out)
            != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return out;
}


VkPipeline VulkanGBuffer::create_material_graph_pipeline(const uint32_t* spirv, size_t bytes) {
    if (!spirv || bytes < 4 || scene_vert_module_ == VK_NULL_HANDLE) return VK_NULL_HANDLE;

    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = bytes;
    mi.pCode    = spirv;

    VkShaderModule frag = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device_->get_device(), &mi, nullptr, &frag) != VK_SUCCESS) {
        spdlog::error("[shadergraph] the generated SPIR-V was rejected as a shader module");
        return VK_NULL_HANDLE;
    }

    // Back-face culling, matching the stock primitive/glTF variant. Quietly
    // disabling culling here would make graph materials look different from
    // normal ones for a reason unrelated to the graph.
    VkPipeline p = build_scene_variant(scene_vert_module_, frag, VK_CULL_MODE_BACK_BIT);

    // The module can go as soon as the pipeline exists -- Vulkan copies what it
    // needs at creation time.
    vkDestroyShaderModule(device_->get_device(), frag, nullptr);

    if (p == VK_NULL_HANDLE) {
        spdlog::error("[shadergraph] pipeline creation failed for the generated shader");
        return VK_NULL_HANDLE;
    }
    spdlog::info("[shadergraph] material pipeline built from a graph");
    return p;
}

void VulkanGBuffer::create_terrain_pipeline() {
    VkDevice vk_device = device_->get_device();

    // Terrain needs its own PIPELINE LAYOUT, not just its own pipeline: its
    // fragment shader declares fourteen bindings at set=1 (splat map + albedo,
    // normal and metal/rough for each of four layers) where the scene shader
    // declares six. Descriptor set layouts are only compatible when their
    // bindings match exactly, so sharing scene_pipeline_layout_ — as this
    // pipeline used to — is no longer possible.
    //
    // Without a terrain layout there is nothing to build. Returning leaves
    // terrain_pipeline_ null, and draw_items then routes terrain draws through
    // the scene pipeline: untextured terrain is a much better failure than
    // invisible terrain.
    if (config_.terrain_set_layout == VK_NULL_HANDLE) {
        spdlog::warn("VulkanGBuffer: no terrain descriptor layout supplied; terrain "
                     "will render through the standard scene pipeline (untextured)");
        return;
    }

    {
        VkPushConstantRange push_range{};
        push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        push_range.offset     = 0;
        push_range.size       = sizeof(ScenePushConstants);

        // set=0 is empty, exactly as in the scene layout, so the vertex stage
        // and push-constant block stay identical between the two pipelines.
        VkDescriptorSetLayoutCreateInfo empty_info{};
        empty_info.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        empty_info.bindingCount = 0;
        VkDescriptorSetLayout empty_layout = VK_NULL_HANDLE;
        if (vkCreateDescriptorSetLayout(vk_device, &empty_info, nullptr, &empty_layout)
            != VK_SUCCESS) {
            spdlog::error("VulkanGBuffer: terrain empty set layout failed; terrain splat disabled");
            return;
        }
        std::array<VkDescriptorSetLayout, 2> set_layouts = {
            empty_layout, config_.terrain_set_layout };

        VkPipelineLayoutCreateInfo layout_info{};
        layout_info.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layout_info.setLayoutCount         = static_cast<uint32_t>(set_layouts.size());
        layout_info.pSetLayouts            = set_layouts.data();
        layout_info.pushConstantRangeCount = 1;
        layout_info.pPushConstantRanges    = &push_range;
        const VkResult r = vkCreatePipelineLayout(vk_device, &layout_info, nullptr,
                                                  &terrain_pipeline_layout_);
        vkDestroyDescriptorSetLayout(vk_device, empty_layout, nullptr);
        if (r != VK_SUCCESS) {
            spdlog::error("VulkanGBuffer: terrain pipeline layout failed; terrain splat disabled");
            terrain_pipeline_layout_ = VK_NULL_HANDLE;
            return;
        }
    }

    // GCC builds can't compile GLSL at runtime → always use the precompiled
    // SPIR-V. The terrain vertex stage is byte-identical to the scene vertex
    // stage but kept as its own module for a self-contained shader pair.
    auto vert = shader_registry_->create_from_spirv(
        kGBufferTerrainVertSpv, kGBufferTerrainVertSpv_size,
        ShaderStage::Vertex, "gbuffer_terrain.vert");
    auto frag = shader_registry_->create_from_spirv(
        kGBufferTerrainFragSpv, kGBufferTerrainFragSpv_size,
        ShaderStage::Fragment, "gbuffer_terrain.frag");
    if (!vert || !frag) {
        spdlog::error("VulkanGBuffer: failed to create terrain shaders; terrain splat disabled");
        return;
    }

    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert->handle;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag->handle;
    stages[1].pName  = "main";

    auto binding = Mesh::vertex_binding();
    auto attrs   = Mesh::vertex_attributes();
    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount   = 1;
    vi.pVertexBindingDescriptions      = &binding;
    vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(attrs.size());
    vi.pVertexAttributeDescriptions    = attrs.data();

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    std::array<VkDynamicState, 2> dyn_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = static_cast<uint32_t>(dyn_states.size());
    dyn.pDynamicStates    = dyn_states.data();

    VkPipelineViewportStateCreateInfo vp{};
    vp.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount  = 1;

    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    // Overwritten per variant below. Terrain with holes keeps cull-none (a cave
    // is legitimately viewed from underneath); hole-free terrain culls back
    // faces, which a heightfield can only show from below the surface.
    rs.cullMode    = VK_CULL_MODE_NONE;
    rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable  = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp   = VK_COMPARE_OP_LESS;

    std::array<VkPipelineColorBlendAttachmentState, kColorAttachments> cbas{};
    for (auto& cba : cbas) {
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                             VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        cba.blendEnable    = VK_FALSE;
    }
    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = static_cast<uint32_t>(cbas.size());
    cb.pAttachments    = cbas.data();

    VkGraphicsPipelineCreateInfo info{};
    info.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount          = static_cast<uint32_t>(stages.size());
    info.pStages             = stages.data();
    info.pVertexInputState   = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState      = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState   = &ms;
    info.pDepthStencilState  = &ds;
    info.pColorBlendState    = &cb;
    info.pDynamicState       = &dyn;
    info.layout              = terrain_pipeline_layout_;
    info.renderPass          = render_pass_;
    info.subpass             = 0;

    rs.cullMode = VK_CULL_MODE_BACK_BIT;
    if (vkCreateGraphicsPipelines(vk_device, VK_NULL_HANDLE, 1, &info, nullptr,
                                  &terrain_pipeline_) != VK_SUCCESS) {
        spdlog::error("VulkanGBuffer: failed to create terrain pipeline; terrain splat disabled");
        terrain_pipeline_ = VK_NULL_HANDLE;
    }
    rs.cullMode = VK_CULL_MODE_NONE;
    if (vkCreateGraphicsPipelines(vk_device, VK_NULL_HANDLE, 1, &info, nullptr,
                                  &terrain_pipeline_none_) != VK_SUCCESS) {
        spdlog::error("VulkanGBuffer: failed to create the cull-none terrain pipeline; "
                      "terrain with holes will cull its back faces and may show gaps "
                      "when viewed from inside a cave");
        terrain_pipeline_none_ = VK_NULL_HANDLE;
    }
}

void VulkanGBuffer::create_demo_vertex_buffer() {
    VkDevice vk_device = device_->get_device();
    constexpr VkDeviceSize bytes = sizeof(kDemoTriangle);

    VkBufferCreateInfo bi{};
    bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size        = bytes;
    bi.usage       = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk_device, &bi, nullptr, &demo_vertex_buffer_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create demo vertex buffer");
    }

    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(vk_device, demo_vertex_buffer_, &req);
    VkMemoryAllocateInfo alloc{};
    alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize  = req.size;
    alloc.memoryTypeIndex = device_->find_memory_type(
        req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(vk_device, &alloc, nullptr, &demo_vertex_buffer_memory_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to allocate demo vertex buffer memory");
    }
    vkBindBufferMemory(vk_device, demo_vertex_buffer_, demo_vertex_buffer_memory_, 0);

    void* mapped = nullptr;
    vkMapMemory(vk_device, demo_vertex_buffer_memory_, 0, bytes, 0, &mapped);
    std::memcpy(mapped, kDemoTriangle, static_cast<size_t>(bytes));
    vkUnmapMemory(vk_device, demo_vertex_buffer_memory_);
}

void VulkanGBuffer::draw_demo_triangle(VkCommandBuffer cmd,
                                       const glm::mat4& view,
                                       const glm::mat4& proj) {
    if (demo_pipeline_ == VK_NULL_HANDLE || demo_vertex_buffer_ == VK_NULL_HANDLE) {
        return;
    }

    VkViewport vp{};
    vp.width    = static_cast<float>(config_.width);
    vp.height   = static_cast<float>(config_.height);
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);

    VkRect2D scissor{};
    scissor.extent = {config_.width, config_.height};
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, demo_pipeline_);

    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &demo_vertex_buffer_, &offset);

    GeometryPushConstants pc{};
    pc.mvp             = proj * view;
    pc.albedo_metallic = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f); // use per-vertex albedo
    vkCmdPushConstants(cmd, demo_pipeline_layout_, VK_SHADER_STAGE_VERTEX_BIT,
                       0, sizeof(pc), &pc);

    vkCmdDraw(cmd, 3, 1, 0, 0);
}

bool VulkanGBuffer::create_frame_resources(VkDevice vk_device) {
    VkDescriptorSetLayoutBinding b{};
    b.binding         = 0;
    b.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    b.descriptorCount = 1;
    // The vertex stage too: the instanced vertex shader reads the time from
    // it, for grass swaying in the wind.
    b.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT;

    VkDescriptorSetLayoutCreateInfo li{};
    li.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 1;
    li.pBindings    = &b;
    if (vkCreateDescriptorSetLayout(vk_device, &li, nullptr, &frame_set_layout_) != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize ps{};
    ps.type            = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    ps.descriptorCount = 1;
    VkDescriptorPoolCreateInfo pi{};
    pi.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets       = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes    = &ps;
    if (vkCreateDescriptorPool(vk_device, &pi, nullptr, &frame_pool_) != VK_SUCCESS) return false;

    VkDescriptorSetAllocateInfo ai{};
    ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool     = frame_pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts        = &frame_set_layout_;
    if (vkAllocateDescriptorSets(vk_device, &ai, &frame_set_) != VK_SUCCESS) return false;

    // 16 bytes: a vec4 carrying the camera position. Sized as a vec4 rather
    // than a vec3 because std140 pads it to 16 anyway, and a named spare
    // component is easier to use later than a rediscovered pad.
    // 0.9.13: then the wind (direction, strength, gustiness), a count, and 16
    // pushers (things walking through grass): 19 vec4s.
    const VkDeviceSize kSize = 16 * (3 + kMaxFoliagePushers);
    VkBufferCreateInfo bi{};
    bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size        = kSize;
    bi.usage       = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk_device, &bi, nullptr, &frame_buffer_) != VK_SUCCESS) return false;

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk_device, frame_buffer_, &req);
    VkMemoryAllocateInfo mi{};
    mi.sType          = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mi.allocationSize = req.size;
    mi.memoryTypeIndex = device_->find_memory_type(
        req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(vk_device, &mi, nullptr, &frame_memory_) != VK_SUCCESS) return false;
    vkBindBufferMemory(vk_device, frame_buffer_, frame_memory_, 0);
    // Persistently mapped: the block is written once per frame and coherent
    // memory needs no flush, so a map/unmap pair each frame would be pure cost.
    vkMapMemory(vk_device, frame_memory_, 0, kSize, 0, &frame_mapped_);

    VkDescriptorBufferInfo bufi{};
    bufi.buffer = frame_buffer_;
    bufi.offset = 0;
    bufi.range  = kSize;
    VkWriteDescriptorSet w{};
    w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet          = frame_set_;
    w.dstBinding      = 0;
    w.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w.descriptorCount = 1;
    w.pBufferInfo     = &bufi;
    vkUpdateDescriptorSets(vk_device, 1, &w, 0, nullptr);
    return true;
}

void VulkanGBuffer::draw_items(VkCommandBuffer cmd,
                               const glm::mat4& view,
                               const glm::mat4& proj,
                               const glm::vec3& camera_position,
                               const DrawItem* draws,
                               size_t draw_count,
                               uint32_t* out_draw_calls,
                               uint32_t* out_triangles,
                               VulkanOcclusionCuller* occlusion,
                               VulkanHzbCuller* hzb_culler,
                               const Frustum* meshlet_frustum) {
    if (out_draw_calls) *out_draw_calls = 0;
    if (out_triangles)  *out_triangles  = 0;
    last_indirect_submissions_ = 0;

    // Per-frame block, written and bound ONCE for the whole pass rather than
    // per draw: every draw in the pass sees the same camera.
    if (frame_mapped_ != nullptr) {
        glm::vec4 block[3 + kMaxFoliagePushers];
        block[0] = glm::vec4(camera_position, wind_time_);
        block[1] = glm::vec4(wind_dir_, wind_strength_, wind_gust_);
        block[2] = glm::vec4(static_cast<float>(pusher_count_), 0.0f, 0.0f, 0.0f);
        for (uint32_t i = 0; i < kMaxFoliagePushers; ++i) block[3 + i] = pushers_[i];
        std::memcpy(frame_mapped_, block, sizeof block);
    }
    if (scene_pipeline_back_ == VK_NULL_HANDLE || scene_pipeline_none_ == VK_NULL_HANDLE ||
        draws == nullptr || draw_count == 0) {
        return;
    }

    VkViewport vp{};
    vp.width    = static_cast<float>(config_.width);
    vp.height   = static_cast<float>(config_.height);
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);

    VkRect2D scissor{};
    scissor.extent = {config_.width, config_.height};
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    const glm::mat4 view_proj = proj * view;

    // Track the most recently bound mesh / material / pipeline so we don't
    // redundantly rebind. Sort draws by `mesh->is_double_sided()` first if
    // you care about minimising the pipeline rebind count (not done here —
    // typical scenes have at most a handful of cull-mode transitions).
    const Mesh*     last_mesh     = nullptr;
    const Material* last_material = nullptr;
    // Tracked separately from `last_material`: the two bind into incompatible
    // set=1 layouts, so one cannot stand in for the other in the redundancy check.
    const TerrainMaterial* last_terrain_material = nullptr;
    VkPipeline      last_pipeline = VK_NULL_HANDLE;

    // ---- Instancing (see the header). A draw that qualifies is collected in
    // the loop below instead of drawn, and goes out after it as part of one
    // instanced draw per (pipeline, material, mesh, submesh, LOD). Everything
    // else takes the per-object path exactly as before. Occlusion queries are
    // per draw, so any culler disables it for the frame.
    // GWS_NO_INSTANCING=1 draws everything per object, like the editor's other
    // GWS_NO_* switches: an A/B of the two paths in ONE binary, and a way out
    // if a driver ever disagrees with the instanced pipeline.
    const bool no_instancing = ::gws::live::on(::gws::live::NoInstancing);
    InstanceSlot* islot = nullptr;
    bool instancing = !no_instancing &&
                      instanced_pipeline_back_ != VK_NULL_HANDLE &&
                      instanced_pipeline_none_ != VK_NULL_HANDLE &&
                      occlusion == nullptr && hzb_culler == nullptr;
    if (instancing) {
        islot = &instance_slots_[instance_frame_ % kInstanceRing];
        // Sized for every draw up front, so a failure here means "draw this
        // frame per object", decided before anything is skipped.
        constexpr VkDeviceSize kInstanceBytes = 2 * sizeof(glm::mat4);   // {mvp, model}
        instancing = ensure_instance_capacity(*islot, draw_count * kInstanceBytes);
    }
    ++instance_frame_;
    inst_candidates_.clear();
    inst_groups_.clear();
    std::unordered_map<uint64_t, uint32_t> group_of;   // key hash -> group (few entries)

    // Same pipeline choice, LOD and meshlet rule as the per-object code below.
    const auto instanceable = [&](const DrawItem& d, uint32_t& lod_out,
                                  VkPipeline& pipe_out) -> bool {
        VkPipeline terrain_pipe = d.mesh->is_double_sided() ? terrain_pipeline_none_
                                                            : terrain_pipeline_;
        if (terrain_pipe == VK_NULL_HANDLE) terrain_pipe = terrain_pipeline_;
        if (d.is_terrain && terrain_pipe != VK_NULL_HANDLE && d.terrain_material != nullptr)
            return false;                                   // terrain pipeline
        if (d.use_graph_material && graph_pipeline_ != VK_NULL_HANDLE)
            return false;                                   // material-graph pipeline
        if (d.no_near_clip && scene_pipeline_back_clamp_ != VK_NULL_HANDLE)
            return false;                                   // depth-clamped pipeline (the held gun)
        const AABB& bb = d.mesh->bounding_box();
        const glm::vec3 local_center = (bb.min + bb.max) * 0.5f;
        const glm::vec3 draw_origin  = glm::vec3(d.model * glm::vec4(local_center, 1.0f));
        const size_t lod = d.mesh->select_lod(
            d.submesh_index, d.mesh->lod_distance(glm::length(draw_origin - camera_position), d.model));
        // The per-meshlet path culls meshlet by meshlet, with exactly this
        // test. LOD 0's indices are its meshlets concatenated in order, so when
        // EVERY meshlet passes, that path draws the whole LOD-0 range -- the
        // same triangles, in the same order, as one submesh draw -- and the
        // draw can be batched. Only an object straddling the frustum edge,
        // where meshlet culling actually removes something, keeps it.
        if (meshlet_frustum != nullptr && lod == 0 &&
            d.submesh_index < d.mesh->submeshes().size()) {
            const auto& mls = d.mesh->submeshes()[d.submesh_index].lod0_meshlets;
            if (mls.size() > 1) {
                const float scale = std::max({glm::length(glm::vec3(d.model[0])),
                                              glm::length(glm::vec3(d.model[1])),
                                              glm::length(glm::vec3(d.model[2]))});
                for (const auto& ml : mls) {
                    const glm::vec3 wc = glm::vec3(d.model * glm::vec4(ml.center, 1.0f));
                    if (!meshlet_frustum->is_sphere_visible(wc, ml.radius * scale)) return false;
                }
            }
        }
        const size_t li = d.mesh->clamped_lod(d.submesh_index, lod);
        if (li == static_cast<size_t>(-1)) return false;    // nothing to draw: old path skips it
        lod_out  = static_cast<uint32_t>(li);
        pipe_out = d.mesh->is_double_sided() ? instanced_pipeline_none_ : instanced_pipeline_back_;
        return true;
    };

    // Classify every draw first. It is pure -- each draw's pipeline, LOD
    // selection and per-meshlet frustum test read only that draw and write
    // only its own slot -- and at 20k entities it was most of this function's
    // CPU time on one thread. The grouping and command recording below stay
    // serial: they share the group table and the command buffer. Below the
    // threshold the fan-out costs more than it saves (the same figure the
    // frustum culler measured, culling.cpp).
    constexpr size_t kParallelClassifyMin = 2048;
    std::optional<gws::profile::ScopedZone> lap;   // one zone per phase, back to back
    lap.emplace("geo.classify");
    if (instancing) {
        draw_class_.resize(draw_count);
        auto classify = [&](size_t i) {
            const DrawItem& d = draws[i];
            DrawClass c{VK_NULL_HANDLE, 0, 0};
            if (d.mesh && d.material && instanceable(d, c.lod, c.pipeline)) c.instanceable = 1;
            draw_class_[i] = c;
        };
        auto& js = gws::jobs::JobSystem::instance();
        if (draw_count >= kParallelClassifyMin && js.initialized())
            js.parallel_for(0, draw_count, [&classify](size_t i) { classify(i); });
        else
            for (size_t i = 0; i < draw_count; ++i) classify(i);
    }

    lap.reset(); lap.emplace("geo.per_object");
    for (size_t i = 0; i < draw_count; ++i) {
        const DrawItem& d = draws[i];
        if (!d.mesh || !d.material) continue;

        if (instancing) {
            const uint32_t   lod  = draw_class_[i].lod;
            const VkPipeline pipe = draw_class_[i].pipeline;
            if (draw_class_[i].instanceable) {
                uint64_t h = 1469598103934665603ull;
                auto mix = [&h](uint64_t v) { h ^= v; h *= 1099511628211ull; };
                mix(reinterpret_cast<uintptr_t>(pipe));
                mix(reinterpret_cast<uintptr_t>(d.material));
                mix(reinterpret_cast<uintptr_t>(d.mesh));
                mix(d.submesh_index);
                mix(lod);
                const InstanceGroupKey key{pipe, d.material, d.mesh,
                                           static_cast<uint32_t>(d.submesh_index), lod};
                uint32_t g;
                auto it = group_of.find(h);
                const auto same = [&key](const InstanceGroupKey& k) {
                    return k.pipeline == key.pipeline && k.material == key.material &&
                           k.mesh == key.mesh && k.submesh == key.submesh && k.lod == key.lod;
                };
                if (it != group_of.end() && same(inst_groups_[it->second])) {
                    g = it->second;
                } else if (it == group_of.end()) {
                    g = static_cast<uint32_t>(inst_groups_.size());
                    inst_groups_.push_back(key);
                    group_of.emplace(h, g);
                } else {
                    // A 64-bit hash collision between two different keys: draw
                    // this one per object rather than mis-batch it.
                    g = UINT32_MAX;
                }
                if (g != UINT32_MAX) {
                    inst_candidates_.push_back({static_cast<uint32_t>(i), g, lod});
                    continue;
                }
            }
        }

        // Skip draws that were fully occluded last frame (per the HZB
        // culler's CPU-side AABB-vs-HZB test).
        const uint32_t draw_idx = static_cast<uint32_t>(i);
        if (hzb_culler != nullptr && !hzb_culler->was_visible(draw_idx)) {
            continue;
        }
        if (occlusion != nullptr && !occlusion->was_visible(draw_idx)) {
            continue;
        }

        // Pick pipeline: terrain splat for terrain draws (when available),
        // else cull-back for trustworthy CCW meshes, cull-none for untrusted
        // (OBJ-loaded) meshes. Rebind only when changing.
        // A graph pipeline wins when the draw asks for one AND one exists.
        // Falling back to stock shading when it does not is deliberate: a
        // material that fails to compile should look wrong, not vanish.
        // A terrain draw takes the terrain pipeline only when it has BOTH the
        // pipeline and a terrain material. With either missing it falls through
        // to the scene pipeline and renders untextured — visibly wrong, but
        // present and diagnosable, rather than silently absent.
        // A terrain chunk carries is_double_sided() when its terrain has holes;
        // that is the one case where the underside is legitimately visible.
        VkPipeline terrain_pipe = d.mesh->is_double_sided() ? terrain_pipeline_none_
                                                            : terrain_pipeline_;
        if (terrain_pipe == VK_NULL_HANDLE) terrain_pipe = terrain_pipeline_;

        const bool use_terrain = d.is_terrain &&
                                 terrain_pipe != VK_NULL_HANDLE &&
                                 d.terrain_material != nullptr;

        VkPipeline pipeline =
            (d.use_graph_material && graph_pipeline_ != VK_NULL_HANDLE) ? graph_pipeline_
            : use_terrain                                               ? terrain_pipe
            : (d.no_near_clip && scene_pipeline_back_clamp_ != VK_NULL_HANDLE &&
               scene_pipeline_none_clamp_ != VK_NULL_HANDLE)
                ? (d.mesh->is_double_sided() ? scene_pipeline_none_clamp_ : scene_pipeline_back_clamp_)
            : d.mesh->is_double_sided()                                 ? scene_pipeline_none_
                                                                        : scene_pipeline_back_;
        if (pipeline != last_pipeline) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            last_pipeline = pipeline;
            // Rebind the material on the next draw. This is no longer cheap
            // insurance: the terrain pipeline has an INCOMPATIBLE set=1 layout
            // (fourteen bindings vs six), so a set bound under one layout is
            // genuinely invalidated by switching to the other.
            last_material         = nullptr;
            last_terrain_material = nullptr;

            // Set 0 goes the same way, and for the same reason. Binding it once
            // for the pass looked right and was not: switching to the terrain
            // pipeline invalidates every set bound under the scene layout, so
            // the scene draws after the first terrain chunk had NO set 0 --
            // VUID-vkCmdDrawIndexed-None-08600, then a cascade of
            // invalid-command-buffer errors behind it.
            //
            // Only for the scene path: terrain's layout is a different one and
            // does not declare this set.
            if (!use_terrain && frame_set_ != VK_NULL_HANDLE) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        scene_pipeline_layout_, 0, 1, &frame_set_, 0, nullptr);
            }
        }

        const VkPipelineLayout active_layout =
            use_terrain ? terrain_pipeline_layout_ : scene_pipeline_layout_;

        if (use_terrain) {
            if (d.terrain_material != last_terrain_material) {
                d.terrain_material->bind(cmd, active_layout, /*set=*/1);
                last_terrain_material = d.terrain_material;
            }
        } else if (d.material != last_material) {
            d.material->bind(cmd, active_layout, /*set=*/1);
            last_material = d.material;
        }
        if (d.mesh != last_mesh) {
            d.mesh->bind(cmd);
            last_mesh = d.mesh;
        }

        ScenePushConstants pc{};
        pc.mvp   = view_proj * d.model;
        pc.model = d.model;
        vkCmdPushConstants(cmd, active_layout, VK_SHADER_STAGE_VERTEX_BIT,
                           0, sizeof(pc), &pc);

        // Distance from the camera to the GEOMETRY, not to the model origin.
        //
        // Using the model's translation column assumes the geometry sits near
        // its own origin. Terrain chunks break that assumption completely: every
        // chunk of a terrain shares the terrain entity's transform, so all of
        // them reported the same distance and every chunk picked the same LOD —
        // which would have made per-chunk terrain LOD do nothing at all. The
        // bounding-box centre is the honest answer for any large mesh.
        const AABB& bb = d.mesh->bounding_box();
        const glm::vec3 local_center = (bb.min + bb.max) * 0.5f;
        const glm::vec3 draw_origin  = glm::vec3(d.model * glm::vec4(local_center, 1.0f));
        const float distance = glm::length(draw_origin - camera_position);
        const size_t lod = d.mesh->select_lod(d.submesh_index, d.mesh->lod_distance(distance, d.model));

        if (occlusion != nullptr) occlusion->begin_draw(cmd, draw_idx);

        // Per-meshlet path: only at LOD 0, only when the mesh actually has
        // meshlets, and only when the caller supplied a frustum to test
        // against. Each meshlet's local-space bounding sphere is
        // transformed to world space and frustum-tested individually; only
        // visible meshlets get a draw call. Falls back to draw_submesh
        // otherwise.
        bool drew_meshlets = false;
        // A depth-clamped draw (the held gun) reaches past the near plane on
        // purpose: its meshlets there must not be culled by it.
        if (meshlet_frustum != nullptr && lod == 0 && !d.no_near_clip &&
            d.submesh_index < d.mesh->submeshes().size()) {
            const auto& sm = d.mesh->submeshes()[d.submesh_index];
            if (!sm.lod0_meshlets.empty()) {
                // Approximate world-space scaling factor: largest column norm.
                // Exact only for uniform scaling but conservative for almost
                // every non-pathological transform.
                const float scale = std::max({
                    glm::length(glm::vec3(d.model[0])),
                    glm::length(glm::vec3(d.model[1])),
                    glm::length(glm::vec3(d.model[2]))
                });
                // Indirect path (3.2). The visible meshlets of one submesh
                // all read the same bound vertex/index buffers and differ only
                // in their index range -- which is precisely what one
                // vkCmdDrawIndexedIndirect with drawCount = N expresses. A
                // mesh with two hundred visible meshlets went from two hundred
                // draw calls to one.
                if (indirect_ != nullptr) {
                    const uint32_t first = indirect_->command_count();
                    uint32_t appended = 0;
                    for (const auto& ml : sm.lod0_meshlets) {
                        const glm::vec3 wc = glm::vec3(d.model * glm::vec4(ml.center, 1.0f));
                        const float wr = ml.radius * scale;
                        if (!meshlet_frustum->is_sphere_visible(wc, wr)) continue;
                        indirect_->append(ml.index_count, ml.first_index);
                        ++appended;
                        if (out_triangles) *out_triangles += ml.index_count / 3;
                    }
                    if (appended > 0) {
                        // Uploaded per submesh rather than once per frame: the
                        // draw has to be recorded here, while this mesh's
                        // buffers and descriptors are still bound.
                        if (indirect_->upload()) {
                            indirect_->draw(cmd, first, appended);
                            last_indirect_submissions_ += indirect_->last_submission_count();
                            if (out_draw_calls)
                                *out_draw_calls += indirect_->last_submission_count();
                        } else {
                            // Growth failed. Fall back rather than issue a call
                            // that would read stale commands -- garbage geometry
                            // is worse than a slow frame.
                            for (const auto& ml : sm.lod0_meshlets) {
                                const glm::vec3 wc = glm::vec3(d.model * glm::vec4(ml.center, 1.0f));
                                if (!meshlet_frustum->is_sphere_visible(wc, ml.radius * scale)) continue;
                                d.mesh->draw_meshlet(cmd, ml.first_index, ml.index_count);
                                if (out_draw_calls) ++(*out_draw_calls);
                            }
                        }
                    }
                } else {
                    for (const auto& ml : sm.lod0_meshlets) {
                        const glm::vec3 wc = glm::vec3(d.model * glm::vec4(ml.center, 1.0f));
                        const float wr = ml.radius * scale;
                        if (!meshlet_frustum->is_sphere_visible(wc, wr)) continue;
                        d.mesh->draw_meshlet(cmd, ml.first_index, ml.index_count);
                        if (out_draw_calls) ++(*out_draw_calls);
                        if (out_triangles) *out_triangles += ml.index_count / 3;
                    }
                }
                drew_meshlets = true;
            }
        }
        if (!drew_meshlets) {
            d.mesh->draw_submesh(cmd, d.submesh_index, lod);
            if (out_draw_calls) ++(*out_draw_calls);
            if (out_triangles && d.submesh_index < d.mesh->submeshes().size()) {
                const auto& sm = d.mesh->submeshes()[d.submesh_index];
                const size_t li = std::min(lod, sm.lods.empty() ? 0 : sm.lods.size() - 1);
                if (!sm.lods.empty()) {
                    *out_triangles += sm.lods[li].index_count / 3;
                }
            }
        }
        if (occlusion != nullptr) occlusion->end_draw(cmd, draw_idx);
    }

    // ---- Instanced batches ---------------------------------------------------
    lap.reset(); lap.emplace("geo.instanced");
    if (instancing && !inst_candidates_.empty()) {
        // Stable counting sort by group: each group's instances stay in the
        // order the caller gave (front to back), and groups go out in order of
        // their nearest member.
        const size_t ng = inst_groups_.size();
        inst_group_count_.assign(ng, 0);
        for (const auto& c : inst_candidates_) ++inst_group_count_[c.group];
        inst_group_first_.assign(ng, 0);
        for (size_t g = 1; g < ng; ++g)
            inst_group_first_[g] = inst_group_first_[g - 1] + inst_group_count_[g - 1];
        inst_order_.resize(inst_candidates_.size());
        {
            std::vector<uint32_t>& cursor = inst_group_count_;   // reused as write cursors
            for (size_t g = 0; g < ng; ++g) cursor[g] = inst_group_first_[g];
            for (uint32_t ci = 0; ci < inst_candidates_.size(); ++ci)
                inst_order_[cursor[inst_candidates_[ci].group]++] = ci;
        }

        // Each instance's {mvp, model}, computed exactly as the push constant
        // is, stored whole: never a read from mapped memory (see the TLAS
        // write in vulkan_rt_scene.cpp for what a read there costs).
        struct InstanceGpu { glm::mat4 mvp; glm::mat4 model; };
        static_assert(sizeof(InstanceGpu) == 128, "matches the shader's std430 InstanceData");
        auto* dst = static_cast<InstanceGpu*>(islot->mapped);
        // Each instance writes only its own slot, so this goes wide too.
        auto fill = [&](size_t p) {
            const DrawItem& d = draws[inst_candidates_[inst_order_[p]].draw];
            const InstanceGpu g{view_proj * d.model, d.model};
            std::memcpy(&dst[p], &g, sizeof g);
        };
        auto& js = gws::jobs::JobSystem::instance();
        if (inst_order_.size() >= kParallelClassifyMin && js.initialized())
            js.parallel_for(0, inst_order_.size(), [&fill](size_t p) { fill(p); });
        else
            for (size_t p = 0; p < inst_order_.size(); ++p) fill(p);

        for (size_t g = 0; g < ng; ++g) {
            const InstanceGroupKey& k = inst_groups_[g];
            const uint32_t first = inst_group_first_[g];
            const uint32_t count = (g + 1 < ng ? inst_group_first_[g + 1] : static_cast<uint32_t>(inst_order_.size())) - first;
            if (count == 0) continue;
            if (k.pipeline != last_pipeline) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, k.pipeline);
                last_pipeline = k.pipeline;
                last_material = nullptr;
                last_terrain_material = nullptr;
                if (frame_set_ != VK_NULL_HANDLE)
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                            instanced_pipeline_layout_, 0, 1, &frame_set_, 0, nullptr);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        instanced_pipeline_layout_, 2, 1, &islot->set, 0, nullptr);
            }
            if (k.material != last_material) {
                k.material->bind(cmd, instanced_pipeline_layout_, /*set=*/1);
                last_material = k.material;
            }
            if (k.mesh != last_mesh) {
                k.mesh->bind(cmd);
                last_mesh = k.mesh;
            }
            k.mesh->draw_submesh_instanced(cmd, k.submesh, k.lod, count, first);
            if (out_draw_calls) ++(*out_draw_calls);
            if (out_triangles) {
                const auto& sm = k.mesh->submeshes()[k.submesh];
                *out_triangles += (sm.lods[k.lod].index_count / 3) * count;
            }
        }
    }
}

void VulkanGBuffer::begin_lighting_pass(VkCommandBuffer cmd) {
    // Lighting pass reads from G-Buffer, no need to begin another render pass here
    // The caller will handle the lighting render pass
}

void VulkanGBuffer::end_lighting_pass(VkCommandBuffer cmd) {
    // Lighting pass cleanup handled by caller
}

void VulkanGBuffer::clear(VkCommandBuffer cmd, const glm::vec4& clear_color) {
    // Clear values are set in begin_geometry_pass
}

void VulkanGBuffer::resize(VulkanDevice* device, uint32_t width, uint32_t height) {
    if (width == config_.width && height == config_.height) {
        return;
    }
    
    const VkDescriptorSetLayout gpu_set = gpu_inst_set_layout_;   // the rebuild drops the GPU-instance pipelines
    cleanup();
    config_.width = width;
    config_.height = height;
    
    auto new_gbuffer = create(device, config_);
    if (new_gbuffer) {
        *this = std::move(*new_gbuffer);
        // The defaulted move COPIES the raw Vulkan handles and leaves them in
        // the source too, whose destructor would then destroy every handle
        // *this now owns (double destroy, then use-after-free on the next
        // frame). cleanup() does nothing without a device, so detach it.
        new_gbuffer->device_ = nullptr;
        if (gpu_set != VK_NULL_HANDLE && !enable_gpu_instances(gpu_set))
            spdlog::warn("[gbuffer] GPU-instance pipelines could not be rebuilt after a resize");
    }
}

void VulkanGBuffer::cleanup() {
    if (!device_) return;

    VkDevice vk_device = device_->get_device();

    if (demo_pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(vk_device, demo_pipeline_, nullptr);
        demo_pipeline_ = VK_NULL_HANDLE;
    }
    if (demo_pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(vk_device, demo_pipeline_layout_, nullptr);
        demo_pipeline_layout_ = VK_NULL_HANDLE;
    }
    if (scene_pipeline_back_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(vk_device, scene_pipeline_back_, nullptr);
        scene_pipeline_back_ = VK_NULL_HANDLE;
    }
    if (scene_pipeline_none_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(vk_device, scene_pipeline_none_, nullptr);
        scene_pipeline_none_ = VK_NULL_HANDLE;
    }
    for (VkPipeline* p : {&scene_pipeline_back_clamp_, &scene_pipeline_none_clamp_})
        if (*p != VK_NULL_HANDLE) { vkDestroyPipeline(vk_device, *p, nullptr); *p = VK_NULL_HANDLE; }
    if (terrain_pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(vk_device, terrain_pipeline_layout_, nullptr);
        terrain_pipeline_layout_ = VK_NULL_HANDLE;
    }
    if (terrain_pipeline_none_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(vk_device, terrain_pipeline_none_, nullptr);
        terrain_pipeline_none_ = VK_NULL_HANDLE;
    }
    if (terrain_pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(vk_device, terrain_pipeline_, nullptr);
        terrain_pipeline_ = VK_NULL_HANDLE;
    }
    // Before the frame set layout below, which the instanced layout references.
    destroy_instancing(vk_device);
    if (scene_pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(vk_device, scene_pipeline_layout_, nullptr);
        // Per-frame set-0 resources. Unmapped before the memory is freed: the
        // mapping is persistent, and freeing mapped memory is undefined.
        if (frame_mapped_)     { vkUnmapMemory(vk_device, frame_memory_); frame_mapped_ = nullptr; }
        if (frame_buffer_)     vkDestroyBuffer(vk_device, frame_buffer_, nullptr);
        if (frame_memory_)     vkFreeMemory(vk_device, frame_memory_, nullptr);
        if (frame_pool_)       vkDestroyDescriptorPool(vk_device, frame_pool_, nullptr);
        if (frame_set_layout_) vkDestroyDescriptorSetLayout(vk_device, frame_set_layout_, nullptr);
        frame_buffer_ = VK_NULL_HANDLE; frame_memory_ = VK_NULL_HANDLE;
        frame_pool_ = VK_NULL_HANDLE;   frame_set_layout_ = VK_NULL_HANDLE;
        frame_set_  = VK_NULL_HANDLE;
        scene_pipeline_layout_ = VK_NULL_HANDLE;
    }
    if (demo_vertex_buffer_ != VK_NULL_HANDLE) {
        vkDestroyBuffer(vk_device, demo_vertex_buffer_, nullptr);
        demo_vertex_buffer_ = VK_NULL_HANDLE;
    }
    if (demo_vertex_buffer_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, demo_vertex_buffer_memory_, nullptr);
        demo_vertex_buffer_memory_ = VK_NULL_HANDLE;
    }
    // Drop the registry before the device-bound resources below — its
    // VkShaderModules need the device live.
    shader_registry_.reset();

    if (framebuffer_ != VK_NULL_HANDLE) {
        vkDestroyFramebuffer(vk_device, framebuffer_, nullptr);
        framebuffer_ = VK_NULL_HANDLE;
    }
    
    if (render_pass_ != VK_NULL_HANDLE) {
        vkDestroyRenderPass(vk_device, render_pass_, nullptr);
        render_pass_ = VK_NULL_HANDLE;
    }
    
    // Destroy image views
    if (normal_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device, normal_view_, nullptr);
        normal_view_ = VK_NULL_HANDLE;
    }
    if (albedo_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device, albedo_view_, nullptr);
        albedo_view_ = VK_NULL_HANDLE;
    }
    if (material_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device, material_view_, nullptr);
        material_view_ = VK_NULL_HANDLE;
    }
    if (surface_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device, surface_view_, nullptr);
        surface_view_ = VK_NULL_HANDLE;
    }
    if (depth_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device, depth_view_, nullptr);
        depth_view_ = VK_NULL_HANDLE;
    }
    
    // Destroy images
    if (normal_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device, normal_image_, nullptr);
        normal_image_ = VK_NULL_HANDLE;
    }
    if (albedo_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device, albedo_image_, nullptr);
        albedo_image_ = VK_NULL_HANDLE;
    }
    if (material_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device, material_image_, nullptr);
        material_image_ = VK_NULL_HANDLE;
    }
    if (surface_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device, surface_image_, nullptr);
        surface_image_ = VK_NULL_HANDLE;
    }
    if (depth_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device, depth_image_, nullptr);
        depth_image_ = VK_NULL_HANDLE;
    }
    
    // Free memory
    if (normal_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, normal_memory_, nullptr);
        normal_memory_ = VK_NULL_HANDLE;
    }
    if (albedo_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, albedo_memory_, nullptr);
        albedo_memory_ = VK_NULL_HANDLE;
    }
    if (material_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, material_memory_, nullptr);
        material_memory_ = VK_NULL_HANDLE;
    }
    if (surface_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, surface_memory_, nullptr);
        surface_memory_ = VK_NULL_HANDLE;
    }
    if (depth_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, depth_memory_, nullptr);
        depth_memory_ = VK_NULL_HANDLE;
    }
}

VkFormat VulkanGBuffer::format_to_vk(GBufferFormat fmt) {
    switch (fmt) {
        case GBufferFormat::RGBA8:    return VK_FORMAT_R8G8B8A8_UNORM;
        case GBufferFormat::RGBA16F:  return VK_FORMAT_R16G16B16A16_SFLOAT;
        case GBufferFormat::RGBA32F:  return VK_FORMAT_R32G32B32A32_SFLOAT;
        case GBufferFormat::RGB16F:   return VK_FORMAT_R16G16B16_SFLOAT;
        case GBufferFormat::RG16F:    return VK_FORMAT_R16G16_SFLOAT;
        case GBufferFormat::R32F:     return VK_FORMAT_R32_SFLOAT;
        case GBufferFormat::R8:       return VK_FORMAT_R8_UNORM;
        default:                       return VK_FORMAT_R16G16B16A16_SFLOAT;
    }
}

} // namespace gws::renderer::gpu
