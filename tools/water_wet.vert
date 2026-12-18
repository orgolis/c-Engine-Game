#version 450
// The wet shore (W3.4): one triangle over the screen; water_wet.frag finds the
// ground under each pixel.
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
