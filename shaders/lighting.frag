#version 450

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor; 

struct PointLight
{
    vec4 position;      // xyz = 世界坐标, w = 照亮半径
    vec4 color;         // rgb = 颜色, a = 强度
    vec4 direction;     // xyz = 光传播方向, w = 类型（0 点光 / 1 聚光 / 2 方向光）
    vec4 coneParams;    // x = cos(外锥半角), y = cos(内锥半角), zw 保留
};

layout(set = 0, binding = 0) uniform GlobalUbo {
    mat4 projectionView;
    vec4 ambientLightColor;
    vec4 lightDirection;
    vec4 lightColor;
    vec4 cameraPos;
    int numLights;
    float exposure;
    // F6：阴影数据接在 UBO 尾部 —— 顺序必须和 C++ 的 GlobalUbo 一致。
    mat4 previousProjectionView;
    mat4 shadowMatrices[3];
    vec4 shadowCascadeSplits;   // xyz = 每级最远视深度，w = 级联数
    vec4 shadowParams;          // x = 1/分辨率, y = 强度, z = PCF 半径, w = 启用
    vec4 fogParams;             // x = 起始距离, y = 密度, z = 保留, w = 启用
    vec4 shadowFilterParams;    // x = 0 PCF / 1 PCSS, yzw 保留
    // TM-13：x = 是否按簇取灯（0 = 逐灯遍历）, y = near, z = far, w 保留
    vec4 clusterParams;
    // P4-6：虚拟阴影图四级 clipmap —— 顺序必须和 C++ 的 GlobalUbo 一致。
    mat4 vsmMatrices[4];
    vec4 vsmLevels[4];   // xyz = 级中心, w = halfExtent
    vec4 vsmParams;      // x = 启用, y = 页边长纹素, z = 图集分辨率, w = 每边页数
    vec4 debugFlags;     // B1：x > 0.5 = Unlit（只输出 albedo）
    // A5：x = 高度衰减(1/m), y = HG 各向异性 g, z = 高度参考面(世界 y), w 保留
    vec4 fogParams2;
// P7-5 随机灯采样：x = 启用, y = 每像素抽几盏, z = 阈值, w = 帧序号
vec4 stochasticLightParams;
// 决策 235：天空球参数（sky_sphere.frag 自己读）。这里也声明，只为让 UBO 块大小和 C++
// GlobalUbo 一致（DescriptorManager.cpp 的 static_assert 卡的是两者的 sizeof）。
vec4 skyParams;
vec4 skyDisk;
} ubo;

// P2-6：灯数据从 UBO 搬进 storage buffer —— UBO 只剩 numLights，
// 上限由缓冲容量（kMaxPointLights = 1024）决定，不再是数组长度 100。
layout(set = 0, binding = 19) readonly buffer LightBuffer { PointLight lights[]; };

layout(set = 0, binding = 1) uniform sampler2D environmentMap;

layout(set = 0, binding = 2) uniform sampler2D inPosition;
layout(set = 0, binding = 3) uniform sampler2D inNormal;
layout(set = 0, binding = 4) uniform sampler2D inAlbedo;
layout(set = 0, binding = 5) uniform sampler2D inPbr;
layout(set = 0, binding = 6) uniform sampler2D inSSAO;

// IBL 三件套（由 IBLBaker 在初始化阶段预烘焙）
// F6：3 级联阴影图（每级一个 layer）。
layout(set = 0, binding = 11) uniform sampler2DArray shadowMaps;

// P4-6：虚拟阴影图。20 = 8192x8192 的深度图集（按级分块，页是 128x128 瓦片），
// 21 = 页表（页 -> 图集瓦片）。页表是间接的一层，页在图上未必相邻。
layout(set = 0, binding = 20) uniform sampler2D vsmDepthAtlas;
layout(set = 0, binding = 21) readonly buffer VsmPageTable { uint vsmPageTable[]; };

// TM-13 聚簇光照：参数 + 三张表（set 0, binding 15~18）。
// 关闭时 ubo.clusterParams.x = 0，这几张表不会被读。
layout(set = 0, binding = 15) readonly buffer ClusterParamsBlock {
    mat4 inverseProjection;
    mat4 view;            // 世界 -> 视空间（GPU 建簇用；片元侧不读）
    vec4 screenParams;   // xy = 分辨率, z = near, w = far
    uvec4 grid;          // xyz = 簇网格, w = 每簇上限
    uvec4 counts;        // x = 灯数（GPU 建簇用；片元侧不读）
} clusterParams;

layout(set = 0, binding = 16) readonly buffer ClusterRanges { uvec2 clusterRanges[]; };
layout(set = 0, binding = 17) readonly buffer ClusterIndices { uint clusterIndices[]; };
layout(set = 0, binding = 18) readonly buffer ClusterLights { PointLight clusterLights[]; };

layout(set = 0, binding = 7) uniform samplerCube irradianceMap;   // 漫反射：余弦卷积
layout(set = 0, binding = 8) uniform samplerCube prefilteredMap;  // 镜面：GGX 预过滤 + mip 链
layout(set = 0, binding = 9) uniform sampler2D   brdfLut;         // split-sum 的 BRDF 积分表

// P7-2（决策 162）：天光可见度体积（set 1，单独一个描述符集）。
// 为什么不在 set 0：那个集合被二十多个 shader 共用，往里加 binding 等于给所有 Pass
// 增加回归面。这里只有光照需要它，就让它自己带一个集合。
layout(set = 1, binding = 0) readonly buffer SkyVisibilityVolume { float skyVisibilityValues[]; };

// origin.xyz + voxelSize；params = (分辨率, 启用位, 强度, 保留)
layout(push_constant) uniform LightingExtrasPush
{
    vec4 skyVisibilityOriginAndVoxelSize;
    vec4 skyVisibilityParams;   // x=res y=enable z=strength
    vec4 cloudShadowMap;        // x=centerX y=centerZ z=worldSize w=strength（A27）
    vec4 cloudShadowLayer;      // x=云层中线高度，yzw 保留
    // A20 天气：x=地面积水（湿地反射） y=闪电脉冲 z=降水类型 w=强度
    vec4 weather;
    // A21：x=SSGI 强度（0 = 关闭，着色器里乘 0 等价于不染色），yzw 保留
    vec4 ssgiParams;
    // A23：x=模式（0=PBR 1=toon） y=色阶数 z=描边强度 w=1/视口宽度
    vec4 nprParams;
} extras;

// P7-3：接触硬化软阴影的采样核（变半径 PCF + 页内 blocker 搜索）。
#extension GL_GOOGLE_include_directive : require
#include "shadow_sample.glsl"

// A27：云影覆盖度图（俯视，512^2，R8 存透射率）。由 CloudShadowPass 每帧画一次。
layout(set = 1, binding = 1) uniform sampler2D cloudShadowTex;

// A21：半分辨率间接光颜色图（rgb = 周围环境渗出来的颜色，1.0 = 中性）。
layout(set = 1, binding = 2) uniform sampler2D ssgiTex;
// A7：盒投影贴花。header.x = 本帧贴花数，其余 8 个是「世界→盒局部」的逆矩阵。
struct DecalGpu { mat4 inverseWorld; vec4 color; vec4 params; };   // params: x=opacity y=softness
layout(set = 1, binding = 3) uniform DecalBlock { vec4 header; DecalGpu decals[8]; } decalBlock;

// A15：大气 LUT（transmittance 64x32 + multiscatter 32x32）。
// atmo[0] = header：x=开关 y=多重散射强度 z=太阳强度缩放 w=cos(太阳角半径)（决策 232，LightingPass 每帧写）
// atmo[1 .. 1+64*32) = transmittance（rgba，a 恒 1）
// 之后 32*32 = multiscatter。
layout(set = 1, binding = 4) readonly buffer AtmosphereLutBlock { vec4 atmo[]; };

// B18: probe cube (captured reflection probe). Fallback binding is the irradiance cube;
// probeParams.w <= 0 makes every use of it a no-op.
layout(set = 1, binding = 5) uniform samplerCube probeCube;

