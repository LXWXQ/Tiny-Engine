#include "Editor/panels/LightingPanel.h"

#include "Editor/EditorState.h"
#include "Scene/Components.h"
#include "Scene/FeatureComponents.h"
#include "Scene/Scene.h"

#include <imgui.h>

#include <glm/glm.hpp>

#include <cstdio>

namespace editor
{

void LightingPanel::draw(EditorState& state)
{
    if (!visible)
        return;
    ImGui::SetNextWindowSize(ImVec2(320.0f, 380.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(name(), &visible))
    {
        ImGui::End();
        return;
    }

    Scene* scene = state.services.scene;
    if (scene == nullptr)
    {
        ImGui::TextDisabled("No scene.");
        ImGui::End();
        return;
    }

    entt::registry& registry = scene->getRegistry();
    int lightCount = 0;
    for (auto [entity, unused] : registry.view<scene::LightComponent>().each())
    {
        (void)entity;
        (void)unused;
        ++lightCount;
    }

    ImGui::TextDisabled("Scene point lights (type Point only)");
    ImGui::Text("Lights: %d", lightCount);
    ImGui::SameLine();
    if (ImGui::Button("Add point light"))
    {
        const entt::entity created = registry.create();
        registry.emplace_or_replace<NameComponent>(created, NameComponent{ "Light" });
        TransformComponent transform;
        transform.setTranslation(glm::vec3(0.0f, 5.0f, 0.0f));
        registry.emplace_or_replace<TransformComponent>(created, transform);
        scene->addComponent(created, "light.point");
        state.selection.select(created);
        state.notifySuccess("Point light added");
    }
    ImGui::Separator();

    entt::entity pendingRemove = entt::null;
    int index = 0;
    for (auto [entity, light] : registry.view<scene::LightComponent>().each())
    {
        ImGui::PushID(index);
        ++index;

        const NameComponent* nameComp = registry.try_get<NameComponent>(entity);
        const std::string label =
            nameComp != nullptr ? nameComp->name : std::string("Light ") + std::to_string(index);
        ImGui::TextColored(ImVec4(1.0f, 0.86f, 0.55f, 1.0f), "%s", label.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Select"))
            state.selection.select(entity);

        ImGui::Checkbox("Enabled", &light.enabled);

        static const char* kTypes[] = { "Point", "Spot", "Directional" };
        int typeIndex = light.type < 0 || light.type > 2 ? 0 : light.type;
        ImGui::SetNextItemWidth(180.0f);
        if (ImGui::Combo("Type", &typeIndex, kTypes, 3))
            light.type = typeIndex;

        ImGui::ColorEdit4("Color", &light.color.x, ImGuiColorEditFlags_NoInputs);
        ImGui::SetNextItemWidth(180.0f);
        ImGui::SliderFloat("Intensity", &light.intensity, 0.0f, 200.0f, "%.2f");
        ImGui::SetNextItemWidth(180.0f);
        ImGui::SliderFloat("Radius", &light.radius, 0.25f, 200.0f, "%.2f");
        ImGui::Checkbox("Cast shadow (reserved)", &light.castShadow);

        // 三种类型都已进着色（GpuPointLight 64 字节）：聚光用下面的角度/柔化，
        // 方向光只用颜色和强度，方向和 CSM/VSM 阴影都跟着它走。
        if (light.type != 0)
        {
            ImGui::SetNextItemWidth(180.0f);
            ImGui::SliderFloat("Spot angle", &light.spotAngleDegrees, 1.0f, 89.0f, "%.1f deg");
            ImGui::SetNextItemWidth(180.0f);
            ImGui::SliderFloat("Spot softness", &light.spotSoftness, 0.0f, 1.0f, "%.2f");
            ImGui::TextDisabled("Direction is the entity's local +Z (rotation is in radians in .scene.json).");
        }

        if (ImGui::SmallButton("Remove light"))
            pendingRemove = entity;
        ImGui::Separator();
        ImGui::PopID();
    }

    if (pendingRemove != entt::null)
    {
        scene->removeComponent(pendingRemove, "light.point");
        state.notifySuccess("Light removed");
    }

    ImGui::End();
}

} // namespace editor
