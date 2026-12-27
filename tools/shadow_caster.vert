#version 450
// GWS_SHAPE: only the shape, for what has no holes cut out by its picture.
layout(location = 0) in vec3 inPosition;
layout(push_constant) uniform PC { mat4 mvp; } pc;
#ifndef GWS_SHAPE
layout(location = 2) in vec2 inUV;
layout(location = 0) out vec2 outUV;
#endif
void main() {
#ifndef GWS_SHAPE
    outUV = inUV;
#endif
    gl_Position = pc.mvp * vec4(inPosition, 1.0);
}
