#version 450
// G-buffer vertex stage for INSTANCED scene draws -- gbuffer_scene.vert with
// its two matrices read from a storage buffer instead of push constants.
//
// Many draws share a mesh and a material (a scene of 20k primitives has a
// handful of distinct pairs). One draw call per object cost ~190 ns of CPU per
// object -- push constants, a draw call, frequent rebinds -- ~2.9 ms a frame at
// 15k draws. Batched, a pair is one vkCmdDrawIndexed with instanceCount = N,
// and each instance finds its matrices at gl_InstanceIndex (which in Vulkan
// already includes the draw's firstInstance).
//
// EXACTLY the math of gbuffer_scene.vert, on EXACTLY the same values: the CPU
// computes each instance's mvp the same way it computes the push constant, so
// both paths rasterise bit-identical positions. Do not fold mvp into
// viewProj * model here -- a different association of the same product changes
// the low bits, and with them which pixels an edge covers.
//
// Wind: a vertex whose tangent.w is 2 (grass blades; 1 is an ordinary
// bitangent sign, which the fragment stage only uses the sign of) sways with
// the wind, more toward its tip (uv.y 0 at the root, 1 at the tip). The sway
// is in world space -- gusts roll across a field -- and turned into the
// instance's own space, so the mvp product stays the CPU's.
//
// 0.9.13: the wind is the scene's (direction, strength, gustiness in the frame
// block), and more than grass moves with it. tangent.w codes:
//   2  grass: sways from its root, and parts round whatever walks through it
//      (the frame block's pushers: a position and a radius each);
//   3  wood (trunks, branches): the whole plant leans with the gusts, more the
//      higher up, stiff at its foot;
//   4  leaves: the same lean as their wood, plus a quick flutter of their own.

#ifdef GWS_GPU_INSTANCES
// 0.9.14 GPU-culled instances (vulkan_gpu_instances.h): the instances live in
// a GPU pool, a compute pass picked the visible ones and wrote their pool
// indices; the draw's start in that list plus gl_InstanceIndex finds one.
// The push constants carry the view-projection and the bucket's own matrix
// (a part placed inside its instance, identity for most).
struct GpuInstance {
    vec4 r0, r1, r2;   // the model matrix's first three rows
    vec4 info;
};
layout(std430, set = 2, binding = 0) readonly buffer Instances { GpuInstance ginst[]; };
layout(std430, set = 2, binding = 1) readonly buffer Visible   { uint vis[]; };
layout(std430, set = 2, binding = 2) readonly buffer Placements { vec4 place[]; };   // 3 rows + {bone, has bone, -, -} each
// Tree bones (0.9.16, foliage plan 2b). Binding 3 holds, from GpuInstances:
//   dd[0]      time (s), tree stiffness, pusher count, -
//   dd[1]      wind direction on the ground (x, z), strength, gustiness
//   dd[2..17]  pushers: xyz where, w how wide (m)
//   dd[20..]   bones, 3 vec4 each: {rest base xyz, parent (uint bits, ~0 none)},
//              {rest tip xyz, stiffness group 0 trunk 1 limb 2 branch}, {phase 0..1, -, -, -}
// A point on a bone turns about the bone's foot, more toward its tip, then
// about its parent's foot, and so on down to the trunk: a branch swings with
// its limb and the limb with the trunk. Each group has its own reach and
// rhythm; pushers turn the bones near them away (a pushed bush parts, a
// blast bends the trees round it). Stateless: no springing back yet.
layout(std430, set = 2, binding = 3) readonly buffer Deform { vec4 dd[]; };
const uint kDeformFrame = 20u;
const uint kNoBone = 0xFFFFFFFFu;

vec3 bone_rotate(vec3 p, vec3 pivot, vec3 aa) {
    const float a = length(aa);
    if (a < 1e-6) return p;
    const vec3 k = aa / a, v = p - pivot;
    const float c = cos(a), s = sin(a);
    return pivot + v * c + cross(k, v) * s + k * dot(k, v) * (1.0 - c);
}

