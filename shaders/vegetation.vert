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
    vec4 timeWind;   // x=time, y=wind strength, z=mode (0 grass, 1 near 3D tree, 2 far billboard), w=grass fade radius / 3D tree radius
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
    // ---- mode 2：远景树广告牌 quad（朝向相机的 2 三角形卡片，顶点由 gl_VertexIndex 生成）----
    // 实例数据与近景 3D 树完全相同（同一个静态远景格缓冲）；落在 3D 树半径内的实例在这里折叠掉，
    // 与分块 3D 树按距离精确互补，不重不漏。颜色来自启动时烘焙的 impostor 图集（左格针叶、右格阔叶）。
    if (push.timeWind.z > 1.5)
    {
        const float cornerX = float(gl_VertexIndex & 1);
        const float cornerY = float((gl_VertexIndex >> 1) & 1);
        const vec3 base = instancePositionScale.xyz;
        const float treeH = instancePositionScale.w * 1.50;
        const float treeW = treeH * 0.94;
        // 裙边：380 m 外地形走粗 LOD，山脊被削低，树若按全分辨率高度场落点会悬空；
        // 广告牌向下多画 0.65 个树高（图集恒取最底一行的树干基像素），像树干一样插进地里，
        // 平地/山坡上被地形深度遮挡，只有粗 LOD 把地面削低的山脊处才露出来补缝。
        const float skirt = treeH * 0.65;
        const float totalH = treeH + skirt;
        const float localY = (cornerY * totalH - skirt) / treeH;
        const float nearR = push.timeWind.w;
        const vec2 toCam2 = base.xz - ubo.cameraPos.xz;
        const float d2 = dot(toCam2, toCam2);
        if (d2 < nearR * nearR || d2 < 2.25)
        {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
        vec3 fwd = ubo.cameraPos.xyz - base;
        fwd.y = 0.0;
        const float fl = length(fwd);
        fwd = fl > 1e-4 ? fwd / fl : vec3(0.0, 0.0, 1.0);
        const vec3 right = vec3(fwd.z, 0.0, -fwd.x);
        // 顶部风摆：与 3D 树同一套风相位（只摆顶部，幅度小于网格树）
        const float t = push.timeWind.x;
        const float phase = instanceRotationTint.z;
        const float wind = push.timeWind.y;
        const float sway = sin(t * 1.7 + phase * 6.2831853 + base.x * 0.35 + base.z * 0.27);
        const float flutter = sin(t * 3.1 + phase * 11.0 + base.x * 0.9 + base.z * 0.7);
        vec3 world = base + right * ((cornerX - 0.5) * treeW) + vec3(0.0, cornerY * totalH - skirt, 0.0);
        world.x += sway * 0.10 * wind * max(localY, 0.0) * treeH;
        world.z += flutter * 0.03 * wind * max(localY, 0.0) * treeH;

        const float cellU = instanceColor.a > 0.5 ? 0.5 : 0.0;
        fragWorldPos = world;
        fragNormal = normalize(vec3(fwd.x, 0.72, fwd.z));
        // 图集只有上半幅（512 高里的 0..255 行）烘焙了内容：v 必须落在 [0.004, 0.499]，否则下半个广告牌采到空行被剔除。
        fragUV = vec2(cellU + mix(0.004, 0.496, cornerX), mix(0.499, 0.004, cornerY));
        fragTint = instanceColor.rgb;
        fragShade = 1.0;
        fragCanopy = 1.0;
        fragShadowDisc = 0.0;
        fragLocalY = localY;
        fragPhase = phase;
        fragTreeType = instanceColor.a;
        gl_Position = ubo.projectionView * vec4(world, 1.0);
        return;
    }

    const bool isTree = push.timeWind.z > 0.5;

    // RTR4-KB 19.7（剔除置于最前置）/ 19.9（实例级包围球测试）：远景树按 512 m 格整格提交，
    // 格内大量树在视锥之外；逐实例把整个包围球测一遍，球在视锥外的树把顶点压到裁剪外
    // （视锥内的树不受影响 —— 不是距离剔除，画面不变）。
    if (isTree)
    {
        const float w = instancePositionScale.w;          // 实例高度（m）
        // 中心放树冠中部、半径取 1.0w：覆盖树顶（1.19 几何 × 1.24 stretch = 1.48w）、
        // 树冠最大径向 0.79w 与倾斜 0.27w 的合成，略保守所以不会剔掉可见的树。
        const vec3 center = instancePositionScale.xyz + vec3(0.0, w * 0.70, 0.0);
        const float radius = w * 1.00;
        const mat4 M = ubo.projectionView;
        const vec4 r0 = vec4(M[0].x, M[1].x, M[2].x, M[3].x);
        const vec4 r1 = vec4(M[0].y, M[1].y, M[2].y, M[3].y);
        const vec4 r2 = vec4(M[0].z, M[1].z, M[2].z, M[3].z);
        const vec4 r3 = vec4(M[0].w, M[1].w, M[2].w, M[3].w);
        const vec4 c = vec4(center, 1.0);
        vec4 pl;
        bool outside = false;
        pl = r3 + r0; outside = outside || (dot(pl, c) < -radius * length(pl.xyz));   // 左
        pl = r3 - r0; outside = outside || (dot(pl, c) < -radius * length(pl.xyz));   // 右
        pl = r3 + r1; outside = outside || (dot(pl, c) < -radius * length(pl.xyz));   // 下
        pl = r3 - r1; outside = outside || (dot(pl, c) < -radius * length(pl.xyz));   // 上
        pl = r2;      outside = outside || (dot(pl, c) < -radius * length(pl.xyz));   // 近
        pl = r3 - r2; outside = outside || (dot(pl, c) < -radius * length(pl.xyz));   // 远
        if (outside)
        {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
    }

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
