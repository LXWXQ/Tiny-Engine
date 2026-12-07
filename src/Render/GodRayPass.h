#pragma once

#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "Render/RenderResources.h"
#include "Core/DescriptorManager.h"

#include <array>
#include <glm/glm.hpp>
#include <memory>

// A18：体积光 / 神光（屏幕空间径向采样）。
//
// 为什么是「深度驱动」而不是「光照结果驱动的体积 march」：
//   真正的体积光要在云/雾的体积里 march，代价是每像素几十次噪声采样，而且需要
//   一份参与介质的世界空间表示。这里用 G-Buffer 深度判定「某个采样点是不是天空」，
//   从太阳的屏幕位置向像素方向按衰减权重累加天空比例 —— 这正是 UE 的
//   Screen Space God Rays 的近似，开销是每像素 ≤32 次深度采样，且与场景复杂度无关。
//
// 放在 TAA 之后、SunFlare 之前：神光是「光的路径」，应该被日盘/光晕盖住，
// 而不是盖住它们。加色混合，alpha 保持原样（taaOutput 的 alpha 存世界半径）。
class GodRayPass : public IRenderPass
{
public:
    GodRayPass(Device& device, RenderGraph& graph, RenderResources& resources,
               VkDescriptorSetLayout globalSetLayout, DescriptorManager* descriptorManager);
    ~GodRayPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    void resize(VkExtent2D extent) override;
    std::string getName() const override { return "GodRay"; }

    // 必须与 shaders/godray.frag 的 push_constant 逐字节对应。
    struct PushConstants
    {
        glm::vec4 sunUVParams; // xy=太阳的屏幕 UV z=aspect w=太阳是否在相机前方(0/1)
        glm::vec4 params0;     // x=intensity y=density z=decay w=weight
        glm::vec4 params1;     // x=threshold y=sampleCount z=maxDistance w=unused
        glm::vec4 color;       // rgb=色调 a=unused
    };

    bool isActive() const { return active; }

private:
    void createDescriptorLayout();
    void createSampler();
    void createPipeline();
    void updateDescriptor(uint32_t frame);

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;
    VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
    DescriptorManager* descriptorManager = nullptr;

    VkSampler depthSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> pipeline;
    std::array<VkDescriptorSet, kFramesInFlight> sets{};

    bool active = false;
    bool loggedDisabled = false;
    bool loggedFirstDraw = false;
};
