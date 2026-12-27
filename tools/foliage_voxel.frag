#version 450
#extension GL_GOOGLE_include_directive : require
// Far trees as voxel bricks (0.9.15, foliage plan 3b): the fragment stage.
//
// The box of one brick (foliage_voxel.vert) is rasterised; here the view ray
// walks its 4x4x4 voxels front to back (a DDA). Each filled voxel stops the
// ray with its opacity (side and top, mixed by how upright the ray runs;
// raised to the length the ray spends in it), tested against a threshold
// fixed per voxel. The engine has no TAA to average per-pixel noise, so the
// noise lives on the tree, not the screen: holes and normals move with it
// instead of crawling as the camera turns (0.9.16). A ray that passes
// everything is discarded. The hit writes its own depth, never
// nearer than the box face (said in its layout, which keeps early depth rejection).
//
// Brick record (binding 4, from the brick's placement): mask low, mask high,
// then one packed voxel per set bit (foliage_voxels.h):
//   bits 0..11 octahedral normal 6+6, 12..18 side opacity, 19..25 top
//   opacity, 26..28 leaf share, 29..31 normal spread.
// Colour: the leaf material's colour (its texture's average) and, for bark,
// the material's sheen colour (the voxel material carries it there).
//
// GWS_VOXEL_SHADOW: depth only (the shadow pass).
#ifdef GWS_VOXEL_SHADOW
#define DSET 1
#else
#define DSET 2
#endif

layout(location = 0) in vec3 vBrick;
layout(location = 1) in vec4 vClip;
layout(location = 2) flat in vec4 vEye;
layout(location = 3) flat in vec4 vClipK;
layout(location = 4) flat in uvec2 vRecord;
layout(location = 5) flat in vec3 vN0;
layout(location = 6) flat in vec3 vN1;
layout(location = 7) flat in vec3 vN2;
layout(location = 8) flat in uint vFade;   // LOD fade (gpu_instances_cull.comp)

layout(std430, set = DSET, binding = 4) readonly buffer Bricks { uint rec[]; };

#ifdef GWS_VOXEL_SHADOW
layout(depth_greater) out float gl_FragDepth;
#else
layout(depth_less) out float gl_FragDepth;   // the camera's depth: nearer is greater (depth.glsl)
#endif

#ifndef GWS_VOXEL_SHADOW
#include "pbr_brdf.glsl"
#include "normal_target.glsl"
layout(set = 1, binding = 0) uniform MaterialUBO {
    vec4  base_color_factor;
    float metallic_factor;
    float roughness_factor;
    float occlusion_strength;
    float normal_scale;
    vec4  emissive_factor;
    vec4  uv_transform;
    vec4  detail;
    vec4  parallax;
    vec4  pbr;
    vec4  sheen;   // rgb: the bark colour, for voxels
} mat;
layout(set = 1, binding = 1) uniform sampler2D albedoMap;

layout(location = 0) out vec4 outNormalRoughness;
layout(location = 1) out vec4 outAlbedoMetallic;
layout(location = 2) out vec4 outMaterial;
layout(location = 3) out vec4 outSurface;
#endif

float ign(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }
uint hash(uint x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}
float rnd(uint x) { return float(hash(x) >> 8) * (1.0 / 16777216.0); }

