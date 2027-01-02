#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
#include "depth.glsl"
// The surface model (0.9.2): the same lobes as the deferred lighting pass.
#include "pbr_brdf.glsl"
// Accumulation pass for Weighted-Blended Order-Independent Transparency
// (McGuire-Bavoil 2013). Two outputs:
//   location 0 = accum (RGBA16F) : sum of weight * alpha * [rgb, 1]
//   location 1 = reveal (R16F)   : product of (1 - alpha) terms
// Both blended additively / multiplicatively respectively. Composite pass
// resolves them onto HDR.
//
// A transmissive material (0.9.3: glass, liquids, gems) looks through itself:
// it samples a copy of the lit scene where its refracted eye ray leaves it,
// absorbed along the way (Beer-Lambert), blurred by its roughness, split per
// colour by its dispersion -- and covers the pixel, since what it shows IS the
// scene behind it.

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) in vec3 inTangent;
layout(location = 4) in vec3 inBitangent;
layout(location = 6) in vec4 inColor;   // the corners' colours, linear
layout(location = 5) flat in float inScale;   // the object's scale: thickness is in its units

layout(set = 0, binding = 0) uniform LightEnv {
    vec4 ambient_color;       // rgb = color, w = intensity (legacy ambient)
    vec4 camera_position;     // xyz = camera world pos, w = light count (uint bit-cast in float)
    vec4 ibl_params;          // x = prefilter max mip (0 disables IBL), y = intensity; under water, with the eye in it: z = its surface, w = 1 / clarity
    mat4 view_proj;           // 0.9.3: the camera's, to project where a refracted ray leaves
    mat4 inv_view_proj;       // and back: the scene behind, from its depth
    vec4 screen;              // xy = render size, z = the scene copy's mips (0: no copy)
} env;
layout(set = 0, binding = 1) uniform sampler2DArray shadowMap;
layout(set = 0, binding = 2) uniform sampler2D      lampShadowMap;
#define LIGHTS_SET 0
#define LIGHTS_BINDING 3
#include "light_list.glsl"
#define SUN_MAPS light_list.sun
#define SUN_SHADOW_MAP shadowMap
#include "sun_shadow.glsl"
#define LAMP_SHADOW_MAP lampShadowMap
#include "lamp_shadow.glsl"

// IBL bindings — same data as the deferred lighting pass uses. Baked once
// at startup by VulkanEnvironmentMap. Skipped at runtime if ibl_params.x
// (the prefilter mip count) is 0, which preserves the legacy constant-
// ambient path for scenes that don't ship an env map.
layout(set = 0, binding = 4) uniform samplerCube iblIrradiance;
layout(set = 0, binding = 5) uniform samplerCube iblPrefilter;
layout(set = 0, binding = 6) uniform sampler2D   iblBrdfLut;
// 0.9.3: the lit scene behind the transparent surfaces (a mip-mapped copy taken
// before this pass) and its depth.
layout(set = 0, binding = 7) uniform sampler2D   sceneColor;
layout(set = 0, binding = 8) uniform sampler2D   sceneDepth;
// The backs of transmissive volumes (transmission_back.frag): outward normal, eye distance.
layout(set = 0, binding = 9) uniform sampler2D   backFaces;
// The volumetric fog (froxel_integrate.comp): in-scatter + transmittance up to each depth.
layout(set = 0, binding = 10) uniform sampler3D  froxelFog;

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
    vec4  sheen;    // rgb sheen colour, w 1: the surface has two sides
    vec4  transmission; // 0.9.3: x transmission, y thickness (object units), z attenuation distance, w dispersion
    vec4  attenuation;  // rgb attenuation colour, w caustics mode
} mat;
layout(set = 1, binding = 1) uniform sampler2D albedoMap;
layout(set = 1, binding = 2) uniform sampler2D normalMap;
layout(set = 1, binding = 3) uniform sampler2D mrMap;
layout(set = 1, binding = 4) uniform sampler2D aoMap;
layout(set = 1, binding = 5) uniform sampler2D emissiveMap;

layout(location = 0) out vec4 outAccum;
layout(location = 1) out float outReveal;

