#version 450
#extension GL_EXT_nonuniform_qualifier : require   // D-3 bindless 的数组索引

// 几何管线 split（决策 110）：同一份片元着色器编出两个变体。
//   TINY_EARLY_Z  -> 不透明变体：没有 discard，且强制 early_fragment_tests，
//                     于是这条管线能吃到 early-Z / hi-Z（省 0.28~0.36 ms）。
//   默认          -> alpha-test 变体：保留 discard，不强制早期深度（否则被丢弃的
//                     片元也写深度，alpha 边缘会出现 1.2 万像素量级的遮挡瑕疵）。
#ifdef TINY_EARLY_Z
layout(early_fragment_tests) in;
#define TINY_DISCARD() ;
#else
#define TINY_DISCARD() discard;
#endif
layout(location = 0) in vec3 fragColor;
layout(location = 1) in vec3 fragPosWorld;
layout(location = 2) in vec3 fragNormalWorld;
layout(location = 3) in vec2 fragUV;
layout(location = 4) in vec3 fragPosLocal;
layout(location = 5) in vec3 fragNormalLocal;
layout(location = 6) flat in float fragTerrainLodBlend;
layout(location = 7) flat in uint fragTerrainLodBlendMode;
// F1：GPU 驱动提交下，材质参数来自实例缓冲而不是 push constant。
layout(location = 8) flat in uint fragInstanceIndex;
layout(location = 9) in vec4 fragCurrClip;
layout(location = 10) in vec4 fragPrevClip;

// 向 4 个 G-Buffer 颜色附件输出。
// 编号是「输出槽位」而不是附件序号 —— 动态渲染下附件集合由 GeometryPass
// 在渲染图里声明（Position/Normal/Albedo/Pbr/Depth），这里只管按槽位写。
layout(location = 0) out vec4 outPosition;
layout(location = 1) out vec4 outNormal;
layout(location = 2) out vec4 outAlbedo;
layout(location = 3) out vec4 outPBR;
// P5-1 运动矢量：半分辨率 NDC 差值 = UV 增量，TAA/运动模糊用它重投影。
layout(location = 4) out vec2 outVelocity;

// ---------------------------------------------------------------------------
// D-3 bindless：材质纹理不再是"每材质一个描述符集"，而是 4 个纹理数组，
// 用同一个材质下标去索引。
//
// 为什么要 nonuniformEXT：同一个 draw call 里，不同像素可能属于不同子网格、
// 用到不同材质下标。没有这个限定符，GLSL 假定数组索引在一次 draw 内是
// "uniform"（所有调用一致），驱动就可以只取一次描述符 —— 结果就是整片
// 用一个材质画出来。加上它等于告诉编译器"索引可能逐像素不同"。
//
// 数组长度是运行期决定的（VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT），
// 所以这里写 [] 而不是写死 256。
// ---------------------------------------------------------------------------
layout(set = 1, binding = 0) uniform sampler2D albedoMaps[];
layout(set = 1, binding = 1) uniform sampler2D normalMaps[];
layout(set = 1, binding = 2) uniform sampler2D metallicMaps[];
layout(set = 1, binding = 3) uniform sampler2D roughnessMaps[];

// E3: glTF 材质 factor（baseColor / metallic / roughness），按材质槽位索引。
// 放在全局 set（set 0, binding 10）：bindless 材质 set 只有 4 个纹理数组，
// 而 factor 是"每材质一份的标量"，用 SSBO 最省事，也同时适用于
// CPU 路径和 GPU 驱动提交（两者都绑 set 0）。
// 每材质两个 vec4（baseColor、metalRough）在缓冲里平铺成 vec4 数组，
// 下标 = matId * 2 与 matId * 2 + 1，对应 C++ 侧 32 字节的
// MaterialFactorRecord。扁平数组的 stride 显式可验证（16 字节）。
layout(set = 0, binding = 10) readonly buffer MaterialFactorBlock {
    vec4 factors[];
} materialFactors;

// Terrain stage 6: eight fixed material layers. Layer order is sand, grass,
// rock, snow, dirt, forest, gravel, drygrass and matches
// TerrainTextureGenerator / TerrainMaterial. Bindings are grouped per map:
// 0..7 albedo, 8..15 normal, 16..23 heightRoughness (r = height, g = roughness).
layout(set = 2, binding = 0) uniform sampler2D terrainAlbedoSand;
layout(set = 2, binding = 1) uniform sampler2D terrainAlbedoGrass;
layout(set = 2, binding = 2) uniform sampler2D terrainAlbedoRock;
layout(set = 2, binding = 3) uniform sampler2D terrainAlbedoSnow;
layout(set = 2, binding = 4) uniform sampler2D terrainAlbedoDirt;
layout(set = 2, binding = 5) uniform sampler2D terrainAlbedoForest;
layout(set = 2, binding = 6) uniform sampler2D terrainAlbedoGravel;
layout(set = 2, binding = 7) uniform sampler2D terrainAlbedoDryGrass;
layout(set = 2, binding = 8) uniform sampler2D terrainNormalSand;
layout(set = 2, binding = 9) uniform sampler2D terrainNormalGrass;
layout(set = 2, binding = 10) uniform sampler2D terrainNormalRock;
layout(set = 2, binding = 11) uniform sampler2D terrainNormalSnow;
layout(set = 2, binding = 12) uniform sampler2D terrainNormalDirt;
layout(set = 2, binding = 13) uniform sampler2D terrainNormalForest;
layout(set = 2, binding = 14) uniform sampler2D terrainNormalGravel;
layout(set = 2, binding = 15) uniform sampler2D terrainNormalDryGrass;
// r = height, g = roughness (b/a reserved). Packing avoids extra texture
// fetches per terrain pixel.
layout(set = 2, binding = 16) uniform sampler2D terrainHeightRoughnessSand;
layout(set = 2, binding = 17) uniform sampler2D terrainHeightRoughnessGrass;
layout(set = 2, binding = 18) uniform sampler2D terrainHeightRoughnessRock;
layout(set = 2, binding = 19) uniform sampler2D terrainHeightRoughnessSnow;
layout(set = 2, binding = 20) uniform sampler2D terrainHeightRoughnessDirt;
layout(set = 2, binding = 21) uniform sampler2D terrainHeightRoughnessForest;
layout(set = 2, binding = 22) uniform sampler2D terrainHeightRoughnessGravel;
layout(set = 2, binding = 23) uniform sampler2D terrainHeightRoughnessDryGrass;

// 材质下标通过 push constant 传进来（见 SimplePushConstantData::materialId）
layout(push_constant) uniform Push {
    mat4 modelMatrix;
    mat4 normalMatrix;
    // x = 材质槽位下标，y = 是否有效（0 = 天空盒/网格这类不需要材质的物体）
    uvec2 material;
    float alphaCutoff;
    uint alphaMasked;
    // 1 = 材质没有 albedo 贴图，用程序化棋盘格代替
    uint albedoFallback;
    // 棋盘格密度（由 CPU 按模型包围盒算好）
    float checkerScale;
    // 有 UV 时的归一化：(uv - zw) * xy
    vec4 checkerUvTransform;
    uint terrainMode;
    float terrainMinY;
    float terrainHeightRange;
    float terrainDetailStrength;
    float terrainUvTiling;
    uint terrainMaterialStyle;
    float terrainLodBlend;
    uint terrainLodBlendMode;
    uint gpuScene;
    uint terrainBatched;
    // C1：平面反射相机在水下，丢弃水位以下的片元（否则湖底会遮挡反射）。
    float clipY;
    uint clipMode;
} push;

