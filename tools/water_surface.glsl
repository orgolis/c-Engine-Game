// ============================================================================
// water_surface.glsl -- the shape of a water surface (0.9.3), one copy for the
// shaded pass (water.frag) and the caustics (water_caustic.frag), so the light
// the surface focuses onto the bed is the surface the eye sees: the swell, the
// ripples drifting along the flow, the rings where something touched the water.
//
// The includer declares, before including this:
//   uniform FrameUBO { ... vec4 cam_time; ... vec4 ripples[24]; } u;
//   push_constant WaterPC { vec4 center_sx; vec4 p0; vec4 deep_clarity;
//                           vec4 shallow_refl; vec4 river; } pc;
// ============================================================================
#ifndef WATER_SURFACE_GLSL
#define WATER_SURFACE_GLSL

float hash(vec2 p) {
    // Stable on every GPU (no large-argument sin).
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
float vnoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 w = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), w.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), w.x), w.y);
}
float ripples(vec2 p) {
    return vnoise(p) * 0.5 + vnoise(p * 2.13 + vec2(3.7, 1.9)) * 0.3 + vnoise(p * 4.71 + vec2(7.1, 5.3)) * 0.2;
}
// Wind ripples (0.9.22): a sum of directional waves, each moving at its own
// (deep-water) speed and with an exact slope. Value noise looked like blobs;
// these read as ripples. Two sets (W3.3): the longer waves run with the wind,
// the short ones are turned off it, each wavelength a little off the regular
// ladder -- one set of nearly parallel crests read as corduroy. `px`: how far
// p moves across one pixel -- a wave finer than about three pixels is faded
// out (it would only alias, into rings and bands, on far or grazing water).
//
// `shift` sizes them (W3.3): p is always world xz at one scale, and a smaller
// wave scale moves the strength up the ladder to the shorter waves. Scaling p
// instead (as before) moved the whole pattern by many wavelengths wherever the
// scale changed over the surface -- 50 m from the origin, a 1 % change is half
// a metre -- and drew rings along a river's plume in a lake.
const float kRippleBase = 0.4;   // p per metre
float ripple_shift(float wave_scale) {
    return log2((1.6 / max(wave_scale, 0.5) + 0.35) / kRippleBase) / log2(1.47);
}
// Wave i: the cosine and sine of its angle to the wind, its cycles per unit of p times 2 pi,
// its speed. They grow finer from one to the next.
const vec4 kWave[12] = vec4[12](
    vec4(0.972988, -0.230858, 5.434043, 3.283878), vec4(0.405410, -0.914135, 8.915423, 4.206264),
    vec4(0.967619, 0.252416, 13.075809, 5.094011), vec4(0.601445, 0.798915, 16.116013, 5.655283),
    vec4(0.918609, 0.395167, 27.950462, 7.447664), vec4(0.653798, 0.756669, 36.523285, 8.513546),
    vec4(0.740939, -0.671572, 60.023702, 10.914075), vec4(0.917603, 0.397498, 89.049040, 13.293525),
    vec4(0.279710, 0.960085, 113.488452, 15.007259), vec4(0.489928, -0.871763, 156.321180, 17.613046),
    vec4(0.949559, 0.313588, 294.374988, 24.169964), vec4(0.302784, 0.953059, 347.520046, 26.261255));
const float kWaveStart[12] = float[12](
    3.361623, 4.877675, 5.161845, 2.903059, 3.109379, 4.537515,
    5.982525, 6.264778, 4.249127, 5.117360, 4.456789, 1.494864);
