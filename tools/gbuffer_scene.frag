#version 450
#extension GL_GOOGLE_include_directive : require
#include "pbr_brdf.glsl"   // pbr_pack_surface: the surface target's layout
#include "normal_target.glsl"
layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec3 inTangent;
layout(location = 4) in vec3 inBitangent;
layout(location = 6) in vec4 inColor;   // the corners' colours, linear
layout(location = 5) flat in uint inLodFade;   // LOD fade: share handed over, bit 7 incoming

// Per-frame values, shared by every draw in the pass. Set 0 was an empty
// layout until v0.7.11; the camera position cannot live in push constants
// because the vertex block is already at Vulkan's 128-byte floor.
layout(set = 0, binding = 0) uniform FrameUBO {
    vec4 cameraPos;   // xyz = world position, w = time (seconds)
    vec4 wind;
    vec4 misc;        // y: how much finer a texture is read than the pixels ask for (0, or below when upscaling)
} frame;

layout(set = 1, binding = 0) uniform MaterialUBO {
    vec4  base_color_factor;
    float metallic_factor;
    float roughness_factor;
    float occlusion_strength;
    float normal_scale;
    vec4  emissive_factor;
    // xy = UV scale, zw = UV offset. Appended, so a shader that does not
    // declare it still reads every field above at the same offset.
    vec4  uv_transform;
    vec4  detail;   // x=tiling multiplier, y=albedo strength, z=normal strength
    vec4  parallax; // x=depth scale, 0 = disabled; y=near fade (m), 0 = never
    // 0.9.2: x = reflectance (dielectric F0 = 0.16 x^2; 0.5 = F0 0.04), y = clearcoat,
    // z = clearcoat roughness, w = sheen roughness
    vec4  pbr;
    vec4  sheen;    // rgb = sheen colour (black: no sheen)
} mat;
layout(set = 1, binding = 1) uniform sampler2D albedoMap;
layout(set = 1, binding = 2) uniform sampler2D normalMap;
layout(set = 1, binding = 3) uniform sampler2D mrMap;
layout(set = 1, binding = 4) uniform sampler2D aoMap;
layout(set = 1, binding = 5) uniform sampler2D emissiveMap;
layout(set = 1, binding = 6) uniform sampler2D detailAlbedoMap;
layout(set = 1, binding = 7) uniform sampler2D detailNormalMap;
layout(set = 1, binding = 8) uniform sampler2D heightMap;

// For materials with two sides, whose backs are drawn too: 1 turns the normal of a back
// round, 2 does it for a mirrored object, where the card takes the backs for the fronts.
// 0, everywhere else, leaves nothing of it in the pipeline.
layout(constant_id = 0) const uint kTurnBacks = 0u;

layout(location = 0) out vec4 outNormalRoughness;
layout(location = 1) out vec4 outAlbedoMetallic;
layout(location = 2) out vec4 outMaterial;
layout(location = 3) out vec4 outSurface;   // the shading model and its layer (pbr_brdf.glsl)

// Parallax occlusion mapping.
//
// A normal map fakes the LIGHTING of surface relief but not its SHAPE: the
// silhouette stays flat and nothing occludes anything. POM walks the view ray
// through the height field and returns the UV where it first goes under the
// surface, so bricks actually hide their mortar when seen at an angle.
//
// Steep-parallax march plus one interpolation step. The fixed-step march alone
// stair-steps visibly at grazing angles, and the single refinement between the
// last two samples removes almost all of it for one extra fetch.
//
// Step count scales with viewing angle: face-on needs few steps because the ray
// barely travels in UV, grazing needs many because it travels far. A fixed
// count is either wasteful head-on or stepped at the edges.
vec2 parallaxUV(vec2 uv, vec3 view_ts, float depth_scale) {
    const float kMinSteps = 8.0;
    const float kMaxSteps = 48.0;
    float steps = mix(kMaxSteps, kMinSteps, clamp(abs(view_ts.z), 0.0, 1.0));
    float step_depth = 1.0 / steps;

    // Total UV travel across the full depth range. view_ts.z is guarded: a ray
    // exactly parallel to the surface would divide by zero and throw the UV to
    // infinity, which reads as a smeared band across the object.
    vec2 max_offset = (view_ts.xy / max(abs(view_ts.z), 0.05)) * depth_scale;
    vec2 duv = max_offset * step_depth;

    // Height is stored as 1 = surface, 0 = deepest, so depth is its complement.
    vec2  cur_uv    = uv;
    float cur_depth = 1.0 - texture(heightMap, cur_uv).r;
    float ray_depth = 0.0;

    for (int i = 0; i < int(kMaxSteps); ++i) {
        if (ray_depth >= cur_depth) break;
        cur_uv    -= duv;
        cur_depth  = 1.0 - texture(heightMap, cur_uv).r;
        ray_depth += step_depth;
        if (float(i) >= steps) break;
    }

    // Interpolate between the last sample outside the surface and the first one
    // inside it, weighted by how far each missed the crossing.
    vec2  prev_uv = cur_uv + duv;
    float after   = cur_depth - ray_depth;
    float before  = (1.0 - texture(heightMap, prev_uv).r) - ray_depth + step_depth;
    float w       = after / max(after - before, 1e-5);
    return mix(cur_uv, prev_uv, clamp(w, 0.0, 1.0));
}

