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

#endif // WATER_SWELL_GLSL
