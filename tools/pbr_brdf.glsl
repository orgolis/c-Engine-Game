// ============================================================================
// pbr_brdf.glsl -- the engine's surface model (0.9.2), one copy for every pass.
// ============================================================================
//
// Included by lighting_pass.frag, transparent_pass.frag, the reflection passes
// (ssr.comp, ssr_rt.comp) and the caustics (0.9.3), so a surface is lit the same way whichever
// pass draws it. Mirrored line for line in engine/renderer/include/pbr_brdf.h,
// which tools/pbr_check integrates numerically (white furnace, energy,
// reciprocity): change one, change the other.
//
// The model (the glTF / Filament family):
//   specular  GGX distribution, height-correlated Smith visibility, Schlick
//             Fresnel; multiple scattering compensated from the DFG table, so a
//             rough metal does not lose a third of its light
//   diffuse   Lambert, weighted by what the specular lobe does not reflect
//   F0        metals: their base colour; dielectrics: 0.16 * reflectance^2
//             (reflectance 0.5 = F0 0.04, an IOR of 1.5)
//   F90       1, except below an F0 of 0.02 -- which no real material has: a
//             lower reflectance means the specular is occluded (grass, leaves:
//             cards whose normals lean up for even light would otherwise turn
//             to mirrors at grazing angles), and the grazing reflection fades
//             with it: F90 = saturate(50 F0)
//   clearcoat a second GGX lobe on top (F0 0.04, its own roughness), the layer
//             under it darkened by what the coat reflects   [model 1]
//   sheen     a Charlie lobe of its own colour (cloth, velvet), the layer under
//             it scaled by what the sheen takes             [model 2]
//
// Roughness is perceptual (the material's); alpha = roughness^2, clamped so a
// mirror's highlight stays finite.
//
// The DFG table (ibl_brdf_lut.comp) indexed by (NoV, roughness):
//   x, y  the split-sum scale and bias: E_spec = F0 * x + F90 * y
//   z     the sheen lobe's directional albedo (colour 1) at that roughness

#ifndef PBR_BRDF_GLSL
#define PBR_BRDF_GLSL

const float PBR_PI = 3.14159265359;
const float PBR_MIN_ALPHA = 0.002;

// ---- the lobes ------------------------------------------------------------------------------
float pbr_D_GGX(float NoH, float a) {
    float a2 = a * a;
    float f = (NoH * a2 - NoH) * NoH + 1.0;
    return a2 / (PBR_PI * f * f + 1e-7);
}
// Height-correlated Smith visibility: G / (4 NoV NoL).
float pbr_V_SmithGGXCorrelated(float NoV, float NoL, float a) {
    float a2 = a * a;
    float gv = NoL * sqrt(NoV * NoV * (1.0 - a2) + a2);
    float gl = NoV * sqrt(NoL * NoL * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-6);
}
vec3 pbr_F_Schlick(vec3 F0, float F90, float u) {
    float f = pow(1.0 - clamp(u, 0.0, 1.0), 5.0);
    return F0 + (vec3(F90) - F0) * f;
}
float pbr_F_Schlick1(float F0, float F90, float u) {
    float f = pow(1.0 - clamp(u, 0.0, 1.0), 5.0);
    return F0 + (F90 - F0) * f;
}
// Clearcoat visibility (Kelemen).
float pbr_V_Kelemen(float LoH) { return 0.25 / max(LoH * LoH, 1e-4); }
// Sheen: the Charlie distribution (Estevez & Kulla) and Neubelt's visibility.
float pbr_D_Charlie(float a, float NoH) {
    float inv = 1.0 / a;
    float sin2 = max(1.0 - NoH * NoH, 0.0078125);
    return (2.0 + inv) * pow(sin2, inv * 0.5) / (2.0 * PBR_PI);
}
float pbr_V_Neubelt(float NoV, float NoL) {
    return clamp(1.0 / (4.0 * (NoL + NoV - NoL * NoV) + 1e-6), 0.0, 1.0);
}

// ---- a surface -------------------------------------------------------------------------------
const uint PBR_MODEL_STANDARD  = 0u;
const uint PBR_MODEL_CLEARCOAT = 1u;
const uint PBR_MODEL_SHEEN     = 2u;

