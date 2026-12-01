#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

#include "Render/Meshlet.h"
#include "Render/MeshletAsset.h"

// P6-3（S-M2 于 2026-11-30 冻结）：簇剔除。输入是 P6-1 切好的顶点/索引表与簇记录，
// 输出每簇一条 VkDrawIndexedIndirectCommand。GPU 版与 CPU 参考实现都由 W-1 在
// src/Render/MeshletCullPass.cpp 里补；本接缝只冻结接口与总开关，默认关、行为不变。
namespace tiny::meshlet
{
    // 剔除视图的开关位。
    constexpr uint32_t kCullViewFlagFrustum = 1u << 0;
    constexpr uint32_t kCullViewFlagHzb = 1u << 1;
    constexpr uint32_t kCullViewFlagLod = 1u << 2;

    // 一次剔除的视图参数。主视图 / 阴影视图 / 反射视图各调一次，互不影响。
    struct MeshletCullView
    {
        float viewProjection[16] = {};  // 列主序，世界 -> 裁剪
        float cameraPosition[3] = {};
        float hzbTexelX = 0.0f;         // Hi-Z 尺寸；任一为 0 就跳过遮挡否决
        float hzbTexelY = 0.0f;
        uint32_t viewportWidth = 0;
        uint32_t viewportHeight = 0;
        uint32_t lodBias = 0;
        uint32_t flags = kCullViewFlagFrustum;
    };

    struct MeshletCullStats
    {
        uint32_t clustersTotal = 0;
        uint32_t clustersFrustumCulled = 0;
        uint32_t clustersHzbCulled = 0;
        uint32_t clustersLodCulled = 0;
        uint32_t clustersEmitted = 0;  // 进 indirect 命令的簇数
    };

    // 与 VkDrawIndexedIndirectCommand 字节兼容（5 × uint32 = 20 字节）。
    struct MeshletDrawCommand
    {
        uint32_t indexCount = 0;
        uint32_t instanceCount = 0;
        uint32_t firstIndex = 0;
        int32_t vertexOffset = 0;
        uint32_t firstInstance = 0;
    };
    static_assert(sizeof(MeshletDrawCommand) == 20, "MeshletDrawCommand 必须与 VkDrawIndexedIndirectCommand 同布局");


    // GPU 剔除的输入契约（S-M4 于 2026-11-30 冻结）：W-1 只填实现，不要改字段语义。
    // 所有缓冲都是 device local、已经绑好；本接口只负责「读簇表 -> 写命令表 + 计数」。
    // 一个视图一条命令表切片（views[viewIndex] 对应 commandBuffer 里第 viewIndex 段），
    // 段的步长是 maxCommands；counterBuffer 里每个视图一个 uint32 计数。
    struct MeshletCullInputs
    {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkBuffer clusterBuffer = VK_NULL_HANDLE;  // MeshletClusterPacked[]
        VkBuffer vertexBuffer = VK_NULL_HANDLE;   // float3[]
        VkBuffer indexBuffer = VK_NULL_HANDLE;    // uint8[]
        VkBuffer commandBuffer = VK_NULL_HANDLE;  // 输出 VkDrawIndexedIndirectCommand[]，每视图一段
        VkBuffer counterBuffer = VK_NULL_HANDLE;  // 输出 uint32 计数，每视图一个
        VkBuffer hzbBuffer = VK_NULL_HANDLE;      // 可选；VK_NULL_HANDLE 时整段跳过遮挡否决
        const MeshletCullView* views = nullptr;
        uint32_t viewCount = 0;
        uint32_t maxCommands = 0;                 // 每视图段长，必须 >= clusterCount
        // 成本模型探针：命令的 instanceCount（默认 1）。> 1 时画面重复画同一簇，只用于计时。
        uint32_t debugInstances = 1u;
        // 决策 112：紧凑索引单命令臂的四个附加绑定（stage 10..14）。四个都给齐才跑，
        // 缺一个就只做命令表压缩（stage 5..9），行为与决策 111 之前完全一致。
        VkBuffer globalIndexBuffer = VK_NULL_HANDLE;   // uint32[] 展开后的全局索引表（只读）
        VkBuffer compactIndexBuffer = VK_NULL_HANDLE;  // uint32[] 可见簇的紧凑索引表（写）
        VkBuffer singleCommandBuffer = VK_NULL_HANDLE; // 一条 VkDrawIndexedIndirectCommand（GPU 写）
        VkBuffer indexBaseBuffer = VK_NULL_HANDLE;     // uint32[clusterCount+1] 每簇在全局表里的起点
        // 决策 113：run 合并命令臂。不需要额外的表 —— 命令直接指全局索引表，
        // 连续被选中的簇合一条命令（stage 15..19）。走这条就不跑 stage 10..14。
        bool runCommands = false;
    };
    class MeshletCullPass
    {
    public:
        // 接缝桩：只接管簇记录。GPU 资源（命令缓冲、剔除 pipeline）由 W-1 在 init 里补。
        bool init(const MeshletClusterPacked* clusters, uint32_t clusterCount);
        void shutdown();
        bool ready() const { return ready_; }

        // CPU 参考实现：必须与 GPU 版逐字段一致，是 --meshlet-cull-selftest 的判据。
        void cullCpu(const MeshletCullView& view,
                     std::vector<MeshletDrawCommand>& outCommands,
                     MeshletCullStats& outStats) const;

        // GPU 路径（S-M4 冻结）：接缝桩一律返回 false（未接线），W-1 填实现。
        // initGpu 建命令/计数/簇缓冲与剔除 pipeline；device/physicalDevice 由集成者给。
        bool initGpu(VkDevice device, VkPhysicalDevice physicalDevice, const MeshletAsset& asset);
        void shutdownGpu();
        bool recordCull(const MeshletCullInputs& inputs);

        // 压缩阶段二选一：默认并行（确定性、无原子），true 走历史串行版本（stage 3）。
        // 自检会把两条路径都跑一遍并逐字节比对，所以这个开关同时是 A/B 与回归入口。
        void setSerialCompact(bool on) { serialCompact_ = on; }
        // 决策 113 归因探针：关掉 stage 14 的逐簇索引拷贝，只留 10..13 的三角形数扫描，
        // 用来把「扫描」和「拷贝」的成本拆开。渲染侧会继续用上一帧的紧凑表。
        void setIndexCopyEnabled(bool on) { indexCopyEnabled_ = on; }
        bool indexCopyEnabled() const { return indexCopyEnabled_; }
        bool gpuReady() const { return gpuReady_; }
        // 纯 CPU 自检，不建窗口、不建设备；退出码就是判据。
        bool selfTest(std::string& report) const;

        // 决策 111 探针：全索引单命令模式的 VS 要读这张 state[]（bit0 = visible）。
        // 返回最近一次 recordCull 写过的状态缓冲；未 initGpu 时是 VK_NULL_HANDLE。
        VkBuffer stateBuffer() const;
        uint32_t stateClusterCount() const;

        // 构造/析构都在 .cpp 里定义：GpuState 是不完整类型，若让编译器在别的 TU
        // 里隐式生成，unique_ptr 的清理路径会要求 GpuState 完整（C2027/C2338）。
        MeshletCullPass();
        ~MeshletCullPass();

    private:
        struct GpuState;
        std::unique_ptr<GpuState> gpu_;

        std::vector<MeshletClusterPacked> clusters_;
        bool ready_ = false;
        bool gpuReady_ = false;
        bool serialCompact_ = false;
        bool indexCopyEnabled_ = true;
    };
}