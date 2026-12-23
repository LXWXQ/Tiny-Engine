#include "RHI/RenderGraphBlackboard.h"
#include "Render/FramePayloads.h"
#include "GeometrySystem.h"

#include "RHI/StateCache.h"
#include "Core/DescriptorManager.h"
#include "RHI/CommandUtils.h"
#include "RHI/GBuffer.h"
#include "AssetPaths.h"
#include "Render/SubMeshCulling.h"
#include "Render/SceneGpuBatch.h"
#include "Render/TerrainTileSystem.h"
#include "Render/MeshletAsset.h"
#include "Render/MeshletRenderPath.h"
#include "Core/CVar.h"
#include "Render/MeshletCullPass.h"
#include "Render/HizPyramid.h"
#include "Render/RenderResources.h"
#include "Render/VisibilityBuffer.h"

#include <sstream>

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstring>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/matrix_inverse.hpp>
// P3-5：把几何 pass 的参数块交给构建期反射（TM-12 从 SSAO 扩到几何 pass）。
// 下面这些常量由 tools/SpirvReflect.cpp 从 mrt.vert.spv / mrt.frag.spv 反射生成，
// 是 GLSL 与 C++ 的唯一真值 —— 手写偏移一旦漂移就编译失败，而不是等画面错位。
#include "mrt.frag.reflect.h"
#include "mrt.vert.reflect.h"

namespace geometryVertReflect = tiny::reflect::mrt_vert;
namespace geometryFragReflect = tiny::reflect::mrt_frag;

static_assert(sizeof(SimplePushConstantData) == geometryVertReflect::kPushBlockSize,
              "SimplePushConstantData 与 mrt.vert 的 push block 大小不一致");
static_assert(sizeof(SimplePushConstantData) == geometryFragReflect::kPushBlockSize,
              "SimplePushConstantData 与 mrt.frag 的 push block 大小不一致");
static_assert(offsetof(SimplePushConstantData, modelMatrix) == geometryVertReflect::kPushModelMatrixOffset,
              "SimplePushConstantData.modelMatrix 偏移漂移");
static_assert(offsetof(SimplePushConstantData, normalMatrix) == geometryVertReflect::kPushNormalMatrixOffset,
              "SimplePushConstantData.normalMatrix 偏移漂移");
static_assert(offsetof(SimplePushConstantData, materialId) == geometryVertReflect::kPushMaterialOffset,
              "SimplePushConstantData.materialId 偏移漂移（GLSL 侧是 int32_t2 material）");
static_assert(offsetof(SimplePushConstantData, alphaCutoff) == geometryVertReflect::kPushAlphaCutoffOffset,
              "SimplePushConstantData.alphaCutoff 偏移漂移");
static_assert(offsetof(SimplePushConstantData, alphaMasked) == geometryVertReflect::kPushAlphaMaskedOffset,
              "SimplePushConstantData.alphaMasked 偏移漂移");
static_assert(offsetof(SimplePushConstantData, albedoFallback) == geometryVertReflect::kPushAlbedoFallbackOffset,
              "SimplePushConstantData.albedoFallback 偏移漂移");
static_assert(offsetof(SimplePushConstantData, checkerScale) == geometryVertReflect::kPushCheckerScaleOffset,
              "SimplePushConstantData.checkerScale 偏移漂移");
static_assert(offsetof(SimplePushConstantData, checkerUvTransform) == geometryVertReflect::kPushCheckerUvTransformOffset,
              "SimplePushConstantData.checkerUvTransform 偏移漂移");
static_assert(offsetof(SimplePushConstantData, terrainMode) == geometryVertReflect::kPushTerrainModeOffset,
              "SimplePushConstantData.terrainMode 偏移漂移");
static_assert(offsetof(SimplePushConstantData, terrainMinY) == geometryVertReflect::kPushTerrainMinYOffset,
              "SimplePushConstantData.terrainMinY 偏移漂移");
static_assert(offsetof(SimplePushConstantData, terrainHeightRange) == geometryVertReflect::kPushTerrainHeightRangeOffset,
              "SimplePushConstantData.terrainHeightRange 偏移漂移");
static_assert(offsetof(SimplePushConstantData, terrainDetailStrength) == geometryVertReflect::kPushTerrainDetailStrengthOffset,
              "SimplePushConstantData.terrainDetailStrength 偏移漂移");
static_assert(offsetof(SimplePushConstantData, terrainUvTiling) == geometryVertReflect::kPushTerrainUvTilingOffset,
              "SimplePushConstantData.terrainUvTiling 偏移漂移");
static_assert(offsetof(SimplePushConstantData, terrainMaterialStyle) == geometryVertReflect::kPushTerrainMaterialStyleOffset,
              "SimplePushConstantData.terrainMaterialStyle 偏移漂移");
static_assert(offsetof(SimplePushConstantData, terrainLodBlend) == geometryVertReflect::kPushTerrainLodBlendOffset,
              "SimplePushConstantData.terrainLodBlend 偏移漂移");
static_assert(offsetof(SimplePushConstantData, terrainLodBlendMode) == geometryVertReflect::kPushTerrainLodBlendModeOffset,
              "SimplePushConstantData.terrainLodBlendMode 偏移漂移");
static_assert(offsetof(SimplePushConstantData, gpuScene) == geometryVertReflect::kPushGpuSceneOffset,
              "SimplePushConstantData.gpuScene 偏移漂移");
static_assert(offsetof(SimplePushConstantData, terrainBatched) == geometryVertReflect::kPushTerrainBatchedOffset,
              "SimplePushConstantData.terrainBatched 偏移漂移");
static_assert(offsetof(SimplePushConstantData, clipY) == geometryVertReflect::kPushClipYOffset,
              "SimplePushConstantData.clipY 偏移漂移");
static_assert(offsetof(SimplePushConstantData, clipMode) == geometryVertReflect::kPushClipModeOffset,
              "SimplePushConstantData.clipMode 偏移漂移");
// mrt.vert 的 GlobalUbo 只声明到 previousProjectionView（208 字节），
// 这里锁住共享前缀的最后一个成员；完整 GlobalUbo 的锁在 DescriptorManager.cpp。
static_assert(offsetof(GlobalUbo, previousProjectionView) == geometryVertReflect::kUboPreviousProjectionViewOffset,
              "GlobalUbo.previousProjectionView 偏移漂移（mrt.vert 视角）");
#include "Scene/RenderInterpolation.h"
#include "Scene/SkyCamera.h"
#include <cstdlib>
#include <cstdio>
#include <iostream>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

GeometrySystem::GeometrySystem(Device& device, VkFormat depthFormat,
                               VkDescriptorSetLayout globalSetLayout,
                               VkDescriptorSetLayout materialSetLayout,
                               VkDescriptorSetLayout terrainSetLayout,
                               VkDescriptorSetLayout sceneInstanceSetLayout,
                               SceneGpuBatch* sceneGpuBatch,
                               TerrainMeshArena* terrainMeshArena)
    : vulkanDevice(device), depthFormat(depthFormat),
      sceneGpuBatch(sceneGpuBatch), sceneInstanceSetLayout(sceneInstanceSetLayout),
      globalSetLayout(globalSetLayout), materialSetLayout(materialSetLayout),
      terrainMeshArena(terrainMeshArena)
{
    createPipelineLayout(globalSetLayout, materialSetLayout, terrainSetLayout, sceneInstanceSetLayout);
    createPipelines();
    createTerrainIndirectBuffers();
    createTerrainGpuSelection();
}

GeometrySystem::~GeometrySystem()
{
    shutdownVisibilityBuffer();
    if (hizPyramid != nullptr)
    {
        hizPyramid->shutdown();
        hizPyramid.reset();
    }
    destroyVoxelBatchResources();
    destroyTerrainChunkInstances();
    destroyTerrainGpuSelection();
    destroyTerrainIndirectBuffers();
    vkDestroyPipelineLayout(vulkanDevice.getDevice(), pipelineLayout, nullptr);
}

namespace
{
struct TerrainGpuPushConstants
{
    glm::mat4 viewProjection{ 1.0f };
    glm::vec4 cameraPosition{ 0.0f }; // xyz, w=deltaTime
    glm::uvec4 counts{ 0u };          // x=recordCount
    glm::vec4 lodTiming{ 0.24f, 0.15f, 0.0f, 0.0f };
};
static_assert(sizeof(TerrainGpuPushConstants) == 112,
              "terrain_lod.comp push constant layout mismatch");
} // namespace

void GeometrySystem::createTerrainGpuBuffer(TerrainGpuBuffer& buffer,
                                             VkDeviceSize size,
                                             VkBufferUsageFlags usage,
                                             bool hostVisible)
{
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = usage | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    if (hostVisible)
    {
        allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
                          VMA_ALLOCATION_CREATE_MAPPED_BIT;
    }
    else
    {
        allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    }

    VmaAllocationInfo allocationInfo{};
    if (vmaCreateBuffer(vulkanDevice.getVmaAllocator(), &bufferInfo, &allocInfo,
                        &buffer.buffer, &buffer.allocation,
                        &allocationInfo) != VK_SUCCESS)
    {
        throw std::runtime_error("GeometrySystem: GPU terrain selection buffer creation failed");
    }
    buffer.mapped = allocationInfo.pMappedData;
    buffer.size = size;
    if (hostVisible && !buffer.mapped)
        throw std::runtime_error("GeometrySystem: GPU terrain selection buffer is not mapped");
}

void GeometrySystem::destroyTerrainGpuBuffer(TerrainGpuBuffer& buffer)
{
    if (buffer.buffer != VK_NULL_HANDLE)
        vmaDestroyBuffer(vulkanDevice.getVmaAllocator(), buffer.buffer, buffer.allocation);
    buffer = {};
}

