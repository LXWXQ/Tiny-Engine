#version 450
// ===========================================================================
// 生灵（FaunaPass）顶点着色器
//
// 两条路径：
//   * 高清蒙皮路径（push.fade.y > 0.5，Resources/Fauna/fauna.bin 已加载）：
//     实例的 yawPhase.z / w 是当前与过渡 clip 编号，anim = (timeScale, roll, pitch, blend)；
//     从 storage buffer（set 1 binding 0）读取离线烘焙的逐帧姿态（snorm16 量化）并插值，
//     blend 在 clipA / clipB 之间过渡 —— 游动 / 振翅 / 跳跃 / 奔跑等动作由 Blender 烘焙。
//   * 旧程序化路径（缺资产时兜底）：沿用按种类的简单顶点位移。
// ===========================================================================

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inColor;
layout(location = 2) in vec3 inNormal;
layout(location = 3) in vec2 inUv;

layout(location = 4) in vec4 inPosScale;   // xyz = 世界位置，w = 缩放
layout(location = 5) in vec4 inYawPhase;   // x = 绕 Y 朝向，y = 动画相位，z = clipA，w = clipB
layout(location = 6) in vec4 inColorMix;   // rgb = 色调，a = 自发光混合
layout(location = 7) in vec4 inAnim;       // x = 时间缩放，y = 滚转，z = 俯仰，w = clipA->clipB 混合

layout(set = 0, binding = 0) uniform GlobalUbo {
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
} ubo;

layout(set = 1, binding = 0) readonly buffer FaunaAnim {
    uint words[];
} anim;

layout(push_constant) uniform FaunaPush {
    vec4 timeMode;   // x = 时间(秒), y = 风力, z = 种类(0 鱼 / 1 鸟 / 2 兔 / 3 鹿), w = 旧路径动画强度
    vec4 fade;       // x = 额外透明度, y = 是否使用高清蒙皮资产
} push;

layout(location = 0) out vec3 outColor;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec3 outWorldPos;
layout(location = 3) out float outSelfLit;
layout(location = 4) out float outAlpha;
layout(location = 5) out float outMaterial;

float s16(uint v)
{
    return float(int(v << 16) >> 16) / 32767.0;
}

void decodeVertex(uint frameBase, uint vertIndex, vec3 center, float halfExtent, out vec3 p, out vec3 n)
{
    const uint o = frameBase + vertIndex * 3u;
    const uint w0 = anim.words[o];
    const uint w1 = anim.words[o + 1u];
    const uint w2 = anim.words[o + 2u];
    p = center + vec3(s16(w0 & 0xFFFFu), s16(w0 >> 16), s16(w1 & 0xFFFFu)) * halfExtent;
    n = normalize(vec3(s16(w1 >> 16), s16(w2 & 0xFFFFu), s16(w2 >> 16)) + vec3(0.0, 1e-5, 0.0));
}

void sampleClip(uint clip, uint vc, uint vertIndex, vec3 center, float halfExtent, float time, out vec3 p, out vec3 n)
{
    const uint frames = max(anim.words[25u + clip], 1u);
    const float dur = max(uintBitsToFloat(anim.words[41u + clip]), 0.001);
    const uint first = anim.words[4u] + anim.words[9u + clip];
    const float ph = fract(time / dur) * float(frames);
    const uint f0 = uint(ph) % frames;
    const uint f1 = (f0 + 1u) % frames;
    const float w = fract(ph);
    vec3 p0, n0, p1, n1;
    decodeVertex(first + f0 * vc * 3u, vertIndex, center, halfExtent, p0, n0);
    decodeVertex(first + f1 * vc * 3u, vertIndex, center, halfExtent, p1, n1);
    p = mix(p0, p1, w);
    n = normalize(mix(n0, n1, w));
}

