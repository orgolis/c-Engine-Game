#version 450
#extension GL_GOOGLE_include_directive : require
// The depth pass and the shaded pass must agree to the bit (EQUAL test).
invariant gl_Position;
// Water surface vertex stage (a lake, a pond, the sea): a procedural grid (no
// vertex buffer -- positions derived from gl_VertexIndex) spanning the water
// rect, displaced by a sum of directional waves. One draw per surface;
// per-surface data in push constants, per-frame data in the UBO. Rivers have
// their own vertex stage (water_river.vert); both feed water.frag.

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
} u;

layout(set = 0, binding = 4) uniform sampler2DArray waterMap;
layout(set = 0, binding = 5) uniform sampler2DArray waterField;
#include "water_map.glsl"

layout(push_constant) uniform WaterPC {
    vec4 center_sx;    // xyz = surface center (world), w = size.x
    vec4 p0;           // x = size.y, y = wave_height, z = wave_speed, w = wave_scale
    vec4 deep_clarity; // rgb = deep color, w = clarity
    vec4 shallow_refl; // rgb = shallow color, w = reflectivity
    vec4 river;        // x = 1 for a river, y = flow speed
} pc;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec2 outFlow;     // world xz per second the ripples drift
layout(location = 2) out vec2 outAlong;    // unused for a rect (a river: along, across)
layout(location = 3) out vec2 outBlend;    // a rect shows whole (a river's joined end fades)

const int GRID = 128;   // cells per side; 2 triangles per cell

#include "water_swell.glsl"
#include "water_field.glsl"

void main() {
    // Decode grid cell + corner from the vertex index (6 verts per cell).
    int vid    = gl_VertexIndex;
    int cell   = vid / 6;
    int corner = vid % 6;
    int cx = cell % GRID;
    int cz = cell / GRID;
    // Two CCW triangles: (0,0)(0,1)(1,0) and (1,0)(0,1)(1,1).
    ivec2 off[6] = ivec2[6](ivec2(0,0), ivec2(0,1), ivec2(1,0),
                            ivec2(1,0), ivec2(0,1), ivec2(1,1));
    vec2 uv = (vec2(cx + off[corner].x, cz + off[corner].y) / float(GRID)) - 0.5;

    vec2 size = vec2(pc.center_sx.w, pc.p0.x);
    vec2 xz   = pc.center_sx.xz + uv * size;
    // Calm where a river runs in (the water map): it carries the river on.
    // Smaller in the shallows, flat at the shore (the field's depth, W3.2).
    float y   = pc.center_sx.y + wave_h(xz, u.cam_time.w) * (1.0 - map_w(xz)) * field_swell(xz);

    outWorldPos = vec3(xz.x, y, xz.y);
    outFlow     = vec2(0.10, 0.04) * pc.p0.z;   // still water: a slow drift
    outAlong    = xz;
    outBlend    = vec2(1.0, 0.0);
    gl_Position = u.proj * u.view * vec4(outWorldPos, 1.0);
}
