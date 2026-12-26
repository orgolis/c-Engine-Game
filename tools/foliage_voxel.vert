#version 450
#extension GL_GOOGLE_include_directive : require
// Far trees as voxel bricks (0.9.15, foliage plan 3b): the vertex stage.
//
// Each visible brick of a baked tree (engine/scene/include/foliage_voxels.h)
// is drawn as its box: a unit cube placed by the brick's placement (the
// GPU instances' placed-parts mechanism, gpu_instances_cull.comp), moved
// with the bone it follows. The fragment stage walks the ray through the
// brick's 4x4x4 voxels (foliage_voxel.frag).
//
// GWS_VOXEL_SHADOW: the shadow pass's variant (draw set 1, no frame set).
//
// Placement data (binding 2, 4th vec4): {bone (uint bits), has bone,
// first word of the brick's record in binding 4 (uint bits), level}.
#ifdef GWS_VOXEL_SHADOW
#define DSET 1
#else
#define DSET 2
#endif

layout(location = 0) in vec3 inPosition;   // the unit cube, 0..1
struct GpuInstance {
    vec4 r0, r1, r2;   // the model matrix's first three rows
    vec4 info;
};
layout(std430, set = DSET, binding = 0) readonly buffer Instances { GpuInstance ginst[]; };
layout(std430, set = DSET, binding = 1) readonly buffer Visible   { uint vis[]; };
layout(std430, set = DSET, binding = 2) readonly buffer Placements { vec4 place[]; };   // 3 rows + {bone, has bone, -, -} each
#define GWS_BEND_SET DSET
#include "foliage_bend.glsl"

layout(push_constant) uniform PC { mat4 viewProj; mat4 local; } pc;

layout(location = 0) out vec3 vBrick;              // this point, in voxels (0..4)
layout(location = 1) out vec4 vClip;               // its clip position
layout(location = 2) flat out vec4 vEye;           // the eye in voxels (w 1), or the view direction (w 0)
layout(location = 3) flat out vec4 vClipK;         // the eye's clip position, or the direction's
layout(location = 4) flat out uvec2 vRecord;       // first word of the brick's record, level
layout(location = 5) flat out vec3 vN0;            // voxel space -> world, for normals
layout(location = 6) flat out vec3 vN1;
layout(location = 7) flat out vec3 vN2;
layout(location = 8) flat out uint vFade;   // LOD fade code (gpu_instances_cull.comp)

// The eye of a projection: the point (or, orthographic, the direction) that
// clip x, y and w all vanish on -- the null vector of those three rows.
vec4 projection_eye(mat4 m) {
    const vec4 a = vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
    const vec4 b = vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
    const vec4 c = vec4(m[0][3], m[1][3], m[2][3], m[3][3]);
    return vec4( determinant(mat3(a.yzw, b.yzw, c.yzw)),
                -determinant(mat3(a.xzw, b.xzw, c.xzw)),
                 determinant(mat3(a.xyw, b.xyw, c.xyw)),
                -determinant(mat3(a.xyz, b.xyz, c.xyz)));
}

void main() {
    const uint base = floatBitsToUint(pc.local[0][3]);
    const uint rep  = floatBitsToUint(pc.local[1][3]);
    const uint poff = floatBitsToUint(pc.local[2][3]);
    const uint slot = rep > 0u ? uint(gl_InstanceIndex) / rep : uint(gl_InstanceIndex);
    const uint vv = vis[base + slot];
    vFade = vv >> 24;
    const GpuInstance gi = ginst[vv & 0xFFFFFFu];
    const mat4 inst_model = transpose(mat4(gi.r0, gi.r1, gi.r2, vec4(0.0, 0.0, 0.0, 1.0)));
    const uint p = (floatBitsToUint(gi.info.w) + poff + (rep > 0u ? uint(gl_InstanceIndex) % rep : 0u)) * 4u;
    mat4 placed = transpose(mat4(place[p], place[p + 1u], place[p + 2u], vec4(0.0, 0.0, 0.0, 1.0)));
    const vec4 data = place[p + 3u];
    // The brick moves with its bone: its centre's bend, as a whole.
    if (data.y > 0.5) {
        const vec3 c = (placed * vec4(0.5, 0.5, 0.5, 1.0)).xyz;
        placed[3].xyz += bone_bend(c, floatBitsToUint(data.x), inst_model) - c;
    }
    // Voxel space (0..4 across the brick) -> world.
    const mat4 m = inst_model * placed * mat4(vec4(0.25, 0, 0, 0), vec4(0, 0.25, 0, 0), vec4(0, 0, 0.25, 0), vec4(0, 0, 0, 1));
    const vec4 wp = m * vec4(inPosition * 4.0, 1.0);
    gl_Position = pc.viewProj * wp;

    vBrick = inPosition * 4.0;
    vClip = gl_Position;
    vec4 e = projection_eye(pc.viewProj);
    const mat4 mi = inverse(m);
    if (abs(e.w) > 1e-6 * max(max(abs(e.x), abs(e.y)), abs(e.z))) {
        vEye = vec4((mi * vec4(e.xyz / e.w, 1.0)).xyz, 1.0);
        vClipK = pc.viewProj * vec4(e.xyz / e.w, 1.0);
    } else {
        // Orthographic: the direction, pointed away from the viewer. Clip z grows
        // along it in the shadow map, and falls in the camera's depth (depth.glsl).
        vec3 d = e.xyz;
#ifdef GWS_VOXEL_SHADOW
        const float away = 1.0;
#else
        const float away = -1.0;
#endif
        if (dot(vec3(pc.viewProj[0][2], pc.viewProj[1][2], pc.viewProj[2][2]), d) * away < 0.0) d = -d;
        vEye = vec4(mat3(mi) * d, 0.0);
        vClipK = pc.viewProj * vec4(d, 0.0);
    }
    vRecord = uvec2(floatBitsToUint(data.z), uint(data.w + 0.5));
    // Normals: the inverse transpose of voxel space -> world (a uniform scale
    // and a turn, so the plain matrix does, renormalised).
    vN0 = m[0].xyz; vN1 = m[1].xyz; vN2 = m[2].xyz;
}
