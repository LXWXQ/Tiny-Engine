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

// 决策 157（P7-1b 第一步）：GPU 侧距离场烘烤 + 与 CPU 参考（决策 156）逐体素对账。
//
// 范围（有意保持最小）：
//   * 一次「全量烘烤」：三角形表 + 体素表各一条 SSBO，一个 dispatch 写完整张体积；
//   * clipmap 的 3 级页式增量更新、P4-1 页分配器复用、以及光照消费（P7-2）都还没进来；
//   * 结果回读到 CPU，和 DistanceField（体素化 + EDT）比最大误差与符号不一致比例。
class DistanceFieldGpu
{
public:
    DistanceFieldGpu(Device& device, VkCommandPool commandPool);
    ~DistanceFieldGpu();

    DistanceFieldGpu(const DistanceFieldGpu&) = delete;
    DistanceFieldGpu& operator=(const DistanceFieldGpu&) = delete;

    // triangleVertices：每个三角形 3 个顶点、与 CPU DistanceField::build 同一份数据。
    // 体积覆盖 [origin, origin + (resolution-1)*voxelSize]，与 CPU 版口径一致。
    bool bake(const std::vector<glm::vec3>& triangleVertices, int32_t resolution,
              const glm::vec3& origin, float voxelSize, float maxDistance, std::string& error);

    // 页模式（P7-1b 第二步）：只重烤 pageSize^3 的一块，页起点是体素坐标。
    // 体积内容（values_）在页之间保留，交付前不整体清空。
    // 一次提交里连烤多页：三角形只上传一次、回拷一次。
    // 把 values_ 整卷推回 GPU（页缓存命中的页就是靠它恢复的）。
    bool uploadValues(std::string& error);

    bool bakePages(const std::vector<glm::vec3>& triangleVertices, int32_t resolution,
                   const glm::vec3& origin, float voxelSize, float maxDistance,
                   const std::vector<glm::ivec3>& pageBases, int32_t pageSize, std::string& error);

    bool bakePage(const std::vector<glm::vec3>& triangleVertices, int32_t resolution,
                  const glm::vec3& origin, float voxelSize, float maxDistance,
                  const glm::ivec3& pageBase, int32_t pageSize, std::string& error);
    bool uploadTriangles(const std::vector<glm::vec3>& triangleVertices, std::string& error);
    bool prepareVolume(int32_t resolution, const glm::vec3& origin, float voxelSize, std::string& error);
    void invalidateValues() { values_.clear(); }
    std::vector<float>& mutableValues() { return values_; }

    int32_t resolution() const { return resolution_; }
    const glm::vec3& origin() const { return origin_; }
    float voxelSize() const { return voxelSize_; }
    const std::vector<float>& values() const { return values_; }
    double lastBakeMilliseconds() const { return lastBakeMilliseconds_; }

    void destroy();

    // 球 / 盒 / 薄墙三形状各烤一次，与 CPU 参考比最大误差与符号不一致比例。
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
    bool runPages(const std::vector<glm::vec3>& triangleVertices, int32_t resolution,
                  const glm::vec3& origin, float voxelSize, float maxDistance,
                  std::vector<float>& outValues, std::string& error,
                  const std::vector<glm::ivec3>& pageBases, int32_t pageSize, bool readBack);

    bool runCase(const std::vector<glm::vec3>& triangleVertices, int32_t resolution,
                 const glm::vec3& origin, float voxelSize, float maxDistance,
                 std::vector<float>& outValues, std::string& error,
                 const glm::ivec3& pageBase = glm::ivec3(0), int32_t pageSize = 0,
                 bool readBack = true);

    Device& device;
    VkCommandPool commandPool = VK_NULL_HANDLE;

    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    std::unique_ptr<ComputePipeline> pipeline;

    Buffer triangleBuffer;
    Buffer outputBuffer;
    Buffer stagingBuffer;

    int32_t resolution_ = 0;
    glm::vec3 origin_{0.0f};
    float voxelSize_ = 0.0f;
    std::vector<float> values_;
    double lastBakeMilliseconds_ = 0.0;

    uint64_t uploadedTriangleHash_ = 0;
    uint32_t triangleCapacity = 0;
    uint32_t outputCapacity = 0;
    uint32_t stagingCapacity = 0;
};

} // namespace tiny
