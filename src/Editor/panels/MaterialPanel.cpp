#include "Editor/panels/MaterialPanel.h"

#include "Editor/EditorState.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"

#include <imgui.h>

#include <glm/glm.hpp>

namespace editor
{

namespace
{

const char* alphaModeLabel(AlphaMode mode)
{
    switch (mode)
    {
    case AlphaMode::OPAQUE_MODE: return "Opaque";
    case AlphaMode::MASK_MODE: return "Mask";
    case AlphaMode::BLEND_MODE: return "Blend";
    }
    return "Opaque";
}

} // namespace

void MaterialPanel::draw(EditorState& state)
{
    if (!visible)
        return;
    ImGui::SetNextWindowSize(ImVec2(320.0f, 320.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(name(), &visible))
    {
        ImGui::End();
        return;
    }

    Scene* scene = state.services.scene;
    const entt::entity entity = state.selection.primary();
    if (scene == nullptr || entity == entt::null)
    {
        ImGui::TextDisabled("Select an entity with a material.");
        ImGui::End();
        return;
    }

    entt::registry& registry = scene->getRegistry();
    MaterialComponent* materialComp = registry.try_get<MaterialComponent>(entity);
    if (materialComp == nullptr || !materialComp->material)
    {
        ImGui::TextDisabled("Selected entity has no material.");
        ImGui::End();
        return;
    }

    Material& material = *materialComp->material;
    const NameComponent* nameComp = registry.try_get<NameComponent>(entity);
    ImGui::Text("Entity: %s", nameComp != nullptr ? nameComp->name.c_str() : "(unnamed)");
    ImGui::Text("Material: %s", material.name.empty() ? "(unnamed)" : material.name.c_str());
    ImGui::Separator();

    // 这些值写进 Material，由 DescriptorManager 每帧重写材质描述符后生效。
    ImGui::ColorEdit4("Base color", &material.baseColorFactor.x);
    ImGui::SetNextItemWidth(180.0f);
    ImGui::SliderFloat("Metallic", &material.metallicFactor, 0.0f, 1.0f, "%.3f");
    ImGui::SetNextItemWidth(180.0f);
    ImGui::SliderFloat("Roughness", &material.roughnessFactor, 0.0f, 1.0f, "%.3f");
    ImGui::SetNextItemWidth(180.0f);
    ImGui::SliderFloat("Alpha cutoff", &material.alphaCutoff, 0.0f, 1.0f, "%.3f");

    int modeIndex = material.alphaMode == AlphaMode::MASK_MODE ? 1
                  : material.alphaMode == AlphaMode::BLEND_MODE ? 2
                                                               : 0;
    static const char* kModes[] = { "Opaque", "Mask", "Blend" };
    ImGui::SetNextItemWidth(180.0f);
    if (ImGui::Combo("Alpha mode", &modeIndex, kModes, 3))
    {
        material.alphaMode = modeIndex == 1 ? AlphaMode::MASK_MODE
                           : modeIndex == 2 ? AlphaMode::BLEND_MODE
                                            : AlphaMode::OPAQUE_MODE;
    }

    ImGui::Separator();
    ImGui::TextDisabled("Texture slots (assigned / default)");
    const auto slot = [](const char* label, bool assigned)
    {
        ImGui::Text("%s: %s", label, assigned ? "assigned" : "default");
    };
    slot("Albedo", static_cast<bool>(material.albedoMap));
    slot("Normal", static_cast<bool>(material.normalMap));
    slot("MetalRough", static_cast<bool>(material.metallicRoughnessMap));
    slot("Emissive", static_cast<bool>(material.emissiveMap));
    slot("AO", static_cast<bool>(material.aoMap));
    ImGui::TextDisabled("Slot: %u", materialComp->materialSetIndex);
    ImGui::TextDisabled("Alpha mode: %s", alphaModeLabel(material.alphaMode));

    ImGui::End();
}

} // namespace editor
