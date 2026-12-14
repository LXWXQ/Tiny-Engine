#include "Editor/panels/StatsPanel.h"

#include "Core/CVar.h"
#include "Core/FrameTiming.h"
#include "Editor/EditorState.h"
#include "Render/EffectRegistry.h"
#include "RHI/StatRegistry.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <sstream>

namespace editor
{

StatsPanel::StatsPanel()
{
    // r.ui.statPanel 是运行期 HUD 的开关，这里复用它作为「编辑器统计面板默认打开」的开关：
    // 两个地方看的是同一批数字，用户不需要再学一个 CVar。
    visible = tiny::cvar::Registry::instance().getBool("r.ui.statPanel");

    // 统计注册表默认是关的（r.stats.registry），关着时 observe 全是空操作 ——
    // 面板打开却显示一堆 0 是最糟的体验，所以打开面板就顺手把采集打开。
    if (visible)
    {
        std::string error;
        tiny::cvar::Registry::instance().set("r.stats.registry", "true", error);
    }
}

void StatsPanel::refresh()
{
    tiny::stats::Registry& registry = tiny::stats::Registry::instance();
    entries = registry.entries();

    const auto read = [&registry](const char* name) -> double
    {
        const tiny::stats::Entry* entry = registry.find(name);
        return entry != nullptr ? entry->value : 0.0;
    };
    // TD#32：帧时间只有一条来源（注册表 EMA）。状态栏读的是同一个函数，
    // 所以两处数字不可能再对不上；注册表关掉时才回退到「上一帧」的裸值。
    const tiny::frametiming::Sample timing = tiny::frametiming::current();
    fps = timing.valid ? timing.fps : read("frame.fps");
    cpuMs = timing.valid ? timing.ms : read("frame.cpuMs");
    draws = read("draw.calls");
    triangles = read("draw.triangles");
    objects = read("scene.objects");

    effects.clear();
    for (const tiny::EffectDescriptor& descriptor : tiny::EffectRegistry::instance().all())
    {
        EffectRow row;
        row.id = descriptor.id;
        row.pass = descriptor.passName;
        row.budgetMs = descriptor.budgetMs;
        if (!descriptor.passName.empty())
        {
            if (const tiny::stats::Entry* entry = registry.find(descriptor.passName + ".cpuMs"))
            {
                row.hasStat = true;
                row.averageMs = entry->average;
                row.peakMs = entry->peak;
            }
        }
        effects.push_back(std::move(row));
    }

    // B7：把 240 帧窗口展开成连续数组。Pass 名来自 GpuTimer（不含 gpu. 前缀），
    // 预算从 EffectRegistry 里按 passName 反查 —— 两边都没有的 Pass 就是「没预算」。
    curves.clear();
    for (const tiny::stats::History::Series& series : tiny::stats::History::instance().series())
    {
        if (series.count <= 0)
            continue;

        CurveRow row;
        row.pass = series.name;
        row.last = series.last;
        row.average = series.average;
        row.peak = series.peak;
        row.samples = series.count;
        tiny::stats::History::instance().samplesOf(series, row.values);

        for (const tiny::EffectDescriptor& descriptor : tiny::EffectRegistry::instance().all())
        {
            if (!descriptor.passName.empty() && descriptor.passName == series.name)
            {
                row.budgetMs = descriptor.budgetMs;
                break;
            }
        }
        curves.push_back(std::move(row));
    }
}

void StatsPanel::draw(EditorState& /*state*/)
{
    if (!visible)
        return;

    // 刷新上限 4 次/秒。
    const double now = ImGui::GetTime();
    if (lastRefreshTime < 0.0 || now - lastRefreshTime >= 0.25)
    {
        lastRefreshTime = now;
        refresh();
    }

    // 固定落在视口右侧，避免和 Material / Render 面板叠在一起（首次使用时生效）。
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - 620.0f, viewport->WorkPos.y + 60.0f),
        ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(460.0f, 520.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(name(), &visible))
    {
        ImGui::End();
        return;
    }

    ImGui::Text("Frame: %.1f FPS | %.3f ms | objects %.0f | draws %.0f | triangles %.0f",
        fps, cpuMs, objects, draws, triangles);

    // B23：一屏之内也要能看出「有几项超预算」，而不是自己去数红行。
    std::size_t overCount = 0;
    std::size_t budgetCount = 0;
    for (const EffectRow& row : effects)
    {
        if (row.budgetMs > 0.0f) ++budgetCount;
        if (row.hasStat && row.budgetMs > 0.0f && row.averageMs > static_cast<double>(row.budgetMs) * 1.2)
            ++overCount;
    }
    ImGui::TextColored(overCount > 0 ? ImVec4(1.0f, 0.42f, 0.42f, 1.0f) : ImVec4(0.62f, 0.90f, 0.62f, 1.0f),
        "over budget %.0f / %zu", static_cast<double>(overCount), budgetCount);

