// P6-3 装配：无窗口图形设备（自检用；拆出来让每个 .cpp 留在 400 行内）。
#include "Render/MeshletRenderPathInternal.h"

#include <vector>

namespace tiny::meshletrender::detail
{
    void HeadlessDevice::destroy()
    {
            if (device != VK_NULL_HANDLE)
            {
                if (pool != VK_NULL_HANDLE)
                {
                    vkDestroyCommandPool(device, pool, nullptr);
                }
                vkDestroyDevice(device, nullptr);
            }
            if (instance != VK_NULL_HANDLE)
            {
                vkDestroyInstance(instance, nullptr);
            }
            instance = VK_NULL_HANDLE;
            physical = VK_NULL_HANDLE;
            device = VK_NULL_HANDLE;
            queue = VK_NULL_HANDLE;
            pool = VK_NULL_HANDLE;
    }

    bool createHeadlessGraphicsDevice(HeadlessDevice& out, std::string& why)
    {
        VkApplicationInfo appInfo{};
        appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        appInfo.pApplicationName = "TinyEngine meshlet render selftest";
        appInfo.apiVersion = VK_API_VERSION_1_3;

        VkInstanceCreateInfo instanceInfo{};
        instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        instanceInfo.pApplicationInfo = &appInfo;
        if (vkCreateInstance(&instanceInfo, nullptr, &out.instance) != VK_SUCCESS)
        {
            why = "vkCreateInstance failed";
            return false;
        }

        uint32_t count = 0u;
        vkEnumeratePhysicalDevices(out.instance, &count, nullptr);
        if (count == 0u)
        {
            why = "no Vulkan physical device";
            return false;
        }
        std::vector<VkPhysicalDevice> devices(count);
        vkEnumeratePhysicalDevices(out.instance, &count, devices.data());

        for (VkPhysicalDevice candidate : devices)
        {
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(candidate, &properties);
            uint32_t familyCount = 0u;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, nullptr);
            std::vector<VkQueueFamilyProperties> families(familyCount);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, families.data());
            for (uint32_t i = 0u; i < familyCount; ++i)
            {
                if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0u)
                {
                    continue;
                }
                const float priority = 1.0f;
                VkDeviceQueueCreateInfo queueInfo{};
                queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
                queueInfo.queueFamilyIndex = i;
                queueInfo.queueCount = 1u;
                queueInfo.pQueuePriorities = &priority;

                VkPhysicalDeviceVulkan13Features features13{};
                features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
                features13.dynamicRendering = VK_TRUE;
                features13.synchronization2 = VK_TRUE;

                VkDeviceCreateInfo deviceInfo{};
                deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
                deviceInfo.pNext = &features13;
                deviceInfo.queueCreateInfoCount = 1u;
                deviceInfo.pQueueCreateInfos = &queueInfo;
                if (vkCreateDevice(candidate, &deviceInfo, nullptr, &out.device) != VK_SUCCESS)
                {
                    continue;
                }
                out.physical = candidate;
                out.family = i;
                out.name = properties.deviceName;
                vkGetDeviceQueue(out.device, i, 0u, &out.queue);

                VkCommandPoolCreateInfo poolInfo{};
                poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
                poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
                poolInfo.queueFamilyIndex = i;
                if (vkCreateCommandPool(out.device, &poolInfo, nullptr, &out.pool) != VK_SUCCESS)
                {
                    vkDestroyDevice(out.device, nullptr);
                    out.device = VK_NULL_HANDLE;
                    continue;
                }
                return true;
            }
        }
        why = "no physical device with a graphics queue";
        return false;
    }
} // namespace tiny::meshletrender::detail
