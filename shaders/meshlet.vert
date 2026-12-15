#version 450

#ifdef TINY_CLUSTER_STATE
// 决策 115：单命令臂的顶点压到 8 字节 = 3 x uint16 量化位置 + 1 x uint16 簇号。
layout(location = 0) in uvec4 inPacked;
// 决策 119：UV 也塞进顶点表（资产 v1 没有 UV 段，init 里按包围盒 XZ 投影成 uint16）。
layout(location = 1) in vec2 inUv;
// 决策 120：资产 v2 的逐顶点法线（int8 归一化），全 0 表示没有属性段。
layout(location = 2) in vec4 inNormalPacked;
#else
layout(location = 0) in vec3 inPosition;
#endif

layout(push_constant) uniform PushConstants
{
    mat4 viewProjection;
    vec4 tint;
#ifdef TINY_CLUSTER_STATE
    vec4 positionScale;   // (max - min) / 65535
    vec4 positionBias;    // min
#endif
} pc;

layout(location = 0) out vec3 vWorldPosition;
layout(location = 1) out vec3 vWorldNormal;
layout(location = 2) out vec2 vUv;
// 决策 128：velocity 在片元里按「本帧 / 上一帧」的裁剪位置做差，与 mrt.frag:559 同口径。
layout(location = 3) out vec4 vCurrClip;
layout(location = 4) out vec4 vPrevClip;
// P6-5（可见性缓冲）：把簇号带到片元阶段，与 gl_PrimitiveID 一起拼成可见性像素。
layout(location = 5) flat out uint vCluster;

#ifdef TINY_CLUSTER_STATE
// 决策 111 探针（④ 全索引单命令）：本变体的顶点表已经按簇展开，每个顶点带自己的
// 簇号，剔除状态（cluster_cull.comp 的 state[]）直接在这里读。
// 不可见簇的顶点全部压到同一个裁剪空间点：三角形面积为零，光栅化不产生片元，
// 于是「一条命令画全表」不再需要 CPU 端逐簇写命令。
// 决策 119：set 1 让给材质贴图集，剔除状态挪到 set 2。
layout(std430, set = 2, binding = 0) readonly buffer ClusterState { uint state[]; };
layout(std140, set = 2, binding = 1) uniform MeshletViewData
{
    mat4 normalMatrix;              // 物体空间法线 -> 世界
    mat4 prevViewProjectionModel;   // 决策 128：上一帧的 projection * view * model
} viewData;
const uint kStateVisible = 1u << 0;
const uint kStateEmitted = 1u << 1;
#endif

void main()
{
    // 先清零：逐簇臂（没有 TINY_CLUSTER_STATE）不做替换绘制，速度保持 0。
    vCurrClip = vec4(0.0);
    vPrevClip = vec4(0.0);
#ifdef TINY_CLUSTER_STATE
    const uint inCluster = inPacked.w;
    vCluster = inCluster;
    const vec3 inPosition = pc.positionBias.xyz + vec3(inPacked.xyz) * pc.positionScale.xyz;
    vUv = inUv;
#else
    vUv = vec2(0.0);
    vCluster = 0u;
#endif
    vWorldPosition = inPosition;
    // v1 的 clusters.idx 还没有法线段，先用常量法线：等 P6-1v2 把法线带进来再换成逐顶点法线。
#ifdef TINY_CLUSTER_STATE
    // 资产 v2 带逐顶点法线时用真法线（物体空间 -> 世界），否则留 0 让片元着色器退回逐面导数。
    const vec3 objectNormal = inNormalPacked.xyz;
    vWorldNormal = (dot(objectNormal, objectNormal) > 1e-4) ? normalize(mat3(viewData.normalMatrix) * objectNormal)
                                                           : vec3(0.0);
#else
    vWorldNormal = vec3(0.0, 0.0, 1.0);
#endif
#ifdef TINY_CLUSTER_STATE
    // 要的是「本帧该画的那一批」= visible & emitted：visible 只是过了视锥，LOD 选中的是
    // emitted（cluster_cull.comp 的 stageSelect：emit = visible && !parentDead && agg >= level）。
    // 只测 visible 会把被父级 LOD 顶替掉的簇也画出来，等于多画一层细节，图更满、时间也不可比。
    if ((state[inCluster] & (kStateVisible | kStateEmitted)) != (kStateVisible | kStateEmitted))
    {
        gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
#endif
    gl_Position = pc.viewProjection * vec4(inPosition, 1.0);
#ifdef TINY_CLUSTER_STATE
    vCurrClip = gl_Position;
    vPrevClip = viewData.prevViewProjectionModel * vec4(inPosition, 1.0);
#endif
}
