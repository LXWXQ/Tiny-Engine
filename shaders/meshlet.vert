#version 450
// P6-3 装配第一步：整批簇的间接绘制。
// 每个簇一条 VkDrawIndexedIndirectCommand：
//   firstIndex   = cluster.indexOffset（索引缓冲里的元素偏移）
//   indexCount   = triangleCount * 3
//   vertexOffset = cluster.vertexOffset（顶点缓冲里的元素偏移，簇局部索引靠它归位）
//   firstInstance= 0（不走 drawIndirectFirstInstance，避免改全局 feature）
layout(location = 0) in vec3 inPosition;

layout(push_constant) uniform PushConstants
{
    mat4 viewProjection;
    vec4 tint;
} pc;

void main()
{
    gl_Position = pc.viewProjection * vec4(inPosition, 1.0);
}