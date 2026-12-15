#version 450

// Final post-process:
// HDR + Bloom -> motion blur -> exposure -> ACES -> gamma -> swapchain.
// Motion vectors come from the G-Buffer velocity buffer (per object + camera),
// with a camera-only matrix reprojection fallback for pixels that write zero.

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform GlobalUbo {
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
    int numLights;
    float exposure;
    mat4 previousProjectionView;
} ubo;

layout(set = 1, binding = 0) uniform sampler2D hdrScene;
layout(set = 1, binding = 1) uniform sampler2D bloomTex;
layout(set = 1, binding = 2) uniform sampler2D worldPosTex;
layout(set = 1, binding = 3) uniform sampler2D velocityTex;
// B1：G-Buffer 法线（世界空间，.a = 1 表示参与 SSAO；地形写 0）。
layout(set = 1, binding = 4) uniform sampler2D normalTex;
// 决策 169（B1 第六档）：SSAO 结果（单通道，线性过滤足够做可视化）。
layout(set = 1, binding = 5) uniform sampler2D aoTex;

// A6：镜头效果参数（暗角 / 色差 / 脏镜头）。Push 已占满 128 B 的 Vulkan 保底上限，
// 所以这一组参数走独立 UBO（两套描述符布局都用 binding 8）。
layout(set = 1, binding = 8) uniform LensUbo {
    vec4 lensParams0; // x=暗角强度 y=色差 z=脏镜头 w=暗角起始半径（按角归一）
    vec4 lensParams1; // x=脏镜头噪声尺度
} lens;

layout(push_constant) uniform Push {
    float exposure;
    float bloomIntensity;
    float bloomEnabled;
    float motionBlurEnabled;
    float motionBlurStrength;
    float motionBlurMaxRadius;
    float motionBlurFrame;
    float motionBlurMatrix; // > 0.5 = 退回全屏相机速度（--motion-blur-matrix）

    float tonemapMode;      // 0=ACES 1=AgX 2=Reinhard 3=Linear（A3 色彩分级）
    float saturation;       // 1.0 = 原样
    float contrast;         // 1.0 = 原样（围绕 0.18 中灰）
    float gamma;            // 2.2 = 与改动前一致
    float whiteBalance;     // > 0.5 = 启用白平衡
    float whiteTemp;        // 色温 K，6500 = 中性
    float whiteTint;        // -1..1，正值偏品红
    float debugView;        // 0=Lit 1=深度 2=不做色调映射（B1 显示模式）

    // A22：水下与焦散（全部在 present 里算，不动 Lighting 的 push）。
    float underwater;      // > 0.5 时做整帧水下处理
    float waterLevel;      // 水面世界 y
    float waterBendScale;  // 折射扰动幅度
    float waterCaustic;    // 焦散强度
    float waterTime;       // 秒，驱动波纹/焦散流动
    float waterCausticScale; // 焦散条纹密度
    // A19：屏幕扭曲（热浪 / 冲击波 / 水下折射）。整帧径向偏移，参数每帧从 CVar 来。
    float distortEnabled;   // > 0.5 时启用
    float distortCenterX;   // 归一化 uv 的圆心
    float distortCenterY;
    float distortRadius;    // 归一化半径（按较短边；shader 里用 aspect 校正成正圆）
    float distortStrength;  // 最大屏幕位移（uv 单位，0.01 ≈ 中心环 10 px@1080p）
    float distortFalloff;   // 边缘软化 0..0.99
    float distortAspect;    // 宽/高，用来把圆心校正成正圆
float dofFocus;         // 对焦距离（米）
float dofCocScale;      // 孔径系数，<=0 关闭
float dofMaxCoc;        // 最大弥散圆半径（uv）
} pc;

const int MOTION_BLUR_SAMPLES = 32;

