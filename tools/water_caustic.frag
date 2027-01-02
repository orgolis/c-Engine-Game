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
    vec4 map_rect;
    vec4 field_rect;
    vec4 fine_rect;    // the fine level of both, round the camera (0.9.76)
    vec4 debug_view;
    vec4 waves;        // FFT waves (W5.2)
    vec4 dry_count;    // dry volumes (W6.2), as water.frag
    vec4 dry[32];
} u;
layout(set = 0, binding = 6) uniform sampler2DArray waveDisp;    // FFT waves (W5.2): shift x, height, z per patch
layout(set = 0, binding = 7) uniform sampler2DArray waveSlope;   // slope x, z

layout(push_constant) uniform WaterPC {
    vec4 center_sx;    // xyz = surface center (world), w = size.x
    vec4 p0;           // x = size.y, y = wave_height, z = wave_speed, w = wave_scale
    vec4 deep_clarity; // rgb = deep color, w = clarity
    vec4 shallow_refl; // rgb = shallow color, w = reflectivity
    vec4 river;        // x = 1 for a river, y = flow speed
    vec4 node;         // open water's grid node (W5.1): xz = corner, z = quad size, w = quads per side
    vec4 lod;          // x, y = slide from / to (distance), z = 1: on to the horizon, w = level
} pc;

#include "caustic_maps.glsl"
#include "water_surface.glsl"
layout(set = 0, binding = 5) uniform sampler2DArray waterField;
#include "water_field.glsl"

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec2 inFlow;
layout(location = 2) in vec2 inAlong;

layout(location = 0) out vec2 outNormal;   // what the three hold: caustic_maps.glsl
layout(location = 1) out vec4 outTint;     // white: the water's colour is its absorption
layout(location = 2) out vec4 outAbsorb;

void main() {
    // No water inside a dry volume (W6.2): no caustic from it either.
    for (int i = 0; i < int(u.dry_count.x + 0.5); ++i) {
        vec4 P = vec4(inWorldPos, 1.0);
        vec3 q = vec3(dot(u.dry[i * 4], P), dot(u.dry[i * 4 + 1], P), dot(u.dry[i * 4 + 2], P));
        if (u.dry[i * 4 + 3].x > 0.5 ? dot(q, q) < 1.0 : all(lessThan(abs(q), vec3(1.0)))) discard;
    }
    if (pc.river.x < 0.5) {
        FieldTap fld = field_tap(inAlong);
        // A big lake drawn as the grid (W5.1): only within its shore, as water.frag.
        if (pc.river.y < -0.5) {
            if (!fld.inside || fld.shore < 0.0 || (fld.body > 0.5 && abs(fld.body - pc.river.w) > 0.5)) discard;
        }
        // Still water under the land (0.9.39): the sea's plane runs on below the
        // terrain, where the sun never reaches it -- most of the caster map when the
        // eye is on land, each texel a full wave normal for nothing. The field is
        // land there (its shore distance negative); a little within, so the
        // waterline keeps its caster.
        else if (fld.inside && fld.shore < -2.0) discard;
    }
    float rfoam;
    if (pc.river.x < 0.5) g_wave_xz = inAlong;     // still water: the waves at its rest position (W5.2)
    vec3 N = water_normal(inWorldPos, inFlow, u.cam_time.w, 1.0, rfoam);
    if (dot(N, -u.sun_dir.xyz) < 0.0) N = -N;
    // Water's clarity is the depth that leaves 1/e of the light (water.frag's
    // exp(-thickness / clarity)); red goes first, blue last.
    float clarity = max(pc.deep_clarity.w, 0.05);
    vec3 sigma = vec3(1.25, 0.85, 0.7) * 0.5 / clarity;
    // Foam scatters what it does not reflect: no caustic through a fresh ring's white.
    float through = 1.0 - clamp(rfoam * 0.6, 0.0, 0.8);
    outNormal = fold_normal(N);
    outTint   = vec4(vec3(through), 0.0);
    outAbsorb = vec4(sigma, passes(kHalfSpace, 1.333));
}
