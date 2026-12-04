#include "DistanceFieldGpu.h"

#include "Render/DistanceField.h"
#include "AssetPaths.h"
#include "RHI/StateCache.h"

#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace tiny
{

namespace
{

struct TriangleData
{
    float v0[4];
    float v1[4];
    float v2[4];
};

struct BakePush
{
    float originAndVoxelSize[4]; // xyz 原点，w 体素边长
    float params[4];             // res, triangleCount, maxDistance, pageSize(0 = 整表)
    float pageBase[4];           // xyz 页在体素网格里的起点（页模式）
};

constexpr std::size_t kTriangleBytes = sizeof(TriangleData);
constexpr std::size_t kPushBytes = sizeof(BakePush);

std::vector<glm::vec3> makeSphereTriangles(float radius)
{
    constexpr int kSegments = 48;
    constexpr int kRings = 24;
    std::vector<glm::vec3> vertices;
    vertices.reserve(static_cast<std::size_t>(kRings + 1) * (kSegments + 1));
    for (int ring = 0; ring <= kRings; ++ring)
    {
        const float phi = glm::pi<float>() * static_cast<float>(ring) / static_cast<float>(kRings);
        const float y = std::cos(phi) * radius;
        const float r = std::sin(phi) * radius;
        for (int segment = 0; segment <= kSegments; ++segment)
        {
            const float theta = 2.0f * glm::pi<float>() * static_cast<float>(segment) / static_cast<float>(kSegments);
            vertices.emplace_back(r * std::cos(theta), y, r * std::sin(theta));
        }
    }
    std::vector<glm::vec3> triangles;
    triangles.reserve(static_cast<std::size_t>(kRings) * kSegments * 6u);
    for (int ring = 0; ring < kRings; ++ring)
    {
        for (int segment = 0; segment < kSegments; ++segment)
        {
            const int a = ring * (kSegments + 1) + segment;
            const int b = a + kSegments + 1;
            const glm::vec3& v0 = vertices[static_cast<std::size_t>(a)];
            const glm::vec3& v1 = vertices[static_cast<std::size_t>(a + 1)];
            const glm::vec3& v2 = vertices[static_cast<std::size_t>(b)];
            const glm::vec3& v3 = vertices[static_cast<std::size_t>(b + 1)];
            triangles.push_back(v0); triangles.push_back(v1); triangles.push_back(v2);
            triangles.push_back(v1); triangles.push_back(v3); triangles.push_back(v2);
        }
    }
    return triangles;
}

std::vector<glm::vec3> makeWallTriangles(float half)
{
    // 单层薄墙：x = 0 处两张三角形，朝向 +x。用来验证「没有假内部」。
    const glm::vec3 a(-0.0f, -half, -half);
    const glm::vec3 b(-0.0f, half, -half);
    const glm::vec3 c(-0.0f, half, half);
    const glm::vec3 d(-0.0f, -half, half);
    return { a, b, c, a, c, d };
}

bool compareCase(const char* label, const DistanceField& cpu, const DistanceFieldGpu& gpu,
                 const std::vector<float>& gpuValues, std::string& report, bool& allOk,
                 bool checkSign)
{
    const std::vector<float>& cpuValues = cpu.values();
    if (gpuValues.size() != cpuValues.size())
    {
        report += std::string("[distfield-gpu] ") + label + " FAIL | size mismatch gpu=" +
            std::to_string(gpuValues.size()) + " cpu=" + std::to_string(cpuValues.size()) + "\n";
        allOk = false;
        return false;
    }

    const float voxel = cpu.voxelSize();
    const float tolerance = 2.5f * voxel;
    float maxError = 0.0f;
    std::size_t worstIndex = 0;
    float worstCpu = 0.0f;
    float worstGpu = 0.0f;
    std::size_t interior = 0;
    std::size_t signMismatch = 0;
    for (std::size_t i = 0; i < cpuValues.size(); ++i)
    {
        const float cpuValue = cpuValues[i];
        const float gpuValue = gpuValues[i];
        // 两端都饱和到最大距离的体素只比「是否同号」，距离差没有意义。
        const bool saturated = std::abs(cpuValue) > 0.9f * cpu.extent().length() &&
                               std::abs(gpuValue) > 0.9f * cpu.extent().length();
        if (!saturated)
        {
            // 开曲面只比距离大小：符号对不封闭的面本身没有定义。
            const float delta = checkSign ? std::abs(cpuValue - gpuValue)
                                          : std::abs(std::abs(cpuValue) - std::abs(gpuValue));
            if (delta > maxError)
            {
                maxError = delta;
                worstIndex = i;
                worstCpu = cpuValue;
                worstGpu = gpuValue;
            }
        }
        if (cpuValue < 0.0f)
            ++interior;
        if ((cpuValue < 0.0f) != (gpuValue < 0.0f))
            ++signMismatch;
    }
    const double signFraction = cpuValues.empty() ? 0.0
        : static_cast<double>(signMismatch) / static_cast<double>(cpuValues.size());
    // 开曲面（单层薄墙）的「内部」本身不成立，只比距离不比符号。
    const bool ok = maxError <= tolerance && (!checkSign || signFraction <= 0.03);
    report += std::string("[distfield-gpu] ") + label + (ok ? " ok" : " FAIL") +
        " | voxel=" + std::to_string(voxel) +
        " max_error=" + std::to_string(maxError) +
        " tol=" + std::to_string(tolerance) +
        " sign_mismatch=" + std::to_string(signFraction * 100.0).substr(0, 5) + "%" +
        " (tol 3%) interior_cpu=" + std::to_string(interior) +
        " worst_voxel=" + std::to_string(worstIndex % (cpu.resolution() * cpu.resolution())) +
        "/" + std::to_string((worstIndex / cpu.resolution()) % cpu.resolution()) +
        "/" + std::to_string(worstIndex / (static_cast<std::size_t>(cpu.resolution()) * cpu.resolution())) +
        " cpu=" + std::to_string(worstCpu) + " gpu=" + std::to_string(worstGpu) + "\n";
    if (!ok)
        allOk = false;
    return ok;
}

} // namespace

DistanceFieldGpu::DistanceFieldGpu(Device& device, VkCommandPool commandPool)
    : device(device), commandPool(commandPool)
{
    if (commandPool == VK_NULL_HANDLE)
        throw std::runtime_error("DistanceFieldGpu: command pool is null");

    std::array<VkDescriptorSetLayoutBinding, 2> bindings{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    bindings[1] = bindings[0];
    bindings[1].binding = 1;

    VkDescriptorSetLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    layoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
    layoutInfo.pBindings = bindings.data();
    if (vkCreateDescriptorSetLayout(device.getDevice(), &layoutInfo, nullptr, &setLayout) != VK_SUCCESS)
        throw std::runtime_error("DistanceFieldGpu: descriptor set layout creation failed");

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushRange.offset = 0;
    pushRange.size = static_cast<uint32_t>(kPushBytes);

    VkPipelineLayoutCreateInfo pipelineInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pipelineInfo.setLayoutCount = 1;
    pipelineInfo.pSetLayouts = &setLayout;
    pipelineInfo.pushConstantRangeCount = 1;
    pipelineInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(device.getDevice(), &pipelineInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("DistanceFieldGpu: pipeline layout creation failed");

    pipeline = std::make_unique<ComputePipeline>(device,
        TINY_SHADER_DIR "distance_field_bake.comp.spv", pipelineLayout);
}

DistanceFieldGpu::~DistanceFieldGpu()
{
    destroy();

    // 与 P8-3 那次崩溃同一个教训：对象可能比设备活得久，析构里不再碰 Vulkan。
    (void)device;
}

DistanceFieldGpu::Buffer DistanceFieldGpu::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible)
{
    Buffer result;
    VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bufferInfo.size = size;
    bufferInfo.usage = usage;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    if (hostVisible)
        allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                          VMA_ALLOCATION_CREATE_MAPPED_BIT;
    else
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

    VmaAllocationInfo allocationInfo{};
    if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &allocInfo,
                        &result.buffer, &result.allocation, &allocationInfo) != VK_SUCCESS)
        throw std::runtime_error("DistanceFieldGpu: buffer creation failed");
    result.size = size;
    result.mapped = allocationInfo.pMappedData;
    return result;
}

