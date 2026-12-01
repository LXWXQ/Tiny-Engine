#include "Render/VisibilityBuffer.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// TINY_SHADER_DIR 由 CMake 生成的 AssetPaths.h 提供（构建期路径宏）。
#include "AssetPaths.h"

// P6-5: R32_UINT visibility buffer - one pixel stores (clusterId, triangleId).
//
// Layout contract with shaders/meshlet_visibility.comp:
//   value = ((clusterId & 0xFFF) << 20) | (triangleId & 0xFFFFF)
//   kEmptyPixel (0, present bit clear) marks a pixel that no triangle covered.
// A cluster id at or beyond materials.clusterCount is not an error: the pixel is
// still written by the raster pass, it simply has no material yet (unknownClusters).
namespace tiny::visbuf
{
namespace
{
    // ---------------------------------------------------------------- helpers

    std::string gLastError;

    void setError(std::string& error, const char* text)
    {
        error = text;
        gLastError = text;
    }

    uint32_t findMemoryTypeIndex(VkPhysicalDevice physicalDevice, uint32_t typeBits,
                                 VkMemoryPropertyFlags required)
    {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(physicalDevice, &properties);
        for (uint32_t i = 0u; i < properties.memoryTypeCount; ++i)
        {
            const bool allowed = (typeBits & (1u << i)) != 0u;
            const bool matches = (properties.memoryTypes[i].propertyFlags & required) == required;
            if (allowed && matches)
            {
                return i;
            }
        }
        return UINT32_MAX;
    }

    bool createBuffer(VkDevice device, VkPhysicalDevice physicalDevice, VkDeviceSize size,
                      VkBufferUsageFlags usage, VkMemoryPropertyFlags required, VkBuffer& buffer,
                      VkDeviceMemory& memory, std::string& error)
    {
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = size;
        bufferInfo.usage = usage;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS)
        {
            setError(error, "vkCreateBuffer failed");
            return false;
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, buffer, &requirements);
        const uint32_t typeIndex =
            findMemoryTypeIndex(physicalDevice, requirements.memoryTypeBits, required);
        if (typeIndex == UINT32_MAX)
        {
            vkDestroyBuffer(device, buffer, nullptr);
            buffer = VK_NULL_HANDLE;
            setError(error, "no compatible memory type for buffer");
            return false;
        }
        VkMemoryAllocateInfo allocateInfo{};
        allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocateInfo.allocationSize = requirements.size;
        allocateInfo.memoryTypeIndex = typeIndex;
        if (vkAllocateMemory(device, &allocateInfo, nullptr, &memory) != VK_SUCCESS)
        {
            vkDestroyBuffer(device, buffer, nullptr);
            buffer = VK_NULL_HANDLE;
            setError(error, "vkAllocateMemory failed");
            return false;
        }
        if (vkBindBufferMemory(device, buffer, memory, 0u) != VK_SUCCESS)
        {
            vkFreeMemory(device, memory, nullptr);
            vkDestroyBuffer(device, buffer, nullptr);
            buffer = VK_NULL_HANDLE;
            memory = VK_NULL_HANDLE;
            setError(error, "vkBindBufferMemory failed");
            return false;
        }
        return true;
    }

    void destroyBuffer(VkDevice device, VkBuffer& buffer, VkDeviceMemory& memory)
    {
        if (buffer != VK_NULL_HANDLE)
        {
            vkDestroyBuffer(device, buffer, nullptr);
            buffer = VK_NULL_HANDLE;
        }
        if (memory != VK_NULL_HANDLE)
        {
            vkFreeMemory(device, memory, nullptr);
            memory = VK_NULL_HANDLE;
        }
    }

    std::vector<uint8_t> readFileBytes(const std::string& path, bool& ok)
    {
        ok = false;
        std::FILE* file = std::fopen(path.c_str(), "rb");
        if (file == nullptr)
        {
            return {};
        }
        std::fseek(file, 0, SEEK_END);
        const long size = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);
        if (size <= 0)
        {
            std::fclose(file);
            return {};
        }
        std::vector<uint8_t> bytes(static_cast<size_t>(size));
        const size_t read = std::fread(bytes.data(), 1u, bytes.size(), file);
        std::fclose(file);
        if (read != bytes.size())
        {
            return {};
        }
        ok = true;
        return bytes;
    }

    // Self-test check recorder: prints one line per assertion, returns false when
    // a check fails so the caller can stop early.
    struct CheckList
    {
        std::string& report;
        uint32_t checks = 0u;
        uint32_t failures = 0u;

        bool check(bool condition, const char* what)
        {
            ++checks;
            if (!condition)
            {
                ++failures;
            }
            char line[320];
            std::snprintf(line, sizeof(line), "[visibility-buffer] check %u %s: %s\n", checks, what,
                          condition ? "ok" : "FAIL");
            report += line;
            return condition;
        }
    };
} // namespace

