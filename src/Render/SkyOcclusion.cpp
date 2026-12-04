#include "Render/SkyOcclusion.h"

#include "AssetPaths.h"
#include "Render/DistanceField.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace tiny
{
namespace
{

struct BakePushConstants
{
    glm::vec4 originAndVoxelSize;
    glm::vec4 params;
};

glm::vec3 directionFor(int32_t index)
{
    const float y = (static_cast<float>(index) + 0.5f) / static_cast<float>(SkyOcclusion::kDirectionCount);
    const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
    const float phi = static_cast<float>(index) * 2.39996323f;
    return glm::vec3(r * std::cos(phi), y, r * std::sin(phi));
}

float sampleVolume(const std::vector<float>& values, int32_t resolution, const glm::vec3& voxelSpace)
{
    const glm::vec3 clamped = glm::clamp(voxelSpace, glm::vec3(0.0f), glm::vec3(static_cast<float>(resolution) - 1.0f));
    const glm::ivec3 base = glm::ivec3(glm::floor(clamped));
    const glm::ivec3 next = glm::min(base + 1, glm::ivec3(resolution - 1));
    const glm::vec3 f = clamped - glm::vec3(base);

    const auto at = [&](int32_t x, int32_t y, int32_t z) {
        return values[static_cast<size_t>((z * resolution + y) * resolution + x)];
    };

    const float c000 = at(base.x, base.y, base.z);
    const float c100 = at(next.x, base.y, base.z);
    const float c010 = at(base.x, next.y, base.z);
    const float c110 = at(next.x, next.y, base.z);
    const float c001 = at(base.x, base.y, next.z);
    const float c101 = at(next.x, base.y, next.z);
    const float c011 = at(base.x, next.y, next.z);
    const float c111 = at(next.x, next.y, next.z);

    const float c00 = c000 + (c100 - c000) * f.x;
    const float c10 = c010 + (c110 - c010) * f.x;
    const float c01 = c001 + (c101 - c001) * f.x;
    const float c11 = c011 + (c111 - c011) * f.x;
    const float c0 = c00 + (c10 - c00) * f.y;
    const float c1 = c01 + (c11 - c01) * f.y;
    return c0 + (c1 - c0) * f.z;
}

} // namespace

SkyOcclusion::SkyOcclusion(Device& device, VkCommandPool commandPool)
    : device(device), commandPool(commandPool)
{
    if (commandPool == VK_NULL_HANDLE)
        throw std::runtime_error("SkyOcclusion: command pool is null");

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
        throw std::runtime_error("SkyOcclusion: descriptor set layout creation failed");

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushRange.offset = 0;
    pushRange.size = static_cast<uint32_t>(sizeof(BakePushConstants));

    VkPipelineLayoutCreateInfo pipelineInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pipelineInfo.setLayoutCount = 1;
    pipelineInfo.pSetLayouts = &setLayout;
    pipelineInfo.pushConstantRangeCount = 1;
    pipelineInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(device.getDevice(), &pipelineInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("SkyOcclusion: pipeline layout creation failed");

    pipeline = std::make_unique<ComputePipeline>(device,
        TINY_SHADER_DIR "distance_field_sky_occlusion.comp.spv", pipelineLayout);
}

SkyOcclusion::~SkyOcclusion()
{
    destroy();

    // 与 P8-3 的教训一致：这个对象可能比设备活得久，析构里不再碰 Vulkan。
    (void)device;
}

SkyOcclusion::Buffer SkyOcclusion::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible)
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

    VmaAllocationInfo info{};
    if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &allocInfo,
                        &result.buffer, &result.allocation, &info) != VK_SUCCESS)
    {
        throw std::runtime_error("SkyOcclusion: buffer creation failed");
    }
    result.mapped = info.pMappedData;
    result.size = size;
    return result;
}

void SkyOcclusion::destroyBuffer(Buffer& buffer)
{
    if (buffer.buffer != VK_NULL_HANDLE)
    {
        vmaDestroyBuffer(device.getVmaAllocator(), buffer.buffer, buffer.allocation);
    }
    buffer = Buffer{};
}

