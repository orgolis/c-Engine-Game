// What the caustics' maps hold (caustic_caster.frag, water_caustic.frag and caustic_back.frag
// write them, caustic_photons.comp reads them), and a photon as caustic_photons.comp hands it
// to caustic_splat.vert.
//
//   normal (RG16F)    the surface's normal on the light's side, folded (normal_target.glsl);
//                     flat water is the middle of the square, where the steps are finest
//   tint (RGBA8 sRGB) what passes through, or what a mirror reflects; a = roughness
//   absorb (RGBA16F)  rgb = absorption per metre inside; a = 0 nothing passes, else the IOR
//                     (1 to 2.4) + 4 x how: thin, a volume, a half-space
#ifndef CAUSTIC_MAPS_GLSL
#define CAUSTIC_MAPS_GLSL
#include "normal_target.glsl"

const float kThin = 0.0;        // a pane: light leaves straight on
const float kVolume = 1.0;      // light crosses to the back face
const float kHalfSpace = 2.0;   // water: on down to the bed

float passes(float how, float ior) { return 4.0 * how + ior; }

vec2 fold_normal(vec3 n) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    return n.y >= 0.0 ? n.xz : oct_fold(n.xz);
}
vec3 unfold_normal(vec2 p) {
    float y = 1.0 - abs(p.x) - abs(p.y);
    if (y < 0.0) p = oct_fold(p);
    return normalize(vec3(p.x, y, p.y));
}

/// Where a photon landed, and in the fourth number what it carries (1 = a texel of full sun: 10
/// bits a colour, finer in the dark) and on which map: 0 nowhere, 1 the sun's, 2 the screen.
uvec4 pack_photon(vec3 at, vec3 flux, uint map) {
    uvec3 f = uvec3(round(sqrt(clamp(flux, 0.0, 1.0)) * 1023.0));
    return uvec4(floatBitsToUint(at), map | f.r << 2 | f.g << 12 | f.b << 22);
}
uint photon_map(uvec4 p) { return p.w & 3u; }
vec3 photon_flux(uvec4 p) {
    vec3 f = vec3(uvec3(p.w >> 2, p.w >> 12, p.w >> 22) & 1023u) / 1023.0;
    return f * f;
}
#endif
