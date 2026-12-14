#pragma once

#include "Render/ViewExtension.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"
#include "RHI/RenderGraph.h"
#include "Render/RenderResources.h"
#include "Core/FrameInFlight.h"
#include "Render/DistanceField.h"
#include "Render/DistanceFieldGpu.h"
#include "Render/SkyOcclusion.h"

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
    // 设备销毁前释放体积缓冲 / 管线 / 描述符池（见 ViewExtension.h 的 shutdown 注释）。
    void shutdown() override;
    void setupView(ViewInfo& view) override;

    bool parameters(std::string& report) const;
    bool volumeReady() const { return baked; }
    int32_t volumeResolution() const { return volumeResolutionValue; }

    // 决策 162：光照消费那一步要用到同一份体积 —— 这里只暴露只读句柄，
    // 缓冲区归属仍在本扩展（谁烘烤谁持有），光照侧只写描述符。
    // 决策 164：体积按 frame slot 各持一份，读的人要按本帧槽位取。
    // P7-2 余项：体积常驻设备本地内存，所有帧槽共用同一块（frameSlot 只为保持调用点不变）。
    VkBuffer visibilityBuffer(uint32_t frameSlot) const
    {
        (void)frameSlot;
        return baked ? volumeDeviceBuffer : VK_NULL_HANDLE;
    }
    glm::vec3 visibilityOrigin() const { return origin; }
    float visibilityVoxelSize() const { return voxelSize; }

    // 决策 163：由 FirstApp 每帧注入场景指针；volumeSource=1 时用它收集三角形。
    void setScene(Scene* scene) { scene_ = scene; }

    // 决策 164：每帧喂「场景 + 相机世界位置 + 本帧槽位」；跟随开着且相机离开
    // 体积中心超过半个半径时，在本槽里重烘（本槽上一轮 GPU 工作已被 beginFrame 的
    // 栅栏确认完成，重烘只写本槽的缓冲，不会和另一槽的在飞帧抢）。
    void perFrameUpdate(Scene* scene, const glm::vec3& cameraPosition, uint32_t frameSlot);


private:
    void createResources(VkExtent2D viewport);
    void destroyResources();
    // TD #24：返回是否真的烘成（收不到三角形时为 false，调用方可以换一个中心重试）。
    bool bakeVolume(const glm::vec3& center, uint32_t frameSlot);
    bool ensureBakePool();
    bool integrateGpu(const std::vector<float>& values, int32_t resolution, const glm::vec3& origin,
                      float voxelSize, std::vector<float>& visibility);
    // 决策 165：SDF 构建搬上 GPU（DistanceFieldGpu，决策 157 的核）。origin/voxelSize 的算法
    // 与 DistanceField::build 逐字对齐，否则积分结果对不上 CPU 参考。
    bool buildGpu(const std::vector<glm::vec3>& triangles, const glm::vec3& boundsMin, const glm::vec3& boundsMax,
                  std::vector<float>& values, glm::vec3& outOrigin, float& outVoxelSize);
    void insertPass(RenderGraph& graph, RenderGraphBlackboard& blackboard);

    Device& device;
    RenderGraph& renderGraph;
    RenderResources& resources;

    VkExtent2D viewportExtent{ 0, 0 };
    VkExtent2D createdExtent{ 0, 0 };
    bool created = false;
    Scene* scene_ = nullptr;
    bool baked = false;

    // P7-2 余项（决策 211）：可见度体积常驻 GPU。此前是 4 个 HOST_VISIBLE 逐帧槽缓冲
    // （各 442 KB @48³ float），光照每像素三线性采样直接读 BAR 内存 —— 那是「主机内存当
    // 纹理用」。现在烘焙结果先写进 host-visible staging，再用一次性拷贝搬进 device-local
    // 缓冲，四个帧槽共用同一块；重烘只在体积重定心时发生，所以拷贝成本可忽略。
    void destroyVolumeBuffers();
    bool uploadVisibilityToDevice(const std::vector<float>& visibility);

    VkBuffer volumeDeviceBuffer = VK_NULL_HANDLE;
    VmaAllocation volumeDeviceAllocation = VK_NULL_HANDLE;
    VkBuffer volumeStagingBuffer = VK_NULL_HANDLE;
    VmaAllocation volumeStagingAllocation = VK_NULL_HANDLE;
    void* volumeStagingMapped = nullptr;
    VkDeviceSize volumeBytes = 0;
    // 决策 164：积分搬到 GPU（复用决策 160 的计算管线）。CPU 积分在 48³、12 方向 × 24 步上
    // 实测 79.65 ms，跟随相机根本跑不动；GPU 同一口径是毫秒级。
    // 生命周期同 pipeline：设备先于本对象销毁，所以析构里只放指针、不碰 Vulkan。
    std::unique_ptr<SkyOcclusion> gpuIntegrator;
    std::unique_ptr<DistanceFieldGpu> gpuField;
    float lastGpuBakeMs = 0.0f; // 只用于日志：GPU 内核自报的烘烤耗时
    VkCommandPool bakePool = VK_NULL_HANDLE;

    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kFramesInFlight> sliceSets{};
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<Pipeline> pipeline;

    std::array<RenderGraph::TextureHandle, kFramesInFlight> targets{};

    int32_t volumeResolutionValue = 0;
    glm::vec3 origin{ 0.0f };
    float voxelSize = 0.0f;
    int32_t recenterCount = 0;
    glm::vec3 volumeCenter{ 0.0f };   // 决策 164：体积中心（跟随模式下由几何质心决定）
    // TD #24：上一次「真正尝试过的中心」。跟随的漂移判断必须和它比，不能只和 volumeCenter 比 ——
    // 走兜底分支时实际烘在几何质心上，而 desired 仍指向相机前方，两边永远差着一段距离，
    // 结果每帧都判成「飘走了」：实测 120 帧里 14 次重烘（每次 80~300 ms），全是同一个中心。
    glm::vec3 lastAttemptCenter{ 0.0f };
    bool hasAttemptCenter = false;
    uint32_t framesSinceRebake = 0;
};

} // namespace tiny::viewext
