#include "Scene/Scene.h"
#include "AssetPaths.h"
#include "RHI/Texture.h"
#include "RHI/CommandUtils.h"
#include "Scene/GLTFLoader.h"
#include "Scene/FeatureComponents.h"
#include "Scene/NativeComponents.h"
#include "Scene/SceneComponents.h"
#include "Scene/CharacterCollision.h"
#include "Scene/CharacterSimulation.h"
#include "Render/TerrainMaterial.h"
#include "Render/TerrainComputeGenerator.h"
#include "Render/SubMeshCulling.h"
#include "Terrain/TerrainHeightField.h"
#include "Terrain/TerrainMeshBuilder.h"
#include "Terrain/TerrainBrush.h"
#include <glm/gtc/matrix_inverse.hpp>
#include "Terrain/TerrainSelfTest.h"
#include "Core/JobSystem.h"
#include <unordered_map>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

#include "Scene/SceneInternal.h"

bool Scene::buildTerrainModelFromHeightField(
    const terrain::TerrainConfig& config,
    const std::shared_ptr<terrain::HeightField>& heightField,
    std::shared_ptr<Model>& outModel,
    uint32_t& outVertexCount,
    uint32_t& outIndexCount,
    double& outGenerationMs,
    std::string& errorMessage,
    bool* outMeshGeneratedOnGpu)
{
    outModel.reset();
    outVertexCount = 0;
    outIndexCount = 0;
    outGenerationMs = 0.0;
    errorMessage.clear();
    if (outMeshGeneratedOnGpu)
        *outMeshGeneratedOnGpu = false;

    if (!device)
    {
        errorMessage = "scene is not initialized";
        return false;
    }
    if (!heightField)
    {
        errorMessage = "terrain heightfield is missing";
        return false;
    }

    // B17：paint 掩码只有 CPU 顶点色通路读得到，画过材质的地形强制走 CPU 建网格，
    // 否则笔刷在画面上看不到任何变化。
    const bool gpuMeshEligible = terrainGpuMeshBuilder &&
        terrainGpuMeshBuilder->supports(config) &&
        !(heightField && heightField->hasPaint());
    if (gpuMeshEligible)
    {
        TerrainGpuMeshBuildResult gpuMesh;
        std::string gpuMeshError;
        if (terrainGpuMeshBuilder->build(config, *heightField, gpuMesh, gpuMeshError))
        {
            try
            {
                outModel = Model::createFromGpuMesh(
                    *device,
                    gpuMesh.vertexBuffer, gpuMesh.vertexAllocation,
                    gpuMesh.vertexCount,
                    gpuMesh.indexBuffer, gpuMesh.indexAllocation,
                    gpuMesh.indexCount,
                    std::move(gpuMesh.subMeshes),
                    // F2-e: terrain picking uses the height field, so the CPU
                    // vertex mirror is never retained (saves ~38 KB per chunk at 33x33).
                    std::vector<glm::vec3>{},
                    std::vector<uint32_t>{},
                    gpuMesh.boundsMin, gpuMesh.boundsMax,
                    gpuMesh.uvMin, gpuMesh.uvMax, gpuMesh.uvValid);
            }
            catch (...)
            {
                if (gpuMesh.vertexBuffer != VK_NULL_HANDLE)
                    vmaDestroyBuffer(device->getVmaAllocator(),
                                     gpuMesh.vertexBuffer,
                                     gpuMesh.vertexAllocation);
                if (gpuMesh.indexBuffer != VK_NULL_HANDLE)
                    vmaDestroyBuffer(device->getVmaAllocator(),
                                     gpuMesh.indexBuffer,
                                     gpuMesh.indexAllocation);
                throw;
            }

            outVertexCount = gpuMesh.vertexCount;
            outIndexCount = gpuMesh.indexCount;
            outGenerationMs = gpuMesh.assemblyMs;
            if (outMeshGeneratedOnGpu)
                *outMeshGeneratedOnGpu = true;
            return true;
        }

        static bool reportedGpuMeshFallback = false;
        if (!reportedGpuMeshFallback)
        {
            reportedGpuMeshFallback = true;
            std::cout << "[Terrain] GPU mesh assembly failed; CPU fallback | "
                      << gpuMeshError << "\n";
        }
    }

    const auto meshStart = std::chrono::steady_clock::now();
    terrain::TerrainMeshData terrainMesh;
    if (!buildTerrainMeshFromHeightField(config, *heightField, terrainMesh, errorMessage))
        return false;
    const double meshGenerationMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - meshStart).count();

    double uploadMs = 0.0;
    if (!uploadTerrainMesh(*device, commandPool, terrainMesh, outModel,
                           outVertexCount, outIndexCount, uploadMs, errorMessage))
        return false;

    outGenerationMs = meshGenerationMs + uploadMs;
    return true;
}

bool Scene::buildTerrainModel(const terrain::TerrainConfig& config,
                              std::shared_ptr<Model>& outModel,
                              uint32_t& outVertexCount,
                              uint32_t& outIndexCount,
                              double& outGenerationMs,
                              std::string& errorMessage,
                              std::shared_ptr<terrain::HeightField>* outHeightField,
                              bool* outMeshGeneratedOnGpu)
{
    outModel.reset();
    outVertexCount = 0;
    outIndexCount = 0;
    outGenerationMs = 0.0;
    errorMessage.clear();
    if (outMeshGeneratedOnGpu)
        *outMeshGeneratedOnGpu = false;
    if (outHeightField)
        outHeightField->reset();

    if (!device)
    {
        errorMessage = "scene is not initialized";
        return false;
    }

    std::shared_ptr<terrain::HeightField> heightField;
    double heightGenerationMs = 0.0;
    if (!generateTerrainHeightField(config, heightField, heightGenerationMs,
                                    errorMessage, nullptr,
                                    terrainComputeGenerator.get()))
        return false;

    double meshGenerationMs = 0.0;
    if (!buildTerrainModelFromHeightField(config, heightField, outModel,
                                          outVertexCount, outIndexCount,
                                          meshGenerationMs, errorMessage,
                                          outMeshGeneratedOnGpu))
        return false;

    outGenerationMs = heightGenerationMs + meshGenerationMs;
    if (outHeightField)
        *outHeightField = std::move(heightField);
    return true;
}

bool Scene::selfTestTerrainCompute(std::string& errorMessage)
{
    errorMessage.clear();
    if (!terrainComputeGenerator || !terrainComputeGenerator->isAvailable())
    {
        errorMessage = "GPU terrain compute generator is unavailable";
        return false;
    }

    terrain::TerrainConfig config;
    config.seed = 424242u;
    config.resolutionX = 33u;
    config.resolutionZ = 33u;
    config.sizeX = 40.0f;
    config.sizeZ = 36.0f;
    config.sampleOriginX = 137.5f;
    config.sampleOriginZ = -88.25f;
    config.heightScale = 8.0f;
    config.octaveCount = 4u;
    config.ridgeWeight = 0.35f;
    config.detailWeight = 0.22f;
    config.islandWeight = 0.6f;
    config.islandRadius = 0.55f;
    config.edgeFalloff = 0.4f;
    config.heightCurve = 1.2f;

    terrain::HeightField cpuField;
    if (!cpuField.build(config, errorMessage))
        return false;

    terrain::HeightField gpuField;
    if (!terrainComputeGenerator->generate(config, gpuField, errorMessage))
        return false;

    if (cpuField.width != gpuField.width || cpuField.height != gpuField.height ||
        cpuField.heights.size() != gpuField.heights.size())
    {
        errorMessage = "GPU heightfield dimensions mismatch";
        return false;
    }

    float maxDifference = 0.0f;
    for (size_t i = 0; i < cpuField.heights.size(); ++i)
        maxDifference = std::max(maxDifference,
            std::abs(cpuField.heights[i] - gpuField.heights[i]));

    if (maxDifference > 5e-4f)
    {
        errorMessage = "GPU/CPU heightfield mismatch: maxDiff=" +
            std::to_string(maxDifference);
        return false;
    }

    std::cout << "[Terrain] GPU compute heightfield selfTest PASS | grid="
              << config.resolutionX << "x" << config.resolutionZ
              << " maxDiff=" << maxDifference << "\n";

    if (!terrainGpuMeshBuilder || !terrainGpuMeshBuilder->isAvailable())
    {
        errorMessage = "GPU terrain mesh builder is unavailable";
        return false;
    }
    if (!terrainGpuMeshBuilder->selfTest(errorMessage))
        return false;
    return true;
}

bool Scene::ensureTerrainMaterialSet(uint32_t materialSetIndex,
                                     std::string& errorMessage)
{
    if (!terrainMaterial)
    {
        errorMessage = "terrain material library is not initialized";
        return false;
    }
    return terrainMaterial->ensureMaterialSet(materialSetIndex, errorMessage);
}

bool Scene::ensureTerrainMaterialSetFromDirectory(uint32_t materialSetIndex,
                                                  const std::string& directoryOverride,
                                                  std::string& errorMessage)
{
    if (!terrainMaterial)
    {
        errorMessage = "terrain material library is not initialized";
        return false;
    }
    return terrainMaterial->ensureMaterialSetFromDirectory(
        materialSetIndex, directoryOverride, errorMessage);
}

TerrainMaterial::Stats Scene::getTerrainMaterialStats() const
{
    return terrainMaterial ? terrainMaterial->getStats() : TerrainMaterial::Stats{};
}