// A19：以 center 为圆心、radius 为半径做径向位移，半径外恒等（偏移严格为 0）。
// falloff 只软化边缘；strength 是「峰值位移」（uv 单位）。
vec2 DistortUV(vec2 uv)
{
    if (pc.distortEnabled < 0.5)
        return uv;
    vec2 delta = vec2((uv.x - pc.distortCenterX) * pc.distortAspect, uv.y - pc.distortCenterY);
    float dist = length(delta);
    float inner = pc.distortRadius * (1.0 - clamp(pc.distortFalloff, 0.0, 0.99));
    float w = 1.0 - smoothstep(inner, pc.distortRadius, dist);
    if (w <= 0.0 || dist < 1e-5)
        return uv;
    vec2 dir = delta / dist;
    // 位移方向回到 uv 空间（x 除以 aspect 抵消上面的校正）。
    vec2 offset = vec2(dir.x / pc.distortAspect, dir.y) * (pc.distortStrength * w);
    return clamp(uv + offset, vec2(0.0), vec2(1.0));
}

vec3 SampleScene(vec2 uv)
{
    vec3 hdr = texture(hdrScene, uv).rgb;
    if (pc.bloomEnabled > 0.5)
        hdr += texture(bloomTex, uv).rgb * pc.bloomIntensity;
    return hdr;
}

// 逐像素运动矢量（P5-4）：优先读 G-Buffer 的速度图，它同时包含相机与物体运动；
// 速度写成 0 的像素（天空盒/网格/几何天空/植被）没有逐顶点速度，回退到
// 「当前世界位置 × 上一帧 VP」的相机重投影 —— 相机转动时天空才不会被拽歪。
// `pc.motionBlurMatrix > 0.5`（`--motion-blur-matrix`）是回退开关，退回 P5-4 之前的
// 全屏相机速度。
vec2 MotionVector(vec2 uv)
{
    if (pc.motionBlurMatrix < 0.5)
    {
        vec2 perPixel = texture(velocityTex, uv).xy;
        if (dot(perPixel, perPixel) > 1e-12)
            return perPixel;
    }

    vec3 worldPos = texture(worldPosTex, uv).xyz;
    vec4 previousClip = ubo.previousProjectionView * vec4(worldPos, 1.0);
    if (previousClip.w <= 0.0001)
        return vec2(0.0);

    vec2 previousUV = previousClip.xy / previousClip.w * 0.5 + 0.5;
    return uv - previousUV;
}

