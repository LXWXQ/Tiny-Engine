#include "Render/TerrainTileSystem.h"

#include "Core/FrameInfo.h"
#include "RHI/CommandUtils.h"
#include "RHI/Device.h"
#include "Render/SubMeshCulling.h"
#include "Scene/Components.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>

namespace
{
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
} // namespace

TerrainTileSystem::TerrainTileSystem(Device& device, VkCommandPool commandPool)
    : device(device)
    , commandPool(commandPool)
{
}

TerrainTileSystem::~TerrainTileSystem()
{
    releaseGpu();
}

void TerrainTileSystem::shutdown()
{
    releaseGpu();
}

uint64_t TerrainTileSystem::makeStreamKey(const terrain::TerrainConfig& config,
                                          const terrain::HeightField& field)
{
    uint64_t hash = 1469598103934665603ull;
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
    fnvValue(hash, config.lodLevelCount);
    fnvValue(hash, field.width);
    fnvValue(hash, field.height);
    return hash;
}

void TerrainTileSystem::releaseGpu()
{
    if (vertexBuffer == VK_NULL_HANDLE && indexBuffer == VK_NULL_HANDLE)
        return;
    vkDeviceWaitIdle(device.getDevice());
    VmaAllocator allocator = device.getVmaAllocator();
    if (vertexBuffer != VK_NULL_HANDLE)
    {
        vmaDestroyBuffer(allocator, vertexBuffer, vertexAllocation);
        vertexBuffer = VK_NULL_HANDLE;
        vertexAllocation = VK_NULL_HANDLE;
    }
    if (indexBuffer != VK_NULL_HANDLE)
    {
        vmaDestroyBuffer(allocator, indexBuffer, indexAllocation);
        indexBuffer = VK_NULL_HANDLE;
        indexAllocation = VK_NULL_HANDLE;
    }
    vertexCount = 0;
    indexCount = 0;
}

