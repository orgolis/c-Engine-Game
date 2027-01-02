// ============================================================================
// water_fine.glsl -- the fine level of the water map and the water field (0.9.76,
// engine/scene/include/water_map.h): 512 m round the camera at 1 m a texel, over the grid
// that covers all terrains. Its layers follow those of the coarse level.
//
// The includer declares, before including this:
//   uniform FrameUBO { ... vec4 fine_rect; ... } u;   // xy = corner, zw = 1 / extent (z = 0: none)
// ============================================================================
#ifndef WATER_FINE_GLSL
#define WATER_FINE_GLSL

vec2 fine_uv(vec2 xz) { return (xz - u.fine_rect.xy) * u.fine_rect.zw; }

// How much of it counts at xz: all inside, none outside, in between along its edge.
float fine_share(vec2 xz) {
    if (u.fine_rect.z <= 0.0) return 0.0;
    vec2 uv = fine_uv(xz);
    vec2 e = min(uv, 1.0 - uv);
    return clamp(min(e.x, e.y) * 12.0, 0.0, 1.0);
}

#endif // WATER_FINE_GLSL
