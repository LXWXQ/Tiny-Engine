#pragma once

#include "Terrain/TerrainTileBuilder.h"
#include "RHI/VmaConfig.h"
#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <unordered_map>
#include <vector>

class Device;
class FrameInfo;

// A5：地形瓦片系统。
//
// 把整块地形切成瓦片（3 级：512m / 1024m / 2048m，见 TerrainTileScheme），每块瓦片
// 自带 LOD 网格（边界满分辨率、内部按 2^level 抽稀，邻块边界顶点逐点重合 → 无 T 形
// 接缝、不用裙边）。主相机用四叉树按距离选瓦片覆盖（带滞后），每帧把"选择集合"
// 交给深度 / G-Buffer / 阴影 / 反射四条绘制路径做视锥剔除后逐瓦片绘制。
//
// 数据流：地形首次生成（或重新生成）时在本类内同步构建全部瓦片（首次运行会把
// 每块瓦片写入磁盘缓存 .cache/terrain_tiles/<hash>/，之后启动直接读缓存，几毫秒），
// 然后汇编成一份顶点缓冲 + 一份索引缓冲（顶点是地形局部坐标，绘制/阴影必须用 getTerrainWorldMatrix() 作模型矩阵）。
class TerrainTileSystem
{
public:
    // 一级瓦片覆盖 kTileCells（64）个基格 => 默认 8m 网格下 512m；
    // lodDistanceScale=1 时：到瓦片包围盒距离 < 380m 的 1024m 瓦片裂成 512m，
    // < 1200m 的 2048m 瓦片裂成 1024m（滞后 15%）。
    static constexpr float kSplitL1ToL0 = 380.0f;
    static constexpr float kSplitL2ToL1 = 1200.0f;

    struct TileInfo
    {
        uint32_t level = 0;
        uint32_t tileX = 0;
        uint32_t tileZ = 0;
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
        int32_t baseVertex = 0;
        glm::vec3 boundsMin{ 0.0f };
        glm::vec3 boundsMax{ 0.0f };
    };

    // 地形着色参数（与 GeometrySystem 里从 TerrainComponent 推导的数值同源）。
    struct Shading
    {
        bool valid = false;
        float minY = 0.0f;
        float heightRange = 1.0f;
        float detailStrength = 0.65f;
        float uvTiling = 1.0f;
        uint32_t materialStyle = 0;
        uint32_t materialSetIndex = 0;
    };

    TerrainTileSystem(Device& device, VkCommandPool commandPool);
    ~TerrainTileSystem();
    // 显式释放 GPU 缓冲（VMA）并等设备空闲。
    // 必须在 Device 销毁之前调用：成员析构会晚于 ~FirstApp 里的 vulkanDevice.reset()，
    // 那之后 releaseGpu 里的 vkDeviceWaitIdle 会拿到已销毁的句柄（加载过地形的场景退出必崩）。
    void shutdown();
    TerrainTileSystem(const TerrainTileSystem&) = delete;
    TerrainTileSystem& operator=(const TerrainTileSystem&) = delete;

    // 每帧一次（渲染图录制前调用；幂等）。检测地形/高度场变化 → 重建瓦片；
    // 相机移动 → 重新做四叉树选择；刷新着色参数。
    void prepare(FrameInfo& frameInfo);

    bool isReady() const { return ready; }
    const std::vector<TileInfo>& getTiles() const { return tiles; }
    const std::vector<uint32_t>& getCameraSelection() const { return selectedTiles; }
    const Shading& getShading() const { return shading; }
    // 地形实体（WorldTransformComponent）的世界矩阵：瓦片顶点是地形局部坐标，
    // 选择、剔除、绘制都必须带上它（之前漏了，地形实体不在原点时整块错位）。
    const glm::mat4& getTerrainWorldMatrix() const { return terrainWorldMatrix; }

    VkBuffer getVertexBuffer() const { return vertexBuffer; }
    VkBuffer getIndexBuffer() const { return indexBuffer; }
    uint32_t getVertexCount() const { return vertexCount; }
    uint32_t getIndexCount() const { return indexCount; }

    // 用给定 viewProjection 对「主相机选择集合」做视锥剔除，输出可见瓦片索引（0 基，
    // 指向 getTiles()）。主视图 / 阴影级联 / 平面反射 / 反射探针各自用各自矩阵调用。
    void gatherVisible(const glm::mat4& viewProjection, std::vector<uint32_t>& out) const;

    uint64_t getBuildCount() const { return buildCount; }
    uint64_t getTotalDrawTiles() const { return totalDrawTiles; }
    void addDrawStats(uint32_t tileCount) { totalDrawTiles += tileCount; }

private:
    void releaseGpu();
    bool rebuild(const terrain::TerrainConfig& config, const terrain::HeightField& field);
    void updateSelection(const glm::vec3& cameraPosition, float lodDistanceScale);
    void refreshShading(const FrameInfo& frameInfo, const terrain::TerrainConfig& config,
                        const terrain::HeightField& field);
    static uint64_t makeStreamKey(const terrain::TerrainConfig& config,
                                  const terrain::HeightField& field);

    Device& device;
    VkCommandPool commandPool = VK_NULL_HANDLE;

    VkBuffer vertexBuffer = VK_NULL_HANDLE;
    VmaAllocation vertexAllocation = VK_NULL_HANDLE;
    VkBuffer indexBuffer = VK_NULL_HANDLE;
    VmaAllocation indexAllocation = VK_NULL_HANDLE;
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;

    bool ready = false;
    std::vector<TileInfo> tiles;
    std::vector<std::vector<uint32_t>> children;   // 每块瓦片的子瓦片索引（叶层为空）
    std::vector<uint32_t> roots;                    // 最高级瓦片（四叉树根）
    std::vector<uint32_t> selectedTiles;            // 主相机当前选择
    std::vector<uint8_t> wasSplit;                  // 上一帧各瓦片是否分裂（滞后）
    std::vector<uint8_t> splitScratch;
    Shading shading;
    glm::mat4 terrainWorldMatrix{ 1.0f };
    bool hasLastTerrainWorld = false;
    glm::mat4 lastTerrainWorld{ 1.0f };

    uint64_t preparedFrame = 0;
    bool preparedFrameValid = false;

    // 地形变化检测
    bool hasLastState = false;
    const terrain::HeightField* lastField = nullptr;
    uint64_t lastStreamKey = 0;
    uint32_t lastRevision = 0;

    // 相机 / 选择缓存
    bool hasLastCamera = false;
    glm::vec3 lastCameraPosition{ 0.0f };
    float lastLodDistanceScale = -1.0f;

    uint64_t buildCount = 0;
    uint64_t totalDrawTiles = 0;
    uint64_t cacheHits = 0;
    uint64_t cacheMisses = 0;
    uint64_t lastSelectionHash = 0;
    uint32_t lastSelectedCount = 0;
    uint32_t lastLodCounts[3] = { 0, 0, 0 };
};