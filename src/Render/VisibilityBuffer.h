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
    // 32 位切成 12 位簇号 + 20 位三角形号。Teapot 21 簇 / sphere 168 簇都在 12 位内；
    // 单簇最多 124 个三角形，20 位绰绰有余。改这两个常量就等于换契约，必须发 SEAM REQUEST。
    constexpr uint32_t kTriangleBits = 20u;
    constexpr uint32_t kClusterBits = 12u;
    constexpr uint32_t kTriangleMask = (1u << kTriangleBits) - 1u;
    constexpr uint32_t kClusterMask = (1u << kClusterBits) - 1u;
    constexpr uint32_t kEmptyPixel = 0xFFFFFFFFu;

    inline uint32_t encode(uint32_t clusterId, uint32_t triangleId)
    {
        return ((clusterId & kClusterMask) << kTriangleBits) | (triangleId & kTriangleMask);
    }

    inline void decode(uint32_t value, uint32_t& clusterId, uint32_t& triangleId)
    {
        clusterId = (value >> kTriangleBits) & kClusterMask;
        triangleId = value & kTriangleMask;
    }

    inline bool isEmpty(uint32_t value) { return value == kEmptyPixel; }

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

    // 纯 CPU：把读回的 R32_UINT 像素解析成统计。越界簇只累加 unknownClusters，不报错
    //（那是渲染侧 bug，不是解析失败）；只有入参非法（nullptr / 计数为 0 / 计数超过
    // kClusterMask+1 的表）才返回 false 并写 error。
    bool resolvePixels(const uint32_t* pixels, uint32_t pixelCount, const VisibilityMaterialTable& materials,
                       VisibilityStats& stats, std::string& error);

    class VisibilityBuffer
    {
    public:
        VisibilityBuffer();
        ~VisibilityBuffer();
        VisibilityBuffer(const VisibilityBuffer&) = delete;
        VisibilityBuffer& operator=(const VisibilityBuffer&) = delete;

        // 建 R32_UINT 的 image + view（device local，带 TRANSFER_SRC 供读回）。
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