struct PbrSurface {
    vec3  N;
    vec3  albedo;
    float metallic;
    float roughness;           // perceptual
    float reflectance;         // dielectric F0 = 0.16 * reflectance^2
    uint  model;
    float clearcoat;           // model 1
    float clearcoat_roughness;
    vec3  sheen_color;         // model 2
    float sheen_roughness;
};

float pbr_alpha(float perceptual) { return max(perceptual * perceptual, PBR_MIN_ALPHA); }
vec3  pbr_f0(PbrSurface s) { return mix(vec3(0.16 * s.reflectance * s.reflectance), s.albedo, s.metallic); }
vec3  pbr_diffuse_color(PbrSurface s) { return s.albedo * (1.0 - s.metallic); }
float pbr_f90(vec3 F0) { return clamp(50.0 * dot(F0, vec3(0.33)), 0.0, 1.0); }
// Multiple scattering: the single-scatter lobe reflects E = x + y of the light (F0 = 1);
// the rest is put back in proportion to F0 (Fdez-Aguera 2019).
vec3  pbr_energy_comp(vec3 F0, vec2 dfg) { return 1.0 + F0 * (1.0 / max(dfg.x + dfg.y, 1e-4) - 1.0); }

// ---- the G-buffer's surface target (RGBA8) --------------------------------------------------
// a: the model in its low 2 bits; its high 6 bits the reflectance (standard,
// clearcoat) or the sheen roughness (sheen, whose reflectance is the default 0.5).
// rgb: clearcoat (strength, roughness, -) or sheen (colour).
vec4 pbr_pack_surface(uint model, float reflectance, float clearcoat, float clearcoat_roughness,
                      vec3 sheen_color, float sheen_roughness) {
    float hi = model == PBR_MODEL_SHEEN ? sheen_roughness : reflectance;
    uint bits = (uint(round(clamp(hi, 0.0, 1.0) * 63.0)) << 2) | (model & 3u);
    vec3 rgb = model == PBR_MODEL_CLEARCOAT ? vec3(clearcoat, clearcoat_roughness, 0.0)
             : model == PBR_MODEL_SHEEN     ? sheen_color : vec3(0.0);
    return vec4(clamp(rgb, 0.0, 1.0), float(bits) / 255.0);
}
void pbr_unpack_surface(vec4 t, inout PbrSurface s) {
    uint bits = uint(round(clamp(t.a, 0.0, 1.0) * 255.0));
    s.model = bits & 3u;
    float hi = float(bits >> 2) / 63.0;
    s.reflectance = 0.5;
    s.clearcoat = 0.0; s.clearcoat_roughness = 0.0;
    s.sheen_color = vec3(0.0); s.sheen_roughness = 0.0;
    if (s.model == PBR_MODEL_SHEEN) {
        s.sheen_color = t.rgb;
        s.sheen_roughness = hi;
    } else {
        s.reflectance = hi;
        if (s.model == PBR_MODEL_CLEARCOAT) { s.clearcoat = t.r; s.clearcoat_roughness = t.g; }
    }
}

// ---- direct light ---------------------------------------------------------------------------
// The same response split into what passes into the surface (diffuse, sheen's darkening of it)
// and what its interface reflects (the specular lobe, the clearcoat) -- a transparent surface
// fades the first with its opacity, never the second (glass reflects fully).
void pbr_direct_split(PbrSurface s, vec3 V, vec3 L, vec2 dfg, float sheen_E, out vec3 diffuse, out vec3 specular) {
    diffuse = vec3(0.0);
    specular = vec3(0.0);
    vec3  N = s.N;
    vec3  H = normalize(V + L);
    float NoV = max(dot(N, V), 1e-4);
    float NoL = clamp(dot(N, L), 0.0, 1.0);
    if (NoL <= 0.0) return;
    float NoH = clamp(dot(N, H), 0.0, 1.0);
    float LoH = clamp(dot(L, H), 0.0, 1.0);
    float a   = pbr_alpha(s.roughness);
    vec3  F0  = pbr_f0(s);
    float F90 = pbr_f90(F0);
    vec3  F   = pbr_F_Schlick(F0, F90, LoH);
    specular = pbr_D_GGX(NoH, a) * pbr_V_SmithGGXCorrelated(NoV, NoL, a) * F * pbr_energy_comp(F0, dfg);
    diffuse  = pbr_diffuse_color(s) * (vec3(1.0) - (F0 * dfg.x + vec3(F90 * dfg.y))) / PBR_PI;
    if (s.model == PBR_MODEL_CLEARCOAT && s.clearcoat > 0.0) {
        float ac = pbr_alpha(s.clearcoat_roughness);
        float Fc = pbr_F_Schlick1(0.04, 1.0, LoH) * s.clearcoat;
        diffuse  *= 1.0 - Fc;
        specular  = specular * (1.0 - Fc) + vec3(pbr_D_GGX(NoH, ac) * pbr_V_Kelemen(LoH) * Fc);
    } else if (s.model == PBR_MODEL_SHEEN) {
        float as = max(s.sheen_roughness * s.sheen_roughness, 0.0004);
        float scale = 1.0 - max(s.sheen_color.r, max(s.sheen_color.g, s.sheen_color.b)) * sheen_E;
        diffuse  = diffuse * scale + s.sheen_color * pbr_D_Charlie(as, NoH) * pbr_V_Neubelt(NoV, NoL);
        specular *= scale;
    }
    diffuse  *= NoL;
    specular *= NoL;
}

