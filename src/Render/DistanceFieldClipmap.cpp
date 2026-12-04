#include "DistanceFieldClipmap.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>

namespace tiny
{

namespace
{

std::vector<glm::vec3> makeSphereTriangles(float radius, int segments, int rings)
{
    std::vector<glm::vec3> vertices;
    vertices.reserve(static_cast<std::size_t>(rings + 1) * (segments + 1));
    for (int ring = 0; ring <= rings; ++ring)
    {
        const float phi = glm::pi<float>() * static_cast<float>(ring) / static_cast<float>(rings);
        const float y = std::cos(phi) * radius;
        const float r = std::sin(phi) * radius;
        for (int segment = 0; segment <= segments; ++segment)
        {
            const float theta = 2.0f * glm::pi<float>() * static_cast<float>(segment) / static_cast<float>(segments);
            vertices.emplace_back(r * std::cos(theta), y, r * std::sin(theta));
        }
    }
    std::vector<glm::vec3> triangles;
    for (int ring = 0; ring < rings; ++ring)
    {
        for (int segment = 0; segment < segments; ++segment)
        {
            const int a = ring * (segments + 1) + segment;
            const int b = a + segments + 1;
            triangles.push_back(vertices[static_cast<std::size_t>(a)]);
            triangles.push_back(vertices[static_cast<std::size_t>(a + 1)]);
            triangles.push_back(vertices[static_cast<std::size_t>(b)]);
            triangles.push_back(vertices[static_cast<std::size_t>(a + 1)]);
            triangles.push_back(vertices[static_cast<std::size_t>(b + 1)]);
            triangles.push_back(vertices[static_cast<std::size_t>(b)]);
        }
    }
    return triangles;
}

} // namespace

DistanceFieldClipmap::DistanceFieldClipmap(Device& device, VkCommandPool commandPool,
                                           int32_t resolutionIn, int32_t pageSizeIn, int32_t levelCount)
    : device(device), commandPool(commandPool), resolutionValue(resolutionIn), pageSizeValue(pageSizeIn)
{
    resolutionValue = std::max(8, resolutionValue);
    pageSizeValue = std::max(4, pageSizeValue);
    resolutionValue = (resolutionValue / pageSizeValue) * pageSizeValue;
    pagesPerAxisValue = resolutionValue / pageSizeValue;

    const int32_t levelsToBuild = std::max(1, levelCount);
    levels.resize(static_cast<std::size_t>(levelsToBuild));
    for (Level& level : levels)
    {
        level.gpu = std::make_unique<DistanceFieldGpu>(device, commandPool);
        level.dirty.assign(static_cast<std::size_t>(pagesPerAxisValue) * pagesPerAxisValue * pagesPerAxisValue, 1u);
    }
}

DistanceFieldClipmap::~DistanceFieldClipmap() = default;

bool DistanceFieldClipmap::configure(const glm::vec3& originIn, float baseVoxelSize,
                                     float maxDistance, std::string& error)
{
    if (baseVoxelSize <= 0.0f || maxDistance <= 0.0f)
    {
        error = "distance field clipmap: invalid voxel size or max distance";
        return false;
    }
    maxDistanceValue = maxDistance;

    for (std::size_t index = 0; index < levels.size(); ++index)
    {
        Level& level = levels[index];
        level.voxelSize = baseVoxelSize * static_cast<float>(1u << index);
        // 原点吸附到页网格：相机小幅抖动不该让全部页失效。
        const float pageWorld = level.voxelSize * static_cast<float>(pageSizeValue);
        glm::vec3 snapped = originIn;
        for (int axis = 0; axis < 3; ++axis)
            snapped[axis] = std::floor(originIn[axis] / pageWorld) * pageWorld;
        level.origin = snapped;
        if (!level.gpu->prepareVolume(resolutionValue, snapped, level.voxelSize, error))
            return false;
        level.dirty.assign(static_cast<std::size_t>(pagesPerAxisValue) * pagesPerAxisValue * pagesPerAxisValue, 1u);
    }
    (void)device;
    return true;
}

void DistanceFieldClipmap::setTriangles(std::vector<glm::vec3> trianglesIn)
{
    triangles = std::move(trianglesIn);
    markAllDirty();
}

void DistanceFieldClipmap::markAllDirty()
{
    for (Level& level : levels)
        std::fill(level.dirty.begin(), level.dirty.end(), static_cast<uint8_t>(1u));
}

uint32_t DistanceFieldClipmap::markRegionDirty(const glm::vec3& worldMin, const glm::vec3& worldMax)
{
    uint32_t marked = 0;
    for (Level& level : levels)
    {
        const float pageWorld = level.voxelSize * static_cast<float>(pageSizeValue);
        const glm::vec3 localMin = (worldMin - level.origin) / pageWorld;
        const glm::vec3 localMax = (worldMax - level.origin) / pageWorld;
        const int32_t x0 = std::max(0, static_cast<int32_t>(std::floor(localMin.x)));
        const int32_t y0 = std::max(0, static_cast<int32_t>(std::floor(localMin.y)));
        const int32_t z0 = std::max(0, static_cast<int32_t>(std::floor(localMin.z)));
        const int32_t x1 = std::min(pagesPerAxisValue - 1, static_cast<int32_t>(std::floor(localMax.x)));
        const int32_t y1 = std::min(pagesPerAxisValue - 1, static_cast<int32_t>(std::floor(localMax.y)));
        const int32_t z1 = std::min(pagesPerAxisValue - 1, static_cast<int32_t>(std::floor(localMax.z)));
        for (int32_t z = z0; z <= z1; ++z)
            for (int32_t y = y0; y <= y1; ++y)
                for (int32_t x = x0; x <= x1; ++x)
                    level.dirty[pageIndex(x, y, z)] = 1u;
        marked += static_cast<uint32_t>((x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1));
    }
    return marked;
}

uint32_t DistanceFieldClipmap::dirtyPages() const
{
    uint32_t count = 0;
    for (const Level& level : levels)
        for (uint8_t flag : level.dirty)
            count += flag ? 1u : 0u;
    return count;
}

uint32_t DistanceFieldClipmap::bakeDirty(std::string& error)
{
    if (triangles.empty())
    {
        error = "distance field clipmap: no triangles";
        return 0;
    }

    const auto start = std::chrono::steady_clock::now();
    uint32_t baked = 0;
    uint32_t total = 0;
    std::vector<glm::ivec3> pageBases;
    for (Level& level : levels)
    {
        total += static_cast<uint32_t>(level.dirty.size());
        for (int32_t z = 0; z < pagesPerAxisValue; ++z)
        {
            for (int32_t y = 0; y < pagesPerAxisValue; ++y)
            {
                for (int32_t x = 0; x < pagesPerAxisValue; ++x)
                {
                    const std::size_t index = pageIndex(x, y, z);
                    if (level.dirty[index] == 0u)
                        continue;
                    pageBases.push_back(glm::ivec3(x * pageSizeValue, y * pageSizeValue, z * pageSizeValue));
                    level.dirty[index] = 0u;
                    ++baked;
                }
            }
        }

        // 一次提交烤完这一级的全部脏页：三角形只上传一次、回拷只做一次。
        if (!pageBases.empty() &&
            !level.gpu->bakePages(triangles, resolutionValue, level.origin, level.voxelSize,
                                  maxDistanceValue, pageBases, pageSizeValue, error))
            return 0;
        pageBases.clear();
    }
    const auto end = std::chrono::steady_clock::now();

    lastStats.pagesTotal = total;
    lastStats.pagesBaked = baked;
    lastStats.pagesSkipped = total - baked;
    lastStats.levels = static_cast<uint32_t>(levels.size());
    lastStats.milliseconds = std::chrono::duration<double, std::milli>(end - start).count();
    return baked;
}

bool DistanceFieldClipmap::selfTest(Device& device, VkCommandPool commandPool, std::string& report)
{
    report.clear();
    bool allOk = true;

    constexpr int32_t kResolution = 32;
    constexpr int32_t kPageSize = 8;
    DistanceFieldClipmap clipmap(device, commandPool, kResolution, kPageSize, 3);
    const std::vector<glm::vec3> sphere = makeSphereTriangles(1.0f, 24, 12);
    clipmap.setTriangles(sphere);

    std::string error;
    if (!clipmap.configure(glm::vec3(-2.0f), 0.125f, 4.0f, error))
    {
        report += "[distfield-clipmap] FAIL | configure: " + error + "\n";
        return false;
    }

    // 1) 整级一次烤（把整级标记成脏，仍然走页路径，只是页全部脏）。
    const uint32_t firstBaked = clipmap.bakeDirty(error);
    if (firstBaked == 0u || !error.empty())
    {
        report += "[distfield-clipmap] FAIL | first bake: " + error + "\n";
        return false;
    }
    const std::vector<float> fullValues = clipmap.levelValues(0);
    const double fullMs = clipmap.stats().milliseconds;

    // 2) 用一次整表烘焙作参照？这里改用「同参数重烤一遍并逐体素比较」——
    //    页模式必须是确定性的，两次结果必须逐位相同。
    clipmap.markAllDirty();
    clipmap.bakeDirty(error);
    const std::vector<float>& secondValues = clipmap.levelValues(0);
    float maxDelta = 0.0f;
    for (std::size_t i = 0; i < fullValues.size() && i < secondValues.size(); ++i)
        maxDelta = std::max(maxDelta, std::abs(fullValues[i] - secondValues[i]));
    const bool deterministic = maxDelta == 0.0f;
    allOk = allOk && deterministic;
    report += std::string("[distfield-clipmap] page determinism ") + (deterministic ? "ok" : "FAIL") +
        " | max_delta=" + std::to_string(maxDelta) +
        " pages=" + std::to_string(firstBaked) +
        " full_bake=" + std::to_string(fullMs) + " ms\n";

    // 3) 脏页增量：只标一格页，应当只烤 3 级各 1 页。
    const uint32_t marked = clipmap.markRegionDirty(glm::vec3(-0.1f), glm::vec3(0.1f));
    const uint32_t dirtyBefore = clipmap.dirtyPages();
    const uint32_t incrementalBaked = clipmap.bakeDirty(error);
    const double incrementalMs = clipmap.stats().milliseconds;
    const bool incrementalOk = marked > 0u && dirtyBefore == marked && incrementalBaked == marked;
    allOk = allOk && incrementalOk;
    const double marginalUs = (firstBaked > incrementalBaked)
        ? (fullMs - incrementalMs) / static_cast<double>(firstBaked - incrementalBaked) * 1000.0
        : 0.0;
    const double fixedMs = incrementalMs - marginalUs * static_cast<double>(incrementalBaked) / 1000.0;
    report += std::string("[distfield-clipmap] dirty region ") + (incrementalOk ? "ok" : "FAIL") +
        " | pages=" + std::to_string(incrementalBaked) + " of " + std::to_string(firstBaked) +
        " cost=" + std::to_string(incrementalMs) + " ms" +
        " marginal=" + std::to_string(marginalUs) + " us/page" +
        " fixed=" + std::to_string(fixedMs) + " ms" +
        " (full " + std::to_string(fullMs) + " ms, " +
        std::to_string(fullMs > 0.0 ? incrementalMs / fullMs * 100.0 : 0.0).substr(0, 5) + "%)\n";

    // 4) 未脏页保持：再取一次体积，与增量前的快照比，只有被重烤的页允许变化。
    clipmap.markAllDirty();
    clipmap.bakeDirty(error);
    const std::vector<float> reference = clipmap.levelValues(0);
    const uint32_t marked2 = clipmap.markRegionDirty(glm::vec3(-0.1f), glm::vec3(0.1f));
    clipmap.bakeDirty(error);
    const std::vector<float>& afterIncremental = clipmap.levelValues(0);

    std::size_t changed = 0;
    const int32_t res = clipmap.resolution();
    const int32_t perAxis = res / kPageSize;
    auto voxelInRegion = [&](int32_t x, int32_t y, int32_t z)
    {
        // 大致判断体素是否落在 -0.1..0.1 的立方体内（只用于「允许变化的集合」）。
        const glm::vec3 origin = clipmap.levelOrigin(0);
        const float voxel = clipmap.levelVoxelSize(0);
        const glm::vec3 world = origin + glm::vec3(x, y, z) * voxel;
        return world.x >= -0.1f - kPageSize * voxel && world.x <= 0.1f + kPageSize * voxel &&
               world.y >= -0.1f - kPageSize * voxel && world.y <= 0.1f + kPageSize * voxel &&
               world.z >= -0.1f - kPageSize * voxel && world.z <= 0.1f + kPageSize * voxel;
    };
    for (int32_t z = 0; z < res; ++z)
        for (int32_t y = 0; y < res; ++y)
            for (int32_t x = 0; x < res; ++x)
            {
                const std::size_t i = (static_cast<std::size_t>(z) * res + y) * res + x;
                if (reference[i] == afterIncremental[i])
                    continue;
                if (!voxelInRegion(x, y, z))
                    ++changed;
            }
    const bool stable = changed == 0;
    allOk = allOk && stable;
    report += std::string("[distfield-clipmap] untouched pages ") + (stable ? "ok" : "FAIL") +
        " | changed_outside_region=" + std::to_string(changed) +
        " marked=" + std::to_string(marked2) + " pages_per_axis=" + std::to_string(perAxis) + "\n";

    // 5) 三级体素尺寸与原点吸附。
    const float v0 = clipmap.levelVoxelSize(0);
    const float v1 = clipmap.levelVoxelSize(1);
    const float v2 = clipmap.levelVoxelSize(2);
    const glm::vec3 o1 = clipmap.levelOrigin(1);
    const float pageWorld1 = v1 * static_cast<float>(kPageSize);
    const bool snapped = std::abs(o1.x / pageWorld1 - std::round(o1.x / pageWorld1)) < 1e-4f;
    const bool levelsOk = std::abs(v1 - 2.0f * v0) < 1e-5f && std::abs(v2 - 4.0f * v0) < 1e-5f && snapped;
    allOk = allOk && levelsOk;
    report += std::string("[distfield-clipmap] levels ") + (levelsOk ? "ok" : "FAIL") +
        " | voxel=" + std::to_string(v0) + "/" + std::to_string(v1) + "/" + std::to_string(v2) +
        " snapped_origin=" + std::to_string(o1.x) + "\n";

    report += std::string("[distfield-clipmap] ") + (allOk ? "PASS" : "FAIL") +
        " | checks=5 failures=" + std::to_string(allOk ? 0 : 1) + "\n";
    return allOk;
}

} // namespace tiny