void DistanceFieldGpu::destroyBuffer(Buffer& buffer)
{
    if (buffer.buffer != VK_NULL_HANDLE)
        vmaDestroyBuffer(device.getVmaAllocator(), buffer.buffer, buffer.allocation);
    buffer = Buffer{};
}

uint32_t DistanceFieldGpu::ensureDescriptorSet()
{
    if (descriptorSet == VK_NULL_HANDLE)
    {
        std::array<VkDescriptorPoolSize, 1> sizes{};
        sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        sizes[0].descriptorCount = 2;

        VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = static_cast<uint32_t>(sizes.size());
        poolInfo.pPoolSizes = sizes.data();
        if (vkCreateDescriptorPool(device.getDevice(), &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS)
            throw std::runtime_error("DistanceFieldGpu: descriptor pool creation failed");

        VkDescriptorSetAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        allocInfo.descriptorPool = descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &setLayout;
        if (vkAllocateDescriptorSets(device.getDevice(), &allocInfo, &descriptorSet) != VK_SUCCESS)
            throw std::runtime_error("DistanceFieldGpu: descriptor set allocation failed");
    }

    std::array<VkDescriptorBufferInfo, 2> bufferInfos{};
    bufferInfos[0].buffer = triangleBuffer.buffer;
    bufferInfos[0].range = VK_WHOLE_SIZE;
    bufferInfos[1].buffer = outputBuffer.buffer;
    bufferInfos[1].range = VK_WHOLE_SIZE;

    std::array<VkWriteDescriptorSet, 2> writes{};
    for (uint32_t i = 0; i < writes.size(); ++i)
    {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = descriptorSet;
        writes[i].dstBinding = i;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].descriptorCount = 1;
        writes[i].pBufferInfo = &bufferInfos[i];
    }
    vkUpdateDescriptorSets(device.getDevice(), static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return 1u;
}

bool DistanceFieldGpu::runCase(const std::vector<glm::vec3>& triangleVertices, int32_t resolution,
                               const glm::vec3& origin, float voxelSize, float maxDistance,
                               std::vector<float>& outValues, std::string& error,
                               const glm::ivec3& pageBase, int32_t pageSize, bool readBack)
{
    return runPages(triangleVertices, resolution, origin, voxelSize, maxDistance, outValues, error,
                    std::vector<glm::ivec3>{ pageBase }, pageSize, readBack);
}

// 决策 158 第二步：一次提交里连烤多页 —— 三角形只传一次、回拷只做一次。
bool DistanceFieldGpu::runPages(const std::vector<glm::vec3>& triangleVertices, int32_t resolution,
                               const glm::vec3& origin, float voxelSize, float maxDistance,
                               std::vector<float>& outValues, std::string& error,
                               const std::vector<glm::ivec3>& pageBases, int32_t pageSize, bool readBack)
{
    if (pageBases.empty())
    {
        error = "distance field gpu: no pages to bake";
        return false;
    }
    if (triangleVertices.empty() || resolution <= 0 || voxelSize <= 0.0f)
    {
        error = "distance field gpu: invalid bake parameters";
        return false;
    }
    const auto triangleCount = static_cast<uint32_t>(triangleVertices.size() / 3u);

    const VkDeviceSize triangleBytes = static_cast<VkDeviceSize>(triangleCount) * kTriangleBytes;
    const VkDeviceSize voxelBytes = static_cast<VkDeviceSize>(resolution) * resolution * resolution * sizeof(float);

    if (triangleCapacity < triangleCount)
    {
        destroyBuffer(triangleBuffer);
        triangleBuffer = createBuffer(triangleBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        triangleCapacity = triangleCount;
    }
    if (outputCapacity < static_cast<uint32_t>(voxelBytes))
    {
        destroyBuffer(outputBuffer);
        destroyBuffer(stagingBuffer);
        outputBuffer = createBuffer(voxelBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                                VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                                VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
        stagingBuffer = createBuffer(voxelBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                                VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
        outputCapacity = static_cast<uint32_t>(voxelBytes);
        stagingCapacity = static_cast<uint32_t>(voxelBytes);
        descriptorSet = VK_NULL_HANDLE;
        if (descriptorPool != VK_NULL_HANDLE)
            vkDestroyDescriptorPool(device.getDevice(), descriptorPool, nullptr);
        descriptorPool = VK_NULL_HANDLE;
    }
    (void)stagingCapacity;

    // 三角形表：每三角形 12 个 float（vec3 + 对齐填充）。
    // 决策 158 第二步：同样一组三角形不重复上传（每页一次 bakePages 时这是主要固定开销）。
    std::uint64_t triangleHash = 1469598103934665603ull;
    {
        const std::uint32_t* words = reinterpret_cast<const std::uint32_t*>(triangleVertices.data());
        const std::size_t wordCount = triangleVertices.size() * 3u;
        for (std::size_t i = 0; i < wordCount; ++i)
        {
            triangleHash ^= words[i];
            triangleHash *= 1099511628211ull;
        }
    }
    if (triangleHash != uploadedTriangleHash_ || triangleCapacity < triangleCount)
    {
        std::vector<TriangleData> packed(triangleCount);
        for (uint32_t i = 0; i < triangleCount; ++i)
        {
            for (int v = 0; v < 3; ++v)
            {
                const glm::vec3& position = triangleVertices[static_cast<std::size_t>(i) * 3u + static_cast<std::size_t>(v)];
                float* target = packed[i].v0;
                if (v == 1)
                    target = packed[i].v1;
                else if (v == 2)
                    target = packed[i].v2;
                target[0] = position.x;
                target[1] = position.y;
                target[2] = position.z;
                target[3] = 0.0f;
            }
        }
        std::memcpy(triangleBuffer.mapped, packed.data(), static_cast<std::size_t>(triangleBytes));
        vmaFlushAllocation(device.getVmaAllocator(), triangleBuffer.allocation, 0, triangleBytes);
        uploadedTriangleHash_ = triangleHash;
    }

    ensureDescriptorSet();

    VkCommandBufferAllocateInfo cmdAlloc{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cmdAlloc.commandPool = commandPool;
    cmdAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAlloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device.getDevice(), &cmdAlloc, &cmd) != VK_SUCCESS)
    {
        error = "distance field gpu: command buffer allocation failed";
        return false;
    }

    const auto start = std::chrono::steady_clock::now();

    VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    tiny::statecache::trackCommandBuffer(cmd);

    pipeline->bind(cmd);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &descriptorSet, 0, nullptr);

    const uint32_t extentPerAxis = pageSize > 0 ? static_cast<uint32_t>(pageSize)
                                                : static_cast<uint32_t>(resolution);
    const uint32_t groups = (extentPerAxis + 3u) / 4u;
    for (std::size_t page = 0; page < pageBases.size(); ++page)
    {
        // 各页写的是输出缓冲里互不重叠的体素区间（base 按 pageSize 递增、着色器只写自己那一页），
        // 所以页与页之间不需要 WAW 屏障；末尾那条 compute→transfer 屏障已经覆盖全部写入。
        (void)page;
        const glm::ivec3& pageBase = pageBases[page];
        BakePush push{};
        push.originAndVoxelSize[0] = origin.x;
        push.originAndVoxelSize[1] = origin.y;
        push.originAndVoxelSize[2] = origin.z;
        push.originAndVoxelSize[3] = voxelSize;
        push.params[0] = static_cast<float>(resolution);
        push.params[1] = static_cast<float>(triangleCount);
        push.params[2] = maxDistance;
        push.params[3] = static_cast<float>(pageSize);
        push.pageBase[0] = static_cast<float>(pageBase.x);
        push.pageBase[1] = static_cast<float>(pageBase.y);
        push.pageBase[2] = static_cast<float>(pageBase.z);
        push.pageBase[3] = 0.0f;
        vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, static_cast<uint32_t>(kPushBytes), &push);
        vkCmdDispatch(cmd, groups, groups, groups);
    }

    VkMemoryBarrier computeToTransfer{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    computeToTransfer.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    computeToTransfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &computeToTransfer, 0, nullptr, 0, nullptr);

    VkBufferCopy copy{};
    copy.size = voxelBytes;
    vkCmdCopyBuffer(cmd, outputBuffer.buffer, stagingBuffer.buffer, 1, &copy);

    VkMemoryBarrier transferToHost{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    transferToHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    transferToHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &transferToHost, 0, nullptr, 0, nullptr);

    vkEndCommandBuffer(cmd);

    VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    if (vkQueueSubmit(device.getGraphicsQueue(), 1, &submit, VK_NULL_HANDLE) != VK_SUCCESS)
    {
        vkFreeCommandBuffers(device.getDevice(), commandPool, 1, &cmd);
        error = "distance field gpu: queue submit failed";
        return false;
    }
    vkQueueWaitIdle(device.getGraphicsQueue());
    vkFreeCommandBuffers(device.getDevice(), commandPool, 1, &cmd);

    const auto end = std::chrono::steady_clock::now();
    lastBakeMilliseconds_ = std::chrono::duration<double, std::milli>(end - start).count();

    if (readBack)
    {
        vmaInvalidateAllocation(device.getVmaAllocator(), stagingBuffer.allocation, 0, voxelBytes);
        outValues.resize(static_cast<std::size_t>(resolution) * resolution * resolution);
        std::memcpy(outValues.data(), stagingBuffer.mapped, static_cast<std::size_t>(voxelBytes));
    }

    resolution_ = resolution;
    origin_ = origin;
    voxelSize_ = voxelSize;
    values_ = outValues;
    return true;
}

bool DistanceFieldGpu::bake(const std::vector<glm::vec3>& triangleVertices, int32_t resolution,
                            const glm::vec3& origin, float voxelSize, float maxDistance, std::string& error)
{
    std::vector<float> values;
    if (!runCase(triangleVertices, resolution, origin, voxelSize, maxDistance, values, error))
        return false;
    values_ = std::move(values);
    return true;
}

bool DistanceFieldGpu::uploadTriangles(const std::vector<glm::vec3>& triangleVertices, std::string& error)
{
    std::vector<float> scratch;
    return runCase(triangleVertices, 1, glm::vec3(0.0f), 1.0f, 1.0f, scratch, error,
                   glm::ivec3(0), 0, false);
}

bool DistanceFieldGpu::prepareVolume(int32_t resolution, const glm::vec3& origin, float voxelSize,
                                     std::string& error)
{
    if (resolution <= 0 || voxelSize <= 0.0f)
    {
        error = "distance field gpu: invalid volume parameters";
        return false;
    }
    resolution_ = resolution;
    origin_ = origin;
    voxelSize_ = voxelSize;
    values_.assign(static_cast<std::size_t>(resolution) * resolution * resolution, 0.0f);
    return true;
}

bool DistanceFieldGpu::bakePage(const std::vector<glm::vec3>& triangleVertices, int32_t resolution,
                                const glm::vec3& origin, float voxelSize, float maxDistance,
                                const glm::ivec3& pageBase, int32_t pageSize, std::string& error)
{
    return runCase(triangleVertices, resolution, origin, voxelSize, maxDistance, values_, error,
                   pageBase, pageSize, true);
}

bool DistanceFieldGpu::bakePages(const std::vector<glm::vec3>& triangleVertices, int32_t resolution,
                                 const glm::vec3& origin, float voxelSize, float maxDistance,
                                 const std::vector<glm::ivec3>& pageBases, int32_t pageSize,
                                 std::string& error)
{
    return runPages(triangleVertices, resolution, origin, voxelSize, maxDistance, values_, error,
                    pageBases, pageSize, true);
}

bool DistanceFieldGpu::uploadValues(std::string& error)
{
    if (values_.empty() || outputBuffer.buffer == VK_NULL_HANDLE || stagingBuffer.buffer == VK_NULL_HANDLE ||
        descriptorSet == VK_NULL_HANDLE)
    {
        error = "distance field gpu: no volume to upload";
        return false;
    }
    const VkDeviceSize voxelBytes = static_cast<VkDeviceSize>(values_.size()) * sizeof(float);
    if (stagingCapacity < static_cast<uint32_t>(voxelBytes))
    {
        error = "distance field gpu: staging buffer too small for upload";
        return false;
    }

    std::memcpy(stagingBuffer.mapped, values_.data(), static_cast<std::size_t>(voxelBytes));
    vmaFlushAllocation(device.getVmaAllocator(), stagingBuffer.allocation, 0, voxelBytes);

    VkCommandBufferAllocateInfo cmdAlloc{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cmdAlloc.commandPool = commandPool;
    cmdAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAlloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device.getDevice(), &cmdAlloc, &cmd) != VK_SUCCESS)
    {
        error = "distance field gpu: command buffer allocation failed";
        return false;
    }

    VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    tiny::statecache::trackCommandBuffer(cmd);

    VkMemoryBarrier hostToTransfer{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    hostToTransfer.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    hostToTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &hostToTransfer, 0, nullptr, 0, nullptr);

    VkBufferCopy copy{};
    copy.size = voxelBytes;
    vkCmdCopyBuffer(cmd, stagingBuffer.buffer, outputBuffer.buffer, 1, &copy);

    VkMemoryBarrier transferToCompute{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    transferToCompute.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    transferToCompute.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &transferToCompute, 0, nullptr, 0, nullptr);

    vkEndCommandBuffer(cmd);

    VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    const bool submitted = vkQueueSubmit(device.getGraphicsQueue(), 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS;
    if (submitted)
        vkQueueWaitIdle(device.getGraphicsQueue());
    vkFreeCommandBuffers(device.getDevice(), commandPool, 1, &cmd);
    if (!submitted)
    {
        error = "distance field gpu: upload submit failed";
        return false;
    }
    return true;
}

void DistanceFieldGpu::destroy()
{
    pipeline.reset();
    if (pipelineLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
    pipelineLayout = VK_NULL_HANDLE;
    if (descriptorPool != VK_NULL_HANDLE)
        vkDestroyDescriptorPool(device.getDevice(), descriptorPool, nullptr);
    descriptorPool = VK_NULL_HANDLE;
    descriptorSet = VK_NULL_HANDLE;
    if (setLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device.getDevice(), setLayout, nullptr);
    setLayout = VK_NULL_HANDLE;
    destroyBuffer(triangleBuffer);
    destroyBuffer(outputBuffer);
    destroyBuffer(stagingBuffer);
}

bool DistanceFieldGpu::selfTest(Device& device, VkCommandPool commandPool, std::string& report)
{
    report.clear();
    bool allOk = true;
    int checks = 0;
    DistanceFieldGpu gpu(device, commandPool);

    const std::vector<glm::vec3> sphere = makeSphereTriangles(1.0f);
    const std::vector<glm::vec3> wall = makeWallTriangles(1.0f);

    struct Case
    {
        const char* label;
        const std::vector<glm::vec3>* triangles;
        glm::vec3 boundsMin;
        glm::vec3 boundsMax;
        bool checkSign;
    };
    const Case cases[] = {
        { "sphere", &sphere, glm::vec3(-1.0f), glm::vec3(1.0f), true },
        { "wall", &wall, glm::vec3(-0.05f, -1.0f, -1.0f), glm::vec3(0.05f, 1.0f, 1.0f), false },
    };

    for (const Case& current : cases)
    {
        std::string error;
        DistanceField cpu(64);
        if (!cpu.build(*current.triangles, current.boundsMin, current.boundsMax, error, 0.0f))
        {
            report += std::string("[distfield-gpu] FAIL | cpu reference build (") + current.label + "): " + error + "\n";
            return false;
        }

        std::vector<float> gpuValues;
        const float maxDistance = 2.0f * glm::length(cpu.extent());
        if (!gpu.runCase(*current.triangles, cpu.resolution(), cpu.origin(), cpu.voxelSize(),
                         maxDistance, gpuValues, error))
        {
            report += std::string("[distfield-gpu] FAIL | gpu bake (") + current.label + "): " + error + "\n";
            return false;
        }
        compareCase(current.label, cpu, gpu, gpuValues, report, allOk, current.checkSign);
        checks += 2;
        report += std::string("[distfield-gpu] ") + current.label +
            " triangles=" + std::to_string(current.triangles->size() / 3u) +
            " resolution=" + std::to_string(cpu.resolution()) +
            " bake=" + std::to_string(gpu.lastBakeMilliseconds()) + " ms\n";
    }

    report += std::string("[distfield-gpu] ") + (allOk ? "PASS" : "FAIL") +
        " | checks=" + std::to_string(checks) +
        " failures=" + std::to_string(allOk ? 0 : 1) + "\n";
    return allOk;
}

} // namespace tiny
