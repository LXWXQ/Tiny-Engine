#version 450

// 决策 235：天空球（借鉴 UE 的 SkyAtmosphere / 太阳盘 / 前向散射光晕）。
// 顶点复用 skybox_mrt.vert：inUVW = 球的局部坐标，视线方向 = normalize(inUVW)。
// 输出约定：outAlbedo 写线性 HDR 天空色；outPBR.a = 0.5 是「天空球」标记，
//   lighting.frag 见到它直接原样透传 outColor = albedo（不吃距离雾、不叠大气散射 /
//   日盘；日盘与光晕全部在这里算完）。outNormal = 0 让 SSAO / TAA 把它当天空处理。

layout(location = 0) in vec3 inUVW;

layout(location = 0) out vec4 outPosition;
layout(location = 1) out vec4 outNormal;
layout(location = 2) out vec4 outAlbedo;
layout(location = 3) out vec4 outPBR;
layout(location = 4) out vec2 outVelocity;

layout(set = 0, binding = 0) uniform GlobalUbo {
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
    float numLights;
    float exposure;
    mat4 previousProjectionView;
    mat4 shadowMatrices[3];
    vec4 shadowCascadeSplits;
    vec4 shadowParams;
    vec4 fogParams;
    vec4 shadowFilterParams;
    vec4 clusterParams;
    mat4 vsmMatrices[4];
    vec4 vsmLevels[4];
    vec4 vsmParams;
    vec4 debugFlags;
    vec4 fogParams2;
    vec4 stochasticLightParams;
    // 决策 235：x = 贴图亮度倍率, y = 贴图朝向（弧度）, z = 饱和度, w = 光晕强度
    vec4 skyParams;
    // 决策 235：x = cos(太阳半顶角), y = 日盘亮度缩放, z = 光晕锐度, w = 地平线以下收敛强度
    vec4 skyDisk;
} ubo;

layout(set = 0, binding = 22) uniform sampler2D skyTexture;

const vec2 kInvAtan = vec2(0.15915494, 0.31830989);
// UE SkyAtmosphereComponent.cpp：EarthMieAnisotropy = 0.8
const float kMieAnisotropy = 0.8;

// 等距柱状投影（与 skybox_mrt.frag / ibl_equirect_to_cube.frag 同一套方向约定：
// 贴图顶部 = 天顶，v = 0.5 - asin(y)/PI）。
vec2 EquirectUv(vec3 v)
{
    return vec2(atan(v.z, v.x) * kInvAtan.x + 0.5,
                0.5 - asin(clamp(v.y, -1.0, 1.0)) * kInvAtan.y);
}

// UE ParticipatingMediaCommon.ush HenyeyGreensteinPhase：
//   Numer = 1 - g^2, Denom = 1 + g^2 + 2g*cosTheta, 返回 Numer / (4*PI*Denom^1.5)。
// 这里除以 cosTheta = 1 处的值归一化，结果落在 [0, 1]，直接当"光晕强度"用。
float MieHaloFactor(float cosTheta, float g)
{
    const float g2 = g * g;
    const float denomAtSun = 1.0 + g2 - 2.0 * g;
    const float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1.0e-4);
    return pow(denomAtSun / denom, 1.5);
}

void main()
{
    const vec3 dir = normalize(inUVW);

    // 贴图朝向：绕 Y 轴旋转 skyParams.y（弧度）。
    const float yawCos = cos(ubo.skyParams.y);
    const float yawSin = sin(ubo.skyParams.y);
    const vec3 sampleDir = vec3(yawCos * dir.x - yawSin * dir.z, dir.y,
                                yawSin * dir.x + yawCos * dir.z);

    // 等距柱状采样 + 接缝修复（同 skybox_mrt.frag：手动导数把跨 +-PI 的那一份折回来）。
    const vec2 skyUv = EquirectUv(sampleDir);
    vec2 dx = dFdx(skyUv);
    vec2 dy = dFdy(skyUv);
    dx.x -= round(dx.x);
    dy.x -= round(dy.x);
    vec3 sky = textureGrad(skyTexture, skyUv, dx, dy).rgb;

    // 地平线以下：贴图下半球是草地/泥土，直接露出来会和地形打架。
    // 把 dir.y < 0 的像素在 0.08 弧度内收敛到地平线那一圈的颜色（skyDisk.w = 强度，0 = 不处理）。
    const float below = clamp(-dir.y / 0.08, 0.0, 1.0) * clamp(ubo.skyDisk.w, 0.0, 1.0);
    if (below > 0.0)
    {
        vec3 horizonDir = vec3(sampleDir.x, 0.0, sampleDir.z);
        if (dot(horizonDir, horizonDir) < 1.0e-6)
            horizonDir = vec3(1.0, 0.0, 0.0);
        const vec3 horizon = textureLod(skyTexture, EquirectUv(normalize(horizonDir)), 0.0).rgb;
        sky = mix(sky, horizon, below);
    }

    // 饱和度（0 = 灰）+ 亮度倍率。
    const float luma = dot(sky, vec3(0.2126, 0.7152, 0.0722));
    sky = mix(vec3(luma), sky, clamp(ubo.skyParams.z, 0.0, 2.0));
    sky *= max(ubo.skyParams.x, 0.0);

    // 太阳：ubo.lightDirection 是光的传播方向，太阳在 -lightDirection。
    const vec3 sunDir = normalize(-ubo.lightDirection.xyz);
    const float sunMax = max(max(ubo.lightColor.x, ubo.lightColor.y), max(ubo.lightColor.z, 1.0e-4));
    const vec3 sunTint = ubo.lightColor.xyz / sunMax;
    const float cosTheta = dot(dir, sunDir);
    const float cosHalfApex = clamp(ubo.skyDisk.x, 0.0, 1.0);
    const float horizonFade = smoothstep(-0.02, 0.05, dir.y) * smoothstep(-0.05, 0.02, sunDir.y);

    // 日盘（UE SkyAtmosphereCommon.ush GetLightDiskLuminance / SkyAtmosphereRendering.cpp）：
    //   SoftEdge = saturate((ViewDotLight - CosHalfApex) / (1 - CosHalfApex))
    //   盘亮度 = 缩放 * SoftEdge，缩放上限 9.6（对齐 r.atmosphere.sunScale 的日盘钳位）。
    if (cosHalfApex < 0.9999 && cosTheta > cosHalfApex)
    {
        const float softEdge = clamp((cosTheta - cosHalfApex) / max(1.0 - cosHalfApex, 1.0e-6), 0.0, 1.0);
        sky += sunTint * (softEdge * min(max(ubo.skyDisk.y, 0.0), 9.6) * horizonFade);
    }

    // 前向散射光晕：HG(g = 0.8) 峰，skyParams.w = 强度，skyDisk.z = 锐度（指数，越小越散开）。
    if (ubo.skyParams.w > 0.0)
    {
        const float sharpness = max(ubo.skyDisk.z, 0.05);
        const float halo = pow(MieHaloFactor(max(cosTheta, 0.0), kMieAnisotropy), sharpness);
        sky += sunTint * (halo * ubo.skyParams.w * horizonFade);
    }

    outAlbedo = vec4(sky, 1.0);
    outNormal = vec4(0.0);
    outPosition = vec4(ubo.cameraPos.xyz + dir * 10000.0, 1.0);
    outPBR = vec4(0.0, 0.0, 0.0, 0.5);
    outVelocity = vec2(0.0);
}
