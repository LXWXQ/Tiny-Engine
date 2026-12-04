#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace tiny
{

// 决策 156（P7-1a）：距离场的第一块地基 —— 把三角形集合烤成一张有符号距离体积，
// 并提供三线性采样。这一步刻意只做「物体 → 距离」：GPU clipmap 与光照消费
// （P7-1b / P7-2）另行落地，先把「距离对不对」这件最容易出错的事用自检钉死。
//
// 实现路线（CPU，便于自检；GPU 版复用同一套判据）：
//   1. 体素化：按体素尺寸在三角形上取样，标记被表面穿过的体素（occupancy）。
//   2. 取符号：从体积边界对「未被占用」的体素做泛洪，泛不到的就是内部。
//   3. 距离：Felzenszwalb 可分离平方欧氏距离变换（x/y/z 三趟一维），再开方。
class DistanceField
{
public:
    static constexpr int32_t kDefaultResolution = 96;

    struct Stats
    {
        int32_t resolution = 0;
        int32_t occupiedVoxels = 0;
        int32_t interiorVoxels = 0;
        float voxelSize = 0.0f;
        double buildMilliseconds = 0.0;
    };

    explicit DistanceField(int32_t resolution = kDefaultResolution);

    // bounds 是场景包围盒；体积会在外侧留一圈 padding，保证表面附近有采样空间。
    bool build(const std::vector<glm::vec3>& triangleVertices, const glm::vec3& boundsMin,
               const glm::vec3& boundsMax, std::string& error, float maxDistance = 0.0f);

    // 世界坐标采样：返回带符号距离（内部为负），超出体积返回正的最大距离。
    float sample(const glm::vec3& worldPosition) const;
    glm::vec3 sampleGradient(const glm::vec3& worldPosition, float step = 0.0f) const;

    int32_t resolution() const { return resolution_; }
    float voxelSize() const { return voxelSize_; }
    const glm::vec3& origin() const { return origin_; }
    const glm::vec3& extent() const { return extent_; }
    const std::vector<float>& values() const { return distance_; }
    Stats stats() const { return stats_; }

    // 三个解析形状（球 / 盒 / 薄墙）+ 采样与梯度的一致性检查。
    static bool selfTest(std::string& report);

private:
    float valueAt(int32_t x, int32_t y, int32_t z) const;
    int32_t index(int32_t x, int32_t y, int32_t z) const
    {
        return (z * resolution_ + y) * resolution_ + x;
    }

    int32_t resolution_ = kDefaultResolution;
    float voxelSize_ = 1.0f;
    float maxDistance_ = 1.0f;
    glm::vec3 origin_{0.0f};
    glm::vec3 extent_{1.0f};
    std::vector<float> distance_;
    Stats stats_;
};

} // namespace tiny
