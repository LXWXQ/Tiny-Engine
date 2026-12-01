// P6-3 装配：buffer / shader 小工具（从 MeshletRenderPath.cpp 拆出，单文件控制在 400 行内）。
#include "Render/MeshletRenderPathInternal.h"

#include <cstdio>
#include <vector>

namespace tiny::meshletrender::detail
{
    void setError(std::string& error, const char* what)
    {
        error = (what != nullptr) ? what : "unknown error";
    }

    uint32_t findMemoryTypeIndex(VkPhysicalDevice physicalDevice, uint32_t typeBits, VkMemoryPropertyFlags flags)
    {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(physicalDevice, &properties);
        for (uint32_t i = 0u; i < properties.memoryTypeCount; ++i)
        {
            if ((typeBits & (1u << i)) == 0u)
            {
                continue;
            }
            if ((properties.memoryTypes[i].propertyFlags & flags) == flags)
            {
                return i;
            }
        }
        return UINT32_MAX;
    }

    void destroyBuffer(VkDevice device, Buffer& b)
    {
        if (device == VK_NULL_HANDLE)
        {
            return;
        }
        if (b.mapped != nullptr && b.memory != VK_NULL_HANDLE)
        {
            vkUnmapMemory(device, b.memory);
        }
        if (b.buffer != VK_NULL_HANDLE)
        {
            vkDestroyBuffer(device, b.buffer, nullptr);
        }
        if (b.memory != VK_NULL_HANDLE)
        {
            vkFreeMemory(device, b.memory, nullptr);
        }
        b = Buffer{};
    }

    bool createHostBuffer(VkDevice device, VkPhysicalDevice physicalDevice, VkDeviceSize size, VkBufferUsageFlags usage,
                          Buffer& out, std::string& error)
    {
        if (size == 0u)
        {
            setError(error, "meshlet render: buffer size is 0");
            return false;
        }
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = size;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device, &info, nullptr, &out.buffer) != VK_SUCCESS)
        {
            setError(error, "meshlet render: vkCreateBuffer failed");
            return false;
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, out.buffer, &requirements);
        const uint32_t typeIndex = findMemoryTypeIndex(physicalDevice, requirements.memoryTypeBits,
                                                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (typeIndex == UINT32_MAX)
        {
            setError(error, "meshlet render: no host-visible coherent memory type");
            destroyBuffer(device, out);
            return false;
        }
        VkMemoryAllocateInfo allocateInfo{};
        allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocateInfo.allocationSize = requirements.size;
        allocateInfo.memoryTypeIndex = typeIndex;
        if (vkAllocateMemory(device, &allocateInfo, nullptr, &out.memory) != VK_SUCCESS)
        {
            setError(error, "meshlet render: vkAllocateMemory failed");
            destroyBuffer(device, out);
            return false;
        }
        if (vkBindBufferMemory(device, out.buffer, out.memory, 0u) != VK_SUCCESS)
        {
            setError(error, "meshlet render: vkBindBufferMemory failed");
            destroyBuffer(device, out);
            return false;
        }
        if (vkMapMemory(device, out.memory, 0u, VK_WHOLE_SIZE, 0u, &out.mapped) != VK_SUCCESS)
        {
            setError(error, "meshlet render: vkMapMemory failed");
            destroyBuffer(device, out);
            return false;
        }
        out.size = size;
        return true;
    }

    VkShaderModule createShaderModule(VkDevice device, const std::string& path, std::string& error)
    {
        std::FILE* file = std::fopen(path.c_str(), "rb");
        if (file == nullptr)
        {
            error = "meshlet render: cannot open shader " + path;
            return VK_NULL_HANDLE;
        }
        std::fseek(file, 0, SEEK_END);
        const long length = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);
        if (length <= 0 || (length % 4) != 0)
        {
            std::fclose(file);
            error = "meshlet render: shader size is not a multiple of 4: " + path;
            return VK_NULL_HANDLE;
        }
        std::vector<uint32_t> code(static_cast<size_t>(length) / 4u);
        const size_t read = std::fread(code.data(), 1u, static_cast<size_t>(length), file);
        std::fclose(file);
        if (read != static_cast<size_t>(length))
        {
            error = "meshlet render: short read on " + path;
            return VK_NULL_HANDLE;
        }
        VkShaderModuleCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = code.size() * 4u;
        info.pCode = code.data();
        VkShaderModule module = VK_NULL_HANDLE;
        if (vkCreateShaderModule(device, &info, nullptr, &module) != VK_SUCCESS)
        {
            error = "meshlet render: vkCreateShaderModule failed for " + path;
            return VK_NULL_HANDLE;
        }
        return module;
    }
} // namespace tiny::meshletrender::detail
