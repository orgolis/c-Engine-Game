#version 450
// Caustics (0.9.3): a triangle of photons (caustic_splat.vert) adds its light to
// the caustic map, brightened by how much it shrank: the area its photons left
// from (in the caster map) over the area they landed on (one texel of this
// pixel). Focused light is bright, spread light dim, and the sun a pane lets
// straight through lands at its own size: the pane's transmission, no more.
// A triangle with a photon that landed nowhere is not drawn.

layout(location = 0) in vec2  inOld;
layout(location = 1) in vec3  inFlux;
layout(location = 2) in float inValid;
layout(location = 3) in vec3  inWorld;

layout(push_constant) uniform PC {
    int   branch;
    int   grid;
    float map_size;   // the caustic map's texels per side (branch 2: the casters' box side, m)
    float pad;
    ivec4 rect;
} pc;

layout(location = 0) out vec4 outCaustic;

void main() {
    if (inValid < 0.9999) discard;
    vec2 dx = dFdx(inOld), dy = dFdy(inOld);
    float ratio;
    if (pc.branch == 2) {
        // On the screen: the light-plane area the photons left from over the area of
        // the surface they cover, both per pixel here -- the irradiance, as a share of
        // the sun's.
        float old_m2 = abs(dx.x * dy.y - dx.y * dy.x) * pc.map_size * pc.map_size;
        float new_m2 = length(cross(dFdx(inWorld), dFdy(inWorld)));
        ratio = min(old_m2 / max(new_m2, 1e-12), 48.0);
    } else {
        // The old area (caster uv per pixel here) in pixels of this map; capped where the
        // triangle folds to a point (a caustic's bright line is finite).
        ratio = min(abs(dx.x * dy.y - dx.y * dy.x) * pc.map_size * pc.map_size, 48.0);
    }
    if (ratio < 1.0 / 256.0) discard;                     // spread to nothing
    outCaustic = vec4(inFlux * ratio, 0.0);
}
