#include "Render/VisibleIdList.h"

#include <algorithm>
#include <sstream>
#include <vector>

namespace tiny::gpubatch
{
    namespace
    {
        uint32_t alignUp(uint32_t value, uint32_t alignment)
        {
            return (value + alignment - 1u) / alignment * alignment;
        }

        bool checkCase(const char* name, uint32_t got, uint32_t want, std::ostringstream& out)
        {
            if (got == want)
                return true;
            out << "  [FAIL] " << name << " got=" << got << " want=" << want << "\n";
            return false;
        }
    } // namespace

    uint32_t nextVisibleIdCapacity(uint32_t current, uint32_t need)
    {
        if (need <= current && current >= kVisibleIdMinCapacity)
            return current;
        uint32_t grown = current > (0xFFFFFFFFu / kVisibleIdGrowNum) ? 0xFFFFFFFFu
                                                                     : current * kVisibleIdGrowNum / kVisibleIdGrowDen;
        uint32_t target = std::max({ grown, need, kVisibleIdMinCapacity });
        return alignUp(target, kVisibleIdAlign);
    }

    VisibleIdAudit auditVisibleIdList(const uint32_t* ids, uint32_t count, uint32_t capacity,
                                      const VisibleIdGroupSpan* spans, uint32_t groupCount,
                                      uint32_t instanceCount)
    {
        VisibleIdAudit report;
        report.count = count;
        report.capacity = capacity;
        if (count > capacity)
        {
            report.reason = "count exceeds capacity";
            return report;
        }
        if (count > 0u && ids == nullptr)
        {
            report.reason = "list pointer is null";
            return report;
        }

        // 组段必须首尾相接：listStart 等于前面各组 visibleCount 的前缀和。
        uint32_t prefix = 0u;
        for (uint32_t g = 0; g < groupCount; ++g)
        {
            const VisibleIdGroupSpan& span = spans[g];
            if (span.listStart != prefix)
                ++report.prefixBreaks;
            if (span.visibleCount > span.instanceCount)
                ++report.misplaced;
            prefix += span.visibleCount;
        }
        if (prefix != count)
        {
            ++report.prefixBreaks;
            if (report.reason.empty())
                report.reason = "sum of visibleCount does not match count";
        }

        // 逐组核对落位，再用一张 seen 表查重复。
        std::vector<uint8_t> seen(instanceCount, 0u);
        for (uint32_t g = 0; g < groupCount; ++g)
        {
            const VisibleIdGroupSpan& span = spans[g];
            const uint32_t begin = span.listStart;
            const uint32_t end = std::min(begin + span.visibleCount, count);
            for (uint32_t i = begin; i < end; ++i)
            {
                const uint32_t id = ids[i];
                if (id >= instanceCount)
                {
                    ++report.outOfRange;
                    continue;
                }
                if (id < span.firstInstance || id >= span.firstInstance + span.instanceCount)
                    ++report.misplaced;
                if (seen[id] != 0u)
                    ++report.duplicates;
                seen[id] = 1u;
            }
        }

        report.valid = report.outOfRange == 0u && report.misplaced == 0u && report.duplicates == 0u &&
                       report.prefixBreaks == 0u;
        if (report.valid)
            report.reason = "ok";
        else if (report.reason.empty())
            report.reason = "list integrity check failed";
        return report;
    }

