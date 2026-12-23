#pragma once

// ===========================================================================
// 生灵（FaunaPass）：把游戏世界里的动物实例（鱼 / 鸟 / 野兔 / 鹿）画进场景。
//
//   * 网格：FaunaGenerator 程序化生成的四类低模（一张顶点/索引缓冲 + 四段区间）；
//   * 实例：fauna::World 每帧确定性算出的实例数组（48B/实例，按种类连续分段），
//     每帧 memcpy 进 host-visible 实例缓冲（kFramesInFlight 份，容量按需增长）；
//   * 管线：单颜色附件 hdrScene（alpha 混合）+ 共享深度缓冲 gbDepth（只测不写），
//     单 set = 全局 set（GlobalUbo + environmentMap），无纹理、无第二套描述符；
//   * 插入位置：FogVolume 之后、Reflection 之前（hdrScene 已成形，水/池水的
//     SceneCopy 与折射都能看到鱼和水面的鸟）。
// ===========================================================================

#include "Core/DescriptorManager.h"
#include "Core/FrameInFlight.h"
#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "Render/FaunaAssets.h"
#include "Render/FaunaGenerator.h"
#include "Render/RenderResources.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fauna
{
class World;
}

struct FaunaPushConstantData
{
    alignas(16) glm::vec4 timeMode{ 0.0f };  // x = 时间(秒), y = 风力, z = 模式(0 鱼 / 1 鸟 / 2 兔 / 3 鹿), w = 动画强度
    alignas(16) glm::vec4 fade{ 0.0f };      // x = 额外透明度
};
static_assert(sizeof(FaunaPushConstantData) == 32, "fauna push constant layout must match shaders/fauna.vert");

class FaunaPass : public IRenderPass
{
public:
    FaunaPass(Device& device, RenderGraph& graph, RenderResources& resources,
              VkDescriptorSetLayout globalSetLayout, VkFormat depthFormat,
              DescriptorManager* descriptorManager = nullptr,
              VkCommandPool commandPool = VK_NULL_HANDLE);
    ~FaunaPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    std::string getName() const override { return "Fauna"; }

    // 由 Gameplay 持有并每帧更新；FaunaPass 只读它的实例与批次。
    void setWorld(const fauna::World* world) { simWorld = world; }

private:
    struct GpuBuffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize size = 0;
    };

    void createBuffers();
    void createAnimDescriptors();
    void destroyBuffers();
    void ensureInstanceCapacity(uint32_t required);
    void createPipeline();
    void createHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage, const char* name, GpuBuffer& out);
    void record(VkCommandBuffer cmd, FrameInfo& frameInfo, uint32_t frame);

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;
    VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    DescriptorManager* descriptorManager = nullptr;
    VkCommandPool commandPool = VK_NULL_HANDLE;

    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> pipeline;

    fauna::AssetSet assets;
    std::array<GpuBuffer, fauna::kKindCount> kindVertexBuffers;
    std::array<GpuBuffer, fauna::kKindCount> kindIndexBuffers;
    GpuBuffer animBuffer;
    VkDescriptorSetLayout animSetLayout = VK_NULL_HANDLE;
    VkDescriptorSet animSet = VK_NULL_HANDLE;
    fauna::Meshes meshes;
    GpuBuffer vertexBuffer;
    GpuBuffer indexBuffer;
    GpuBuffer instanceBuffers[kFramesInFlight];
    uint32_t instanceCapacity = 0;

    const fauna::World* simWorld = nullptr;

    float clock = 0.0f;
    float lastDelta = 0.0f;
    uint32_t lastLoggedInstances = 0xffffffffu;
    bool loggedFirst = false;
};