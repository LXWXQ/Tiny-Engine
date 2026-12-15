#pragma once

#include <cstdint>
#include <string>

// P2 最后一块：可见 ID 列表（visibleIdList）。
//
// 实例级剔除的结果原本直接复用 scene_cull.comp 的 scratch 缓冲：前半是
// remap（紧凑下标 -> 真实实例下标），后半是本帧每个实例的名次，两块临时量共用
// 一段内存，下标算式和生命周期都绑在一起。这个文件把「可见实例的紧凑列表」
// 提升成一等对象：
//   * 容量策略只有一份（只增不减 / 1.25x / 64 对齐 / 下限 512），调用方与自检共用；
//   * 完整性判据（越界 / 重复 / 组内落位 / 组间前缀连续）是纯逻辑，
//     所以 --visible-id-list-selftest 不建设备就能跑；
//   * SceneGpuBatch 回读完 GPU 计数后，用同一套判据抽查真实列表。
namespace tiny::gpubatch
{
    constexpr uint32_t kVisibleIdMinCapacity = 512u;
    constexpr uint32_t kVisibleIdGrowNum = 5u;    // 1.25x
    constexpr uint32_t kVisibleIdGrowDen = 4u;
    constexpr uint32_t kVisibleIdAlign = 64u;

    // 只增不减：够用就原样返回；不够就取 max(1.25x 当前, need)，再对齐到 64。
    uint32_t nextVisibleIdCapacity(uint32_t current, uint32_t need);

    // 一个组在可见 ID 列表里的那一段。
    struct VisibleIdGroupSpan
    {
        uint32_t firstInstance = 0;   // 组在实例缓冲里的起点（GroupRecord::draw.w）
        uint32_t instanceCount = 0;   // 组的实例数（GroupRecord::counts.x）
        uint32_t visibleCount = 0;    // 本组可见实例数（CullGroup::x）
        uint32_t listStart = 0;       // 本组在可见 ID 列表里的起点（CullGroup::y）
    };

    struct VisibleIdAudit
    {
        bool valid = false;
        uint32_t count = 0;
        uint32_t capacity = 0;
        uint32_t outOfRange = 0;    // id >= 实例总数
        uint32_t misplaced = 0;     // 落在列表里但不属于本组的实例区间
        uint32_t duplicates = 0;    // 同一实例被收了两次
        uint32_t prefixBreaks = 0;  // 组段首尾不相接（listStart != 前缀和）
        std::string reason;
    };

    // 逐条核对 GPU 写出的列表，判据见 .cpp。
    VisibleIdAudit auditVisibleIdList(const uint32_t* ids, uint32_t count, uint32_t capacity,
                                      const VisibleIdGroupSpan* spans, uint32_t groupCount,
                                      uint32_t instanceCount);

    // 纯逻辑自检：容量策略 + 完整性判据的正反用例。
    bool selfTest(std::string& report);
} // namespace tiny::gpubatch