void main()
{
    vec3 local = inPosition;
    vec3 normal = inNormal;
    float roll = 0.0;
    float pitch = 0.0;

    const float mode = push.timeMode.z;
    const float strength = push.timeMode.w;
    const float phase = inYawPhase.y * 6.2831853;
    const float invScale = 1.0 / max(inPosScale.w, 0.05);

    if (push.fade.y > 0.5)
    {
        const uint kind = uint(mode + 0.5);
        const uint vc = anim.words[5u + kind];
        const uint vertIndex = uint(gl_VertexIndex);
        const uint boxBase = 57u + kind * 4u;
        const vec4 box = vec4(uintBitsToFloat(anim.words[boxBase]), uintBitsToFloat(anim.words[boxBase + 1u]),
                              uintBitsToFloat(anim.words[boxBase + 2u]), uintBitsToFloat(anim.words[boxBase + 3u]));
        const uint clipBase = kind * 4u;
        const uint clipA = clipBase + uint(inYawPhase.z + 0.5);
        const uint clipB = clipBase + uint(inYawPhase.w + 0.5);
        const float tAnim = push.timeMode.x * inAnim.x + inYawPhase.y * 3.0;
        vec3 pA, nA, pB, nB;
        sampleClip(clipA, vc, vertIndex, box.xyz, box.w, tAnim, pA, nA);
        sampleClip(clipB, vc, vertIndex, box.xyz, box.w, tAnim, pB, nB);
        const float blend = clamp(inAnim.w, 0.0, 1.0);
        local = mix(pA, pB, blend);
        normal = normalize(mix(nA, nB, blend));
        roll = inAnim.y;
        pitch = inAnim.z;
    }
    else if (mode < 0.5)
    {
        // ---- 鱼：头在 +Z、尾在 -Z，越靠尾摆幅越大 ----
        const float body = 1.0 - smoothstep(-0.38, 0.22, local.z);
        const float tail = 1.0 - smoothstep(-0.52, -0.28, local.z);
        const float sway = sin(push.timeMode.x * 7.5 + phase - (0.45 - local.z) * 5.5);
        local.x += sway * (0.085 * body + 0.16 * tail) * strength * invScale;
    }
    else if (mode < 1.5)
    {
        // ---- 鸟：两翼沿 ±X 展开 ----
        const float ax = abs(local.x);
        const float wing = smoothstep(0.07, 0.30, ax);
        const float flutter = 6.0 + 2.5 * fract(inYawPhase.y * 7.0);
        const float flap = sin(push.timeMode.x * flutter + phase);
        const float glide = 0.22 + 0.78 * smoothstep(-0.2, 0.6, sin(push.timeMode.x * 0.55 + phase * 0.35));
        local.y += (flap * 0.34 * wing + 0.05 * (1.0 - smoothstep(0.0, 0.10, ax))) * glide * strength * invScale;
        local.y += wing * wing * 0.10 * strength * invScale;
    }
    else if (mode < 2.5)
    {
        // ---- 野兔：整只跳跃 ----
        const float hop = pow(abs(sin(push.timeMode.x * 3.6 + phase)), 1.5);
        local.y += hop * 0.32 * strength * invScale;
    }
    else
    {
        // ---- 鹿：头颈（z > 0.30）低首 / 抬头 ----
        const float head = smoothstep(0.28, 0.55, local.z);
        const float nod = sin(push.timeMode.x * 0.9 + phase) * 0.5 + 0.5;
        local.y += (nod - 0.35) * 0.09 * head * strength * invScale;
    }

    // 朝向：Ry(yaw) * Rx(pitch) * Rz(roll)（列主序构造）
    const float cy = cos(inYawPhase.x), sy = sin(inYawPhase.x);
    const float cx = cos(pitch), sx = sin(pitch);
    const float cz = cos(roll), sz = sin(roll);
    const mat3 ry = mat3(cy, 0.0, -sy, 0.0, 1.0, 0.0, sy, 0.0, cy);
    const mat3 rx = mat3(1.0, 0.0, 0.0, 0.0, cx, sx, 0.0, -sx, cx);
    const mat3 rz = mat3(cz, sz, 0.0, -sz, cz, 0.0, 0.0, 0.0, 1.0);
    const mat3 rot = ry * rx * rz;
    const vec3 rotated = rot * local;
    const vec3 rotatedNormal = rot * normal;
    const vec3 world = inPosScale.xyz + rotated * inPosScale.w;

    outColor = inColor * inColorMix.rgb;
    outNormal = rotatedNormal;
    outWorldPos = world;
    outSelfLit = inColorMix.a;
    outAlpha = push.fade.x;
    outMaterial = mode;
    gl_Position = ubo.projectionView * vec4(world, 1.0);
}
