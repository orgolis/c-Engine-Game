#version 450
#extension GL_GOOGLE_include_directive : require
#include "caustic_maps.glsl"
// The back of a transmissive volume as the sun sees it (0.9.3): where light that
// refracted into the object leaves it. Drawn from the sun after the casters, the
// nearest back face per texel (its own depth test), volumes only:
// its outward normal, folded (caustic_maps.glsl). Where there is none, the depth is 1.
// Front faces are dropped by their normal, not the rasterizer's winding.

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;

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
    vec4  emissive_factor;
    vec4  uv_transform;
    vec4  detail;
    vec4  parallax;
    vec4  pbr;
    vec4  sheen;
    vec4  transmission;      // x transmission, y thickness (0: thin-walled, no volume)
    vec4  attenuation;
} mat;

layout(location = 0) out vec2 outBack;

void main() {
    if (mat.transmission.x <= 0.0 || mat.transmission.y <= 0.0) discard;
    vec3 n = normalize(inNormal);
    if (dot(n, cu.sun_dir.xyz) < 0.0) discard;   // faces the light: a front face
    outBack = fold_normal(n);
}
