#include "Render/PostProcessVolume.h"

#include <algorithm>

namespace render
{

float volumeWeight(const PostProcessVolumeParams& volume, const glm::vec3& worldPoint)
{
    const glm::vec3 local = glm::vec3(volume.worldToLocal * glm::vec4(worldPoint, 1.0f));
    const glm::vec3 extents = glm::max(volume.halfExtents, glm::vec3(1e-4f));
    // 距最近面的距离：盒心为 extents，边界为 0，盒外为负。
    const glm::vec3 distance = extents - glm::abs(local);
    const float blend = std::max(volume.blendRadius, 1e-4f);
    float weight = 1.0f;
    for (int axis = 0; axis < 3; ++axis)
    {
        weight *= glm::clamp(distance[axis] / blend, 0.0f, 1.0f);
    }
    return weight;
}

PostProcessVolumeBlend blendVolumes(const std::vector<PostProcessVolumeParams>& volumes,
                                    const glm::vec3& worldPoint)
{
    PostProcessVolumeBlend blend;
    double totalWeight = 0.0;
    double bloom = 0.0;
    double exposure = 0.0;
    double fog = 0.0;
    const std::size_t count = std::min<std::size_t>(volumes.size(), kMaxPostProcessVolumes);
    for (std::size_t index = 0; index < count; ++index)
    {
        const PostProcessVolumeParams& volume = volumes[index];
        const float weight = volumeWeight(volume, worldPoint);
        if (weight <= 0.0f)
        {
            continue;
        }
        ++blend.activeCount;
        totalWeight += weight;
        bloom += weight * volume.bloomScale;
        exposure += weight * volume.exposureScale;
        fog += weight * volume.fogScale;
    }
    if (totalWeight <= 0.0)
    {
        return blend;
    }
    const double averageBloom = bloom / totalWeight;
    const double averageExposure = exposure / totalWeight;
    const double averageFog = fog / totalWeight;
    // 总权重夹到 1：多个盒子重叠时按覆盖程度过渡，不会叠成 2 倍效果。
    blend.weight = static_cast<float>(std::min(totalWeight, 1.0));
    const double w = blend.weight;
    blend.bloomScale = static_cast<float>(1.0 + (averageBloom - 1.0) * w);
    blend.exposureScale = static_cast<float>(1.0 + (averageExposure - 1.0) * w);
    blend.fogScale = static_cast<float>(1.0 + (averageFog - 1.0) * w);
    return blend;
}

} // namespace render
