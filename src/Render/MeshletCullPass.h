#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

#include "Render/Meshlet.h"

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

        // 纯 CPU 自检，不建窗口、不建设备；退出码就是判据。
        bool selfTest(std::string& report) const;

    private:
        std::vector<MeshletClusterPacked> clusters_;
        bool ready_ = false;
    };
}