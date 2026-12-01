#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include <vulkan/vulkan.h>

// P6-5（S-M6 于 2026-12-01 冻结）：可见性缓冲。一个 R32_UINT 像素存一个
// (clusterId, triangleId)，材质经 cluster -> material 表解析。GPU 写入门与 CPU 解析
// 都由 W-1 在 src/Render/VisibilityBuffer.cpp 与 shaders/meshlet_visibility.comp 里补；
// 本接缝只冻结编码、描述、统计与类接口。默认没有任何 pass 引用它，行为不变。
namespace tiny::visbuf
{
    // 32 位切成 15 位簇号 + 16 位三角形号，最高位是「已写入」标记（决策 101）。
    // 15 位 = 32,768 个簇：P6-4 的 200 万三角形约 21.5k 簇，留 1.5 倍余量（旧的 12 位只有
    // 4096，连 API 都进不去）。16 位给簇内三角形号，单簇最多 124 个，远够。
    // 空像素是 0，不再是 0xFFFFFFFF —— 用最高位当 present 标记后，「最大合法对」永远
    // 撞不到空哨兵，W-1 报的 S-1 别名问题从根上消失。
    // 改这些常量等于换契约，必须发 SEAM REQUEST。
    constexpr uint32_t kClusterBits = 15u;
    constexpr uint32_t kTriangleBits = 16u;
    constexpr uint32_t kPresentBit = 1u << 31u;
    constexpr uint32_t kTriangleMask = (1u << kTriangleBits) - 1u;
    constexpr uint32_t kClusterMask = (1u << kClusterBits) - 1u;
    constexpr uint32_t kMaxClusterTriangleId = 124u;  // 与 Meshlet.h 的 kMaxClusterTriangles 同源
    constexpr uint32_t kEmptyPixel = 0u;

    inline uint32_t encode(uint32_t clusterId, uint32_t triangleId)
    {
        return kPresentBit | ((clusterId & kClusterMask) << kTriangleBits) | (triangleId & kTriangleMask);
    }

    inline void decode(uint32_t value, uint32_t& clusterId, uint32_t& triangleId)
    {
        clusterId = (value >> kTriangleBits) & kClusterMask;
        triangleId = value & kTriangleMask;
    }

    inline bool isEmpty(uint32_t value) { return (value & kPresentBit) == 0u; }

    // 合法域检查：簇号在 15 位内，且三角形号是**簇内局部索引**（0..124）。
    // 染色侧写进来的 record.y 必须是局部索引，不是全局三角形 ID（决策 101）。
    inline bool isLegalPair(uint32_t clusterId, uint32_t triangleId)
    {
        return clusterId <= kClusterMask && triangleId <= kMaxClusterTriangleId;
    }

    struct VisibilityBufferDesc
    {
        uint32_t width = 0;
        uint32_t height = 0;
    };

    // 簇号 -> 材质号。表由调用方持有，生命周期必须覆盖 resolvePixels 调用。
    struct VisibilityMaterialTable
    {
        const uint32_t* clusterMaterials = nullptr;
        uint32_t clusterCount = 0;
        // 为 true 时任何越界簇号都让 resolvePixels 失败（装配与自检用严格模式）。
        bool requireKnownClusters = false;
    };

    struct VisibilityStats
    {
        uint32_t pixels = 0;
        uint32_t written = 0;
        uint32_t empty = 0;
        uint32_t uniqueClusters = 0;
        uint32_t uniqueTriangles = 0;
        uint32_t unknownClusters = 0;  // 簇号 >= clusterCount 的像素数
    };

    // 纯 CPU：把读回的 R32_UINT 像素解析成统计。默认越界簇只累加 unknownClusters 不报错；
    // 置了 materials.requireKnownClusters 则越界簇直接失败。uniqueTriangles 只统计已登记簇。
    // 入参非法（nullptr / 计数为 0 / 表超 15 位）也返回 false 并写 error。
    bool resolvePixels(const uint32_t* pixels, uint32_t pixelCount, const VisibilityMaterialTable& materials,
                       VisibilityStats& stats, std::string& error);

    class VisibilityBuffer
    {
    public:
        VisibilityBuffer();
        ~VisibilityBuffer();
        VisibilityBuffer(const VisibilityBuffer&) = delete;
        VisibilityBuffer& operator=(const VisibilityBuffer&) = delete;

        // 建 R32_UINT 的 image + view（device local，usage = COLOR_ATTACHMENT | STORAGE | TRANSFER_SRC：染色 pass 可当附件写也可当存储写，读回靠 TRANSFER_SRC）。
        // 任何一步失败都回到未初始化状态并返回 false。
        bool init(VkDevice device, VkPhysicalDevice physicalDevice, const VisibilityBufferDesc& desc);
        void shutdown();
        bool ready() const;
        VkImage image() const;
        VkImageView view() const;
        VkFormat format() const;
        VisibilityBufferDesc desc() const;

        // 把 image 读回 pixels（容量必须 >= width*height），随后调用 resolvePixels。
        // 失败时 pixels 内容未定义，stats 保持入参值不动。
        bool readback(VkDevice device, VkCommandPool commandPool, VkQueue queue, uint32_t* pixels,
                      const VisibilityMaterialTable& materials, VisibilityStats& stats, std::string& error);

        // 独立 GPU 往返自检：自己建实例与设备、写一小张可见性表、读回、与 CPU 期望逐像素比对。
        // 与 --meshlet-cull-selftest 同一套路：设备建得起来就必须真跑，不许静默跳过。
        bool selfTest(std::string& report);

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };
}