void GeometrySystem::createTerrainGpuSelection()
{
    terrainGpuSelectionAvailable = vulkanDevice.supportsDrawIndirectCount();
    if (!terrainGpuSelectionAvailable)
    {
        std::cout << "[Terrain] GPU selection unavailable | drawIndirectCount=0; using CPU fallback\n";
        return;
    }

    // Descriptor set: records / persistent LOD state / commands / counts /
    // stats / debug mirror. All frames use the same layout, different buffers.
    VkDescriptorSetLayoutBinding bindings[6]{};
    for (uint32_t i = 0; i < 6u; ++i)
    {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }

    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 6;
    layoutInfo.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(vulkanDevice.getDevice(), &layoutInfo, nullptr,
                                    &terrainGpuSetLayout) != VK_SUCCESS)
        throw std::runtime_error("GeometrySystem: GPU terrain descriptor layout failed");

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSize.descriptorCount = 6u * kFramesInFlight;
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = kFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(vulkanDevice.getDevice(), &poolInfo, nullptr,
                               &terrainGpuDescriptorPool) != VK_SUCCESS)
        throw std::runtime_error("GeometrySystem: GPU terrain descriptor pool failed");

    std::array<VkDescriptorSetLayout, kFramesInFlight> layouts{};
    layouts.fill(terrainGpuSetLayout);
    VkDescriptorSetAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocateInfo.descriptorPool = terrainGpuDescriptorPool;
    allocateInfo.descriptorSetCount = kFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    std::array<VkDescriptorSet, kFramesInFlight> sets{};
    if (vkAllocateDescriptorSets(vulkanDevice.getDevice(), &allocateInfo, sets.data()) != VK_SUCCESS)
        throw std::runtime_error("GeometrySystem: GPU terrain descriptor allocation failed");

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(TerrainGpuPushConstants);
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &terrainGpuSetLayout;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(vulkanDevice.getDevice(), &pipelineLayoutInfo, nullptr,
                               &terrainGpuPipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("GeometrySystem: GPU terrain pipeline layout failed");

    terrainGpuPipeline = std::make_unique<ComputePipeline>(
        vulkanDevice, TINY_SHADER_DIR "terrain_lod.comp.spv",
        terrainGpuPipelineLayout);

    const VkDeviceSize recordBytes =
        static_cast<VkDeviceSize>(kTerrainGpuMaxRecords) * sizeof(TerrainGpuChunkRecord);
    const VkDeviceSize stateBytes =
        static_cast<VkDeviceSize>(kTerrainGpuMaxEntities * kTerrainGpuChunksPerEntity) *
        4u * sizeof(int32_t);
    const VkDeviceSize countBytes =
        static_cast<VkDeviceSize>(kTerrainGpuMaxEntities) * sizeof(uint32_t);
    const VkDeviceSize statsBytes =
        static_cast<VkDeviceSize>(kTerrainGpuStatsCount) * sizeof(uint32_t);
    const VkDeviceSize debugBytes =
        static_cast<VkDeviceSize>(kTerrainGpuMaxRecords) *
        kTerrainGpuDebugWords * sizeof(uint32_t);

    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        TerrainGpuFrameResources& resources = terrainGpuFrames[frame];
        createTerrainGpuBuffer(resources.records, recordBytes,
                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        createTerrainGpuBuffer(resources.state, stateBytes,
                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        // Persistent LOD state is read/written by a later frame slot before the
        // first explicit entity reset reaches that slot. Undefined contents can
        // look like a valid in-flight transition, so start every slot at zero.
        std::memset(resources.state.mapped, 0, static_cast<size_t>(stateBytes));
        vmaFlushAllocation(vulkanDevice.getVmaAllocator(),
                           resources.state.allocation, 0, VK_WHOLE_SIZE);
        createTerrainGpuBuffer(resources.counts, countBytes,
                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                               VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
        createTerrainGpuBuffer(resources.stats, statsBytes,
                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        createTerrainGpuBuffer(resources.debug, debugBytes,
                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);

        VkDescriptorBufferInfo infos[6]{};
        infos[0] = { resources.records.buffer, 0, VK_WHOLE_SIZE };
        infos[1] = { resources.state.buffer, 0, VK_WHOLE_SIZE };
        infos[2] = { terrainIndirectBuffers[frame].buffer, 0, VK_WHOLE_SIZE };
        infos[3] = { resources.counts.buffer, 0, VK_WHOLE_SIZE };
        infos[4] = { resources.stats.buffer, 0, VK_WHOLE_SIZE };
        infos[5] = { resources.debug.buffer, 0, VK_WHOLE_SIZE };

        VkWriteDescriptorSet writes[6]{};
        for (uint32_t i = 0; i < 6u; ++i)
        {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = sets[frame];
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(vulkanDevice.getDevice(), 6, writes, 0, nullptr);
        resources.descriptorSet = sets[frame];
        resources.debugValid = false;
        resources.parityExpected.clear();
    }

    std::cout << "[Terrain] GPU selection ready | entities=" << kTerrainGpuMaxEntities
              << " records=" << kTerrainGpuMaxRecords
              << " commandsPerEntity=" << kTerrainGpuCommandsPerEntity
              << " drawIndirectCount=1\n";
}

void GeometrySystem::destroyTerrainGpuSelection()
{
    terrainGpuPipeline.reset();
    for (TerrainGpuFrameResources& resources : terrainGpuFrames)
    {
        destroyTerrainGpuBuffer(resources.records);
        destroyTerrainGpuBuffer(resources.state);
        destroyTerrainGpuBuffer(resources.counts);
        destroyTerrainGpuBuffer(resources.stats);
        destroyTerrainGpuBuffer(resources.debug);
        resources.descriptorSet = VK_NULL_HANDLE;
        resources.debugValid = false;
        resources.parityExpected.clear();
    }
    if (terrainGpuDescriptorPool != VK_NULL_HANDLE)
        vkDestroyDescriptorPool(vulkanDevice.getDevice(), terrainGpuDescriptorPool, nullptr);
    terrainGpuDescriptorPool = VK_NULL_HANDLE;
    if (terrainGpuSetLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(vulkanDevice.getDevice(), terrainGpuSetLayout, nullptr);
    terrainGpuSetLayout = VK_NULL_HANDLE;
    if (terrainGpuPipelineLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(vulkanDevice.getDevice(), terrainGpuPipelineLayout, nullptr);
    terrainGpuPipelineLayout = VK_NULL_HANDLE;
}

bool GeometrySystem::ensureTerrainChunkInstances()
{
    if (terrainChunkInstancesReady)
        return true;
    if (sceneInstanceSetLayout == VK_NULL_HANDLE)
        return false;

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(kTerrainGpuMaxEntities) *
                               kTerrainChunkInstanceStride;
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (terrainChunkInstances[frame].buffer == VK_NULL_HANDLE)
            createTerrainGpuBuffer(terrainChunkInstances[frame], bytes,
                                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        if (terrainChunkInstances[frame].mapped != nullptr)
            std::memset(terrainChunkInstances[frame].mapped, 0, static_cast<size_t>(bytes));
    }

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    // 每个帧槽两个 binding：0 = 实例记录表，1 = 实例 remap（地形路径不读它，
    // 但 set 3 的布局里必须有，否则 vkAllocateDescriptorSets 会失败）。
    poolSize.descriptorCount = 2u * kFramesInFlight;
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = kFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(vulkanDevice.getDevice(), &poolInfo, nullptr,
                               &terrainChunkInstancePool) != VK_SUCCESS)
    {
        std::cout << "[Terrain] chunk instance table unavailable | descriptor pool" << std::endl;
        return false;
    }

    std::array<VkDescriptorSetLayout, kFramesInFlight> layouts{};
    layouts.fill(sceneInstanceSetLayout);
    VkDescriptorSetAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = terrainChunkInstancePool;
    allocInfo.descriptorSetCount = kFramesInFlight;
    allocInfo.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(vulkanDevice.getDevice(), &allocInfo,
                                terrainChunkInstanceSets.data()) != VK_SUCCESS)
    {
        std::cout << "[Terrain] chunk instance table unavailable | descriptor sets" << std::endl;
        return false;
    }

    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        // binding 0 = 实例记录；binding 1 = remap。地形批处理不走实例级剔除，
        // 所以 binding 1 指向同一块实例缓冲就行 —— 它必须存在且是有效的存储缓冲，
        // 但 terrainBatched 的顶点着色器不读它。
        VkDescriptorBufferInfo infos[2] = {
            { terrainChunkInstances[frame].buffer, 0, VK_WHOLE_SIZE },
            { terrainChunkInstances[frame].buffer, 0, VK_WHOLE_SIZE },
        };
        VkWriteDescriptorSet writes[2]{};
        for (uint32_t i = 0; i < 2u; ++i)
        {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = terrainChunkInstanceSets[frame];
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(vulkanDevice.getDevice(), 2, writes, 0, nullptr);
    }

    terrainChunkInstancesReady = true;
    return true;
}

void GeometrySystem::destroyTerrainChunkInstances()
{
    for (TerrainGpuBuffer& buffer : terrainChunkInstances)
    {
        if (buffer.buffer != VK_NULL_HANDLE)
            vmaDestroyBuffer(vulkanDevice.getVmaAllocator(), buffer.buffer, buffer.allocation);
        buffer = {};
    }
    terrainChunkInstanceSets.fill(VK_NULL_HANDLE);
    if (terrainChunkInstancePool != VK_NULL_HANDLE)
        vkDestroyDescriptorPool(vulkanDevice.getDevice(), terrainChunkInstancePool, nullptr);
    terrainChunkInstancePool = VK_NULL_HANDLE;
    terrainChunkInstancesReady = false;
    // F2-f：arena 归 Scene 所有，这里只清掉借用指针。
    terrainMeshArena = nullptr;
}

bool GeometrySystem::ensureVoxelBatchResources()
{
    if (voxelChunkInstancesReady)
        return true;
    if (sceneInstanceSetLayout == VK_NULL_HANDLE)
        return false;

    const VkDeviceSize instanceBytes =
        static_cast<VkDeviceSize>(kVoxelBatchMaxChunks) * kVoxelBatchInstanceStride;
    const VkDeviceSize indirectBytes =
        static_cast<VkDeviceSize>(kVoxelBatchMaxCommands) *
        sizeof(VkDrawIndexedIndirectCommand);

    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (voxelChunkInstances[frame].buffer == VK_NULL_HANDLE)
            createTerrainGpuBuffer(voxelChunkInstances[frame], instanceBytes,
                                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        if (voxelChunkInstances[frame].mapped != nullptr)
            std::memset(voxelChunkInstances[frame].mapped, 0, static_cast<size_t>(instanceBytes));
        if (voxelIndirectBuffers[frame].buffer == VK_NULL_HANDLE)
            createTerrainGpuBuffer(voxelIndirectBuffers[frame], indirectBytes,
                                   VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, true);
    }

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    // 与地形 chunk 实例表同样：每个帧槽两个 binding（0 = 实例记录，1 = 实例 remap）。
    // 体素批次不走实例级剔除，binding 1 指向同一块实例缓冲，只要求它是一个有效的存储缓冲。
    poolSize.descriptorCount = 2u * kFramesInFlight;
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = kFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(vulkanDevice.getDevice(), &poolInfo, nullptr,
                               &voxelChunkInstancePool) != VK_SUCCESS)
    {
        voxelChunkInstancePool = VK_NULL_HANDLE;
        return false;
    }

    std::array<VkDescriptorSetLayout, kFramesInFlight> layouts{};
    layouts.fill(sceneInstanceSetLayout);
    VkDescriptorSetAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = voxelChunkInstancePool;
    allocInfo.descriptorSetCount = kFramesInFlight;
    allocInfo.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(vulkanDevice.getDevice(), &allocInfo,
                                voxelChunkInstanceSets.data()) != VK_SUCCESS)
    {
        vkDestroyDescriptorPool(vulkanDevice.getDevice(), voxelChunkInstancePool, nullptr);
        voxelChunkInstancePool = VK_NULL_HANDLE;
        voxelChunkInstanceSets.fill(VK_NULL_HANDLE);
        return false;
    }

    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        // 两个 binding 都写上：mrt.vert 静态引用了 binding 1（实例级剔除的 remap），
        // 只要它没被更新过，验证层就会在每次 indirect 绘制时报一条 08114。
        VkDescriptorBufferInfo infos[2] = {
            { voxelChunkInstances[frame].buffer, 0, VK_WHOLE_SIZE },
            { voxelChunkInstances[frame].buffer, 0, VK_WHOLE_SIZE },
        };
        VkWriteDescriptorSet writes[2]{};
        for (uint32_t i = 0; i < 2u; ++i)
        {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = voxelChunkInstanceSets[frame];
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(vulkanDevice.getDevice(), 2, writes, 0, nullptr);
    }

    voxelChunkInstancesReady = true;
    return true;
}

void GeometrySystem::destroyVoxelBatchResources()
{
    for (TerrainGpuBuffer& buffer : voxelChunkInstances)
        destroyTerrainGpuBuffer(buffer);
    for (TerrainGpuBuffer& buffer : voxelIndirectBuffers)
        destroyTerrainGpuBuffer(buffer);
    voxelChunkInstanceSets.fill(VK_NULL_HANDLE);
    if (voxelChunkInstancePool != VK_NULL_HANDLE)
        vkDestroyDescriptorPool(vulkanDevice.getDevice(), voxelChunkInstancePool, nullptr);
    voxelChunkInstancePool = VK_NULL_HANDLE;
    voxelChunkInstancesReady = false;
}

void GeometrySystem::createTerrainIndirectBuffers()
{
    const VkDeviceSize size = static_cast<VkDeviceSize>(kTerrainIndirectCapacity) *
                              sizeof(VkDrawIndexedIndirectCommand);
    for (TerrainIndirectBuffer& indirect : terrainIndirectBuffers)
    {
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = size;
        bufferInfo.usage = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                           VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                          VMA_ALLOCATION_CREATE_MAPPED_BIT;

        VmaAllocationInfo allocationInfo{};
        if (vmaCreateBuffer(vulkanDevice.getVmaAllocator(), &bufferInfo, &allocInfo,
                            &indirect.buffer, &indirect.allocation,
                            &allocationInfo) != VK_SUCCESS)
        {
            throw std::runtime_error("GeometrySystem: terrain indirect buffer creation failed");
        }
        indirect.mapped = allocationInfo.pMappedData;
        indirect.capacity = kTerrainIndirectCapacity;
        if (!indirect.mapped)
            throw std::runtime_error("GeometrySystem: terrain indirect buffer is not mapped");
    }
}

void GeometrySystem::destroyTerrainIndirectBuffers()
{
    for (TerrainIndirectBuffer& indirect : terrainIndirectBuffers)
    {
        // VMA_ALLOCATION_CREATE_MAPPED_BIT keeps the mapping owned by the
        // allocation; vmaDestroyBuffer releases it. Calling vmaUnmapMemory()
        // here asserts because no explicit vmaMapMemory() was made.
        if (indirect.buffer != VK_NULL_HANDLE)
            vmaDestroyBuffer(vulkanDevice.getVmaAllocator(), indirect.buffer,
                             indirect.allocation);
        indirect = {};
    }
}

void GeometrySystem::createPipelineLayout(VkDescriptorSetLayout globalSetLayout,
                                          VkDescriptorSetLayout materialSetLayout,
                                          VkDescriptorSetLayout terrainSetLayout,
                                          VkDescriptorSetLayout sceneInstanceSetLayout)
{
    VkPushConstantRange pushConstantRange{};
    pushConstantRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushConstantRange.offset = 0;
    pushConstantRange.size = geometryVertReflect::kPushBlockSize;

    std::vector<VkDescriptorSetLayout> descriptorSetLayouts{ globalSetLayout, materialSetLayout, terrainSetLayout };
    // F1：set 3 = 实例缓冲。没有 GPU 批时也照常建布局（复用 set 0 的布局占位），
    // 免得管线布局随运行期状态变化而需要重建。
    descriptorSetLayouts.push_back(sceneInstanceSetLayout != VK_NULL_HANDLE
                                       ? sceneInstanceSetLayout
                                       : globalSetLayout);

    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = static_cast<uint32_t>(descriptorSetLayouts.size());
    pipelineLayoutInfo.pSetLayouts = descriptorSetLayouts.data();
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushConstantRange;

    if (vkCreatePipelineLayout(vulkanDevice.getDevice(), &pipelineLayoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("GeometrySystem: pipeline layout failed!");
}

void GeometrySystem::recreatePipelines()
{
    // 决策 169：线框档切档 / 面板「重建管线」按钮都走这里。
    // 管线在创建时就把多边形模式写死，所以只能重建；调用方必须在帧首、
    // 命令缓冲未开始录制之前调用（vkDeviceWaitIdle 之后）。
    createPipelines();
    // 决策 219（TD-29）：网格几何走 MeshletRenderPath 的手写管线，不在 createPipelines 的
    // 五条里 —— 不一起重建的话，线框档下普通几何是线、包好的 meshlet 资产仍是实心面。
    if (meshletRenderPath && meshletRenderPath->ready())
    {
        const bool wireframe = tiny::cvar::Registry::instance().getBool("r.render.wireframeView");
        std::string error;
        if (meshletRenderPath->recreatePipelines(wireframe, error))
            std::cout << "[Pipelines] meshlet rebuilt | wireframe=" << (wireframe ? 1 : 0) << "\n";
        else
            std::cerr << "[Pipelines] meshlet rebuild failed: " << error << "\n";
    }
}

void GeometrySystem::createPipelines()
{
    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    // 决策 167：下面这几条是场景几何管线（几何 / early-Z / grid / skybox / sky-geometry），
    // 允许 B1 线框模式把多边形模式换成 VK_POLYGON_MODE_LINE；其余 pass 一律保持 FILL。
    config.wireframeEligible = true;

    // 动态渲染：附件格式必须与渲染图里 writeColor 的顺序完全一致
    config.colorAttachmentFormats = {
        GBufferFormat::Position, GBufferFormat::Normal, GBufferFormat::Albedo, GBufferFormat::Pbr,
        GBufferFormat::Velocity
    };
    config.depthAttachmentFormat = depthFormat;
    config.pipelineLayout = pipelineLayout;

    // 5 个颜色附件（含 P5-1 的 velocity），混合全部关闭
    VkPipelineColorBlendAttachmentState defaultAttachment = config.colorBlendAttachments[0];
    config.colorBlendAttachments.assign(5, defaultAttachment);
    config.colorBlendInfo.attachmentCount = 5;
    config.colorBlendInfo.pAttachments = config.colorBlendAttachments.data();

    geometryPipeline = std::make_unique<Pipeline>(vulkanDevice,
        TINY_SHADER_DIR "mrt.vert.spv", TINY_SHADER_DIR "mrt.frag.spv", config);
    // 决策 110：不透明几何管线。同一份 mrt.frag 用 -DTINY_EARLY_Z 编出的变体：
    // 片元里没有 discard，且带 layout(early_fragment_tests) —— 整条管线因此能吃到
    // early-Z / hi-Z（实测 default 场景两条提交路径各省 0.28~0.36 ms）。
    // 含 discard 的材质（alpha-test、地形 LOD dither、水面裁剪）仍走上面那条管线。
    geometryOpaquePipeline = std::make_unique<Pipeline>(vulkanDevice,
        TINY_SHADER_DIR "mrt.vert.spv", TINY_SHADER_DIR "mrt_earlyz.frag.spv", config);
    gridPipeline = std::make_unique<Pipeline>(vulkanDevice,
        TINY_SHADER_DIR "grid_mrt.vert.spv", TINY_SHADER_DIR "grid_mrt.frag.spv", config);

    // 天空盒：不写深度、深度比较改成 LESS_OR_EQUAL（配合 gl_Position = pos.xyww）
    config.rasterizationInfo.cullMode = VK_CULL_MODE_NONE;
    config.depthStencilInfo.depthWriteEnable = VK_FALSE;
    config.depthStencilInfo.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    skyboxPipeline = std::make_unique<Pipeline>(vulkanDevice,
        TINY_SHADER_DIR "skybox_mrt.vert.spv", TINY_SHADER_DIR "skybox_mrt.frag.spv", config);

    // 决策 235：天空球（sky_sphere.frag，顶点复用 skybox_mrt.vert）。配置同上一条：
    // 不写深度、LESS_OR_EQUAL、不剔背面 —— 日盘/光晕/朝向全在片元里算。
    skySpherePipeline = std::make_unique<Pipeline>(vulkanDevice,
        TINY_SHADER_DIR "skybox_mrt.vert.spv", TINY_SHADER_DIR "sky_sphere.frag.spv", config);

    // D3b：几何天空用同一套"不写深度 + LESS_OR_EQUAL"配置，但着色器自己把
    // 顶点压到远平面（gl_Position.z = w * 0.999999）。
    skyGeometryPipeline = std::make_unique<Pipeline>(vulkanDevice,
        TINY_SHADER_DIR "sky_geometry.vert.spv", TINY_SHADER_DIR "sky_geometry.frag.spv", config);
}

bool GeometrySystem::loadMeshletRenderAsset(const char* path, std::string& error)
{
    tiny::meshlet::MeshletAsset asset;
    if (!tiny::meshlet::loadMeshletAsset(path, asset, error))
    {
        return false;
    }
    auto renderPath = std::make_unique<tiny::meshletrender::MeshletRenderPath>();
    // 决策 111：展开顶点/索引表几十 MB，必须走 device-local（借图形队列做一次性 staging 拷贝）。
    const QueueFamilyIndices uploadFamilies = vulkanDevice.findPhysicalQueueFamilies();
    const uint32_t uploadFamily = uploadFamilies.graphicsFamily.has_value()
                                      ? *uploadFamilies.graphicsFamily
                                      : 0u;
    if (!renderPath->init(vulkanDevice.getDevice(), vulkanDevice.getPhysicalDevice(), asset, error,
                          vulkanDevice.getGraphicsQueue(), uploadFamily, globalSetLayout, materialSetLayout))
    {
        return false;
    }
    meshletRenderPath = std::move(renderPath);
    // P6-5 ⑤：簇表在 initVisibilityBuffer 之后才装载，每簇材质表要按资产里的簇数重排一次，
    // 否则 resolvePixels 拿到的 clusterCount 是 0，所有像素都会被判成 unknown cluster。
    visibilityClusterMaterials.assign(meshletRenderPath->clusterCount(), 0u);
    // P6-5 ⑤：可见性图已经建好的话，立刻把 set 2 binding 3 挂上；没建就等 initVisibilityBuffer 再来挂。
    if (visibilityBuffer != nullptr && visibilityBuffer->ready())
    {
        std::string bindError;
        visibilityBound = meshletRenderPath->bindVisibilityView(visibilityBuffer->view(), bindError);
    }
    // 决策 127：几何耗时归因探针 —— 片元只写常量，量「片元着色」与「光栅/附件写」的比例。
    meshletRenderPath->setCheapFragEnabled(meshletCheapFrag);

    // 决策 121：把每簇的局部包围球与层级留一份在 CPU 侧 —— LOD 探针要复刻
    // shaders/cluster_cull.comp 的 leafTarget()，不改着色器也能拿到选择器的输入分布。
    meshletLodSpheres.clear();
    meshletLodLevels.clear();
    meshletLodLevelCount = 0u;
    meshletLodSpheres.reserve(asset.clusters.size());
    meshletLodLevels.reserve(asset.clusters.size());
    for (const tiny::meshlet::MeshletClusterPacked& cluster : asset.clusters)
    {
        meshletLodSpheres.push_back(glm::vec4(cluster.boundsCenter[0], cluster.boundsCenter[1],
                                              cluster.boundsCenter[2], cluster.boundsRadius));
        const uint32_t level = tiny::meshlet::unpackLodLevel(cluster.word1);
        meshletLodLevels.push_back(level);
        meshletLodLevelCount = std::max(meshletLodLevelCount, level + 1u);
    }

    // 决策 116：替换绘制的匹配键 = meshlet 资产文件名（去目录、去扩展名、转小写）。
    // 场景里的实体带的是原始网格路径（p6-2m.obj），资产名（p6-2m.idx）与它同 stem。
    {
        std::string name(path != nullptr ? path : "");
        const std::size_t slash = name.find_last_of("/\\");
        if (slash != std::string::npos)
        {
            name.erase(0, slash + 1u);
        }
        const std::size_t dot = name.find_last_of('.');
        if (dot != std::string::npos)
        {
            name.erase(dot);
        }
        meshletReplaceKey.clear();
        meshletReplaceKey.reserve(name.size());
        for (char c : name)
        {
            meshletReplaceKey.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }

    // GPU 剔除：设备支持 drawIndirectCount 才有意义（vkCmdDrawIndexedIndirectCount 否则不可用）。
    if (vulkanDevice.supportsDrawIndirectCount())
    {
        auto cull = std::make_unique<tiny::meshlet::MeshletCullPass>();
        if (cull->initGpu(vulkanDevice.getDevice(), vulkanDevice.getPhysicalDevice(), asset))
        {
            meshletCullPass = std::move(cull);
            meshletIndirectReady = true;
        }
    }
    // 决策 114：缺省臂是 run 合并命令（连续可见簇合一条 firstIndex 命令，一帧不搬索引）；
    // 下面两条只剩对照用途：--meshlet-per-cluster（逐簇命令表）、
    // --meshlet-full-index（一条命令过全表，不可见簇靠 VS 读 state[] 退化）。
    meshletSingleCommandReady = false;
    meshletRunCommandReady = false;
    if (meshletRenderPath && meshletRenderPath->ready() && meshletCullPass && meshletIndirectReady)
    {
        std::string bindError;
        if (!meshletRenderPath->bindClusterState(meshletCullPass->stateBuffer(),
                                                 meshletCullPass->stateClusterCount(), bindError))
        {
            std::cerr << "[meshlet-render] 单命令臂未接好，退回逐簇命令表："
                      << bindError << std::endl;
        }
        else if (meshletPerCluster)
        {
            meshletRenderPath->setSingleCommandEnabled(false);
            std::cout << "[meshlet-render] command arm: per-cluster (P6-3 command table)"
                      << " | indices " << meshletRenderPath->singleCommandIndexCount() << std::endl;
        }
        else if (meshletFullIndex || meshletRenderPath->indexBaseBuffer() == VK_NULL_HANDLE)
        {
            // 决策 111 臂；也是 run 臂没建起索引基址表时的退路。
            meshletRenderPath->setSingleCommandEnabled(true);
            meshletSingleCommandReady = true;
            std::cout << "[meshlet-render] command arm: "
                      << (meshletFullIndex ? "single full-index command + VS state cull"
                                           : "single full-index command (index base table unavailable)")
                      << " | indices " << meshletRenderPath->singleCommandIndexCount() << std::endl;
        }
        else
        {
            // 决策 114 起的缺省臂：run 合并命令。命令条数由 compute 写进计数器，
            // firstIndex 直接指全索引表，一帧不搬索引，也不画逐簇命令表。
            meshletRenderPath->setSingleCommandEnabled(false);
            meshletRunCommandReady = true;
            std::cout << "[meshlet-render] command arm: run-merged commands (no index copy)"
                      << " | clusters " << meshletCullPass->stateClusterCount()
                      << " | indices " << meshletRenderPath->singleCommandIndexCount() << std::endl;
        }
    }
    return true;
}
bool GeometrySystem::meshletGpuCullReady() const
{
    return meshletCullEnabled && meshletIndirectReady && meshletCullPass && meshletCullPass->gpuReady();
}

bool GeometrySystem::meshletSubmittedStats(uint32_t& outDrawCommands, uint32_t& outTriangles,
                                           uint32_t* outFirstInstanceCount, uint32_t* outVertexSlots) const
{
    outDrawCommands = 0u;
    outTriangles = 0u;
    if (outVertexSlots != nullptr)
    {
        *outVertexSlots = 0u;
    }
    if (!meshletGpuCullReady() || !meshletRenderPath || !meshletRenderPath->ready())
    {
        return false;
    }
    return meshletRenderPath->lastBatchCounts(meshletLastFrameIndex, outDrawCommands, outTriangles,
                                              outFirstInstanceCount, outVertexSlots);
}

uint32_t GeometrySystem::meshletEmittedClusterCount() const
{
    if (!meshletGpuCullReady() || !meshletCullPass)
    {
        return 0u;
    }
    return meshletCullPass->emittedClusterCount();
}

void GeometrySystem::resolveMeshletReplacement(FrameInfo& frameInfo)
{
    if (!meshletReplace || meshletReplacementFrame == frameInfo.frameNumber)
    {
        return;
    }
    meshletReplacementFrame = frameInfo.frameNumber;
    meshletReplacementValid = false;
    meshletReplacedModel = nullptr;
    if (!meshletReplaceKey.empty())
    {
        auto view = frameInfo.registry.view<MeshComponent, WorldTransformComponent>();
        for (entt::entity entity : view)
        {
            const MeshComponent& mesh = view.get<MeshComponent>(entity);
            if (!mesh.model)
            {
                continue;
            }
            std::string source = mesh.model->getSourcePath();
            std::transform(source.begin(), source.end(), source.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (source.find(meshletReplaceKey) == std::string::npos)
            {
                continue;
            }
            const WorldTransformComponent& world = view.get<WorldTransformComponent>(entity);
            meshletReplacedModel = mesh.model.get();
            meshletReplacementMatrix = world.matrix;
            meshletReplacementValid = true;
            // 决策 117：记下材质槽位（材质因子表下标），替换臂用它取 baseColor/metallic/roughness。
            const MaterialComponent* materialComp = frameInfo.registry.try_get<MaterialComponent>(entity);
            meshletReplacementMaterialSlot = materialComp ? materialComp->materialSetIndex : 0xFFFFFFFFu;
            break;
        }
    }
    if (sceneGpuBatch != nullptr)
    {
        sceneGpuBatch->setExcludedModel(meshletReplacementValid ? meshletReplacedModel : nullptr);
    }
    if (!meshletReplaceLogged)
    {
        meshletReplaceLogged = true;
        if (meshletReplacementValid)
        {
            std::cout << "[meshlet-render] replace draw | key " << meshletReplaceKey
                      << " | excluded from merged batch, meshlet uses its world matrix" << std::endl;
        }
        else
        {
            std::cerr << "[meshlet-render] replace draw: 场景里没找到与 " << meshletReplaceKey
                      << " 同名的模型，仍按预览摆位画" << std::endl;
        }
    }
}

glm::mat4 GeometrySystem::meshletModelMatrix(const FrameInfo& frameInfo) const
{
    if (meshletReplacementValid)
    {
        // 决策 116：替换绘制 —— 直接用被替换实体的世界矩阵。资产顶点本来就是模型空间，
        // 所以既不加预览距离、也不做「移到原点」的居中平移。
        return meshletReplacementMatrix;
    }
    // 预览摆位（P6-3 起的默认姿态）：整颗几何铺在相机正前方 50 单位处、占视口高度 80%。
    // 视图空间是 +Z 朝前（投影矩阵 w = z_view），所以相机朝向取 inverseView 的第三列、不加负号。
    const glm::mat4 inverseView = glm::inverse(frameInfo.viewMatrix);
    const glm::vec3 cameraPosition(inverseView[3]);
    const glm::vec3 cameraForward = glm::normalize(glm::vec3(inverseView[2]));
    const float assetRadius = meshletRenderPath->boundsRadius() > 1.0e-3f
                                  ? meshletRenderPath->boundsRadius()
                                  : 1.0f;
    const float previewDistance = 50.0f;
    const float previewScale =
        (0.8f * std::tan(glm::radians(30.0f)) * previewDistance) / assetRadius;
    const glm::vec3 placement = cameraPosition + cameraForward * previewDistance;
    // 资产顶点是照着原始模型坐标存的，包围球中心不在原点；先把它移到原点再缩放。
    const float* assetCenter = meshletRenderPath->boundsCenter();
    glm::mat4 model = glm::translate(glm::mat4(1.0f), placement);
    model = glm::scale(model, glm::vec3(previewScale));
    model = glm::translate(model, glm::vec3(-assetCenter[0], -assetCenter[1], -assetCenter[2]));
    return model;
}

void GeometrySystem::initHizPyramid(VkExtent2D extent)
{
    if (extent.width == 0u || extent.height == 0u)
    {
        return;
    }
    if (hizPyramid == nullptr)
    {
        hizPyramid = std::make_unique<tiny::hzb::HizPyramid>();
    }
    hizPyramid->init(vulkanDevice, extent);
}

void GeometrySystem::resizeHizPyramid(VkExtent2D extent)
{
    if (extent.width == 0u || extent.height == 0u)
    {
        return;
    }
    if (hizPyramid == nullptr)
    {
        // 还没建过（resize 早于 init 的异常顺序）：按同样的入口补建。
        initHizPyramid(extent);
        return;
    }
    hizPyramid->resize(extent);
}

bool GeometrySystem::hizReady() const
{
    return hizPyramid != nullptr && hizPyramid->ready();
}

void GeometrySystem::initVisibilityBuffer(VkExtent2D extent)
{
    if (extent.width == 0u || extent.height == 0u)
    {
        return;
    }
    if (visibilityBuffer == nullptr)
    {
        visibilityBuffer = std::make_unique<tiny::visbuf::VisibilityBuffer>();
    }
    tiny::visbuf::VisibilityBufferDesc desc;
    desc.width = extent.width;
    desc.height = extent.height;
    if (!visibilityBuffer->init(vulkanDevice.getDevice(), vulkanDevice.getPhysicalDevice(), desc))
    {
        return;
    }
    // 诊断读回用的一次性命令池（--stats-frame / 自检才会用到）。
    if (visibilityReadbackPool == VK_NULL_HANDLE)
    {
        const QueueFamilyIndices families = vulkanDevice.findPhysicalQueueFamilies();
        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = families.graphicsFamily.has_value() ? *families.graphicsFamily : 0u;
        vkCreateCommandPool(vulkanDevice.getDevice(), &poolInfo, nullptr, &visibilityReadbackPool);
    }
    // 每簇 -> 材质表（P6-5 冻结接缝）。当前材质号一律 0：可见性统计不看材质号。
    const uint32_t clusterCount = (meshletRenderPath != nullptr) ? meshletRenderPath->clusterCount() : 0u;
    visibilityClusterMaterials.assign(clusterCount, 0u);
    visibilityBound = false;
    if (meshletRenderPath != nullptr && meshletRenderPath->ready())
    {
        std::string bindError;
        visibilityBound = meshletRenderPath->bindVisibilityView(visibilityBuffer->view(), bindError);
    }
}

void GeometrySystem::resizeVisibilityBuffer(VkExtent2D extent)
{
    if (extent.width == 0u || extent.height == 0u)
    {
        return;
    }
    if (visibilityBuffer == nullptr)
    {
        initVisibilityBuffer(extent);
        return;
    }
    visibilityBuffer->shutdown();
    visibilityBound = false;
    initVisibilityBuffer(extent);
}

void GeometrySystem::shutdownVisibilityBuffer()
{
    if (visibilityBuffer != nullptr)
    {
        visibilityBuffer->shutdown();
        visibilityBuffer.reset();
    }
    visibilityBound = false;
    visibilityClusterMaterials.clear();
    if (visibilityReadbackPool != VK_NULL_HANDLE)
    {
        vkDestroyCommandPool(vulkanDevice.getDevice(), visibilityReadbackPool, nullptr);
        visibilityReadbackPool = VK_NULL_HANDLE;
    }
}

bool GeometrySystem::visibilityReady() const
{
    return visibilityBound && visibilityBuffer != nullptr && visibilityBuffer->ready();
}

VkImage GeometrySystem::visibilityImage() const
{
    return (visibilityBuffer != nullptr) ? visibilityBuffer->image() : VK_NULL_HANDLE;
}

VkImageView GeometrySystem::visibilityView() const
{
    return (visibilityBuffer != nullptr) ? visibilityBuffer->view() : VK_NULL_HANDLE;
}
bool GeometrySystem::readVisibilityStats(std::string& report)
{
    if (visibilityBuffer == nullptr || !visibilityBuffer->ready() || visibilityBuffer->image() == VK_NULL_HANDLE ||
        visibilityReadbackPool == VK_NULL_HANDLE)
    {
        report = "[visbuf] visibility buffer not ready\n";
        return false;
    }
    const VkDevice device = vulkanDevice.getDevice();
    const VkQueue queue = vulkanDevice.getGraphicsQueue();
    const tiny::visbuf::VisibilityBufferDesc desc = visibilityBuffer->desc();
    const uint32_t pixelCount = desc.width * desc.height;
    const VkDeviceSize byteSize = static_cast<VkDeviceSize>(pixelCount) * sizeof(uint32_t);

    // staging：VMA host-visible 缓冲（与地形 GPU 选择缓冲同一套路）。
    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation stagingAllocation = VK_NULL_HANDLE;
    VmaAllocationInfo stagingInfo{};
    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = byteSize;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    if (vmaCreateBuffer(vulkanDevice.getVmaAllocator(), &bufferInfo, &allocInfo, &staging, &stagingAllocation,
                        &stagingInfo) != VK_SUCCESS)
    {
        report = "[visbuf] staging buffer creation failed\n";
        return false;
    }

    VkCommandBufferAllocateInfo cmdAllocate{};
    cmdAllocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmdAllocate.commandPool = visibilityReadbackPool;
    cmdAllocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAllocate.commandBufferCount = 1u;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device, &cmdAllocate, &cmd) != VK_SUCCESS)
    {
        vmaDestroyBuffer(vulkanDevice.getVmaAllocator(), staging, stagingAllocation);
        report = "[visbuf] vkAllocateCommandBuffers failed\n";
        return false;
    }

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &beginInfo);

    // 图由 Geometry pass 的 writeStorage 声明成 GENERAL；这里从 GENERAL 出去再转回 GENERAL，
    // 渲染图那边的布局认知始终一致（不走 VisibilityBuffer::readback —— 它从 UNDEFINED 起算，
    // 会跟渲染图记的 GENERAL 打架，验证层直接报布局不匹配）。
    VkImageMemoryBarrier toTransfer{};
    toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toTransfer.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = visibilityBuffer->image();
    toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0u,
                         0u, nullptr, 0u, nullptr, 1u, &toTransfer);

    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1u;
    region.imageExtent = VkExtent3D{desc.width, desc.height, 1u};
    vkCmdCopyImageToBuffer(cmd, visibilityBuffer->image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging, 1u, &region);

    VkImageMemoryBarrier backToGeneral = toTransfer;
    backToGeneral.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    backToGeneral.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    backToGeneral.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    backToGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0u,
                         0u, nullptr, 0u, nullptr, 1u, &backToGeneral);

    VkMemoryBarrier hostBarrier{};
    hostBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hostBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0u, 1u, &hostBarrier,
                         0u, nullptr, 0u, nullptr);
    vkEndCommandBuffer(cmd);

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1u;
    submitInfo.pCommandBuffers = &cmd;
    const bool submitted = vkQueueSubmit(queue, 1u, &submitInfo, VK_NULL_HANDLE) == VK_SUCCESS &&
                           vkQueueWaitIdle(queue) == VK_SUCCESS;
    vkFreeCommandBuffers(device, visibilityReadbackPool, 1u, &cmd);

    std::vector<uint32_t> pixels(pixelCount, 0u);
    const bool mapped = submitted && stagingInfo.pMappedData != nullptr;
    if (mapped)
    {
        std::memcpy(pixels.data(), stagingInfo.pMappedData, static_cast<size_t>(byteSize));
    }
    vmaDestroyBuffer(vulkanDevice.getVmaAllocator(), staging, stagingAllocation);
    if (!mapped)
    {
        report = "[visbuf] readback submit or map failed\n";
        return false;
    }

    tiny::visbuf::VisibilityMaterialTable table;
    table.clusterMaterials = visibilityClusterMaterials.empty() ? nullptr : visibilityClusterMaterials.data();
    table.clusterCount = static_cast<uint32_t>(visibilityClusterMaterials.size());
    table.requireKnownClusters = false;
    tiny::visbuf::VisibilityStats stats;
    std::string error;
    if (!tiny::visbuf::resolvePixels(pixels.data(), pixelCount, table, stats, error))
    {
        report = "[visbuf] resolvePixels failed: " + error + "\n";
        return false;
    }
    std::ostringstream out;
    out << "[visbuf] pixels " << stats.pixels << " | written " << stats.written << " | empty " << stats.empty
        << " | clusters " << stats.uniqueClusters << " | triangles " << stats.uniqueTriangles
        << " | unknown clusters " << stats.unknownClusters << " | frames " << visibilityFrames << "\n";
    report = out.str();
    return true;
}