float Hash12(vec2 p)
{
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 ACESFilm(vec3 x)
{
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

// ===========================================================================
// A3 色彩分级 + B1 显示模式（present.frag / present_no_bloom.frag 共用同一段）
// 参数走 push constant，C++ 侧 PresentPass::record 从 CVar 读：
//   r.grade.tonemap / r.grade.saturation / r.grade.contrast / r.grade.gamma
//   r.grade.whiteBalance / r.grade.temp / r.grade.tint / r.debug.view
// ===========================================================================
vec3 AgXFilm(vec3 x)
{
    // AgX 风格拟合：对数编码 -> 归一化 -> smoothstep sigmoid -> 解码，
    // 高光轻微去饱和。与 UE 的 AgX 不是逐位一致，属于可调的近似实现。
    vec3 v = max(x, vec3(0.0));
    v = log2(v + 1e-6);
    v = clamp((v + 12.47393) / (12.47393 + 4.026069), 0.0, 1.0);
    v = v * v * (3.0 - 2.0 * v);
    v = pow(v, vec3(2.2));
    float luma = dot(v, vec3(0.2126, 0.7152, 0.0722));
    return mix(vec3(luma), v, 0.92);
}

vec3 ReinhardFilm(vec3 x)
{
    return x / (vec3(1.0) + x);
}

vec3 ApplyWhiteBalance(vec3 color)
{
    if (pc.whiteBalance < 0.5)
        return color;
    // 色温归一化到 0..1（2000K 冷端 -> 12000K 暖端），暖/冷增益线性插值。
    float t = clamp((pc.whiteTemp - 2000.0) / 10000.0, 0.0, 1.0);
    vec3 coolGain = vec3(0.82, 1.00, 1.22);
    vec3 warmGain = vec3(1.22, 1.00, 0.80);
    vec3 gain = mix(coolGain, warmGain, t);
    gain.g *= 1.0 + 0.20 * pc.whiteTint;
    gain.r *= 1.0 + 0.10 * pc.whiteTint;
    return color * gain;
}

vec3 GradeHdr(vec3 hdrColor, vec2 uv)
{
    // B1：深度可视化（G-Buffer 世界位置到相机距离，0..200 米映射成白到黑）。
    if (pc.debugView > 1.5 && pc.debugView < 2.5)
    {
        vec3 worldPos = texture(worldPosTex, uv).xyz;
        float d = clamp(length(worldPos - ubo.cameraPos.xyz) / 200.0, 0.0, 1.0);
        return vec3(pow(1.0 - d, 1.7));
    }
    // B1：法线可视化（2.5 < debugView < 3.5）：世界空间法线映射到 0..1。
    if (pc.debugView > 2.5 && pc.debugView < 3.5)
    {
        vec3 n = normalize(texture(normalTex, uv).xyz);
        return clamp(n * 0.5 + 0.5, 0.0, 1.0);
    }

    // B1：AO 可视化（4.5 < debugView < 5.5）：直接看 SSAO 的遮蔽值，越暗越遮。
    if (pc.debugView > 4.5 && pc.debugView < 5.5)
    {
        // SSAO 的遮蔽通常只在接触处明显（开阔场景大部分是 1.0），
        // 这里用指数把接近 1 的值压白、把接触阴影拉黑，才看得清。
        float ao = clamp(texture(aoTex, uv).r, 0.0, 1.0);
        return vec3(pow(ao, 6.0));
    }

    vec3 color = ApplyWhiteBalance(hdrColor);
    if (pc.tonemapMode < 0.5)
        color = ACESFilm(color);
    else if (pc.tonemapMode < 1.5)
        color = AgXFilm(color);
    else if (pc.tonemapMode < 2.5)
        color = ReinhardFilm(color);
    else
        color = clamp(color, 0.0, 1.0);

    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    color = mix(vec3(luma), color, pc.saturation);
    color = clamp((color - 0.18) * pc.contrast + 0.18, 0.0, 1.0);
    return pow(color, vec3(1.0 / pc.gamma));
}

// A22：水下——三段叠加：折射 → 分通道吸收 → 焦散条纹。
// TD#38（决策 217）：折射不再是整帧 UV 抖动，而是按水面波面算一次真正的折射。
// 相机在水下、视线穿过水面看向水上物体时，光线在水面处折向空气侧，
// 取样点落在折射后的方向上；波面法线来自解析波（与焦散共用同一张波面）。
const float kWaterIor = 1.333;   // 水 → 空气

float CausticPattern(vec2 p, float t)
{
    // 两层错相的正弦网：交点收成亮线，就是经典的网状焦散。
    float a = sin(p.x + sin(p.y * 1.7 + t * 1.1) * 1.9 + t * 0.9);
    float b = sin(p.y * 1.13 + sin(p.x * 1.31 - t * 0.8) * 1.7 - t * 1.2);
    return pow(max((a + b) * 0.5, 0.0), 5.0);
}

// 解析波面：两列方向错相的正弦波。返回高度（米），grad 输出 xz 方向梯度。
// amp 为单列振幅；焦散与折射都从这里取法线，所以两处的起伏天然一致。
float WaterWaveHeight(vec2 xz, float t, float amp, out vec2 grad)
{
    vec2 k1 = vec2(0.63, 0.47);
    vec2 k2 = vec2(-0.42, 0.78);
    float w1 = dot(xz, k1) * 1.7 + t * 1.15;
    float w2 = dot(xz, k2) * 2.9 - t * 1.55;
    grad = k1 * (1.7 * cos(w1)) + k2 * (2.9 * 0.62 * cos(w2));
    return amp * (sin(w1) + 0.62 * sin(w2));
}

// 世界坐标 → 屏幕 uv。投影矩阵的 Y 约定不硬编码：用当前像素已知的
// （世界位置, uv）这一对反推一次，判定是否需要翻转。
vec2 WorldToScreenUv(vec3 world, vec3 anchorWorld, vec2 anchorUv)
{
    vec4 clip = ubo.projectionView * vec4(world, 1.0);
    vec2 uv = clip.xy / max(abs(clip.w), 1e-6) * 0.5 + 0.5;
    vec4 refClip = ubo.projectionView * vec4(anchorWorld, 1.0);
    vec2 refUv = refClip.xy / max(abs(refClip.w), 1e-6) * 0.5 + 0.5;
    if (abs((1.0 - refUv.y) - anchorUv.y) < abs(refUv.y - anchorUv.y))
        uv.y = 1.0 - uv.y;
    return uv;
}

vec3 GradeSceneAt(vec2 uv)
{
    return GradeHdr(SampleScene(uv) * pc.exposure, uv);
}

vec3 ApplyUnderwater(vec3 color, vec2 uv)
{
    vec4 worldSample = texture(worldPosTex, uv);
    vec3 P = worldSample.xyz;

    // TD#38：天空/无 G-Buffer 覆盖的像素写 0，这里按视线方向补一个远点。
    // 否则 P 落在世界原点、rd.y < 0，水下从下往上看永远进不了折射分支。
    if (dot(P, P) < 1e-8)
    {
        vec2 ndc = uv * 2.0 - 1.0;
        vec4 farPoint = inverse(ubo.projectionView) * vec4(ndc, 1.0, 1.0);
        P = ubo.cameraPos.xyz + normalize(farPoint.xyz / farPoint.w - ubo.cameraPos.xyz) * 10000.0;
    }

    vec3 camPos = ubo.cameraPos.xyz;
    float depthBelow = clamp(pc.waterLevel - P.y, 0.0, 20.0);
    // TD#38（决策 220）：从水下透过水面看水上像素时，光在水里走的是「相机→水面」
    // 这一段，用相机深度而不是像素深度；否则水上世界完全不吃水体吸收。
    if (camPos.y < pc.waterLevel && P.y > pc.waterLevel)
        depthBelow = clamp(pc.waterLevel - camPos.y, 0.0, 20.0);

    // lensParams1 = (脏镜头噪声尺度, r.water.refract, r.water.waveHeight, 保留)。
    // Push 已满 128 B，所以这两个参数跟镜头参数一起走 32 B 的 UBO。
    const float refractAmount = clamp(lens.lensParams1.y, 0.0, 1.0);
    const float waveAmp = max(lens.lensParams1.z, 0.0);

    // 1) 折射：只对「相机在水下、像素在水面之上」这条真实路径生效；
    //    水下物体本身光线不再穿水面，不做偏移（这正是旧实现边缘拉扯的来源）。
    if (refractAmount > 0.0 && camPos.y < pc.waterLevel && P.y > pc.waterLevel)
    {
        vec3 rd = normalize(P - camPos);
        if (rd.y > 1e-4)
        {
            float tHit = (pc.waterLevel - camPos.y) / rd.y;
            vec3 S = camPos + rd * tHit;
            vec2 grad;
            float h = WaterWaveHeight(S.xz, pc.waterTime, waveAmp, grad);
            S.y = pc.waterLevel + h;
            vec3 N = normalize(vec3(-grad.x * waveAmp, 1.0, -grad.y * waveAmp));
            vec3 refr = refract(rd, -N, kWaterIor);
            // dot(refr, refr) == 0 表示全内反射：水面像镜子，视线里没有水上世界，
            // 保持原来的取样（不再往外拉）。
            if (dot(refr, refr) > 0.0)
            {
                float remain = max(length(P - S), 0.5);
                vec2 refractedUv = WorldToScreenUv(S + refr * remain, P, uv);
                color = mix(color, GradeSceneAt(clamp(refractedUv, vec2(0.0), vec2(1.0))), refractAmount);
            }
        }
    }

    // 2) 分通道吸收：按"水面到该像素"的垂直距离衰减，红光最快 → 整体偏青。
    color *= exp(-depthBelow * vec3(0.36, 0.115, 0.062));

    // 3) 焦散：只打朝上的表面，越深越散、越弱；强度由像素正上方最近的波面决定
    //    （波峰聚焦更亮、波谷发散更暗），并真做一次遮挡判定。
    //    远处条纹已经细到一个像素以下，按屏幕空间导数淡掉，否则整片地面会起摩尔纹。
    vec3 normal = texture(normalTex, uv).xyz;
    float facingUp = smoothstep(0.45, 0.9, normal.y);
    float belowSurface = step(P.y, pc.waterLevel);
    vec2 causticUV = P.xz * pc.waterCausticScale + vec2(pc.waterTime * 0.35, pc.waterTime * -0.22);
    float texelSpan = length(fwidth(causticUV));
    float caustic = CausticPattern(causticUV, pc.waterTime);
    caustic = mix(0.0, caustic, clamp(1.0 - texelSpan * 0.6, 0.0, 1.0));

    float crestFocus = 1.0;
    float occlusion = 1.0;
    if (waveAmp > 0.0)
    {
        vec2 grad;
        float h = WaterWaveHeight(P.xz, pc.waterTime, waveAmp, grad);
        float crest = clamp(h / (2.0 * waveAmp) * 0.5 + 0.5, 0.0, 1.0);
        crestFocus = mix(0.35, 1.5, crest);

        // 遮挡：把像素正上方的波面点投到屏幕；那里若已有比波面更近的几何，
        // 光在到水面之前就被挡住了，这块焦散不该亮。
        vec3 S = vec3(P.x, pc.waterLevel + h, P.z);
        vec2 uvS = WorldToScreenUv(S, P, uv);
        if (all(greaterThan(uvS, vec2(0.0))) && all(lessThan(uvS, vec2(1.0))))
        {
            vec3 occ = texture(worldPosTex, uvS).xyz;
            float dOcc = length(occ - camPos);
            float dS = length(S - camPos);
            if (occ.y > pc.waterLevel - 8.0 && dOcc < dS - 0.5)
                occlusion = 0.0;
        }
    }

    float distanceFade = exp(-length(P - camPos) * 0.0022);
    color += vec3(0.55, 0.9, 1.0) * caustic * pc.waterCaustic * facingUp * belowSurface
        * exp(-depthBelow * 0.12) * distanceFade * crestFocus * occlusion;
    return color;
}


// A17（决策 183）：景深。按世界位置算弥散圆，用黄金角螺旋做圆形散景。
// dofCocScale <= 0 时整条路径被短路，画面与关闭景深完全一致。
float DofCoc(vec2 uv)
{
    if (pc.dofCocScale <= 0.0)
        return 0.0;
    vec3 world = texture(worldPosTex, uv).xyz;
    if (dot(world, world) < 1e-8)
        return 0.0;                       // 天空没有世界位置：不糊
    float dist = length(world - ubo.cameraPos.xyz);
    if (dist <= 1e-3)
        return 0.0;
    float coc = pc.dofCocScale * abs(dist - pc.dofFocus) / dist;
    if (dist < pc.dofFocus)
        coc *= 0.35;                      // 前景只轻微虚化，保持"前景不糊"
    return clamp(coc, 0.0, 1.0);
}

vec3 DofScene(vec2 uv)
{
    vec3 center = SampleScene(uv);
    float cocCenter = DofCoc(uv);
    if (cocCenter <= 0.001)
        return center;
    float radiusUV = pc.dofMaxCoc * cocCenter;
    vec3 acc = center;
    float wsum = 1.0;
    for (int i = 0; i < 32; ++i)
    {
        float t = (float(i) + 0.5) / 32.0;
        float ang = float(i) * 2.39996323;     // 黄金角，散景不成环
        vec2 off = vec2(cos(ang), sin(ang)) * sqrt(t) * radiusUV;
        vec2 suv = clamp(uv + off, vec2(0.0), vec2(1.0));
        float w = smoothstep(0.0, 0.5, DofCoc(suv));
        acc += SampleScene(suv) * w;
        wsum += w;
    }
    return acc / wsum;
}


// A6：屏幕固定的脏镜头图案。用值噪声而不是贴图 —— 不引入资源依赖，
// 且图案只跟 uv 走，镜头不会随着相机运动「抖」。
float LensValueNoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = Hash12(i);
    float b = Hash12(i + vec2(1.0, 0.0));
    float c = Hash12(i + vec2(0.0, 1.0));
    float d = Hash12(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// 径向色差：R 向外、B 向内各偏一点，中心恒等（0 处没有偏移）。
vec3 ApplyLensChroma(vec3 base, vec2 uv)
{
    const float k = lens.lensParams0.y;
    if (k <= 0.0)
        return base;
    vec2 c = uv - 0.5;
    float r = length(c);
    if (r < 1e-5)
        return base;
    vec2 offset = c * (k * r);
    vec3 out3 = base;
    out3.r = DofScene(clamp(uv + offset, vec2(0.0), vec2(1.0))).r;
    out3.b = DofScene(clamp(uv - offset, vec2(0.0), vec2(1.0))).b;
    return out3;
}

// 暗角 + 脏镜头：都在显示空间做。强度为 0 时严格恒等（旧画面逐像素一致）。
vec3 ApplyLensEffects(vec3 color, vec2 uv)
{
    const float vignette = lens.lensParams0.x;
    if (vignette > 0.0)
    {
        float d = length(uv - 0.5) * 1.41421356;
        float start = clamp(lens.lensParams0.w, 0.0, 0.95);
        color *= clamp(1.0 - vignette * smoothstep(start, 1.0, d), 0.0, 1.0);
    }
    const float dirt = lens.lensParams0.z;
    if (dirt > 0.0)
    {
        vec2 p = uv * max(lens.lensParams1.x, 1.0);
        float n = LensValueNoise(p) * 0.62 + LensValueNoise(p * 2.7 + vec2(11.3, 7.1)) * 0.38;
        float mask = smoothstep(0.52, 0.88, n) * dirt;
        // 脏污是散射而不是纯乘黑：略压暗 + 偏暖的雾感。
        color = mix(color, color * vec3(0.90, 0.85, 0.74) + vec3(0.055, 0.045, 0.03), mask * 0.75);
    }
    return color;
}

void main()
{
    // A19：先用扭曲后的 uv 采样场景，后续分级/曝光都基于同一张图。
    const vec2 sceneUV = DistortUV(inUV);
    vec3 hdr;
    if (pc.motionBlurEnabled > 0.5)
    {
        vec2 velocity = MotionVector(inUV) * pc.motionBlurStrength;
        float velocityLength = length(velocity);

        if (velocityLength > 0.00001)
        {
            velocity *= min(velocityLength, pc.motionBlurMaxRadius) / velocityLength;

            // Fixed sample positions produce visible ghost bands when the
            // velocity is large. Jitter each pixel's samples with a spatial
            // noise pattern and keep one sharp center sample.
            // Stochastic stratified sampling. Without the per-pixel temporal
            // jitter, a large velocity shows the discrete taps as ghost bands.
            const float frameSeed = pc.motionBlurFrame;
            const vec2 texel = 1.0 / vec2(textureSize(hdrScene, 0));
            hdr = DofScene(sceneUV) * 2.0;
            float totalWeight = 2.0;

            for (int i = 0; i < MOTION_BLUR_SAMPLES; ++i)
            {
                float sampleNoise = Hash12(gl_FragCoord.xy +
                    vec2(float(i) * 13.17 + frameSeed * 3.1,
                         float(i) * 5.31 + frameSeed * 9.7));
                float lateralNoise = Hash12(gl_FragCoord.xy +
                    vec2(float(i) * 7.73 - frameSeed * 5.3,
                         float(i) * 19.21 + frameSeed * 2.9));

                float t = (float(i) + sampleNoise) / float(MOTION_BLUR_SAMPLES);
                vec2 subpixelJitter = (vec2(sampleNoise, lateralNoise) - 0.5) * texel;
                vec2 sampleUV = clamp(inUV - velocity * t + subpixelJitter,
                    vec2(0.0), vec2(1.0));

                // A smoother, center-biased kernel avoids hard ghost bands
                // while still leaving a visible trail at high angular speed.
                float weight = exp(-6.0 * t * t);
                hdr += DofScene(sampleUV) * weight;
                totalWeight += weight;
            }
            hdr /= totalWeight;
        }
        else
        {
            hdr = DofScene(sceneUV);
        }
    }
    else
    {
        hdr = DofScene(sceneUV);
    }

    // A6：色差是采样位置偏移，必须在色调映射之前做。
    hdr = ApplyLensChroma(hdr, sceneUV);
    // A3：白平衡 -> 色调映射（ACES/AgX/Reinhard/Linear）-> 饱和度/对比度 -> gamma。
    vec3 color = GradeHdr(hdr * pc.exposure, inUV);
    // A22：水下与焦散。放在分级之后，颜色已经是显示空间，直接乘吸收/加焦散就够。
    if (pc.underwater > 0.5)
        color = ApplyUnderwater(color, inUV);

    // A6：暗角与脏镜头属于镜头本身，放在最后一层；调试视图保持干净。
    if (pc.debugView < 0.5)
        color = ApplyLensEffects(color, inUV);

    outColor = vec4(color, 1.0);
}