entt::entity Scene::createTerrainEntity(const terrain::TerrainConfig& config,
                                        const std::string& name,
                                        const glm::vec3& spawnPosition)
{
    if (!device)
        return entt::null;

    std::string materialError;
    if (!ensureTerrainMaterialSet(config.materialSetIndex, materialError))
    {
        std::cerr << "[Scene] createTerrainEntity material set failed: "
                  << materialError << "\n";
        return entt::null;
    }

    std::shared_ptr<Model> model;
    std::shared_ptr<terrain::HeightField> heightField;
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;
    double generationMs = 0.0;
    bool meshGeneratedOnGpu = false;
    std::string errorMessage;
    if (!buildTerrainModel(config, model, vertexCount, indexCount,
                           generationMs, errorMessage, &heightField,
                           &meshGeneratedOnGpu) || !model)
    {
        std::cerr << "[Scene] createTerrainEntity failed: " << errorMessage << "\n";
        return entt::null;
    }

    const entt::entity entity = createTransformEntity(registry);
    markTransformDirty(entity);
    registry.get<TransformComponent>(entity).setTranslation(spawnPosition);
    registry.emplace<NameComponent>(entity, NameComponent{ name });
    registry.emplace<MeshComponent>(entity, MeshComponent{ model });

    RenderTagComponent tag;
    tag.isTerrain = true;
    registry.emplace<RenderTagComponent>(entity, tag);

    TerrainComponent terrainComponent;
    terrainComponent.config = config;
    terrainComponent.generatedConfig = config;
    terrainComponent.revision = 1;
    terrainComponent.vertexCount = vertexCount;
    terrainComponent.indexCount = indexCount;
    terrainComponent.lastGenerationMs = generationMs;
    terrainComponent.generated = true;
    terrainComponent.meshGeneratedOnGpu = meshGeneratedOnGpu;
    terrainComponent.cpuHeightField = std::move(heightField);
    terrainComponent.generationBackend =
        (terrainComponent.cpuHeightField->generatedOnGpu
            ? (meshGeneratedOnGpu ? "GPU height + GPU mesh" : "GPU height")
            : (meshGeneratedOnGpu ? "GPU mesh" : "CPU fallback"));
    registry.emplace<TerrainComponent>(entity, std::move(terrainComponent));

    setModelBounds(registry, entity, model, &dirtySpatialEntities);
    attachDirtyTracking(entity);
    refreshTransformsAndVisibility();
    return entity;
}

entt::entity Scene::createTerrainEntityAsync(const terrain::TerrainConfig& config,
                                             const std::string& name,
                                             const glm::vec3& spawnPosition,
                                             TerrainGenerationCallback onComplete)
{
    if (!device || !jobSystem)
        return entt::null;

    std::string validationError;
    if (!config.validate(validationError))
    {
        std::cerr << "[Scene] createTerrainEntityAsync invalid config: " << validationError << std::endl;
        return entt::null;
    }

    std::string materialError;
    if (!ensureTerrainMaterialSet(config.materialSetIndex, materialError))
    {
        std::cerr << "[Scene] createTerrainEntityAsync material set failed: "
                  << materialError << std::endl;
        return entt::null;
    }

    const entt::entity entity = createTransformEntity(registry);
    markTransformDirty(entity);
    registry.get<TransformComponent>(entity).setTranslation(spawnPosition);
    registry.emplace<NameComponent>(entity, NameComponent{ name });

    RenderTagComponent tag;
    tag.isTerrain = true;
    registry.emplace<RenderTagComponent>(entity, tag);

    TerrainComponent terrainComponent;
    terrainComponent.config = config;
    terrainComponent.generatedConfig = config;
    terrainComponent.revision = 0;
    terrainComponent.generated = false;
    terrainComponent.generating = true;
    terrainComponent.generationBackend = "pending (async)";
    registry.emplace<TerrainComponent>(entity, std::move(terrainComponent));

    attachDirtyTracking(entity);

    if (!requestRegenerateTerrain(entity, std::move(onComplete)))
    {
        // 作业系统提交失败：实体留在场景里但永远是空的，直接撤掉更干净。
        destroyEntity(entity);
        return entt::null;
    }

    refreshTransformsAndVisibility();
    return entity;
}

entt::entity Scene::createStreamingTerrain(const terrain::TerrainConfig& chunkConfig,
                                            int32_t loadRadius,
                                            uint32_t maxLoadsPerFrame,
                                            const std::string& name)
{
    if (!device)
        return entt::null;

    terrain::TerrainConfig config = chunkConfig;
    config.chunkGridX = 1u;
    config.chunkGridZ = 1u;
    config.localColorRange = false;

    std::string validationError;
    if (!config.validate(validationError))
    {
        std::cerr << "[Scene] createStreamingTerrain failed: " << validationError << "\n";
        return entt::null;
    }

    std::string materialError;
    if (!ensureTerrainMaterialSet(config.materialSetIndex, materialError))
    {
        std::cerr << "[Scene] createStreamingTerrain material set failed: "
                  << materialError << "\n";
        return entt::null;
    }

    if (terrainStreamingEntity != entt::null && registry.valid(terrainStreamingEntity))
        destroyEntity(terrainStreamingEntity);

    // F2-h: size the mesh arena for the whole ring instead of the default
    // radius-12 budget. Chunks are destroyed above, so every slice has been
    // returned already and the old arena can be dropped safely.
    const int32_t resolvedRadius = std::clamp<int32_t>(loadRadius, 1, kMaxTerrainStreamingRadius);
    const uint64_t ringChunks = static_cast<uint64_t>(2 * resolvedRadius + 1) *
                                static_cast<uint64_t>(2 * resolvedRadius + 1);
    // 每个 chunk 的顶点/索引预算按真实分辨率与 LOD 数推导（与
    // TerrainGpuMeshBuilder::computeLayout 同一套公式），高分辨率 chunk 不再低估。
    const auto innerSegments = [](uint32_t span, uint32_t step) -> uint32_t
    {
        if (span == 0u)
            return 1u;
        return std::clamp((span + step / 2u) / step, 1u, span);
    };
    const uint32_t chunkCellsX = config.resolutionX - 1u;
    const uint32_t chunkCellsZ = config.resolutionZ - 1u;
    const uint32_t chunkLodCount = std::clamp(config.lodLevelCount, 1u, 3u);
    uint64_t vertsPerChunk = 0u;
    uint64_t idxPerChunk = 0u;
    for (uint32_t lod = 0u; lod < chunkLodCount; ++lod)
    {
        const uint32_t step = 1u << lod;
        const uint32_t outerRing = 2u * (chunkCellsX + chunkCellsZ);
        uint32_t surfaceVerts = 0u;
        uint32_t surfaceIdx = 0u;
        if (chunkCellsX > 2u * step && chunkCellsZ > 2u * step)
        {
            const uint32_t innerX = innerSegments(chunkCellsX - 2u * step, step);
            const uint32_t innerZ = innerSegments(chunkCellsZ - 2u * step, step);
            surfaceVerts = static_cast<uint32_t>((innerX + 1u) * (innerZ + 1u)) + outerRing;
            surfaceIdx = innerX * innerZ * 6u +
                2u * (chunkCellsX + chunkCellsZ + innerX + innerZ) * 3u;
        }
        else
        {
            surfaceVerts = (chunkCellsX + 1u) * (chunkCellsZ + 1u);
            surfaceIdx = chunkCellsX * chunkCellsZ * 6u;
        }
        vertsPerChunk += surfaceVerts + (config.skirtsEnabled ? outerRing : 0u);
        idxPerChunk += surfaceIdx + (config.skirtsEnabled ? outerRing * 6u : 0u);
    }
    const uint32_t wantVertices = static_cast<uint32_t>(
        std::min<uint64_t>(ringChunks * vertsPerChunk, 8000000ull));
    const uint32_t wantIndices = static_cast<uint32_t>(
        std::min<uint64_t>(ringChunks * idxPerChunk, 42000000ull));
    if (terrainMeshArena && device)
    {
        const uint32_t haveVertices = terrainMeshArena->getVertexCapacity();
        const uint32_t haveIndices = terrainMeshArena->getIndexCapacity();
        if (wantVertices > haveVertices || wantIndices > haveIndices)
        {
            // Rendering code keeps a raw pointer to the arena, so grow it in place.
            terrainMeshArena->reconfigure(wantVertices, wantIndices);
            std::cout << "[Terrain] mesh arena resized | radius=" << resolvedRadius
                      << " chunks=" << ringChunks
                      << " vertexCapacity=" << wantVertices
                      << " indexCapacity=" << wantIndices
                      << " perChunkVerts=" << vertsPerChunk
                      << " perChunkIndices=" << idxPerChunk << std::endl;
        }
    }

    const entt::entity manager = createTransformEntity(registry);
    attachDirtyTracking(manager);
    registry.emplace<NameComponent>(manager, NameComponent{ name });

    TerrainStreamingComponent streaming;
    streaming.chunkConfig = config;
    streaming.loadRadius = std::clamp<int32_t>(loadRadius, 1, kMaxTerrainStreamingRadius);
    streaming.unloadPadding = 1;
    streaming.maxLoadsPerFrame = std::clamp<uint32_t>(
        maxLoadsPerFrame, 1u, kMaxTerrainStreamingLoadsPerFrame);
    registry.emplace<TerrainStreamingComponent>(manager, streaming);

    terrainStreamingEntity = manager;
    lastStreamingUpdateMs = 0.0;
    maxStreamingUpdateMs = 0.0;
    refreshStreamingTerrain();
    return manager;
}

bool Scene::hasStreamingTerrain() const
{
    return terrainStreamingEntity != entt::null &&
           registry.valid(terrainStreamingEntity) &&
           registry.any_of<TerrainStreamingComponent>(terrainStreamingEntity);
}