// B18: probe parameters live in their own UBO instead of the push block. Other passes that
// share this shader never write the push slot, so a push-based switch reads garbage there.
layout(set = 1, binding = 6) uniform ProbeBlock { vec4 probeParams; } probeBlock;

const int   kAtmoTransW = 64;
const int   kAtmoTransH = 32;
const int   kAtmoMsW    = 32;
const int   kAtmoMsH    = 32;
const float kAtmoPlanetRadius     = 6360000.0;
const float kAtmoAtmosphereRadius = 6420000.0;
const float kAtmoRayleighScaleH   = 8000.0;
const float kAtmoMieScaleH        = 1200.0;
const float kAtmoMieG             = 0.8;
const vec3  kAtmoRayleighScatter  = vec3(5.802e-6, 13.558e-6, 33.1e-6);
const float kAtmoMieScatter      = 3.996e-6;
const float kAtmoMieExtinction   = 4.44e-6;

// 视线与球（球心在原点）的交点：返回 (近, 远)；无交点时近 > 远。
vec2 AtmoRaySphere(vec3 origin, vec3 dir, float radius)
{
    const float b = dot(origin, dir);
    const float c = dot(origin, origin) - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0)
        return vec2(1.0e30, -1.0e30);
    const float sq = sqrt(disc);
    return vec2(-b - sq, -b + sq);
}

vec3 AtmoSampleTransmittance(float height01, float mu)
{
    const int x = clamp(int(height01 * float(kAtmoTransW)), 0, kAtmoTransW - 1);
    const int y = clamp(int((mu * 0.5 + 0.5) * float(kAtmoTransH)), 0, kAtmoTransH - 1);
    return atmo[1 + y * kAtmoTransW + x].rgb;
}

vec3 AtmoSampleMultiscatter(float height01, float mu)
{
    const int x = clamp(int(height01 * float(kAtmoMsW)), 0, kAtmoMsW - 1);
    const int y = clamp(int((mu * 0.5 + 0.5) * float(kAtmoMsH)), 0, kAtmoMsH - 1);
    return atmo[1 + kAtmoTransW * kAtmoTransH + y * kAtmoMsW + x].rgb;
}

float AtmoRayleighPhase(float cosTheta)
{
    return 3.0 / (16.0 * 3.14159265) * (1.0 + cosTheta * cosTheta);
}

// 决策 232：换成 UE 的 Henyey-Greenstein（ParticipatingMediaCommon.ush:91 HenyeyGreensteinPhase）。
// UE 的调用点 SkyAtmosphere.usf:588 传的是 -dot(WorldDir, SunDir)；这里 cosTheta 取
// dot(viewDir, sunDir)（朝太阳为正），所以分母是 1 + g^2 - 2*g*cosTheta，前向散射峰值方向与 UE 一致。
// 旧实现是 Cornette-Shanks，比 HG 多一个 (1+cos^2)/(1+g^2) 因子，太阳附近偏亮。
float AtmoMiePhase(float cosTheta, float g)
{
    const float numer = 1.0 - g * g;
    const float denom = max(1.0 + g * g - 2.0 * g * cosTheta, 1.0e-6);
    return numer / (4.0 * 3.14159265 * denom * sqrt(denom));
}

// 单次散射 + 多重散射近似。cameraWorld 是场景坐标系里的机位，
// 球心放在 (0, -planetRadius, 0)，于是 h=0 恰好是地面，和场景 y=0 对齐。
vec3 AtmosphereSky(vec3 cameraWorld, vec3 viewDir, vec3 sunDir, float sunScale, float multiscatterScale)
{
    // 球心放在 (0, -planetRadius, 0)，但高度取一个固定的 800 m：
    // 场景里的 y 是米级的摆放高度，直接当海拔用会让整层大气都被压成地平线般的红色。
    const vec3 origin = vec3(cameraWorld.x, kAtmoPlanetRadius + 800.0, cameraWorld.z);

    vec2 hit = AtmoRaySphere(origin, viewDir, kAtmoAtmosphereRadius);
    const float tExit = hit.y;
    if (tExit <= 0.0)
        return vec3(0.0);
    // 视线若穿地，就在地表截断（地平线下不该看到大气）。
    const vec2 ground = AtmoRaySphere(origin, viewDir, kAtmoPlanetRadius);
    float tEnd = tExit;
    if (ground.x < ground.y && ground.x > 0.0)
        tEnd = min(tEnd, ground.x);

    const int steps = 16;
    const float segment = tEnd / float(steps);
    const float thickness = kAtmoAtmosphereRadius - kAtmoPlanetRadius;
    const float cosTheta = dot(viewDir, sunDir);

    vec3 sumR = vec3(0.0);
    vec3 sumM = vec3(0.0);
    float opticalR = 0.0;
    float opticalM = 0.0;

    for (int i = 0; i < steps; ++i)
    {
        const vec3 pos = origin + viewDir * (segment * (float(i) + 0.5));
        const float height = length(pos) - kAtmoPlanetRadius;
        const float height01 = clamp(height / thickness, 0.0, 1.0);
        const vec3 up = normalize(pos);

        const float densityR = exp(-height / kAtmoRayleighScaleH);
        const float densityM = exp(-height / kAtmoMieScaleH);

        // 沿视线累积的光学厚度（每步都按相同步长累加）。
        opticalR += densityR * segment;
        opticalM += densityM * segment;

        const float muSun = dot(up, sunDir);
        // 到太阳的透过率由 LUT 给（LUT 本身已经积分过整层大气）。
        const vec3 sunT = AtmoSampleTransmittance(height01, muSun);
        const vec3 pathT = exp(-(kAtmoRayleighScatter * opticalR + vec3(kAtmoMieExtinction) * opticalM));

        const float phaseR = AtmoRayleighPhase(cosTheta);
        const float phaseM = AtmoMiePhase(cosTheta, kAtmoMieG);

        sumR += densityR * pathT * sunT * phaseR;
        sumM += densityM * pathT * sunT * phaseM;
    }

    vec3 scattered = (sumR * kAtmoRayleighScatter + vec3(kAtmoMieScatter) * sumM) * segment;
    scattered *= sunScale;

    // 让天空跟着太阳色走：低太阳时照亮这层空气的光，本身就是穿过长路径衰减后的红光。
    // 少了这一步，单次散射的「瑞利蓝系数 × 太阳红透过率」会互相抵消成一片灰白 ——
    // 物理上没错（散射光确实是这个乘积），但少了「看不见的那部分红光主导近地空气」。
    // 不再用「相机上方那一个太阳透过率」统一染色：那样整个天穹会被同一个红色压平。
    // 方向依赖已经由每步的 sunT（AtmoSampleTransmittance(height01, muSun)）给出，
    // 地平线方向 muSun 小 -> 路径长 -> 偏红，天顶方向 muSun 大 -> 路径短 -> 偏蓝白。

    // 多重散射：用另一张 LUT 近似「被再散射进来的那部分光」，按高度和太阳高度角取。
    const vec3 msOrigin = origin;
    const float camHeight = length(msOrigin) - kAtmoPlanetRadius;
    const float camHeight01 = clamp(camHeight / thickness, 0.0, 1.0);
    const float muSunView = clamp(dot(normalize(msOrigin), sunDir), -1.0, 1.0);
    // 多重散射项本身颜色偏中性（它是各方向平均值），直接加上去会把日落时的暖色洗白。
    // 这里用近地太阳色给它上色、并把量级压到 0.05：它只负责托底亮度，不负责色相。
    const vec3 msTint = AtmoSampleTransmittance(0.05, muSunView);
    scattered += AtmoSampleMultiscatter(camHeight01, muSunView) * sunScale * multiscatterScale * 0.05 * msTint;

    return max(scattered, vec3(0.0));
}