bool GeometrySystem::verifyHizParity(std::string& report) const
{
    if (hizPyramid == nullptr)
    {
        report = "[hiz] gpu parity: pyramid not created\n";
        return false;
    }
    return hizPyramid->verifyGpuReadback(report);
}

void GeometrySystem::recordHizBuild(VkCommandBuffer commandBuffer, VkImageView depthView,
                                    FrameInfo& frameInfo)
{
    if (!hizEnabled || hizPyramid == nullptr || !hizPyramid->ready() || depthView == VK_NULL_HANDLE)
    {
        return;
    }
    // 键用未抖动的 projection * view（决策 139）：簇剔除读的就是这一份，
    // 而几何绘制用的是抖过的 renderProjectionMatrix —— 两份矩阵抖动量每帧都变，
    // 拿抖动矩阵当键会让 usableFor 永远失败。
    const glm::mat4 projectionView = frameInfo.projectionMatrix * frameInfo.viewMatrix;
    hizPyramid->recordBuild(commandBuffer, depthView, frameInfo.frameInFlightIndex,
                            projectionView, frameInfo.frameNumber);
}

void GeometrySystem::recordMeshletCull(VkCommandBuffer commandBuffer, FrameInfo& frameInfo, VkExtent2D viewportExtent)
{
    hizUsedInLastCull = false;
    if (!meshletGpuCullReady() || commandBuffer == VK_NULL_HANDLE || !meshletRenderPath || !meshletRenderPath->ready())
    {
        return;
    }
    // 决策 116：摆位不再在两处各写一遍 —— 剔除与绘制共用 meshletModelMatrix()，
    // 替换绘制时它是实体的世界矩阵，否则是预览姿态。
    const glm::mat4 inverseView = glm::inverse(frameInfo.viewMatrix);
    const glm::vec3 cameraPosition(inverseView[3]);
    const glm::mat4 model = meshletModelMatrix(frameInfo);
    const glm::mat4 meshletViewProjection = frameInfo.projectionMatrix * frameInfo.viewMatrix * model;

    tiny::meshlet::MeshletCullView cullView{};
    std::memcpy(cullView.viewProjection, glm::value_ptr(meshletViewProjection), sizeof(cullView.viewProjection));
    cullView.cameraPosition[0] = cameraPosition.x;
    cullView.cameraPosition[1] = cameraPosition.y;
    cullView.cameraPosition[2] = cameraPosition.z;
    cullView.viewportWidth = viewportExtent.width;
    cullView.viewportHeight = viewportExtent.height;
    cullView.lodBias = 0u;
    cullView.lodBasePixels = (meshletLodBasePixels > 1.0f) ? meshletLodBasePixels : 128.0f;
    cullView.flags = tiny::meshlet::kCullViewFlagFrustum | tiny::meshlet::kCullViewFlagLod;

    // P6-3 复辟（2B）：把上一帧的 Hi-Z 挂到这次剔除上。四个前置条件缺一不可：
    //   * 开关没被 --no-meshlet-hiz / r.meshlet.hzb=false 关掉；
    //   * 金字塔建好、且上一帧确实生产过；
    //   * usableFor 通过（同相机投影视图、同尺寸、帧号紧邻上一帧）；
    //   * 图形帧被提交侧串起来（默认的 g_singleFrameTargets 就是这条）——
    //     否则上一帧的 compute 写和这一帧的 compute 读会在 GPU 上重叠，同步验证层会报 hazard。
    const glm::mat4 cameraProjectionView = frameInfo.projectionMatrix * frameInfo.viewMatrix;
    const bool hizBound = hizEnabled && hizPyramid != nullptr && g_singleFrameTargets
                          && hizPyramid->usableFor(cameraProjectionView, frameInfo.frameNumber,
                                                   viewportExtent.width, viewportExtent.height);
    if (hizBound)
    {
        cullView.flags |= tiny::meshlet::kCullViewFlagHzb;
        cullView.hzbTexelX = static_cast<float>(viewportExtent.width);
        cullView.hzbTexelY = static_cast<float>(viewportExtent.height);
    }

    // 决策 121 探针：LOD 选择器的输入分布（--meshlet-lod-debug，每 30 帧一次）。
    // 复刻 leafTarget()：pixelRadius = radius * 0.5 * viewportHeight * scaleY / clipW，
    // 再按 ratio = base / pixelRadius 逐级下探。base 是手调常数，所以这里给出几组候选下的直方图。
    if (meshletLodDebug && !meshletLodSpheres.empty() && (frameInfo.frameNumber % 30u) == 0u)
    {
        const float* vp = cullView.viewProjection;   // 列主序：vp[col * 4 + row]
        const float scaleY = std::sqrt(vp[1] * vp[1] + vp[5] * vp[5] + vp[9] * vp[9]);
        const float bases[5] = { 64.0f, 96.0f, 128.0f, 192.0f, 256.0f };
        const uint32_t levelCount = (meshletLodLevelCount > 0u) ? meshletLodLevelCount : 1u;
        std::vector<uint32_t> perLevel(levelCount, 0u);
        std::vector<std::vector<uint32_t>> hist(5u, std::vector<uint32_t>(levelCount, 0u));
        std::vector<float> radii;
        radii.reserve(meshletLodSpheres.size() / 4u + 1u);
        for (std::size_t cluster = 0u; cluster < meshletLodSpheres.size(); ++cluster)
        {
            ++perLevel[meshletLodLevels[cluster]];
            if (meshletLodLevels[cluster] != 0u)
            {
                continue;   // 只统计叶子簇：GPU 也是先由叶子算目标层级，再向上聚合
            }
            const glm::vec4& sphere = meshletLodSpheres[cluster];
            const float clipW = vp[3] * sphere.x + vp[7] * sphere.y + vp[11] * sphere.z + vp[15];
            const float pixelRadius = (clipW > 1.0e-6f)
                                          ? (sphere.w * 0.5f * static_cast<float>(cullView.viewportHeight) * scaleY / clipW)
                                          : 0.0f;
            radii.push_back(pixelRadius);
            for (uint32_t candidate = 0u; candidate < 5u; ++candidate)
            {
                uint32_t level = 0u;
                if (pixelRadius > 0.0f)
                {
                    const float ratio = bases[candidate] / pixelRadius;
                    while (level + 1u < levelCount && ratio >= static_cast<float>(1u << (level + 1u)))
                    {
                        ++level;
                    }
                }
                ++hist[candidate][level];
            }
        }
        std::vector<float> sorted = radii;
        std::sort(sorted.begin(), sorted.end());
        auto percentile = [&sorted](float fraction) {
            if (sorted.empty())
            {
                return 0.0f;
            }
            const std::size_t index =
                static_cast<std::size_t>(fraction * static_cast<float>(sorted.size() - 1u) + 0.5f);
            return sorted[std::min(index, sorted.size() - 1u)];
        };
        std::printf("[dbg121] viewport %ux%u | levels %u | clusters/level:", cullView.viewportWidth,
                    cullView.viewportHeight, levelCount);
        for (uint32_t level = 0u; level < levelCount; ++level)
        {
            std::printf(" L%u %u", level, perLevel[level]);
        }
        std::printf("\n");
        std::printf("[dbg121] leaf pixelRadius px: min %.2f p10 %.2f med %.2f p90 %.2f max %.2f | leaves %u\n",
                    percentile(0.0f), percentile(0.1f), percentile(0.5f), percentile(0.9f),
                    percentile(1.0f), static_cast<uint32_t>(radii.size()));
        for (uint32_t candidate = 0u; candidate < 5u; ++candidate)
        {
            const float total = static_cast<float>(radii.empty() ? 1u : radii.size());
            std::printf("[dbg121] base %.0f:", bases[candidate]);
            for (uint32_t level = 0u; level < levelCount; ++level)
            {
                const float share = 100.0f * static_cast<float>(hist[candidate][level]) / total;
                std::printf(" L%u %.1f%%", level, share);
            }
            std::printf("\n");
        }
        std::fflush(stdout);
    }
    tiny::meshlet::MeshletCullInputs inputs{};
    inputs.cmd = commandBuffer;
    inputs.clusterBuffer = meshletRenderPath->clusterBuffer();
    inputs.vertexBuffer = meshletRenderPath->vertexBuffer();
    inputs.indexBuffer = meshletRenderPath->indexBuffer();
    inputs.commandBuffer = meshletRenderPath->gpuIndirectCommands(frameInfo.frameInFlightIndex);
    inputs.counterBuffer = meshletRenderPath->gpuCounterBuffer(frameInfo.frameInFlightIndex);
    inputs.hzbBuffer = hizBound ? hizPyramid->buffer() : VK_NULL_HANDLE;
    inputs.views = &cullView;
    inputs.viewCount = 1u;
    inputs.maxCommands = meshletRenderPath->indirectCommandCount();
    inputs.debugInstances = meshletDebugInstances;
    if (meshletRunCommandReady)
    {
        // 决策 113：run 臂只需要索引基址（binding 7），全表直接当索引缓冲用。
        inputs.indexBaseBuffer = meshletRenderPath->indexBaseBuffer();
        inputs.runCommands = true;
    }
    if (hizBound)
    {
        // 上一帧生产的（compute 写）-> 这一帧簇剔除的读（compute 读）。
        hizPyramid->recordConsumerReadBarrier(commandBuffer);
    }
    if (!meshletCullPass->recordCull(inputs))
    {
        return;
    }
    hizUsedInLastCull = hizBound;
    if (hizBound)
    {
        ++hizUsedFrames;
    }
    // recordCull 内部只做了 COMPUTE -> COMPUTE；画之前补一条到 DRAW_INDIRECT。
    VkMemoryBarrier indirectBarrier{};
    indirectBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    indirectBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    indirectBarrier.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    // 决策 111：单命令臂的 VS 还要读 state[]，所以再补一条 COMPUTE -> VERTEX_SHADER。
    VkMemoryBarrier stateBarrier{};
    stateBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    stateBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    stateBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    // 决策 112：紧凑索引表由 compute 写、由顶点装配阶段读，再补一条 COMPUTE -> VERTEX_INPUT。
    VkMemoryBarrier indexBarrier{};
    indexBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    indexBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    indexBarrier.dstAccessMask = VK_ACCESS_INDEX_READ_BIT;
    const VkMemoryBarrier barriers[3] = {indirectBarrier, stateBarrier, indexBarrier};
    const VkPipelineStageFlags dstStages[3] = {VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                                               VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                                               VK_PIPELINE_STAGE_VERTEX_INPUT_BIT};
    vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         dstStages[0] | dstStages[1] | dstStages[2], 0u, 3u, barriers, 0u, nullptr, 0u,
                         nullptr);
}
void GeometrySystem::terrainShadingRange(const TerrainComponent& terrain,
                                         const EngineSettings& settings,
                                         float& outMinY, float& outRange)
{
    float minY = terrain.config.baseHeight;
    float maxY = terrain.config.baseHeight + std::max(terrain.config.heightScale, 1e-4f);
    const terrain::HeightField* field = terrain.cpuHeightField.get();
    if (field != nullptr && field->maxValue > field->minValue)
    {
        minY = terrain.config.baseHeight + terrain.config.heightScale * field->minValue;
        maxY = terrain.config.baseHeight + terrain.config.heightScale * field->maxValue;
    }
    // 沙层贴着水面：水面落在高度范围内时把水面当作 0 海拔，h=0 就是岸线。
    if (settings.waterEnabled && settings.waterLevel > minY + 0.05f &&
        settings.waterLevel < maxY - 0.5f)
    {
        minY = settings.waterLevel;
    }
    outMinY = minY;
    outRange = std::max(maxY - minY, 1e-4f);
}

