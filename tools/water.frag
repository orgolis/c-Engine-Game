#version 450
#extension GL_GOOGLE_include_directive : require
#include "drawn_part.glsl"
#include "depth.glsl"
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
    vec4 fine_rect;    // the fine level of both, round the camera (0.9.76)
    vec4 debug_view;    // x: 0 off, 1 current, 2 shore distance, 3 depth, 4 which body, 5 normal, 6 view depth
    vec4 waves;         // FFT waves (W5.2): metres per patch, w = 1 when there
    vec4 dry_count;     // x = dry volumes (W6.2)
    vec4 dry[32];       // 8 volumes: 3 rows of world -> unit shape, then x = 1 an ellipsoid
} u;

layout(set = 0, binding = 1) uniform sampler2D depthTex;     // G-buffer depth (depth.glsl)
layout(set = 0, binding = 2) uniform samplerCube envMap;
layout(set = 0, binding = 3) uniform sampler2D sceneTex;     // the lit scene before the water (0.9.22)
layout(set = 0, binding = 4) uniform sampler2DArray waterMap;   // rivers running into still water (W2.0)
layout(set = 0, binding = 5) uniform sampler2DArray waterField; // every body over the terrains (0.9.28)
layout(set = 0, binding = 6) uniform sampler2DArray waveDisp;    // FFT waves (W5.2): shift x, height, z per patch
layout(set = 0, binding = 7) uniform sampler2DArray waveSlope;   // slope x, z

layout(push_constant) uniform WaterPC {
    vec4 center_sx;    // xyz = surface center (world), w = size.x
    vec4 p0;           // x = size.y, y = wave_height, z = wave_speed, w = wave_scale
    vec4 deep_clarity; // rgb = deep color, w = clarity
    vec4 shallow_refl; // rgb = shallow color, w = reflectivity
    vec4 river;        // x = 1 for a river, y = flow speed
    vec4 node;         // open water's grid node (W5.1): xz = corner, z = quad size, w = quads per side
    vec4 lod;          // x, y = slide from / to (distance), z = 1: on to the horizon, w = level
} pc;

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec2 inFlow;
layout(location = 2) in vec2 inAlong;
layout(location = 3) in vec2 inBlend;   // unused since W3.1 (was a river's joined end fade)

layout(location = 0) out vec4 outColor;

// The surface's shape (0.9.3): shared with the caustics it throws (water_caustic.frag).
#include "water_surface.glsl"
#include "water_map.glsl"
#include "water_field.glsl"

