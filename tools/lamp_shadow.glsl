// A lamp's shadow on a card without ray tracing: its tiles in the lamps' shadow map
// (lamp_tiles.h; the same sums as lamp_place there).
//
// Before the include: LAMP_SHADOW_MAP. The light list has to be there.
#ifndef LAMP_SHADOW_GLSL
#define LAMP_SHADOW_GLSL
const float kLampSide = 4096.0, kLampBorder = 5.0, kLampNear = 0.05;

// The share of the lamp's light that gets to a surface. `soft`: texels its shadow's edge spreads.
float lamp_on_surface(Light l, vec3 p, vec3 n, float soft) {
    if (l.shadowMapIndex == 0u) return 1.0;
    uint  tile = l.shadowMapIndex - 1u;
    float side = tile < 32u ? 512.0 : 256.0;
    float reach = l.colorRadius.w * 2.0;   // kLightReach
    bool  spot = l.position.w == 2.0;
    vec3  d = p - l.position.xyz;

    vec3 ahead = vec3(0.0), across = vec3(0.0), down = vec3(0.0);
    float wide = 1.0;
    if (spot) {
        ahead  = normalize(l.direction.xyz);
        across = normalize(cross(ahead, abs(ahead.y) > 0.99 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0)));
        down   = cross(across, ahead);
        float c = clamp(l.attenuation.w, 0.17, 0.9999);
        wide = sqrt(1.0 - c * c) / c;
    }
    float filled = 1.0 - 2.0 * kLampBorder / side;
    float radius = clamp(soft, 1.0, kLampBorder - 2.0);
    // Off the surface by what the filter spans on it, whatever its slope.
    float away  = spot ? dot(d, ahead) : max(abs(d.x), max(abs(d.y), abs(d.z)));
    float texel = 2.0 * max(away, 0.0) * wide / (side * filled);
    float facing = clamp(dot(n, -normalize(d)), 0.0, 1.0);
    d += n * (texel * (radius + 1.0) * sqrt(1.0 - facing * facing));

    if (!spot) {
        vec3 a = abs(d);
        int axis = a.x >= a.y && a.x >= a.z ? 0 : a.y >= a.z ? 1 : 2;
        ahead[axis] = d[axis] < 0.0 ? -1.0 : 1.0;
        across[(axis + 1) % 3] = 1.0;
        down[(axis + 2) % 3] = 1.0;
        tile += uint(axis * 2) + (d[axis] < 0.0 ? 1u : 0u);
    }
    float z = dot(d, ahead) - (0.01 + texel * 0.5);
    if (z <= kLampNear) return 1.0;
    vec2 on = vec2(dot(d, across), dot(d, down)) / (dot(d, ahead) * wide) * filled * 0.5 + 0.5;
    if (any(lessThan(on, vec2(0.0))) || any(greaterThan(on, vec2(1.0)))) return 1.0;
    float deep = reach / (reach - kLampNear) * (1.0 - kLampNear / z);

    vec2 corner = tile < 32u ? vec2(float(tile % 8u), float(tile / 8u)) * 512.0
                             : vec2(float((tile - 32u) % 16u) * 256.0, 2048.0 + float((tile - 32u) / 16u) * 256.0);
    vec2 at = clamp(on * side, vec2(radius + 1.0), vec2(side - radius - 1.0)) + corner;
    int   steps = int(radius);
    float lit = 0.0;
    for (int y = -steps; y <= steps; ++y)
        for (int x = -steps; x <= steps; ++x) {
            vec2 q = at + vec2(x, y) * (radius / float(steps)) - 0.5;
            vec2 f = fract(q);
            vec4 s = step(vec4(deep), textureGather(LAMP_SHADOW_MAP, (floor(q) + 1.0) / kLampSide));
            lit += mix(mix(s.w, s.z, f.x), mix(s.x, s.y, f.x), f.y);
        }
    float n_side = float(2 * steps + 1);
    return lit / (n_side * n_side);
}
#endif
