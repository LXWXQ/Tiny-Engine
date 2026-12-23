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

// F6-06：太阳的镜头光晕。决策 232 起整套照 UE 的代码走：
//   Renderer/Private/PostProcess/PostProcessLensFlares.cpp   AddLensFlaresPass
//   Shaders/Private/PostProcessLensFlares.usf               LensFlareBlurVS/PS + LensFlareCompositePS
//   Shaders/Private/PostProcessCommon.ush                   DiscMask
//
// UE 把「太阳」拆成三处，这里照同一条链路实现：
//   1. 日盘：lighting.frag 天空分支里的 AtmoLightDiskLuminance（= UE GetLightDiskLuminance），
//      亮度 = 到太阳的透过率 * 太阳强度 / 太阳立体角，盘内软边（SoftEdge）。
//   2. 辉光：BloomPass 从日盘高光里长出来，和 UE 一样由 Bloom 吃日盘。
//   3. 镜头光晕：就是本 pass。把 hdrScene 里亮度超过 Threshold 的像素各撒一个散景斑
//      （UE 的 LensFlareBlurVS 是逐源像素画 KernelSize 的四边形，本引擎改成 gather 等价写法），
//      最后整张乘 ScreenborderMask = DiscMask(ScreenPos) * DiscMask(ScreenPos * 0.8)。
//
// 为什么放在 TAA 之后、Bloom 之前：
//   TAA 的重投影历史会让快速摇镜时的亮斑拖影；放在它之后就没有历史混合。
//   而 Bloom 必须吃到镜头光晕，否则光晕是一个硬边亮斑。
//
// 已知边界：
//   * 云不写深度（TD-35），但云在 CloudPass 里已经合成进 hdrScene，
//     所以日盘被云挡住、光晕随之变暗都是自动的，不再需要单独查云影图。
//   * 日盘在 lighting.frag 里，也就是在 TAA 之前：快速摇镜时 TAA 会给日盘留一点残影，
//     UE 的日盘同样在 TAA 之前（天空在 BasePass 之前），属于一致的取舍。
// 深度遮挡（用户反馈：金色光晕糊到枪身上）：读 G-Buffer 深度（set 1 / binding 1），
// 判据 = depth >= 1 - 1e-6 才是天空 —— 天空层之外写入了深度的几何体（枪械、手臂、地形、建筑、植被）
// 一律不接受散景，镜头光晕处在最低层。
class SunFlarePass : public IRenderPass
{
public:
    SunFlarePass(Device& device, RenderGraph& graph, RenderResources& resources,
                 VkDescriptorSetLayout globalSetLayout, DescriptorManager* descriptorManager);
    ~SunFlarePass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    // hdrScene 在 resize 时重建，描述符必须跟着换（td03 教训）。
    void resize(VkExtent2D extent) override;
    std::string getName() const override { return "SunFlare"; }

    // 必须与 shaders/sunflare.frag 的 push_constant 逐字节对应。
    struct PushConstants
    {
        glm::vec4 flareColor;   // rgb = LensFlareTint  a = LensFlareIntensity
        glm::vec4 params;       // x = KernelSize(px) y = Threshold z/w 保留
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

    // hdrScene 是 HDR 场景色，双线性 + clamp：散景斑要做亚像素位移，最近邻会抖。
    VkSampler sourceSampler = VK_NULL_HANDLE;
    // 深度采样器（NEAREST/NEAREST/NEAREST + clamp）：只读 resources.gbDepth 判「该像素是不是天空」（与 GodRayPass 同口径）
    VkSampler depthSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> pipeline;
    std::array<VkDescriptorSet, kFramesInFlight> sets{};

    bool active = false;
    bool loggedDisabled = false;
    bool loggedFirstDraw = false;
};