    bool selfTest(std::string& report)
    {
        std::ostringstream out;
        bool ok = true;
        int cases = 0;

        // 容量策略：下限、够用不动、增长对齐、只增不减。
        ok &= checkCase("cap/min", nextVisibleIdCapacity(0u, 1u), kVisibleIdMinCapacity, out); ++cases;
        ok &= checkCase("cap/hold", nextVisibleIdCapacity(512u, 300u), 512u, out); ++cases;
        ok &= checkCase("cap/grow-1.25", nextVisibleIdCapacity(512u, 600u), 640u, out); ++cases;
        ok &= checkCase("cap/grow-align", nextVisibleIdCapacity(640u, 800u), 832u, out); ++cases;
        ok &= checkCase("cap/exact-align", nextVisibleIdCapacity(512u, 512u), 512u, out); ++cases;
        ok &= checkCase("cap/from-zero-big", nextVisibleIdCapacity(0u, 1000u), 1024u, out); ++cases;

        // 完整性判据：一条完整列表过检，四种破坏各自被抓到。
        // 组 0：实例 0..2 → 列表 [0,3) 取 0,2,1；组 1：实例 3..5 → 列表 [3,5) 取 3,5；组 2：实例 6..7 → 列表 [5,6) 取 7。
        const uint32_t ids[6] = { 0u, 2u, 1u, 3u, 5u, 7u };
        const VisibleIdGroupSpan spans[3] = {
            { 0u, 3u, 3u, 0u },
            { 3u, 3u, 2u, 3u },
            { 6u, 2u, 1u, 5u },
        };
        VisibleIdAudit good = auditVisibleIdList(ids, 6u, 64u, spans, 3u, 8u);
        ok &= checkCase("audit/valid", good.valid ? 1u : 0u, 1u, out); ++cases;
        ok &= checkCase("audit/valid-count", good.count, 6u, out); ++cases;

        // 反例 1：容量不足。
        VisibleIdAudit overCap = auditVisibleIdList(ids, 6u, 4u, spans, 3u, 8u);
        ok &= checkCase("audit/capacity", overCap.valid ? 1u : 0u, 0u, out); ++cases;

        // 反例 2：越界 id。
        uint32_t badRange[6] = { 0u, 2u, 1u, 3u, 5u, 9u };
        VisibleIdAudit range = auditVisibleIdList(badRange, 6u, 64u, spans, 3u, 8u);
        ok &= checkCase("audit/range", range.outOfRange, 1u, out); ++cases;

        // 反例 3：重复 id（同一实例被收两次）。
        uint32_t dup[6] = { 0u, 2u, 1u, 3u, 3u, 7u };
        VisibleIdAudit dupReport = auditVisibleIdList(dup, 6u, 64u, spans, 3u, 8u);
        ok &= checkCase("audit/dup", dupReport.duplicates, 1u, out); ++cases;

        // 反例 4：落错组（实例 1 属于组 0，却被写进组 1 的段里）。
        uint32_t mis[6] = { 0u, 2u, 1u, 1u, 5u, 7u };
        VisibleIdAudit misplaced = auditVisibleIdList(mis, 6u, 64u, spans, 3u, 8u);
        ok &= checkCase("audit/misplaced", misplaced.misplaced, 1u, out); ++cases;

        // 反例 5：组段前缀不连续。
        const VisibleIdGroupSpan brokenSpans[3] = {
            { 0u, 3u, 3u, 0u }, { 3u, 3u, 2u, 4u }, { 6u, 2u, 1u, 5u },
        };
        VisibleIdAudit broken = auditVisibleIdList(ids, 6u, 64u, brokenSpans, 3u, 8u);
        ok &= checkCase("audit/prefix", broken.prefixBreaks >= 1u ? 1u : 0u, 1u, out); ++cases;
        ok &= checkCase("audit/prefix-invalid", broken.valid ? 1u : 0u, 0u, out); ++cases;

        // 反例 6：visibleCount 总和与 count 不一致。
        VisibleIdAudit sumMismatch = auditVisibleIdList(ids, 5u, 64u, spans, 3u, 8u);
        ok &= checkCase("audit/sum", sumMismatch.valid ? 1u : 0u, 0u, out); ++cases;

        // 空列表：0 个可见也要过检。
        const VisibleIdGroupSpan emptySpans[2] = { { 0u, 4u, 0u, 0u }, { 4u, 4u, 0u, 0u } };
        VisibleIdAudit empty = auditVisibleIdList(nullptr, 0u, 64u, emptySpans, 2u, 8u);
        ok &= checkCase("audit/empty", empty.valid ? 1u : 0u, 1u, out); ++cases;

        out << "  visibleIdList selftest: " << cases << " cases" << (ok ? " PASS" : " FAIL") << "\n";
        report = out.str();
        return ok;
    }
} // namespace tiny::gpubatch