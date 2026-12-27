#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
layout(location = 0) out vec2 outTexCoord;
layout(location = 1) flat out vec2 outShare;
void main() {
    outShare = share_from(gl_InstanceIndex);
    outTexCoord = vec2((gl_VertexIndex == 0) ? 2.0 : 0.0,
                       (gl_VertexIndex == 2) ? 2.0 : 0.0);
    gl_Position = vec4(outTexCoord * 2.0 - 1.0, 0.0, 1.0);
}
