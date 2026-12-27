// What sun_rays_seek.comp and sun_rays.comp share (vulkan_sun_rays.h).
#extension GL_EXT_ray_query : require
#extension GL_GOOGLE_include_directive : require
#include "depth.glsl"

layout(local_size_x = 8, local_size_y = 8) in;

layout(set = 0, binding = 0) uniform sampler2D depthTex;
layout(set = 0, binding = 1) uniform sampler2D normalTex;
layout(set = 0, binding = 2) uniform accelerationStructureEXT scene;
layout(set = 0, binding = 3, std140) uniform SunRays {
    mat4  from_screen;   // inverse of projection * the view's turn: from the screen to a place seen from the eye
    mat4  before;        // projection * the view's turn, of the last frame
    vec4  eye;           // w: how far the sun's shadow reaches (m), 0: no limit
    vec4  gone;          // from the last frame's eye to this one's; w: 1 when there is a last frame
    vec4  to_sun;        // w: how wide the cone is
    ivec4 size;          // the pixels drawn, and those of the last frame
    ivec4 turn;          // x: the frame's number, y: rays for a pixel nothing is known of
} f;

#define SHADOW_RAY_SCENE scene
#include "shadow_ray.glsl"

const uint kShadow = 0u, kLit = 1u, kNothing = 2u, kMoving = 3u;   // kMoving: the shadow of something that moves
const float kSky = 1000.0;     // metres: past any scene

float random(vec2 p) {
    vec3 q = fract(vec3(p.xyx) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}

/// The place a pixel shows, from the eye. False for the sky and where the shadow does not reach.
bool place(ivec2 px, out vec3 from_eye) {
    float d = texelFetch(depthTex, px, 0).r;
    if (depth_is_sky(d)) return false;
    vec4 h = f.from_screen * vec4((vec2(px) + 0.5) / vec2(f.size.xy) * 2.0 - 1.0, d, 1.0);
    from_eye = h.xyz / h.w;
    return f.eye.w <= 0.0 || dot(from_eye, from_eye) < f.eye.w * f.eye.w;
}