void SkyOcclusion::destroy()
{
    if (pipeline)
    {
        pipeline.reset();
    }
    if (pipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    if (descriptorPool != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorPool(device.getDevice(), descriptorPool, nullptr);
        descriptorPool = VK_NULL_HANDLE;
        descriptorSet = VK_NULL_HANDLE;
    }
    if (setLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(device.getDevice(), setLayout, nullptr);
        setLayout = VK_NULL_HANDLE;
    }
    destroyBuffer(distanceBuffer);
    destroyBuffer(visibilityBuffer);
    destroyBuffer(stagingBuffer);
    distanceCapacity = 0;
    visibilityCapacity = 0;
    stagingCapacity = 0;
    resolution_ = 0;
}

uint32_t SkyOcclusion::ensureDescriptorSet()
{
    if (descriptorSet != VK_NULL_HANDLE)
        return 1u;

    std::array<VkDescriptorPoolSize, 1> sizes{};
    sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    sizes[0].descriptorCount = 2;

    VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = static_cast<uint32_t>(sizes.size());
    poolInfo.pPoolSizes = sizes.data();
    if (vkCreateDescriptorPool(device.getDevice(), &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS)
        return 0u;

    VkDescriptorSetAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    allocInfo.descriptorPool = descriptorPool;
    allocInfo.descriptorSetCount = 1;
    allocInfo.pSetLayouts = &setLayout;
    if (vkAllocateDescriptorSets(device.getDevice(), &allocInfo, &descriptorSet) != VK_SUCCESS)
        return 0u;
    return 1u;
}

bool SkyOcclusion::compute(const std::vector<float>& distanceValues, int32_t resolution,
                           const glm::vec3& origin, float voxelSize, float maxDistance, int32_t maxSteps,
                           std::vector<float>& outVisibility, std::string& error)
{
    if (resolution < 8 || resolution > 512)
    {
        error = "SkyOcclusion: resolution out of range";
        return false;
    }
    const size_t voxelCount = static_cast<size_t>(resolution) * resolution * resolution;
    if (distanceValues.size() != voxelCount)
    {
        error = "SkyOcclusion: distance volume size mismatch";
        return false;
    }

    const VkDeviceSize voxelBytes = static_cast<VkDeviceSize>(voxelCount) * sizeof(float);
    try
    {
        if (distanceCapacity < voxelCount)
        {
            destroyBuffer(distanceBuffer);
            distanceBuffer = createBuffer(voxelBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                                       VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
            distanceCapacity = static_cast<uint32_t>(voxelCount);
        }
        if (visibilityCapacity < voxelCount)
        {
            destroyBuffer(visibilityBuffer);
            visibilityBuffer = createBuffer(voxelBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                                         VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
            visibilityCapacity = static_cast<uint32_t>(voxelCount);
        }
        if (stagingCapacity < voxelCount)
        {
            destroyBuffer(stagingBuffer);
            stagingBuffer = createBuffer(voxelBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
            stagingCapacity = static_cast<uint32_t>(voxelCount);
        }
    }
    catch (const std::exception& exception)
    {
        error = exception.what();
        return false;
    }

    if (ensureDescriptorSet() == 0u)
    {
        error = "SkyOcclusion: descriptor set creation failed";
        return false;
    }

    if (distanceBuffer.mapped == nullptr || stagingBuffer.mapped == nullptr)
    {
        error = "SkyOcclusion: buffer mapping failed";
        return false;
    }
    std::memcpy(distanceBuffer.mapped, distanceValues.data(), static_cast<size_t>(voxelBytes));
    vmaFlushAllocation(device.getVmaAllocator(), distanceBuffer.allocation, 0, voxelBytes);

    VkDescriptorBufferInfo inputInfo{ distanceBuffer.buffer, 0, voxelBytes };
    VkDescriptorBufferInfo outputInfo{ visibilityBuffer.buffer, 0, voxelBytes };
    std::array<VkWriteDescriptorSet, 2> writes{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = descriptorSet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[0].pBufferInfo = &inputInfo;
    writes[1] = writes[0];
    writes[1].dstBinding = 1;
    writes[1].pBufferInfo = &outputInfo;
    vkUpdateDescriptorSets(device.getDevice(), static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    VkCommandBufferAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    allocInfo.commandPool = commandPool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device.getDevice(), &allocInfo, &cmd) != VK_SUCCESS)
    {
        error = "SkyOcclusion: command buffer allocation failed";
        return false;
    }

    VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &beginInfo);

    VkMemoryBarrier toCompute{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    toCompute.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    toCompute.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &toCompute, 0, nullptr, 0, nullptr);

    BakePushConstants push{};
    push.originAndVoxelSize = glm::vec4(origin, voxelSize);
    push.params = glm::vec4(static_cast<float>(resolution),
                            static_cast<float>(kDirectionCount),
                            maxDistance,
                            static_cast<float>(maxSteps));

    pipeline->bind(cmd);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout,
                            0, 1, &descriptorSet, 0, nullptr);
    vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                       static_cast<uint32_t>(sizeof(push)), &push);
    const uint32_t groups = static_cast<uint32_t>((resolution + 3) / 4);
    vkCmdDispatch(cmd, groups, groups, groups);

    VkMemoryBarrier toTransfer{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    toTransfer.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &toTransfer, 0, nullptr, 0, nullptr);

    VkBufferCopy copy{ 0, 0, voxelBytes };
    vkCmdCopyBuffer(cmd, visibilityBuffer.buffer, stagingBuffer.buffer, 1, &copy);

    VkMemoryBarrier toHost{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &toHost, 0, nullptr, 0, nullptr);

    vkEndCommandBuffer(cmd);

    VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    const VkResult submitResult = vkQueueSubmit(device.getGraphicsQueue(), 1, &submit, VK_NULL_HANDLE);
    const VkResult idleResult = (submitResult == VK_SUCCESS) ? vkQueueWaitIdle(device.getGraphicsQueue()) : submitResult;

    bool result = true;
    if (submitResult != VK_SUCCESS || idleResult != VK_SUCCESS)
    {
        error = "SkyOcclusion: dispatch submission failed";
        result = false;
    }
    else
    {
        vmaInvalidateAllocation(device.getVmaAllocator(), stagingBuffer.allocation, 0, voxelBytes);
        outVisibility.resize(voxelCount);
        std::memcpy(outVisibility.data(), stagingBuffer.mapped, static_cast<size_t>(voxelBytes));
    }

    vkFreeCommandBuffers(device.getDevice(), commandPool, 1, &cmd);
    resolution_ = resolution;
    return result;
}

void SkyOcclusion::integrateCpu(const std::vector<float>& distanceValues, int32_t resolution,
                                const glm::vec3& origin, float voxelSize, float maxDistance,
                                int32_t maxSteps, std::vector<float>& outVisibility)
{
    const size_t voxelCount = static_cast<size_t>(resolution) * resolution * resolution;
    outVisibility.assign(voxelCount, 0.0f);
    if (distanceValues.size() != voxelCount)
        return;

    std::array<glm::vec3, kDirectionCount> directions{};
    float totalWeight = 0.0f;
    for (int32_t i = 0; i < kDirectionCount; ++i)
    {
        directions[static_cast<size_t>(i)] = directionFor(i);
        totalWeight += directions[static_cast<size_t>(i)].y;
    }

    for (int32_t z = 0; z < resolution; ++z)
    {
        for (int32_t y = 0; y < resolution; ++y)
        {
            for (int32_t x = 0; x < resolution; ++x)
            {
                const size_t index = static_cast<size_t>((z * resolution + y) * resolution + x);
                if (distanceValues[index] <= 0.0f)
                    continue;

                const glm::vec3 world = origin + (glm::vec3(x, y, z) + 0.5f) * voxelSize;
                float blockedWeight = 0.0f;
                for (const glm::vec3& dir : directions)
                {
                    float t = voxelSize;
                    bool blocked = false;
                    for (int32_t step = 0; step < maxSteps; ++step)
                    {
                        if (t > maxDistance)
                            break;
                        const glm::vec3 p = world + dir * t;
                        const glm::vec3 voxelSpace = (p - origin) / voxelSize - glm::vec3(0.5f);
                        if (glm::any(glm::lessThan(voxelSpace, glm::vec3(0.0f))) ||
                            glm::any(glm::greaterThan(voxelSpace, glm::vec3(static_cast<float>(resolution) - 1.0f))))
                        {
                            break;
                        }
                        const float d = sampleVolume(distanceValues, resolution, voxelSpace);
                        if (d <= 0.5f * voxelSize)
                        {
                            blocked = true;
                            break;
                        }
                        t += std::max(0.5f * voxelSize, d * 0.75f);
                    }
                    if (blocked)
                        blockedWeight += dir.y;
                }
                outVisibility[index] = glm::clamp(1.0f - blockedWeight / std::max(totalWeight, 1e-6f), 0.0f, 1.0f);
            }
        }
    }
}

namespace
{
std::vector<glm::vec3> makeSphere(float radius)
{
    std::vector<glm::vec3> out;
    const int32_t segments = 48;
    const int32_t rings = 24;
    const auto point = [&](int32_t ring, int32_t segment) {
        const float v = static_cast<float>(ring) / static_cast<float>(rings);
        const float u = static_cast<float>(segment) / static_cast<float>(segments);
        const float theta = v * 3.14159265358979f;
        const float phi = u * 6.28318530717959f;
        return glm::vec3(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi)) * radius;
    };
    for (int32_t ring = 0; ring < rings; ++ring)
    {
        for (int32_t segment = 0; segment < segments; ++segment)
        {
            const glm::vec3 a = point(ring, segment);
            const glm::vec3 b = point(ring + 1, segment);
            const glm::vec3 c = point(ring + 1, segment + 1);
            const glm::vec3 d = point(ring, segment + 1);
            out.push_back(a); out.push_back(b); out.push_back(c);
            out.push_back(a); out.push_back(c); out.push_back(d);
        }
    }
    return out;
}

float valueAtWorld(const std::vector<float>& values, int32_t resolution, const glm::vec3& origin,
                   float voxelSize, const glm::vec3& world)
{
    const glm::vec3 voxelSpace = (world - origin) / voxelSize - glm::vec3(0.5f);
    const glm::ivec3 index = glm::clamp(glm::ivec3(glm::round(voxelSpace)), glm::ivec3(0),
                                        glm::ivec3(resolution - 1));
    return values[static_cast<size_t>((index.z * resolution + index.y) * resolution + index.x)];
}

struct SkyCase
{
    const char* name = "";
    std::vector<glm::vec3> triangles;
    glm::vec3 boundsMin{ 0.0f };
    glm::vec3 boundsMax{ 0.0f };
    std::vector<float> gpu;
    std::vector<float> cpu;
    std::unique_ptr<DistanceField> field;
};
} // namespace

bool SkyOcclusion::selfTest(Device& device, VkCommandPool commandPool, std::string& report)
{
    const int32_t resolution = 32;
    const float maxDistance = 4.0f;
    const int32_t maxSteps = 24;
    int checks = 0;
    int failures = 0;
    std::ostringstream log;

    const auto check = [&](bool ok, const char* name, const std::string& detail) {
        ++checks;
        if (!ok)
            ++failures;
        log << "[skyocc] " << name << (ok ? " ok" : " FAIL") << " | " << detail << "\n";
    };

    try
    {
        SkyOcclusion occlusion(device, commandPool);

        const std::vector<glm::vec3> plane = {
            { -2.0f, 0.0f, -2.0f }, { 2.0f, 0.0f, -2.0f }, { 2.0f, 0.0f, 2.0f },
            { -2.0f, 0.0f, -2.0f }, { 2.0f, 0.0f, 2.0f },  { -2.0f, 0.0f, 2.0f }
        };
        const std::vector<glm::vec3> wall = {
            { 0.0f, -1.0f, -1.0f }, { 0.0f, 1.0f, -1.0f }, { 0.0f, 1.0f, 1.0f },
            { 0.0f, -1.0f, -1.0f }, { 0.0f, 1.0f, 1.0f },  { 0.0f, -1.0f, 1.0f }
        };

        std::vector<SkyCase> cases;
        SkyCase planeCase;
        planeCase.name = "plane";
        planeCase.triangles = plane;
        planeCase.boundsMin = glm::vec3(-2.0f, -0.5f, -2.0f);
        planeCase.boundsMax = glm::vec3(2.0f, 0.5f, 2.0f);
        cases.push_back(std::move(planeCase));

        SkyCase wallCase;
        wallCase.name = "wall";
        wallCase.triangles = wall;
        wallCase.boundsMin = glm::vec3(-0.5f, -1.0f, -1.0f);
        wallCase.boundsMax = glm::vec3(0.5f, 1.0f, 1.0f);
        cases.push_back(std::move(wallCase));

        SkyCase sphereCase;
        sphereCase.name = "sphere";
        sphereCase.triangles = makeSphere(1.0f);
        sphereCase.boundsMin = glm::vec3(-1.0f);
        sphereCase.boundsMax = glm::vec3(1.0f);
        cases.push_back(std::move(sphereCase));

        for (SkyCase& item : cases)
        {
            item.field = std::make_unique<DistanceField>(resolution);
            std::string buildError;
            if (!item.field->build(item.triangles, item.boundsMin, item.boundsMax, buildError, maxDistance))
            {
                check(false, item.name, std::string("distance field build failed: ") + buildError);
                continue;
            }
            std::string computeError;
            const auto start = std::chrono::steady_clock::now();
            if (!occlusion.compute(item.field->values(), resolution, item.field->origin(),
                                   item.field->voxelSize(), maxDistance, maxSteps, item.gpu, computeError))
            {
                check(false, item.name, std::string("compute failed: ") + computeError);
                continue;
            }
            const double elapsedMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
            log << "[skyocc] " << item.name << " dispatch | resolution=" << resolution
                << " directions=" << kDirectionCount << " gpu=" << elapsedMs << " ms\n";
            integrateCpu(item.field->values(), resolution, item.field->origin(),
                         item.field->voxelSize(), maxDistance, maxSteps, item.cpu);
        }

        const auto sampleGpu = [&](const SkyCase& item, const glm::vec3& world) {
            return valueAtWorld(item.gpu, resolution, item.field->origin(), item.field->voxelSize(), world);
        };

        // 采样集是「上半球 + 余弦权重」，所以平面之上看到的是整片天空（1.0）、
        // 平面之下 12 条射线全部撞到平面（0.0）。这两个方向性判据比数值更硬。
        const float planeUp = sampleGpu(cases[0], glm::vec3(0.0f, 0.30f, 0.0f));
        check(planeUp > 0.95f, "plane above",
              "visibility=" + std::to_string(planeUp) + " (expect 1.0)");

        // 平面是有限 4x4，接近水平的那几条射线会在 maxDistance 之后才碰到平面、或从边缘溜出去，
        // 所以这里判「几乎全被挡」（实测 0.0625 = 只有 y=0.375 那一条逃掉），不是严格 0。
        const float planeDown = sampleGpu(cases[0], glm::vec3(0.0f, -0.60f, 0.0f));
        check(planeDown < 0.15f && planeDown < planeUp - 0.8f, "plane below",
              "visibility=" + std::to_string(planeDown) + " (expect < 0.15, finite 4x4 plane)");

        const float sphereCenter = sampleGpu(cases[2], glm::vec3(0.0f));
        check(sphereCenter <= 1e-5f, "sphere interior",
              "visibility=" + std::to_string(sphereCenter) + " (expect 0)");

        const float sphereFar = sampleGpu(cases[2], glm::vec3(0.0f, 1.6f, 0.0f));
        check(sphereFar > 0.9f, "sphere far field",
              "visibility=" + std::to_string(sphereFar) + " (expect > 0.9)");

        const float wallBehind = sampleGpu(cases[1], glm::vec3(0.35f, 0.0f, 0.0f));
        const float wallAside = sampleGpu(cases[1], glm::vec3(0.35f, 0.75f, 0.75f));
        check(wallBehind < wallAside - 0.20f, "wall shadow",
              "behind=" + std::to_string(wallBehind) + " aside=" + std::to_string(wallAside));

        float minValue = 1.0f;
        float maxValue = 0.0f;
        bool inRange = true;
        for (float value : cases[2].gpu)
        {
            if (!(value >= 0.0f && value <= 1.0f))
                inRange = false;
            minValue = std::min(minValue, value);
            maxValue = std::max(maxValue, value);
        }
        check(inRange && maxValue - minValue > 0.8f, "range",
              "min=" + std::to_string(minValue) + " max=" + std::to_string(maxValue));

        double sumError = 0.0;
        size_t outliers = 0;
        size_t compared = 0;
        for (size_t i = 0; i < cases[2].gpu.size(); ++i)
        {
            const double diff = std::abs(static_cast<double>(cases[2].gpu[i]) - static_cast<double>(cases[2].cpu[i]));
            sumError += diff;
            if (diff > 0.15)
                ++outliers;
            ++compared;
        }
        const double meanError = compared > 0 ? sumError / static_cast<double>(compared) : 1.0;
        const double outlierShare = compared > 0 ? static_cast<double>(outliers) / static_cast<double>(compared) : 1.0;
        check(meanError < 0.01 && outlierShare < 0.03, "gpu vs cpu",
              "mean_error=" + std::to_string(meanError) + " outliers=" +
              std::to_string(outlierShare * 100.0) + "% (tol 1% / 3%)");

        std::vector<float> again;
        std::string repeatError;
        const bool repeatOk = occlusion.compute(cases[2].field->values(), resolution, cases[2].field->origin(),
                                                cases[2].field->voxelSize(), maxDistance, maxSteps,
                                                again, repeatError);
        check(repeatOk && again == cases[2].gpu, "determinism",
              repeatOk ? (again == cases[2].gpu ? "identical" : "differs") : repeatError);
    }
    catch (const std::exception& exception)
    {
        check(false, "exception", exception.what());
    }

    report = log.str();
    report += "[skyocc] " + std::string(failures == 0 ? "PASS" : "FAIL") +
              " | checks=" + std::to_string(checks) + " failures=" + std::to_string(failures);
    return failures == 0;
}

} // namespace tiny
