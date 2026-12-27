// The sun's shadow maps (sun_maps.h): three boxes, one inside the other, the first the
// sharpest. A place takes the first one it lies in.
//
// Before the include: SUN_MAPS, the SunMaps of the pass, and SUN_SHADOW_MAP, their picture.
#ifndef SUN_SHADOW_GLSL
#define SUN_SHADOW_GLSL
#include "sun_maps.glsl"

// Across, down and deep in map i, each 0..1.
vec3 sun_in(int i, vec4 p) {
    return vec3(dot(SUN_MAPS.rows[i * 3], p), dot(SUN_MAPS.rows[i * 3 + 1], p), dot(SUN_MAPS.rows[i * 3 + 2], p));
}
float sun_edge(vec3 q) {   // 1 at the map's edge, more outside
    vec2 e = abs(q.xy * 2.0 - 1.0);
    return q.z < 0.0 || q.z > 1.0 ? 2.0 : max(e.x, e.y);
}
float sun_texel(int i) {   // metres
    return 1.0 / (length(SUN_MAPS.rows[i * 3].xyz) * SUN_MAPS.about.z);
}

// The share of the four texels around a place that the sun gets to.
float sun_tap(vec2 uv, float layer, float z) {
    vec2 at = uv * SUN_MAPS.about.z - 0.5;
    vec2 f  = fract(at);
    vec4 d  = textureGather(SUN_SHADOW_MAP, vec3((floor(at) + 1.0) / SUN_MAPS.about.z, layer));
    vec4 lit = step(vec4(z), d);
    return mix(mix(lit.w, lit.z, f.x), mix(lit.x, lit.y, f.x), f.y);
}

// The share of the sun's light that gets to a place in the air: one look at the map.
float sun_in_air(vec3 p) {
    for (int i = 0; i < int(SUN_MAPS.about.x); ++i) {
        vec3 q = sun_in(i, vec4(p, 1.0));
        if (sun_edge(q) >= 1.0) continue;
        float bias = (0.1 + sun_texel(i)) / SUN_MAPS.about.y;
        return sun_tap(q.xy, float(i), q.z - bias);
    }
    return 1.0;
}

// Map i on a surface. `soft`: how far the edge of a shadow spreads, in texels of the first map.
float sun_on_map(int i, vec3 p, vec3 n, vec3 to_sun, float soft, out float edge) {
    float texel  = sun_texel(i);
    float radius = max(soft * sun_texel(0) / texel, 1.0);
    int   steps  = int(min(radius, 4.0));
    // So far off the surface that no texel the filter looks at finds the surface itself, at
    // whatever slope.
    float c = clamp(dot(n, to_sun), 0.0, 1.0);
    vec3  q = sun_in(i, vec4(p + n * (texel * (radius + 1.0) * sqrt(1.0 - c * c)), 1.0));
    edge = sun_edge(q);
    if (edge >= 1.0) return 1.0;
    float z   = q.z - (0.01 + texel * 0.5) / SUN_MAPS.about.y;
    float lit = 0.0;
    for (int y = -steps; y <= steps; ++y)
        for (int x = -steps; x <= steps; ++x)
            lit += sun_tap(q.xy + vec2(x, y) * (radius / float(steps) / SUN_MAPS.about.z), float(i), z);
    float side = float(2 * steps + 1);
    return lit / (side * side);
}

// The share of the sun's light that gets to a surface. Near a map's edge the next one mixes
// in; past the last there is no shadow.
float sun_on_surface(vec3 p, vec3 n, vec3 to_sun, float soft) {
    int maps = int(SUN_MAPS.about.x);
    for (int i = 0; i < maps; ++i) {
        float edge;
        float lit = sun_on_map(i, p, n, to_sun, soft, edge);
        if (edge >= 1.0) continue;
        float over = smoothstep(0.85, 0.98, edge);
        if (over <= 0.0) return lit;
        float beyond = 1.0, unused;
        if (i + 1 < maps) beyond = sun_on_map(i + 1, p, n, to_sun, soft, unused);
        return mix(lit, beyond, over);
    }
    return 1.0;
}
#endif
