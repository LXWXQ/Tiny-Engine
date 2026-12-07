#version 450

// A18：屏幕空间体积光（depth-driven god rays）。
//
// 每个像素从太阳的屏幕位置向自己方向做径向 march：采样 G-Buffer 深度，
// 天空（深度==1）的采样点按 (weight * decay^i) 累加，几何遮挡的点记 0。
// 累加结果乘 intensity*density，再减 threshold（把「本来就是亮天空」的部分压掉，
// 只留真正的光路），最后乘色调以加色方式叠到 HDR。
//
// 已知边界：云层不写深度（见 known-limits），所以云挡太阳时神光不会自动变弱；
// 这一条在任务书 A18 的验收判据里要求「云后亮度下降 ≥30%」，
// 当前实现只能靠 intensity 手工调（已记为 tech-debt）。

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(binding = 0) uniform sampler2D depthTex;

layout(push_constant) uniform PushConstants
{
    vec4 sunUVParams; // xy=太阳屏幕 UV z=aspect w=inFront
    vec4 params0;     // x=intensity y=density z=decay w=weight
    vec4 params1;     // x=threshold y=sampleCount z=maxDistance w=unused
    vec4 color;       // rgb=tint
} pc;

const int kMaxSamples = 32;
const float kSkyDepth = 0.99999;

void main()
{
    vec2 sunUV = pc.sunUVParams.xy;
    float inFront = pc.sunUVParams.w;
    float sampleCount = clamp(pc.params1.y, 1.0, float(kMaxSamples));

    vec3 accum = vec3(0.0);
    if (inFront > 0.5)
    {
        vec2 delta = (sunUV - inUV) / sampleCount;
        vec2 uv = inUV;
        float decay = 1.0;
        for (int i = 0; i < kMaxSamples; ++i)
        {
            if (float(i) >= sampleCount)
                break;
            uv += delta;
            float depth = texture(depthTex, clamp(uv, vec2(0.0), vec2(1.0))).r;
            float sky = depth >= kSkyDepth ? 1.0 : 0.0;
            accum += sky * decay * pc.params0.w;
            decay *= pc.params0.z;
        }
        accum *= pc.params0.x * pc.params0.y;
        accum = max(accum - vec3(pc.params1.x), vec3(0.0));
    }

    outColor = vec4(accum * pc.color.rgb, 1.0);
}
