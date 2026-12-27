#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
#include "depth.glsl"
// Under the water (W6.1): with the eye in a body of water, everything seen
// through it -- the bed, the banks, the surface from below -- is dimmed by
// that water and tinted by it (red goes first, then green: water.frag's
// absorption), and its own colour, lit from above, scatters in. One triangle
// over the screen, drawn after the air's clouds, shafts and fog: below the
// waterline it writes the view as it was when the water had been drawn
// (sceneCopy, copied then -- none of the air's effects in it) seen through
// the water; above it, it leaves the pixel as it is. Per pixel the near plane
// is tested against the surface, so where the camera straddles it the
// waterline runs across the screen with the waves.

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 cam_time;
    vec4 sun_dir;
    vec4 sun_color;
    vec4 resolution;
    mat4 inv_view_proj;
    vec4 ripples[24];
    vec4 map_rect;
    vec4 field_rect;
    vec4 debug_view;
    vec4 waves;        // FFT waves (W5.2)
    vec4 dry_count;
    vec4 dry[32];
    mat4 shadow_vp;    // the sun's shadow map
    vec4 shadow_on;    // x = 1 when it is there, y = bias
} u;

layout(set = 0, binding = 1) uniform sampler2D depthTex;     // G-buffer depth (depth.glsl)
layout(set = 0, binding = 2) uniform samplerCube envMap;
layout(set = 0, binding = 3) uniform sampler2D sceneCopy;    // the view after the water, before the air
layout(set = 0, binding = 6) uniform sampler2DArray waveDisp;
layout(set = 0, binding = 7) uniform sampler2DArray waveSlope;
layout(set = 0, binding = 8) uniform sampler2DArray shadowMap;

// The body the eye is in (VulkanWaterPass::find_camera_water): its draw's
// push constants, centre y = its level.
layout(push_constant) uniform WaterPC {
    vec4 center_sx;
    vec4 p0;           // y = wave height, z = wave speed, w = wave scale
    vec4 deep_clarity;
    vec4 shallow_refl;
    vec4 river;        // z = 1: the FFT waves
    vec4 node;
    vec4 lod;
} pc;

#include "water_swell.glsl"

layout(location = 0) out vec4 outColor;

