#version 450

layout(location = 0) in vec3 fragWorldPos;
layout(location = 1) in vec3 fragNormal;
layout(location = 2) in vec2 fragUV;
layout(location = 3) in vec3 fragTint;
layout(location = 4) in float fragShade;
layout(location = 5) in float fragCanopy;
layout(location = 6) in float fragShadowDisc;
layout(location = 7) in float fragLocalY;
layout(location = 8) in float fragPhase;
layout(location = 9) in float fragTreeType;   // 0 = conifer, 1 = broadleaf (only meaningful in tree mode)

layout(location = 0) out vec4 outPosition;
layout(location = 1) out vec4 outNormal;
layout(location = 2) out vec4 outAlbedo;
layout(location = 3) out vec4 outPBR;
layout(location = 4) out vec2 outVelocity;

layout(set = 0, binding = 0) uniform GlobalUbo {
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
} ubo;

// 植被贴图（set 1，CC0 ambientCG 素材预处理后入库，见 tools/PrepareVegetationTextures.py）：
//   0 = LeafSet009 2x2 叶簇图集    1 = LeafSet019 2x2 针叶枝图集    2 = Bark012 树皮
//   3 = Foliage001 2x2 草簇图集
// 贴图没加载到时不会采样（push.textureParams.x = 0 走程序化回退）。
layout(set = 1, binding = 0) uniform sampler2D leafAtlas;
layout(set = 1, binding = 1) uniform sampler2D needleAtlas;
layout(set = 1, binding = 2) uniform sampler2D barkAlbedo;
layout(set = 1, binding = 3) uniform sampler2D grassAtlas;
// 4 = 远景树广告牌 impostor 图集（启动时由 LOD0 针叶/阔叶树网格烘焙，左格针叶右格阔叶）。
layout(set = 1, binding = 4) uniform sampler2D treeImpostorAtlas;

layout(push_constant) uniform Push {
    vec4 timeWind;      // x=time, y=wind, z=mode, w=grass fade radius / 3D tree radius
    vec4 grassColor;
    vec4 treeColor;
    vec4 trunkColor;
    vec4 textureParams; // x = 1 植被贴图就绪（alpha cutout 路径），y = 1 impostor 图集就绪
} push;

