#pragma once
#include <vulkan/vulkan.h>
#include <cstdint>
#include <vector>

// P2 探针（2026-12-15）：给单个 Pass 套 VK_QUERY_TYPE_PIPELINE_STATISTICS 查询。
// 注意命名：src/RHI/PipelineStats.h 是管线缓存统计（tiny::pipelinestats），与本类无关。
// 决策 144 测出「GPU 场景合并臂比逐模型臂慢 ~12%」，剩余解释只有两类：
//   ① 固定功能逐像素路径（光栅/深度/ROP）—— 候选① early-Z 管线（r.probe.geometryPipeline）；
//   ② 着色器里 nonuniform bindless 下标 —— 候选② 材质槽统一（r.probe.uniformMaterial）。
// 本类不解释数据，只把六个计数器按帧平均打出来，供这两条假设做定量复核。
// 用法与 GpuTimer 同构：init → 渲染图每帧 onFrameBegin → Pass 内 begin/end → finalize。
class PassQueryStats
{
public:
    // 与 queryPoolStatistics 的声明顺序一一对应（见 .cpp）。
    static constexpr uint32_t kCounterCount = 6;

    PassQueryStats() = default;
    ~PassQueryStats();

    PassQueryStats(const PassQueryStats&) = delete;
    PassQueryStats& operator=(const PassQueryStats&) = delete;

    // 设备不支持 pipelineStatisticsQuery 或 enable 为 false 时什么也不建，isEnabled() 保持 false。
    void init(VkDevice device, VkPhysicalDevice physicalDevice, uint32_t framesInFlight, bool enable);
    void destroy();
    bool isEnabled() const { return enabled; }

    // 每帧 beginFrame 调用：回收上一轮本 slot 的结果并复位查询。
    void onFrameBegin(VkCommandBuffer cmd, uint32_t frameSlot, uint64_t frameNumber);
    void begin(VkCommandBuffer cmd, uint32_t frameSlot);
    void end(VkCommandBuffer cmd, uint32_t frameSlot);
    // vkDeviceWaitIdle 之后调用：把还在飞的槽位收干净，并打印平均计数器。
    void finalize();

private:
    void collect(uint32_t frameSlot);

    VkDevice device = VK_NULL_HANDLE;
    VkQueryPool pool = VK_NULL_HANDLE;
    bool enabled = false;
    uint32_t framesInFlight = 0;

    struct SlotState
    {
        bool active = false;
        uint64_t frameNumber = 0;
    };
    std::vector<SlotState> slots;

    uint64_t collectedFrames = 0;
    double sums[kCounterCount] = {};
};
