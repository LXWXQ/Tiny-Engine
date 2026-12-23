#pragma once

// ===========================================================================
// F6-09：地形洼地积水（池塘 / 小湖，PondPass）。
//
// 与海面（WaterPass）的区别：
//   * 位置由地形决定：只出现在闭合洼地里，水面高度取洼地溢流口以下；
//   * 没有大波，只有很轻的微扰法线与环境贴图反射（湖在陆地深处，没有平面反射）；
//   * 在 Water 之后叠加到 HDR 颜色（不写深度），带细岸线泡沫与浅水透视。
//
// 流程：地形签名变化 → VegetationHeightSampler 缓存 → pond::findBasins 找洼地 →
// pond::buildMesh 生成全部池塘的共享网格并上传一次；之后每帧只按池发一个 push constant +
// 一次 drawIndexed。网格顶点已经是世界坐标，所以相机移动不需要重建。
// ===========================================================================

#include "Core/DescriptorManager.h"
#include "Core/FrameInFlight.h"
#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "Render/PondGenerator.h"
#include "Render/RenderResources.h"
#include "Render/VegetationPass.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

class ReflectionPass;

// 决策 254：池塘是否允许借用平面反射通道（r.ponds.planarReflection，默认开）。
// 定义在 PondPass.cpp，ReflectionPass / ApplicationRender 也会读。
bool pondPlanarReflectionEnabled();

class PondPass : public IRenderPass
{
public:
    PondPass(Device& device, RenderGraph& graph, RenderResources& resources,
             VkDescriptorSetLayout globalSetLayout, DescriptorManager* descriptorManager,
             VkFormat depthFormat);
    ~PondPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    void resize(VkExtent2D extent) override;
    std::string getName() const override { return "Ponds"; }
    uint32_t getPondCount() const { return pondCount; }

    // 决策 254：平面反射跟随池塘水位。ReflectionPass 由 Application 注入。
    void setReflectionPass(ReflectionPass* pass) { reflectionPass = pass; }
    // 在 ReflectionPass::prepareFrame 之前调用：相机贴近某个池塘（且在其水面之上）时返回该池水位，
    // 否则返回 seaLevel（镜面留在海平面）。
    float selectMirrorLevel(const glm::vec3& cameraPos, float seaLevel) const;
    const std::vector<pond::Basin>& getBasins() const { return basins; }

private:
    struct PushConstantData
    {
        glm::vec4 params;   // x = time, y = rippleStrength, z = fogStart, w = fogDensity
        glm::vec4 pond;     // x = centerX, y = centerZ, z = radius, w = waterLevel
        glm::vec4 shallow;  // rgb = shallow color, a = clarity
        glm::vec4 deep;     // rgb = deep color, a = reserved
        glm::vec4 screen;   // x/y = 1/sceneCopyExtent, z = sceneCopy ready(1/0), w = max reflection distance(m)
        glm::vec4 render;   // x = wave scale, y = water lift, z = planar reflection ready(1/0), w = reserved
    };

    void createPipeline();
    void createCopyPipeline();
    void createSceneCopyResources();
    void updateSceneCopyDescriptors(uint32_t frame);
    void createBuffers();
    void destroyBuffers();
    void rebuildPonds(FrameInfo& frameInfo);
    void uploadMesh();
    void recordSceneCopy(VkCommandBuffer cmd, uint32_t frame);
    void record(VkCommandBuffer cmd, FrameInfo& frameInfo, uint32_t frame, float time, bool screenReflection);

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;
    DescriptorManager* descriptorManager = nullptr;
    ReflectionPass* reflectionPass = nullptr;   // 决策 254
    VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;

    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> pondPipeline;

    // 决策 253：半分辨率 HDR 场景副本（池塘折射采样湖底 + 屏幕空间反射命中采样）。
    VkDescriptorSetLayout sceneCopySetLayout = VK_NULL_HANDLE;
    VkSampler sceneCopySampler = VK_NULL_HANDLE;
    VkPipelineLayout copyPipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> copyPipeline;
    std::array<RenderGraph::TextureHandle, kFramesInFlight> sceneCopyTextures{};
    std::array<VkDescriptorSet, kFramesInFlight> sceneCopySets{};
    std::array<VkDescriptorSet, kFramesInFlight> copySets{};

    VkBuffer vertexBuffer = VK_NULL_HANDLE;
    VmaAllocation vertexAllocation = VK_NULL_HANDLE;
    void* vertexMapped = nullptr;
    VkBuffer indexBuffer = VK_NULL_HANDLE;
    VmaAllocation indexAllocation = VK_NULL_HANDLE;
    void* indexMapped = nullptr;
    uint32_t vertexCapacity = 0;
    uint32_t indexCapacity = 0;
    uint32_t pondCount = 0;
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;

    pond::Mesh mesh;
    std::vector<pond::Basin> basins;
    VegetationHeightSampler heightSampler;
    uint64_t terrainSignature = 0;
    bool hasTerrainSignature = false;

    float timeSeconds = 0.0f;
    uint32_t lastLoggedPonds = 0xffffffffu;
    bool loggedDisabled = false;
    bool loggedFirstDraw = false;
};