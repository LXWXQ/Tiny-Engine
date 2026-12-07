#pragma once

#include "Editor/EditorPanel.h"
#include "Editor/PresetLibrary.h"

#include <string>
#include <vector>

namespace editor
{

/// B21：预设库面板。把「当前场景设置」存成 `config/presets/*.json`，
/// 选中后再逐组件压一条 SetComponentRecordCommand 应用回去。
class PresetPanel : public EditorPanel
{
public:
    PresetPanel();

    const char* name() const override { return "Presets"; }
    void draw(EditorState& state) override;

private:
    void applySelected(EditorState& state);

    PresetLibrary library;
    std::vector<PresetEntry> items;
    char labelBuffer[96] = { 0 };
    int selected = -1;
    std::string status;
    bool rescanRequested = true;
};

} // namespace editor