// -- 日盘：移植 UE GetLightDiskLuminance（SkyAtmosphereCommon.ush:269-287，调用点 SkyAtmosphere.usf:900-1029）--
//
// UE 的算法三行：
//   SoftEdge = saturate(2 * (ViewDotLight - CosHalfApex) / (1 - CosHalfApex))
//   return TransmittanceToLight * AtmosphereLightDiscLuminance * SoftEdge
// 其中 AtmosphereLightDiscLuminance = 外太空照度 / 太阳立体角（SkyAtmosphereRendering.cpp:577-582），
// 太阳立体角 = 2*PI*(1 - cos(半顶角))；TransmittanceToLight 是 GetAtmosphereTransmittance。
//
// 本引擎的换算：这里没有独立的「外太空照度」，太阳的绝对强度就是 r.atmosphere.sunScale（天空散射也乘它），
// 所以盘亮度取 sunScale / 太阳立体角；再把 UE 的钳位（SkyAtmosphere.usf:377 min(..., 64000)）
// 按 1 单位 = 6650 cd/m^2 折算到曝光前尺度：64000 / 6650 = 9.6（lake-valley 天空 ~0.4、
// bloom 阈值 1.1，9.6 正好是「远亮于天空、会触发 bloom」的一档）。
const float kSunDiskLuminanceCap = 9.6;
vec3 AtmoLightDiskLuminance(float cosHalfApex, vec3 viewDir, vec3 sunDir, float sunScale, vec3 lightTint, bool atmosphereOn)
{
    const float viewDotLight = dot(viewDir, sunDir);
    if (viewDotLight <= cosHalfApex)
        return vec3(0.0);

    const float sunSolidAngle = 2.0 * 3.14159265 * max(1.0 - cosHalfApex, 1.0e-6);
    const float discLuminance = min(sunScale / sunSolidAngle, kSunDiskLuminanceCap);

    // 到太阳的透过率：LUT 以 (高度 0..1, mu -1..1) 索引，低空、沿太阳高度角取。
    // 太阳越低，盘越偏红、越暗 —— 和 UE 的 GetAtmosphereTransmittance 同一个效果。
    // 大气关（r.atmosphere.enabled=0）时没有大气可穿，透过率取 1：日盘仍然要画出来，
    // 否则默认场景（大气默认关）里太阳整个消失 —— 旧实现是 sunflare.frag 自己画盘。
    const float sunMu = clamp(sunDir.y, -1.0, 1.0);
    const vec3 transmittance = atmosphereOn ? AtmoSampleTransmittance(0.013, sunMu) : vec3(1.0);

    // 盘边缘的软边（UE 原式）：cosHalfApex 处为 0，到 (1+cosHalfApex)/2 已是 1；
    // 1080p 下一个像素宽的硬圆会闪。
    const float softEdge = clamp(2.0 * (viewDotLight - cosHalfApex) / max(1.0 - cosHalfApex, 1.0e-6), 0.0, 1.0);

    return lightTint * transmittance * discLuminance * softEdge;
}

// 与 distance_field_sky_occlusion.comp / sky_visibility_slice.frag 同一套三线性插值，
// 索引顺序都是 (z * res + y) * res + x。
float sampleSkyVisibility(vec3 worldPosition)
{
    const int res = int(extras.skyVisibilityParams.x + 0.5);
    if (res < 2)
        return 1.0;

    const float voxel = max(extras.skyVisibilityOriginAndVoxelSize.w, 1e-6);
    const vec3 local = (worldPosition - extras.skyVisibilityOriginAndVoxelSize.xyz) / voxel;
    const vec3 clamped = clamp(local, vec3(0.0), vec3(float(res - 1)));
    const ivec3 c0 = ivec3(floor(clamped));
    const ivec3 c1 = min(c0 + ivec3(1), ivec3(res - 1));
    const vec3 f = clamped - vec3(c0);

    const int strideY = res;
    const int strideZ = res * res;
    const int i000 = (c0.z * strideZ + c0.y * strideY) + c0.x;
    const int i100 = (c0.z * strideZ + c0.y * strideY) + c1.x;
    const int i010 = (c0.z * strideZ + c1.y * strideY) + c0.x;
    const int i110 = (c0.z * strideZ + c1.y * strideY) + c1.x;
    const int i001 = (c1.z * strideZ + c0.y * strideY) + c0.x;
    const int i101 = (c1.z * strideZ + c0.y * strideY) + c1.x;
    const int i011 = (c1.z * strideZ + c1.y * strideY) + c0.x;
    const int i111 = (c1.z * strideZ + c1.y * strideY) + c1.x;

    const float x00 = mix(skyVisibilityValues[i000], skyVisibilityValues[i100], f.x);
    const float x10 = mix(skyVisibilityValues[i010], skyVisibilityValues[i110], f.x);
    const float x01 = mix(skyVisibilityValues[i001], skyVisibilityValues[i101], f.x);
    const float x11 = mix(skyVisibilityValues[i011], skyVisibilityValues[i111], f.x);
    return mix(mix(x00, x10, f.y), mix(x01, x11, f.y), f.z);
}

const float PI = 3.14159265359;
const vec2 invAtan = vec2(0.1591, 0.3183);

vec2 SampleSphericalMap(vec3 v) {
    vec2 uv = vec2(atan(v.z, v.x), asin(clamp(v.y, -1.0, 1.0)));
    uv *= invAtan;
    uv += 0.5;
    return uv;
}

// B：雾色取环境图地平线方向（而不是硬编码颜色），远山淡出后与天空一致。
// 固定 LOD 3 做一次模糊，避免把太阳附近的细节拉成一条亮带。
vec3 SampleFogColor(vec3 V) {
    vec3 dir = normalize(vec3(-V.x, 0.035, -V.z));
    return textureLod(environmentMap, SampleSphericalMap(dir), 3.0).rgb;
}

float DistributionGGX(vec3 N, vec3 H, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;
    float num = a2;
    float denom = (NdotH2 * (a2 - 1.0) + 1.0);
    denom = PI * denom * denom;
    return num / max(denom, 0.0000001);
}

float GeometrySchlickGGX(float NdotV, float roughness) {
    float r = (roughness + 1.0);
    float k = (r * r) / 8.0;
    float num = NdotV;
    float denom = NdotV * (1.0 - k) + k;
    return num / denom;
}

float GeometrySmith(vec3 N, vec3 V, vec3 L, float roughness) {
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    float ggx2 = GeometrySchlickGGX(NdotV, roughness);
    float ggx1 = GeometrySchlickGGX(NdotL, roughness);
    return ggx1 * ggx2;
}

// 决策 260（修正五）：逐像素镜面系数（1 = 正常 PBR 镜面；0 = 哑光，直接光与 IBL 都不产生镜面高光）。
float gSpecularScale = 1.0;

vec3 fresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// 粗糙度感知版 Fresnel：粗糙表面的镜面反射不该有强烈的边缘亮边
vec3 fresnelSchlickRoughness(float cosTheta, vec3 F0, float roughness) {
    return F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// A23：toon 档把 NdotL 量化成硬色阶、高光二值化。只在 mode=1 时进这两行，
// PBR 档走的是完全相同的算式（判据要求「PBR 档 0 差」）。
vec3 CalcLightBRDF(vec3 L, vec3 V, vec3 N, vec3 albedo, float roughness, float metallic, vec3 F0, vec3 radiance) {
    vec3 H = normalize(V + L);
    float NDF = DistributionGGX(N, H, roughness);   
    float G   = GeometrySmith(N, V, L, roughness);      
    vec3 F    = fresnelSchlick(max(dot(H, V), 0.0), F0) * gSpecularScale;
    vec3 numerator    = NDF * G * F;
    float denominator = 4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0) + 0.0001;
    vec3 specular     = (numerator / denominator) * gSpecularScale;
    vec3 kS = F;
    vec3 kD = vec3(1.0) - kS;
    kD *= 1.0 - metallic;
    float NdotL = max(dot(N, L), 0.0);        
    if (extras.nprParams.x > 0.5)
    {
        // 硬色阶：把 [0,1] 的 NdotL 吸到最近的 1/bands 台阶上。
        const float bands = max(extras.nprParams.y, 2.0);
        NdotL = floor(NdotL * bands + 0.5) / bands;
        // 硬边高光：高于阈值就整块亮，低于阈值干净抹掉 —— 卡通里高光是一块形状，不是渐隐。
        const float specLuma = dot(specular, vec3(0.2126, 0.7152, 0.0722));
        specular = specLuma > 0.25 ? vec3(min(specLuma, 1.0)) : vec3(0.0);
    }
    return (kD * albedo / PI + specular) * radiance * NdotL;
}

