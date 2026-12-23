#version 450

// F6-09 池塘 / 小湖水面着色（在 Lighting + Water 之后叠加的前向混合通道）。
//
// 决策 253：把原来"两层弱法线 + 环境贴图反射 + alpha 混合"的玻璃片改成有质感的水面：
//   * 三层不同尺度/方向的涟漪法线（长涌 / 中波 / 细碎风纹）+ 阵风强弱斑块；
//   * Fresnel 反射 = 环境贴图（按粗糙度模糊）与屏幕空间反射（对 G-Buffer 位置缓冲
//     做射线步进、命中后采 hdrScene 副本）按命中权重混合，能映出岸、树、山；
//   * 折射 + Beer-Lambert 吸收：按折射方向偏移后采样 hdrScene 副本里的湖底，
//     浅水透底、深水沉入深水色（红光吸收最快 → 深水自然偏青蓝）；
//   * 深度散射色（每池浅/深水色，受太阳高度调制）、紧致太阳高光 + 细碎闪烁；
//   * 岸线细泡沫 + 极浅水自动淡出到底床色；
//   * 水下相机分支、全场景距离雾保持不变。
//
// 当 hdrScene 副本不可用（push.screen.z < 0.5）时退回旧式"环境反射 + alpha 混合"。

layout(location = 0) in vec3 fragWorldPos;
layout(location = 1) in vec2 fragUv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform GlobalUbo
{
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
} ubo;

layout(set = 0, binding = 1) uniform sampler2D environmentMap;
// 决策 254：平面反射（ReflectionPass 的镜面水位 = 本池水位时由 PondPass 置位 push.render.z = 1）。
layout(set = 0, binding = 12) uniform sampler2D reflectionMap;
layout(set = 0, binding = 2) uniform sampler2D inPosition;      // G-Buffer 深度位置（底床 / 岸 / 树）
layout(set = 0, binding = 14) uniform sampler2D waterNormalMap; // 与海面共用的水波法线贴图

layout(set = 1, binding = 0) uniform sampler2D sceneSource;    // PondPass 自己的半分辨率 HDR 场景副本

layout(push_constant) uniform PondPush
{
    vec4 params;   // x = time(s), y = rippleStrength, z = fogStart, w = fogDensity
    vec4 pond;     // x = centerX, y = centerZ, z = radius, w = waterLevel
    vec4 shallow;  // rgb = 浅水色, a = clarity（吸收倍率）
    vec4 deep;     // rgb = 深水色, a = 保留
    vec4 screen;   // x = 1/sceneCopyWidth, y = 1/sceneCopyHeight, z = 场景副本可用(1/0), w = 最大反射距离(m)
    vec4 render;   // x = 波长倍率（小池塘细一点、大湖粗一点）, y = 水面抬升(m), zw = 保留
} push;

const vec2 kInvAtan = vec2(0.1591, 0.3183);

vec2 sampleSphericalMap(vec3 v)
{
    return vec2(atan(v.z, v.x) * kInvAtan.x + 0.5,
                0.5 - asin(clamp(v.y, -1.0, 1.0)) * kInvAtan.y);
}

float edgeFade(vec2 uv)
{
    return smoothstep(0.0, 0.06, uv.x) * smoothstep(0.0, 0.06, 1.0 - uv.x) *
           smoothstep(0.0, 0.06, uv.y) * smoothstep(0.0, 0.06, 1.0 - uv.y);
}

