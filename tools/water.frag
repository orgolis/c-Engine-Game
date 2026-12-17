#version 450
#extension GL_GOOGLE_include_directive : require
// Water surface fragment stage (lakes, the sea and rivers).
//
// Ripples are noise, not three sines: two layers drifting along the flow (a
// river's downstream direction, or a slow drift on still water) and blended
// so the pattern never stretches. They fade with distance, where they would
// only alias into streaks. Colour comes from how much water the eye looks
// through (from the G-buffer depth behind): thin water is clear and shows
// its bed, thick water takes the deep colour. Fresnel reflection of the sky
// (softened), the sun's glint, and foam where water meets the bank or runs
// fast. A MANUAL depth test against the G-buffer (the pass has no depth
// attachment).

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 cam_time;     // xyz = camera pos, w = time (s)
    vec4 sun_dir;      // xyz = direction light->scene
    vec4 sun_color;    // xyz
    vec4 resolution;   // xy = render target size
    mat4 inv_view_proj; // inverse(proj * view): scene position from depth (F5)
    vec4 ripples[24];   // rings: x, z, start time, strength (0: none)
    vec4 map_rect;      // the water map: xy = corner, zw = 1 / extent (z = 0: none)
    vec4 field_rect;    // the water field: the same (0.9.28)
    vec4 debug_view;    // x: 0 off, 1 current, 2 shore distance, 3 depth, 4 which body
} u;

layout(set = 0, binding = 1) uniform sampler2D depthTex;     // G-buffer depth (1.0 = sky)
layout(set = 0, binding = 2) uniform samplerCube envMap;
layout(set = 0, binding = 3) uniform sampler2D sceneTex;     // the lit scene before the water (0.9.22)
layout(set = 0, binding = 4) uniform sampler2DArray waterMap;   // rivers running into still water (W2.0)
layout(set = 0, binding = 5) uniform sampler2DArray waterField; // every body over the terrains (0.9.28)

layout(push_constant) uniform WaterPC {
    vec4 center_sx;    // xyz = surface center (world), w = size.x
    vec4 p0;           // x = size.y, y = wave_height, z = wave_speed, w = wave_scale
    vec4 deep_clarity; // rgb = deep color, w = clarity
    vec4 shallow_refl; // rgb = shallow color, w = reflectivity
    vec4 river;        // x = 1 for a river, y = flow speed
} pc;

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec2 inFlow;
layout(location = 2) in vec2 inAlong;
layout(location = 3) in vec2 inBlend;   // a river's joined end: x = how much shows, y = side softness

layout(location = 0) out vec4 outColor;

// The surface's shape (0.9.3): shared with the caustics it throws (water_caustic.frag).
#include "water_surface.glsl"
#include "water_map.glsl"
#include "water_field.glsl"

