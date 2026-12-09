#pragma once
#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "Render/RenderResources.h"
#include "Core/FrameInFlight.h"

#include <array>
#include <memory>
#include <string>

// A21：屏幕空间间接光（SSGI）。
//
// 在 SSAO 之后、Lighting 之前跑一遍：拿到每个像素周围的「有颜色的间接光」，
// 输出一张半分辨率的颜色图，lighting.frag 把它乘到环境项上（`ambient *= mix(1, tint, strength)`）。
//
// 为什么复用一个半分辨率目标而不是全分辨率：间接光是低频信号，半分辨率 + 线性采样
// 上采样在视觉上没有可见差异，成本却只有四分之一（实测见决策 188）。
class SsgiPass : public IRenderPass
{
public:
    SsgiPass(Device& device, RenderGraph& graph, RenderResources& resources,
             VkDescriptorSetLayout globalLayout);
    ~SsgiPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    void resize(VkExtent2D extent) override;
    std::string getName() const override { return "SSGI"; }

    VkSampler   getOutputSampler() const { return outputSampler; }
    VkImageView getOutputImageView(uint32_t frameInFlightIndex) const;

private:
    void createPipeline();

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;
    VkDescriptorSetLayout globalSetLayout;

    VkSampler outputSampler = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> ssgiPipeline;
};
