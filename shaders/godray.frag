#version 450

// A18：屏幕空间体积光（depth-driven god rays）。
//
// 每个像素从太阳的屏幕位置向自己方向做径向 march：采样 G-Buffer 深度，
// 天空（深度==1）的采样点按 (weight * decay^i) 累加，几何遮挡的点记 0。
// 累加结果乘 intensity*density，再减 threshold（把「本来就是亮天空」的部分压掉，
// 只留真正的光路），最后乘色调以加色方式叠到 HDR。
//
// 云遮挡（TD-35，决策 179）：云层不写深度，所以这里另外读 A27 生成的云影覆盖度图
// （世界空间的俯视透射率图），把屏幕 UV 反投影成世界射线、与云层中线求交后取透射率，
// 乘到整个累加值上。太阳钻进云里时神光会自动变弱。
//
// 已知边界：云影图只覆盖相机周围一块正方形（默认 4096 m），图外一律当作「没有云」；
// 平面反射的那一遍神光不读这张图（第二遍 Lighting 也没有云）。

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(set = 1, binding = 0) uniform sampler2D depthTex;

// TD-35：A27 的云影覆盖度图（R8，R = 透射率：1 = 太阳照得到）。
// 云不写深度，所以「天空采样点被云挡住」这件事只能靠这张世界空间的图来判断。
layout(set = 1, binding = 1) uniform sampler2D cloudShadowTex;

layout(push_constant) uniform PushConstants
{
    vec4 sunUVParams; // xy=太阳屏幕 UV z=aspect w=inFront
    vec4 params0;     // x=intensity y=density z=decay w=weight
    vec4 params1;     // x=threshold y=sampleCount z=maxDistance w=falloff
    vec4 color;       // rgb=tint
    mat4 inverseProjectionView;
    vec4 cloudShadowMap;   // xy=centerXZ z=worldSize w=strength(0=关)
    vec4 cloudShadowLayer; // x=云层中线高度
} pc;

// TD-35：把屏幕 UV 反投影成世界射线，与云层中线平面求交，读云影图的透射率。
// 为什么按像素做一次而不是逐采样点做：光源在无穷远，云的遮挡在「一条视线上」是
// 连续量，逐采样点再插值只会让边缘更脏；而且这样每像素只多一次矩阵乘和一次采样。
float cloudTransmittance(vec2 uv)
{
    const float strength = clamp(pc.cloudShadowMap.w, 0.0, 1.0);
    if (strength < 1.0e-4)
        return 1.0;

    vec2 ndc = uv * 2.0 - 1.0;
    vec4 nearPoint = pc.inverseProjectionView * vec4(ndc, 0.0, 1.0);
    vec4 farPoint = pc.inverseProjectionView * vec4(ndc, 1.0, 1.0);
    if (abs(nearPoint.w) < 1.0e-6 || abs(farPoint.w) < 1.0e-6)
        return 1.0;

    vec3 origin = nearPoint.xyz / nearPoint.w;
    vec3 dir = normalize(farPoint.xyz / farPoint.w - origin);
    if (abs(dir.y) < 1.0e-5)
        return 1.0; // 视线平行于云层：交集在无穷远，当作没有云

    const float layerY = pc.cloudShadowLayer.x;
    const float t = (layerY - origin.y) / dir.y;
    if (t <= 0.0)
        return 1.0; // 云层在相机背后

    vec3 world = origin + dir * t;
    vec2 suv = (world.xz - pc.cloudShadowMap.xy) / max(pc.cloudShadowMap.z, 1.0) + 0.5;
    if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0)
        return 1.0; // 图外：没有数据就不压暗，和 lighting.frag 的边界处理一致

    // 边缘 5% 淡出：相机走到图边界时不会突然多出/少掉一片光柱。
    vec2 edge = min(suv, 1.0 - suv) * 20.0;
    float fade = clamp(min(edge.x, edge.y), 0.0, 1.0);

    float tex = clamp(texture(cloudShadowTex, suv).r, 0.0, 1.0);
    return mix(1.0, tex, strength * fade);
}

const int kMaxSamples = 32;
// tech-debt #36：远平面 5000 m + 正向深度，0.9999 只相当于 833 m，
// 超过 833 m 的地形/远山会被当成天空。这里贴着远平面判，只留浮点余量。
const float kSkyDepth = 1.0 - 1e-6;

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

        // 径向衰减（屏幕空间近似的 Mie 前向散射）。纯「天空掩码累加」在无遮挡的
        // 天空上给出的累计值几乎处处相等 —— 整屏被均匀提亮一层灰，而不是光柱。
        // 用「像素到太阳」的 aspect 校正距离做高斯衰减，光才聚在太阳周围。
        const vec2 rela = (inUV - sunUV) * vec2(pc.sunUVParams.z, 1.0);
        accum *= exp(-dot(rela, rela) * pc.params1.w);

        // TD-35：云挡住太阳时，这条视线上的光路整体变弱 —— 这是任务书 A18
        // 判据「太阳在云后亮度下降 ≥30%」缺的那一半。
        accum *= cloudTransmittance(inUV);
    }

    outColor = vec4(accum * pc.color.rgb, 1.0);
}
