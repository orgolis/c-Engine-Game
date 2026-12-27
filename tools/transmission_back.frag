#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
// The back of a transmissive volume (0.9.3): where an eye ray that refracted into
// the object leaves it. Drawn before the transparent surfaces, nearest back face
// only (its own depth test), into a target the transparent pass reads:
//   rgb = the back surface's outward normal (world), a = its distance from the eye
//   (0: no back face here).
// Front faces are dropped by their normal, not by the rasterizer's winding, so a
// mesh of either winding works. Back faces hidden behind opaque geometry are dropped
// against the scene's depth.

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;

layout(set = 0, binding = 0) uniform LightEnv {
    vec4 ambient_color;
    vec4 camera_position;     // xyz = camera world pos
    vec4 ibl_params;
    mat4 view_proj;
    mat4 inv_view_proj;
    vec4 screen;              // xy = render size
} env;
layout(set = 0, binding = 8) uniform sampler2D sceneDepth;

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
    vec4  transmission;   // x transmission, y thickness (0: thin-walled, no volume)
    vec4  attenuation;
} mat;

layout(location = 0) out vec4 outBack;

void main() {
    g_share = share_of(env.screen.xy, textureSize(sceneDepth, 0));
    if (mat.transmission.x <= 0.0 || mat.transmission.y <= 0.0) discard;   // volumes only
    vec3 to_eye = env.camera_position.xyz - inWorldPos;
    vec3 n = normalize(inNormal);
    if (dot(n, to_eye) > 0.0) discard;                                       // a front face
    if (gl_FragCoord.z < seen(sceneDepth, gl_FragCoord.xy / env.screen.xy).r) discard;   // behind the scene (nearer is greater)
    outBack = vec4(n, length(to_eye));
}
