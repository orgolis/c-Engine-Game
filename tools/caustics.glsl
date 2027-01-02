// ============================================================================
// caustics.glsl -- the sun through what bends and mirrors light (0.9.3).
// ============================================================================
//
// The caustics pass (VulkanCausticsPass) leaves, in the casters' light space:
//   causticMap          the light the casters' photons brought to the surfaces
//                       the sun sees (1 = a full sun's worth), coloured by what
//                       it passed through or reflected off
//   causticCasterDepth  the nearest caster (glass, water) per texel
//   causticReceiverDepth the nearest opaque surface per texel (unbiased)
//   causticScreen        (screen space) what mirrors and water threw where the sun
//                        cannot see -- under a bridge, on a wall in shade
//   causticCasterTint    what each caster lets through (its colour)
// A point behind a caster no longer gets the sun straight: it gets what the
// caster let through, where it went -- the caustic. Everywhere else the caustic
// adds to the sun (a mirror's reflection, light bent sideways out of a lens).
//
// The includer defines CAUSTICS_SET and CAUSTICS_BINDING (six consecutive bindings:
// the map, the casters' depth, the block, the receivers' depth, the screen caustics,
// the casters' tint) before including this.
#ifndef CAUSTICS_GLSL
#define CAUSTICS_GLSL

layout(set = CAUSTICS_SET, binding = CAUSTICS_BINDING) uniform sampler2D causticMap;
layout(set = CAUSTICS_SET, binding = CAUSTICS_BINDING + 1) uniform sampler2D causticCasterDepth;
layout(set = CAUSTICS_SET, binding = CAUSTICS_BINDING + 2) uniform CausticUBO {
    mat4 caster_vp;      // world -> the casters' light space (clip, depth 0..1)
    mat4 caster_inv_vp;
    mat4 shadow_vp;
    vec4 sun_dir;        // xyz = the direction the light travels
    vec4 params;         // x = on, y = map size, z = metres per unit of depth, w = debug view
    vec4 params2;        // x = photon range, y = covered bias, z = receiver tolerance, w = -
    mat4 cam_vp;         // the eye they were made for (they last a frame or two)
    mat4 cam_inv_vp;
    vec4 cam_pos;
    vec4 drawn;          // xy = the part of causticScreen that is drawn
                         // z, w = the water the eye is in: its level, 1 / its clarity (0: in none)
} caustics;
layout(set = CAUSTICS_SET, binding = CAUSTICS_BINDING + 3) uniform sampler2D causticReceiverDepth;
layout(set = CAUSTICS_SET, binding = CAUSTICS_BINDING + 4) uniform sampler2D causticScreen;
layout(set = CAUSTICS_SET, binding = CAUSTICS_BINDING + 5) uniform sampler2D causticCasterTint;

// The light mirrors and water threw onto the place `P` where the sun's map could not
// hold it (1 = a full sun's irradiance): diffuse light from the sun, whatever way the
// surface faces.
vec3 caustic_screen(vec3 P) {
    if (caustics.params.x < 0.5) return vec3(0.0);
    vec4 c = caustics.cam_vp * vec4(P, 1.0);
    if (c.w <= 0.0) return vec3(0.0);
    vec2 uv = c.xy / c.w * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return vec3(0.0);
    return texture(causticScreen, min(uv * caustics.drawn.xy, caustics.drawn.xy - 0.5 / vec2(textureSize(causticScreen, 0)))).rgb;
}

// Under water, with the eye in it: light goes down through the water above `P`, whether or not
// there are caustics there. `water_over`: how much of it, in multiples of the clarity; the sun's
// light bends toward straight down on its way in.
const vec3 kWaterTakes = vec3(1.25, 0.85, 0.7) * 0.5;   // as water_caustic.frag
float water_over(vec3 P) { return max(caustics.drawn.z - P.y, 0.0) * caustics.drawn.w; }
float water_slant() { return 1.0 / sqrt(1.0 - 0.5625 * (1.0 - caustics.sun_dir.y * caustics.sun_dir.y)); }
// The sky's light at a place under water (from all over: less of it is lost than of the sun's).
vec3 sky_through_water(vec3 P) { return caustics.drawn.w > 0.0 ? exp(-kWaterTakes * 0.5 * water_over(P)) : vec3(1.0); }

// Whether `light_dir` (light -> scene) is the light the caustics were made for.
bool caustics_for(vec3 light_dir) {
    return (caustics.params.x > 0.5 || caustics.drawn.w > 0.0) && dot(normalize(light_dir), caustics.sun_dir.xyz) > 0.9999;
}

