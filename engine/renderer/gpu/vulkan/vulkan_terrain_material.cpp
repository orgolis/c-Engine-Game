#include "vulkan_terrain_material.h"

#include "vulkan_device.h"
#include "vulkan_texture.h"

#include <spdlog/spdlog.h>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace gws::renderer::gpu {

namespace {
/// binding 0 is the UBO; 1 is the splat map; 2..13 are the per-layer maps.
constexpr uint32_t kUboBinding    = 0;
constexpr uint32_t kSplatBinding  = 1;
constexpr uint32_t kFirstImage    = 1;   // splat is the first image binding
constexpr uint32_t kSplat2Binding = 14;  // layers 4-7 (0.9.23)
constexpr uint32_t kImageCount    = 2 + kTerrainMaterialLayers * 3;   // 26
constexpr uint32_t kTotalBindings = 1 + kImageCount;                  // 27

/// Binding index for layer `i`'s map. Kept as functions rather than open-coded
/// arithmetic because the shader's binding numbers and these must agree
/// exactly, and a mismatch does not error — it samples the wrong texture.
/// Layers 0-3 keep their pre-0.9.23 numbers; 4-7 follow the second splat (14).
constexpr uint32_t albedo_binding(int i) { return i < 4 ? 2 + static_cast<uint32_t>(i) : 15 + static_cast<uint32_t>(i - 4); }
constexpr uint32_t normal_binding(int i) { return i < 4 ? 6 + static_cast<uint32_t>(i) : 19 + static_cast<uint32_t>(i - 4); }
constexpr uint32_t mr_binding(int i)     { return i < 4 ? 10 + static_cast<uint32_t>(i) : 23 + static_cast<uint32_t>(i - 4); }
}  // namespace

VkDescriptorSetLayout TerrainMaterial::create_descriptor_set_layout(VkDevice device) {
    std::vector<VkDescriptorSetLayoutBinding> bindings(kTotalBindings);
    bindings[kUboBinding].binding         = kUboBinding;
    bindings[kUboBinding].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[kUboBinding].descriptorCount = 1;
    bindings[kUboBinding].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;

    for (uint32_t i = kFirstImage; i < kTotalBindings; ++i) {
        bindings[i].binding         = i;
        bindings[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    }

    VkDescriptorSetLayoutCreateInfo ci{};
    ci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    ci.bindingCount = static_cast<uint32_t>(bindings.size());
    ci.pBindings    = bindings.data();

    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(device, &ci, nullptr, &layout) != VK_SUCCESS) {
        throw std::runtime_error("TerrainMaterial: descriptor set layout creation failed");
    }
    return layout;
}

std::unique_ptr<MaterialPool> TerrainMaterial::create_pool(VulkanDevice& device, VkDescriptorSetLayout layout) {
    return std::make_unique<MaterialPool>(device, layout, static_cast<uint32_t>(sizeof(TerrainMaterialUniforms)), static_cast<uint32_t>(kImageCount), 8);
}

TerrainMaterial::~TerrainMaterial() {
    if (pool_) pool_->give_back(place_);
}

std::unique_ptr<TerrainMaterial> TerrainMaterial::create(
    MaterialPool* pool,
    const TerrainMaterialUniforms& params,
    const Texture* splat,
    const Texture* splat2,
    const std::array<TerrainLayerTextures, kTerrainMaterialLayers>& layers,
    const Texture* default_white,
    const Texture* default_normal)
{
    if (!pool) {
        spdlog::error("TerrainMaterial::create: no pool");
        return nullptr;
    }
    // The splat map is the one texture with no sensible default. Substituting
    // white would give every layer full weight everywhere, which blends all four
    // into mud and looks like a painting bug rather than a missing texture.
    if (!splat || !splat2) {
        spdlog::error("TerrainMaterial::create: no splat map — refusing to build a "
                      "material that would blend every layer at full weight");
        return nullptr;
    }
    if (!default_white || !default_normal) {
        spdlog::error("TerrainMaterial::create: shared default textures are required");
        return nullptr;
    }

    auto out     = std::unique_ptr<TerrainMaterial>(new TerrainMaterial());
    out->pool_   = pool;
    out->params_ = params;

    // 1) A place in the pool: its descriptor set, and room for the factors, which stays
    //    mapped (they are tuned with sliders).
    out->place_ = pool->take();
    if (!out->place_) return nullptr;      // the log has said why
    std::memcpy(out->place_.memory, &params, sizeof(TerrainMaterialUniforms));
    pool->flush(out->place_);

    // 2) Resolve slots. Each default is the IDENTITY for its map: white leaves
    //    albedo and metal/rough factors untouched, and flat blue unpacks to
    //    (0,0,1) — no perturbation. That is what lets an unbound slot cost
    //    nothing instead of needing a branch in the shader.
    out->tex_[0] = splat;
    out->tex_[1] = splat2;
    for (int i = 0; i < kTerrainMaterialLayers; ++i) {
        out->tex_[2 + i] = layers[i].albedo ? layers[i].albedo : default_white;
        out->tex_[2 + kTerrainMaterialLayers + i] =
            layers[i].normal ? layers[i].normal : default_normal;
        out->tex_[2 + kTerrainMaterialLayers * 2 + i] =
            layers[i].metallic_roughness ? layers[i].metallic_roughness : default_white;
    }

    out->rewrite_textures();
    return out;
}

void TerrainMaterial::update_uniforms(const TerrainMaterialUniforms& params) {
    params_ = params;
    if (!place_) return;
    std::memcpy(place_.memory, &params, sizeof(TerrainMaterialUniforms));
    pool_->flush(place_);
}

void TerrainMaterial::rewrite_textures() {
    if (!place_) return;

    std::array<VkDescriptorImageInfo, kBindingCount> imgs{};
    for (int i = 0; i < kBindingCount; ++i) {
        if (!tex_[i]) return;   // never write a half-populated set
        imgs[i].sampler     = tex_[i]->sampler();
        imgs[i].imageView   = tex_[i]->view();
        imgs[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    std::vector<VkWriteDescriptorSet> writes;
    writes.reserve(kTotalBindings);

    // Binding order must match the shader exactly: 1 splat, 2..5 albedo,
    // 6..9 normal, 10..13 metal/rough. A mismatch here does not error — it
    // samples a normal map as albedo, which reads as "the terrain turned blue".
    auto push_image = [&](uint32_t binding, int slot) {
        VkWriteDescriptorSet w{};
        w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet          = place_.set;
        w.dstBinding      = binding;
        w.descriptorCount = 1;
        w.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo      = &imgs[slot];
        writes.push_back(w);
    };
    push_image(kSplatBinding, 0);
    push_image(kSplat2Binding, 1);
    for (int i = 0; i < kTerrainMaterialLayers; ++i) {
        push_image(albedo_binding(i), 2 + i);
        push_image(normal_binding(i), 2 + kTerrainMaterialLayers + i);
        push_image(mr_binding(i),     2 + kTerrainMaterialLayers * 2 + i);
    }

    vkUpdateDescriptorSets(pool_->device().get_device(), static_cast<uint32_t>(writes.size()),
                           writes.data(), 0, nullptr);
}

void TerrainMaterial::bind(VkCommandBuffer cmd, VkPipelineLayout pipeline_layout,
                           uint32_t set_index) const {
    if (!place_) return;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout,
                            set_index, 1, &place_.set, 0, nullptr);
}

}  // namespace gws::renderer::gpu
