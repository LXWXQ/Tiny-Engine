#include "Editor/panels/ParticlePanel.h"

#include "Editor/Commands.h"
#include "Editor/CommandStack.h"
#include "Editor/EditorState.h"
#include "Editor/PresetLibrary.h"
#include "Scene/FeatureComponents.h"
#include "Scene/ParticleCurves.h"
#include "Scene/Scene.h"

#include <imgui.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace editor
{

namespace
{

constexpr const char* kParticleType = "effects.particles";

// B21 的组件预设库；和 Inspector 用同一个目录，只是各持一个实例。
PresetLibrary& particlePresetLibrary()
{
    static PresetLibrary library(std::filesystem::current_path() / "config" / "presets");
    static bool scanned = false;
    if (!scanned)
    {
        std::string error;
        library.rescan(error);
        scanned = true;
    }
    return library;
}

// 渐变预览带：直接按面板同一份采样函数取色，看到的和视口里的一致。
void drawGradientStrip(const scene::ParticleEmitterComponent& emitter)
{
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float height = 22.0f;
    constexpr int kSteps = 48;
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    for (int i = 0; i < kSteps; ++i)
    {
        const float t0 = static_cast<float>(i) / static_cast<float>(kSteps);
        const float t1 = static_cast<float>(i + 1) / static_cast<float>(kSteps);
        const glm::vec4 color = scene::particleColorAt(emitter, (t0 + t1) * 0.5f);
        const ImU32 packed = ImGui::ColorConvertFloat4ToU32(
            ImVec4(color.r, color.g, color.b, std::max(color.a, 0.08f)));
        drawList->AddRectFilled(ImVec2(origin.x + width * t0, origin.y),
                                ImVec2(origin.x + width * t1 + 1.0f, origin.y + height), packed);
    }
    ImGui::Dummy(ImVec2(width, height));
}

void drawSizePlot(const scene::ParticleEmitterComponent& emitter)
{
    std::array<float, 33> samples{};
    float low = 1e30f;
    float high = -1e30f;
    for (int i = 0; i < static_cast<int>(samples.size()); ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(samples.size() - 1);
        samples[i] = scene::particleSizeAt(emitter, t);
        low = std::min(low, samples[i]);
        high = std::max(high, samples[i]);
    }
    if (high - low < 1.0e-3f)
    {
        low -= 0.05f;
        high += 0.05f;
    }
    ImGui::PlotLines("##sizePlot", samples.data(), static_cast<int>(samples.size()), 0, nullptr,
                     low, high, ImVec2(0.0f, 56.0f));
}

// 4 个停靠点的编辑器。返回 true 表示这一帧有任何值被改动。
bool drawStops(scene::ParticleEmitterComponent& emitter)
{
    bool changed = false;
    float* times[4] = { &emitter.gradientT0, &emitter.gradientT1, &emitter.gradientT2,
                        &emitter.gradientT3 };
    glm::vec4* colors[4] = { &emitter.gradientColor0, &emitter.gradientColor1,
                             &emitter.gradientColor2, &emitter.gradientColor3 };
    for (int i = 0; i < 4; ++i)
    {
        ImGui::PushID(i);
        ImGui::SetNextItemWidth(72.0f);
        changed |= ImGui::DragFloat("t", times[i], 0.005f, 0.0f, 1.0f, "%.3f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        changed |= ImGui::ColorEdit4("##color", &colors[i]->x,
                                     ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf);
        ImGui::PopID();
    }
    return changed;
}

} // namespace

void ParticlePanel::drawBody(EditorState& state)
{
    Scene* scene = state.services.scene;
    const entt::entity entity = state.selection.primary();
    if (scene == nullptr || entity == entt::null)
    {
        ImGui::TextDisabled("Select an entity with a particle emitter.");
        return;
    }

    entt::registry& registry = scene->getRegistry();
    auto* emitter = registry.try_get<scene::ParticleEmitterComponent>(entity);
    if (emitter == nullptr)
    {
        ImGui::TextDisabled("Selected entity has no particle emitter.");
        return;
    }

    if (const auto* nameComp = registry.try_get<NameComponent>(entity))
        ImGui::Text("Entity: %s", nameComp->name.c_str());
    ImGui::TextDisabled("Alive particles: %d", static_cast<int>(emitter->particles.size()));

    // 拖拽开始/结束的边界：一次拖拽只压一条撤销记录。
    const bool anyActive = ImGui::IsAnyItemActive();
    if (anyActive && !gestureActive)
    {
        gestureActive = true;
        gestureEntity = entity;
        gestureBefore = scene->readComponent(entity, kParticleType);
    }
    const bool gestureEnded = !anyActive && gestureActive;

    ImGui::Separator();
    ImGui::Checkbox("Color Gradient (4 stops)", &emitter->useGradient);
    ImGui::SameLine();
    ImGui::TextDisabled(emitter->useGradient ? "stops drive color" : "linear Start/End");
    drawGradientStrip(*emitter);
    if (emitter->useGradient)
        drawStops(*emitter);
    else
    {
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::ColorEdit4("Start", &emitter->startColor.x, ImGuiColorEditFlags_NoInputs);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::ColorEdit4("End", &emitter->endColor.x, ImGuiColorEditFlags_NoInputs);
    }

    ImGui::Separator();
    ImGui::Checkbox("Size Curve (4 keys)", &emitter->useSizeCurve);
    ImGui::SameLine();
    ImGui::TextDisabled(emitter->useSizeCurve ? "keys x Start Size" : "linear Start/End");
    drawSizePlot(*emitter);
    if (emitter->useSizeCurve)
    {
        float* keys[4] = { &emitter->sizeCurve0, &emitter->sizeCurve1, &emitter->sizeCurve2,
                           &emitter->sizeCurve3 };
        static const char* kKeyLabels[4] = { "t=0", "t=1/3", "t=2/3", "t=1" };
        for (int i = 0; i < 4; ++i)
        {
            ImGui::PushID(100 + i);
            ImGui::SetNextItemWidth(120.0f);
            ImGui::DragFloat(kKeyLabels[i], keys[i], 0.01f, 0.0f, 4.0f, "%.2f");
            ImGui::PopID();
        }
    }

    ImGui::Separator();
    drawPresets(state, entity);

    if (!lastError.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "%s", lastError.c_str());

    if (gestureEnded)
    {
        gestureActive = false;
        std::optional<scene::ComponentRecord> before = std::move(gestureBefore);
        gestureBefore.reset();
        const std::optional<scene::ComponentRecord> after =
            gestureEntity == entity ? scene->readComponent(entity, kParticleType) : std::nullopt;
        if (after && (!before || !before->equivalentTo(*after)))
        {
            state.commands.execute(std::make_unique<SetComponentRecordCommand>(
                *scene, entity, kParticleType, std::move(before), *after, "Particle Curve"));
            state.markDirty();
        }
        gestureEntity = entt::null;
    }
}

void ParticlePanel::drawPresets(EditorState& state, entt::entity entity)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr)
        return;

    ImGui::TextDisabled("Presets (config/presets/components)");
    ImGui::SetNextItemWidth(150.0f);
    ImGui::InputText("##label", presetLabel, sizeof(presetLabel));
    ImGui::SameLine();
    if (ImGui::Button("Save"))
    {
        const std::optional<scene::ComponentRecord> record =
            scene->readComponent(entity, kParticleType);
        std::string error;
        if (!record)
            lastError = "component record unavailable";
        else if (!particlePresetLibrary().saveComponentPreset({ *record }, presetLabel, error))
            lastError = error;
        else
        {
            particlePresetLibrary().rescan(error);
            lastError.clear();
            state.notifySuccess(std::string("saved particle preset: ") + presetLabel);
        }
    }

    std::vector<const PresetEntry*> particleEntries;
    for (const PresetEntry& entry : particlePresetLibrary().entries())
    {
        if (entry.kind == "components")
            particleEntries.push_back(&entry);
    }
    if (particleEntries.empty())
    {
        ImGui::TextDisabled("No component presets yet.");
        return;
    }

    presetIndex = std::clamp(presetIndex, 0, static_cast<int>(particleEntries.size()) - 1);
    ImGui::SetNextItemWidth(150.0f);
    if (ImGui::BeginCombo("##preset", particleEntries[presetIndex]->label.c_str()))
    {
        for (int i = 0; i < static_cast<int>(particleEntries.size()); ++i)
        {
            const bool selected = i == presetIndex;
            if (ImGui::Selectable(particleEntries[i]->label.c_str(), selected))
                presetIndex = i;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Load"))
    {
        std::vector<scene::ComponentRecord> records;
        std::string error;
        if (!particlePresetLibrary().loadComponentPreset(*particleEntries[presetIndex], records,
                                                         error))
        {
            lastError = error;
            return;
        }
        const auto found = std::find_if(records.begin(), records.end(),
            [](const scene::ComponentRecord& record) { return record.type == kParticleType; });
        if (found == records.end())
        {
            lastError = "preset has no particle component";
            return;
        }
        const std::optional<scene::ComponentRecord> before =
            scene->readComponent(entity, kParticleType);
        state.commands.execute(std::make_unique<SetComponentRecordCommand>(
            *scene, entity, kParticleType, before, *found, "Load Particle Preset"));
        state.markDirty();
        lastError.clear();
        state.notifySuccess("loaded particle preset: " + particleEntries[presetIndex]->label);
    }
}

} // namespace editor