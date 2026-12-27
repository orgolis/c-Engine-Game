#version 450
#extension GL_GOOGLE_include_directive : require
#include "pbr_brdf.glsl"   // pbr_pack_surface: the surface target's layout
#include "normal_target.glsl"
// Terrain splat-blend G-buffer fragment stage — full per-layer PBR.
//
// WHAT CHANGED AND WHY. This shader used to reuse the standard 6-binding
// material descriptor layout, reinterpreting its five sampler slots as
// [splatmap, layer0..3 ALBEDO]. That capped a terrain layer at one colour
// texture and a tiling number, with roughness hardcoded at 0.95 and metallic at
// 0 for every square metre of every terrain — so wet rock, dry sand and packed
// mud were all the same material with different pictures painted on them, and no
// terrain could ever have surface relief.
//
// Terrain now has its OWN descriptor set layout (14 bindings) because there is
// no way to fit four layers × three maps into five samplers. It is a separate
// layout rather than a widened shared one: the shared layout is used by the
// scene pipeline, the transparent pass and the shadow caster, and growing it
// would make every ordinary material carry eight unused sampler descriptors.
//
//   binding 0  TerrainMaterialUBO — per-layer tiling / tint / PBR factors
//   binding 1  splat map, RGBA per-texel weights for layers 0..3, at terrain UV
//   binding 2..5   layer 0..3 ALBEDO   (sRGB)
//   binding 6..9   layer 0..3 NORMAL   (linear, tangent space)
//   binding 10..13 layer 0..3 METAL/ROUGH (linear; glTF packing, G=rough B=metal)
//
// Every map is sampled at inUV * tiling[layer] with a REPEAT sampler, so a layer
// tiles seamlessly and independently of the others.
//
// The four weights are normalised, so the blend is energy-preserving even when
// the painted weights do not sum to 1 — a partially painted terrain must not
// darken.
layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec3 inTangent;
layout(location = 4) in vec3 inBitangent;

layout(set = 0, binding = 0) uniform FrameUBO {
    vec4 cameraPos;
    vec4 wind;
    vec4 misc;        // y: how much finer a texture is read than the pixels ask for (gbuffer_scene.frag)
} frame;

layout(set = 1, binding = 0) uniform TerrainMaterialUBO {
    // Per-layer UV tiling: how many times layer i repeats across the terrain.
    vec4 tiling[2];      // [0] = L0..L3, [1] = L4..L7 (0.9.23)
    // Per-layer base colour, multiplying that layer's albedo texture.
    vec4 tint[8];
    // Per-layer (metallic, roughness, normal_scale, occlusion). Packed as vec4s
    // rather than four float[4] arrays because std140 pads a float array to a
    // 16-byte stride anyway — this way the padding is at least readable.
    vec4 mrno[8];
    vec4 triplanar;   // x=on, y=sharpness, z=terrain world size, w=tiling variation (0.9.4)
    vec4 overlay;     // editing overlay (0.9.23): x=bits (1 slope, 2 height lines), y=line spacing m, z=red slope degrees
} mat;

layout(set = 1, binding = 1)  uniform sampler2D splatMap;
layout(set = 1, binding = 2)  uniform sampler2D albedo0;
layout(set = 1, binding = 3)  uniform sampler2D albedo1;
layout(set = 1, binding = 4)  uniform sampler2D albedo2;
layout(set = 1, binding = 5)  uniform sampler2D albedo3;
layout(set = 1, binding = 6)  uniform sampler2D normal0;
layout(set = 1, binding = 7)  uniform sampler2D normal1;
layout(set = 1, binding = 8)  uniform sampler2D normal2;
layout(set = 1, binding = 9)  uniform sampler2D normal3;
layout(set = 1, binding = 10) uniform sampler2D mr0;
layout(set = 1, binding = 11) uniform sampler2D mr1;
layout(set = 1, binding = 12) uniform sampler2D mr2;
layout(set = 1, binding = 13) uniform sampler2D mr3;
layout(set = 1, binding = 14) uniform sampler2D splatMap2;   // layers 4-7 (0.9.23)
layout(set = 1, binding = 15) uniform sampler2D albedo4;
layout(set = 1, binding = 16) uniform sampler2D albedo5;
layout(set = 1, binding = 17) uniform sampler2D albedo6;
layout(set = 1, binding = 18) uniform sampler2D albedo7;
layout(set = 1, binding = 19) uniform sampler2D normal4;
layout(set = 1, binding = 20) uniform sampler2D normal5;
layout(set = 1, binding = 21) uniform sampler2D normal6;
layout(set = 1, binding = 22) uniform sampler2D normal7;
layout(set = 1, binding = 23) uniform sampler2D mr4;
layout(set = 1, binding = 24) uniform sampler2D mr5;
layout(set = 1, binding = 25) uniform sampler2D mr6;
layout(set = 1, binding = 26) uniform sampler2D mr7;

