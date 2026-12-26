// The trees' bones (NEW-39: one file, three copies before): for the vertex stages of the
// near trees, their shadows and the far trees' voxel bricks. Before the #include:
// #define GWS_BEND_SET, the descriptor set the GPU instances' buffers are bound to.
// Tree bones (0.9.16, foliage plan 2b). Binding 3 holds, from GpuInstances:
//   dd[0]      time (s), tree stiffness, pusher count,
//              how far a tree's bones reach from its foot (in the tree's own space)
//   dd[1]      wind direction on the ground (x, z), strength, gustiness
//   dd[2..17]  pushers: xyz where, w how wide (m)
//   dd[20..]   bones, 3 vec4 each: {rest base xyz, parent (uint bits, ~0 none)},
//              {rest tip xyz, stiffness group 0 trunk 1 limb 2 branch}, {phase 0..1, -, -, -}
// A point on a bone turns about the bone's foot, more toward its tip, then
// about its parent's foot, and so on down to the trunk: a branch swings with
// its limb and the limb with the trunk. Each group has its own reach and
// rhythm; pushers turn the bones near them away (a pushed bush parts, a
// blast bends the trees round it). Stateless: no springing back yet.
layout(std430, set = GWS_BEND_SET, binding = 3) readonly buffer Deform { vec4 dd[]; };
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
    // Only the pushers that reach this tree at all: a point on a bone is never
    // further from the foot than f0.w. All of them for every corner of every tree
    // in view cost more than everything else about the trees together (NEW-39).
    uint close = 0u;
    for (int i = 0; i < n; ++i)
        if (distance(dd[2 + i].xyz, root) <= dd[2 + i].w + f0.w * sc) close |= 1u << uint(i);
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
        for (uint left = close; left != 0u; left &= left - 1u) {
            const vec4 pw = dd[2 + findLSB(left)];
            const vec4 q = vec4(transpose(r) * (pw.xyz - root) / s2, pw.w / sc);   // in the tree's space
            // The bone's nearest point to the pusher, turned away from it.
            const float tt = clamp(dot(q.xyz - b0.xyz, axis) / len2, 0.0, 1.0);
            const vec3 c = b0.xyz + axis * tt;
            const float k = 1.0 - clamp(length(c - q.xyz) / max(q.w, 1e-4), 0.0, 1.0);
            if (k <= 0.0) continue;
            vec2 dv = c.xz - q.xz;
            const float dl = length(dv);
            dv = dl > 1e-5 ? dv / dl : vec2(w.x, w.z);
            const float gain = (g == 0 ? 0.15 : (g == 1 ? 0.3 : 0.5)) * clamp(2.0 * q.w * inversesqrt(len2), 0.0, 1.0);
            aa += cross(vec3(0.0, 1.0, 0.0), vec3(dv.x, 0.0, dv.y)) * k * gain / stiff;
        }
        p = bone_rotate(p, b0.xyz, aa * u * u);
        b = floatBitsToUint(b0.w);
    }
    return p;
}
