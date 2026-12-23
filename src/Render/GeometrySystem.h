#pragma once
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "Core/FrameInfo.h"
#include "Render/SubMeshCulling.h"
#include "Render/TerrainMeshArena.h"
#include <array>
#include <string>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class SceneGpuBatch;
struct TerrainComponent;
class TerrainTileSystem;

namespace tiny::meshletrender { class MeshletRenderPath; }
namespace tiny::meshlet { class MeshletCullPass; }
namespace tiny::hzb { class HizPyramid; }
namespace tiny::visbuf { class VisibilityBuffer; }

// 几何渲染逻辑：持有 3 条管线（标准物体 / 天空盒 / 网格）。
// D-1(b) 起管线按「附件格式」创建（动态渲染），不再需要 VkRenderPass。
class GeometrySystem
{
public:
    GeometrySystem(Device& device, VkFormat depthFormat,
                   VkDescriptorSetLayout globalSetLayout,
                   VkDescriptorSetLayout materialSetLayout,
                   VkDescriptorSetLayout terrainSetLayout,
                   VkDescriptorSetLayout sceneInstanceSetLayout,
                   SceneGpuBatch* sceneGpuBatch,
                   TerrainMeshArena* terrainMeshArena);
    ~GeometrySystem();

    GeometrySystem(const GeometrySystem&) = delete;
    GeometrySystem& operator=(const GeometrySystem&) = delete;

    void prepareTerrainGpuSelection(VkCommandBuffer commandBuffer, FrameInfo& frameInfo);

    // P6-3（S-M2 注入）：簇剔除总开关。默认关；打开后由 render() 走剔除路径。
    void setMeshletCullEnabled(bool enabled) { meshletCullEnabled = enabled; }
    bool meshletCullEnabled = false;
    // 成本模型探针（--meshlet-instances N）：N>1 时每条 meshlet 命令把同一簇画 N 遍，
    // 簇数不变而每簇顶点/图元工作翻 N 倍。默认 1；>1 时画面是错的，只用于计时。
    void setMeshletDebugInstances(uint32_t count) { meshletDebugInstances = (count == 0u) ? 1u : count; }
    uint32_t meshletDebugInstances = 1u;
    // 缺省臂（决策 114 起）：run 合并命令 —— 连续可见簇合一条 firstIndex 命令，
    // 一帧不搬索引。下面两个开关是两条对照臂。
    // --meshlet-per-cluster：逐簇间接命令（P6-3 原形）。
    void setMeshletPerCluster(bool on) { meshletPerCluster = on; }
    // --meshlet-full-index：一条命令过全表索引，不可见簇靠 VS 读 state[] 退化。
    void setMeshletFullIndex(bool on) { meshletFullIndex = on; }
    void setMeshletCheapFrag(bool on) { meshletCheapFrag = on; }  // 决策 127 归因探针
    bool meshletPerCluster = false;
    bool meshletFullIndex = false;
    bool meshletCheapFrag = false;
    // 决策 116（P6 ④ 第六步）：替换绘制。打开后场景里与 meshlet 资产同名的那颗模型
    // 退出合并批次，改由 meshlet 用它的世界矩阵画 —— 这是「meshlet 代替普通绘制」
    // 的验收臂，也是 LOD 过渡场景的基础。
    void setMeshletReplace(bool on) { meshletReplace = on; }
    // 决策 121 探针：LOD 选择器的输入分布（只打印，不影响渲染）。
    void setMeshletLodDebug(bool on) { meshletLodDebug = on; }
    // 决策 121：LOD 0 对应的屏幕半径（像素），用来扫阈值标定。
    void setMeshletLodBasePixels(float pixels) { meshletLodBasePixels = pixels; }
    bool meshletReplace = false;
    // P6-3 装配（第二步）：整批簇的直接/间接绘制。默认关；关时 render() 里这段一行都不执行。
    void setMeshletRenderEnabled(bool enabled) { meshletRenderEnabled = enabled; }
    bool meshletRenderEnabled = false;
    // 装载 clusters.idx 并建好顶点/索引/间接命令缓冲与管线；失败返回 false 并写 error。
    bool loadMeshletRenderAsset(const char* path, std::string& error);