bool resolvePixels(const uint32_t* pixels, uint32_t pixelCount, const VisibilityMaterialTable& materials,
                   VisibilityStats& stats, std::string& error)
{
    // 入参校验必须先做：失败时 stats 一个字段都不许被写脏。
    if (pixels == nullptr)
    {
        setError(error, "resolvePixels: pixels is null");
        return false;
    }
    if (pixelCount == 0u)
    {
        setError(error, "resolvePixels: pixelCount is 0");
        return false;
    }
    if (materials.clusterCount > (kClusterMask + 1u))
    {
        setError(error, "resolvePixels: materials.clusterCount exceeds 15-bit cluster space (32768 clusters)");
        return false;
    }
    if (materials.clusterCount > 0u && materials.clusterMaterials == nullptr)
    {
        setError(error, "resolvePixels: materials.clusterMaterials is null");
        return false;
    }

    VisibilityStats result{};
    result.pixels = pixelCount;

    // 去重统计：簇跨度 32768，直接开位图；三角形按 (cluster, triangle) 收进
    // 一个 uint64 向量后排序去重（与像素顺序无关，结果确定）。
    std::vector<bool> clusterSeen(kClusterMask + 1u, false);
    std::vector<uint64_t> triangleKeys;
    triangleKeys.reserve(pixelCount);

    for (uint32_t i = 0u; i < pixelCount; ++i)
    {
        const uint32_t value = pixels[i];
        if (isEmpty(value))
        {
            ++result.empty;
            continue;
        }
        ++result.written;

        uint32_t clusterId = 0u;
        uint32_t triangleId = 0u;
        decode(value, clusterId, triangleId);

        if (clusterId < materials.clusterCount)
        {
            if (!clusterSeen[clusterId])
            {
                clusterSeen[clusterId] = true;
                ++result.uniqueClusters;
            }
            // uniqueTriangles 只统计已登记簇，与 uniqueClusters 同口径。
            triangleKeys.push_back((static_cast<uint64_t>(clusterId) << 32u) | triangleId);
        }
        else
        {
            // 越界簇号不是解析失败：那说明染色侧写了没登记的簇，只计数。
            ++result.unknownClusters;
        }
    }

    std::sort(triangleKeys.begin(), triangleKeys.end());
    triangleKeys.erase(std::unique(triangleKeys.begin(), triangleKeys.end()), triangleKeys.end());
    result.uniqueTriangles = static_cast<uint32_t>(triangleKeys.size());

    if (materials.requireKnownClusters && result.unknownClusters > 0u)
    {
        setError(error, "resolvePixels: unknown cluster ids present (strict mode)");
        return false;
    }

    stats = result;
    error.clear();
    return true;
}// ------------------------------------------------------------------ storage

struct VisibilityBuffer::Impl
{
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VisibilityBufferDesc desc{};
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;

    void destroy()
    {
        if (device != VK_NULL_HANDLE)
        {
            if (view != VK_NULL_HANDLE)
            {
                vkDestroyImageView(device, view, nullptr);
            }
            if (image != VK_NULL_HANDLE)
            {
                vkDestroyImage(device, image, nullptr);
            }
            if (memory != VK_NULL_HANDLE)
            {
                vkFreeMemory(device, memory, nullptr);
            }
        }
        device = VK_NULL_HANDLE;
        physical = VK_NULL_HANDLE;
        image = VK_NULL_HANDLE;
        view = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
        desc = VisibilityBufferDesc{};
        layout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
};

namespace
{
    void transitionImage(VkCommandBuffer cmd, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout,
                         VkAccessFlags srcAccess, VkAccessFlags dstAccess, VkPipelineStageFlags srcStage,
                         VkPipelineStageFlags dstStage)
    {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout = oldLayout;
        barrier.newLayout = newLayout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.baseMipLevel = 0u;
        barrier.subresourceRange.levelCount = 1u;
        barrier.subresourceRange.baseArrayLayer = 0u;
        barrier.subresourceRange.layerCount = 1u;
        barrier.srcAccessMask = srcAccess;
        barrier.dstAccessMask = dstAccess;
        vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0u, 0u, nullptr, 0u, nullptr, 1u, &barrier);
    }
} // namespace

VisibilityBuffer::VisibilityBuffer() = default;

VisibilityBuffer::~VisibilityBuffer()
{
    shutdown();
}