void main()
{
    const float t = push.params.x;
    const float ripple = max(push.params.y, 0.0);
    const vec2 p = fragWorldPos.xz;
    const vec3 camPos = ubo.cameraPos.xyz;
    const vec3 toCam = camPos - fragWorldPos;
    const float waterDistance = length(toCam);
    vec3 V = toCam / max(waterDistance, 1e-4);

    // 决策 254：配置里的水色是显示色（sRGB），进入线性光照前必须解码；
    // 之前直接当线性值乘进 HDR 再走一遍 ACES + gamma，浅水被推到亮薄荷绿。
    // 解码后还要乘上「散射曝光】：线性化会把深水色压到 0.001~0.02（比海面水体暗十倍），
    // 结果水面只剩 2% 的菲涅尔反射可见 —— 反射里的暖色天光反而成了主体，湖面发棕像脏镜子。
    // 增益按海面 water.frag 的线性水体亮度（浅 ≈(0.05,0.16,0.17)、深 ≈(0.016,0.06,0.075)）校准。
    const vec3 shallowLin = pow(max(push.shallow.rgb, vec3(0.0)), vec3(2.2)) * 0.60;
    const vec3 deepLin = pow(max(push.deep.rgb, vec3(0.0)), vec3(2.2)) * 5.5;

    // ---------- 1. 涟漪法线：三层不同尺度 + 阵风强弱 ----------
    const vec2 footprintX = dFdx(p);
    const vec2 footprintY = dFdy(p);
    const float detailFade = 1.0 - smoothstep(90.0, 420.0, waterDistance);
    const float gust = 0.62 + 0.38 * sin(t * 0.23 + p.x * 0.011 + p.y * 0.007)
                            + 0.10 * sin(t * 0.61 - p.x * 0.019 + p.y * 0.023);
    const float amp = 0.17 * ripple * detailFade * clamp(gust, 0.35, 1.35);
    const float waveScale = clamp(push.render.x, 0.35, 1.8);

    // A: 长涌（~22 m）  B: 中波（~8.5 m）  C: 细碎风纹（~3.1 m，远处被 mip 自然压平）
    const float kA = (1.0 / 22.0) / waveScale;
    const float kB = (1.0 / 8.5) / waveScale;
    const float kC = (1.0 / 3.1) / waveScale;
    const vec2 uvA = p * kA + t * vec2( 0.0105,  0.0062);
    const vec2 uvB = p * kB + t * vec2(-0.0165,  0.0118);
    const vec2 uvC = p * kC + t * vec2( 0.0235, -0.0204);
    const vec3 nA = textureGrad(waterNormalMap, uvA, footprintX * kA, footprintY * kA).xyz * 2.0 - 1.0;
    const vec3 nB = textureGrad(waterNormalMap, uvB, footprintX * kB, footprintY * kB).xyz * 2.0 - 1.0;
    const vec3 nC = textureGrad(waterNormalMap, uvC, footprintX * kC, footprintY * kC).xyz * 2.0 - 1.0;
    const vec2 gradient = (nA.xy * 0.46 + nB.xy * 0.34 + nC.xy * 0.20) * amp;

    vec3 N = normalize(vec3(gradient.x, 1.0, gradient.y));

    // 决策 254：未被解析的涟漪能量（法线贴图 LOD）+ 距离 + 阵风 → 像素级粗糙度。
    // 屏幕上看不见的波纹不能继续以镜面反射出现，而应让反射变模糊、高光展宽。
    // 决策 254 调校：池塘法线贴图的 UV 按世界米计（22/8.5/3.1 m 一层），
    // 像素足迹换算出的 LOD 天然比海面高得多；直接套海面的 smoothstep(1,6) 会在 60~80 m
    // 就把粗糙度顶满（0.55），导致反射糊成一片、太阳高光摊成整块暖色斑。这里分层放宽阈值。
    const float lodCoarse = max(textureQueryLod(waterNormalMap, uvA).y, textureQueryLod(waterNormalMap, uvB).y);
    const float lodFine = textureQueryLod(waterNormalMap, uvC).y;
    const float lostSlope = smoothstep(2.2, 5.5, lodCoarse) * 0.75 + smoothstep(2.8, 6.5, lodFine) * 0.25;
    const float slopeVariance = lostSlope * lostSlope * 0.006;
    const float roughness = clamp(sqrt(slopeVariance) * 7.0 +
                                  smoothstep(80.0, 900.0, waterDistance) * 0.22 +
                                  0.018 + 0.010 * ripple, 0.02, 0.42);
    const float roughNorm = smoothstep(0.03, 0.55, roughness);

    // 相机在水下：只给一层带吸收的深色玻璃（池塘很浅，不做 Snell 窗）。
    if (camPos.y < push.pond.w - 0.02)
    {
        const vec3 haze = mix(shallowLin, deepLin, clamp(waterDistance / 8.0, 0.0, 1.0)) * 0.72
            * max(ubo.ambientLightColor.x, 0.0);
        outColor = vec4(haze, 0.80);
        return;
    }

    float NdotV = dot(N, V);
    if (NdotV < 0.0)
    {
        N = -N;
        NdotV = -NdotV;
    }
    NdotV = clamp(NdotV, 0.0, 1.0);

    const vec3 L = normalize(-ubo.lightDirection.xyz);
    const vec3 sunTint = ubo.lightColor.rgb * ubo.lightColor.w;
    const float sunUp = clamp(L.y, 0.0, 1.0);
    // 决策 257：夜间/风暴气候带压低 ambientScale，水体散射、高光与泡沫随环境光一起变暗，
    // 不再夜里自己发亮（白天 ambientScale = 1，画面与原先完全一致）。
    const float ambientScale = max(ubo.ambientLightColor.x, 0.0);
    const float NdotL = max(dot(N, L), 0.0);

    // ---------- 2. 厚度 / 清澈度（G-Buffer 底床位置沿视线到水面的距离） ----------
    const vec2 inPosSize = vec2(textureSize(inPosition, 0));
    const vec2 screenUV = gl_FragCoord.xy / inPosSize;
    const vec3 scenePos = texture(inPosition, screenUV).xyz;
    const float bedDistance = length(scenePos - camPos);
    const bool bedValid = dot(scenePos, scenePos) > 1e-6 && bedDistance > waterDistance;
    const float thickness = bedValid ? (bedDistance - waterDistance) : 64.0;
    const float clarity = clamp(push.shallow.a, 0.05, 4.0);
    const float depthFactor = 1.0 - exp(-thickness * clarity * 0.62);
    const bool hasSceneCopy = push.screen.z > 0.5;

    // ---------- 3. 水体散射色与 Beer-Lambert 透射 ----------
    const vec3 litDeep = deepLin * (0.55 + 0.45 * sunUp) * ambientScale;
    const vec3 litShallow = shallowLin * (0.55 + 0.45 * sunUp) * ambientScale;
    vec3 scatterColor = mix(litDeep, litShallow, exp(-thickness * clarity * 0.72));
    // 决策 257：夜间 / 暴风雨气候带（ambientScale < 1）把水体散射从白天的青绿调拉向冷蓝，
    // 并保留一点最低可见度，避免夜里湖面变成"黑坑 + 亮绿边"。
    const float nightness = 1.0 - clamp(ambientScale, 0.0, 1.0);
    if (nightness > 0.001)
    {
        const float scatterLuma = dot(scatterColor, vec3(0.2126, 0.7152, 0.0722));
        const vec3 nightScatter = vec3(0.42, 0.70, 1.00) * (scatterLuma * 1.4 + 0.0045 * ambientScale * 4.0);
        scatterColor = mix(scatterColor, nightScatter, nightness);
    }
    // 吸收系数要足够大：浅滩（水深 0.5~2 m）里地形底床画的是亮绿草地，吸收太弱会把绿色底床透出来形成碎斑；
    // 0.4 m 以内透出沙泥底，再深就只剩水体散射色。
    const vec3 kAbsorb = vec3(2.40, 1.05, 0.70) * clarity;
    const vec3 transmittance = exp(-thickness * kAbsorb);

    // ---------- 4. 折射：采样 hdrScene 副本里的湖底 ----------
    vec3 bedColor = scatterColor;
    if (hasSceneCopy)
    {
        const vec3 I = -V;
        vec3 Rf = refract(I, N, 1.0 / 1.333);
        if (dot(Rf, Rf) < 1e-6)
            Rf = I;
        vec2 refrUV = screenUV;
        const float planeY = min(scenePos.y, push.pond.w - 0.06);
        if (bedValid && Rf.y < -1e-4)
        {
            const vec3 hit = fragWorldPos + Rf * ((planeY - fragWorldPos.y) / Rf.y);
            const vec4 clip = ubo.projectionView * vec4(hit, 1.0);
            if (clip.w > 0.02)
            {
                const vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
                vec2 duv = uv - screenUV;
                // 偏移限制在屏幕空间 3.5% 内并随极浅水淡出，避免岸线附近采到别处
                duv = clamp(duv, vec2(-0.035), vec2(0.035)) * smoothstep(0.0, 0.45, thickness);
                const vec2 candidate = clamp(screenUV + duv, vec2(0.001), vec2(0.999));
                // 折射采样点必须是水面以下的地形底床：水面以上的像素（岸 / 坡 / 树）退回不偏移。
                // 旧判定 probe.y <= level + 0.05 会把岸边略低于水位线的绿色地形采进水里（俯视时更明显）。
                const vec3 probe = texture(inPosition, candidate).xyz;
                const float probeDistance = length(probe - camPos);
                if (dot(probe, probe) > 1e-6 &&
                    probe.y < push.pond.w - 0.03 &&
                    probeDistance > waterDistance + 0.01)
                    refrUV = candidate;
            }
        }
        // 湖底采样：hdrScene 副本为半分辨率，三次旋转采样柔化高频草地纹理，避免浅水区出现块状绿色碎斑。
        const vec2 sourceTexel = 1.0 / vec2(textureSize(sceneSource, 0));
        vec3 bedSample = texture(sceneSource, refrUV).rgb;
        bedSample += texture(sceneSource, clamp(refrUV + sourceTexel * vec2(1.10, 0.40), vec2(0.001), vec2(0.999))).rgb;
        bedSample += texture(sceneSource, clamp(refrUV + sourceTexel * vec2(-0.55, 1.05), vec2(0.001), vec2(0.999))).rgb;
        bedSample *= (1.0 / 3.0);
        // 湿润湖底：地形着色器在水下画的仍是草地/土色，入水后统一降饱和压暗，极浅处再往浅滩沙泥色靠拢
        // （否则俯视/掠射时浅滩会把岸上的亮绿草地原样透出来，形成绿色碎斑）。
        const float bedLum = dot(bedSample, vec3(0.2126, 0.7152, 0.0722));
        const vec3 wetBed = mix(vec3(bedLum), bedSample, 0.25) * vec3(0.60, 0.65, 0.62);
        const vec3 sandBed = vec3(0.40, 0.36, 0.28) * (0.55 + 0.85 * bedLum);
        const float shallowTint = 1.0 - smoothstep(0.12, 0.60, thickness);
        bedColor = mix(wetBed, sandBed, 0.72 * shallowTint);
        bedColor = mix(bedColor, scatterColor * 0.90, 0.32);
    }
    const vec3 through = bedColor * transmittance + scatterColor * (1.0 - transmittance);

    // ---------- 5. 反射：环境贴图 + 屏幕空间射线步进 ----------
    vec3 R = reflect(-V, N);
    R.y = max(R.y, 0.02);
    R = normalize(R);
    const vec2 envUV = sampleSphericalMap(R);
    vec2 envDx = dFdx(envUV);
    vec2 envDy = dFdy(envUV);
    envDx.x -= round(envDx.x);
    envDy.x -= round(envDy.x);
    const float reflectionBlur = 1.0 + roughness * 14.0;
    // 决策 257：环境贴图是日间天空，夜间/暴风雨气候带按 ambientScale 压暗，
    // 否则夜里水面会映出白天来的亮蓝天空。
    const vec3 envReflection = textureGrad(environmentMap, envUV,
                                           envDx * reflectionBlur, envDy * reflectionBlur).rgb
        * ubo.ambientLightColor.x;

    const bool planarOn = push.render.z > 0.5;
    vec3 reflection = envReflection;
    if (planarOn)
    {
        // 决策 254：平面反射与海面同一套扰动（法线 xz 偏移随粗糙度增大），按粗糙度模糊。
        const vec2 reflectionUV = clamp(screenUV + N.xz * (0.0015 + roughness * 0.006), vec2(0.001), vec2(0.999));
        const float rBlur = 1.0 + roughness * 16.0;
        reflection = textureGrad(reflectionMap, reflectionUV,
                                 dFdx(reflectionUV) * rBlur, dFdy(reflectionUV) * rBlur).rgb;
    }
    else if (hasSceneCopy)
    {
        vec3 ssrColor = vec3(0.0);
        float ssrWeight = 0.0;
        const float roughnessAtten = 1.0 - smoothstep(0.20, 0.55, roughness);
        const float maxDist = max(push.screen.w, 1.0);
        // 起点固定在表面法线方向 5 cm，不做帧间抖动：抖动会让掠射角反射在对岸命中/漏命之间跳变。
        const vec3 origin = fragWorldPos + N * 0.05;
        float tRay = 0.30;
        vec2 prevUV = screenUV;
        float prevDelta = 0.0; // 0 = 尚无上一采样点（首个采样点用近表面窗口判定）
        const vec2 sceneTexel = 1.0 / vec2(textureSize(sceneSource, 0));
        for (int i = 0; i < 32; ++i)
        {
            if (tRay > maxDist)
                break;
            const vec3 pos = origin + R * tRay;
            if (pos.y > push.pond.w + 520.0)
                break;
            const vec4 clip = ubo.projectionView * vec4(pos, 1.0);
            if (clip.w <= 0.02)
                break;
            const vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
            if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
                break;
            const vec3 hitPos = texture(inPosition, uv).xyz;
            const float hitValid = step(1e-6, dot(hitPos, hitPos));
            const float rayDist = length(pos - camPos);
            const float hitDist = length(hitPos - camPos);
            const float delta = rayDist - hitDist; // > 0：射线点已经越过该像素的表面
            // 过零检测：上一采样点还在表面前方 (<=0)、当前已落到表面之后 (>0) 即算命中，
            // 不再要求 |delta| 落在薄窗口内 —— 离散步长下窗口判定会让相邻像素一边命中一边漏命，
            // 对岸的绿色倒影被打碎成规则点阵/条纹。
            const bool crossed = prevDelta <= 0.0 && delta > 0.0;
            const float thick = max(0.55, tRay * 0.055);
            const bool firstHit = i == 0 && delta > 0.0 && delta < thick;
            if (hitValid > 0.5 && (crossed || firstHit) && hitPos.y > push.pond.w + 0.03)
            {
                const float blend = (prevDelta < 0.0) ? clamp(-prevDelta / max(delta - prevDelta, 1e-4), 0.0, 1.0) : 0.0;
                const vec2 hitUV = mix(prevUV, uv, blend);
                const float distFade = 1.0 - smoothstep(maxDist * 0.62, maxDist, tRay);
                ssrWeight = clamp(edgeFade(hitUV) * distFade * roughnessAtten, 0.0, 1.0);
                if (ssrWeight > 0.0)
                {
                    // 场景副本没有 mip 链：在命中点周围做 4 点小范围平均，柔化远距离反射的高频锯齿。
                    const vec2 o = sceneTexel * 1.6;
                    vec3 acc = texture(sceneSource, clamp(hitUV + o * vec2(-1.0, -1.0), vec2(0.001), vec2(0.999))).rgb;
                    acc += texture(sceneSource, clamp(hitUV + o * vec2( 1.0, -1.0), vec2(0.001), vec2(0.999))).rgb;
                    acc += texture(sceneSource, clamp(hitUV + o * vec2(-1.0,  1.0), vec2(0.001), vec2(0.999))).rgb;
                    acc += texture(sceneSource, clamp(hitUV + o * vec2( 1.0,  1.0), vec2(0.001), vec2(0.999))).rgb;
                    ssrColor = acc * 0.25;
                }
                break;
            }
            prevUV = uv;
            prevDelta = delta;
            tRay += max(0.45, tRay * 0.155);
        }
        reflection = mix(envReflection, ssrColor, ssrWeight);
    }
    if (planarOn || hasSceneCopy)
    {
        // 暗反射提亮（同 water.frag）：树冠缝隙 / 背光面在反射图里接近黑，用环境天光托起来，
        // 否则水面会出现一块一块的暗斑，看起来像脏镜子。
        const float reflectionLuma = dot(reflection, vec3(0.2126, 0.7152, 0.0722));
        const float darkReflection = 1.0 - smoothstep(0.04, 0.22, reflectionLuma);
        reflection = mix(reflection, envReflection, 0.34 * darkReflection);
    }

    // ---------- 6. 合成：Fresnel（水 F0 = 0.02） ----------
    const float fresnel = clamp(0.02 + 0.98 * pow(1.0 - NdotV, 5.0), 0.0, 1.0);
    vec3 color = mix(through, reflection, fresnel);

    // 太阳高光：GGX 风格 —— 紧致亮点 + 宽光晕（涟漪法线让高光自然碎裂）
    const vec3 H = normalize(L + V);
    const float NdotH = max(dot(N, H), 0.0);
    // 决策 254：高光随粗糙度展宽（同 water.frag 的 spec AA），掠射角不再是一条死白的镜面线。
    const float softness = roughNorm;
    const float specTight = pow(NdotH, mix(900.0, 28.0, softness));
    const float specWide = pow(NdotH, mix(120.0, 8.0, softness));
    const float specular = specTight * mix(5.0, 0.6, softness) + specWide * mix(0.055, 0.28, softness);
    const float specFade = 1.0 - smoothstep(260.0, 900.0, waterDistance);
    color += sunTint * specular * (0.35 + 0.65 * ripple) * specFade * (0.35 + 0.65 * NdotL) * ambientScale;

    // 细碎闪烁：近处高频法线贴图的亮像素 + 朝向半程向量的水体碎片
    const float sparkleNoise = textureLod(waterNormalMap, p * 0.83 + t * vec2(0.061, 0.047), 0.0).x;
    const float sparkle = smoothstep(0.76, 0.92, sparkleNoise) * pow(NdotH, 28.0) * ripple
                        * (1.0 - smoothstep(25.0, 110.0, waterDistance));
    color += sunTint * sparkle * 0.30 * ambientScale;

    // ---------- 7. 岸线：细泡沫 + 极浅水 ----------
    const float shore = 1.0 - smoothstep(0.0, 0.34, thickness);
    const float foamFade = 1.0 - smoothstep(40.0, 140.0, waterDistance);
    const vec2 foamUV1 = p * 0.21 + t * vec2(0.0125, -0.0082);
    const vec2 foamUV2 = p * 0.57 - t * vec2(0.0165, 0.0112);
    const float foamNoise = textureLod(waterNormalMap, foamUV1, 1.0).x * 0.62 +
                            textureLod(waterNormalMap, foamUV2, 0.0).y * 0.38;
    float foam = shore * smoothstep(0.52, 0.70, foamNoise);
    foam = clamp(foam * 0.70 + (1.0 - smoothstep(0.0, 0.07, thickness)) * 0.42, 0.0, 1.0);
    foam *= foamFade;
    const vec3 foamColor = vec3(0.86, 0.92, 0.90) * (0.85 + 0.25 * sunUp) * max(ambientScale, 0.18);
    color = mix(color, foamColor, foam);

    // 全场景距离雾：与水面 / 场景雾同公式，颜色取环境图地平线方向。
    const float fogDensity = push.params.w;
    if (fogDensity > 0.0)
    {
        const float fogAmount = 1.0 - exp(-fogDensity * max(waterDistance - push.params.z, 0.0));
        const vec3 fogColor = textureLod(environmentMap,
            sampleSphericalMap(normalize(vec3(-V.x, 0.035, -V.z))), 3.0).rgb
            * ubo.ambientLightColor.x;
        color = mix(color, fogColor, clamp(fogAmount, 0.0, 1.0));
    }

    // ---------- 8. 输出 alpha ----------
    float alpha;
    if (hasSceneCopy)
    {
        // 场景副本已经带上了湖底颜色与吸收，直接合成；只在岸线最后 7 cm 淡出到硬件混合做抗锯齿。
        // 旧值 0.22 m 会在浅滩上出现大片 alpha≈0 的斑块，把岸上未处理过的亮绿草地原样透出来（绿色碎斑）。
        alpha = smoothstep(0.0, 0.07, thickness);
    }
    else
    {
        alpha = mix(0.40, 0.95, depthFactor);
        alpha = clamp(alpha + fresnel * 0.45, 0.0, 0.985);
    }
    alpha = max(alpha, foam * 0.88);
    alpha = clamp(alpha, 0.0, 1.0);

    outColor = vec4(color, alpha);
}