    bool collecting = tiny::cvar::Registry::instance().getBool("r.stats.registry");
    if (ImGui::Checkbox("Collect statistics", &collecting))
    {
        std::string error;
        tiny::cvar::Registry::instance().set("r.stats.registry", collecting ? "true" : "false", error);
        lastRefreshTime = -1.0;   // 立刻刷新一次，别让用户看着旧数字
    }
    ImGui::SameLine();
    ImGui::TextDisabled("refresh <= 4 Hz | stat registry + effect registry");
    ImGui::Separator();

    if (ImGui::BeginTable("##effects", 5, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV))
    {
        ImGui::TableSetupColumn("Effect");
        ImGui::TableSetupColumn("Pass");
        ImGui::TableSetupColumn("avg ms", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("peak ms", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("budget", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableHeadersRow();

        for (const EffectRow& row : effects)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("%s", row.id.c_str());
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", row.pass.empty() ? "-" : row.pass.c_str());

            const bool overBudget = row.hasStat && row.averageMs > static_cast<double>(row.budgetMs) * 1.2;
            const bool nearBudget = row.hasStat && row.averageMs > static_cast<double>(row.budgetMs);

            ImGui::TableNextColumn();
            if (row.hasStat)
                ImGui::TextColored(overBudget ? ImVec4(1.0f, 0.42f, 0.42f, 1.0f)
                                   : nearBudget ? ImVec4(1.0f, 0.82f, 0.35f, 1.0f)
                                                : ImVec4(0.62f, 0.90f, 0.62f, 1.0f),
                    "%.3f", row.averageMs);
            else
                ImGui::TextDisabled("n/a");

            ImGui::TableNextColumn();
            if (row.hasStat)
                ImGui::Text("%.3f", row.peakMs);
            else
                ImGui::TextDisabled("-");

            ImGui::TableNextColumn();
            ImGui::TextDisabled("%.2f", static_cast<double>(row.budgetMs));
        }
        ImGui::EndTable();
    }

    ImGui::TextDisabled("red: > 120%% of budget | yellow: over budget | grey n/a: pass publishes no cpuMs");
    ImGui::Separator();

    if (ImGui::CollapsingHeader("GPU pass curves (240 frames)", ImGuiTreeNodeFlags_DefaultOpen))
        drawCurves();

    if (ImGui::CollapsingHeader("All statistics", ImGuiTreeNodeFlags_DefaultOpen))
    {
        std::string lastGroup;
        for (const tiny::stats::Entry& entry : entries)
        {
            if (entry.group != lastGroup)
            {
                lastGroup = entry.group;
                ImGui::TextDisabled("[%s]", lastGroup.c_str());
            }
            ImGui::Text("  %s = %.3f %s", entry.name.c_str(), entry.value, entry.unit.c_str());
            ImGui::SameLine(300.0f);
            ImGui::TextDisabled("avg %.3f | peak %.3f | %u frames", entry.average, entry.peak, entry.frames);
        }
    }

    ImGui::End();
}

void StatsPanel::drawCurves()
{
    if (curves.empty())
    {
        ImGui::TextDisabled("no GPU pass samples: start with --gpu-timing to collect (B7)");
        return;
    }

    ImGui::TextDisabled("window %d frames | orange line = effect budget | 4 Hz refresh",
        static_cast<int>(tiny::stats::History::kCapacity));

    for (const CurveRow& row : curves)
    {
        // 纵轴上限：峰值 / 预算 / 窗口最大值三者取大，再留 15% 余量 ——
        // 否则一次尖峰会把整条曲线压成一条平线。
        float top = row.budgetMs;
        top = top > static_cast<float>(row.peak) ? top : static_cast<float>(row.peak);
        for (float value : row.values)
            top = value > top ? value : top;
        if (top <= 0.0f)
            top = 1.0f;
        top *= 1.15f;

        ImGui::Text("%s  last %.3f  avg %.3f  peak %.3f ms  (%d frames)", row.pass.c_str(), row.last, row.average,
            row.peak, row.samples);
        if (row.budgetMs > 0.0f)
        {
            ImGui::SameLine();
            const bool over = row.average > static_cast<double>(row.budgetMs);
            ImGui::TextColored(over ? ImVec4(1.0f, 0.55f, 0.45f, 1.0f) : ImVec4(0.72f, 0.78f, 0.82f, 1.0f),
                "budget %.2f ms", static_cast<double>(row.budgetMs));
        }

        if (row.samples > 0)
        {
            ImGui::PushID(row.pass.c_str());
            ImGui::PlotLines("##curve", row.values.data(), row.samples, 0, nullptr, 0.0f, top, ImVec2(-1.0f, 64.0f));

            // ImGui 的 PlotLines 没有「预算线」参数，用 item 矩形自己画一条：
            // 预算 / 纵轴上限 就是它在图里的相对高度。
            if (row.budgetMs > 0.0f && row.budgetMs < top)
            {
                const ImVec2 min = ImGui::GetItemRectMin();
                const ImVec2 max = ImGui::GetItemRectMax();
                const float y = max.y - (max.y - min.y) * (row.budgetMs / top);
                ImGui::GetWindowDrawList()->AddLine(ImVec2(min.x, y), ImVec2(max.x, y),
                    ImGui::GetColorU32(ImVec4(1.0f, 0.72f, 0.28f, 0.9f)), 1.0f);
            }
            ImGui::PopID();
        }
    }
}

bool StatsPanel::selfTest(std::string& report)
{
    // 这个自检刻意「只读」：它走的是面板读数的同一条路（Registry + EffectRegistry），
    // 所以能抓到的是一类真 bug —— 键名漂移、预算表漏行、面板读错来源（B23 就抓到了
    // 编辑器里 draw/objects 恒为 0：面板读 currentTelemetry，而 UI 先于本帧录制）。
    tiny::stats::Registry& registry = tiny::stats::Registry::instance();
    const auto read = [&registry](const char* name) -> double
    {
        const tiny::stats::Entry* entry = registry.find(name);
        return entry != nullptr ? entry->value : 0.0;
    };

    std::ostringstream out;
    bool ok = true;
    const auto fail = [&](const std::string& why)
    {
        ok = false;
        out << " [" << why << "]";
    };

    const double objects = read("scene.objects");
    const double draws = read("draw.calls");
    const double triangles = read("draw.triangles");
    // TD#32：走和面板头部完全相同的读取路径，否则自检只是在重复实现一遍。
    const tiny::frametiming::Sample timing = tiny::frametiming::current();
    const double fps = timing.valid ? timing.fps : read("frame.fps");
    const double cpuMs = timing.valid ? timing.ms : read("frame.cpuMs");

    out << "objects=" << objects << " draws=" << draws << " triangles=" << triangles
        << " fps=" << fps << " cpuMs=" << cpuMs;
    if (objects < 1.0) fail("scene.objects 没发出来（面板「对象」会是 0）");
    if (draws < 1.0) fail("draw.calls 为 0（面板会显示 draws 0）");
    if (triangles < 100.0) fail("draw.triangles 太小（场景没几何？）");
    if (fps <= 0.0 || cpuMs <= 0.0) fail("frame.fps / frame.cpuMs 无效");

    // 判据（任务书 B23）：面板读数和独立口径差 <= 0.2 ms。面板的两个头部数字
    // 都来自同一帧，这里用 ms <-> fps 互算来锁它们，避免「FPS 和 ms 不同源」。
    if (!timing.valid)
        fail("frame timing 没有样本（状态栏/面板会各自回退，读数可能不一致）");
    if (fps > 0.0)
    {
        const double fromFps = 1000.0 / fps;
        const double delta = std::abs(fromFps - cpuMs);
        out << " |FPS->ms - cpuMs|=" << delta;
        if (delta > 0.2) fail("frame.cpuMs 与 frame.fps 不自洽（> 0.2 ms）");
    }

    // 逐效果行：值与注册表逐项对齐 + 预算不漏 + avg <= peak。
    std::size_t rows = 0;
    std::size_t withStat = 0;
    std::size_t missingBudget = 0;
    for (const tiny::EffectDescriptor& descriptor : tiny::EffectRegistry::instance().all())
    {
        ++rows;
        if (descriptor.budgetMs <= 0.0f) { ++missingBudget; continue; }
        if (descriptor.passName.empty()) continue;
        const tiny::stats::Entry* entry = registry.find((descriptor.passName + ".cpuMs").c_str());
        if (entry == nullptr) continue;
        ++withStat;
        if (entry->average <= 0.0) fail(descriptor.passName + ".cpuMs 平均值没在涨");
        if (entry->peak + 1e-9 < entry->average) fail(descriptor.passName + ".cpuMs peak < average");
    }
    out << " | effects=" << rows << " withStat=" << withStat << " noBudget=" << missingBudget;
    if (withStat < 3) fail("有 cpuMs 的效果太少（注册表没在采集？r.stats.registry）");
    if (missingBudget > 0) fail("效果表里有行没写预算");

    // 反向统计（只报数，不判失败）：注册表里发 .cpuMs 的 Pass 不少是基础设施
    // （Geometry / Shadow / PresentTransition / frame…），它们本来就不该有「效果预算」。
    // 这里只把「没有预算的 Pass 数」记进报告，用来解释面板上的灰 n/a 行。
    std::size_t published = 0;
    std::size_t unbudgeted = 0;
    for (const tiny::stats::Entry& entry : registry.entries())
    {
        const std::string name(entry.name);
        const std::string suffix = ".cpuMs";
        if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)
            continue;
        ++published;
        const std::string pass = name.substr(0, name.size() - suffix.size());
        bool covered = false;
        for (const tiny::EffectDescriptor& descriptor : tiny::EffectRegistry::instance().all())
            if (descriptor.passName == pass && descriptor.budgetMs > 0.0f) { covered = true; break; }
        if (!covered) ++unbudgeted;
    }
    out << " publishedCpuMs=" << published << " unbudgeted=" << unbudgeted;

    report = out.str();
    return ok;
}

} // namespace editor
