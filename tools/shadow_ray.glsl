// A ray from a surface toward a light, and the cone of them a soft shadow is made of.
// Before it: GL_EXT_ray_query, and SHADOW_RAY_SCENE, the name of the acceleration structure.
#ifndef SHADOW_RAY_GLSL
#define SHADOW_RAY_GLSL

// How far to lift a shadow ray off the surface it starts on.
//
// A fixed 1 cm was not enough: broad, slope-following patches of false shadow. Two things
// defeat a constant offset. Terrain triangles are METRES across, so at a grazing sun angle
// the ray re-enters the very triangle it left; and float precision on a world coordinate
// hundreds of units from the origin is itself coarser than 1 cm.
//
// So it scales with both. The slope term is tan(angle between the surface and the ray) --
// grazing rays need the most lift -- and the magnitude term keeps the offset above the
// representable step at this distance from the origin.
float shadow_ray_lift(vec3 at, vec3 normal, vec3 to_light, vec3 eye) {
    float ndotl = max(dot(normal, to_light), 0.0);
    float slope = sqrt(max(1.0 - ndotl * ndotl, 0.0)) / max(ndotl, 0.05);
    float scale = max(1.0, length(at) * 1e-3);
    // And by how far the ground drawn may lie from the ground the ray meets. Far chunks are
    // drawn with fewer triangles, up to half a pixel off, while the ray meets the finest ones:
    // without this term far ground shadowed itself in speckles that crawled with the camera.
    float far = length(at - eye);
    return clamp(0.02 * (1.0 + slope) * scale + 0.0006 * far * (1.0 + slope), 0.02, 4.0);
}

/// What is in the way up to `reach`. -1: nothing, 0: something at rest, 1: something that moves
/// (VulkanRtScene writes it with each object).
int shadow_hit(vec3 from, vec3 way, float reach) {
    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, SHADOW_RAY_SCENE,
        gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsSkipClosestHitShaderEXT,
        0xFF, from, 0.001, way, reach);
    while (rayQueryProceedEXT(rq)) {}
    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionNoneEXT) return -1;
    return int(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(rq, true));
}

/// 1 when nothing is in the way up to `reach`, 0 otherwise.
float shadow_ray(vec3 from, vec3 way, float reach) { return shadow_hit(from, way, reach) < 0 ? 1.0 : 0.0; }

/// How wide the cone is for a light's softness. The real sun is about 0.27 degrees.
float shadow_cone(float softness) { return softness * 0.08; }

/// Two directions across `way`.
void shadow_across(vec3 way, out vec3 tx, out vec3 ty) {
    vec3 up = abs(way.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    tx = normalize(cross(up, way));
    ty = cross(way, tx);
}

/// Ray `i` of `n` in the cone: a golden-angle spiral over the light's disc, turned by `ang`.
vec3 shadow_cone_ray(vec3 way, vec3 tx, vec3 ty, float spread, float ang, int i, int n) {
    float t = (float(i) + 0.5) / float(n);
    float r = sqrt(t) * spread;
    float a = ang + t * 6.2831853 * 2.39996;
    return normalize(way + tx * (cos(a) * r) + ty * (sin(a) * r));
}

#endif
