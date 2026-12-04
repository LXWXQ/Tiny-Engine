#pragma once

#include "RHI/Device.h"
#include "RHI/Pipeline.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace tiny
{

// 决策 160（P7-2 第一步）：用距离体积算逐体素「天空可见度」。
//
// 范围（有意保持最小）：
//   * 输入是一张已有的距离体积（决策 156 的 CPU 版或决策 157 的 GPU 版都行），
//     输出是一张同尺寸的可见度体积（0 = 完全被遮，1 = 完全开放）；
//   * 积分口径：12 个半球方向、余弦加权、球体追踪（步长 max(体素, 距离*0.75)）；
//   * 光照消费（环境光/天光合成）留给下一步，这一步只把「可见度对不对」钉死。
class SkyOcclusion
{
public:
    static constexpr int32_t kDirectionCount = 12;

    SkyOcclusion(Device& device, VkCommandPool commandPool);
    ~SkyOcclusion();

    SkyOcclusion(const SkyOcclusion&) = delete;
    SkyOcclusion& operator=(const SkyOcclusion&) = delete;

    // distanceValues 必须是 resolution^3 的完整体积（索引 (z*res + y)*res + x）。
    bool compute(const std::vector<float>& distanceValues, int32_t resolution,
                 const glm::vec3& origin, float voxelSize, float maxDistance, int32_t maxSteps,
                 std::vector<float>& outVisibility, std::string& error);

    // 与着色器同公式的 CPU 参考实现（自检用它逐体素对账）。
    static void integrateCpu(const std::vector<float>& distanceValues, int32_t resolution,
                             const glm::vec3& origin, float voxelSize, float maxDistance,
                             int32_t maxSteps, std::vector<float>& outVisibility);

    void destroy();

    // 平面（半球 0.5）/ 实心球（内部 0、远场 1）/ 墙（背后暗、旁边亮）+ GPU 对 CPU 对账。
    static bool selfTest(Device& device, VkCommandPool commandPool, std::string& report);

private:
    struct Buffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize size = 0;
    };

    Buffer createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible);
    void destroyBuffer(Buffer& buffer);
    uint32_t ensureDescriptorSet();

    Device& device;
    VkCommandPool commandPool = VK_NULL_HANDLE;

    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<ComputePipeline> pipeline;

    Buffer distanceBuffer;
    Buffer visibilityBuffer;
    Buffer stagingBuffer;

    int32_t resolution_ = 0;
    uint32_t distanceCapacity = 0;
    uint32_t visibilityCapacity = 0;
    uint32_t stagingCapacity = 0;
};

} // namespace tiny
