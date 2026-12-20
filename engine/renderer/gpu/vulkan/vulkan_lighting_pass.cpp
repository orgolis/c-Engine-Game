/**
 * @file vulkan_lighting_pass.cpp
 * @brief Vulkan lighting pass implementation
 */

#include "vulkan_lighting_pass.h"
#include "vulkan_device.h"
#include "vulkan_inline_update.h"   // per-frame data in the command stream
#include "vulkan_g_buffer.h"
#include "vulkan_shader_registry.h"
#include "vulkan_texture.h"        // RGBA32F LTC LUT textures (area lights)
#include "lighting_pass_spirv.h"  // pre-compiled SPIR-V fallback for GCC builds
#include "lighting_pass_nort_spirv.h"   // non-ray-traced variant (RDNA1/GTX10/Intel)
#include "lighting_pass_rt_novote_spirv.h"   // ray query without the fragment-stage warp vote
#include "ltc_matrix.h"           // embedded LTC1/LTC2 area-light tables
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <algorithm>
#include <cmath>
#include <array>
#include <cstring>
#include <cstdint>
#include "profiler/profiler.h"

namespace gws::renderer::gpu {

VulkanLightingPass::~VulkanLightingPass() {
    cleanup();
}

std::unique_ptr<VulkanLightingPass> VulkanLightingPass::create(VulkanDevice* device,
                                                               const LightingConfig& config,
                                                               VulkanGBuffer* gbuffer) {
    GWS_PROFILE_ZONE("VulkanLightingPass::create");
    auto pass = std::make_unique<VulkanLightingPass>();
    pass->device_ = device;
    pass->gbuffer_ = gbuffer;
    pass->config_ = config;
    
    try {
        const uint32_t w = gbuffer->get_width();
        const uint32_t h = gbuffer->get_height();

        pass->shader_registry_ = std::make_unique<VulkanShaderRegistry>();
        if (!pass->shader_registry_->initialize(device)) {
            throw std::runtime_error("Failed to initialize shader registry");
        }

        pass->create_light_buffer();
        pass->create_descriptor_sets();
        pass->create_output_image(w, h);
        pass->create_render_pass();
        pass->create_framebuffer(w, h);
        pass->create_gbuffer_sampler();
        pass->create_shadow_sampler();
        pass->create_dummy_shadow_textures();
        pass->create_caustics_off_ubo();
        pass->create_ltc_textures();
        pass->create_pipeline();
        pass->update_descriptor_set();

        spdlog::info("VulkanLightingPass created with {} max lights", config.max_lights);
        return pass;
    } catch (const std::exception& e) {
        spdlog::error("Failed to create VulkanLightingPass: {}", e.what());
        pass->cleanup();
        return nullptr;
    }
}

void VulkanLightingPass::create_light_buffer() {
    VkDevice vk_device = device_->get_device();
    VkPhysicalDevice physical_device = device_->get_physical_device();
    
    VkDeviceSize buffer_size = sizeof(Light) * config_.max_lights;
    
    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = buffer_size;
    buffer_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    
    if (vkCreateBuffer(vk_device, &buffer_info, nullptr, &light_buffer_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create light buffer");
    }
    
    VkMemoryRequirements mem_reqs;
    vkGetBufferMemoryRequirements(vk_device, light_buffer_, &mem_reqs);
    
    VkMemoryAllocateInfo alloc_info{};
    alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_info.allocationSize = mem_reqs.size;
    alloc_info.memoryTypeIndex = device_->find_memory_type(
        mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    
    if (vkAllocateMemory(vk_device, &alloc_info, nullptr, &light_buffer_memory_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to allocate light buffer memory");
    }
    
    vkBindBufferMemory(vk_device, light_buffer_, light_buffer_memory_, 0);
}

void VulkanLightingPass::create_descriptor_sets() {
    VkDevice vk_device = device_->get_device();

    // 5 G-Buffer samplers + 2 shadow samplers + 1 light SSBO + 3 IBL
    // samplers + 1 env cubemap + 1 SSAO sampler + 1 TLAS. Bindings:
    //   0..4  : positionTex, normalTex, albedoTex, materialTex, depthTex
    //   5..6  : shadowMap, pointShadowMap
    //   7     : lightBuffer (SSBO)
    //   8..10 : iblIrradiance, iblPrefilter, iblBrdfLut
    //   11    : envCubemap
    //   12    : ssaoTex
    //   13    : tlas (acceleration structure, only used when rt_enabled)
    //   14    : cloudShadow (top-down sun-transmittance map)
    //   15,16 : LTC1, LTC2 area-light lookup textures
    //   17    : spot-light cookie/gobo
    //   18    : G-buffer surface target (the shading model and its layer, 0.9.2)
    //   19,20 : the caustic map and the casters' depth (0.9.3)
    //   21    : the caustics block (uniform buffer)
    //   22    : the caustics' receivers' depth (0.9.3)
    //   23    : the caustics thrown where the sun cannot see (screen space, 0.9.3)
    //   24    : the caustics' casters' tint (the include declares it; the fog reads it)
    std::array<VkDescriptorSetLayoutBinding, 25> bindings{};
    for (uint32_t i = 0; i < 7; ++i) {
        bindings[i].binding         = i;
        bindings[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    bindings[7].binding         = 7;
    bindings[7].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[7].descriptorCount = 1;
    bindings[7].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    for (uint32_t i = 8; i < 13; ++i) {
        bindings[i].binding         = i;
        bindings[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    // Binding 13 is the TLAS. Declaring an ACCELERATION_STRUCTURE descriptor
    // without VK_KHR_acceleration_structure enabled is invalid usage, so on a
    // device without ray tracing it becomes an unused sampler slot instead --
    // the non-RT shader does not declare binding 13 at all, and a layout may
    // contain bindings no shader uses.
    bindings[13].binding         = 13;
    bindings[13].descriptorType  = device_->has_ray_tracing()
                                 ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
                                 : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[13].descriptorCount = 1;
    bindings[13].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[14].binding         = 14;
    bindings[14].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[14].descriptorCount = 1;
    bindings[14].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    for (uint32_t i = 15; i < 21; ++i) {   // LTC1 / LTC2 area-light LUTs + cookie + surface + caustics
        bindings[i].binding         = i;
        bindings[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    bindings[21].binding         = 21;
    bindings[21].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[21].descriptorCount = 1;
    bindings[21].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[22].binding         = 22;
    bindings[22].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[22].descriptorCount = 1;
    bindings[22].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[23].binding         = 23;
    bindings[23].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[23].descriptorCount = 1;
    bindings[23].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[24].binding         = 24;
    bindings[24].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[24].descriptorCount = 1;
    bindings[24].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo layout_info{};
    layout_info.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layout_info.bindingCount = static_cast<uint32_t>(bindings.size());
    layout_info.pBindings    = bindings.data();

    if (vkCreateDescriptorSetLayout(vk_device, &layout_info, nullptr, &descriptor_layout_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create descriptor set layout");
    }

    std::array<VkDescriptorPoolSize, 4> pool_sizes{};
    pool_sizes[0] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 22};
    pool_sizes[1] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,          1};
    pool_sizes[2] = {device_->has_ray_tracing()
                         ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
                         : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    pool_sizes[3] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,          1};

    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.poolSizeCount = static_cast<uint32_t>(pool_sizes.size());
    pool_info.pPoolSizes    = pool_sizes.data();
    pool_info.maxSets       = 1;
    
    if (vkCreateDescriptorPool(vk_device, &pool_info, nullptr, &descriptor_pool_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create descriptor pool");
    }
    
    // Allocate descriptor set
    VkDescriptorSetAllocateInfo alloc_info{};
    alloc_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    alloc_info.descriptorPool = descriptor_pool_;
    alloc_info.descriptorSetCount = 1;
    alloc_info.pSetLayouts = &descriptor_layout_;
    
    if (vkAllocateDescriptorSets(vk_device, &alloc_info, &descriptor_set_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to allocate descriptor set");
    }
}

void VulkanLightingPass::create_output_image(uint32_t width, uint32_t height) {
    VkDevice vk_device = device_->get_device();
    VkPhysicalDevice physical_device = device_->get_physical_device();
    
    VkImageCreateInfo image_info{};
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    image_info.extent = {width, height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                       VK_IMAGE_USAGE_SAMPLED_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    
    if (vkCreateImage(vk_device, &image_info, nullptr, &output_image_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create output image");
    }
    
    VkMemoryRequirements mem_reqs;
    vkGetImageMemoryRequirements(vk_device, output_image_, &mem_reqs);
    
    VkMemoryAllocateInfo alloc_info{};
    alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_info.allocationSize = mem_reqs.size;
    alloc_info.memoryTypeIndex = device_->find_memory_type(
        mem_reqs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    
    if (vkAllocateMemory(vk_device, &alloc_info, nullptr, &output_memory_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to allocate output image memory");
    }
    
    vkBindImageMemory(vk_device, output_image_, output_memory_, 0);
    
    VkImageViewCreateInfo view_info{};
    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_info.image = output_image_;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view_info.subresourceRange.baseMipLevel = 0;
    view_info.subresourceRange.levelCount = 1;
    view_info.subresourceRange.baseArrayLayer = 0;
    view_info.subresourceRange.layerCount = 1;
    
    if (vkCreateImageView(vk_device, &view_info, nullptr, &output_view_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create output image view");
    }
}

void VulkanLightingPass::create_render_pass() {
    VkDevice vk_device = device_->get_device();

    VkAttachmentDescription color{};
    color.format         = VK_FORMAT_R16G16B16A16_SFLOAT;
    color.samples        = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout    = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkAttachmentReference color_ref{};
    color_ref.attachment = 0;
    color_ref.layout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments    = &color_ref;

    // External → subpass 0: wait for prior fragment shader reads to finish
    // before we write the color attachment. Subpass 0 → external: ensure the
    // color writes are visible to subsequent fragment shader reads (the
    // post-processing or composite stage).
    std::array<VkSubpassDependency, 2> deps{};
    deps[0].srcSubpass    = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass    = 0;
    deps[0].srcStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[0].dstStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    deps[1].srcSubpass    = 0;
    deps[1].dstSubpass    = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo rp_info{};
    rp_info.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rp_info.attachmentCount = 1;
    rp_info.pAttachments    = &color;
    rp_info.subpassCount    = 1;
    rp_info.pSubpasses      = &subpass;
    rp_info.dependencyCount = static_cast<uint32_t>(deps.size());
    rp_info.pDependencies   = deps.data();

    if (vkCreateRenderPass(vk_device, &rp_info, nullptr, &render_pass_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create lighting pass render pass");
    }
}

void VulkanLightingPass::create_framebuffer(uint32_t width, uint32_t height) {
    VkDevice vk_device = device_->get_device();

    VkFramebufferCreateInfo fb_info{};
    fb_info.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fb_info.renderPass      = render_pass_;
    fb_info.attachmentCount = 1;
    fb_info.pAttachments    = &output_view_;
    fb_info.width           = width;
    fb_info.height          = height;
    fb_info.layers          = 1;

    if (vkCreateFramebuffer(vk_device, &fb_info, nullptr, &framebuffer_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create lighting pass framebuffer");
    }
}

// PBR deferred-lighting shader, adapted from the shipped
// shaders/lighting_pass.frag. Differences from the shipped version:
//   * LightBuffer is a readonly SSBO (dynamic-size) instead of a UBO with a
//     fixed-size array — the existing CPU-side buffer was already allocated
//     as a storage buffer.
//   * `lightCount` lives in the push-constant block instead of inside the
//     buffer (saves a separate UBO allocation).
//   * `viewInv` / `projInv` push constants from the shipped shader are
//     dropped — they were dead code (world position is read from the
//     G-Buffer, not reconstructed from depth).
// Total push-constant size: 32 bytes (well under the 128-byte spec
// guarantee).
static const char* kLightingVertSrc = R"GLSL(
#version 450
layout(location = 0) out vec2 outTexCoord;
void main() {
    outTexCoord = vec2((gl_VertexIndex == 0) ? 2.0 : 0.0,
                       (gl_VertexIndex == 2) ? 2.0 : 0.0);
    gl_Position = vec4(outTexCoord * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

// NOTE: this inline fragment source is a NON-AUTHORITATIVE reference. This GCC
// build can't compile GLSL at runtime, so the fragment shader always loads from
// the pre-compiled kLightingPassFragSpv (lighting_pass_spirv.h). The authoritative
// GLSL — including the LTC area-light path (bindings 15/16) — lives in
// tools/lighting_pass.frag; edit that and regenerate the SPIR-V header. This
// string is kept only as documentation and may lag behind.
static const char* kLightingFragSrc = R"GLSL(
#version 450

layout(location = 0) in vec2 inTexCoord;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D positionTex;
layout(set = 0, binding = 1) uniform sampler2D normalTex;
layout(set = 0, binding = 2) uniform sampler2D albedoTex;
layout(set = 0, binding = 3) uniform sampler2D materialTex;
layout(set = 0, binding = 4) uniform sampler2D depthTex;
layout(set = 0, binding = 5) uniform sampler2DArray shadowMap;
layout(set = 0, binding = 6) uniform samplerCube   pointShadowMap;

struct Light {
    vec4 position;
    vec4 direction;
    vec4 colorRadius;
    vec4 attenuation;
    mat4 shadowMatrix;
    uint shadowMapIndex;
    uint castsShadow;
    uint _pad0;
    uint _pad1;
};

layout(set = 0, binding = 7) readonly buffer LightBuffer {
    Light lights[];
} lightBuffer;

// IBL inputs. Baked once at startup by VulkanEnvironmentMap::bake_ibl():
//   8 = diffuse irradiance cubemap (32^2 per face, low-frequency convolution)
//   9 = prefiltered specular environment cubemap (mip chain encodes roughness)
//  10 = BRDF integration LUT (R16G16: split-sum scale + bias)
// pc.iblPrefilterMips carries the max mip level for the roughness LOD calc.
layout(set = 0, binding = 8)  uniform samplerCube iblIrradiance;
layout(set = 0, binding = 9)  uniform samplerCube iblPrefilter;
layout(set = 0, binding = 10) uniform sampler2D   iblBrdfLut;
// Base environment cubemap — sampled directly to draw the sky at pixels
// where the G-Buffer has no geometry. Folded into this pass so the sky
// doesn't need its own render pass (which caused cross-pass sync issues
// with the WBOIT transparent path).
layout(set = 0, binding = 11) uniform samplerCube envCubemap;
// SSAO occlusion (R8): 1 = fully visible, 0 = fully occluded. Multiplied
// into the ambient/IBL term (NOT direct light) so the indirect term
// represents how much sky / surrounding bounce can reach this pixel.
layout(set = 0, binding = 12) uniform sampler2D ssaoTex;
// binding 13 = TLAS (declared elsewhere when RT is enabled)
layout(set = 0, binding = 14) uniform sampler2D cloudShadow; // top-down sun transmittance

layout(push_constant) uniform Constants {
    vec3  cameraPos;
    float ambientIntensity;
    vec3  ambientColor;
    uint  lightCount;
    float iblPrefilterMips;  // last valid mip level; 0 = no IBL
    float iblIntensity;      // 0..1+, blends IBL ambient against constant
    vec2  _pad;
    mat4  invViewProj;       // for reconstructing view rays at empty pixels (sky)
    vec4  cloudParams;       // x=center.x, y=center.z, z=half_extent, w=enabled
} pc;

// How much sun reaches `worldPos` through the clouds overhead (1 = clear).
float cloudShadowFactor(vec3 worldPos) {
    if (pc.cloudParams.w < 0.5) return 1.0;
    vec2 uv = (worldPos.xz - pc.cloudParams.xy) / (2.0 * pc.cloudParams.z) + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) return 1.0;
    return clamp(texture(cloudShadow, uv).r, 0.0, 1.0);
}

const float PI = 3.14159265359;

vec3 fresnelSchlickRoughness(float cosTheta, vec3 F0, float roughness) {
    // Karis approximation: the rough-grazing factor desaturates F0 when the
    // surface is rough, so highlights don't unrealistically pop.
    vec3 r = max(vec3(1.0 - roughness), F0);
    return F0 + (r - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

vec3 computeIBL(vec3 N, vec3 V, vec3 albedo, float metallic, float roughness, float ao) {
    if (pc.iblPrefilterMips <= 0.0) return vec3(0.0);
    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    float NdotV = max(dot(N, V), 0.0);
    vec3 F = fresnelSchlickRoughness(NdotV, F0, roughness);
    vec3 kS = F;
    vec3 kD = (1.0 - kS) * (1.0 - metallic);

    vec3 irradiance = texture(iblIrradiance, N).rgb;
    vec3 diffuse    = irradiance * albedo;

    vec3 R = reflect(-V, N);
    float lod = roughness * pc.iblPrefilterMips;
    vec3 prefiltered = textureLod(iblPrefilter, R, lod).rgb;
    vec2 brdf = texture(iblBrdfLut, vec2(NdotV, roughness)).rg;
    vec3 specular = prefiltered * (F * brdf.x + brdf.y);
    // Dampen IBL specular for non-metals — see lighting_pass.frag for the
    // full rationale (Karis split-sum bias term over-reflects dielectrics).
    float spec_gate = mix(0.03, 1.0, metallic * metallic);
    // Specular occlusion (Lagarde): suppress environment reflections (the sky /
    // sun) on surfaces that are occluded — otherwise the skybox + its light
    // source reflect onto indoor walls that can't actually see the sky.
    float specOcc = clamp(pow(NdotV + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao, 0.0, 1.0);
    specular *= spec_gate * specOcc;

    return kD * diffuse + specular;
}

vec3 fresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

float DistributionGGX(vec3 N, vec3 H, float roughness) {
    float a  = roughness * roughness;
    float a2 = a * a;
    float NdotH  = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;
    float denom = (NdotH2 * (a2 - 1.0) + 1.0);
    denom = PI * denom * denom;
    return a2 / max(denom, 1e-6);
}

float GeometrySchlickGGX(float NdotV, float roughness) {
    float r = (roughness + 1.0);
    float k = (r * r) / 8.0;
    return NdotV / (NdotV * (1.0 - k) + k);
}

float GeometrySmith(vec3 N, vec3 V, vec3 L, float roughness) {
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    return GeometrySchlickGGX(NdotV, roughness) *
           GeometrySchlickGGX(NdotL, roughness);
}

// PCF for a 2D-array shadow map. `uv` is the projected shadow-space UV,
// `layer` selects the cascade (0 for the single-cascade setup), and
// `expected_depth` is proj.z — the fragment's depth in light space, which
// gets compared against the depth buffer at each tap.
float PCF(sampler2DArray sm, vec2 uv, float layer, float expected_depth, float bias) {
    float shadow = 0.0;
    vec2 texelSize = 1.0 / vec2(textureSize(sm, 0).xy);
    // 5x5 kernel (25 taps): noticeably smoother penumbra than the old 3x3.
    for (int x = -2; x <= 2; ++x) {
        for (int y = -2; y <= 2; ++y) {
            float pcfDepth = texture(sm, vec3(uv + vec2(x, y) * texelSize, layer)).r;
            shadow += (expected_depth - bias) > pcfDepth ? 0.0 : 1.0;
        }
    }
    return shadow / 25.0;
}

float directionalShadow(vec3 worldPos, vec3 normal, Light L) {
    if (L.castsShadow == 0u) return 1.0;
    vec4 fragPosLS = L.shadowMatrix * vec4(worldPos, 1.0);
    vec3 proj = fragPosLS.xyz / max(fragPosLS.w, 1e-4);
    proj.xy = proj.xy * 0.5 + 0.5;
    // Out of the shadow frustum: treat as fully lit. CLAMP_TO_EDGE on the
    // shadow sampler would otherwise sample whatever was at the texture
    // border, which paints phantom shadows beyond the frustum.
    if (proj.z > 1.0 || proj.z < 0.0 ||
        proj.x < 0.0 || proj.x > 1.0 ||
        proj.y < 0.0 || proj.y > 1.0) return 1.0;
    // Small shader-side bias only — the shadow raster pipeline applies the main
    // slope-scaled depth bias, so a large value here would just peter-pan
    // (detach contact shadows). Lowered from 0.05/0.005.
    float bias = max(0.02 * (1.0 - dot(normal, -L.direction.xyz)), 0.0015);
    return PCF(shadowMap, proj.xy, float(L.shadowMapIndex), proj.z, bias);
}

float pointShadow(vec3 worldPos, Light L) {
    if (L.castsShadow == 0u) return 1.0;
    vec3 fragToLight = worldPos - L.position.xyz;
    float closest = texture(pointShadowMap, fragToLight).r * L.colorRadius.w;
    return length(fragToLight) - 0.005 > closest ? 0.0 : 1.0;
}

vec3 evaluateLight(Light L, vec3 N, vec3 V, vec3 worldPos,
                   vec3 albedo, float roughness, float metallic) {
    vec3 lightDir;
    float distance    = 1.0;
    float attenuation = 1.0;
    if (L.position.w == 0.0) {
        lightDir = normalize(-L.direction.xyz);
    } else {
        vec3 toLight = L.position.xyz - worldPos;
        distance     = length(toLight);
        lightDir     = toLight / max(distance, 1e-4);
        attenuation  = 1.0 / max(L.attenuation.x +
                                 L.attenuation.y * distance +
                                 L.attenuation.z * distance * distance, 1e-4);
    }

    vec3 H = normalize(V + lightDir);
    float NdotL = max(dot(N, lightDir), 0.0);
    float NdotV = max(dot(N, V),         0.0);

    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    vec3 F  = fresnelSchlick(max(dot(H, V), 0.0), F0);
    float NDF = DistributionGGX(N, H, roughness);
    float G   = GeometrySmith(N, V, lightDir, roughness);

    vec3 kS = F;
    vec3 kD = (vec3(1.0) - kS) * (1.0 - metallic);
    vec3 numerator   = NDF * G * F;
    float denominator = 4.0 * NdotV * NdotL + 1e-4;
    vec3 specular = numerator / denominator;

    vec3 radiance = L.colorRadius.xyz * L.direction.w * attenuation;
    float shadow  = (L.position.w == 1.0)
                        ? pointShadow(worldPos, L)
                        : directionalShadow(worldPos, N, L);
    // The directional (sun) light is additionally occluded by clouds overhead.
    if (L.position.w == 0.0) shadow *= cloudShadowFactor(worldPos);

    return (kD * albedo / PI + specular) * radiance * NdotL * shadow;
}

void main() {
    // Sky branch: pixels where the G-Buffer wrote no geometry have depth
    // still at the cleared value of 1.0. Reconstruct the world-space view
    // ray per-pixel and sample the environment cubemap. Doing this here
    // (rather than in a separate sky pass) keeps depth + HDR state owned
    // entirely by this pass, sidestepping cross-pass sync problems that
    // were poisoning the downstream WBOIT transparent compositing.
    float gbufferDepth = texture(depthTex, inTexCoord).r;
    if (gbufferDepth >= 1.0 - 1e-5) {
        vec2 ndc = inTexCoord * 2.0 - 1.0;
        // Position-independent view ray: unproject TWO points along the pixel's
        // ray (near + far) and take their difference. Subtracting the camera
        // position from a single far-plane world point (the old method) loses
        // float precision when the camera is far from the origin, which made the
        // reconstructed direction degenerate → the sky sampled a flat grey texel.
        vec4 wNear = pc.invViewProj * vec4(ndc, 0.0, 1.0);
        vec4 wFar  = pc.invViewProj * vec4(ndc, 1.0, 1.0);
        vec3 viewDir = normalize(wFar.xyz / wFar.w - wNear.xyz / wNear.w);
        outColor = vec4(texture(envCubemap, viewDir).rgb, 1.0);
        return;
    }

    vec4 normalSample   = texture(normalTex,   inTexCoord);
    vec4 albedoSample   = texture(albedoTex,   inTexCoord);
    vec4 materialSample = texture(materialTex, inTexCoord);
    vec3 worldPos = texture(positionTex, inTexCoord).xyz;
    vec3 N        = normalize(normalSample.xyz);
    float roughness = normalSample.a;
    vec3 albedo   = albedoSample.rgb;
    float metallic = albedoSample.a;
    // materialTex layout (see vulkan_g_buffer.cpp): (emissive.rgb, ao).
    vec3  emissive   = materialSample.rgb;
    float occlusion  = materialSample.a;

    vec3 V = normalize(pc.cameraPos - worldPos);

    // Direct + ambient contributions are scaled by AO so darker pockets
    // read as recessed; emissive bypasses AO (light-emitting surfaces
    // shouldn't get shaded into oblivion).
    //
    // Ambient = blend of (legacy constant) and (IBL split-sum). When the
    // IBL precompute didn't run (iblPrefilterMips == 0), only the constant
    // term contributes — preserves behavior for scenes that don't ship an
    // env map. When IBL is active, iblIntensity in [0, 1] controls how
    // much it replaces the constant term.
    // SSAO modulates only the ambient/IBL term — physically it represents
    // how much indirect light reaches the surface, not how much direct
    // light is blocked (which is what shadow maps already model). It also
    // drives the IBL specular occlusion inside computeIBL.
    float ssao = texture(ssaoTex, inTexCoord).r;
    vec3 ambient_const = pc.ambientColor * pc.ambientIntensity * albedo;
    vec3 ambient_ibl   = computeIBL(N, V, albedo, metallic, roughness, ssao);
    vec3 ambient = mix(ambient_const, ambient_ibl, pc.iblIntensity);
    ambient *= ssao;

    vec3 direct  = vec3(0.0);
    for (uint i = 0u; i < pc.lightCount; ++i) {
        direct += evaluateLight(lightBuffer.lights[i], N, V, worldPos, albedo, roughness, metallic);
    }
    vec3 color = (ambient + direct) * occlusion + emissive;

    outColor = vec4(color, 1.0);
}
)GLSL";

void VulkanLightingPass::create_gbuffer_sampler() {
    VkDevice vk_device = device_->get_device();

    VkSamplerCreateInfo info{};
    info.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter    = VK_FILTER_NEAREST;
    info.minFilter    = VK_FILTER_NEAREST;
    info.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.borderColor  = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;

    if (vkCreateSampler(vk_device, &info, nullptr, &gbuffer_sampler_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create G-Buffer sampler");
    }
}

void VulkanLightingPass::create_shadow_sampler() {
    VkDevice vk_device = device_->get_device();

    VkSamplerCreateInfo info{};
    info.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter    = VK_FILTER_LINEAR;
    info.minFilter    = VK_FILTER_LINEAR;
    info.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    info.borderColor  = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE; // depth=1 → "lit"

    if (vkCreateSampler(vk_device, &info, nullptr, &shadow_sampler_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create shadow sampler");
    }
}

void VulkanLightingPass::create_dummy_shadow_textures() {
    VkDevice vk_device = device_->get_device();

    auto allocate_image = [&](VkImageCreateInfo& image_info,
                              VkImage& out_image, VkDeviceMemory& out_mem) {
        if (vkCreateImage(vk_device, &image_info, nullptr, &out_image) != VK_SUCCESS) {
            throw std::runtime_error("Failed to create dummy shadow image");
        }
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(vk_device, out_image, &req);
        VkMemoryAllocateInfo alloc{};
        alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize  = req.size;
        alloc.memoryTypeIndex = device_->find_memory_type(
            req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vkAllocateMemory(vk_device, &alloc, nullptr, &out_mem) != VK_SUCCESS) {
            throw std::runtime_error("Failed to allocate dummy shadow memory");
        }
        vkBindImageMemory(vk_device, out_image, out_mem, 0);
    };

    // 2D array (1 layer) — matches sampler2DArray binding.
    VkImageCreateInfo arr_info{};
    arr_info.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    arr_info.imageType     = VK_IMAGE_TYPE_2D;
    arr_info.format        = VK_FORMAT_D32_SFLOAT;
    arr_info.extent        = {1, 1, 1};
    arr_info.mipLevels     = 1;
    arr_info.arrayLayers   = 1;
    arr_info.samples       = VK_SAMPLE_COUNT_1_BIT;
    arr_info.tiling        = VK_IMAGE_TILING_OPTIMAL;
    arr_info.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    arr_info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    arr_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    allocate_image(arr_info, dummy_shadow_2d_array_image_, dummy_shadow_2d_array_mem_);

    VkImageViewCreateInfo arr_view{};
    arr_view.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    arr_view.image    = dummy_shadow_2d_array_image_;
    arr_view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    arr_view.format   = VK_FORMAT_D32_SFLOAT;
    arr_view.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_DEPTH_BIT;
    arr_view.subresourceRange.baseMipLevel   = 0;
    arr_view.subresourceRange.levelCount     = 1;
    arr_view.subresourceRange.baseArrayLayer = 0;
    arr_view.subresourceRange.layerCount     = 1;
    if (vkCreateImageView(vk_device, &arr_view, nullptr, &dummy_shadow_2d_array_view_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create dummy 2D-array shadow view");
    }

    // Cubemap (6 faces) — matches samplerCube binding.
    VkImageCreateInfo cube_info = arr_info;
    cube_info.arrayLayers = 6;
    cube_info.flags       = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    allocate_image(cube_info, dummy_shadow_cube_image_, dummy_shadow_cube_mem_);

    VkImageViewCreateInfo cube_view = arr_view;
    cube_view.image    = dummy_shadow_cube_image_;
    cube_view.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
    cube_view.subresourceRange.layerCount = 6;
    if (vkCreateImageView(vk_device, &cube_view, nullptr, &dummy_shadow_cube_view_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create dummy cube shadow view");
    }

    // 1x1 R8_UNORM SSAO dummy. Cleared and seeded with 1.0 below so the
    // shader's `ambient *= ssao` multiply is a no-op when no SSAO texture
    // is bound.
    VkImageCreateInfo ssao_info{};
    ssao_info.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ssao_info.imageType     = VK_IMAGE_TYPE_2D;
    ssao_info.format        = VK_FORMAT_R8_UNORM;
    ssao_info.extent        = {1, 1, 1};
    ssao_info.mipLevels     = 1;
    ssao_info.arrayLayers   = 1;
    ssao_info.samples       = VK_SAMPLE_COUNT_1_BIT;
    ssao_info.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ssao_info.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ssao_info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ssao_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    allocate_image(ssao_info, dummy_ssao_image_, dummy_ssao_mem_);

    VkImageViewCreateInfo ssao_v{};
    ssao_v.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ssao_v.image    = dummy_ssao_image_;
    ssao_v.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ssao_v.format   = VK_FORMAT_R8_UNORM;
    ssao_v.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ssao_v.subresourceRange.levelCount = 1;
    ssao_v.subresourceRange.layerCount = 1;
    if (vkCreateImageView(vk_device, &ssao_v, nullptr, &dummy_ssao_view_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create dummy SSAO view");
    }

    // The dummy images are still in UNDEFINED layout, but the descriptor
    // says SHADER_READ_ONLY_OPTIMAL. Run a one-shot transition to bring
    // them into the right layout. Use the device's command pool and the
    // graphics queue directly — the shadow textures are static, this only
    // happens once at startup.
    VkCommandBufferAllocateInfo cmd_alloc{};
    cmd_alloc.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmd_alloc.commandPool        = device_->get_command_pool();
    cmd_alloc.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd_alloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(vk_device, &cmd_alloc, &cmd) != VK_SUCCESS) {
        throw std::runtime_error("Failed to allocate dummy-shadow transition command buffer");
    }

    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);

    // Clear-and-transition the depth-format dummies to a known "fully lit"
    // value of 1.0. Without the clear, the dummy memory is uninitialized,
    // so the shadow PCF / point-shadow shader reads garbage — which for
    // point lights (whose default in LightComponent has cast_shadow=true)
    // means the light is randomly attenuated to ~zero.
    auto clear_and_transition = [&](VkImage image, uint32_t layer_count) {
        VkImageMemoryBarrier b{};
        b.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout                   = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout                   = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.image                       = image;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        b.subresourceRange.levelCount = 1;
        b.subresourceRange.layerCount = layer_count;
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);

        VkClearDepthStencilValue clear{};
        clear.depth = 1.0f;
        VkImageSubresourceRange r{};
        r.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        r.levelCount = 1;
        r.layerCount = layer_count;
        vkCmdClearDepthStencilImage(cmd, image,
                                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                    &clear, 1, &r);

        b.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
    };
    clear_and_transition(dummy_shadow_2d_array_image_, 1);
    clear_and_transition(dummy_shadow_cube_image_,     6);

    // SSAO dummy: transition to TRANSFER_DST, clear to white (1.0), then
    // to SHADER_READ_ONLY. Done inline rather than via the generic
    // `transition` lambda because the dummy needs a real color value the
    // shader reads, not just a layout.
    {
        VkImageMemoryBarrier b{};
        b.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout                   = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout                   = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.image                       = dummy_ssao_image_;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange.levelCount = 1;
        b.subresourceRange.layerCount = 1;
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);

        VkClearColorValue clear{};
        clear.float32[0] = 1.0f;
        VkImageSubresourceRange r{};
        r.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        r.levelCount = 1;
        r.layerCount = 1;
        vkCmdClearColorImage(cmd, dummy_ssao_image_,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             &clear, 1, &r);

        b.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &b);
    }

    vkEndCommandBuffer(cmd);

    VkSubmitInfo submit{};
    submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers    = &cmd;
    vkQueueSubmit(device_->get_graphics_queue(), 1, &submit, VK_NULL_HANDLE);
    vkQueueWaitIdle(device_->get_graphics_queue());
    vkFreeCommandBuffers(vk_device, device_->get_command_pool(), 1, &cmd);
}

void VulkanLightingPass::create_pipeline() {
    VkDevice vk_device = device_->get_device();

    auto vert = shader_registry_->compile_glsl(kLightingVertSrc, ShaderStage::Vertex,
                                               "lighting_pass.vert");
    if (!vert) {
        vert = shader_registry_->create_from_spirv(kLightingPassVertSpv, kLightingPassVertSpv_size,
                                                   ShaderStage::Vertex, "lighting_pass.vert");
    }
    // Force the pre-compiled SPIR-V — the runtime glslang path can't
    // compile GL_EXT_ray_query without explicit target-env setup, and
    // the embedded GLSL string would have to be kept in sync with the
    // disk .frag (now non-trivial with the RT additions). The SPIR-V
    // is the source of truth.
    //
    // TWO VARIANTS, chosen by what the device actually supports. This is not an
    // optimisation: SPIR-V declaring the RayQueryKHR capability is INVALID on a
    // device without VK_KHR_ray_query, and drivers are not required to tell you
    // so. v0.6.2 shipped only the ray-query variant and crashed inside
    // vkCreateGraphicsPipelines on an AMD RX 5700 -- no error, no validation
    // message, just a dead process. RDNA 1, GTX 10-series and most integrated
    // GPUs are all in that category, so this was not an exotic configuration.
    //
    // A THIRD for the same reason: the ray-query variant also lets a warp vote
    // on its shadow probes, which needs subgroup vote + ballot in the fragment
    // stage -- optional in Vulkan (only compute is guaranteed). A ray-tracing
    // GPU without it gets the same shader minus the vote: identical shadows,
    // just the warp-wide early-out missing.
    const bool rt   = device_->has_ray_tracing();
    const bool vote = rt && device_->has_fragment_subgroup_vote();
    auto frag = vote
        ? shader_registry_->create_from_spirv(kLightingPassFragSpv,
                                              kLightingPassFragSpv_size,
                                              ShaderStage::Fragment,
                                              "lighting_pass.frag")
        : rt
        ? shader_registry_->create_from_spirv(kLightingPassFragRtNoVoteSpv,
                                              kLightingPassFragRtNoVoteSpv_size,
                                              ShaderStage::Fragment,
                                              "lighting_pass.frag[rt-no-vote]")
        : shader_registry_->create_from_spirv(kLightingPassFragNoRtSpv,
                                              kLightingPassFragNoRtSpv_size,
                                              ShaderStage::Fragment,
                                              "lighting_pass.frag[no-rt]");
    spdlog::info("VulkanLightingPass: using the {} fragment shader",
                 vote ? "ray-query" : rt ? "ray-query (no warp vote)" : "non-ray-traced");
    if (!vert || !frag) {
        throw std::runtime_error("Failed to compile lighting shaders");
    }

    VkPushConstantRange push_range{};
    push_range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    push_range.offset     = 0;
    push_range.size       = sizeof(float) * 32; // 48B legacy/IBL + 64B mat4 + 16B cloudParams

    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount         = 1;
    layout_info.pSetLayouts            = &descriptor_layout_;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges    = &push_range;

    if (vkCreatePipelineLayout(vk_device, &layout_info, nullptr, &pipeline_layout_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create lighting pipeline layout");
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

    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    std::array<VkDynamicState, 2> dyn_states{
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
    };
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
    rs.cullMode    = VK_CULL_MODE_NONE;
    rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo cb{};
    cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1;
    cb.pAttachments    = &cba;

    VkGraphicsPipelineCreateInfo info{};
    info.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount          = static_cast<uint32_t>(stages.size());
    info.pStages             = stages.data();
    info.pVertexInputState   = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState      = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState   = &ms;
    info.pColorBlendState    = &cb;
    info.pDynamicState       = &dyn;
    info.layout              = pipeline_layout_;
    info.renderPass          = render_pass_;
    info.subpass             = 0;

    if (vkCreateGraphicsPipelines(vk_device, VK_NULL_HANDLE, 1, &info, nullptr,
                                  &pipeline_) != VK_SUCCESS) {
        throw std::runtime_error("Failed to create lighting pipeline");
    }
}

void VulkanLightingPass::update_descriptor_set() {
    if (descriptor_set_ == VK_NULL_HANDLE || gbuffer_ == nullptr ||
        gbuffer_sampler_ == VK_NULL_HANDLE || shadow_sampler_ == VK_NULL_HANDLE) {
        return;
    }

    std::array<VkImageView, 5> gbuffer_views{
        gbuffer_->get_depth_view(),   // binding 0: unused since F5 (positions come from depth); bound to depth until the binding is retired
        gbuffer_->get_normal_view(),
        gbuffer_->get_albedo_view(),
        gbuffer_->get_material_view(),
        gbuffer_->get_depth_view(),
    };

    std::array<VkDescriptorImageInfo, 22> image_infos{};
    for (uint32_t i = 0; i < 5; ++i) {
        image_infos[i].sampler     = gbuffer_sampler_;
        image_infos[i].imageView   = gbuffer_views[i];
        image_infos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    // Binding 4 is the G-buffer DEPTH, which the geometry pass leaves in
    // DEPTH_STENCIL_READ_ONLY (the transparent, froxel and volumetric passes
    // already say so). Declaring SHADER_READ_ONLY was
    // VUID-vkCmdDraw-imageLayout-00344 on every frame.
    image_infos[4].imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    image_infos[0].imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;   // depth too (F5)
    // Shadow maps fall back to the dummy 1×1 textures when no real shadow
    // map has been bound. The shader reads them unconditionally; the
    // `castsShadow` flag in each Light entry controls whether the result
    // is actually used.
    image_infos[5].sampler     = directional_shadow_sampler_ ? directional_shadow_sampler_ : shadow_sampler_;
    image_infos[5].imageView   = directional_shadow_view_    ? directional_shadow_view_    : dummy_shadow_2d_array_view_;
    // The real shadow map is left in DEPTH_STENCIL_READ_ONLY by its render pass
    // (the froxel and volumetric passes already declare that); the dummy was
    // transitioned to SHADER_READ_ONLY. Declaring SHADER_READ_ONLY for the real
    // one was VUID-vkCmdDraw-imageLayout-00344 on every run.
    image_infos[5].imageLayout = get_effective_directional_shadow_layout();
    image_infos[6].sampler     = point_shadow_sampler_       ? point_shadow_sampler_       : shadow_sampler_;
    image_infos[6].imageView   = point_shadow_view_          ? point_shadow_view_          : dummy_shadow_cube_view_;
    image_infos[6].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // IBL bindings 8 (irradiance cube), 9 (prefiltered cube), 10 (BRDF LUT 2D).
    // Fall back to the dummy point-shadow cube + dummy directional shadow
    // sampler if IBL hasn't been bound; the shader gates on
    // `iblPrefilterMips > 0` (set via push constants), so unused samples
    // never affect the output but Vulkan still requires valid descriptors.
    VkImageView dummy_cube_view = ibl_irradiance_view_ ? ibl_irradiance_view_ : dummy_shadow_cube_view_;
    VkSampler   dummy_cube_smp  = ibl_irradiance_sampler_ ? ibl_irradiance_sampler_ : shadow_sampler_;
    image_infos[7].sampler     = dummy_cube_smp;
    image_infos[7].imageView   = dummy_cube_view;
    image_infos[7].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    image_infos[8].sampler     = ibl_prefilter_sampler_ ? ibl_prefilter_sampler_ : shadow_sampler_;
    image_infos[8].imageView   = ibl_prefilter_view_    ? ibl_prefilter_view_    : dummy_shadow_cube_view_;
    image_infos[8].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    image_infos[9].sampler     = ibl_brdf_lut_sampler_  ? ibl_brdf_lut_sampler_  : gbuffer_sampler_;
    image_infos[9].imageView   = ibl_brdf_lut_view_     ? ibl_brdf_lut_view_     : dummy_shadow_2d_array_view_;
    image_infos[9].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // Env cubemap (binding 11) — sampled directly for the sky branch in
    // main(). Falls back to the dummy cube view if no env map was bound.
    image_infos[10].sampler     = env_cubemap_sampler_ ? env_cubemap_sampler_ : shadow_sampler_;
    image_infos[10].imageView   = env_cubemap_view_    ? env_cubemap_view_    : dummy_shadow_cube_view_;
    image_infos[10].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // SSAO (binding 12) — falls back to the 1x1 dummy R8 image cleared to
    // 1.0, so the shader's `ambient *= ssao` multiply is a no-op when no
    // SSAO texture is bound.
    image_infos[11].sampler     = ssao_sampler_ ? ssao_sampler_ : gbuffer_sampler_;
    image_infos[11].imageView   = ssao_view_    ? ssao_view_    : dummy_ssao_view_;
    image_infos[11].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // Cloud shadow (binding 14) — falls back to the 1×1 dummy (1.0 = no cloud
    // occlusion); cloudParams.w gates whether the shader uses it at all.
    image_infos[12].sampler     = cloud_shadow_sampler_ ? cloud_shadow_sampler_
                                  : (ssao_sampler_ ? ssao_sampler_ : gbuffer_sampler_);
    image_infos[12].imageView   = cloud_shadow_view_ ? cloud_shadow_view_ : dummy_ssao_view_;
    image_infos[12].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // LTC area-light LUTs (bindings 15/16). Fall back to the 1×1 dummy when not
    // created; area lights aren't shaded unless the tables are present, so the
    // descriptors just need to be valid.
    image_infos[13].sampler     = ltc1_tex_ ? ltc1_tex_->sampler() : gbuffer_sampler_;
    image_infos[13].imageView   = ltc1_tex_ ? ltc1_tex_->view()    : dummy_ssao_view_;
    image_infos[13].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    image_infos[14].sampler     = ltc2_tex_ ? ltc2_tex_->sampler() : gbuffer_sampler_;
    image_infos[14].imageView   = ltc2_tex_ ? ltc2_tex_->view()    : dummy_ssao_view_;
    image_infos[14].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // Spot cookie (binding 17) — 1×1 dummy fallback (sampled only when a light's
    // cookie flag is set, so the dummy is never actually read).
    image_infos[15].sampler     = cookie_sampler_ ? cookie_sampler_ : gbuffer_sampler_;
    image_infos[15].imageView   = cookie_view_    ? cookie_view_    : dummy_ssao_view_;
    image_infos[15].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // The G-buffer's surface target (binding 18): the shading model and its layer.
    image_infos[16].sampler     = gbuffer_sampler_;
    image_infos[16].imageView   = gbuffer_->get_surface_view();
    image_infos[16].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    // The sun through glass and water (bindings 19, 20, 21): the 1x1 dummy and the
    // all-zero block ("caustics off") until a caustics pass is bound.
    const bool caustics_bound = caustic_view_ && caustic_depth_view_ && caustic_receiver_view_ &&
                                caustic_screen_view_ && caustic_tint_view_ && caustic_sampler_ && caustic_ubo_;
    image_infos[17].sampler     = caustics_bound ? caustic_sampler_ : gbuffer_sampler_;
    image_infos[17].imageView   = caustics_bound ? caustic_view_ : dummy_ssao_view_;
    image_infos[17].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    image_infos[18].sampler     = caustics_bound ? caustic_sampler_ : gbuffer_sampler_;
    image_infos[18].imageView   = caustics_bound ? caustic_depth_view_ : dummy_ssao_view_;
    image_infos[18].imageLayout = caustics_bound ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                 : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    image_infos[19].sampler     = caustics_bound ? caustic_sampler_ : gbuffer_sampler_;
    image_infos[19].imageView   = caustics_bound ? caustic_receiver_view_ : dummy_ssao_view_;
    image_infos[19].imageLayout = image_infos[18].imageLayout;
    image_infos[20].sampler     = caustics_bound ? caustic_sampler_ : gbuffer_sampler_;
    image_infos[20].imageView   = caustics_bound ? caustic_screen_view_ : dummy_ssao_view_;
    image_infos[20].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    image_infos[21].sampler     = caustics_bound ? caustic_sampler_ : gbuffer_sampler_;
    image_infos[21].imageView   = caustics_bound ? caustic_tint_view_ : dummy_ssao_view_;
    image_infos[21].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorBufferInfo caustic_info{};
    caustic_info.buffer = caustics_bound ? caustic_ubo_ : caustic_off_ubo_;
    caustic_info.offset = 0;
    caustic_info.range  = caustics_bound ? caustic_ubo_range_ : VK_WHOLE_SIZE;

    // 7 g-buffer/shadow + 1 light SSBO + 3 IBL + 1 env + 1 SSAO + 1 cloud
    // + 2 LTC + 1 cookie + 1 surface + 6 caustics = 24.
    std::array<VkWriteDescriptorSet, 24> writes{};
    for (uint32_t i = 0; i < 7; ++i) {
        writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet          = descriptor_set_;
        writes[i].dstBinding      = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo      = &image_infos[i];
    }

    VkDescriptorBufferInfo light_info{};
    light_info.buffer = light_buffer_;
    light_info.offset = 0;
    light_info.range  = VK_WHOLE_SIZE;

    writes[7].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[7].dstSet          = descriptor_set_;
    writes[7].dstBinding      = 7;
    writes[7].descriptorCount = 1;
    writes[7].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[7].pBufferInfo     = &light_info;

    for (uint32_t i = 0; i < 5; ++i) {
        writes[8 + i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[8 + i].dstSet          = descriptor_set_;
        writes[8 + i].dstBinding      = 8 + i;
        writes[8 + i].descriptorCount = 1;
        writes[8 + i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[8 + i].pImageInfo      = &image_infos[7 + i];
    }
    writes[13].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[13].dstSet          = descriptor_set_;
    writes[13].dstBinding      = 14;
    writes[13].descriptorCount = 1;
    writes[13].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[13].pImageInfo      = &image_infos[12];

    // LTC LUTs → bindings 15, 16.
    for (uint32_t i = 0; i < 2; ++i) {
        writes[14 + i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[14 + i].dstSet          = descriptor_set_;
        writes[14 + i].dstBinding      = 15 + i;
        writes[14 + i].descriptorCount = 1;
        writes[14 + i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[14 + i].pImageInfo      = &image_infos[13 + i];
    }
    // Cookie → binding 17.
    writes[16].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[16].dstSet          = descriptor_set_;
    writes[16].dstBinding      = 17;
    writes[16].descriptorCount = 1;
    writes[16].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[16].pImageInfo      = &image_infos[15];
    // Surface → binding 18.
    writes[17].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[17].dstSet          = descriptor_set_;
    writes[17].dstBinding      = 18;
    writes[17].descriptorCount = 1;
    writes[17].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[17].pImageInfo      = &image_infos[16];
    // Caustics -> bindings 19, 20 (images) and 21 (the block).
    for (uint32_t i = 0; i < 2; ++i) {
        writes[18 + i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[18 + i].dstSet          = descriptor_set_;
        writes[18 + i].dstBinding      = 19 + i;
        writes[18 + i].descriptorCount = 1;
        writes[18 + i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[18 + i].pImageInfo      = &image_infos[17 + i];
    }
    writes[20].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[20].dstSet          = descriptor_set_;
    writes[20].dstBinding      = 21;
    writes[20].descriptorCount = 1;
    writes[20].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[20].pBufferInfo     = &caustic_info;
    writes[21].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[21].dstSet          = descriptor_set_;
    writes[21].dstBinding      = 22;
    writes[21].descriptorCount = 1;
    writes[21].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[21].pImageInfo      = &image_infos[19];
    writes[22].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[22].dstSet          = descriptor_set_;
    writes[22].dstBinding      = 23;
    writes[22].descriptorCount = 1;
    writes[22].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[22].pImageInfo      = &image_infos[20];
    writes[23].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[23].dstSet          = descriptor_set_;
    writes[23].dstBinding      = 24;
    writes[23].descriptorCount = 1;
    writes[23].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[23].pImageInfo      = &image_infos[21];

    vkUpdateDescriptorSets(device_->get_device(),
                           static_cast<uint32_t>(writes.size()), writes.data(),
                           0, nullptr);
}

void VulkanLightingPass::upload_lights(VkCommandBuffer cmd) {
    if (light_buffer_ == VK_NULL_HANDLE || lights_.empty() || cmd == VK_NULL_HANDLE) {
        return;
    }
    // In the command stream, not a memcpy into the one buffer: with two frames
    // in flight that overwrote the lights the previous frame was still lighting
    // with -- a muzzle flash's light could blink on the frame before.
    const size_t n = std::min<size_t>(lights_.size(), config_.max_lights);
    cmd_update_storage(cmd, light_buffer_, lights_.data(), sizeof(Light) * n);
}

void VulkanLightingPass::add_light(const Light& light) {
    if (light_count_ < config_.max_lights) {
        lights_.push_back(light);
        light_count_++;
    } else {
        spdlog::warn("Light limit reached, cannot add more lights");
    }
}

uint32_t VulkanLightingPass::add_directional_light(const glm::vec3& direction,
                                                   const glm::vec3& color,
                                                   float intensity,
                                                   bool casts_shadow,
                                                   const glm::mat4& shadow_view_proj) {
    if (light_count_ >= config_.max_lights) {
        spdlog::warn("Light limit reached, cannot add directional light");
        return UINT32_MAX;
    }
    Light light{};
    // Lighting shader convention: position.w == 0 => directional.
    light.position    = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
    const glm::vec3 dir =
        (glm::dot(direction, direction) > 0.0f) ? glm::normalize(direction)
                                                : glm::vec3(0.0f, -1.0f, 0.0f);
    light.direction   = glm::vec4(dir, intensity);
    // A directional light has no radius: the slot carries its shadow's reach (0.9.5).
    light.color_radius = glm::vec4(color, shadow_distance_);
    // attenuation.w: how deep the shadow box is, so the shader's bias stays in metres.
    light.attenuation = glm::vec4(1.0f, 0.0f, 0.0f, sun_shadow_depth_);
    light.shadow_matrix = shadow_view_proj;
    light.shadow_map_index = 0;
    light.casts_shadow = casts_shadow ? 1u : 0u;
    add_light(light);
    return light_count_ - 1;
}

uint32_t VulkanLightingPass::add_point_light(const glm::vec3& position,
                                             const glm::vec3& color,
                                             float intensity,
                                             float radius,
                                             bool casts_shadow) {
    if (light_count_ >= config_.max_lights) {
        spdlog::warn("Light limit reached, cannot add point light");
        return UINT32_MAX;
    }
    Light light{};
    // position.w == 1 => point light.
    light.position = glm::vec4(position, 1.0f);
    light.direction = glm::vec4(0.0f, 0.0f, 0.0f, intensity);
    light.color_radius = glm::vec4(color, radius);
    // Standard "OpenGL distance falloff" curve: 1, 4.5/r, 75/(r*r).
    const float r = (radius > 0.0f) ? radius : 1.0f;
    light.attenuation = glm::vec4(1.0f, 4.5f / r, 75.0f / (r * r), 0.0f);
    light.shadow_matrix = glm::mat4(1.0f);
    light.casts_shadow = casts_shadow ? 1u : 0u;
    add_light(light);
    return light_count_ - 1;
}

uint32_t VulkanLightingPass::add_spot_light(const glm::vec3& position,
                                            const glm::vec3& direction,
                                            const glm::vec3& color,
                                            float intensity,
                                            float range,
                                            float outer_cone_cos,
                                            float inner_cone_cos,
                                            bool casts_shadow,
                                            const glm::mat4& cookie_vp,
                                            bool has_cookie) {
    if (light_count_ >= config_.max_lights) {
        spdlog::warn("Light limit reached, cannot add spot light");
        return UINT32_MAX;
    }
    Light light{};
    // position.w == 2 => spot light.
    light.position = glm::vec4(position, 2.0f);
    const glm::vec3 dir =
        (glm::dot(direction, direction) > 0.0f) ? glm::normalize(direction)
                                                : glm::vec3(0.0f, -1.0f, 0.0f);
    light.direction = glm::vec4(dir, intensity);
    light.color_radius = glm::vec4(color, range);
    const float r = (range > 0.0f) ? range : 1.0f;
    light.attenuation = glm::vec4(1.0f, 4.5f / r, 75.0f / (r * r), outer_cone_cos);
    // Spot shadows use ray queries (not the matrix), so shadow_matrix is free to
    // carry the cookie projection. _pad[0] = cookie flag; _pad[1] = inner-cone
    // cosine (float bits) for the cone falloff in the shader.
    light.shadow_matrix = cookie_vp;
    light.casts_shadow = casts_shadow ? 1u : 0u;
    light._pad[0] = has_cookie ? 1u : 0u;
    const float inner = (inner_cone_cos > outer_cone_cos) ? inner_cone_cos : 1.0f;
    std::memcpy(&light._pad[1], &inner, sizeof(float));
    add_light(light);
    return light_count_ - 1;
}

void VulkanLightingPass::set_cookie(VkImageView view, VkSampler sampler) {
    cookie_view_    = view;
    cookie_sampler_ = sampler;
    update_descriptor_set();
}

void VulkanLightingPass::set_caustics(VkImageView caustic_map, VkImageView caster_depth, VkImageView receiver_depth,
                                      VkImageView screen, VkImageView caster_tint, VkSampler sampler,
                                      VkBuffer ubo, VkDeviceSize ubo_range) {
    caustic_view_       = caustic_map;
    caustic_depth_view_ = caster_depth;
    caustic_receiver_view_ = receiver_depth;
    caustic_screen_view_   = screen;
    caustic_tint_view_     = caster_tint;
    caustic_sampler_    = sampler;
    caustic_ubo_        = ubo;
    caustic_ubo_range_  = ubo_range;
    update_descriptor_set();
}

// The block bound when there are no caustics: all zero, so caustics.params.x (on) is 0.
void VulkanLightingPass::create_caustics_off_ubo() {
    VkDevice vk = device_->get_device();
    constexpr VkDeviceSize kSize = 256;   // >= caustics.glsl's CausticUBO (3 mat4 + 3 vec4)
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size  = kSize;
    bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk, &bi, nullptr, &caustic_off_ubo_) != VK_SUCCESS)
        throw std::runtime_error("Failed to create the caustics-off block");
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk, caustic_off_ubo_, &req);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = device_->find_memory_type(req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(vk, &ai, nullptr, &caustic_off_memory_) != VK_SUCCESS)
        throw std::runtime_error("Failed to allocate the caustics-off block");
    vkBindBufferMemory(vk, caustic_off_ubo_, caustic_off_memory_, 0);
    void* p = nullptr;
    if (vkMapMemory(vk, caustic_off_memory_, 0, kSize, 0, &p) == VK_SUCCESS) {
        std::memset(p, 0, static_cast<size_t>(kSize));
        vkUnmapMemory(vk, caustic_off_memory_);
    }
}

uint32_t VulkanLightingPass::add_area_light(const glm::vec3& center,
                                            const glm::vec3& right,
                                            const glm::vec3& up,
                                            const glm::vec3& color,
                                            float intensity,
                                            float range,
                                            bool two_sided) {
    if (light_count_ >= config_.max_lights) {
        spdlog::warn("Light limit reached, cannot add area light");
        return UINT32_MAX;
    }
    Light light{};
    // type 3 == area. The rect spans center ± right ± up (half-edge vectors).
    light.position      = glm::vec4(center, 3.0f);
    light.direction     = glm::vec4(right, intensity);                // half-width edge
    light.color_radius  = glm::vec4(color, range);
    light.attenuation   = glm::vec4(up, two_sided ? 1.0f : 0.0f);     // half-height edge
    light.shadow_matrix = glm::mat4(1.0f);
    light.casts_shadow  = 0u;   // area-light shadows not implemented yet
    add_light(light);
    return light_count_ - 1;
}

void VulkanLightingPass::create_ltc_textures() {
    // 64×64 RGBA32F LUTs from the embedded Heitz tables (ltc_matrix.h).
    ltc1_tex_ = Texture::create_from_float_pixels(device_, LTC1, 64, 64);
    ltc2_tex_ = Texture::create_from_float_pixels(device_, LTC2, 64, 64);
    if (!ltc1_tex_ || !ltc2_tex_)
        spdlog::warn("VulkanLightingPass: LTC LUT upload failed; area lights will be dark");
    else
        spdlog::info("VulkanLightingPass: LTC area-light LUTs uploaded (64x64 RGBA32F)");
}

void VulkanLightingPass::set_directional_shadow_map(VkImageView view, VkSampler sampler) {
    directional_shadow_view_    = view;
    directional_shadow_sampler_ = sampler;
    update_descriptor_set();
}

void VulkanLightingPass::set_point_shadow_map(VkImageView view, VkSampler sampler) {
    point_shadow_view_    = view;
    point_shadow_sampler_ = sampler;
    update_descriptor_set();
}

void VulkanLightingPass::set_tlas(VkAccelerationStructureKHR tlas, uint64_t generation) {
    // Without ray tracing, binding 13 is a sampler slot rather than an
    // acceleration structure -- writing an AS descriptor there would be a type
    // mismatch. In practice no TLAS can exist on such a device, but relying on
    // that is relying on a caller elsewhere never making a mistake.
    if (!device_->has_ray_tracing()) return;

    // Skip the descriptor write when the handle hasn't actually changed —
    // main.cpp re-binds every frame for safety, but most frames the TLAS
    // handle is stable. vkUpdateDescriptorSets is not free.
    if (tlas == tlas_ && generation == tlas_gen_) return;
    tlas_ = tlas;
    tlas_gen_ = generation;
    if (descriptor_set_ == VK_NULL_HANDLE) return;

    // Write binding 13 with the (possibly null) TLAS. When `tlas` is null,
    // we skip the write entirely — the push-constant `rt_shadow_enabled`
    // flag must also be 0 in that case so the shader's RT branch is dead.
    if (tlas_ == VK_NULL_HANDLE) return;

    VkWriteDescriptorSetAccelerationStructureKHR as_write{};
    as_write.sType                       = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    as_write.accelerationStructureCount  = 1;
    as_write.pAccelerationStructures     = &tlas_;

    VkWriteDescriptorSet write{};
    write.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.pNext           = &as_write;
    write.dstSet          = descriptor_set_;
    write.dstBinding      = 13;
    write.descriptorCount = 1;
    write.descriptorType  = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    vkUpdateDescriptorSets(device_->get_device(), 1, &write, 0, nullptr);
}

void VulkanLightingPass::set_ssao_texture(VkImageView view, VkSampler sampler) {
    ssao_view_    = view;
    ssao_sampler_ = sampler;
    update_descriptor_set();
}

void VulkanLightingPass::set_cloud_shadow(VkImageView view, VkSampler sampler) {
    cloud_shadow_view_    = view;
    cloud_shadow_sampler_ = sampler;
    update_descriptor_set();
}

void VulkanLightingPass::set_env_cubemap(VkImageView view, VkSampler sampler) {
    env_cubemap_view_    = view;
    env_cubemap_sampler_ = sampler;
    update_descriptor_set();
}

void VulkanLightingPass::set_ibl_textures(VkImageView irradiance_view, VkSampler irradiance_sampler,
                                          VkImageView prefilter_view,  VkSampler prefilter_sampler,
                                          VkImageView brdf_lut_view,   VkSampler brdf_lut_sampler,
                                          uint32_t prefilter_mips) {
    // If any view/sampler is null, treat IBL as disabled — fall back to the
    // legacy constant ambient term in the shader by reporting mips=0.
    const bool all_set = (irradiance_view != VK_NULL_HANDLE && irradiance_sampler != VK_NULL_HANDLE &&
                         prefilter_view != VK_NULL_HANDLE && prefilter_sampler != VK_NULL_HANDLE &&
                         brdf_lut_view != VK_NULL_HANDLE && brdf_lut_sampler != VK_NULL_HANDLE);
    ibl_irradiance_view_   = all_set ? irradiance_view    : VK_NULL_HANDLE;
    ibl_irradiance_sampler_ = all_set ? irradiance_sampler : VK_NULL_HANDLE;
    ibl_prefilter_view_    = all_set ? prefilter_view     : VK_NULL_HANDLE;
    ibl_prefilter_sampler_ = all_set ? prefilter_sampler  : VK_NULL_HANDLE;
    ibl_brdf_lut_view_     = all_set ? brdf_lut_view      : VK_NULL_HANDLE;
    ibl_brdf_lut_sampler_  = all_set ? brdf_lut_sampler   : VK_NULL_HANDLE;
    ibl_prefilter_mips_    = all_set ? prefilter_mips     : 0u;
    update_descriptor_set();
}

void VulkanLightingPass::update_light(uint32_t index, const Light& light) {
    if (index < light_count_) {
        lights_[index] = light;
    }
}

void VulkanLightingPass::remove_light(uint32_t index) {
    if (index < light_count_) {
        lights_.erase(lights_.begin() + index);
        light_count_--;
    }
}

void VulkanLightingPass::clear_lights() {
    lights_.clear();
    light_count_ = 0;
}

const Light& VulkanLightingPass::get_light(uint32_t index) const {
    if (index >= light_count_) {
        throw std::out_of_range("Light index out of range");
    }
    return lights_[index];
}

void VulkanLightingPass::begin_pass(VkCommandBuffer cmd, uint32_t width, uint32_t height) {
    if (render_pass_ == VK_NULL_HANDLE || framebuffer_ == VK_NULL_HANDLE) {
        spdlog::warn("VulkanLightingPass::begin_pass called before render pass setup");
        return;
    }

    // Push the latest CPU-side light list to the GPU buffer just before the
    // pass executes (outside the render pass: an in-stream update).
    upload_lights(cmd);

    VkClearValue clear{};
    clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};

    VkRenderPassBeginInfo info{};
    info.sType                 = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    info.renderPass            = render_pass_;
    info.framebuffer           = framebuffer_;
    info.renderArea.offset     = {0, 0};
    info.renderArea.extent     = {width, height};
    info.clearValueCount       = 1;
    info.pClearValues          = &clear;

    vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
}

void VulkanLightingPass::end_pass(VkCommandBuffer cmd) {
    if (render_pass_ == VK_NULL_HANDLE) {
        return;
    }
    vkCmdEndRenderPass(cmd);
}

void VulkanLightingPass::render(VkCommandBuffer cmd) {
    if (pipeline_ == VK_NULL_HANDLE) {
        spdlog::warn("Lighting pass pipeline not initialized");
        return;
    }

    const uint32_t width  = gbuffer_ ? gbuffer_->get_width()  : 0;
    const uint32_t height = gbuffer_ ? gbuffer_->get_height() : 0;

    VkViewport vp{};
    vp.x        = 0.0f;
    vp.y        = 0.0f;
    vp.width    = static_cast<float>(width);
    vp.height   = static_cast<float>(height);
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);

    VkRect2D scissor{};
    scissor.offset = {0, 0};
    scissor.extent = {width, height};
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_,
                            0, 1, &descriptor_set_, 0, nullptr);

    // Push constants match the PBR shader's `Constants` block. Layout
    // (std430-like, all 4-byte slots):
    //   vec3  cameraPos        [0..2]  +  float ambientIntensity   [3]
    //   vec3  ambientColor     [4..6]  +  uint  lightCount         [7]
    //   float iblPrefilterMips [8]     +  float iblIntensity        [9]
    //   vec2  _pad             [10..11]
    // iblPrefilterMips holds the max mip index (mips - 1); the shader
    // gates the IBL term on `iblPrefilterMips > 0`, so when IBL hasn't
    // been bound the term is skipped and only the constant ambient applies.
    struct PC {
        float camera_x, camera_y, camera_z, ambient_intensity;
        float ambient_r, ambient_g, ambient_b;
        uint32_t light_count;
        float ibl_prefilter_mips;
        float ibl_intensity;
        // This block is EXACTLY 128 bytes -- Vulkan's guaranteed minimum
        // maxPushConstantsSize. There is no room to grow it, and relying on a
        // device offering more would work here and fail on someone else's GPU
        // (the same class of assumption that once shipped a build unable to
        // start on an RX 5700). So the three booleans that used to occupy
        // three whole floats are packed into one, freeing two slots for the
        // shadow softness and persistence controls.
        //   bit 0 = ray-query shadows, bit 1 = ray-query AO, bit 2 = clouds
        float flags;
        float shadow_softness;
        float inv_view_proj[16]; // column-major mat4
        // [3] was the cloud enable, which moved into `flags`; it now carries
        // shadow persistence, because this block cannot grow past 128 bytes.
        float cloud_params[4];   // center.x, center.z, half_extent, persistence
    } pc{};
    // The shader's Constants block must agree with this byte for byte. Pinned
    // because the block is at the 128-byte limit: a field added or reordered
    // here shifts everything after it and the shader reads the wrong values
    // with no error anywhere.
    static_assert(sizeof(PC) == 128, "lighting push block must stay at Vulkan's 128-byte minimum");
    static_assert(offsetof(PC, flags) == 40, "flags offset must match the shader");
    static_assert(offsetof(PC, shadow_softness) == 44, "shadowSoftness offset must match the shader");
    static_assert(offsetof(PC, cloud_params) == 112, "cloudParams offset must match the shader");
    pc.camera_x = camera_position_.x;
    pc.camera_y = camera_position_.y;
    pc.camera_z = camera_position_.z;
    pc.ambient_intensity = config_.global_ambient * (1.0f - 0.45f * encounter_darkness_);
    pc.ambient_r = config_.ambient_color.r;
    pc.ambient_g = config_.ambient_color.g;
    pc.ambient_b = config_.ambient_color.b;
    pc.light_count = light_count_;
    pc.ibl_prefilter_mips = ibl_prefilter_mips_ > 0 ? float(ibl_prefilter_mips_ - 1) : 0.0f;
    pc.ibl_intensity      = ibl_prefilter_mips_ > 0 ? ibl_intensity_ * (1.0f - 0.45f * encounter_darkness_) : 0.0f;
    const bool rt_active  = (rt_enabled_ && tlas_ != VK_NULL_HANDLE);
    int flag_bits = 0;
    // Bits 12..22 carry Q8 sky exposure (ray count owns bits 8..11). No push-block growth beyond 128 bytes.
    flag_bits |= static_cast<int>(std::round(std::clamp(sky_intensity_, 0.0f, 7.99f) * 256.0f)) << 12;
    if (rt_active)                       flag_bits |= 1 << 0;
    if (rt_active && rt_ao_enabled_)     flag_bits |= 1 << 1;
    if (cloud_params_.w > 0.5f)          flag_bits |= 1 << 2;
    if (rt_active && shadow_map_with_rt_) flag_bits |= 1 << 3;
    // Cone-ray count in bits 8-11. Packed rather than added as a field because
    // the block is at Vulkan's 128-byte floor; see the shader's comment.
    flag_bits |= (std::clamp(shadow_ray_count_, 1, 8) & 0xF) << 8;
    pc.flags              = static_cast<float>(flag_bits);
    pc.shadow_softness    = shadow_softness_;

    // Inverse of (proj * view-rotation-only). Strips the camera translation
    // so the sky shader reconstructs a world-space ray DIRECTION without a
    // precision-losing `world - cameraPos` subtraction (which made the
    // skybox drift grey at large camera positions).
    const glm::mat4 view_rot_only = glm::mat4(glm::mat3(view_matrix_));
    const glm::mat4 inv_vp = glm::inverse(proj_matrix_ * view_rot_only);
    std::memcpy(pc.inv_view_proj, &inv_vp[0][0], sizeof(pc.inv_view_proj));
    pc.cloud_params[0] = cloud_params_.x;
    pc.cloud_params[1] = cloud_params_.y;
    pc.cloud_params[2] = cloud_params_.z;
    pc.cloud_params[3] = shadow_persistence_;   // enable moved to flags bit 2
    vkCmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(pc), &pc);

    // Fullscreen triangle: 3 vertices, no vertex buffer, derived from gl_VertexIndex.
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

void VulkanLightingPass::set_ambient_light(float intensity) {
    config_.global_ambient = intensity;
}

void VulkanLightingPass::resize(uint32_t width, uint32_t height) {
    // Follow a resized scene (F1). The HDR output is recreated (so
    // get_output_view() changes: every pass that draws into or reads it must
    // be handed the new one) and the descriptor set re-reads the G-buffer,
    // which the caller resized first. The caller has waited for idle; an AO
    // texture that was resized too must be bound again with set_ssao_texture().
    if (!device_) return;
    VkDevice vk_device = device_->get_device();
    if (framebuffer_ != VK_NULL_HANDLE)  { vkDestroyFramebuffer(vk_device, framebuffer_, nullptr); framebuffer_ = VK_NULL_HANDLE; }
    if (output_view_ != VK_NULL_HANDLE)  { vkDestroyImageView(vk_device, output_view_, nullptr); output_view_ = VK_NULL_HANDLE; }
    if (output_image_ != VK_NULL_HANDLE) { vkDestroyImage(vk_device, output_image_, nullptr); output_image_ = VK_NULL_HANDLE; }
    if (output_memory_ != VK_NULL_HANDLE){ vkFreeMemory(vk_device, output_memory_, nullptr); output_memory_ = VK_NULL_HANDLE; }
    try {
        create_output_image(width, height);
        create_framebuffer(width, height);
    } catch (const std::exception& e) {
        spdlog::error("VulkanLightingPass::resize failed: {}", e.what());
        return;
    }
    update_descriptor_set();
}

void VulkanLightingPass::cleanup() {
    if (!device_) return;
    
    VkDevice vk_device = device_->get_device();
    
    if (framebuffer_ != VK_NULL_HANDLE) {
        vkDestroyFramebuffer(vk_device, framebuffer_, nullptr);
        framebuffer_ = VK_NULL_HANDLE;
    }
    
    if (render_pass_ != VK_NULL_HANDLE) {
        vkDestroyRenderPass(vk_device, render_pass_, nullptr);
        render_pass_ = VK_NULL_HANDLE;
    }
    
    if (pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(vk_device, pipeline_, nullptr);
        pipeline_ = VK_NULL_HANDLE;
    }
    
    if (pipeline_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(vk_device, pipeline_layout_, nullptr);
        pipeline_layout_ = VK_NULL_HANDLE;
    }
    
    if (descriptor_pool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(vk_device, descriptor_pool_, nullptr);
        descriptor_pool_ = VK_NULL_HANDLE;
    }
    
    if (descriptor_layout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(vk_device, descriptor_layout_, nullptr);
        descriptor_layout_ = VK_NULL_HANDLE;
    }
    
    if (output_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device, output_view_, nullptr);
        output_view_ = VK_NULL_HANDLE;
    }
    
    if (output_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device, output_image_, nullptr);
        output_image_ = VK_NULL_HANDLE;
    }
    
    if (output_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, output_memory_, nullptr);
        output_memory_ = VK_NULL_HANDLE;
    }
    
    if (light_buffer_ != VK_NULL_HANDLE) {
        vkDestroyBuffer(vk_device, light_buffer_, nullptr);
        light_buffer_ = VK_NULL_HANDLE;
    }
    if (caustic_off_ubo_ != VK_NULL_HANDLE) {
        vkDestroyBuffer(vk_device, caustic_off_ubo_, nullptr);
        caustic_off_ubo_ = VK_NULL_HANDLE;
    }
    if (caustic_off_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, caustic_off_memory_, nullptr);
        caustic_off_memory_ = VK_NULL_HANDLE;
    }
    
    if (light_buffer_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, light_buffer_memory_, nullptr);
        light_buffer_memory_ = VK_NULL_HANDLE;
    }

    if (gbuffer_sampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(vk_device, gbuffer_sampler_, nullptr);
        gbuffer_sampler_ = VK_NULL_HANDLE;
    }

    if (shadow_sampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(vk_device, shadow_sampler_, nullptr);
        shadow_sampler_ = VK_NULL_HANDLE;
    }

    if (dummy_shadow_2d_array_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device, dummy_shadow_2d_array_view_, nullptr);
        dummy_shadow_2d_array_view_ = VK_NULL_HANDLE;
    }
    if (dummy_shadow_2d_array_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device, dummy_shadow_2d_array_image_, nullptr);
        dummy_shadow_2d_array_image_ = VK_NULL_HANDLE;
    }
    if (dummy_shadow_2d_array_mem_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, dummy_shadow_2d_array_mem_, nullptr);
        dummy_shadow_2d_array_mem_ = VK_NULL_HANDLE;
    }
    if (dummy_shadow_cube_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device, dummy_shadow_cube_view_, nullptr);
        dummy_shadow_cube_view_ = VK_NULL_HANDLE;
    }
    if (dummy_shadow_cube_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device, dummy_shadow_cube_image_, nullptr);
        dummy_shadow_cube_image_ = VK_NULL_HANDLE;
    }
    if (dummy_shadow_cube_mem_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, dummy_shadow_cube_mem_, nullptr);
        dummy_shadow_cube_mem_ = VK_NULL_HANDLE;
    }

    if (dummy_ssao_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device, dummy_ssao_view_, nullptr);
        dummy_ssao_view_ = VK_NULL_HANDLE;
    }
    if (dummy_ssao_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device, dummy_ssao_image_, nullptr);
        dummy_ssao_image_ = VK_NULL_HANDLE;
    }
    if (dummy_ssao_mem_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device, dummy_ssao_mem_, nullptr);
        dummy_ssao_mem_ = VK_NULL_HANDLE;
    }

    // Drop the registry last so its cached VkShaderModules are torn down
    // while the device is still alive.
    shader_registry_.reset();
}

} // namespace gws::renderer::gpu