// 深度比较：返回 1 表示受光，0 表示被遮挡。
float ShadowCompare(vec2 uv, uint cascade, float compare) {
    float stored = texture(shadowMaps, vec3(uv, cascade)).r;
    return compare <= stored ? 1.0 : 0.0;
}

// 固定核 PCF：5x5 双线性采样。radiusTexels 控制核半径，
// 1.5 对应约 3 个纹素的覆盖范围。
float SampleShadowPCF(vec2 uv, uint cascade, float compare, float radiusTexels) {
    float radius = max(radiusTexels, 1.0);
    vec2 texel = vec2(ubo.shadowParams.x) * radius * 0.5;
    float lit = 0.0;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            lit += ShadowCompare(uv + vec2(x, y) * texel, cascade, compare);
        }
    }
    return lit / 25.0;
}

// PCSS：先在较大范围内找平均遮挡深度，再按「接收者深度 - 遮挡者深度」
// 估计半影宽度，最后用可变半径 PCF 采样。接触点附近 penumbra 很小，
// 阴影边缘硬；离遮挡物越远，核越大、边缘越软。
float SampleShadowPCSS(vec2 uv, uint cascade, float compare, float radiusTexels) {
    const float searchRadius = max(radiusTexels, 1.0) * 2.0;
    const vec2 searchStep = vec2(ubo.shadowParams.x) * searchRadius * 0.5;
    float blockerDepth = 0.0;
    int blockerCount = 0;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            float stored = texture(shadowMaps,
                vec3(uv + vec2(x, y) * searchStep, cascade)).r;
            if (stored < compare) {
                blockerDepth += stored;
                ++blockerCount;
            }
        }
    }
    if (blockerCount == 0)
        return 1.0;

    const float averageBlocker = blockerDepth / float(blockerCount);
    // 正交阴影图的深度是 0..1；300 把常见的地形/树木深度差映射到 1..12 纹素。
    const float penumbra = clamp((compare - averageBlocker) * 300.0, 1.0, 12.0);
    return SampleShadowPCF(uv, cascade, compare, penumbra);
}

// 选级 + 阴影滤波。自己比较深度而不是用比较采样器：比较采样器会让 PCF 的
// 软化程度无法和强度参数解耦，而且还要多一套 sampler 状态。
float SampleShadow(vec3 fragPosWorld, float viewDepth, vec3 N, float NdotL) {
    if (ubo.shadowParams.w < 0.5)
        return 1.0;
    // P4-4e：方向光阴影默认由 VSM 接管，那三张级联深度图这一帧没有被渲染（内容无意义）。
    // shadowFilterParams.y 由 CPU 侧写成本帧是否画了 CSM；没画就整条跳过，让下面的
    // VSM 结果说了算 —— VSM 覆盖不到的地方就是「没有阴影」。
    if (ubo.shadowFilterParams.y < 0.5)
        return 1.0;

    uint cascade = 0u;
    if (viewDepth <= ubo.shadowCascadeSplits.x)
        cascade = 0u;
    else if (viewDepth <= ubo.shadowCascadeSplits.y)
        cascade = 1u;
    else if (viewDepth <= ubo.shadowCascadeSplits.z)
        cascade = 2u;
    else
        return 1.0;   // 超出最后一级：不投影，直接受光

    // A24（决策 184）：级联数是运行期值（shadowCascadeSplits.w）。未启用的槽位在 CPU
    // 侧复刻了最后一级的矩阵与 range，避免选到空级联；但它们的深度图这帧根本没渲染过，
    // 所以这里必须把选中的级联夹到「最后一个启用级联」。
    cascade = min(cascade, uint(max(ubo.shadowCascadeSplits.w, 1.0)) - 1u);

    // 法线偏移（世界空间）：沿法线抬起半个纹素对应的世界距离，压住自遮蔽。
    vec3 samplePos = fragPosWorld + N * 0.05;
    vec4 lightSpace = ubo.shadowMatrices[cascade] * vec4(samplePos, 1.0);
    vec3 proj = lightSpace.xyz / lightSpace.w;
    proj.xy = proj.xy * 0.5 + 0.5;   // Vulkan 的 z 已经是 [0,1]，只有 xy 要重映射
    if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0 || proj.z > 1.0)
        return 1.0;

    // 斜射面需要更大的偏移：N·L 越小，同一深度差对应的世界距离越长。
    // 斜率放大 + 常量兜底：正交阴影图覆盖 2r 的深度范围，2048 纹素下
    // 1 纹素≈0.015 世界单位，bias 太小会让大面积平面自己遮自己。
    float bias = max(0.0008, 0.0030 * (1.0 - NdotL));
    float compare = proj.z - bias;

    if (ubo.shadowFilterParams.x > 0.5)
        return SampleShadowPCSS(proj.xy, cascade, compare, ubo.shadowParams.z);
    return SampleShadowPCF(proj.xy, cascade, compare, ubo.shadowParams.z);
}

// P4-6：虚拟阴影图的页表采样。返回负数表示「这一点不在任何一级的覆盖内」，
// 调用方保留 CSM 的结果 —— P4-4d 之后四级 clipmap 到 307.2 m（覆盖 ±153.6 m），
// 已经把 CSM 的 90 m 阴影距离整个包住，「远场兜底」不再是必须项，只剩
// --no-vsm 的回退与页表项为 0xFFFFFFFF 的边界。
float SampleVirtualShadow(vec3 fragPosWorld, vec3 N, float NdotL) {
    if (ubo.vsmParams.x < 0.5)
        return -1.0;

    const uint pageAxis = uint(ubo.vsmParams.w);
    const float pageTexels = ubo.vsmParams.y;
    const float atlasSize = ubo.vsmParams.z;
    const uint pagesPerLevel = pageAxis * pageAxis;
    const float blockSize = pageTexels * float(pageAxis);
    const uint blocksPerAxis = uint(atlasSize / blockSize);

    // 沿法线抬一点压住自遮蔽。VSM 的页是独立瓦片、没有跨页的保守深度，
    // 所以偏移比 CSM 那条路更小，别让接触阴影缩进去。
    vec3 samplePos = fragPosWorld + N * 0.02;

    // 选级：挑「能覆盖该点、且最细」的一级（级越小 texel 越细）。
    int level = -1;
    vec2 uv = vec2(0.0);
    float compare = 0.0;
    float bestHalf = 1e30;
    for (int i = 0; i < 4; ++i) {
        float halfExtent = ubo.vsmLevels[i].w;
        if (halfExtent >= bestHalf)
            continue;
        vec4 clip = ubo.vsmMatrices[i] * vec4(samplePos, 1.0);
        if (abs(clip.w) < 1e-6)
            continue;
        vec3 ndc = clip.xyz / clip.w;
        vec2 candidate = ndc.xy * 0.5 + 0.5;
        if (candidate.x < 0.0 || candidate.x >= 1.0 || candidate.y < 0.0 || candidate.y >= 1.0)
            continue;
        if (ndc.z < 0.0 || ndc.z > 1.0)
            continue;
        level = i;
        bestHalf = halfExtent;
        uv = candidate;
        compare = ndc.z;
    }
    if (level < 0)
        return -1.0;

    // uv -> 页号 + 页内偏移。一页在级里正好占 1/pageAxis。
    vec2 pageUV = uv * float(pageAxis);
    ivec2 page = ivec2(floor(pageUV));
    vec2 inPage = pageUV - vec2(page);

    uint entry = vsmPageTable[uint(level) * pagesPerLevel + uint(page.y) * pageAxis + uint(page.x)];
    if (entry == 0xFFFFFFFFu)
        return -1.0;   // 这一页没分配/没渲染过：交回 CSM

    // 图集按级分块：级 0/1 在第一行，级 2 在第二行（blocksPerAxis = 2）。
    uint pageLevel = entry / pagesPerLevel;
    uint local = entry - pageLevel * pagesPerLevel;
    uint blockX = (pageLevel % blocksPerAxis) * uint(blockSize);
    uint blockY = (pageLevel / blocksPerAxis) * uint(blockSize);
    vec2 pageOrigin = vec2(float(blockX + (local % pageAxis) * uint(pageTexels)),
                           float(blockY + (local / pageAxis) * uint(pageTexels)));
    vec2 atlasUV = (pageOrigin + inPage * pageTexels + 0.5) / atlasSize;

    // 页是独立瓦片：滤波核必须压在本页内，否则会采到图集里根本不相邻的另一页。
    vec2 texel = vec2(1.0 / atlasSize);
    vec2 pageMin = (pageOrigin + 0.5) / atlasSize;
    vec2 pageMax = (pageOrigin + pageTexels - 0.5) / atlasSize;

    // P4-6：bias 换成世界单位再按该级的深度范围归一化。CSM 那条路的常量 0.0008 是拿
    // 「级边长 39.66 米 x 2 段」标定的；VSM 这一级的深度范围现在是「90 米退距 + 一级对角线」
    // （第 0 级 98 米、第 2 级 223 米），同一串数字会变成 8 厘米到 18 厘米的浮动，
    // 接触阴影整条缩进去。改成一个 texel 起步：世界偏移 1.5 texel，斜射面放大到 4 texel。
    // depthRange 从合并矩阵的 z 行反解 —— 正交投影 P[2][2] = -1/D 且光空间 z 轴是单位向量，
    // 所以「z 行的 xyz 长度」正好是 1/D，不需要再往 UBO 加字段。
    float levelHalfExtent = ubo.vsmLevels[level].w;
    float texelWorld = levelHalfExtent * 2.0 / (pageTexels * float(pageAxis));
    float depthRange = 1.0 / max(length(vec3(ubo.vsmMatrices[level][0][2],
                                             ubo.vsmMatrices[level][1][2],
                                             ubo.vsmMatrices[level][2][2])), 1e-9);
    float worldBias = max(texelWorld * 1.5, texelWorld * 4.0 * (1.0 - NdotL));
    float depthRef = compare - worldBias / max(depthRange, 1e-3);

    // P7-3 接触硬化：z 位开关打开后走变半径核；默认关，保持原来的 3x3 固定核。
    const float chSeed = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) * 6.2831853;
    if (ubo.shadowFilterParams.z > 0.5) {
        return ContactHardeningShadow(vsmDepthAtlas, atlasUV, texel, pageMin, pageMax, depthRef,
                                      depthRange, texelWorld, max(ubo.shadowFilterParams.w, 1.0), chSeed);
    }

    float lit = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 tap = clamp(atlasUV + vec2(x, y) * texel, pageMin, pageMax);
            float stored = texture(vsmDepthAtlas, tap).r;
            lit += depthRef <= stored ? 1.0 : 0.0;
        }
    }
    return lit / 9.0;
}

