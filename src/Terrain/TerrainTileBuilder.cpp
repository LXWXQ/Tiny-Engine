#include "Terrain/TerrainTileBuilder.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace terrain
{

namespace
{
struct LinearColor
{
    float r;
    float g;
    float b;
};

float srgbChannelToLinear(uint32_t channel)
{
    const float value = static_cast<float>(channel) / 255.0f;
    return (value <= 0.04045f)
        ? value / 12.92f
        : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

LinearColor linearColorFromHex(uint32_t rgb)
{
    return {
        srgbChannelToLinear((rgb >> 16) & 0xffu),
        srgbChannelToLinear((rgb >> 8) & 0xffu),
        srgbChannelToLinear(rgb & 0xffu)
    };
}

float smoothstep01(float edge0, float edge1, float value)
{
    const float t = std::clamp((value - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// 必须与 TerrainMeshBuilder.cpp 内的同名常量/公式逐字一致：瓦片和旧分块网格
// 共享同一条 CPU 顶点色通路（B17 绘材质颜色）。
constexpr glm::vec3 kTerrainPaintColor{ 0.62f, 0.28f, 0.22f };

glm::vec3 terrainColor(float normalizedHeight, float normalY)
{
    const LinearColor sand = linearColorFromHex(0xc2b280u);
    const LinearColor grass = linearColorFromHex(0x4f7a3au);
    const LinearColor rock = linearColorFromHex(0x6b6560u);
    const LinearColor snow = linearColorFromHex(0xe8edf2u);

    const float sandWeight = 1.0f - smoothstep01(0.08f, 0.22f, normalizedHeight);
    glm::vec3 color = glm::mix(
        glm::vec3(grass.r, grass.g, grass.b),
        glm::vec3(sand.r, sand.g, sand.b),
        sandWeight);

    const float slope = std::clamp(1.0f - normalY, 0.0f, 1.0f);
    const float slopeRock = smoothstep01(0.24f, 0.60f, slope);
    const float highRock = smoothstep01(0.62f, 0.84f, normalizedHeight) * 0.55f;
    const float rockWeight = std::max(slopeRock, highRock);
    color = glm::mix(color, glm::vec3(rock.r, rock.g, rock.b), rockWeight);

    const float snowWeight = smoothstep01(0.80f, 0.94f, normalizedHeight) *
                             (1.0f - 0.6f * rockWeight);
    return glm::mix(color, glm::vec3(snow.r, snow.g, snow.b), snowWeight);
}

void fnvBytes(uint64_t& hash, const void* data, size_t size)
{
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= 1099511628211ull;
    }
}

template <typename T>
void fnvValue(uint64_t& hash, const T& value)
{
    fnvBytes(hash, &value, sizeof(T));
}

struct TileCacheHeader
{
    char magic[4];
    uint32_t version;
    uint32_t level;
    uint32_t tileX;
    uint32_t tileZ;
    uint64_t contentHash;
    uint32_t vertexCount;
    uint32_t indexCount;
    float boundsMin[3];
    float boundsMax[3];
};

static_assert(sizeof(TerrainVertex) == 44u, "TerrainVertex 必须是紧凑 44 字节布局");
} // namespace

uint32_t TerrainTileScheme::levelCount(const TerrainConfig& config)
{
    return std::max(1u, std::min(config.lodLevelCount, 3u));
}

uint32_t TerrainTileScheme::tilesPerAxis(const TerrainConfig& config, uint32_t level, bool alongZ)
{
    const uint32_t resolution = alongZ ? config.resolutionZ : config.resolutionX;
    const uint32_t baseCells = resolution > 1u ? resolution - 1u : 1u;
    const uint32_t span = tileSpanCells(level);
    return (baseCells + span - 1u) / span;
}

uint64_t TerrainTileScheme::contentHash(const TerrainConfig& config, const HeightField& field)
{
    uint64_t hash = 1469598103934665603ull; // FNV-1a offset basis
    fnvValue(hash, kCacheVersion);
    fnvValue(hash, kTileCells);
    fnvValue(hash, config.seed);
    fnvValue(hash, config.resolutionX);
    fnvValue(hash, config.resolutionZ);
    fnvValue(hash, config.sizeX);
    fnvValue(hash, config.sizeZ);
    fnvValue(hash, config.sampleOriginX);
    fnvValue(hash, config.sampleOriginZ);
    fnvValue(hash, config.baseHeight);
    fnvValue(hash, config.heightScale);
    fnvValue(hash, config.noiseFrequency);
    fnvValue(hash, config.octaveCount);
    fnvValue(hash, config.persistence);
    fnvValue(hash, config.lacunarity);
    fnvValue(hash, config.ridgeWeight);
    fnvValue(hash, config.detailWeight);
    fnvValue(hash, config.edgeFalloff);
    fnvValue(hash, config.heightCurve);
    fnvValue(hash, config.islandWeight);
    fnvValue(hash, config.islandRadius);
    fnvValue(hash, config.ridgeSharpness);
    fnvValue(hash, config.detailFrequency);
    fnvValue(hash, config.uvTiling);
    fnvValue(hash, config.localColorRange);
    fnvValue(hash, levelCount(config));
    const uint32_t vertexCount = static_cast<uint32_t>(field.heights.size());
    const uint32_t paintCount = static_cast<uint32_t>(field.paint.size());
    fnvValue(hash, vertexCount);
    fnvValue(hash, paintCount);
    if (!field.heights.empty())
        fnvBytes(hash, field.heights.data(), field.heights.size() * sizeof(float));
    if (!field.paint.empty())
        fnvBytes(hash, field.paint.data(), field.paint.size() * sizeof(float));
    return hash;
}

std::string TerrainTileScheme::tileFileName(uint32_t level, uint32_t tileX, uint32_t tileZ)
{
    return "L" + std::to_string(level) + "_" + std::to_string(tileX) + "_" +
           std::to_string(tileZ) + ".bin";
}

bool TerrainTileBuilder::build(const TerrainConfig& config, const HeightField& field,
                               uint32_t level, uint32_t tileX, uint32_t tileZ,
                               TerrainTileMesh& out, std::string& error)
{
    out.vertices.clear();
    out.indices.clear();
    out.boundsMin = glm::vec3(0.0f);
    out.boundsMax = glm::vec3(0.0f);
    error.clear();

    if (!config.validate(error))
        return false;
    if (level >= TerrainTileScheme::levelCount(config))
    {
        error = "terrain tile level out of range";
        return false;
    }
    if (field.width != config.resolutionX || field.height != config.resolutionZ ||
        field.heights.size() != static_cast<size_t>(config.resolutionX) *
                                     static_cast<size_t>(config.resolutionZ))
    {
        error = "height field dimensions do not match terrain config";
        return false;
    }

    const uint32_t cellsX = config.resolutionX - 1u;
    const uint32_t cellsZ = config.resolutionZ - 1u;
    const uint32_t span = TerrainTileScheme::tileSpanCells(level);
    const uint32_t cellX0 = tileX * span;
    const uint32_t cellZ0 = tileZ * span;
    const uint32_t tilesX = TerrainTileScheme::tilesPerAxis(config, level);
    const uint32_t tilesZ = TerrainTileScheme::tilesPerAxis(config, level, true);
    if (tileX >= tilesX || tileZ >= tilesZ || cellX0 >= cellsX || cellZ0 >= cellsZ)
    {
        error = "terrain tile index out of range";
        return false;
    }
    const uint32_t cellX1 = std::min(cellX0 + span, cellsX);
    const uint32_t cellZ1 = std::min(cellZ0 + span, cellsZ);
    const uint32_t chunkCellsX = cellX1 - cellX0;
    const uint32_t chunkCellsZ = cellZ1 - cellZ0;
    const uint32_t step = 1u << level;

    const float stepX = config.sizeX / static_cast<float>(config.resolutionX - 1u);
    const float stepZ = config.sizeZ / static_cast<float>(config.resolutionZ - 1u);
    const float colorRange = config.localColorRange
        ? field.maxValue - field.minValue : 1.0f;
    const float colorRangeInv = (colorRange > 1e-6f) ? (1.0f / colorRange) : 0.0f;
    const float colorBase = config.localColorRange ? field.minValue : 0.0f;

    out.vertices.reserve(static_cast<size_t>(chunkCellsX + 2u) * (chunkCellsZ + 2u) +
                         static_cast<size_t>(step) * 64u);
    out.indices.reserve(static_cast<size_t>(chunkCellsX) * chunkCellsZ * 6u);

    const auto appendSurfaceVertex = [&](uint32_t cellX, uint32_t cellZ) -> uint32_t
    {
        const float worldX = -config.sizeX * 0.5f + static_cast<float>(cellX) * stepX;
        const float worldZ = -config.sizeZ * 0.5f + static_cast<float>(cellZ) * stepZ;
        const float h = field.sample(worldX, worldZ);
        const float worldY = config.baseHeight + config.heightScale * h;

        const float hLeft = field.worldHeightAt(worldX - stepX, worldZ);
        const float hRight = field.worldHeightAt(worldX + stepX, worldZ);
        const float hBack = field.worldHeightAt(worldX, worldZ - stepZ);
        const float hFront = field.worldHeightAt(worldX, worldZ + stepZ);
        glm::vec3 normal(
            -(hRight - hLeft) / (2.0f * stepX),
            1.0f,
            -(hFront - hBack) / (2.0f * stepZ));
        const float lengthSquared = glm::dot(normal, normal);
        if (!std::isfinite(lengthSquared) || lengthSquared < 1e-12f)
            normal = glm::vec3(0.0f, 1.0f, 0.0f);
        else
            normal /= std::sqrt(lengthSquared);

        const float normalizedHeight = (colorRange > 1e-6f)
            ? std::clamp((h - colorBase) * colorRangeInv, 0.0f, 1.0f)
            : 0.5f;

        TerrainVertex vertex;
        vertex.position = { worldX, worldY, worldZ };
        vertex.normal = normal;
        vertex.uv = {
            (worldX + config.sizeX * 0.5f) / config.sizeX * config.uvTiling,
            (worldZ + config.sizeZ * 0.5f) / config.sizeZ * config.uvTiling
        };
        const float paintWeight = field.paintSample(worldX, worldZ);
        const glm::vec3 baseColor = terrainColor(normalizedHeight, normal.y);
        vertex.color = paintWeight > 0.0f
            ? glm::mix(baseColor, kTerrainPaintColor, paintWeight)
            : baseColor;
        const uint32_t index = static_cast<uint32_t>(out.vertices.size());
        out.vertices.push_back(vertex);
        return index;
    };

    // Stitch two open polylines that start/end at the same corners (same rule as
    // TerrainMeshBuilder: advance by normalized segment parameter so no T-junction
    // is left inside the transition band).
    const auto stitchPolylines = [&](const std::vector<uint32_t>& outer,
                                     const std::vector<uint32_t>& inner)
    {
        if (outer.size() < 2u || inner.size() < 2u)
            return;
        const size_t outerSegments = outer.size() - 1u;
        const size_t innerSegments = inner.size() - 1u;
        size_t oi = 0u;
        size_t ii = 0u;
        while (oi < outerSegments || ii < innerSegments)
        {
            const bool advanceOuter = oi < outerSegments &&
                (ii >= innerSegments ||
                 (oi + 1u) * innerSegments <= (ii + 1u) * outerSegments);
            if (advanceOuter)
            {
                out.indices.push_back(outer[oi]);
                out.indices.push_back(inner[ii]);
                out.indices.push_back(outer[oi + 1u]);
                ++oi;
            }
            else
            {
                out.indices.push_back(outer[oi]);
                out.indices.push_back(inner[ii]);
                out.indices.push_back(inner[ii + 1u]);
                ++ii;
            }
        }
    };

    // Topological rule: every tile edge uses the full-resolution base grid, the
    // interior uses the coarse lattice of this level.
    const bool canStitch = chunkCellsX > 2u * step && chunkCellsZ > 2u * step;

    if (canStitch)
    {
        const uint32_t innerCellX0 = cellX0 + step;
        const uint32_t innerCellX1 = cellX1 - step;
        const uint32_t innerCellZ0 = cellZ0 + step;
        const uint32_t innerCellZ1 = cellZ1 - step;
        const uint32_t innerSpanX = innerCellX1 - innerCellX0;
        const uint32_t innerSpanZ = innerCellZ1 - innerCellZ0;
        const uint32_t innerSegX = std::clamp<uint32_t>(
            (innerSpanX + step / 2u) / step, 1u, innerSpanX);
        const uint32_t innerSegZ = std::clamp<uint32_t>(
            (innerSpanZ + step / 2u) / step, 1u, innerSpanZ);
        const uint32_t innerRowVertexCount = innerSegX + 1u;

        std::vector<uint32_t> innerIndices(
            static_cast<size_t>(innerRowVertexCount) *
            static_cast<size_t>(innerSegZ + 1u));
        for (uint32_t iz = 0; iz <= innerSegZ; ++iz)
        {
            const uint32_t cellZ = innerCellZ0 + iz * innerSpanZ / innerSegZ;
            for (uint32_t ix = 0; ix <= innerSegX; ++ix)
            {
                const uint32_t cellX = innerCellX0 + ix * innerSpanX / innerSegX;
                innerIndices[static_cast<size_t>(iz) * innerRowVertexCount + ix] =
                    appendSurfaceVertex(cellX, cellZ);
            }
        }

        // Coarse interior quads.
        for (uint32_t iz = 0; iz < innerSegZ; ++iz)
        {
            for (uint32_t ix = 0; ix < innerSegX; ++ix)
            {
                const uint32_t a = innerIndices[static_cast<size_t>(iz) * innerRowVertexCount + ix];
                const uint32_t b = innerIndices[static_cast<size_t>(iz + 1u) * innerRowVertexCount + ix];
                const uint32_t c = innerIndices[static_cast<size_t>(iz) * innerRowVertexCount + ix + 1u];
                const uint32_t d = innerIndices[static_cast<size_t>(iz + 1u) * innerRowVertexCount + ix + 1u];
                out.indices.push_back(a);
                out.indices.push_back(b);
                out.indices.push_back(c);
                out.indices.push_back(b);
                out.indices.push_back(d);
                out.indices.push_back(c);
            }
        }

        // Full-resolution outer ring (top -> right -> bottom -> left).
        std::vector<uint32_t> outerRing;
        outerRing.reserve(static_cast<size_t>(chunkCellsX + chunkCellsZ) * 2u);
        for (uint32_t ix = 0; ix <= chunkCellsX; ++ix)
            outerRing.push_back(appendSurfaceVertex(cellX0 + ix, cellZ0));
        for (uint32_t iz = 1; iz <= chunkCellsZ; ++iz)
            outerRing.push_back(appendSurfaceVertex(cellX1, cellZ0 + iz));
        for (uint32_t k = 1; k <= chunkCellsX; ++k)
            outerRing.push_back(appendSurfaceVertex(cellX0 + chunkCellsX - k, cellZ1));
        for (uint32_t k = 1; k < chunkCellsZ; ++k)
            outerRing.push_back(appendSurfaceVertex(cellX0, cellZ0 + chunkCellsZ - k));

        // Four transition bands: outer full-res side -> inner coarse side.
        const size_t nX = chunkCellsX;
        const size_t nZ = chunkCellsZ;
        std::vector<uint32_t> outerTop(outerRing.begin(), outerRing.begin() + nX + 1u);
        std::vector<uint32_t> outerRight(outerRing.begin() + nX, outerRing.begin() + nX + nZ + 1u);
        std::vector<uint32_t> outerBottom(outerRing.begin() + nX + nZ,
                                          outerRing.begin() + nX + nZ + nX + 1u);
        std::vector<uint32_t> outerLeft(outerRing.begin() + nX + nZ + nX, outerRing.end());
        outerLeft.push_back(outerRing[0]);

        std::vector<uint32_t> innerTop;
        innerTop.reserve(innerSegX + 1u);
        for (uint32_t ix = 0; ix <= innerSegX; ++ix)
            innerTop.push_back(innerIndices[ix]);
        std::vector<uint32_t> innerRight;
        innerRight.reserve(innerSegZ + 1u);
        for (uint32_t iz = 0; iz <= innerSegZ; ++iz)
            innerRight.push_back(innerIndices[static_cast<size_t>(iz) * innerRowVertexCount + innerSegX]);
        std::vector<uint32_t> innerBottom;
        innerBottom.reserve(innerSegX + 1u);
        const size_t innerLastRow = static_cast<size_t>(innerSegZ) * innerRowVertexCount;
        for (uint32_t ix = innerSegX + 1u; ix-- > 0u;)
            innerBottom.push_back(innerIndices[innerLastRow + ix]);
        std::vector<uint32_t> innerLeft;
        innerLeft.reserve(innerSegZ + 1u);
        for (uint32_t iz = innerSegZ + 1u; iz-- > 0u;)
            innerLeft.push_back(innerIndices[static_cast<size_t>(iz) * innerRowVertexCount]);

        stitchPolylines(outerTop, innerTop);
        stitchPolylines(outerRight, innerRight);
        stitchPolylines(outerBottom, innerBottom);
        stitchPolylines(outerLeft, innerLeft);
    }
    else
    {
        // Very small tile / coarse level: use the full-resolution grid so the
        // boundary contract still matches neighboring tiles.
        const uint32_t segmentsX = std::max(1u, chunkCellsX);
        const uint32_t segmentsZ = std::max(1u, chunkCellsZ);
        const uint32_t rowVertexCount = segmentsX + 1u;
        std::vector<uint32_t> localIndices(
            static_cast<size_t>(rowVertexCount) * static_cast<size_t>(segmentsZ + 1u));
        for (uint32_t iz = 0; iz <= segmentsZ; ++iz)
        {
            const uint32_t cellZ = cellZ0 + iz * chunkCellsZ / segmentsZ;
            for (uint32_t ix = 0; ix <= segmentsX; ++ix)
            {
                const uint32_t cellX = cellX0 + ix * chunkCellsX / segmentsX;
                localIndices[static_cast<size_t>(iz) * rowVertexCount + ix] =
                    appendSurfaceVertex(cellX, cellZ);
            }
        }
        for (uint32_t iz = 0; iz < segmentsZ; ++iz)
        {
            for (uint32_t ix = 0; ix < segmentsX; ++ix)
            {
                const uint32_t a = localIndices[static_cast<size_t>(iz) * rowVertexCount + ix];
                const uint32_t b = localIndices[static_cast<size_t>(iz + 1u) * rowVertexCount + ix];
                const uint32_t c = localIndices[static_cast<size_t>(iz) * rowVertexCount + ix + 1u];
                const uint32_t d = localIndices[static_cast<size_t>(iz + 1u) * rowVertexCount + ix + 1u];
                out.indices.push_back(a);
                out.indices.push_back(b);
                out.indices.push_back(c);
                out.indices.push_back(b);
                out.indices.push_back(d);
                out.indices.push_back(c);
            }
        }
    }

    out.boundsMin = glm::vec3(std::numeric_limits<float>::max());
    out.boundsMax = glm::vec3(-std::numeric_limits<float>::max());
    for (const TerrainVertex& vertex : out.vertices)
    {
        out.boundsMin = glm::min(out.boundsMin, vertex.position);
        out.boundsMax = glm::max(out.boundsMax, vertex.position);
    }
    if (out.vertices.empty())
    {
        out.boundsMin = glm::vec3(0.0f);
        out.boundsMax = glm::vec3(0.0f);
    }
    return true;
}

bool TerrainTileBuilder::writeCache(const std::string& path, const TerrainConfig& config,
                                    const HeightField& field, uint32_t level,
                                    uint32_t tileX, uint32_t tileZ,
                                    const TerrainTileMesh& mesh, std::string& error)
{
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file)
    {
        error = "cannot open tile cache file for write: " + path;
        return false;
    }
    TileCacheHeader header{};
    std::memcpy(header.magic, "TTL1", 4);
    header.version = TerrainTileScheme::kCacheVersion;
    header.level = level;
    header.tileX = tileX;
    header.tileZ = tileZ;
    header.contentHash = TerrainTileScheme::contentHash(config, field);
    header.vertexCount = static_cast<uint32_t>(mesh.vertices.size());
    header.indexCount = static_cast<uint32_t>(mesh.indices.size());
    for (int i = 0; i < 3; ++i)
    {
        header.boundsMin[i] = mesh.boundsMin[i];
        header.boundsMax[i] = mesh.boundsMax[i];
    }
    file.write(reinterpret_cast<const char*>(&header), sizeof(header));
    if (header.vertexCount > 0u)
        file.write(reinterpret_cast<const char*>(mesh.vertices.data()),
                   static_cast<std::streamsize>(mesh.vertices.size() * sizeof(TerrainVertex)));
    if (header.indexCount > 0u)
        file.write(reinterpret_cast<const char*>(mesh.indices.data()),
                   static_cast<std::streamsize>(mesh.indices.size() * sizeof(uint32_t)));
    if (!file.good())
    {
        error = "failed writing tile cache file: " + path;
        return false;
    }
    error.clear();
    return true;
}

bool TerrainTileBuilder::readCache(const std::string& path, const TerrainConfig& config,
                                   const HeightField& field, uint32_t level,
                                   uint32_t tileX, uint32_t tileZ,
                                   TerrainTileMesh& out, std::string& error)
{
    out = TerrainTileMesh{};
    error.clear();
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        error = "tile cache file not found";
        return false;
    }
    TileCacheHeader header{};
    file.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (!file || std::memcmp(header.magic, "TTL1", 4) != 0 ||
        header.version != TerrainTileScheme::kCacheVersion ||
        header.level != level || header.tileX != tileX || header.tileZ != tileZ ||
        header.contentHash != TerrainTileScheme::contentHash(config, field))
    {
        error = "tile cache header mismatch";
        return false;
    }
    if (header.vertexCount > 1u << 24 || header.indexCount > 1u << 26)
    {
        error = "tile cache size out of range";
        return false;
    }
    out.vertices.resize(header.vertexCount);
    out.indices.resize(header.indexCount);
    if (header.vertexCount > 0u)
        file.read(reinterpret_cast<char*>(out.vertices.data()),
                  static_cast<std::streamsize>(out.vertices.size() * sizeof(TerrainVertex)));
    if (header.indexCount > 0u)
        file.read(reinterpret_cast<char*>(out.indices.data()),
                  static_cast<std::streamsize>(out.indices.size() * sizeof(uint32_t)));
    if (!file)
    {
        error = "tile cache truncated: " + path;
        out = TerrainTileMesh{};
        return false;
    }
    out.boundsMin = glm::vec3(header.boundsMin[0], header.boundsMin[1], header.boundsMin[2]);
    out.boundsMax = glm::vec3(header.boundsMax[0], header.boundsMax[1], header.boundsMax[2]);
    return true;
}

} // namespace terrain