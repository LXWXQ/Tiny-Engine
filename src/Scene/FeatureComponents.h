#pragma once

// ===========================================================================
// 内置效果组件
//
// 这些组件大多只改 Transform，不写渲染代码；世界变换、空间索引、可见性、
// 提交照旧工作。它们也是新组件的模板：组件 + 属性描述 + 可选系统 + 注册。
//
//   effects.spin     绕轴持续旋转
//   effects.orbit    沿水平圆环绕中心公转
//   effects.bob      沿轴上下浮动（保留手动位移）
//   effects.pulse    缩放脉冲（保留手动缩放）
//   effects.sway     绕轴来回摆动
//   effects.lookAt   朝向一个局部空间目标点
//   effects.follow   以固定速度靠近一个局部空间目标点
//   effects.particles 粒子发射器（唯一例外：粒子由 ParticlePass 前向绘制）
//   effects.fogVolume 可放置的局部体积雾（由 FogVolumePass 前向绘制）
//
// LookAt / Follow 的 target 是父空间坐标；实体没有父节点时就是世界坐标。
// ===========================================================================

#include "Scene/ComponentRegistry.h"
#include "Scene/SystemScheduler.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace scene
{

struct SpinComponent
{
    glm::vec3 axis{ 0.0f, 1.0f, 0.0f };
    float degreesPerSecond = 45.0f;
    bool enabled = true;
};

struct OrbitComponent
{
    glm::vec3 center{ 0.0f };
    float radius = 3.0f;
    float degreesPerSecond = 30.0f;
    // 当前相位（度）。它也是属性，用户可以在 Inspector 里设起始角度。
    float angle = 0.0f;
    bool enabled = true;
};

// 沿 axis 做正弦浮动。系统按“相对上一帧的偏移量”增量写 Transform，
// 所以用户手动移动物体后，浮动会从新位置继续，而不是被拉回旧基点。
struct BobComponent
{
    glm::vec3 axis{ 0.0f, 1.0f, 0.0f };
    float amplitude = 0.25f;
    float frequency = 1.0f;   // Hz
    float phase = 0.0f;       // deg
    bool enabled = true;

    // 运行期状态，不参与属性/序列化。
    float time = 0.0f;
    float lastOffset = 0.0f;
};

// 缩放脉冲。与 Bob 一样用增量比例，保留用户手动设置的缩放。
struct PulseComponent
{
    float amplitude = 0.15f;
    float frequency = 1.0f;   // Hz
    float phase = 0.0f;       // deg
    bool enabled = true;

    float time = 0.0f;
    float lastFactor = 1.0f;
};

// 绕 axis 来回摆动。与 Spin 的持续旋转不同，角度是正弦的。
struct SwayComponent
{
    glm::vec3 axis{ 0.0f, 0.0f, 1.0f };
    float amplitudeDegrees = 10.0f;
    float frequency = 1.0f;   // Hz
    float phase = 0.0f;       // deg
    bool enabled = true;

    float time = 0.0f;
    float lastAngle = 0.0f;
};

// 朝向 target。turnSpeed=0 表示瞬时对准；大于 0 时按度/秒插值。
// target / up 都是父空间；顶层实体即世界空间。
struct LookAtComponent
{
    glm::vec3 target{ 0.0f, 0.0f, -5.0f };
    glm::vec3 up{ 0.0f, 1.0f, 0.0f };
    float turnSpeed = 0.0f;   // deg/s, 0 = instant
    bool enabled = true;
};

// 以 speed 靠近 target，停在 stopDistance 外。
struct FollowComponent
{
    glm::vec3 target{ 0.0f };
    float speed = 3.0f;
    float stopDistance = 0.1f;
    bool enabled = true;
};

// 单个存活粒子。位置/速度是世界空间；age/lifetime 决定颜色、尺寸与淘汰。
// 这是运行期数据，不进入属性、不序列化，也不会随组件复制到别的实体。
struct Particle
{
    glm::vec3 position{ 0.0f };
    glm::vec3 velocity{ 0.0f };
    float age = 0.0f;
    float lifetime = 1.0f;
    float sizeScale = 1.0f;
};

// 全局粒子上限（所有发射器加起来）。ParticlePass 的实例缓冲同容量，
// 模拟侧先截断，避免画到一半才发现缓冲区装不下。
inline constexpr std::size_t kMaxParticlesTotal = 16384;

// 实体级粒子发射器：挂在有 Transform 的实体上，按世界空间位置连续发射。
//
// 方向/偏移在局部空间，系统用 WorldTransform 的旋转（含父节点）变换到世界。
// 没有 WorldTransform 时退回 Transform 的局部坐标，方便刚建实体就预览。
// enabled=false 只停止发射，已有粒子会继续走完寿命；移除组件则立即消失。
struct ParticleEmitterComponent
{
    bool enabled = true;

    // 发射
    float emissionRate = 40.0f;          // 个/秒
    int maxParticles = 512;              // 单个发射器上限
    glm::vec3 direction{ 0.0f, 1.0f, 0.0f };
    float spreadAngle = 25.0f;           // 锥形半角（度）
    glm::vec3 emissionOffset{ 0.0f };
    float emissionRadius = 0.1f;

    // 运动与外观
    float lifetime = 2.0f;               // 秒
    float lifetimeVariation = 0.3f;      // 0..1，相对寿命的随机浮动
    float initialSpeed = 2.0f;           // 米/秒
    float speedVariation = 0.5f;         // 0..1，相对速度的随机浮动
    glm::vec3 gravity{ 0.0f, -1.5f, 0.0f };
    float startSize = 0.15f;             // 世界空间直径
    float endSize = 0.02f;
    glm::vec4 startColor{ 1.0f, 0.55f, 0.15f, 1.0f };
    glm::vec4 endColor{ 1.0f, 0.10f, 0.02f, 0.0f };

    // 粒子 sprite。存相对 Resources/Texture/ 的路径（例如
    // "Particles/Kenney/fire_01.png"）；空字符串表示使用程序化圆形。
    // ParticlePass 在启动时预加载 Texture/Particles 下的贴图，新增文件需重启。
    std::string texture;

    // B15：颜色渐变与尺寸曲线。
    //
    // 为什么是「开关 + 固定 4 个标量/颜色」而不是 std::vector：
    // 组件属性走 ComponentRecord，而 PropertyValue 只认 bool/int/float/vec3/color/string；
    // 变长数组既进不了属性系统（Inspector 画不出来、撤销也记不到），
    // 也进不了 B21 的预设库与场景 JSON。固定 4 个停靠点足够表达
    // 「火→烟」「亮→灭」这类曲线，同时保证记录是定长的。
    bool useGradient = false;             // 勾上后忽略 startColor/endColor 的线性插值
    float gradientT0 = 0.0f;              // 停靠点时间（0..1，相邻按非递减夹取）
    float gradientT1 = 0.35f;
    float gradientT2 = 0.70f;
    float gradientT3 = 1.0f;
    glm::vec4 gradientColor0{ 1.0f, 0.55f, 0.15f, 1.00f };
    glm::vec4 gradientColor1{ 1.0f, 0.40f, 0.10f, 0.85f };
    glm::vec4 gradientColor2{ 1.0f, 0.22f, 0.05f, 0.45f };
    glm::vec4 gradientColor3{ 1.0f, 0.10f, 0.02f, 0.00f };

    bool useSizeCurve = false;            // 勾上后尺寸 = startSize * 曲线值（忽略 endSize）
    float sizeCurve0 = 1.00f;             // t = 0 处的尺寸系数
    float sizeCurve1 = 1.20f;             // t = 1/3
    float sizeCurve2 = 0.80f;             // t = 2/3
    float sizeCurve3 = 0.30f;             // t = 1

    // 运行期状态，不参与属性/序列化。
    std::vector<Particle> particles;
    float spawnAccumulator = 0.0f;
    uint32_t randomState = 0;
};

// 场景里可放置的局部体积雾（盒形）。
//
// 盒体由组件自己的 center / size / rotation 定义（局部空间），再乘实体
// WorldTransform。这样即使实体本身没有缩放（或组件挂在一个空实体上），
// 也能在 Inspector 里直接调位置和体积；实体 Transform 仍然可以整体移动/旋转。
// FogVolumePass 每帧把最多 8 个组件打包进 UBO，在 Lighting 之后做全屏
// raymarch。雾只影响渲染，不写深度、不进 G-Buffer，也不参与阴影/SSAO。
struct FogVolumeComponent
{
    bool enabled = true;

    // ---- 放置（局部空间；实体 Transform 之下）----
    glm::vec3 center{ 0.0f, 0.0f, 0.0f };   // 盒心相对实体原点的偏移
    glm::vec3 size{ 20.0f, 8.0f, 20.0f };   // 盒体全尺寸（米）
    glm::vec3 rotation{ 0.0f, 0.0f, 0.0f }; // 欧拉角（度），与 Transform 同一顺序

    // 消光系数（1/米）。20 米厚的雾在 density=0.02 时约 33% 不透。
    float density = 0.02f;
    glm::vec4 color{ 0.78f, 0.84f, 0.92f, 1.0f };

    // 从盒体中心向上的高度衰减（1/米）；0 表示整盒均匀。
    float heightFalloff = 0.08f;
    float noiseStrength = 0.55f;     // 0=均匀雾，1=强团块/丝缕
    float noiseScale = 0.08f;        // 噪声世界尺度（1/米）
    glm::vec3 wind{ 0.35f, 0.0f, 0.12f }; // 米/秒
    float edgeSoftness = 0.18f;      // 局部盒体边缘淡出宽度（0..0.5）
    float anisotropy = 0.55f;        // HG 相函数，越大越向前散射
    float ambient = 0.35f;           // 环境散射强度
    int steps = 12;                  // 每像素步数，1..32

    // T(center) * R(rotation) * S(size)。渲染与视口线框共用，避免两处算法漂移。
    glm::mat4 localMatrix() const;
};

// 后处理体积（A4）：盒内按软边权重乘 bloom / 曝光 / 雾三项。
//
// 与 FogVolumeComponent 同一个放置模型（center/size/rotation 在实体局部空间），
// 但它是「设置覆盖」而不是渲染体：求值在 CPU 每帧一次，见 Render/PostProcessVolume.h。
// 暗角暂不覆盖 —— 引擎当前没有暗角参数（决策 185）。
struct PostProcessVolumeComponent
{
    bool enabled = true;

    glm::vec3 center{ 0.0f, 0.0f, 0.0f };
    glm::vec3 size{ 16.0f, 8.0f, 16.0f };
    glm::vec3 rotation{ 0.0f, 0.0f, 0.0f };

    // 软边宽度（米）：相机进入盒子后，效果在这个距离内从 0 线性过渡到全量。
    float blendRadius = 0.5f;

    // 相对乘数：1 = 不变。例如 bloomScale=0.5 表示体积内 bloom 减半。
    float bloomScale = 1.0f;
    float exposureScale = 1.0f;
    float fogScale = 1.0f;

    // 只有位移与旋转，不带 size 缩放：权重按「米」算，不能落在归一化盒空间。
    glm::mat4 placementMatrix() const;
    // T * R * S(size)：需要归一化盒空间的路径用（与 FogVolumeComponent 同一约定）。
    glm::mat4 localMatrix() const;
};

// 局部气候带（决策 257）：地图中一块区域用它自己的天气 / 天空 / 光照 / 氛围 / 萤火虫。
//
// 与 PostProcessVolumeComponent 同一放置模型（center/size/rotation 在实体局部空间，
// 权重按「米」软边），但覆盖的是一整组气候目标值；求值见 Render/ClimateZone.h。
// preset 选预设（1 雨夜暴风雨 / 2 冬日雪湖 / 3 夏夜萤火虫），其余字段是可选覆盖，
// 负值 / 负数表示沿用预设。
struct ClimateZoneComponent
{
    bool enabled = true;

    glm::vec3 center{ 0.0f, 0.0f, 0.0f };
    glm::vec3 size{ 120.0f, 80.0f, 120.0f };
    glm::vec3 rotation{ 0.0f, 0.0f, 0.0f };

    // 软边宽度（米）：相机进入盒子后，气候参数在这个距离内从基线线性过渡到全量。
    float blendRadius = 22.0f;
    // 总权重 0..1（1 = 完全使用本区域的气候）。
    float weight = 1.0f;

    // 预设：1 = 雨夜 / 暴风雨，2 = 冬日雪湖，3 = 夏夜萤火虫。
    int preset = 1;

    // 覆盖（-1 = 沿用预设）：降水类型 0 雨 / 1 雪、降水强度、萤火虫数量与半径。
    int weatherType = -1;
    float weatherIntensity = -1.0f;
    int fireflyCount = -1;
    float fireflyRadius = -1.0f;
    glm::vec3 fireflyOffset{ 0.0f, 5.0f, 0.0f };

    glm::mat4 placementMatrix() const;
    glm::mat4 localMatrix() const;
};

// 灯光（A1）：把「场景里能摆灯」变成数据，而不是 48 个 CVar 里的压力场。
//
// 与萤火虫/压力场的区别：那是渲染侧的程序化光源，这里是**可作者化**的实体组件 ——
// 位置取实体 WorldTransform 的平移，所以父节点、动画、预制体全部免费跟随。
//
// type：0 = Point（当前唯一完整支持的路径）、1 = Spot、2 = Directional。
// Spot / Directional 只存参数，渲染侧暂按 Point 处理（GpuPointLight 现在是 32 字节，
// 方向锥要扩到 64 字节并同步 lighting.frag，见 scene-fx-editor-plan.md 的 A1 步骤）。
struct LightComponent
{
    bool enabled = true;
    int type = 0;
    glm::vec4 color{ 1.0f, 1.0f, 1.0f, 1.0f };
    float intensity = 6.0f;
    // 影响半径（米）。lighting.frag 里 0 会回退到 30，所以这里不许填 0。
    float radius = 8.0f;
    // 阴影开关。点光源阴影还没接（阴影只有方向光 + VSM），先留参数给面板。
    bool castShadow = false;
    float spotAngleDegrees = 45.0f;
    float spotSoftness = 0.35f;
};

// 粒子上限压力测试（M1-C3 前置测量）：在真实的 particleSystem 代码路径上
// 填满 kMaxParticlesTotal 个粒子，测量每帧积分成本，并单独测量发射成本。
// 只做测量不做断言（耗时随机器变化），返回 false 表示连基本不变量都不成立。
bool particleSystemBenchmark();

// 注册全部效果组件的元数据。重复调用是安全的：ComponentRegistry::add
// 会拒绝同 id 的第二个描述。
// 盒投影贴花（A7）。
//
// 盒体由组件自己的 center / size / rotation 定义（实体局部空间），再乘实体
// WorldTransform。渲染时 DecalPass 不画几何：每个贴花画一遍全屏三角形，
// 用 G-Buffer 里的世界坐标做盒体裁剪，只有落在盒内的表面像素才被着色。
// 因此贴花不可能和目标表面共面，天然没有 Z-fighting（也不写深度、不做深度测试）。
struct DecalComponent
{
    bool enabled = true;

    // ---- 放置（局部空间；实体 Transform 之下）----
    glm::vec3 center{ 0.0f, 0.0f, 0.0f };    // 盒心相对实体原点的偏移
    glm::vec3 size{ 4.0f, 4.0f, 4.0f };      // 盒体全尺寸（米）
    glm::vec3 rotation{ 0.0f, 0.0f, 0.0f };  // 欧拉角（度），与 Transform 同一顺序

    glm::vec4 color{ 0.85f, 0.22f, 0.16f, 1.0f };
    float opacity = 0.85f;    // 最大不透明度
    float softness = 0.30f;   // 边缘淡出宽度（归一化局部坐标，0..0.95）

    // T(center) * R(rotation) * S(size)，与体积雾同一套放置模型。
    glm::mat4 localMatrix() const;
};

void registerFeatureComponents(ComponentRegistry& registry);

// 注册 effects.* 系统到 Simulation 阶段。
void registerFeatureSystems(SystemScheduler& scheduler);


// ===========================================================================
// B18：反射探头（阶段 1：放置 + 参数）
//
// 探头是「位置 + 半径 + 强度」的纯标记组件：实体本身不绘制，由 ProbePanel 管理。
// 捕获（阶段 2，把探头周围烘成立方体贴图存进资产）与光照混合（阶段 3，按
// radius 做距离权重）都还没接 —— 现在改参数不会改变画面，面板顶部会明说。
// ===========================================================================
struct ReflectionProbeComponent
{
    bool enabled = true;
    // 影响半径（米）：阶段 3 用「相机到探头距离 / radius」做混合权重。
    float radius = 8.0f;
    // 反射强度倍数：1 = 与全局 IBL 等强。
    float intensity = 1.0f;
};

} // namespace scene
