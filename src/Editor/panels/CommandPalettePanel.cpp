#include "Editor/panels/CommandPalettePanel.h"

#include "Editor/EditorState.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <utility>

namespace editor
{

namespace
{

int clampi(int value, int low, int high)
{
    return value < low ? low : (value > high ? high : value);
}

} // namespace

int fuzzyScore(const std::string& needle, const std::string& haystack)
{
    if (needle.empty())
        return 0;
    if (haystack.empty() || needle.size() > haystack.size())
        return -1;

    int score = 0;
    std::size_t matched = 0;
    int previous = -2;
    for (std::size_t i = 0; i < haystack.size() && matched < needle.size(); ++i)
    {
        const unsigned char hay = static_cast<unsigned char>(std::tolower(
            static_cast<unsigned char>(haystack[i])));
        const unsigned char want = static_cast<unsigned char>(std::tolower(
            static_cast<unsigned char>(needle[matched])));
        if (hay != want)
            continue;

        // 连续命中便宜（0），跳着找贵（3）：这样 "ren" 更倾向 Render 而不是 R..e..N。
        score += (previous + 1 == static_cast<int>(i)) ? 0 : 3;
        // 词首命中加分（空格 / 点 / 下划线 / 开头）。
        if (i == 0 || haystack[i - 1] == ' ' || haystack[i - 1] == '.' || haystack[i - 1] == '_' ||
            haystack[i - 1] == '/')
            score -= 2;
        previous = static_cast<int>(i);
        ++matched;
    }
    if (matched < needle.size())
        return -1;

    // 越短越好：同样的匹配，"Save" 应该排在 "Save Scene As..." 前面。
    score += static_cast<int>(haystack.size() / 4);
    return score;
}

void PaletteModel::clear()
{
    commands_.clear();
}

void PaletteModel::add(PaletteCommand command)
{
    commands_.push_back(std::move(command));
}

void PaletteModel::setRecents(std::vector<std::string> ids)
{
    recents_.clear();
    for (const auto& id : ids)
    {
        if (id.empty())
            continue;
        if (std::find(recents_.begin(), recents_.end(), id) != recents_.end())
            continue;
        recents_.push_back(id);
        if (recents_.size() >= kMaxRecents)
            break;
    }
}

std::vector<const PaletteCommand*> PaletteModel::query(const std::string& text) const
{
    std::vector<std::pair<int, const PaletteCommand*>> hits;
    hits.reserve(commands_.size());

    for (std::size_t index = 0; index < commands_.size(); ++index)
    {
        const PaletteCommand& command = commands_[index];
        if (text.empty())
        {
            // 空搜索：最近使用的排前面，其余按注册顺序。
            int rank = 1000 + static_cast<int>(index);
            const auto recent = std::find(recents_.begin(), recents_.end(), command.id);
            if (recent != recents_.end())
                rank = static_cast<int>(std::distance(recents_.begin(), recent));
            hits.emplace_back(rank, &command);
            continue;
        }

        int best = fuzzyScore(text, command.label);
        const int byId = fuzzyScore(text, command.id);
        if (byId >= 0)
            best = (best < 0) ? byId : std::min(best, byId);
        if (best >= 0)
            hits.emplace_back(best, &command);
    }

    std::stable_sort(hits.begin(), hits.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });

    std::vector<const PaletteCommand*> ordered;
    ordered.reserve(hits.size());
    for (const auto& hit : hits)
        ordered.push_back(hit.second);
    return ordered;
}

bool PaletteModel::run(const std::string& id)
{
    const auto found = std::find_if(commands_.begin(), commands_.end(),
                                    [&id](const PaletteCommand& command) { return command.id == id; });
    if (found == commands_.end() || !found->enabled || !found->run)
        return false;

    found->run();

    // 最近使用：去重置顶 + 截断。
    recents_.erase(std::remove(recents_.begin(), recents_.end(), id), recents_.end());
    recents_.insert(recents_.begin(), id);
    if (recents_.size() > kMaxRecents)
        recents_.resize(kMaxRecents);
    return true;
}