// The surface's response to light arriving along L (unit, towards the light), already times
// NoL: multiply by the light's radiance. `dfg` is the table at (NoV, roughness), `sheen_E` the
// table's z at (NoV, sheen roughness) (0 unless the model is sheen).
vec3 pbr_direct(PbrSurface s, vec3 V, vec3 L, vec2 dfg, float sheen_E) {
    vec3  N = s.N;
    vec3  H = normalize(V + L);
    float NoV = max(dot(N, V), 1e-4);
    float NoL = clamp(dot(N, L), 0.0, 1.0);
    if (NoL <= 0.0) return vec3(0.0);
    float NoH = clamp(dot(N, H), 0.0, 1.0);
    float LoH = clamp(dot(L, H), 0.0, 1.0);
    float a   = pbr_alpha(s.roughness);
    vec3  F0  = pbr_f0(s);
    float F90 = pbr_f90(F0);
    vec3  F   = pbr_F_Schlick(F0, F90, LoH);
    vec3  Fr  = pbr_D_GGX(NoH, a) * pbr_V_SmithGGXCorrelated(NoV, NoL, a) * F * pbr_energy_comp(F0, dfg);
    // The diffuse layer gets what the specular lobe does not reflect as a whole (its
    // directional albedo at NoV), as in the image light: per-direction (1 - F) would
    // create light at grazing angles.
    vec3  Fd  = pbr_diffuse_color(s) * (vec3(1.0) - (F0 * dfg.x + vec3(F90 * dfg.y))) / PBR_PI;
    vec3  color = Fd + Fr;
    if (s.model == PBR_MODEL_CLEARCOAT && s.clearcoat > 0.0) {
        float ac = pbr_alpha(s.clearcoat_roughness);
        float Fc = pbr_F_Schlick1(0.04, 1.0, LoH) * s.clearcoat;
        float Frc = pbr_D_GGX(NoH, ac) * pbr_V_Kelemen(LoH) * Fc;
        color = color * (1.0 - Fc) + vec3(Frc);
    } else if (s.model == PBR_MODEL_SHEEN) {
        float as = max(s.sheen_roughness * s.sheen_roughness, 0.0004);
        vec3  Frs = s.sheen_color * pbr_D_Charlie(as, NoH) * pbr_V_Neubelt(NoV, NoL);
        float scale = 1.0 - max(s.sheen_color.r, max(s.sheen_color.g, s.sheen_color.b)) * sheen_E;
        color = color * scale + Frs;
    }
    return color * NoL;
}

// Micro-shadowing (Chan 2018): a material's own occlusion (its AO map, a grass clump's
// 0.55) also hides it from a lamp or the sun where the light comes in low -- the self-
// shadowing a shadow map is too coarse to see. 1 for an unoccluded material, whatever NoL.
float pbr_microshadow(float NoL, float ao) {
    return clamp(abs(NoL) + 2.0 * ao * ao - 1.0, 0.0, 1.0);
}