void main() {
    const float t = u.cam_time.w;
    const vec3 cam = u.cam_time.xyz;
    const bool is_river = pc.river.x > 0.5;

    // Manual depth test, and how much water the eye looks through.
    vec2 suv = gl_FragCoord.xy / u.resolution.xy;
    float d = texture(depthTex, suv).r;
    float frag_dist  = length(inWorldPos - cam);
    float scene_dist = 1e9;
    if (d < 1.0 - 1e-5) {
        vec4 h = u.inv_view_proj * vec4(suv * 2.0 - 1.0, d, 1.0);
        scene_dist = length(h.xyz / h.w - cam);
    }
    if (scene_dist < frag_dist - 0.05) discard;        // opaque geometry in front
    float thickness = scene_dist - frag_dist;          // water along the ray

    // Still water where another body is the water (the field: priority, then
    // the higher surface) does not show: no ragged mix where two overlap.
    // Before anything else, so the depth pass agrees.
    FieldTap fld = field_tap(inWorldPos.xz);
    if (!is_river && pc.river.w > 0.5 && fld.body > 0.5 && abs(fld.body - pc.river.w) > 0.5) discard;

    vec3 V = normalize(cam - inWorldPos);

    // ---- surface normal (water_surface.glsl) ----
    float fade = 1.0 / (1.0 + frag_dist * 0.035);      // far away: calmer, no aliasing
    vec2  flow = inFlow;
    // The look: its own, or still water taking on a river that runs into it
    // (the water map, W2.0) -- its current, colour and ripples.
    vec3  deep_col = pc.deep_clarity.rgb, shallow_col = pc.shallow_refl.rgb;
    float clarity0 = pc.deep_clarity.w, wave_scale = pc.p0.w;
    float riverness = is_river ? 1.0 : 0.0;
    if (!is_river) {
        // A lake's current (the field): from where rivers run in to where they run out.
        if (fld.body > 0.5 && abs(fld.body - pc.river.w) < 0.5 && dot(fld.flow, fld.flow) > 1e-4) flow = fld.flow;
        MapTap m = map_tap(inWorldPos.xz);
        if (m.w > 0.0) {
            flow        = mix(flow, m.flow, m.w);
            deep_col    = mix(deep_col, m.deep, m.w);
            shallow_col = mix(shallow_col, m.shallow, m.w);
            clarity0    = mix(clarity0, m.clarity, m.w);
            wave_scale  = mix(wave_scale, m.wave_scale, m.w);
            riverness   = m.w;
        }
    }
    float rfoam;
    vec3  N = water_normal_at(inWorldPos, flow, t, fade, riverness, wave_scale, rfoam);
    if (V.y < 0.0) N = -N;                             // looking up from below

    vec3 L = normalize(-u.sun_dir.xyz);
    const bool have_scene = u.resolution.z > 0.5;
    float clarity = max(clarity0, 0.05);
    float trans   = exp(-thickness / clarity);         // 1 = see right through
    float ndv     = clamp(dot(N, V), 0.0, 1.0);
    float fresnel = 0.02 + 0.98 * pow(1.0 - ndv, 5.0);
    float rk      = clamp(fresnel * pc.shallow_refl.w, 0.0, 1.0);

    // ---- sky reflection (the fallback where the scene has nothing) ----
    vec3  R    = reflect(-V, N);
    R.y = abs(R.y);                                   // never the ground under the horizon
    vec3  refl = textureLod(envMap, R, 1.5).rgb;
    refl = refl / (1.0 + max(max(refl.r, refl.g), refl.b) * 0.15);   // soften the hot sky

    vec3  color;
    float alpha;
    if (have_scene) {
        // ---- refraction: the bed seen through the surface, bent by it ----
        float bend = 0.035 * clamp(thickness, 0.0, 3.0) / (1.0 + frag_dist * 0.05);
        vec2  ruv  = clamp(suv + N.xz * bend, vec2(0.001), vec2(0.999));
        float rd   = texture(depthTex, ruv).r;
        float rthick = thickness;
        if (rd < 1.0 - 1e-5) {
            vec4 rh = u.inv_view_proj * vec4(ruv * 2.0 - 1.0, rd, 1.0);
            rthick = length(rh.xyz / rh.w - cam) - frag_dist;
        } else rthick = 1e4;
        if (rthick < 0.0) { ruv = suv; rthick = thickness; }   // that tap was in front of the water
        vec3 under = texture(sceneTex, ruv).rgb;

        // ---- colour by depth: red goes first, then green; the water's own
        // colour scatters in where the light is lost ----
        vec3  absorb = vec3(1.6, 0.85, 0.55) * (1.0 / clarity);
        vec3  T      = exp(-absorb * min(rthick, 200.0));
        float sun_up = max(L.y, 0.0);
        vec3  ambient = textureLod(envMap, vec3(0.0, 1.0, 0.0), 6.0).rgb;
        vec3  light  = ambient * 0.6 + u.sun_color.xyz * sun_up * 0.35;
        vec3  scatter = mix(deep_col, shallow_col, exp(-min(rthick, 200.0) / (clarity * 3.0))) * light;
        vec3  body   = under * T + scatter * (1.0 - T);

        // ---- light through the crests: thin, sun-facing-away slopes glow ----
        float back = pow(clamp(dot(-V, L) * 0.5 + 0.5, 0.0, 1.0), 4.0);
        float crest = clamp(1.0 - N.y, 0.0, 1.0) * 6.0 + 0.15;
        body += shallow_col * u.sun_color.xyz * back * crest * 0.25 * (1.0 - trans) * fade;

        // ---- screen-space reflection of the scene (banks, trees) ----
        // The ripples only shake the mirror image a little: with the full normal a
        // grazing view scatters it into a grey haze of everything on screen.
        vec3  Nr   = normalize(vec3(N.x * 0.25, N.y, N.z * 0.25));
        vec3  Rr   = reflect(-V, Nr);
        float hit  = 0.0;
        vec3  srefl = vec3(0.0);
        if (Rr.y > 0.0) {
            // Out from the surface in growing steps (0.4 m to about 1.7 km), then
            // halved back onto the surface it went behind.
            const int   kSteps = 40;
            float s = 0.4, prev_s = 0.0;
            for (int i = 0; i < kSteps; ++i) {
                vec3 rp = inWorldPos + Rr * s;
                vec4 cp = u.proj * u.view * vec4(rp, 1.0);
                if (cp.w <= 0.0) break;
                vec2 uv = cp.xy / cp.w * 0.5 + 0.5;
                if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
                float sd = texture(depthTex, uv).r;
                if (sd < 1.0 - 1e-5) {
                    vec4 sh = u.inv_view_proj * vec4(uv * 2.0 - 1.0, sd, 1.0);
                    float scene_d = length(sh.xyz / sh.w - cam);
                    float ray_d   = length(rp - cam);
                    if (ray_d > scene_d && ray_d - scene_d < (s - prev_s) * 1.5 + 0.3) {
                        float lo = prev_s, hi = s;
                        for (int k = 0; k < 5; ++k) {
                            float mid = 0.5 * (lo + hi);
                            vec3 mp = inWorldPos + Rr * mid;
                            vec4 mc = u.proj * u.view * vec4(mp, 1.0);
                            vec2 muv = mc.xy / mc.w * 0.5 + 0.5;
                            vec4 mh = u.inv_view_proj * vec4(muv * 2.0 - 1.0, texture(depthTex, muv).r, 1.0);
                            if (length(mp - cam) > length(mh.xyz / mh.w - cam)) { hi = mid; uv = muv; } else lo = mid;
                        }
                        vec2 edge = smoothstep(vec2(0.0), vec2(0.08), uv) * smoothstep(vec2(0.0), vec2(0.08), 1.0 - uv);
                        hit = edge.x * edge.y * (1.0 - smoothstep(0.85, 1.0, float(i) / float(kSteps)));
                        srefl = textureLod(sceneTex, uv, 0.0).rgb;
                        break;
                    }
                }
                prev_s = s;
                s *= 1.24;
            }
        }
        refl = mix(refl, srefl, hit);

        color = mix(body, refl, rk);
        alpha = 1.0;                                    // the copy is the scene: replace it
    } else {
        vec3 body = mix(deep_col, shallow_col, trans);
        color = mix(body, refl, rk);
        alpha = clamp((1.0 - trans) * 0.92 + rk, 0.0, 1.0);
    }

    vec3 H = normalize(L + V);
    float spec = pow(max(dot(N, H), 0.0), 320.0) * (0.3 + 0.7 * fresnel);
    color += u.sun_color.xyz * spec * 3.0;

    // ---- foam: at the banks, and where a river runs fast ----
    vec2  fp     = inWorldPos.xz * 2.2 - flow * t * 2.2;
    float fn     = ripples(fp) * 0.65 + ripples(fp * 2.7 + vec2(1.3, 4.1)) * 0.35;
    float shore  = 1.0 - smoothstep(0.0, 0.45, thickness * max(abs(V.y), 0.25));
    float rapids = smoothstep(1.4, 3.0, length(flow)) * (is_river ? 0.35 + 0.65 * abs(inAlong.y) : 0.35 * riverness);
    float foam   = clamp(smoothstep(0.52, 0.72, fn) * shore + smoothstep(0.55, 0.75, fn) * rapids, 0.0, 1.0) * fade;
    foam = max(foam, clamp(rfoam * (0.55 + 0.45 * fn), 0.0, 0.85));   // the white of a fresh ring
    color = mix(color, vec3(0.85, 0.88, 0.88) * (0.35 + 0.65 * max(dot(vec3(0.0, 1.0, 0.0), L), 0.0)), foam * 0.85);
    alpha = max(alpha, foam * 0.9);

    // The very edge of thin water fades out, so banks do not show a seam: by
    // depth along the view, a little wider when looking down on it.
    alpha *= smoothstep(0.0, 0.06 + 0.10 * abs(V.y), thickness);
    // Where a river runs into other water (0.9.26) its end is drawn over that
    // water and fades into it: along the run-on, and in from its sides.
    if (is_river) {
        float side = 1.0 - clamp(inBlend.y, 0.0, 1.0) * smoothstep(0.35, 1.0, abs(inAlong.y));
        alpha *= clamp(inBlend.x, 0.0, 1.0) * side;
    }
    outColor = vec4(color, alpha);
    // GWS_WATER_DEBUG: the field's channels.
    int dv = int(u.debug_view.x + 0.5);
    if (dv > 0 && fld.inside) {
        vec3 dc;
        if (dv == 1)      dc = vec3(0.5 + 0.5 * clamp(flow / 2.0, -1.0, 1.0), clamp(length(flow) / 3.0, 0.0, 1.0)).xzy;
        else if (dv == 2) dc = vec3(fract(fld.shore / 5.0), clamp(fld.shore / 50.0, 0.0, 1.0), 0.2);
        else if (dv == 3) dc = vec3(clamp(fld.depth / 10.0, 0.0, 1.0), fract(fld.depth), 0.3);
        else              dc = fract(vec3(0.37, 0.61, 0.83) * (fld.body + 3.0 * fld.river)) * 0.8 + 0.2;
        outColor = vec4(dc, 1.0);
    }
}