bool TerrainTileSystem::rebuild(const terrain::TerrainConfig& config,
                                const terrain::HeightField& field)
{
    const auto startTime = std::chrono::steady_clock::now();
    releaseGpu();
    ready = false;
    tiles.clear();
    children.clear();
    roots.clear();
    selectedTiles.clear();
    wasSplit.clear();
    splitScratch.clear();
    shading = Shading{};
    lastSelectionHash = 0;

    if (field.width != config.resolutionX || field.height != config.resolutionZ ||
        field.heights.empty())
    {
        std::cout << "[Terrain] tiles skipped | reason=height field does not match generated config"
                  << std::endl;
        return false;
    }

    const uint32_t levels = terrain::TerrainTileScheme::levelCount(config);
    const uint64_t contentHash = terrain::TerrainTileScheme::contentHash(config, field);

    namespace fs = std::filesystem;
    std::error_code ec;
    char hashText[24];
    std::snprintf(hashText, sizeof(hashText), "%016llx",
                  static_cast<unsigned long long>(contentHash));
    const fs::path cacheDir = fs::path(".cache") / "terrain_tiles" / hashText;
    fs::create_directories(cacheDir, ec);
    const bool cacheWritable = !ec;

    std::vector<std::vector<uint32_t>> levelSlots(levels);
    std::vector<terrain::TerrainVertex> allVertices;
    std::vector<uint32_t> allIndices;
    // Reserve to the expected full set (64^2 base cells per tile, boundary-heavy).
    allVertices.reserve(static_cast<size_t>(config.resolutionX) * config.resolutionZ * 2u);
    allIndices.reserve(static_cast<size_t>(config.resolutionX) * config.resolutionZ * 12u);

    uint32_t built = 0;
    uint32_t cached = 0;
    uint32_t failed = 0;
    std::string lastError;

    for (uint32_t level = 0; level < levels; ++level)
    {
        const uint32_t tilesX = terrain::TerrainTileScheme::tilesPerAxis(config, level, false);
        const uint32_t tilesZ = terrain::TerrainTileScheme::tilesPerAxis(config, level, true);
        levelSlots[level].assign(static_cast<size_t>(tilesX) * tilesZ, 0xFFFFFFFFu);
        for (uint32_t tz = 0; tz < tilesZ; ++tz)
        {
            for (uint32_t tx = 0; tx < tilesX; ++tx)
            {
                terrain::TerrainTileMesh mesh;
                const std::string cachePath =
                    (cacheDir / terrain::TerrainTileScheme::tileFileName(level, tx, tz)).string();
                std::string error;
                bool ok = cacheWritable &&
                    terrain::TerrainTileBuilder::readCache(cachePath, config, field, level,
                                                           tx, tz, mesh, error);
                if (ok)
                {
                    ++cached;
                }
                else
                {
                    ok = terrain::TerrainTileBuilder::build(config, field, level, tx, tz,
                                                            mesh, error);
                    if (ok)
                    {
                        ++built;
                        if (cacheWritable)
                        {
                            std::string writeError;
                            terrain::TerrainTileBuilder::writeCache(cachePath, config, field,
                                                                    level, tx, tz, mesh,
                                                                    writeError);
                        }
                    }
                }
                if (!ok)
                {
                    ++failed;
                    if (lastError.empty())
                        lastError = error;
                    continue;
                }
                if (mesh.vertices.empty() || mesh.indices.empty())
                    continue;

                TileInfo info;
                info.level = level;
                info.tileX = tx;
                info.tileZ = tz;
                info.baseVertex = static_cast<int32_t>(allVertices.size());
                info.firstIndex = static_cast<uint32_t>(allIndices.size());
                info.indexCount = static_cast<uint32_t>(mesh.indices.size());
                info.boundsMin = mesh.boundsMin - glm::vec3(0.25f);
                info.boundsMax = mesh.boundsMax + glm::vec3(0.25f);

                allVertices.insert(allVertices.end(), mesh.vertices.begin(), mesh.vertices.end());
                // 索引保持瓦片内局部编号，绘制时用 baseVertex 偏到瓦片顶点起点
                // （之前在这里预加了 baseVertex，绘制又传了一次 → 双重偏移，顶点全飞）。
                allIndices.insert(allIndices.end(), mesh.indices.begin(), mesh.indices.end());

                const uint32_t tileIndex = static_cast<uint32_t>(tiles.size());
                levelSlots[level][static_cast<size_t>(tz) * tilesX + tx] = tileIndex;
                tiles.push_back(info);
            }
        }
    }

    if (tiles.empty())
    {
        std::cout << "[Terrain] tiles failed | no tile mesh could be built (" << lastError << ")"
                  << std::endl;
        return false;
    }

    // Build quadtree links: tile (L, tx, tz) -> children (L-1, 2tx+dx, 2tz+dz).
    children.assign(tiles.size(), {});
    for (uint32_t i = 0; i < tiles.size(); ++i)
    {
        const TileInfo& tile = tiles[i];
        if (tile.level == 0u)
            continue;
        const uint32_t childLevel = tile.level - 1u;
        const uint32_t childTilesX =
            terrain::TerrainTileScheme::tilesPerAxis(config, childLevel, false);
        const uint32_t childTilesZ =
            terrain::TerrainTileScheme::tilesPerAxis(config, childLevel, true);
        for (uint32_t dz = 0; dz < 2u; ++dz)
        {
            for (uint32_t dx = 0; dx < 2u; ++dx)
            {
                const uint32_t cx = tile.tileX * 2u + dx;
                const uint32_t cz = tile.tileZ * 2u + dz;
                if (cx >= childTilesX || cz >= childTilesZ)
                    continue;
                const uint32_t childIndex =
                    levelSlots[childLevel][static_cast<size_t>(cz) * childTilesX + cx];
                if (childIndex != 0xFFFFFFFFu)
                    children[i].push_back(childIndex);
            }
        }
    }
    roots.clear();
    for (uint32_t slot : levelSlots[levels - 1u])
    {
        if (slot != 0xFFFFFFFFu)
            roots.push_back(slot);
    }

    vertexCount = static_cast<uint32_t>(allVertices.size());
    indexCount = static_cast<uint32_t>(allIndices.size());
    const VkDeviceSize vertexBytes =
        static_cast<VkDeviceSize>(vertexCount) * sizeof(terrain::TerrainVertex);
    const VkDeviceSize indexBytes =
        static_cast<VkDeviceSize>(indexCount) * sizeof(uint32_t);

    VmaAllocator allocator = device.getVmaAllocator();
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    allocInfo.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;

    bufferInfo.size = vertexBytes;
    bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo, &vertexBuffer,
                        &vertexAllocation, nullptr) != VK_SUCCESS)
    {
        std::cout << "[Terrain] tiles failed | vertex buffer allocation (" << vertexBytes
                  << " bytes)" << std::endl;
        vertexBuffer = VK_NULL_HANDLE;
        vertexAllocation = VK_NULL_HANDLE;
        return false;
    }
    bufferInfo.size = indexBytes;
    bufferInfo.usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo, &indexBuffer,
                        &indexAllocation, nullptr) != VK_SUCCESS)
    {
        std::cout << "[Terrain] tiles failed | index buffer allocation (" << indexBytes
                  << " bytes)" << std::endl;
        indexBuffer = VK_NULL_HANDLE;
        indexAllocation = VK_NULL_HANDLE;
        releaseGpu();
        return false;
    }

    const auto upload = [&](VkBuffer destination, const void* data, VkDeviceSize bytes,
                            bool isIndex) -> bool
    {
        if (bytes == 0)
            return true;
        VkBufferCreateInfo stagingInfo{};
        stagingInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        stagingInfo.size = bytes;
        stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        stagingInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VmaAllocationCreateInfo stagingAllocInfo{};
        stagingAllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        stagingAllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                 VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VkBuffer staging = VK_NULL_HANDLE;
        VmaAllocation stagingAllocation = VK_NULL_HANDLE;
        VmaAllocationInfo stagingInfoOut{};
        if (vmaCreateBuffer(allocator, &stagingInfo, &stagingAllocInfo, &staging,
                            &stagingAllocation, &stagingInfoOut) != VK_SUCCESS)
            return false;
        std::memcpy(stagingInfoOut.pMappedData, data, static_cast<size_t>(bytes));
        VkCommandBuffer cmd = cmdBeginSingleTime(device.getDevice(), commandPool);
        VkBufferCopy region{};
        region.size = bytes;
        vkCmdCopyBuffer(cmd, staging, destination, 1, &region);
        VkBufferMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = isIndex ? VK_ACCESS_INDEX_READ_BIT
                                        : VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = destination;
        barrier.offset = 0;
        barrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 0, nullptr, 1, &barrier,
                             0, nullptr);
        cmdEndSingleTime(device.getDevice(), device.getGraphicsQueue(), commandPool, cmd);
        vmaDestroyBuffer(allocator, staging, stagingAllocation);
        return true;
    };

    if (!upload(vertexBuffer, allVertices.data(), vertexBytes, false) ||
        !upload(indexBuffer, allIndices.data(), indexBytes, true))
    {
        std::cout << "[Terrain] tiles failed | buffer upload" << std::endl;
        releaseGpu();
        return false;
    }
    allVertices.clear();
    allVertices.shrink_to_fit();
    allIndices.clear();
    allIndices.shrink_to_fit();

    wasSplit.assign(tiles.size(), 0u);
    splitScratch.assign(tiles.size(), 0u);
    ready = true;
    hasLastCamera = false;
    ++buildCount;

    const auto endTime = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(endTime - startTime).count();
    std::cout << "[Terrain] tiles ready | tiles=" << tiles.size()
              << " verts=" << vertexCount
              << " indices=" << indexCount
              << " tris=" << (indexCount / 3u)
              << " levels=" << levels
              << " tileCells=" << terrain::TerrainTileScheme::kTileCells
              << " built=" << built
              << " cached=" << cached
              << " failed=" << failed
              << " ms=" << ms
              << " vramMB=" << ((vertexBytes + indexBytes) / (1024.0 * 1024.0))
              << std::endl;
    return true;
}

