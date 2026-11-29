#pragma once
// ============================================================================
// pbr_brdf.h -- the engine's surface model on the CPU (0.9.2).
// ============================================================================
//
// A line-for-line mirror of tools/pbr_brdf.glsl (the GLSL every lit pass
// includes) and of the DFG table ibl_brdf_lut.comp bakes. It exists so the
// model can be checked where numbers can be integrated and compared:
// tools/pbr_check runs the white furnace (a surface lit by uniform white light
// reflects no more than it receives -- and, with the multiple-scattering
// compensation, a white metal reflects all of it), reciprocity, the layers'
// energy, and the G-buffer's surface packing. Change one copy, change both.

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace gws::renderer::pbr {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kMinAlpha = 0.002f;

enum Model : uint32_t { kStandard = 0, kClearcoat = 1, kSheen = 2 };

// ---- the lobes ------------------------------------------------------------------------------
inline float D_GGX(float NoH, float a) {
    const float a2 = a * a;
    const float f = (NoH * a2 - NoH) * NoH + 1.0f;
    return a2 / (kPi * f * f + 1e-7f);
}
inline float V_SmithGGXCorrelated(float NoV, float NoL, float a) {
    const float a2 = a * a;
    const float gv = NoL * std::sqrt(NoV * NoV * (1.0f - a2) + a2);
    const float gl = NoV * std::sqrt(NoL * NoL * (1.0f - a2) + a2);
    return 0.5f / std::max(gv + gl, 1e-6f);
}
inline glm::vec3 F_Schlick(const glm::vec3& F0, float F90, float u) {
    const float f = std::pow(1.0f - std::clamp(u, 0.0f, 1.0f), 5.0f);
    return F0 + (glm::vec3(F90) - F0) * f;
}
inline float F_Schlick1(float F0, float F90, float u) {
    const float f = std::pow(1.0f - std::clamp(u, 0.0f, 1.0f), 5.0f);
    return F0 + (F90 - F0) * f;
}
inline float V_Kelemen(float LoH) { return 0.25f / std::max(LoH * LoH, 1e-4f); }
inline float D_Charlie(float a, float NoH) {
    const float inv = 1.0f / a;
    const float sin2 = std::max(1.0f - NoH * NoH, 0.0078125f);
    return (2.0f + inv) * std::pow(sin2, inv * 0.5f) / (2.0f * kPi);
}
inline float V_Neubelt(float NoV, float NoL) {
    return std::clamp(1.0f / (4.0f * (NoL + NoV - NoL * NoV) + 1e-6f), 0.0f, 1.0f);
}

// ---- a surface -------------------------------------------------------------------------------
struct Surface {
    glm::vec3 N{0.0f, 0.0f, 1.0f};
    glm::vec3 albedo{1.0f};
    float     metallic = 0.0f;
    float     roughness = 0.5f;
    float     reflectance = 0.5f;
    uint32_t  model = kStandard;
    float     clearcoat = 0.0f, clearcoat_roughness = 0.0f;
    glm::vec3 sheen_color{0.0f};
    float     sheen_roughness = 0.0f;
};

inline float alpha(float perceptual) { return std::max(perceptual * perceptual, kMinAlpha); }
inline glm::vec3 f0(const Surface& s) { return glm::mix(glm::vec3(0.16f * s.reflectance * s.reflectance), s.albedo, s.metallic); }
inline glm::vec3 diffuse_color(const Surface& s) { return s.albedo * (1.0f - s.metallic); }
inline float f90(const glm::vec3& F0) { return std::clamp(50.0f * glm::dot(F0, glm::vec3(0.33f)), 0.0f, 1.0f); }
inline glm::vec3 energy_comp(const glm::vec3& F0, const glm::vec2& dfg) {
    return glm::vec3(1.0f) + F0 * (1.0f / std::max(dfg.x + dfg.y, 1e-4f) - 1.0f);
}
inline float max3(const glm::vec3& v) { return std::max(v.r, std::max(v.g, v.b)); }

// ---- the G-buffer's surface target (RGBA8, as 0..255 bytes here) ----------------------------
struct Packed { uint8_t r, g, b, a; };
inline uint8_t unorm8(float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); }
inline Packed pack_surface(uint32_t model, float reflectance, float clearcoat, float clearcoat_roughness,
                           const glm::vec3& sheen_color, float sheen_roughness) {
    const float hi = model == kSheen ? sheen_roughness : reflectance;
    const uint32_t bits = (static_cast<uint32_t>(std::lround(std::clamp(hi, 0.0f, 1.0f) * 63.0f)) << 2) | (model & 3u);
    glm::vec3 rgb(0.0f);
    if (model == kClearcoat) rgb = glm::vec3(clearcoat, clearcoat_roughness, 0.0f);
    else if (model == kSheen) rgb = sheen_color;
    return {unorm8(rgb.r), unorm8(rgb.g), unorm8(rgb.b), static_cast<uint8_t>(bits)};
}
inline void unpack_surface(const Packed& t, Surface& s) {
    const uint32_t bits = t.a;
    s.model = bits & 3u;
    const float hi = static_cast<float>(bits >> 2) / 63.0f;
    s.reflectance = 0.5f;
    s.clearcoat = s.clearcoat_roughness = 0.0f;
    s.sheen_color = glm::vec3(0.0f);
    s.sheen_roughness = 0.0f;
    if (s.model == kSheen) {
        s.sheen_color = glm::vec3(t.r, t.g, t.b) / 255.0f;
        s.sheen_roughness = hi;
    } else {
        s.reflectance = hi;
        if (s.model == kClearcoat) { s.clearcoat = t.r / 255.0f; s.clearcoat_roughness = t.g / 255.0f; }
    }
}