// F1：与 shaders/scene_cull.comp / mrt.vert 的 InstanceRecord 严格一致。
struct InstanceRecord
{
    mat4 model;
    mat4 normal;
    uvec4 flags;
    vec4 misc;
    vec4 uvTransform;
    vec4 boundsMin;
    vec4 boundsMax;
    uvec4 draw;
    mat4 previousModel; // 上一次结构上传时的世界矩阵；片元阶段不读，只是让 stride 与顶点缓冲一致
};
layout(set = 3, binding = 0) readonly buffer InstanceBuffer { InstanceRecord instances[]; };

// GPU 驱动提交时材质参数在实例缓冲里；统一复制到这份可写副本，
// 主流程与棋盘格函数都读它，避免在几十处分支里分别判断来源。
// 注意：push_constant 块不能再声明额外实例，所以这里用只含材质字段的副本结构。
struct MaterialParams
{
    uvec2 material;
    float alphaCutoff;
    uint alphaMasked;
    uint albedoFallback;
    float checkerScale;
    vec4 checkerUvTransform;
};
MaterialParams gMaterial;

// 程序化棋盘格。
//
// 用途：没有有效材质槽位 / 材质没有 albedo 贴图时，用它代替"默认白纹理"。
// 纯白渲染会让物体变成一团没有细节的白块 —— 看不出形状、朝向、有没有在动。
// 棋盘格能同时暴露：轮廓、UV 方向、物体的旋转。
//
// 【为什么不用 UV】
//   1. 不同模型/不同面的 UV 尺度可能完全不一致 —— 同一个立方体六个面会显示
//      出密度不同的格子，看起来像"贴图错了"；
//   2. 还有些模型（debug_cube.obj、plane.obj）根本没有有效 UV；
//   3. UV 频率一旦过高就会产生摩尔纹。
// 改用**局部空间坐标 + 局部法线**做三平面投影：任何多面体、球体、
// 规则/不规则平面都能出格子，且格子跟着物体旋转、不会随世界坐标滑动。
//
// 【为什么必须 clamp】
//   下面的盒式滤波是对"方波"的近似。滤波窗口比格子小时，表达式会外插到
//   [-1.5, 2.5] 而不是 [0,1]。负的 albedo 会写进 G-Buffer，而 PresentPass
//   的 ACES 对负输入会 clamp 到**白色**（分子分母同时为负 -> 正值），
//   表现就是"本该是黑格子的地方全变成白的，只剩格子缝是暗的"。
//   所以这里必须把 pattern 夹到 [0,1]。
float checkerFiltered(vec2 p, vec2 dpdx, vec2 dpdy)
{
    // 盒式滤波：w = 一个像素在 p 空间覆盖的宽度。
    // 格子周期是 2，所以半宽正好覆盖"半格"的过渡带。
    vec2 w = (abs(dpdx) + abs(dpdy)) * 0.5 + 1e-5;
    vec2 i = 2.0 * (abs(fract((p - w) * 0.5) - 0.5)
                  - abs(fract((p + w) * 0.5) - 0.5)) / w;
    return clamp(0.5 - 0.5 * i.x * i.y, 0.0, 1.0);
}

// 有完整 UV 的网格用 2D 棋盘按 UV 包在表面上（平面、teapot）。
// 2D 棋盘按 UV 包在表面上，比三平面混合更接近"贴了一张棋盘贴图"，
// 球面上也不会出现三平面在 45° 过渡带把黑白混成一片灰的抹痕。
//
// u 在 1 -> 0 处环绕：fragUV 跳变会让 dFdx 变成约 8（8 格）。
// 直接用它做滤波会把接缝那一列糊成灰色；把跨接缝的导数折回 [-0.5,0.5]
// 就恢复了正常频率（和 skybox 的 textureGrad 处理同一个道理）。
float checkerUv(vec2 uv)
{
    const float kTiles = 8.0;             // 参考你给的黑白格：约 8 格
    vec2 normalized = (uv - gMaterial.checkerUvTransform.zw) * gMaterial.checkerUvTransform.xy;
    vec2 p = normalized * kTiles;
    vec2 dpdx = dFdx(p);
    vec2 dpdy = dFdy(p);
    dpdx.x -= round(dpdx.x);
    dpdy.x -= round(dpdy.x);
    return checkerFiltered(p, dpdx, dpdy);
}

// 3D 棋盘格：在局部空间里按单位立方体做黑白格。
// 对任何表面（球、多面体、不规则平面）都连续，没有 UV 接缝，也不会像
// 三平面那样在 45° 过渡带把黑白混成一片灰。
float checker3D(vec3 p)
{
    vec3 q = p + vec3(0.317f, 0.619f, 0.733f); // 避免平面正好落在格子边界上（整面变灰）
    vec3 f = fract(q);
    vec3 toBoundary = min(f, vec3(1.0) - f); // 0 = 边界，0.5 = 格子中心
    vec3 w = (abs(dFdx(q)) + abs(dFdy(q))) * 0.5 + 1e-5;
    vec3 inside = smoothstep(vec3(0.0), w, toBoundary);

    float parity = mod(floor(q.x) + floor(q.y) + floor(q.z), 2.0);
    return mix(0.5, parity, min(min(inside.x, inside.y), inside.z));
}

// 无纹理网格的最终入口：
//   * UV 覆盖完整（接近 [0,1]）-> 2D 棋盘按 UV 包在表面上（平面/teapot）；
//   * UV 是图集子区间或没有 UV（Quad-Sphere / debug_cube）-> 局部空间 3D 棋盘。
// 3D 棋盘在球面上不会出现三平面的灰带或 UV 图集的接缝。
vec3 checkerboardFallback(vec3 localPos)
{
    if (gMaterial.checkerUvTransform.x > 0.0f)
        return mix(vec3(0.03), vec3(0.85), checkerUv(fragUV));

    const vec3 p = localPos * gMaterial.checkerScale;
    return mix(vec3(0.03), vec3(0.85), checker3D(p));
}

// ---------------------------------------------------------------------------
// Terrain stage 6: shared material weights + low-frequency macro modulation.
// Per-layer albedo/normal textures live in the dedicated terrain set (set 2).
// ---------------------------------------------------------------------------
float terrainHash21(vec2 p)
{
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p.yx + 34.23);
    return fract(p.x * p.y);
}