bool PaletteModel::selfTest(std::string& report)
{
    std::string log;

    // 1) 模糊匹配：连续 / 词首 / 大小写 / 不匹配。
    const int consecutive = fuzzyScore("save", "Save Scene");
    const int scattered = fuzzyScore("sve", "Save Scene");
    const int mixedCase = fuzzyScore("SCN", "Save Scene As...");
    const int missing = fuzzyScore("zzz", "Save Scene");
    if (consecutive < 0 || scattered < 0 || mixedCase < 0 || missing != -1)
    {
        report = "- fuzzy match: consecutive=" + std::to_string(consecutive) +
                 " scattered=" + std::to_string(scattered) + " mixedCase=" +
                 std::to_string(mixedCase) + " missing=" + std::to_string(missing) + "\n";
        report += "FAIL fuzzy match (expected >=0 / >=0 / >=0 / -1)\n";
        return false;
    }
    if (!(consecutive < scattered))
    {
        report += "FAIL ranking: consecutive (" + std::to_string(consecutive) +
                  ") should beat scattered (" + std::to_string(scattered) + ")\n";
        return false;
    }
    log += "- fuzzy: consecutive=" + std::to_string(consecutive) +
           " scattered=" + std::to_string(scattered) + " missing=" + std::to_string(missing) + "\n";

    // 2) 空搜索排序 + 最近使用置顶。
    PaletteModel model;
    int runCount = 0;
    std::string lastRun;
    auto make = [&](const char* id, const char* label, const char* category) {
        PaletteCommand command;
        command.id = id;
        command.label = label;
        command.category = category;
        command.detail = category;
        command.run = [&runCount, &lastRun, id]() { ++runCount; lastRun = id; };
        model.add(std::move(command));
    };
    make("panel.History", "History", "Panel");
    make("panel.Render", "Render", "Panel");
    make("cvar.r.render.msaa", "r.render.msaa", "CVar");
    make("scene.save", "Save Scene", "Scene");

    if (model.size() != 4)
    {
        report += "FAIL size after add: " + std::to_string(model.size()) + "\n";
        return false;
    }

    model.setRecents({"cvar.r.render.msaa", "panel.Render", "cvar.r.render.msaa"});
    if (model.recents().size() != 2 || model.recents().front() != "cvar.r.render.msaa")
    {
        report += "FAIL recents dedupe\n";
        return false;
    }

    const auto empty = model.query("");
    if (empty.size() != 4 || empty.front()->id != "cvar.r.render.msaa" ||
        empty[1]->id != "panel.Render")
    {
        report += "FAIL empty-search ordering (recents first)\n";
        return false;
    }
    log += "- empty search: recents first (" + empty.front()->id + ")\n";

    // 3) 搜索过滤 + 排序。
    // "rend" 会同时命中 "Panel: Render" 与 "cvar.r.render.msaa" 的 id（都是连续子串），
    // 排序要求面板项在前：词首命中加分 + 更短的 haystack。
    const auto filtered = model.query("rend");
    if (filtered.size() != 2 || filtered.front()->id != "panel.Render")
    {
        report += "FAIL query filter \"rend\" -> " + std::to_string(filtered.size()) + "\n";
        return false;
    }
    const auto byId = model.query("cvar.msaa");
    if (byId.empty() || byId.front()->id != "cvar.r.render.msaa")
    {
        report += "FAIL query by id\n";
        return false;
    }
    log += "- query: \"rend\" -> panel.Render, \"cvar.msaa\" -> cvar.r.render.msaa\n";

    // 4) 执行：副作用 + 最近使用置顶。
    if (!model.run("panel.History") || runCount != 1 || lastRun != "panel.History")
    {
        report += "FAIL run side effect\n";
        return false;
    }
    if (model.recents().front() != "panel.History")
    {
        report += "FAIL recents after run\n";
        return false;
    }
    if (model.run("nope"))
    {
        report += "FAIL unknown id should not run\n";
        return false;
    }

    // 5) 最近使用截断：跑 12 条不同命令后最多留 8 条。
    for (int i = 0; i < 12; ++i)
        make(("scene.op" + std::to_string(i)).c_str(), ("Scene Op " + std::to_string(i)).c_str(), "Scene");
    for (int i = 0; i < 12; ++i)
        model.run("scene.op" + std::to_string(i));
    if (model.recents().size() != PaletteModel::kMaxRecents ||
        model.recents().front() != "scene.op11")
    {
        report += "FAIL recents cap (" + std::to_string(model.recents().size()) + ")\n";
        return false;
    }
    log += "- recents capped at " + std::to_string(model.recents().size()) + ", newest=" +
           model.recents().front() + "\n";

    // 6) 禁用命令不执行、也不进最近使用。
    PaletteCommand disabled;
    disabled.id = "scene.disabled";
    disabled.label = "Disabled";
    disabled.category = "Scene";
    disabled.enabled = false;
    disabled.run = [&runCount]() { ++runCount; };
    model.add(std::move(disabled));
    const int before = runCount;
    if (model.run("scene.disabled") || runCount != before)
    {
        report += "FAIL disabled command executed\n";
        return false;
    }
    log += "- disabled command blocked\n";

    report = log + "PASS command palette model (fuzzy / ordering / recents / exec)\n";
    return true;
}