vec3 oct_normal(uint v) {
    vec2 o = vec2(float(v & 63u), float((v >> 6) & 63u)) / 63.0 * 2.0 - 1.0;
    vec3 n = vec3(o, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(o.x >= 0.0 ? 1.0 : -1.0, o.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

void main() {
    // The ray, in voxels: from the eye (or along the view direction) through this point.
    const vec3 dir = vEye.w > 0.5 ? vBrick - vEye.xyz : vEye.xyz;
    const vec3 inv = 1.0 / mix(dir, vec3(1e-7), equal(dir, vec3(0.0)));
    const vec3 t0 = (vec3(0.0) - vBrick) * inv, t1 = (vec3(4.0) - vBrick) * inv;
    const vec3 tn = min(t0, t1), tf = max(t0, t1);
    const float t_in = max(max(tn.x, tn.y), tn.z);
    const float t_out = min(min(tf.x, tf.y), tf.z);
    // Only the face the ray enters by draws (the box is drawn without culling):
    // its fragment sits at the entry, t 0; a far face's entry lies behind it.
    // With the eye inside the box (t -1 is the eye) the far face draws, from the eye.
    const float t_eye = vEye.w > 0.5 ? -1.0 : -1e30;
    const bool inside = t_in < t_eye;
    if ((t_in < -1e-3 && !inside) || t_out <= 0.0) discard;
    const float t_start = inside ? t_eye : max(t_in, 0.0);

    if (vFade != 0u) {   // LOD fade: the same dither as gbuffer_scene.frag
        const float ft = float(vFade & 127u) / 127.0;
        if (((vFade & 128u) != 0u) != (ign(gl_FragCoord.xy) < ft)) discard;
    }
    const uint first = vRecord.x;
    const uvec2 mask = uvec2(rec[first], rec[first + 1u]);
    if (mask == uvec2(0u)) discard;

    vec3 p = vBrick + dir * (t_start + 1e-4);
    ivec3 cell = clamp(ivec3(floor(p)), ivec3(0), ivec3(3));
    const ivec3 stp = ivec3(sign(dir));
    const vec3 delta = abs(inv);
    vec3 next = (vec3(cell) + max(vec3(stp), vec3(0.0)) - vBrick) * inv;
    next = mix(next, vec3(1e30), equal(stp, ivec3(0)));
    const float len = length(dir);
    const float up = len > 0.0 ? abs(dir.y) / len : 0.0;
    float t = t_start;
    uint hit_v = 0u;
    float hit_t = -1.0;
    for (int i = 0; i < 12; ++i) {
        const uint bit = uint(cell.x + cell.y * 4 + cell.z * 16);
        const float t_next = min(min(next.x, next.y), next.z);
        const uint word = bit < 32u ? mask.x : mask.y;
        if (((word >> (bit & 31u)) & 1u) != 0u) {
            // Its voxel: the set bits below it count to its slot.
            const uint below = bit < 32u ? bitCount(mask.x & ((1u << bit) - 1u))
                                         : bitCount(mask.x) + bitCount(mask.y & ((1u << (bit - 32u)) - 1u));
            const uint v = rec[first + 2u + below];
            const float side = float((v >> 12) & 127u) / 127.0, top = float((v >> 19) & 127u) / 127.0;
            const float o = mix(side, top, up * up);
            // Opacity is for one voxel's thickness; the ray's stretch in it scales that.
            const float through = (min(t_next, t_out) - t) * len;
            const float a = 1.0 - pow(max(1.0 - o, 1e-4), max(through, 0.0));
            // One threshold per voxel, fixed on the tree: a voxel is never wider
            // than a pixel where it draws, so this reads as crisp coverage, not
            // noise, and it moves with the canopy.
            // Thresholds spread evenly over the brick (golden-ratio steps by bit,
            // offset per brick), not hashed: holes scatter evenly instead of
            // clumping, which read as a fragmented crown (0.9.17).
            // Bark voxels are skipped: the stem is drawn as a mesh beside the
            // bricks, because a trunk thinner than its voxel broke into dots
            // up the stem (0.9.17).
            const bool bark = ((v >> 26) & 7u) < 4u;
            if (!bark && fract(float(bit) * 0.618034 + rnd(first)) < a) {
                hit_v = v;
                hit_t = t + 0.5 * (min(t_next, t_out) - t);
                break;
            }
        }
        if (t_next >= t_out) break;
        t = t_next;
        if (next.x <= next.y && next.x <= next.z) { cell.x += stp.x; next.x += delta.x; }
        else if (next.y <= next.z)                 { cell.y += stp.y; next.y += delta.y; }
        else                                        { cell.z += stp.z; next.z += delta.z; }
        if (any(lessThan(cell, ivec3(0))) || any(greaterThan(cell, ivec3(3)))) break;
    }
    if (hit_t < 0.0) discard;

    // Depth: the clip position moves along the ray as the voxel position does.
    const vec4 clip_d = vEye.w > 0.5 ? vClip - vClipK : vClipK;
    const vec4 clip_at = vClip + clip_d * max(hit_t, 0.0);   // never nearer than the face
    gl_FragDepth = clamp(clip_at.z / clip_at.w, 0.0, 1.0);

#ifndef GWS_VOXEL_SHADOW
    // Normal: the voxel's mean. Scattering it by the spread read as grain.
    vec3 n = oct_normal(hit_v);
    vec3 nw = normalize(mat3(vN0, vN1, vN2) * n / vec3(dot(vN0, vN0), dot(vN1, vN1), dot(vN2, vN2)));
    // Face the viewer, as two-sided leaves do.
    const vec3 dw = mat3(vN0, vN1, vN2) * dir;
    if (dot(nw, dw) > 0.0) nw = -nw;
    const float leaf = float((hit_v >> 26) & 7u) / 7.0;
    // The leaf texture's colour where it is leaf: a 4x4 grid weighted by alpha
    // (the top mip alone mixes in the cut-out background).
    vec4 acc = vec4(0.0);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            const vec4 c = textureLod(albedoMap, (vec2(x, y) + 0.5) * 0.25, 3.0);
            acc += vec4(c.rgb * c.a, c.a);
        }
    const vec3 leaf_c = mat.base_color_factor.rgb * (acc.a > 1e-3 ? acc.rgb / acc.a : textureLod(albedoMap, vec2(0.5), 16.0).rgb);
    const vec3 albedo = mix(mat.sheen.rgb, leaf_c, leaf);
    outNormalRoughness = pack_surface(nw, clamp(mat.roughness_factor, 0.04, 1.0));
    outAlbedoMetallic = vec4(albedo, 0.0);
    outMaterial = vec4(0.0, 0.0, 0.0, 1.0);
    outSurface = pbr_pack_surface(PBR_MODEL_STANDARD, mat.pbr.x, 0.0, 0.0, vec3(0.0), 0.0);
#endif
}
