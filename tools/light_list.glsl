// The lights of the frame, and which of them can reach a place (light_grid.h, vulkan_light_list.h).
//
//   LightsAt at = lights_at(place);
//   for (uint i; next_light(at, i); ) { Light l = light_list.lights[i]; ... }
//
// Before the include: LIGHTS_SET, LIGHTS_BINDING. LIGHTS_ACCESS is empty for the pass that
// writes the lists.
#ifndef LIGHT_LIST_GLSL
#define LIGHT_LIST_GLSL
#ifndef LIGHTS_ACCESS
#define LIGHTS_ACCESS readonly
#endif

#include "sun_maps.glsl"

#define MAX_LIGHTS 1024

struct Light {
    vec4 position;      // w: 0 = directional, 1 = point, 2 = spot, 3 = area
    vec4 direction;     // xyz, w = intensity. An area light: half its width
    vec4 colorRadius;   // rgb, w = range. A directional light: how far its shadow goes
    vec4 attenuation;   // constant, linear, quadratic, w = a spot's outer cosine. An area
                        // light: half its height, w = shines both ways
    mat4 shadowMatrix;  // a spot: its cookie's projection
    uint shadowMapIndex;        // a directional light: 1 when the sun's maps are its own; a lamp:
                                // its first tile + 1 (lamp_shadow.glsl); 0: no map
    uint castsShadow;           // 0: none; from bit 8 on how soft (light_softness)
    uint _pad0;         // a spot has a cookie
    uint _pad1;         // a spot's inner cosine (float bits)
};

layout(std430, set = LIGHTS_SET, binding = LIGHTS_BINDING) LIGHTS_ACCESS buffer LightList {
    vec4  eye;          // LightGrid
    vec4  right;
    vec4  up;
    vec4  ahead;
    vec4  lens;
    vec4  lens_shift;
    uvec4 cells;
    vec4  depth;
    SunMaps sun;                // where the sun's shadow maps lie (sun_shadow.glsl)
    vec4  balls[MAX_LIGHTS];    // what a light can reach, as the eye sees it
    Light lights[MAX_LIGHTS];
    uint  bits[];               // a cell: which of its words hold a light, then the words
} light_list;

struct LightsAt { uint cell; uint words; uint word; uint left; };

LightsAt lights_at(vec3 place) {
    vec3  d = place - light_list.eye.xyz;
    vec3  v = vec3(dot(d, light_list.right.xyz), dot(d, light_list.up.xyz), dot(d, light_list.ahead.xyz));
    float w = light_list.lens_shift.w - light_list.lens_shift.z * v.z;
    vec2  on = (light_list.lens.xy * v.xy - light_list.lens.zw * v.z + light_list.lens_shift.xy) / w * 0.5 + 0.5;
    float z = v.z < light_list.depth.x ? 0.0 : 1.0 + log2(v.z / light_list.depth.x) * light_list.depth.y;
    uvec3 n = light_list.cells.xyz;
    uvec3 c = uvec3(clamp(vec3(on * vec2(n.xy), z), vec3(0.0), vec3(n) - 1.0));
    LightsAt at;
    at.cell  = ((c.z * n.y + c.y) * n.x + c.x) * (light_list.cells.w + 1u);
    at.words = light_list.bits[at.cell];
    at.word  = 0u;
    at.left  = 0u;
    return at;
}

bool next_light(inout LightsAt at, out uint i) {
    i = 0u;
    if (at.left == 0u) {
        if (at.words == 0u) return false;
        at.word  = uint(findLSB(at.words));
        at.words &= at.words - 1u;
        at.left  = light_list.bits[at.cell + 1u + at.word];
    }
    i = at.word * 32u + uint(findLSB(at.left));
    at.left &= at.left - 1u;
    return true;
}

/// How soft a light's shadow is, times what is set for all of them.
float light_softness(Light l) { return float(l.castsShadow >> 8) / 256.0; }

/// 1 near a point or spot light, 0 where its reach ends (kLightReach), without an edge.
float light_window(float distance, float range) {
    if (range <= 0.0) return 1.0;
    float x = distance / (2.0 * range);
    float w = clamp(1.0 - x * x * x * x, 0.0, 1.0);
    return w * w;
}

/// The share of a spot light inside its cone.
float light_cone(Light l, vec3 to_light) {
    if (l.position.w != 2.0) return 1.0;
    float outer = l.attenuation.w, inner = uintBitsToFloat(l._pad1);
    float f = clamp((dot(-to_light, normalize(l.direction.xyz)) - outer) / max(inner - outer, 1e-4), 0.0, 1.0);
    return f * f;
}

#endif
