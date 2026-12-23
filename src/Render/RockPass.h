#pragma once

// ===========================================================================
// F6-08：散布岩石（RockPass）。
//
// 职责：在地形表面按 64 m 格确定性撒石头，把实例写进 G-Buffer（在 Geometry 与
// Vegetation 之间），后续延迟光照 / SSAO / SSGI / 阴影 / 雾全部通用。
//
// 性能结构：
//   * 高度采样器只用 VegetationHeightSampler 的缓存版，地形签名不变就不重建；
//   * 分块实例按需生成、离开绘制半径的格直接丢弃（相机移动才变化，与 Vegetation 同一思路）；
//   * 实例缓冲 48B × kMaxInstances，2 帧各一份，每帧按 (变体, LOD) 分桶打包后一次上传；
//   * 绘制按 变体×LOD 批次切描述符集合（A 套灰岩 / B 套褐岩），每批一次 drawIndexed。
// ===========================================================================

#include "Core/DescriptorManager.h"
#include "Core/FrameInFlight.h"
#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "RHI/Texture.h"
#include "Render/RenderResources.h"
#include "Render/RockGenerator.h"
#include "Render/PondGenerator.h"
#include "Render/VegetationPass.h"

#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

class RockPass : public IRenderPass
{
public:
    RockPass(Device& device, RenderGraph& graph, RenderResources& resources,
             VkDescriptorSetLayout globalSetLayout, VkFormat depthFormat,
             DescriptorManager* descriptorManager = nullptr,
             VkCommandPool commandPool = VK_NULL_HANDLE);
    ~RockPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    std::string getName() const override { return "Rocks"; }

private:
    struct GpuBuffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize size = 0;
    };

    struct DrawBatch
    {
        uint32_t variant = 0;
        uint32_t lod = 0;
        uint32_t firstInstance = 0;
        uint32_t instanceCount = 0;
    };

    struct Cell
    {
        glm::vec3 center{ 0.0f };
        float radius = 0.0f;
        std::vector<rock::Instance> instances;
    };

    void createBuffers();
    void destroyBuffers();
    void createTextures();
    void createTextureSets();
    void createPipeline();
    void createHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage, const char* name,
                          GpuBuffer& out);
    bool prepareFrame(FrameInfo& frameInfo, uint32_t frame);
    void record(VkCommandBuffer cmd, FrameInfo& frameInfo, uint32_t frame);

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;
    VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    DescriptorManager* descriptorManager = nullptr;
    VkCommandPool commandPool = VK_NULL_HANDLE;

    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> rockPipeline;

    rock::Meshes meshes;
    rock::LodRange lodRanges[rock::kRockVariantCount][rock::kRockLodCount];
    GpuBuffer vertexBuffer;
    GpuBuffer indexBuffer;
    GpuBuffer instanceBuffers[kFramesInFlight];

    std::unique_ptr<Texture> albedoA;
    std::unique_ptr<Texture> normalA;
    std::unique_ptr<Texture> albedoB;
    std::unique_ptr<Texture> normalB;
    bool rockTexturesReady = false;
    VkDescriptorSetLayout textureSetLayout = VK_NULL_HANDLE;
    VkDescriptorSet textureSetA = VK_NULL_HANDLE;
    VkDescriptorSet textureSetB = VK_NULL_HANDLE;

    VegetationHeightSampler heightSampler;
    std::vector<pond::Basin> pondBasins;
    uint64_t terrainSignature = 0;
    bool hasTerrainSignature = false;

    std::unordered_map<uint64_t, Cell> cells;
    std::vector<rock::Instance> buckets[rock::kRockVariantCount][rock::kRockLodCount];
    std::vector<DrawBatch> batches;
    std::vector<rock::Instance> cellScratch;

    uint32_t lastLoggedInstances = 0xffffffffu;
    uint32_t lastLoggedCells = 0xffffffffu;
    uint32_t lastLoggedBatches = 0xffffffffu;
    bool loggedFirst = false;
};