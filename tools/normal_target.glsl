// The G-buffer's first picture: which way a surface faces and how rough it is, in four bytes
// (A2B10G10R10): the normal folded out of an octahedron onto a square, ten bits each way, ten
// bits of roughness, and in alpha whether there is a surface at all.
#ifndef NORMAL_TARGET_GLSL
#define NORMAL_TARGET_GLSL

vec2 oct_fold(vec2 p) { return (1.0 - abs(p.yx)) * vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0); }

/// Up is the middle of the square, and 0 and both ends can be written exactly: level ground,
/// walls along the axes and mirrors on them keep their very normal.
vec4 pack_surface(vec3 n, float roughness) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    vec2 p = n.y >= 0.0 ? n.xz : oct_fold(n.xz);
    return vec4((round(p * 511.0) + 512.0) / 1023.0, roughness, 1.0);
}

/// xyz: the normal, of length 1, or 0 where nothing was drawn. w: the roughness.
vec4 unpack_surface(vec4 t) {
    if (t.a < 0.5) return vec4(0.0);
    vec2 p = (t.xy * 1023.0 - 512.0) / 511.0;
    float y = 1.0 - abs(p.x) - abs(p.y);
    if (y < 0.0) p = oct_fold(p);
    return vec4(normalize(vec3(p.x, y, p.y)), t.z);
}

#ifdef DRAWN_PART_GLSL
/// What faces the eye at `uv` of the screen. Never a mix of two pixels: folded normals do not mix.
vec4 seen_surface(sampler2D picture, vec2 uv) {
    ivec2 size = textureSize(picture, 0);
    return unpack_surface(texelFetch(picture, ivec2(share_place(uv, g_share, size) * vec2(size)), 0));
}
#endif

#endif
