#version 450

layout(vertices = 3) out;
layout(set = 0, binding = 0, std430) buffer HullProbe {
    vec4 position[3];
} hull_probe;

void main()
{
    gl_out[gl_InvocationID].gl_Position =
        gl_in[gl_InvocationID].gl_Position;
    hull_probe.position[gl_InvocationID] =
        gl_in[gl_InvocationID].gl_Position;
    if (gl_InvocationID == 0) {
        gl_TessLevelOuter[0] = 2.0;
        gl_TessLevelOuter[1] = 2.0;
        gl_TessLevelOuter[2] = 2.0;
        gl_TessLevelInner[0] = 2.0;
    }
}
