#version 450
// The lines of View > Show (vulkan_debug_lines.h): one instance a line, a vertex at either end.
layout(location = 0) in vec3 inA;
layout(location = 1) in vec3 inB;
layout(location = 2) in vec4 inColour;

layout(push_constant) uniform Push {
    mat4 view_proj;
    float linear_out;     // 1: the picture holds linear light, 0: what the screen shows
} pc;

layout(location = 0) flat out vec4 outColour;

void main() {
    gl_Position = pc.view_proj * vec4(gl_VertexIndex == 0 ? inA : inB, 1.0);
    // The colours are given as they are to look on the screen.
    vec3 c = inColour.rgb;
    vec3 light = mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
    outColour = vec4(mix(c, light, pc.linear_out), inColour.a);
}
