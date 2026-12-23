#pragma once

// ===========================================================================
// 场景级组件（Scene Components）
//
// 阴影、Bloom、SSAO、雾、水面、体积云这些“整个场景一份”的渲染功能，过去硬编码在
// EngineSettings 与 RenderSettingsPanel 里：用户只能看到一堆固定滑杆，
// 不能添加/移除，也无法在场景文件里保存“这套场景启用了哪些功能”。
//
// 这里把它们注册成普通的元数据组件，但 scope = Scene。Scene 持有一个不带
// Transform 的隐藏实体专门挂它们，因此：
//   - Inspector 的 + Add Component 菜单可以直接添加；
//   - 属性编辑、复制/粘贴、重置、撤销全部复用现有组件工作流；
//   - SceneSerializer 把它们写进场景文档，打开场景就恢复同一套功能。
//
// EngineSettings 仍是渲染器每帧读取的缓存。组件变化后 Scene 调
// syncSceneSettings() 把值写回去；组件缺失 = 功能关闭。
// ===========================================================================

#include "Core/FrameInfo.h"
#include "Scene/ComponentRegistry.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

namespace scene
{

// 环境：曝光、动态分辨率、方向光。它不控制某个 pass，而是所有 pass 的公共输入。
struct SceneEnvironmentComponent
{
    bool enabled = true;
    float exposure = 1.0f;
    float renderScale = 1.0f;
    glm::vec3 lightDirection{ -1.0f, -1.0f, 1.0f };
    glm::vec4 lightColor{ 1.0f, 1.0f, 1.0f, 1.0f };
    float lightIntensity = 1.0f;
};

// 三级联阴影。
struct SceneShadowsComponent
{
    bool enabled = true;
    float distance = 90.0f;
    float strength = 0.65f;
    // 0 = PCF，1 = PCSS。属性注册时用 Combo 暴露。
    int filterMode = 0;
};

struct SceneBloomComponent
{
    bool enabled = true;
    float threshold = 2.2f;
    float knee = 0.5f;
    float intensity = 0.12f;
};

struct SceneSsaoComponent
{
    bool enabled = true;
    float radius = 0.5f;
    float bias = 0.025f;
    int kernelSize = 16;
};

struct SceneSsrComponent
{
    bool enabled = true;
    float maxDistance = 200.0f;
};

struct SceneMotionBlurComponent
{
    bool enabled = true;
    float strength = 1.0f;
    float maxRadius = 0.035f;
};

struct SceneTaaComponent
{
    bool enabled = true;
    float blend = 0.9f;
    float jitterScale = 1.0f;
};

struct SceneWaterComponent
{
    bool enabled = true;
    float level = 2.0f;
    float waveStrength = 1.0f;
    float waveSpeed = 1.0f;
    bool planarReflection = true;
    // A22：水下与焦散。underwater 留 true 表示"按相机高度自动判定"，
    // 只有强制开/关时才需要改；bendScale/causticStrength 为 0 等于关掉该效果。
    bool underwater = true;
    float bendScale = 1.0f;
    float causticStrength = 0.6f;
};

struct SceneFogComponent
{
    bool enabled = true;
    float start = 80.0f;
    float density = 0.00045f;
    // A5：高度衰减（1/m，0 = 均匀雾）与 HG 各向异性 g（0 = 各向同性）。
    float heightFalloff = 0.0f;
    float anisotropy = 0.0f;
};

// F6-05：体积云。参数对应 CloudPass 的全屏 raymarch：
// coverage 控制云量，density 控制消光，baseHeight/thickness 定义云层高度带，
// speed 是风移速度，absorption/ambient 控制自阴影与天光，steps 是步进预算。
struct SceneCloudsComponent
{
    bool enabled = true;
    float coverage = 0.45f;
    float density = 0.9f;
    float baseHeight = 120.0f;
    float thickness = 90.0f;
    float speed = 4.0f;
    float absorption = 0.9f;
    float ambient = 0.35f;
    int steps = 48;
    glm::vec4 color{ 1.0f, 1.0f, 1.0f, 1.0f };
};

// F6-06：太阳盘与镜头光晕。方向/光色不在这里，跟随 scene.environment
// 的方向光；本组件只控制太阳自身的视觉强度和光晕风格。
struct SceneSunComponent
{
    bool enabled = true;
    float intensity = 12.0f;
    float angularRadius = 0.8f;
    float glow = 0.35f;
    float flareIntensity = 0.8f;
    int flareGhosts = 7;
    bool occlusion = true;
    glm::vec4 color{ 1.0f, 0.96f, 0.88f, 1.0f };
};

// A18：体积光 / 神光。屏幕空间径向采样（GodRayPass），只看 G-Buffer 深度，
// 因此与场景复杂度无关；cloudAttenuation 目前只记录、未参与计算（见 tech-debt）。
// 默认值与 r.godray.* 的注册默认值一致（r.render.noGodRays=false 时神光是开着的），
// 所以旧场景（没有本组件）的画面不变。
struct SceneGodRaysComponent
{
    bool enabled = true;
    float intensity = 0.6f;
    float density = 1.1f;
    float decay = 0.94f;
    float weight = 0.12f;
    float threshold = 1.0f;
    float maxDistance = 400.0f;
    int samples = 24;
    float falloff = 4.0f;
    float cloudAttenuation = 1.0f;
    glm::vec4 color{ 1.0f, 0.95f, 0.85f, 1.0f };
};

// F6-07：地形植被。程序化草簇 + 低模树，由 VegetationPass 写入 G-Buffer；
// 不依赖外部模型/贴图。草密度按平方米草簇数，树密度按每 1000 平方米树数。
struct SceneVegetationComponent
{
    bool enabled = true;
    float grassDensity = 0.8f;
    float grassDistance = 50.0f;
    float grassMaxDistance = 45.0f;       // 草最大渲染半径（0=跟随 grassDistance）
    float grassHeight = 0.55f;
    float treeDensity = 1.2f;
    float treeDistance = 120.0f;
    float treeBillboardDistance = 90.0f;  // 3D 树半径，之外改用广告牌（0=跟随 treeDistance）
    float treeHeight = 7.0f;
    float windStrength = 0.6f;
    int seed = 1337;
    glm::vec4 grassColor{ 0.24f, 0.36f, 0.10f, 1.0f };
    glm::vec4 treeColor{ 0.12f, 0.24f, 0.08f, 1.0f };
    glm::vec4 trunkColor{ 0.22f, 0.14f, 0.08f, 1.0f };
};

// A20 天气系统：雨/雪降水 + 湿地反射 + 闪电补光。一份场景只有一个天气组件，
// 因为「同一场景同时下雨又下雪」没有意义；切换 type 就是切天气。
struct SceneWeatherComponent
{
    bool enabled = true;
    // 0 = 雨（竖直细点，落得快），1 = 雪（大一点、慢、带横向摆动）。
    int type = 0;
    float intensity = 1.0f;      // 降水强度：粒子数量按它缩放，0 等于不下
    float windSpeed = 3.0f;      // 水平风速（米/秒），雨雪都会斜着飘
    float wetness = 0.6f;        // 湿地反射：地面粗糙度压低的比例
    float lightningRate = 0.2f;  // 每秒闪电次数（0 = 不闪）
    float lightningStrength = 1.0f;
    glm::vec4 rainColor{ 0.72f, 0.78f, 0.90f, 1.0f };
    glm::vec4 snowColor{ 1.0f, 1.0f, 1.0f, 1.0f };
};


// ---- 以下 10 组对应「以前只能靠 r.* CVar 开关/调参」的屏幕空间与大气效果。
// 默认值一律等于对应 CVar 的注册默认值：旧场景文件里没有这些条目时画面不变；
// 只有显式 --set / --no-xxx 过的 CVar 才会压过组件（见 cvar::Registry::get*Or）。
// 注意 enabled=false 只是「关掉这个效果」，与「组件缺失」在旧场景下等价。

// SSGI：屏幕空间全局光照（SsgiPass 的间接光近似）。
struct SceneSsgiComponent
{
    bool enabled = true;
    float strength = 0.6f;
    float radius = 0.6f;
};

// GTAO：屏幕空间遮蔽（SSAOPass 的高质量档位）。
struct SceneGtaoComponent
{
    bool enabled = true;
    int directions = 6;
    int steps = 6;
    float strength = 0.7f;
};

// 接触阴影（SSAOPass 的低开销遮蔽项）。
struct SceneContactComponent
{
    bool enabled = false;
    float radius = 0.5f;
    float strength = 1.0f;
};

// NPR 卡通渲染（LightingPass 的色阶与描边）。
struct SceneNprComponent
{
    bool enabled = false;
    int mode = 0;      // 0 = 关，1 = 色阶，2 = 色阶+描边
    int bands = 3;
    float outline = 0.0f;
};

// 调色（PresentPass 的 tonemap / 饱和 / 对比 / gamma / 白平衡）。
struct SceneGradeComponent
{
    bool enabled = true;
    int tonemap = 0;   // 0 = 默认，1 = ACES 等（与 r.grade.tonemap 一致）
    float saturation = 1.0f;
    float contrast = 1.0f;
    float gamma = 2.2f;
    bool whiteBalance = false;
    float temperature = 6500.0f;
    float tint = 0.0f;
};

// 镜头（暗角 / 色散 / 脏迹）。
struct SceneLensComponent
{
    bool enabled = true;
    float vignette = 0.0f;
    float chroma = 0.0f;
    float dirt = 0.0f;
};

// 景深。
struct SceneDofComponent
{
    bool enabled = false;
    float focusDistance = 12.0f;
    float aperture = 1.0f;
    float maxCoc = 12.0f;
};

// 屏幕空间扭曲（热浪 / 水波）。
struct SceneDistortComponent
{
    bool enabled = false;
    float centerX = 0.5f;
    float centerY = 0.5f;
    float radius = 0.25f;
    float falloff = 0.6f;
    float strength = 0.0f;
};

// 大气散射（LightingPass 的天空/地平线散射）。
struct SceneAtmosphereComponent
{
    bool enabled = false;
    float multiscatter = 1.0f;
    float sunScale = 1.0f;
};

// 天空球（几何选择与天空着色参数）。sphere=true 用程序化天空球管线，
// false 用 Models/sphere.obj 的天空盒管线（对应 r.sky.sphere）。
struct SceneSkyComponent
{
    bool enabled = true;
    bool sphere = true;
    float intensity = 1.0f;
    float rotation = 0.0f;      // 度
    float saturation = 1.0f;
    float halo = 0.5f;
    float haloExponent = 1.0f;
    float disk = 8.0f;
    float horizon = 1.0f;
};

// F6-08：场景散布岩石。RockPass 在地形上按 64 m 格确定性撒石（巨石 / 板岩 / 尖石），
// 贴图来自 ambientCG CC0 的 Rock058 / Rock030；纯程序化实例，不等于存档实体。
struct SceneRocksComponent
{
    bool enabled = true;
    float density = 1.0f;         // 每 1000 平方米岩石数
    float drawDistance = 320.0f;  // 可见距离（米）
    float minScale = 0.45f;       // 岩石半径（米）下限
    float maxScale = 2.4f;        // 岩石半径（米）上限
    int seed = 7919;
};

// F6-09：地形洼地水体（池塘 / 小湖）。PondPass 只在地形自然闭合洼地注水，
// 水色比海面更清、更绿、更静；不需要手工摆放。
struct ScenePondsComponent
{
    bool enabled = true;
    int count = 6;
    float minRadius = 14.0f;
    float maxRadius = 70.0f;
    float maxDepth = 5.0f;
    float rippleStrength = 1.0f;
    int seed = 7919;
    glm::vec4 shallowColor{ 0.30f, 0.52f, 0.45f, 1.0f };
    glm::vec4 deepColor{ 0.05f, 0.16f, 0.17f, 1.0f };
};

// 注册 26 个 Scene scope 组件。Scene 构造时调用一次。
void registerSceneComponents(ComponentRegistry& registry);

// 把当前挂载的场景组件写回渲染器缓存的 EngineSettings。
// 先重置成默认值，因此“组件被移除”会等价于“关闭该功能”，不会残留上一帧。
void syncSceneSettings(entt::registry& registry, entt::entity settingsEntity,
                       EngineSettings& settings);

// 从 engine.json 载入的 EngineSettings 初始化整套组件。
// 旧场景文件没有 sceneComponents 字段时也走这里：画面保持和旧版本一致。
void resetSceneComponentsFromSettings(entt::registry& registry, entt::entity settingsEntity,
                                      const EngineSettings& settings);

// 移除全部场景组件（v4 文件中 sceneComponents 为空数组时使用）。
void clearSceneComponents(entt::registry& registry, entt::entity settingsEntity);

} // namespace scene