void TerrainTileSystem::refreshShading(const FrameInfo& frameInfo,
                                       const terrain::TerrainConfig& config,
                                       const terrain::HeightField& field)
{
    shading = Shading{};
    float minY = config.baseHeight + config.heightScale * field.minValue;
    float maxY = config.baseHeight + config.heightScale * field.maxValue;
    if (!(maxY > minY))
    {
        minY = config.baseHeight;
        maxY = config.baseHeight + std::max(config.heightScale, 1e-3f);
    }
    const float waterLevel = frameInfo.settings.waterLevel;
    if (frameInfo.settings.waterEnabled && waterLevel > minY + 0.05f &&
        waterLevel < maxY - 0.5f)
        minY = waterLevel;
    shading.valid = true;
    shading.minY = minY;
    shading.heightRange = std::max(maxY - minY, 1e-4f);
    shading.detailStrength = config.materialDetailStrength;
    shading.uvTiling = config.uvTiling;
    shading.materialStyle = static_cast<uint32_t>(config.surfaceStyle);
    shading.materialSetIndex = config.materialSetIndex;
}

void TerrainTileSystem::updateSelection(const glm::vec3& cameraPosition,
                                        float lodDistanceScale)
{
    selectedTiles.clear();
    if (!ready)
        return;
    std::fill(splitScratch.begin(), splitScratch.end(), 0u);

    const auto distanceToTile = [&](const TileInfo& tile) -> float
    {
        const glm::vec3 closest = glm::clamp(cameraPosition, tile.boundsMin, tile.boundsMax);
        return glm::length(cameraPosition - closest);
    };

    const std::function<void(uint32_t)> visit = [&](uint32_t index)
    {
        const TileInfo& tile = tiles[index];
        if (tile.level > 0u && !children[index].empty())
        {
            const float base = tile.level >= 2u ? kSplitL2ToL1 : kSplitL1ToL0;
            const float threshold =
                base * lodDistanceScale * (wasSplit[index] != 0u ? 1.15f : 1.0f);
            if (distanceToTile(tile) < threshold)
            {
                splitScratch[index] = 1u;
                for (uint32_t child : children[index])
                    visit(child);
                return;
            }
        }
        selectedTiles.push_back(index);
    };
    for (uint32_t root : roots)
        visit(root);
    wasSplit.swap(splitScratch);

    uint32_t lodCounts[3] = { 0, 0, 0 };
    uint64_t indexSum = 0;
    uint64_t tris = 0;
    for (uint32_t index : selectedTiles)
    {
        const TileInfo& tile = tiles[index];
        ++lodCounts[std::min<uint32_t>(tile.level, 2u)];
        indexSum += static_cast<uint64_t>(index) * (index + 1ull);
        tris += tile.indexCount / 3u;
    }
    const uint64_t selectionHash = indexSum ^ (static_cast<uint64_t>(selectedTiles.size()) << 32u);
    if (selectionHash != lastSelectionHash)
    {
        lastSelectionHash = selectionHash;
        lastSelectedCount = static_cast<uint32_t>(selectedTiles.size());
        lastLodCounts[0] = lodCounts[0];
        lastLodCounts[1] = lodCounts[1];
        lastLodCounts[2] = lodCounts[2];
        std::cout << "[Terrain] tiles selected | selected=" << selectedTiles.size()
                  << " lod0Tiles=" << lodCounts[0]
                  << " lod1Tiles=" << lodCounts[1]
                  << " lod2Tiles=" << lodCounts[2]
                  << " tris=" << tris
                  << " camY=" << cameraPosition.y
                  << std::endl;
    }
}

