#version 450

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outFragColor;

// 只用到全局集合里的 G-Buffer 位置/法线（set = 0）
layout(set = 0, binding = 2) uniform sampler2D texPosition;
layout(set = 0, binding = 3) uniform sampler2D texNormal;

layout(set = 1, binding = 0) uniform SSAOUbo {
    mat4 projection;
    mat4 view;
    vec4 samples[64];
    int kernelSize;
    float radius;
    float bias;
    float enabled;
    vec4 contactParams;   // x = 半径, y = 强度（A9）
    vec4 gtaoParams;      // x = 方向数, y = 每侧步数, z = 开关, w = 强度（A16）
} ubo;

layout(set = 1, binding = 1) uniform sampler2D texNoise;

// ---- A16（决策 194）：GTAO（地平线法）----
// 与旧核的区别：旧核在半球里撒点判"遮挡次数"，GTAO 在每个方位角上找地平线仰角，
// 再按弧长比例算可见度。前者对采样分布敏感（同一场景换核大小就换明暗），
// 后者是几何量，换方向数/步数只影响噪声不影响均值 —— 判据「对差 ≤ 6%」靠的就是这点。

float GtaoInterleavedGradient(vec2 pixelPos)
{
    return fract(52.9829189 * fract(dot(pixelPos, vec2(0.06711056, 0.00583715))));
}

vec2 GtaoProjectUv(vec3 viewSpacePos)
{
    const vec4 clip = ubo.projection * vec4(viewSpacePos, 1.0);
    return (clip.xy / max(abs(clip.w), 1e-5)) * 0.5 + 0.5;
}

// 单侧地平线搜索：返回该侧最大仰角余弦（-1 = 完全开阔，1 = 采样点就在法线正上方）
float GtaoHorizon(vec3 viewPos, vec3 N, vec3 axis, int steps, float radius)
{
    float horizon = -1.0;
    for (int i = 1; i <= steps; ++i)
    {
        const float t = radius * (float(i) / float(steps));
        const vec2 uv = GtaoProjectUv(viewPos + axis * t);
        if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) break;
        const vec3 sampleWorld = texture(texPosition, uv).xyz;
        if (dot(sampleWorld, sampleWorld) < 1e-8) break;          // 天空：这条光线出场景了
        const vec3 delta = (ubo.view * vec4(sampleWorld, 1.0)).xyz - viewPos;
        const float dist = length(delta);
        if (dist < 1e-5) continue;                                // 自采样（同一像素）
        horizon = max(horizon, dot(delta / dist, N));
    }
    return horizon;
}

float GtaoVisibility(vec3 viewPos, vec3 N, vec3 T, vec3 B, int directions, int steps, float radius, float jitter)
{
    const float sliceStep = 6.2831853 / float(directions);
    float visibility = 0.0;
    for (int d = 0; d < directions; ++d)
    {
        const float phi = (float(d) + jitter) * sliceStep;
        const vec3 axis = normalize(T * cos(phi) + B * sin(phi));
        const float hPos = GtaoHorizon(viewPos, N, axis, steps, radius);
        const float hNeg = GtaoHorizon(viewPos, N, -axis, steps, radius);
        // 余弦加权弧长积分：单侧可见度 = ∫_{asin h}^{π/2} cos t dt = 1 - h（h < 0 时截到 1）。
        // 这是 Lambert 意义上的正确权重；均匀弧长会把遮蔽压低一半，均值对不上旧核。
        visibility += 0.5 * (clamp(1.0 - hPos, 0.0, 1.0) + clamp(1.0 - hNeg, 0.0, 1.0));
    }
    return clamp(visibility / float(directions), 0.0, 1.0);
}

