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
struct SceneGodRaysComponent
{
    // 默认关闭：开启后整帧会被加亮，改变既有场景的画面。
    bool enabled = false;
    float intensity = 0.55f;
    float density = 0.90f;
    float decay = 0.92f;
    float weight = 0.06f;
    float threshold = 1.20f;
    float maxDistance = 400.0f;
    int samples = 24;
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
    float grassHeight = 0.55f;
    float treeDensity = 1.2f;
    float treeDistance = 120.0f;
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


// 注册 13 个 Scene scope 组件。Scene 构造时调用一次。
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