// `p` in the tree's own space; `inst` the tree's instance matrix (rotation x uniform scale, offset).
vec3 bone_bend(vec3 p, uint b, mat4 inst) {
    const vec4 f0 = dd[0], f1 = dd[1];
    const float t = f0.x, stiff = max(f0.y, 0.05), strength = f1.z;
    const mat3 r = mat3(inst);
    const float s2 = max(dot(r[0], r[0]), 1e-8), sc = sqrt(s2);
    const vec3 root = inst[3].xyz;
    const vec3 w = transpose(r) * vec3(f1.x, 0.0, f1.y) / sc;   // the wind, in the tree's space
    const vec3 across = cross(vec3(0.0, 1.0, 0.0), w);          // turning about it leans with the wind
    float gust = sin(t * 0.9 + dot(root.xz, f1.xy) * 0.08) * 0.5 + 0.5;   // the grass's gusts
    gust = mix(0.5, gust, f1.w);
    const float drive = strength / stiff;
    const float lean = (0.35 + gust * 0.65) * drive;
    const float tree_ph = dot(root.xz, vec2(0.37, 0.91));
    const int n = min(int(f0.z + 0.5), 16);
    vec4 q[16];
    for (int i = 0; i < n; ++i) {
        const vec4 pw = dd[2 + i];
        q[i] = vec4(transpose(r) * (pw.xyz - root) / s2, pw.w / sc);
    }
    for (int d = 0; d < 6 && b != kNoBone; ++d) {
        const uint o = kDeformFrame + b * 3u;
        const vec4 b0 = dd[o], b1 = dd[o + 1u], b2 = dd[o + 2u];
        const vec3 axis = b1.xyz - b0.xyz;
        const float len2 = max(dot(axis, axis), 1e-8);
        const float u = clamp(dot(p - b0.xyz, axis) / len2, 0.0, 1.0);   // foot 0 .. tip 1
        const int g = int(b1.w + 0.5);
        const float amp = g == 0 ? 0.035 : (g == 1 ? 0.07 : 0.12);
        const float fr  = g == 0 ? 0.8 : (g == 1 ? 1.4 : 2.4);
        const float ph  = b2.x * 6.2832 + tree_ph;
        vec3 aa = across * amp * (lean + 0.4 * sin(t * fr * (0.85 + 0.3 * b2.x) + ph) * (0.5 + gust) * drive)
                + w * amp * 0.35 * sin(t * fr * 1.3 + ph * 1.7) * drive;
        for (int i = 0; i < n; ++i) {
            // The bone's nearest point to the pusher, turned away from it.
            const float tt = clamp(dot(q[i].xyz - b0.xyz, axis) / len2, 0.0, 1.0);
            const vec3 c = b0.xyz + axis * tt;
            const float k = 1.0 - clamp(length(c - q[i].xyz) / max(q[i].w, 1e-4), 0.0, 1.0);
            if (k <= 0.0) continue;
            vec2 dv = c.xz - q[i].xz;
            const float dl = length(dv);
            dv = dl > 1e-5 ? dv / dl : vec2(w.x, w.z);
            const float gain = (g == 0 ? 0.15 : (g == 1 ? 0.3 : 0.5)) * clamp(2.0 * q[i].w * inversesqrt(len2), 0.0, 1.0);
            aa += cross(vec3(0.0, 1.0, 0.0), vec3(dv.x, 0.0, dv.y)) * k * gain / stiff;
        }
        p = bone_rotate(p, b0.xyz, aa * u * u);
        b = floatBitsToUint(b0.w);
    }
    return p;
}
layout(push_constant) uniform PC { mat4 viewProj; mat4 local; } pc;
#else
struct InstanceData {
    mat4 mvp;     // projection * view * model, computed on the CPU
    mat4 model;   // model alone, for world-space position and the normal basis
};
layout(std430, set = 2, binding = 0) readonly buffer Instances {
    InstanceData inst[];
};
#endif