bool VisibilityBuffer::init(VkDevice device, VkPhysicalDevice physicalDevice, const VisibilityBufferDesc& desc)
{
    shutdown();
    if (device == VK_NULL_HANDLE || physicalDevice == VK_NULL_HANDLE)
    {
        setError(gLastError, "visibility buffer: device is null");
        return false;
    }
    if (desc.width == 0u || desc.height == 0u)
    {
        setError(gLastError, "visibility buffer: desc has a zero extent");
        return false;
    }

    std::unique_ptr<Impl> impl(new Impl());
    impl->device = device;
    impl->physical = physicalDevice;
    impl->desc = desc;

    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = VK_FORMAT_R32_UINT;
    imageInfo.extent = VkExtent3D{desc.width, desc.height, 1u};
    imageInfo.mipLevels = 1u;
    imageInfo.arrayLayers = 1u;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device, &imageInfo, nullptr, &impl->image) != VK_SUCCESS)
    {
        setError(gLastError, "visibility buffer: vkCreateImage failed");
        return false;
    }

    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, impl->image, &requirements);
    const uint32_t typeIndex =
        findMemoryTypeIndex(physicalDevice, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (typeIndex == UINT32_MAX)
    {
        setError(gLastError, "visibility buffer: no device-local memory type for the image");
        impl->destroy();
        return false;
    }
    VkMemoryAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex = typeIndex;
    if (vkAllocateMemory(device, &allocateInfo, nullptr, &impl->memory) != VK_SUCCESS)
    {
        setError(gLastError, "visibility buffer: vkAllocateMemory failed");
        impl->destroy();
        return false;
    }
    if (vkBindImageMemory(device, impl->image, impl->memory, 0u) != VK_SUCCESS)
    {
        setError(gLastError, "visibility buffer: vkBindImageMemory failed");
        impl->destroy();
        return false;
    }

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = impl->image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = VK_FORMAT_R32_UINT;
    viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.subresourceRange.baseMipLevel = 0u;
    viewInfo.subresourceRange.levelCount = 1u;
    viewInfo.subresourceRange.baseArrayLayer = 0u;
    viewInfo.subresourceRange.layerCount = 1u;
    if (vkCreateImageView(device, &viewInfo, nullptr, &impl->view) != VK_SUCCESS)
    {
        setError(gLastError, "visibility buffer: vkCreateImageView failed");
        impl->destroy();
        return false;
    }

    impl_ = std::move(impl);
    gLastError.clear();
    return true;
}

void VisibilityBuffer::shutdown()
{
    if (impl_)
    {
        impl_->destroy();
        impl_.reset();
    }
}

bool VisibilityBuffer::ready() const
{
    return impl_ != nullptr && impl_->image != VK_NULL_HANDLE && impl_->view != VK_NULL_HANDLE;
}

VkImage VisibilityBuffer::image() const
{
    return impl_ ? impl_->image : VK_NULL_HANDLE;
}

VkImageView VisibilityBuffer::view() const
{
    return impl_ ? impl_->view : VK_NULL_HANDLE;
}

VkFormat VisibilityBuffer::format() const
{
    return VK_FORMAT_R32_UINT;
}

VisibilityBufferDesc VisibilityBuffer::desc() const
{
    return impl_ ? impl_->desc : VisibilityBufferDesc{};
}

bool VisibilityBuffer::readback(VkDevice device, VkCommandPool commandPool, VkQueue queue, uint32_t* pixels,
                               const VisibilityMaterialTable& materials, VisibilityStats& stats,
                               std::string& error)
{
    if (!ready())
    {
        setError(error, "visibility buffer: readback on an uninitialized buffer");
        return false;
    }
    if (pixels == nullptr)
    {
        setError(error, "visibility buffer: readback pixels is null");
        return false;
    }
    if (device == VK_NULL_HANDLE || commandPool == VK_NULL_HANDLE || queue == VK_NULL_HANDLE)
    {
        setError(error, "visibility buffer: readback needs a device, a command pool and a queue");
        return false;
    }
    if (device != impl_->device)
    {
        setError(error, "visibility buffer: readback device does not match the owning device");
        return false;
    }

    const VkDeviceSize byteSize =
        static_cast<VkDeviceSize>(impl_->desc.width) * impl_->desc.height * sizeof(uint32_t);
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
    if (!createBuffer(device, impl_->physical, byteSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging,
                      stagingMemory, error))
    {
        return false;
    }

    VkCommandBufferAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocateInfo.commandPool = commandPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = 1u;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device, &allocateInfo, &cmd) != VK_SUCCESS)
    {
        destroyBuffer(device, staging, stagingMemory);
        setError(error, "visibility buffer: vkAllocateCommandBuffers failed");
        return false;
    }

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &beginInfo);

    const VkImageLayout oldLayout = impl_->layout;
    const VkAccessFlags srcAccess =
        (oldLayout == VK_IMAGE_LAYOUT_GENERAL) ? VK_ACCESS_SHADER_WRITE_BIT : 0u;
    transitionImage(cmd, impl_->image, oldLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, srcAccess,
                    VK_ACCESS_TRANSFER_READ_BIT,
                    (oldLayout == VK_IMAGE_LAYOUT_GENERAL) ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                                                            : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
    impl_->layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    VkBufferImageCopy region{};
    region.bufferOffset = 0u;
    region.bufferRowLength = 0u;
    region.bufferImageHeight = 0u;
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.mipLevel = 0u;
    region.imageSubresource.baseArrayLayer = 0u;
    region.imageSubresource.layerCount = 1u;
    region.imageOffset = VkOffset3D{0, 0, 0};
    region.imageExtent = VkExtent3D{impl_->desc.width, impl_->desc.height, 1u};
    vkCmdCopyImageToBuffer(cmd, impl_->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging, 1u, &region);

    VkMemoryBarrier hostBarrier{};
    hostBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hostBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0u, 1u, &hostBarrier,
                         0u, nullptr, 0u, nullptr);
    vkEndCommandBuffer(cmd);

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1u;
    submitInfo.pCommandBuffers = &cmd;
    const bool submitted = vkQueueSubmit(queue, 1u, &submitInfo, VK_NULL_HANDLE) == VK_SUCCESS &&
                           vkQueueWaitIdle(queue) == VK_SUCCESS;

    bool copied = false;
    if (submitted)
    {
        void* mapped = nullptr;
        if (vkMapMemory(device, stagingMemory, 0u, byteSize, 0u, &mapped) == VK_SUCCESS)
        {
            std::memcpy(pixels, mapped, static_cast<size_t>(byteSize));
            vkUnmapMemory(device, stagingMemory);
            copied = true;
        }
    }

    vkFreeCommandBuffers(device, commandPool, 1u, &cmd);
    destroyBuffer(device, staging, stagingMemory);

    if (!copied)
    {
        setError(error, "visibility buffer: queue submit or staging map failed");
        return false;
    }
    return resolvePixels(pixels, impl_->desc.width * impl_->desc.height, materials, stats, error);
}// ------------------------------------------------------- headless device
//
// selfTest builds its own instance/device: no window, no swapchain, no surface.
// When nothing can be created the caller gets an explicit reason and a false
// return - never a silent pass.
namespace
{
    struct HeadlessDevice
    {
        VkInstance instance = VK_NULL_HANDLE;
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkQueue queue = VK_NULL_HANDLE;
        uint32_t family = 0u;
        VkCommandPool pool = VK_NULL_HANDLE;
        std::string name;

