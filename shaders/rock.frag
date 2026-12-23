#version 450

// F6-08 岩石片元着色器：三平面映射（世界空间无 UV 接缝）+ 反照率/法线/粗糙度，
// 写入与植被相同的 5 个 G-Buffer 目标，后续光照 / SSAO / SSGI / 雾全部通用。
layout(set = 0, binding = 0) uniform GlobalUbo {
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
} ubo;

// 绑定 0 = 反照率（sRGB）；绑定 1 = 法线（Linear 相机空间）+ 粗糙度在 A 通道。
// 由 RockPass 按"变体 -> 贴图套"在绘制时切描述符集合（A 套 Rock058 / B 套 Rock030）。
layout(set = 1, binding = 0) uniform sampler2D albedoTex;
layout(set = 1, binding = 1) uniform sampler2D normalRoughTex;

layout(location = 0) in vec3 fragWorldPos;
layout(location = 1) in vec3 fragNormal;
layout(location = 2) in vec3 fragAO;
layout(location = 3) in vec3 fragTint;

layout(location = 0) out vec4 outPosition;
layout(location = 1) out vec4 outNormal;
layout(location = 2) out vec4 outAlbedo;
layout(location = 3) out vec4 outPBR;
layout(location = 4) out vec2 outVelocity;

const float kTexScale = 0.55;   // 1 / 1.82 m：贴图每 1.8 m 铺一次

void main()
{
    const vec3 n = normalize(fragNormal);
    vec3 w = pow(abs(n), vec3(4.0));
    w /= max(w.x + w.y + w.z, 1e-4);

    const vec3 p = fragWorldPos * kTexScale;
    const vec4 nX = texture(normalRoughTex, p.zy);
    const vec4 nY = texture(normalRoughTex, p.xz);
    const vec4 nZ = texture(normalRoughTex, p.xy);

    vec3 albedo = texture(albedoTex, p.zy).rgb * w.x
                + texture(albedoTex, p.xz).rgb * w.y
                + texture(albedoTex, p.xy).rgb * w.z;

    // 三平面法线：whiteout 混合（每个投影把切线法线的 z 乘到对应几何法线分量上）。
    const vec3 tX = nX.xyz * 2.0 - 1.0;
    const vec3 tY = nY.xyz * 2.0 - 1.0;
    const vec3 tZ = nZ.xyz * 2.0 - 1.0;
    const vec3 bx = vec3(n.x * tX.z, n.y + tX.y, n.z + tX.x);
    const vec3 by = vec3(n.x + tY.x, n.y * tY.z, n.z + tY.y);
    const vec3 bz = vec3(n.x + tZ.x, n.y + tZ.y, n.z * tZ.z);
    const vec3 blended = normalize(bx * w.x + by * w.y + bz * w.z);

    const float roughness = clamp(nX.a * w.x + nY.a * w.y + nZ.a * w.z, 0.25, 1.0);

    albedo *= fragTint * fragAO;

    outPosition = vec4(fragWorldPos, 1.0);
    outNormal = vec4(blended, 1.0);          // a = ssaoMask（岩石参与遮蔽）
    outAlbedo = vec4(albedo, 1.0);
    outPBR = vec4(0.0, roughness, 0.0, 1.0);
    outVelocity = vec2(0.0);
}