#version 450
// How far every point of the picture has come on the screen since the last frame, as if
// only the camera had moved: for whatever stands still, and for the sky. In parts of the
// screen, x to the right and y down. (vulkan_motion_pass.h)

layout(set = 0, binding = 0) uniform sampler2D depthMap;      // 1 near, 0 far
layout(push_constant) uniform PC {
    mat4 back;      // this frame's clip space to the last one's
    vec4 shift;     // xy: what upscaling has shifted this frame by; the last one is meant without. zw: the size drawn
} pc;
layout(location = 0) out vec2 outMotion;

void main() {
    const float z  = texelFetch(depthMap, ivec2(gl_FragCoord.xy), 0).r;
    const vec2 now = gl_FragCoord.xy / pc.shift.zw * 2.0 - 1.0;
    const vec4 was = pc.back * vec4(now, z, 1.0);
    outMotion = was.w > 0.0 ? (now - pc.shift.xy - was.xy / was.w) * 0.5 : vec2(0.0);
}
