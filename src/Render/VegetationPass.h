#pragma once

#include "Core/DescriptorManager.h"
#include "Core/FrameInFlight.h"
#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "RHI/Texture.h"
#include "Render/RenderResources.h"
#include "Vegetation/VegetationGenerator.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class Scene;
struct FrameInfo;

// F6-07：地形植被（草 + 树）。在 Geometry 之后、SSAO 之前写进 G-Buffer，
// 延迟光照/SSAO/阴影/反射都能直接看到植被。
// 草与树按 16 m 世界分块流式生成（分块内容只由 params/seed 决定，相机移动
// 只补新进入半径的分块），每帧做草分块视锥剔除 + 距离分 LOD（草 3 级、树 2 级）
// + 远环按实例哈希稀疏。
struct VegetationPushConstantData
{
    alignas(16) glm::vec4 timeWind{ 0.0f };     // x=time, y=wind, z=mode(0 草 / 1 树)
    alignas(16) glm::vec4 grassColor{ 0.0f };   // 保留：草颜色由实例色承载
    alignas(16) glm::vec4 treeColor{ 0.0f };    // 保留：树冠颜色由实例色承载
    alignas(16) glm::vec4 trunkColor{ 0.0f };
    alignas(16) glm::vec4 textureParams{ 0.0f }; // x=1：植被贴图已就绪（alpha cutout 路径）
};

class VegetationPass : public IRenderPass
{
public:
    VegetationPass(Device& device, RenderGraph& graph, RenderResources& resources,
                   VkDescriptorSetLayout globalSetLayout, VkFormat depthFormat,
                   Scene* scene = nullptr, DescriptorManager* descriptorManager = nullptr,
                   VkCommandPool commandPool = VK_NULL_HANDLE);
    ~VegetationPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    std::string getName() const override { return "Vegetation"; }

    // ShadowPass 每帧调用一次 prepareShadow，每个启用的级联调用一次 recordShadow。
    // 只有树投影：草的阴影在 2048 阴影图上只有亚像素级，只会增加噪点。
    void prepareShadow(FrameInfo& frameInfo, uint32_t frame);
    void recordShadow(VkCommandBuffer cmd, const glm::mat4& lightViewProjection,
                      uint32_t frame, uint32_t& drawCalls, uint32_t& triangles);

private:
    struct GpuBuffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize size = 0;
    };

    struct DrawRange
    {
        uint32_t first = 0;
        uint32_t count = 0;
    };

    // 一个 16 m 分块内的稳定实例集合（由 params/seed 决定，与相机无关）。
    struct Chunk
    {
        vegetation::ChunkData data;
        glm::vec3 center{ 0.0f };
        float radius = 0.0f;
        bool hasBounds = false;
        bool hasGrass = false;
    };

    void createTextures();
    void createTextureSet();
    void destroyTextures();
    void createPipeline();
    void createShadowPipeline();
    void createBuffers();
    void destroyBuffers();
    void createHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                          const char* name, GpuBuffer& out);
    void prepareFrame(FrameInfo& frameInfo, const glm::vec3& cameraPosition, uint32_t frame);
    void updateStreaming(FrameInfo& frameInfo, const glm::vec3& cameraPosition,
                         const vegetation::Params& params);
    void buildDrawState(FrameInfo& frameInfo, const glm::vec3& cameraPosition,
                        const vegetation::Params& params);
    void uploadInstances(uint32_t frame);
    void record(VkCommandBuffer cmd, FrameInfo& frameInfo, uint32_t frame);

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;
    Scene* scene = nullptr;
    VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;

    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> vegetationPipeline;

    VkPipelineLayout shadowPipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> shadowPipeline;

    // 植被贴图（叶簇图集 / 针叶图集 / 树皮）：set 1（主通道）与 set 0（阴影片元）。
    DescriptorManager* descriptorManager = nullptr;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkDescriptorSetLayout textureSetLayout = VK_NULL_HANDLE;
    VkDescriptorSet textureSet = VK_NULL_HANDLE;
    std::unique_ptr<Texture> leafAtlasTexture;
    std::unique_ptr<Texture> needleAtlasTexture;
    std::unique_ptr<Texture> barkTexture;
    std::unique_ptr<Texture> grassAtlasTexture;
    bool vegetationTexturesReady = false;

    vegetation::MeshSet meshes;

    GpuBuffer grassVertexBuffer;
    GpuBuffer grassIndexBuffer;
    GpuBuffer coniferVertexBuffer;
    GpuBuffer coniferIndexBuffer;
    GpuBuffer broadleafVertexBuffer;
    GpuBuffer broadleafIndexBuffer;

    std::array<GpuBuffer, kFramesInFlight> grassInstanceBuffers{};
    std::array<GpuBuffer, kFramesInFlight> treeInstanceBuffers{};

    std::unordered_map<uint64_t, Chunk> chunks;
    std::vector<vegetation::Instance> grassPack;
    std::vector<vegetation::Instance> treePack;
    std::vector<vegetation::Instance> grassTemp[vegetation::kGrassLodCount];
    std::vector<vegetation::Instance> coniferTemp[vegetation::kTreeLodCount];
    std::vector<vegetation::Instance> broadleafTemp[vegetation::kTreeLodCount];

    DrawRange grassGroups[vegetation::kGrassLodCount];
    DrawRange coniferGroups[vegetation::kTreeLodCount];
    DrawRange broadleafGroups[vegetation::kTreeLodCount];
    uint32_t grassTotal = 0;
    uint32_t coniferTotal = 0;
    uint32_t broadleafTotal = 0;

    vegetation::Params lastParams{};
    bool paramsValid = false;
    uint64_t lastTerrainSignature = 0;
    bool hasTerrainSignature = false;
    bool drawStateValid = false;
    bool hasLastCamera = false;
    glm::vec3 lastCameraPosition{ 0.0f };
    uint64_t preparedFrame = 0;
    bool preparedFrameValid = false;

    float elapsedTime = 0.0f;
    uint32_t lastLoggedGrass = 0xFFFFFFFFu;
    uint32_t lastLoggedTrees = 0xFFFFFFFFu;
    uint32_t lastLoggedChunks = 0xFFFFFFFFu;
    bool loggedFirstDraw = false;
};
