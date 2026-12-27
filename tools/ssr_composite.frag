#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
// SSR composite — ADD the reflection pass's output to the HDR target (0.9.2).
// The pass already weighted it as the lighting pass weighs the image light it
// replaces (pbr_brdf.glsl's pbr_reflection_swap), and it may be negative (a dark
// object reflected where the sky was), so the pipeline blends ONE / ONE:
//   HDR_new = HDR_old + reflection.rgb
//
// Through a 3x3 tent: the reflection march jitters its first step per pixel (to
// trade banding for noise), so neighbouring pixels hit and miss the same object
// -- a speckled reflection in a still frame. The tent averages that out at the
// cost of a pixel's softness, which a reflection off a real surface has anyway.

layout(location = 0) in vec2 inUV;
layout(location = 1) flat in vec2 inShare;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D reflectionTex;

void main() {
    g_share = inShare;
    vec2 texel = 1.0 / vec2(textureSize(reflectionTex, 0));
    vec3 sum = vec3(0.0);
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            float w = (x == 0 ? 2.0 : 1.0) * (y == 0 ? 2.0 : 1.0);   // 1 2 1 / 2 4 2 / 1 2 1
            sum += seen(reflectionTex, inUV + vec2(x, y) * texel).rgb * w;
        }
    outColor = vec4(sum / 16.0, 0.0);
}
