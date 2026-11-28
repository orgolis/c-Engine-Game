#version 450
#extension GL_GOOGLE_include_directive : require
// The surface model (0.9.2): the same lobes as the deferred lighting pass.
#include "pbr_brdf.glsl"
// Accumulation pass for Weighted-Blended Order-Independent Transparency
// (McGuire-Bavoil 2013). Two outputs:
//   location 0 = accum (RGBA16F) : sum of weight * alpha * [rgb, 1]
//   location 1 = reveal (R16F)   : product of (1 - alpha) terms
// Both blended additively / multiplicatively respectively. Composite pass
// resolves them onto HDR.

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec3 inTangent;
layout(location = 4) in vec3 inBitangent;

layout(set = 0, binding = 0) uniform LightEnv {
    vec4 ambient_color;       // rgb = color, w = intensity (legacy ambient)
    vec4 camera_position;     // xyz = camera world pos, w = light count (uint bit-cast in float)
    vec4 ibl_params;          // x = prefilter max mip (0 disables IBL), y = intensity, zw = pad
} env;
layout(set = 0, binding = 1) uniform sampler2DArray shadowMap;
layout(set = 0, binding = 2) uniform samplerCube    pointShadowMap;
struct Light {
    vec4 position;
    vec4 direction;
    vec4 colorRadius;
    vec4 attenuation;
    mat4 shadowMatrix;
    uint shadowMapIndex;
    uint castsShadow;
    uint _pad0;
    uint _pad1;
};
layout(set = 0, binding = 3) readonly buffer LightBuffer { Light lights[]; } lightBuffer;

// IBL bindings — same data as the deferred lighting pass uses. Baked once
// at startup by VulkanEnvironmentMap. Skipped at runtime if ibl_params.x
// (the prefilter mip count) is 0, which preserves the legacy constant-
// ambient path for scenes that don't ship an env map.
layout(set = 0, binding = 4) uniform samplerCube iblIrradiance;
layout(set = 0, binding = 5) uniform samplerCube iblPrefilter;
layout(set = 0, binding = 6) uniform sampler2D   iblBrdfLut;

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
    vec4  detail;
    vec4  parallax; // w selects multiplicative glTF emission
    vec4  pbr;      // 0.9.2: x reflectance, y clearcoat, z clearcoat roughness, w sheen roughness
    vec4  sheen;    // rgb sheen colour
} mat;
layout(set = 1, binding = 1) uniform sampler2D albedoMap;
layout(set = 1, binding = 2) uniform sampler2D normalMap;
layout(set = 1, binding = 3) uniform sampler2D mrMap;
layout(set = 1, binding = 4) uniform sampler2D aoMap;
layout(set = 1, binding = 5) uniform sampler2D emissiveMap;

layout(location = 0) out vec4 outAccum;
layout(location = 1) out float outReveal;

float PCF(sampler2DArray sm, vec3 coords, float bias) {
    float shadow = 0.0;
    vec2 texelSize = 1.0 / vec2(textureSize(sm, 0).xy);
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y) {
            float pcfDepth = texture(sm, coords + vec3(vec2(x, y) * texelSize, 0.0)).r;
            shadow += (coords.z - bias) > pcfDepth ? 0.0 : 1.0;
        }
    return shadow / 9.0;
}
float directionalShadow(vec3 wp, vec3 n, Light L) {
    if (L.castsShadow == 0u) return 1.0;
    vec4 ls = L.shadowMatrix * vec4(wp, 1.0);
    vec3 p  = ls.xyz / max(ls.w, 1e-4);
    p.xy = p.xy * 0.5 + 0.5;
    if (p.z > 1.0) return 1.0;
    float bias = max(0.05 * (1.0 - dot(n, -L.direction.xyz)), 0.005);
    return PCF(shadowMap, vec3(p.xy, float(L.shadowMapIndex)), bias);
}
float pointShadow(vec3 wp, Light L) {
    if (L.castsShadow == 0u) return 1.0;
    vec3 ftl = wp - L.position.xyz;
    float closest = texture(pointShadowMap, ftl).r * L.colorRadius.w;
    return length(ftl) - 0.005 > closest ? 0.0 : 1.0;
}
// One light on the surface, split: what passes into it and what its interface reflects.
void evaluateLight(Light L, PbrSurface srf, vec3 V, vec3 wp, vec2 dfg, float sheenE, float material_ao,
                   inout vec3 diffuse, inout vec3 specular) {
    vec3 lightDir; float dist = 1.0; float atten = 1.0;
    if (L.position.w == 0.0) {
        lightDir = normalize(-L.direction.xyz);
    } else {
        vec3 tl = L.position.xyz - wp;
        dist = length(tl);
        lightDir = tl / max(dist, 1e-4);
        atten = 1.0 / max(L.attenuation.x + L.attenuation.y * dist +
                          L.attenuation.z * dist * dist, 1e-4);
    }
    vec3 rad = L.colorRadius.xyz * L.direction.w * atten;
    if (dot(srf.N, lightDir) <= 0.0 || all(equal(rad, vec3(0.0)))) return;
    float sh = (L.position.w == 1.0) ? pointShadow(wp, L) : directionalShadow(wp, srf.N, L);
    sh *= pbr_microshadow(dot(srf.N, lightDir), material_ao);
    vec3 d, sp;
    pbr_direct_split(srf, V, lightDir, dfg, sheenE, d, sp);
    diffuse  += d * rad * sh;
    specular += sp * rad * sh;
}