    // P6-3 第三步（GPU 剔除）：compute 必须录在动态渲染作用域之外，所以由 GeometryPass
    // 在 SceneGpuCull 那个无附件 pass 里调；随后 Geometry pass 里的 render() 只负责画。
    bool meshletGpuCullReady() const;
    void recordMeshletCull(VkCommandBuffer commandBuffer, FrameInfo& frameInfo, VkExtent2D viewportExtent);

    // P6-3 复辟（2A/2B）：Hi-Z 最大深度金字塔。生产在 Geometry 之后（recordHizBuild），
    // 消费挂在下一帧的簇剔除上（recordMeshletCull 把缓冲塞进 MeshletCullInputs::hzbBuffer）。
    // 只有「相机投影视图和尺寸没变、帧号紧邻上一帧、图形帧被提交侧串起来」时才允许用，
    // 否则上一帧的纹素和这一屏的遮挡关系对不上（详见 HizPyramid::usableFor）。
    void initHizPyramid(VkExtent2D extent);
    void resizeHizPyramid(VkExtent2D extent);
    void setHizEnabled(bool enabled) { hizEnabled = enabled; }
    bool hizEnabled = true;
    // 每帧一次：从本帧深度附件重建整座金字塔（几何画完之后调用）。
    void recordHizBuild(VkCommandBuffer commandBuffer, VkImageView depthView, FrameInfo& frameInfo);
    bool hizReady() const;
    // 真设备对账（自检用）：读回 GPU 写出的 hzb[] 与 CPU 参考逐位比对，见 HizPyramid::verifyGpuReadback。
    bool verifyHizParity(std::string& report) const;
    // 诊断：最近一次簇剔除有没有真的把 HZB 挂上；hizUsedFrames 是累计帧数。
    bool hizUsedInLastCull = false;
    uint64_t hizUsedFrames = 0u;

    // P6-5 ⑤：可见性缓冲（R32_UINT 的 (簇号, 簇内三角形号) 对）接进 G-Buffer。
    // 写：meshlet.frag 的 imageStore（set 2 binding 3）；读：readVisibilityStats（诊断/自检）。
    // 与 hizPyramid 同口径：单张、所有帧槽共用（簇剔除/几何本来就在串行提交上跑）。
    void initVisibilityBuffer(VkExtent2D extent);
    void resizeVisibilityBuffer(VkExtent2D extent);
    void shutdownVisibilityBuffer();
    void setVisibilityEnabled(bool on) { visibilityEnabled = on; }
    bool visibilityEnabled = false;
    bool visibilityReady() const;
    // 可见性图的裸句柄（GeometryPass 导入渲染图时用；未建好时是 VK_NULL_HANDLE）。
    VkImage visibilityImage() const;
    VkImageView visibilityView() const;
    // 真图读回 + resolvePixels（CPU 参考）：成功时往 report 写一行 [visbuf] 统计。
    bool readVisibilityStats(std::string& report);
    // 诊断：最近一次 meshlet 绘制有没有开可见性写入；visibilityFrames 是累计帧数。
    bool visibilityUsedInLastFrame = false;
    uint64_t visibilityFrames = 0u;

    // 决策 116：每帧第一次调用时把「被替换的那颗模型」找出来（按 meshlet 资产文件名匹配
    // Model::getSourcePath()），缓存它的世界矩阵，并让 SceneGpuBatch 把它排除出摊平批次。
    // 必须在几何摊平之前调用（GeometryPass::addToGraph 开头），否则第一帧会画两遍。
    void resolveMeshletReplacement(FrameInfo& frameInfo);