// A27 云影：沿太阳方向把片元投到云层中线，在俯视覆盖度图上采一次透射率。
// 太阳贴地 / 片元在云层之上 / 落在图外都返回 1（不压暗），三条都是为了避免
// 「阴影被一条直线切断」这种一眼假的边界。
float gCloudShadowRaw = 1.0;   // A27 debug：未经 strength 混合的原始透射率
float SampleCloudShadow(vec3 fragPosWorld)
{
    const float strength = clamp(extras.cloudShadowMap.w, 0.0, 1.0);
    if (strength < 1.0e-4)
        return 1.0;

    const vec3 sunDir = normalize(-ubo.lightDirection.xyz);   // 指向太阳
    if (sunDir.y < 0.02)
        return 1.0;

    const float layerY = extras.cloudShadowLayer.x;
    const float t = (layerY - fragPosWorld.y) / sunDir.y;
    if (t <= 0.0)
        return 1.0;

    const vec2 worldXZ = fragPosWorld.xz + sunDir.xz * t;
    const vec2 uv = (worldXZ - extras.cloudShadowMap.xy) / max(extras.cloudShadowMap.z, 1.0) + 0.5;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0)
        return 1.0;

    // 边缘 5% 淡出，相机走到图边界时不会突然多出/少掉一片阴影。
    const vec2 edge = min(uv, 1.0 - uv) * 20.0;
    const float fade = clamp(min(edge.x, edge.y), 0.0, 1.0);

    gCloudShadowRaw = clamp(texture(cloudShadowTex, uv).r, 0.0, 1.0);
    return mix(1.0, gCloudShadowRaw, strength * fade);
}

// A27: cloud transmittance for the current fragment, filled once in main() so the
// directional term and the ambient term read the same value (two texture fetches
// for one shadow is pure waste).
float gCloudShadow = 1.0;

// A9 接触阴影：从着色点朝太阳方向做一次短距离屏幕空间 ray march。
// 判定用「采样点与光线点谁更靠近相机」+ 同平面跳过 + 厚度上限。
// 早先用「采样点到光线的垂直距离」判据：掩蔽物表面是可见表面点，它到光线的垂直距离
// 通常接近遮挡物半径（球 0.8 m），永远大于 stepLen*1.25，实测几乎零命中（a7-decal 仅 276 px）。
// 参数走 GlobalUbo.shadowFilterParams 的保留位：z = 光线长度(米，0 表示关闭)，w = 强度。
// 返回 1 = 无遮挡。
vec3 CalcDirectionalLight(vec3 N, vec3 V, vec3 albedo, float roughness, float metallic, vec3 F0,
                          vec3 fragPosWorld, float viewDepth) {
    vec3 L = normalize(-ubo.lightDirection.xyz);
    vec3 radiance = ubo.lightColor.xyz * ubo.lightColor.w;
    vec3 direct = CalcLightBRDF(L, V, N, albedo, roughness, metallic, F0, radiance);
    float NdotL = max(dot(N, L), 0.0);
    float shadow = SampleShadow(fragPosWorld, viewDepth, N, NdotL);
    // P4-6：VSM 覆盖范围内优先用它；返回负数说明不在覆盖内，保留 CSM 的
    // 结果 —— 76.8~90 m 那一段仍然靠 CSM。--no-vsm 时 vsmParams.x = 0，
    // 这里直接返回负数，整条路径回到 CSM。
    float vsm = SampleVirtualShadow(fragPosWorld, N, NdotL);
    if (vsm >= 0.0)
        shadow = vsm;
    // 强度做 mix 而不是乘法：0 强度等于完全不加暗，而不是把方向光一起关掉。
    // A9 的两处教训留在这里：
    // 1) 不能并进 shadow 再走 mix(1, shadow, 强度) —— 阴影强度为 0 时那步恒等于 1，接触阴影会被一起丢掉；
    // 2) 只压方向光也看不见：接触区本来就落在级联阴影里，方向光早就是 0 了，再乘一次没有任何变化
    //    （实测方向光这一项已被遮挡的像素占 10%，但最终画面 on/off 只差 112 个像素）。
    // 接触阴影在 main 里乘到整条漫反射/镜面辐照度上（见 main 里 A9 那段）。
    return direct * mix(1.0, shadow, clamp(ubo.shadowParams.y, 0.0, 1.0)) * gCloudShadow;
}