// ---- image-based light ----------------------------------------------------------------------
// Specular occlusion from ambient occlusion (Lagarde & de Rousiers 2014): a crease that hides
// the sky from diffuse light hides it from reflections too -- a little less, the rougher.
float pbr_specular_occlusion(float NoV, float ao, float roughness) {
    float a = pbr_alpha(roughness);
    return clamp(pow(NoV + ao, exp2(-16.0 * a - 1.0)) - 1.0 + ao, 0.0, 1.0);
}
// A reflection that points into the surface (a normal map bent past the geometry) sees no sky.
float pbr_horizon(vec3 R, vec3 N) {
    float h = clamp(1.0 + 1.1 * dot(R, N), 0.0, 1.0);
    return h * h;
}

// What a surface reflects of its surroundings. `irradiance` is the diffuse light arriving at
// N; `spec_env` the prefiltered radiance along R at the surface's roughness; `coat_env` along
// R at the clearcoat's roughness (model 1); `sheen_env` along R at the sheen roughness (model
// 2). `dfg` the table at (NoV, roughness); `sheen_dfg_z` the table's z at the sheen roughness.
// Returns diffuse in .diffuse and specular in .specular, separately: a reflection pass that
// finds a sharper reflection on screen swaps it in for `spec_env` (see pbr_specular_weight).
struct PbrAmbient { vec3 diffuse; vec3 specular; };

// The weight the prefiltered specular radiance gets (F0 x + F90 y, multiple scattering, the
// clearcoat's darkening of the base): a reflection pass multiplies its own radiance by this.
vec3 pbr_specular_weight(PbrSurface s, float NoV, vec2 dfg) {
    vec3 F0 = pbr_f0(s);
    vec3 w = (F0 * dfg.x + vec3(pbr_f90(F0) * dfg.y)) * pbr_energy_comp(F0, dfg);
    if (s.model == PBR_MODEL_CLEARCOAT && s.clearcoat > 0.0) {
        float Fc = pbr_F_Schlick1(0.04, 1.0, NoV) * s.clearcoat;
        w *= 1.0 - Fc;
    }
    return w;
}

PbrAmbient pbr_ambient(PbrSurface s, vec3 V, vec3 irradiance, vec3 spec_env, vec3 coat_env, vec3 sheen_env,
                       vec2 dfg, float sheen_dfg_z, float ao) {
    vec3  N   = s.N;
    float NoV = max(dot(N, V), 1e-4);
    vec3  R   = reflect(-V, N);
    vec3  F0  = pbr_f0(s);
    float so  = pbr_specular_occlusion(NoV, ao, s.roughness) * pbr_horizon(R, N);
    vec3  E   = F0 * dfg.x + vec3(pbr_f90(F0) * dfg.y);         // what the specular lobe reflects
    PbrAmbient o;
    o.diffuse  = irradiance * pbr_diffuse_color(s) * (vec3(1.0) - E) * ao;
    o.specular = spec_env * pbr_specular_weight(s, NoV, dfg) * so;
    if (s.model == PBR_MODEL_CLEARCOAT && s.clearcoat > 0.0) {
        float Fc = pbr_F_Schlick1(0.04, 1.0, NoV) * s.clearcoat;
        o.diffuse *= 1.0 - Fc;
        o.specular += coat_env * Fc * so;
    } else if (s.model == PBR_MODEL_SHEEN) {
        float scale = 1.0 - max(s.sheen_color.r, max(s.sheen_color.g, s.sheen_color.b)) * sheen_dfg_z;
        o.diffuse  *= scale;
        o.specular *= scale;
        o.specular += sheen_env * s.sheen_color * sheen_dfg_z * ao;
    }
    return o;
}