float directionalShadow(vec3 wp, vec3 n, Light L) {
    if (L.castsShadow == 0u) return 1.0;
    float sm = L.shadowMapIndex == 0u ? 1.0 : sun_on_surface(wp, n, normalize(-L.direction.xyz), 1.0);
    // As the lighting pass (0.9.5): the player's shadow distance fades it out.
    float reach = L.colorRadius.w;
    if (reach > 0.0)
        sm = mix(sm, 1.0, smoothstep(reach * 0.85, reach, length(wp - env.camera_position.xyz)));
    return sm;
}
// Under water, with the eye in it: what the water above `wp` leaves of the light (as caustics.glsl).
vec3 through_water(vec3 wp, float path) {
    return env.ibl_params.w > 0.0 ? exp(-vec3(1.25, 0.85, 0.7) * 0.5 * path * max(env.ibl_params.z - wp.y, 0.0) * env.ibl_params.w) : vec3(1.0);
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
        if (L.position.w == 3.0) {
            // An area light as a point in its middle: its size, how much of it shows, the distance.
            vec3  face  = cross(L.direction.xyz, L.attenuation.xyz);
            float size  = 4.0 * length(face);
            float shows = dot(-lightDir, normalize(face + vec3(0.0, 1e-9, 0.0)));
            float range = L.colorRadius.w;
            float fade  = range > 0.0 ? clamp(1.0 - (dist / range) * (dist / range), 0.0, 1.0) : 1.0;
            atten = size * (L.attenuation.w > 0.5 ? abs(shows) : max(shows, 0.0)) / (dist * dist + size) * fade * fade;
        } else {
            atten = light_window(dist, L.colorRadius.w) * light_cone(L, lightDir) /
                    max(L.attenuation.x + L.attenuation.y * dist + L.attenuation.z * dist * dist, 1e-4);
        }
    }
    vec3 rad = L.colorRadius.xyz * L.direction.w * atten;
    if (L.position.w == 0.0) rad *= through_water(wp, 1.0 / sqrt(1.0 - 0.5625 * (1.0 - lightDir.y * lightDir.y)));
    if (dot(srf.N, lightDir) <= 0.0 || all(equal(rad, vec3(0.0)))) return;
    float sh = (L.position.w == 0.0) ? directionalShadow(wp, srf.N, L) : lamp_on_surface(L, wp, srf.N, 1.0);
    sh *= pbr_microshadow(dot(srf.N, lightDir), material_ao);
    vec3 d, sp;
    pbr_direct_split(srf, V, lightDir, dfg, sheenE, d, sp);
    diffuse  += d * rad * sh;
    specular += sp * rad * sh;
}

// The screen position of a world point (false behind the eye).
bool project_uv(vec3 p, out vec2 uv) {
    vec4 clip = env.view_proj * vec4(p, 1.0);
    if (clip.w <= 1e-4) return false;
    uv = clip.xy / clip.w * 0.5 + 0.5;
    return all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0)));
}

// The scene seen through a transmissive surface along one IOR.
//
// Thin-walled (thickness 0): straight through -- a pane bends light back on its way out.
// A volume: the eye ray refracts in here, crosses the object to its back (where the
// back-face pre-pass says, with its normal; the material's thickness and a slab's
// parallel back where there is none), refracts out -- or, past the critical angle,
// reflects back in and is taken to leave that way -- and goes on to the scene behind,
// as far as the scene's depth straight behind says. A ray that lands on something IN
// FRONT of the surface (a hand before a glass) would show it inside the glass, so it
// falls back to looking straight through.
vec3 refracted_scene(vec3 N, vec3 V, float ior, float thickness, float lod) {
    vec2 here = gl_FragCoord.xy / env.screen.xy;
    vec2 uv = here;
    if (thickness > 0.0) {
        vec3  cam = env.camera_position.xyz;
        float front_d = length(inWorldPos - cam);
        vec3  t1 = refract(-V, N, 1.0 / ior);
        vec4  back = seen(backFaces, here);
        float d = back.a > front_d ? back.a - front_d : thickness;
        vec3  P2 = inWorldPos + t1 * d;
        vec3  N2 = -N;                                  // a slab: its back parallel to its front
        vec2  uv2;
        if (back.a > front_d && project_uv(P2, uv2)) {
            vec4 b2 = seen(backFaces, uv2);
            if (b2.a > front_d) {                       // the back face where the ray meets it
                P2 = cam + normalize(P2 - cam) * b2.a;
                N2 = normalize(b2.rgb);
            }
        }
        vec3 t2 = refract(t1, -N2, ior);
        if (dot(t2, t2) < 1e-6) t2 = reflect(t1, -N2);  // total internal reflection
        // The scene straight behind the surface: how far beyond the object it lies.
        float sd = seen(sceneDepth, here).r;
        float scene_d = front_d + 2.0 * thickness + 4.0;
        if (!depth_is_sky(sd)) {
            vec4 h = env.inv_view_proj * vec4(here * 2.0 - 1.0, sd, 1.0);
            scene_d = length(h.xyz / h.w - cam);
        }
        vec3 Pb = P2 + normalize(t2) * max(scene_d - length(P2 - cam), 0.05);
        vec2 u;
        if (project_uv(Pb, u) && seen(sceneDepth, u).r <= gl_FragCoord.z) uv = u;   // not a thing in front of it
    }
    return seen_blurred(sceneColor, uv, lod).rgb;
}

