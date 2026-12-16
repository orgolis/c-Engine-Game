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
// Wind ripples (0.9.22): a sum of directional waves, most of them running with
// the wind and a few across it, each moving at its own (deep-water) speed and
// with an exact slope. Value noise looked like blobs; these read as ripples.
vec3 ripple_normal(vec2 p, float strength, float t) {
    vec2  g    = vec2(0.0);
    float amp  = 1.0;
    float freq = 0.9;
    float wind = 0.35;                                    // the wind's angle (radians)
    for (int i = 0; i < 9; ++i) {
        float a   = wind + (hash(vec2(float(i), 7.3)) - 0.5) * 2.4;
        vec2  dir = vec2(cos(a), sin(a));
        float k   = 6.2831853 * freq;
        float w   = sqrt(9.8 * k) * 0.45;                 // slower than true deep water: calmer
        float ph  = dot(p, dir) * k - t * w + hash(vec2(float(i), 1.9)) * 6.2831853;
        g   += dir * cos(ph) * amp * k;
        amp *= 0.62;
        freq *= 1.47;
    }
    g *= 0.055 * strength;
    return normalize(vec3(-g.x, 1.0, -g.y));
}

float wave_h(vec2 p, float t) {
    float k = 6.2831853 / pc.p0.w;
    float s = pc.p0.z;
    vec2 d1 = normalize(vec2( 1.0, 0.15));
    vec2 d2 = normalize(vec2(-0.4, 0.90));
    vec2 d3 = normalize(vec2( 0.7,-0.70));
    float h = 0.0;
    h += 0.55 * sin(dot(p, d1) * k       + t * s * 1.00);
    h += 0.30 * sin(dot(p, d2) * k * 1.9 + t * s * 1.35);
    h += 0.15 * sin(dot(p, d3) * k * 3.7 + t * s * 0.80);
    return h * pc.p0.y;
}

// The surface's normal (facing up) at `wp`, the flow its ripples drift along, at time
// `t`. `fade` calms the ripples (1: full strength; the shaded pass fades them with
// distance, where they would only alias). `rfoam`: the white of a fresh ring.
vec3 water_normal(vec3 wp, vec2 flow, float t, float fade, out float rfoam) {
    const bool is_river = pc.river.x > 0.5;
    // Big swell (lakes, the sea): from the displaced wave field.
    vec3 N = vec3(0.0, 1.0, 0.0);
    if (!is_river && pc.p0.y > 0.001) {
        const float e = 0.18;
        float hx = wave_h(wp.xz + vec2(e, 0), t) - wave_h(wp.xz - vec2(e, 0), t);
        float hz = wave_h(wp.xz + vec2(0, e), t) - wave_h(wp.xz - vec2(0, e), t);
        N = normalize(vec3(-hx / (2.0 * e), 1.0, -hz / (2.0 * e)));
    }
    // Ripples: two layers carried along the flow, half a cycle apart, each
    // weighted down while it resets -- so the pattern moves and never smears.
    float scale    = 1.6 / max(pc.p0.w, 0.5) + 0.35;
    float strength = (is_river ? 0.55 : 0.35) * fade;
    float cycle    = 1.6;
    float ph0 = fract(t / cycle), ph1 = fract(t / cycle + 0.5);
    vec2  p   = wp.xz * scale;
    vec3  n0  = ripple_normal(p - flow * scale * ph0 * cycle, strength, t);
    vec3  n1  = ripple_normal(p - flow * scale * ph1 * cycle + vec2(0.37, 0.71), strength, t);
    float w0  = 1.0 - abs(2.0 * ph0 - 1.0);
    vec3  rn  = normalize(mix(n1, n0, w0));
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

#endif // WATER_SURFACE_GLSL