// Two copies of the pattern at once, at p0 and p1 (ripple_layers): they are the same waves.
void ripple_normals(vec2 p0, vec2 p1, float strength, float t, float wind, float fine, float px, float shift,
                    out vec3 n0, out vec3 n1) {
    vec2 g0 = vec2(0.0), g1 = vec2(0.0);
    vec2 with_wind = vec2(cos(wind), sin(wind)), off_it = vec2(cos(wind + 0.8), sin(wind + 0.8));
    for (int i = 0; i < 12; ++i) {
        vec4  v  = kWave[i];
        float aa = 1.0 - smoothstep(0.12, 0.33, v.z / 6.2831853 * px);   // cycles per pixel
        if (aa <= 0.0) break;                             // and the ones after it are finer still
        float j   = float(i) - shift;                     // this wave's place in the sized ladder
        float amp = pow(0.62, max(j, 0.0)) * smoothstep(-1.0, 0.0, j) * mix(1.0, fine, smoothstep(4.0, 5.0, j));
        vec2  to  = j < 4.5 ? with_wind : off_it;
        vec2  dir = vec2(to.x * v.x - to.y * v.y, to.y * v.x + to.x * v.y);
        float at  = kWaveStart[i] - t * v.w;              // slower than true deep water: calmer
        vec2  s   = dir * (amp * v.z * aa);
        g0 += s * cos(dot(p0, dir) * v.z + at);
        g1 += s * cos(dot(p1, dir) * v.z + at);
    }
    float steep = 0.055 * strength * pow(1.47, -shift);   // as steep as the scaled pattern was
    n0 = normalize(vec3(-g0.x * steep, 1.0, -g0.y * steep));
    n1 = normalize(vec3(-g1.x * steep, 1.0, -g1.y * steep));
}

// The wind over still water (W3.3): each body its own direction, from where
// it is. Rivers all take one, so a river and the river look it carries into a
// lake (the water map) ripple alike.
const float kRiverWind = 0.35;
float body_wind() { return kRiverWind + (hash(floor(pc.center_sx.xz * 0.37) + vec2(11.0, 5.0)) - 0.5) * 2.2; }

#include "water_swell.glsl"

// The surface's normal (facing up) at `wp`, the flow its ripples drift along, at time
// `t`. `fade` calms the ripples (1: full strength; the shaded pass fades them with
// distance, where they would only alias). `rfoam`: the white of a fresh ring.
// `riverness` (0..1): how much it is a river -- no swell, stronger ripples
// (still water where a river runs in: the water map). The ripples: this
// draw's own (`own_scale`, `own_wind`) and, by `map_w`, those of the river
// look the map carries (`map_scale`, the river wind) -- two sets where they
// blend and the winds differ, as turning the waves over the surface would
// bend them into rings. `swell` (0..1) shrinks the swell (shallow water,
// W3.2); `calm` (0..1) the ripples (near the shore, W3.3).
vec3 ripple_layers(vec2 p, vec2 flow, float t, float strength, float wind, float fine, float px, float shift) {
    // Two layers carried along the flow, half a cycle apart, each weighted
    // down while it resets -- so the pattern moves and never smears. One cycle
    // everywhere: the phase is t / cycle, so a cycle that differed over the
    // surface would shear the pattern more the longer it runs.
    const float cycle = 1.2;
    float ph0 = fract(t / cycle), ph1 = fract(t / cycle + 0.5);
    vec3  n0, n1;
    ripple_normals(p - flow * kRippleBase * ph0 * cycle, p - flow * kRippleBase * ph1 * cycle + vec2(0.37, 0.71),
                   strength, t, wind, fine, px, shift, n0, n1);
    float w0  = 1.0 - abs(2.0 * ph0 - 1.0);
    return normalize(mix(n1, n0, w0));
}

