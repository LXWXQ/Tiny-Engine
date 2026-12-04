#pragma once

#include "Render/ViewExtension.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "Render/RenderResources.h"
#include "Core/FrameInFlight.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <array>
#include <memory>
#include <string>

#include <glm/glm.hpp>

class Scene;   // Scene.h 里是全局作用域的 class Scene

namespace tiny::viewext
{

// 决策 161（P7-2 第二步）：可见度体积的调试切片视图。
// 走 P8-3 的扩展点（BeforePresent 插一条全屏 Pass + PresentSourceOverride），
// 自带描述符与管线，因此完全不动全局描述符集 —— 光照消费那一步再动。
class SkyOcclusionDebugExtension final : public IViewExtension
{
public:
    SkyOcclusionDebugExtension(Device& device, RenderGraph& graph, RenderResources& resources);
    ~SkyOcclusionDebugExtension() override;

    const char* name() const override { return "p7-visibility-slice"; }

    void init(ExtensionRegistry& registry);
    void setupView(ViewInfo& view) override;

    bool parameters(std::string& report) const;
    bool volumeReady() const { return baked; }
    int32_t volumeResolution() const { return volumeResolutionValue; }

    // 决策 162：光照消费那一步要用到同一份体积 —— 这里只暴露只读句柄，
    // 缓冲区归属仍在本扩展（谁烘烤谁持有），光照侧只写描述符。
    VkBuffer visibilityBuffer() const { return baked ? volumeBuffer : VK_NULL_HANDLE; }
    glm::vec3 visibilityOrigin() const { return origin; }
    float visibilityVoxelSize() const { return voxelSize; }

    // 决策 163：由 FirstApp 每帧注入场景指针；volumeSource=1 时用它收集三角形。
    void setScene(Scene* scene) { scene_ = scene; }


private:
    void createResources(VkExtent2D viewport);
    void destroyResources();
    void bakeVolume();
    void insertPass(RenderGraph& graph, RenderGraphBlackboard& blackboard);

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;

    VkExtent2D viewportExtent{ 0, 0 };
    VkExtent2D createdExtent{ 0, 0 };
    bool created = false;
    Scene* scene_ = nullptr;
    bool baked = false;

    VkBuffer volumeBuffer = VK_NULL_HANDLE;
    VmaAllocation volumeAllocation = VK_NULL_HANDLE;
    void* volumeMapped = nullptr;
    VkDeviceSize volumeBytes = 0;

    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> pipeline;

    std::array<RenderGraph::TextureHandle, kFramesInFlight> targets{};

    int32_t volumeResolutionValue = 0;
    glm::vec3 origin{ 0.0f };
    float voxelSize = 0.0f;
};

} // namespace tiny::viewext
