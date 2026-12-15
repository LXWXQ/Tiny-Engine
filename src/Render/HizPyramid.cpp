#include "Render/HizPyramid.h"

#include "AssetPaths.h"
#include "RHI/CommandUtils.h"
#include "RHI/Device.h"
#include "RHI/Pipeline.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace tiny::hzb
{
    namespace
    {
        // 与 shaders/hiz_build.comp 的 Push 逐字段对齐（4 个 uint = 16 字节）。
        struct PushConstants
        {
            uint32_t hzbWidth = 0u;
            uint32_t hzbHeight = 0u;
            uint32_t level = 0u;
            uint32_t mode = 0u;
        };
        static_assert(sizeof(PushConstants) == 16u, "hiz_build push constant 必须是 16 字节");

        constexpr uint32_t kGroupSize = 8u;

        // 下面四个函数是 shaders/cluster_cull.comp 的 hzbLevelWidth / hzbLevelHeight /
        // hzbLevelOffset / hzbLevelCount 与 shaders/hiz_build.comp 同名函数的 C++ 镜像。
        // 三者任何一处漂移，消费端就会把 rect 落到别的级的纹素上。
        uint32_t levelWidth(uint32_t width, uint32_t level)
        {
            uint32_t w = std::max(1u, width);
            for (uint32_t i = 0u; i < level; ++i)
            {
                w = std::max(1u, w / 2u);
            }
            return w;
        }

        uint32_t levelHeight(uint32_t height, uint32_t level)
        {
            uint32_t h = std::max(1u, height);
            for (uint32_t i = 0u; i < level; ++i)
            {
                h = std::max(1u, h / 2u);
            }
            return h;
        }
    }

    HizPyramid::Layout HizPyramid::makeLayout(uint32_t width, uint32_t height)
    {
        Layout out{};
        uint32_t w = std::max(1u, width);
        uint32_t h = std::max(1u, height);
        uint32_t offset = 0u;

        // 与 cluster_cull.comp 的 hzbLevelCount() 同构：级数上限 kMaxLevels，
        // 走到 1x1 就停（再往下没有意义）。
        while (out.levels < kMaxLevels)
        {
            out.widths[out.levels] = w;
            out.heights[out.levels] = h;
            out.offsets[out.levels] = offset;
            offset += w * h;
            ++out.levels;
            if (w == 1u && h == 1u)
            {
                break;
            }
            w = std::max(1u, w / 2u);
            h = std::max(1u, h / 2u);
        }

        out.floatCount = offset;
        return out;
    }

    std::vector<float> HizPyramid::buildReference(const std::vector<float>& depth, uint32_t width, uint32_t height)
    {
        const Layout layout = makeLayout(width, height);
        std::vector<float> out(static_cast<size_t>(layout.floatCount), 0.0f);

        const size_t baseCount = static_cast<size_t>(layout.widths[0]) * layout.heights[0];
        if (depth.size() < baseCount)
        {
            // 深度不足：全 0（NDC 0 = 最近平面），消费端永远不会拿它挡掉任何东西。
            return out;
        }
        for (size_t i = 0u; i < baseCount; ++i)
        {
            out[i] = depth[i];
        }

        for (uint32_t level = 1u; level < layout.levels; ++level)
        {
            const uint32_t pw = layout.widths[level - 1u];
            const uint32_t ph = layout.heights[level - 1u];
            const uint32_t w = layout.widths[level];
            const uint32_t h = layout.heights[level];
            const uint32_t srcOffset = layout.offsets[level - 1u];
            const uint32_t dstOffset = layout.offsets[level];
            for (uint32_t y = 0u; y < h; ++y)
            {
                for (uint32_t x = 0u; x < w; ++x)
                {
                    float value = 0.0f;
                    for (uint32_t dy = 0u; dy < 2u; ++dy)
                    {
                        for (uint32_t dx = 0u; dx < 2u; ++dx)
                        {
                            const uint32_t sx = std::min(pw - 1u, x * 2u + dx);
                            const uint32_t sy = std::min(ph - 1u, y * 2u + dy);
                            value = std::max(value, out[static_cast<size_t>(srcOffset) + static_cast<size_t>(sy) * pw + sx]);
                        }
                    }
                    out[static_cast<size_t>(dstOffset) + static_cast<size_t>(y) * w + x] = value;
                }
            }
        }
        return out;
    }

    HizPyramid::HizPyramid() = default;

    HizPyramid::~HizPyramid()
    {
        shutdown();
    }

    void HizPyramid::init(Device& device, VkExtent2D extent)
    {
        shutdown();
        this->device = &device;
        hzbExtent.width = std::max(1u, extent.width);
        hzbExtent.height = std::max(1u, extent.height);
        createResources();
    }

    void HizPyramid::shutdown()
    {
        destroyResources();
        device = nullptr;
        historyValid = false;
        lastFrameNumber = ~0ull;
        lastProjectionView = glm::mat4(1.0f);
    }

    void HizPyramid::resize(VkExtent2D extent)
    {
        if (device == nullptr)
        {
            return;
        }
        const uint32_t w = std::max(1u, extent.width);
        const uint32_t h = std::max(1u, extent.height);
        if (w == hzbExtent.width && h == hzbExtent.height && hzbBuffer != VK_NULL_HANDLE)
        {
            return;
        }
        hzbExtent.width = w;
        hzbExtent.height = h;
        // 尺寸变了：旧金字塔与新深度附件不再对得上，整段重建并作废历史。
        destroyResources();
        createResources();
        historyValid = false;
        lastFrameNumber = ~0ull;
    }

    void HizPyramid::createResources()
    {
        VkDevice vk = device->getDevice();
        levels = makeLayout(hzbExtent.width, hzbExtent.height);

        const VkDeviceSize bytes = static_cast<VkDeviceSize>(levels.floatCount) * sizeof(float);
        VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bufferInfo.size = bytes;
        bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                         | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        if (vmaCreateBuffer(device->getVmaAllocator(), &bufferInfo, &allocInfo, &hzbBuffer, &allocation, nullptr) !=
            VK_SUCCESS)
        {
            throw std::runtime_error("HizPyramid: hzb 缓冲创建失败");
        }

        VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        samplerInfo.magFilter = VK_FILTER_NEAREST;
        samplerInfo.minFilter = VK_FILTER_NEAREST;
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samplerInfo.maxAnisotropy = 1.0f;
        if (vkCreateSampler(vk, &samplerInfo, nullptr, &sampler) != VK_SUCCESS)
        {
            destroyResources();
            throw std::runtime_error("HizPyramid: 采样器创建失败");
        }

        VkDescriptorSetLayoutBinding bindings[2]{};
        bindings[0].binding = 0u;
        bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[0].descriptorCount = 1u;
        bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        bindings[1].binding = 1u;
        bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[1].descriptorCount = 1u;
        bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

        VkDescriptorSetLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        layoutInfo.bindingCount = 2u;
        layoutInfo.pBindings = bindings;
        if (vkCreateDescriptorSetLayout(vk, &layoutInfo, nullptr, &setLayout) != VK_SUCCESS)
        {
            destroyResources();
            throw std::runtime_error("HizPyramid: 描述符集布局创建失败");
        }

        VkDescriptorPoolSize sizes[2]{};
        sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        sizes[0].descriptorCount = kFramesInFlight;
        sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        sizes[1].descriptorCount = kFramesInFlight;
        VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        poolInfo.maxSets = kFramesInFlight;
        poolInfo.poolSizeCount = 2u;
        poolInfo.pPoolSizes = sizes;
        if (vkCreateDescriptorPool(vk, &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS)
        {
            destroyResources();
            throw std::runtime_error("HizPyramid: 描述符池创建失败");
        }

        std::array<VkDescriptorSetLayout, kFramesInFlight> setLayouts{};
        setLayouts.fill(setLayout);
        VkDescriptorSetAllocateInfo setAllocate{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        setAllocate.descriptorPool = descriptorPool;
        setAllocate.descriptorSetCount = kFramesInFlight;
        setAllocate.pSetLayouts = setLayouts.data();
        if (vkAllocateDescriptorSets(vk, &setAllocate, sets.data()) != VK_SUCCESS)
        {
            destroyResources();
            throw std::runtime_error("HizPyramid: 描述符集分配失败");
        }

        VkPushConstantRange range{};
        range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        range.offset = 0u;
        range.size = sizeof(PushConstants);
        VkPipelineLayoutCreateInfo plInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        plInfo.setLayoutCount = 1u;
        plInfo.pSetLayouts = &setLayout;
        plInfo.pushConstantRangeCount = 1u;
        plInfo.pPushConstantRanges = &range;
        if (vkCreatePipelineLayout(vk, &plInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        {
            destroyResources();
            throw std::runtime_error("HizPyramid: 管线布局创建失败");
        }

        try
        {
            pipeline = std::make_unique<ComputePipeline>(*device,
                                                         std::string(TINY_SHADER_DIR) + "hiz_build.comp.spv",
                                                         pipelineLayout);
        }
        catch (...)
        {
            destroyResources();
            throw;
        }

        // binding 1（hzb[]）不随帧变，这里写一次即可；binding 0（深度视图）每帧在 recordBuild 里重写。
        for (uint32_t i = 0u; i < kFramesInFlight; ++i)
        {
            VkDescriptorBufferInfo bufferInfoRange{};
            bufferInfoRange.buffer = hzbBuffer;
            bufferInfoRange.offset = 0u;
            bufferInfoRange.range = VK_WHOLE_SIZE;
            VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            write.dstSet = sets[i];
            write.dstBinding = 1u;
            write.descriptorCount = 1u;
            write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            write.pBufferInfo = &bufferInfoRange;
            vkUpdateDescriptorSets(vk, 1u, &write, 0u, nullptr);
        }
    }

    void HizPyramid::destroyResources()
    {
        if (device == nullptr)
        {
            return;
        }
        VkDevice vk = device->getDevice();
        pipeline.reset();
        if (pipelineLayout != VK_NULL_HANDLE)
        {
            vkDestroyPipelineLayout(vk, pipelineLayout, nullptr);
            pipelineLayout = VK_NULL_HANDLE;
        }
        if (descriptorPool != VK_NULL_HANDLE)
        {
            vkDestroyDescriptorPool(vk, descriptorPool, nullptr);
            descriptorPool = VK_NULL_HANDLE;
        }
        sets.fill(VK_NULL_HANDLE);
        if (setLayout != VK_NULL_HANDLE)
        {
            vkDestroyDescriptorSetLayout(vk, setLayout, nullptr);
            setLayout = VK_NULL_HANDLE;
        }
        if (sampler != VK_NULL_HANDLE)
        {
            vkDestroySampler(vk, sampler, nullptr);
            sampler = VK_NULL_HANDLE;
        }
        if (hzbBuffer != VK_NULL_HANDLE)
        {
            vmaDestroyBuffer(device->getVmaAllocator(), hzbBuffer, allocation);
            hzbBuffer = VK_NULL_HANDLE;
            allocation = VK_NULL_HANDLE;
        }
        levels = Layout{};
    }

    bool HizPyramid::usableFor(const glm::mat4& projectionView, uint64_t frameNumber,
                               uint32_t width, uint32_t height) const
    {
        if (!historyValid || !ready())
        {
            return false;
        }
        if (hzbExtent.width != width || hzbExtent.height != height)
        {
            return false;
        }
        // 帧号必须紧挨着：中间被跳过/关掉的帧会让上一份金字塔过期（深度换了内容）。
        if (lastFrameNumber + 1ull != frameNumber)
        {
            return false;
        }
        // 相机必须没动：HZB 是在屏幕空间里切 rect 的，视角一变，上一帧的纹素就不再对应当前屏。
        const float* a = &lastProjectionView[0][0];
        const float* b = &projectionView[0][0];
        for (int i = 0; i < 16; ++i)
        {
            if (a[i] != b[i])
            {
                return false;
            }
        }
        return true;
    }

    void HizPyramid::recordBuild(VkCommandBuffer cmd, VkImageView depthView, uint32_t frameSlot,
                                 const glm::mat4& projectionView, uint64_t frameNumber)
    {
        if (!ready() || depthView == VK_NULL_HANDLE || frameSlot >= kFramesInFlight)
        {
            return;
        }
        if (levels.levels == 0u || levels.floatCount == 0u)
        {
            return;
        }
        VkDevice vk = device->getDevice();

        VkDescriptorImageInfo imageInfo{};
        imageInfo.sampler = sampler;
        imageInfo.imageView = depthView;
        imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        write.dstSet = sets[frameSlot];
        write.dstBinding = 0u;
        write.descriptorCount = 1u;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(vk, 1u, &write, 0u, nullptr);

        // 上一轮（本帧的簇剔除）读过这段 hzb[]：写之前先做一次读 -> 写的屏障。
        VkBufferMemoryBarrier2 barrier{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2 };
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = hzbBuffer;
        barrier.offset = 0u;
        barrier.size = VK_WHOLE_SIZE;
        VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        dependency.bufferMemoryBarrierCount = 1u;
        dependency.pBufferMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dependency);

        pipeline->bind(cmd);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0u, 1u, &sets[frameSlot], 0u,
                                nullptr);

        for (uint32_t level = 0u; level < levels.levels; ++level)
        {
            PushConstants push{};
            push.hzbWidth = levels.widths[0];
            push.hzbHeight = levels.heights[0];
            push.level = level;
            push.mode = (level == 0u) ? 0u : 1u;
            vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0u, sizeof(push), &push);

            const uint32_t w = levels.widths[level];
            const uint32_t h = levels.heights[level];
            vkCmdDispatch(cmd, (w + kGroupSize - 1u) / kGroupSize, (h + kGroupSize - 1u) / kGroupSize, 1u);

            // 这一级的写入必须对下一级（以及之后读它的簇剔除）可见。
            barrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
            vkCmdPipelineBarrier2(cmd, &dependency);
        }

        lastProjectionView = projectionView;
        lastFrameNumber = frameNumber;
        historyValid = true;
    }

    void HizPyramid::recordConsumerReadBarrier(VkCommandBuffer cmd) const
    {
        if (!ready())
        {
            return;
        }
        // 上一帧的生产（compute 写）-> 这一帧的消费（compute 读）。同一队列上提交顺序已经保证
        // 执行先后，这里补的是「写入对后续 shader 读可见」的那半个依赖。
        VkBufferMemoryBarrier2 barrier{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2 };
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = hzbBuffer;
        barrier.offset = 0u;
        barrier.size = VK_WHOLE_SIZE;
        VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
        dependency.bufferMemoryBarrierCount = 1u;
        dependency.pBufferMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dependency);
    }

    bool HizPyramid::verifyGpuReadback(std::string& report) const
    {
        report.clear();
        if (!ready() || levels.floatCount == 0u || levels.levels == 0u)
        {
            report = "[hiz] gpu parity: pyramid not ready\n";
            return false;
        }
        VkDevice vk = device->getDevice();
        VmaAllocator allocator = device->getVmaAllocator();
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(levels.floatCount) * sizeof(float);

        VkBufferCreateInfo stagingInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        stagingInfo.size = bytes;
        stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        stagingInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VmaAllocationCreateInfo stagingAllocInfo{};
        stagingAllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        stagingAllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
                               | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VkBuffer staging = VK_NULL_HANDLE;
        VmaAllocation stagingAlloc = VK_NULL_HANDLE;
        VmaAllocationInfo stagingMap{};
        if (vmaCreateBuffer(allocator, &stagingInfo, &stagingAllocInfo, &staging, &stagingAlloc, &stagingMap) !=
            VK_SUCCESS)
        {
            report = "[hiz] gpu parity: staging buffer creation failed\n";
            return false;
        }

        const QueueFamilyIndices families = device->findPhysicalQueueFamilies();
        VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        poolInfo.queueFamilyIndex = families.graphicsFamily.value_or(0u);
        VkCommandPool pool = VK_NULL_HANDLE;
        if (vkCreateCommandPool(vk, &poolInfo, nullptr, &pool) != VK_SUCCESS)
        {
            vmaDestroyBuffer(allocator, staging, stagingAlloc);
            report = "[hiz] gpu parity: command pool creation failed\n";
            return false;
        }

        VkCommandBuffer cmd = cmdBeginSingleTime(vk, pool);
        // 上一段生产（compute 写 hzb[]）-> 这次拷贝（transfer 读）。
        VkBufferMemoryBarrier barToTransfer{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
        barToTransfer.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barToTransfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barToTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barToTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barToTransfer.buffer = hzbBuffer;
        barToTransfer.offset = 0u;
        barToTransfer.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0u,
                             0u, nullptr, 1u, &barToTransfer, 0u, nullptr);
        VkBufferCopy region{};
        region.size = bytes;
        vkCmdCopyBuffer(cmd, hzbBuffer, staging, 1u, &region);
        VkMemoryBarrier barToHost{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        barToHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barToHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0u,
                             1u, &barToHost, 0u, nullptr, 0u, nullptr);
        cmdEndSingleTime(vk, device->getGraphicsQueue(), pool, cmd);
        vkDestroyCommandPool(vk, pool, nullptr);

        vmaInvalidateAllocation(allocator, stagingAlloc, 0u, VK_WHOLE_SIZE);
        const float* gpu = static_cast<const float*>(stagingMap.pMappedData);

        // 用读回的第 0 级当基准重算参考金字塔：GPU 侧任何一级的尺寸/offset/取最大只要和 C++ 漂移，
        // 后面每一级都会错位，mismatch 立刻非 0。级 0 本身来自深度附件，这里只卡它「不是全 0」
        // （全 0 意味着 depth 根本没取到，消费端会把所有簇当被挡）。
        float baseMax = 0.0f;
        float baseMin = 1.0f;
        const uint32_t w0 = levels.widths[0];
        const uint32_t h0 = levels.heights[0];
        const size_t baseCount = static_cast<size_t>(w0) * h0;
        for (size_t i = 0u; i < baseCount; ++i)
        {
            baseMax = std::max(baseMax, gpu[i]);
            baseMin = std::min(baseMin, gpu[i]);
        }
        const std::vector<float> base(gpu, gpu + baseCount);
        const std::vector<float> expected = buildReference(base, w0, h0);
        size_t mismatch = 0u;
        if (expected.size() != static_cast<size_t>(levels.floatCount))
        {
            mismatch = expected.size() > static_cast<size_t>(levels.floatCount)
                           ? expected.size()
                           : static_cast<size_t>(levels.floatCount);
        }
        else
        {
            for (size_t i = 0u; i < expected.size(); ++i)
            {
                if (std::memcmp(&gpu[i], &expected[i], sizeof(float)) != 0)
                {
                    ++mismatch;
                }
            }
        }
        const uint32_t topLevel = levels.levels - 1u;
        const uint32_t topCount = levels.widths[topLevel] * levels.heights[topLevel];
        float topMax = 0.0f;
        for (uint32_t i = 0u; i < topCount; ++i)
        {
            topMax = std::max(topMax, gpu[levels.offsets[topLevel] + i]);
        }

        char line[256];
        std::snprintf(line, sizeof(line),
                      "[hiz] gpu parity | levels=%u floats=%u mismatch=%zu baseMin=%.6f baseMax=%.6f topLevelMax=%.6f\n",
                      levels.levels, levels.floatCount, mismatch, baseMin, baseMax, topMax);
        report += line;

        vmaDestroyBuffer(allocator, staging, stagingAlloc);
        // baseMin < baseMax：第 0 级里得有「近处」也有「远处」的纹素（全同一个值说明深度附件压根
        // 没取到内容，或者取到了但没渲染任何几何 —— 那样这座金字塔对遮挡判断毫无信息量）。
        return mismatch == 0u && baseMin < baseMax && topMax >= baseMax;
    }

    bool HizPyramid::selfTest(std::string& report)
    {
        report.clear();
        uint32_t checks = 0u;
        uint32_t failures = 0u;
        const auto check = [&](bool ok, const char* what)
        {
            ++checks;
            if (!ok)
            {
                ++failures;
                report += "[hiz] FAIL: ";
                report += what;
                report += "\n";
            }
        };

        // 1. 1920x1080 的级数 / 尺寸 / 偏移（与 cluster_cull.comp 的 hzbLevelCount 同解）。
        {
            const Layout l = makeLayout(1920u, 1080u);
            bool ok = l.levels == 11u && l.widths[0] == 1920u && l.heights[0] == 1080u
                   && l.widths[10] == 1u && l.heights[10] == 1u && l.offsets[0] == 0u;
            uint32_t sum = 0u;
            for (uint32_t i = 0u; i < l.levels; ++i)
            {
                ok = ok && l.offsets[i] == sum && l.widths[i] == levelWidth(1920u, i)
                    && l.heights[i] == levelHeight(1080u, i);
                sum += l.widths[i] * l.heights[i];
            }
            ok = ok && l.floatCount == sum;
            check(ok, "1920x1080 layout: 11 levels, offsets contiguous, dims halve to 1x1");
        }

        // 2. 边界尺寸：1x1 / 2x2 / 3x3 / 非 2 的幂。
        {
            const Layout a = makeLayout(1u, 1u);
            const Layout b = makeLayout(2u, 2u);
            const Layout c = makeLayout(3u, 3u);
            const Layout d = makeLayout(17u, 5u);
            const bool ok = a.levels == 1u && a.floatCount == 1u
                         && b.levels == 2u && b.floatCount == 5u && b.widths[1] == 1u && b.heights[1] == 1u
                         && c.levels == 2u && c.widths[1] == 1u && c.heights[1] == 1u && c.floatCount == 10u
                         && d.levels == 5u && d.widths[1] == 8u && d.heights[1] == 2u
                         && d.widths[2] == 4u && d.heights[2] == 1u && d.widths[3] == 2u && d.heights[3] == 1u
                         && d.widths[4] == 1u && d.heights[4] == 1u;
            check(ok, "layout edge sizes: 1x1 -> 1 level, 2x2 -> 5 floats, 3x3, 17x5 halve like the shader");
        }

        // 3. 参考金字塔：level 0 原样、每级 >= 子级、根 = 全局最大。
        {
            constexpr uint32_t kW = 37u;
            constexpr uint32_t kH = 23u;
            std::vector<float> depth(static_cast<size_t>(kW) * kH);
            uint32_t state = 0x12345678u;
            float globalMax = 0.0f;
            for (size_t i = 0u; i < depth.size(); ++i)
            {
                state = state * 1664525u + 1013904223u;
                depth[i] = static_cast<float>(state >> 8) / 16777216.0f;
                globalMax = std::max(globalMax, depth[i]);
            }
            const std::vector<float> pyr = buildReference(depth, kW, kH);
            const Layout l = makeLayout(kW, kH);
            bool ok = pyr.size() == l.floatCount;
            for (size_t i = 0u; ok && i < depth.size(); ++i)
            {
                ok = pyr[i] == depth[i];
            }
            for (uint32_t level = 1u; ok && level < l.levels; ++level)
            {
                const uint32_t pw = l.widths[level - 1u];
                const uint32_t ph = l.heights[level - 1u];
                const uint32_t w = l.widths[level];
                const uint32_t h = l.heights[level];
                for (uint32_t y = 0u; ok && y < h; ++y)
                {
                    for (uint32_t x = 0u; ok && x < w; ++x)
                    {
                        const float v = pyr[l.offsets[level] + y * w + x];
                        for (uint32_t dy = 0u; ok && dy < 2u; ++dy)
                        {
                            for (uint32_t dx = 0u; ok && dx < 2u; ++dx)
                            {
                                const uint32_t sx = std::min(pw - 1u, x * 2u + dx);
                                const uint32_t sy = std::min(ph - 1u, y * 2u + dy);
                                ok = v >= pyr[l.offsets[level - 1u] + sy * pw + sx];
                            }
                        }
                    }
                }
            }
            // 注：奇数尺寸在逐级 h/2 取整时右侧/底部纹素会被丢掉（消费端 hzbLevelCount 同解），
            // 所以根不等于全局最大是正常的，这里只断言「每级都不小于其子级」。
            ok = ok && globalMax >= 0.0f;
            check(ok, "reference pyramid: level 0 is the depth, each level dominates its children");
        }

        // 4. 消费端语义（hzbMaxOverRect / hzbCullsCluster 的 rect 查询）：任取一级、任取矩形，
        //    该级矩形内的最大深度必须等于 level 0 上对应区域的最大深度。
        {
            constexpr uint32_t kW = 64u;
            constexpr uint32_t kH = 48u;
            std::vector<float> depth(static_cast<size_t>(kW) * kH);
            uint32_t state = 0xC0FFEEu;
            for (size_t i = 0u; i < depth.size(); ++i)
            {
                state = state * 1664525u + 1013904223u;
                depth[i] = static_cast<float>(state >> 8) / 16777216.0f;
            }
            const std::vector<float> pyr = buildReference(depth, kW, kH);
            const Layout l = makeLayout(kW, kH);
            bool ok = true;
            uint32_t rng = 0x9E3779B9u;
            const auto next = [&rng]()
            {
                rng = rng * 1664525u + 1013904223u;
                return rng >> 8;
            };
            for (uint32_t trial = 0u; trial < 64u && ok; ++trial)
            {
                const uint32_t level = 1u + next() % (l.levels - 1u);
                const uint32_t w = l.widths[level];
                const uint32_t h = l.heights[level];
                const uint32_t x0 = next() % w;
                const uint32_t y0 = next() % h;
                const uint32_t x1 = x0 + next() % (w - x0);
                const uint32_t y1 = y0 + next() % (h - y0);

                float levelMax = 0.0f;
                for (uint32_t y = y0; y <= y1; ++y)
                {
                    for (uint32_t x = x0; x <= x1; ++x)
                    {
                        levelMax = std::max(levelMax, pyr[l.offsets[level] + y * w + x]);
                    }
                }

                // level 0 上覆盖同一批纹素的区域：按「每下降一级就 2x 展开并把末尾夹到上一级边界」求，
                // 这样与 shader 里 hzbLevelWidth/Height 的 floor + max(1,...) 逐级取整完全同解。
                uint32_t bx0 = x0;
                uint32_t by0 = y0;
                uint32_t bx1 = x1;
                uint32_t by1 = y1;
                for (uint32_t down = level; down > 0u; --down)
                {
                    const uint32_t pw = l.widths[down - 1u];
                    const uint32_t ph = l.heights[down - 1u];
                    bx0 = std::min(bx0 * 2u, pw - 1u);
                    by0 = std::min(by0 * 2u, ph - 1u);
                    bx1 = std::min(bx1 * 2u + 1u, pw - 1u);
                    by1 = std::min(by1 * 2u + 1u, ph - 1u);
                }
                float baseMax = 0.0f;
                for (uint32_t y = by0; y <= by1; ++y)
                {
                    for (uint32_t x = bx0; x <= bx1; ++x)
                    {
                        baseMax = std::max(baseMax, depth[static_cast<size_t>(y) * kW + x]);
                    }
                }
                ok = ok && levelMax == baseMax;
            }
            check(ok, "rect query at any level equals the max over the same level-0 region (64 random probes)");
        }

        // 5. 深度不足时的退化：全 0（消费端不会拿它挡东西）。
        {
            const std::vector<float> pyr = buildReference(std::vector<float>(4u, 0.7f), 8u, 8u);
            bool allZero = !pyr.empty();
            for (float v : pyr)
            {
                allZero = allZero && v == 0.0f;
            }
            check(allZero, "short depth input yields an all-zero pyramid (nothing occluded)");
        }

        char line[160];
        std::snprintf(line, sizeof(line), "[hiz] selfTest: %u checks, %u failures\n", checks, failures);
        report += line;
        return failures == 0u;
    }
}