float uh(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float un(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(uh(i), uh(i + vec2(1, 0)), f.x), mix(uh(i + vec2(0, 1)), uh(i + vec2(1, 1)), f.x), f.y);
}
// Light shafts (W6.1): the sun let down through the moving surface -- bright
// where the waves focus it, dark between -- seen along the view as streaks
// slanting from the surface down the sun's way. Marched through the water
// in front of the eye; each sample lit through the water above it, unless a
// bank, a rock or a swimmer stands between it and the sun (the shadow map).
float sun_seen(vec3 p) {
    if (u.shadow_on.x < 0.5) return 1.0;
    vec4 ls = u.shadow_vp * vec4(p, 1.0);
    if (ls.w <= 0.0) return 1.0;
    vec3 q = ls.xyz / ls.w;
    vec2 uv = q.xy * 0.5 + 0.5;                    // ortho, depth 0..1
    if (q.z < 0.0 || q.z > 1.0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return 1.0;
    return q.z - u.shadow_on.y > textureLod(shadowMap, vec3(uv, 0.0), 0.0).r ? 0.0 : 1.0;
}
vec3 shafts(vec3 cam, vec3 dir, float dist, float level, vec3 L, vec3 absorb, float t) {
    if (L.y <= 0.05) return vec3(0.0);
    const int kSteps = 20;
    float reach = min(dist, 30.0);
    float ds = reach / float(kSteps);
    // Interleaved gradient noise: the steps' offset varies smoothly over the
    // screen, so it reads as a fine even grain, not speckle.
    float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec3 sum = vec3(0.0);
    for (int i = 0; i < kSteps; ++i) {
        vec3 q = cam + dir * (ds * (float(i) + jitter));
        float down = level - q.y;
        if (down <= 0.0) continue;
        vec2 s = q.xz + L.xz * (down / L.y);           // where its sunlight came in
        float n = un(s * 0.55 + vec2(t * 0.21, t * 0.13)) * un(s * 1.4 - vec2(t * 0.17, -t * 0.11));
        float focus = pow(n, 2.5) * 3.0;
        vec3 through = exp(-absorb * (down / L.y + ds * float(i)));   // down from the surface, then to the eye
        sum += focus * through * ds * sun_seen(q);
    }
    float phase = 0.25 + 1.5 * pow(max(dot(dir, L), 0.0), 4.0);      // brighter looking toward the sun
    return sum * phase;
}

void main() {
    g_share = share_of(u.resolution.xy, textureSize(depthTex, 0));
    vec2 suv = gl_FragCoord.xy / u.resolution.xy;
    vec3 cam = u.cam_time.xyz;
    vec3 dir = depth_view_ray(u.inv_view_proj, suv * 2.0 - 1.0);
    float level = pc.center_sx.y;
    float t = u.cam_time.w;

    // The waterline: this pixel's point on the near plane, above or below the
    // waves there.
    vec3  fwd = -vec3(u.view[0][2], u.view[1][2], u.view[2][2]);
    vec3  np  = cam + dir * (0.12 / max(dot(dir, fwd), 0.2));
    float surf = level + (fft_on() ? fft_shift(np.xz, 0.0).y : wave_h(np.xz, t));
    float below = surf - np.y;                     // > 0: under the water
    if (below <= 0.0) discard;                     // above it: the air's view stays

    // How much water the eye looks through: to the scene, or to the surface
    // above (where the eye looks up through it).
    float d = seen(depthTex, suv).r;
    float scene_dist = 1e9;
    if (!depth_is_sky(d)) {
        vec4 h = u.inv_view_proj * vec4(suv * 2.0 - 1.0, d, 1.0);
        scene_dist = length(h.xyz / h.w - cam);
    }
    float surf_dist = dir.y > 1e-4 ? max(level - cam.y, 0.0) / dir.y : 1e9;
    float dist = min(min(scene_dist, surf_dist), 400.0);

    float clarity = max(pc.deep_clarity.w, 0.05);
    vec3  absorb  = vec3(1.6, 0.85, 0.55) * (1.0 / clarity);   // as water.frag
    vec3  T       = exp(-absorb * dist);
    // A thin dark line where the waterline crosses the lens.
    float line = 1.0 - 0.45 * (1.0 - smoothstep(0.0, 0.012, below));

    // The light down here: the sky's and the sun's, less with depth.
    vec3  L       = normalize(-u.sun_dir.xyz);
    vec3  ambient = textureLod(envMap, vec3(0.0, 1.0, 0.0), 6.0).rgb;
    vec3  light   = ambient * 0.6 + u.sun_color.xyz * max(L.y, 0.0) * 0.35;
    float depth   = max(level - cam.y, 0.0) + max(-dir.y, 0.0) * min(dist, 50.0) * 0.5;
    light *= exp(-absorb * depth * 0.5);
    // Brighter looking toward the sun (light scattered forward).
    float toward = pow(max(dot(dir, L), 0.0), 6.0);
    vec3  water  = mix(pc.deep_clarity.rgb, pc.shallow_refl.rgb, exp(-dist / (clarity * 3.0))) * light * (1.0 + toward * 2.0);
    vec3 rays = shafts(cam, dir, dist, level, L, absorb, t) * u.sun_color.xyz * 0.08;
    vec3 seen = seen(sceneCopy, suv).rgb;
    // GWS_WATER_DEBUG=13: where the sun reaches under the water (the shadow
    // map the shafts test against), on what the eye sees: lit white, in shade red.
    if (int(u.debug_view.x + 0.5) == 13 && scene_dist < 1e8) {
        float lit = sun_seen(cam + dir * scene_dist);
        outColor = vec4(mix(vec3(1.0, 0.1, 0.05), vec3(1.0), lit) * (0.3 + 0.7 * dot(seen, vec3(0.3, 0.5, 0.2))), 1.0);
        return;
    }
    outColor = vec4((seen * T + water * (1.0 - T) + rays) * line, 1.0);
}
