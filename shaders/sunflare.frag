#version 450

// F6-06：镜头光晕（决策 232：整条链路照 UE 重写）。
//
// 对应 UE：
//   Renderer/Private/PostProcess/PostProcessLensFlares.cpp  AddLensFlaresPass
//   Shaders/Private/PostProcessLensFlares.usf              LensFlareBlurVS / LensFlareBlurPS / LensFlareCompositePS
//   Shaders/Private/PostProcessCommon.ush                  DiscMask
//
// UE 的散景是「每个超过阈值的源像素画一个 KernelSize 的四边形」（顶点着色器实例化），
// 这里换成等价的 gather：以输出像素为心、在半径 KernelSize/2 的圆盘上取 kTaps 个源像素，
// 权重 = (1 - (r/R)^2)^2（= UE 在四边形局部坐标里乘的 DiscMask），再乘 1/KernelSize^2
// （UE 的 KernelAreaInverse），最后整张乘 ScreenborderMask = DiscMask(ndc) * DiscMask(ndc * 0.8)。
//
// 日盘、辉光都不在这里：日盘在 lighting.frag（AtmoLightDiskLuminance = UE GetLightDiskLuminance），
// 辉光是 BloomPass 从日盘高光里长出来的（UE 也是 Bloom 吃日盘）。
// 旧实现里的双指数日冕、横向光条、彩色细环、沿太阳-屏幕中心镜像的鬼影链在 UE 里没有对应代码，已删。

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

// 亮源：resources.hdrScene[frame]（光照 + 云 + 雾 + 水面/粒子之后的 HDR 场景色）。
// 读它而不是 G-Buffer 深度：云不写深度（TD-35），日盘被云挡住 / 光晕被山挡住都由这一张图自然给出。
layout(set = 1, binding = 0) uniform sampler2D uSource;

layout(push_constant) uniform SunPush
{
    vec4 flareColor;  // rgb = LensFlareTint, a = LensFlareIntensity
    vec4 params;      // x = KernelSize(px)  y = Threshold  z/w 保留
} push;

const float kPi = 3.14159265;

// UE PostProcessCommon.ush:89 DiscMask
// @param screenPos -1 .. 1
// @return 0（画面边缘）.. 1（画面中心）
float DiscMask(vec2 screenPos)
{
    const float x = clamp(1.0 - dot(screenPos, screenPos), 0.0, 1.0);
    return x * x;
}

float luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

void main()
{
    const vec2 ndc = inUV * 2.0 - 1.0;
    // UE LensFlareCompositePS:27-30：光晕在画面边缘渐隐。
    const float screenBorderMask = DiscMask(ndc) * DiscMask(ndc * 0.8);

    const float kernelSize = max(push.params.x, 1.0);
    const float radius = kernelSize * 0.5;
    const float threshold = max(push.params.y, 1.0e-4);

    const ivec2 size = textureSize(uSource, 0);
    const vec2 texelSize = 1.0 / vec2(size);

    // gather 归一化：每个 tap 代表 pi*r^2/N 的源面积，再乘 UE 的 KernelAreaInverse(1/KernelSize^2)
    // -> pi*r^2/(N*KernelSize^2) = pi/(4N)。
    // 16 tap：48 tap 实测 SunFlare 0.81 ms（1080p），16 tap 0.29 ms；两者画面差 mean 0.35/255，
    // 而 48 tap 的预算门禁（effect-budget，基线 0.05 ms x 1.25）直接红。
    const int kTaps = 16;
    const float tapWeight = kPi / (4.0 * float(kTaps));

    vec3 acc = vec3(0.0);
    for (int i = 0; i < kTaps; ++i)
    {
        // 黄金角螺旋盘：半径按 sqrt 分布（面积均匀），方位角每步 2.39996 rad
        const float t = (float(i) + 0.5) / float(kTaps);
        const float r = sqrt(t) * radius;
        const float a = float(i) * 2.39996323;
        const vec2 uv = clamp(inUV + vec2(cos(a), sin(a)) * r * texelSize, vec2(0.0), vec2(1.0));

        const vec3 src = texture(uSource, uv).rgb;
        // UE LensFlareBlurVS:77-78 是二值判定 ThresholdScale = (Luminance < Threshold) ? 0 : 1；
        // 这里给一点过渡带，只为了压掉 48 tap gather 的台阶，几何形状不变。
        const float lit = smoothstep(threshold * 0.85, threshold * 1.15, luminance(src));
        const float shape = 1.0 - t;        // -> (1 - (r/R)^2)^2
        acc += src * (lit * shape * shape);
    }

    const vec3 flare = acc * tapWeight * push.flareColor.rgb * push.flareColor.a;
    outColor = vec4(flare * screenBorderMask, 1.0);
}