// ---- the DFG table (ibl_brdf_lut.comp) -------------------------------------------------------
inline float radical_inverse(uint32_t bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return static_cast<float>(bits) * 2.3283064365386963e-10f;
}
inline glm::vec2 integrate_specular(float NoV, float roughness, uint32_t samples = 1024) {
    const glm::vec3 V(std::sqrt(1.0f - NoV * NoV), 0.0f, NoV);
    const float a = alpha(roughness);
    float A = 0.0f, B = 0.0f;
    for (uint32_t i = 0; i < samples; ++i) {
        const float x1 = static_cast<float>(i) / static_cast<float>(samples), x2 = radical_inverse(i);
        const float phi = 2.0f * kPi * x1;
        const float ct = std::sqrt((1.0f - x2) / (1.0f + (a * a - 1.0f) * x2));
        const float st = std::sqrt(1.0f - ct * ct);
        const glm::vec3 H(std::cos(phi) * st, std::sin(phi) * st, ct);
        const glm::vec3 L = 2.0f * glm::dot(V, H) * H - V;
        const float NoL = L.z, NoH = std::max(H.z, 0.0f), VoH = std::max(glm::dot(V, H), 0.0f);
        if (NoL > 0.0f && NoH > 0.0f) {
            const float w = 4.0f * V_SmithGGXCorrelated(NoV, NoL, a) * NoL * VoH / NoH;
            const float Fc = std::pow(1.0f - VoH, 5.0f);
            A += (1.0f - Fc) * w;
            B += Fc * w;
        }
    }
    return glm::vec2(A, B) / static_cast<float>(samples);
}
inline float integrate_sheen(float NoV, float roughness, uint32_t samples = 2048) {
    const glm::vec3 V(std::sqrt(1.0f - NoV * NoV), 0.0f, NoV);
    const float a = std::max(roughness * roughness, 0.0004f);
    float E = 0.0f;
    for (uint32_t i = 0; i < samples; ++i) {
        const float phi = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(samples);
        const float ct = radical_inverse(i), st = std::sqrt(std::max(1.0f - ct * ct, 0.0f));
        const glm::vec3 L(std::cos(phi) * st, std::sin(phi) * st, ct);
        const glm::vec3 H = glm::normalize(V + L);
        if (L.z > 0.0f) E += D_Charlie(a, std::max(H.z, 0.0f)) * V_Neubelt(NoV, L.z) * L.z * (2.0f * kPi);
    }
    return std::clamp(E / static_cast<float>(samples), 0.0f, 1.0f);
}

// ---- direct light ---------------------------------------------------------------------------
inline glm::vec3 direct(const Surface& s, const glm::vec3& V, const glm::vec3& L, const glm::vec2& dfg, float sheen_E) {
    const glm::vec3 N = s.N;
    const glm::vec3 H = glm::normalize(V + L);
    const float NoV = std::max(glm::dot(N, V), 1e-4f);
    const float NoL = std::clamp(glm::dot(N, L), 0.0f, 1.0f);
    if (NoL <= 0.0f) return glm::vec3(0.0f);
    const float NoH = std::clamp(glm::dot(N, H), 0.0f, 1.0f);
    const float LoH = std::clamp(glm::dot(L, H), 0.0f, 1.0f);
    const float a = alpha(s.roughness);
    const glm::vec3 F0 = f0(s);
    const float F90 = f90(F0);
    const glm::vec3 F = F_Schlick(F0, F90, LoH);
    const glm::vec3 Fr = D_GGX(NoH, a) * V_SmithGGXCorrelated(NoV, NoL, a) * F * energy_comp(F0, dfg);
    const glm::vec3 Fd = diffuse_color(s) * (glm::vec3(1.0f) - (F0 * dfg.x + glm::vec3(F90 * dfg.y))) / kPi;
    glm::vec3 color = Fd + Fr;
    if (s.model == kClearcoat && s.clearcoat > 0.0f) {
        const float ac = alpha(s.clearcoat_roughness);
        const float Fc = F_Schlick1(0.04f, 1.0f, LoH) * s.clearcoat;
        const float Frc = D_GGX(NoH, ac) * V_Kelemen(LoH) * Fc;
        color = color * (1.0f - Fc) + glm::vec3(Frc);
    } else if (s.model == kSheen) {
        const float as = std::max(s.sheen_roughness * s.sheen_roughness, 0.0004f);
        const glm::vec3 Frs = s.sheen_color * D_Charlie(as, NoH) * V_Neubelt(NoV, NoL);
        const float scale = 1.0f - max3(s.sheen_color) * sheen_E;
        color = color * scale + Frs;
    }
    return color * NoL;
}

