// A mesh as a ray finds it (ssr_rt.comp, ddgi_trace.comp): by the addresses of its buffers.
// Needs card_vertex.glsl before it.
struct Vertex { vec3 pos; vec2 uv; uint normal; uint tangent; };   // CardVertex
layout(buffer_reference, scalar) readonly buffer VertexBuf { Vertex v[]; };
struct GroundVertex { vec3 pos; uint normal; };                    // a piece of a terrain
layout(buffer_reference, scalar) readonly buffer GroundBuf { GroundVertex v[]; };
layout(buffer_reference, scalar) readonly buffer IndexBuf  { uint   i[]; };

vec3 vertex_normal(uint64_t vertices, uint i, bool ground) {
    return from_octahedron(unpackSnorm2x16(ground ? GroundBuf(vertices).v[i].normal : VertexBuf(vertices).v[i].normal));
}

// The three corners from number `first` on. `two_bytes`: of a mesh whose indices have 16 bits;
// a part of it may begin in the middle of a word.
uvec3 corners(uint64_t indices, uint first, bool two_bytes) {
    if (!two_bytes) {
        IndexBuf from = IndexBuf(indices);
        return uvec3(from.i[first], from.i[first + 1u], from.i[first + 2u]);
    }
    IndexBuf from = IndexBuf(indices & ~uint64_t(3));
    uvec3 out_;
    for (uint k = 0u; k < 3u; ++k) {
        const uint at = first + k + ((uint(indices) & 2u) >> 1);
        out_[k] = from.i[at >> 1] >> ((at & 1u) * 16u) & 0xFFFFu;
    }
    return out_;
}