void GeometrySystem::render(VkCommandBuffer commandBuffer, FrameInfo& frameInfo)
{
    render(commandBuffer, frameInfo, nullptr);
}

void GeometrySystem::render(VkCommandBuffer commandBuffer, FrameInfo& frameInfo,
                            const GeometryViewOverride* viewOverride)
{
    DescriptorManager& descMgr = *frameInfo.descriptorManager;
    // A5：瓦片系统每帧只准备一次（幂等）；就绪后地形改走瓦片绘制。
    if (terrainTiles != nullptr)
        terrainTiles->prepare(frameInfo);
    const bool terrainTilesActive = terrainTiles != nullptr && terrainTiles->isReady() &&
        !frameInfo.settings.terrainGpuSelectionSelfTest;
    const bool reflection = viewOverride != nullptr && viewOverride->reflection;
    // A2：视图槽位 —— 主视图 0，平面反射 1。两套命令/统计/remap 互不干扰。
    const uint32_t viewIndex = reflection ? 1u : 0u;
    const VkDescriptorSet globalSet =
        (viewOverride != nullptr && viewOverride->globalSet != VK_NULL_HANDLE)
            ? viewOverride->globalSet
            : descMgr.getGlobalSet(frameInfo.frameInFlightIndex);

    // -----------------------------------------------------------------------
    // D-3 bindless：**整帧只绑一次 set 1**。
    //
    // 以前是"每个子网格切材质就 vkCmdBindDescriptorSets 一次"—— Sponza 有
    // 103 个子网格，于是 104 次 draw 伴随多达 104 次描述符集绑定。
    // 现在材质纹理在一个数组里，下标走 push constant，绑定与绘制彻底解耦。
    // -----------------------------------------------------------------------
    VkDescriptorSet sets[] = { globalSet, descMgr.getMaterialSet(), descMgr.getTerrainSet() };
    vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
        pipelineLayout, 0, 3, sets, 0, nullptr);
    frameInfo.telemetry.descriptorBinds += 1;

    // F1：set 3（实例缓冲）在所有图形管线里静态使用，所以整帧也要绑一次，
    // 否则地形/天空盒这些仍走旧路径的绘制会因为 set 3 未绑而通不过验证层。
    if (sceneGpuBatch != nullptr && sceneGpuBatch->isAvailable())
    {
        VkDescriptorSet instanceSet =
            sceneGpuBatch->getInstanceSet(frameInfo.frameInFlightIndex, viewIndex);
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
            pipelineLayout, 3, 1, &instanceSet, 0, nullptr);
        frameInfo.telemetry.descriptorBinds += 1;
    }

    // B-08: terrain material sets are a bounded array. Most frames need one
    // bind; a batch switch occurs only when adjacent terrain entities select a
    // different set. The texture array itself remains bindless.
    uint32_t boundTerrainMaterialSet = 0;
    uint32_t terrainMaterialBatchSet = 0;
    bool terrainMaterialBatchOpen = false;

    // 没材质时用哪个下标：数组尾部允许未绑定（descriptorBindingPartiallyBound），
    // 但"没绑定的内容"采出来是未定义值。所以退化路径不指向数组，
    // 而是让着色器走 materialValid = 0 的分支（直接输出顶点色 / 默认 PBR）。
    const uint32_t fallbackMatId = 0;
    const glm::mat4 viewProjection = viewOverride != nullptr
        ? viewOverride->viewProjection
        : frameInfo.projectionMatrix * frameInfo.viewMatrix;
    const render::SubMeshCuller subMeshCuller(viewProjection);
    const glm::vec3 cameraPosition = viewOverride != nullptr
        ? viewOverride->cameraPosition
        : (frameInfo.cameraTransform
            ? glm::vec3(frameInfo.cameraTransform->getTranslation())
            : glm::vec3(0.0f));

    struct ChunkLodSelection
    {
        bool ready = false;
        bool visible = true;
        glm::vec3 worldMin{ 0.0f };
        glm::vec3 worldMax{ 0.0f };
        render::TerrainLodSelection transition{};
    };

    if (frameInfo.frameNumber % 120u == 0u)
    {
        for (auto it = terrainLodStates.begin(); it != terrainLodStates.end();)
        {
            if (it->second.lastFrame + 120u < frameInfo.frameNumber)
                it = terrainLodStates.erase(it);
            else
                ++it;
        }
    }

    TerrainIndirectBuffer& indirectBuffer =
        terrainIndirectBuffers[frameInfo.frameInFlightIndex];
    auto* indirectCommands =
        static_cast<VkDrawIndexedIndirectCommand*>(indirectBuffer.mapped);
    // F2-b: the arena batch owns indirect commands [0, 2048) in this buffer;
    // the CPU-side chunk path must not overwrite them.
    uint32_t indirectCursor =
        currentTerrainGpuRun.enabled ? kTerrainGpuMaxEntities * kTerrainGpuCommandsPerEntity : 0u;

    // 观测：逐 chunk push 时实际使用的高度归一化范围。与合批路径一样，
    // 流送地形的所有 chunk 必须共享全局 baseHeight/heightScale。
    float terrainShadingMinY = 0.0f;
    float terrainShadingHeightRange = 0.0f;
    bool terrainShadingCaptured = false;
    bool terrainShadingMixed = false;

    // GPU compute selection was recorded in a pre-graphics graph pass.
    const TerrainGpuRunContext& gpuRun = currentTerrainGpuRun;

    // V-04：先把本帧可见的 arena-backed 体素 chunk 收集成实例表 + 间接命令。
    // 主循环随后跳过这些实体，整批只用一条 vkCmdDrawIndexedIndirect 提交。
    // 反射相机复用同一份可见集合，但必须逐实体画（不能覆盖主视角的命令）。
    bool voxelBatchActive = false;
    uint32_t voxelBatchChunks = 0u;
    uint32_t voxelBatchCommands = 0u;
    uint64_t voxelBatchIndices = 0u;
    uint64_t voxelBatchVertices = 0u;
    if (!reflection)
    {
        if (ensureVoxelBatchResources())
        {
            auto* voxelInstances = static_cast<SceneGpuBatch::InstanceRecord*>(
                voxelChunkInstances[frameInfo.frameInFlightIndex].mapped);
            auto* voxelCommands = static_cast<VkDrawIndexedIndirectCommand*>(
                voxelIndirectBuffers[frameInfo.frameInFlightIndex].mapped);
            bool capacityExceeded = false;
    for (entt::entity entity : frameInfo.visibleEntities)
            {
                const MeshComponent* mesh = frameInfo.registry.try_get<MeshComponent>(entity);
                const WorldTransformComponent* world = frameInfo.registry.try_get<WorldTransformComponent>(entity);
                const VoxelChunkComponent* voxel = frameInfo.registry.try_get<VoxelChunkComponent>(entity);
                if (!mesh || !mesh->model || !world || !world->valid || !voxel ||
                    voxel->arenaIndexBase == TerrainMeshArena::kInvalidOffset ||
                    !terrainMeshArena || mesh->model->getIndexCount() == 0u)
                    continue;

                const std::vector<SubMesh>& subMeshes = mesh->model->getSubMeshes();
                uint32_t drawableSubMeshes = 0u;
                for (const SubMesh& subMesh : subMeshes)
                    drawableSubMeshes += (subMesh.indexCount > 0u) ? 1u : 0u;
                if (voxelBatchChunks >= kVoxelBatchMaxChunks ||
                    voxelBatchCommands + drawableSubMeshes > kVoxelBatchMaxCommands)
                {
                    capacityExceeded = true;
                    break;
                }

                const MaterialComponent* materialComp =
                    frameInfo.registry.try_get<MaterialComponent>(entity);
                uint32_t materialSlot = materialComp ? materialComp->materialSetIndex
                                                    : kInvalidMaterialSlot;
                const bool materialValid = materialSlot != kInvalidMaterialSlot;
                if (!materialValid)
                    materialSlot = fallbackMatId;

                float checkerScale = 1.0f;
                glm::vec3 localMin = mesh->model->getBoundsMin();
                glm::vec3 localMax = mesh->model->getBoundsMax();
                const BoundsComponent* boundsComp =
                    frameInfo.registry.try_get<BoundsComponent>(entity);
                if (boundsComp && boundsComp->getLocal().valid)
                {
                    const AABB& local = boundsComp->getLocal();
                    localMin = local.min;
                    localMax = local.max;
                    const glm::vec3 extent = local.max - local.min;
                    const float maxExtent = std::max({ extent.x, extent.y, extent.z });
                    if (maxExtent > 1e-6f)
                        checkerScale = 6.0f / maxExtent;
                }

                SceneGpuBatch::InstanceRecord& record = voxelInstances[voxelBatchChunks];
                record = SceneGpuBatch::InstanceRecord{};
                record.model = world->matrix;
                record.normal = world->normalMatrix;
                record.flags = glm::uvec4(materialSlot, materialValid ? 1u : 0u, 0u, 0u);
                record.misc = glm::vec4(0.0f, checkerScale, 0.0f, 0.0f);
                record.uvTransform = glm::vec4(0.0f);
                record.boundsMin = glm::vec4(localMin, 1.0f);
                record.boundsMax = glm::vec4(localMax, 0.0f);
                record.draw = glm::uvec4(0u);

                const uint32_t instanceIndex = voxelBatchChunks;
                for (const SubMesh& subMesh : subMeshes)
                {
                    if (subMesh.indexCount == 0u || subMesh.isTerrainChunk)
                        continue;
                    VkDrawIndexedIndirectCommand& command =
                        voxelCommands[voxelBatchCommands++];
                    command.indexCount = subMesh.indexCount;
                    command.instanceCount = 1u;
                    command.firstIndex = subMesh.firstIndex + voxel->arenaIndexBase;
                    command.vertexOffset = static_cast<int32_t>(voxel->arenaVertexBase);
                    command.firstInstance = instanceIndex;
                    voxelBatchIndices += subMesh.indexCount;
                }
                voxelBatchVertices += voxel->arenaVertexCount;
                ++voxelBatchChunks;
            }

            if (!capacityExceeded && voxelBatchChunks > 0u)
            {
                voxelBatchActive = true;
                vmaFlushAllocation(vulkanDevice.getVmaAllocator(),
                                   voxelChunkInstances[frameInfo.frameInFlightIndex].allocation,
                                   0, static_cast<VkDeviceSize>(voxelBatchChunks) *
                                          kVoxelBatchInstanceStride);
                vmaFlushAllocation(vulkanDevice.getVmaAllocator(),
                                   voxelIndirectBuffers[frameInfo.frameInFlightIndex].allocation,
                                   0, static_cast<VkDeviceSize>(voxelBatchCommands) *
                                          sizeof(VkDrawIndexedIndirectCommand));
                if (!voxelBatchLogged)
                {
                    voxelBatchLogged = true;
                    std::cout << "[Voxel] arena batch | chunks=" << voxelBatchChunks
                              << " commands=" << voxelBatchCommands
                              << " vertices=" << voxelBatchVertices
                              << " indices=" << voxelBatchIndices
                              << " stride=" << kVoxelBatchInstanceStride
                              << " mode=indirect" << std::endl;
                }
            }
            else if (capacityExceeded && !voxelBatchWarned)
            {
                voxelBatchWarned = true;
                std::cout << "[Voxel] arena batch capacity exceeded | chunks="
                          << voxelBatchChunks << " commands=" << voxelBatchCommands
                          << "; using per-chunk arena draws" << std::endl;
            }
        }
        else if (!voxelBatchWarned)
        {
            voxelBatchWarned = true;
            std::cout << "[Voxel] arena batch unavailable; using per-chunk arena draws" << std::endl;
        }
    }

    // D3b：几何天空的相机锁定参数（每个场景最多一个，取第一个启用的）。
    scene::SkyCameraSettings skyCameraSettings;
    bool hasSkyCamera = false;
    for (auto skyEntity : frameInfo.registry.view<SkyCameraComponent>())
    {
        const auto& skyCamera = frameInfo.registry.get<SkyCameraComponent>(skyEntity);
        if (!skyCamera.enabled)
            continue;
        skyCameraSettings.origin = skyCamera.origin;
        skyCameraSettings.scale = skyCamera.scale;
        hasSkyCamera = true;
        break;
    }

    for (entt::entity entity : frameInfo.visibleEntities)
    {
        const MeshComponent* mesh = frameInfo.registry.try_get<MeshComponent>(entity);
        if (!mesh || !mesh->model)
            continue;
        // 决策 116：这颗模型已交给 meshlet 替换绘制，CPU 路径不要再画一遍。
        if (meshletReplacementValid && mesh->model.get() == meshletReplacedModel)
            continue;

        const WorldTransformComponent* worldTransform =
            frameInfo.registry.try_get<WorldTransformComponent>(entity);
        if (!worldTransform)
            continue;

        const RenderTagComponent* tag = frameInfo.registry.try_get<RenderTagComponent>(entity);
        const MaterialComponent* materialComp = frameInfo.registry.try_get<MaterialComponent>(entity);

        const bool isSkybox = tag && tag->isSkybox;
        const bool isGrid = tag && tag->isGrid;
        const bool isTerrain = tag && tag->isTerrain;
        const bool isSkyGeometry = tag && tag->isSkyGeometry;
        // D3b：场景里有几何天空时，2D 天空盒退场 —— 两者都画在远平面、
        // 都不写深度，谁后画谁覆盖，留着只会把几何天空盖掉。
        if (isSkybox && hasSkyCamera)
            continue;
        // 场景组件 scene.sky 关掉时天空球整个不画。
        if (isSkybox && !frameInfo.settings.skyEnabled)
            continue;
        // 反射里不重建编辑器网格辅助线；它没有材质，只会多出一层线。
        if (reflection && isGrid)
            continue;
        const TerrainComponent* terrain = frameInfo.registry.try_get<TerrainComponent>(entity);
        const VoxelChunkComponent* voxelChunk =
            frameInfo.registry.try_get<VoxelChunkComponent>(entity);
        const bool voxelArenaBacked = voxelChunk != nullptr && terrainMeshArena != nullptr &&
            voxelChunk->arenaIndexBase != TerrainMeshArena::kInvalidOffset;
        const uint32_t entityId = static_cast<uint32_t>(entt::to_integral(entity));
        const auto gpuSlotIt = gpuRun.entitySlots.find(entityId);
        const bool terrainGpuEntity =
            isTerrain && gpuRun.enabled && gpuSlotIt != gpuRun.entitySlots.end();
        const uint32_t terrainGpuSlot = terrainGpuEntity ? gpuSlotIt->second : 0u;

        // When GPU selection is active, never mix in CPU-generated indirect
        // commands for a terrain entity that could not get a slot: both paths
        // would write the same indirect buffer. Skipping the overflow entity is
        // safer and explicit (capacity is 64 entities / 1024 chunk records).
        // A5：瓦片接管后，地形实体不再走旧的分块 / 单 chunk / GPU 选择绘制路径。
        if (isTerrain && terrainTilesActive)
            continue;
        if (isTerrain && gpuRun.enabled && !terrainGpuEntity)
            continue;

        // F1：普通网格交给 SceneGpuBatch 的 GPU 驱动提交（实例缓冲 + compute 剔除 +
        // indirect draw）。天空盒、网格辅助线、地形仍然留在下面的 CPU 路径。
        if (sceneGpuBatch != nullptr && sceneGpuBatch->useGpuPath(frameInfo) &&
            sceneGpuBatch->hasInstances() &&
            !isSkybox && !isGrid && !isTerrain && !isSkyGeometry && !voxelArenaBacked &&
            !mesh->model->isDynamic() &&
            mesh->model->getIndexCount() > 0)
        {
            continue;
        }

        // 体素专用间接批已经覆盖本实体时不再逐块提交。
        if (!reflection && voxelArenaBacked && voxelBatchActive)
            continue;

        if (isTerrain)
        {
            uint32_t materialSet = terrain ? terrain->config.materialSetIndex : 0u;
            if (materialSet >= DescriptorManager::kTerrainSetCount)
            {
                materialSet = 0u;
                ++frameInfo.telemetry.terrainMaterialFallbacks;
            }
            if (!terrainMaterialBatchOpen || materialSet != terrainMaterialBatchSet)
            {
                ++frameInfo.telemetry.terrainMaterialBatches;
                if (terrainMaterialBatchOpen)
                    ++frameInfo.telemetry.terrainMaterialSwitches;
                terrainMaterialBatchOpen = true;
                terrainMaterialBatchSet = materialSet;
            }
            if (materialSet != boundTerrainMaterialSet)
            {
                VkDescriptorSet terrainSet = descMgr.getTerrainSet(materialSet);
                vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                    pipelineLayout, 2, 1, &terrainSet, 0, nullptr);
                boundTerrainMaterialSet = materialSet;
                frameInfo.telemetry.descriptorBinds += 1;
            }
        }

        uint32_t terrainLodCount = 1;
        float terrainLodDistanceScale = 1.0f;
        if (isTerrain && terrain)
        {
            terrainLodCount = std::clamp(terrain->config.lodLevelCount, 1u, 3u);
            terrainLodDistanceScale = terrain->config.lodDistanceScale;
        }
        TerrainEntityLodState* terrainState = nullptr;
        // 反射用独立相机，绝不能把主视角的 LOD 状态改掉。这里只读选择结果，
        // 不写 terrainLodStates（否则主画面会跟着反射相机抖动/跳 LOD）。
        if (!reflection && isTerrain && terrain && mesh->model && !terrainGpuEntity)
        {
            TerrainEntityLodState& state = terrainLodStates[entityId];
            if (state.model != mesh->model.get() || state.revision != terrain->revision)
            {
                state = TerrainEntityLodState{};
                state.model = mesh->model.get();
                state.revision = terrain->revision;
            }
            state.lastFrame = frameInfo.frameNumber;
            terrainState = &state;
        }
        std::array<ChunkLodSelection, 16> chunkLodSelections{};

        const auto ensureTerrainChoice = [&](const SubMesh& subMesh) -> ChunkLodSelection&
        {
            const uint32_t key = subMesh.terrainChunkZ * 4u + subMesh.terrainChunkX;
            ChunkLodSelection& selection = chunkLodSelections[key % 16u];
            if (selection.ready)
                return selection;

            selection.ready = true;
            render::worldBounds(subMesh.boundsMin, subMesh.boundsMax,
                                worldTransform->matrix,
                                selection.worldMin, selection.worldMax);
            selection.visible = subMeshCuller.intersects(
                subMesh.boundsMin, subMesh.boundsMax,
                worldTransform->matrix);
            if (!selection.visible)
            {
                frameInfo.telemetry.subMeshesCulled += 1;
                return selection;
            }

            const glm::vec3 closest = glm::clamp(
                cameraPosition, selection.worldMin, selection.worldMax);
            const float distance = glm::length(cameraPosition - closest);
            const float extent = std::max(
                selection.worldMax.x - selection.worldMin.x,
                selection.worldMax.z - selection.worldMin.z);

            if (terrainState)
            {
                render::TerrainLodState& lodState = terrainState->chunks[key % 16u];
                selection.transition = render::updateTerrainLodSelection(
                    distance, extent, terrainLodDistanceScale, terrainLodCount,
                    frameInfo.frameTime, lodState);
                if (selection.transition.blending)
                {
                    frameInfo.telemetry.terrainLodBlends += 1u;
                    if (lodState.transitionElapsed == 0.0f &&
                        lodState.transitionFrom != lodState.transitionTo)
                        frameInfo.telemetry.terrainLodSwitches += 1u;
                }
            }
            else
            {
                selection.transition.lodA = render::selectTerrainLod(
                    distance, extent, terrainLodDistanceScale, terrainLodCount);
                selection.transition.lodB = selection.transition.lodA;
                selection.transition.blend = 1.0f;
            }
            return selection;
        };

        bool terrainBlending = false;
        uint32_t visibleChunkCount = 0;
        if (isTerrain && !terrainGpuEntity)
        {
            std::array<bool, 16> countedChunks{};
            for (const SubMesh& subMesh : mesh->model->getSubMeshes())
            {
                if (!subMesh.isTerrainChunk)
                    continue;
                const ChunkLodSelection& selection = ensureTerrainChoice(subMesh);
                const uint32_t key = subMesh.terrainChunkZ * 4u + subMesh.terrainChunkX;
                if (selection.visible && !countedChunks[key % 16u])
                {
                    countedChunks[key % 16u] = true;
                    ++visibleChunkCount;
                    if (selection.transition.blending)
                        terrainBlending = true;
                }
            }
        }
        // 反射路径禁止重写间接命令：那块缓冲本帧已被主视角填过，
        // 再写会把主画面的地形间接绘制指到反射相机的可见集合上。
        const bool terrainUseIndirect = !reflection && isTerrain && !terrainGpuEntity &&
            !terrainBlending && vulkanDevice.supportsMultiDrawIndirect() &&
            visibleChunkCount > 0u &&
            indirectCursor + visibleChunkCount <= indirectBuffer.capacity;

        // C1c: blend the previous tick pose with the current one. Outside the
        // editor play mode renderAlpha is 0 and this is the authoritative matrix.
