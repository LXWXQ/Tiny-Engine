#version 450

layout(location = 0) in vec3 inPosition;

layout(push_constant) uniform PushConstants
{
    mat4 viewProjection;
    vec4 tint;
} pc;

layout(location = 0) out vec3 vWorldPosition;
layout(location = 1) out vec3 vWorldNormal;

void main()
{
    vWorldPosition = inPosition;
    // v1 的 clusters.idx 还没有法线段，先用常量法线：等 P6-1v2 把法线带进来再换成逐顶点法线。
    vWorldNormal = vec3(0.0, 0.0, 1.0);
    gl_Position = pc.viewProjection * vec4(inPosition, 1.0);
}