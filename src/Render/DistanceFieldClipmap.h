#pragma once

#include "Render/DistanceFieldGpu.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace tiny
{

// 决策 158（P7-1b 第二步）：3 级 clipmap + 页 8³ 的增量重烤。
//
// 范围（有意保持最小）：
//   * 每级一张 res³ 体积，切成 pageSize³ 的页；脏页才 dispatch，干净页保留上一轮内容；
//   * 页码是「级内局部页坐标」，几何变化用世界 AABB 反推脏页；
//   * 相机移动导致整个级别换窗口时，本版仍按「全脏 = 整级重烤」处理，
//     页缓存按世界页原点复用留给下一步（见决策 158 的边界说明）。
class DistanceFieldClipmap
{
public:
    struct Stats
    {
        uint32_t pagesTotal = 0;
        uint32_t pagesBaked = 0;
        uint32_t pagesRestored = 0;
        uint32_t pagesSkipped = 0;
        uint32_t levels = 0;
        double milliseconds = 0.0;
    };

    DistanceFieldClipmap(Device& device, VkCommandPool commandPool, int32_t resolutionValue,
                         int32_t pageSizeValue, int32_t levelCount);
    ~DistanceFieldClipmap();

    DistanceFieldClipmap(const DistanceFieldClipmap&) = delete;
    DistanceFieldClipmap& operator=(const DistanceFieldClipmap&) = delete;

    // 原点会吸附到「页边长」的整数倍，避免每次抖动都让所有页失效。
    bool configure(const glm::vec3& origin, float baseVoxelSize, float maxDistance, std::string& error);
    void setTriangles(std::vector<glm::vec3> triangles);
    void markAllDirty();
    // 丢掉页缓存（测「纯 GPU 烘烤」成本时用）。
    void clearCache();
    uint32_t markRegionDirty(const glm::vec3& worldMin, const glm::vec3& worldMax);

    // 只烤脏页，返回实际烘焙的页数。
    uint32_t bakeDirty(std::string& error);

    int32_t resolution() const { return resolutionValue; }
    int32_t pageSize() const { return pageSizeValue; }
    int32_t levelCount() const { return static_cast<int32_t>(levels.size()); }
    int32_t pagesPerAxis() const { return pagesPerAxisValue; }
    uint32_t dirtyPages() const;
    glm::vec3 levelOrigin(int32_t level) const { return levels[static_cast<std::size_t>(level)].origin; }
    float levelVoxelSize(int32_t level) const { return levels[static_cast<std::size_t>(level)].voxelSize; }
    float maxDistance() const { return maxDistanceValue; }
    const std::vector<float>& levelValues(int32_t level) const
    {
        return levels[static_cast<std::size_t>(level)].gpu->values();
    }
    const Stats& stats() const { return lastStats; }

    // 页模式与整表模式逐体素一致；脏页增量只烤脏页；未脏页内容保持不变。
    static bool selfTest(Device& device, VkCommandPool commandPool, std::string& report);

private:
    struct Level
    {
        std::unique_ptr<DistanceFieldGpu> gpu;
        glm::vec3 origin{0.0f};
        float voxelSize = 1.0f;
        std::vector<uint8_t> dirty; // pagesPerAxisValue^3
        // 页缓存：键是「世界页原点 / 页边长」，值是 pageSize^3 的体素。几何不变时移窗只需恢复。
        std::map<std::array<int64_t, 3>, std::vector<float>> cache;
    };

    std::size_t pageIndex(int32_t x, int32_t y, int32_t z) const
    {
        return (static_cast<std::size_t>(z) * pagesPerAxisValue + y) * pagesPerAxisValue + x;
    }

    Device& device;
    VkCommandPool commandPool;
    int32_t resolutionValue = 32;
    int32_t pageSizeValue = 8;
    int32_t pagesPerAxisValue = 4;
    float maxDistanceValue = 8.0f;
    std::vector<Level> levels;
    std::vector<glm::vec3> triangles;
    Stats lastStats;
};

} // namespace tiny