void main() {
    g_share = share_of(u.resolution.xy, textureSize(depthTex, 0));
    const float t = u.cam_time.w;
    const vec3 cam = u.cam_time.xyz;
    const bool is_river = pc.river.x > 0.5;

    // Manual depth test, and how much water the eye looks through.
    vec2 suv = gl_FragCoord.xy / u.resolution.xy;
    float d = seen(depthTex, suv).r;
    float frag_dist  = length(inWorldPos - cam);
    float scene_dist = 1e9;
    if (!depth_is_sky(d)) {
        vec4 h = u.inv_view_proj * vec4(suv * 2.0 - 1.0, d, 1.0);
        scene_dist = length(h.xyz / h.w - cam);
    }
    if (scene_dist < frag_dist - 0.05) discard;        // opaque geometry in front
    float thickness = scene_dist - frag_dist;          // water along the ray

    // Still water where another body is the water (the field: priority, then
    // the higher surface) does not show: no ragged mix where two overlap.
    // Before anything else, so the depth pass agrees.
    // Still water's rest position (W5.2: the FFT waves move it sideways): the
    // maps and the waves are looked up there.
    const vec2 rest = is_river ? inWorldPos.xz : inAlong;
    if (!is_river) g_wave_xz = inAlong;
    FieldTap fld = field_tap(rest);
    if (!is_river && pc.river.w > 0.5 && fld.body > 0.5 && abs(fld.body - pc.river.w) > 0.5) discard;
    // A big lake drawn as the grid (W5.1, river.y = -1): only within its shore,
    // the field's signed shore distance (smooth between texels).
    if (!is_river && pc.river.y < -0.5 && (!fld.inside || fld.shore < 0.0)) discard;
    // Still water under the land: its plane goes on below the ground round a lake, where only
    // an eye that is down there too sees it. A little within, for the waterline.
    else if (!is_river && fld.inside && fld.shore < -max(2.0, 1.5 * fld.texel)) discard;
    // From inside the ground no water shows from underneath: the ground is between. (What falls
    // steeply has no underneath.)
    if (u.resolution.w > 0.5 && cam.y < inWorldPos.y &&
        abs(normalize(cross(dFdy(inWorldPos), dFdx(inWorldPos))).y) > 0.5) discard;
    // Dry volumes (W6.2): a boat's hull, a cave -- no water inside.
    for (int i = 0; i < int(u.dry_count.x + 0.5); ++i) {
        vec4 P = vec4(inWorldPos, 1.0);
        vec3 q = vec3(dot(u.dry[i * 4], P), dot(u.dry[i * 4 + 1], P), dot(u.dry[i * 4 + 2], P));
        if (u.dry[i * 4 + 3].x > 0.5 ? dot(q, q) < 1.0 : all(lessThan(abs(q), vec3(1.0)))) discard;
    }
#ifdef WATER_DEPTH_ONLY
    // The depth phase (0.9.40): which water is nearest is settled by the tests
    // above (every discard of this shader is above this line) -- no colour is kept.
    outColor = vec4(0.0);
    return;
#endif

    vec3 V = normalize(cam - inWorldPos);

    // ---- surface normal (water_surface.glsl) ----
    float fade = 1.0 / (1.0 + frag_dist * 0.035);      // far away: calmer, no aliasing
    vec2  flow = inFlow;
    // The look: its own, or the water map's where a river runs into other
    // water -- its current, colour and ripples. Every draw takes it the same
    // way (W3.1), so where two overlap (a river's last metres over the lake or
    // river it joins) both show one surface.
    vec3  deep_col = pc.deep_clarity.rgb, shallow_col = pc.shallow_refl.rgb;
    float clarity0 = pc.deep_clarity.w;
    float riverness = is_river ? 1.0 : 0.0;
    // A lake's current (the field): from where rivers run in to where they run out.
    if (!is_river && fld.body > 0.5 && abs(fld.body - pc.river.w) < 0.5 && dot(fld.flow, fld.flow) > 1e-4) flow = fld.flow;
    // A river where Settle water ran (W4.6, river 2): the way the current it
    // settled on goes, round rocks and through confluences -- with half its
    // change of speed: fast mid-stream against slow banks shears the carried
    // ripples into streaks.
    if (is_river && fld.inside && fld.river > 1.5 && dot(fld.flow, fld.flow) > 1e-6) {
        float sp = mix(length(inFlow), length(fld.flow), 0.5);
        flow = normalize(fld.flow) * sp;
    }
    MapTap m = map_tap(rest);
    if (m.w > 0.0) {
        flow        = mix(flow, m.flow, m.w);
        deep_col    = mix(deep_col, m.deep, m.w);
        shallow_col = mix(shallow_col, m.shallow, m.w);
        clarity0    = mix(clarity0, m.clarity, m.w);
        riverness   = max(riverness, m.w);
    }
    // How deep and how near the shore, in metres (the water field, W3.2): the
    // same from any view. Where the field does not cover this draw (off the
    // terrains, a river's ragged edge), depth along the view stands in.
    const bool own = fld.inside && (is_river ? fld.river > 0.5
                                             : (pc.river.w > 0.5 && abs(fld.body - pc.river.w) < 0.5));
    float swell = own ? swell_shoal(fld.depth) : 1.0;               // as water.vert moves it
    float calm  = own && !is_river ? mix(0.45, 1.0, smoothstep(0.3, 4.0, fld.shore)) : 1.0;   // ripples die down at a shore (not across a narrow river)
    float rfoam;
    const float own_wind = is_river ? kRiverWind : body_wind();
    vec3  N = water_normal_at(inWorldPos, flow, t, fade, riverness, pc.p0.w, own_wind, m.wave_scale, m.w, swell, calm, rfoam);
    if (V.y < 0.0) N = -N;                             // looking up from below
    // ---- the surface from below (W6.1) ----
    // Light leaves the water only within Snell's window, a cone about 48.6
    // degrees from straight up: the sky and what stands above, squeezed into
    // it, the edge brightest with the reflection. Past it the surface is a
    // mirror of the water below (total internal reflection). The water
    // between the eye and here is the underwater pass's (water_under.frag).
    if (V.y < 0.0) {
        vec3  L  = normalize(-u.sun_dir.xyz);
        vec3  I  = -V;                                  // from the eye up to the surface
        // The ripples tip the window's edge in and out pixel by pixel: half
        // their tilt (and less far off) keeps it a soft, moving rim.
        vec3  Nw = normalize(vec3(N.x * 0.5 * fade, N.y, N.z * 0.5 * fade));
        vec3  Rt = refract(I, Nw, 1.333);               // Nw faces the eye
        vec3  ambient = textureLod(envMap, vec3(0.0, 1.0, 0.0), 6.0).rgb;
        vec3  light   = ambient * 0.6 + u.sun_color.xyz * max(L.y, 0.0) * 0.35;
        vec3  inner   = mix(deep_col, shallow_col, 0.35) * light;   // the water below, mirrored
        vec3  col     = inner;
        if (dot(Rt, Rt) > 1e-6) {
            float cos_t = clamp(dot(Rt, -Nw), 0.0, 1.0);
            float F     = 0.02 + 0.98 * pow(1.0 - cos_t, 5.0);
            vec3  above = textureLod(envMap, Rt, 0.5).rgb;
            if (u.resolution.z > 0.5 && scene_dist < 1e8)   // something stands above: the scene behind, bent a little
                above = seen(sceneTex, clamp(suv + Nw.xz * 0.03, vec2(0.001), vec2(0.999))).rgb;
            above += u.sun_color.xyz * pow(max(dot(Rt, L), 0.0), 600.0) * 6.0;   // the sun through the window
            col = mix(above, inner, F);
        }
        outColor = vec4(col, 1.0);
        return;
    }

    vec3 L = normalize(-u.sun_dir.xyz);
    const bool have_scene = u.resolution.z > 0.5;
    float clarity = max(clarity0, 0.05);
    float trans   = exp(-thickness / clarity);         // 1 = see right through
    float ndv     = clamp(dot(N, V), 0.0, 1.0);
    float fresnel = 0.02 + 0.98 * pow(1.0 - ndv, 5.0);
    float rk      = clamp(fresnel * pc.shallow_refl.w, 0.0, 1.0);

    // ---- sky reflection (the fallback where the scene has nothing) ----
    // Seen low, a pixel covers a long stretch of ripples and the reflection
    // averages them: their tilt counts for less (W3.3). Without that, ripples
    // tipping the reflection back and forth across the bright horizon drew
    // thin rings along their contours.
    float graze = smoothstep(0.04, 0.45, abs(V.y));
    vec3  Ne   = normalize(vec3(N.x * mix(0.4, 1.0, graze), N.y, N.z * mix(0.4, 1.0, graze)));
    vec3  R    = reflect(-V, Ne);
    R.y = sqrt(R.y * R.y + 0.0025);                   // never the ground under the horizon; folded softly
    vec3  refl = textureLod(envMap, R, mix(3.0, 1.5, smoothstep(0.05, 0.3, R.y))).rgb;   // the horizon band blurred
    refl = refl / (1.0 + max(max(refl.r, refl.g), refl.b) * 0.15);   // soften the hot sky

    vec3  color;
    float alpha;
    if (have_scene) {
        // ---- refraction: the bed seen through the surface, bent by it ----
        float bend = 0.035 * clamp(thickness, 0.0, 3.0) / (1.0 + frag_dist * 0.05);
        vec2  ruv  = clamp(suv + N.xz * bend, vec2(0.001), vec2(0.999));
        float rd   = seen(depthTex, ruv).r;
        float rthick = thickness;
        if (!depth_is_sky(rd)) {
            vec4 rh = u.inv_view_proj * vec4(ruv * 2.0 - 1.0, rd, 1.0);
            rthick = length(rh.xyz / rh.w - cam) - frag_dist;
        } else rthick = 1e4;
        if (rthick < 0.0) { ruv = suv; rthick = thickness; }   // that tap was in front of the water
        vec3 under = seen(sceneTex, ruv).rgb;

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
        // Seen steeply the surface mirrors two percent: the sky's colour will do there.
        float mirrors = smoothstep(0.03, 0.05, rk);
        if (Rr.y > 0.0 && mirrors > 0.0) {
            // Out from the surface in growing steps (0.4 m to about 1.7 km), then
            // halved back onto the surface it went behind. The ray is a straight line on the
            // way to the screen too: its two ends are carried there, not each step. How far
            // off the scene is at a pixel follows from its depth alone: 1 / (depth * scene.x +
            // scene.y) metres straight ahead. The ray's point there is q.w metres ahead, on the
            // same line of sight; `past`: how many times as far as the scene.
            const int   kSteps = 40;
            vec4 from = u.proj * (u.view * vec4(inWorldPos, 1.0)), way = u.proj * (u.view * vec4(Rr, 0.0));
            vec2 scene = vec2(u.inv_view_proj[2][3], u.inv_view_proj[3][3]);
            float s = 0.4, prev_s = 0.0;
            for (int i = 0; i < kSteps; ++i) {
                vec4 q = from + way * s;
                if (q.w <= 0.0) break;
                vec2 uv = q.xy / q.w * 0.5 + 0.5;
                if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
                float sd = seen(depthTex, uv).r;
                float past = q.w * (sd * scene.x + scene.y);
                if (!depth_is_sky(sd) && past > 1.0) {
                    float ray_d = length(inWorldPos + Rr * s - cam);
                    if (ray_d * (1.0 - 1.0 / past) < (s - prev_s) * 1.5 + 0.3) {
                        float lo = prev_s, hi = s;
                        for (int k = 0; k < 5; ++k) {
                            float mid = 0.5 * (lo + hi);
                            vec4 mq = from + way * mid;
                            vec2 muv = mq.xy / mq.w * 0.5 + 0.5;
                            if (mq.w * (seen(depthTex, muv).r * scene.x + scene.y) > 1.0) { hi = mid; uv = muv; } else lo = mid;
                        }
                        vec2 edge = smoothstep(vec2(0.0), vec2(0.08), uv) * smoothstep(vec2(0.0), vec2(0.08), 1.0 - uv);
                        hit = edge.x * edge.y * (1.0 - smoothstep(0.85, 1.0, float(i) / float(kSteps))) * mirrors;
                        srefl = seen(sceneTex, uv).rgb;
                        break;
                    }
                }
                prev_s = s;
                s *= 1.24;
            }
        }
        refl = mix(refl, srefl, hit);

        color = mix(body, refl, rk);
        if (int(u.debug_view.x + 0.5) == 7) color = body;          // GWS_WATER_DEBUG=7: through the water only
        if (int(u.debug_view.x + 0.5) == 8) color = refl * rk;      // 8: the reflection only
        alpha = 1.0;                                    // the copy is the scene: replace it
    } else {
        vec3 body = mix(deep_col, shallow_col, trans);
        color = mix(body, refl, rk);
        alpha = clamp((1.0 - trans) * 0.92 + rk, 0.0, 1.0);
    }

    vec3 H = normalize(L + V);
    float spec = pow(max(dot(N, H), 0.0), 320.0) * (0.3 + 0.7 * fresnel);
    color += u.sun_color.xyz * spec * 3.0;

    // ---- foam: along the shore, and where a river runs fast ----
    vec2  fp     = inWorldPos.xz * 2.2 - flow * t * 2.2;
    float fn     = ripples(fp) * 0.65 + ripples(fp * 2.7 + vec2(1.3, 4.1)) * 0.35;
    // The shore band by depth and by distance to the shore (W3.2), in metres:
    // the same width from any view (by the view's depth it widened at a
    // grazing look and all but went from above).
    float shore  = own ? max(1.0 - smoothstep(0.04, 0.4, fld.depth), 1.0 - smoothstep(0.5, 1.8, fld.shore))
                       : 1.0 - smoothstep(0.0, 0.45, thickness * max(abs(V.y), 0.25));
    // Lines of foam washing in on still water, broken up, stronger with the swell.
    float wash = 0.0;
    if (own && !is_river) {
        float crest = sin(fld.shore * 2.6 - t * 1.2 + fn * 2.2) * 0.5 + 0.5;
        wash = smoothstep(0.86, 0.98, crest) * (1.0 - smoothstep(0.8, 4.0, fld.shore)) * smoothstep(0.35, 0.6, fn)
             * clamp(0.35 + pc.p0.y * 8.0, 0.35, 1.0) * (1.0 - riverness);
    }
    float rapids = smoothstep(1.4, 3.0, length(flow)) * (is_river ? 0.35 + 0.65 * abs(inAlong.y) : 0.35 * riverness);
    float foam   = clamp(smoothstep(0.52, 0.72, fn) * shore + wash + smoothstep(0.55, 0.75, fn) * rapids, 0.0, 1.0) * fade;
    foam = max(foam, clamp(rfoam * (0.55 + 0.45 * fn), 0.0, 0.85));   // the white of a fresh ring
    color = mix(color, vec3(0.85, 0.88, 0.88) * (0.35 + 0.65 * max(dot(vec3(0.0, 1.0, 0.0), L), 0.0)), foam * 0.85);
    alpha = max(alpha, foam * 0.9);

    // The very edge of thin water fades out, so banks do not show a seam: over
    // the first centimetres of vertical depth (W3.2; was depth along the view,
    // a hard line at a grazing look).
    alpha *= smoothstep(0.0, 0.08, thickness * max(abs(V.y), 0.05));
    outColor = vec4(color, alpha);
    // GWS_WATER_DEBUG: the field's channels.
    int dv = int(u.debug_view.x + 0.5);
    // GWS_WATER_DEBUG=12: open water's grid level (W5.1), its quads' edges dark.
    if (dv == 12 && pc.node.w > 0.5) {
        vec3 lc = fract(vec3(0.13, 0.47, 0.71) * (pc.lod.w + 1.0) * 3.1) * 0.75 + 0.25;
        vec2 q = fract((inWorldPos.xz - pc.node.xy) / pc.node.z);
        vec2 e = smoothstep(vec2(0.0), fwidth(q) * 1.5, min(q, 1.0 - q));
        outColor = vec4(lc * mix(0.45, 1.0, min(e.x, e.y)), 1.0);
        return;
    }
    // The editor's depth view (W4.5): shallow light, deep dark, a line every
    // metre (bolder every 5 m), over the water as it looks.
    if (dv == 11 && fld.inside && fld.level > -1e4) {
        float dd = max(fld.depth, 0.0);
        vec3 ramp = mix(vec3(0.62, 0.96, 0.80), vec3(0.12, 0.52, 0.90), smoothstep(0.0, 3.0, dd));
        ramp = mix(ramp, vec3(0.06, 0.08, 0.38), smoothstep(3.0, 15.0, dd));
        float aa = max(fwidth(dd), 1e-3);
        float line1 = 1.0 - smoothstep(aa * 0.6, aa * 1.6, abs(fract(dd + 0.5) - 0.5));
        float line5 = 1.0 - smoothstep(aa * 0.9, aa * 2.4, abs(fract(dd / 5.0 + 0.5) - 0.5) * 5.0);
        vec3 c = mix(color, ramp, 0.8);
        c = mix(c, vec3(1.0), max(line1 * 0.45, line5 * 0.85));
        outColor = vec4(c, max(alpha, 0.9));
        return;
    }
    if (dv == 9 || dv == 10) {   // the swell alone, the ripples alone
        float rf2;
        vec3 Nd = dv == 9 ? water_normal_at(inWorldPos, flow, t, fade, riverness, pc.p0.w, own_wind, m.wave_scale, m.w, swell, 0.0, rf2)
                          : water_normal_at(inWorldPos, flow, t, fade, riverness, pc.p0.w, own_wind, m.wave_scale, m.w, 0.0, calm, rf2);
        outColor = vec4(clamp(0.5 + Nd.x * 4.0, 0.0, 1.0), 0.0, clamp(0.5 + Nd.z * 4.0, 0.0, 1.0), 1.0); return;
    }
    if (dv == 5) { outColor = vec4(clamp(0.5 + N.x * 4.0, 0.0, 1.0), 0.0, clamp(0.5 + N.z * 4.0, 0.0, 1.0), 1.0); return; }   // the normal's tilt, x4
    if (dv == 6) { outColor = vec4(fract(thickness), clamp(thickness / 20.0, 0.0, 1.0), 0.3, 1.0); return; }   // depth along the view
    if (dv >= 1 && dv <= 4 && fld.inside) {
        vec3 dc;
        if (dv == 1)      dc = vec3(0.5 + 0.5 * clamp(flow / 2.0, -1.0, 1.0), clamp(length(flow) / 3.0, 0.0, 1.0)).xzy;
        else if (dv == 2) dc = vec3(fract(fld.shore / 5.0), clamp(fld.shore / 50.0, 0.0, 1.0), 0.2);
        else if (dv == 3) dc = vec3(clamp(fld.depth / 10.0, 0.0, 1.0), fract(fld.depth), 0.3);
        else              dc = fract(vec3(0.37, 0.61, 0.83) * (fld.body + 3.0 * fld.river)) * 0.8 + 0.2;
        outColor = vec4(dc, 1.0);
    }
}