uint32_t Scene::getInFlightTerrainGpuRequests() const
{
    return terrainComputeGenerator ? terrainComputeGenerator->inFlightCount() : 0u;
}

void Scene::queryTerrainChunksInRegionRange(int32_t minRegionX, int32_t minRegionZ,
                                            int32_t maxRegionX, int32_t maxRegionZ,
                                            std::vector<entt::entity>& outEntities) const
{
    spatialIndex.queryRegionRange(minRegionX, minRegionZ, maxRegionX, maxRegionZ,
                                  outEntities);
    outEntities.erase(
        std::remove_if(outEntities.begin(), outEntities.end(),
                       [this](entt::entity entity)
                       {
                           if (!registry.valid(entity))
                               return true;
                           const auto* chunk = registry.try_get<TerrainChunkComponent>(entity);
                           if (!chunk)
                               return true;
                           return chunk->world != entt::null &&
                                  terrainStreamingEntity != entt::null &&
                                  chunk->world != terrainStreamingEntity;
                       }),
        outEntities.end());
}

void Scene::queryTerrainChunksInRegion(int32_t regionX, int32_t regionZ,
                                       std::vector<entt::entity>& outEntities) const
{
    queryTerrainChunksInRegionRange(regionX, regionZ, regionX, regionZ, outEntities);
}

entt::entity Scene::resolveTerrainChunkOwner(entt::entity entity) const
{
    if (!registry.valid(entity))
        return entt::null;
    if (const auto* chunk = registry.try_get<TerrainChunkComponent>(entity))
    {
        if (chunk->world != entt::null && registry.valid(chunk->world))
            return chunk->world;
    }
    return entity;
}

entt::entity Scene::resolveVoxelChunkOwner(entt::entity entity) const
{
    if (!registry.valid(entity))
        return entt::null;
    if (const auto* chunk = registry.try_get<VoxelChunkComponent>(entity))
    {
        if (chunk->world != entt::null && registry.valid(chunk->world))
            return chunk->world;
    }
    return entity;
}

bool Scene::adoptStreamingTerrainManager(entt::entity entity)
{
    if (!registry.valid(entity) ||
        !registry.any_of<TerrainStreamingComponent>(entity))
        return false;
    if (terrainStreamingEntity != entt::null &&
        terrainStreamingEntity != entity &&
        registry.valid(terrainStreamingEntity))
        return false;

    terrainStreamingEntity = entity;
    streamingTerrainChunks.clear();
    pendingStreamingTerrainChunks.clear();
    lastStreamingUpdateMs = 0.0;
    maxStreamingUpdateMs = 0.0;
    refreshStreamingTerrain();
    return true;
}

void Scene::setStreamingTerrainBudget(float milliseconds)
{
    if (terrainStreamingEntity == entt::null || !registry.valid(terrainStreamingEntity))
        return;
    if (TerrainStreamingComponent* streaming =
            registry.try_get<TerrainStreamingComponent>(terrainStreamingEntity))
        streaming->maxUpdateMs = std::max(0.0f, milliseconds);
}

void Scene::rebaseWorldOrigin(const glm::vec3& delta)
{
if (delta.x == 0.0f && delta.y == 0.0f && delta.z == 0.0f)
return;

// 1) Everything in the registry stores local coordinates, so shifting all of
// them at once keeps the world looking identical.
auto transforms = registry.view<TransformComponent>();
for (entt::entity entity : transforms)
{
TransformComponent& transform = transforms.get<TransformComponent>(entity);
transform.setTranslation(transform.getTranslation() - delta);
markTransformDirty(entity);
}

// 2) The camera controller caches absolute smoothing state.
cameraController.offsetWorldPosition(delta);

// 3) Streamed chunks are keyed by integer chunk indices; the shift is snapped
// to whole chunks so the keys stay integral.
float chunkSizeX = 32.0f;
float chunkSizeZ = 32.0f;
if (terrainStreamingEntity != entt::null)
{
if (auto* streaming = registry.try_get<TerrainStreamingComponent>(terrainStreamingEntity))
{
if (streaming->chunkConfig.sizeX > 0.0f)
chunkSizeX = streaming->chunkConfig.sizeX;
if (streaming->chunkConfig.sizeZ > 0.0f)
chunkSizeZ = streaming->chunkConfig.sizeZ;
}
}
const int32_t chunkDeltaX = static_cast<int32_t>(std::llround(
static_cast<double>(delta.x) / static_cast<double>(chunkSizeX)));
const int32_t chunkDeltaZ = static_cast<int32_t>(std::llround(
static_cast<double>(delta.z) / static_cast<double>(chunkSizeZ)));
if (chunkDeltaX != 0 || chunkDeltaZ != 0)
{
    std::unordered_map<TerrainChunkCoord, entt::entity, TerrainChunkCoordHash> rekeyedChunks;
    rekeyedChunks.reserve(streamingTerrainChunks.size());
    for (const auto& [coord, entity] : streamingTerrainChunks)
    {
        if (!registry.valid(entity))
            continue;
        int64_t chunkX = coord.x - chunkDeltaX;
        int64_t chunkZ = coord.z - chunkDeltaZ;
        if (TerrainChunkComponent* chunk = registry.try_get<TerrainChunkComponent>(entity))
        {
            chunk->chunkX -= chunkDeltaX;
            chunk->chunkZ -= chunkDeltaZ;
            chunkX = chunk->chunkX;
            chunkZ = chunk->chunkZ;
        }
        rekeyedChunks[terrainChunkCoord(chunkX, chunkZ)] = entity;
    }
    streamingTerrainChunks.swap(rekeyedChunks);

    std::unordered_set<TerrainChunkCoord, TerrainChunkCoordHash> rekeyedPending;
    rekeyedPending.reserve(pendingStreamingTerrainChunks.size());
    for (const TerrainChunkCoord& coord : pendingStreamingTerrainChunks)
    {
        rekeyedPending.insert(
            terrainChunkCoord(coord.x - chunkDeltaX, coord.z - chunkDeltaZ));
    }
    pendingStreamingTerrainChunks.swap(rekeyedPending);
}

// 4) The absolute origin accumulates in double; float only carries the local
// coordinates near the origin.
worldOrigin += glm::dvec3(delta);
++originRebaseCount;

std::cout << "[Origin] rebased | delta=(" << delta.x << ", " << delta.y << ", " << delta.z
<< ") origin=(" << worldOrigin.x << ", " << worldOrigin.y << ", " << worldOrigin.z
<< ") rebases=" << originRebaseCount << std::endl;
}

bool Scene::maybeRebaseWorldOrigin()
{
const glm::vec3 local = getCameraTransform().getTranslation();
const float horizontal = std::sqrt(local.x * local.x + local.z * local.z);
maxLocalCameraDistance = std::max(maxLocalCameraDistance, horizontal);

if (!engineSettings.originRebaseEnabled)
return false;

const float threshold = std::max(64.0f, engineSettings.originRebaseThreshold);
if (horizontal < threshold)
return false;

float stepX = 32.0f;
float stepZ = 32.0f;
if (terrainStreamingEntity != entt::null)
{
if (auto* streaming = registry.try_get<TerrainStreamingComponent>(terrainStreamingEntity))
{
if (streaming->chunkConfig.sizeX > 0.0f)
stepX = streaming->chunkConfig.sizeX;
if (streaming->chunkConfig.sizeZ > 0.0f)
stepZ = streaming->chunkConfig.sizeZ;
}
}

const float deltaX = std::floor(local.x / stepX) * stepX;
const float deltaZ = std::floor(local.z / stepZ) * stepZ;
if (deltaX == 0.0f && deltaZ == 0.0f)
return false;

rebaseWorldOrigin(glm::vec3(deltaX, 0.0f, deltaZ));
return true;
}

void Scene::refreshStreamingTerrain()
{
    const auto start = std::chrono::steady_clock::now();
    streamingLoadsLastFrame = 0;
    streamingUnloadsLastFrame = 0;
    updateTerrainStreaming();
    const double elapsedMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    lastStreamingUpdateMs = elapsedMs;
    maxStreamingUpdateMs = std::max(maxStreamingUpdateMs, elapsedMs);
}

