#version 450
#extension GL_GOOGLE_include_directive : require
// Shadow caster for GPU-culled instances (0.9.14, vulkan_gpu_instances.h):
// shadow_caster.vert with the model read from the GPU instance pool through
// the light view's visible list, as gbuffer_scene_instanced.vert does with
// GWS_GPU_INSTANCES for the camera view.
struct GpuInstance {
    vec4 r0, r1, r2;   // the model matrix's first three rows
    vec4 info;
};
layout(std430, set = 1, binding = 0) readonly buffer Instances { GpuInstance ginst[]; };
layout(std430, set = 1, binding = 1) readonly buffer Visible   { uint vis[]; };
layout(std430, set = 1, binding = 2) readonly buffer Placements { vec4 place[]; };   // 3 rows + {bone, has bone, -, -} each
#define GWS_BEND_SET 1
#include "foliage_bend.glsl"
layout(push_constant) uniform PC { mat4 viewProj; mat4 local; } pc;

layout(location = 0) in vec3 inPosition;
layout(location = 2) in vec2 inUV;
layout(location = 3) in uint inPackedTangent;
layout(location = 0) out vec2 outUV;

#include "card_vertex.glsl"

void main() {
    const vec4 inTangent = unpack_tangent(inPackedTangent);
    // The draw's start in the visible list rides in the local matrix's unused
    // w row (an affine matrix has 0 there): indirect draws keep firstInstance
    // 0, which needs no drawIndirectFirstInstance feature.
    // Placed parts (0.9.15): `rep` draws per instance, the k-th at the
    // instance's first placement + the bucket's offset + k.
    mat4 local = pc.local;
    const uint base = floatBitsToUint(local[0][3]);
    const uint rep  = floatBitsToUint(local[1][3]);
    const uint poff = floatBitsToUint(local[2][3]);
    local[0][3] = 0.0; local[1][3] = 0.0; local[2][3] = 0.0;
    const uint slot = rep > 0u ? uint(gl_InstanceIndex) / rep : uint(gl_InstanceIndex);
    const GpuInstance gi = ginst[vis[base + slot] & 0xFFFFFFu];   // the light view carries no fade bits; masked anyway
    const mat4 inst_model = transpose(mat4(gi.r0, gi.r1, gi.r2, vec4(0.0, 0.0, 0.0, 1.0)));
    mat4 placed = mat4(1.0);
    uint bone = kNoBone;
    if (inTangent.w > 7.5) bone = uint(inTangent.w - 8.0 + 0.5);   // tree wood: 8 + its bone
    if (rep > 0u) {
        const uint p = (floatBitsToUint(gi.info.w) + poff + uint(gl_InstanceIndex) % rep) * 4u;
        placed = transpose(mat4(place[p], place[p + 1u], place[p + 2u], vec4(0.0, 0.0, 0.0, 1.0)));
        if (place[p + 3u].y > 0.5 && inTangent.w > 2.5) bone = floatBitsToUint(place[p + 3u].x);
    }
    // Shadows move with the branches: the same bones bend the caster.
    const mat4 part_m = placed * local;
    vec3 tp = (part_m * vec4(inPosition, 1.0)).xyz;
    if (bone != kNoBone) tp = bone_bend(tp, bone, inst_model);
    outUV = inUV;
    gl_Position = pc.viewProj * (inst_model * vec4(tp, 1.0));
}
