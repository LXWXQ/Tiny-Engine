#pragma once
// P6-3 装配第一步：把一份 MeshletAsset 画出来。
//
// 设计约束（来自装配预审）：
//  - 不启用 drawIndirectFirstInstance：每个簇的 vertexOffset 直接放进间接命令，
//    firstInstance 恒为 0，普通 SceneGpuBatch 命令不受影响。
//  - 簇局部 u8 索引在上传时扩成 u16（单簇最多 64 顶点，u16 够），不依赖
//    VK_EXT_index_type_uint8。
//  - 一条 vkCmdDrawIndexedIndirect 画完整批簇；命令缓冲由本类持有（INDIRECT usage）。
//  - 本接缝只做「画出来 + 读回自检」，接进 GeometrySystem 是下一步。

#include <cstdint>
#include <memory>
#include <string>
#include <vulkan/vulkan.h>

#include "Render/MeshletAsset.h"

namespace tiny::meshletrender
{
    class MeshletRenderPath
    {
    public:
        MeshletRenderPath();
        ~MeshletRenderPath();
        MeshletRenderPath(const MeshletRenderPath&) = delete;
        MeshletRenderPath& operator=(const MeshletRenderPath&) = delete;

        // 上传顶点（float3）、索引（u8 -> u16）、簇表，生成间接命令。asset 必须已装载成功。
        bool init(VkDevice device, VkPhysicalDevice physicalDevice, const tiny::meshlet::MeshletAsset& asset,
                  std::string& error);
        void shutdown();
        bool ready() const;

        // 一次间接绘制。viewProjection 是 16 个 float 的列主序矩阵，tint 是 4 个 float。
        void record(VkCommandBuffer commandBuffer, const float viewProjection[16], const float tint[4]) const;

        uint32_t clusterCount() const;
        uint32_t indexCount() const;
        uint32_t vertexCount() const;

    // 资产包围球的半径（世界单位）。装配用它把整颗几何摆在相机前方合适距离。
    float boundsRadius() const;

    // 资产包围球中心（世界单位，v1 资产原点的偏移）。装配要先把几何平移到原点再缩放。
    const float* boundsCenter() const;
        VkBuffer indirectCommands() const;

    // GPU 剔除（cluster_cull.comp）要用的输入/输出句柄：簇表、顶点表（float3）、
    // 索引表（u16，C++ 侧已经扩过一遍）、以及每帧写回的 1 个 uint32 计数。
    VkBuffer clusterBuffer() const;
    VkBuffer vertexBuffer() const;
    VkBuffer indexBuffer() const;
    VkBuffer counterBuffer() const;

    // GPU 剔除专用输出槽：frameIndex 取 FrameInfo::frameInFlightIndex。
    // 与 CPU 静态命令表分开，避免下一帧覆盖仍在 GPU 上执行的上一帧。
    VkBuffer gpuIndirectCommands(uint32_t frameIndex) const;
    VkBuffer gpuCounterBuffer(uint32_t frameIndex) const;

    // 用「外部命令表 + 计数」画一批簇（GPU 剔除的输出）：走 vkCmdDrawIndexedIndirectCount，
    // 画几条由 GPU 写进 countBuffer 的计数决定，CPU 不读回。
    void recordIndirect(VkCommandBuffer commandBuffer, const float viewProjection[16], const float tint[4],
                        VkBuffer indirectBuffer, VkBuffer countBuffer, uint32_t maxCommands) const;
        uint32_t indirectCommandCount() const;

        // 诊断：读回 GPU 剔除在某个帧槽里写下的「实际绘制数」与三角形数。
        // 计数缓冲与命令表都是 host-visible + coherent（不做 staging 拷贝），
        // 但槽里的值来自上一次用该槽提交的帧，调用点必须已经等过那一帧。
        bool lastBatchCounts(uint32_t frameIndex, uint32_t& outClusters, uint32_t& outTriangles,
                             uint32_t* outFirstInstanceCount = nullptr) const;

        // 独立自检：自己建无窗口设备，把 assetPath 指向的 clusters.idx 渲染到 256x256
        // 目标并读回，断言覆盖率与颜色。设备建不起来返回 false 并写清原因。
        static bool selfTest(const char* assetPath, std::string& report);

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };
} // namespace tiny::meshletrender