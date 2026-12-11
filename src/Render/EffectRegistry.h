#pragma once

#include <string>
#include <vector>

namespace tiny
{

// ===========================================================================
// B20：效果注册表
//
// 为什么要有：每个效果都带一整套「组件 + CVar + Pass + 面板 + 金标 + 帧预算」，
// 以前这些信息散落在 CVar 注册、Pass 实现、Golden.ps1 三处，新增一个效果要改三处、
// 而且漏了「开关对金标」也没人发现。注册表把这份元数据收成一处：
//   1. tools/Golden.ps1 -AutoEffectCases 直接按注册表生成 on/off 两条用例；
//   2. tools/PreCommit.ps1 的 effect-golden 步骤核对「注册过的效果都有金标」；
//   3. 面板与统计面板按 id 找预算，做超限提示。
//
// 约定：
//   * cvar 为空表示该效果没有独立开关（例如 tonemap 走 r.grade.*）；
//   * onValue/offValue 是给 --set 用的字面量（布尔效果写 true/false）；
//   * budgetMs 是「1080p、showcase 场景」下的目标，不是上限，超 20% 视为回归。
// ===========================================================================
struct EffectDescriptor
{
    std::string id;             // 稳定 id，金标用例名用它：p9-effect-<id>
    std::string label;          // 面板 / 报告里的名字（ASCII）
    std::string componentType;  // 承载参数的场景组件（空 = 无组件）
    std::string cvar;           // 开关 CVar（空 = 没有独立开关）
    std::string onValue;        // --set <cvar>=<onValue> 让效果生效
    std::string offValue;       // --set <cvar>=<offValue> 让效果关闭
    std::string passName;       // RenderGraph 里的 Pass 名（便于对账）
    float budgetMs = 0.5f;      // 1080p 目标耗时
    bool enabledByDefault = true;
    // 可选：金标用例专用机位（空 = 用 Golden.ps1 的默认 p9 机位）。
    // 屏幕空间效果的开关金标必须「效果真的可见」，否则 on/off 两图相同、这条金标什么也测不到。
    std::string camera;
    // 可选：金标用例追加的命令行参数（空格分隔，空 = 不追加）。
    // TD-39：运动模糊在静止机位下是空操作，必须配合 --camera-pan 让相机真的动起来，
    // 否则 on/off 两张图逐像素相同 —— 那样的"金标对"什么也没测到。
    std::string extraArgs;
};

class EffectRegistry
{
public:
    static EffectRegistry& instance();

    // 重复 id 会被忽略并返回 false（注册表不改已有条目，避免两处打架）。
    bool add(const EffectDescriptor& descriptor);

    const EffectDescriptor* find(const std::string& id) const;
    const std::vector<EffectDescriptor>& all() const { return effects; }
    std::size_t count() const { return effects.size(); }

    // 机器可读的一行一条，供 tools/Golden.ps1 解析。
    void dump() const;

    bool selfTest(std::string& report) const;

private:
    EffectRegistry();
    std::vector<EffectDescriptor> effects;
};

} // namespace tiny