layout(location = 0) out vec4 outNormalRoughness;
layout(location = 1) out vec4 outAlbedoMetallic;
layout(location = 2) out vec4 outMaterial;
layout(location = 3) out vec4 outSurface;   // ground: a standard surface, reflectance 0.5

// Blend weights for the three world-axis projections. Squared-and-normalised
// off the surface normal, raised to `sharpness`: higher keeps each projection
// dominant over more of the surface and narrows the cross-fade, which hides the
// blend seam on hard edges at the cost of a harder transition on gentle ones.
vec3 triWeights(vec3 n, float sharpness) {
    vec3 w = pow(abs(n), vec3(sharpness));
    return w / max(w.x + w.y + w.z, 1e-5);
}

// One texture, sampled down all three axes and blended. `freq` is repeats per
// world unit, so the result is independent of how the mesh happens to be
// UV-mapped -- which is the entire point.
vec4 triSample(sampler2D t, vec3 wpos, vec3 w, float freq) {
    return texture(t, wpos.zy * freq, frame.misc.y) * w.x
         + texture(t, wpos.xz * freq, frame.misc.y) * w.y
         + texture(t, wpos.xy * freq, frame.misc.y) * w.z;
}

// ---- Breaking up the repeat (0.9.4) -----------------------------------------
// A ground texture repeated every few metres reads, from any height, as a grid of
// the same square. Over the ground, by a slow noise, each texture is looked up at
// one of eight random shifts -- two at a time, blended where the noise passes from
// one to the next (Quilez's technique 3) -- so neighbouring regions show different
// parts of it and the period goes. The shift is in whole-tile units of the layer's
// own UV, the same for its colour, normal and roughness.
float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
vec2 hash22(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.xx + p3.yz) * p3.zy);
}
float vnoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash12(i), hash12(i + vec2(1, 0)), u.x), mix(hash12(i + vec2(0, 1)), hash12(i + vec2(1, 1)), u.x), u.y);
}
vec2  g_shift1, g_shift2;   // this pixel's two shifts
float g_shift_mix;          // and how far it is from the first to the second
float g_far;                // how much of a coarser look in the distance

// A layer's map, its repeat broken up. The gradients are the unshifted UV's: a
// shift is a constant, and the seam between two shifts must not pick a mip.
vec4 untiled(sampler2D t, vec2 uv, vec2 dx, vec2 dy) {
    // Two looks only where the noise passes between shifts (about 40% of the ground).
    if (g_shift_mix >= 1.0) return textureGrad(t, uv + g_shift2, dx, dy);
    vec4 a = textureGrad(t, uv + g_shift1, dx, dy);
    if (g_shift_mix <= 0.0) return a;
    return mix(a, textureGrad(t, uv + g_shift2, dx, dy), g_shift_mix);
}
// Colour: also mixed in the distance with a look four times coarser, which hides
// what repeat is left where many tiles fit on the screen.
vec3 untiled_colour(sampler2D t, vec2 uv, vec2 dx, vec2 dy) {
    vec3 c = untiled(t, uv, dx, dy).rgb;
    if (g_far <= 0.0) return c;
    return mix(c, textureGrad(t, uv * 0.25 + g_shift1 * 0.37, dx * 0.25, dy * 0.25).rgb, g_far);
}

