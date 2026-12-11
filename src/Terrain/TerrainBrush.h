#pragma once

#include "Terrain/TerrainHeightField.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>

namespace terrain
{

enum class TerrainBrushMode : uint32_t
{
    Raise = 0,
    Lower = 1,
    Smooth = 2,
    Flatten = 3,
    Paint = 4
};

inline const char* terrainBrushModeLabel(TerrainBrushMode mode)
{
    switch (mode)
    {
    case TerrainBrushMode::Raise: return "Raise";
    case TerrainBrushMode::Lower: return "Lower";
    case TerrainBrushMode::Smooth: return "Smooth";
    case TerrainBrushMode::Flatten: return "Flatten";
    case TerrainBrushMode::Paint: return "Paint";
    }
    return "Unknown";
}

// B17：强度曲线。weight 只跟到笔刷中心的归一化距离有关，所以单独一个纯函数，
// 自检和 UI 预览都能直接复用（不用建高度场）。
enum class TerrainBrushFalloff : uint32_t
{
    Smooth = 0,   // smoothstep：边缘柔和，默认
    Linear = 1,   // 线性衰减
    Sharp = 2,    // t^2：中心强、边缘干得快
    Constant = 3  // 整圈同权重，像盖章
};

inline const char* terrainBrushFalloffLabel(TerrainBrushFalloff falloff)
{
    switch (falloff)
    {
    case TerrainBrushFalloff::Smooth: return "Smooth";
    case TerrainBrushFalloff::Linear: return "Linear";
    case TerrainBrushFalloff::Sharp: return "Sharp";
    case TerrainBrushFalloff::Constant: return "Constant";
    }
    return "Unknown";
}

// normalizedDistance = distance / radius。返回 [0, 1]，半径外为 0。
float brushFalloffWeight(float normalizedDistance, TerrainBrushFalloff falloff);

struct TerrainBrushSettings
{
    // World-space brush center. Only XZ distance is used; the height comes from
    // the heightfield being edited.
    glm::vec3 center{ 0.0f };
    float radius = 4.0f;

    // Raise/Lower: world-space height delta at the brush center.
    // Smooth/Flatten: blend amount in [0, 1].
    float strength = 0.5f;

    // Paint：每次落笔叠加的材质权重（[0,1]），和 strength 相乘。
    float paintAmount = 1.0f;

    TerrainBrushMode mode = TerrainBrushMode::Raise;
    TerrainBrushFalloff falloff = TerrainBrushFalloff::Smooth;
};

struct TerrainBrushResult
{
    // 总改动量：高度被改或 paint 被改的格子数（Paint 模式也计入）。
    uint32_t modifiedVertices = 0;
    uint32_t paintedVertices = 0;
    float minValue = 0.0f;
    float maxValue = 0.0f;
};

// Applies a brush to an existing regular height grid. localToWorld is the
// terrain entity's current world transform; brush.center/radius are world-space.
// Heights remain normalized [0, 1] and minValue/maxValue are refreshed.
bool applyTerrainBrush(HeightField& heightField,
                       const glm::mat4& localToWorld,
                       const TerrainBrushSettings& brush,
                       TerrainBrushResult& outResult,
                       std::string& errorMessage);

} // namespace terrain
