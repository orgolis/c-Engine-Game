#version 450
// Caustics (0.9.3): the photons as a mesh.
//
// caustic_photons.comp sent one photon per grid texel and wrote where each landed
// and what it carries. Neighbouring photons make triangles (rows of strips, one
// instance per row), so where the casters focus the light the triangles shrink and
// where they spread it the triangles grow; caustic_splat.frag gives each its
// brightness from that change of area. That is a caustic with no noise and no
// photon counting: the light a texel of sunlight carries, spread over where it lands.
//
// Branch 0 draws what passed through into the sun's caustic map, branch 1 what was
// reflected onto something the sun sees, branch 2 what was reflected where the sun
// cannot see -- under a bridge, on a wall in shade -- onto the screen (in the eye's
// view; the lighting adds it as diffuse light). A triangle with a photon that landed
// nowhere, or somewhere else, is not drawn.

layout(set = 0, binding = 0) uniform CausticUBO {
    mat4 caster_vp;      // world -> the casters' light space
    mat4 caster_inv_vp;
    mat4 shadow_vp;
    vec4 sun_dir;
    vec4 params;
    vec4 params2;
    mat4 cam_vp;         // the eye's view-projection (branch 2)
    mat4 cam_inv_vp;
    vec4 cam_pos;
} cu;
layout(set = 0, binding = 1) uniform sampler2D refrHit;    // xyz world, w 1: landed
layout(set = 0, binding = 2) uniform sampler2D refrFlux;
layout(set = 0, binding = 3) uniform sampler2D reflHit;    // xyz world, w 1: the sun's map, 2: the screen
layout(set = 0, binding = 4) uniform sampler2D reflFlux;

layout(push_constant) uniform PC {
    int   branch;     // 0: through, 1: reflected (the sun's map), 2: reflected (the screen)
    int   grid;       // photons per side
    float map_size;   // the caustic map's texels per side (branch 2: the casters' box side, m)
    float pad;
    ivec4 rect;       // the casters' rectangle in the grid (x0, y0, x1, y1): the photons sent
} pc;

// The rectangle of landed photons this branch is drawn over (0.9.39,
// caustic_splat_args.comp): its corner, per branch (x, y).
layout(std430, set = 0, binding = 5) readonly buffer Bounds {
    uint lo[6];
    uint hi[6];
    uint draw[12];
    int  origin[6];
} bounds;

layout(location = 0) out vec2  outOld;     // where the photon left (grid uv)
layout(location = 1) out vec3  outFlux;    // what it carries (1 = a texel of full sun)
layout(location = 2) out float outValid;
layout(location = 3) out vec3  outWorld;   // where it landed (the screen branch's area)

void main() {
    int col = (gl_VertexIndex >> 1) + bounds.origin[2 * pc.branch];
    int row = gl_InstanceIndex + bounds.origin[2 * pc.branch + 1] + (gl_VertexIndex & 1);
    ivec2 cell = ivec2(col, row);
    outOld = (vec2(cell) + 0.5) / float(pc.grid);
    vec4 hit  = pc.branch == 0 ? texelFetch(refrHit, cell, 0)  : texelFetch(reflHit, cell, 0);
    vec4 flux = pc.branch == 0 ? texelFetch(refrFlux, cell, 0) : texelFetch(reflFlux, cell, 0);
    float want = pc.branch == 2 ? 2.0 : 1.0;
    bool landed = abs(hit.w - want) < 0.5;
    outFlux  = flux.rgb;
    outValid = landed ? 1.0 : 0.0;
    outWorld = hit.xyz;
    if (!landed) {
        // Nowhere: onto a neighbour that landed, so every triangle this photon is in
        // collapses to nothing (they are not drawn anyway, and left where they were they
        // were rasterised across the map only to be discarded); else off the target.
        gl_Position = vec4(-2.0, -2.0, 0.5, 1.0);
        // (Only what passed through: its landed photons are dense, so the triangles at
        // their edge are many; reflected light lands sparsely, and its few slivers cost
        // less than four lookups for every photon that went nowhere.)
        if (pc.branch != 0) return;
        const ivec2 around[4] = ivec2[4](ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1));
        for (int k = 0; k < 4; ++k) {
            ivec2 n = clamp(cell + around[k], pc.rect.xy, pc.rect.zw);
            vec4 nh = pc.branch == 0 ? texelFetch(refrHit, n, 0) : texelFetch(reflHit, n, 0);
            if (abs(nh.w - want) < 0.5) {
                hit = nh;
                landed = true;
                break;
            }
        }
        if (!landed) return;
    }
    if (pc.branch == 2) {
        gl_Position = cu.cam_vp * vec4(hit.xyz, 1.0);
    } else {
        vec4 c = cu.caster_vp * vec4(hit.xyz, 1.0);
        gl_Position = vec4(c.xy / c.w, 0.5, 1.0);
    }
}
