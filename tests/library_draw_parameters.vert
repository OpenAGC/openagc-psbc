#version 450
#extension GL_ARB_shader_draw_parameters : require

void main()
{
    int value = gl_BaseVertexARB + gl_BaseInstanceARB + gl_DrawIDARB;
    gl_Position = vec4(float(value), 0.0, 0.0, 1.0);
}
