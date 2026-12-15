#version 450

#extension GL_EXT_nonuniform_qualifier : require

// 决策 119：UV 是按包围盒投影出来的归一化坐标（一个物体 = 0..1），乘这个系数才看得见图案。
// 资产 v2 带上真 UV 之后，这里改回 1.0。
#ifndef TINY_MESHLET_UV_TILING
#define TINY_MESHLET_UV_TILING 1.0
#endif

// P6-3 装配：这批簇在几何 pass 的渲染作用域里画，所以必须按槽位写满
// Position / Normal / Albedo / PBR / Velocity 五个附件，否则延迟光照读不到。
//
// 决策 117：材质与法线接进来。之前这里是探针着色 —— tint 当反照率、法线恒为
// (0,0,1)、粗糙度写死 0.6、速度恒 0，所以替换臂只能看形状，没法跟普通绘制比。
// 现在：法线取世界位置的屏幕导数（资产 v1 没有法线段），反照率/金属度/粗糙度
// 读全局 set 的材质因子表（与 mrt.frag 的 MaterialFactorBlock 同一份数据），
// 雾由延迟光照按 G-Buffer 位置算，所以只要位置写对就自动一致。
layout(location = 0) in vec3 vWorldPosition;
layout(location = 1) in vec3 vWorldNormal;
layout(location = 2) in vec2 vUv;
// 决策 128：与 mrt.vert 的 fragCurrClip / fragPrevClip 同一套数据，片元里做差出速度。
layout(location = 3) in vec4 vCurrClip;
layout(location = 4) in vec4 vPrevClip;
// P6-5（可见性缓冲）：簇号由顶点阶段的 flat 输出带过来。
layout(location = 5) flat in uint vCluster;

// 决策 119：set 1 = 渲染器的材质贴图集（与 mrt.frag 的 4 个 bindless 数组同一布局），
// 剔除状态因此挪到 set 2（见 meshlet.vert）。normalMaps 这一步不用（mrt.frag 里也关着）。
layout(set = 1, binding = 0) uniform sampler2D albedoMaps[];
layout(set = 1, binding = 1) uniform sampler2D normalMaps[];
layout(set = 1, binding = 2) uniform sampler2D metallicMaps[];
layout(set = 1, binding = 3) uniform sampler2D roughnessMaps[];

// 布局与 mrt.frag 的 MaterialFactorBlock 完全一致：
// 下标 matId * 2 = baseColor，matId * 2 + 1 = (metallic, roughness, ...)。
layout(set = 0, binding = 10) readonly buffer MaterialFactorBlock {
    vec4 factors[];
} materialFactors;

// P6-5（可见性缓冲接线）：set 2 binding 2 = 每簇第一段索引的起点（MeshletRenderPath 的 indexBase 表），
// binding 3 = R32_UINT 可见性图（VisibilityBuffer）。簇内三角形号 = 全局原始号 - 该簇起点。
layout(std430, set = 2, binding = 2) readonly buffer ClusterIndexBase {
    uint indexBase[];
} clusterIndexBase;
layout(set = 2, binding = 3, r32ui) uniform writeonly uimage2D visibilityImage;

layout(push_constant) uniform PushConstants
{
    mat4 viewProjection;
    vec4 tint;
    vec4 positionScale;
    vec4 positionBias;
    // x = 材质槽位，y > 0.5 表示槽位有效；无效时退回 tint 探针着色。
    vec2 material;
    // P6-5：> 0.5 时片元把 (簇号, 簇内三角形号) 写进可见性图；<= 0.5 一个像素都不碰。
    float visibilityWrite;
} pc;

layout(location = 0) out vec4 outPosition;
layout(location = 1) out vec4 outNormal;
layout(location = 2) out vec4 outAlbedo;
layout(location = 3) out vec4 outPBR;
layout(location = 4) out vec2 outVelocity;

void main()
{
    // 决策 127 归因探针：`-DTINY_CHEAP_FRAG` 时不算导数法线、不采样贴图，只写常量，
    // 用来把几何耗时拆成「片元着色」与「光栅 / 附件写」两半。
#ifdef TINY_CHEAP_FRAG
    vec3 normal = vec3(0.0, 1.0, 0.0);
#else
    // 决策 120：资产 v2 带逐顶点法线（vWorldNormal 已由 VS 转到世界空间）；
    // 没有属性段的 v1 资产里它是 0，这时退回世界位置的屏幕导数（逐面法线）。
    vec3 normal = vWorldNormal;
    if (dot(normal, normal) > 1.0e-8)
    {
        normal = normalize(normal);
    }
    else
    {
        normal = cross(dFdx(vWorldPosition), dFdy(vWorldPosition));
        normal = (dot(normal, normal) > 1.0e-20) ? normalize(normal) : vec3(0.0, 1.0, 0.0);
    }
    if (normal.y < 0.0)
    {
        normal = -normal;
    }
#endif

    vec3 albedo = pc.tint.rgb;
    float metallic = 0.0;
    float roughness = 0.6;
#ifndef TINY_CHEAP_FRAG
    if (pc.material.y > 0.5)
    {
        const uint matId = uint(pc.material.x + 0.5);
        // 与 mrt.frag 同口径：albedo = 贴图 × baseColorFactor；metallic 取 B、roughness 取 G，再乘因子。
        const vec2 uv = vUv * TINY_MESHLET_UV_TILING;
        albedo = texture(albedoMaps[nonuniformEXT(matId)], uv).rgb * materialFactors.factors[matId * 2u].rgb;
        const vec2 metalRough = materialFactors.factors[matId * 2u + 1u].xy;
        metallic = texture(metallicMaps[matId], uv).b * metalRough.x;
        roughness = clamp(texture(roughnessMaps[matId], uv).g * metalRough.y, 0.04, 1.0);
    }
#endif

    outPosition = vec4(vWorldPosition, 1.0);
    outNormal = vec4(normal, 1.0);
    outAlbedo = vec4(albedo, 1.0);
    outPBR = vec4(metallic, max(roughness, 0.04), 0.0, 1.0);
    // 决策 128：半分辨率 NDC 差值 = UV 增量（与 mrt.frag:559 同口径）。
    if (vCurrClip.w > 1e-5 && vPrevClip.w > 1e-5)
        outVelocity = (vCurrClip.xy / vCurrClip.w - vPrevClip.xy / vPrevClip.w) * 0.5;
    else
        outVelocity = vec2(0.0);

    // P6-5：可见性缓冲（与 VisibilityBuffer.h 的编码一致，决策 101）——
    // 最高位 present，簇号 15 位，簇内三角形号 16 位。空像素保持 0（清屏由调用方负责）。
    if (pc.visibilityWrite > 0.5)
    {
        const uint kVisPresentBit = 1u << 31u;
        const uint clusterTriangleBase = clusterIndexBase.indexBase[vCluster] / 3u;
        const uint globalPrimitive = uint(gl_PrimitiveID);
        // run 合并臂的 firstIndex 可能不为 0：此时按「全局原始号」口径减簇起点，越界统一夹到 0。
        const uint localTriangle = (globalPrimitive >= clusterTriangleBase)
            ? min(globalPrimitive - clusterTriangleBase, 124u)
            : 0u;
        const uint encoded = kVisPresentBit | ((vCluster & 0x7FFFu) << 16u) | (localTriangle & 0xFFFFu);
        imageStore(visibilityImage, ivec2(gl_FragCoord.xy), uvec4(encoded, 0u, 0u, 0u));
    }
}