void main() {
    g_share = share_of(env.screen.xy, textureSize(sceneDepth, 0));
    // Same UV transform the G-buffer uses. A cutout material with a UV
    // transform would otherwise be alpha-tested at untransformed coordinates
    // here, so its shadow would be cut in a different shape than the object.
    vec2 uv = inUV * mat.uv_transform.xy + mat.uv_transform.zw;
    vec4 base = texture(albedoMap, uv) * mat.base_color_factor * inColor;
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

    // A transmissive object with a volume is seen through its FRONT: its back faces
    // would refract the scene a second time (this pass draws both sides).
    float transmission = clamp(mat.transmission.x, 0.0, 1.0) * (1.0 - metallic);
    float thickness = max(mat.transmission.y, 0.0) * inScale;
    if (transmission > 0.0 && thickness > 0.0 && dot(normalize(inNormal), V) < 0.0) discard;
    // A surface with two sides (this pass draws both): its back is lit as the side it is.
    if (mat.sheen.w > 0.5 && dot(normalize(inNormal), V) < 0.0) N = -N;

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
    LightsAt at = lights_at(inWorldPos);
    for (uint i; next_light(at, i); )
        evaluateLight(light_list.lights[i], srf, V, inWorldPos, dfg, sheenE, ao, diffuse, specular);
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
    vec3 sky_left = through_water(inWorldPos, 0.5);
    amb_diffuse *= sky_left;
    amb_specular *= sky_left;

    // Light through the surface (0.9.3): the scene behind it, refracted, absorbed,
    // blurred by roughness (on the IOR's scale: a surface of IOR 1 does not blur),
    // split per colour by dispersion. It replaces the diffuse in proportion to the
    // transmission, and the surface then covers its pixel -- it shows what is behind.
    vec3 base_layer = diffuse + amb_diffuse;
    vec3 through_part = vec3(0.0);   // the share of the result that is the scene behind
    if (transmission > 0.0 && env.screen.z > 0.0) {
        float ior = pbr_ior(mat.pbr.x);
        float lod = log2(max(env.screen.x, env.screen.y)) * roughness * clamp(ior * 2.0 - 2.0, 0.0, 1.0);
        lod = min(lod, env.screen.z - 1.0);
        vec3 behind;
        if (mat.transmission.w > 0.0 && thickness > 0.0) {
            vec3 iors = pbr_dispersion_iors(ior, mat.transmission.w);
            behind = vec3(refracted_scene(N, V, iors.r, thickness, lod).r,
                          refracted_scene(N, V, iors.g, thickness, lod).g,
                          refracted_scene(N, V, iors.b, thickness, lod).b);
        } else {
            behind = refracted_scene(N, V, ior, thickness, lod);
        }
        vec3 absorbed = pbr_volume_transmittance(mat.attenuation.rgb, mat.transmission.z, thickness);
        vec3 through = behind * absorbed * pbr_transmission_weight(srf, dfg);
        base_layer = mix(base_layer, through, transmission);
        through_part = through * transmission;
    }

    // A transparent surface fades what passes into it with its opacity, never what its
    // interface reflects: glass reflects fully. Its coverage grows by what it reflects,
    // so what is behind it dims by that much (a window at a grazing angle is a mirror).
    // A transmissive surface already carries what is behind it, so it covers its pixel
    // by its transmission too.
    float alpha = clamp(base.a + (1.0 - base.a) * (env.screen.z > 0.0 ? transmission : 0.0), 0.0, 1.0);
    vec3  E = pbr_f0(srf) * dfg.x + vec3(dfg.y);
    float covered = clamp(alpha + (1.0 - alpha) * dot(E, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
    vec3  premult = (base_layer + emis) * alpha + specular + amb_specular;
    // The fog in front of the surface (0.9.3): the froxel volume at its distance. What it
    // shows of the scene behind already went through that fog (the copy was taken after
    // it); the rest -- its colour, its reflection, its glow -- is dimmed by it, and the
    // fog's own light lies over the part of the pixel it covers.
    if (env.screen.w > 0.0) {
        float dist = clamp(length(inWorldPos - env.camera_position.xyz), 0.5, env.screen.w);
        float wz   = log(dist / 0.5) / log(env.screen.w / 0.5);
        vec4  fog  = texture(froxelFog, vec3(gl_FragCoord.xy / env.screen.xy, wz));
        vec3  seen_through = through_part * alpha;
        premult = (premult - seen_through) * fog.a + seen_through
                + fog.rgb * max(covered - transmission * alpha * (env.screen.z > 0.0 ? 1.0 : 0.0), 0.0);
    }
    // Bavoil's depth-weight: emphasises near fragments, de-emphasises far.
    // The classic weight function, of a depth that grows with distance from 0
    // (twice the near plane) to 1:
    //   w = clamp(0.03 / (1e-5 + (depth)^4), 1e-2, 3e3)
    // Tweaked here to use a softer power for stability at large depths.
    float depth = max(1.0 - 2.0 * gl_FragCoord.z, 0.0);
    float weight = clamp(0.03 / (1e-5 + pow(depth, 4.0)), 1e-2, 3e3);

    outAccum  = vec4(premult, covered) * weight;
    outReveal = covered;
}