void main() {
    // One transform, applied once, used by every sampler below. Doing it per
    // sampler is how one map ends up untransformed and the surface looks
    // subtly wrong in a way nobody can point at.
    vec2 uv = inUV * mat.uv_transform.xy + mat.uv_transform.zw;

    // Parallax displaces the UV that EVERY later sampler uses, so it has to run
    // first. Depth 0 is an exact bypass rather than a zero-scale march: the
    // loop and its texture fetches are skipped entirely, so a material with no
    // height map pays nothing at all.
    if (mat.parallax.x > 0.0) {
        // The view ray in tangent space. Built here rather than reusing the TBN
        // below because that one is bent by the normal map, and displacing UVs
        // with a perturbed basis feeds the normal map back into itself.
        mat3 tbn_geom = mat3(normalize(inTangent), normalize(inBitangent), normalize(inNormal));
        vec3 view_ws  = normalize(frame.cameraPos.xyz - inWorldPos);
        vec3 view_ts  = normalize(transpose(tbn_geom) * view_ws);
        uv = parallaxUV(uv, view_ts, mat.parallax.x);
    }

    // Detail maps: the same surface at a much higher frequency, blended over
    // the base so close-up detail exists without authoring the base at a
    // density the whole surface cannot afford.
    //
    // NO DISTANCE FADE. Detail is meant for near surfaces and ideally fades out
    // with range, but that needs a camera position, and the G-buffer vertex
    // push block is already exactly 128 bytes -- Vulkan's guaranteed minimum --
    // so there is nowhere to put one without a per-frame descriptor set the
    // pass does not have. Mip selection carries most of it; the fade is the
    // reason set 0 will eventually exist.
    vec2 duv = uv * mat.detail.x;
    // Detail fades out with range. A detail map is a high-frequency texture; at
    // distance it is minified past the point of adding anything and only
    // contributes aliasing that mips cannot fully remove. Fading it also
    // reclaims the sampling cost where it buys nothing.
    //
    // The range is deliberately fixed rather than authored: it is a property of
    // how far the eye can resolve that frequency, not of the material, and one
    // more slider here would be one more thing to set wrong.
    const float kDetailFadeStart = 12.0;
    const float kDetailFadeEnd   = 40.0;
    float view_dist  = distance(inWorldPos, frame.cameraPos.xyz);
    float detail_fade = 1.0 - smoothstep(kDetailFadeStart, kDetailFadeEnd, view_dist);

    vec4 base = texture(albedoMap, uv, frame.misc.y) * mat.base_color_factor * inColor;
    // A mid-grey detail texel (0.5) doubles to 1.0 and is therefore neutral,
    // which is the convention detail maps are authored to. Strength 0 makes the
    // mix an exact identity, so a material without detail maps is unchanged.
    base.rgb *= mix(vec3(1.0), texture(detailAlbedoMap, duv, frame.misc.y).rgb * 2.0, mat.detail.y * detail_fade);

    // LOD fade (0.9.15): this LOD and the next split the pixels by a dither.
    if (inLodFade != 0u) {
        const float t = float(inLodFade & 127u) / 127.0;
        const float d = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        if (((inLodFade & 128u) != 0u) != (d < t)) discard;
    }
    float alpha_cutoff = mat.emissive_factor.a;
    if (alpha_cutoff > 0.0 && base.a < alpha_cutoff) discard;

    // Near fade (foliage): dissolve with an ordered dither as the camera
    // comes within mat.parallax.y metres, gone at under 45% of it. Branches at
    // head height otherwise fill the view as the player walks through them,
    // and slice through the gun held in first person.
    if (mat.parallax.y > 0.0) {
        float keep = smoothstep(mat.parallax.y * 0.45, mat.parallax.y, view_dist);
        // interleaved gradient noise: a stable screen-space threshold
        float n = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        if (keep < 1.0 && keep <= n) discard;
    }

    vec3 nmap = texture(normalMap, uv, frame.misc.y).xyz * 2.0 - 1.0;
    // Detail normal, added in TANGENT space before the TBN transform. The xy of
    // a tangent-space normal is its slope, and summing slopes is the standard
    // cheap blend -- correct enough for the small perturbations a detail map
    // carries, and it costs one add rather than a second basis.
    nmap.xy += (texture(detailNormalMap, duv, frame.misc.y).xy * 2.0 - 1.0) * (mat.detail.z * detail_fade);
    nmap.xy *= mat.normal_scale;
    mat3 TBN = mat3(normalize(inTangent), normalize(inBitangent), normalize(inNormal));
    vec3 N   = normalize(TBN * nmap);
    if (kTurnBacks != 0u && gl_FrontFacing == (kTurnBacks == 2u)) N = -N;

    vec3 mr  = texture(mrMap, uv, frame.misc.y).rgb;
    float roughness = clamp(mr.g * mat.roughness_factor, 0.04, 1.0);
    float metallic  = clamp(mr.b * mat.metallic_factor, 0.0, 1.0);

    // The engine's convention (not glTF's 1 + s * (map - 1)): the strength multiplies,
    // so a material without an AO map can still say how much sky reaches it (a grass
    // clump shading itself: 0.55).
    float ao   = texture(aoMap, uv, frame.misc.y).r * mat.occlusion_strength;
    vec3 sampledEmission = texture(emissiveMap, uv, frame.misc.y).rgb;
    vec3 emis = mat.parallax.w > 0.5 ? mat.emissive_factor.rgb * sampledEmission
                                     : mat.emissive_factor.rgb + sampledEmission;

    outNormalRoughness  = pack_surface(N, roughness);
    outAlbedoMetallic   = vec4(base.rgb, metallic);
    outMaterial         = vec4(emis, ao);
    // A clearcoat wins over a sheen when a material asks for both.
    uint model = mat.pbr.y > 0.0 ? PBR_MODEL_CLEARCOAT
               : (max(mat.sheen.r, max(mat.sheen.g, mat.sheen.b)) > 0.0 ? PBR_MODEL_SHEEN : PBR_MODEL_STANDARD);
    outSurface          = pbr_pack_surface(model, mat.pbr.x, mat.pbr.y, mat.pbr.z, mat.sheen.rgb, mat.pbr.w);
}
