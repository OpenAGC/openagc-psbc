#version 450
layout(constant_id = 7) const float scale = 1.0;
const vec2 positions[3] = vec2[3](
    vec2(-0.5, -0.5), vec2(0.5, -0.5), vec2(0.0, 0.5));
void main() {
    gl_Position = vec4(positions[gl_VertexIndex] * scale, 0.0, 1.0);
}
