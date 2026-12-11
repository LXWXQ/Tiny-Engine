#pragma once

#include "Terrain/TerrainConfig.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace terrain
{

// A regular height grid. heights stores normalized [0, 1] values; world Y is
// reconstructed as baseHeight + heightScale * h.
struct HeightField
{
    uint32_t width = 0;
    uint32_t height = 0;

    float sizeX = 0.0f;
    float sizeZ = 0.0f;
    double sampleOriginX = 0.0;
    double sampleOriginZ = 0.0;
    float baseHeight = 0.0f;
    float heightScale = 0.0f;

    std::vector<float> heights;

    // B17：绘材质掩码，与 heights 同尺寸、取值 [0,1]。空 = 这块地形没被画过。
    // 只有 CPU 顶点色通路会读它（GPU mesh compute 不读 paint 掩码）。
    std::vector<float> paint;

    bool hasPaint() const;

    // 按世界 XZ 双线性采样 paint 权重；没画过时返回 0。
    float paintSample(float worldX, float worldZ) const;

    float minValue = 0.0f;
    float maxValue = 0.0f;

    // Diagnostic provenance; not serialized and never affects sampling.
    bool generatedOnGpu = false;

    // Optional cooperative cancellation flag is polled once per row.
    bool build(const TerrainConfig& config, std::string& errorMessage,
               const std::atomic<bool>* cancelFlag = nullptr);

    // Clamped grid access. Shared by mesh normal generation and tests.
    float at(uint32_t x, uint32_t z) const;

    // Bilinear sample in world XZ. Returns normalized height [0, 1].
    float sample(float worldX, float worldZ) const;

    float worldHeightAt(float worldX, float worldZ) const
    {
        return baseHeight + heightScale * sample(worldX, worldZ);
    }

    // Recompute minValue/maxValue after an external producer (GPU readback)
    // fills heights directly.
    void refreshMinMax() { computeMinMax(); }

private:
    void computeMinMax();
};

} // namespace terrain