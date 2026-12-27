#version 450
// A character for motion_object.frag: where its corners are, and where they were in the pose
// of the last frame. GWS_RIGID: an object that keeps its shape, which needs only the first.
layout(push_constant) uniform PC {
    mat4 mvp;
    mat4 model;
} pc;
layout(location = 0) in vec3 inPosition;
layout(location = 0) out vec3 outWorldPos;
#ifndef GWS_RIGID
layout(location = 1) in vec3 inBefore;
layout(location = 1) out vec3 outBefore;     // in the world too, as if the character stood where it does now
#endif

void main() {
    outWorldPos = (pc.model * vec4(inPosition, 1.0)).xyz;
#ifndef GWS_RIGID
    outBefore   = (pc.model * vec4(inBefore, 1.0)).xyz;
#endif
    gl_Position = pc.mvp * vec4(inPosition, 1.0);
}
