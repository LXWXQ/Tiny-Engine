#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inColor;     // r = canopy mask (tree), g = shade, b = shadow disc flag
layout(location = 2) in vec3 inNormal;
layout(location = 3) in vec2 inUV;

// Instance buffer (binding 1): 3 vec4 values.
layout(location = 4) in vec4 instancePositionScale; // xyz = world position, w = world height (m)
layout(location = 5) in vec4 instanceRotationTint;  // x = yaw, y = width multiplier, z = phase, w = tint
layout(location = 6) in vec4 instanceColor;         // rgb = tint, a = grass priority / tree type (0 conifer, 1 broadleaf)

layout(location = 0) out vec3 fragWorldPos;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec2 fragUV;
layout(location = 3) out vec3 fragTint;
layout(location = 4) out float fragShade;
layout(location = 5) out float fragCanopy;
layout(location = 6) out float fragShadowDisc;
layout(location = 7) out float fragLocalY;
layout(location = 8) out float fragPhase;
layout(location = 9) out float fragTreeType;

layout(set = 0, binding = 0) uniform GlobalUbo {
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
} ubo;

layout(push_constant) uniform Push {
    vec4 timeWind;   // x=time, y=wind strength, z=mode (0 grass, 1 tree), w=grass draw radius
    vec4 grassColor;
    vec4 treeColor;
    vec4 trunkColor;
} push;

float hash21(vec2 p)
{
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

void main()
{
    const bool isTree = push.timeWind.z > 0.5;
    const float yaw = instanceRotationTint.x;
    const float widthMul = instanceRotationTint.y;
    const float phase = instanceRotationTint.z;

    // --- 每株树的形态随机：高矮、扭转、倾斜，全部由「实例世界位置哈希」驱动 (per-tree) ---
    float stretch = 1.0;
    float twist = 0.0;
    vec2 lean = vec2(0.0);
    if (isTree)
    {
        const float cellHash = hash21(instancePositionScale.xz * 1.37 +
                                      vec2(phase * 17.3, phase * 9.1));
        const float seedA = fract(cellHash * 0.73 + phase * 7.31);
        const float seedB = fract(seedA * 53.7 + cellHash * 1.31);
        const float seedC = fract(seedA * 17.3 + seedB * 2.7);
        stretch = mix(0.80, 1.24, seedA);
        twist = (seedB - 0.5) * 1.30;
        const float leanAngle = seedC * 6.2831853;
        lean = vec2(cos(leanAngle), sin(leanAngle)) * mix(0.02, 0.17, seedB);
    }

    vec3 local = inPosition;
    const float localY = clamp(local.y, 0.0, 1.35);
    local.xz *= widthMul;
    local.y *= stretch;
    if (isTree)
    {
        const float tw = twist * clamp(localY, 0.0, 1.0);
        const float ct = cos(tw);
        const float st = sin(tw);
        local.xz = vec2(ct * local.x - st * local.z, st * local.x + ct * local.z);
        local.xz += lean * localY * localY * 1.6;
    }
    local *= instancePositionScale.w;

    const float c = cos(yaw);
    const float s = sin(yaw);
    vec3 rotated;
    rotated.x = c * local.x - s * local.z;
    rotated.y = local.y;
    rotated.z = s * local.x + c * local.z;
    vec3 world = rotated + instancePositionScale.xyz;

    // --- 风：草整簇尖部摆（带大尺度阵风波），树只有树冠摆（树干刚体）---
    const float heightT = clamp(inPosition.y, 0.0, 1.0);
    float weight;
    if (isTree)
        weight = (heightT * 0.9 + 0.1) * max(inColor.r, 0.0) * 0.30;
    else
        weight = pow(heightT, 1.5) * 0.30;

    const float t = push.timeWind.x;
    const float wind = push.timeWind.y;
    const float gust = 0.65 + 0.35 * sin(t * 0.37 + world.x * 0.021 + world.z * 0.017);
    const float sway = sin(t * 1.7 + phase * 6.2831853 + world.x * 0.35 + world.z * 0.27);
    const float flutter = sin(t * 3.1 + phase * 11.0 + world.x * 0.9 + world.z * 0.7);
    world.x += (sway * 0.18 + flutter * 0.05) * wind * weight * gust;
    world.z += cos(t * 1.3 + phase * 4.7 + world.x * 0.21) * wind * weight * 0.55 * gust;

    vec3 n = inNormal;
    if (isTree)
    {
        const float cn = cos(yaw + twist);
        const float sn = sin(yaw + twist);
        n = vec3(cn * inNormal.x - sn * inNormal.z, inNormal.y, sn * inNormal.x + cn * inNormal.z);
    }
    else
    {
        n = vec3(c * inNormal.x - s * inNormal.z, inNormal.y, s * inNormal.x + c * inNormal.z);
    }

    fragWorldPos = world;
    fragNormal = normalize(n);
    fragUV = inUV;
    fragTint = instanceColor.rgb;
    fragShade = inColor.g;
    fragCanopy = inColor.r;
    fragShadowDisc = inColor.b;
    fragLocalY = localY;
    fragPhase = phase;
    fragTreeType = instanceColor.a;

    gl_Position = ubo.projectionView * vec4(world, 1.0);
}
