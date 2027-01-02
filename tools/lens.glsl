// What the steps of the lens share (vulkan_lens.h): the numbers of the frame, and where the
// scene's small pictures keep a place of the large one.
#ifndef LENS_GLSL
#define LENS_GLSL

layout(push_constant) uniform PC {
    vec4 depth;   // 1 / distance = (z + x) * y; zw: what upscaling has shifted the picture by, in parts of the screen
    vec4 size;    // xy: the picture, in pixels; zw: half of it
    vec4 share;   // xy: how much of the scene's pictures is drawn; z: a tile of the blur, in half pixels; w: one of the motion, in pixels
    vec4 blur;    // x: how strong; y: the same for what is in front; z: the widest, in half pixels; w: 1 / the distance in focus, 0: what is in the middle
    vec4 move;    // x: motion of a frame -> length of the blur; y: the longest, in pixels; z: how much of the new focus is taken over
} pc;

/// The pixel of the G-buffer (or the motion) that belongs to a place of the picture, 0..1.
ivec2 drawn_at(vec2 uv, ivec2 whole) {
    const ivec2 last = max(ivec2(vec2(whole) * pc.share.xy + 0.5) - 1, ivec2(0));
    return clamp(ivec2(floor((uv + pc.depth.zw) * pc.share.xy * vec2(whole))), ivec2(0), last);
}

/// 1 / distance, in 1/m; 0 for the sky.
float near_by(float z) { return max((z + pc.depth.x) * pc.depth.y, 0.0); }

/// How far a point spreads, as a radius in half pixels: below 0 in front of what is in focus, above 0 behind it.
/// A thin lens: the spread goes with the difference of the two 1 / distance.
float spread(float near, float focus) {
    const float d = focus - near;
    return clamp(d * (d < 0.0 ? pc.blur.y : pc.blur.x), -pc.blur.z, pc.blur.z);
}

#endif