    // 诊断：GPU 剔除那一臂实际画了多少簇、多少三角形。telemetry 数不到它们
    // （命令由 GPU 写、CPU 不回读），所以验收读数单独从这里取。
    // 决策 114：口径改成「命令条数 / 三角形数 / 顶点槽数（ΣindexCount）/ 实例数」，
    // 簇数改由 meshletEmittedClusterCount() 从 state[] 数，不再拿命令条数冒充。
    bool meshletSubmittedStats(uint32_t& outDrawCommands, uint32_t& outTriangles,
                               uint32_t* outFirstInstanceCount = nullptr,
                               uint32_t* outVertexSlots = nullptr) const;
    // 剔除侧真值：state[] 里 emitted 位的簇数（GPU 拷贝对等读回，扫描 42k 簇）。
    uint32_t meshletEmittedClusterCount() const;

    // C1：第二遍（平面反射）用。覆盖 global set / 视图投影 / 相机位置，
    // 并开启水面以下的片元裁剪；主视角调用传 nullptr，行为完全不变。
    struct GeometryViewOverride
    {
        VkDescriptorSet globalSet = VK_NULL_HANDLE;
        glm::mat4 viewProjection{ 1.0f };
        // A2：反射视图要自己的剔除，prepareView 需要 view 矩阵算眼点与平面。
        glm::mat4 viewMatrix{ 1.0f };
        glm::vec3 cameraPosition{ 0.0f };
        float clipY = 0.0f;
        uint32_t clipMode = 0;
        bool reflection = false;
    };
    void render(VkCommandBuffer commandBuffer, FrameInfo& frameInfo);
    void render(VkCommandBuffer commandBuffer, FrameInfo& frameInfo,
                const GeometryViewOverride* viewOverride);

    VkPipelineLayout getPipelineLayout() const { return pipelineLayout; }
    // A2：反射通道要自己的剔除，它得拿到 SceneGpuBatch 在渲染通道之外先跑一遍 compute。
    SceneGpuBatch* getSceneGpuBatch() const { return sceneGpuBatch; }
    // A5：地形瓦片系统（四叉树 LOD）。非空且就绪时接替地形实体与地形合批的绘制。
    void setTerrainTiles(TerrainTileSystem* tiles) { terrainTiles = tiles; }
    // 决策 169：B1 线框档切档要立刻生效 —— 管线在创建时写死多边形模式，只能重建。
    // 内部复用 createPipelines()（那里用 make_unique 赋值，旧管线会被析构销毁）。
    // 调用方必须在帧首、命令缓冲未开始录制时调用。
    void recreatePipelines();

private:
    void createPipelineLayout(VkDescriptorSetLayout globalSetLayout,
                              VkDescriptorSetLayout materialSetLayout,
                              VkDescriptorSetLayout terrainSetLayout,
                              VkDescriptorSetLayout sceneInstanceSetLayout);
    void createPipelines();
    void drawTerrainTiles(VkCommandBuffer commandBuffer, FrameInfo& frameInfo,
                          const glm::mat4& viewProjection,
                          const GeometryViewOverride* viewOverride,
                          uint32_t fallbackMatId);
    void createTerrainIndirectBuffers();
    void destroyTerrainIndirectBuffers();
    void createTerrainGpuSelection();
    void destroyTerrainGpuSelection();
    struct TerrainGpuBuffer;
    void createTerrainGpuBuffer(TerrainGpuBuffer& buffer, VkDeviceSize size,
                                VkBufferUsageFlags usage, bool hostVisible);
    void destroyTerrainGpuBuffer(TerrainGpuBuffer& buffer);

