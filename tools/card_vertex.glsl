// A vertex as the card keeps it, 28 bytes: position, uv, normal and tangent in 4 bytes each.
// engine/renderer/gpu/vulkan/card_vertex.h packs them and says how.

vec3 from_octahedron(vec2 p) {
    vec3 d = vec3(p, 1.0 - abs(p.x) - abs(p.y));
    const float under = max(-d.z, 0.0);
    d.x += d.x >= 0.0 ? -under : under;
    d.y += d.y >= 0.0 ? -under : under;
    return normalize(d);
}

vec4 unpack_tangent(uint t) {
    if ((t & 0x80000000u) == 0u)
        return vec4(from_octahedron(vec2(t >> 12 & 4095u, t & 4095u) / 4094.0 * 2.0 - 1.0), float(t >> 24) - 2.0);
    return vec4(from_octahedron(vec2(t >> 7 & 127u, t & 127u) / 126.0 * 2.0 - 1.0), float(t >> 14 & 131071u));
}

vec2 octahedron(vec3 d) {
    d /= max(abs(d.x) + abs(d.y) + abs(d.z), 1e-20);
    return d.z >= 0.0 ? d.xy : (1.0 - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
}

uint pack_normal(vec3 n) { return packSnorm2x16(octahedron(n)); }

uint pack_tangent(vec3 t, float w) {
    const vec2 p = clamp(octahedron(t), -1.0, 1.0) * 0.5 + 0.5;
    if (w <= 100.0) {
        const uvec2 q = uvec2(p * 4094.0 + 0.5);
        return uint(max(w, -2.0) + 2.5) << 24 | q.x << 12 | q.y;
    }
    const uvec2 q = uvec2(p * 126.0 + 0.5);
    return 0x80000000u | uint(min(w, 131071.0) + 0.5) << 14 | q.x << 7 | q.y;
}
