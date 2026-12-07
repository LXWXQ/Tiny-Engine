#include "Editor/panels/StatsPanel.h"

#include "Core/CVar.h"
#include "Editor/EditorState.h"
#include "Render/EffectRegistry.h"
#include "RHI/StatRegistry.h"

#include <imgui.h>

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
    fps = read("frame.fps");
    cpuMs = read("frame.cpuMs");
    draws = read("draw.calls");
    triangles = read("draw.triangles");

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

    ImGui::Text("Frame: %.1f FPS | %.3f ms | draws %.0f | triangles %.0f", fps, cpuMs, draws, triangles);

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

} // namespace editor