void TerrainTileSystem::prepare(FrameInfo& frameInfo)
{
    if (preparedFrameValid && preparedFrame == frameInfo.frameNumber)
        return;
    preparedFrame = frameInfo.frameNumber;
    preparedFrameValid = true;

    TerrainComponent* terrainComponent = nullptr;
    entt::entity terrainEntity = entt::null;
    for (auto [entity, terrain] : frameInfo.registry.view<TerrainComponent>().each())
    {
        if (frameInfo.registry.all_of<TerrainChunkComponent>(entity))
            continue;
        const RenderTagComponent* tag = frameInfo.registry.try_get<RenderTagComponent>(entity);
        if (tag == nullptr || !tag->isTerrain)
            continue;
        if (!terrain.generated || !terrain.cpuHeightField ||
            terrain.cpuHeightField->heights.empty())
            continue;
        terrainComponent = &terrain;
        terrainEntity = entity;
        break;
    }

    if (terrainComponent == nullptr)
    {
        if (ready || vertexBuffer != VK_NULL_HANDLE)
        {
            releaseGpu();
            ready = false;
            tiles.clear();
            children.clear();
            roots.clear();
            selectedTiles.clear();
            wasSplit.clear();
            splitScratch.clear();
            shading = Shading{};
        }
        hasLastState = false;
        terrainWorldMatrix = glm::mat4(1.0f);
        hasLastTerrainWorld = false;
        return;
    }

    // 地形实体的世界矩阵（顶点/瓦片包围盒都是地形局部坐标）。
    glm::mat4 world(1.0f);
    if (const WorldTransformComponent* wt =
            frameInfo.registry.try_get<WorldTransformComponent>(terrainEntity))
    {
        if (wt->valid)
            world = wt->matrix;
    }
    terrainWorldMatrix = world;
    const bool worldChanged = !hasLastTerrainWorld ||
        glm::distance(glm::vec4(world[3]), glm::vec4(lastTerrainWorld[3])) > 1e-3f ||
        glm::any(glm::greaterThan(glm::abs(glm::vec3(world[0]) - glm::vec3(lastTerrainWorld[0])), glm::vec3(1e-4f))) ||
        glm::any(glm::greaterThan(glm::abs(glm::vec3(world[1]) - glm::vec3(lastTerrainWorld[1])), glm::vec3(1e-4f))) ||
        glm::any(glm::greaterThan(glm::abs(glm::vec3(world[2]) - glm::vec3(lastTerrainWorld[2])), glm::vec3(1e-4f)));

    const terrain::TerrainConfig& generatedConfig = terrainComponent->generatedConfig;
    const terrain::HeightField& field = *terrainComponent->cpuHeightField;
    const terrain::HeightField* fieldPtr = &field;
    const uint32_t revision = static_cast<uint32_t>(terrainComponent->revision);
    const uint64_t streamKey = makeStreamKey(generatedConfig, field);
    const bool changed = !ready || !hasLastState || lastField != fieldPtr ||
                         lastRevision != revision || lastStreamKey != streamKey;
    if (changed)
    {
        if (!rebuild(generatedConfig, field))
            ready = false;
        hasLastState = true;
        lastField = fieldPtr;
        lastRevision = revision;
        lastStreamKey = streamKey;
        hasLastCamera = false;
    }

    if (!ready)
        return;

    // Shading uses the live config (surface style / material set can change without
    // regenerating the height field).
    refreshShading(frameInfo, terrainComponent->config, field);

    glm::vec3 cameraPosition(0.0f);
    if (frameInfo.cameraTransform != nullptr)
        cameraPosition = glm::vec3(frameInfo.cameraTransform->getTranslation());
    // 选择用相机在地形局部空间里的位置（与瓦片包围盒同一坐标系）。
    cameraPosition = glm::vec3(glm::inverse(terrainWorldMatrix) * glm::vec4(cameraPosition, 1.0f));
    const float lodDistanceScale =
        std::clamp(terrainComponent->config.lodDistanceScale, 0.05f, 8.0f);
    if (worldChanged)
        hasLastCamera = false;
    lastTerrainWorld = world;
    hasLastTerrainWorld = true;
    if (!hasLastCamera || lodDistanceScale != lastLodDistanceScale ||
        glm::distance(cameraPosition, lastCameraPosition) > 0.5f)
    {
        updateSelection(cameraPosition, lodDistanceScale);
        lastCameraPosition = cameraPosition;
        lastLodDistanceScale = lodDistanceScale;
        hasLastCamera = true;
    }
}

void TerrainTileSystem::gatherVisible(const glm::mat4& viewProjection,
                                      std::vector<uint32_t>& out) const
{
    out.clear();
    if (!ready || selectedTiles.empty())
        return;
    const render::SubMeshCuller culler(viewProjection);
    const glm::mat4 identity(1.0f);
    for (uint32_t index : selectedTiles)
    {
        const TileInfo& tile = tiles[index];
        if (culler.intersects(tile.boundsMin, tile.boundsMax, identity))
            out.push_back(index);
    }
}