// Perlin-style gradient noise. Value noise (four corner values) leaves
// axis-aligned plateaus, and the climate thresholds cutting through them turned
// into rectangular biome patches with straight vertical edges on the ground.
// Gradient noise keeps one hash per corner and gives organic iso-contours.
float terrainValueNoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float ha = terrainHash21(i) * 6.2831853;
    float hb = terrainHash21(i + vec2(1.0, 0.0)) * 6.2831853;
    float hc = terrainHash21(i + vec2(0.0, 1.0)) * 6.2831853;
    float hd = terrainHash21(i + vec2(1.0, 1.0)) * 6.2831853;
    float a = cos(ha) * f.x + sin(ha) * f.y;
    float b = cos(hb) * (f.x - 1.0) + sin(hb) * f.y;
    float c = cos(hc) * f.x + sin(hc) * (f.y - 1.0);
    float d = cos(hd) * (f.x - 1.0) + sin(hd) * (f.y - 1.0);
    float n = mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
    // Calibrated against the old value noise (mean 0.567, std 0.12) so every
    // threshold below (0.485/0.575, 0.56/0.72, 0.64/0.80) keeps its coverage.
    return clamp(0.567 + n * 0.95, 0.0, 1.0);
}

float terrainFbm(vec2 p)
{
    const vec2 r1 = vec2(0.80, 0.60);
    const vec2 r2 = vec2(-0.60, 0.80);
    vec2 p1 = vec2(dot(p, r1), dot(p, vec2(-r1.y, r1.x)));
    vec2 p2 = vec2(dot(p, r2), dot(p, vec2(-r2.y, r2.x)));
    return 0.50 * terrainValueNoise(p) +
           0.30 * terrainValueNoise(p1 * 2.03 + vec2(17.1, 9.2)) +
           0.20 * terrainValueNoise(p2 * 5.11 + vec2(-7.7, 23.4));
}


// UE-style anti-tiling: 把 UV 旋转约 34° 再配一套不同尺度采样，
// 两套纹理的重复格子互相错开（和 UE 材质里 rotate + two-scale 的做法一致）。
vec2 terrainRotUv(vec2 uv)
{
    const float c = 0.82904;   // cos(0.593 rad)
    const float s = 0.55919;   // sin(0.593 rad)
    return vec2(uv.x * c - uv.y * s, uv.x * s + uv.y * c);
}

// 你的偏导数法线计算魔法保留在这里！
// N 由调用方传进来：没有 vn 的 OBJ 顶点法线是零，这里必须用 main 里
// 从屏幕导数重建出来的几何法线做 TBN 的 N，否则 normalize(0) 会污染整片。
vec3 getNormalFromMap(uint matId, vec3 N) {
    vec3 tangentNormal = texture(normalMaps[nonuniformEXT(matId)], fragUV).xyz * 2.0 - 1.0;

    vec3 Q1  = dFdx(fragPosWorld);
    vec3 Q2  = dFdy(fragPosWorld);
    vec2 st1 = dFdx(fragUV);
    vec2 st2 = dFdy(fragUV);


    // UV 接缝拦截：跨越 0/1 边界时退回几何法线。
    if (abs(st1.s) > 0.5 || abs(st1.t) > 0.5 ||
        abs(st2.s) > 0.5 || abs(st2.t) > 0.5) {
        return N;
    }

    // 防御极点退化
    float det = st1.s * st2.t - st2.s * st1.t;
    if (abs(det) < 0.00001) {
        return N;
    }
    
    float invDet = 1.0 / det;
    vec3 T = (Q1 * st2.t - Q2 * st1.t) * invDet;
    
    T = normalize(T - dot(T, N) * N);
    vec3 B = -normalize(cross(N, T)); // 保持你原本的负号
    
    mat3 TBN = mat3(T, B, N);
    return normalize(TBN * tangentNormal);
}

