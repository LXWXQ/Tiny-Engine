#pragma once
#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "RHI/Swapchain.h"
#include "Render/RenderResources.h"
#include "Core/DescriptorManager.h"
#include "Core/ImGuiSystem.h"
#include <memory>
#include <array>
#include <glm/glm.hpp>
#include "Core/FrameInFlight.h"
#include "Render/ViewExtension.h"

// Final post-processing pass:
// HDR scene + Bloom -> camera motion blur -> exposure -> ACES -> gamma ->
// swapchain. ImGui is drawn after the scene so UI never gets blurred.
class PresentPass : public IRenderPass
{
public:
    PresentPass(Device& device, Swapchain& swapchain, RenderGraph& graph,
                RenderResources& resources, DescriptorManager* descMgr,
                VkDescriptorSetLayout globalSetLayout);
    ~PresentPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    void resize(VkExtent2D extent) override;
    std::string getName() const override { return "Present"; }

    void setImGuiSystem(ImGuiSystem* imgui) { imguiSystem = imgui; }

    // TD-09：输出目标由 RenderResources::editorViewportEnabled 决定，
    // 不再单独存一个 handle —— 视口纹理是**按 frame slot 各一张**的，
    // 存单个 handle 必然会在两帧在飞时写错槽位（渲染图的语义校验会当场报出来）。
    // 离屏模式下 ImGui 由 UiCompositePass 绘制，这里必须关掉，
    // 否则同一帧会有两份 ImGui 绘制列表提交到不同的渲染目标上。
    void setRenderImGui(bool value) { renderImGui = value; }
    // P5-4 的回退开关：强制用「上一帧矩阵」重投影，忽略速度图（A/B 与回退）。
    void setMotionBlurMatrix(bool enable) { motionBlurMatrix = enable; }
    // A19：画面宽高比（resize 时更新），用来把扭曲圆心校正成正圆。
    float aspectRatio = 16.0f / 9.0f;
    VkExtent2D lastExtent{};   // A17：景深 maxCoc 要从像素换算成 uv

private:
    struct PresentPush
    {
        float exposure;
        float bloomIntensity;
        float bloomEnabled;
        float motionBlurEnabled;
        float motionBlurStrength;
        float motionBlurMaxRadius;
        float motionBlurFrame;
        float motionBlurMatrix; // P5-4 回退：> 0.5 时退回全屏相机速度
        // A3：画面分级（色调映射 / 白平衡 / 饱和度 / 对比度 / gamma）。
        float tonemapMode;  // 0=ACES 1=AgX 2=Reinhard 3=Linear
        float saturation;
        float contrast;
        float gamma;
        float whiteBalance; // > 0.5 时按白平衡色温/色调偏色
        float whiteTemp;    // 色温（开尔文）
        float whiteTint;    // 绿-洋红偏色
        float debugView;    // B1：> 0.5 时改成输出调试通道（1=深度）
        // A22：水下与焦散。全部在这里算，不动 Lighting 的 push（那边正好 64 B）。
        float underwater;      // > 0.5 时做整帧水下偏青 + 折射扰动 + 焦散
        float waterLevel;      // 世界 y 的水面高度
        float waterBendScale;  // 屏幕扰动幅度（0 = 不扰动）
        float waterCaustic;    // 焦散强度（0 = 关）
        float waterTime;       // 秒；只用来让焦散条纹流动
        float waterCausticScale; // 焦散条纹密度（纹素/世界单映射后的屏幕尺度）
        // A19：屏幕扭曲（热浪 / 冲击波 / 水下折射）。整帧径向偏移，参数每帧从 CVar 来。
        float distortEnabled;   // > 0.5 时启用
        float distortCenterX;   // 归一化 uv 的圆心
        float distortCenterY;
        float distortRadius;    // 归一化半径（按较短边；shader 里用 aspect 校正成正圆）
        float distortStrength;  // 峰值屏幕位移（uv 单位）
        float distortFalloff;   // 边缘软化 0..0.99
        float distortAspect;    // 宽/高，用来把圆心校正成正圆
        // A17（决策 183）：景深。dofCocScale <= 0 表示关闭。
        float dofFocus;         // 对焦距离（米，沿世界空间到相机的距离）
        float dofCocScale;      // 孔径系数：同一深度差下的弥散圆倍率
        float dofMaxCoc;        // 最大弥散圆半径（uv 单位，0.011 ≈ 12 px@1080p）
    };
    static_assert(sizeof(PresentPush) == 128,
        "PresentPush must match present.frag/present_no_bloom.frag");

    // A6：镜头效果（暗角 / 色差 / 脏镜头）。Push 已经占满 128 B 的 Vulkan 保底上限，
    // 所以这组参数走一个独立的 32 B UBO（set 1 binding 8，两套布局共用同一个绑定号）。
    struct LensUbo
    {
        glm::vec4 params0; // x=暗角强度 y=色差 z=脏镜头 w=暗角起始半径（按角归一）
        glm::vec4 params1; // x=脏镜头噪声尺度 y=水下折射强度(TD#38) z=水面波振幅(米,TD#38)
                           // 这两个水下参数没有独立槽位：Push 已占满 128 B，只能挂在这里
    };
    static_assert(sizeof(LensUbo) == 32, "LensUbo 必须与 present*.frag 的块一致");

    void createDescriptorLayout();
    void createPipeline();
    // P8-3 第二步：colorView 非空时用它替换 resources.taaOutput[frame]（扩展置换 Present 输入）。
    void updateBloomDescriptor(uint32_t frame, VkImageView colorView = VK_NULL_HANDLE);
    void updateNoBloomDescriptor(uint32_t frame, VkImageView colorView = VK_NULL_HANDLE);
    void createLensBuffers();
    void updateLensParams(uint32_t frame, const EngineSettings& settings);

    Device& device;
    Swapchain& swapchain;
    RenderGraph& renderGraph;
    RenderResources& resources;
    DescriptorManager* descriptorManager;

    VkSampler sampler = VK_NULL_HANDLE;
    VkSampler positionSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout noBloomSetLayout = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kFramesInFlight> sets{};
    std::array<VkDescriptorSet, kFramesInFlight> noBloomSets{};
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout noBloomPipelineLayout = VK_NULL_HANDLE;
    VkFormat pipelineSwapchainFormat = VK_FORMAT_UNDEFINED;
    std::unique_ptr<Pipeline> pipeline;
    std::unique_ptr<Pipeline> noBloomPipeline;

    ImGuiSystem* imguiSystem = nullptr;

    // 编辑器模式下 ImGui 由 UiCompositePass 绘制。
    bool renderImGui = true;
    bool motionBlurMatrix = false;
    // A22：焦散条纹的相位。按帧累加固定步长而不是读时钟，
    // 这样同一份场景在 --selftest 下截出来的图是确定的。
    float waterTime = 0.0f;

    // 每个 frame slot 上一次写进描述符的颜色视图；置换开关切换时靠它决定要不要重写。
    std::array<VkImageView, kFramesInFlight> boundColorViews{};

    // A6：每个 frame slot 一份镜头参数 UBO（持久映射，每帧覆盖写）。
    std::array<VkBuffer, kFramesInFlight> lensBuffers{};
    std::array<VmaAllocation, kFramesInFlight> lensAllocations{};
    std::array<void*, kFramesInFlight> lensMapped{};
};