// ---- the reflection passes ----------------------------------------------------------------------
// A sharper reflection found for a surface (`hit`: what a screen-space or ray-traced ray saw
// along R) swapped in for the prefiltered radiance the lighting pass used: returns what to ADD
// to the lit image (negative where the hit is darker than the sky it replaces). `spec_env` and
// `coat_env` are the prefiltered radiance the lighting pass sampled; `ibl_weight` its image-
// light strength; `confidence` how sure the pass is of its hit (screen edges, roughness).
vec3 pbr_reflection_swap(PbrSurface s, vec3 V, vec3 hit, vec3 spec_env, vec3 coat_env, vec2 dfg,
                         float ao, float ibl_weight, float confidence) {
    float NoV = max(dot(s.N, V), 1e-4);
    vec3  R   = reflect(-V, s.N);
    float so  = pbr_specular_occlusion(NoV, ao, s.roughness) * pbr_horizon(R, s.N);
    vec3  add = pbr_specular_weight(s, NoV, dfg) * so * (hit - ibl_weight * spec_env);
    if (s.model == PBR_MODEL_CLEARCOAT && s.clearcoat > 0.0) {
        float Fc = pbr_F_Schlick1(0.04, 1.0, NoV) * s.clearcoat;
        add += Fc * so * (hit - ibl_weight * coat_env);
    }
    return add * confidence;
}
// The roughness a reflection pass judges a surface by: a clearcoat's when it has one (a
// mirror-like coat over a rough base still reflects sharply).
float pbr_reflection_roughness(PbrSurface s) {
    return s.model == PBR_MODEL_CLEARCOAT && s.clearcoat > 0.0 ? min(s.roughness, s.clearcoat_roughness) : s.roughness;
}

// ---- light THROUGH the surface (0.9.3) ---------------------------------------------------------
// A transmissive dielectric (glass, water, a gem) refracts what is behind it; in sunlight the
// same interface throws caustics. The transparent pass and the caustics pass both use these.
//
// Its IOR is the one its reflectance gives: F0 = ((ior - 1) / (ior + 1))^2 = 0.16 r^2, so
// ior = (1 + 0.4 r) / (1 - 0.4 r) -- reflectance 0.5 is glass's 1.5, 0.35 water's ~1.33.
float pbr_ior(float reflectance) {
    float f = 0.4 * clamp(reflectance, 0.0, 1.0);
    return (1.0 + f) / max(1.0 - f, 1e-3);
}
// Dispersion (KHR_materials_dispersion): the IOR per colour channel, red bent least.
vec3 pbr_dispersion_iors(float ior, float dispersion) {
    float half_spread = (ior - 1.0) * 0.025 * dispersion;
    return vec3(ior - half_spread, ior, ior + half_spread);
}
// The exact (unpolarised) Fresnel of a dielectric interface: `cos_i` the cosine on the side
// the light arrives from, `eta` = n(from) / n(to). 1 past the critical angle (total internal
// reflection: nothing gets through).
float pbr_F_dielectric(float cos_i, float eta) {
    cos_i = clamp(cos_i, 0.0, 1.0);
    float sin2_t = eta * eta * (1.0 - cos_i * cos_i);
    if (sin2_t >= 1.0) return 1.0;
    float cos_t = sqrt(1.0 - sin2_t);
    float rs = (eta * cos_i - cos_t) / (eta * cos_i + cos_t);
    float rp = (cos_i - eta * cos_t) / (cos_i + eta * cos_t);
    return 0.5 * (rs * rs + rp * rp);
}
// Beer-Lambert: white light that turns `color` after `distance` metres inside, after `path`.
// Distance 0: no absorption.
vec3 pbr_volume_transmittance(vec3 color, float distance, float path) {
    if (distance <= 0.0) return vec3(1.0);
    return pow(max(color, vec3(1e-4)), vec3(max(path, 0.0) / distance));
}
// What a transmissive surface lets through, as a weight on the light behind it (KHR
// transmission): what its interface does not reflect (the split sum's E), tinted by its base
// colour; metals let nothing through. The base layer is mix(diffuse, this * behind, t).
vec3 pbr_transmission_weight(PbrSurface s, vec2 dfg) {
    vec3 F0 = pbr_f0(s);
    vec3 E  = F0 * dfg.x + vec3(pbr_f90(F0) * dfg.y);
    return (vec3(1.0) - E) * s.albedo * (1.0 - s.metallic);
}
// Where an eye ray leaves a transmissive object (KHR_materials_volume): bent into the surface by
// Snell's law, it travels `thickness` (world units) inside. A thin-walled surface (thickness 0)
// bends it back on the way out: it leaves where it entered. V points to the eye.
vec3 pbr_transmission_ray(vec3 N, vec3 V, float ior, float thickness) {
    vec3 r = refract(-V, N, 1.0 / max(ior, 1.0));
    if (dot(r, r) < 1e-8) return vec3(0.0);
    return normalize(r) * thickness;
}

#endif // PBR_BRDF_GLSL