void Scene::updateTerrainStreaming()
{
    if (terrainStreamingEntity == entt::null)
        return;
    if (!registry.valid(terrainStreamingEntity))
    {
        terrainStreamingEntity = entt::null;
        streamingTerrainChunks.clear();
        pendingStreamingTerrainChunks.clear();
        return;
    }

    const TerrainStreamingComponent* streaming =
        registry.try_get<TerrainStreamingComponent>(terrainStreamingEntity);
    if (!streaming || !streaming->enabled)
        return;

    const float chunkSizeX = streaming->chunkConfig.sizeX;
    const float chunkSizeZ = streaming->chunkConfig.sizeZ;
    if (chunkSizeX <= 0.0f || chunkSizeZ <= 0.0f)
        return;

    // B-06: keep the coarse region grid aligned with the streaming chunk grid.
    // setRegionSize() rebuilds existing buckets, so this is safe mid-stream.
    const float regionSize = std::max(chunkSizeX, chunkSizeZ);
    if (std::abs(spatialIndex.getRegionSize() - regionSize) > 1.0e-4f)
        spatialIndex.setRegionSize(regionSize);

    const glm::vec3 focus = getCameraTransform().getTranslation();
    const int64_t centerX = static_cast<int64_t>(std::floor(focus.x / chunkSizeX));
    const int64_t centerZ = static_cast<int64_t>(std::floor(focus.z / chunkSizeZ));
    const int32_t radius = std::clamp(streaming->loadRadius, 1,
                                      kMaxTerrainStreamingRadius);
    const int32_t unloadRadius = radius + std::max(0, streaming->unloadPadding);

    // F2 收尾：稳态早退。
    //
    // 这趟扫描每帧要做 ~(2r+1)^2 次 map 查找、排序候选，再逐个检查已有 chunk；
    // 半径 24（2401 块）时实测约 70 us/帧，是 Scene::update() 里最大的一项。
    // 但相机还停在同一个 chunk 里、环也填满、没有待办任务时，这一帧不可能有
    // 任何 chunk 生命周期的变化，所以整趟可以跳过。
    const size_t ringChunks = static_cast<size_t>(2 * static_cast<int64_t>(radius) + 1) *
                              static_cast<size_t>(2 * static_cast<int64_t>(radius) + 1);
    if (centerX == lastStreamingCenterX && centerZ == lastStreamingCenterZ &&
        radius == lastStreamingRadius && pendingStreamingTerrainChunks.empty() &&
        streamingTerrainChunks.size() == ringChunks)
    {
        return;
    }
    lastStreamingCenterX = centerX;
    lastStreamingCenterZ = centerZ;
    lastStreamingRadius = radius;

    // Retire chunks beyond the hysteresis ring and notice completed/failed
    // asynchronous jobs. Destroying an entity also erases it from the map, so
    // defer those calls until this iteration has finished.
    std::vector<entt::entity> chunksToDestroy;
    for (auto it = streamingTerrainChunks.begin(); it != streamingTerrainChunks.end();)
    {
        const TerrainChunkCoord key = it->first;
        const entt::entity entity = it->second;
        if (!registry.valid(entity))
        {
            pendingStreamingTerrainChunks.erase(key);
            it = streamingTerrainChunks.erase(it);
            continue;
        }

        const int64_t x = key.x;
        const int64_t z = key.z;
        const int64_t dxAbs = x > centerX ? x - centerX : centerX - x;
        const int64_t dzAbs = z > centerZ ? z - centerZ : centerZ - z;
        const int64_t distance = std::max(dxAbs, dzAbs);
        if (distance > unloadRadius)
        {
            pendingStreamingTerrainChunks.erase(key);
            chunksToDestroy.push_back(entity);
            ++it;
            continue;
        }

        if (pendingStreamingTerrainChunks.erase(key) > 0u)
        {
            const TerrainComponent* terrain = registry.try_get<TerrainComponent>(entity);
            if (terrain && terrain->generating)
            {
                pendingStreamingTerrainChunks.insert(key);
            }
            else if (!terrain || !terrain->generated)
            {
                const std::string reason = terrain ? terrain->lastError
                                                   : std::string("missing TerrainComponent");
                std::cerr << "[Scene] streamed terrain chunk generation failed | key="
                          << x << "," << z << " | " << reason << "\n";
                chunksToDestroy.push_back(entity);
                ++it;
                continue;
            }
        }
        ++it;
    }
    for (entt::entity entity : chunksToDestroy)
        destroyEntity(entity);
    if (!chunksToDestroy.empty())
    {
        streamingUnloadsLastFrame += static_cast<uint32_t>(chunksToDestroy.size());
        streamingChunksUnloadedTotal += chunksToDestroy.size();
    }

    struct Candidate
    {
        int64_t x;
        int64_t z;
        TerrainChunkCoord key;
        float distance2;
    };
    std::vector<Candidate> candidates;
    const float focusChunkX = focus.x / chunkSizeX - 0.5f;
    const float focusChunkZ = focus.z / chunkSizeZ - 0.5f;
    for (int64_t dz = -static_cast<int64_t>(radius); dz <= static_cast<int64_t>(radius); ++dz)
    {
        for (int64_t dx = -static_cast<int64_t>(radius);
             dx <= static_cast<int64_t>(radius); ++dx)
        {
            const int64_t x = centerX + dx;
            const int64_t z = centerZ + dz;
            const TerrainChunkCoord key = terrainChunkCoord(x, z);
            if (streamingTerrainChunks.find(key) != streamingTerrainChunks.end())
                continue;
            const float ox = static_cast<float>(x) - focusChunkX;
            const float oz = static_cast<float>(z) - focusChunkZ;
            candidates.push_back(Candidate{ x, z, key, ox * ox + oz * oz });
        }
    }
    std::sort(candidates.begin(), candidates.end(),
        [](const Candidate& a, const Candidate& b)
        {
            return a.distance2 < b.distance2;
        });

    uint32_t issued = 0;
    bool budgetExhausted = false;
    const auto budgetStart = std::chrono::steady_clock::now();
    for (const Candidate& candidate : candidates)
    {
        if (issued >= streaming->maxLoadsPerFrame)
            break;
        // F2-d: a single slow frame must not try to spawn the whole ring.
        if (issued > 0u && streaming->maxUpdateMs > 0.0f)
        {
            const double spentMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - budgetStart).count();
            if (spentMs >= static_cast<double>(streaming->maxUpdateMs))
            {
                budgetExhausted = true;
                break;
            }
        }

        terrain::TerrainConfig config = streaming->chunkConfig;
        config.chunkGridX = 1u;
        config.chunkGridZ = 1u;
        config.localColorRange = false;
        const float centerWorldX = static_cast<float>(
            (static_cast<double>(candidate.x) + 0.5) * static_cast<double>(chunkSizeX));
        const float centerWorldZ = static_cast<float>(
            (static_cast<double>(candidate.z) + 0.5) * static_cast<double>(chunkSizeZ));
        // F2-c: sampleOrigin is the absolute noise anchor, not a local
        // coordinate. Keeping it absolute means chunks generated after a
        // rebase still match their neighbours generated before it.
        config.sampleOriginX = worldOrigin.x + static_cast<double>(centerWorldX);
        config.sampleOriginZ = worldOrigin.z + static_cast<double>(centerWorldZ);

        std::string configError;
        if (!config.validate(configError))
        {
            std::cerr << "[Scene] streamed terrain config invalid | " << configError << "\n";
            continue;
        }

        const entt::entity entity = createTransformEntity(registry);
        attachDirtyTracking(entity);
        registry.get<TransformComponent>(entity).setTranslation(
            glm::vec3(centerWorldX, 0.0f, centerWorldZ));
        registry.emplace<NameComponent>(entity,
            NameComponent{ "TerrainChunk_" + std::to_string(candidate.x) + "_" +
                           std::to_string(candidate.z) });

        TerrainComponent terrain;
        terrain.config = config;
        terrain.generatedConfig = config;
        terrain.generationBackend = "pending";
        registry.emplace<TerrainComponent>(entity, std::move(terrain));
        RenderTagComponent tag;
        tag.isTerrain = true;
        registry.emplace<RenderTagComponent>(entity, tag);
        registry.emplace<TerrainChunkComponent>(entity,
            TerrainChunkComponent{ terrainStreamingEntity, candidate.x, candidate.z });
        markTransformDirty(entity);

        ++issued;
        if (!requestRegenerateTerrain(entity))
        {
            const auto* failed = registry.try_get<TerrainComponent>(entity);
            std::cerr << "[Scene] streamed terrain request failed | key="
                      << candidate.x << "," << candidate.z;
            if (failed)
                std::cerr << " | " << failed->lastError;
            std::cerr << "\n";
            destroyEntity(entity);
            continue;
        }

        streamingTerrainChunks.emplace(candidate.key, entity);
        ++streamingLoadsLastFrame;
        ++streamingChunksLoadedTotal;
        pendingStreamingTerrainChunks.insert(candidate.key);
    }
    if (budgetExhausted)
        ++streamingBudgetHits;
}

bool Scene::regenerateTerrain(entt::entity entity, std::string& errorMessage)
{
    if (!registry.valid(entity))
    {
        errorMessage = "invalid terrain entity";
        return false;
    }

    TerrainComponent* terrainComponent = registry.try_get<TerrainComponent>(entity);
    if (!terrainComponent)
    {
        errorMessage = "entity has no TerrainComponent";
        return false;
    }

    // Keep the previous mesh alive until every fallible operation has
    // succeeded. buildTerrainModel validates and uploads into a temporary.
    std::shared_ptr<Model> model;
    std::shared_ptr<terrain::HeightField> heightField;
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;
    double generationMs = 0.0;
    bool meshGeneratedOnGpu = false;
    std::string buildError;
    if (!buildTerrainModel(terrainComponent->config, model, vertexCount,
                           indexCount, generationMs, buildError,
                           &heightField, &meshGeneratedOnGpu) || !model)
    {
        terrainComponent->lastError = buildError.empty()
            ? "terrain generation failed"
            : buildError;
        errorMessage = terrainComponent->lastError;
        return false;
    }

    terrainComponent->generatedConfig = terrainComponent->config;
    terrainComponent->revision += 1;
    terrainComponent->vertexCount = vertexCount;
    terrainComponent->indexCount = indexCount;
    terrainComponent->lastGenerationMs = generationMs;
    terrainComponent->lastError.clear();
    terrainComponent->generated = true;
    terrainComponent->meshGeneratedOnGpu = meshGeneratedOnGpu;
    terrainComponent->cpuHeightField = std::move(heightField);
    terrainComponent->generationBackend =
        (terrainComponent->cpuHeightField->generatedOnGpu
            ? (meshGeneratedOnGpu ? "GPU height + GPU mesh" : "GPU height")
            : (meshGeneratedOnGpu ? "GPU mesh" : "CPU fallback"));

    std::shared_ptr<Model> previousModel;
    if (const auto* previousMesh = registry.try_get<MeshComponent>(entity))
        previousModel = previousMesh->model;

    registry.emplace_or_replace<MeshComponent>(entity, MeshComponent{ model });
    retireModel(previousModel);

    RenderTagComponent* tag = registry.try_get<RenderTagComponent>(entity);
    if (!tag)
        tag = &registry.emplace<RenderTagComponent>(entity);
    tag->isTerrain = true;

    setModelBounds(registry, entity, model, &dirtySpatialEntities);
    attachDirtyTracking(entity);
    refreshTransformsAndVisibility();
    errorMessage.clear();
    return true;
}

