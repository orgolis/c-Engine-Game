// Particle billboard fragment stage (3.9): soft disc, glow, ragged smoke, a lit
// orb, a hollow shell, turbulent fire, a thin ring, a star flare, a lightning
// crackle, a crystal shard or a wispy tendril; covering smoke is lit by the sun,
// soft where it meets the scene, premultiplied. Or an image: a frame of a flipbook
// sheet from the effects' atlas, blended into the next (bent along a motion-vector
// sheet when it has one). Strips (ribbons, trails) take the same shapes across them.
#version 450
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec2 v_extra;
layout(location = 3) flat in vec4 v_tex;
layout(location = 4) flat in vec4 v_tex2;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D u_depth;   // the scene's depth (read-only this pass)
layout(set = 0, binding = 1) uniform sampler2D u_atlas;   // every effect image, packed (linear values)
layout(set = 0, binding = 2) uniform Rects { vec4 rect[128]; } u_rects;   // each image's place: u, v, width, height
// params: x, y the projection's [2][2] and [3][2] (depth -> distance), z 1 / soft distance, w 1 when depth is bound
// sun: xyz the direction sunlight travels, w 1 when set; sun_color: rgb its colour, a the ambient share
layout(push_constant) uniform Push { mat4 view_proj; vec4 params; vec4 sun; vec4 sun_color; } pc;

float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float vnoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), u.x), mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), u.x), u.y);
}
float fbm(vec2 p) {
    float s = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) { s += a * vnoise(p); p = p * 2.03 + vec2(17.1, 9.2); a *= 0.5; }
    return s;
}
float dist(float z) { float den = z + pc.params.x; return pc.params.y / (abs(den) < 1e-12 ? 1e-12 : den); }   // depth -> distance along the view (any sign convention)

// A frame `k` of image `img`'s sheet at `uv` (0..1 in the frame, y down the image).
vec2 frame_uv(int img, float k, vec2 uv) {
    float cols = max(1.0, v_tex.z), rows = max(1.0, v_tex.w);
    vec2 cell = vec2(mod(k, cols), floor(k / cols));
    vec4 r = u_rects.rect[clamp(img, 0, 127)];
    return r.xy + (cell + clamp(uv, vec2(0.002), vec2(0.998))) / vec2(cols, rows) * r.zw;
}
vec4 sheet(int img, float k, vec2 uv, vec2 gx, vec2 gy) {
    return textureGrad(u_atlas, frame_uv(img, k, uv), gx, gy);
}

