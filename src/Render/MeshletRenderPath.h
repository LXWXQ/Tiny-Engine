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
        // uploadQueue 只用于把单命令臂的两张展开表搬到 device-local（一次性 staging 拷贝）；
        // 传空时退回 host-visible，功能相同但顶点阶段每帧走 PCIe，只适合自检。
        // globalSetLayout 是渲染器的全局描述符集布局（set 0：相机/材质因子表等）；
        // materialSetLayout 是 set 1（4 个 bindless 贴图数组，决策 119 从剔除状态手里接手）。
        // 两者传空时本类各自造一个替代布局（材质因子表 + 一份恒零表；贴图数组只声明不写），供自检使用。
        bool init(VkDevice device, VkPhysicalDevice physicalDevice, const tiny::meshlet::MeshletAsset& asset,
                  std::string& error, VkQueue uploadQueue = VK_NULL_HANDLE, uint32_t uploadQueueFamily = 0u,
                  VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE,
                  VkDescriptorSetLayout materialSetLayout = VK_NULL_HANDLE);
        void shutdown();
        bool ready() const;
        // 决策 219（TD-29）：线框档只在建管线时生效；切档后由调用方在帧首调这里热重建三条管线。
        bool recreatePipelines(bool wireframe, std::string& error);

        // 一次间接绘制。viewProjection 是 16 个 float 的列主序矩阵，tint 是 4 个 float。
        // 决策 117：后面三个参数是材质 —— globalSet 是渲染器的全局描述符集（set 0，
        // 里面有材质因子表），materialId 是材质槽位，materialValid 为假时退回 tint 着色。
        void record(VkCommandBuffer commandBuffer, const float viewProjection[16], const float tint[4],
                    VkDescriptorSet globalSet = VK_NULL_HANDLE, VkDescriptorSet materialSet = VK_NULL_HANDLE,
                    uint32_t materialId = 0u,
                    bool materialValid = false) const;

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
                        VkBuffer indirectBuffer, VkBuffer countBuffer, uint32_t maxCommands,
                        VkDescriptorSet globalSet = VK_NULL_HANDLE, VkDescriptorSet materialSet = VK_NULL_HANDLE,
                    uint32_t materialId = 0u,
                        bool materialValid = false) const;
        uint32_t indirectCommandCount() const;

        // 诊断：读回 GPU 剔除在某个帧槽里写下的「实际绘制数」与三角形数。
        // 计数缓冲与命令表都是 host-visible + coherent（不做 staging 拷贝），
        // 但槽里的值来自上一次用该槽提交的帧，调用点必须已经等过那一帧。
        // outClusters 是这一帧真正提交的命令条数；outTriangles 是 Σ(indexCount/3)；
        // outVertexSlots 是 Σ(indexCount)，也就是顶点着色器被调用的次数（决策 114：
        // 以前这里按「命令数 × 64」猜，run 臂只剩 1 条命令时读数完全失真）。
        bool lastBatchCounts(uint32_t frameIndex, uint32_t& outClusters, uint32_t& outTriangles,
                             uint32_t* outFirstInstanceCount = nullptr,
                             uint32_t* outVertexSlots = nullptr) const;

        // ---- 决策 111 探针：④ 全索引单命令 ----
        // 默认关：关着就是 P6-3 的逐簇间接命令（每簇一条命令，8,066 条 ≈ 0.72 ms 的命令开销）。
        // 打开后改成「一条 vkCmdDrawIndexed 画全表」：顶点表按簇展开（每顶点带簇号），
        // 索引表换成全局下标，剔除结果由 VS 读 state[] 自己消化（不可见簇压成退化点）。
        void setCheapFragEnabled(bool on) { cheapFragEnabled_ = on; }
    bool cheapFragEnabled() const { return cheapFragEnabled_; }
    void setSingleCommandEnabled(bool on) { singleCommandEnabled_ = on; }
        bool singleCommandEnabled() const { return singleCommandEnabled_; }
        // 单命令模式要读 cluster_cull.comp 的 state[]：set 2 / binding 0 = uint state[stateCount]
        // （决策 117 把 set 0 让给全局描述符集，决策 119 把 set 1 让给材质贴图集）。
        // stateCount 必须 >= clusterCount()，否则 VS 会越界读。失败返回 false 并写 error。
        bool bindClusterState(VkBuffer stateBuffer, uint32_t stateCount, std::string& error);

        // P6-5：set 2 binding 3 指向 R32_UINT 可见性图（imageView 必须 VK_IMAGE_LAYOUT_GENERAL）。
        bool bindVisibilityView(VkImageView view, std::string& error);
        // 片元写可见性图的开关（push 第 31 个 float）；关着时片元不碰 binding 3。
        void setVisibilityWrite(bool on) { visibilityWrite_ = on; }
        bool visibilityWrite() const { return visibilityWrite_; }
        // 决策 120：资产 v2 的法线是物体空间 int8，VS 用这个矩阵（世界矩阵的逆转置）转成世界法线。
        void setNormalMatrix(const float matrix[16]);
        // 决策 128：上一帧的 projection * view * model，喂给 set 2 binding 1 的第二块矩阵，速度用。
        void setPreviousViewProjection(const float matrix[16]);
        // 单命令模式一条命令覆盖的索引数（= 全部簇的三角形 × 3）。
        uint32_t singleCommandIndexCount() const;
        // 一条命令画全表；state 里不可见的簇由 VS 退化掉。必须先 bindClusterState 成功。
        void recordSingle(VkCommandBuffer commandBuffer, const float viewProjection[16],
                          const float tint[4], VkDescriptorSet globalSet = VK_NULL_HANDLE,
                          VkDescriptorSet materialSet = VK_NULL_HANDLE, uint32_t materialId = 0u,
                          bool materialValid = false) const;
        // 决策 113/114：run 合并命令臂（缺省臂）—— 命令表与命令数都由 compute 写，
        // 索引缓冲直接用全表
        // （每条命令的 firstIndex 指向一段连续可见簇），所以一帧不搬索引。
        // 决策 113：每簇在展开索引表里的起点（uint32[clusterCount+1]，末项是哨兵）。
        VkBuffer indexBaseBuffer() const;
        void recordSingleRuns(VkCommandBuffer commandBuffer, const float viewProjection[16], const float tint[4],
                              VkBuffer commands, VkBuffer counts, uint32_t maxCommands,
                              VkDescriptorSet globalSet = VK_NULL_HANDLE, VkDescriptorSet materialSet = VK_NULL_HANDLE,
                    uint32_t materialId = 0u,
                              bool materialValid = false) const;
        // 独立自检：自己建无窗口设备，把 assetPath 指向的 clusters.idx 渲染到 256x256
        // 目标并读回，断言覆盖率与颜色。设备建不起来返回 false 并写清原因。
        static bool selfTest(const char* assetPath, std::string& report);

    private:
        bool singleCommandEnabled_ = false;
    bool cheapFragEnabled_ = false;
        bool visibilityWrite_ = false;
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };
} // namespace tiny::meshletrender