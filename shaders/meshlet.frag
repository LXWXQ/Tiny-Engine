#version 450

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

// 布局与 mrt.frag 的 MaterialFactorBlock 完全一致：
// 下标 matId * 2 = baseColor，matId * 2 + 1 = (metallic, roughness, ...)。
layout(set = 0, binding = 10) readonly buffer MaterialFactorBlock {
    vec4 factors[];
} materialFactors;

layout(push_constant) uniform PushConstants
{
    mat4 viewProjection;
    vec4 tint;
    vec4 positionScale;
    vec4 positionBias;
    // x = 材质槽位，y > 0.5 表示槽位有效；无效时退回 tint 探针着色。
    vec2 material;
} pc;

layout(location = 0) out vec4 outPosition;
layout(location = 1) out vec4 outNormal;
layout(location = 2) out vec4 outAlbedo;
layout(location = 3) out vec4 outPBR;
layout(location = 4) out vec2 outVelocity;

void main()
{
    // 资产 v1 没有法线段（见 meshlet.vert 的注释）：用世界位置的屏幕导数算几何法线。
    // 对高度场这一类几何它与逐顶点法线差别很小，比恒定的 (0,0,1) 强得多。
    vec3 normal = cross(dFdx(vWorldPosition), dFdy(vWorldPosition));
    if (dot(normal, normal) > 1.0e-20)
    {
        normal = normalize(normal);
    }
    else
    {
        normal = normalize(vWorldNormal);
    }
    if (normal.y < 0.0)
    {
        normal = -normal;
    }

    vec3 albedo = pc.tint.rgb;
    float metallic = 0.0;
    float roughness = 0.6;
    if (pc.material.y > 0.5)
    {
        const uint matId = uint(pc.material.x + 0.5);
        albedo = materialFactors.factors[matId * 2u].rgb;
        const vec2 metalRough = materialFactors.factors[matId * 2u + 1u].xy;
        metallic = metalRough.x;
        roughness = metalRough.y;
    }

    outPosition = vec4(vWorldPosition, 1.0);
    outNormal = vec4(normal, 1.0);
    outAlbedo = vec4(albedo, 1.0);
    outPBR = vec4(metallic, max(roughness, 0.04), 0.0, 1.0);
    outVelocity = vec2(0.0);
}
