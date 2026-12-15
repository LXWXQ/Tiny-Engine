#include "Editor/panels/MaterialPanel.h"
#include "Render/PreviewSphere.h"

#include "Editor/Commands.h"
#include "Editor/CommandStack.h"
#include "Editor/EditorState.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"

#include <imgui.h>

#include <glm/glm.hpp>

#include <memory>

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

MaterialSnapshot snapshotOf(const Material& material)
{
    MaterialSnapshot snapshot;
    snapshot.baseColor = material.baseColorFactor;
    snapshot.metallic = material.metallicFactor;
    snapshot.roughness = material.roughnessFactor;
    snapshot.alphaCutoff = material.alphaCutoff;
    snapshot.alphaMode = static_cast<int>(material.alphaMode);
    return snapshot;
}

bool sameSnapshot(const MaterialSnapshot& a, const MaterialSnapshot& b)
{
    return a.baseColor == b.baseColor
        && a.metallic == b.metallic
        && a.roughness == b.roughness
        && a.alphaCutoff == b.alphaCutoff
        && a.alphaMode == b.alphaMode;
}

} // namespace

void MaterialPanel::drawBody(EditorState& state)
{
    Scene* scene = state.services.scene;
    const entt::entity entity = state.selection.primary();
    if (scene == nullptr || entity == entt::null)
    {
        ImGui::TextDisabled("Select an entity with a material.");
        return;
    }

    entt::registry& registry = scene->getRegistry();
    MaterialComponent* materialComp = registry.try_get<MaterialComponent>(entity);
    if (materialComp == nullptr || !materialComp->material)
    {
        ImGui::TextDisabled("Selected entity has no material.");
        return;
    }

    // B10（决策 186）：有实例时改的是实例；没有实例时面板的编辑会经 SetMaterialCommand 建实例。
    Material& material = materialComp->effectiveMaterial();
    const NameComponent* nameComp = registry.try_get<NameComponent>(entity);
    ImGui::Text("Entity: %s", nameComp != nullptr ? nameComp->name.c_str() : "(unnamed)");
    ImGui::Text("Material: %s", material.name.empty() ? "(unnamed)" : material.name.c_str());
    ImGui::Separator();

    // B16：预览球。放在参数上面，改哪个滑杆都能立刻看到球面的变化。
    if (state.services.materialPreview)
    {
        // B10（决策 186）：预览取「有效材质」——有实例时预览必须跟着实例走。
        const ImTextureID previewSet = state.services.materialPreview(&material);
        if (previewSet != 0)
        {
            ImGui::Image(previewSet, ImVec2(128.0f, 128.0f));
            ImGui::TextDisabled("Preview: %ux%u GGX sphere (B16)", MaterialPreviewSphere::kResolution, MaterialPreviewSphere::kResolution);
            // TD#33：预览现在已经采样贴图，把「哪几张进了球面」写在下面，
            // 面板里就能确认贴图槽是不是真的接上了（不用靠猜）。
            ImGui::TextDisabled("Preview maps: albedo=%s normal=%s mr=%s",
                material.albedoMap ? "sampled" : "-",
                material.normalMap ? "sampled" : "-",
                material.metallicRoughnessMap ? "sampled" : "-");
        }
        else
        {
            ImGui::TextDisabled("Preview: unavailable");
        }
    }

    // R1：整帧只产生一条命令 —— 先记 before，控件直接写 Material，最后比较后推命令。
    const MaterialSnapshot before = snapshotOf(material);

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

    const MaterialSnapshot after = snapshotOf(material);
    if (!sameSnapshot(before, after))
        state.commands.execute(std::make_unique<SetMaterialCommand>(registry, entity, before, after, scene));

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
}

} // namespace editor