        void destroy()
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
    };

    bool createHeadlessDevice(HeadlessDevice& out, std::string& why)
    {
        VkApplicationInfo appInfo{};
        appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        appInfo.pApplicationName = "TinyEngine visibility buffer selftest";
        appInfo.apiVersion = VK_API_VERSION_1_3;

        VkInstanceCreateInfo instanceInfo{};
        instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        instanceInfo.pApplicationInfo = &appInfo;
        if (vkCreateInstance(&instanceInfo, nullptr, &out.instance) != VK_SUCCESS)
        {
            why = "vkCreateInstance failed";
            return false;
        }

        uint32_t deviceCount = 0u;
        vkEnumeratePhysicalDevices(out.instance, &deviceCount, nullptr);
        if (deviceCount == 0u)
        {
            why = "no Vulkan physical device";
            return false;
        }
        std::vector<VkPhysicalDevice> devices(deviceCount);
        vkEnumeratePhysicalDevices(out.instance, &deviceCount, devices.data());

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
                if ((families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0u)
                {
                    continue;
                }
                const float priority = 1.0f;
                VkDeviceQueueCreateInfo queueInfo{};
                queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
                queueInfo.queueFamilyIndex = i;
                queueInfo.queueCount = 1u;
                queueInfo.pQueuePriorities = &priority;
                VkDeviceCreateInfo deviceInfo{};
                deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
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
        why = "no physical device with a compute queue";
        return false;
    }

    // One record per pixel: what the raster pass decided for that pixel. The
    // compute shader turns this into the R32_UINT pixel value, so the C++ and
    // GLSL encodings are checked against each other.
    struct PixelRef
    {
        uint32_t clusterId;
        uint32_t triangleId;
    };

    constexpr uint32_t kEmptyClusterRef = 0xFFFFFFFFu;

    struct ComputeVisit
    {
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkShaderModule module = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;

        void destroy(VkDevice device)
        {
            if (pipeline != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(device, pipeline, nullptr);
            }
            if (module != VK_NULL_HANDLE)
            {
                vkDestroyShaderModule(device, module, nullptr);
            }
            if (pool != VK_NULL_HANDLE)
            {
                vkDestroyDescriptorPool(device, pool, nullptr);
            }
            if (pipelineLayout != VK_NULL_HANDLE)
            {
                vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
            }
            if (setLayout != VK_NULL_HANDLE)
            {
                vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
            }
            pipeline = VK_NULL_HANDLE;
            module = VK_NULL_HANDLE;
            pool = VK_NULL_HANDLE;
            pipelineLayout = VK_NULL_HANDLE;
            setLayout = VK_NULL_HANDLE;
            set = VK_NULL_HANDLE;
        }
    };

    bool createVisitPipeline(VkDevice device, ComputeVisit& out, std::string& error)
    {
        bool fileOk = false;
        const std::string path = std::string(TINY_SHADER_DIR) + "meshlet_visibility.comp.spv";
        const std::vector<uint8_t> code = readFileBytes(path, fileOk);
        if (!fileOk || code.empty())
        {
            setError(error, "visibility buffer: cannot read meshlet_visibility.comp.spv");
            return false;
        }

        VkShaderModuleCreateInfo moduleInfo{};
        moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        moduleInfo.codeSize = code.size();
        moduleInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
        if (vkCreateShaderModule(device, &moduleInfo, nullptr, &out.module) != VK_SUCCESS)
        {
            setError(error, "visibility buffer: vkCreateShaderModule failed");
            return false;
        }

        VkDescriptorSetLayoutBinding bindings[2]{};
        bindings[0].binding = 0u;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[0].descriptorCount = 1u;
        bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindings[1].binding = 1u;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[1].descriptorCount = 1u;
        bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

        VkDescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = 2u;
        layoutInfo.pBindings = bindings;
        if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &out.setLayout) != VK_SUCCESS)
        {
            setError(error, "visibility buffer: vkCreateDescriptorSetLayout failed");
            return false;
        }