// T-06：插值权重从图级黑板取，FrameInfo 上已没有这两个字段。
const tiny::payload::RenderInterpolation* interpolation =
frameInfo.blackboard != nullptr ? frameInfo.blackboard->find<tiny::payload::RenderInterpolation>() : nullptr;
const float renderAlpha = interpolation != nullptr ? interpolation->alpha : 0.0f;
const uint64_t renderTick = interpolation != nullptr ? interpolation->tick : 0;
        const bool interpolateEntity = scene::shouldInterpolateTransform(
            *worldTransform, renderAlpha, renderTick);
        glm::mat4 entityMatrix = interpolateEntity
            ? scene::interpolateTransform(worldTransform->previousMatrix,
                                          worldTransform->matrix, renderAlpha)
            : worldTransform->matrix;
        glm::mat4 entityNormalMatrix = interpolateEntity
            ? glm::mat4(glm::transpose(glm::inverse(glm::mat3(entityMatrix))))
            : worldTransform->normalMatrix;

        if (isSkyGeometry)
        {
            // D3b：先把 1/16 的微缩世界放大回原尺寸，再锁定到相机位置。
            // 顺序不能反 —— 反了会让整块天空随相机缩放。
            entityMatrix = scene::skyEntityMatrix(skyCameraSettings, cameraPosition, entityMatrix);
            entityNormalMatrix = glm::mat4(glm::transpose(glm::inverse(glm::mat3(entityMatrix))));
        }

        SimplePushConstantData push{};
        push.modelMatrix = entityMatrix;
        push.normalMatrix = entityNormalMatrix;
        push.clipY = viewOverride != nullptr ? viewOverride->clipY : 0.0f;
        push.clipMode = viewOverride != nullptr ? viewOverride->clipMode : 0u;

        const bool objectUsesMaterial = !isSkybox && !isGrid && !isTerrain && !isSkyGeometry;
        push.materialValid = objectUsesMaterial ? 1u : 0u;
        push.materialId = fallbackMatId;
        push.terrainMode = isTerrain ? 1u : 0u;

        // 实体自带材质、但材质没有 albedo 贴图 -> 整实体走占位棋盘格。
        // glTF 的子网格材质另算（SubMesh::albedoFallback），不能在这里一刀切。
        const bool entityAlbedoFallback = materialComp && materialComp->material &&
                                          isPlaceholderMaterial(*materialComp->material);

        // 棋盘格密度：让"最大尺寸上约 6 格"。
        // 不用固定常数是因为模型的局部尺寸差异极大（debug_cube 与 Quad-Sphere
        // 相差上百倍），固定频率会让大模型糊成平均灰、小模型只有一格。
        push.checkerScale = 1.0f;
        const auto* bounds = frameInfo.registry.try_get<BoundsComponent>(entity);
        if (bounds && bounds->getLocal().valid)
        {
            const AABB& localBounds = bounds->getLocal();
            const glm::vec3 extent = localBounds.max - localBounds.min;
            const float maxExtent = std::max({ extent.x, extent.y, extent.z });
            if (maxExtent > 1e-6f)
                push.checkerScale = 6.0f / maxExtent;   // 3D 棋盘格周期为 1
        }

        if (isTerrain)
        {
            if (terrain)
            {
                // Keep the height normalisation identical for every chunk of a
                // streaming terrain. Per-chunk local bounds shift the layer
                // weights at chunk borders (visible as rectangular colour seams).
                float shadingMinY = terrain->config.baseHeight;
                float shadingRange = std::max(terrain->config.heightScale, 1e-4f);
                terrainShadingRange(*terrain, frameInfo.settings, shadingMinY, shadingRange);
                push.terrainMinY = shadingMinY;
                push.terrainHeightRange = shadingRange;
                push.terrainDetailStrength = terrain->config.materialDetailStrength;
                push.terrainUvTiling = terrain->config.uvTiling;
                push.terrainMaterialStyle = static_cast<uint32_t>(terrain->config.surfaceStyle);
                if (!terrainShadingCaptured)
                {
                    terrainShadingCaptured = true;
                    terrainShadingMinY = push.terrainMinY;
                    terrainShadingHeightRange = push.terrainHeightRange;
                }
                else if (std::fabs(push.terrainMinY - terrainShadingMinY) > 1e-4f ||
                         std::fabs(push.terrainHeightRange - terrainShadingHeightRange) > 1e-4f)
                {
                    terrainShadingMixed = true;
                }
            }
            else if (bounds && bounds->getLocal().valid)
            {
                const AABB& localBounds = bounds->getLocal();
                push.terrainMinY = localBounds.min.y;
                push.terrainHeightRange = std::max(localBounds.max.y - localBounds.min.y, 1e-4f);
            }
        }

        // UV 归一化：只有 UV 本身覆盖 [0,1] 附近时才用 UV 棋盘。
        // Quad-Sphere 的 UV 只占 0.05~0.43（图集子区间），强行归一化会在
        // 球面/接缝处变成大片扭曲的格子；这种情况改用 3D 棋盘。
        push.checkerUvTransform = glm::vec4(0.0f);
        if (mesh->model && mesh->model->hasUv())
        {
            const glm::vec2 uvMin = mesh->model->getUvMin();
            const glm::vec2 uvMax = mesh->model->getUvMax();
            const glm::vec2 uvExtent = uvMax - uvMin;
            if (uvExtent.x > 0.8f && uvExtent.y > 0.8f)
            {
                const float scaleU = 1.0f / uvExtent.x;
                const float scaleV = 1.0f / uvExtent.y;
                push.checkerUvTransform = glm::vec4(scaleU, scaleV, uvMin.x, uvMin.y);
            }
        }

        // 决策 110：不透明几何走 early-Z 管线。只要这份模型里有一个 alpha-test 子网格、
        // 或者是地形（LOD dither）、或者处在水面裁剪视图（反射），就退回原管线。
        // 决策 110：不透明几何走 early-Z 管线；alpha-test 子网格、地形 dither、
        // 水面裁剪视图（反射）继续用带 discard 的原管线。按子网格逐条选，
        // 避免一份模型里有一个 alpha 材质就把整份模型拖回慢管线。
        // 决策 235：skybox 实体走自己的管线（skyboxPipeline / skySpherePipeline），
        // 不能被下面逐子网格的 early-Z 管线重绑覆盖 —— 之前漏了这一条，
        // 天空盒一直在用 mrt.frag 画棋盘格，这就是 206/207 记的「天空盒管线坏」。
        const bool opaqueEligible = (viewOverride == nullptr || viewOverride->clipMode == 0u) && !isTerrain && !isSkybox;
        auto* pipe = &geometryPipeline;
        // 决策 235：r.sky.sphere 打开时，skybox 实体改画独立天空球管线。
        if (isSkybox)
            pipe = tiny::cvar::Registry::instance().getFloatOr("r.sky.sphere", frameInfo.settings.skySphere ? 1.0 : 0.0) > 0.5f
                ? &skySpherePipeline : &skyboxPipeline;
        else if (isGrid) pipe = &gridPipeline;
        else if (isSkyGeometry) pipe = &skyGeometryPipeline;
        else if (opaqueEligible) pipe = &geometryOpaquePipeline;

        (*pipe)->bind(commandBuffer);
        Pipeline* boundPipe = pipe->get();
        // F2-f / V-04：地形与体素几何都在共享 arena 里（Model 只剩元数据），
        // 其余实体仍绑自己的缓冲。
        const bool terrainArenaBacked = isTerrain && terrain != nullptr &&
            terrainMeshArena != nullptr &&
            terrain->arenaIndexBase != TerrainMeshArena::kInvalidOffset;
        const bool arenaBacked = terrainArenaBacked || voxelArenaBacked;
        uint32_t arenaIndexBase = 0u;
        uint32_t arenaVertexBase = 0u;
        if (terrainArenaBacked)
        {
            arenaIndexBase = terrain->arenaIndexBase;
            arenaVertexBase = terrain->arenaVertexBase;
        }
        else if (voxelArenaBacked)
        {
            arenaIndexBase = voxelChunk->arenaIndexBase;
            arenaVertexBase = voxelChunk->arenaVertexBase;
        }
        if (arenaBacked)
        {
            tiny::statecache::bindVertexBuffer(commandBuffer,
                terrainMeshArena->getVertexBuffer(), 0);
            tiny::statecache::bindIndexBuffer(commandBuffer,
                terrainMeshArena->getIndexBuffer(), 0, VK_INDEX_TYPE_UINT32);
        }
        else
        {
            mesh->model->bind(commandBuffer);
        }

        const uint32_t entityIndirectStart = indirectCursor;
        uint32_t entityIndirectCount = 0;
        uint32_t stableLodCounts[3] = {};
        uint64_t stableIndexCount = 0;

        for (const SubMesh& subMesh : mesh->model->getSubMeshes())
        {
            // 决策 110：逐子网格选管线（同一种管线连续出现时不重复绑定）。
            if (opaqueEligible)
            {
                Pipeline* want = subMesh.alphaMasked ? geometryPipeline.get() : geometryOpaquePipeline.get();
                if (want != boundPipe) { want->bind(commandBuffer); boundPipe = want; }
            }
            if (isTerrain && subMesh.isTerrainChunk)
            {
                if (terrainGpuEntity)
                    continue;
                const uint32_t key = subMesh.terrainChunkZ * 4u + subMesh.terrainChunkX;
                const ChunkLodSelection& selection = chunkLodSelections[key % 16u];
                if (!selection.visible)
                    continue;

                const bool drawLodA = subMesh.terrainLod == selection.transition.lodA;
                const bool drawLodB = selection.transition.blending &&
                                      subMesh.terrainLod == selection.transition.lodB;
                if (!drawLodA && !drawLodB)
                {
                    frameInfo.telemetry.lodSubMeshesSkipped += 1;
                    continue;
                }

                if (terrainUseIndirect)
                {
                    VkDrawIndexedIndirectCommand& command =
                        indirectCommands[indirectCursor++];
                    command.indexCount = subMesh.indexCount;
                    command.instanceCount = 1;
                    command.firstIndex = subMesh.firstIndex;
                    command.vertexOffset = 0;
                    command.firstInstance = 0;
                    ++entityIndirectCount;
                    if (subMesh.terrainLod < 3u)
                        stableLodCounts[subMesh.terrainLod] += 1u;
                    stableIndexCount += subMesh.indexCount;
                    continue;
                }
            }

            if (!subMesh.isTerrainChunk && subMesh.hasBounds &&
                !subMeshCuller.intersects(subMesh.boundsMin, subMesh.boundsMax,
                                          worldTransform->matrix))
            {
                frameInfo.telemetry.subMeshesCulled += 1;
                continue;
            }

            // F4：子网格几何存在它所属节点的局部空间，push 常量必须带上节点世界矩阵。
            // 没有节点信息（OBJ / 地形 / 体素 / 蒙皮）时维持实体矩阵，行为与以前一致。
            if (subMesh.node != kNoModelNode)
            {
                const glm::mat4 instanceMatrix =
                    entityMatrix * mesh->model->getNodeWorldMatrix(subMesh.node);
                push.modelMatrix = instanceMatrix;
                push.normalMatrix =
                    glm::mat4(glm::transpose(glm::inverse(glm::mat3(instanceMatrix))));
            }
            else
            {
                push.modelMatrix = entityMatrix;
                push.normalMatrix = interpolateEntity
                    ? glm::mat4(glm::transpose(glm::inverse(glm::mat3(entityMatrix))))
                    : worldTransform->normalMatrix;
            }

            // 实体级材质槽位只认 MaterialComponent::materialSetIndex：
            //   * 它跟着实体生命周期走，clearEntities() 释放槽位时会一起清掉；
            //   * Material::descriptorSetIndex 是"材质对象"的字段，材质可能被多个
            //     实体共享，槽位释放后它会过期，不能拿来判断实体有没有槽位。
            // 之前这里优先读 material->descriptorSetIndex，而 createMeshEntity 只写了
            // MaterialComponent 那一份 —— 结果每帧都误判成"没有材质"并刷屏。
            const uint32_t objectMaterialSlot = materialComp ? materialComp->materialSetIndex
                                                             : kInvalidMaterialSlot;

            uint32_t slot = (subMesh.materialSlot != kInvalidMaterialSlot)
                ? subMesh.materialSlot
                : objectMaterialSlot;

            if (objectUsesMaterial && slot == kInvalidMaterialSlot)
            {
                const uint32_t entityId = entt::to_integral(entity);
                if (warnedFallbackEntities.insert(entityId).second)
                {
                    // 只提示一次，并且走 stdout：stderr 必须保持 0 字节（回归判据）。
                    std::cout << "[GeometrySystem] entity " << entityId
                              << " 没有有效材质槽位，使用棋盘格占位着色（仅提示一次）\n";
                }
                slot = fallbackMatId;
                push.materialValid = 0u;
            }
            else if (slot != kInvalidMaterialSlot)
            {
                push.materialValid = objectUsesMaterial ? 1u : 0u;
            }

            push.materialId = (slot == kInvalidMaterialSlot) ? fallbackMatId : slot;
            push.albedoFallback = (subMesh.albedoFallback || entityAlbedoFallback) ? 1u : 0u;
            push.alphaMasked = subMesh.alphaMasked ? 1u : 0u;
            push.alphaCutoff = subMesh.alphaCutoff;
            push.terrainLodBlend = 1.0f;
            push.terrainLodBlendMode = 0u;
            if (isTerrain && subMesh.isTerrainChunk)
            {
                const uint32_t key = subMesh.terrainChunkZ * 4u + subMesh.terrainChunkX;
                const ChunkLodSelection& selection = chunkLodSelections[key % 16u];
                if (selection.transition.blending)
                {
                    push.terrainLodBlend = selection.transition.blend;
                    if (subMesh.terrainLod == selection.transition.lodA)
                        push.terrainLodBlendMode = 1u;
                    else if (subMesh.terrainLod == selection.transition.lodB)
                        push.terrainLodBlendMode = 2u;
                }
            }
            vkCmdPushConstants(commandBuffer, pipelineLayout,
                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                0, geometryVertReflect::kPushBlockSize, &push);

            if (arenaBacked)
            {
                // 几何在 arena，subMesh 的 firstIndex 是模型内偏移，要加上槽位基址。
                vkCmdDrawIndexed(commandBuffer, subMesh.indexCount, 1,
                                 subMesh.firstIndex + arenaIndexBase,
                                 arenaVertexBase, 0);
            }
            else
            {
                mesh->model->drawSubMesh(commandBuffer, subMesh);
            }

            if (isTerrain && subMesh.isTerrainChunk)
            {
                if (subMesh.terrainLod == 0u)
                    frameInfo.telemetry.terrainLod0Chunks += 1u;
                else if (subMesh.terrainLod == 1u)
                    frameInfo.telemetry.terrainLod1Chunks += 1u;
                else
                    frameInfo.telemetry.terrainLod2Chunks += 1u;
            }

            frameInfo.telemetry.drawCalls += 1;
            frameInfo.telemetry.triangles += subMesh.indexCount / 3;
            frameInfo.telemetry.vertices += subMesh.indexCount;
        }

        if (terrainGpuEntity && gpuRun.frame && !gpuRun.batchActive)
        {
            push.terrainLodBlend = 1.0f;
            push.terrainLodBlendMode = 0u;
            push.materialValid = 0u;
            push.materialId = fallbackMatId;
            push.albedoFallback = 0u;
            push.alphaMasked = 0u;
            vkCmdPushConstants(commandBuffer, pipelineLayout,
                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                0, geometryVertReflect::kPushBlockSize, &push);

            const VkDeviceSize commandOffset =
                static_cast<VkDeviceSize>(terrainGpuSlot) *
                kTerrainGpuCommandsPerEntity *
                sizeof(VkDrawIndexedIndirectCommand);
            const VkDeviceSize countOffset =
                static_cast<VkDeviceSize>(terrainGpuSlot) * sizeof(uint32_t);
            vkCmdDrawIndexedIndirectCount(
                commandBuffer, indirectBuffer.buffer, commandOffset,
                gpuRun.frame->counts.buffer, countOffset,
                kTerrainGpuCommandsPerEntity,
                sizeof(VkDrawIndexedIndirectCommand));

            frameInfo.telemetry.terrainIndirectGroups += 1u;
        }
        else if (terrainUseIndirect && entityIndirectCount > 0u)
        {
            push.terrainLodBlend = 1.0f;
            push.terrainLodBlendMode = 0u;
            push.materialValid = 0u;
            push.materialId = fallbackMatId;
            push.albedoFallback = 0u;
            push.alphaMasked = 0u;
            vkCmdPushConstants(commandBuffer, pipelineLayout,
                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                0, geometryVertReflect::kPushBlockSize, &push);

            vkCmdDrawIndexedIndirect(
                commandBuffer, indirectBuffer.buffer,
                static_cast<VkDeviceSize>(entityIndirectStart) *
                    sizeof(VkDrawIndexedIndirectCommand),
                entityIndirectCount, sizeof(VkDrawIndexedIndirectCommand));

            frameInfo.telemetry.terrainIndirectGroups += 1u;
            frameInfo.telemetry.drawCalls += entityIndirectCount;
            frameInfo.telemetry.triangles += static_cast<uint32_t>(stableIndexCount / 3u);
            frameInfo.telemetry.vertices += static_cast<uint32_t>(stableIndexCount);
            frameInfo.telemetry.terrainLod0Chunks += stableLodCounts[0];
            frameInfo.telemetry.terrainLod1Chunks += stableLodCounts[1];
            frameInfo.telemetry.terrainLod2Chunks += stableLodCounts[2];
        }
    }

    if (terrainTilesActive)
    {
        drawTerrainTiles(commandBuffer, frameInfo, viewProjection, viewOverride, fallbackMatId);
    }
    else if (gpuRun.batchActive && terrainMeshArena && terrainChunkInstancesReady)
    {
        SimplePushConstantData batchTerrainPush{};
        batchTerrainPush.modelMatrix = glm::mat4(1.0f);
        batchTerrainPush.normalMatrix = glm::mat4(1.0f);
        batchTerrainPush.terrainMode = 1u;
        batchTerrainPush.terrainBatched = 1u;
        batchTerrainPush.terrainLodBlend = 1.0f;
        batchTerrainPush.terrainLodBlendMode = 0u;
        batchTerrainPush.materialValid = 0u;
        batchTerrainPush.materialId = fallbackMatId;
        batchTerrainPush.clipY = viewOverride != nullptr ? viewOverride->clipY : 0.0f;
        batchTerrainPush.clipMode = viewOverride != nullptr ? viewOverride->clipMode : 0u;

        // 决策 110：地形合批带 LOD dither（片元里仍有 discard），必须留在原管线。
        geometryPipeline->bind(commandBuffer);
        tiny::statecache::bindVertexBuffer(commandBuffer,
            terrainMeshArena->getVertexBuffer(), 0);
        tiny::statecache::bindIndexBuffer(commandBuffer,
            terrainMeshArena->getIndexBuffer(), 0, VK_INDEX_TYPE_UINT32);
        VkDescriptorSet chunkSets[] =
            { terrainChunkInstanceSets[frameInfo.frameInFlightIndex] };
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                pipelineLayout, 3, 1, chunkSets, 0, nullptr);
        frameInfo.telemetry.descriptorBinds += 1u;
        vkCmdPushConstants(commandBuffer, pipelineLayout,
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            0, geometryVertReflect::kPushBlockSize, &batchTerrainPush);
        vkCmdDrawIndexedIndirect(
            commandBuffer, indirectBuffer.buffer, 0,
            kTerrainGpuMaxEntities * kTerrainGpuCommandsPerEntity,
            sizeof(VkDrawIndexedIndirectCommand));

        frameInfo.telemetry.drawCalls += 1u;
        frameInfo.telemetry.terrainIndirectGroups += 1u;
    }
    if (indirectCursor > 0u)
    {
        vmaFlushAllocation(vulkanDevice.getVmaAllocator(),
                           indirectBuffer.allocation, 0,
                           static_cast<VkDeviceSize>(indirectCursor) *
                               sizeof(VkDrawIndexedIndirectCommand));
    }

    // F1：GPU 驱动提交。间接命令与计数由 SceneGpuCull pass 写好，这里只按模型
    // 绑一次顶点/索引缓冲再提交；实例缓冲走 set 3。
    // 反射不复用主视角 compute 生成的间接命令：那批命令只包含主相机可见集合，
    // 反射相机看到的对岸/山体可能在其外。普通网格在上面已走 CPU 路径。
    if (sceneGpuBatch != nullptr && sceneGpuBatch->useGpuPath(frameInfo) &&
        sceneGpuBatch->hasInstances())
    {
        SimplePushConstantData batchPush{};
        batchPush.gpuScene = 1u;
        // 反射视图沿用 C1 的水面裁剪：片元世界里 y < clipY 的部分丢掉。
        if (reflection)
        {
            batchPush.clipY = viewOverride->clipY;
            batchPush.clipMode = viewOverride->clipMode;
        }
        vkCmdPushConstants(commandBuffer, pipelineLayout,
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            0, geometryVertReflect::kPushBlockSize, &batchPush);
        // 决策 110：组表已按「不透明在前、alpha-test 在后」排好，命令槽与组下标一一对应
        // （scene_cull.comp 直接写在 groupIndex * 5 处，不可见的组实例数写 0），
        // 于是可以在组边界上切两次 indirect：前一段走 early-Z 管线，后一段走原管线。
        const uint32_t totalGroups = sceneGpuBatch->getGroupCount();
        uint32_t opaqueGroups = (batchPush.clipMode != 0u) ? 0u : sceneGpuBatch->getOpaqueGroupCount();
        // P2 探针（2026-12-15，r.probe.geometryPipeline）：决策 110 的两管线切分是合并臂的特征之一。
        //   0=默认切分（不透明前段走 early-Z 管线）
        //   1=全部组都走 early-Z 管线（合并成一次 indirect，测「管线切换/两段提交」本身）
        //   2=全部组都走普通管线（一次 indirect，等价关掉 early-Z 臂）
        const int probePipeline = tiny::cvar::Registry::instance().getInt("r.probe.geometryPipeline");
        if (probePipeline == 1)
            opaqueGroups = totalGroups;
        else if (probePipeline == 2)
            opaqueGroups = 0u;
        // 地形合批会把 set 3 换成 chunk 实例表，这里必须换回场景实例表，否则实例矩阵取到地形行。
        VkDescriptorSet sceneSets[] =
            { sceneGpuBatch->getInstanceSet(frameInfo.frameInFlightIndex, viewIndex) };
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                pipelineLayout, 3, 1, sceneSets, 0, nullptr);
        frameInfo.telemetry.descriptorBinds += 1u;
        if (opaqueGroups > 0u)
        {
            geometryOpaquePipeline->bind(commandBuffer);
            sceneGpuBatch->recordDrawView(commandBuffer, frameInfo, viewIndex, 0u, opaqueGroups);
        }
        if (opaqueGroups < totalGroups)
        {
            geometryPipeline->bind(commandBuffer);
            sceneGpuBatch->recordDrawView(commandBuffer, frameInfo, viewIndex, opaqueGroups,
                                          totalGroups - opaqueGroups);
        }
    }

    // V-04：体素 chunk 合批。实例矩阵/材质在 set 3 的专用实例表里，
    // 命令已在上面按 arena 切片写好；这里只需一次绑定 + 一条 indirect。
    if (voxelBatchActive && terrainMeshArena != nullptr && voxelChunkInstancesReady)
    {
        SimplePushConstantData batchVoxelPush{};
        batchVoxelPush.modelMatrix = glm::mat4(1.0f);
        batchVoxelPush.normalMatrix = glm::mat4(1.0f);
        batchVoxelPush.materialValid = 0u;
        batchVoxelPush.materialId = fallbackMatId;
        batchVoxelPush.gpuScene = 1u;
        batchVoxelPush.clipY = viewOverride != nullptr ? viewOverride->clipY : 0.0f;
        batchVoxelPush.clipMode = viewOverride != nullptr ? viewOverride->clipMode : 0u;

        // 决策 110：体素批次没有 alpha-test 材质，水面裁剪视图除外。
        (batchVoxelPush.clipMode != 0u ? geometryPipeline : geometryOpaquePipeline)
            ->bind(commandBuffer);
        tiny::statecache::bindVertexBuffer(commandBuffer,
            terrainMeshArena->getVertexBuffer(), 0);
        tiny::statecache::bindIndexBuffer(commandBuffer,
            terrainMeshArena->getIndexBuffer(), 0, VK_INDEX_TYPE_UINT32);
        VkDescriptorSet voxelSets[] =
            { voxelChunkInstanceSets[frameInfo.frameInFlightIndex] };
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                pipelineLayout, 3, 1, voxelSets, 0, nullptr);
        frameInfo.telemetry.descriptorBinds += 1u;
        vkCmdPushConstants(commandBuffer, pipelineLayout,
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            0, geometryVertReflect::kPushBlockSize, &batchVoxelPush);
        vkCmdDrawIndexedIndirect(
            commandBuffer, voxelIndirectBuffers[frameInfo.frameInFlightIndex].buffer, 0,
            voxelBatchCommands, sizeof(VkDrawIndexedIndirectCommand));

        frameInfo.telemetry.drawCalls += 1u;
        frameInfo.telemetry.triangles += static_cast<uint32_t>(voxelBatchIndices / 3u);
        frameInfo.telemetry.vertices += static_cast<uint32_t>(voxelBatchIndices);
    }

    // P6-3 装配（第二步）：整批簇的间接绘制。默认关；关时这里一行都不执行，
    // 因此对既有帧没有任何影响。反射视图不画（只有主视图有装配好的资产）。
    if (meshletRenderEnabled && !reflection && meshletRenderPath && meshletRenderPath->ready())
    {
        // P6-5 ⑤：可见性图挂上了且开关开着，片元才 imageStore（push 第 31 个 float）。
        const bool visibilityWrite =
            visibilityEnabled && visibilityBound && visibilityBuffer != nullptr && visibilityBuffer->ready();
        meshletRenderPath->setVisibilityWrite(visibilityWrite);
        visibilityUsedInLastFrame = visibilityWrite;
        if (visibilityWrite)
        {
            ++visibilityFrames;
        }
        // 决策 116：摆位统一由 meshletModelMatrix 给 —— 替换绘制时是被替换实体的世界矩阵，
        // 否则是「相机正前方 50 单位、占视口高度 80%」的预览姿态。剔除侧用的是同一个函数，
        // 两处再也不会漂移。
        const glm::mat4 model = meshletModelMatrix(frameInfo);
        // 决策 120：资产 v2 的法线是物体空间 int8，VS 用世界矩阵的逆转置把它们转到世界空间。
        {
            const glm::mat3 normalBasis = glm::inverseTranspose(glm::mat3(model));
            const float normalMatrix[16] = {normalBasis[0][0], normalBasis[0][1], normalBasis[0][2], 0.0f,
                                            normalBasis[1][0], normalBasis[1][1], normalBasis[1][2], 0.0f,
                                            normalBasis[2][0], normalBasis[2][1], normalBasis[2][2], 0.0f,
                                            0.0f, 0.0f, 0.0f, 1.0f};
            meshletRenderPath->setNormalMatrix(normalMatrix);
        }
        // 决策 128：速度 = 本帧裁剪位置 - 上一帧裁剪位置。push constant 已顶格 120 B，
        // 所以上一帧的 MVP 走 set 2 binding 1 的 UBO（和法线矩阵同块内存）。
        {
            // 决策 136 修正：首帧没有「上一帧」，必须按「没动」处理（上一帧 MVP = 本帧 MVP）。
            // 以前拿初始化用的单位阵当上一帧，第一帧的速度是天文数字，TAA 的 30 帧均值里
            // 直接呈现出 2.02% 的饱和像素（每帧都被记一次）。
            const glm::mat4 currentViewProjection = frameInfo.projectionMatrix * frameInfo.viewMatrix;
            const glm::mat4 previousModelViewProjection = meshletPrevValid
                ? meshletPrevViewProjection * meshletPrevModel
                : currentViewProjection * model;
            float previousMvpColumnMajor[16];
            std::memcpy(previousMvpColumnMajor, glm::value_ptr(previousModelViewProjection),
                        sizeof(previousMvpColumnMajor));
            meshletRenderPath->setPreviousViewProjection(previousMvpColumnMajor);
            meshletPrevViewProjection = currentViewProjection;
            meshletPrevModel = model;
            meshletPrevValid = true;
        }
        // 决策 139：绘制矩阵用抖动投影，与 UBO 的 projectionView 同口径 ——
		// 否则 meshlet 是整屏唯一不抖的几何，TAA 在替换模式下持续错位 ~0.128 px。
		// 速度侧的「上一帧」仍取未抖动矩阵，与 ubo.previousProjectionView 一致。
		const glm::mat4 meshletViewProjection = frameInfo.renderProjectionMatrix * frameInfo.viewMatrix * model;

        float viewProjectionColumnMajor[16];
        std::memcpy(viewProjectionColumnMajor, glm::value_ptr(meshletViewProjection), sizeof(viewProjectionColumnMajor));
        const float tint[4] = { 0.85f, 0.45f, 0.20f, 1.0f };
        // 决策 117：材质与雾。雾由延迟光照按 G-Buffer 位置算，meshlet 侧不用管；
        // 这里把全局描述符集（set 0 binding 10 = 材质因子表）与材质槽位送进管线。
        // B18：平面反射/探头捕获会传自己的 set 0。meshlet 这条路径原先无条件取
        // 主视角的全局集，导致捕获帧里它仍去采主视角的 G-Buffer/IBL（读到 UNDEFINED）。
        VkDescriptorSet meshletGlobalSet = (viewOverride != nullptr && viewOverride->globalSet != VK_NULL_HANDLE)
            ? viewOverride->globalSet
            : ((frameInfo.descriptorManager != nullptr)
                ? frameInfo.descriptorManager->getGlobalSet(frameInfo.frameInFlightIndex)
                : VK_NULL_HANDLE);
        // 决策 119：set 1 = 材质贴图集（4 个 bindless 数组），剔除状态在 set 2。
        // 与普通绘制共用同一个 bindless 集（mrt.frag 与 meshlet.frag 的数组布局完全一致）。
        VkDescriptorSet meshletMaterialSet = (frameInfo.descriptorManager != nullptr)
            ? frameInfo.descriptorManager->getMaterialSet()
            : VK_NULL_HANDLE;
        const bool meshletMaterialValid = meshletReplacementValid && meshletReplacementMaterialSlot != 0xFFFFFFFFu;
        const uint32_t meshletMaterialId = meshletMaterialValid ? meshletReplacementMaterialSlot : 0u;

        // P6-3 装配第三步：先让 GPU 剔除写命令表与计数，再用 indirectCount 画。
        // 剔除用的是簇表的视图矩阵、不是 CPU 命令表；打开后 CPU 表里的命令会被覆盖。
        // 命令表已经由 recordMeshletCull（SceneGpuCull，渲染作用域之外）用 compute 写好，
        // 这里只画：GPU 计数决定画几条，CPU 不读回。
        bool drewByGpuCull = false;
        if (meshletGpuCullReady())
        {
            meshletLastFrameIndex = frameInfo.frameInFlightIndex;
            if (meshletRunCommandReady)
            {
                // 决策 113：连续可见簇合一条命令，firstIndex 直接指全索引表，索引不搬。
                meshletRenderPath->recordSingleRuns(commandBuffer, viewProjectionColumnMajor, tint,
                                                    meshletRenderPath->gpuIndirectCommands(
                                                        frameInfo.frameInFlightIndex),
                                                    meshletRenderPath->gpuCounterBuffer(
                                                        frameInfo.frameInFlightIndex),
                                                    meshletRenderPath->indirectCommandCount(),
                                                    meshletGlobalSet, meshletMaterialSet, meshletMaterialId, meshletMaterialValid);
            }
            else if (meshletSingleCommandReady && meshletRenderPath->singleCommandEnabled())
            {
                // 决策 111 探针：一条命令画全表，可见簇仍由 compute 写进 state[]。
                meshletRenderPath->recordSingle(commandBuffer, viewProjectionColumnMajor, tint, meshletGlobalSet, meshletMaterialSet,
                                                meshletMaterialId, meshletMaterialValid);
            }
            else
            {
                meshletRenderPath->recordIndirect(commandBuffer, viewProjectionColumnMajor, tint,
                                                  meshletRenderPath->gpuIndirectCommands(frameInfo.frameInFlightIndex),
                                                  meshletRenderPath->gpuCounterBuffer(frameInfo.frameInFlightIndex),
                                                  meshletRenderPath->indirectCommandCount(), meshletGlobalSet, meshletMaterialSet,
                                                  meshletMaterialId, meshletMaterialValid);
            }
            frameInfo.telemetry.drawCalls += 1u;
            drewByGpuCull = true;
        }
        if (!drewByGpuCull)
        {
            meshletRenderPath->record(commandBuffer, viewProjectionColumnMajor, tint, meshletGlobalSet, meshletMaterialSet,
                                      meshletMaterialId, meshletMaterialValid);
            frameInfo.telemetry.drawCalls += 1u;
            frameInfo.telemetry.triangles += meshletRenderPath->indexCount() / 3u;
            frameInfo.telemetry.vertices += meshletRenderPath->vertexCount();
        }
    }
    if (terrainShadingCaptured)
    {
        static bool loggedTerrainChunkShading = false;
        if (!loggedTerrainChunkShading)
        {
            loggedTerrainChunkShading = true;
            std::cout << "[Terrain] chunk shading | heightCaptured=1"
                      << " heightMin=" << terrainShadingMinY
                      << " heightRange=" << terrainShadingHeightRange
                      << " heightMixed=" << (terrainShadingMixed ? 1 : 0)
                      << std::endl;
        }
    }

}

