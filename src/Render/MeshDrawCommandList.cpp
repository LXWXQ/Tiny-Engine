#include "Render/MeshDrawCommandList.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <random>
#include <utility>
#include <vector>

namespace tiny::mesh
{
namespace
{
    // 「排序只写 sortKey」这条判据靠 memcmp 自证，所以记录里不许有填充字节：
    // 8+8+8 + 4*3 + 4 + 4*4 = 56，字段全是 4/8 字节且自然对齐。
    static_assert(sizeof(MeshDrawCommand) == 56u, "MeshDrawCommand 若有填充字节，memcmp 自证就不可信");
    static_assert(offsetof(MeshDrawCommand, sortKey) == 52u, "sortKey 必须落在记录最后 4 字节");

    // 稳定分桶：按键升序把命令分发到桶里，同桶内保持输入顺序。
    // 复杂度 O(n log k)（k = 不同键数，只用来给桶定序），不比较命令之间的先后关系。
    // 只搬元素、不碰任何字段。
    template <typename KeyOf>
    void stableBucketAscending(std::vector<MeshDrawCommand>& commands, KeyOf keyOf)
    {
        const size_t count = commands.size();
        if (count < 2u)
        {
            return;
        }

        // 1) 去重后的键升序排列：键在 keys 里的下标就是它的桶号。
        std::vector<uint32_t> keys;
        keys.reserve(count);
        for (const MeshDrawCommand& command : commands)
        {
            keys.push_back(keyOf(command));
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        if (keys.size() == 1u)
        {
            return; // 全同键：原顺序就是答案，不必搬移
        }

        // 2) 每条命令的桶号（一趟二分，缓存下来免得散播时再查一次）。
        std::vector<size_t> buckets(count, 0u);
        for (size_t i = 0; i < count; ++i)
        {
            buckets[i] = static_cast<size_t>(
                std::lower_bound(keys.begin(), keys.end(), keyOf(commands[i])) - keys.begin());
        }

        // 3) 前缀和 = 每个桶的写起点。
        std::vector<size_t> offsets(keys.size() + 1u, 0u);
        for (size_t i = 0; i < count; ++i)
        {
            ++offsets[buckets[i] + 1u];
        }
        for (size_t bucket = 0; bucket < keys.size(); ++bucket)
        {
            offsets[bucket + 1u] += offsets[bucket];
        }

        // 4) 顺序扫描 + 自增写指针：同桶内落位的先后 = 输入先后，这就是稳定性。
        std::vector<MeshDrawCommand> sorted(count);
        for (size_t i = 0; i < count; ++i)
        {
            sorted[offsets[buckets[i]]++] = commands[i];
        }
        commands = std::move(sorted);
    }

    // depthKey 是 32 位任意值，桶化没有意义；用稳定排序按降序整理（远到近）。
    void stableSortByDepthDescending(std::vector<MeshDrawCommand>& commands)
    {
        std::stable_sort(commands.begin(), commands.end(),
                         [](const MeshDrawCommand& lhs, const MeshDrawCommand& rhs)
                         { return lhs.depthKey > rhs.depthKey; });
    }

    // 表里到底有几个不同的键（与输入顺序无关）。相邻去重只能数「段数」，
    // 未排序输入上段数 != 去重数，所以这里走排序副本 + unique。
    template <typename KeyOf>
    uint32_t countDistinct(const std::vector<MeshDrawCommand>& commands, KeyOf keyOf)
    {
        std::vector<uint32_t> keys;
        keys.reserve(commands.size());
        for (const MeshDrawCommand& command : commands)
        {
            keys.push_back(keyOf(command));
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
        return static_cast<uint32_t>(keys.size());
    }

    MeshDrawCommand makeCommand(uint32_t marker, uint32_t pipelineKey, uint32_t materialId, uint32_t depthKey)
    {
        // indexCount 当唯一可区分标记：排序后靠它认出「这条原来排第几」。
        MeshDrawCommand command;
        command.indexCount = marker;
        command.pipelineKey = pipelineKey;
        command.materialId = materialId;
        command.depthKey = depthKey;
        command.vertexBuffer = reinterpret_cast<VkBuffer>(static_cast<uintptr_t>(0x1000u + marker));
        command.indexBuffer = reinterpret_cast<VkBuffer>(static_cast<uintptr_t>(0x9000u + marker));
        command.indexOffset = static_cast<VkDeviceSize>(marker) * 12u;
        command.instanceCount = 1u + (marker % 4u);
        command.firstInstance = marker * 3u;
        command.vertexOffset = static_cast<int32_t>(marker) - 500;
        return command;
    }

    // 独立于 summarize 的暴力口径：数「极大同键区间」的个数，切换次数 = 区间数 - 1。
    uint32_t bruteSwitchCount(const std::vector<MeshDrawCommand>& commands, bool byPipeline)
    {
        if (commands.empty())
        {
            return 0u;
        }
        uint32_t runs = 1u;
        for (size_t i = 1; i < commands.size(); ++i)
        {
            const bool changed = byPipeline ? (commands[i].pipelineKey != commands[i - 1u].pipelineKey)
                                            : (commands[i].materialId != commands[i - 1u].materialId);
            if (changed)
            {
                ++runs;
            }
        }
        return runs - 1u;
    }

    // 排序谓词：pipelineKey 升 -> materialId 升 -> depthKey 降（远到近）。
    bool orderedBySpec(const std::vector<MeshDrawCommand>& commands)
    {
        for (size_t i = 1; i < commands.size(); ++i)
        {
            const MeshDrawCommand& previous = commands[i - 1u];
            const MeshDrawCommand& current = commands[i];
            if (previous.pipelineKey != current.pipelineKey)
            {
                if (previous.pipelineKey > current.pipelineKey) { return false; }
                continue;
            }
            if (previous.materialId != current.materialId)
            {
                if (previous.materialId > current.materialId) { return false; }
                continue;
            }
            if (previous.depthKey < current.depthKey) { return false; }
        }
        return true;
    }

    // 稳定性的可判定形式：三元组完全相同的相邻条目，标记必须递增（= 保持输入顺序）。
    bool stableWithinEqualKeys(const std::vector<MeshDrawCommand>& commands)
    {
        for (size_t i = 1; i < commands.size(); ++i)
        {
            const MeshDrawCommand& previous = commands[i - 1u];
            const MeshDrawCommand& current = commands[i];
            const bool sameKeys = previous.pipelineKey == current.pipelineKey &&
                                  previous.materialId == current.materialId &&
                                  previous.depthKey == current.depthKey;
            if (sameKeys && previous.indexCount >= current.indexCount) { return false; }
        }
        return true;
    }

    // 「除 sortKey 外一个字节都不许变」：两边 sortKey 清零，各自按标记排序后逐条 memcmp。
    bool sameExceptSortKey(std::vector<MeshDrawCommand> before, const std::vector<MeshDrawCommand>& after)
    {
        std::vector<MeshDrawCommand> sortedAfter = after;
        if (before.size() != sortedAfter.size()) { return false; }
        for (MeshDrawCommand& command : before) { command.sortKey = 0u; }
        for (MeshDrawCommand& command : sortedAfter) { command.sortKey = 0u; }
        const auto byMarker = [](const MeshDrawCommand& lhs, const MeshDrawCommand& rhs)
        { return lhs.indexCount < rhs.indexCount; };
        std::sort(before.begin(), before.end(), byMarker);
        std::sort(sortedAfter.begin(), sortedAfter.end(), byMarker);
        for (size_t i = 0; i < before.size(); ++i)
        {
            if (std::memcmp(&before[i], &sortedAfter[i], sizeof(MeshDrawCommand)) != 0) { return false; }
        }
        return true;
    }

    // 固定种子随机表：键值域很窄（大量同键），专门压稳定性和切换统计。
    // 用 rng() % k 而不是 uniform_int_distribution —— 后者跨实现不保证同一序列。
    std::vector<MeshDrawCommand> randomCommands(std::mt19937& rng, size_t count, bool wideMaterials)
    {
        std::vector<MeshDrawCommand> commands;
        commands.reserve(count);
        for (size_t i = 0; i < count; ++i)
        {
            const uint32_t pipelineKey = static_cast<uint32_t>(rng() % 4u);
            uint32_t materialId = static_cast<uint32_t>(rng() % 6u);
            if (wideMaterials && (rng() % 5u) == 0u)
            {
                // 超过 0xFFFF 的材质号：排序仍按 materialId 本体，只有 sortKey 里那 16 位被截断。
                materialId = 0x10000u + static_cast<uint32_t>(rng() % 8u);
            }
            const uint32_t depthKey = static_cast<uint32_t>(rng() % 8u);
            commands.push_back(makeCommand(static_cast<uint32_t>(i), pipelineKey, materialId, depthKey));
        }
        return commands;
    }

    std::vector<uint32_t> markerOrder(const std::vector<MeshDrawCommand>& commands)
    {
        std::vector<uint32_t> markers;
        markers.reserve(commands.size());
        for (const MeshDrawCommand& command : commands) { markers.push_back(command.indexCount); }
        return markers;
    }
} // namespace

uint32_t sortMeshDrawCommands(std::vector<MeshDrawCommand>& commands)
{
    // sortKey 是本函数唯一允许改写的字段：高 16 位 pipelineKey、低 16 位 materialId。
    // 截断口径（冻结接口的既定行为）：
    //   - materialId 超过 0xFFFF 时只取低 16 位写进 sortKey —— 排序仍用 materialId 本体，
    //     截断只影响 sortKey 这个诊断/预估键，不改 materialId；
    //   - pipelineKey 超过 0xFFFF 时高 16 位被左移挤掉（现实里 pipelineKey 是个位数）。
    for (MeshDrawCommand& command : commands)
    {
        command.sortKey = (command.pipelineKey << 16) | (command.materialId & 0xFFFFu);
    }

    if (commands.size() < 2u)
    {
        return static_cast<uint32_t>(commands.size());
    }

    // 稳定桶排序 = LSD 三趟，每趟都保留上一趟的顺序：
    //   1) 最次要键 depthKey 降序稳定排序（远到近）；
    //   2) materialId 升序稳定分桶；
    //   3) pipelineKey 升序稳定分桶。
    // 终态：pipelineKey 升 -> materialId 升 -> depthKey 降，三元组全同者仍保持输入顺序。
    stableSortByDepthDescending(commands);
    stableBucketAscending(commands, [](const MeshDrawCommand& command) { return command.materialId; });
    stableBucketAscending(commands, [](const MeshDrawCommand& command) { return command.pipelineKey; });
    return static_cast<uint32_t>(commands.size());
}

MeshDrawCommandStats summarizeMeshDrawCommands(const std::vector<MeshDrawCommand>& commands)
{
    // 口径（相邻比较）：从第 2 条起只和前一条比。
    //   pipelineSwitches = 相邻两条 pipelineKey 不同的次数
    //   materialSwitches = 相邻两条 materialId 不同的次数
    // 这两个数与输入顺序强相关 —— 排序的意义就是把它们压小；首条没有前一条可比，不计切换。
    // distinct* 不是相邻段数：它是全表去重后的键个数，与顺序无关（排序副本 + unique）。
    MeshDrawCommandStats stats;
    stats.commands = static_cast<uint32_t>(commands.size());
    for (size_t i = 1; i < commands.size(); ++i)
    {
        if (commands[i].pipelineKey != commands[i - 1u].pipelineKey) { ++stats.pipelineSwitches; }
        if (commands[i].materialId != commands[i - 1u].materialId) { ++stats.materialSwitches; }
    }
    stats.distinctPipelines = countDistinct(commands, [](const MeshDrawCommand& command) { return command.pipelineKey; });
    stats.distinctMaterials = countDistinct(commands, [](const MeshDrawCommand& command) { return command.materialId; });
    return stats;
}

bool selfTest(std::string& report)
{
    report.clear();
    uint64_t checks = 0;
    uint64_t failures = 0;
    std::string detail;

    const auto expect = [&](bool ok, const char* what)
    {
        ++checks;
        if (!ok)
        {
            ++failures;
            if (failures <= 20u)
            {
                detail += "  FAIL ";
                detail += what;
                detail += "\n";
            }
        }
    };

    // ---- 布局：memcmp 判据的前提 ----
    expect(sizeof(MeshDrawCommand) == 56u, "layout: sizeof != 56");
    expect(offsetof(MeshDrawCommand, sortKey) == 52u, "layout: sortKey 不在最后 4 字节");

    // ---- 1) 空表 ----
    {
        std::vector<MeshDrawCommand> empty;
        expect(sortMeshDrawCommands(empty) == 0u, "empty: 排序条数 != 0");
        expect(empty.empty(), "empty: 排序后不再是空表");
        const MeshDrawCommandStats stats = summarizeMeshDrawCommands(empty);
        expect(stats.commands == 0u && stats.pipelineSwitches == 0u && stats.materialSwitches == 0u &&
               stats.distinctPipelines == 0u && stats.distinctMaterials == 0u, "empty: 统计不为全 0");
    }

    // ---- 2) 单条：除 sortKey 外不许动 ----
    {
        std::vector<MeshDrawCommand> single;
        single.push_back(makeCommand(77u, 5u, 2u, 9u));
        single[0].sortKey = 0xDEADBEEFu;
        const MeshDrawCommand before = single[0];
        expect(sortMeshDrawCommands(single) == 1u, "single: 排序条数 != 1");
        expect(single[0].sortKey == ((5u << 16) | 2u), "single: sortKey 公式不符");
        MeshDrawCommand expected = before;
        expected.sortKey = single[0].sortKey;
        expect(std::memcmp(&expected, &single[0], sizeof(MeshDrawCommand)) == 0, "single: 除 sortKey 外被改动");
        const MeshDrawCommandStats stats = summarizeMeshDrawCommands(single);
        expect(stats.commands == 1u && stats.pipelineSwitches == 0u && stats.materialSwitches == 0u &&
               stats.distinctPipelines == 1u && stats.distinctMaterials == 1u, "single: 统计口径不符");
    }

    // ---- 3) 全同键 64 条：必须原序 ----
    {
        std::vector<MeshDrawCommand> sameKeys;
        sameKeys.reserve(64u);
        for (uint32_t i = 0; i < 64u; ++i) { sameKeys.push_back(makeCommand(i, 7u, 3u, 42u)); }
        const std::vector<MeshDrawCommand> original = sameKeys;
        expect(sortMeshDrawCommands(sameKeys) == 64u, "same-keys: 排序条数 != 64");
        bool orderKept = true;
        for (size_t i = 0; i < sameKeys.size(); ++i)
        {
            if (sameKeys[i].indexCount != static_cast<uint32_t>(i)) { orderKept = false; }
        }
        expect(orderKept, "same-keys: 全同键被打乱了（不稳定）");
        expect(sameExceptSortKey(original, sameKeys), "same-keys: 除 sortKey 外被改动");
        const MeshDrawCommandStats stats = summarizeMeshDrawCommands(sameKeys);
        expect(stats.pipelineSwitches == 0u && stats.materialSwitches == 0u, "same-keys: 切换次数不为 0");
        expect(stats.distinctPipelines == 1u && stats.distinctMaterials == 1u, "same-keys: distinct 不为 1");
    }

    // ---- 4) 手算样例：期望顺序写死，切换次数按 runs-1 手算 ----
    {
        std::vector<MeshDrawCommand> fixture;
        fixture.push_back(makeCommand(0u, 2u, 1u, 30u));
        fixture.push_back(makeCommand(1u, 1u, 2u, 10u));
        fixture.push_back(makeCommand(2u, 1u, 1u, 20u));
        fixture.push_back(makeCommand(3u, 2u, 1u, 30u)); // 与 marker=0 三元组全同 -> 稳定性样本
        fixture.push_back(makeCommand(4u, 1u, 1u, 25u));
        fixture.push_back(makeCommand(5u, 0u, 9u, 5u));
        fixture.push_back(makeCommand(6u, 2u, 2u, 1u));
        fixture.push_back(makeCommand(7u, 1u, 2u, 10u)); // 与 marker=1 三元组全同
        const std::vector<MeshDrawCommand> original = fixture;

        const MeshDrawCommandStats beforeStats = summarizeMeshDrawCommands(fixture);
        expect(beforeStats.pipelineSwitches == 6u, "fixture: 排序前 pipelineSwitches 手算应为 6");
        expect(beforeStats.materialSwitches == 4u, "fixture: 排序前 materialSwitches 手算应为 4");
        expect(beforeStats.distinctPipelines == 3u && beforeStats.distinctMaterials == 3u,
               "fixture: 排序前 distinct 手算应为 3/3");

        expect(sortMeshDrawCommands(fixture) == 8u, "fixture: 排序条数 != 8");
        const std::vector<uint32_t> expected = {5u, 4u, 2u, 1u, 7u, 0u, 3u, 6u};
        expect(markerOrder(fixture) == expected, "fixture: 顺序与手算不符（pk 升 / mid 升 / depth 降 / 稳定）");
        expect(orderedBySpec(fixture), "fixture: 谓词不满足");
        expect(stableWithinEqualKeys(fixture), "fixture: 同键相对顺序变了");
        expect(sameExceptSortKey(original, fixture), "fixture: 除 sortKey 外被改动");

        const MeshDrawCommandStats afterStats = summarizeMeshDrawCommands(fixture);
        expect(afterStats.pipelineSwitches == 2u, "fixture: 排序后 pipelineSwitches 手算应为 2");
        expect(afterStats.materialSwitches == 4u, "fixture: 排序后 materialSwitches 手算应为 4");
        expect(afterStats.pipelineSwitches == bruteSwitchCount(fixture, true), "fixture: pipeline 切换与暴力计数不符");
        expect(afterStats.materialSwitches == bruteSwitchCount(fixture, false), "fixture: material 切换与暴力计数不符");
        expect(afterStats.pipelineSwitches < beforeStats.pipelineSwitches, "fixture: 排序没能压掉 pipeline 切换");
        expect(afterStats.commands == 8u, "fixture: commands 计数不符");
    }

    // ---- 5) sortKey 写回公式与两处截断 ----
    {
        std::vector<MeshDrawCommand> keys;
        keys.push_back(makeCommand(0u, 0u, 0u, 0u));
        keys.push_back(makeCommand(1u, 1u, 0xFFFFu, 0u));
        keys.push_back(makeCommand(2u, 3u, 0x1ABCDu, 0u));       // materialId 超 0xFFFF：低 16 位为准
        keys.push_back(makeCommand(3u, 0x00010002u, 7u, 0u));    // pipelineKey 超 0xFFFF：高 16 位被挤掉
        keys.push_back(makeCommand(4u, 0u, 0xFFFFFFFFu, 0u));    // 全 1 材质号 -> 0xFFFF
        sortMeshDrawCommands(keys);

        std::vector<MeshDrawCommand> byMarker = keys;
        std::sort(byMarker.begin(), byMarker.end(), [](const MeshDrawCommand& lhs, const MeshDrawCommand& rhs)
                  { return lhs.indexCount < rhs.indexCount; });
        expect(byMarker[0].sortKey == 0x00000000u, "sortKey: pk=0 mid=0 应为 0");
        expect(byMarker[1].sortKey == 0x0001FFFFu, "sortKey: pk=1 mid=0xFFFF 应为 0x0001FFFF");
        expect(byMarker[2].sortKey == 0x0003ABCDu, "sortKey: materialId 截断到低 16 位不符");
        expect(byMarker[2].materialId == 0x1ABCDu, "sortKey: materialId 本体被截断了（只许截 sortKey）");
        expect(byMarker[3].sortKey == 0x00020007u, "sortKey: pipelineKey 高位未被左移挤掉");
        expect(byMarker[4].sortKey == 0x0000FFFFu, "sortKey: materialId 全 1 应为 0xFFFF");
    }

    // ---- 6) 1000 条固定种子随机：谓词 / 稳定 / 置换 / 幂等 / 统计 ----
    {
        const uint32_t seed = 20261130u;
        std::mt19937 rng(seed);
        std::vector<MeshDrawCommand> commands = randomCommands(rng, 1000u, true);
        const std::vector<MeshDrawCommand> original = commands;

        const MeshDrawCommandStats beforeStats = summarizeMeshDrawCommands(commands);
        expect(beforeStats.pipelineSwitches == bruteSwitchCount(commands, true), "random: 排序前 pipeline 切换与暴力计数不符");
        expect(beforeStats.materialSwitches == bruteSwitchCount(commands, false), "random: 排序前 material 切换与暴力计数不符");

        expect(sortMeshDrawCommands(commands) == 1000u, "random: 排序条数 != 1000");
        expect(orderedBySpec(commands), "random: 谓词不满足");
        expect(stableWithinEqualKeys(commands), "random: 同键相对顺序变了（不稳定）");
        expect(sameExceptSortKey(original, commands), "random: 除 sortKey 外被改动");

        const MeshDrawCommandStats stats = summarizeMeshDrawCommands(commands);
        expect(stats.commands == 1000u, "random: commands != 1000");
        expect(stats.pipelineSwitches == bruteSwitchCount(commands, true), "random: 排序后 pipeline 切换与暴力计数不符");
        expect(stats.materialSwitches == bruteSwitchCount(commands, false), "random: 排序后 material 切换与暴力计数不符");
        // 按 pipelineKey 排好之后，pipeline 段数必须等于不同 pipeline 数，切换次数 = 段数 - 1。
        expect(stats.pipelineSwitches + 1u == stats.distinctPipelines, "random: 排序后 pipelineSwitches 与 distinct 不自洽");
        expect(stats.pipelineSwitches < beforeStats.pipelineSwitches, "random: 排序没能压掉 pipeline 切换");
        expect(stats.distinctPipelines <= 4u && stats.distinctMaterials >= 6u, "random: distinct 超出构造范围（计数口径可疑）");

        // 幂等：再排一次，整表（含 sortKey）逐字节不变。
        std::vector<MeshDrawCommand> again = commands;
        sortMeshDrawCommands(again);
        expect(again.size() == commands.size(), "random: 幂等后条数变了");
        expect(std::memcmp(again.data(), commands.data(), commands.size() * sizeof(MeshDrawCommand)) == 0,
               "random: 排序不幂等（第二趟改变了表）");

        // distinct 与输入顺序无关：同一批命令洗牌后 distinct 必须一致。
        std::vector<MeshDrawCommand> shuffled = original;
        std::mt19937 shuffleRng(seed ^ 0x5A5A5A5Au);
        for (size_t i = shuffled.size(); i > 1u; --i)
        {
            std::swap(shuffled[i - 1u], shuffled[shuffleRng() % i]);
        }
        const MeshDrawCommandStats shuffledStats = summarizeMeshDrawCommands(shuffled);
        expect(shuffledStats.distinctPipelines == stats.distinctPipelines, "random: distinctPipelines 随顺序变化");
        expect(shuffledStats.distinctMaterials == stats.distinctMaterials, "random: distinctMaterials 随顺序变化");
    }

    report += "draw command list: sizeof=" + std::to_string(sizeof(MeshDrawCommand)) +
              " sortKey=(pipelineKey<<16)|(materialId&0xFFFF), order pipeline asc -> material asc -> depthKey desc (stable)\n";

    const uint32_t switchDropExample = 6u; // 上面 fixture 的排序前 pipeline 切换数
    report += "draw command list: bucket sort 1x1000 random(seed 20261130) + fixtures(0/1/64/same-key/mixed), "
              "fixture pipelineSwitches " + std::to_string(switchDropExample) + " -> 2, checks " +
              std::to_string(checks) + ", failures " + std::to_string(failures) + "\n";
    report += detail;
    report += (failures == 0u) ? "draw command list: PASS" : "draw command list: FAIL";
    return failures == 0u;
}
} // namespace tiny::mesh