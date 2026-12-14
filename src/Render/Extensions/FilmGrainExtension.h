#pragma once

#include "Render/ViewExtension.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "Core/FrameInFlight.h"

struct RenderResources;

#include <array>
#include <memory>

namespace tiny::viewext
{

// ===========================================================================
// P8-3 第二步的验收特性：胶片颗粒（决策 148）
//
// 这个扩展存在的意义是**证明扩展点真好用**，所以它一套完整的活都自己干：
//   - 自己在 RenderGraph 里建两张（每 frame slot 一张）HDR 目标；
//   - 自己建采样器、描述符集、管线布局与图形管线（复用 fullscreen.vert.spv）；
//   - 在 `BeforePresent` 订阅里插一段 Pass：读 taaOutput、写自己的目标；
//   - 把自己写出的目标登记到 `PresentSourceOverride`，让 Present 采样它。
//
// 除了「登记扩展」那一行，它不需要改 `Application.cpp` / `PresentPass.cpp` 以外的地方；
// 而 Present 那一侧是**一次性的置换点**（P8-3 第二步一次性付出），之后任何后处理扩展
// 都是「一个 .cpp + 一个 .frag」。
// ===========================================================================
class FilmGrainExtension final : public IViewExtension
{
public:
    FilmGrainExtension(Device& device, RenderGraph& graph, RenderResources& resources);
    ~FilmGrainExtension() override;

    FilmGrainExtension(const FilmGrainExtension&) = delete;
    FilmGrainExtension& operator=(const FilmGrainExtension&) = delete;

    // 把 BeforePresent 订阅挂到注册表（由 Application 在扩展创建后调用）。
    void init(ExtensionRegistry& registry);
    // 设备销毁前放掉采样器 / 描述符池 / 管线布局 / 管线本体（决策 210）。
    void shutdown() override;

    const char* name() const override { return "film-grain"; }

    // 扩展点里唯一能拿到视口尺寸的地方，顺手记下来给建 RT 用。
    void setupView(ViewInfo& view) override;

    // 自检：不碰 Vulkan，只验证「参数从注册表来、强度被夹住」这套逻辑。
    bool parameters(std::string& report) const;

private:
    void insertPass(RenderGraph& graph, RenderGraphBlackboard& blackboard);
    void createResources(VkExtent2D viewport);
    void destroyResources();

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;

    VkExtent2D viewportExtent{ 0, 0 };   // setupView 报上来的当前视口
    VkExtent2D createdExtent{ 0, 0 };    // 实际建资源时用的尺寸（变了就重建）
    bool created = false;

    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kFramesInFlight> sets{};
    std::array<RenderGraph::TextureHandle, kFramesInFlight> targets{};
    std::unique_ptr<Pipeline> pipeline;
};

} // namespace tiny::viewext
