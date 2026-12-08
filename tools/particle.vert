// Particle billboard vertex stage (3.9): world-space quads, colour baked in;
// the shape, a seed and an image's frame ride along for the fragment stage.
#version 450
layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec4 in_color;
layout(location = 3) in vec2 in_extra;   // x: shape (+32: a strip), y: a per-particle seed
layout(location = 4) in vec4 in_tex;     // x: image + 1 (0 none), y: frame, z: columns, w: rows
layout(location = 5) in vec4 in_tex2;    // x: motion image + 1, y: its strength, z: frames, w: 1 looping

layout(push_constant) uniform Push { mat4 view_proj; vec4 params; vec4 sun; vec4 sun_color; } pc;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec2 v_extra;
layout(location = 3) flat out vec4 v_tex;
layout(location = 4) flat out vec4 v_tex2;

void main() {
    v_uv    = in_uv;
    v_color = in_color;
    v_extra = in_extra;
    v_tex   = in_tex;
    v_tex2  = in_tex2;
    gl_Position = pc.view_proj * vec4(in_pos, 1.0);
}
