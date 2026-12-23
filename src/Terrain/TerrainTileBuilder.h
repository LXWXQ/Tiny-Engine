#pragma once

#include "Terrain/TerrainConfig.h"
#include "Terrain/TerrainHeightField.h"
#include "Terrain/TerrainMeshBuilder.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace terrain
{

// 地形瓦片（A5）：
//   世界按「基格」划分。一级瓦片覆盖 kTileCells(64) 个基格（默认 8m 网格 => 512m），
//   每升一级边长翻倍；瓦片内部格点按 2^level 抽稀，但**所有瓦片边界永远用满分辨率
//   （基格级）顶点**。因此相邻瓦片无论各自处于哪一级，公共边上的顶点逐个重合，
//   不产生 T 形接缝，也不需要裙边或跨瓦片缝合。颜色/法线/UV 与 TerrainMeshBuilder
//   完全同一套公式（同一个高度场、同样 ±step 中心差分法线），所以边界处着色连续。
struct TerrainTileScheme
{
    static constexpr uint32_t kTileCells = 64u;
    static constexpr uint32_t kCacheVersion = 1u;

    static uint32_t levelCount(const TerrainConfig& config);
    static uint32_t tilesPerAxis(const TerrainConfig& config, uint32_t level, bool alongZ = false);
    static uint32_t tileSpanCells(uint32_t level) { return kTileCells << level; }
    // 几何相关内容哈希（配置里的形状参数 + 高度场/笔刷数据），用于磁盘缓存键。
    static uint64_t contentHash(const TerrainConfig& config, const HeightField& field);
    static std::string tileFileName(uint32_t level, uint32_t tileX, uint32_t tileZ);
};

struct TerrainTileMesh
{
    std::vector<TerrainVertex> vertices;
    std::vector<uint32_t> indices;   // 瓦片内 0 基下标
    glm::vec3 boundsMin{ 0.0f };
    glm::vec3 boundsMax{ 0.0f };
};

class TerrainTileBuilder
{
public:
    static bool build(const TerrainConfig& config, const HeightField& field,
                      uint32_t level, uint32_t tileX, uint32_t tileZ,
                      TerrainTileMesh& out, std::string& error);

    static bool writeCache(const std::string& path, const TerrainConfig& config,
                           const HeightField& field, uint32_t level,
                           uint32_t tileX, uint32_t tileZ,
                           const TerrainTileMesh& mesh, std::string& error);
    static bool readCache(const std::string& path, const TerrainConfig& config,
                          const HeightField& field, uint32_t level,
                          uint32_t tileX, uint32_t tileZ,
                          TerrainTileMesh& out, std::string& error);
};

} // namespace terrain