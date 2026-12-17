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

vec2 map_uv(vec2 xz) { return (xz - u.map_rect.xy) * u.map_rect.zw; }

// How much river there is at xz (vertex stages: no derivatives needed).
float map_w(vec2 xz) {
    if (u.map_rect.z <= 0.0) return 0.0;
    vec2 uv = map_uv(xz);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return 0.0;
    return textureLod(waterMap, vec3(uv, 0.0), 0.0).w;
}

MapTap map_tap(vec2 xz) {
    MapTap m;
    m.w = 0.0; m.level = 0.0; m.flow = vec2(0.0);
    m.deep = vec3(0.0); m.clarity = 1.0; m.shallow = vec3(0.0); m.wave_scale = 1.0;
    if (u.map_rect.z <= 0.0) return m;
    vec2 uv = map_uv(xz);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return m;
    vec4 a = textureLod(waterMap, vec3(uv, 0.0), 0.0);
    if (a.w < 1e-3) return m;
    vec4 b = textureLod(waterMap, vec3(uv, 1.0), 0.0) / a.w;
    vec4 c = textureLod(waterMap, vec3(uv, 2.0), 0.0) / a.w;
    m.w = clamp(a.w, 0.0, 1.0);
    m.level = a.x / a.w;
    m.flow = a.yz / a.w;
    m.deep = b.rgb; m.clarity = b.w;
    m.shallow = c.rgb; m.wave_scale = c.w;
    return m;
}

#endif // WATER_MAP_GLSL
