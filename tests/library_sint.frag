#version 450

layout(location = 0) out ivec4 output_color;

void main()
{
    output_color = ivec4(-1, -2, 3, 4);
}