        VkPushConstantRange pushRange{};
        pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        pushRange.offset = 0u;
        pushRange.size = 8u;

        VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
        pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipelineLayoutInfo.setLayoutCount = 1u;
        pipelineLayoutInfo.pSetLayouts = &out.setLayout;
        pipelineLayoutInfo.pushConstantRangeCount = 1u;
        pipelineLayoutInfo.pPushConstantRanges = &pushRange;
        if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &out.pipelineLayout) != VK_SUCCESS)
        {
            setError(error, "visibility buffer: vkCreatePipelineLayout failed");
            return false;
        }

        VkPipelineShaderStageCreateInfo stage{};
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        stage.module = out.module;
        stage.pName = "main";

        VkComputePipelineCreateInfo pipelineInfo{};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipelineInfo.stage = stage;
        pipelineInfo.layout = out.pipelineLayout;
        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1u, &pipelineInfo, nullptr, &out.pipeline) !=
            VK_SUCCESS)
        {
            setError(error, "visibility buffer: vkCreateComputePipelines failed");
            return false;
        }

        VkDescriptorPoolSize sizes[2]{};
        sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        sizes[0].descriptorCount = 1u;
        sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        sizes[1].descriptorCount = 1u;
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = 1u;
        poolInfo.poolSizeCount = 2u;
        poolInfo.pPoolSizes = sizes;
        if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &out.pool) != VK_SUCCESS)
        {
            setError(error, "visibility buffer: vkCreateDescriptorPool failed");
            return false;
        }
        VkDescriptorSetAllocateInfo setAllocate{};
        setAllocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        setAllocate.descriptorPool = out.pool;
        setAllocate.descriptorSetCount = 1u;
        setAllocate.pSetLayouts = &out.setLayout;
        if (vkAllocateDescriptorSets(device, &setAllocate, &out.set) != VK_SUCCESS)
        {
            setError(error, "visibility buffer: vkAllocateDescriptorSets failed");
            return false;
        }
        return true;
    }
} // namespace// ---------------------------------------------------------------- selfTest