void main() {
    bool  strip = v_extra.x > 31.5;       // a ribbon or a trail: x across it, y along it
    float kindf = strip ? v_extra.x - 32.0 : v_extra.x;
    vec2  d = strip ? vec2(v_uv.x * 2.0 - 1.0, fract(v_uv.y) * 2.0 - 1.0) : v_uv * 2.0 - 1.0;
    float r = strip ? d.x * d.x : dot(d, d);
    int   kind0 = int(kindf + 0.5);
    int   img = int(v_tex.x + 0.5) - 1;
    if (!strip && img < 0 && r > 1.0 && kind0 != 8 && kind0 != 10) discard;   // outside the disc: no square corners
    float shape;
    vec3  tint = vec3(1.0);               // shading on its colour (an orb's light, fire's heat)
    int   kind = kind0;
    float seed = v_extra.y;
    if (kind == 1) {
        // Glow: a hot core fading out smoothly (fire, flashes, sparks of light).
        shape = (exp(-r * 4.0) - 0.0183) / 0.9817;
    } else if (kind == 2) {
        // Smoke and dust: a ragged puff, turned by its seed, so neighbours
        // merge into a cloud instead of reading as separate discs.
        float a = seed * 6.2831853;
        vec2 q = mat2(cos(a), -sin(a), sin(a), cos(a)) * d;
        float n = fbm(q * 1.9 + seed * 41.0);
        float body = smoothstep(1.0, 0.15, r);
        shape = body * smoothstep(0.2, 0.75, n * 0.9 + body * 0.45);
        if (v_color.a < 0.0 && pc.sun.w > 0.5) {
            // Lit by the sun: a puffy normal from the disc and its noise, light on the
            // side facing the sun, the ambient share in its shadow, a little
            // light passing through thin edges.
            float nb = fbm(q * 3.1 + seed * 13.0);
            vec3 nrm = normalize(vec3(d * 0.9 + (vec2(n, nb) - 0.5) * 0.8, sqrt(max(0.0, 1.0 - r)) + 0.25));
            vec3 to_sun = normalize(-pc.sun.xyz);
            vec3 vs = normalize(vec3(dot(to_sun, vec3(1.0, 0.0, 0.0)), to_sun.y, 0.6));
            float lit = max(0.0, dot(nrm, vs));
            float through = (1.0 - body) * 0.35;
            tint = pc.sun_color.a + pc.sun_color.rgb * (lit * 0.85 + through);
        }
    } else if (kind == 3) {
        // Orb: a ball -- a clean round edge and light on it. Giving light it is
        // brightest at its middle (a sun, an energy orb); covering, it is lit from
        // above like a solid sphere.
        float nz = sqrt(1.0 - r);
        float edge = smoothstep(1.0, 0.86, r);
        float swirl = fbm(d * 2.6 + seed * 37.0);
        if (v_color.a >= 0.0) {
            shape = edge * (0.3 + 0.7 * nz) * (0.8 + 0.4 * swirl);
        } else {
            shape = edge;
            float l = max(0.0, dot(vec3(d.x, d.y, nz), normalize(vec3(-0.35, 0.65, 0.68))));
            tint = vec3(0.4 + 0.8 * l) * (0.85 + 0.3 * swirl);
        }
    } else if (kind == 4) {
        // Shell: a hollow sphere, bright at its rim (a shockwave, a bubble, a shield).
        float nz = sqrt(1.0 - r);
        float edge = smoothstep(1.0, 0.94, r);
        float ripple = 0.85 + 0.3 * fbm(d * 3.0 + seed * 23.0);
        shape = edge * (pow(1.0 - nz, 2.5) * 1.1 + 0.06) * ripple;
    } else if (kind == 5) {
        // Fire: a flame -- upright (not turned by its seed), thinning into ragged
        // tongues towards its top, turbulent inside: hot streaks, darker edges.
        float n = fbm(vec2(d.x * 2.2, d.y * 1.3 - seed * 9.0) + seed * 31.0);
        float n2 = fbm(d * 4.7 + seed * 17.0);
        float taper = r + max(d.y, 0.0) * 0.55 * (1.2 - n);
        float body = smoothstep(1.0, 0.05, taper);
        shape = body * smoothstep(0.32, 0.78, n * 0.9 + body * 0.42);
        tint = vec3(0.5 + 1.0 * n2 * body);
    } else if (kind == 6) {
        // Ring: a thin ring with a faint fill (flat on the ground: a shockwave).
        float rr = sqrt(r);
        float x = (rr - 0.86) / 0.07;
        shape = exp(-x * x) + 0.08 * (1.0 - r);
    } else if (kind == 7) {
        // Flare: a hot point with a four-armed star (a glint, a sparkle, a lens flare).
        float a = seed * 1.5708;
        vec2 q = mat2(cos(a), -sin(a), sin(a), cos(a)) * d;
        float arms = exp(-abs(q.x) * 28.0) * (1.0 - abs(q.y)) + exp(-abs(q.y) * 28.0) * (1.0 - abs(q.x));
        shape = exp(-r * 18.0) + 0.55 * arms * (1.0 - r);
    } else if (kind == 8) {
        // Lightning: a jagged, crackling line along the quad (with `streak`: along
        // its motion), a bright core in a faint glow, different every particle.
        float y = d.y * 0.5 + 0.5;
        float off = (fbm(vec2(y * 5.0, seed * 53.0)) - 0.5) * 0.9 + (vnoise(vec2(y * 23.0, seed * 7.0)) - 0.5) * 0.25;
        float x = abs(d.x - off);
        float ends = smoothstep(0.0, 0.08, y) * smoothstep(1.0, 0.92, y);
        shape = (exp(-x * 45.0) * 1.4 + exp(-x * 14.0) * 0.2) * ends * (1.0 - d.x * d.x);
    } else if (kind == 9) {
        // Shard: a crisp crystal -- a long diamond with a lit facet and a dark one
        // (ice, glass, gems), turned by its seed.
        float a = seed * 6.2831853;
        vec2 q = mat2(cos(a), -sin(a), sin(a), cos(a)) * d;
        float k = abs(q.x) * 2.2 + abs(q.y);
        shape = smoothstep(1.0, 0.9, k);
        tint = vec3(q.x > 0.0 ? 1.25 : 0.6) * (0.85 + 0.3 * (1.0 - k));
    } else if (kind == 10) {
        // Wisp: a thin, wavering tendril (magic, steam, spirit trails).
        float y = d.y * 0.5 + 0.5;
        float wave = sin(y * 7.0 + seed * 40.0) * 0.25 + (fbm(vec2(y * 3.0, seed * 19.0)) - 0.5) * 0.5;
        float x = abs(d.x - wave * (1.0 - abs(d.y)));
        shape = exp(-x * x * 26.0) * (1.0 - d.y * d.y) * (1.0 - d.x * d.x) * (0.75 + 0.5 * fbm(d * 3.3 + seed * 11.0));
    } else {
        float f = 1.0 - r;
        shape = f * f;                    // the soft disc
    }
    if (img >= 0) {
        // An image: this frame of its sheet, blended into the next. With a motion
        // sheet, each frame is pushed along its motion towards the moment between
        // them, so few frames still move smoothly.
        vec2 uv = vec2(v_uv.x, 1.0 - (strip ? fract(v_uv.y) : v_uv.y));
        float frames = max(1.0, v_tex2.z);
        float f = v_tex.y, f0 = floor(f), t = f - f0;
        float f1 = v_tex2.w > 0.5 ? mod(f0 + 1.0, frames) : min(f0 + 1.0, frames - 1.0);
        vec4 rr = u_rects.rect[clamp(img, 0, 127)];
        vec2 scale = rr.zw / vec2(max(1.0, v_tex.z), max(1.0, v_tex.w));
        vec2 cont = v_uv * scale;   // unwrapped: no mip seam where tiles wrap
        vec2 gx = dFdx(cont), gy = dFdy(cont);
        int mimg = int(v_tex2.x + 0.5) - 1;
        vec2 u0 = uv, u1 = uv;
        if (mimg >= 0) {
            vec2 m0 = sheet(mimg, f0, uv, gx, gy).rg * 2.0 - 1.0;
            vec2 m1 = sheet(mimg, f1, uv, gx, gy).rg * 2.0 - 1.0;
            u0 = uv - m0 * t * v_tex2.y;
            u1 = uv + m1 * (1.0 - t) * v_tex2.y;
        }
        vec4 c = mix(sheet(img, f0, u0, gx, gy), sheet(img, f1, u1, gx, gy), t);
        shape = c.a * (strip ? 1.0 : smoothstep(1.0, 0.98, max(abs(d.x), abs(d.y))));
        tint = pow(c.rgb, vec3(2.2));     // the atlas holds sRGB colours in a linear image
    }
    // Soft where it meets the scene: no hard line where smoke sinks into the ground.
    if (pc.params.w > 0.5) {
        float scene = dist(texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r);
        float me = dist(gl_FragCoord.z);
        shape *= clamp((scene - me) * pc.params.z, 0.0, 1.0);
    }
    // Premultiplied, blended (ONE, ONE_MINUS_SRC_ALPHA). Alpha above zero adds
    // light (fire, sparks: nothing behind is covered); alpha below zero covers
    // what is behind by that much (smoke, dust).
    float cov = abs(v_color.a) * shape;
    out_color = vec4(v_color.rgb * tint * cov, v_color.a < 0.0 ? cov : 0.0);
}
