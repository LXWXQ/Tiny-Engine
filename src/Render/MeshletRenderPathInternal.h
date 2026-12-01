#pragma once
// P6-3 装配的内部工具：只在 MeshletRenderPath*.cpp 之间共享，不进公开头。

#include <cstdint>
#include <string>
#include <vulkan/vulkan.h>

namespace tiny::meshletrender::detail
{
    void setError(std::string& error, const char* what);
    uint32_t findMemoryTypeIndex(VkPhysicalDevice physicalDevice, uint32_t typeBits, VkMemoryPropertyFlags flags);

    struct Buffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0u;
        void* mapped = nullptr;
    };

    void destroyBuffer(VkDevice device, Buffer& b);
    bool createHostBuffer(VkDevice device, VkPhysicalDevice physicalDevice, VkDeviceSize size, VkBufferUsageFlags usage,
                          Buffer& out, std::string& error);
    // 决策 111：单命令臂的两张表（展开顶点 + 全局索引）有几十 MB，host-visible 内存里
    // 顶点阶段每帧要走 PCIe 读，实测把 Geometry 从 1.36 ms 顶到 6.5 ms。这里用一次性
    // staging 拷贝把内容搬到 device-local；queue 为空时调用方应退回 createHostBuffer。
    // data == nullptr 时只做 device-local 分配，不拷贝（内容由 GPU 每帧写满）。
    bool createDeviceBuffer(VkDevice device, VkPhysicalDevice physicalDevice, VkDeviceSize size,
                            VkBufferUsageFlags usage, const void* data, Buffer& out, std::string& error,
                            VkQueue queue, uint32_t queueFamily);
    VkShaderModule createShaderModule(VkDevice device, const std::string& path, std::string& error);

    struct HeadlessDevice
    {
        VkInstance instance = VK_NULL_HANDLE;
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkQueue queue = VK_NULL_HANDLE;
        uint32_t family = 0u;
        VkCommandPool pool = VK_NULL_HANDLE;
        std::string name;

        void destroy();
    };

    bool createHeadlessGraphicsDevice(HeadlessDevice& out, std::string& why);
} // namespace tiny::meshletrender::detail