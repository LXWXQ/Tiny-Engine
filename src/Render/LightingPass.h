#pragma once
#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/GBuffer.h"
#include "RHI/Swapchain.h"
#include "RHI/RenderGraph.h"
#include "Render/RenderResources.h"
#include "Render/LightingSystem.h"
#include <array>
#include <memory>

// 光照合成通道：全屏三角形，采样 G-Buffer + SSAO + IBL，输出到线性 HDR 中间目标。
//
// D-1(b)：不再持有 RenderPass / Framebuffer；交换链图像被导入渲染图。
// D-2   ：输出从交换链改成 R16G16B16A16_SFLOAT 的 HDR 图，
//         tonemap / gamma / ImGui 全部移交 PresentPass。
//         这里同时承担「导入交换链图像」的职责（在其他 Pass 之前 init）。
class LightingPass : public IRenderPass
{
public:
    LightingPass(Device& device, GBuffer& gBuffer, Swapchain& swapchain,
                 RenderGraph& graph, RenderResources& resources,
                 VkDescriptorSetLayout globalLayout);
    ~LightingPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    void resize(VkExtent2D extent) override;

    // A21：SSGI 的输出采样器由 Application 在开始录制前接进来（Pass 之间不直接互相持有）。
    void setIndirectSampler(VkSampler sampler) { indirectSampler = sampler; }

    // B18：探头立方体（set 1 binding 5）。没捕获过探头时绑 irradiance 占位、参数 w = 0。
    void setProbeCube(VkImageView view, VkSampler sampler, const glm::vec4& params)
    {
        probeCubeView = view;
        probeCubeSampler = sampler;
        probeParams = params;
    }

    std::string getName() const override { return "Lighting"; }

private:
    Device& vulkanDevice;
    GBuffer& gBuffer;
    Swapchain& vulkanSwapchain;
    RenderGraph& renderGraph;
    RenderResources& resources;
    VkDescriptorSetLayout globalSetLayout;

    // P7-2（决策 162）：天光可见度体积的独立描述符集（set 1）。
    // 自己持有 layout / pool / 每帧一份 set，不碰全局描述符集 —— 那个集合被二十多个
    // shader 共用，动它等于给所有 Pass 增加回归面。
    VkDescriptorSetLayout skySetLayout = VK_NULL_HANDLE;
    VkDescriptorPool skyPool = VK_NULL_HANDLE;

    // A7：贴花数据走 set 1 binding 3 的 UBO（照明着色器里做盒投影）。
    // 放这个照明专用集合里，理由同 P7-2/A21/A27：全局集合被二十多个 shader 共用。
    static constexpr uint32_t kMaxDecals = 8;
    VkBuffer decalBuffer = VK_NULL_HANDLE;
    VkDeviceMemory decalMemory = VK_NULL_HANDLE;
    void* decalMapped = nullptr;
    std::array<VkDescriptorSet, kFramesInFlight> skySets{};

    // A27：云影覆盖度图的采样器。图本身由 CloudShadowPass 写，这里只负责「谁来采」——
    // 线性过滤 + clamp，云影边缘本来就要柔，nearest 会在移动时一格一格跳。
    VkSampler cloudShadowSampler = VK_NULL_HANDLE;
    VkSampler indirectSampler = VK_NULL_HANDLE;   // A21：SSGI 图采样器

    // B18：探头立方体（set 1 binding 5）。没捕获过探头时绑 irradiance 那张立方体占位，
    // 参数 w <= 0 让着色器整段跳过 —— 不这么做就要给 binding 5 写空句柄触发 02998。
    VkImageView probeCubeView = VK_NULL_HANDLE;
    VkSampler probeCubeSampler = VK_NULL_HANDLE;
    VkSampler probeCubeFallbackSampler = VK_NULL_HANDLE;
    glm::vec4 probeParams{ 0.0f };

    // A27：体积缺席时给 set 1 binding 0 一个合法句柄（16 字节占位 SSBO）。
    // 直接写 VK_NULL_HANDLE 会让 vkUpdateDescriptorSets 触发
    // VUID-VkDescriptorBufferInfo-buffer-02998。
    // B18：探头参数（set 1 binding 6）
    VkBuffer skyProbeBuffer = VK_NULL_HANDLE;
    VkDeviceMemory skyProbeMemory = VK_NULL_HANDLE;
    void* skyProbeMapped = nullptr;
    VkBuffer skyDummyStorage = VK_NULL_HANDLE;
    VkDeviceMemory skyDummyMemory = VK_NULL_HANDLE;

    // A15：大气 LUT（set 1 binding 4）。整块常驻显存，header 每帧刷新。
    VkBuffer atmosphereBuffer = VK_NULL_HANDLE;
    VkDeviceMemory atmosphereMemory = VK_NULL_HANDLE;
    void* atmosphereMapped = nullptr;


    std::unique_ptr<LightingSystem> lightingSystem;
};