void main() {
    // Same UV transform the G-buffer uses. A cutout material with a UV
    // transform would otherwise be alpha-tested at untransformed coordinates
    // here, so its shadow would be cut in a different shape than the object.
    vec2 uv = inUV * mat.uv_transform.xy + mat.uv_transform.zw;
    vec4 base = texture(albedoMap, uv) * mat.base_color_factor;
    vec3 nmap = texture(normalMap, uv).xyz * 2.0 - 1.0;
    nmap.xy *= mat.normal_scale;
    mat3 TBN = mat3(normalize(inTangent), normalize(inBitangent), normalize(inNormal));
    vec3 N = normalize(TBN * nmap);
    vec3 mr = texture(mrMap, uv).rgb;
    float roughness = clamp(mr.g * mat.roughness_factor, 0.04, 1.0);
    float metallic  = clamp(mr.b * mat.metallic_factor, 0.0,  1.0);
    float ao   = texture(aoMap, uv).r * mat.occlusion_strength;   // (the engine's multiply, as the G-buffer)
    vec3 sampledEmission = texture(emissiveMap, uv).rgb;
    vec3 emis = mat.parallax.w > 0.5 ? mat.emissive_factor.rgb * sampledEmission
                                     : mat.emissive_factor.rgb + sampledEmission;
    vec3 V = normalize(env.camera_position.xyz - inWorldPos);

    // The surface (pbr_brdf.glsl) from the material's factors.
    PbrSurface srf;
    srf.N = N;
    srf.albedo = base.rgb;
    srf.metallic = metallic;
    srf.roughness = roughness;
    srf.reflectance = mat.pbr.x;
    srf.model = mat.pbr.y > 0.0 ? PBR_MODEL_CLEARCOAT
              : (max(mat.sheen.r, max(mat.sheen.g, mat.sheen.b)) > 0.0 ? PBR_MODEL_SHEEN : PBR_MODEL_STANDARD);
    srf.clearcoat = mat.pbr.y;
    srf.clearcoat_roughness = mat.pbr.z;
    srf.sheen_color = mat.sheen.rgb;
    srf.sheen_roughness = mat.pbr.w;
    float NoV = max(dot(N, V), 1e-4);
    vec2  dfg = texture(iblBrdfLut, vec2(NoV, roughness)).xy;
    float sheenE = srf.model == PBR_MODEL_SHEEN ? texture(iblBrdfLut, vec2(NoV, srf.sheen_roughness)).z : 0.0;

    vec3 diffuse = vec3(0.0), specular = vec3(0.0);
    uint count = uint(env.camera_position.w);
    for (uint i = 0u; i < count; ++i)
        evaluateLight(lightBuffer.lights[i], srf, V, inWorldPos, dfg, sheenE, ao, diffuse, specular);
    // The image light: diffuse and specular apart, its occlusion on it alone.
    vec3 amb_diffuse = env.ambient_color.xyz * env.ambient_color.w * pbr_diffuse_color(srf) * ao;
    vec3 amb_specular = vec3(0.0);
    if (env.ibl_params.x > 0.0) {
        vec3 R = reflect(-V, N);
        vec3 spec_env  = textureLod(iblPrefilter, R, roughness * env.ibl_params.x).rgb;
        vec3 coat_env  = srf.model == PBR_MODEL_CLEARCOAT ? textureLod(iblPrefilter, R, srf.clearcoat_roughness * env.ibl_params.x).rgb : vec3(0.0);
        vec3 sheen_env = srf.model == PBR_MODEL_SHEEN ? textureLod(iblPrefilter, R, srf.sheen_roughness * env.ibl_params.x).rgb : vec3(0.0);
        PbrAmbient a = pbr_ambient(srf, V, texture(iblIrradiance, N).rgb, spec_env, coat_env, sheen_env, dfg, sheenE, ao);
        amb_diffuse  = mix(amb_diffuse, a.diffuse, env.ibl_params.y);
        amb_specular = a.specular * env.ibl_params.y;
    }

    // A transparent surface fades what passes into it with its opacity, never what its
    // interface reflects: glass reflects fully. Its coverage grows by what it reflects,
    // so what is behind it dims by that much (a window at a grazing angle is a mirror).
    float alpha = base.a;
    vec3  E = pbr_f0(srf) * dfg.x + vec3(dfg.y);
    float covered = clamp(alpha + (1.0 - alpha) * dot(E, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
    vec3  premult = (diffuse + amb_diffuse + emis) * alpha + specular + amb_specular;
    // Bavoil's depth-weight: emphasises near fragments, de-emphasises far.
    // gl_FragCoord.z is in NDC [0,1]. The classic weight function:
    //   w = clamp(0.03 / (1e-5 + (depth)^4), 1e-2, 3e3)
    // Tweaked here to use a softer power for stability at large depths.
    float depth = gl_FragCoord.z;
    float weight = clamp(0.03 / (1e-5 + pow(depth, 4.0)), 1e-2, 3e3);

    outAccum  = vec4(premult, covered) * weight;
    outReveal = covered;
}
