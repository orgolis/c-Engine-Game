#version 450
#extension GL_GOOGLE_include_directive : require
// A water surface as a caustic caster (0.9.3): drawn from the sun by the water
// pass into the caustics pass's caster targets (the same three outputs as
// caustic_caster.frag), with the same surface the eye sees (water_surface.glsl).
// The light it refracts stays in the water down to the bed -- a half-space, not
// an object with a back -- absorbed on the way (by the water's clarity, red
// first); what it reflects goes back up to the banks.

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 cam_time;     // xyz = camera pos, w = time (s)
    vec4 sun_dir;      // xyz = direction light->scene
    vec4 sun_color;
    vec4 resolution;
    mat4 inv_view_proj;
    vec4 ripples[24];  // rings: x, z, start time, strength (0: none)
} u;

layout(push_constant) uniform WaterPC {
    vec4 center_sx;    // xyz = surface center (world), w = size.x
    vec4 p0;           // x = size.y, y = wave_height, z = wave_speed, w = wave_scale
    vec4 deep_clarity; // rgb = deep color, w = clarity
    vec4 shallow_refl; // rgb = shallow color, w = reflectivity
    vec4 river;        // x = 1 for a river, y = flow speed
} pc;

#include "water_surface.glsl"

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec2 inFlow;
layout(location = 2) in vec2 inAlong;

layout(location = 0) out vec4 outNormal;   // xyz = normal facing the light, w = IOR (water 1.33)
layout(location = 1) out vec4 outTint;     // rgb = what passes through (white: the water's colour is its absorption), a = roughness
layout(location = 2) out vec4 outAbsorb;   // rgb = absorption per metre, a = 2 (a half-space)

void main() {
    float rfoam;
    vec3 N = water_normal(inWorldPos, inFlow, u.cam_time.w, 1.0, rfoam);
    if (dot(N, -u.sun_dir.xyz) < 0.0) N = -N;
    // Water's clarity is the depth that leaves 1/e of the light (water.frag's
    // exp(-thickness / clarity)); red goes first, blue last.
    float clarity = max(pc.deep_clarity.w, 0.05);
    vec3 sigma = vec3(1.25, 0.85, 0.7) * 0.5 / clarity;
    // Foam scatters what it does not reflect: no caustic through a fresh ring's white.
    float through = 1.0 - clamp(rfoam * 0.6, 0.0, 0.8);
    outNormal = vec4(N, 1.333);
    outTint   = vec4(vec3(through), 0.0);
    outAbsorb = vec4(sigma, 2.0);
}