// The same response split: what passes into the surface and what its interface reflects
// (pbr_direct_split: a transparent surface fades the first with its opacity, not the second).
inline void direct_split(const Surface& s, const glm::vec3& V, const glm::vec3& L, const glm::vec2& dfg, float sheen_E,
                         glm::vec3& diffuse, glm::vec3& specular) {
    diffuse = specular = glm::vec3(0.0f);
    const glm::vec3 N = s.N;
    const glm::vec3 H = glm::normalize(V + L);
    const float NoV = std::max(glm::dot(N, V), 1e-4f);
    const float NoL = std::clamp(glm::dot(N, L), 0.0f, 1.0f);
    if (NoL <= 0.0f) return;
    const float NoH = std::clamp(glm::dot(N, H), 0.0f, 1.0f);
    const float LoH = std::clamp(glm::dot(L, H), 0.0f, 1.0f);
    const float a = alpha(s.roughness);
    const glm::vec3 F0 = f0(s);
    const float F90 = f90(F0);
    const glm::vec3 F = F_Schlick(F0, F90, LoH);
    specular = D_GGX(NoH, a) * V_SmithGGXCorrelated(NoV, NoL, a) * F * energy_comp(F0, dfg);
    diffuse = diffuse_color(s) * (glm::vec3(1.0f) - (F0 * dfg.x + glm::vec3(F90 * dfg.y))) / kPi;
    if (s.model == kClearcoat && s.clearcoat > 0.0f) {
        const float ac = alpha(s.clearcoat_roughness);
        const float Fc = F_Schlick1(0.04f, 1.0f, LoH) * s.clearcoat;
        diffuse *= 1.0f - Fc;
        specular = specular * (1.0f - Fc) + glm::vec3(D_GGX(NoH, ac) * V_Kelemen(LoH) * Fc);
    } else if (s.model == kSheen) {
        const float as = std::max(s.sheen_roughness * s.sheen_roughness, 0.0004f);
        const float scale = 1.0f - max3(s.sheen_color) * sheen_E;
        diffuse = diffuse * scale + s.sheen_color * D_Charlie(as, NoH) * V_Neubelt(NoV, NoL);
        specular *= scale;
    }
    diffuse *= NoL;
    specular *= NoL;
}

inline float microshadow(float NoL, float ao) { return std::clamp(std::fabs(NoL) + 2.0f * ao * ao - 1.0f, 0.0f, 1.0f); }

// ---- image-based light ----------------------------------------------------------------------
inline float specular_occlusion(float NoV, float ao, float roughness) {
    const float a = alpha(roughness);
    return std::clamp(std::pow(NoV + ao, std::exp2(-16.0f * a - 1.0f)) - 1.0f + ao, 0.0f, 1.0f);
}
inline float horizon(const glm::vec3& R, const glm::vec3& N) {
    const float h = std::clamp(1.0f + 1.1f * glm::dot(R, N), 0.0f, 1.0f);
    return h * h;
}
inline glm::vec3 specular_weight(const Surface& s, float NoV, const glm::vec2& dfg) {
    const glm::vec3 F0 = f0(s);
    glm::vec3 w = (F0 * dfg.x + glm::vec3(f90(F0) * dfg.y)) * energy_comp(F0, dfg);
    if (s.model == kClearcoat && s.clearcoat > 0.0f) w *= 1.0f - F_Schlick1(0.04f, 1.0f, NoV) * s.clearcoat;
    return w;
}
struct Ambient { glm::vec3 diffuse{0.0f}, specular{0.0f}; };
inline Ambient ambient(const Surface& s, const glm::vec3& V, const glm::vec3& irradiance, const glm::vec3& spec_env,
                       const glm::vec3& coat_env, const glm::vec3& sheen_env, const glm::vec2& dfg, float sheen_dfg_z, float ao) {
    const glm::vec3 N = s.N;
    const float NoV = std::max(glm::dot(N, V), 1e-4f);
    const glm::vec3 R = glm::reflect(-V, N);
    const glm::vec3 F0 = f0(s);
    const float so = specular_occlusion(NoV, ao, s.roughness) * horizon(R, N);
    const glm::vec3 E = F0 * dfg.x + glm::vec3(f90(F0) * dfg.y);
    Ambient o;
    o.diffuse = irradiance * diffuse_color(s) * (glm::vec3(1.0f) - E) * ao;
    o.specular = spec_env * specular_weight(s, NoV, dfg) * so;
    if (s.model == kClearcoat && s.clearcoat > 0.0f) {
        const float Fc = F_Schlick1(0.04f, 1.0f, NoV) * s.clearcoat;
        o.diffuse *= 1.0f - Fc;
        o.specular += coat_env * Fc * so;
    } else if (s.model == kSheen) {
        const float scale = 1.0f - max3(s.sheen_color) * sheen_dfg_z;
        o.diffuse *= scale;
        o.specular *= scale;
        o.specular += sheen_env * s.sheen_color * sheen_dfg_z * ao;
    }
    return o;
}

