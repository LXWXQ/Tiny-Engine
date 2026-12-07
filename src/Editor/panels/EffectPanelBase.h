#pragma once

#include "Editor/EditorPanel.h"
#include "Editor/EditorState.h"
#include "Core/CVar.h"
#include "Render/EffectRegistry.h"
#include "RHI/StatRegistry.h"
#include "Scene/Scene.h"
#include "Scene/ScenePresets.h"

#include <imgui.h>

#include <string>
#include <vector>

namespace editor
{

// ===========================================================================
// B19：效果面板骨架
//
// 五件套（任务书 §5.5 编辑层）：
//   1. 开关   —— 按 EffectRegistry 的 cvar/onValue/offValue 读写，面板不自己发明开关名；
//   2. 预算   —— 打印 1080p 目标耗时，并从统计注册表找同名 Pass 的实测均值；
//   3. 预设   —— B21 的预设库接进来之前只有 Default 一档，但入口先留好；
//   4. A/B    —— 记录当前组件值 / 一键切回（用 ScenePresets 的快照接口，不进撤销栈）；
//   5. 重置   —— 把组件值恢复成引擎默认（scene.resetSceneComponentsFromSettings 的局部等价物）。
//
// 派生类只实现 drawBody()（效果自己的参数），所有写操作都要走 state.commands，
// 这样撤销栈里能看到「改的是哪个组件」。
// ===========================================================================
class EffectPanelBase : public EditorPanel
{
public:
    EffectPanelBase(const char* panelName, std::string effectId = {})
        : panelName(panelName), effectId(std::move(effectId)) {}

    const char* name() const override { return panelName; }

    void draw(EditorState& state) final
    {
        if (!visible)
            return;
        ImGui::SetNextWindowSize(ImVec2(340.0f, 420.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(name(), &visible))
        {
            ImGui::End();
            return;
        }
        drawHeader(state);
        ImGui::Separator();
        drawBody(state);
        ImGui::End();
    }

protected:
    // 效果自己的参数区。实现里不要自己 Begin/End。
    virtual void drawBody(EditorState& /*state*/) {}

    // 效果 id（空 = 这个面板只是借用骨架，没有注册表条目）。
    const std::string& effectIdValue() const { return effectId; }

private:
    const tiny::EffectDescriptor* descriptor() const
    {
        return effectId.empty() ? nullptr : tiny::EffectRegistry::instance().find(effectId);
    }

    void drawHeader(EditorState& state)
    {
        const tiny::EffectDescriptor* fx = descriptor();
        if (fx == nullptr)
        {
            // 没有绑定注册表条目的面板（例如 MaterialPanel）自己画正文，
            // 这里不打印占位提示，否则会变成「No effect bound to this panel.」噪声。
            return;
        }

        ImGui::Text("%s", fx->label.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("(%s)", fx->id.c_str());

        // 1) 开关
        if (fx->cvar.empty())
        {
            ImGui::TextDisabled("Toggle: none (this effect follows its component only)");
        }
        else
        {
            tiny::cvar::Registry& cvars = tiny::cvar::Registry::instance();
            const std::string current = cvars.getString(fx->cvar);
            bool enabled = (current != fx->offValue);
            if (ImGui::Checkbox("Enabled", &enabled))
            {
                std::string error;
                if (!cvars.set(fx->cvar, enabled ? fx->onValue : fx->offValue, error))
                    lastError = error;
                else
                    lastError.clear();
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%s = %s", fx->cvar.c_str(), cvars.getString(fx->cvar).c_str());
        }

        // 2) 预算 + 实测
        ImGui::Text("Budget: %.2f ms (1080p)", static_cast<double>(fx->budgetMs));
        ImGui::SameLine();
        const tiny::stats::Entry* entry = fx->passName.empty()
            ? nullptr
            : tiny::stats::Registry::instance().find(fx->passName);
        if (entry != nullptr)
            ImGui::TextDisabled("| %s avg %.3f %s peak %.3f", fx->passName.c_str(),
                static_cast<double>(entry->average), entry->unit.c_str(), static_cast<double>(entry->peak));
        else
            ImGui::TextDisabled("| stat %s absent", fx->passName.empty() ? "-" : fx->passName.c_str());

        // 3) 预设（B21 接入前只有 Default）
        static const char* kPresets[] = { "Default" };
        ImGui::SetNextItemWidth(180.0f);
        ImGui::Combo("Preset", &presetIndex, kPresets, 1);
        ImGui::SameLine();
        ImGui::TextDisabled("library: B21");

        // 4) A/B
        if (fx->componentType.empty())
        {
            ImGui::TextDisabled("A/B: needs a scene component");
        }
        else
        {
            Scene* scene = state.services.scene;
            if (ImGui::Button("Record A") && scene != nullptr)
            {
                std::string error;
                std::vector<scene::ComponentRecord> snapshot;
                if (captureSceneComponentSnapshot(*scene, snapshot, error))
                {
                    abSnapshot.clear();
                    for (scene::ComponentRecord& record : snapshot)
                    {
                        if (record.type == fx->componentType)
                            abSnapshot.push_back(record);
                    }
                    abValid = !abSnapshot.empty();
                    lastError = abValid ? std::string() : std::string("component not attached: ") + fx->componentType;
                }
                else
                    lastError = error;
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!abValid);
            if (ImGui::Button("Back to A") && scene != nullptr)
            {
                std::string error;
                if (!applySceneComponentSnapshot(*scene, abSnapshot, error))
                    lastError = error;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!abValid);
            if (ImGui::Button("Drop A"))
                abValid = false;
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled(abValid ? "A recorded" : "A empty");
        }

        // 5) 重置
        if (!fx->componentType.empty())
        {
            if (ImGui::Button("Reset component"))
            {
                Scene* scene = state.services.scene;
                if (scene != nullptr)
                {
                    const entt::entity settingsEntity = scene->getSceneSettingsEntity();
                    if (scene->hasComponent(settingsEntity, fx->componentType))
                    {
                        std::string error;
                        if (!scene->removeComponent(settingsEntity, fx->componentType))
                            lastError = "removeComponent failed: " + fx->componentType;
                        else if (!scene->addComponent(settingsEntity, fx->componentType))
                            lastError = "addComponent failed: " + fx->componentType;
                        else
                            lastError.clear();
                    }
                    else
                        lastError = "component not attached: " + fx->componentType;
                }
            }
        }

        if (!lastError.empty())
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "%s", lastError.c_str());
    }

    const char* panelName = "";
    std::string effectId;
    int presetIndex = 0;
    bool abValid = false;
    std::vector<scene::ComponentRecord> abSnapshot;
    std::string lastError;
};

} // namespace editor
