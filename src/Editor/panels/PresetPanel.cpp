#include "Editor/panels/PresetPanel.h"

#include "Core/AssetPath.h"

#include "Editor/Commands.h"
#include "Editor/EditorState.h"
#include "Scene/Scene.h"

#include <imgui.h>

#include <cstring>
#include <filesystem>

namespace editor
{

PresetPanel::PresetPanel()
    : library((std::filesystem::path(tiny::assetpath::resourceRoot()) / ".." / "config" / "presets").lexically_normal())
{
    visible = true;  // B21: presets are content now, keep the panel docked like Assets.
    std::strncpy(labelBuffer, "My preset", sizeof(labelBuffer) - 1);
}

void PresetPanel::applySelected(EditorState& state)
{
    if (selected < 0 || selected >= static_cast<int>(items.size()))
    {
        return;
    }
    Scene* scene = state.services.scene;
    if (scene == nullptr)
    {
        return;
    }

    std::vector<scene::ComponentRecord> records;
    std::string error;
    const PresetEntry& entry = items[static_cast<size_t>(selected)];
    if (!library.loadScenePreset(entry, records, error))
    {
        status = "Apply failed: " + error;
        return;
    }

    const entt::entity settingsEntity = scene->getSceneSettingsEntity();
    int applied = 0;
    for (const scene::ComponentRecord& record : records)
    {
        const std::optional<scene::ComponentRecord> before = scene->readComponent(settingsEntity, record.type);
        if (!scene->hasComponent(settingsEntity, record.type))
        {
            continue; // 场景里没挂这个组件就不硬塞，避免半套预设
        }
        state.commands.execute(std::make_unique<SetComponentRecordCommand>(
            *scene, settingsEntity, record.type, before, record, "Apply Preset"));
        ++applied;
    }

    status = "Applied " + entry.label + " (" + std::to_string(applied) + " components)";
}

void PresetPanel::draw(EditorState& state)
{
    // B21: 面板首次出现时给个能看清七条资产的尺寸（布局文件里没有它的记录时会退化成一条细缝）。
    ImGui::SetNextWindowSize(ImVec2(380.0f, 460.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin(name(), &visible);

    ImGui::TextDisabled("Library: %s", library.directory().string().c_str());
    if (ImGui::Button("Rescan"))
    {
        rescanRequested = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%d preset(s)", static_cast<int>(items.size()));
    ImGui::Separator();

    if (rescanRequested)
    {
        std::string error;
        library.rescan(error);
        items = library.entries();
        rescanRequested = false;
        if (!error.empty())
        {
            status = "Scan warning: " + error;
        }
        if (selected >= static_cast<int>(items.size()))
        {
            selected = items.empty() ? -1 : static_cast<int>(items.size()) - 1;
        }
    }

    if (ImGui::BeginChild("preset-list", ImVec2(0.0f, 160.0f), true))
    {
        for (int i = 0; i < static_cast<int>(items.size()); ++i)
        {
            const PresetEntry& entry = items[static_cast<size_t>(i)];
            const std::string label = entry.label + "  [" + entry.kind + "]";
            if (ImGui::Selectable(label.c_str(), selected == i))
            {
                selected = i;
            }
        }
        if (items.empty())
        {
            ImGui::TextDisabled("config/presets 里还没有预设。");
        }
    }
    ImGui::EndChild();

    ImGui::BeginDisabled(selected < 0);
    if (ImGui::Button("Apply to scene settings"))
    {
        applySelected(state);
    }
    ImGui::EndDisabled();

    ImGui::Separator();
    ImGui::TextDisabled("Save current scene settings");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText("##preset-label", labelBuffer, sizeof(labelBuffer));
    if (ImGui::Button("Save preset"))
    {
        Scene* scene = state.services.scene;
        if (scene == nullptr)
        {
            status = "No scene loaded";
        }
        else
        {
            std::string error;
            if (library.saveScenePreset(*scene, labelBuffer, error))
            {
                items = library.entries();
                status = std::string("Saved: ") + labelBuffer;
                rescanRequested = true;
            }
            else
            {
                status = "Save failed: " + error;
            }
        }
    }

    if (!status.empty())
    {
        ImGui::Separator();
        ImGui::TextWrapped("%s", status.c_str());
    }

    ImGui::End();
}

} // namespace editor