bool Scene::captureTerrainEdits(entt::entity entity, TerrainEditSnapshot& out) const
{
    out = {};
    const TerrainComponent* terrain = registry.try_get<TerrainComponent>(entity);
    if (!terrain)
        return false;
    out.heights = terrain->sculptEdits;
    out.paint = terrain->paintEdits;
    return true;
}

bool Scene::restoreTerrainEdits(entt::entity entity,
                                const TerrainEditSnapshot& snapshot,
                                std::string& errorMessage)
{
    errorMessage.clear();
    TerrainComponent* terrain = registry.try_get<TerrainComponent>(entity);
    if (!registry.valid(entity) || !terrain || !terrain->cpuHeightField)
    {
        errorMessage = "terrain entity has no heightfield to restore";
        return false;
    }

    auto nextHeightField = std::make_shared<terrain::HeightField>(*terrain->cpuHeightField);
    const std::size_t cellCount = static_cast<std::size_t>(nextHeightField->width) *
        static_cast<std::size_t>(nextHeightField->height);

    for (const auto& [index, height] : snapshot.heights)
    {
        if (index >= cellCount || !std::isfinite(height))
        {
            errorMessage = "terrain height snapshot is invalid";
            return false;
        }
        nextHeightField->heights[index] = std::clamp(height, 0.0f, 1.0f);
    }

    nextHeightField->paint.assign(cellCount, 0.0f);
    bool anyPaint = false;
    for (const auto& [index, weight] : snapshot.paint)
    {
        if (index >= cellCount || !std::isfinite(weight))
        {
            errorMessage = "terrain paint snapshot is invalid";
            return false;
        }
        const float clamped = std::clamp(weight, 0.0f, 1.0f);
        nextHeightField->paint[index] = clamped;
        anyPaint = anyPaint || clamped > 0.0f;
    }
    if (!anyPaint)
        nextHeightField->paint.clear();
    nextHeightField->refreshMinMax();

    std::shared_ptr<Model> model;
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;
    double generationMs = 0.0;
    bool meshGeneratedOnGpu = false;
    std::string buildError;
    if (!buildTerrainModelFromHeightField(terrain->config, nextHeightField, model,
                                          vertexCount, indexCount, generationMs,
                                          buildError, &meshGeneratedOnGpu) || !model)
    {
        errorMessage = buildError.empty()
            ? std::string("terrain rebuild failed")
            : buildError;
        return false;
    }

    std::shared_ptr<Model> previousModel;
    if (const auto* previousMesh = registry.try_get<MeshComponent>(entity))
        previousModel = previousMesh->model;

    terrain->revision += 1u;
    terrain->vertexCount = vertexCount;
    terrain->indexCount = indexCount;
    terrain->lastGenerationMs = generationMs;
    terrain->lastError.clear();
    terrain->generated = true;
    terrain->meshGeneratedOnGpu = meshGeneratedOnGpu;
    terrain->generationBackend = meshGeneratedOnGpu
        ? "GPU mesh (restored)" : "CPU fallback (restored paint)";
    terrain->cpuHeightField = nextHeightField;
    terrain->sculptEdits = snapshot.heights;
    terrain->paintEdits = snapshot.paint;

    registry.emplace_or_replace<MeshComponent>(entity, MeshComponent{ model });
    retireModel(previousModel);

    RenderTagComponent* tag = registry.try_get<RenderTagComponent>(entity);
    if (!tag)
        tag = &registry.emplace<RenderTagComponent>(entity);
    tag->isTerrain = true;
    setModelBounds(registry, entity, model, &dirtySpatialEntities);
    attachDirtyTracking(entity);
    refreshTransformsAndVisibility();
    errorMessage.clear();
    return true;
}

bool Scene::sculptTerrain(const terrain::TerrainBrushSettings& brush,
                          TerrainSculptResult& outResult,
                          std::string& errorMessage)
{
    outResult = {};
    errorMessage.clear();
    if (!std::isfinite(brush.center.x) || !std::isfinite(brush.center.z) ||
        !std::isfinite(brush.radius) || brush.radius <= 0.0f ||
        !std::isfinite(brush.strength))
    {
        errorMessage = "terrain brush is invalid";
        return false;
    }

    refreshTransformsAndVisibility();

    std::vector<entt::entity> candidates;
    const auto addCandidate = [&](entt::entity entity)
    {
        if (registry.valid(entity) &&
            registry.any_of<TerrainComponent>(entity) &&
            std::find(candidates.begin(), candidates.end(), entity) == candidates.end())
            candidates.push_back(entity);
    };

    if (terrainStreamingEntity != entt::null &&
        registry.valid(terrainStreamingEntity))
    {
        const float regionSize = spatialIndex.getRegionSize();
        if (regionSize > 0.0f)
        {
            const int32_t minX = static_cast<int32_t>(std::floor(
                (brush.center.x - brush.radius) / regionSize));
            const int32_t maxX = static_cast<int32_t>(std::floor(
                (brush.center.x + brush.radius) / regionSize));
            const int32_t minZ = static_cast<int32_t>(std::floor(
                (brush.center.z - brush.radius) / regionSize));
            const int32_t maxZ = static_cast<int32_t>(std::floor(
                (brush.center.z + brush.radius) / regionSize));
            std::vector<entt::entity> chunks;
            queryTerrainChunksInRegionRange(minX, minZ, maxX, maxZ, chunks);
            for (entt::entity chunk : chunks)
                addCandidate(chunk);
        }
    }

    // Manual terrain (and any loaded chunks outside the streaming manager) is
    // filtered by world bounds so a brush cannot touch unrelated terrain.
    for (auto [entity, terrain, worldBounds] :
         registry.view<TerrainComponent, WorldBoundsComponent>().each())
    {
        (void)terrain;
        if (!worldBounds.world.valid)
            continue;
        const AABB& bounds = worldBounds.world;
        if (brush.center.x + brush.radius < bounds.min.x ||
            brush.center.x - brush.radius > bounds.max.x ||
            brush.center.z + brush.radius < bounds.min.z ||
            brush.center.z - brush.radius > bounds.max.z)
            continue;
        addCandidate(entity);
    }

    struct Commit
    {
        entt::entity entity = entt::null;
        std::shared_ptr<terrain::HeightField> heightField;
        std::shared_ptr<Model> model;
        uint32_t vertexCount = 0;
        uint32_t indexCount = 0;
        uint32_t modifiedVertices = 0;
        double generationMs = 0.0;
        bool meshGeneratedOnGpu = false;
    };
    std::vector<Commit> commits;

    for (entt::entity entity : candidates)
    {
        TerrainComponent* terrain = registry.try_get<TerrainComponent>(entity);
        const WorldTransformComponent* worldTransform =
            registry.try_get<WorldTransformComponent>(entity);
        if (!terrain || !terrain->generated || terrain->generating ||
            !terrain->cpuHeightField || !worldTransform || !worldTransform->valid)
            continue;

        auto nextHeightField = std::make_shared<terrain::HeightField>(
            *terrain->cpuHeightField);
        terrain::TerrainBrushResult brushResult;
        std::string brushError;
        if (!terrain::applyTerrainBrush(*nextHeightField, worldTransform->matrix,
                                        brush, brushResult, brushError))
        {
            errorMessage = "terrain brush failed: " + brushError;
            return false;
        }
        if (brushResult.modifiedVertices == 0u)
            continue;

        Commit commit;
        commit.entity = entity;
        commit.heightField = std::move(nextHeightField);
        commit.modifiedVertices = brushResult.modifiedVertices;
        std::string buildError;
        if (!buildTerrainModelFromHeightField(terrain->config, commit.heightField,
                                              commit.model, commit.vertexCount,
                                              commit.indexCount, commit.generationMs,
                                              buildError, &commit.meshGeneratedOnGpu) ||
            !commit.model)
        {
            errorMessage = "terrain sculpt rebuild failed: " +
                (buildError.empty() ? std::string("model is empty") : buildError);
            return false;
        }
        commits.push_back(std::move(commit));
    }

    for (Commit& commit : commits)
    {
        TerrainComponent* terrain = registry.try_get<TerrainComponent>(commit.entity);
        if (!terrain || !registry.valid(commit.entity))
            continue;

        std::shared_ptr<Model> previousModel;
        if (const auto* previousMesh = registry.try_get<MeshComponent>(commit.entity))
            previousModel = previousMesh->model;

        terrain->generatedConfig = terrain->config;
        terrain->revision += 1u;
        terrain->vertexCount = commit.vertexCount;
        terrain->indexCount = commit.indexCount;
        terrain->lastGenerationMs = commit.generationMs;
        terrain->lastError.clear();
        terrain->generated = true;
        terrain->meshGeneratedOnGpu = commit.meshGeneratedOnGpu;
        // B4：记录本次笔刷相对「笔刷前高度场」的差分，并进已有雕刻表，供存档写盘。
        {
            terrain::TerrainSculptDelta brushDelta;
            std::string deltaError;
            if (terrain->cpuHeightField &&
                terrain::collectSculptDelta(*terrain->cpuHeightField, *commit.heightField,
                                            brushDelta, deltaError))
            {
                for (std::size_t edit = 0; edit < brushDelta.indices.size(); ++edit)
                terrain->sculptEdits[brushDelta.indices[edit]] = brushDelta.heights[edit];
            }

            // B17：绘材质不改高度，所以 paint 差分必须单独收集 —— 之前把它嵌在
            // 上面那个 if 里，纯 Paint 笔画（高度零变化、collectSculptDelta 返回
            // false）就一条 paint 记录都不会写，画完等于没画。
            terrain::TerrainSculptDelta paintDelta;
            if (terrain->cpuHeightField &&
                terrain::collectPaintDelta(*terrain->cpuHeightField, *commit.heightField,
                                           paintDelta, deltaError))
            {
                for (std::size_t edit = 0; edit < paintDelta.indices.size(); ++edit)
                    terrain->paintEdits[paintDelta.indices[edit]] = paintDelta.paint[edit];
            }
        }
        terrain->cpuHeightField = commit.heightField;
        terrain->generationBackend = commit.meshGeneratedOnGpu
            ? "GPU mesh (sculpted)" : "CPU fallback (sculpted)";

        registry.emplace_or_replace<MeshComponent>(
            commit.entity, MeshComponent{ commit.model });
        retireModel(previousModel);
        RenderTagComponent* tag = registry.try_get<RenderTagComponent>(commit.entity);
        if (!tag)
            tag = &registry.emplace<RenderTagComponent>(commit.entity);
        tag->isTerrain = true;
        setModelBounds(registry, commit.entity, commit.model, &dirtySpatialEntities);

        outResult.modifiedVertices += commit.modifiedVertices;
        outResult.rebuiltEntities += 1u;
        outResult.rebuilt.push_back(commit.entity);
    }

    if (!commits.empty())
        refreshTransformsAndVisibility();
    return true;
}

