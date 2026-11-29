#pragma once
// ============================================================================
// gltf_pbr_extensions.h -- a glTF material's KHR extensions, as the surface
// model's layer (0.9.2; tools/pbr_brdf.glsl).
// ============================================================================
//
// Read from a tinygltf::Material (a template, so this header needs no tinygltf
// of its own -- the static and the skinned loaders and the checks all use it):
//
//   KHR_materials_emissive_strength  emissiveStrength: multiplies the emission
//   KHR_materials_ior                ior: a dielectric's F0, as a reflectance
//   KHR_materials_specular           specularFactor: scales that F0 (its
//                                    colour is not kept: the model's F0 is grey)
//   KHR_materials_clearcoat          clearcoatFactor, clearcoatRoughnessFactor
//   KHR_materials_sheen              sheenColorFactor, sheenRoughnessFactor
//   KHR_materials_transmission       transmissionFactor (0.9.3: refraction, caustics)
//   KHR_materials_volume             thicknessFactor, attenuationColor, attenuationDistance
//   KHR_materials_dispersion         dispersion
//
// The factors only: these extensions' textures are not read (a known limit).

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace gws::renderer {

struct GltfPbrExtensions {
    float     reflectance = 0.5f;          // F0 = 0.16 r^2: IOR 1.5
    float     clearcoat = 0.0f, clearcoat_roughness = 0.0f;
    glm::vec3 sheen_color{0.0f};
    float     sheen_roughness = 0.0f;
    float     emissive_strength = 1.0f;
    // Light through the surface (0.9.3).
    float     transmission = 0.0f;
    float     thickness = 0.0f;                  // object units; 0: thin-walled
    glm::vec3 attenuation_color{1.0f};
    float     attenuation_distance = 0.0f;       // metres; 0: no absorption (glTF: +inf)
    float     dispersion = 0.0f;
};

/// The reflectance with an IOR's F0 ((ior - 1) / (ior + 1))^2.
inline float reflectance_from_ior(float ior) {
    ior = std::max(ior, 1.0f);
    const float f0 = ((ior - 1.0f) / (ior + 1.0f)) * ((ior - 1.0f) / (ior + 1.0f));
    return std::clamp(std::sqrt(f0 / 0.16f), 0.0f, 1.0f);
}

/// `m` is the engine's glTF material (third_party/tinygltf/tinygltf.hpp): its
/// `extensions` are the parsed JSON objects by name (GetNumberAsDouble,
/// GetArrayAsArray). A template only so this header needs no parser of its own.
template <class GltfMaterial>
GltfPbrExtensions read_gltf_pbr_extensions(const GltfMaterial& m) {
    GltfPbrExtensions o;
    auto ext = [&](const char* name) -> const auto* {
        auto it = m.extensions.find(name);
        return it == m.extensions.end() ? nullptr : &it->second;
    };
    auto num = [](const auto& obj, const char* key, float fallback) {
        return static_cast<float>(obj.GetNumberAsDouble(key, fallback));
    };
    if (const auto* e = ext("KHR_materials_emissive_strength"))
        o.emissive_strength = std::max(0.0f, num(*e, "emissiveStrength", 1.0f));
    if (const auto* e = ext("KHR_materials_ior"))
        o.reflectance = reflectance_from_ior(num(*e, "ior", 1.5f));
    if (const auto* e = ext("KHR_materials_specular"))   // F0 scales by the factor: r by its root
        o.reflectance = std::clamp(o.reflectance * std::sqrt(std::clamp(num(*e, "specularFactor", 1.0f), 0.0f, 1.0f)), 0.0f, 1.0f);
    if (const auto* e = ext("KHR_materials_clearcoat")) {
        o.clearcoat = std::clamp(num(*e, "clearcoatFactor", 0.0f), 0.0f, 1.0f);
        o.clearcoat_roughness = std::clamp(num(*e, "clearcoatRoughnessFactor", 0.0f), 0.0f, 1.0f);
    }
    if (const auto* e = ext("KHR_materials_sheen")) {
        const auto& c = e->GetArrayAsArray("sheenColorFactor");
        for (size_t i = 0; i < 3 && i < c.size(); ++i)
            o.sheen_color[static_cast<int>(i)] = std::clamp(static_cast<float>(c[i].number_value), 0.0f, 1.0f);
        o.sheen_roughness = std::clamp(num(*e, "sheenRoughnessFactor", 0.0f), 0.0f, 1.0f);
    }
    if (const auto* e = ext("KHR_materials_transmission"))
        o.transmission = std::clamp(num(*e, "transmissionFactor", 0.0f), 0.0f, 1.0f);
    if (const auto* e = ext("KHR_materials_volume")) {
        o.thickness = std::max(0.0f, num(*e, "thicknessFactor", 0.0f));
        // glTF's default distance is +infinity (no absorption); the engine says 0.
        const float d = num(*e, "attenuationDistance", 0.0f);
        o.attenuation_distance = (std::isfinite(d) && d > 0.0f && d < 1.0e6f) ? d : 0.0f;
        const auto& c = e->GetArrayAsArray("attenuationColor");
        for (size_t i = 0; i < 3 && i < c.size(); ++i)
            o.attenuation_color[static_cast<int>(i)] = std::clamp(static_cast<float>(c[i].number_value), 0.0f, 1.0f);
    }
    if (const auto* e = ext("KHR_materials_dispersion"))
        o.dispersion = std::clamp(num(*e, "dispersion", 0.0f), 0.0f, 20.0f);
    return o;
}

}  // namespace gws::renderer
