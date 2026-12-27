#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
// Fullscreen triangle for the volumetric light-shaft composite. Emits a
// single oversized triangle covering the screen and passes UVs in [0,1].
layout(location = 0) out vec2 vUv;
layout(location = 1) flat out vec2 outShare;
void main() {
    outShare = share_from(gl_InstanceIndex);
    vUv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(vUv * 2.0 - 1.0, 0.0, 1.0);
}
