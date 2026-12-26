#version 450
// The lines of View > Show, over the finished picture. One behind something is faint, not hidden.
layout(binding = 0) uniform sampler2D uDepth;      // the scene's, maybe of another size than the picture

layout(location = 0) flat in vec4 inColour;
layout(location = 0) out vec4 outColour;

layout(push_constant) uniform Push {
    layout(offset = 72) vec2 one_over_size;        // of the picture
} pc;

void main() {
    // Nearer is greater (depth.glsl). The farthest of the points around counts, so that a line
    // that lies on a surface or runs along its edge is not seen as one behind it.
    vec2 uv = gl_FragCoord.xy * pc.one_over_size;
    float scene = textureLod(uDepth, uv, 0.0).r;
    scene = min(scene, textureLodOffset(uDepth, uv, 0.0, ivec2( 1,  0)).r);
    scene = min(scene, textureLodOffset(uDepth, uv, 0.0, ivec2(-1,  0)).r);
    scene = min(scene, textureLodOffset(uDepth, uv, 0.0, ivec2( 0,  1)).r);
    scene = min(scene, textureLodOffset(uDepth, uv, 0.0, ivec2( 0, -1)).r);
    bool behind = gl_FragCoord.z < scene * 0.995;
    outColour = vec4(inColour.rgb, inColour.a * (behind ? 0.25 : 1.0));
}