    Device& vulkanDevice;
    // F1：普通网格的 GPU 驱动提交。裸指针不持有所有权，生命周期由 GeometryPass 管。
    SceneGpuBatch* sceneGpuBatch = nullptr;
    VkDescriptorSetLayout sceneInstanceSetLayout = VK_NULL_HANDLE;
    // 决策 117：meshlet 管线要读 set 0 的材质因子表，所以把全局布局也存一份。
    VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
    // 决策 119：set 1 = 材质贴图集（4 个 bindless 数组），meshlet 管线要把它绑进 layout。
    VkDescriptorSetLayout materialSetLayout = VK_NULL_HANDLE;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> geometryPipeline;
    std::unique_ptr<Pipeline> geometryOpaquePipeline;
    std::unique_ptr<tiny::meshletrender::MeshletRenderPath> meshletRenderPath;
    // P6-3 装配第三步：GPU 簇剔除。只有装载成功且设备支持 drawIndirectCount 时才建。
    std::unique_ptr<tiny::meshlet::MeshletCullPass> meshletCullPass;
    // P6-3 复辟（2A）：Hi-Z 生产者。只在 hizEnabled 且建好之后才跑生产/消费。
    std::unique_ptr<tiny::hzb::HizPyramid> hizPyramid;
    // P6-5 ⑤：可见性图 + 读回命令池 + cluster -> material 表 + binding 3 是否挂上。
    std::unique_ptr<tiny::visbuf::VisibilityBuffer> visibilityBuffer;
    VkCommandPool visibilityReadbackPool = VK_NULL_HANDLE;
    std::vector<uint32_t> visibilityClusterMaterials;
    bool visibilityBound = false;
    bool meshletIndirectReady = false;
    // 单命令臂是否接好（展开表 + state[] 描述符都成功）：失败时 render() 退回逐簇命令表。
    bool meshletSingleCommandReady = false;
    // 决策 114 起的缺省臂：run 合并命令（需要 indexBase 表 + 剔除侧 run 阶段）。
    bool meshletRunCommandReady = false;
    // 决策 121 探针：资产装载时留一份每簇包围球与层级，LOD 选择器就能在 CPU 侧复刻（只统计、不参与渲染）。
    bool meshletLodDebug = false;
    float meshletLodBasePixels = 128.0f; // decision 125
    // 决策 128：上一帧的 projection * view 与被替换模型矩阵，拼出 meshlet 侧的速度基准。
    glm::mat4 meshletPrevViewProjection{ 1.0f };
    // 决策 136 修正：首帧还没有「上一帧的矩阵」，velocity 必须按「没动」算，
    // 否则初始化单位阵会被当成上一帧，整屏速度爆掉（实测 2.02% 像素饱和）。
    bool meshletPrevValid = false;
    glm::mat4 meshletPrevModel{ 1.0f };
    std::vector<glm::vec4> meshletLodSpheres;
    std::vector<uint32_t> meshletLodLevels;
    uint32_t meshletLodLevelCount = 0u;
    // 决策 116：替换绘制的匹配键（meshlet 资产文件名，小写、去扩展名）与解析结果。
    // 每帧最多解析一次，剔除与绘制两处共用同一矩阵（meshletModelMatrix）。
    std::string meshletReplaceKey;
    const Model* meshletReplacedModel = nullptr;
    glm::mat4 meshletReplacementMatrix{ 1.0f };
    bool meshletReplacementValid = false;
    uint64_t meshletReplacementFrame = ~0ull;
    bool meshletReplaceLogged = false;
    // 决策 117：被替换实体的材质槽位（材质因子表下标），kInvalidMaterialSlot 表示没材质。
    uint32_t meshletReplacementMaterialSlot = 0xFFFFFFFFu;
    glm::mat4 meshletModelMatrix(const FrameInfo& frameInfo) const;
    // GPU 剔除那一臂最近一次提交用的帧槽（读回诊断用；槽里的值来自上一次用它的帧）。
    uint32_t meshletLastFrameIndex = 0u;
    std::unique_ptr<Pipeline> skyboxPipeline;
    // 决策 235：天空球（贴图天空 + UE 式日盘/光晕）。r.sky.sphere 打开时替换 skyboxPipeline。
    std::unique_ptr<Pipeline> skySpherePipeline;
    // D3b：几何天空（1/16 微缩远景）走独立管线，画在远平面。
    std::unique_ptr<Pipeline> skyGeometryPipeline;
    std::unique_ptr<Pipeline> gridPipeline;

