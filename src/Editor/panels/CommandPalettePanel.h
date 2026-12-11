#pragma once

#include "Editor/EditorPanel.h"

#include <functional>
#include <string>
#include <vector>

namespace editor
{

// ===========================================================================
// B24：命令面板（Ctrl+K）
//
// 编辑器里现在有四类"可执行的东西" —— 面板开关、效果开关、CVar、场景操作 ——
// 它们各自藏在菜单、面板、命令行里。命令面板把它们汇到一张表上，模糊搜索即可执行。
//
// 分两层：
//   * PaletteModel 纯逻辑（不碰 ImGui）：注册命令、模糊搜索、最近使用、执行。
//     `--command-palette-selftest` 直接测这一层。
//   * CommandPalettePanel 只负责画：搜索框 + 列表 + 上下/回车/ESC。
//
// 约定：label 必须是 ASCII（内置字体没有中文字形）；detail 是右侧灰字，
// 用来显示当前值或对应的 CVar 名。
// ===========================================================================
struct PaletteCommand
{
    std::string id;        // 稳定标识，"panel.History" / "cvar.r.render.msaa"
    std::string label;     // 列表主文字
    std::string category;  // Panel / Effect / CVar / Scene
    std::string detail;    // 右侧灰字（当前值 / 帮助）
    std::function<void()> run;
    bool enabled = true;
};

// 模糊匹配：needle 的字符按顺序出现在 haystack 里即可（大小写不敏感）。
// 返回分数（越小越靠前），-1 = 不匹配。连续命中与词首命中会加分。
int fuzzyScore(const std::string& needle, const std::string& haystack);

class PaletteModel
{
public:
    static constexpr std::size_t kMaxRecents = 8;

    void clear();
    void add(PaletteCommand command);
    std::size_t size() const { return commands_.size(); }
    const std::vector<PaletteCommand>& commands() const { return commands_; }

    void setRecents(std::vector<std::string> ids);
    const std::vector<std::string>& recents() const { return recents_; }

    // 搜索结果：文本为空时按"最近使用"在前、其余按注册顺序；否则按分数排序。
    std::vector<const PaletteCommand*> query(const std::string& text) const;

    // 执行一条命令（id 精确匹配），成功则把它顶到最近使用。
    bool run(const std::string& id);

    // 纯逻辑自检：模糊匹配、空搜索排序、最近使用去重与截断、执行副作用。
    static bool selfTest(std::string& report);

private:
    std::vector<PaletteCommand> commands_;
    std::vector<std::string> recents_;
};

class CommandPalettePanel : public EditorPanel
{
public:
    CommandPalettePanel();

    const char* name() const override { return "Command Palette"; }
    void draw(EditorState& state) override;

    // Ctrl+K：置 visible + 请求聚焦搜索框（下一帧生效）。
    void requestOpen();

    PaletteModel& model() { return model_; }
    const PaletteModel& model() const { return model_; }

    // 执行完一条命令后回调（EditorLayer 用它在偏好里落盘）。
    std::function<void()> onExecuted;

private:
    PaletteModel model_;
    char searchBuffer[128] = {};
    int selected = 0;
    bool focusInput = false;
};

} // namespace editor