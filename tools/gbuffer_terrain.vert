#version 450
#extension GL_GOOGLE_include_directive : require
// Terrain G-buffer vertex stage. A point is a GroundVertex (card_vertex.h): where it lies says
// which part of the terrain's pictures it shows, and its tangent is the terrain's x axis.
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec2 inPackedNormal;    // card_vertex.glsl
layout(push_constant) uniform PC {
    mat4 mvp;
    mat4 model;          // [0].w: 1 / the terrain's size
} pc;
layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUV;
layout(location = 3) out vec3 outTangent;
layout(location = 4) out vec3 outBitangent;
#include "card_vertex.glsl"

void main() {
    outWorldPos  = (pc.model * vec4(inPosition, 1.0)).xyz;
    outNormal    = normalize(mat3(pc.model) * from_octahedron(inPackedNormal));
    outTangent   = normalize(pc.model[0].xyz);
    outBitangent = normalize(cross(outNormal, outTangent));
    outUV        = inPosition.xz * pc.model[0].w + 0.5;
    gl_Position  = pc.mvp * vec4(inPosition, 1.0);
}
