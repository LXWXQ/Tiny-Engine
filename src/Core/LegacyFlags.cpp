#include "Core/LegacyFlags.h"

#include "Core/CVar.h"

#include <cstdio>

namespace tiny::legacy
{
namespace
{

// 顺序 = 人读顺序（按 flag 字母序）。新增一个旧参数只需要在这里加一行，
// 不需要再动 main.cpp 的长链、Application 的 Requested 字段和注入块。
const Alias kAliases[] = {
    { "--gpu-scene", "r.gpuscene.force", "true", "P2：强制走 GPU 场景（等价 --set r.gpuscene.force=true）" },
    { "--no-async-split", "r.render.noAsyncSplit", "true", "T-07：退回单次提交，不给渲染图第二段图形命令缓冲" },
    { "--no-gpu-scene", "r.gpuscene.enabled", "false", "P2：关掉 GPU 场景，退回逐模型合并缓冲之外的路径" },
    { "--no-merged-buffers", "r.gpuscene.noMergedBuffers", "true", "P2 对照臂：逐模型独立缓冲（决策 108 的倍率基准）" },
    { "--no-meshlet-hiz", "r.meshlet.hzb", "false", "P6-3 复辟：关掉 Hi-Z 金字塔生产与簇遮挡剔除（退回只用视锥 + LOD）" },
    { "--meshlet-visibility", "r.meshlet.visibility", "true", "P6-5 ⑤：meshlet 片元把 (簇号, 簇内三角形号) 写进 R32_UINT 可见性图（接进 G-Buffer）" },
    { "--no-pass-cull", "r.render.passCull", "false", "T-05：Pass 剔除整体回退（缺省本就是关）" },
    { "--no-single-frame-targets", "r.render.noSingleFrameTargets", "true",
      "T-04b：关掉「同帧目标合成一张」，跨帧目标重叠两个帧槽" },
    { "--pass-cull", "r.render.passCull", "true", "T-05：打开 Pass 剔除（本引擎暂无输出无人读的 Pass，供实验）" },
    { "--pass-cull-dry-run", "r.render.passCullDryRun", "true", "T-05：只打印会被剔除的 Pass，不真的跳过" },
    { "--single-frame-targets", "r.render.noSingleFrameTargets", "false", "T-04b：显式打开（缺省就是开）" },
    { "--no-bloom", "r.render.noBloom", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--bloom", "r.render.bloom", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-ssao", "r.render.noSsao", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-taa", "r.render.noTaa", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-water", "r.render.noWater", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-ssr", "r.render.noSsr", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-hiz", "r.render.noHiZ", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-shadows", "r.render.noShadows", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-shadow-batch", "r.render.noShadowBatch", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-terrain-batch", "r.render.noTerrainBatch", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-csm", "r.render.noCsm", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-vsm", "r.render.noVsm", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--vsm", "r.render.vsm", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
    { "--no-origin-rebase", "r.streaming.noOriginRebase", "true", "决策 152：迁移自 main.cpp 长链的旧开关（缺省值与原分支一致）" },
};

constexpr std::size_t kAliasCount = sizeof(kAliases) / sizeof(kAliases[0]);

} // namespace

const Alias* aliases()
{
    return kAliases;
}

std::size_t aliasCount()
{
    return kAliasCount;
}

bool apply(const std::string& flag, cvar::Registry& registry, bool& matched, std::string& error)
{
    matched = false;
    for (std::size_t i = 0; i < kAliasCount; ++i)
    {
        if (flag != kAliases[i].flag)
        {
            continue;
        }
        matched = true;
        return registry.set(kAliases[i].cvar, kAliases[i].value, error);
    }
    return true;
}

bool selfTest(std::string& report)
{
    // 每个表项用一份全新的注册表，并且把「目标 CVar 的缺省值」设成与表项声明值相反：
    // 同名 Bool 重复注册不会覆盖当前值（决策 129 的坑），而同一 CVar 有两条相反表项，
    // 共享一份注册表时总有一条无法自证「写入真的生效」。
    const auto makeRegistry = [](const char* target, bool targetDefault)
    {
        cvar::Registry registry;
        const auto add = [&registry, target, targetDefault](const char* name, bool defaultValue)
        {
            registry.registerBool(name, (std::string(name) == target) ? targetDefault : defaultValue, "selftest");
        };
        add("r.gpuscene.enabled", true);
        add("r.gpuscene.force", false);
        add("r.gpuscene.noMergedBuffers", false);
        add("r.meshlet.hzb", true);
        add("r.meshlet.visibility", false);
        add("r.render.passCull", false);
        add("r.render.passCullDryRun", false);
        add("r.render.noAsyncSplit", false);
        add("r.render.noSingleFrameTargets", false);
        add("r.render.noBloom", false);
        add("r.render.bloom", false);
        add("r.render.noSsao", false);
        add("r.render.noTaa", false);
        add("r.render.noWater", false);
        add("r.render.noSsr", false);
        add("r.render.noHiZ", false);
        add("r.render.noShadows", false);
        add("r.render.noShadowBatch", false);
        add("r.render.noTerrainBatch", false);
        add("r.render.noCsm", false);
        add("r.render.noVsm", false);
        add("r.render.vsm", false);
        add("r.streaming.noOriginRebase", false);
        return registry;
    };

    int failures = 0;
    report += "[legacy] 旧开关别名表自检\n";
    for (std::size_t i = 0; i < kAliasCount; ++i)
    {
        const Alias& alias = kAliases[i];
        bool ok = true;
        std::string why;

        if (alias.flag == nullptr || alias.flag[0] != '-' || alias.flag[1] != '-')
        {
            ok = false;
            why = "flag 必须以 -- 开头";
        }
        for (std::size_t j = 0; ok && j < kAliasCount; ++j)
        {
            if (j != i && std::string(kAliases[j].flag) == alias.flag)
            {
                ok = false;
                why = "flag 重复";
            }
        }
        bool parsed = false;
        if (ok && !cvar::Registry::parseBool(alias.value, parsed))
        {
            ok = false;
            why = "value 不是合法布尔文本";
        }
        if (ok)
        {
            cvar::Registry registry = makeRegistry(alias.cvar, !parsed);
            const cvar::Entry* entry = registry.find(alias.cvar);
            if (entry == nullptr || entry->type != cvar::Type::Bool)
            {
                ok = false;
                why = "目标 CVar 未注册或不是 Bool";
            }
            else
            {
                std::string error;
                bool matched = false;
                if (!apply(alias.flag, registry, matched, error) || !matched || !error.empty())
                {
                    ok = false;
                    why = "apply 失败：" + error;
                }
                else if (registry.getBool(alias.cvar) != parsed)
                {
                    ok = false;
                    why = "写入后读回的值与表项不一致";
                }
            }
        }
        report += ok ? "  [ok] " : "  [FAIL] ";
        report += alias.flag;
        report += " -> ";
        report += alias.cvar;
        report += " = ";
        report += alias.value;
        report += "\n";
        if (!ok)
        {
            report += "         " + why + "\n";
            ++failures;
        }
    }

    // 未知名必须不命中。
    {
        cvar::Registry registry = makeRegistry("r.render.passCull", false);
        bool matched = true;
        std::string error;
        apply("--definitely-not-a-flag", registry, matched, error);
        if (matched)
        {
            report += "  [FAIL] 未知名被误命中\n";
            ++failures;
        }
        else
        {
            report += "  [ok] 未知名不命中\n";
        }
    }

    report += failures == 0 ? "[legacy] 别名表 PASS" : "[legacy] 别名表 FAIL";
    report += " | aliases=" + std::to_string(kAliasCount) + " failures=" + std::to_string(failures) + "\n";
    return failures == 0;
}

} // namespace tiny::legacy
