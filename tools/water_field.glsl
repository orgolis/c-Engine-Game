// ============================================================================
// water_field.glsl -- the water field (0.9.28, engine/scene/include/water_map.h):
// every body over the terrains in one grid. Layer 0: level, current x,
// current z, shore distance (m; signed since W3.4: + in the water, - on land);
// layer 1: depth (m), body (still body + 1, 0: none), river (1), the nearest
// water's level (on land, for the wet shore).
//
// The includer declares, before including this:
//   uniform FrameUBO { ... vec4 field_rect; ... } u;   // xy = corner, zw = 1 / extent (z = 0: none)
//   layout(set = 0, binding = 5) uniform sampler2DArray waterField;
// ============================================================================
#ifndef WATER_FIELD_GLSL
#define WATER_FIELD_GLSL

#include "water_fine.glsl"

struct FieldTap {
    bool  inside;
    float level;
    vec2  flow;
    float shore;
    float depth;
    float body;     // the still body there (nearest texel): 0 none
    float river;
    float texel;    // how large a texel is (m)
};

FieldTap field_tap(vec2 xz) {
    FieldTap f;
    f.inside = false; f.level = -1e30; f.flow = vec2(0.0); f.shore = 0.0; f.depth = 0.0; f.body = 0.0; f.river = 0.0; f.texel = 1.0;
    if (u.field_rect.z <= 0.0) return f;
    vec2 uv = (xz - u.field_rect.xy) * u.field_rect.zw;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)))) return f;
    f.inside = true;
    vec2  sz = vec2(textureSize(waterField, 0).xy);
    float fine = fine_share(xz);
    vec4  a = vec4(0.0), bl = vec4(0.0);
    if (fine < 1.0) {
        a  = textureLod(waterField, vec3(uv, 0.0), 0.0) * (1.0 - fine);
        bl = textureLod(waterField, vec3(uv, 1.0), 0.0) * (1.0 - fine);
    }
    if (fine > 0.0) {
        a  += textureLod(waterField, vec3(fine_uv(xz), 2.0), 0.0) * fine;
        bl += textureLod(waterField, vec3(fine_uv(xz), 3.0), 0.0) * fine;
    }
    vec4 b = fine > 0.5 ? texelFetch(waterField, ivec3(ivec2(fine_uv(xz) * sz), 3), 0)
                        : texelFetch(waterField, ivec3(ivec2(uv * sz), 1), 0);
    f.level = a.x; f.flow = a.yz; f.shore = a.w;
    f.depth = bl.x; f.body = b.y; f.river = b.z;
    f.texel = 1.0 / ((fine > 0.5 ? u.fine_rect.z : u.field_rect.z) * sz.x);
    return f;
}

// The swell's share at xz (W3.2): by the field's depth where this draw is the
// water there (its body), whole elsewhere (off the terrains). Needs
// water_swell.glsl and `pc` (river.w = the body, 0: none).
float field_swell(vec2 xz) {
    if (u.field_rect.z <= 0.0 || pc.river.w < 0.5) return 1.0;
    vec2 uv = (xz - u.field_rect.xy) * u.field_rect.zw;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThanEqual(uv, vec2(1.0)))) return 1.0;
    vec2 sz = vec2(textureSize(waterField, 0).xy);
    float fine = fine_share(xz);
    float body = fine > 0.5 ? texelFetch(waterField, ivec3(ivec2(fine_uv(xz) * sz), 3), 0).y
                            : texelFetch(waterField, ivec3(ivec2(uv * sz), 1), 0).y;
    if (abs(body - pc.river.w) > 0.5) return 1.0;
    float depth = fine < 1.0 ? textureLod(waterField, vec3(uv, 1.0), 0.0).x * (1.0 - fine) : 0.0;
    if (fine > 0.0) depth += textureLod(waterField, vec3(fine_uv(xz), 3.0), 0.0).x * fine;
    return swell_shoal(depth);
}

#endif // WATER_FIELD_GLSL