vec3 water_normal_at(vec3 wp, vec2 flow, float t, float fade, float riverness,
                     float own_scale, float own_wind, float map_scale, float map_w,
                     float swell, float calm, out float rfoam) {
    // Big swell (lakes, the sea): from the displaced wave field.
    vec3 N = vec3(0.0, 1.0, 0.0);
    const vec2 wq  = g_wave_xz.x < 1e29 ? g_wave_xz : wp.xz;   // the FFT waves' rest position (W5.2)
    const vec2 wdx = dFdx(wq), wdy = dFdy(wq);                 // here, where every pixel runs it
    const float sw = (1.0 - riverness) * swell;
    if (sw > 0.001 && pc.p0.y > 0.001) {
        vec2 g;
        if (fft_on()) {
            // The FFT waves' slope (W5.2), at the rest position the vertex was moved from.
            g = fft_slope(wq, length(wp - u.cam_time.xyz), wdx, wdy);
        } else {
            const float e = 0.18;
            g = vec2(wave_h(wp.xz + vec2(e, 0), t) - wave_h(wp.xz - vec2(e, 0), t),
                     wave_h(wp.xz + vec2(0, e), t) - wave_h(wp.xz - vec2(0, e), t)) / (2.0 * e);
        }
        N = normalize(vec3(-g.x * sw, 1.0, -g.y * sw));
    }
    // Slow patches over still water: some calmer, some rougher, drifting downwind.
    vec2  wdir     = vec2(cos(own_wind), sin(own_wind));
    float patchy   = vnoise(wp.xz * 0.045 - wdir * t * 0.04) * 0.65 + vnoise(wp.xz * 0.11 + vec2(3.1, 7.7)) * 0.35;
    float vary     = mix(mix(0.5, 1.3, patchy), 1.0, riverness);
    float strength = mix(0.35, 0.55, riverness) * fade * calm * vary;
    // Still water's current turns across the body: carried as far as a
    // river's, the ripples bend into rings along its contours (W3.3).
    flow *= mix(0.55, 1.0, riverness);
    // The wave sum alone is one lattice repeating over the whole body -- seen
    // in perspective it beats into arcs and bands. A slow warp (moving each
    // place by up to a longest ripple, turning it by little) breaks the repeat.
    vec2  p   = wp.xz * kRippleBase;
    p += (vec2(vnoise(p * 0.08), vnoise(p * 0.08 + vec2(19.1, 7.3))) - 0.5) * 2.4;
    float fine = mix(0.6, 1.15, patchy);
    vec2  fw  = fwidth(wp.xz) * kRippleBase;
    float px  = max(fw.x, fw.y);
    float s_own = ripple_shift(own_scale), s_map = ripple_shift(map_scale);
    vec3  rn;
    if (abs(own_wind - kRiverWind) < 1e-3 || map_w >= 0.999 || map_w <= 0.001) {
        // One set: the winds agree (a river), or one look alone.
        float wind = map_w >= 0.999 ? kRiverWind : own_wind;
        float sh   = abs(own_wind - kRiverWind) < 1e-3 ? mix(s_own, s_map, map_w) : (map_w >= 0.999 ? s_map : s_own);
        rn = ripple_layers(p, flow, t, strength, wind, fine, px, sh);
    } else {
        vec3 ra = ripple_layers(p, flow, t, strength, own_wind, fine, px, s_own);
        vec3 rb = ripple_layers(p, flow, t, strength, kRiverWind, fine, px, s_map);
        rn = normalize(mix(ra, rb, map_w));
    }
    N = normalize(vec3(N.xz + rn.xz, 0.0).xzy + vec3(0.0, N.y * rn.y, 0.0));

    // Rings: from where something touched the water (a step, a round, a
    // blast), a few wavelets spreading out and fading over three seconds.
    vec2 rgrad = vec2(0.0);
    rfoam = 0.0;
    for (int i = 0; i < 24; ++i) {
        vec4 r = u.ripples[i];
        if (r.w <= 0.0) continue;
        float age = t - r.z;
        if (age < 0.0 || age > 3.0) continue;
        vec2  dv = wp.xz - r.xy;
        float d = length(dv);
        float front = 0.15 + age * (1.1 + 0.5 * r.w);
        float x = d - front;
        float width = 0.12 + age * 0.22;
        float life = 1.0 - age / 3.0;
        float env = exp(-x * x / (width * width)) * r.w * life * life / (1.0 + front * 0.5);
        float k = 6.2831853 / (0.28 + age * 0.14);
        if (d > 1e-3) rgrad += dv / d * cos(x * k) * env * 1.4;
        rfoam = max(rfoam, env * (1.0 - smoothstep(0.0, 0.9, age)) * 1.6);
    }
    return normalize(N - vec3(rgrad.x, 0.0, rgrad.y));
}

vec3 water_normal(vec3 wp, vec2 flow, float t, float fade, out float rfoam) {
    const bool river = pc.river.x > 0.5;
    return water_normal_at(wp, flow, t, fade, river ? 1.0 : 0.0, pc.p0.w, river ? kRiverWind : body_wind(),
                           pc.p0.w, 0.0, 1.0, 1.0, rfoam);
}

#endif // WATER_SURFACE_GLSL
