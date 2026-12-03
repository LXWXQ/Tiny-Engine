#pragma once

#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "Render/RenderResources.h"
#include "Render/TemporalUpscaler.h"
#include "Core/DescriptorManager.h"
#include "Core/FrameInFlight.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string>

// TAA（时域抗锯齿）。
//
// 每帧把当前 HDR 颜色与上一帧历史按重投影结果混合：
//   - 相机投影加 Halton(2,3) 亚像素抖动，让边缘在时域上采样到不同位置；
//   - 用 G-Buffer 世界位置 + 上一帧未抖动 VP 重投影到历史 UV；
//   - 邻域 3x3 颜色 AABB 钳制历史，世界半径不一致时直接拒斥。
//
// 输出有两份：taaOutput[frame] 供 Bloom/Present 静态采样，taaHistory[frameNumber&1]
// 作为下一帧的输入。历史图必须是 persistent（跨帧保留布局/内容）；输出图是
// 瞬时资源，但即使 TAA 关闭也要照常写，否则下游会读到没人写的图。
class TAAPass : public IRenderPass, public ITemporalUpscaler
{
public:
    TAAPass(Device& device, RenderGraph& graph, RenderResources& resources,
            VkDescriptorSetLayout globalSetLayout, DescriptorManager* descriptorManager);
    ~TAAPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    void resize(VkExtent2D extent) override;

    // ITemporalUpscaler：本轮唯一的实现。
    const char* upscalerName() const override { return "taa"; }
    bool isTemporal() const override { return true; }
    TemporalUpscalerInputs getInputs() const override;
    RenderGraph::TextureHandle getOutput(uint32_t frameInFlightIndex) const override
    {
        return resources.taaOutput[frameInFlightIndex];
    }

    // A/B 与回退：强制回到「上一帧矩阵 × 当前世界位置」的重投影。
    void setMatrixReprojection(bool enable) { matrixReprojection = enable; }
    // 把「速度图重投影」与「矩阵重投影」的差值统计进一个只读缓冲，每 30 帧打一行。
    void setVelocityProbe(bool enable) { velocityProbe = enable; }

    // 决策 136：把「速度图与矩阵重投影的差」直接画成颜色，用来定位是哪片几何写错了速度。
    void setVelocityDiffView(bool enable) { velocityDiffView = enable; }
    bool velocityDiffViewEnabled() const { return velocityDiffView; }
    // 决策 136 复核（三）：把速度附件按 texelFetch 原样画出来（r.debug.velocityRaw）。
    void setVelocityRawView(bool enable) { velocityRawView = enable; }
    bool velocityRawViewEnabled() const { return velocityRawView; }
    // P5-3 的回退：退回 3x3 全收的邻域（不做世界半径过滤、也不降权重）。
    void setClassicKernel(bool enable) { classicKernel = enable; }
    std::string getName() const override { return "TAA"; }

    // 在写 UBO 之前调用。返回本帧的抖动像素偏移（供 Application 抖相机投影）。
    // previousJitter 会在这里翻到上一帧，因此 addToGraph 能拿到正确的历史偏移。
    glm::vec2 prepareFrame(uint64_t frameNumber, VkExtent2D extent,
                           bool enabled, float jitterScale) override;

private:
    struct Push
    {
        glm::vec2 previousJitterUv;
        glm::vec2 texelSize;
        float historyWeight;
        float historyValid;
        // 位标记（与 taa.frag 的 pc.taaFlags 一一对应）：
        //   1 = 强制矩阵重投影（A/B 与回退）
        //   2 = 速度探针
        //   4 = 经典 3x3 邻域（P5-3 回退）
        uint32_t taaFlags;
        uint32_t padFlags;
    };
    static_assert(sizeof(Push) == 32, "TAA push constant must stay 32 bytes");

    void createDescriptorLayout();
    void createSampler();
    void createPipeline();
    void createProbeBuffer();
    void readProbe();
    void resetProbe();
    void updateDescriptors();
    static float halton(uint32_t index, uint32_t base);

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;
    DescriptorManager* descriptorManager;

    VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;

    // [frame * 2 + historyReadIndex]
    std::array<VkDescriptorSet, kFramesInFlight * 2> sets{};
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> pipeline;

    glm::vec2 currentJitterPixels{ 0.0f };
    glm::vec2 previousJitterPixels{ 0.0f };
    bool historyValid = false;
    bool resetHistory = false;
    bool matrixReprojection = false;
    bool velocityProbe = false;
    bool velocityDiffView = false;
    bool velocityRawView = false;
    bool classicKernel = false;

    // 探针缓冲：x = 参与统计的像素数，y = |velocity - matrixVelocity| > 0.5px 的像素数，
    // z = 差值之和（1/1000 像素），w = 差值最大值（1/1000 像素）；host 可见，每 30 帧清零。
    VkBuffer probeBuffer = VK_NULL_HANDLE;
    VkDeviceMemory probeMemory = VK_NULL_HANDLE;
    void* probeMapped = nullptr;
    VkDescriptorBufferInfo probeInfo{};

    bool lastEnabled = true;
    float lastJitterScale = 1.0f;
};
