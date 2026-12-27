/**
 * @file vulkan_scene_material.cpp
 * @brief Material implementation. Takes a place in the pool, writes the
 *        factors into its uniform buffer and binds the 8 pictures.
 */

#include "vulkan_scene_material.h"
#include "vulkan_texture.h"
#include "vulkan_device.h"

#include <spdlog/spdlog.h>
#include <array>
#include <cstring>
#include <stdexcept>
#include <cstdint>

namespace gws::renderer::gpu {

VkDescriptorSetLayout Material::create_descriptor_set_layout(VkDevice device) {
    std::array<VkDescriptorSetLayoutBinding, 9> bindings{};
    bindings[0].binding         = 0;
    bindings[0].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;

    for (uint32_t i = 1; i < 9; ++i) {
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
        throw std::runtime_error("Material: descriptor set layout creation failed");
    }
    return layout;
}

std::unique_ptr<MaterialPool> Material::create_pool(VulkanDevice& device, VkDescriptorSetLayout layout) {
    return std::make_unique<MaterialPool>(device, layout, static_cast<uint32_t>(sizeof(MaterialUniforms)), kPictures);
}

Material::~Material() {
    if (pool_) pool_->give_back(place_);
}

std::unique_ptr<Material> Material::create(MaterialPool* pool,
                                           const MaterialUniforms& params,
                                           const Texture* base_color,
                                           const Texture* normal,
                                           const Texture* metallic_roughness,
                                           const Texture* occlusion,
                                           const Texture* emissive,
                                           const Texture* default_white,
                                           const Texture* default_normal,
                                           const Texture* default_black,
                                           const Texture* detail_albedo,
                                           const Texture* detail_normal,
                                           const Texture* height) {
    if (!pool) {
        spdlog::error("Material::create: no pool");
        return nullptr;
    }
    auto out     = std::unique_ptr<Material>(new Material());
    out->pool_   = pool;
    out->params_ = params; // cache for the RT reflection pass

    // 1) A place in the pool: its descriptor set, and room for the numbers.
    out->place_ = pool->take();
    if (!out->place_) return nullptr;      // the log has said why
    std::memcpy(out->place_.memory, &params, sizeof(MaterialUniforms));
    pool->flush(out->place_);

    // 2) Resolve each slot. Preference: supplied texture → shared engine-wide
    //    default (from the TextureManager) → a material-owned 1×1 fallback.
    //    Using the shared defaults avoids one 1×1 texture + sampler per
    //    material for the common "no emissive / no AO" case.
    auto pick = [&](const Texture* supplied,
                    const Texture* shared_default,
                    std::unique_ptr<Texture>& fallback,
                    auto fallback_factory) -> const Texture* {
        if (supplied)       return supplied;
        if (shared_default) return shared_default;
        if (!fallback)      fallback = fallback_factory(&pool->device());
        return fallback.get();
    };

    const Texture* base_tex   = pick(base_color,         default_white,  out->fallback_white_,  &Texture::create_default_white);
    const Texture* normal_tex = pick(normal,             default_normal, out->fallback_normal_, &Texture::create_default_normal);
    const Texture* mr_tex     = pick(metallic_roughness, default_white,  out->fallback_white_,  &Texture::create_default_white);
    const Texture* ao_tex     = pick(occlusion,          default_white,  out->fallback_white_,  &Texture::create_default_white);
    const Texture* emis_tex   = pick(emissive,           default_black,  out->fallback_black_,  &Texture::create_default_black);
    // Detail slots fall back to the same shared defaults. They are never
    // sampled meaningfully when unused, because the cache zeroes the detail
    // STRENGTHS whenever the maps are absent -- so the blend is an identity and
    // what sits in the slot cannot matter.
    const Texture* dtl_alb_tex = pick(detail_albedo, default_white,  out->fallback_white_,  &Texture::create_default_white);
    const Texture* dtl_nrm_tex = pick(detail_normal, default_normal, out->fallback_normal_, &Texture::create_default_normal);
    // Height falls back to white = 1.0. Parallax reads depth as (1 - height),
    // so white is zero depth: a flat surface, which is the right answer for a
    // material with no height map even before the depth scale disables the
    // march outright.
    const Texture* height_tex  = pick(height,        default_white,  out->fallback_white_,  &Texture::create_default_white);

    // Every slot must end up with a texture: the descriptor writes below read
    // each one's view and sampler. If even the fallbacks could not be built
    // (out of video memory, a failing allocator), report it and fail the
    // material instead of dereferencing null -- that segfaulted the editor at
    // startup when texture creation broke.
    for (const Texture* t : {base_tex, normal_tex, mr_tex, ao_tex, emis_tex,
                             dtl_alb_tex, dtl_nrm_tex, height_tex}) {
        if (t == nullptr) {
            spdlog::error("Material: no texture for a slot and its fallback could not be created");
            return nullptr;
        }
    }

    out->tex_[0] = base_tex;
    out->tex_[1] = normal_tex;
    out->tex_[2] = mr_tex;
    out->tex_[3] = ao_tex;
    out->tex_[4] = emis_tex;
    out->tex_[5] = dtl_alb_tex;
    out->tex_[6] = dtl_nrm_tex;
    out->tex_[7] = height_tex;

    // 3) Its pictures (its numbers are bound already).
    out->rewrite_textures();
    return out;
}

std::unique_ptr<Material> Material::change(const MaterialUniforms& params, const Texture* const pictures[8]) {
    if (!pool_) return nullptr;
    auto old    = std::make_unique<Material>();
    old->pool_  = pool_;
    old->place_ = pool_->take();
    if (!old->place_) return nullptr;
    std::swap(old->place_, place_);
    params_ = params;
    std::memcpy(place_.memory, &params, sizeof(MaterialUniforms));
    pool_->flush(place_);
    for (uint32_t i = 0; i < kPictures; ++i) if (pictures[i]) tex_[i] = pictures[i];
    rewrite_textures();
    return old;
}

void Material::rewrite_textures() {
    if (!place_) return;
    for (const Texture* t : tex_) if (!t) return;  // never fully resolved

    std::array<VkDescriptorImageInfo, kPictures> imgs{};
    std::array<VkWriteDescriptorSet, kPictures>  writes{};
    for (uint32_t i = 0; i < kPictures; ++i) {
        imgs[i].sampler     = tex_[i]->sampler();
        imgs[i].imageView   = tex_[i]->view();
        imgs[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet          = place_.set;
        writes[i].dstBinding      = i + 1;  // 0 is the numbers
        writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].descriptorCount = 1;
        writes[i].pImageInfo      = &imgs[i];
    }
    vkUpdateDescriptorSets(pool_->device().get_device(),
                           static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
}

void Material::bind(VkCommandBuffer cmd, VkPipelineLayout pipeline_layout,
                    uint32_t set_index) const {
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            pipeline_layout, set_index, 1,
                            &place_.set, 0, nullptr);
}

} // namespace gws::renderer::gpu
