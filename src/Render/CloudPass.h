#pragma once

#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "RHI/Texture3D.h"
#include "Render/RenderResources.h"
#include "Core/DescriptorManager.h"

#include <array>
#include <glm/glm.hpp>
#include <memory>

// F6-05：体积云。
//
// 全屏光线步进一层位于 [baseHeight, baseHeight + thickness] 的云层。每条射线
// 先读 G-Buffer 的世界坐标，把步进区间截到最近的不透明表面之前，因此云会被
// 地形/建筑正确遮挡，也不会在近处物体后面被“补画”出一层雾。
//
// 输出是预乘 alpha 的云颜色，直接混合到已经完成光照的 HDR 图上：
//   outColor = cloudColor * alpha, outAlpha = 1 - transmittance
// 混合方程是 src * 1 + dst * (1 - alpha)；alpha 通道的 src 因子为 0、dst 因子为 1，
// 因此 HDR 原有的 alpha 保持不变。
//
// 为什么放在 Lighting 之后、Reflection/SSR/Glass/Water 之前：
//   云属于“大气/远景”，要参与后续所有透明通道（水/玻璃/SSR）读取的 HDR；
//   而它自身不需要进入 G-Buffer，也不能被 SSAO/阴影当作几何。
//   平面反射有独立的第二遍 Lighting，不包含云 —— 这是已知边界（见 known-limits）。
class CloudPass : public IRenderPass
{
public:
    CloudPass(Device& device, RenderGraph& graph, RenderResources& resources,
              VkDescriptorSetLayout globalSetLayout, DescriptorManager* descriptorManager,
              VkCommandPool commandPool);
    ~CloudPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    // G-Buffer / HDR 的 image view 在 resize 时会重建，描述符必须跟着换，否则
    // 下一帧仍采样已销毁的旧 view（td03 的 swapchain/render-scale 路径会崩溃）。
    void resize(VkExtent2D extent) override;
    std::string getName() const override { return "Cloud"; }

    // 必须与 shaders/cloud.frag 的 push_constant 逐字节对应。
    struct PushConstants
    {
        glm::mat4 inverseProjectionView;
        glm::vec4 params0;   // x=coverage y=density z=baseHeight w=thickness
        glm::vec4 params1;   // x=windSpeed y=absorption z=steps w=lightSteps
        glm::vec4 params2;   // x=time y=maxDistance z=ambient w=enabled
        glm::vec4 color;     // rgb=云/环境散射色调 a=unused
    };

    // A27：云影覆盖度图的 push 常量，必须与 shaders/cloudshadow.frag 逐字节对应。
    // 与云本体的 PushConstants 分开，因为两个 pass 的语义完全不同（一个是屏幕空间步进，
    // 一个是俯视积分），共用一个结构只会让两边都不敢改。
    struct ShadowPushConstants
    {
        glm::vec4 params0;   // x=coverage y=density z=baseHeight w=thickness
        glm::vec4 params1;   // x=windSpeed y=extinction z=steps w=worldSize
        glm::vec4 params2;   // x=timeSeconds y=centerX z=centerZ w=snap（保留）
    };

    // 云影只有在「云开着 + 云影开着 + 强度非零 + 层厚/密度有效」时才有意义。
    // LightingPass 用它决定要不要 read 这张图 —— 两边必须是同一个谓词，
    // 否则渲染图会报「读了没人写」或者白读一张过期图。
    static bool ShadowActive(const struct EngineSettings& settings);

    // A27：强度/消光/吸附的 CVar 覆盖（-1 = 用场景或配置文件里的值）。
    // 三个都放在这里而不是各 Pass 自己读，是因为 Lighting 和云影 Pass 必须拿到同一个数，
    // 否则两边对不上时阴影会整体错位或整片消失。
    static float ShadowStrength(const struct EngineSettings& settings);
    static float ShadowExtinction(const struct EngineSettings& settings);
    static bool  ShadowSnap();

    // A27/TD-35：云影图的世界空间映射。CloudShadowPass 写图、lighting.frag 采样、
    // godray/sunflare 做云遮挡都要用同一份 center/worldSize/layerY —— 三处各算一遍，
    // 任何一处改了吸附或世界尺寸，云影就会整体错位（A27 第一版就是这样：Lighting 漏了
    // 纹素吸附，相机一动影子就滑了半格）。
    struct ShadowMapping
    {
        glm::vec2 center{ 0.0f, 0.0f }; // 世界 XZ，已按 ShadowSnap() 吸到整数纹素
        float worldSize = 0.0f;         // 覆盖的正方形边长（米）
        float layerY = 0.0f;            // 云层中线高度（米），沿太阳方向投影用
        float strength = 0.0f;          // 已乘上 r.cloud.shadow.occlusion 的最终强度
    };
    static ShadowMapping ShadowMappingOf(const struct EngineSettings& settings, const glm::mat4& viewMatrix);

    // A27: 把「写云影覆盖度图」注册进渲染图。由 CloudShadowPass 调用 —— 它注册在
    // Lighting 之前，而云本体的合成留在 Lighting 之后（见 CloudShadowPass 的注释）。
    void addShadowToGraph(RenderGraph& graph, FrameInfo& frameInfo);

    bool isActive() const { return active; }

private:
    void createNoiseTexture();
    void createDescriptorLayout();
    void createSampler();
    void createPipeline();
    void createShadowPipeline();
    void updateDescriptor(uint32_t frame);

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;
    VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
    DescriptorManager* descriptorManager = nullptr;
    VkCommandPool commandPool = VK_NULL_HANDLE;

    std::unique_ptr<Texture3D> noiseTexture;
    VkSampler positionSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> pipeline;
    // A27：云影覆盖度图的管线。与云本体共用 pipelineLayout（同 set0/set1），只是换了片元着色器。
    std::unique_ptr<Pipeline> shadowPipeline;
    std::array<VkDescriptorSet, kFramesInFlight> sets{};

    float timeSeconds = 0.0f;
    bool active = false;
    bool loggedDisabled = false;
    bool loggedFirstDraw = false;
};

// A27：云影覆盖度图的独立 Pass。
// 渲染图是**严格线性顺序**（docs/10-architecture/rendergraph.md 第 1 节：Pass 按 addGraphicsPass
// 的调用次序执行，不重排、不自动剔除），所以「写云影图」必须注册在 Lighting 之前；而云的合成写的
// 是最终颜色，必须留在 Lighting 之后 —— 顺序颠倒，Lighting 会把云整个覆盖掉（A27 第一版如此）。
// 一件事拆成两个 Pass 对象，共享 CloudPass 的管线与 set1 描述符集：CloudPass 由 Application 用
// unique_ptr 持有，地址在运行期不变，所以这里存裸引用是安全的。
class CloudShadowPass : public IRenderPass
{
public:
    explicit CloudShadowPass(CloudPass& owner)
        : owner(owner)
    {
    }

    void init() override {}
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override
    {
        owner.addShadowToGraph(graph, frameInfo);
    }
    std::string getName() const override { return "CloudShadow"; }

private:
    CloudPass& owner;
};
