#version 450
#extension GL_GOOGLE_include_directive : require
// Terrain G-buffer vertex stage. Identical to gbuffer_scene.vert — the splat
// blending is entirely a fragment-stage concern, but terrain gets its own
// pipeline so it keeps a self-contained shader pair.
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec2 inPackedNormal;    // card_vertex.glsl
layout(location = 2) in vec2 inUV;
layout(location = 3) in uint inPackedTangent;
layout(push_constant) uniform PC {
    mat4 mvp;
    mat4 model;
} pc;
layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUV;
layout(location = 3) out vec3 outTangent;
layout(location = 4) out vec3 outBitangent;
#include "card_vertex.glsl"

void main() {
    const vec3 inNormal  = from_octahedron(inPackedNormal);
    const vec4 inTangent = unpack_tangent(inPackedTangent);
    vec4 wp     = pc.model * vec4(inPosition, 1.0);
    outWorldPos = wp.xyz;
    mat3 nrm    = mat3(pc.model);
    outNormal   = normalize(nrm * inNormal);
    outTangent  = normalize(nrm * inTangent.xyz);
    outBitangent = normalize(cross(outNormal, outTangent) * inTangent.w);
    outUV       = inUV;
    gl_Position = pc.mvp * vec4(inPosition, 1.0);
}
