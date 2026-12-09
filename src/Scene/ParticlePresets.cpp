#include "Scene/ParticlePresets.h"

#include "Core/AssetPath.h"

#include <json.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace
{

std::array<ParticlePreset, kParticlePresetCount> g_presets = {
    ParticlePreset{ "rain", "Rain", glm::vec4(1.0f), 0.045f, 16.0f, 0.05f, 1.7f,
                    18.0f, 4.0f, 14.0f, 0.11f, 0.30f, 0.0f, 0.06f, 0.12f, 3, 1800 },
    ParticlePreset{ "snow", "Snow", glm::vec4(1.0f), 0.09f, 3.2f, 0.45f, 1.7f,
                    18.0f, 4.0f, 14.0f, 0.0f, 0.50f, 0.0f, 0.06f, 0.12f, 1, 1200 },
    ParticlePreset{ "embers", "Embers", glm::vec4(1.0f, 0.55f, 0.18f, 1.0f), 0.035f, -1.4f, 0.25f, 2.6f,
                    14.0f, 2.0f, 8.0f, 0.0f, 0.85f, 0.55f, 0.06f, 0.12f, 1, 700 },
    ParticlePreset{ "smoke", "Smoke", glm::vec4(0.45f, 0.45f, 0.47f, 1.0f), 0.55f, -0.5f, 0.6f, 0.8f,
                    20.0f, 1.5f, 7.0f, 0.0f, 0.14f, 0.0f, 0.06f, 0.12f, 1, 500 },
};

bool g_loaded = false;

int indexOfId(const std::string& id)
{
    for (int i = 0; i < kParticlePresetCount; ++i)
    {
        if (g_presets[static_cast<size_t>(i)].id == id)
        {
            return i;
        }
    }
    return -1;
}

float readFloat(const nlohmann::json& root, const char* key, float fallback)
{
    return root.contains(key) && root[key].is_number()
        ? root[key].get<float>()
        : fallback;
}

int readInt(const nlohmann::json& root, const char* key, int fallback)
{
    return root.contains(key) && root[key].is_number()
        ? static_cast<int>(root[key].get<double>())
        : fallback;
}

} // namespace

const char* particlePresetId(int index)
{
    if (index < 0 || index >= kParticlePresetCount)
    {
        index = 0;
    }
    return g_presets[static_cast<size_t>(index)].id.c_str();
}

const ParticlePreset& particlePreset(int index)
{
    std::string ignored;
    loadParticlePresets(ignored);
    if (index < 0 || index >= kParticlePresetCount)
    {
        index = 0;
    }
    return g_presets[static_cast<size_t>(index)];
}

int particlePresetIndexForWeatherType(int weatherType)
{
    return weatherType == 1 ? 1 : 0;
}

bool loadParticlePresets(std::string& error, bool force)
{
    error.clear();
    if (g_loaded && !force)
    {
        return true;
    }
    g_loaded = true;

    // 打包后 config/ 可能与 exe 不同级，assetpath::resolve 会按 exe 位置回溯。
    const std::string root = tiny::assetpath::resolve("config/presets/particles");
    std::error_code code;
    if (!std::filesystem::exists(root, code))
    {
        return true; // 没有 json 就是全用内置值，不算错
    }

    for (const auto& entry : std::filesystem::directory_iterator(root, code))
    {
        if (code)
        {
            error = "cannot scan " + root + ": " + code.message();
            return false;
        }
        if (!entry.is_regular_file() || entry.path().extension() != ".json")
        {
            continue;
        }

        const int index = indexOfId(entry.path().stem().string());
        if (index < 0)
        {
            continue; // 认不出的文件名直接跳过，不阻塞整套预设
        }

        std::ifstream stream(entry.path(), std::ios::binary);
        if (!stream)
        {
            continue;
        }
        std::stringstream buffer;
        buffer << stream.rdbuf();

        try
        {
            const nlohmann::json rootJson = nlohmann::json::parse(buffer.str());
            ParticlePreset& preset = g_presets[static_cast<size_t>(index)];
            if (rootJson.contains("label") && rootJson["label"].is_string())
            {
                preset.label = rootJson["label"].get<std::string>();
            }
            if (rootJson.contains("color") && rootJson["color"].is_array() && rootJson["color"].size() >= 3)
            {
                preset.color = glm::vec4(rootJson["color"][0].get<float>(), rootJson["color"][1].get<float>(),
                                         rootJson["color"][2].get<float>(),
                                         rootJson["color"].size() >= 4 ? rootJson["color"][3].get<float>() : 1.0f);
            }
            preset.size = readFloat(rootJson, "size", preset.size);
            preset.fallSpeed = readFloat(rootJson, "fallSpeed", preset.fallSpeed);
            preset.sway = readFloat(rootJson, "sway", preset.sway);
            preset.swaySpeed = readFloat(rootJson, "swaySpeed", preset.swaySpeed);
            preset.span = readFloat(rootJson, "span", preset.span);
            preset.radiusMin = readFloat(rootJson, "radiusMin", preset.radiusMin);
            preset.radiusMax = readFloat(rootJson, "radiusMax", preset.radiusMax);
            preset.segmentStep = readFloat(rootJson, "segmentStep", preset.segmentStep);
            preset.alpha = readFloat(rootJson, "alpha", preset.alpha);
            preset.flicker = readFloat(rootJson, "flicker", preset.flicker);
            preset.spinSpeed = readFloat(rootJson, "spinSpeed", preset.spinSpeed);
            preset.windFactor = readFloat(rootJson, "windFactor", preset.windFactor);
            preset.segments = std::clamp(readInt(rootJson, "segments", preset.segments), 1, 8);
            preset.count = std::clamp(readInt(rootJson, "count", preset.count), 0, 16384);
        }
        catch (const std::exception& parse_error)
        {
            // 单个坏文件只影响它自己那一套，其余预设照常
            error = entry.path().string() + ": " + parse_error.what();
        }
    }
    return error.empty();
}