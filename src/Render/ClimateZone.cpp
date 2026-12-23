#include "Render/ClimateZone.h"

#include <algorithm>
#include <cmath>

#include "Core/FrameInfo.h"
#include "Scene/Components.h"
#include "Scene/FeatureComponents.h"
#include "Scene/Scene.h"

namespace render
{

namespace
{
float lerp(float a, float b, float t) { return a + (b - a) * t; }
glm::vec4 lerp(const glm::vec4& a, const glm::vec4& b, float t) { return a + (b - a) * t; }
bool pick(bool a, bool b, float t) { return t > 0.5f ? b : a; }
}

const char* climatePresetLabel(int preset)
{
    switch (preset)
    {
    case static_cast<int>(ClimatePreset::StormNight): return "雨夜暴风雨";
    case static_cast<int>(ClimatePreset::WinterSnowLake): return "冬日雪湖";
    case static_cast<int>(ClimatePreset::SummerFirefly): return "夏夜萤火虫";
    default: return "自定义";
    }
}

ClimateState climatePresetState(int preset)
{
    ClimateState s;
    switch (preset)
    {
    case static_cast<int>(ClimatePreset::StormNight):
    {
        // B：雨夜 / 暴风雨。天光几乎全灭（ambientScale 压暗 IBL 与雾色），靠闪电补光。
        s.weatherEnabled = true;
        s.weatherType = 0; // 雨
        s.weatherIntensity = 1.05f;
        s.weatherWindSpeed = 14.0f;
        s.weatherWetness = 1.0f;
        s.weatherLightningRate = 0.42f;
        s.weatherLightningStrength = 1.0f;
        s.weatherRainColor = glm::vec4(0.60f, 0.70f, 0.92f, 1.0f);

        s.sunEnabled = false;
        s.sunIntensity = 0.0f;
        s.sunGlow = 0.0f;
        s.sunFlareIntensity = 0.0f;
        s.sunColor = glm::vec4(0.55f, 0.65f, 0.95f, 1.0f);
        s.lightDirection = glm::vec4(-0.32f, -0.84f, 0.42f, 0.0f);
        s.lightColor = glm::vec4(0.42f, 0.54f, 0.92f, 0.35f);
        s.exposure = 1.45f;
        s.ambientScale = 0.16f;

        s.skyIntensity = 0.085f;
        s.skySaturation = 0.55f;
        s.skyHalo = 0.0f;
        s.skyHaloExponent = 1.0f;
        s.skyDisk = 0.0f;
        s.skyHorizon = 0.70f;

        s.cloudEnabled = true;
        s.cloudCoverage = 1.0f;
        s.cloudDensity = 2.0f;
        s.cloudAmbient = 0.13f;
        s.cloudSpeed = 58.0f;
        s.cloudColor = glm::vec4(0.20f, 0.24f, 0.36f, 1.0f);

        s.fogEnabled = true;
        s.fogStart = 18.0f;
        s.fogDensity = 0.0055f;
        s.fogHeightFalloff = 0.22f;
        s.fogAnisotropy = 0.45f;

        s.godRaysEnabled = false;
        s.godRaysIntensity = 0.0f;

        s.bloomThreshold = 1.5f;
        s.bloomKnee = 0.5f;
        s.bloomIntensity = 0.24f;

        s.gradeSaturation = 0.86f;
        s.gradeContrast = 1.20f;
        s.gradeTemp = 4300.0f;
        s.gradeTint = -0.02f;
        s.gradeWhiteBalance = true;

        s.lensVignette = 0.42f;
        s.lensChroma = 0.010f;

        s.pondsRippleStrength = 2.4f;
        s.fireflyCount = 0;
        break;
    }
    case static_cast<int>(ClimatePreset::WinterSnowLake):
    {
        // 冬日雪湖：苍白阴天、冷光、低饱和、薄雾、飘雪；湖面因低温风小而平静。
        s.weatherEnabled = true;
        s.weatherType = 1; // 雪
        s.weatherIntensity = 1.0f;
        s.weatherWindSpeed = 2.4f;
        s.weatherWetness = 0.0f;
        s.weatherLightningRate = 0.0f;
        s.weatherLightningStrength = 0.0f;
        s.weatherSnowColor = glm::vec4(0.96f, 0.98f, 1.0f, 1.0f);

        s.sunEnabled = false;
        s.sunIntensity = 0.0f;
        s.sunGlow = 0.0f;
        s.sunFlareIntensity = 0.0f;
        s.lightDirection = glm::vec4(-0.48f, -0.66f, 0.56f, 0.0f);
        s.lightColor = glm::vec4(0.92f, 0.95f, 1.0f, 0.95f);
        s.exposure = 1.02f;
        s.ambientScale = 1.05f;

        s.skyIntensity = 0.88f;
        s.skySaturation = 0.30f;
        s.skyHalo = 0.25f;
        s.skyHaloExponent = 1.5f;
        s.skyDisk = 1.6f;
        s.skyHorizon = 1.35f;

        s.cloudEnabled = true;
        s.cloudCoverage = 0.82f;
        s.cloudDensity = 1.15f;
        s.cloudAmbient = 0.58f;
        s.cloudSpeed = 9.0f;
        s.cloudColor = glm::vec4(0.86f, 0.89f, 0.94f, 1.0f);

        s.fogEnabled = true;
        s.fogStart = 60.0f;
        s.fogDensity = 0.0011f;
        s.fogHeightFalloff = 0.35f;
        s.fogAnisotropy = 0.25f;

        s.godRaysEnabled = false;
        s.godRaysIntensity = 0.0f;

        s.bloomThreshold = 2.0f;
        s.bloomKnee = 0.5f;
        s.bloomIntensity = 0.15f;

        s.gradeSaturation = 0.88f;
        s.gradeContrast = 1.05f;
        s.gradeTemp = 7100.0f;
        s.gradeTint = -0.01f;
        s.gradeWhiteBalance = true;

        s.lensVignette = 0.16f;
        s.lensChroma = 0.003f;

        s.pondsRippleStrength = 0.40f;
        s.fireflyCount = 0;
        break;
    }
    case static_cast<int>(ClimatePreset::SummerFirefly):
    {
        // 夏夜萤火虫：深蓝月夜、低雾、低云、萤火虫群（暖黄为主，少量青绿）。
        s.weatherEnabled = false;
        s.weatherType = 0;
        s.weatherIntensity = 0.0f;
        s.weatherWindSpeed = 1.2f;
        s.weatherWetness = 0.0f;
        s.weatherLightningRate = 0.0f;
        s.weatherLightningStrength = 0.0f;

        // 用低强度冷色「太阳」当作月亮：天球在 skyDisk.x 处画一枚冷白月盘，亮度被 disk 截断不会过曝。
        s.sunEnabled = true;
        s.sunIntensity = 0.55f;
        s.sunAngularRadius = 2.4f;
        s.sunGlow = 0.55f;
        s.sunFlareIntensity = 0.22f;
        s.sunColor = glm::vec4(0.80f, 0.88f, 1.0f, 1.0f);
        s.lightDirection = glm::vec4(-0.36f, -0.80f, 0.48f, 0.0f);
        s.lightColor = glm::vec4(0.62f, 0.72f, 1.0f, 0.30f);
        s.exposure = 1.55f;
        s.ambientScale = 0.085f;

        s.skyIntensity = 0.075f;
        s.skySaturation = 1.15f;
        s.skyHalo = 0.70f;
        s.skyHaloExponent = 1.0f;
        s.skyDisk = 2.4f;
        s.skyHorizon = 1.10f;

        s.cloudEnabled = true;
        s.cloudCoverage = 0.22f;
        s.cloudDensity = 0.55f;
        s.cloudAmbient = 0.035f;
        s.cloudSpeed = 6.0f;
        s.cloudColor = glm::vec4(0.42f, 0.50f, 0.72f, 1.0f);

        s.fogEnabled = true;
        s.fogStart = 55.0f;
        s.fogDensity = 0.0010f;
        s.fogHeightFalloff = 0.30f;
        s.fogAnisotropy = 0.30f;

        s.godRaysEnabled = false;
        s.godRaysIntensity = 0.0f;

        s.bloomThreshold = 1.25f;
        s.bloomKnee = 0.5f;
        s.bloomIntensity = 0.30f;

        s.gradeSaturation = 1.10f;
        s.gradeContrast = 1.06f;
        s.gradeTemp = 5200.0f;
        s.gradeTint = 0.02f;
        s.gradeWhiteBalance = true;

        s.lensVignette = 0.30f;
        s.lensChroma = 0.006f;

        s.pondsRippleStrength = 0.8f;
        s.fireflyCount = 115;
        s.fireflyRadius = 26.0f;
        s.fireflyOffset = glm::vec3(0.0f, 4.5f, 0.0f);
        break;
    }
    default:
        break;
    }
    return s;
}

void applyWeather(EngineSettings& settings, const ClimateState& w, float weight)
{
    const float t = glm::clamp(weight, 0.0f, 1.0f);
    if (t <= 0.0f)
        return;
    // 天气由气候带接管：即使预设是「无降水」，也要把基线场景的降水压掉。
    settings.weatherEnabled = w.weatherEnabled && t > 0.02f;
    if (!settings.weatherEnabled)
        return;
    settings.weatherType = w.weatherType;
    settings.weatherIntensity = w.weatherIntensity * t;
    settings.weatherWindSpeed = lerp(settings.weatherWindSpeed, w.weatherWindSpeed, t);
    settings.weatherWetness = lerp(settings.weatherWetness, w.weatherWetness, t);
    settings.weatherLightningRate = w.weatherLightningRate;
    settings.weatherLightningStrength = w.weatherLightningStrength * t;
    settings.weatherRainColor = w.weatherRainColor;
    settings.weatherSnowColor = w.weatherSnowColor;
}

void restoreClimateBaseline(EngineSettings& s, const EngineSettings& b)
{
    // 与 blendEngineSettings / applyWeather 写入的字段严格一一对应；新增气候字段时两处一起改。
    s.directionalLightDir = b.directionalLightDir;
    s.directionalLightColor = b.directionalLightColor;
    s.exposure = b.exposure;
    s.ambientScale = b.ambientScale;

    s.sunEnabled = b.sunEnabled;
    s.sunIntensity = b.sunIntensity;
    s.sunAngularRadius = b.sunAngularRadius;
    s.sunGlow = b.sunGlow;
    s.sunFlareIntensity = b.sunFlareIntensity;
    s.sunColor = b.sunColor;

    s.skyIntensity = b.skyIntensity;
    s.skySaturation = b.skySaturation;
    s.skyHalo = b.skyHalo;
    s.skyHaloExponent = b.skyHaloExponent;
    s.skyDisk = b.skyDisk;
    s.skyHorizon = b.skyHorizon;

    s.cloudEnabled = b.cloudEnabled;
    s.cloudCoverage = b.cloudCoverage;
    s.cloudDensity = b.cloudDensity;
    s.cloudAmbient = b.cloudAmbient;
    s.cloudSpeed = b.cloudSpeed;
    s.cloudColor = b.cloudColor;

    s.fogEnabled = b.fogEnabled;
    s.fogStart = b.fogStart;
    s.fogDensity = b.fogDensity;
    s.fogHeightFalloff = b.fogHeightFalloff;
    s.fogAnisotropy = b.fogAnisotropy;

    s.godRaysEnabled = b.godRaysEnabled;
    s.godRaysIntensity = b.godRaysIntensity;

    s.bloomThreshold = b.bloomThreshold;
    s.bloomKnee = b.bloomKnee;
    s.bloomIntensity = b.bloomIntensity;

    s.gradeSaturation = b.gradeSaturation;
    s.gradeContrast = b.gradeContrast;
    s.gradeTemp = b.gradeTemp;
    s.gradeTint = b.gradeTint;
    s.gradeWhiteBalance = b.gradeWhiteBalance;

    s.lensVignette = b.lensVignette;
    s.lensChroma = b.lensChroma;

    s.pondsRippleStrength = b.pondsRippleStrength;

    s.weatherEnabled = b.weatherEnabled;
    s.weatherType = b.weatherType;
    s.weatherIntensity = b.weatherIntensity;
    s.weatherWindSpeed = b.weatherWindSpeed;
    s.weatherWetness = b.weatherWetness;
    s.weatherLightningRate = b.weatherLightningRate;
    s.weatherLightningStrength = b.weatherLightningStrength;
    s.weatherRainColor = b.weatherRainColor;
    s.weatherSnowColor = b.weatherSnowColor;
}

void blendEngineSettings(EngineSettings& settings, const ClimateState& s, float weight)
{
    const float t = glm::clamp(weight, 0.0f, 1.0f);
    if (t <= 0.0f)
        return;

    const glm::vec4 dir = lerp(settings.directionalLightDir, s.lightDirection, t);
    settings.directionalLightDir = glm::length(glm::vec3(dir)) > 1e-4f
        ? glm::vec4(glm::normalize(glm::vec3(dir)), 0.0f)
        : s.lightDirection;
    settings.directionalLightColor = lerp(settings.directionalLightColor, s.lightColor, t);
    settings.exposure = lerp(settings.exposure, s.exposure, t);
    settings.ambientScale = lerp(settings.ambientScale, s.ambientScale, t);

    settings.sunEnabled = pick(settings.sunEnabled, s.sunEnabled, t);
    settings.sunIntensity = lerp(settings.sunIntensity, s.sunIntensity, t);
    settings.sunAngularRadius = lerp(settings.sunAngularRadius, s.sunAngularRadius, t);
    settings.sunGlow = lerp(settings.sunGlow, s.sunGlow, t);
    settings.sunFlareIntensity = lerp(settings.sunFlareIntensity, s.sunFlareIntensity, t);
    settings.sunColor = lerp(settings.sunColor, s.sunColor, t);

    settings.skyIntensity = lerp(settings.skyIntensity, s.skyIntensity, t);
    settings.skySaturation = lerp(settings.skySaturation, s.skySaturation, t);
    settings.skyHalo = lerp(settings.skyHalo, s.skyHalo, t);
    settings.skyHaloExponent = lerp(settings.skyHaloExponent, s.skyHaloExponent, t);
    settings.skyDisk = lerp(settings.skyDisk, s.skyDisk, t);
    settings.skyHorizon = lerp(settings.skyHorizon, s.skyHorizon, t);

    settings.cloudEnabled = pick(settings.cloudEnabled, s.cloudEnabled, t);
    settings.cloudCoverage = lerp(settings.cloudCoverage, s.cloudCoverage, t);
    settings.cloudDensity = lerp(settings.cloudDensity, s.cloudDensity, t);
    settings.cloudAmbient = lerp(settings.cloudAmbient, s.cloudAmbient, t);
    settings.cloudSpeed = lerp(settings.cloudSpeed, s.cloudSpeed, t);
    settings.cloudColor = lerp(settings.cloudColor, s.cloudColor, t);

    settings.fogEnabled = pick(settings.fogEnabled, s.fogEnabled, t);
    settings.fogStart = lerp(settings.fogStart, s.fogStart, t);
    settings.fogDensity = lerp(settings.fogDensity, s.fogDensity, t);
    settings.fogHeightFalloff = lerp(settings.fogHeightFalloff, s.fogHeightFalloff, t);
    settings.fogAnisotropy = lerp(settings.fogAnisotropy, s.fogAnisotropy, t);

    settings.godRaysEnabled = pick(settings.godRaysEnabled, s.godRaysEnabled, t);
    settings.godRaysIntensity = lerp(settings.godRaysIntensity, s.godRaysIntensity, t);

    settings.bloomThreshold = lerp(settings.bloomThreshold, s.bloomThreshold, t);
    settings.bloomKnee = lerp(settings.bloomKnee, s.bloomKnee, t);
    settings.bloomIntensity = lerp(settings.bloomIntensity, s.bloomIntensity, t);

    settings.gradeSaturation = lerp(settings.gradeSaturation, s.gradeSaturation, t);
    settings.gradeContrast = lerp(settings.gradeContrast, s.gradeContrast, t);
    settings.gradeTemp = lerp(settings.gradeTemp, s.gradeTemp, t);
    settings.gradeTint = lerp(settings.gradeTint, s.gradeTint, t);
    settings.gradeWhiteBalance = pick(settings.gradeWhiteBalance, s.gradeWhiteBalance, t);

    settings.lensVignette = lerp(settings.lensVignette, s.lensVignette, t);
    settings.lensChroma = lerp(settings.lensChroma, s.lensChroma, t);

    settings.pondsRippleStrength = lerp(settings.pondsRippleStrength, s.pondsRippleStrength, t);

    applyWeather(settings, s, t);
}

ClimateBlend evaluateClimateZones(Scene& scene, const glm::vec3& cameraPos, EngineSettings& settings)
{
    ClimateBlend blend;
    auto view = scene.getRegistry().view<scene::ClimateZoneComponent, WorldTransformComponent>();
    int visited = 0;
    for (auto entity : view)
    {
        if (visited >= kMaxClimateZones)
            break;
        const auto& zone = view.get<scene::ClimateZoneComponent>(entity);
        if (!zone.enabled)
            continue;
        ++visited;

        const glm::mat4 world = view.get<WorldTransformComponent>(entity).matrix * zone.placementMatrix();
        const glm::vec3 local = glm::vec3(glm::inverse(world) * glm::vec4(cameraPos, 1.0f));
        const glm::vec3 extents = glm::max(zone.size * 0.5f, glm::vec3(1e-4f));
        // 距最近盒面的距离：盒心为 extents，盒面为 0，盒外为负 —— 与 PostProcessVolume 同一套软边。
        const glm::vec3 distance = extents - glm::abs(local);
        const float edge = std::max(zone.blendRadius, 1e-4f);
        float weight = 1.0f;
        for (int axis = 0; axis < 3; ++axis)
            weight *= glm::clamp(distance[axis] / edge, 0.0f, 1.0f);
        weight *= glm::clamp(zone.weight, 0.0f, 1.0f);
        if (weight <= 0.0f)
            continue;

        ++blend.activeCount;
        blend.weight = std::max(blend.weight, weight);

        ClimateState state = climatePresetState(zone.preset);
        if (zone.weatherType >= 0)
            state.weatherType = zone.weatherType;
        if (zone.weatherIntensity >= 0.0f)
            state.weatherIntensity = zone.weatherIntensity;
        if (zone.fireflyCount >= 0)
            state.fireflyCount = zone.fireflyCount;
        if (zone.fireflyRadius >= 0.0f)
            state.fireflyRadius = zone.fireflyRadius;
        state.fireflyOffset = zone.fireflyOffset;

        blendEngineSettings(settings, state, weight);

        if (weight >= blend.weatherWeight)
        {
            blend.weather = state;
            blend.weatherWeight = weight;
            blend.preset = zone.preset;
        }

        if (state.fireflyCount > 0 && weight >= 0.5f && weight >= blend.fireflyWeight)
        {
            blend.fireflyCount = state.fireflyCount;
            blend.fireflyRadius = std::max(state.fireflyRadius, 1.0f);
            blend.fireflyCenter = glm::vec3(world[3]) + state.fireflyOffset;
            blend.fireflyWeight = weight;
        }
    }
    return blend;
}

} // namespace render
