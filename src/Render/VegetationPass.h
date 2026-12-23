#pragma once

#include "Core/DescriptorManager.h"
#include "Core/FrameInFlight.h"
#include "Core/JobSystem.h"
#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "RHI/Texture.h"
#include "Render/RenderResources.h"
#include "Render/PondGenerator.h"
#include "Terrain/TerrainHeightField.h"
#include "Vegetation/VegetationGenerator.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <entt/entt.hpp>

class Scene;
struct FrameInfo;

// 地形高度采样器缓存：surface 列表 + 32 m 粗索引。只在地形签名变化时重建
// （旧实现每帧在 updateStreaming 里重建，流送期约 14 ms/帧）。
// 索引用 shared_ptr 共享给异步远景格作业：复制采样器只拷指针，不拷地图。
struct VegetationHeightSampler
{
    struct Surface
    {
        glm::mat4 world{ 1.0f };
        glm::mat4 inverse{ 1.0f };
        float halfX = 0.0f;
        float halfZ = 0.0f;
        float boundRadius = 0.0f;
        glm::vec3 center{ 0.0f };
        const terrain::HeightField* field = nullptr;
    };
    struct Index
    {
        std::vector<Surface> surfaces;
        std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
    };
    static constexpr float kCellSize = 32.0f;
    std::shared_ptr<const Index> index;

    void build(const entt::registry& registry);
    bool empty() const { return !index || index->surfaces.empty(); }
    bool sample(float worldX, float worldZ, float& outHeight) const;
};

// F6-07：地形植被（草 + 树）。在 Geometry 之后、SSAO 之前写进 G-Buffer，
// 延迟光照/SSAO/阴影/反射都能直接看到植被。
//
// 性能结构：
//   * 高度采样器只在 terrain 签名变化时重建；
//   * 近景 16 m 分块流送带每帧时间预算（草 3 级 LOD、树 LOD0/1）；
//   * 远景树（LOD2）按 512 m 格在 JobSystem 上异步生成，实例常驻静态 GPU 缓冲，
//     覆盖全岛——可见视线内不做任何树的距离剔除（只做视锥剔除，且与近景按
//     treeDistance 精确互补、不重不漏）；
//   * draw state 只在相机位姿/数据变化时重建，实例缓冲只在打包修订号变化时上传。
struct VegetationPushConstantData
{
    alignas(16) glm::vec4 timeWind{ 0.0f };     // x=time, y=wind, z=mode(0 草 / 1 近景3D树 / 2 远景广告牌), w=草淡出半径(草) / 3D树半径(广告牌)
    alignas(16) glm::vec4 grassColor{ 0.0f };   // 保留：草颜色由实例色承载
    alignas(16) glm::vec4 treeColor{ 0.0f };    // 保留：树冠颜色由实例色承载
    alignas(16) glm::vec4 trunkColor{ 0.0f };
    alignas(16) glm::vec4 textureParams{ 0.0f }; // x=1：植被贴图已就绪；y=1：树 impostor 图集已烘焙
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

    // 地形世界矩阵变化（浮动原点 rebase / 地形实体移动）触发植被缓存重建的次数（诊断与 selftest 回归）。
    uint32_t getTerrainReloadCount() const { return terrainReloadCount; }
    // 首帧植被初始化前已发生的 rebase 次数（初始签名不算一次重建，决策 247 守卫用它作基线）。
    uint32_t getTerrainReloadBaseline() const { return terrainReloadBaseline; }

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

    // 远景树格（kFarTreeChunkSize 米）：覆盖全岛的树实例，由 JobSystem 异步生成，
    // 实例写入常驻静态 GPU 缓冲（farTreeInstanceBuffer），主机保留副本供跨边界带打包。
    struct FarCell
    {
        glm::vec3 center{ 0.0f };
        float radius = 0.0f;
        uint32_t coniferFirst = 0;
        uint32_t coniferCount = 0;
        uint32_t broadleafFirst = 0;
        uint32_t broadleafCount = 0;
        std::vector<vegetation::Instance> trees;
    };

