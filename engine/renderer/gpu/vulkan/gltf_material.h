#pragma once

// ============================================================================
// A glTF material in the renderer's numbers
// ============================================================================
//
// One place for models with bones and models without (skinned_gltf_loader.cpp,
// vulkan_gltf_loader.cpp), so that the same material looks the same on both.

#include "vulkan_scene_material.h"               // MaterialUniforms
#include "../../include/gltf_pbr_extensions.h"   // KHR material extensions (0.9.2)

#include "tinygltf.hpp"

namespace gws::renderer::gpu {

/// `glowing_picture`: the material has a picture of its glow, and it was read. The glow's
/// colour then multiplies it; alone it is added. A picture that is not there glows nowhere:
/// the colour beside it is mostly plain white.
inline MaterialUniforms gltf_material(const tinygltf::Material& gm, bool glowing_picture) {
    MaterialUniforms u{};
    const auto& colour = gm.pbrMetallicRoughness.baseColorFactor;
    u.base_color_factor  = glm::vec4(colour[0], colour[1], colour[2], colour[3]);
    u.metallic_factor    = gm.pbrMetallicRoughness.metallicFactor;
    u.roughness_factor   = gm.pbrMetallicRoughness.roughnessFactor;
    u.occlusion_strength = gm.occlusionTexture.strength;
    u.normal_scale       = gm.normalTexture.scale;
    // emissive_factor.a doubles as alpha_cutoff. MASK uses the file's value, BLEND gets
    // 0.5 so it casts binarised shadows (the shadow pass shares this field). OPAQUE
    // leaves it at 0.
    const float cutoff = gm.alphaMode == "MASK" ? gm.alphaCutoff : gm.alphaMode == "BLEND" ? 0.5f : 0.0f;
    // The KHR extensions (0.9.2): emissive strength, IOR / specular, clearcoat, sheen; and
    // transmission and volume (0.9.3).
    const auto px = gws::renderer::read_gltf_pbr_extensions(gm);
    const float glow = gm.emissiveTexture.index >= 0 && !glowing_picture ? 0.0f : px.emissive_strength;
    u.emissive_factor = glm::vec4(glm::vec3(gm.emissiveFactor[0], gm.emissiveFactor[1], gm.emissiveFactor[2]) * glow, cutoff);
    u.parallax.w   = glowing_picture ? 1.0f : 0.0f;
    u.pbr          = glm::vec4(px.reflectance, px.clearcoat, px.clearcoat_roughness, px.sheen_roughness);
    u.sheen        = glm::vec4(px.sheen_color, gm.doubleSided ? 1.0f : 0.0f);
    u.transmission = glm::vec4(px.transmission, px.thickness, px.attenuation_distance, px.dispersion);
    u.attenuation  = glm::vec4(px.attenuation_color, 0.0f);
    return u;
}

/// Drawn with the see-through surfaces: blended with what is behind it, or refracting it.
inline bool gltf_see_through(const tinygltf::Material& gm, const MaterialUniforms& u) {
    return gm.alphaMode == "BLEND" || u.transmission.x > 0.0f;
}

}  // namespace gws::renderer::gpu
