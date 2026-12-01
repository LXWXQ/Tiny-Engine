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