    struct FarCellJob
    {
        int32_t cx = 0;
        int32_t cz = 0;
        uint32_t generation = 0;
        JobSystem::JobHandle handle;
        std::shared_ptr<std::vector<vegetation::Instance>> result;
    };

    struct FarCellDraw
    {
        uint32_t first = 0;
        uint32_t count = 0;
        uint32_t lod = vegetation::kTreeFarLod;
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
                         const vegetation::Params& params,
                         const VegetationHeightSampler& sampler);
    void updateFarCells(FrameInfo& frameInfo, const glm::vec3& cameraPosition,
                        const vegetation::Params& params);
    void buildFarQueue(const glm::vec3& cameraPosition);
    void commitFarCell(int32_t cx, int32_t cz, std::vector<vegetation::Instance>&& trees);
    void waitFarJobs();
    void resetFarCells();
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
    // 远景树广告牌图集：启动时由 LOD0 针叶/阔叶树网格 CPU 光栅化烘焙（2x1 格，左针叶右阔叶）。
    std::unique_ptr<Texture> impostorAtlasTexture;
    bool vegetationTexturesReady = false;
    bool impostorAtlasReady = false;

    vegetation::MeshSet meshes;

    GpuBuffer grassVertexBuffer;
    GpuBuffer grassIndexBuffer;
    GpuBuffer coniferVertexBuffer;
    GpuBuffer coniferIndexBuffer;
    GpuBuffer broadleafVertexBuffer;
    GpuBuffer broadleafIndexBuffer;

    std::array<GpuBuffer, kFramesInFlight> grassInstanceBuffers{};
    std::array<GpuBuffer, kFramesInFlight> treeInstanceBuffers{};
    GpuBuffer farTreeInstanceBuffer;
    // 广告牌 quad 索引（0,1,2,2,1,3）：顶点在 VS 里由 gl_VertexIndex 生成。
    GpuBuffer billboardIndexBuffer;

    // 高度采样器 / 远景格状态。
    VegetationHeightSampler heightSampler;
    // F6-09：当前地形上探测到的池塘盆地（只在 pondsEnabled 时非空），供植被避开水体。
    std::vector<pond::Basin> pondBasins;
    bool sampleVegetationGround(float x, float z, float& height) const;
    bool heightSamplerValid = false;
    bool farGridBuilt = false;
    uint32_t farGeneration = 0;
    std::unordered_map<uint64_t, FarCell> farCells;
    std::vector<FarCellJob> farJobs;
    std::vector<uint64_t> farQueue;
    size_t farQueueHead = 0;
    uint32_t farTreeCount = 0;
    bool farCapLogged = false;
    std::vector<FarCellDraw> farConiferDraws;
    std::vector<FarCellDraw> farBroadleafDraws;

    // 实例缓冲上传去重：只有打包修订号变化的那一帧才 memcpy/flush。
    std::array<uint64_t, kFramesInFlight> uploadedRevision{};
    uint64_t packRevision = 1;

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
    // 当前帧的有效半径（buildDrawState 计算，record / 诊断用）。
    float grassFadeRadius = 50.0f;
    float nearTreeRadius = 120.0f;

    vegetation::Params lastParams{};
    bool paramsValid = false;
    uint64_t lastTerrainSignature = 0;
    bool hasTerrainSignature = false;
    uint32_t terrainReloadCount = 0;
    uint32_t terrainReloadBaseline = 0;
    bool drawStateValid = false;
    bool hasLastCamera = false;
    glm::vec3 lastCameraPosition{ 0.0f };
    glm::mat4 lastViewMatrix{ 1.0f };
    glm::mat4 lastProjectionMatrix{ 1.0f };
    uint64_t preparedFrame = 0;
    bool preparedFrameValid = false;

    float elapsedTime = 0.0f;
    uint32_t lastLoggedGrass = 0xFFFFFFFFu;
    uint32_t lastLoggedTrees = 0xFFFFFFFFu;
    uint32_t lastLoggedChunks = 0xFFFFFFFFu;
    uint32_t lastLoggedFarCells = 0xFFFFFFFFu;
    uint64_t lastLoggedDrawMix = 0;
    bool loggedFirstDraw = false;
};
