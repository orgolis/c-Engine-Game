#version 450
#extension GL_GOOGLE_include_directive : require
// The depth pass and the shaded pass must agree to the bit (EQUAL test).
invariant gl_Position;
// River surface vertex stage: a ribbon along the river's path, built on the
// CPU (VulkanWaterPass::add_river) -- one continuous surface whose level falls
// with the bed, instead of a chain of flat rects. Also a lake drawn from its
// shape (add_lake: river.x = 0). Feeds water.frag.

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 cam_time;     // xyz = camera pos, w = time (s)
    vec4 sun_dir;
    vec4 sun_color;
    vec4 resolution;
    mat4 inv_view_proj;
    vec4 ripples[24];
    vec4 map_rect;     // the water map: xy = corner, zw = 1 / extent (z = 0: none)
    vec4 field_rect;   // the water field (0.9.28)
    vec4 fine_rect;    // the fine level of both, round the camera (0.9.76)
    vec4 debug_view;
    vec4 waves;        // FFT waves (W5.2)
} u;

layout(set = 0, binding = 4) uniform sampler2DArray waterMap;
layout(set = 0, binding = 6) uniform sampler2DArray waveDisp;    // FFT waves (W5.2): shift x, height, z per patch
layout(set = 0, binding = 7) uniform sampler2DArray waveSlope;   // slope x, z
#include "water_map.glsl"

layout(push_constant) uniform WaterPC {
    vec4 center_sx;
    vec4 p0;           // y = wave_height, z = wave_speed, w = wave_scale
    vec4 deep_clarity;
    vec4 shallow_refl;
    vec4 river;        // x = 1 for a river, y = flow speed
    vec4 node;         // open water's grid node (W5.1): xz = corner, z = quad size, w = quads per side
    vec4 lod;          // x, y = slide from / to (distance), z = 1: on to the horizon, w = level
} pc;

layout(location = 0) in vec3 inPos;     // world position on the surface
layout(location = 1) in vec2 inFlow;    // downstream direction x speed (world xz per second)
layout(location = 2) in vec2 inAlong;   // metres along the river, -1..1 across it
layout(location = 3) in vec2 inBlend;   // x = how much shows, y = how soft the sides are (a joined end, 0.9.26)

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec2 outFlow;
layout(location = 2) out vec2 outAlong;
layout(location = 3) out vec2 outBlend;

// The lakes' swell: the same as water.vert, so a lake drawn from its shape
// moves as one drawn over its whole rect.
#include "water_swell.glsl"

void main() {
    float t = u.cam_time.w;
    vec3 p;
    if (pc.river.x > 0.5) {
        // A little swell, more in the middle than at the banks.
        float k = 6.2831853 / max(pc.p0.w, 0.5);
        float h = sin(inAlong.x * k - t * pc.p0.z * 2.0) * 0.6 + sin(inPos.x * k * 1.7 + inPos.z * k * 1.3 + t) * 0.4;
        // Calmer where the flow fades into a lake (VulkanWaterPass::build_river).
        float calm = clamp(length(inFlow) / max(0.6 * pc.river.y, 1e-3), 0.0, 1.0);
        p = inPos + vec3(0.0, h * pc.p0.y * (1.0 - inAlong.y * inAlong.y) * calm, 0.0);
    } else {
        // A lake from its shape (VulkanWaterPass::add_lake).
        float calm = 1.0 - map_w(inPos.xz);
        if (fft_on()) p = inPos + fft_shift(inPos.xz, length(u.cam_time.xyz - inPos)) * calm;   // a big lake: the FFT waves (W5.2)
        else          p = inPos + vec3(0.0, wave_h(inPos.xz, t) * calm, 0.0);
    }
    outWorldPos = p;
    outFlow     = inFlow;
    outAlong    = inAlong;
    outBlend    = inBlend;
    gl_Position = u.proj * u.view * vec4(p, 1.0);
}