bool Scene::sampleTerrainHeightLocal(entt::entity entity, float localX, float localZ,
                                     float& outHeight) const
{
    outHeight = 0.0f;
    if (!registry.valid(entity) || !std::isfinite(localX) || !std::isfinite(localZ))
        return false;

    const TerrainComponent* terrain = registry.try_get<TerrainComponent>(entity);
    if (!terrain || !terrain->cpuHeightField || !terrain->generated)
        return false;

    const terrain::HeightField& heightField = *terrain->cpuHeightField;
    if (heightField.width < 2u || heightField.height < 2u ||
        heightField.sizeX <= 0.0f || heightField.sizeZ <= 0.0f)
        return false;

    const float halfX = heightField.sizeX * 0.5f;
    const float halfZ = heightField.sizeZ * 0.5f;
    if (localX < -halfX || localX > halfX || localZ < -halfZ || localZ > halfZ)
        return false;

    outHeight = heightField.worldHeightAt(localX, localZ);
    return std::isfinite(outHeight);
}

bool Scene::sampleTerrainHeightWorld(entt::entity entity, float worldX, float worldZ,
                                     float& outHeight) const
{
    outHeight = 0.0f;
    if (!registry.valid(entity) || !std::isfinite(worldX) || !std::isfinite(worldZ))
        return false;

    const WorldBoundsComponent* worldBounds =
        registry.try_get<WorldBoundsComponent>(entity);
    if (!worldBounds || !worldBounds->world.valid)
        return false;

    const float topY = worldBounds->world.max.y;
    const float height = std::max(1.0f, worldBounds->world.max.y -
                                         worldBounds->world.min.y);
    const glm::vec3 origin(worldX, topY + height * 0.5f + 1.0f, worldZ);
    glm::vec3 hitPoint{};
    float distance = 0.0f;
    if (!raycastTerrain(entity, origin, glm::vec3(0.0f, -1.0f, 0.0f),
                        hitPoint, distance))
        return false;

    outHeight = hitPoint.y;
    return std::isfinite(outHeight);
}

bool Scene::requestRegenerateTerrain(entt::entity entity,
                                       TerrainGenerationCallback onComplete)
{
    if (!jobSystem)
    {
        if (auto* terrain = registry.try_get<TerrainComponent>(entity))
            terrain->lastError = "async terrain generation unavailable (JobSystem missing)";
        return false;
    }
    if (!registry.valid(entity))
        return false;

    TerrainComponent* terrain = registry.try_get<TerrainComponent>(entity);
    if (!terrain)
        return false;

    // Supersede existing jobs for this entity with cooperative cancellation.
    for (auto& pending : pendingTerrainBuilds)
    {
        if (pending->entity != entity)
            continue;
        pending->cancelRequested.store(true, std::memory_order_relaxed);
        if (pending->gpuMeshRequest != 0u && terrainGpuMeshBuilder)
        {
            terrainGpuMeshBuilder->release(pending->gpuMeshRequest);
            pending->gpuMeshRequest = 0u;
        }
        if (pending->gpuHeightRequest != 0u && terrainComputeGenerator)
        {
            terrainComputeGenerator->release(pending->gpuHeightRequest);
            pending->gpuHeightRequest = 0u;
            pending->failed = true;
            pending->error = "terrain request superseded";
        }
    }

    const terrain::TerrainConfig requestConfig = terrain->config;
    const uint64_t requestId = ++nextTerrainRequestSerial;

    auto task = std::make_shared<PendingTerrainBuild>();
    task->entity = entity;
    task->requestId = requestId;
    task->config = requestConfig;
    task->completion = std::move(onComplete);

    bool gpuHeightSubmitted = false;
    std::string gpuSubmitError;
    if (terrainGpuHeightEnabled && terrainComputeGenerator && terrainComputeGenerator->isAvailable())
    {
        task->heightStartTime = std::chrono::steady_clock::now();
        task->gpuHeightRequest = terrainComputeGenerator->submit(
            requestConfig, gpuSubmitError);
        gpuHeightSubmitted = task->gpuHeightRequest != 0u;
    }
    task->cpuHeightFallback = !gpuHeightSubmitted;
    if (!gpuHeightSubmitted && !gpuSubmitError.empty())
    {
        static bool reportedGpuAsyncFallback = false;
        if (!reportedGpuAsyncFallback)
        {
            reportedGpuAsyncFallback = true;
            std::cout << "[Terrain] async GPU heightfield unavailable; CPU fallback | "
                      << gpuSubmitError << "\n";
        }
    }

    terrain->generating = true;
    terrain->lastError.clear();

    PendingTerrainBuild* raw = task.get();
    pendingTerrainBuilds.push_back(task);
    latestTerrainRequest[entity] = requestId;

    if (gpuHeightSubmitted)
        return true;

    try
    {
        raw->handle = jobSystem->submit([raw]
        {
            try
            {
                raw->cpuSucceeded = generateTerrainMeshCpu(
                    raw->config, raw->mesh, raw->cpuGenerationMs, raw->error,
                    &raw->cancelRequested, &raw->heightField, nullptr);
            }
            catch (const std::exception& ex)
            {
                raw->cpuSucceeded = false;
                raw->error = std::string("terrain CPU job failed: ") + ex.what();
            }
            catch (...)
            {
                raw->cpuSucceeded = false;
                raw->error = "terrain CPU job failed with unknown exception";
            }
        });
    }
    catch (const std::exception& ex)
    {
        pendingTerrainBuilds.pop_back();
        latestTerrainRequest.erase(entity);
        terrain->generating = false;
        terrain->lastError = std::string("terrain job submission failed: ") + ex.what();
        return false;
    }

    return true;
}

void Scene::reportUpdateProfile(double genPollUs, double streamingUs, double worldUs,
                               double spatialUs, double visibilityUs)
{
    const double totalUs = genPollUs + streamingUs + worldUs + spatialUs + visibilityUs;
    profileGenPollUs += genPollUs;
    profileStreamingUs += streamingUs;
    profileWorldUs += worldUs;
    profileSpatialUs += spatialUs;
    profileVisibilityUs += visibilityUs;
    profileMaxTotalUs = std::max(profileMaxTotalUs, totalUs);
    ++profileFrames;

    if (profileFrames < 60)
        return;

    const double frames = static_cast<double>(profileFrames);
    std::cout << "[Update] avg us | genPoll=" << (profileGenPollUs / frames)
              << " streaming=" << (profileStreamingUs / frames)
              << " world=" << (profileWorldUs / frames)
              << " spatial=" << (profileSpatialUs / frames)
              << " visibility=" << (profileVisibilityUs / frames)
              << " | maxTotal=" << profileMaxTotalUs << std::endl;

    profileFrames = 0;
    profileGenPollUs = 0.0;
    profileStreamingUs = 0.0;
    profileWorldUs = 0.0;
    profileSpatialUs = 0.0;
    profileVisibilityUs = 0.0;
    profileMaxTotalUs = 0.0;
}

void Scene::recordTerrainPollMs(double ms)
{
    ++terrainPollCount;
    maxTerrainPollMs = std::max(maxTerrainPollMs, ms);
}

TerrainGpuMeshBuilder::Stats Scene::getTerrainGpuMeshStats() const
{
    return terrainGpuMeshBuilder ? terrainGpuMeshBuilder->getStats()
                                 : TerrainGpuMeshBuilder::Stats{};
}

void Scene::retireTerrainBuild(std::shared_ptr<PendingTerrainBuild> task)
{
    if (!task)
        return;
    if (task->handle.valid())
    {
        // worker 仍可能在写 task 的成员，推迟到句柄完成后释放。
        retiringTerrainBuilds.push_back(std::move(task));
        return;
    }
    // 没有 CPU 作业持有该任务，可以直接释放。
}

