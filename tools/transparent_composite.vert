#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
// Fullscreen triangle covering the viewport, no vertex inputs.
layout(location = 0) out vec2 outUV;
layout(location = 1) flat out vec2 outShare;
void main() {
    outShare = share_from(gl_InstanceIndex);
    outUV = vec2((gl_VertexIndex == 1) ? 2.0 : 0.0,
                 (gl_VertexIndex == 2) ? 2.0 : 0.0);
    gl_Position = vec4(outUV * 2.0 - 1.0, 0.0, 1.0);
}
