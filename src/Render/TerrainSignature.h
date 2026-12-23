#pragma once

// 地形世界签名：一段与 VegetationPass 的 terrainSignature 同构的 64 位哈希。
// 任何影响"地形在世界空间中的高度"的输入（revision / generated / 世界矩阵）变化都会改签名，
// 用来驱动各 pass 的高度采样器缓存、按世界坐标缓存的分块/格失效。
#include "Scene/Components.h"

#include <cstdint>
#include <cstring>

#include <entt/entt.hpp>

namespace render
{

inline uint64_t terrainWorldSignature(const entt::registry& registry)
{
    uint64_t signature = 1469598103934665603ull;
    auto mix = [&signature](uint64_t value)
    {
        signature ^= value + 0x9e3779b97f4a7c15ull + (signature << 6) + (signature >> 2);
    };
    auto view = registry.view<TerrainComponent>();
    for (const entt::entity entity : view)
    {
        const TerrainComponent& terrain = view.get<TerrainComponent>(entity);
        mix(terrain.revision);
        mix(static_cast<uint64_t>(terrain.generated ? 1u : 0u));
        if (const WorldTransformComponent* world =
                registry.try_get<WorldTransformComponent>(entity))
        {
            const glm::mat4& matrix = world->matrix;
            for (int column = 0; column < 4; ++column)
            {
                for (int row = 0; row < 4; ++row)
                {
                    uint32_t bits = 0u;
                    const float value = matrix[column][row];
                    std::memcpy(&bits, &value, sizeof(bits));
                    mix(static_cast<uint64_t>(bits));
                }
            }
        }
    }
    return signature;
}

} // namespace render