void main() {
    // Triplanar state, resolved once. `on` is a uniform branch: every fragment
    // of a terrain agrees, so the whole wave takes one side and the untaken
    // path costs nothing.
    const bool  tri_on    = mat.triplanar.x > 0.5;
    const float tri_sharp = max(mat.triplanar.y, 1.0);
    const float tri_world = max(mat.triplanar.z, 1e-3);
    vec3  tri_w = tri_on ? triWeights(normalize(inNormal), tri_sharp) : vec3(0.0);

    // Eight layers (0.9.23): splatMap holds 0-3, splatMap2 4-7 (black when unused).
    vec4 w = texture(splatMap, inUV), w2 = texture(splatMap2, inUV);
    float sum = w.r + w.g + w.b + w.a + w2.r + w2.g + w2.b + w2.a;
    // Default to layer 0 where nothing was painted, so fresh terrain shows a
    // base coat instead of going black.
    if (sum < 1e-4) { w = vec4(1.0, 0.0, 0.0, 0.0); w2 = vec4(0.0); sum = 1.0; }
    w /= sum; w2 /= sum;
    float wt[8] = float[8](w.r, w.g, w.b, w.a, w2.r, w2.g, w2.b, w2.a);

    // Gradients taken here, outside any branch: textureGrad inside the untiling uses them.
    const float finer = exp2(frame.misc.y);
    vec2 uv[8], dxs[8], dys[8];
    for (int i = 0; i < 8; ++i) {
        uv[i]  = inUV * mat.tiling[i >> 2][i & 3];
        dxs[i] = dFdx(uv[i]) * finer;
        dys[i] = dFdy(uv[i]) * finer;
    }

    // The repeat's break-up: regions of some 20 m over the ground (by world position,
    // so every layer breaks in the same places), eight shifts.
    const float variation = clamp(mat.triplanar.w, 0.0, 1.0);
    g_shift1 = vec2(0.0); g_shift2 = vec2(0.0); g_shift_mix = 0.0; g_far = 0.0;
    if (variation > 0.0) {
        float k = vnoise(inWorldPos.xz / 21.0) * 8.0;
        float i = floor(k);
        g_shift1 = hash22(vec2(i, 3.7)) * 7.0;
        g_shift2 = hash22(vec2(i + 1.0, 3.7)) * 7.0;
        g_shift_mix = smoothstep(0.3, 0.7, fract(k)) * step(0.001, variation);
        float dist = length(dFdx(inWorldPos)) + length(dFdy(inWorldPos));   // metres per pixel
        g_far = variation * 0.5 * smoothstep(0.03, 0.15, dist);
    }

    // ---- Albedo: each layer's texture times its tint, weighted -------------
    // Tiling is "repeats across the terrain"; triplanar needs repeats per world
    // unit, so the two differ by the terrain's size rather than by a second set
    // of authored numbers that could drift apart.

    // Only the layers painted here are looked up (0.9.4): most ground shows one or two
    // of the four, and each costs up to seven fetches with its repeat broken up. The
    // gradients were taken above, outside these branches.
    const float kUsed = 1e-3;
    vec3 a[8]; vec3 n[8]; vec4 s[8];
    for (int i = 0; i < 8; ++i) { a[i] = vec3(0.0); n[i] = vec3(0.0, 0.0, 1.0); s[i] = vec4(0.0); }
    if (wt[0] > kUsed) {
        float fq = mat.tiling[0][0] / tri_world;
        a[0] = tri_on ? triSample(albedo0, inWorldPos, tri_w, fq).rgb : untiled_colour(albedo0, uv[0], dxs[0], dys[0]);
        n[0] = (tri_on ? triSample(normal0, inWorldPos, tri_w, fq).xyz : untiled(normal0, uv[0], dxs[0], dys[0]).xyz) * 2.0 - 1.0;
        s[0] = untiled(mr0, uv[0], dxs[0], dys[0]);
    }
    if (wt[1] > kUsed) {
        float fq = mat.tiling[0][1] / tri_world;
        a[1] = tri_on ? triSample(albedo1, inWorldPos, tri_w, fq).rgb : untiled_colour(albedo1, uv[1], dxs[1], dys[1]);
        n[1] = (tri_on ? triSample(normal1, inWorldPos, tri_w, fq).xyz : untiled(normal1, uv[1], dxs[1], dys[1]).xyz) * 2.0 - 1.0;
        s[1] = untiled(mr1, uv[1], dxs[1], dys[1]);
    }
    if (wt[2] > kUsed) {
        float fq = mat.tiling[0][2] / tri_world;
        a[2] = tri_on ? triSample(albedo2, inWorldPos, tri_w, fq).rgb : untiled_colour(albedo2, uv[2], dxs[2], dys[2]);
        n[2] = (tri_on ? triSample(normal2, inWorldPos, tri_w, fq).xyz : untiled(normal2, uv[2], dxs[2], dys[2]).xyz) * 2.0 - 1.0;
        s[2] = untiled(mr2, uv[2], dxs[2], dys[2]);
    }
    if (wt[3] > kUsed) {
        float fq = mat.tiling[0][3] / tri_world;
        a[3] = tri_on ? triSample(albedo3, inWorldPos, tri_w, fq).rgb : untiled_colour(albedo3, uv[3], dxs[3], dys[3]);
        n[3] = (tri_on ? triSample(normal3, inWorldPos, tri_w, fq).xyz : untiled(normal3, uv[3], dxs[3], dys[3]).xyz) * 2.0 - 1.0;
        s[3] = untiled(mr3, uv[3], dxs[3], dys[3]);
    }
    if (wt[4] > kUsed) {
        float fq = mat.tiling[1][0] / tri_world;
        a[4] = tri_on ? triSample(albedo4, inWorldPos, tri_w, fq).rgb : untiled_colour(albedo4, uv[4], dxs[4], dys[4]);
        n[4] = (tri_on ? triSample(normal4, inWorldPos, tri_w, fq).xyz : untiled(normal4, uv[4], dxs[4], dys[4]).xyz) * 2.0 - 1.0;
        s[4] = untiled(mr4, uv[4], dxs[4], dys[4]);
    }
    if (wt[5] > kUsed) {
        float fq = mat.tiling[1][1] / tri_world;
        a[5] = tri_on ? triSample(albedo5, inWorldPos, tri_w, fq).rgb : untiled_colour(albedo5, uv[5], dxs[5], dys[5]);
        n[5] = (tri_on ? triSample(normal5, inWorldPos, tri_w, fq).xyz : untiled(normal5, uv[5], dxs[5], dys[5]).xyz) * 2.0 - 1.0;
        s[5] = untiled(mr5, uv[5], dxs[5], dys[5]);
    }
    if (wt[6] > kUsed) {
        float fq = mat.tiling[1][2] / tri_world;
        a[6] = tri_on ? triSample(albedo6, inWorldPos, tri_w, fq).rgb : untiled_colour(albedo6, uv[6], dxs[6], dys[6]);
        n[6] = (tri_on ? triSample(normal6, inWorldPos, tri_w, fq).xyz : untiled(normal6, uv[6], dxs[6], dys[6]).xyz) * 2.0 - 1.0;
        s[6] = untiled(mr6, uv[6], dxs[6], dys[6]);
    }
    if (wt[7] > kUsed) {
        float fq = mat.tiling[1][3] / tri_world;
        a[7] = tri_on ? triSample(albedo7, inWorldPos, tri_w, fq).rgb : untiled_colour(albedo7, uv[7], dxs[7], dys[7]);
        n[7] = (tri_on ? triSample(normal7, inWorldPos, tri_w, fq).xyz : untiled(normal7, uv[7], dxs[7], dys[7]).xyz) * 2.0 - 1.0;
        s[7] = untiled(mr7, uv[7], dxs[7], dys[7]);
    }

    vec3 albedo = vec3(0.0);
    for (int i = 0; i < 8; ++i) albedo += a[i] * mat.tint[i].rgb * wt[i];
    // And a slow change of brightness and warmth over the ground, at two scales:
    // patches of drier and lusher, lighter and darker, as real ground has.
    if (variation > 0.0) {
        float m = 0.6 * vnoise(inWorldPos.xz / 47.0 + 11.0) + 0.4 * vnoise(inWorldPos.xz / 9.0 + 5.0);
        albedo *= mix(vec3(1.0), vec3(0.8, 0.82, 0.86) + vec3(0.4, 0.36, 0.28) * m, variation);
    }

    // ---- Normals: unpack each layer, scale, blend in TANGENT space ---------
    // Blending tangent-space normals before the TBN transform (rather than
    // transforming each and blending world-space normals) is both cheaper and
    // better behaved: the weights already sum to 1, so the blend stays inside
    // the tangent hemisphere and normalising at the end is enough.
    //
    // An unbound slot holds the engine's flat-blue default, which unpacks to
    // (0,0,1) — the identity. That is what makes "no normal map on this layer"
    // cost nothing and change nothing, rather than needing a shader branch.
    //
    // Under triplanar the three projections each carry their own tangent frame,
    // and blending them as if they shared one is an APPROXIMATION -- the cheap
    // "UDN"-style blend. It is wrong in principle and close enough in practice
    // on terrain, where normal maps carry surface detail rather than large
    // directional features. Stated plainly because the alternative costs three
    // TBN reconstructions per layer, and the stretch it would fix is invisible
    // next to the stretch triplanar removes.
    vec3 nts = vec3(0.0);
    for (int i = 0; i < 8; ++i) { n[i].xy *= mat.mrno[i].z; nts += n[i] * wt[i]; }
    // A fully cancelled blend (opposed normals at equal weight) would leave a
    // zero vector; normalize() of zero is undefined and shows up as black
    // speckle. Fall back to the geometric normal instead.
    nts = (dot(nts, nts) < 1e-8) ? vec3(0.0, 0.0, 1.0) : normalize(nts);

    mat3 TBN = mat3(normalize(inTangent), normalize(inBitangent), normalize(inNormal));
    vec3 N = normalize(TBN * nts);

    // ---- Metal / rough: texture channel times the layer's factor ----------
    // glTF packing, matching gbuffer_scene.frag so a material behaves the same
    // on terrain as on a mesh: GREEN is roughness, BLUE is metallic. An unbound
    // slot holds the shared white default, so the factor passes through alone.
    float roughness = 0.0, metallic = 0.0, ao = 0.0;
    for (int i = 0; i < 8; ++i) {
        roughness += s[i].g * mat.mrno[i].y * wt[i];
        metallic  += s[i].b * mat.mrno[i].x * wt[i];
        ao        += mat.mrno[i].w * wt[i];
    }

    roughness = clamp(roughness, 0.04, 1.0);
    metallic  = clamp(metallic, 0.0, 1.0);
    ao        = clamp(ao, 0.0, 1.0);

    // Editing overlay (0.9.23): how steep the ground is, and lines of equal
    // height, so a sculptor can read the shape without the lighting.
    int ov = int(mat.overlay.x + 0.5);
    if (ov != 0) {
        if ((ov & 1) != 0) {
            float deg = degrees(acos(clamp(normalize(inNormal).y, 0.0, 1.0)));
            float red = max(mat.overlay.z, 1.0);
            vec3 ramp = deg < red * 0.5 ? mix(vec3(0.15, 0.75, 0.2), vec3(0.95, 0.85, 0.15), deg / (red * 0.5))
                                        : mix(vec3(0.95, 0.85, 0.15), vec3(0.9, 0.15, 0.1), clamp((deg - red * 0.5) / (red * 0.5), 0.0, 1.0));
            albedo = mix(albedo, ramp, 0.55);
        }
        if ((ov & 2) != 0) {
            float sp = max(mat.overlay.y, 0.05);
            float y  = inWorldPos.y / sp;
            float fw = max(fwidth(y), 1e-4);
            float d  = abs(fract(y + 0.5) - 0.5) / fw;               // pixels from the nearest line
            float major = abs(fract(y / 5.0 + 0.5) - 0.5) * 5.0 / fw;
            float line = max(1.0 - smoothstep(0.5, 1.5, d), 1.0 - smoothstep(1.0, 2.2, major));
            albedo = mix(albedo, vec3(0.03), line * 0.75);
        }
    }

    outNormalRoughness = pack_surface(N, roughness);
    outAlbedoMetallic  = vec4(albedo, metallic);
    // Terrain has no emissive channel — a glowing terrain layer is not a thing
    // anyone has asked for, and the four spare UBO floats it would cost are
    // better spent on occlusion, which every terrain material has.
    outMaterial        = vec4(0.0, 0.0, 0.0, ao);
    outSurface         = pbr_pack_surface(PBR_MODEL_STANDARD, 0.5, 0.0, 0.0, vec3(0.0), 0.0);
}