vec3 CalcPointLight(PointLight light, vec3 N, vec3 fragPos, vec3 V, vec3 albedo, float roughness, float metallic, vec3 F0) {
    vec3 lightPos = light.position.xyz;
    // 半径取 position.w（GpuPointLight.positionRadius 的 w），0 时回退到 30 ——
    // 以前这里硬编码 30，聚簇路径按灯自带半径算，两条路径的覆盖范围对不上。
    float lightRadius = light.position.w > 0.0 ? light.position.w : 30.0;
    vec3 lightColor = light.color.xyz;
    float lightIntensity = light.color.w;
    float lightType = light.direction.w;

    // A1：点光 / 聚光 / 方向光共用一条路径 —— 两条路径就是两次不一致的机会。
    vec3 L;
    float attenuation;
    if (lightType > 1.5) {
        // 方向光：没有位置衰减，L 取传播方向的反向。
        L = normalize(-light.direction.xyz);
        attenuation = 1.0;
    } else {
        vec3 toLight = lightPos - fragPos;
        float distance = length(toLight);
        if (distance >= lightRadius) return vec3(0.0);
        L = toLight / distance;
        float distSquared = distance * distance;
        float radiusSquared = lightRadius * lightRadius;
        attenuation = pow(clamp(1.0 - pow(distSquared / radiusSquared, 2.0), 0.0, 1.0), 2.0);
        attenuation /= (distSquared + 1.0);
        if (lightType > 0.5) {
            // 聚光：光轴是传播方向，-L 是"从灯指向片元"，点积即轴向余弦。
            float coneCos = dot(-L, normalize(light.direction.xyz));
            float cosOuter = light.coneParams.x;
            float cosInner = max(light.coneParams.y, cosOuter + 1e-4);
            float cone = clamp((coneCos - cosOuter) / (cosInner - cosOuter), 0.0, 1.0);
            attenuation *= cone * cone;
        }
    }

    vec3 radiance = lightColor * lightIntensity * attenuation;
    return CalcLightBRDF(L, V, N, albedo, roughness, metallic, F0, radiance);
}

// TM-13：屏幕坐标 + 视深度 -> 簇下标。切片用对数分布（与 CPU 侧 build 一致），
// 屏幕方向按 tile 划分。索引布局与 ClusteredLighting::clusterIndex 相同：
// (z * gridY + y) * gridX + x。
uint ComputeClusterIndex(vec2 fragCoord, float viewDepth) {
    const vec3 gridSize = vec3(clusterParams.grid.xyz);
    const float nearZ = clusterParams.screenParams.z;
    const float farZ = clusterParams.screenParams.w;

    // viewDepth 可能来自别处写出的 G-Buffer：平面反射通道复用了同一组纹理，
    // 镜像过的位置算出来的 w 可能出现负值甚至 NaN（清屏色不外插就是 0/0）。
    // clamp() 挡不住 NaN，而 uint(NaN) 是未定义行为 —— 实测直接让驱动报设备丢失。
    // NaN 的任何比较都为 false，所以用"不大于就回落到 nearZ"的写法一次挡住两种坏值。
    float depth = viewDepth;
    if (!(depth > nearZ)) depth = nearZ;
    if (depth > farZ) depth = farZ;

    const float slice = log2(depth / nearZ) / log2(farZ / nearZ) * gridSize.z;
    const uint z = uint(clamp(slice, 0.0, gridSize.z - 1.0));

    const vec2 uv = fragCoord / max(clusterParams.screenParams.xy, vec2(1.0));
    const uint x = uint(clamp(uv.x * gridSize.x, 0.0, gridSize.x - 1.0));
    const uint y = uint(clamp(uv.y * gridSize.y, 0.0, gridSize.y - 1.0));
    return (z * uint(gridSize.y) + y) * uint(gridSize.x) + x;
}

