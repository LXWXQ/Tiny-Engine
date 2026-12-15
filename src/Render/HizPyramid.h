#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

#include "Core/FrameInFlight.h"
#include "RHI/Device.h"

class ComputePipeline;

namespace tiny::hzb
{
    // P6-3 复辟（2A）：Hi-Z 最大深度金字塔的生产者。
    //
    // 消费者是 shaders/cluster_cull.comp 的 hzbCullsCluster()，它把 hzb[] 读成一整段
    // 连续的 float 数组。布局必须和那边的 hzbLevelWidth/Height/Offset/Count 完全一致：
    //   level 0      width x height（NDC 深度，Vulkan [0,1]，近 0 远 1）
    //   level k+1    max(1, w/2) x max(1, h/2)，逐级 2x2 取最大值，最多 kMaxLevels 级
    //   level k 的起点 = 前面所有级纹素数之和
    // 生产与消费共用一套尺寸公式，否则 rect 会取到别的级的纹素。
    //
    // 语义是「这一帧结束时，深度附件里已经画完的东西」：所以生产放在 Geometry 之后，
    // 消费放在下一帧的簇剔除里（同相机、连续帧、同尺寸才允许用，见 usableFor）。
    class HizPyramid
    {
    public:
        static constexpr uint32_t kMaxLevels = 16u;

        struct Layout
        {
            uint32_t levels = 0;
            std::array<uint32_t, kMaxLevels> widths{};
            std::array<uint32_t, kMaxLevels> heights{};
            std::array<uint32_t, kMaxLevels> offsets{};
            uint32_t floatCount = 0;   // 整段 hzb[] 的 float 个数
        };

        // 与 shaders/cluster_cull.comp 的 hzbLevelWidth/Height/Offset/Count 同构。
        static Layout makeLayout(uint32_t width, uint32_t height);
        // CPU 参考生产：与 shaders/hiz_build.comp 同构，供 selfTest 逐位对账。
        static std::vector<float> buildReference(const std::vector<float>& depth, uint32_t width, uint32_t height);

        HizPyramid();
        ~HizPyramid();

        HizPyramid(const HizPyramid&) = delete;
        HizPyramid& operator=(const HizPyramid&) = delete;

        // 建缓冲 + 管线段（compute，set 0：binding 0 = sampler2D，binding 1 = hzb[]）。
        void init(Device& device, VkExtent2D extent);
        void shutdown();
        // 尺寸变了就重建缓冲并作废历史（下一帧的生产会整段重写）。
        void resize(VkExtent2D extent);

        bool ready() const { return device != nullptr && hzbBuffer != VK_NULL_HANDLE && pipeline != nullptr; }
        VkExtent2D extent() const { return hzbExtent; }
        VkBuffer buffer() const { return hzbBuffer; }
        const Layout& layout() const { return levels; }

        // 上一帧生产出来的那份能不能直接给当前帧用：帧号必须连续（消费紧随其后）、
        // 尺寸一致、相机的 projection * view 完全一致 —— HZB 是在屏幕空间里切 rect 的，
        // 相机一动，上一帧的纹素就不再对应当前屏的遮挡关系。
        bool usableFor(const glm::mat4& projectionView, uint64_t frameNumber,
                       uint32_t width, uint32_t height) const;

        // 记录一次生产：level 0 从深度附件取，之后每级从上一级降采样（级间带屏障）。
        // 调用方负责让深度图处于 SHADER_READ_ONLY_OPTIMAL（渲染图 pass.read 会做）。
        void recordBuild(VkCommandBuffer cmd, VkImageView depthView, uint32_t frameSlot,
                         const glm::mat4& projectionView, uint64_t frameNumber);

        // 消费前：上一帧的写 -> 这一帧的读（compute 写 -> compute 读）。
        void recordConsumerReadBarrier(VkCommandBuffer cmd) const;

        // 纯 CPU 自检（级数/偏移/参考金字塔/矩形查询/退化输入）。
        // 真设备对账另走 verifyGpuReadback：拿跑过的引擎设备读回 hzb[] 逐位比对。
        static bool selfTest(std::string& report);

        // P6-3 复辟（2A）的真设备对账：把 GPU 写出的 hzb[] 读回 CPU，用读回的第 0 级重算参考
        // 金字塔，逐位比对整段（级宽高 / offset / 2x2 取最大 / 级间屏障顺序，任何一处漂移都会
        // 在这里露出 mismatch 或 baseMax == 0）。自建一次性命令缓冲并等 idle，只在自检里调。
        bool verifyGpuReadback(std::string& report) const;

    private:
        void createResources();
        void destroyResources();

        Device* device = nullptr;
        VkExtent2D hzbExtent{};
        Layout levels{};

        VkBuffer hzbBuffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        std::array<VkDescriptorSet, kFramesInFlight> sets{};
        std::unique_ptr<ComputePipeline> pipeline;

        // 上一次生产的相机与帧号（usableFor 的判据）。
        glm::mat4 lastProjectionView{ 1.0f };
        uint64_t lastFrameNumber = ~0ull;
        bool historyValid = false;
    };
}