void Scene::drainRetiringTerrainBuilds()
{
    for (auto it = retiringTerrainBuilds.begin(); it != retiringTerrainBuilds.end();)
    {
        const bool jobDone = !(*it)->handle.valid() || (*it)->handle.isComplete();
        if (!jobDone)
        {
            ++it;
            continue;
        }
        if ((*it)->handle.valid())
        {
            try
            {
                (*it)->handle.wait();
            }
            catch (...)
            {
                // 作业异常已写进 task->error；这里只负责回收内存。
            }
        }
        it = retiringTerrainBuilds.erase(it);
    }
}

void Scene::processTerrainGeneration()
{
    if (terrainComputeGenerator)
        terrainComputeGenerator->collectFinished();
    if (terrainGpuMeshBuilder)
        terrainGpuMeshBuilder->collectFinished();
    drainRetiringTerrainBuilds();
    if (pendingTerrainBuilds.empty())
        return;

    for (auto it = pendingTerrainBuilds.begin(); it != pendingTerrainBuilds.end();)
    {
        PendingTerrainBuild* task = it->get();

        const auto latestIt = latestTerrainRequest.find(task->entity);
        const bool isLatest = latestIt != latestTerrainRequest.end() &&
                              latestIt->second == task->requestId;
        if (!isLatest)
        {
            if (task->gpuHeightRequest != 0u && terrainComputeGenerator)
                terrainComputeGenerator->release(task->gpuHeightRequest);
            if (task->gpuMeshRequest != 0u && terrainGpuMeshBuilder)
                terrainGpuMeshBuilder->release(task->gpuMeshRequest);
            // 被更新请求取代：CPU 作业可能还在跑，必须延迟释放。
            task->cancelRequested.store(true, std::memory_order_relaxed);
            std::shared_ptr<PendingTerrainBuild> retired = std::move(*it);
            it = pendingTerrainBuilds.erase(it);
            retireTerrainBuild(std::move(retired));
            continue;
        }

        TerrainComponent* terrain = registry.valid(task->entity)
            ? registry.try_get<TerrainComponent>(task->entity)
            : nullptr;
        if (!terrain)
        {
            if (task->gpuHeightRequest != 0u && terrainComputeGenerator)
                terrainComputeGenerator->release(task->gpuHeightRequest);
            if (task->gpuMeshRequest != 0u && terrainGpuMeshBuilder)
                terrainGpuMeshBuilder->release(task->gpuMeshRequest);
            latestTerrainRequest.erase(task->entity);
            // 实体已销毁：worker 可能仍在写 task，延迟释放。
            task->cancelRequested.store(true, std::memory_order_relaxed);
            std::shared_ptr<PendingTerrainBuild> retired = std::move(*it);
            it = pendingTerrainBuilds.erase(it);
            retireTerrainBuild(std::move(retired));
            continue;
        }

        // Stage 1: asynchronous GPU heightfield. Poll only; never wait here.
        if (task->gpuHeightRequest != 0u)
        {
            terrain::HeightField heightField;
            std::string pollError;
            const auto status = terrainComputeGenerator
                ? terrainComputeGenerator->poll(task->gpuHeightRequest,
                                                heightField, pollError)
                : TerrainComputeGenerator::PollStatus::Failed;
            if (status == TerrainComputeGenerator::PollStatus::Pending)
            {
                ++it;
                continue;
            }

            task->gpuHeightRequest = 0u;
            if (status == TerrainComputeGenerator::PollStatus::Completed)
            {
                task->heightField = std::make_shared<terrain::HeightField>(
                    std::move(heightField));
                task->heightGenerationMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - task->heightStartTime).count();
            }
            else
            {
                task->failed = true;
                task->error = pollError.empty()
                    ? "GPU terrain heightfield generation failed"
                    : pollError;
            }
        }

        // Stage 2a: poll an in-flight asynchronous GPU mesh request. The
        // submit path never waits; this stage only observes the fence.
        if (!task->failed && task->gpuMeshRequest != 0u)
        {
            std::string pollError;
            const auto status = terrainGpuMeshBuilder
                ? terrainGpuMeshBuilder->poll(task->gpuMeshRequest,
                                              task->gpuMesh, pollError)
                : TerrainGpuMeshBuilder::PollStatus::Failed;
            if (status == TerrainGpuMeshBuilder::PollStatus::Pending)
            {
                ++it;
                continue;
            }

            task->gpuMeshRequest = 0u;
            if (status == TerrainGpuMeshBuilder::PollStatus::Completed)
            {
                task->gpuMeshReady = true;
                task->meshSubmitted = true;
                task->cpuGenerationMs = task->heightGenerationMs +
                    task->gpuMesh.assemblyMs;
            }
            else
            {
                static bool reportedAsyncGpuMeshFallback = false;
                if (!reportedAsyncGpuMeshFallback)
                {
                    reportedAsyncGpuMeshFallback = true;
                    std::cout << "[Terrain] async GPU mesh assembly failed; CPU fallback | "
                              << pollError << "\n";
                }
            }
        }

        // Stage 2b: submit mesh assembly once a heightfield is available. If
        // all async slots are busy, defer to a later frame rather than falling
        // back to a synchronous main-thread build.
        if (!task->failed && !task->cpuHeightFallback &&
            !task->meshSubmitted && !task->gpuMeshReady &&
            !task->gpuMeshAttempted)
        {
            if (!task->heightField)
            {
                task->failed = true;
                task->error = "GPU terrain heightfield is missing";
            }
            else if (terrainGpuMeshBuilder &&
                     terrainGpuMeshBuilder->supports(task->config))
            {
                if (!terrainGpuMeshBuilder->hasFreeSlot())
                {
                    // Keep the task pending; poll/collect frees a slot later.
                    ++it;
                    continue;
                }

                task->gpuMeshAttempted = true;
                std::string gpuMeshError;
                task->gpuMeshRequest = terrainGpuMeshBuilder->submit(
                    task->config, *task->heightField, gpuMeshError);
                if (task->gpuMeshRequest != 0u)
                {
                    ++it;
                    continue;
                }

                static bool reportedAsyncGpuMeshFallback = false;
                if (!reportedAsyncGpuMeshFallback)
                {
                    reportedAsyncGpuMeshFallback = true;
                    std::cout << "[Terrain] async GPU mesh submission failed; CPU fallback | "
                              << gpuMeshError << "\n";
                }
            }
        }

        // Stage 2c: CPU mesh fallback when GPU assembly is unavailable or the
        // asynchronous request failed. The worker owns the expensive topology
        // build; the main thread only uploads the completed CPU mesh later.
        if (!task->failed && !task->cpuHeightFallback &&
            !task->meshSubmitted && !task->gpuMeshReady)
        {
            task->meshSubmitted = true;
            PendingTerrainBuild* raw = task;
            try
            {
                task->handle = jobSystem->submit([raw]
                {
                    try
                    {
                        const auto meshStart = std::chrono::steady_clock::now();
                        raw->cpuSucceeded = buildTerrainMeshFromHeightField(
                            raw->config, *raw->heightField, raw->mesh,
                            raw->error, &raw->cancelRequested);
                        const auto meshEnd = std::chrono::steady_clock::now();
                        raw->cpuGenerationMs = raw->heightGenerationMs +
                            std::chrono::duration<double, std::milli>(
                                meshEnd - meshStart).count();
                    }
                    catch (const std::exception& ex)
                    {
                        raw->cpuSucceeded = false;
                        raw->error = std::string("terrain CPU job failed: ") + ex.what();
                    }
                    catch (...)
                    {
                        raw->cpuSucceeded = false;
                        raw->error = "terrain CPU job failed with unknown exception";
                    }
                });
            }
            catch (const std::exception& ex)
            {
                task->failed = true;
                task->error = std::string("terrain mesh job submission failed: ") + ex.what();
            }
            if (!task->failed)
            {
                ++it;
                continue;
            }
        }

        // Stage 3: wait for the CPU mesh job (UI/worker only; no GPU wait).
        if (!task->failed && !task->gpuMeshReady)
        {
            if (!task->handle.valid())
            {
                task->failed = true;
                task->error = "terrain mesh job handle is invalid";
            }
            else if (!task->handle.isComplete())
            {
                ++it;
                continue;
            }
            else
            {
                try
                {
                    task->handle.wait();
                }
                catch (const std::exception& ex)
                {
                    task->cpuSucceeded = false;
                    task->error = std::string("terrain CPU job failed: ") + ex.what();
                }
                catch (...)
                {
                    task->cpuSucceeded = false;
                    task->error = "terrain CPU job failed with unknown exception";
                }
            }
        }

        TerrainGenerationCallback completion = std::move(task->completion);
        const terrain::TerrainConfig config = task->config;
        const double cpuGenerationMs = task->cpuGenerationMs;
        std::string error = task->error;

        if (task->failed || (!task->gpuMeshReady && !task->cpuSucceeded))
        {
            if (error.empty())
                error = "terrain generation failed";
            terrain->generating = false;
            terrain->lastError = error;
            latestTerrainRequest.erase(task->entity);
            std::shared_ptr<PendingTerrainBuild> retired = std::move(*it);
            it = pendingTerrainBuilds.erase(it);
            retireTerrainBuild(std::move(retired));
            if (completion)
            {
                completion(false, error);
                return;   // callback may submit a new request and reallocate the vector
            }
            continue;
        }

        terrain::TerrainMeshData mesh = std::move(task->mesh);
        std::shared_ptr<terrain::HeightField> heightField = std::move(task->heightField);
        std::shared_ptr<Model> model;
        uint32_t vertexCount = 0;
        uint32_t indexCount = 0;
        double uploadMs = 0.0;
        bool meshGeneratedOnGpu = false;
        std::string uploadError;

        if (task->gpuMeshReady)
        {
            try
            {
                model = Model::createFromGpuMesh(
                    *device,
                    task->gpuMesh.vertexBuffer, task->gpuMesh.vertexAllocation,
                    task->gpuMesh.vertexCount,
                    task->gpuMesh.indexBuffer, task->gpuMesh.indexAllocation,
                    task->gpuMesh.indexCount,
                    std::move(task->gpuMesh.subMeshes),
                    // F2-e: streamed chunks keep only the height field, not a CPU
                    // copy of the mesh; picking goes through raycastHeightField.
                    std::vector<glm::vec3>{},
                    std::vector<uint32_t>{},
                    task->gpuMesh.boundsMin, task->gpuMesh.boundsMax,
                    task->gpuMesh.uvMin, task->gpuMesh.uvMax,
                    task->gpuMesh.uvValid);
                vertexCount = task->gpuMesh.vertexCount;
                indexCount = task->gpuMesh.indexCount;
                meshGeneratedOnGpu = true;
            }
            catch (const std::exception& ex)
            {
                uploadError = std::string("GPU terrain mesh adoption failed: ") + ex.what();
            }
            catch (...)
            {
                uploadError = "GPU terrain mesh adoption failed with unknown exception";
            }

            if (!model)
            {
                if (task->gpuMesh.vertexBuffer != VK_NULL_HANDLE)
                    vmaDestroyBuffer(device->getVmaAllocator(),
                                     task->gpuMesh.vertexBuffer,
                                     task->gpuMesh.vertexAllocation);
                if (task->gpuMesh.indexBuffer != VK_NULL_HANDLE)
                    vmaDestroyBuffer(device->getVmaAllocator(),
                                     task->gpuMesh.indexBuffer,
                                     task->gpuMesh.indexAllocation);
            }
        }
        else
        {
            if (!uploadTerrainMesh(*device, commandPool, mesh, model,
                                   vertexCount, indexCount, uploadMs, uploadError) ||
                !model)
            {
                if (uploadError.empty())
                    uploadError = "GPU terrain upload failed";
            }
        }

        if (!model)
        {
            terrain->generating = false;
            terrain->lastError = uploadError;
            latestTerrainRequest.erase(task->entity);
            std::shared_ptr<PendingTerrainBuild> retired = std::move(*it);
            it = pendingTerrainBuilds.erase(it);
            retireTerrainBuild(std::move(retired));
            if (completion)
            {
                completion(false, uploadError);
                return;   // callback may submit a new request and reallocate the vector
            }
            continue;
        }

        // F2-g：几何统一进共享 arena（按实际大小分配）；成功后 Model 只留元数据。
        if (terrainMeshArena && terrainMeshArena->isAvailable() && model->hasGpuBuffers())
        {
            if (terrain->arenaIndexBase != TerrainMeshArena::kInvalidOffset)
            {
                TerrainMeshArena::Slice previous{};
                previous.vertexOffset = terrain->arenaVertexBase;
                previous.vertexCount = terrain->arenaVertexCount;
                previous.indexOffset = terrain->arenaIndexBase;
                previous.indexCount = terrain->arenaIndexCount;
                terrainMeshArena->release(previous);
                terrain->arenaVertexBase = TerrainMeshArena::kInvalidOffset;
                terrain->arenaIndexBase = TerrainMeshArena::kInvalidOffset;
                terrain->arenaVertexCount = 0u;
                terrain->arenaIndexCount = 0u;
            }
            TerrainMeshArena::Slice slice{};
            if (terrainMeshArena->acquire(vertexCount, indexCount, slice))
            {
                const VkCommandBuffer arenaCmd =
                    cmdBeginSingleTime(device->getDevice(), commandPool);
                if (arenaCmd != VK_NULL_HANDLE)
                {
                    terrainMeshArena->copyInto(arenaCmd, slice,
                                               model->getVertexBufferHandle(),
                                               model->getIndexBufferHandle());
                    cmdEndSingleTime(device->getDevice(), device->getGraphicsQueue(),
                                     commandPool, arenaCmd);
                    terrain->arenaVertexBase = slice.vertexOffset;
                    terrain->arenaIndexBase = slice.indexOffset;
                    terrain->arenaVertexCount = slice.vertexCount;
                    terrain->arenaIndexCount = slice.indexCount;
                    model->releaseGpuBuffers();
                }
                else
                {
                    terrainMeshArena->release(slice);
                }
            }
        }
        terrain->generatedConfig = config;
        terrain->revision += 1;
        terrain->vertexCount = vertexCount;
        terrain->indexCount = indexCount;
        terrain->lastGenerationMs = cpuGenerationMs + uploadMs;
        terrain->lastError.clear();
        terrain->generated = true;
        terrain->generating = false;
        terrain->meshGeneratedOnGpu = meshGeneratedOnGpu;
        terrain->cpuHeightField = std::move(heightField);
        terrain->generationBackend =
            (terrain->cpuHeightField->generatedOnGpu
                ? (meshGeneratedOnGpu ? "GPU height + GPU mesh" : "GPU height")
                : (meshGeneratedOnGpu ? "GPU mesh" : "CPU fallback"));

        std::shared_ptr<Model> previousModel;
        if (const auto* previousMesh = registry.try_get<MeshComponent>(task->entity))
            previousModel = previousMesh->model;

        registry.emplace_or_replace<MeshComponent>(task->entity, MeshComponent{ model });
        retireModel(previousModel);

        RenderTagComponent* tag = registry.try_get<RenderTagComponent>(task->entity);
        if (!tag)
            tag = &registry.emplace<RenderTagComponent>(task->entity);
        tag->isTerrain = true;

        setModelBounds(registry, task->entity, model, &dirtySpatialEntities);
        attachDirtyTracking(task->entity);
        latestTerrainRequest.erase(task->entity);
            std::shared_ptr<PendingTerrainBuild> retired = std::move(*it);
            it = pendingTerrainBuilds.erase(it);
            retireTerrainBuild(std::move(retired));
        refreshTransformsAndVisibility();
        if (completion)
        {
            completion(true, "");
            return;   // callback may submit a new request and reallocate the vector
        }
    }
}

