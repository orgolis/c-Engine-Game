#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
// Composite resolved half-res clouds into the HDR target. The cloud texture
// stores premultiplied scattering in .rgb and transmittance in .a, so the
// pipeline blend is configured as:  out = scattering*ONE + hdr*transmittance
// (srcColorBlendFactor = ONE, dstColorBlendFactor = SRC_ALPHA). Bilinear
// upsample of the low-frequency cloud buffer.
layout(location = 0) in vec2 vUv;
layout(location = 1) flat in vec2 inShare;
layout(set = 0, binding = 0) uniform sampler2D cloudTex;
layout(location = 0) out vec4 outColor;
void main() {
    g_share = inShare;
    outColor = seen(cloudTex, vUv); // rgb = scattering, a = transmittance
}
