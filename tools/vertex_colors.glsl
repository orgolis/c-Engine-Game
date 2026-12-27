// The colours of a mesh's corners, for a shader that reads a mesh by its address
// (ssr_rt.comp, ddgi_trace.comp). They lie behind its vertices, 16 bits for each
// channel (Mesh::create); `emissive.w` of the instance says whether there are any.
layout(buffer_reference, scalar) readonly buffer ColorBuf { uvec2 c[]; };

vec3 corner_color(uint64_t vertices, uint vertex_count, uvec3 corner, vec3 share) {
    ColorBuf at = ColorBuf(vertices + uint64_t(vertex_count) * 28ul);   // CardVertex
    vec3 sum = vec3(0.0);
    for (int k = 0; k < 3; ++k) {
        const uvec2 c = at.c[corner[k]];
        sum += share[k] * vec3(unpackUnorm2x16(c.x), unpackUnorm2x16(c.y).x);
    }
    return sum;
}
