#version 450
#extension GL_GOOGLE_include_directive : require
// The depth pass and the shaded pass must agree to the bit (EQUAL test).
invariant gl_Position;
// Open water's vertex stage (the sea, a rect of water): a procedural grid (no
// vertex buffer -- positions derived from gl_VertexIndex), one node of a
// camera-centred quadtree per draw (W5.1, water_lod.h): its quads finer near
// the camera, every other vertex sliding onto the next level's grid toward
// the node's range so levels meet without cracks. Displaced by the swell.
// Per-surface data in push constants, per-frame data in the UBO. Lakes with a
// shape and rivers have their own vertex stage (water_river.vert); all feed
// water.frag.

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 cam_time;     // xyz = camera pos, w = time (s)
    vec4 sun_dir;      // xyz = direction light->scene
    vec4 sun_color;    // xyz
    vec4 resolution;   // xy = render target size
    mat4 inv_view_proj;
    vec4 ripples[24];
    vec4 map_rect;     // the water map: xy = corner, zw = 1 / extent (z = 0: none)
    vec4 field_rect;   // the water field (0.9.28)
    vec4 debug_view;
    vec4 waves;        // FFT waves (W5.2): metres per patch, w = 1 when there
} u;

layout(set = 0, binding = 4) uniform sampler2DArray waterMap;
layout(set = 0, binding = 5) uniform sampler2DArray waterField;
layout(set = 0, binding = 6) uniform sampler2DArray waveDisp;    // FFT waves (W5.2): shift x, height, z per patch
layout(set = 0, binding = 7) uniform sampler2DArray waveSlope;   // slope x, z
#include "water_map.glsl"

layout(push_constant) uniform WaterPC {
    vec4 center_sx;    // xyz = surface center (world), w = size.x
    vec4 p0;           // x = size.y, y = wave_height, z = wave_speed, w = wave_scale
    vec4 deep_clarity; // rgb = deep color, w = clarity
    vec4 shallow_refl; // rgb = shallow color, w = reflectivity
    vec4 river;        // x = 1 for a river, y = flow speed
    vec4 node;         // open water's grid node (W5.1): xz = corner, z = quad size, w = quads per side
    vec4 lod;          // x, y = slide from / to (distance), z = 1: on to the horizon, w = level
} pc;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec2 outFlow;     // world xz per second the ripples drift
layout(location = 2) out vec2 outAlong;    // unused for a rect (a river: along, across)
layout(location = 3) out vec2 outBlend;    // a rect shows whole (a river's joined end fades)


#include "water_swell.glsl"
#include "water_field.glsl"

void main() {
    // Decode grid cell + corner from the vertex index (6 verts per cell).
    int quads  = int(pc.node.w + 0.5);
    int vid    = gl_VertexIndex;
    int cell   = vid / 6;
    int corner = vid % 6;
    int cx = cell % quads;
    int cz = cell / quads;
    // Two CCW triangles: (0,0)(0,1)(1,0) and (1,0)(0,1)(1,1).
    ivec2 off[6] = ivec2[6](ivec2(0,0), ivec2(0,1), ivec2(1,0),
                            ivec2(1,0), ivec2(0,1), ivec2(1,1));
    ivec2 g = ivec2(cx, cz) + off[corner];
    // Slide onto the next level's grid with the distance (as lod_vertex).
    vec2 xz0 = pc.node.xy + vec2(g) * pc.node.z;
    float dist = length(u.cam_time.xyz - vec3(xz0.x, pc.center_sx.y, xz0.y));
    float k = clamp((dist - pc.lod.x) / max(pc.lod.y - pc.lod.x, 1e-4), 0.0, 1.0);
    vec2 xz = pc.node.xy + (vec2(g) - vec2(g & 1) * k) * pc.node.z;
    // A rect of water stops at its edge; the sea to the horizon goes on.
    vec2 size = vec2(pc.center_sx.w, pc.p0.x);
    if (pc.lod.z < 0.5) xz = clamp(xz, pc.center_sx.xz - 0.5 * size, pc.center_sx.xz + 0.5 * size);
    // Calm where a river runs in (the water map): it carries the river on.
    // Smaller in the shallows, flat at the shore (the field's depth, W3.2).
    float calm = (1.0 - map_w(xz)) * field_swell(xz);
    if (fft_on()) {
        // The sea and big lakes (W5.2): the FFT waves -- height and the
        // sideways shift that sharpens crests -- looked up at the rest position.
        vec3 rest = vec3(xz.x, pc.center_sx.y, xz.y);
        outWorldPos = rest + fft_shift(xz, length(u.cam_time.xyz - rest)) * calm;
    } else {
        outWorldPos = vec3(xz.x, pc.center_sx.y + wave_h(xz, u.cam_time.w) * calm, xz.y);
    }
    outFlow     = vec2(0.10, 0.04) * pc.p0.z;   // still water: a slow drift
    outAlong    = xz;
    outBlend    = vec2(1.0, 0.0);
    gl_Position = u.proj * u.view * vec4(outWorldPos, 1.0);
}