CommandPalettePanel::CommandPalettePanel()
{
    // 默认隐藏：不抢既有布局，Ctrl+K 或「视图 → 命令面板」打开。
    visible = false;
}

void CommandPalettePanel::requestOpen()
{
    focusInput = true;
    selected = 0;
}

void CommandPalettePanel::draw(EditorState& /*state*/)
{
    if (!visible)
        return;

    ImGui::SetNextWindowSize(ImVec2(720.0f, 460.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(name(), &visible))
    {
        ImGui::End();
        return;
    }

    if (focusInput)
    {
        ImGui::SetKeyboardFocusHere();
        focusInput = false;
    }

    ImGui::TextDisabled("Ctrl+K open  |  Up/Down move  |  Enter run  |  Esc close");
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputTextWithHint("##palette-search",
                                 "Search panels, effects, cvars, scene ops...", searchBuffer,
                                 sizeof(searchBuffer)))
        selected = 0;

    const std::vector<const PaletteCommand*> hits = model_.query(std::string(searchBuffer));
    const int count = static_cast<int>(hits.size());
    selected = (count == 0) ? 0 : clampi(selected, 0, count - 1);

    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
        selected = clampi(selected + 1, 0, std::max(count - 1, 0));
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
        selected = clampi(selected - 1, 0, std::max(count - 1, 0));

    bool execute = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);
    bool closeAfter = false;

    if (ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        visible = false;
        searchBuffer[0] = '\0';
    }

    ImGui::Text("%d match(es) / %zu command(s)", count, model_.size());
    ImGui::Separator();

    ImGui::BeginChild("##palette-list", ImVec2(0.0f, -2.0f), true);
    for (int i = 0; i < count; ++i)
    {
        const PaletteCommand& command = *hits[static_cast<std::size_t>(i)];
        const std::string line = "[" + command.category + "] " + command.label +
                                 (command.enabled ? "" : "  (disabled)");
        if (ImGui::Selectable(line.c_str(), i == selected))
        {
            selected = i;
            execute = true;
        }
        if (!command.detail.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", command.detail.c_str());
        }
    }
    ImGui::EndChild();

    if (execute && count > 0)
    {
        const PaletteCommand* chosen = hits[static_cast<std::size_t>(selected)];
        // 面板开关与场景操作执行后关掉面板；CVar / 效果开关留着，方便连续调。
        closeAfter = (chosen->category == "Panel" || chosen->category == "Scene");
        const std::string id = chosen->id;
        if (model_.run(id) && onExecuted)
            onExecuted();
        if (closeAfter)
        {
            visible = false;
            searchBuffer[0] = '\0';
        }
    }

    ImGui::End();
}

} // namespace editor