// ---- the reflection passes ------------------------------------------------------------------
inline glm::vec3 reflection_swap(const Surface& s, const glm::vec3& V, const glm::vec3& hit, const glm::vec3& spec_env,
                                 const glm::vec3& coat_env, const glm::vec2& dfg, float ao, float ibl_weight, float confidence) {
    const float NoV = std::max(glm::dot(s.N, V), 1e-4f);
    const glm::vec3 R = glm::reflect(-V, s.N);
    const float so = specular_occlusion(NoV, ao, s.roughness) * horizon(R, s.N);
    glm::vec3 add = specular_weight(s, NoV, dfg) * so * (hit - ibl_weight * spec_env);
    if (s.model == kClearcoat && s.clearcoat > 0.0f) {
        const float Fc = F_Schlick1(0.04f, 1.0f, NoV) * s.clearcoat;
        add += Fc * so * (hit - ibl_weight * coat_env);
    }
    return add * confidence;
}
inline float reflection_roughness(const Surface& s) {
    return s.model == kClearcoat && s.clearcoat > 0.0f ? std::min(s.roughness, s.clearcoat_roughness) : s.roughness;
}

// ---- light THROUGH the surface (0.9.3) ------------------------------------------------------
inline float ior_of(float reflectance) {
    const float f = 0.4f * std::clamp(reflectance, 0.0f, 1.0f);
    return (1.0f + f) / std::max(1.0f - f, 1e-3f);
}
inline glm::vec3 dispersion_iors(float ior, float dispersion) {
    const float half_spread = (ior - 1.0f) * 0.025f * dispersion;
    return glm::vec3(ior - half_spread, ior, ior + half_spread);
}
inline float F_dielectric(float cos_i, float eta) {
    cos_i = std::clamp(cos_i, 0.0f, 1.0f);
    const float sin2_t = eta * eta * (1.0f - cos_i * cos_i);
    if (sin2_t >= 1.0f) return 1.0f;
    const float cos_t = std::sqrt(1.0f - sin2_t);
    const float rs = (eta * cos_i - cos_t) / (eta * cos_i + cos_t);
    const float rp = (cos_i - eta * cos_t) / (cos_i + eta * cos_t);
    return 0.5f * (rs * rs + rp * rp);
}
inline glm::vec3 volume_transmittance(const glm::vec3& color, float distance, float path) {
    if (distance <= 0.0f) return glm::vec3(1.0f);
    const glm::vec3 c = glm::max(color, glm::vec3(1e-4f));
    const float e = std::max(path, 0.0f) / distance;
    return glm::vec3(std::pow(c.x, e), std::pow(c.y, e), std::pow(c.z, e));
}
inline glm::vec3 transmission_weight(const Surface& s, const glm::vec2& dfg) {
    const glm::vec3 F0 = f0(s);
    const glm::vec3 E = F0 * dfg.x + glm::vec3(f90(F0) * dfg.y);
    return (glm::vec3(1.0f) - E) * s.albedo * (1.0f - s.metallic);
}
inline glm::vec3 transmission_ray(const glm::vec3& N, const glm::vec3& V, float ior, float thickness) {
    const glm::vec3 r = glm::refract(-V, N, 1.0f / std::max(ior, 1.0f));
    if (glm::dot(r, r) < 1e-8f) return glm::vec3(0.0f);
    return glm::normalize(r) * thickness;
}

}  // namespace gws::renderer::pbr
