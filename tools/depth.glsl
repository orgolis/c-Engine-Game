// The camera's depth, as every pass here reads it: 1 at the near plane, 0 at the
// far one and where nothing was drawn (the sky). Nearer is greater. This way
// round the steps of a 32-bit float lie evenly over the distance; why, and the
// C++ side: camera_depth.h. The shadow map, the caustics and the voxels have a
// depth of their own, the usual way round: none of this is for them.
#ifndef GWS_DEPTH_GLSL
#define GWS_DEPTH_GLSL

bool depth_is_sky(float d) { return d <= 0.0; }

// The direction of the view ray through `ndc` (its x and y, -1..1). From a point
// on the near plane to one on the far plane, without dividing by either's w: the
// far plane may lie at infinity.
vec3 depth_view_ray(mat4 inv_view_proj, vec2 ndc) {
    vec4 a = inv_view_proj * vec4(ndc, 1.0, 1.0);
    vec4 b = inv_view_proj * vec4(ndc, 0.0, 1.0);
    return normalize(b.xyz * a.w - a.xyz * b.w);
}

#endif
