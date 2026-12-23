#pragma once

// 局部气候带（决策 257）：让地图的某一块区域拥有自己的天气 / 天空 / 光照 / 氛围 / 萤火虫，
// 相机走进去时按软边权重把预设混合到本帧 EngineSettings 上，走出来平滑回到场景基线。
//
// 与 PostProcessVolume 同一个思路（权重在盒内按「米」线性衰减），但覆盖的不是乘数，
// 而是一整组气候参数（降水类型/强度/闪电、天空亮度/饱和、云量、雾、太阳/环境光、调色 …）。
// 求值放 CPU 每帧一次：结果写回 scene->getSettings()，FrameInfo.settings 是它的引用，
// 所以光照 / 天空 / 云 / 雾 / 雨雪粒子 / 后处理全部自动跟随，不需要给每个 pass 加参数。

#include <glm/glm.hpp>

struct EngineSettings;
class Scene;

namespace render
{

// 同时生效的气候带上限（超出按实体遍历顺序截断）。
inline constexpr int kMaxClimateZones = 8;

// 内置预设（与 ClimateZoneComponent::preset 一一对应）。
enum class ClimatePreset : int
{
    StormNight = 1,      // B：雨夜 / 暴风雨 —— 暗蓝夜空、近全乌云、密雨、阵风、闪电、湿地
    WinterSnowLake = 2,  // 冬日雪湖 —— 苍白阴天低饱和、冷光、薄雾、飘雪、湖面平静
    SummerFirefly = 3,   // 夏夜萤火虫 —— 深蓝月夜、低雾、暖冷两群萤火虫
};

// 一份完整的气候目标值。只包含气候带会改写的字段；字段名与 EngineSettings 对应，
// 便于 blendEngineSettings 直接按权重插值。
struct ClimateState
{
    // ---- 天气（降水 / 闪电 / 湿地）----
    bool weatherEnabled = false;
    int weatherType = 0;                 // 0 雨 / 1 雪
    float weatherIntensity = 1.0f;
    float weatherWindSpeed = 3.0f;
    float weatherWetness = 0.0f;
    float weatherLightningRate = 0.0f;
    float weatherLightningStrength = 0.0f;
    glm::vec4 weatherRainColor{ 0.72f, 0.78f, 0.90f, 1.0f };
    glm::vec4 weatherSnowColor{ 1.0f, 1.0f, 1.0f, 1.0f };

    // ---- 太阳 / 月光 / 环境光 ----
    bool sunEnabled = false;
    float sunIntensity = 12.0f;
    float sunAngularRadius = 0.8f;
    float sunGlow = 0.35f;
    float sunFlareIntensity = 0.8f;
    glm::vec4 sunColor{ 1.0f, 0.96f, 0.88f, 1.0f };
    glm::vec4 lightDirection{ -1.0f, -1.0f, 1.0f, 0.0f }; // 光传播方向（y 为负）
    glm::vec4 lightColor{ 1.0f, 1.0f, 1.0f, 1.0f };       // rgb × w = 强度
    float exposure = 1.0f;
    float ambientScale = 1.0f; // IBL / 雾色的环境光缩放（夜间压暗）

    // ---- 天空 / 云 / 雾 ----
    float skyIntensity = 1.0f;
    float skySaturation = 1.0f;
    float skyHalo = 0.5f;
    float skyHaloExponent = 1.0f;
    float skyDisk = 8.0f;
    float skyHorizon = 1.0f;

    bool cloudEnabled = false;
    float cloudCoverage = 0.45f;
    float cloudDensity = 0.9f;
    float cloudAmbient = 0.35f;
    float cloudSpeed = 4.0f;
    glm::vec4 cloudColor{ 1.0f, 1.0f, 1.0f, 1.0f };

    bool fogEnabled = true;
    float fogStart = 80.0f;
    float fogDensity = 0.00045f;
    float fogHeightFalloff = 0.0f;
    float fogAnisotropy = 0.0f;

    bool godRaysEnabled = true;
    float godRaysIntensity = 0.6f;

    // ---- 后处理 ----
    float bloomThreshold = 2.2f;
    float bloomKnee = 0.5f;
    float bloomIntensity = 0.12f;
    float gradeSaturation = 1.0f;
    float gradeContrast = 1.0f;
    float gradeTemp = 6500.0f;
    float gradeTint = 0.0f;
    bool gradeWhiteBalance = false;
    float lensVignette = 0.0f;
    float lensChroma = 0.0f;

    // ---- 水 ----
    float pondsRippleStrength = 1.0f;

    // ---- 萤火虫（区域内）----
    int fireflyCount = 0;
    float fireflyRadius = 22.0f;
    glm::vec3 fireflyOffset{ 0.0f, 5.0f, 0.0f };
};

// 本帧气候带的求值结果（给渲染循环用：萤火虫参数 + 延后写回的天气）。
struct ClimateBlend
{
    int activeCount = 0;
    float weight = 0.0f; // 生效区域里最大的权重（0..1）
    int preset = 0;

    // 最强那个区域的天气目标；SceneWeatherComponent 每帧重读后再由 applyWeather 写回。
    ClimateState weather{};
    float weatherWeight = 0.0f;

    // 最强（且 weight >= 0.5）的萤火虫区域；没有则为 0。
    int fireflyCount = 0;
    float fireflyRadius = 22.0f;
    glm::vec3 fireflyCenter{ 0.0f };
    float fireflyWeight = 0.0f;
};

// 预设 → 气候目标值；未知 preset 返回默认 ClimateState。
ClimateState climatePresetState(int preset);
const char* climatePresetLabel(int preset);

// 把 state 按 weight(0..1) 从 settings 的当前值线性混合过去（含天气字段）。
void blendEngineSettings(EngineSettings& settings, const ClimateState& state, float weight);

// 把 settings 里「blendEngineSettings / applyWeather 会改写」的字段从 baseline 拷回。
// 气候带逐帧混合需要干净基线，但又不能整份重读场景组件（那会把 --no-taa / --no-ssao
// 等启动覆盖一起冲掉），所以只回滚气候带自己拥有的字段。
void restoreClimateBaseline(EngineSettings& settings, const EngineSettings& baseline);

// 只写回天气字段（降水 / 闪电 / 湿地）；在 SceneWeatherComponent 每帧重读之后调用，
// 否则组件重读会把气候带的天气覆盖回场景基线。
void applyWeather(EngineSettings& settings, const ClimateState& state, float weight);

// 遍历场景里启用的 ClimateZoneComponent，按相机世界位置求权重，把参数混合进 settings，
// 并返回本帧的萤火虫 / 天气摘要。
ClimateBlend evaluateClimateZones(Scene& scene, const glm::vec3& cameraPos, EngineSettings& settings);

} // namespace render
