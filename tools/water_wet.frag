#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
#include "depth.glsl"
// The wet shore (W3.4): ground just above a waterline is wet -- darker, and
// glossy where the sun or the sky catches it -- in a band that laps up and
// down a little. Drawn over the lit scene before the water, from the scene's
// depth and the water field (signed shore distance, the nearest water's level).
// Blended as colour + scene * (1 - alpha): alpha darkens, colour is the shine.

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 cam_time;     // xyz = camera pos, w = time (s)
    vec4 sun_dir;      // xyz = direction light->scene
    vec4 sun_color;    // xyz
    vec4 resolution;   // xy = render target size
    mat4 inv_view_proj;
    vec4 ripples[24];
    vec4 map_rect;
    vec4 field_rect;   // xy = corner, zw = 1 / extent (z = 0: none)
    vec4 fine_rect;    // the fine level of both, round the camera (0.9.76)
    vec4 debug_view;
} u;

layout(set = 0, binding = 1) uniform sampler2D depthTex;
layout(set = 0, binding = 2) uniform samplerCube envMap;
layout(set = 0, binding = 5) uniform sampler2DArray waterField;
#include "water_fine.glsl"

layout(location = 0) out vec4 outColor;

float hash(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
float vnoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 w = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), w.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), w.x), w.y);
}

void main() {
    g_share = share_of(u.resolution.xy, textureSize(depthTex, 0));
    if (u.field_rect.z <= 0.0) discard;
    vec2  suv = gl_FragCoord.xy / u.resolution.xy;
    float d   = seen(depthTex, suv).r;
    if (depth_is_sky(d)) discard;
    vec4  h = u.inv_view_proj * vec4(suv * 2.0 - 1.0, d, 1.0);
    vec3  P = h.xyz / h.w;
    vec2  uv = (P.xz - u.field_rect.xy) * u.field_rect.zw;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)))) discard;
    float fine = fine_share(P.xz), sd = 0.0;                     // + in the water, - on land (m)
    if (fine < 1.0) sd  = textureLod(waterField, vec3(uv, 0.0), 0.0).w * (1.0 - fine);
    if (fine > 0.0) sd += textureLod(waterField, vec3(fine_uv(P.xz), 2.0), 0.0).w * fine;
    float near = fine > 0.5 ? textureLod(waterField, vec3(fine_uv(P.xz), 3.0), 0.0).w
                            : textureLod(waterField, vec3(uv, 1.0), 0.0).w;   // the nearest water's level
    if (near < -50000.0 || sd < -4.0) discard;          // no water near

    // Ground only: faces turned up (not a tree trunk or a wall by the water).
    vec3  N = normalize(cross(dFdy(P), dFdx(P)));
    if (N.y < 0.0) N = -N;
    float up = smoothstep(0.6, 0.9, N.y);
    // The film of water lies flatter than the ground's facets.
    vec3  Nf = normalize(mix(N, vec3(0.0, 1.0, 0.0), 0.7));

    // The band: up to a few tens of centimetres over the water, a couple of
    // metres in from it; its top edge laps slowly and is ragged.
    float t     = u.cam_time.w;
    float lap   = 0.05 * sin(t * 0.7 + sd * 1.3) + 0.03 * sin(t * 1.9 + P.x * 0.6 + P.z * 0.4);
    float rag   = (vnoise(P.xz * 1.7) - 0.5) * 0.12;
    float above = P.y - near - lap - rag;
    float wet   = (1.0 - smoothstep(0.08, 0.38, above))          // how high above the water
                * (1.0 - smoothstep(1.2, 3.5, -sd))              // how far in from it
                * smoothstep(-0.6, -0.1, above + 0.6)            // under water: the water draws it
                * up;
    if (wet < 0.01) discard;

    // Shine: the sun and the sky in a thin film of water.
    vec3  V  = normalize(u.cam_time.xyz - P);
    vec3  L  = normalize(-u.sun_dir.xyz);
    vec3  H  = normalize(L + V);
    float sp = pow(max(dot(Nf, H), 0.0), 220.0) * 0.6;
    float fr = 0.02 + 0.5 * pow(1.0 - max(dot(Nf, V), 0.0), 5.0);   // a thin film: never a mirror
    vec3  R  = reflect(-V, Nf);
    R.y = sqrt(R.y * R.y + 0.0025);
    vec3  sky = textureLod(envMap, R, 3.0).rgb;
    sky = sky / (1.0 + max(max(sky.r, sky.g), sky.b) * 0.15);
    vec3  shine = (u.sun_color.xyz * sp + sky * fr * 0.3) * wet;
    outColor = vec4(shine, wet * 0.42);
}
