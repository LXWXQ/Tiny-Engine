#pragma once

#include "IRenderPass.h"
#include "RHI/RenderGraph.h"
#include "RHI/GBuffer.h"
#include "Render/RenderResources.h"
#include "Core/FrameInfo.h"

#include <array>
#include <glm/glm.hpp>

class DescriptorManager;
class GeometrySystem;
class LightingSystem;

// C1：半分辨率平面反射（第二遍延迟）。
//
// 为什么不是 SSR：远水（100m~4km）只有天空可反射，屏幕空间里根本没有对岸/山体
// 的像素。平面反射用镜像相机把水面以上的真实几何重新画一遍，远处也能得到
// 对岸轮廓，代价是额外一遍半分辨率 G-Buffer + 光照。
//
// 只在水面启用且场景里有地形/体素时注册；关闭开关时水面回退到环境贴图反射。
class ReflectionPass : public IRenderPass
{
public:
    ReflectionPass(Device& device, RenderGraph& graph, RenderResources& resources,
                   DescriptorManager* descriptorManager,
                   VkDescriptorSetLayout globalSetLayout, VkFormat depthFormat);
    ~ReflectionPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    void resize(VkExtent2D extent) override;
    std::string getName() const override { return "PlanarReflection"; }

    // GeometrySystem 由 GeometryPass 在 initAll 里创建，因此用注入而不是构造参数。
    void setGeometrySystem(GeometrySystem* system) { geometrySystem = system; }

    // 每帧主 UBO 的副本 + 未抖动的 view/projection；反射矩阵在这里推导。
    void prepareFrame(const GlobalUbo& mainUbo, const glm::mat4& mainView,
                      const glm::mat4& unjitteredProjection, float waterLevel);

    // env/IBL/shadow/SSAO 是跨通道共享输入，由 Application 在重建全局描述符时注入。
    void setSharedInputs(const VkDescriptorImageInfo& envInfo,
                         const VkDescriptorImageInfo& irradianceInfo,
                         const VkDescriptorImageInfo& prefilteredInfo,
                         const VkDescriptorImageInfo& brdfLutInfo,
                         const VkDescriptorImageInfo& ssaoInfo,
                         VkSampler shadowSampler,
                         const std::array<VkImageView, kFramesInFlight>& shadowViews,
                         // P4-6：反射通道自己建 global set，binding 20/21 也得补齐；
                         // 传空句柄时按"未启用 VSM"写占位（不采样）。
                         VkSampler vsmSampler,
                         const std::array<VkImageView, kFramesInFlight>& vsmViews,
                         const std::array<VkBuffer, kFramesInFlight>& vsmPageTables);
    void rebuildDescriptors();

    bool isActive() const { return active; }
    VkImageView getColorView(uint32_t frame) const;
    RenderGraph::TextureHandle getColorHandle(uint32_t frame) const;
    VkSampler getColorSampler() const { return colorSampler; }

private:
    void createTextures(VkExtent2D extent);
    void createUniformBuffers();
    void destroyUniformBuffers();
    // TD-35：平面反射的第二遍 Lighting 与主通道共用同一份 lighting.frag，
    // 而该 shader 静态声明了 set 1（天光可见度 + 云影图）。只建 set 0 会在
    // 管线创建时触发 VUID-VkGraphicsPipelineCreateInfo-layout-07988。
    void createLightingSkyDescriptors();

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;
    DescriptorManager* descriptorManager = nullptr;
    GeometrySystem* geometrySystem = nullptr;
    VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;

    std::unique_ptr<LightingSystem> lightingSystem;

    std::array<std::array<RenderGraph::TextureHandle, 5>, kFramesInFlight> gbufferTextures{};
    std::array<RenderGraph::TextureHandle, kFramesInFlight> depthTextures{};
    std::array<RenderGraph::TextureHandle, kFramesInFlight> colorTextures{};

    std::array<VkBuffer, kFramesInFlight> uboBuffers{};
    std::array<VmaAllocation, kFramesInFlight> uboAllocations{};
    std::array<void*, kFramesInFlight> uboMapped{};

    std::array<VkDescriptorSet, kFramesInFlight> reflectionSets{};

    // TD-35：set 1 的两个 binding 只为让管线布局与 shader 对齐（见上面的说明）。
    // 反射通道永远推 skyEnable=0 / cloudStrength=0，两条分支都不进，
    // 所以这里绑的是占位数据，不是反射相机视角下的真实可见度。
    VkDescriptorSetLayout lightingSkySetLayout = VK_NULL_HANDLE;
    VkDescriptorPool lightingSkyPool = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kFramesInFlight> lightingSkySets{};
    VkBuffer lightingSkyDummyStorage = VK_NULL_HANDLE;
    VkDeviceMemory lightingSkyDummyMemory = VK_NULL_HANDLE;
    // A7：lighting.frag 静态声明 set 1 binding 3（贴花 UBO），反射路径也要有这项，
    // 否则报 VUID-VkGraphicsPipelineCreateInfo-layout-07988。里面 header.x=0，不进贴花循环。
    VkBuffer lightingSkyDummyDecal = VK_NULL_HANDLE;
    VkDeviceMemory lightingSkyDummyDecalMemory = VK_NULL_HANDLE;
    // A15：大气 LUT（transmittance + multiscatter）。反射路径也要能查表，
    // 否则水/镜面里的天空是黑的。
    VkBuffer lightingSkyAtmosphere = VK_NULL_HANDLE;
    VkDeviceMemory lightingSkyAtmosphereMemory = VK_NULL_HANDLE;
    VkSampler colorSampler = VK_NULL_HANDLE;
    VkSampler gbufferSampler = VK_NULL_HANDLE;

    GlobalUbo frameUbo{};
    glm::mat4 mainView{ 1.0f };
    glm::mat4 projection{ 1.0f };
    float waterLevel = 2.0f;

    VkDescriptorImageInfo envInfo{};
    VkDescriptorImageInfo irradianceInfo{};
    VkDescriptorImageInfo prefilteredInfo{};
    VkDescriptorImageInfo brdfLutInfo{};
    VkDescriptorImageInfo ssaoInfo{};
    VkSampler shadowSampler = VK_NULL_HANDLE;
    std::array<VkImageView, kFramesInFlight> shadowViews{};
    VkSampler vsmSampler = VK_NULL_HANDLE;
    std::array<VkImageView, kFramesInFlight> vsmViews{};
    std::array<VkBuffer, kFramesInFlight> vsmPageTables{};

    VkExtent2D currentExtent{ 0, 0 };
    bool active = false;
    bool loggedInit = false;
    bool loggedFirstDraw = false;
};
