// ============================================================================
// water_swell.glsl -- the swell of lakes and the sea (0.9.27: one copy, was
// three -- water.vert, water_river.vert and water_surface.glsl each had it, and
// the surface a lake is drawn with, the one its light is shaded with and the
// caustic it throws must be the same function).
//
// The includer declares `pc` (WaterPC: p0.y = wave height, z = wave speed,
// w = wave scale) before including this.
// ============================================================================
#ifndef WATER_SWELL_GLSL
#define WATER_SWELL_GLSL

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

// How much of the swell there is at a vertical depth (W3.2): waves shrink
// where the water is shallower than half their length, and go flat at the
// waterline (they would lift through the shore).
float swell_shoal(float depth) {
    return smoothstep(0.0, 0.35, depth) * mix(0.45, 1.0, smoothstep(0.0, 0.5 * max(pc.p0.w, 0.1), depth));
}

// ---- FFT waves (W5.2): the sea and big lakes ---------------------------------
// The includer declares `u` (FrameUBO with `waves`: metres per patch, w = 1
// when they are there) and `waveDisp` / `waveSlope` (bindings 6 and 7). Three
// patches tile the water; the finer ones fade with distance (they would only
// shimmer). Looked up at the water's rest position, so the shape, its light
// and the caustic it throws agree. Ponds keep wave_h's three sines.
bool fft_on() { return pc.river.z > 0.5 && u.waves.w > 0.5; }
// The look's wave scale (14 m: as drawn) stretches the patches.
float fft_size() { return clamp(pc.p0.w / 14.0, 0.25, 4.0); }
vec3 fft_weights(float dist) {
    return vec3(1.0, 1.0 - smoothstep(400.0, 1200.0, dist), 1.0 - smoothstep(40.0, 160.0, dist));
}
// Shift of the surface at rest position `xz` (x, height, z), in metres.
vec3 fft_shift(vec2 xz, float dist) {
    float s = fft_size();
    vec3 w = fft_weights(dist);
    vec3 d = vec3(0.0);
    for (int c = 0; c < 3; ++c) {
        if (w[c] <= 0.0) continue;
        d += textureLod(waveDisp, vec3(xz / (u.waves[c] * s), float(c)), 0.0).xyz * w[c];
    }
    return d * 2.0 * pc.p0.y;
}
// Slope (dh/dx, dh/dz) at rest position `xz`. `dx`, `dy`: how `xz` changes
// to the next pixel (the fragment stage's dFdx / dFdy, taken where every
// pixel runs them): the patches' mip by them, not by derivatives taken in
// branches that differ from pixel to pixel (they sparkled at shores and at
// the fade distances).
vec2 fft_slope(vec2 xz, float dist, vec2 dx, vec2 dy) {
    float s = fft_size();
    vec3 w = fft_weights(dist);
    vec2 g = vec2(0.0);
    for (int c = 0; c < 3; ++c) {
        if (w[c] <= 0.0) continue;
        float k = 1.0 / (u.waves[c] * s);
        g += textureGrad(waveSlope, vec3(xz * k, float(c)), dx * k, dy * k).xy * w[c];
    }
    return g * 2.0 * pc.p0.y / s;
}
// The rest position the fragment shader looks the waves up at (water.frag
// sets it from the vertex's; 1e30: use the shaded point).
vec2 g_wave_xz = vec2(1e30);

#endif // WATER_SWELL_GLSL
