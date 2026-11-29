#version 450
#extension GL_GOOGLE_include_directive : require
#include "pbr_brdf.glsl"
// A caustic caster as the sun sees it (0.9.3): glass, a liquid, a gem, a mirror.
// Drawn from the sun into the caustics pass's caster targets with the
// transparent pass's vertex stage (transparent_pass.vert); the nearest surface
// per texel wins. The photons (caustic_splat.vert) leave from here:
//   0 normal : xyz the surface's normal on the light's side,
//              w the IOR if light passes through it, 0 if it only reflects
//   1 tint   : rgb what passes through (base colour x transmission) -- or, for a
//              mirror, what it reflects (its F0); a = roughness
//   2 absorb : rgb Beer-Lambert absorption per metre inside;
//              a = 0 thin-walled (a pane: light leaves straight on), 1 a volume
//              (light crosses to its back face), 2 a half-space (water)

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec3 inTangent;
layout(location = 4) in vec3 inBitangent;

layout(set = 0, binding = 0) uniform CausticUBO {
    mat4 caster_vp;
    mat4 caster_inv_vp;
    mat4 shadow_vp;
    vec4 sun_dir;      // xyz = the direction the light travels
    vec4 params;
    vec4 params2;
} cu;

layout(set = 1, binding = 0) uniform MaterialUBO {
    vec4  base_color_factor;
    float metallic_factor;
    float roughness_factor;
    float occlusion_strength;
    float normal_scale;
    vec4  emissive_factor;   // a = alpha cutoff
    vec4  uv_transform;
    vec4  detail;
    vec4  parallax;
    vec4  pbr;               // x reflectance
    vec4  sheen;
    vec4  transmission;      // x transmission, y thickness, z attenuation distance, w dispersion
    vec4  attenuation;       // rgb attenuation colour
} mat;
layout(set = 1, binding = 1) uniform sampler2D albedoMap;
layout(set = 1, binding = 2) uniform sampler2D normalMap;
layout(set = 1, binding = 3) uniform sampler2D mrMap;

layout(location = 0) out vec4 outNormal;
layout(location = 1) out vec4 outTint;
layout(location = 2) out vec4 outAbsorb;

void main() {
    vec2 uv = inUV * mat.uv_transform.xy + mat.uv_transform.zw;
    vec4 base = texture(albedoMap, uv) * mat.base_color_factor;
    float cutoff = mat.emissive_factor.a;
    if (cutoff > 0.0 && base.a < cutoff && mat.transmission.x <= 0.0) discard;
    vec3 nmap = texture(normalMap, uv).xyz * 2.0 - 1.0;
    nmap.xy *= mat.normal_scale;
    mat3 TBN = mat3(normalize(inTangent), normalize(inBitangent), normalize(inNormal));
    vec3 N = normalize(TBN * nmap);
    if (dot(N, -cu.sun_dir.xyz) < 0.0) N = -N;           // the side the light arrives on
    vec3 mr = texture(mrMap, uv).rgb;
    float roughness = clamp(mr.g * mat.roughness_factor, 0.04, 1.0);
    float metallic  = clamp(mr.b * mat.metallic_factor, 0.0, 1.0);

    float transmission = clamp(mat.transmission.x, 0.0, 1.0) * (1.0 - metallic);
    if (transmission > 0.0) {
        vec3 sigma = mat.transmission.z > 0.0
            ? -log(max(mat.attenuation.rgb, vec3(1e-4))) / mat.transmission.z : vec3(0.0);
        outNormal = vec4(N, pbr_ior(mat.pbr.x));
        outTint   = vec4(base.rgb * transmission, roughness);
        outAbsorb = vec4(sigma, mat.transmission.y > 0.0 ? 1.0 : 0.0);
    } else {
        // A mirror: what it reflects face on (its F0); nothing passes.
        vec3 F0 = mix(vec3(0.16 * mat.pbr.x * mat.pbr.x), base.rgb, metallic);
        outNormal = vec4(N, 0.0);
        outTint   = vec4(F0, roughness);
        outAbsorb = vec4(0.0);
    }
}
