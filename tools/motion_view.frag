#version 450
// The motion of the picture as colours, over the finished one (the live switch MotionView).
// Grey: it stands still. Redder: it goes right, greener: down.
layout(set = 0, binding = 0) uniform sampler2D motionMap;
layout(push_constant) uniform PC {
    vec2 one_over_size;      // of the picture drawn into
    vec2 strength;           // colour for the whole screen's width and height
} pc;
layout(location = 0) out vec4 outColour;

void main() {
    const vec2 m = textureLod(motionMap, gl_FragCoord.xy * pc.one_over_size, 0.0).rg * pc.strength;
    outColour = vec4(clamp(vec3(0.5 + m.x, 0.5 + m.y, 0.5), 0.0, 1.0), 1.0);
}
