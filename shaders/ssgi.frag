#version 450

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outFragColor;

// A21：屏幕空间间接光（SSGI）。
// 只读全局集合里的 G-Buffer 与 SSAO 结果 —— 这几个 binding 在 set 0 里原本就有，
// 所以这一遍不需要自己的描述符集，也就不需要往全局集合里加 binding。
layout(set = 0, binding = 2) uniform sampler2D texPosition;
layout(set = 0, binding = 3) uniform sampler2D texNormal;
layout(set = 0, binding = 4) uniform sampler2D texAlbedo;
layout(set = 0, binding = 6) uniform sampler2D texSSAO;

layout(push_constant) uniform SsgiPush {
    mat4 viewProjection;
    vec4 params;    // x=半径(世界单位) y=强度 z=样本数 w=开关
    vec4 screen;    // xy = 1/尺寸，zw = 尺寸
} pc;

void main()
{
    // 关掉时输出中性 1.0（等价于「间接光没有颜色偏置」），和 SSAO 的处理一致：
    // 这一遍永远执行，开关下沉到着色器，避免 lighting 采到一张没人写过的瞬时图。
    if (pc.params.w < 0.5) {
        outFragColor = vec4(1.0);
        return;
    }

    vec4 normalSample = texture(texNormal, inUV);
    // .w 是 SSAO 策略掩码（0 = 地形/网格/天空盒不参与），长度为 0 是本引擎的天空标记。
    if (length(normalSample.xyz) < 0.1) {
        outFragColor = vec4(1.0);
        return;
    }

    vec3 N = normalize(normalSample.xyz);
    vec3 P0 = texture(texPosition, inUV).xyz;

    int count = int(clamp(pc.params.z, 4.0, 32.0));
    float radius = max(pc.params.x, 0.01);
    // 逐像素旋转采样方向，把 8~16 个样本摊开成一圈；不旋转会看到规则的点阵。
    float rot = fract(sin(dot(inUV, vec2(12.9898, 78.233))) * 43758.5453) * 6.2831853;

    vec3 up = abs(N.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 T = normalize(cross(up, N));
    vec3 B = cross(N, T);

    vec3 sum = vec3(0.0);
    float weightSum = 0.0;

    for (int i = 0; i < count; ++i)
    {
        // 黄金角螺旋：样本在圆盘上均匀铺开，且低样本数时也不会出现条纹。
        float angle = rot + float(i) * 2.39996323;
        float r = radius * sqrt((float(i) + 0.5) / float(count));
        vec3 offset = T * (cos(angle) * r) + B * (sin(angle) * r) + N * (r * 0.5);

        vec4 clip = pc.viewProjection * vec4(P0 + offset, 1.0);
        if (clip.w <= 1e-4) continue;
        vec2 uv = (clip.xy / clip.w) * 0.5 + 0.5;
        if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0) continue;

        vec4 sampleNormal = texture(texNormal, uv);
        if (length(sampleNormal.xyz) < 0.1) continue;

        vec3 Ps = texture(texPosition, uv).xyz;
        vec3 d = Ps - P0;
        float dist = length(d);
        if (dist < 1e-4 || dist > radius * 2.0) continue;

        float ndl = max(dot(N, d / dist), 0.0);
        if (ndl <= 0.0) continue;

        // 被采样本本身在暗处，它渗出来的间接光也少：用它的 SSAO 值当权重，
        // 这样 SSGI 和 SSAO 是同一套可见性假设，两遍不会互相打架。
        float occlusion = texture(texSSAO, uv).r;
        float w = ndl * occlusion / (1.0 + dist * dist);
        sum += texture(texAlbedo, uv).rgb * w;
        weightSum += w;
    }

    // 只保留颜色的"色偏"，亮度归一化到 1：直接乘反照率会把环境整体压暗，
    // 那不是间接光渗出，是把场景关灯。归一化后乘回去只改变色相，能量守恒。
    vec3 gathered = weightSum > 1e-4 ? sum / weightSum : vec3(1.0);
    float luma = max(dot(gathered, vec3(0.2126, 0.7152, 0.0722)), 1e-3);
    vec3 tint = clamp(gathered / luma, vec3(0.0), vec3(3.0));
    outFragColor = vec4(tint, 1.0);
}