float hash21(vec2 p)
{
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float valueNoise(vec2 p)
{
    const vec2 i = floor(p);
    const vec2 f = fract(p);
    const vec2 u = f * f * (3.0 - 2.0 * f);
    const float a = hash21(i);
    const float b = hash21(i + vec2(1.0, 0.0));
    const float c = hash21(i + vec2(0.0, 1.0));
    const float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

void main()
{
    vec3 albedo;
    vec3 normal;
    float roughness;
    // G-buffer 法线 alpha 在本引擎里是 SSAO 的「参与策略掩码」（0 = 跳过）。
    // 草叶与假阴影片跳过 GTAO：草像素占屏大、叠了 GTAO 每帧多花约 2 ms 却几乎看不出差别。
    float ssaoMask = 1.0;

    const vec3 sunDir = normalize(-ubo.lightDirection.xyz);
    const vec3 viewDir = normalize(fragWorldPos - ubo.cameraPos.xyz);

    if (push.timeWind.z > 1.5)
    {
        // ---- 远景树广告牌（mode 2）：impostor 图集已烘焙则直接采样（颜色含烘焙光照/树干/冠层），
        //      否则按格内坐标程序化剪影回退。法线朝相机并向上偏，AO 掩码 0 跳过 GTAO。 ----
        normal = normalize(mix(fragNormal, vec3(0.0, 1.0, 0.0), 0.40));
        if (push.textureParams.y > 0.5)
        {
            const float h = clamp(fragLocalY, 0.0, 1.0);
            // 裙边段（fragLocalY < 0， clamped 为 0）恒取图集最底行 = 树干基像素，向下延伸成树干柱。
            const vec2 atlasUV = vec2(fragUV.x, mix(0.499, 0.004, h));
            const vec4 tex = texture(treeImpostorAtlas, atlasUV);
            if (tex.a < 0.40)
                discard;
            const float shade = mix(0.78, 1.06, smoothstep(0.0, 0.60, h));
            const float back = pow(clamp(dot(viewDir, -sunDir), 0.0, 1.0), 2.0);
            albedo = tex.rgb * shade * (0.94 + 0.24 * back);
        }
        else
        {
            const float cx = fract(fragUV.x * 2.0) - 0.5;
            const float h = clamp(fragLocalY, 0.0, 1.0);
            const bool broad = fragTreeType > 0.5;
            const float halfW = broad
                ? 0.46 * sin(clamp((h - 0.18) / 0.82, 0.0, 1.0) * 3.14159)
                : 0.42 * (1.0 - h) + 0.03;
            if (abs(cx) > max(halfW, 0.001) || h < 0.18)
                discard;
            albedo = mix(fragTint, vec3(0.18, 0.26, 0.10), 0.25) * mix(0.55, 1.05, h);
        }
        roughness = 0.86;
        ssaoMask = 0.0;
    }
    else if (push.timeWind.z < 0.5)
    {
        // ---- 草：交叉卡片簇（Foliage001 草簇图集 alpha cutout；缺贴图时按格内程序化叶片回退）----
        // 距离抖动淡出：草半径外缘用 4x4 Bayer 网点渐渐散掉，不再是一条被切齐的圆边。
        const float distToCam = length(fragWorldPos - ubo.cameraPos.xyz);
        const float fadeStart = push.timeWind.w * 0.84;
        if (distToCam > fadeStart)
        {
            const float fadeT = clamp((distToCam - fadeStart) /
                                      max(push.timeWind.w * 0.16, 0.01), 0.0, 1.0);
            const vec2 px = floor(mod(gl_FragCoord.xy, 4.0));
            const float b2 = (mod(px.x, 2.0) * 2.0 + mod(px.y, 2.0) * 3.0) * 0.25;
            if (b2 < fadeT)
                discard;
        }
        const float t = clamp(fragLocalY, 0.0, 1.0);   // 0 = 叶根，1 = 叶尖
        const float ao = mix(0.46, 1.0, smoothstep(0.0, 0.42, t));
        // 透光：逆光时叶尖发亮
        const float back = pow(clamp(dot(viewDir, -sunDir), 0.0, 1.0), 3.0);
        if (push.textureParams.x > 0.5)
        {
            const vec4 tex = texture(grassAtlas, fragUV);
            if (tex.a < 0.34)
                discard;
            // 实例色调只做色相偏移（保留实拍叶片的明暗与枯黄尖），根部压暗、尖端透亮。
            const float lum = max(dot(fragTint, vec3(0.2126, 0.7152, 0.0722)), 0.001);
            const vec3 hue = fragTint / lum;
            albedo = tex.rgb * mix(vec3(1.0), hue, 0.45) * ao * 1.10;
            albedo = mix(albedo, albedo * vec3(1.14, 1.06, 0.82),
                         smoothstep(0.62, 1.0, t) * 0.35);
            albedo *= 0.90 + 0.40 * back * t;
        }
        else
        {
            // 程序化回退：格内 5 片披针形叶片（格内列哈希决定宽窄/弯向），不依赖贴图。
            const float localU = fract(fragUV.x * 2.0);
            const float colId = floor(localU * 5.0);
            const float cx = fract(localU * 5.0) * 2.0 - 1.0;
            const float rnd = hash21(vec2(colId, 17.0) + fragPhase * 13.0);
            const float width = mix(0.84, 0.06, pow(t, 1.35)) * (0.55 + 0.45 * rnd);
            const float bend = (rnd - 0.5) * 0.9 * t * t;
            if (abs(cx - bend) > width)
                discard;
            const float edge = 1.0 - abs(cx - bend) / max(width, 0.001);
            const float grain = 0.5 * valueNoise(fragWorldPos.xz * 21.0 + vec2(fragWorldPos.y * 17.0)) +
                0.5 * valueNoise(fragWorldPos.xz * 46.0 + vec2(-fragWorldPos.y * 33.0));
            albedo = fragTint * vec3(0.90, 1.04, 0.80) * mix(0.44, 1.16, t) * ao * mix(0.82, 1.10, edge);
            albedo *= 0.84 + 0.32 * grain;
            albedo = mix(albedo, albedo * vec3(1.26, 1.12, 0.68), smoothstep(0.60, 1.0, t) * 0.42);
            albedo *= 0.92 + 0.42 * back * t;
        }
        normal = normalize(mix(fragNormal, vec3(0.0, 1.0, 0.0), 0.35));
        roughness = 0.86;
        ssaoMask = 0.0;
    }
    else if (fragShadowDisc > 0.5)
    {
        // 树脚接触阴影盘：压暗根部周围，避免「浮空树」。
        const float radial = length((fragUV - vec2(0.5)) * 2.0);
        const float fall = 1.0 - smoothstep(0.10, 1.0, radial);
        // 逐像素哈希抖动把不透明圆盘读成柔和散点阴影（G-buffer 不做 alpha 混合）。
        const float dither = hash21(gl_FragCoord.xy + fragPhase * 31.0);
        if (fall * 0.62 < dither)
            discard;
        albedo = fragTint * 0.22;
        normal = vec3(0.0, 1.0, 0.0);
        roughness = 1.0;
        ssaoMask = 0.0;
    }
    else if (fragCanopy > 0.5 && fragTreeType > 0.5)
    {
        // ---- 阔叶叶团卡片：叶簇图集 alpha cutout（贴图缺失时回退程序化裁形）----
        const float shade = mix(0.42, 1.08, clamp(fragShade, 0.0, 1.0));
        const float up = clamp(fragNormal.y * 0.5 + 0.5, 0.0, 1.0);
        const float back = pow(clamp(dot(viewDir, -sunDir), 0.0, 1.0), 2.0);
        if (push.textureParams.x > 0.5)
        {
            const vec4 tex = texture(leafAtlas, fragUV);
            if (tex.a < 0.32)
                discard;
            // 实例色调只做轻微偏色：主色来自真实叶片照片。
            const vec3 tintNorm = fragTint / max(max(fragTint.r, max(fragTint.g, fragTint.b)), 0.001);
            albedo = tex.rgb * shade * mix(0.55, 1.05, up) * (0.90 + 0.42 * back) *
                     mix(vec3(1.0), tintNorm, 0.30);
        }
        else
        {
            const vec2 q = fragUV * 2.0 - 1.0;
            const float r = length(q);
            const vec2 wq = fragWorldPos.xz + vec2(fragWorldPos.y * 0.71, -fragWorldPos.y * 0.53);
            const float n1 = valueNoise(wq * 9.0);
            const float n2 = valueNoise(wq * 23.0 + vec2(7.3, 2.1));
            const float n3 = valueNoise(wq * 47.0 + vec2(-3.1, 12.7));
            const float sil = r + (0.5 - n1) * 0.80 + (0.5 - n2) * 0.40 + (0.5 - n3) * 0.22;
            if (sil > 0.68)
                discard;
            const float leaf = smoothstep(0.32, 0.72, n2 * 0.6 + n1 * 0.4);
            albedo = fragTint * vec3(0.94, 1.04, 0.88) * shade * mix(0.48, 1.10, up) *
                     mix(0.72, 1.26, leaf);
            albedo *= 0.90 + 0.45 * back * (1.0 - leaf * 0.5);
        }
        normal = normalize(mix(fragNormal, vec3(0.0, 1.0, 0.0), 0.35));
        roughness = 0.82;
    }
    else if (fragCanopy > 0.5)
    {
        // ---- 针叶枝条：针叶枝图集 alpha cutout（贴图缺失时回退程序化裁形）----
        const float shade = mix(0.34, 1.08, clamp(fragShade, 0.0, 1.0));
        const float up = clamp(fragNormal.y * 0.5 + 0.5, 0.0, 1.0);
        const float back = pow(clamp(dot(viewDir, -sunDir), 0.0, 1.0), 2.5);
        if (push.textureParams.x > 0.5)
        {
            const vec4 tex = texture(needleAtlas, fragUV);
            if (tex.a < 0.30)
                discard;
            const vec3 tintNorm = fragTint / max(max(fragTint.r, max(fragTint.g, fragTint.b)), 0.001);
            albedo = tex.rgb * shade * mix(0.55, 1.05, up) * (0.88 + 0.40 * back) *
                     mix(vec3(1.0), tintNorm, 0.25);
        }
        else
        {
            const float side = fragUV.x * 2.0 - 1.0;
            const float edgeDist = 1.0 - abs(side);
            const float needleEdge = valueNoise(fragWorldPos.xz * 6.2 + fragWorldPos.y * 5.1) * 0.40 +
                valueNoise(fragWorldPos.xz * 19.0 + vec2(fragWorldPos.y * 15.0)) * 0.30;
            if (edgeDist < 0.10 + needleEdge * 0.38)
                discard;
            const float ridge = edgeDist;   // 0 在枝缘，1 在中脊
            const float clump = valueNoise(fragWorldPos.xz * 2.2 + fragWorldPos.y * 1.9);
            const float needle = 0.5 * valueNoise(fragWorldPos.xz * 24.0 + vec2(fragWorldPos.y * 18.0)) +
                0.5 * valueNoise(fragWorldPos.xz * 55.0 + vec2(-fragWorldPos.y * 41.0));
            albedo = fragTint * vec3(0.90, 1.02, 0.88) * shade * mix(0.46, 1.08, up) *
                     mix(0.54, 1.24, smoothstep(0.22, 0.78, clump)) * (0.78 + 0.42 * needle) *
                     mix(0.80, 1.10, ridge);
            albedo *= 0.90 + 0.40 * back * (1.0 - ridge * 0.45);
        }
        normal = normalize(mix(fragNormal, vec3(0.0, 1.0, 0.0), 0.18));
        roughness = 0.84;
    }
    else
    {
        // ---- 树干与枝：树皮贴图（几何 uv.x 沿周向，避免 atan 的 ±pi 接缝）----
        const float up = clamp(fragNormal.y * 0.5 + 0.5, 0.0, 1.0);
        if (push.textureParams.x > 0.5)
        {
            const vec2 buv = vec2(fragUV.x * 2.0, fragLocalY * 5.0);
            const vec4 tex = texture(barkAlbedo, buv);
            const vec3 trunkNorm = push.trunkColor.rgb /
                max(max(push.trunkColor.r, max(push.trunkColor.g, push.trunkColor.b)), 0.001);
            albedo = tex.rgb * mix(vec3(0.55), vec3(1.0), trunkNorm) * (0.78 + 0.28 * up);
            albedo *= mix(0.55, 1.0, smoothstep(0.0, 0.22, fragLocalY));
        }
        else
        {
            const float around = atan(fragNormal.x, fragNormal.z);
            const float bark = valueNoise(vec2(around * 2.6, fragLocalY * 11.0));
            const float barkFine = valueNoise(vec2(around * 9.0, fragLocalY * 46.0));
            albedo = push.trunkColor.rgb * (0.56 + 0.46 * bark) * (0.78 + 0.28 * up) *
                     (0.90 + 0.18 * barkFine);
            albedo *= mix(0.60, 1.0, smoothstep(0.0, 0.30, fragLocalY));
        }
        normal = normalize(fragNormal);
        roughness = 0.92;
    }

    // RTR4-KB 18.4（按距离简化着色器）/ 19.9（以屏幕误差选 LOD）：GTAO 半径只有 0.5 m，
    // 树在 150 m 外 AO 特征已不足数像素，却和近景一样按整屏像素付 GTAO+SSGI 的逐像素步进。
    // 与草一致：超出该距离的树写 ssaoMask = 0，ssao.frag 读样本后直接早退成 1.0。
    if (push.timeWind.z > 0.5)
    {
        const float aoDist = length(fragWorldPos - ubo.cameraPos.xyz);
        if (aoDist > 150.0)
            ssaoMask = 0.0;
    }

    outPosition = vec4(fragWorldPos, 1.0);
    outNormal = vec4(normal, ssaoMask);
    outAlbedo = vec4(albedo, 1.0);
    outPBR = vec4(0.0, roughness, 0.0, 1.0);
    outVelocity = vec2(0.0);
}
