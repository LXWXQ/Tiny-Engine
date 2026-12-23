#version 450
// ===========================================================================
// 生灵（FaunaPass）片元着色器：简化的前向着色，沿用全局 UBO 的光照约定
// （与 vegetation.frag / pond.frag 同源：ambientLightColor.x 是环境光强度，
//  lightColor.rgb * lightColor.w 是太阳/月亮颜色，夜间/风暴气候带随环境光一起压暗）。
// 法线按「朝向相机」翻转，所以薄片（翼、鳍）与不规则绕序的三角形都能正确受光。
// 远处叠加一层基于环境贴图地平线的空气透视，避免鸟群在远山前显得贴片。
// ===========================================================================

layout(location = 0) in vec3 inColor;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inWorldPos;
layout(location = 3) in float inSelfLit;
layout(location = 4) in float inAlpha;
layout(location = 5) in float inMaterial;

layout(set = 0, binding = 0) uniform GlobalUbo {
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
} ubo;

layout(set = 0, binding = 1) uniform sampler2D environmentMap;

layout(push_constant) uniform FaunaPush {
    vec4 timeMode;
    vec4 fade;
} push;

layout(location = 0) out vec4 outColor;

const vec2 kInvAtan = vec2(0.1591, 0.3183);

vec2 sampleSphericalMap(vec3 v)
{
    return vec2(atan(v.z, v.x) * kInvAtan.x + 0.5,
                0.5 - asin(clamp(v.y, -1.0, 1.0)) * kInvAtan.y);
}

void main()
{
    const vec3 toCamera = ubo.cameraPos.xyz - inWorldPos;
    const float dist = length(toCamera);
    const vec3 V = toCamera / max(dist, 1e-4);

    vec3 N = normalize(inNormal);
    if (dot(N, V) < 0.0)
        N = -N;

    const vec3 L = normalize(-ubo.lightDirection.xyz);
    const vec3 sunTint = ubo.lightColor.rgb * ubo.lightColor.w;
    const float ambientScale = max(ubo.ambientLightColor.x, 0.0);

    // 半包裹漫反射：毛皮/羽毛的过渡更柔和，背光面不会死黑
    const float wrap = clamp((dot(N, L) + 0.45) / 1.45, 0.0, 1.0);
    const vec3 skyAmbient = mix(vec3(0.42, 0.47, 0.56), vec3(0.78, 0.80, 0.78), clamp(N.y * 0.5 + 0.5, 0.0, 1.0));
    vec3 color = inColor * (skyAmbient * ambientScale * 0.92 + sunTint * wrap * 0.95);

    if (inMaterial < 0.5)
    {
        // 鱼：水下观察，略偏青并压一点高光
        color *= vec3(0.86, 0.95, 0.94);
    }
    else if (inMaterial < 1.5)
    {
        // 鸟：羽毛边缘略提亮
        color *= 1.04;
    }

    color = mix(color, inColor * 1.6, clamp(inSelfLit, 0.0, 1.0));

    // 空气透视：远处渐隐到环境贴图地平线色（随环境光压暗）
    const vec3 Vd = normalize(inWorldPos - ubo.cameraPos.xyz);
    const vec3 horizon = textureLod(environmentMap, sampleSphericalMap(normalize(vec3(Vd.x, -0.06, Vd.z))), 4.0).rgb * ubo.ambientLightColor.x;
    const float fogAmount = clamp(1.0 - exp(-max(dist - 70.0, 0.0) * 0.00055), 0.0, 0.85);
    color = mix(color, horizon, fogAmount);

    outColor = vec4(color, clamp(inAlpha, 0.0, 1.0));
}