void Scene::waitForTerrainGeneration()
{
    while (!pendingTerrainBuilds.empty() || !retiringTerrainBuilds.empty())
    {
        bool waitedJob = false;
        for (const auto& task : retiringTerrainBuilds)
        {
            if (!task->handle.valid())
                continue;
            waitedJob = true;
            try
            {
                task->handle.wait();
            }
            catch (...)
            {
                // processTerrainGeneration() 只负责回收。
            }
        }
        for (const auto& task : pendingTerrainBuilds)
        {
            if (task->handle.valid())
            {
                waitedJob = true;
                try
                {
                    task->handle.wait();
                }
                catch (...)
                {
                    // processTerrainGeneration() records the failure.
                }
            }
        }
        const auto terrainPollStart = std::chrono::steady_clock::now();
        processTerrainGeneration();
        recordTerrainPollMs(std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - terrainPollStart).count());
        if (!waitedJob &&
            (!pendingTerrainBuilds.empty() || !retiringTerrainBuilds.empty()))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void Scene::discardPendingTerrainCallbacks()
{
    latestTerrainRequest.clear();
    for (auto& task : pendingTerrainBuilds)
    {
        task->cancelRequested.store(true, std::memory_order_relaxed);
        task->completion = {};
        if (task->gpuHeightRequest != 0u && terrainComputeGenerator)
        {
            terrainComputeGenerator->release(task->gpuHeightRequest);
            task->gpuHeightRequest = 0u;
        }
        if (task->gpuMeshRequest != 0u && terrainGpuMeshBuilder)
        {
            terrainGpuMeshBuilder->release(task->gpuMeshRequest);
            task->gpuMeshRequest = 0u;
        }
    }
    for (auto& task : retiringTerrainBuilds)
    {
        task->cancelRequested.store(true, std::memory_order_relaxed);
        task->completion = {};
    }
}

void Scene::cancelPendingTerrainGenerations()
{
    for (const auto& task : retiringTerrainBuilds)
    {
        task->cancelRequested.store(true, std::memory_order_relaxed);
    }
    for (const auto& task : pendingTerrainBuilds)
    {
        task->cancelRequested.store(true, std::memory_order_relaxed);
        if (task->gpuHeightRequest != 0u && terrainComputeGenerator)
        {
            terrainComputeGenerator->release(task->gpuHeightRequest);
            task->gpuHeightRequest = 0u;
        }
        if (task->gpuMeshRequest != 0u && terrainGpuMeshBuilder)
        {
            terrainGpuMeshBuilder->release(task->gpuMeshRequest);
            task->gpuMeshRequest = 0u;
        }
    }
    if (terrainComputeGenerator)
        terrainComputeGenerator->waitAll();
    if (terrainGpuMeshBuilder)
        terrainGpuMeshBuilder->waitAll();

    for (const auto& task : pendingTerrainBuilds)
    {
        if (task->handle.valid())
        {
            try
            {
                task->handle.wait();
            }
            catch (...)
            {
            }
        }
    }
    pendingTerrainBuilds.clear();
    // retiring 任务同样必须 join 后才能释放，否则 worker 会写已释放内存。
    for (const auto& task : retiringTerrainBuilds)
    {
        if (task->handle.valid())
        {
            try
            {
                task->handle.wait();
            }
            catch (...)
            {
            }
        }
    }
    retiringTerrainBuilds.clear();
    latestTerrainRequest.clear();
}