layout(set = 0, binding = 0) uniform FrameUBO {
    vec4 cameraPos;   // xyz = camera position, w = time (seconds) for the wind
    vec4 wind;        // xy: its direction on the ground (x, z), z: strength (1 a breeze), w: gustiness
    vec4 misc;        // x: how many pushers
    vec4 pushers[16]; // xyz: where something walks through the grass, w: how wide it parts it
} frame;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec4 inTangent;
layout(location = 4) in vec4 inColor;   // linear; white for a mesh without colours (Mesh::bind)

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUV;
layout(location = 3) out vec3 outTangent;
layout(location = 4) out vec3 outBitangent;
layout(location = 6) out vec4 outColor;
layout(location = 5) flat out uint outLodFade;   // LOD fade code (gpu_instances_cull.comp), see gbuffer_scene.frag

void main() {
#ifdef GWS_GPU_INSTANCES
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
    const uint vv = vis[base + slot];
    outLodFade = vv >> 24;
    const GpuInstance gi = ginst[vv & 0xFFFFFFu];
    const mat4 inst_model = transpose(mat4(gi.r0, gi.r1, gi.r2, vec4(0.0, 0.0, 0.0, 1.0)));
    mat4 placed = mat4(1.0);
    uint bone = kNoBone;
    if (inTangent.w > 7.5) bone = uint(inTangent.w - 8.0 + 0.5);   // tree wood: 8 + its bone
    if (rep > 0u) {
        const uint p = (floatBitsToUint(gi.info.w) + poff + uint(gl_InstanceIndex) % rep) * 4u;
        placed = transpose(mat4(place[p], place[p + 1u], place[p + 2u], vec4(0.0, 0.0, 0.0, 1.0)));
        if (place[p + 3u].y > 0.5 && inTangent.w > 2.5) bone = floatBitsToUint(place[p + 3u].x);
    }
    const mat4 model = inst_model * placed * local;
    const bool boned = bone != kNoBone;
#else
    const bool boned = false;
    const mat4 model = inst[gl_InstanceIndex].model;
    outLodFade = uint(model[0].w + 0.5);   // as in gbuffer_scene.vert
#endif
    mat3 nrm = mat3(model[0].xyz, model[1].xyz, model[2].xyz);

    vec3 pos = inPosition;
#ifdef GWS_GPU_INSTANCES
    if (boned) {
        // Bent on its bones in the tree's space, back into the part's.
        const mat4 part_m = placed * local;
        const vec3 tp = (part_m * vec4(inPosition, 1.0)).xyz;
        const mat3 pr = mat3(part_m);
        pos += transpose(pr) * (bone_bend(tp, bone, inst_model) - tp) / max(dot(pr[0], pr[0]), 1e-8);
    }
#endif
    if (inTangent.w > 1.5) {
#ifdef GWS_GPU_INSTANCES
        vec3  root = (inst_model * vec4(0.0, 0.0, 0.0, 1.0)).xyz;   // the tree's foot, not the part's
#else
        vec3  root = (model * vec4(0.0, 0.0, 0.0, 1.0)).xyz;
#endif
        vec3  wp0  = (model * vec4(inPosition, 1.0)).xyz;
        float t    = frame.cameraPos.w;
        vec2  dir  = frame.wind.xy;
        float strength = frame.wind.z;
        float gusty    = frame.wind.w;
        float gust = sin(t * 0.9 + dot(root.xz, dir) * 0.08) * 0.5 + 0.5;   // gusts rolling across
        gust = mix(0.5, gust, gusty);
        float sway = 0.35 + gust * 0.65;
        vec3 world_off = vec3(0.0);
        if (inTangent.w < 2.5) {
            // Grass.
            float flutter = sin(t * 3.3 + dot(root.xz, vec2(0.71, 0.53)) * 1.7) * 0.35;
            float w = inUV.y * inUV.y;                                       // root still, tip free
            world_off = vec3(dir.x, 0.0, dir.y) * (sway + flutter) * 0.10 * w * strength;
            world_off.y = -0.03 * w * (sway + 0.3) * strength;               // bending lowers the tip
            // Parting round what walks through it: pushed out and pressed down.
            int n = min(int(frame.misc.x + 0.5), 16);
            for (int i = 0; i < n; ++i) {
                vec4 p = frame.pushers[i];
                vec2 d = wp0.xz - p.xz;
                float dl = length(d);
                float near_y = 1.0 - clamp(abs(wp0.y - p.y) / 2.0, 0.0, 1.0);   // only at its own height
                float k = (1.0 - clamp(dl / max(p.w, 0.01), 0.0, 1.0)) * near_y;
                if (k > 0.0) {
                    vec2 out_dir = dl > 1e-3 ? d / dl : vec2(1.0, 0.0);
                    world_off.xz += out_dir * k * 0.45 * w * p.w;
                    world_off.y  -= k * 0.35 * w;
                }
            }
        } else {
            // Trees and bushes: a lean growing with height (stiff foot, free crown).
            // Trees on bones (GPU path) are bent by them instead.
            float h = max(wp0.y - root.y, 0.0);
            if (!boned) {
                float sway2 = sway + sin(t * 1.7 + dot(root.xz, vec2(0.37, 0.91))) * 0.15;   // each its own rhythm
                world_off = vec3(dir.x, 0.0, dir.y) * sway2 * 0.0045 * h * h * strength;
                // Something small (a bush) parts round what walks into it (0.9.16).
                const float sc = sqrt(max(dot(model[0].xyz, model[0].xyz), 1e-8));
                if (sc < 5.0) {
                    const float wb = clamp(h / max(sc, 0.1), 0.0, 1.0);
                    int n = min(int(frame.misc.x + 0.5), 16);
                    for (int i = 0; i < n; ++i) {
                        vec4 p = frame.pushers[i];
                        vec2 d = wp0.xz - p.xz;
                        float dl = length(d);
                        float near_y = 1.0 - clamp(abs(wp0.y - p.y) / max(2.0, sc), 0.0, 1.0);
                        float k = (1.0 - clamp(dl / max(p.w + 0.3 * sc, 0.01), 0.0, 1.0)) * near_y;
                        if (k > 0.0) {
                            vec2 out_dir = dl > 1e-3 ? d / dl : vec2(1.0, 0.0);
                            world_off.xz += out_dir * k * 0.5 * wb * max(p.w, 0.3 * sc);
                            world_off.y  -= k * 0.2 * wb * sc;
                        }
                    }
                }
            }
            if (inTangent.w > 3.5 && inTangent.w < 4.5) {
                // Leaves: a quick flutter, each patch out of step with the next.
                float ph = dot(wp0, vec3(3.1, 2.3, 2.7));
                world_off += vec3(sin(t * 7.0 + ph), sin(t * 9.0 + ph * 1.3) * 0.6, cos(t * 6.0 + ph * 0.7))
                             * 0.025 * strength * (0.4 + gust);
            }
        }
        // Into the instance's space: model is rotation x uniform scale.
        float s2 = max(dot(model[0].xyz, model[0].xyz), 1e-6);
        pos += transpose(nrm) * world_off / s2;
    }

    vec4 wp = model * vec4(pos, 1.0);
    outWorldPos = wp.xyz;

    outNormal    = normalize(nrm * inNormal);
    outTangent   = normalize(nrm * inTangent.xyz);
    outBitangent = normalize(cross(outNormal, outTangent) * inTangent.w);
    outUV        = inUV;
    outColor     = inColor;

#ifdef GWS_GPU_INSTANCES
    gl_Position = pc.viewProj * wp;
#else
    gl_Position = inst[gl_InstanceIndex].mvp * vec4(pos, 1.0);
#endif
}