void main()
{
    // D-2 修正：enabled 的判断必须放在最前面，而且**不能用 pass.setEnabled()
    // 来关闭 SSAO**。
    //
    // 原因：ssao 这张图是渲染图 createTexture 出来的瞬时资源，每帧从
    // UNDEFINED 布局开始（内容不被保证）。如果关 SSAO 时把整个 Pass 跳过，
    // 这张图整帧就没人写 —— 而 lighting.frag 里的 `ambient *= ssao` 是无条件
    // 执行的，于是环境光会被乘以一片未定义内容（实测表现为画面忽明忽暗）。
    // 验证层抓不到这个：从 UNDEFINED 转出来本身是合法的。
    //
    // 正确做法：Pass 永远执行，关闭时在着色器里输出中性白（1.0 = 无遮蔽），
    // 这样"关闭 SSAO"和"SSAO 输出 1.0"是同一个语义。
    if (ubo.enabled < 0.5) {
        outFragColor = vec4(1.0);
        return;
    }

    // G-Buffer 里存的是「世界空间」法线。
    // 长度为 0 是本引擎约定的"非几何"标记（天空盒写的就是 0），用来跳过遮蔽计算。
    vec4 normalSample = texture(texNormal, inUV);
    vec3 normalWorld = normalSample.xyz;
    // .w is an SSAO policy mask: 0 = terrain / grid / skybox opt out.
    if (normalSample.w < 0.5 || length(normalWorld) < 0.1) {
        outFragColor = vec4(1.0);
        return;
    }

    vec2 screenSize = textureSize(texPosition, 0);
    vec2 noiseScale = screenSize / 4.0;

    vec3 posWorld = texture(texPosition, inUV).xyz;

    // =================================================================
    // 关键修正：遮挡判断必须在「视图空间」进行。
    //
    // 原实现在世界空间直接比较 z —— 那只有当相机恰好朝向 -Z 时才成立，
    // 相机一转，遮蔽就随朝向乱变（侧面失效、地面出现方向性条纹）。
    // 正确做法：把位置和法线都转到视图空间，再比较视图空间的深度。
    // =================================================================
    vec3 viewPos = (ubo.view * vec4(posWorld, 1.0)).xyz;
    vec3 N       = normalize((ubo.view * vec4(normalWorld, 0.0)).xyz);

    // 视图空间 TBN：用 4x4 噪声纹理绕法线随机旋转，打散规则采样花纹
    vec3 randomVec = texture(texNoise, inUV * noiseScale).xyz;
    vec3 tangent   = normalize(randomVec - N * dot(randomVec, N));
    vec3 bitangent = cross(N, tangent);
    mat3 TBN       = mat3(tangent, bitangent, N);

    float occlusion = 0.0;
    // 采样核容量 64，与 C++ 侧 SSAOPass::generateSampleKernel() 保持一致
    int actualKernelSize = clamp(ubo.kernelSize, 1, 64);

    if (ubo.gtaoParams.z > 0.5)
    {
        // A16：高档走 GTAO。方向/步数来自 r.gtao.directions / r.gtao.steps。
        const int directions = clamp(int(ubo.gtaoParams.x), 2, 16);
        const int gtaoSteps  = clamp(int(ubo.gtaoParams.y), 2, 32);
        // 每像素一个低频抖动量：把"方向切分"的规则花纹打散成噪声，再由 TAA 抹平
        const float jitter = GtaoInterleavedGradient(gl_FragCoord.xy + inUV * 512.0);
        const float gtaoAo = GtaoVisibility(viewPos, N, tangent, bitangent, directions, gtaoSteps, ubo.radius, jitter);
        occlusion = mix(1.0, gtaoAo, clamp(ubo.gtaoParams.w, 0.0, 1.0));
    }
    else
    {
    for (int i = 0; i < actualKernelSize; ++i)
    {
        // 半球采样点（视图空间）
        vec3 samplePos = viewPos + (TBN * ubo.samples[i].xyz) * ubo.radius;

        // 用 projection（而不是 projectionView）投影回屏幕
        vec4 offset = ubo.projection * vec4(samplePos, 1.0);
        if (offset.w <= 0.0001) continue;            // 采样点落在相机后方或相机平面上
        vec3 ndc = offset.xyz / offset.w;
        vec2 sampleUV = ndc.xy * 0.5 + 0.5;          // Vulkan NDC -> UV（y 轴同为向下，无需翻转）

        if (sampleUV.x < 0.0 || sampleUV.x > 1.0 || sampleUV.y < 0.0 || sampleUV.y > 1.0) continue;

        // 该屏幕像素上"实际几何"的视图空间深度
        vec3 sampleWorld  = texture(texPosition, sampleUV).xyz;
        float sampleViewZ = (ubo.view * vec4(sampleWorld, 1.0)).z;

        // 视图空间相机朝 -Z：z 越大表示离相机越近。
        // 若该处几何比采样点更靠近相机，则采样点被遮挡。
        float rangeCheck = smoothstep(0.0, 1.0, ubo.radius / (abs(viewPos.z - sampleViewZ) + 0.0001));
        occlusion += (sampleViewZ >= samplePos.z + ubo.bias ? 1.0 : 0.0) * rangeCheck;
    }

    // 归一化只对旧核有意义：GTAO 输出的已经是 [0,1] 的可见度。
    occlusion = 1.0 - (occlusion / float(actualKernelSize));
    }

    // A9 接触阴影：同一套拟合核，换成很短的半径再跑一遍。长半径核会把「紧贴
    // 表面」的那层几何（物体与地面的交线、缝隙）平均掉；短半径只勾得到它。
    // 按卡片要求与 SSAO 取 max（遮蔽更大者胜），再用强度混合回原值。
    if (ubo.contactParams.x > 1e-4 && ubo.contactParams.y > 1e-4)
    {
        // bias 跟着半径等比缩，否则短半径核会被自适应 bias 整个吃掉。
        const float contactBias = max(ubo.bias * (ubo.contactParams.x / max(ubo.radius, 1e-4)), 0.002);
        float contactOcc = 0.0;
        for (int i = 0; i < actualKernelSize; ++i)
        {
            vec3 samplePos = viewPos + (TBN * ubo.samples[i].xyz) * ubo.contactParams.x;
            vec4 offset = ubo.projection * vec4(samplePos, 1.0);
            vec2 sampleUV = (offset.xy / offset.w) * 0.5 + 0.5;
            if (sampleUV.x < 0.0 || sampleUV.x > 1.0 || sampleUV.y < 0.0 || sampleUV.y > 1.0) continue;

            vec3 sampleWorld  = texture(texPosition, sampleUV).xyz;
            float sampleViewZ = (ubo.view * vec4(sampleWorld, 1.0)).z;
            float rangeCheck = smoothstep(0.0, 1.0, ubo.contactParams.x / (abs(viewPos.z - sampleViewZ) + 0.0001));
            contactOcc += (sampleViewZ >= samplePos.z + contactBias ? 1.0 : 0.0) * rangeCheck;
        }
        const float contactAO = 1.0 - (contactOcc / float(actualKernelSize));
        occlusion = mix(occlusion, min(occlusion, contactAO), clamp(ubo.contactParams.y, 0.0, 1.0));
    }
    outFragColor = vec4(occlusion, occlusion, occlusion, 1.0);
}
