#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
// Composite pass for Weighted-Blended OIT (McGuire-Bavoil 2013). Reads accum +
// revealage and blends the weighted average onto the HDR target with
// srcColor = ONE, dstColor = SRC_ALPHA:
//   HDR_new.rgb = src.rgb + HDR.rgb * src.a
// where src.rgb = (accum.rgb / max(accum.a, eps)) * (1 - revealage)
// and   src.a  = revealage    (= product of (1 - coverage) terms)
//
// accum.rgb / accum.a is the weighted AVERAGE of the layers' colours with their
// coverage divided out, so it must be scaled back by the total coverage,
// (1 - revealage). Until 0.9.3 it was not: one 50% pane came out as its full
// colour plus half the background -- every blended surface was too bright by
// 1/coverage (a 25% white pane was nearly opaque white).

layout(location = 0) in vec2 inUV;
layout(location = 1) flat in vec2 inShare;

layout(set = 0, binding = 0) uniform sampler2D accumTex;
layout(set = 0, binding = 1) uniform sampler2D revealTex;

layout(location = 0) out vec4 outColor;

void main() {
    g_share = inShare;
    vec4 accum = seen(accumTex,  inUV);
    float revealage = seen(revealTex, inUV).r;
    // No transparent fragments hit this pixel — let HDR through unchanged.
    if (revealage >= 1.0 - 1e-5) {
        outColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec3 average = accum.rgb / max(accum.a, 1e-4);
    outColor = vec4(average * (1.0 - revealage), revealage);
}