// The sun at `P` through the casters: 1 where nothing is between them, the caustic
// where something is, plus whatever light the casters sent here sideways. Multiplies
// the sun's light (after its shadow, which the casters are not in).
vec3 caustic_sun(vec3 P) {
    // What the water takes of it; its pattern goes too, washed out and too dim to see, and is
    // gone where the photons end (VulkanWaterPass::caustic_depth).
    vec3 plain = vec3(1.0);
    float pattern = 1.0;
    if (caustics.drawn.w > 0.0) {
        float over = water_over(P) * water_slant();
        plain = exp(-kWaterTakes * over);
        pattern = 1.0 - smoothstep(0.5, 1.0, max(over / 6.0, over / (caustics.drawn.w * 38.0)));
    }
    if (caustics.params.x < 0.5 || pattern <= 0.0) return plain;
    vec4 c = caustics.caster_vp * vec4(P, 1.0);
    vec3 p = vec3(c.xy / c.w * 0.5 + 0.5, c.z / c.w);
    if (any(lessThan(p.xy, vec2(0.0))) || any(greaterThan(p.xy, vec2(1.0)))) return plain;
    // Only the first opaque surface behind the casters receives what they let through:
    // a point deeper in its column (behind a pool's wall, under a rock in the water) is
    // in that surface's shadow, which the shadow map decides. Without this a shadow map's
    // bias -- a shadow that starts late and ends early -- showed as a striped seam beside
    // every shadow cast by something in the water.
    if (p.z > texture(causticReceiverDepth, p.xy).r + caustics.params2.z) return vec3(1.0);
    // Behind a caster: a 2x2 compare, so the edge of a pane's shadow is not a stair.
    vec2 texel = 1.0 / vec2(textureSize(causticCasterDepth, 0));
    vec2 base = p.xy - 0.5 * texel;
    float covered = 0.0;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
            covered += p.z > texture(causticCasterDepth, base + vec2(x, y) * texel).r + caustics.params2.y ? 0.25 : 0.0;
    // The caustic through a small tent (four bilinear taps half a texel out): the photon
    // mesh's single-texel aliasing goes, a caustic's lines stay.
    vec2 h = 0.5 * texel;
    vec3 light = 0.25 * (texture(causticMap, p.xy + vec2(-h.x, -h.y)).rgb + texture(causticMap, p.xy + vec2(h.x, -h.y)).rgb +
                         texture(causticMap, p.xy + vec2(-h.x,  h.y)).rgb + texture(causticMap, p.xy + vec2(h.x,  h.y)).rgb);
    // Thin water (0.9.27): light that has crossed only a few centimetres of it has
    // not yet focused into lines or been lost -- at the waterline it is the plain
    // sun, the caustic growing in over the first 30 cm. The photon mesh thins out
    // at a caster's edge, and the ground just under a shore, where the water's own
    // edge has faded out, showed that as a dark rim round every lake and river.
    float depth_m = max(p.z - texture(causticCasterDepth, p.xy).r, 0.0) * caustics.params.z;
    vec3 thrown = mix(vec3(1.0), vec3(1.0 - covered) + light, smoothstep(0.0, 0.3, depth_m));
    return mix(plain, thrown, pattern);
}

// The sun at a point in the AIR (the fog, the light shafts) through the casters above
// it. Between a caster and the surface under it the light is on its way from what the
// caster lets through (its colour, near it) to the caustic it makes where it lands: a
// mix by how far along it is -- so a shaft under stained glass is its colour, and the
// shafts down through water are the caustic's lines drawn out along the light. Above
// the casters, and behind what they light (the shadow decides there), the sun is whole.
//
// A march can step the casters' light space itself -- it is orthographic, so a straight
// ray is a straight line there too: caustic_light_space() its ends once, then
// caustic_sun_volume_at() each step, without a matrix per step.
vec3 caustic_light_space(vec3 P) {
    vec4 c = caustics.caster_vp * vec4(P, 1.0);
    return vec3(c.xy / c.w * 0.5 + 0.5, c.z / c.w);
}
vec3 caustic_sun_volume_at(vec3 p) {
    if (caustics.params.x < 0.5) return vec3(1.0);
    if (any(lessThan(p.xy, vec2(0.0))) || any(greaterThan(p.xy, vec2(1.0)))) return vec3(1.0);
    float cd = textureLod(causticCasterDepth, p.xy, 0.0).r;
    if (cd >= 1.0 || p.z <= cd + caustics.params2.y) return vec3(1.0);
    float rd = textureLod(causticReceiverDepth, p.xy, 0.0).r;
    if (p.z > rd + caustics.params2.z) return vec3(1.0);
    float t = clamp((p.z - cd) / max(rd - cd, 1e-6), 0.0, 1.0);
    vec3 near_caster = textureLod(causticCasterTint, p.xy, 0.0).rgb * 0.92;   // two interfaces' worth of Fresnel
    vec3 at_receiver = textureLod(causticMap, p.xy, 0.0).rgb;
    return mix(near_caster, at_receiver, t);
}
vec3 caustic_sun_volume(vec3 P) {
    if (caustics.params.x < 0.5) return vec3(1.0);
    return caustic_sun_volume_at(caustic_light_space(P));
}

#endif // CAUSTICS_GLSL
