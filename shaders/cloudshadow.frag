#version 450

// A27 云影投射：把体积云积分成一张俯视的「透射率」图（1 = 太阳照得到）。
//
// 为什么不直接往 CSM 阴影图里画云：CSM 存的是「沿光线到最近表面的距离」，
// 云是半透明体积，只贡献衰减不贡献距离，硬塞进去会把几何阴影一起污染。
// 所以单独一张 512^2 的 R8 图，覆盖相机周围一块正方形区域（默认 8192 m），
// 由 lighting.frag 沿太阳方向把片元投到云层中线再采样它。
//
// 每纹素沿垂直方向积一遍光学厚度，风和云的高度廓线与 cloud.frag 用同一套公式，
// 免得「看到的云」和「云投下的影子」对不上。

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(set = 1, binding = 1) uniform sampler3D uNoise;

layout(push_constant) uniform CloudShadowPush
{
    vec4 params0; // x=coverage y=density z=baseHeight w=thickness
    vec4 params1; // x=windSpeed y=extinction z=steps w=worldSize
    vec4 params2; // x=timeSeconds y=centerX z=centerZ w=snap
} pc;

// 与 cloud.frag 的 heightProfile 同构（那里读 push.params0，这里读 pc.params0）。
float heightProfile(float y)
{
    float h = clamp((y - pc.params0.z) / max(pc.params0.w, 1.0), 0.0, 1.0);
    return smoothstep(0.0, 0.10, h) * (1.0 - smoothstep(0.60, 1.0, h));
}

float sampleDensity(vec3 p)
{
    if (p.y < pc.params0.z || p.y > pc.params0.z + pc.params0.w)
        return 0.0;

    float speed = pc.params1.x;
    vec3 wind = vec3(pc.params2.x * speed, 0.0, pc.params2.x * speed * 0.35) * 0.00055;
    vec4 n = texture(uNoise, p * 0.00055 + wind);
    // 与 cloud.frag 的 sampleDensity 保持同一套（决策 233）：7 倍频细节侵蚀 +
    // 云底权重更强的侵蚀，否则阴影图还是按「实心灰板」算，和看到的云对不上。
    vec4 d = texture(uNoise, p * 0.00055 * 7.0 + wind * 7.0 + vec3(0.37, 0.11, 0.73));

    float coverage = clamp(pc.params0.x * mix(0.62, 1.22, n.a), 0.0, 1.0);
    float threshold = 1.0 - coverage;
    float shape = n.r * 0.85 + n.b * 0.15;
    float hp = clamp((p.y - pc.params0.z) / max(pc.params0.w, 1.0), 0.0, 1.0);
    float erosion = mix(0.62, 0.10, smoothstep(0.0, 0.55, hp));
    shape -= erosion * d.g;
    shape += (d.b - 0.5) * 0.22;
    float density = smoothstep(threshold, threshold + 0.18, shape);
    density *= mix(0.45, 1.0, mix(n.g, d.g, 0.5));
    return density * heightProfile(p.y) * pc.params0.y;
}

void main()
{
    // 纹素中心 -> 世界 XZ。CPU 侧把 center 吸到整数纹素上，风一吹云影才跟着走而不是整图抖。
    float worldSize = max(pc.params1.w, 1.0);
    vec2 worldXZ = pc.params2.yz + (inUV - 0.5) * worldSize;

    const int kMaxSteps = 24;
    int steps = clamp(int(pc.params1.z), 1, kMaxSteps);
    float stepHeight = max(pc.params0.w, 1.0) / float(steps);

    float tau = 0.0;
    for (int i = 0; i < kMaxSteps; ++i)
    {
        if (i >= steps)
            break;
        float y = pc.params0.z + (float(i) + 0.5) * stepHeight;
        tau += sampleDensity(vec3(worldXZ.x, y, worldXZ.y)) * stepHeight;
    }

    // tau 是「密度 x 米」的光学厚度，乘一个消光系数换成覆盖度。
    float coverage = 1.0 - exp(-max(tau, 0.0) * max(pc.params1.y, 0.0));

    // R8 通道存透射率：1 = 太阳照得到，0 = 完全挡住。
    outColor = vec4(clamp(1.0 - coverage, 0.0, 1.0), 0.0, 0.0, 1.0);
}
