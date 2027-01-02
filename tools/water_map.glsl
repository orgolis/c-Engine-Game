// ============================================================================
// water_map.glsl -- the water map (W2.0, engine/scene/include/water_map.h):
// where a river runs into still water, its current and look, for the still
// water to take on. Values are stored times w (how much river is there), so
// filtering against empty texels does not pull them to zero.
//
// The includer declares, before including this:
//   uniform FrameUBO { ... vec4 map_rect; } u;   // xy = corner, zw = 1 / extent (z = 0: none)
//   layout(set = 0, binding = 4) uniform sampler2DArray waterMap;
// ============================================================================
#ifndef WATER_MAP_GLSL
#define WATER_MAP_GLSL

struct MapTap {
    float w;        // 0: no river here, 1: all river
    float level;
    vec2  flow;
    vec3  deep;
    float clarity;
    vec3  shallow;
    float wave_scale;
};

#include "water_fine.glsl"

vec2 map_uv(vec2 xz) { return (xz - u.map_rect.xy) * u.map_rect.zw; }

// One layer at xz, from both levels (`fine`: the share of the fine one).
vec4 map_layer(vec2 xz, float layer, float fine) {
    if (u.map_rect.z <= 0.0) return vec4(0.0);
    vec4 v = vec4(0.0);
    vec2 uv = map_uv(xz);
    if (fine < 1.0 && !any(lessThan(uv, vec2(0.0))) && !any(greaterThan(uv, vec2(1.0))))
        v = textureLod(waterMap, vec3(uv, layer), 0.0) * (1.0 - fine);
    if (fine > 0.0) v += textureLod(waterMap, vec3(fine_uv(xz), layer + 3.0), 0.0) * fine;
    return v;
}

// How much river there is at xz (vertex stages: no derivatives needed).
float map_w(vec2 xz) { return map_layer(xz, 0.0, fine_share(xz)).w; }

MapTap map_tap(vec2 xz) {
    MapTap m;
    m.w = 0.0; m.level = 0.0; m.flow = vec2(0.0);
    m.deep = vec3(0.0); m.clarity = 1.0; m.shallow = vec3(0.0); m.wave_scale = 1.0;
    if (u.map_rect.z <= 0.0) return m;
    float fine = fine_share(xz);
    vec4 a = map_layer(xz, 0.0, fine);
    if (a.w < 1e-3) return m;
    vec4 b = map_layer(xz, 1.0, fine) / a.w;
    vec4 c = map_layer(xz, 2.0, fine) / a.w;
    m.w = clamp(a.w, 0.0, 1.0);
    m.level = a.x / a.w;
    m.flow = a.yz / a.w;
    m.deep = b.rgb; m.clarity = b.w;
    m.shallow = c.rgb; m.wave_scale = c.w;
    return m;
}

#endif // WATER_MAP_GLSL
