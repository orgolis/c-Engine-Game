// The scene is drawn into the upper left part of its pictures (drawn_part.h). A place on the
// screen, 0..1, is looked up in one of them with seen(). `g_share` comes first in main():
//   a compute shader:          share_of(size it fills, imageSize(what it writes))
//   a triangle on the screen:  what share_from() gave the vertex shader
#ifndef DRAWN_PART_GLSL
#define DRAWN_PART_GLSL

vec2 g_share = vec2(1.0);

vec2 share_of(vec2 filled, ivec2 whole) { return min(filled / vec2(whole), vec2(1.0)); }

/// share_as_instance() in drawn_part.h
vec2 share_from(int instance) {
    return instance == 0 ? vec2(1.0) : vec2(float(instance & 0x7fff), float((instance >> 15) & 0x7fff)) / 32767.0;
}

/// Never past the part's last pixel: what lies beside it is from another frame.
vec2 share_place(vec2 uv, vec2 share, ivec2 whole) { return clamp(uv * share, vec2(0.0), max(share - 0.5 / vec2(whole), vec2(0.0))); }

vec4 seen(sampler2D picture, vec2 uv) { return textureLod(picture, share_place(uv, g_share, textureSize(picture, 0)), 0.0); }
vec4 seen_blurred(sampler2D picture, vec2 uv, float level) { return textureLod(picture, share_place(uv, g_share, textureSize(picture, 0)), level); }
/// In the last frame's picture, which may have been another share.
vec4 seen_before(sampler2D picture, vec2 uv, vec2 share) { return textureLod(picture, share_place(uv, share, textureSize(picture, 0)), 0.0); }

#endif
