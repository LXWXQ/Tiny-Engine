#pragma once

#include "Editor/EditorPanel.h"
#include "RHI/StatRegistry.h"
#include "RHI/StatHistory.h"

#include <string>
#include <vector>

namespace editor
{

// ===========================================================================
// B23：场景统计与效果预算面板（R2）
//
// 数据只有两个来源，面板自己不算任何数字：
//   * tiny::stats::Registry —— 帧 / 绘制 / 剔除 / 渲染图 / 每个 Pass 的 cpuMs；
//   * tiny::EffectRegistry  —— 每个效果的 1080p 预算，用来标红超限。
//
// 刷新上限 4 次/秒（任务书 §3 B23 的数据通路要求）：统计表每秒读四次就够，
// 每次读都重建快照，避免在 ImGui 里直接读注册表导致每帧抖动。
// 默认可见性跟 r.ui.statPanel 走（缺省关），View 菜单里可以打开。
// ===========================================================================
class StatsPanel : public EditorPanel
{
public:
    StatsPanel();

    const char* name() const override { return "Stats"; }
    // B23：无 ImGui 的读数自检（喂给 --stats-panel-selftest）。只读注册表与效果表，
    // 所以能直接跑在无头自检路径里 —— 面板本身不需要被构造。
    static bool selfTest(std::string& report);
    void draw(EditorState& state) override;

private:
    struct EffectRow
    {
        std::string id;
        std::string pass;
        float budgetMs = 0.0f;
        bool hasStat = false;
        double averageMs = 0.0;
        double peakMs = 0.0;
    };

    void refresh();
    void drawCurves();

    double lastRefreshTime = -1.0;
    std::vector<tiny::stats::Entry> entries;
    std::vector<EffectRow> effects;
    // B7：每个 GPU Pass 一条曲线。数据是 History 里 240 帧窗口的副本 —— 面板刷新
    // 4 Hz，直接读环形缓冲会在两次刷新之间被覆盖一半，画出来的折线会跳。
    struct CurveRow
    {
        std::string pass;
        float budgetMs = 0.0f;      // 来自 EffectRegistry，0 = 没有预算
        double last = 0.0;
        double average = 0.0;
        double peak = 0.0;
        int samples = 0;
        std::vector<float> values;  // 旧 → 新
    };
    std::vector<CurveRow> curves;

    double fps = 0.0;
    double cpuMs = 0.0;
    double draws = 0.0;
    double triangles = 0.0;
    double objects = 0.0;
};

} // namespace editor