bool VisibilityBuffer::selfTest(std::string& report)
{
    report.clear();
    CheckList checks{report};

    // ---- CPU side: resolvePixels and the bit layout ------------------------

    const uint32_t sentinel = 0xCDCDCDCDu;
    const auto poison = [&](VisibilityStats& stats) {
        stats.pixels = sentinel;
        stats.written = sentinel;
        stats.empty = sentinel;
        stats.uniqueClusters = sentinel;
        stats.uniqueTriangles = sentinel;
        stats.unknownClusters = sentinel;
    };
    const auto untouched = [&](const VisibilityStats& stats) {
        VisibilityStats reference;
        poison(reference);
        return std::memcmp(&stats, &reference, sizeof(VisibilityStats)) == 0;
    };

    const uint32_t materialIds[8] = {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u};
    VisibilityMaterialTable materials{};
    materials.clusterMaterials = materialIds;
    materials.clusterCount = 8u;

    // check 1: null pixels is rejected and stats stays untouched.
    {
        VisibilityStats stats;
        poison(stats);
        std::string error;
        const bool rejected = !resolvePixels(nullptr, 4u, materials, stats, error);
        checks.check(rejected && !error.empty() && untouched(stats),
                     "resolvePixels rejects null pixels and leaves stats untouched");
    }

    // check 2: pixelCount == 0 is rejected.
    {
        const uint32_t pixels[1] = {kEmptyPixel};
        VisibilityStats stats;
        poison(stats);
        std::string error;
        const bool rejected = !resolvePixels(pixels, 0u, materials, stats, error);
        checks.check(rejected && !error.empty() && untouched(stats), "resolvePixels rejects pixelCount 0");
    }

    // check 3: an all-empty image counts every pixel as empty.
    {
        const uint32_t pixels[6] = {kEmptyPixel, kEmptyPixel, kEmptyPixel, kEmptyPixel, kEmptyPixel, kEmptyPixel};
        VisibilityStats stats{};
        std::string error;
        const bool ok = resolvePixels(pixels, 6u, materials, stats, error);
        checks.check(ok && stats.pixels == 6u && stats.empty == 6u && stats.written == 0u &&
                         stats.uniqueClusters == 0u && stats.uniqueTriangles == 0u &&
                         stats.unknownClusters == 0u,
                     "all-empty image: every pixel is empty, nothing written");
    }

    // check 4: a single cluster / single triangle.
    {
        const uint32_t pixels[3] = {encode(3u, 17u), encode(3u, 17u), encode(3u, 18u)};
        VisibilityStats stats{};
        std::string error;
        const bool ok = resolvePixels(pixels, 3u, materials, stats, error);
        checks.check(ok && stats.written == 3u && stats.empty == 0u && stats.uniqueClusters == 1u &&
                         stats.uniqueTriangles == 2u && stats.unknownClusters == 0u,
                     "single cluster: 1 unique cluster, 2 unique triangles");
    }

    // check 5: multi-cluster statistics against a brute-force counter.
    {
        constexpr uint32_t kCount = 300u;
        std::vector<uint32_t> pixels(kCount);
        bool clusterSeen[8] = {};
        std::vector<uint64_t> keys;
        for (uint32_t i = 0u; i < kCount; ++i)
        {
            const uint32_t cluster = i % 5u;
            const uint32_t triangle = (i * 7u) % 37u;
            pixels[i] = encode(cluster, triangle);
            clusterSeen[cluster] = true;
            keys.push_back((static_cast<uint64_t>(cluster) << 32u) | triangle);
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        uint32_t bruteClusters = 0u;
        for (bool seen : clusterSeen)
        {
            bruteClusters += seen ? 1u : 0u;
        }

        VisibilityStats stats{};
        std::string error;
        const bool ok = resolvePixels(pixels.data(), kCount, materials, stats, error);
        checks.check(ok && stats.pixels == kCount && stats.written == kCount && stats.empty == 0u &&
                         stats.uniqueClusters == bruteClusters &&
                         stats.uniqueTriangles == static_cast<uint32_t>(keys.size()),
                     "multi-cluster statistics match a brute-force count");
    }

    // check 6: an out-of-range cluster only bumps unknownClusters, no error.
    {
        const uint32_t pixels[4] = {encode(3u, 1u), encode(8u, 1u), encode(4095u, 7u), encode(77u, 2u)};
        VisibilityStats stats{};
        std::string error;
        const bool ok = resolvePixels(pixels, 4u, materials, stats, error);
        checks.check(ok && error.empty() && stats.unknownClusters == 3u && stats.written == 4u &&
                         stats.uniqueClusters == 1u,
                     "out-of-range clusters only accumulate unknownClusters");
    }

    // check 7: repeated identical pixels count once in the unique statistics.
    {
        const uint32_t pixels[5] = {encode(2u, 9u), encode(2u, 9u), encode(2u, 9u), encode(2u, 9u),
                                    encode(2u, 9u)};
        VisibilityStats stats{};
        std::string error;
        const bool ok = resolvePixels(pixels, 5u, materials, stats, error);
        checks.check(ok && stats.written == 5u && stats.uniqueClusters == 1u && stats.uniqueTriangles == 1u,
                     "duplicate pixels: written counts all, unique counts once");
    }

    // check 8: a failing call leaves every stats field untouched (sentinel memcmp).
    {
        const uint32_t pixels[2] = {encode(1u, 1u), encode(1u, 2u)};
        VisibilityStats stats;
        poison(stats);
        VisibilityMaterialTable broken{};
        broken.clusterMaterials = nullptr;
        broken.clusterCount = 4u;
        std::string error;
        const bool rejected = !resolvePixels(pixels, 2u, broken, stats, error);
        checks.check(rejected && !error.empty() && untouched(stats),
                     "failed resolvePixels leaves stats byte-identical (sentinel)");
    }

    // check 9: encode/decode round trip over the whole 12x20 bit space.
    {
        bool roundTrip = true;
        const uint32_t triangles[6] = {0u, 1u, 2u, kMaxClusterTriangleId, kTriangleMask, kTriangleMask - 1u};
        for (uint32_t cluster = 0u; cluster <= kClusterMask && roundTrip; ++cluster)
        {
            for (uint32_t triangle : triangles)
            {
                uint32_t decodedCluster = 0u;
                uint32_t decodedTriangle = 0u;
                decode(encode(cluster, triangle), decodedCluster, decodedTriangle);
                if (decodedCluster != cluster || decodedTriangle != triangle)
                {
                    roundTrip = false;
                    break;
                }
            }
        }
        const uint32_t boundary = encode(kClusterMask, kTriangleMask);
        roundTrip = roundTrip && boundary != kEmptyPixel && !isEmpty(boundary) &&
                    !isEmpty(encode(0u, 0u)) && isEmpty(kEmptyPixel) &&
                    isLegalPair(0u, 0u) && isLegalPair(kClusterMask, kMaxClusterTriangleId) &&
                    !isLegalPair(0u, kMaxClusterTriangleId + 1u);
        checks.check(roundTrip, "encode/decode round trip over all 32768x6 samples; empty sentinel unreachable");
    }

    // ---- GPU side: headless device + shader write + read back --------------

    HeadlessDevice gpu;
    std::string why;
    if (!createHeadlessDevice(gpu, why))
    {
        report += "[visibility-buffer] gpu: unavailable (";
        report += why;
        report += ") -> selfTest skipped, CPU checks only\n";
        char summary[200];
        std::snprintf(summary, sizeof(summary), "[visibility-buffer] selfTest: %u CPU checks passed, GPU skipped\n",
                      checks.checks);
        report += summary;
        return false;
    }
    checks.check(true, "headless Vulkan device (no window, no swapchain)");
    report += "[visibility-buffer] gpu: " + gpu.name + " (compute queue family " +
              std::to_string(gpu.family) + ")\n";

    constexpr uint32_t kWidth = 64u;
    constexpr uint32_t kHeight = 20u;
    constexpr uint32_t kPixels = kWidth * kHeight;

    VisibilityBuffer buffer;
    std::string error;
    const VisibilityBufferDesc desc{kWidth, kHeight};
    if (!buffer.init(gpu.device, gpu.physical, desc))
    {
        report += "[visibility-buffer] gpu: buffer init failed (";
        report += gLastError;
        report += ")\n";
        gpu.destroy();
        return false;
    }
    checks.check(buffer.ready() && buffer.image() != VK_NULL_HANDLE && buffer.view() != VK_NULL_HANDLE &&
                     buffer.format() == VK_FORMAT_R32_UINT && buffer.desc().width == kWidth &&
                     buffer.desc().height == kHeight,
                 "visibility buffer init: R32_UINT image + view, desc echoed");

    // Test pattern: empty band, mixed band, boundary + unknown-cluster band.
    std::vector<PixelRef> refs(kPixels);
    std::vector<uint32_t> expected(kPixels);
    for (uint32_t y = 0u; y < kHeight; ++y)
    {
        for (uint32_t x = 0u; x < kWidth; ++x)
        {
            const uint32_t index = y * kWidth + x;
            PixelRef ref{};
            if (x < 16u)
            {
                ref.clusterId = kEmptyClusterRef;
                ref.triangleId = 0u;
                expected[index] = kEmptyPixel;
            }
            else if (x < 48u)
            {
                ref.clusterId = (x * 5u + y * 3u) % 8u;
                ref.triangleId = (x * 7u + y * 13u) % 124u;
                expected[index] = encode(ref.clusterId, ref.triangleId);
            }
            else if ((y % 3u) == 0u)
            {
                ref.clusterId = kClusterMask;
                ref.triangleId = kMaxClusterTriangleId;
                expected[index] = encode(ref.clusterId, ref.triangleId);
            }
            else if ((y % 3u) == 1u)
            {
                ref.clusterId = 8u + (x % 5u);
                ref.triangleId = (x * 3u) % 4096u;
                expected[index] = encode(ref.clusterId, ref.triangleId);
            }
            else
            {
                ref.clusterId = kClusterMask;
                ref.triangleId = 0u;
                expected[index] = encode(ref.clusterId, 0u);
            }
            refs[index] = ref;
        }
    }

    VkBuffer recordBuffer = VK_NULL_HANDLE;
    VkDeviceMemory recordMemory = VK_NULL_HANDLE;
    ComputeVisit visit;
    bool gpuOk = false;
    std::vector<uint32_t> readbackPixels(kPixels, 0u);
    VisibilityStats gpuStats{};

    if (!createBuffer(gpu.device, gpu.physical, static_cast<VkDeviceSize>(kPixels) * sizeof(PixelRef),
                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, recordBuffer,
                      recordMemory, error))
    {
        report += "[visibility-buffer] gpu: record buffer allocation failed\n";
    }
    else if (!createVisitPipeline(gpu.device, visit, error))
    {
        report += "[visibility-buffer] gpu: pipeline creation failed (";
        report += gLastError;
        report += ")\n";
    }
    else
    {
        void* mapped = nullptr;
        if (vkMapMemory(gpu.device, recordMemory, 0u, VK_WHOLE_SIZE, 0u, &mapped) == VK_SUCCESS)
        {
            std::memcpy(mapped, refs.data(), static_cast<size_t>(kPixels) * sizeof(PixelRef));
            vkUnmapMemory(gpu.device, recordMemory);
        }

        VkDescriptorImageInfo imageInfo{};
        imageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        imageInfo.imageView = buffer.view();
        imageInfo.sampler = VK_NULL_HANDLE;
        VkDescriptorBufferInfo bufferInfo{};
        bufferInfo.buffer = recordBuffer;
        bufferInfo.offset = 0u;
        bufferInfo.range = VK_WHOLE_SIZE;
        VkWriteDescriptorSet writes[2]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = visit.set;
        writes[0].dstBinding = 0u;
        writes[0].descriptorCount = 1u;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[0].pImageInfo = &imageInfo;
        writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[1].dstSet = visit.set;
        writes[1].dstBinding = 1u;
        writes[1].descriptorCount = 1u;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[1].pBufferInfo = &bufferInfo;
        vkUpdateDescriptorSets(gpu.device, 2u, writes, 0u, nullptr);

        VkCommandBufferAllocateInfo allocateInfo{};
        allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocateInfo.commandPool = gpu.pool;
        allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocateInfo.commandBufferCount = 1u;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (vkAllocateCommandBuffers(gpu.device, &allocateInfo, &cmd) == VK_SUCCESS)
        {
            VkCommandBufferBeginInfo beginInfo{};
            beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(cmd, &beginInfo);
            transitionImage(cmd, buffer.image(), VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0u,
                            VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, visit.pipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, visit.pipelineLayout, 0u, 1u, &visit.set,
                                    0u, nullptr);
            const uint32_t push[2] = {kWidth, kHeight};
            vkCmdPushConstants(cmd, visit.pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0u, 8u, push);
            vkCmdDispatch(cmd, (kWidth + 7u) / 8u, (kHeight + 7u) / 8u, 1u);
            VkMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0u, 1u,
                                 &barrier, 0u, nullptr, 0u, nullptr);
            vkEndCommandBuffer(cmd);

            VkSubmitInfo submitInfo{};
            submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submitInfo.commandBufferCount = 1u;
            submitInfo.pCommandBuffers = &cmd;
            const bool submitted = vkQueueSubmit(gpu.queue, 1u, &submitInfo, VK_NULL_HANDLE) == VK_SUCCESS &&
                                   vkQueueWaitIdle(gpu.queue) == VK_SUCCESS;
            vkFreeCommandBuffers(gpu.device, gpu.pool, 1u, &cmd);
            if (submitted && buffer.readback(gpu.device, gpu.pool, gpu.queue, readbackPixels.data(), materials,
                                             gpuStats, error))
            {
                gpuOk = true;
            }
            else
            {
                report += "[visibility-buffer] gpu: dispatch/readback failed (";
                report += error;
                report += ")\n";
            }
        }
        else
        {
            report += "[visibility-buffer] gpu: vkAllocateCommandBuffers failed\n";
        }
    }

    // Compare what the shader wrote with what the CPU encoder expects.
    uint32_t mismatches = 0u;
    uint32_t firstMismatch = 0u;
    if (gpuOk)
    {
        for (uint32_t i = 0u; i < kPixels; ++i)
        {
            if (readbackPixels[i] != expected[i])
            {
                if (mismatches == 0u)
                {
                    firstMismatch = i;
                }
                ++mismatches;
            }
        }
    }
    checks.check(gpuOk && mismatches == 0u, "gpu round trip: shader-encoded pixels match the CPU encoder");
    if (mismatches != 0u)
    {
        char line[160];
        std::snprintf(line, sizeof(line), "[visibility-buffer] gpu: first pixel mismatch at %u (%u total)\n",
                      firstMismatch, mismatches);
        report += line;
    }

    // Expected statistics, computed independently of resolvePixels.
    uint32_t expectedEmpty = 0u;
    uint32_t expectedUnknown = 0u;
    std::vector<uint64_t> keys;
    for (uint32_t i = 0u; i < kPixels; ++i)
    {
        if (isEmpty(expected[i]))
        {
            ++expectedEmpty;
            continue;
        }
        uint32_t cluster = 0u;
        uint32_t triangle = 0u;
        decode(expected[i], cluster, triangle);
        if (cluster >= materials.clusterCount)
        {
            ++expectedUnknown;
        }
        else
        {
            // 与 resolvePixels 同口径：uniqueTriangles 只统计已登记簇。
            keys.push_back((static_cast<uint64_t>(cluster) << 32u) | triangle);
        }
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());

    checks.check(gpuOk && gpuStats.pixels == kPixels && gpuStats.empty == expectedEmpty &&
                     gpuStats.written == kPixels - expectedEmpty && gpuStats.unknownClusters == expectedUnknown &&
                     gpuStats.uniqueTriangles == static_cast<uint32_t>(keys.size()),
                 "gpu statistics match the CPU expectation");

    uint32_t boundaryRefs = 0u;
    uint32_t boundaryOk = 0u;
    for (uint32_t i = 0u; i < kPixels; ++i)
    {
        if (refs[i].clusterId != kClusterMask || refs[i].triangleId != kMaxClusterTriangleId)
        {
            continue;
        }
        ++boundaryRefs;
        uint32_t cluster = 0u;
        uint32_t triangle = 0u;
        decode(readbackPixels[i], cluster, triangle);
        if (gpuOk && !isEmpty(readbackPixels[i]) && cluster == kClusterMask && triangle == kMaxClusterTriangleId)
        {
            ++boundaryOk;
        }
    }
    checks.check(boundaryRefs > 0u && boundaryOk == boundaryRefs,
                 "max legal pair survives the round trip and is not mistaken for empty (present bit)");

    // Readback must refuse a buffer that was never initialized.
    {
        VisibilityBuffer empty;
        std::vector<uint32_t> scratch(4u, 0u);
        VisibilityStats stats;
        poison(stats);
        std::string localError;
        const bool rejected = !empty.readback(gpu.device, gpu.pool, gpu.queue, scratch.data(), materials, stats,
                                              localError);
        checks.check(rejected && !localError.empty() && untouched(stats),
                     "readback on an uninitialized buffer is rejected");
    }

    visit.destroy(gpu.device);
    destroyBuffer(gpu.device, recordBuffer, recordMemory);
    buffer.shutdown();
    gpu.destroy();

    char summary[220];
    std::snprintf(summary, sizeof(summary),
                  "[visibility-buffer] selfTest: %u checks, %u failures (CPU resolve + GPU round trip)\n",
                  checks.checks, checks.failures);
    report += summary;
    return checks.failures == 0u;
}
} // namespace tiny::visbuf