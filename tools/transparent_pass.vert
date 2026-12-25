#version 450
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec4 inTangent;
layout(location = 4) in vec4 inColor;   // linear; white for a mesh without colours (Mesh::bind)
layout(push_constant) uniform PC {
    mat4 mvp;
    mat4 model;
} pc;
layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUV;
layout(location = 3) out vec3 outTangent;
layout(location = 4) out vec3 outBitangent;
layout(location = 6) out vec4 outColor;
// The object's scale (0.9.3): a transmissive material's thickness is in the
// object's own units, as glTF's KHR_materials_volume gives it.
layout(location = 5) flat out float outScale;
void main() {
    vec4 wp     = pc.model * vec4(inPosition, 1.0);
    outWorldPos = wp.xyz;
    mat3 nrm    = mat3(pc.model);
    outNormal   = normalize(nrm * inNormal);
    outTangent  = normalize(nrm * inTangent.xyz);
    outBitangent = normalize(cross(outNormal, outTangent) * inTangent.w);
    outUV       = inUV;
    outColor     = inColor;
    outScale    = (length(nrm[0]) + length(nrm[1]) + length(nrm[2])) / 3.0;
    gl_Position = pc.mvp * vec4(inPosition, 1.0);
}
