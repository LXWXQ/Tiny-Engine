#include "PassQueryStats.h"
#include <iostream>

namespace
{
    const VkQueryPipelineStatisticFlags kStatisticFlags[] = {
        VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT,
        VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT,
        VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT,
        VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT,
        VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT,
        VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT,
    };
    const char* const kCounterNames[] = {
        "IA vertices", "IA primitives", "VS invocations",
        "clipping invocations", "clipping primitives", "FS invocations",
    };
    static_assert(sizeof(kStatisticFlags) / sizeof(kStatisticFlags[0]) == PassQueryStats::kCounterCount);
}

PassQueryStats::~PassQueryStats()
{
    destroy();
}

void PassQueryStats::destroy()
{
    if (pool != VK_NULL_HANDLE && device != VK_NULL_HANDLE)
    {
        vkDestroyQueryPool(device, pool, nullptr);
        pool = VK_NULL_HANDLE;
    }
    enabled = false;
    slots.clear();
}

void PassQueryStats::init(VkDevice dev, VkPhysicalDevice phys, uint32_t frames, bool enable)
{
    if (!enable)
        return;

    VkPhysicalDeviceFeatures supported{};
    vkGetPhysicalDeviceFeatures(phys, &supported);
    if (!supported.pipelineStatisticsQuery)
    {
        std::cout << "[PassQueryStats] 设备不支持 pipelineStatisticsQuery，探针停用\n";
        return;
    }

    device = dev;
    framesInFlight = (frames == 0) ? 1u : frames;
    slots.assign(framesInFlight, SlotState{});

    VkQueryPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    poolInfo.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    poolInfo.queryCount = framesInFlight;
    poolInfo.pipelineStatistics = 0;
    for (VkQueryPipelineStatisticFlags f : kStatisticFlags)
        poolInfo.pipelineStatistics |= f;

    if (vkCreateQueryPool(device, &poolInfo, nullptr, &pool) != VK_SUCCESS)
    {
        pool = VK_NULL_HANDLE;
        std::cout << "[PassQueryStats] 创建 pipeline-statistics query pool 失败，探针停用\n";
        return;
    }
    enabled = true;
}

void PassQueryStats::onFrameBegin(VkCommandBuffer cmd, uint32_t frameSlot, uint64_t frameNumber)
{
    if (!enabled || frameSlot >= framesInFlight)
        return;

    // 上一轮用本 slot 的帧已经完成（渲染器等过 timeline），可以直接取结果。
    collect(frameSlot);

    SlotState& s = slots[frameSlot];
    s.active = false;
    s.frameNumber = frameNumber;
    vkCmdResetQueryPool(cmd, pool, frameSlot, 1);
}

void PassQueryStats::begin(VkCommandBuffer cmd, uint32_t frameSlot)
{
    if (!enabled || frameSlot >= framesInFlight)
        return;
    vkCmdBeginQuery(cmd, pool, frameSlot, VK_QUERY_CONTROL_PRECISE_BIT);
    slots[frameSlot].active = true;
}

void PassQueryStats::end(VkCommandBuffer cmd, uint32_t frameSlot)
{
    if (!enabled || frameSlot >= framesInFlight)
        return;
    vkCmdEndQuery(cmd, pool, frameSlot);
}

void PassQueryStats::collect(uint32_t frameSlot)
{
    SlotState& s = slots[frameSlot];
    if (!s.active)
        return;
    s.active = false;

    uint64_t data[kCounterCount] = {};
    const VkResult r = vkGetQueryPoolResults(device, pool, frameSlot, 1,
        sizeof(data), data, sizeof(uint64_t),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    if (r != VK_SUCCESS)
        return;

    for (uint32_t i = 0; i < kCounterCount; ++i)
        sums[i] += static_cast<double>(data[i]);
    ++collectedFrames;
}

void PassQueryStats::finalize()
{
    if (!enabled)
        return;
    for (uint32_t slot = 0; slot < framesInFlight; ++slot)
        collect(slot);

    if (collectedFrames == 0)
    {
        std::cout << "[PassQueryStats] 没有采到样本\n";
        return;
    }

    const double n = static_cast<double>(collectedFrames);
    std::cout << "[PassQueryStats] frames=" << collectedFrames;
    for (uint32_t i = 0; i < kCounterCount; ++i)
        std::cout << " | " << kCounterNames[i] << "=" << (sums[i] / n);
    std::cout << "\n";

    const double fs = sums[5];
    const double iaVerts = sums[0];
    if (iaVerts > 0.0)
        std::cout << "[PassQueryStats] FS-invocations / IA-vertices = " << (fs / iaVerts) << "\n";
}
