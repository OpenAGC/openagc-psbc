#version 450
#extension GL_EXT_multiview : require

layout(location = 0) out vec4 color;

void main()
{
    color = gl_ViewIndex == 0u ? vec4(1.0, 0.0, 0.0, 1.0) :
                                vec4(0.0, 0.0, 1.0, 1.0);
}