// A5：地形瓦片绘制。顶点是地形局部坐标，模型矩阵取地形实体的世界矩阵
// （TerrainTileSystem::getTerrainWorldMatrix），每个可见瓦片一条普通
// vkCmdDrawIndexed。主视图 / 平面反射 / 反射探针共用。
void GeometrySystem::drawTerrainTiles(VkCommandBuffer commandBuffer, FrameInfo& frameInfo,
                                      const glm::mat4& viewProjection,
                                      const GeometryViewOverride* viewOverride,
                                      uint32_t fallbackMatId)
{
    if (terrainTiles == nullptr || !terrainTiles->isReady())
        return;
    const TerrainTileSystem::Shading& shading = terrainTiles->getShading();
    if (!shading.valid)
        return;
    const glm::mat4& terrainWorld = terrainTiles->getTerrainWorldMatrix();
    terrainTiles->gatherVisible(viewProjection * terrainWorld, terrainTileVisible);
    if (terrainTileVisible.empty())
        return;

    DescriptorManager& descMgr = *frameInfo.descriptorManager;
    const uint32_t materialSetIndex = shading.materialSetIndex < DescriptorManager::kTerrainSetCount
        ? shading.materialSetIndex : (DescriptorManager::kTerrainSetCount - 1u);
    VkDescriptorSet terrainSet = descMgr.getTerrainSet(materialSetIndex);
    vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
                            2, 1, &terrainSet, 0, nullptr);
    frameInfo.telemetry.descriptorBinds += 1u;

    geometryPipeline->bind(commandBuffer);
    tiny::statecache::bindVertexBuffer(commandBuffer, terrainTiles->getVertexBuffer(), 0);
    tiny::statecache::bindIndexBuffer(commandBuffer, terrainTiles->getIndexBuffer(), 0,
                                      VK_INDEX_TYPE_UINT32);

    SimplePushConstantData push{};
    push.modelMatrix = terrainWorld;
    push.normalMatrix = glm::mat4(glm::transpose(glm::inverse(glm::mat3(terrainWorld))));
    push.terrainMode = 1u;
    push.terrainBatched = 0u;
    push.gpuScene = 0u;
    push.terrainLodBlend = 1.0f;
    push.terrainLodBlendMode = 0u;
    push.materialValid = 0u;
    push.materialId = fallbackMatId;
    push.albedoFallback = 0u;
    push.alphaMasked = 0u;
    push.terrainMinY = shading.minY;
    push.terrainHeightRange = shading.heightRange;
    push.terrainDetailStrength = shading.detailStrength;
    push.terrainUvTiling = shading.uvTiling;
    push.terrainMaterialStyle = shading.materialStyle;
    push.clipY = viewOverride != nullptr ? viewOverride->clipY : 0.0f;
    push.clipMode = viewOverride != nullptr ? viewOverride->clipMode : 0u;
    vkCmdPushConstants(commandBuffer, pipelineLayout,
                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       geometryVertReflect::kPushBlockSize, &push);

    const std::vector<TerrainTileSystem::TileInfo>& tiles = terrainTiles->getTiles();
    uint32_t lodCounts[3] = { 0u, 0u, 0u };
    uint32_t drawCalls = 0u;
    uint64_t triangles = 0u;
    for (uint32_t index : terrainTileVisible)
    {
        const TerrainTileSystem::TileInfo& tile = tiles[index];
        if (tile.indexCount == 0u)
            continue;
        vkCmdDrawIndexed(commandBuffer, tile.indexCount, 1u, tile.firstIndex, tile.baseVertex, 0u);
        ++drawCalls;
        triangles += tile.indexCount / 3u;
        ++lodCounts[tile.level < 2u ? tile.level : 2u];
    }
    if (drawCalls > 0u)
    {
        frameInfo.telemetry.drawCalls += drawCalls;
        frameInfo.telemetry.triangles += triangles;
        frameInfo.telemetry.terrainLod0Chunks += lodCounts[0];
        frameInfo.telemetry.terrainLod1Chunks += lodCounts[1];
        frameInfo.telemetry.terrainLod2Chunks += lodCounts[2];
        terrainTiles->addDrawStats(drawCalls);
    }
}