void main() {
    vec3 fragPosWorld = texture(inPosition, inUV).xyz;
    vec3 N            = texture(inNormal, inUV).xyz;
    vec3 albedo       = texture(inAlbedo, inUV).rgb;

    // A7：贴花 —— 世界坐标变换到盒局部空间，|local| < 0.5 的就是盒内。
    // 边缘用 softness 做平滑过渡（避免锯齿硬边），不在盒内的贡献精确为 0。
    const int decalCount = int(decalBlock.header.x);
    for (int decalIndex = 0; decalIndex < decalCount; ++decalIndex)
    {
        const DecalGpu decal = decalBlock.decals[decalIndex];
        vec3 local = (decal.inverseWorld * vec4(fragPosWorld, 1.0)).xyz;
        vec3 edge = abs(local);
        if (edge.x > 0.5 || edge.y > 0.5 || edge.z > 0.5)
            continue;
        float soft = max(decal.params.y, 1e-4);
        vec3 fade = smoothstep(vec3(0.5 - soft), vec3(0.5), edge);
        float alpha = decal.params.x * (1.0 - max(max(fade.x, fade.y), fade.z));
        albedo = mix(albedo, decal.color.rgb, clamp(alpha, 0.0, 1.0));
    }
    vec4 pbr          = texture(inPbr, inUV);
    float isSkyPix = pbr.a;   // A15：skybox_mrt.frag 在 pbr.a 写 1 标记天空像素
    // 决策 235：天空球（sky_sphere.frag）在 pbr.a 写 0.5。
    // 大气关 → 贴图/日盘/光晕都在片元里算完，原样透传（不吃大气也不吃距离雾）；
    // 大气开 → 把 0.5 也当背景像素（isSkyPix 置 0），交给下面的 AtmosphereSky + 日盘分支。
    // 不这么分的话天空球会把 r.atmosphere.enabled 整个旁路掉，两个天空源分不出谁说了算。
    const bool skySpherePix = isSkyPix > 0.35 && isSkyPix < 0.65;
    if (skySpherePix && atmo[0].x < 0.5)
    {
        outColor = vec4(albedo, 1.0);
        return;
    }
    if (skySpherePix) isSkyPix = 0.0;

    float ssao        = texture(inSSAO, inUV).r;
    float metallic  = pbr.r;
    float roughness = pbr.g;
    roughness = max(roughness, 0.04);
    // 决策 260（修正五）：pbr.b == 1 → 哑光材质（人物等），关闭直接光与 IBL 的全部镜面反射。
    gSpecularScale = 1.0 - clamp(pbr.b, 0.0, 1.0);
    if (gSpecularScale < 0.5)
        metallic = 0.0;

    // A20 湿地反射：湿的是地面那层水膜，不是金属 —— 只压粗糙度、不动 metallic。
    // 粗糙度一低压，环境反射（specularIBL）就会收成一个更亮的镜面条，视觉上就是「地面积水」。
    // 湿地：先按湿度压暗反照率（湿的东西更黑），再压低粗糙度换来镜面高光 ——
    // 只压粗糙度的话整片草地会被天光洗白，看起来像褪色而不是湿。
    const float wetness = clamp(extras.weather.x, 0.0, 1.0);
    albedo *= mix(1.0, 0.68, wetness);
    roughness = mix(roughness, max(roughness * 0.35, 0.07), wetness);
    
    // A27 调试视图：直接输出云影覆盖度图（1 = 太阳照得到，0 = 全遮）。
    // 放在 G-buffer 空法线提前返回之前：它只读覆盖度图 + 屏幕坐标，和法线无关。
    if (extras.cloudShadowLayer.y > 0.5)
    {
        outColor = vec4(vec3(texture(cloudShadowTex,
            gl_FragCoord.xy / vec2(textureSize(cloudShadowTex, 0))).r), 1.0);
        return;
    }


    // A15：天空像素 —— 由 skybox_mrt.frag 在 pbr.a 打的标记识别（零法线那条路是死代码）。
    // 大气只换「色相」，亮度仍跟环境贴图，保持与 A20/A27 的曝光约定一致。
    // A15：天空像素 = G-Buffer 没写过的那片（实测 pbr.a == 0，几何是 1.0）。
    // 关键：**必须挂在 atmo 开关上**。默认关时这段一行都不执行，画面才和改动前逐像素一致
    // （只加 `isSkyPix < 0.25` 会让 p9 的 17 个 effect 用例集体飘 1.19，因为有些 pass 只写法线不写 pbr）。
    if (isSkyPix < 0.25 && (atmo[0].x > 0.5 || atmo[0].w < 1.0))
    {
        // 背景像素的 albedo 是黑的（G-Buffer 没写过），所以这里不能沿用
        // "保持环境贴图亮度" 的归一化写法——那会恒等于黑。直接给固定曝光。
        const float kAtmoSkyGain = 1.0;   // LUT 存的是未乘 1/scaleHeight 的散射量级（实测 ~0.02）
        const vec3 sunDirA = normalize(-ubo.lightDirection.xyz);
        const vec3 camA = ubo.cameraPos.xyz;
        // 天空像素没有几何：位置附件停在清屏值，fragPosWorld 并不在「相机到像素」的射线上，
        // 拿它减 camA 会让整片天空塌成同一个方向（实测：均匀米黄，太阳盘永远找不到）。
        // 改用屏幕 UV 经 inverse(projectionView) 反投影出世界射线 —— 与 godray.frag:46-53 同一套写法。
        const vec2 ndcA = inUV * 2.0 - 1.0;
        const vec4 farHomA = inverse(ubo.projectionView) * vec4(ndcA, 1.0, 1.0);
        const vec3 vdA = normalize(farHomA.xyz / farHomA.w - camA);
        // 决策 232：日盘叠在天空散射上（UE 也是 L += GetLightDiskLuminance）。
        // atmo[0].w = cos(太阳角半径)：太阳关掉时 LightingPass 写 1.0，cos 域里 viewDotLight 永远 <= 1，
        // 于是盘一个像素都不出，不需要额外的开关分支。
        const vec3 sunTint = ubo.lightColor.rgb / max(max(ubo.lightColor.r, ubo.lightColor.g), max(ubo.lightColor.b, 1.0e-4));
        const bool atmoOn = atmo[0].x > 0.5;
        const vec3 diskC = AtmoLightDiskLuminance(atmo[0].w, vdA, sunDirA, atmo[0].z, sunTint, atmoOn);
        if (atmoOn)
        {
            const vec3 atmoC = AtmosphereSky(camA, vdA, sunDirA, atmo[0].z, atmo[0].y);
            outColor = vec4(atmoC * kAtmoSkyGain + diskC, 1.0);
            return;
        }
        // 大气关：天空仍走老路（albedo = 黑），只把日盘加色叠上去；盘外像素落回原路径。
        if (any(greaterThan(diskC, vec3(1.0e-5))))
        {
            outColor = vec4(albedo + diskC, 1.0);
            return;
        }
    }

    if (length(N) < 0.1)
    {
        // B18: probe capture frame (probeParams.w < 0) has no sky geometry, so fill the
        // background from the global prefiltered cube along the face direction.
        if (probeBlock.probeParams.w < 0.0)
        {
            outColor = vec4(textureLod(prefilteredMap, normalize(probeBlock.probeParams.xyz), 0.0).rgb, 1.0);
            return;
        }
        outColor = vec4(albedo, 1.0);
        return;
    }

    vec3 V = normalize(ubo.cameraPos.xyz - fragPosWorld);
    vec3 F0 = vec3(0.04); 
    F0 = mix(F0, albedo, metallic) * gSpecularScale;
    // A27: directional light is occluded fully, the sky/IBL ambient only to 55%:
    // a cloud edge is semi-transparent, so cutting the whole ambient leaves a hard
    // black rim under every shadow, while ignoring it makes the shadow look flat.
    gCloudShadow = SampleCloudShadow(fragPosWorld);

    vec3 Lo = vec3(0.0);
    // 用视空间深度选级：世界距离在透视下和屏幕上的密度对不上。
    // 透视投影下 clip.w 恰好等于 -z_view，正好就是要的值，省一次矩阵乘法。
    float viewDepth = (ubo.projectionView * vec4(fragPosWorld, 1.0)).w;
    // A9：接触阴影乘在整条直接光照上（不只是太阳项）—— 接触区本来就在级联阴影里，
    // 只压太阳项等于什么也没做；乘整条辐照度才是卡片要的"物体底部变暗、地面亮部不变"。
    // A9 接触阴影不在这里做：它由 SSAO 的短半径核写进 AO 图（见 shaders/ssao.frag）。
    // 在照明里再造一条屏幕空间 marched 遮蔽会和 AO 各说各话，读数也量不准。
    Lo += CalcDirectionalLight(N, V, albedo, roughness, metallic, F0, fragPosWorld, viewDepth);

    // TM-13 / P2-6：两条路径共用同一个 CalcPointLight，只是灯来源不同 ——
    // 聚簇路径读簇内灯表（binding 18），逐灯路径读全量灯表（binding 19）。
    // P7-5：灯数超过阈值时逐像素随机抽 M 盏、按 count/M 做能量补偿（无偏）；灯数没过阈值
    // 时 M = count，和以前逐灯遍历完全一致。抖动用「随机起点 + 固定步长」而非纯随机，
    // 同一簇内相邻像素抽到的灯集合相近，噪声比独立随机低（也更容易被 TAA 累积）。
    const uint jitterSeed = uint(gl_FragCoord.x) * 1973u + uint(gl_FragCoord.y) * 9277u
        + uint(ubo.stochasticLightParams.w) * 26699u;
    const uint sampleLimit = uint(max(ubo.stochasticLightParams.y, 1.0));
    const float lightThreshold = max(ubo.stochasticLightParams.z, 0.0);
    // 门槛按「全场灯数」算而不是簇内灯数：簇内列表被 ClusteredLighting::kMaxLightsPerCluster
    // 截断在 256，用簇内数量当门槛永远打不开（600 盏灯铺稀疏时每簇只有个位数）。
    const bool stochasticOn =
        ubo.stochasticLightParams.x > 0.5 && float(ubo.numLights) > lightThreshold;

    if (ubo.clusterParams.x > 0.5)
    {
        const uint cluster = ComputeClusterIndex(gl_FragCoord.xy, viewDepth);
        const uvec2 range = clusterRanges[cluster];
        uint picked = range.y;
        if (stochasticOn && float(range.y) > lightThreshold)
            picked = min(sampleLimit, range.y);
        const float energy = picked > 0u ? float(range.y) / float(picked) : 0.0;
        const uint stride = picked > 0u ? max(1u, range.y / picked) : 1u;
        const uint rot = picked < range.y ? jitterSeed % range.y : 0u;
        for (uint i = 0u; i < picked; ++i)
        {
            const uint slot = picked < range.y ? (rot + i * stride) % range.y : i;
            const uint lightIndex = clusterIndices[range.x + slot];
            Lo += energy * CalcPointLight(clusterLights[lightIndex], N, fragPosWorld, V, albedo, roughness, metallic, F0);
        }
    }
    else
    {
        const uint count = uint(max(ubo.numLights, 0));
        uint picked = count;
        if (stochasticOn && float(count) > lightThreshold)
            picked = min(sampleLimit, count);
        const float energy = picked > 0u ? float(count) / float(picked) : 0.0;
        const uint stride = picked > 0u ? max(1u, count / picked) : 1u;
        const uint rot = picked < count ? jitterSeed % count : 0u;
        for (uint i = 0u; i < picked; ++i)
        {
            const uint slot = picked < count ? (rot + i * stride) % count : i;
            Lo += energy * CalcPointLight(lights[slot], N, fragPosWorld, V, albedo, roughness, metallic, F0);
        }
    }

    // ---------------- IBL（split-sum 近似）----------------
    // 漫反射：直接用预烘焙的 irradiance cubemap（已做余弦卷积）
    // 镜面  ：prefiltered cubemap（按粗糙度选 mip）x BRDF 积分表
    // 原来那句 envSpecular *= (1.0 - roughness) 是能量不守恒的粗糙近似，已替换。
    float NdotV = max(dot(N, V), 0.0);
    vec3 F_ambient = fresnelSchlickRoughness(NdotV, F0, roughness) * gSpecularScale;
    vec3 kD_ambient = (vec3(1.0) - F_ambient) * (1.0 - metallic);

    vec3 irradiance = texture(irradianceMap, N).rgb;
    vec3 diffuseIBL = irradiance * albedo;

    // prefiltered cubemap 从 128 起共 5 级 mip，所以最大 LOD = 4
    const float MAX_REFLECTION_LOD = 4.0;
    vec3 R = reflect(-V, N);
    vec3 prefiltered = textureLod(prefilteredMap, R, roughness * MAX_REFLECTION_LOD).rgb;
    vec2 brdf = texture(brdfLut, vec2(NdotV, roughness)).rg;

    // B18: probe takeover for specular. Near the probe the captured cube wins, far away the
    // global prefiltered cube stays. NOTE: the epsilon guard matters - smoothstep(e0, e0, x) is
    // undefined when both edges are equal, so a radius of exactly 0 must never reach the math.
    if (probeBlock.probeParams.w > 0.001)
    {
        const vec3 toProbe = fragPosWorld - probeBlock.probeParams.xyz;
        const float probeDist = length(toProbe);
        const float probeRange = max(probeBlock.probeParams.w, 0.001);
        const float probeDistWeight = 1.0 - smoothstep(probeRange * 0.6, probeRange, probeDist);
        const float probeRoughWeight = 1.0 - smoothstep(0.25, 0.6, roughness);
        const float probeWeight = probeDistWeight * probeRoughWeight;
        if (probeWeight > 0.0)
        {
            const vec3 probeSpec = textureLod(probeCube, R, roughness * MAX_REFLECTION_LOD).rgb;
            prefiltered = mix(prefiltered, probeSpec, probeWeight);
        }
    }
    vec3 specularIBL = prefiltered * (F_ambient * brdf.x + brdf.y) * gSpecularScale;

    // Fresnel approaches 1.0 at grazing angles. With a bright environment
    // that turns every silhouette into a hard white rim. Keep some grazing
    // response, but suppress the saturated outline.
    float grazingSpecular = mix(0.12, 1.0, smoothstep(0.0, 0.25, NdotV));
    specularIBL *= grazingSpecular;

    // 决策 257：环境光缩放（夜间 / 暴风雨气候带压暗 IBL；闪电补光在下一行单独叠加，不受影响）。
    vec3 ambient = (kD_ambient * diffuseIBL + specularIBL) * ubo.ambientLightColor.x;
    // A20 闪电补光：闪电照亮的是整片天空，所以直接加在环境项上，而不是当方向光打。
    ambient += extras.weather.y * vec3(0.75, 0.80, 1.00) * 0.18;

    // SSAO 近似的是「间接光」的可见性，不能去压暗方向光/点光的直接照明。
    // 因此只调制环境项，并且要在色调映射之前应用。
    ambient *= ssao;

    // A21：间接光渗色。SSGI 只调制「间接光」，直接光不动 —— 和 SSAO 同一个原则：
    // 屏幕空间近似给出的是可见性/颜色渗透，不是再打一盏灯。
    // 关闭时 SSGI 图写的是 1.0，strength 也是 0，两条路都退回原行为。
    const vec3 ssgiTint = texture(ssgiTex, inUV).rgb;
    ambient *= mix(vec3(1.0), ssgiTint, clamp(extras.ssgiParams.x, 0.0, 1.0) * 0.5);

    // P7-2：远距离天光遮蔽。SSAO 只覆盖屏幕空间能看见的那一小圈，这里补的是
    // 「这个点朝上是开阔天空还是被楼板/山体挡住」。体积来自 CPU 积分（决策 160），
    // 这里只做三线性采样；未启用时 push 里的 enable 位是 0，逐像素代价是一次分支。
    if (extras.skyVisibilityParams.y > 0.5)
    {
        const float visibility = sampleSkyVisibility(fragPosWorld);
        ambient *= mix(1.0, visibility, clamp(extras.skyVisibilityParams.z, 0.0, 1.0));
    }

    // A27: cloud shadow also dims the sky term (soft occluder, not a black card).
    ambient *= mix(1.0, gCloudShadow, 0.55);

    vec3 color = ambient + Lo;

    // A23 描边：拿 G-Buffer 的法线/位置在四个方向上看邻域，法线突变就当轮廓线压暗。
    // 只压有几何的像素，天空在上面的早退里已经出去了，所以轮廓不会糊到地平线上。
    if (extras.nprParams.z > 0.001)
    {
        const vec2 texel = vec2(extras.nprParams.w, extras.nprParams.w);
        float edge = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            const vec2 dir = (i == 0) ? vec2(texel.x, 0.0)
                           : (i == 1) ? vec2(-texel.x, 0.0)
                           : (i == 2) ? vec2(0.0, texel.y)
                                      : vec2(0.0, -texel.y);
            const vec4 nSample = texture(inNormal, inUV + dir);
            if (length(nSample.xyz) < 0.1) continue;   // 邻域是天空，不画内轮廓
            const float facing = dot(N, normalize(nSample.xyz));
            edge = max(edge, 1.0 - smoothstep(0.55, 0.85, facing));
        }
        color *= 1.0 - clamp(extras.nprParams.z, 0.0, 1.0) * edge;
    }

    // B：距离雾。只作用于有几何的法线像素；天空在下面提前返回，保持原样。
    // 雾色来自同一张环境图，所以远处地形、水面、玻璃会一起淡出到地平线。
    if (ubo.fogParams.w > 0.5) {
        float fogDistance = length(ubo.cameraPos.xyz - fragPosWorld);
        float fogAmount = 1.0 - exp(-ubo.fogParams.y * max(fogDistance - ubo.fogParams.x, 0.0));

        // A5：指数高度雾。视线从相机高度 h0 走到片元高度 h1，把 exp(-k*h)
        // 沿这段做解析积分，得到「相对海平面密度」的等效缩放；k = 0 时整段跳过，
        // 保证默认场景与旧画面逐字节一致。
        float heightFalloff = max(ubo.fogParams2.x, 0.0);
        if (heightFalloff > 0.0001) {
            float h0 = max(ubo.cameraPos.y - ubo.fogParams2.z, 0.0);
            float h1 = max(fragPosWorld.y - ubo.fogParams2.z, 0.0);
            float dh = h1 - h0;
            float profile = abs(dh) > 0.01
                ? (exp(-heightFalloff * h0) - exp(-heightFalloff * h1)) / (heightFalloff * dh)
                : exp(-heightFalloff * h0);
            fogAmount = 1.0 - pow(1.0 - clamp(fogAmount, 0.0, 1.0), clamp(profile, 0.0, 1.0));
        }

        // 决策 257：雾色同样按环境光缩放，否则夜间雾会亮成白天的地平线色。
        vec3 fogColour = SampleFogColor(V) * ubo.ambientLightColor.x;

        // A5：Henyey-Greenstein 相函数。g = 0 时整段跳过（旧画面）。
        // 光是「朝向太阳方向」的内散射更强：太阳侧雾发亮、背阳侧变暗。
        float anisoG = clamp(ubo.fogParams2.y, -0.95, 0.95);
        if (abs(anisoG) > 0.001) {
            vec3 toEye = normalize(-V);
            vec3 toSun = normalize(ubo.lightDirection.xyz);
            float cosTheta = clamp(dot(toEye, toSun), -1.0, 1.0);
            float g2 = anisoG * anisoG;
            float phase = (1.0 - g2) / pow(max(1.0 + g2 - 2.0 * anisoG * cosTheta, 1e-4), 1.5);
            phase = clamp(phase, 0.0, 4.0);
            // 环境雾色常常是黑的（showcase 没有天空），只乘相位看不出任何变化，
            // 所以相函数同时作用到「太阳方向的内散射光」上 —— 这才是相函数的意义。
            fogColour = fogColour * phase + ubo.lightColor.rgb * 0.02 * phase;
        }

        color = mix(color, fogColour, clamp(fogAmount, 0.0, 1.0));
    }

    // =====================================================================
    // D-2：这里只输出「线性 HDR 辐照度」，不再做曝光 / ACES 色调映射 / gamma。
    //
    // 原因：Bloom 是「对亮部做模糊再叠加」的后效，它必须作用在色调映射**之前**
    // 的线性 HDR 上 —— 一旦提前 clamp 到 [0,1]（ACES 的最后一步就是 clamp），
    // 高光源信息就永久丢失，Bloom 只能把已经归一化的白色再涂白一遍，
    // 得到的是"整体发灰"而不是"光溢出"。
    //
    // 曝光也一并挪到 PresentPass：曝光本质上是色调映射的输入缩放，
    // 放在这里会让 Bloom 的阈值随曝光联动，调曝光时辉光强度会跟着乱变。
    // =====================================================================
    // B1 Unlit：只输出 albedo，跳过所有直接光 / 间接光 / 雾 / 天光遮蔽。
    if (ubo.debugFlags.x > 0.5)
        outColor = vec4(albedo, 1.0);
    else
        outColor = vec4(color, 1.0);
}


