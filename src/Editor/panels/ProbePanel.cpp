#include "Editor/panels/ProbePanel.h"

#include "Editor/Commands.h"

#include <memory>
#include <utility>
#include <vector>

namespace editor
{

namespace
{
constexpr const char* kProbeType = "effects.reflectionProbe";
} // namespace

void ProbePanel::draw(EditorState& state)
{
    if (!visible)
        return;

    ImGui::SetNextWindowSize(ImVec2(380.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(name(), &visible))
    {
        ImGui::End();
        return;
    }

    Scene* scene = state.services.scene;
    entt::registry* registry = state.services.registry;
    if (!scene || !registry)
    {
        ImGui::TextDisabled("没有打开的场景");
        ImGui::End();
        return;
    }

    ImGui::TextWrapped(
        "B18 阶段 1：放置与参数。探头是纯标记组件，实体不参与绘制；"
        "捕获立方体贴图（阶段 2）与光照混合（阶段 3）尚未接入，"
        "所以现在改参数不会改变画面。");

    if (ImGui::Button("放置探头"))
        placeProbe(state);
    ImGui::SameLine();
    ImGui::TextDisabled("(落在世界原点)");

    ImGui::Separator();

    int count = 0;
    for (auto [entity, probe] : registry->view<scene::ReflectionProbeComponent>().each())
    {
        ++count;
        ImGui::PushID(static_cast<int>(entity));

        const bool selected = state.selection.contains(entity);
        if (ImGui::Selectable(selected ? "[已选中]" : "[选中]", false, 0, ImVec2(70.0f, 0.0f)))
            state.selection.select(entity);
        ImGui::SameLine();
        ImGui::Text("探头 半径 %.1f m", probe.radius);

        ImGui::Indent();

        if (ImGui::Checkbox("启用", &probe.enabled))
            state.markDirty();
        trackGesture(state, entity);

        if (ImGui::DragFloat("半径 (m)", &probe.radius, 0.1f, 0.1f, 200.0f, "%.2f"))
            state.markDirty();
        trackGesture(state, entity);

        if (ImGui::DragFloat("强度", &probe.intensity, 0.01f, 0.0f, 4.0f, "%.2f"))
            state.markDirty();
        trackGesture(state, entity);

        ImGui::TextDisabled("捕获状态：未捕获（阶段 2）");

        ImGui::Unindent();
        ImGui::Separator();
        ImGui::PopID();
    }

    if (count == 0)
        ImGui::TextDisabled("场景里还没有探头。");

    ImGui::Spacing();
    ImGui::TextDisabled("共 %d 个探头", count);

    ImGui::End();
}

// 放置：走 CreateComponentEntityCommand，撤销即删除实体；重做按同样位姿重建。
void ProbePanel::placeProbe(EditorState& state)
{
    Scene* scene = state.services.scene;
    if (!scene)
        return;

    std::vector<scene::ComponentRecord> records;
    if (const std::optional<scene::ComponentRecord> probe = scene->defaultComponentRecord(kProbeType))
        records.push_back(*probe);

    auto command = std::make_unique<CreateComponentEntityCommand>(
        *scene, "Reflection Probe", glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f),
        std::move(records));
    CreateComponentEntityCommand* raw = command.get();
    state.commands.execute(std::move(command));

    if (raw != nullptr && raw->currentEntity() != entt::null)
        state.selection.select(raw->currentEntity());
    state.markDirty();
}

// 一次拖拽 = 一条撤销记录：按下时抓 before，松手时与 after 比对后压栈。
void ProbePanel::trackGesture(EditorState& state, entt::entity entity)
{
    Scene* scene = state.services.scene;
    if (!scene)
        return;

    if (ImGui::IsItemActivated() && gestureEntity != entity)
    {
        gestureEntity = entity;
        gestureBefore = scene->readComponent(entity, kProbeType);
    }

    if (ImGui::IsItemDeactivatedAfterEdit() && gestureEntity == entity)
        commitGesture(state);
}

void ProbePanel::commitGesture(EditorState& state)
{
    Scene* scene = state.services.scene;
    if (!scene || gestureEntity == entt::null)
    {
        gestureEntity = entt::null;
        gestureBefore.reset();
        return;
    }

    const std::optional<scene::ComponentRecord> after = scene->readComponent(gestureEntity, kProbeType);
    if (after && (!gestureBefore || !gestureBefore->equivalentTo(*after)))
    {
        state.commands.execute(std::make_unique<SetComponentRecordCommand>(
            *scene, gestureEntity, kProbeType, std::move(gestureBefore), *after, "Probe 参数"));
        state.markDirty();
    }

    gestureEntity = entt::null;
    gestureBefore.reset();
}

} // namespace editor