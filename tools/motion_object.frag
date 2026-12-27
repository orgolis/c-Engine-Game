#version 450
// The same for what moved itself, drawn again over motion_camera.frag's picture with the
// vertex stage of the G-buffer (gbuffer_scene.vert). (vulkan_motion_pass.h)

layout(location = 0) in vec3 inWorldPos;
#ifdef GWS_SKINNED
layout(location = 1) in vec3 inBefore;       // motion_skinned.vert
#else
#define inBefore inWorldPos
#endif

layout(set = 0, binding = 0) uniform sampler2D depthMap;
layout(std430, set = 0, binding = 1) readonly buffer Moves {
    mat4 now;            // the camera, without the shift of upscaling
    mat4 before;
    mat4 way[];          // DrawItem::moved: from where a point is to where it was
} moves;
layout(push_constant) uniform PC {
    mat4 mvp;
    mat4 model;          // [1].w: which way
} pc;
layout(location = 0) out vec2 outMotion;

void main() {
    // Only what is seen. A point that was cut out of this surface, or that the next level of
    // detail has got, shows something else: its depth is not this one's.
    const float seen = texelFetch(depthMap, ivec2(gl_FragCoord.xy), 0).r;
    if (abs(gl_FragCoord.z - seen) > seen * 2e-5) discard;
    const vec4 now = moves.now * vec4(inWorldPos, 1.0);
    const vec4 was = moves.before * (moves.way[uint(pc.model[1].w + 0.5)] * vec4(inBefore, 1.0));
    outMotion = was.w > 0.0 ? (now.xy / now.w - was.xy / was.w) * 0.5 : vec2(0.0);
}
