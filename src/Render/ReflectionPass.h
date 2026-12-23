#pragma once

#include "IRenderPass.h"
#include "RHI/RenderGraph.h"
#include "RHI/GBuffer.h"
#include "Render/RenderResources.h"
#include "Core/FrameInfo.h"
#include "RHI/CubemapTexture.h"

#include <array>
#include <memory>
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

    // B18 阶段 2：反射探头捕获。
    // 每次调用只重渲一个面（6 帧内完成）：这样每帧只写一次 UBO、只用一套
    // 描述符集，与平面反射完全共用同一批资源，不会互相覆盖。
    void requestProbeCapture(const glm::vec3& position);
    bool isProbeCapturePending() const { return probeCapturePending; }
    bool hasProbeCube() const { return probeCube != nullptr; }
    bool hasProbeCapture() const { return probeCaptureDone; }
    VkImageView getProbeCubeView() const { return probeCube != nullptr ? probeCube->getView() : VK_NULL_HANDLE; }
    VkSampler getProbeCubeSampler() const { return probeCube != nullptr ? probeCube->getSampler() : VK_NULL_HANDLE; }
    const glm::vec3& getProbeCapturePosition() const { return probeCapturePosition; }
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
                         const std::array<VkBuffer, kFramesInFlight>& vsmPageTables,
                         const VkDescriptorImageInfo& skyInfo);
    void rebuildDescriptors();

    bool isActive() const { return active; }
    // 决策 254：最近一次实际渲染平面反射时用的镜面水位（海平面或某个池塘水位）。
    // prepareFrame 传入的水位与它不一致会强制本帧重渲，避免节流帧沿用另一平面的反射图。
    float getMirrorLevel() const { return renderedLevel; }
    VkImageView getColorView(uint32_t frame) const;
    RenderGraph::TextureHandle getColorHandle(uint32_t frame) const;
    VkSampler getColorSampler() const { return colorSampler; }

private:
    void createTextures(VkExtent2D extent);
    void resizeTextures(VkExtent2D extent);
    void createUniformBuffers();
    void destroyUniformBuffers();
    // TD-35：平面反射的第二遍 Lighting 与主通道共用同一份 lighting.frag，
    // 而该 shader 静态声明了 set 1（天光可见度 + 云影图）。只建 set 0 会在
    // 管线创建时触发 VUID-VkGraphicsPipelineCreateInfo-layout-07988。
    void createLightingSkyDescriptors();
    void addPlanarPasses(RenderGraph& graph, FrameInfo& frameInfo);
    void addProbeCapturePasses(RenderGraph& graph, FrameInfo& frameInfo);
    bool ensureProbeCaptureResources();
    // 把一段 set 0 的写入抽出来：平面反射和探头捕获各需要一套
    // （binding 1~4 指向各自的 G-Buffer，binding 0 指向各自的 UBO）。
    void writeReflectionSet(VkDescriptorSet set, uint32_t frame,
                            const VkImageView* gbufferViews, VkBuffer uboBuffer);

    // 探头捕获的立方体贴图：128x128，单 mip，与主场景同格式。
    std::unique_ptr<CubemapTexture> probeCube;
    // 每个面先渲到这张 2D 图上，再用一次显式拷贝写进立方体的对应层。
    // 直接把立方体的面视图当彩色附件会让渲染图在「同一张图、六个句柄」之间
    // 反复推断布局，实测会报 30 条 InvalidImageLayout。
    // 逐帧各一套（和平面反射的 gbufferTextures[frame][i] 同样的道理）：捕获的 6 个面
    // 每一帧自己写自己读，跨帧共享同一张图会让渲染图排不上布局转换。
    std::array<RenderGraph::TextureHandle, kFramesInFlight> probeFaceRenderTexture{};
    RenderGraph::TextureHandle probeCubeHandle{};
    VkImageLayout probeCubeLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    std::array<std::array<RenderGraph::TextureHandle, 5>, kFramesInFlight> probeGbufferTextures{};
    std::array<RenderGraph::TextureHandle, kFramesInFlight> probeDepthTexture{};
    std::array<VkDescriptorSet, kFramesInFlight> probeSets{};
    std::array<VkBuffer, kFramesInFlight> probeUboBuffers{};
    std::array<VmaAllocation, kFramesInFlight> probeUboAllocations{};
    std::array<void*, kFramesInFlight> probeUboMapped{};
    // 探头 set 里那五张外部导入图（env/ssao/irradiance/prefiltered/brdfLut）
    // 在捕获帧会被读到 UNDEFINED（它们不在渲染图里，布局由主通道管）。
    // 非空时用这个视图占位（捕获只关心直接光 + G-Buffer）。
    VkImageView probeExternalStub{};
    // B18：探头立方体每面 256 —— 128 时 1 米内的镜面能看出方块。
    VkExtent2D probeExtent{ 256u, 256u };
    glm::vec3 probeCapturePosition{ 0.0f };
    bool probeCapturePending = false;
    bool probeResourcesReady = false;
    bool probeCaptureDone = false;
    uint32_t probeCaptureFace = 0;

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
    // B18：探头参数 UBO（set 1 binding 6）。捕获每面写 (faceDir, -1) 触发补天，
    // 平面反射那条路径恒为 0。
    VkBuffer lightingSkyProbeParams = VK_NULL_HANDLE;
    VkDeviceMemory lightingSkyProbeParamsMemory = VK_NULL_HANDLE;
    void* lightingSkyProbeParamsMapped = nullptr;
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
    float renderedLevel = 0.0f;   // 决策 254：当前反射图对应的镜面水位

    VkDescriptorImageInfo envInfo{};
    VkDescriptorImageInfo irradianceInfo{};
    VkDescriptorImageInfo prefilteredInfo{};
    VkDescriptorImageInfo brdfLutInfo{};
    VkDescriptorImageInfo ssaoInfo{};
    // 决策 235/254：binding 22 天空球贴图。反射通道自建的 set 0 必须补齐它，
    // 否则反射图里天空球采到的是未定义描述符内容（暖白垃圾色）。
    VkDescriptorImageInfo skyInfo{};
    VkSampler shadowSampler = VK_NULL_HANDLE;
    std::array<VkImageView, kFramesInFlight> shadowViews{};
    VkSampler vsmSampler = VK_NULL_HANDLE;
    std::array<VkImageView, kFramesInFlight> vsmViews{};
    std::array<VkBuffer, kFramesInFlight> vsmPageTables{};

    VkExtent2D currentExtent{ 0, 0 };
    // 平面反射降本（决策 252）：mainExtent 是主渲染尺寸，currentExtent = 按倍率缩放后的反射缓冲尺寸。
    // r.reflection.resolutionScale 默认 0.35（原固定 0.5），r.reflection.interval 默认 2 帧重渲一次。
    VkExtent2D mainExtent{ 1, 1 };
    float appliedScale = 0.5f;
    bool hasRendered = false;
    uint64_t lastRenderedFrame = 0;
    bool loggedSkip = false;
    bool active = false;
    bool loggedInit = false;
    bool loggedFirstDraw = false;
};