float terrainBayer4(ivec2 pixel)
{
    // Interleaved gradient noise: deterministic per pixel, less structured than
    // a 4x4 Bayer matrix when motion blur smears the transition.
    const vec2 p = vec2(pixel) + vec2(0.5);
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main() {
    if (push.clipMode != 0u && fragPosWorld.y < push.clipY)
        TINY_DISCARD();

    gMaterial.material = push.material;
    gMaterial.alphaCutoff = push.alphaCutoff;
    gMaterial.alphaMasked = push.alphaMasked;
    gMaterial.albedoFallback = push.albedoFallback;
    gMaterial.checkerScale = push.checkerScale;
    gMaterial.checkerUvTransform = push.checkerUvTransform;
    if (push.gpuScene != 0u)
    {
        InstanceRecord inst = instances[fragInstanceIndex];
        gMaterial.material = inst.flags.xy;
        gMaterial.alphaMasked = inst.flags.z;
        gMaterial.albedoFallback = inst.flags.w;
        gMaterial.alphaCutoff = inst.misc.x;
        gMaterial.checkerScale = inst.misc.y;
        gMaterial.checkerUvTransform = inst.uvTransform;
    }

    if (fragTerrainLodBlendMode != 0u)
    {
        const float dither = terrainBayer4(ivec2(gl_FragCoord.xy));
        if (fragTerrainLodBlendMode == 1u && dither >= fragTerrainLodBlend)
            TINY_DISCARD();
        if (fragTerrainLodBlendMode == 2u && dither < fragTerrainLodBlend)
            TINY_DISCARD();
    }

    // 1. 位置 (世界坐标)
    outPosition = vec4(fragPosWorld, 1.0);

    // 2. 顶点法线（世界空间）
    // 切线空间法线贴图按材质开关（shaderFlags bit1 = 2）：没有贴图的材质采样
    // 1x1 的 flatNormal(128,128,255)，解出来正好是 (0,0,1)，等于不改变法线，
    // 所以全局打开也不会改变旧资产的画面。
    //
    // 没有法线的模型（debug_cube.obj 这类 OBJ）顶点法线是零。
    // 直接 normalize(0) 会得到 NaN，进而污染整个 G-Buffer；这里用世界位置的
    // 屏幕导数重建几何法线（立方体/平面正好是面法线，光照也一起修好）。
    vec3 worldNormal = fragNormalWorld;
    float worldNormal2 = dot(worldNormal, worldNormal);
    if (any(isnan(worldNormal)) || worldNormal2 < 1e-8)
    {
        vec3 gn = cross(dFdx(fragPosWorld), dFdy(fragPosWorld));
        float g2 = dot(gn, gn);
        worldNormal = (g2 > 1e-12) ? gn * inversesqrt(g2) : vec3(0.0, 1.0, 0.0);
    }
    else
    {
        worldNormal *= inversesqrt(worldNormal2);
    }
    // 材质槽位在 push.material.x，这里比 matId 早出现，所以直接取 push 的值。
    const float normalMapFlags = materialFactors.factors[push.material.x * 2u + 1u].z;
    if (mod(floor(normalMapFlags / 2.0), 2.0) > 0.5)
        worldNormal = getNormalFromMap(push.material.x, worldNormal);
    outNormal = vec4(worldNormal, 1.0);



    // Terrain stage 6: UE-style landscape layer stack.
    //   1. height / slope weights pushed around by fbm noise, so layer borders
    //      wander instead of sitting on contour lines;
    //   2. per-layer height maps feed a UE "Height Blend" contrast;
    //   3. rock switches to a triplanar projection on steep faces (no stretched
    //      cliffs);
    //   4. dual-scale, rotated UV sampling for albedo (anti-tiling);
    //   5. macro variation tint so distant ground is not one flat carpet;
    //   6. world-space normal blend from the layer normal maps, faded by the
    //      pixel footprint so far ground does not sparkle.
    // F2-b: the batched terrain path draws many chunks with one push constant, so
    // each chunk carries its own height range, tiling and surface style in the
    // set 3 instance table instead.
    uint tMode = push.terrainMode;
    float tMinY = push.terrainMinY;
    float tHeightRange = push.terrainHeightRange;
    float tDetailStrength = push.terrainDetailStrength;
    float tUvTiling = push.terrainUvTiling;
    uint tMaterialStyle = push.terrainMaterialStyle;
    if (push.terrainBatched != 0u) {
        InstanceRecord terrainInst = instances[fragInstanceIndex];
        tMode = uint(terrainInst.misc.z + 0.5);
        tMinY = terrainInst.uvTransform.x;
        tHeightRange = terrainInst.uvTransform.y;
        tDetailStrength = terrainInst.uvTransform.z;
        tUvTiling = terrainInst.uvTransform.w;
        tMaterialStyle = uint(terrainInst.misc.w + 0.5);
    }
    if (tMode != 0u) {
        const vec2 worldXZ = fragPosWorld.xz;
        const float uvTiling = clamp(tUvTiling, 0.01, 100.0);
        const float materialStrength = clamp(tDetailStrength, 0.0, 1.0);

        // 1) Elevation + slope. tMinY is the shoreline (or the terrain floor
        // when the scene has no water) and tHeightRange the relief in metres,
        // so hRaw * tHeightRange is the real height above the waterline. That
        // is the UE Landscape model: layer ranges are authored in world units,
        // not as fractions of the noise range, so a beach always sits at the
        // water and a snow cap only on ground that is actually high.
        const float hRaw = clamp((fragPosLocal.y - tMinY) /
                                 max(tHeightRange, 1e-4), 0.0, 1.0);
        const float slopeRaw = clamp(1.0 - worldNormal.y, 0.0, 1.0);
        const float breakLarge = terrainFbm(worldXZ * 0.043 + vec2(4.3, 1.7)) - 0.5;
        const float breakSmall = terrainFbm(worldXZ * 0.21 + vec2(-2.9, 6.1)) - 0.5;

        // 2) Style picks the beach width, the snow line (metres above the
        // waterline) and the layer bias / tint. Small terrains stay below the
        // snow line no matter which style they use.
        vec4 styleBias = vec4(1.0);
        vec3 styleTint = vec3(1.0);
        float styleRoughness = 0.0;
        float styleNormalScale = 1.0;
        float styleRock = 1.0;
        float sandTop = 1.1;
        float snowLine = 18.0;
        if (tMaterialStyle == 1u) {          // Arid: wide shore, no snow below 40 m
            styleBias = vec4(1.45, 0.70, 1.05, 0.30);
            styleTint = vec3(1.07, 1.02, 0.90);
            styleRoughness = 0.035;
            sandTop = 2.4;
            snowLine = 40.0;
            styleRock = 1.20;
        } else if (tMaterialStyle == 2u) {   // Alpine: snow from 12 m
            styleBias = vec4(0.55, 0.70, 1.20, 1.40);
            styleTint = vec3(0.93, 0.98, 1.07);
            styleRoughness = -0.025;
            styleNormalScale = 1.15;
            sandTop = 0.8;
            snowLine = 12.0;
            styleRock = 1.15;
        } else if (tMaterialStyle == 3u) {   // Lush: narrow shore, snow from 26 m
            styleBias = vec4(0.55, 1.30, 0.70, 0.60);
            styleTint = vec3(0.95, 1.03, 0.92);
            styleRoughness = 0.02;
            styleNormalScale = 0.90;
            sandTop = 1.0;
            snowLine = 26.0;
            styleRock = 0.85;
        }
        // Fractional snow-line floor: style values are metres above the
        // shoreline, so on a small relief they already sit near the top.
        // On a large world the style value would leave half the map white,
        // so each style also caps the snow band at a share of the relief
        // (Alpine starts highest of the styles, Arid only on the peaks).
        float snowLineFrac = 0.72;
        if (tMaterialStyle == 1u) snowLineFrac = 0.90;
        else if (tMaterialStyle == 2u) snowLineFrac = 0.60;
        else if (tMaterialStyle == 3u) snowLineFrac = 0.80;
        snowLine = max(snowLine, tHeightRange * snowLineFrac);
        // A small relief gets a proportionally thinner beach, otherwise the
        // whole hill top would sit inside the sand band and the terrain turns
        // into one flat dune.
        // Beach width. On a large world the style's sandTop (1-2 m) is a
        // ~20 m sliver that disappears at 8 km, so the beach also scales with
        // the relief (0.016 * heightRange = 7.5 m on the 8 km island). A small
        // relief keeps its style value.
        sandTop = clamp(max(min(sandTop, tHeightRange * 0.12),
                           tHeightRange * 0.008), 0.12, 16.0);

        // 3) Layer weights. The elevation thresholds wander with noise (UE
        // Landscape per-layer noise input) so the sand / grass / snow borders
        // meander; rock grows on steep faces and on bare high ground.
        const float elev = hRaw * tHeightRange;
        // The elevation thresholds wander further on a large relief so the
        // beach and snow borders meander by real distances instead of a few
        // centimetres of height.
        const float elevNoisy = elev + breakLarge * min(3.0, tHeightRange * 0.12) +
                                breakSmall * 0.30;
        // Soaked band right above the water line: darkens and glosses before
        // the dry sand further up the beach.
        const float wetShore = 1.0 - smoothstep(sandTop * 0.10, sandTop * 0.80,
                                                elevNoisy);
        const float sandW = 1.0 - smoothstep(sandTop * 0.25, sandTop,
                                             elevNoisy + breakLarge * sandTop * 0.60);
        const float snowBand = max(1.4, tHeightRange * 0.045);
        const float snowW = smoothstep(snowLine, snowLine + snowBand, elevNoisy) *
                            (1.0 - 0.55 * smoothstep(0.14, 0.42, slopeRaw)) *
                            (1.0 - smoothstep(0.50, 0.85, slopeRaw));
        const float climateMid = terrainFbm(worldXZ * 0.0047 + vec2(-4.1, 9.2));
        const float climateMoist = terrainFbm(
            (worldXZ + (climateMid - 0.5) * 1500.0) * 0.0011 + vec2(7.3, -2.9));
        const float climateFine = terrainFbm(
            (worldXZ + (climateMoist - 0.5) * 420.0 + (climateMid - 0.5) * 160.0) * 0.0170 +
            vec2(3.6, 1.4));
        // Rock starts around 24 deg of slope (1 - cos 24 = 0.09) so hillsides
        // show bare stone in the steep bands instead of staying pure grass all
        // the way up to the snow.
        const float slopeRockW = smoothstep(0.075, 0.25, slopeRaw + breakSmall * 0.12) *
                                 styleRock;
        const float highRockW = smoothstep(0.55, 0.88, hRaw + breakLarge * 0.15) * 0.65;
        // Outcrops: noise-driven bare rock knobs on moderate slopes so even
        // the gentle belts get stone breaks instead of one continuous carpet.
        const float outcropW = smoothstep(0.64, 0.80, climateFine * 0.55 + climateMid * 0.45) *
                               smoothstep(0.05, 0.16, slopeRaw + breakSmall * 0.06) * 0.90;
        const float rockW = clamp(max(max(slopeRockW, highRockW), outcropW), 0.0, 1.0);
        const float grassArea = clamp(1.0 - sandW - rockW - snowW, 0.0, 1.0);

        // 3b) Biome split of the vegetated ground (UE Landscape "auto material"
        // idea). climateMoist picks wet and dry belts (hundreds of metres to a
        // kilometre wide), climateFine breaks their borders, and the four share
        // masks form a partition of grassArea instead of small additive tints:
        // a belt forest claims is really woodland, not a 30% green smear, and
        // grass keeps whatever ground the other layers leave.
        // Domain warp: the mid (≈200 m) field displaces the belt field and both
        // displace the fine (≈60 m) one, so the biome borders meander instead
        // of tracing the axis-aligned value-noise lattice (blocky rectangles).
        const float wetness = climateMoist + (climateMid - 0.5) * 0.30 +
                              (climateFine - 0.5) * 0.12;
        const float beltWet = smoothstep(0.485, 0.575, wetness);
        const float beltDry = smoothstep(0.485, 0.575, 1.0 - wetness);
        const float altLow = 1.0 - smoothstep(0.40, 0.66, hRaw);
        const float forestShare = beltWet * altLow *
                                  (1.0 - smoothstep(0.20, 0.38, slopeRaw)) *
                                  (0.30 + 1.05 * climateFine) * 1.55;
        const float dryShare = beltDry * altLow *
                               (0.30 + 1.05 * (1.0 - climateFine)) * 1.15;
        // Bare soil: erosion patches of the mid-frequency climate (plus a weak
        // slope term for soil creep) below the alpine zone.
        const float dirtShare = smoothstep(0.56, 0.72, climateFine * 0.55 +
                                                     climateMid * 0.45 + slopeRaw * 1.20) *
                                (1.0 - smoothstep(0.55, 0.80, hRaw)) * 1.15;
        // Scree belt: above ~40% of the relief, broken up by the fine climate.
        const float gravelShare = smoothstep(0.40, 0.66, hRaw) *
                                  (1.0 - smoothstep(0.78, 0.90, hRaw)) *
                                  smoothstep(0.30, 0.55, climateFine * 0.75 +
                                                        (climateMid - 0.5) * 0.40) * 1.15;

        // Style bias for the second group (dirt, forest, gravel, dry grass).
        vec4 styleBias2 = vec4(1.0);
        if (tMaterialStyle == 1u) styleBias2 = vec4(1.25, 0.45, 1.25, 1.45);       // Arid
        else if (tMaterialStyle == 2u) styleBias2 = vec4(0.85, 0.55, 1.20, 1.05);  // Alpine
        else if (tMaterialStyle == 3u) styleBias2 = vec4(0.70, 1.35, 0.75, 0.60);  // Lush

        vec4 shareB = clamp(vec4(dirtShare, forestShare, gravelShare, dryShare) * styleBias2,
                            0.0, 1.0);
        // Partition: when the biome layers claim more than the whole vegetated
        // ground they are scaled down proportionally and grass takes the rest.
        const float shareSum = shareB.x + shareB.y + shareB.z + shareB.w;
        const float shareScale = min(1.0 / max(shareSum, 1e-4), 1.0);
        const float grassRemain = 1.0 - shareSum * shareScale;
        vec4 layerWeightA = vec4(sandW, grassArea * grassRemain, rockW, snowW) * styleBias;
        vec4 layerWeightB = grassArea * shareB * shareScale;

        // 4) UVs. The 1K terrain scans carry a few grams of detail per pixel,
        // so ~1.3-2.2 m of ground per tile is where they still read as real
        // material instead of noise; uvTiling scales the whole set per scene.
        const float sandFreq = uvTiling / 1.5;
        const float grassFreq = uvTiling / 1.9;
        const float rockFreq = uvTiling / 1.3;
        const float snowFreq = uvTiling / 2.2;
        const vec2 sandUv = worldXZ * sandFreq + vec2(0.11, 0.37);
        const vec2 grassUv = worldXZ * grassFreq + vec2(0.53, 0.17);
        const vec2 rockUv = worldXZ * rockFreq + vec2(0.23, 0.71);
        const vec2 snowUv = worldXZ * snowFreq + vec2(0.61, 0.43);
        const float dirtFreq = uvTiling / 2.6;
        const float forestFreq = uvTiling / 3.1;
        const float gravelFreq = uvTiling / 1.15;
        const float dryFreq = uvTiling / 2.0;
        const vec2 dirtUv = worldXZ * dirtFreq + vec2(0.29, 0.83);
        const vec2 forestUv = worldXZ * forestFreq + vec2(0.73, 0.19);
        const vec2 gravelUv = worldXZ * gravelFreq + vec2(0.41, 0.57);
        const vec2 dryUv = worldXZ * dryFreq + vec2(0.89, 0.31);

        // 5) Height maps (r) + UE height blend: the layer's own height map gets a
        // say in the blend, so sand creeps into grass only where the sand tile
        // is high and the grass tile is low (patchy, organic borders). Each fetch
        // is guarded by its layer weight so the eight-layer set stays as cheap as
        // the old four-layer one on pixels that only see a couple of layers.
        vec4 packedSand = vec4(0.5, 0.9, 0.0, 0.0);
        vec4 packedGrass = packedSand;
        vec4 packedRock = packedSand;
        vec4 packedSnow = packedSand;
        vec4 packedDirt = packedSand;
        vec4 packedForest = packedSand;
        vec4 packedGravel = packedSand;
        vec4 packedDry = packedSand;
        if (layerWeightA.x > 0.002) packedSand = texture(terrainHeightRoughnessSand, sandUv);
        if (layerWeightA.y > 0.002) packedGrass = texture(terrainHeightRoughnessGrass, grassUv);
        if (layerWeightA.z > 0.002) packedRock = texture(terrainHeightRoughnessRock, rockUv);
        if (layerWeightA.w > 0.002) packedSnow = texture(terrainHeightRoughnessSnow, snowUv);
        if (layerWeightB.x > 0.002) packedDirt = texture(terrainHeightRoughnessDirt, dirtUv);
        if (layerWeightB.y > 0.002) packedForest = texture(terrainHeightRoughnessForest, forestUv);
        if (layerWeightB.z > 0.002) packedGravel = texture(terrainHeightRoughnessGravel, gravelUv);
        if (layerWeightB.w > 0.002) packedDry = texture(terrainHeightRoughnessDryGrass, dryUv);
        // Per-layer contrast: grass and rock keep the full UE height blend,
        // sand and snow get a much gentler one. A strong height contrast on the
        // snow displacement scan breaks the cap into speckles, which reads as
        // white spray rather than a snow field.
        layerWeightA *= mix(vec4(0.72, 0.48, 0.48, 0.80),
                            vec4(1.28, 1.52, 1.52, 1.20),
                            vec4(packedSand.r, packedGrass.r, packedRock.r, packedSnow.r));
        layerWeightB *= mix(vec4(0.62, 0.50, 0.70, 0.60),
                            vec4(1.38, 1.50, 1.30, 1.40),
                            vec4(packedDirt.r, packedForest.r, packedGravel.r, packedDry.r));
        const float layerSum = max(dot(layerWeightA, vec4(1.0)) + dot(layerWeightB, vec4(1.0)), 1e-4);
        const vec4 layerA = layerWeightA / layerSum;
        const vec4 layerB = layerWeightB / layerSum;
        const float sandN = layerA.x;
        const float grassN = layerA.y;
        const float rockN = layerA.z;
        const float snowN = layerA.w;
        const float dirtN = layerB.x;
        const float forestN = layerB.y;
        const float gravelN = layerB.z;
        const float dryN = layerB.w;

        // 6) Albedo. Sand / grass / snow: two scales of the same tile (the second
        // one rotated 34 deg), mixed by a mid-frequency patch mask. Rock: the
        // flat projection keeps the dual-scale pair, and the two side
        // projections take over on faces that look along X or Z.
        const float patchMask = mix(0.5, terrainFbm(worldXZ * 0.19 + vec2(3.7, 8.1)), 0.55);
        // Screen footprint of a ground pixel: shared by the far-scale albedo
        // mix (6b) and the normal fade (8).
        const vec2 footprintVec = fwidth(worldXZ);
        const float footprint = max(footprintVec.x, footprintVec.y);
        const float detailFade = 1.0 - smoothstep(0.04, 0.25, footprint);
        // 6b) A third, ~10x larger sample of the same scan: once the 1.9 m tile
        // has averaged out to one flat colour at 60-150 m, this slow blob is
        // what still breaks the carpet. It fades in with distance so it never
        // washes out the near detail.
        const float farMix = mix(0.16, 0.42, 1.0 - detailFade);
        const vec3 sandNear = mix(
            texture(terrainAlbedoSand, sandUv).rgb,
            texture(terrainAlbedoSand, terrainRotUv(sandUv) * 0.41 + vec2(0.43, 0.19)).rgb,
            patchMask);
        const vec3 sandAlbedo = mix(
            sandNear, texture(terrainAlbedoSand, sandUv * 0.10 + vec2(0.27, 0.59)).rgb, farMix);
        const vec3 grassNear = mix(
            texture(terrainAlbedoGrass, grassUv).rgb,
            texture(terrainAlbedoGrass, terrainRotUv(grassUv) * 0.41 + vec2(0.17, 0.63)).rgb,
            patchMask);
        const vec3 grassAlbedo = mix(
            grassNear, texture(terrainAlbedoGrass, grassUv * 0.10 + vec2(0.29, 0.71)).rgb, farMix);
        const vec3 snowAlbedo = mix(
            texture(terrainAlbedoSnow, snowUv).rgb,
            texture(terrainAlbedoSnow, terrainRotUv(snowUv) * 0.41 + vec2(0.37, 0.81)).rgb,
            patchMask);

        const vec2 rockUvSideX = fragPosWorld.zy * rockFreq + vec2(0.19, 0.33);
        const vec2 rockUvSideZ = fragPosWorld.xy * rockFreq + vec2(0.07, 0.61);
        const vec3 triW = pow(abs(worldNormal), vec3(4.0));
        const vec3 triN = triW / max(triW.x + triW.y + triW.z, 1e-4);
        const vec3 rockAlbedoFlat = mix(
            texture(terrainAlbedoRock, rockUv).rgb,
            texture(terrainAlbedoRock, terrainRotUv(rockUv) * 0.41 + vec2(0.71, 0.29)).rgb,
            patchMask);
        const vec3 rockAlbedo = rockAlbedoFlat * triN.y +
                                texture(terrainAlbedoRock, rockUvSideX).rgb * triN.x +
                                texture(terrainAlbedoRock, rockUvSideZ).rgb * triN.z;

        // Per-layer tint so each biome reads as its own material: woodland is
        // dark green (the scan itself is neutral leaf litter), steppe is straw,
        // bare soil warm brown, scree pale grey, and the meadow shifts from
        // straw-green in the dry belts to deep green in the wet ones.
        const vec3 grassTint = mix(vec3(1.12, 1.02, 0.72), vec3(0.88, 1.04, 0.76),
                                   smoothstep(0.42, 0.62, wetness));
        const vec3 forestTint = vec3(0.58, 0.80, 0.50);
        const vec3 dryTint = vec3(1.04, 1.06, 1.40);
        const vec3 dirtTint = vec3(0.92, 0.84, 0.76);
        const vec3 gravelTint = vec3(0.90, 0.92, 0.96);
        // Cliff strata: horizontal bands in world height (UE landscape strata
        // input) so rock faces read as layered stone instead of one flat grey.
        const float strata = terrainFbm(vec2(worldXZ.x * 0.012 + worldXZ.y * 0.008,
                                             fragPosWorld.y * 0.060) + vec2(1.7, 5.3));
        const vec3 rockTint = mix(vec3(0.80, 0.84, 0.92), vec3(1.16, 1.06, 0.92), strata);
        // Dry meadow patches: within the grassy ground a ~30 m noise field
        // pushes the tone toward straw so a meadow never reads as one flat green.
        const float meadowDry = smoothstep(0.56, 0.70,
            terrainFbm(worldXZ * 0.033 + vec2(-8.3, 4.9)));
        const vec3 grassTone = mix(grassTint, dryTint, meadowDry * 0.75);
        vec3 albedo = sandN * sandAlbedo + grassN * grassAlbedo * grassTone +
                      rockN * rockAlbedo * rockTint + snowN * snowAlbedo;
        if (dirtN > 0.003) {
            const vec3 near = mix(
                texture(terrainAlbedoDirt, dirtUv).rgb,
                texture(terrainAlbedoDirt, terrainRotUv(dirtUv) * 0.41 + vec2(0.59, 0.13)).rgb,
                patchMask);
            albedo += dirtN * dirtTint *
                      mix(near, texture(terrainAlbedoDirt, dirtUv * 0.10 + vec2(0.61, 0.23)).rgb, farMix);
        }
        if (forestN > 0.003) {
            const vec3 near = mix(
                texture(terrainAlbedoForest, forestUv).rgb,
                texture(terrainAlbedoForest, terrainRotUv(forestUv) * 0.41 + vec2(0.31, 0.47)).rgb,
                patchMask);
            albedo += forestN * forestTint *
                      mix(near, texture(terrainAlbedoForest, forestUv * 0.10 + vec2(0.43, 0.67)).rgb, farMix);
        }
        if (gravelN > 0.003) {
            const vec3 near = mix(
                texture(terrainAlbedoGravel, gravelUv).rgb,
                texture(terrainAlbedoGravel, terrainRotUv(gravelUv) * 0.41 + vec2(0.83, 0.37)).rgb,
                patchMask);
            albedo += gravelN * gravelTint *
                      mix(near, texture(terrainAlbedoGravel, gravelUv * 0.10 + vec2(0.17, 0.53)).rgb, farMix);
        }
        if (dryN > 0.003) {
            const vec3 near = mix(
                texture(terrainAlbedoDryGrass, dryUv).rgb,
                texture(terrainAlbedoDryGrass, terrainRotUv(dryUv) * 0.41 + vec2(0.13, 0.79)).rgb,
                patchMask);
            albedo += dryN * dryTint *
                      mix(near, texture(terrainAlbedoDryGrass, dryUv * 0.10 + vec2(0.71, 0.41)).rgb, farMix);
        }
        albedo *= styleTint;

        // 7) Macro variation (UE Landscape's "Macro Variation" node): a slow
        // large-scale tint breaks the tiling repeat and the flat-carpet look at
        // distance, plus dry patches so grass is not one constant green.
        const float macroLarge = terrainFbm(worldXZ * 0.019 + vec2(1.3, -2.1));
        const float macroMid = terrainFbm(worldXZ * 0.071 + vec2(-5.7, 3.3));
        const vec3 macroTint = mix(vec3(0.76, 0.86, 0.70), vec3(1.20, 1.12, 0.94), macroLarge);
        albedo *= mix(vec3(1.0), macroTint, 0.55 + materialStrength * 0.35);
        albedo *= mix(1.0, mix(0.90, 1.08, macroMid), 0.40 + materialStrength * 0.30);
        // Meso-scale (~6 m) hue drift: keeps the ground mottled in the 5-30 m
        // range where the tile detail has already averaged out.
        const float mesoTint = terrainFbm(worldXZ * 0.16 + vec2(-3.1, 6.4));
        albedo *= mix(vec3(1.0), mix(vec3(0.86, 0.92, 0.80), vec3(1.14, 1.08, 0.94), mesoTint),
                      0.30 + materialStrength * 0.30);
        const float dryPatch = smoothstep(0.52, 0.80, macroMid);
        albedo = mix(albedo, albedo * vec3(1.14, 1.02, 0.78),
                     dryPatch * clamp(grassN * 0.55 + dryN * 0.20 + forestN * 0.15, 0.0, 1.0));
        // Kilometre-scale tint so an 8 km landscape does not read as one flat
        // tone from the air (wavelength ~1.2 km + ~240 m, independent of the
        // ~50 m macroLarge band above).
        const float macroHuge = terrainFbm(worldXZ * 0.00085 + vec2(3.1, 7.7));
        const float macroHuge2 = terrainFbm(worldXZ * 0.0042 + vec2(-2.4, 5.9));
        albedo *= mix(vec3(1.0), mix(vec3(0.86, 0.90, 0.80), vec3(1.12, 1.07, 0.92), macroHuge), 0.55);
        albedo *= mix(1.0, mix(0.94, 1.08, macroHuge2), 0.30);
        // Soaked shoreline: the band just above the water line darkens.
        albedo *= mix(1.0, 0.62, wetShore * 0.85);

        // 8) Normals, combined in world space so the triplanar rock and the
        // XZ-projected layers can be added together. normalStrength fades the
        // small-scale tilt once a pixel covers several texels (no distance
        // sparkle) and picks up strength on rock.
        const float normalStrength = materialStrength * mix(0.55, 1.0, detailFade) *
                                     mix(0.80, 1.25, clamp(rockN + gravelN * 0.5, 0.0, 1.0)) *
                                     styleNormalScale;

        const vec3 tangentX = normalize(vec3(1.0, 0.0, 0.0) -
                                        worldNormal * worldNormal.x + vec3(1e-5, 0.0, 0.0));
        const vec3 tangentZ = normalize(cross(tangentX, worldNormal));

        const vec3 sandNrm = texture(terrainNormalSand, sandUv).xyz * 2.0 - 1.0;
        const vec3 grassNrm = texture(terrainNormalGrass, grassUv).xyz * 2.0 - 1.0;
        const vec3 snowNrm = texture(terrainNormalSnow, snowUv).xyz * 2.0 - 1.0;
        const vec3 rockNrmY = texture(terrainNormalRock, rockUv).xyz * 2.0 - 1.0;
        const vec3 rockNrmX = texture(terrainNormalRock, rockUvSideX).xyz * 2.0 - 1.0;
        const vec3 rockNrmZ = texture(terrainNormalRock, rockUvSideZ).xyz * 2.0 - 1.0;

        const vec3 sandWorldN = normalize(tangentX * sandNrm.x + tangentZ * sandNrm.y +
                                          worldNormal * sandNrm.z);
        const vec3 grassWorldN = normalize(tangentX * grassNrm.x + tangentZ * grassNrm.y +
                                           worldNormal * grassNrm.z);
        const vec3 snowWorldN = normalize(tangentX * snowNrm.x + tangentZ * snowNrm.y +
                                          worldNormal * snowNrm.z);
        // Projection swizzles: X side (uv = z,y) and Y flat (uv = x,z) both map
        // their tangent pair onto world axes swapped (.zyx); the Z side (uv =
        // x,y) maps straight through (.xyz).
        const vec3 rockWorldN = normalize(rockNrmX.zyx * triN.x +
                                          rockNrmY.zyx * triN.y +
                                          rockNrmZ.xyz * triN.z);

        vec3 layerNormalSum = sandN * sandWorldN + grassN * grassWorldN +
                              rockN * rockWorldN + snowN * snowWorldN;
        if (dirtN > 0.003) {
            const vec3 n = texture(terrainNormalDirt, dirtUv).xyz * 2.0 - 1.0;
            layerNormalSum += dirtN * normalize(tangentX * n.x + tangentZ * n.y + worldNormal * n.z);
        }
        if (forestN > 0.003) {
            const vec3 n = texture(terrainNormalForest, forestUv).xyz * 2.0 - 1.0;
            layerNormalSum += forestN * normalize(tangentX * n.x + tangentZ * n.y + worldNormal * n.z);
        }
        if (gravelN > 0.003) {
            const vec3 n = texture(terrainNormalGravel, gravelUv).xyz * 2.0 - 1.0;
            layerNormalSum += gravelN * normalize(tangentX * n.x + tangentZ * n.y + worldNormal * n.z);
        }
        if (dryN > 0.003) {
            const vec3 n = texture(terrainNormalDryGrass, dryUv).xyz * 2.0 - 1.0;
            layerNormalSum += dryN * normalize(tangentX * n.x + tangentZ * n.y + worldNormal * n.z);
        }
        const vec3 layerNormal = normalize(layerNormalSum);
        worldNormal = normalize(mix(worldNormal, layerNormal, normalStrength));

        outNormal = vec4(worldNormal, 0.0);   // terrain opts out of SSAO

        // 9) Roughness: layer roughness blended by weight, plus the style offset
        // and a little macro variation so wet / polished patches do not tile.
        const vec4 layerRoughA = vec4(packedSand.g, packedGrass.g,
                                      packedRock.g, packedSnow.g);
        const vec4 layerRoughB = vec4(packedDirt.g, packedForest.g,
                                      packedGravel.g, packedDry.g);
        float roughness = clamp(dot(layerA, layerRoughA) + dot(layerB, layerRoughB) +
                                styleRoughness + (macroMid - 0.5) * 0.08, 0.35, 1.0);
        // Wet sand and soil at the water line are glossier.
        roughness = mix(roughness, max(roughness * 0.55, 0.22), wetShore);

        outAlbedo = vec4(albedo, 1.0);
        outPBR = vec4(0.0, roughness, 0.0, 1.0);
        return;
    }

    // 材质下标。y == 0 表示这个物体没有可用的材质槽位（天空盒 / 程序化网格 /
    // 编辑器里还没分配材质的网格），直接画棋盘格占位 —— 因为此时数组里那个
    // 下标可能压根没绑定内容（descriptorBindingPartiallyBound 允许数组尾部未绑定，
    // 采它就是未定义行为）。
    const uint matId = gMaterial.material.x;
    if (gMaterial.material.y == 0u) {
        // 不乘顶点色：占位着色的目的就是让任何模型（含顶点色非白的）
        // 都能看到清晰的黑白格。
        outAlbedo = vec4(checkerboardFallback(fragPosLocal), 1.0);
        outPBR = vec4(0.0, 1.0, 0.0, 1.0);   // 金属度 0、粗糙度 1
        return;
    }

    // 3. 基础颜色
    // albedo 贴图以 SRGB 格式采样，硬件解码后拿到的已经是线性值。
    // G-Buffer 的 albedo 附件自 D-2 起是 R16G16B16A16_SFLOAT（线性、不编码），
    // 所以写入端**什么都不用做** —— 既不要 pow(2.2)（会双重伽马），
    // 也不要指望硬件帮你编码（浮点格式不做 sRGB 转换）。
    // 之所以换成浮点：天空盒借道这个通道写 >1.0 的线性 HDR，8bit 会在写入时截断。
    // 材质没有 albedo 贴图时，采样到的是"默认白纹理" —— 渲染出来是一团白。
    // 改画棋盘格，让占位材质一眼可辨。
    // E3: factor 乘到采样结果上（glTF 规范：factor 与贴图相乘）。
    const vec4 baseColorFactor = materialFactors.factors[matId * 2u];
    // F3-f：体素图集 —— 顶点 uv.x = tile * 64 + 面内跨度，uv.y = 面内跨度；
    // 材质的 metalRough.z == 1.0 表示要走这层解码。
    // shaderFlags：bit0 = 体素图集，bit1 = 有切线空间法线贴图。
    const float materialFlags = materialFactors.factors[matId * 2u + 1u].z;
    const bool voxelAtlas = mod(materialFlags, 2.0) > 0.5;
    const bool normalMapped = mod(floor(materialFlags / 2.0), 2.0) > 0.5;
    vec2 albedoUV = fragUV;
    // 体素图集：fract() 在每格边界产生导数尖峰，隐式 LOD 会被推到最粗 mip，
    // 采样到邻格/整张图集的平均值 → 方块边缘浅色线。
    // 用显式梯度绕开 fract 的导数不连续；图集每格四周有 edge-clamp gutter，
    // 高 mip 只会平均到本格边缘，不会渗到邻格。
    vec2 albedoGradX = dFdx(fragUV);
    vec2 albedoGradY = dFdy(fragUV);
    if (voxelAtlas)
    {
        // 4x4 格，每格 64px 内容 + 32px edge-clamp gutter，128px 间距，512 总尺寸。
        const float kAtlasSize = 512.0;
        const float kPitch = 128.0;
        const float kPad = 32.0;
        const float kTile = 64.0;
        const float tileId = floor(fragUV.x / kTile);
        const vec2 local = fract(vec2(fragUV.x - tileId * kTile, fragUV.y));
        const vec2 cellOrigin = vec2(mod(tileId, 4.0), floor(tileId / 4.0)) * kPitch + kPad;
        albedoUV = (cellOrigin + clamp(local, 0.5 / kTile, 1.0 - 0.5 / kTile) * kTile) / kAtlasSize;
        albedoGradX *= kTile / kAtlasSize;
        albedoGradY *= kTile / kAtlasSize;
    }
    vec4 albedoColor = (gMaterial.albedoFallback != 0u)
        ? vec4(checkerboardFallback(fragPosLocal), 1.0)
        : textureGrad(albedoMaps[nonuniformEXT(matId)], albedoUV, albedoGradX, albedoGradY) * baseColorFactor;
    if (gMaterial.alphaMasked != 0u && albedoColor.a < gMaterial.alphaCutoff)
        TINY_DISCARD();

    // 占位棋盘格不乘顶点色（理由同上：要保证任何模型都能看出黑白格）；
    // 真正有 albedo 贴图的走原来的 tint 行为。
    vec3 albedo = albedoColor.rgb;
    if (gMaterial.albedoFallback == 0u)
        albedo *= fragColor;
    outAlbedo = vec4(albedo, albedoColor.a);

    // 4. PBR 参数打包 (R: 金属度, G: 粗糙度)
    // 占位材质没有 metallic/roughness 贴图：默认白纹理会给出 metallic=1，
    // 让棋盘格变成金属反射，黑白对比会被环境光吃掉。退化为"粗糙电介质"。
    float metallic = 0.0;
    float roughness = 1.0;
    if (gMaterial.albedoFallback == 0u)
    {
        const vec2 metallicRoughnessFactor = materialFactors.factors[matId * 2u + 1u].xy;
        metallic = texture(metallicMaps[nonuniformEXT(matId)], fragUV).b * metallicRoughnessFactor.x;
        roughness = clamp(texture(roughnessMaps[nonuniformEXT(matId)], fragUV).g * metallicRoughnessFactor.y,
                          0.04, 1.0);
    }
    // 决策 260（修正五）：pbr.b 作为哑光标志（1 = 关闭镜面反射；0 = 正常 PBR）。
    // 取 materialFactors 的 metalRough.w（镜面系数），低于 0.5 视为哑光；其余 pbr 写者（地形 / 天空等）仍写 0.0。
    const float specularFactor = materialFactors.factors[matId * 2u + 1u].w;
    outPBR = vec4(metallic, roughness, specularFactor < 0.5 ? 1.0 : 0.0, 1.0);

    // 5. 运动矢量：两个裁剪空间位置各自做透视除法再相减。
    // w 接近 0（顶点在相机背后）时给 0，避免除出天文数字污染 TAA。
    if (fragCurrClip.w > 1e-5 && fragPrevClip.w > 1e-5)
        outVelocity = (fragCurrClip.xy / fragCurrClip.w - fragPrevClip.xy / fragPrevClip.w) * 0.5;
    else
        outVelocity = vec2(0.0);
}