    // 没有材质槽位的子网格会每帧走一次 fallback 分支。提示只发一次：
    // 每帧写 stderr 既刷屏，又会破坏"stderr 0 字节"的回归判据。
    std::unordered_set<uint32_t> warnedFallbackEntities;

    struct TerrainEntityLodState
    {
        const Model* model = nullptr;
        uint64_t revision = ~0ull;
        uint64_t lastFrame = 0;
        std::array<render::TerrainLodState, 16> chunks{};
    };
    std::unordered_map<uint32_t, TerrainEntityLodState> terrainLodStates;

    struct TerrainIndirectBuffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        uint32_t capacity = 0;
    };
    static constexpr uint32_t kTerrainIndirectCapacity = 32768;
    std::array<TerrainIndirectBuffer, kFramesInFlight> terrainIndirectBuffers{};

    // 地形着色归一化：沙/草/岩/雪分层用的海拔锚点与范围（世界米）。
    // 锚点在水面落在高度范围内时取水面（岸线 = 0），否则取高度场真实最低点；
    // 范围取高度场真实最高点到锚点。scene 无高度场时退回 baseHeight/heightScale。
    static void terrainShadingRange(const TerrainComponent& terrain,
                                    const EngineSettings& settings,
                                    float& outMinY, float& outRange);


    // -----------------------------------------------------------------------
    // B-03: GPU-driven terrain selection.
    // -----------------------------------------------------------------------
    // F2-h: the slot count is bounded by how many chunks can be visible at once,
    // not by the streaming ring size. Radius 24 is 2401 chunks; the 60 degree
    // frustum plus per-chunk LOD keeps the visible set around a few hundred, so
    // 1024 slots cover it while the buffers stay small (records/instances only).
    static constexpr uint32_t kTerrainGpuMaxEntities = 1024;
    static constexpr uint32_t kTerrainGpuChunksPerEntity = 16;
    static constexpr uint32_t kTerrainGpuCommandsPerEntity = 16;
    static constexpr uint32_t kTerrainGpuMaxRecords =
        kTerrainGpuMaxEntities * kTerrainGpuChunksPerEntity;
    static constexpr uint32_t kTerrainGpuStatsCount = 9;
    static constexpr uint32_t kTerrainGpuDebugWords = 8;

    struct TerrainGpuBuffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize size = 0;
    };

    struct TerrainGpuChunkRecord
    {
        glm::mat4 worldMatrix{ 1.0f };
        glm::vec4 boundsMin{ 0.0f };
        glm::vec4 boundsMax{ 0.0f };
        glm::vec4 lodParams{ 1.0f, 1.0f, 0.0f, 0.0f };
        glm::uvec4 commandParams{ 0u };
        glm::uvec4 lod0{ 0u };
        glm::uvec4 lod1{ 0u };
        glm::uvec4 lod2{ 0u };
        glm::uvec4 arena{ 0u }; // x=index base y=vertex base z=adopted
    };

    struct TerrainGpuEntitySlot
    {
        uint32_t slot = 0;
        const Model* model = nullptr;
        uint64_t revision = ~0ull;
        uint64_t lastFrame = 0;
        bool resetPending = false;
        // F2-g：arena 切片由 Scene 管，实体槽只记录它出现在哪一帧的实例表里。
    };

    struct TerrainGpuFrameResources
    {
        TerrainGpuBuffer records{};
        TerrainGpuBuffer state{};
        TerrainGpuBuffer counts{};
        TerrainGpuBuffer stats{};
        TerrainGpuBuffer debug{};
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
        bool debugValid = false;
        uint32_t recordCount = 0;
        std::vector<std::array<uint32_t, kTerrainGpuDebugWords>> parityExpected;
    };

    std::unique_ptr<ComputePipeline> terrainGpuPipeline;
    VkPipelineLayout terrainGpuPipelineLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout terrainGpuSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool terrainGpuDescriptorPool = VK_NULL_HANDLE;
    std::array<TerrainGpuFrameResources, kFramesInFlight> terrainGpuFrames{};
    std::unordered_map<uint32_t, TerrainGpuEntitySlot> terrainGpuEntitySlots;
    std::array<bool, kTerrainGpuMaxEntities> terrainGpuSlotUsed{};
    std::array<std::unordered_map<uint32_t, render::TerrainLodState>,
               kFramesInFlight> terrainGpuParityStates{};
    bool terrainGpuSelectionAvailable = false;
    uint32_t terrainGpuParityPasses = 0;
    bool terrainGpuParityLogged = false;
    bool terrainGpuParityFailed = false;
    bool terrainGpuTransitionLogged = false;

    struct TerrainGpuRunContext
    {
        bool enabled = false;
        TerrainGpuFrameResources* frame = nullptr;
        std::unordered_map<uint32_t, uint32_t> entitySlots;
        uint32_t entityCount = 0;
        bool batchActive = false; // all visible chunks adopted into the arena
    };

    // F2-b: terrain chunk meshes copied into one arena so a single indirect draw
    // covers every chunk; per-chunk transforms come from a set 3 instance table.
    static constexpr uint32_t kTerrainChunkInstanceStride = 288u; // sizeof(SceneGpuBatch::InstanceRecord)：model+normal+flags+misc+uv+boundsMin+boundsMax+draw+previousModel
    // F2-f：arena 由 Scene 持有并负责把几何拷进去，这里只借用指针绘制。
    TerrainMeshArena* terrainMeshArena = nullptr;
    TerrainTileSystem* terrainTiles = nullptr;
    std::vector<uint32_t> terrainTileVisible;
    std::array<TerrainGpuBuffer, kFramesInFlight> terrainChunkInstances{};
    std::array<VkDescriptorSet, kFramesInFlight> terrainChunkInstanceSets{};
    VkDescriptorPool terrainChunkInstancePool = VK_NULL_HANDLE;
    bool terrainChunkInstancesReady = false;
    bool terrainArenaWarned = false;
    bool terrainBatchWasActive = false;
    bool ensureTerrainChunkInstances();
    void destroyTerrainChunkInstances();
    TerrainGpuRunContext currentTerrainGpuRun;

    // -----------------------------------------------------------------------
    // V-04：体素 chunk 专用间接批。几何和地形一样在 TerrainMeshArena 里，
    // 每个 chunk 一条命令、实例表里一行。半径 12 的 625 块上限远低于容量。
    // -----------------------------------------------------------------------
    static constexpr uint32_t kVoxelBatchMaxChunks = 1024;
    static constexpr uint32_t kVoxelBatchMaxCommands = 2048;
    static constexpr uint32_t kVoxelBatchInstanceStride = 288u; // sizeof(SceneGpuBatch::InstanceRecord)：与地形共用同一份记录布局
    std::array<TerrainGpuBuffer, kFramesInFlight> voxelChunkInstances{};
    std::array<VkDescriptorSet, kFramesInFlight> voxelChunkInstanceSets{};
    VkDescriptorPool voxelChunkInstancePool = VK_NULL_HANDLE;
    std::array<TerrainGpuBuffer, kFramesInFlight> voxelIndirectBuffers{};
    bool voxelChunkInstancesReady = false;
    bool voxelBatchWarned = false;
    bool voxelBatchLogged = false;
    bool ensureVoxelBatchResources();
    void destroyVoxelBatchResources();
};
