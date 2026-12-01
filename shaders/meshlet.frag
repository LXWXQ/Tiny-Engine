#version 450
layout(push_constant) uniform PushConstants
{
    mat4 viewProjection;
    vec4 tint;
} pc;

layout(location = 0) out vec4 outColor;

void main()
{
    outColor = pc.tint;
}