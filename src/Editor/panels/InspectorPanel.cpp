#include "Editor/panels/InspectorPanel.h"
#include "Editor/EditorState.h"
#include "Editor/Commands.h"
#include "Editor/ComponentWidgets.h"
#include "Editor/PresetLibrary.h"
#include "Scene/Components.h"
#include "Scene/FeatureComponents.h"
#include "Scene/Scene.h"

#include <imgui.h>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <random>
#include "Voxel/VoxelTypes.h"

#include <string>

namespace editor
{

namespace
{
void drawVoxelBrushControls(EditorState& state)
{
    if (!ImGui::CollapsingHeader("Voxel Brush"))
        return;

    // E8：体素操作不再是"笔刷开关"，而是运行模式的默认鼠标语义。
    ImGui::TextDisabled("运行模式：左键挖、右键放（F8 切换）");

    if (state.voxelWorld.isNull())
    {
        ImGui::TextDisabled("还没有体素世界 —— 用「创建 -> 体素世界」或 --voxel-world 启动。");
        return;
    }

    int block = std::clamp(state.voxelBrushBlock, 0, static_cast<int>(voxel::kBlockCount) - 1);
    const char* names[voxel::kBlockCount] = {};
    for (uint32_t i = 0; i < voxel::kBlockCount; ++i)
        names[i] = voxel::blockName(static_cast<uint8_t>(i));
    if (ImGui::Combo("Block", &block, names, static_cast<int>(voxel::kBlockCount)))
        state.voxelBrushBlock = block;
    ImGui::TextDisabled("Runtime mode: LMB digs, RMB places on the hit face. Edit mode: LMB only selects.");
}

void drawTerrainBrushControls(EditorState& state)
{
    if (!ImGui::CollapsingHeader("Sculpt Brush"))
        return;

    ImGui::Checkbox("Enable", &state.terrainBrushEnabled);
    ImGui::SameLine();
    ImGui::TextDisabled("runtime mode, LMB");

    int mode = static_cast<int>(state.terrainBrush.mode);
    const char* modes[] = {
        terrain::terrainBrushModeLabel(terrain::TerrainBrushMode::Raise),
        terrain::terrainBrushModeLabel(terrain::TerrainBrushMode::Lower),
        terrain::terrainBrushModeLabel(terrain::TerrainBrushMode::Smooth),
        terrain::terrainBrushModeLabel(terrain::TerrainBrushMode::Flatten),
        terrain::terrainBrushModeLabel(terrain::TerrainBrushMode::Paint)
    };
    if (ImGui::Combo("Mode", &mode, modes, 5))
        state.terrainBrush.mode = static_cast<terrain::TerrainBrushMode>(mode);

    int falloff = static_cast<int>(state.terrainBrush.falloff);
    const char* falloffs[] = {
        terrain::terrainBrushFalloffLabel(terrain::TerrainBrushFalloff::Smooth),
        terrain::terrainBrushFalloffLabel(terrain::TerrainBrushFalloff::Linear),
        terrain::terrainBrushFalloffLabel(terrain::TerrainBrushFalloff::Sharp),
        terrain::terrainBrushFalloffLabel(terrain::TerrainBrushFalloff::Constant)
    };
    if (ImGui::Combo("Falloff", &falloff, falloffs, 4))
        state.terrainBrush.falloff = static_cast<terrain::TerrainBrushFalloff>(falloff);

    ImGui::DragFloat("Radius", &state.terrainBrush.radius, 0.05f, 0.25f, 64.0f, "%.2f");
    ImGui::DragFloat("Strength", &state.terrainBrush.strength, 0.01f, 0.01f, 2.0f, "%.2f");
    if (state.terrainBrush.mode == terrain::TerrainBrushMode::Paint)
    {
        ImGui::DragFloat("Paint", &state.terrainBrush.paintAmount, 0.01f, 0.0f, 1.0f, "%.2f");
        ImGui::TextDisabled("Paint builds the mesh on the CPU (vertex color).");
    }
    ImGui::TextDisabled("World-space center: %.2f, %.2f, %.2f",
                        state.terrainBrush.center.x,
                        state.terrainBrush.center.y,
                        state.terrainBrush.center.z);
    ImGui::TextDisabled("Ctrl+left click terrain in the viewport to apply.");
}

// 组件剪贴板是纯数据快照，不绑定实体。复制不算场景修改，粘贴/重置才进命令栈。
void copyComponent(EditorState& state, entt::entity entity,
                   const scene::ComponentDescriptor& descriptor)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr)
        return;
    std::optional<scene::ComponentRecord> record =
        scene->readComponent(entity, descriptor.type);
    if (!record)
        return;

    state.componentClipboard = std::move(*record);
    state.componentClipboardLabel = descriptor.label;
    state.notifySuccess("已复制组件：" + descriptor.label);
}

bool canPasteComponent(const EditorState& state, const Scene& scene, entt::entity entity,
                       const scene::ComponentDescriptor& descriptor)
{
    if (!state.componentClipboard || state.componentClipboard->type != descriptor.type)
        return false;
    if (!descriptor.has(*state.services.registry, entity) &&
        !scene.canAddComponent(entity, descriptor.type))
        return false;
    const std::optional<scene::ComponentRecord> before =
        scene.readComponent(entity, descriptor.type);
    return !before || !before->equivalentTo(*state.componentClipboard);
}

bool pasteComponent(EditorState& state, entt::entity entity,
                    const scene::ComponentDescriptor& descriptor)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr || !state.componentClipboard ||
        state.componentClipboard->type != descriptor.type)
        return false;

    std::optional<scene::ComponentRecord> before =
        scene->readComponent(entity, descriptor.type);
    if (!before && !scene->canAddComponent(entity, descriptor.type))
    {
        const std::string reason = scene->componentAddBlockReason(entity, descriptor.type);
        state.notify(LogEntry::Level::Warning,
                     "不能添加 " + descriptor.label + "：" + reason);
        return false;
    }
    if (before && before->equivalentTo(*state.componentClipboard))
        return false;

    state.commands.execute(std::make_unique<SetComponentRecordCommand>(
        *scene, entity, descriptor.type, std::move(before), *state.componentClipboard,
        "Paste Component"));
    state.markDirty();
    state.notifySuccess("已粘贴组件：" + descriptor.label);
    return true;
}

// B5：整组组件剪贴板。抓的是"这个实体上已经挂着的、当前这一屏（场景/对象）里可序列化的组件"；
// 变换不参与（它跟着实体走），一次粘贴整体包成一条 CompositeCommand，撤销一次全部回退。
std::vector<scene::ComponentRecord> captureComponentSet(Scene& scene, entt::entity entity,
                                                        scene::ComponentScope scope)
{
    std::vector<scene::ComponentRecord> records;
    for (const scene::ComponentDescriptor& descriptor :
         scene.getComponentRegistry().descriptors())
    {
        if (!descriptor.serialized || descriptor.scope != scope)
            continue;
        if (descriptor.type.find("transform") != std::string::npos)
            continue;
        if (std::optional<scene::ComponentRecord> record =
                scene.readComponent(entity, descriptor.type))
            records.push_back(std::move(*record));
    }
    return records;
}

void copyComponentSet(EditorState& state, entt::entity entity, scene::ComponentScope scope)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr)
        return;

    std::vector<scene::ComponentRecord> records = captureComponentSet(*scene, entity, scope);
    if (records.empty())
    {
        state.notify(LogEntry::Level::Warning, "这个实体上没有可复制的组件");
        return;
    }

    const size_t count = records.size();
    state.componentSetClipboard = std::move(records);
    state.componentSetClipboardLabel = std::to_string(count) + " components";
    state.notifySuccess("已复制 " + std::to_string(count) + " 个组件");
}

// 一条 CompositeCommand 里装所有 SetComponentRecordCommand：撤销一次全部回退。
int applyComponentSet(EditorState& state, entt::entity entity,
                      const std::vector<scene::ComponentRecord>& records,
                      const char* actionLabel)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr || records.empty())
        return 0;

    std::vector<std::unique_ptr<Command>> children;
    for (const scene::ComponentRecord& record : records)
    {
        if (scene->getComponentRegistry().find(record.type) == nullptr)
            continue;

        std::optional<scene::ComponentRecord> before = scene->readComponent(entity, record.type);
        if (!before && !scene->canAddComponent(entity, record.type))
            continue;
        if (before && before->equivalentTo(record))
            continue;

        children.push_back(std::make_unique<SetComponentRecordCommand>(
            *scene, entity, record.type, std::move(before), record, actionLabel));
    }

    if (children.empty())
        return 0;

    const int applied = static_cast<int>(children.size());
    state.commands.execute(std::make_unique<CompositeCommand>(actionLabel, std::move(children)));
    state.markDirty();
    return applied;
}

bool canPasteComponentSet(const EditorState& state, Scene& scene, entt::entity entity,
                          scene::ComponentScope scope)
{
    if (state.componentSetClipboard.empty())
        return false;

    for (const scene::ComponentRecord& record : state.componentSetClipboard)
    {
        const scene::ComponentDescriptor* descriptor =
            scene.getComponentRegistry().find(record.type);
        if (descriptor == nullptr || descriptor->scope != scope)
            continue;

        const std::optional<scene::ComponentRecord> before =
            scene.readComponent(entity, record.type);
        if (!before)
        {
            if (scene.canAddComponent(entity, record.type))
                return true;
            continue;
        }
        if (!before->equivalentTo(record))
            return true;
    }
    return false;
}

bool pasteComponentSet(EditorState& state, entt::entity entity, scene::ComponentScope scope)
{
    (void)scope;
    const int applied = applyComponentSet(state, entity, state.componentSetClipboard,
                                          "Paste Components");
    if (applied == 0)
    {
        state.notify(LogEntry::Level::Warning, "整组剪贴板里没有能应用到当前实体的组件");
        return false;
    }
    state.notifySuccess("已粘贴 " + std::to_string(applied) + " 个组件");
    return true;
}

// B21 的预设库同时管场景预设（config/presets）和组件预设（config/presets/components）。
PresetLibrary& componentPresetLibrary()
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

void applyComponentPreset(EditorState& state, entt::entity entity, const PresetEntry& entry,
                          scene::ComponentScope scope)
{
    (void)scope;
    std::vector<scene::ComponentRecord> records;
    std::string error;
    if (!componentPresetLibrary().loadComponentPreset(entry, records, error))
    {
        state.notify(LogEntry::Level::Warning, "读取组件预设失败：" + error);
        return;
    }

    const int applied = applyComponentSet(state, entity, records, "Paste Component Preset");
    if (applied == 0)
    {
        state.notify(LogEntry::Level::Warning, "预设里的组件都不能应用到当前实体");
        return;
    }
    state.notifySuccess("已套用预设 " + entry.label + "（" + std::to_string(applied) + " 个组件）");
}

bool canResetComponent(const Scene& scene, entt::entity entity,
                       const scene::ComponentDescriptor& descriptor)
{
    const std::optional<scene::ComponentRecord> before =
        scene.readComponent(entity, descriptor.type);
    const std::optional<scene::ComponentRecord> defaults =
        scene.defaultComponentRecord(descriptor.type);
    return before && defaults && !before->equivalentTo(*defaults);
}

bool resetComponent(EditorState& state, entt::entity entity,
                    const scene::ComponentDescriptor& descriptor)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr)
        return false;

    std::optional<scene::ComponentRecord> before =
        scene->readComponent(entity, descriptor.type);
    std::optional<scene::ComponentRecord> defaults =
        scene->defaultComponentRecord(descriptor.type);
    if (!before || !defaults || before->equivalentTo(*defaults))
        return false;

    state.commands.execute(std::make_unique<SetComponentRecordCommand>(
        *scene, entity, descriptor.type, std::move(before), std::move(defaults),
        "Reset Component"));
    state.markDirty();
    state.notifySuccess("已重置组件：" + descriptor.label);
    return true;
}

std::string lowercase(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool matchesComponentFilter(const scene::ComponentDescriptor& descriptor,
                            const std::string& query)
{
    if (query.empty())
        return true;
    return lowercase(descriptor.label).find(query) != std::string::npos ||
           lowercase(descriptor.type).find(query) != std::string::npos ||
           lowercase(descriptor.category).find(query) != std::string::npos;
}

// 原生组件由固定面板绘制，这里补统一的复制 / 重置 / 移除入口（都走命令栈）。
void drawNativeComponentFooter(EditorState& state, entt::entity entity, const char* type,
                               const char* label)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr || state.services.registry == nullptr)
        return;

    entt::registry& registry = *state.services.registry;
    const scene::ComponentDescriptor* descriptor = scene->getComponentRegistry().find(type);
    if (descriptor == nullptr || !descriptor->has(registry, entity))
        return;

    const bool canRemove = descriptor->removable &&
        (!descriptor->canRemove || descriptor->canRemove(registry, entity));
    const bool resetAvailable = canResetComponent(*scene, entity, *descriptor);

    ImGui::Separator();
    ImGui::PushID(type);
    if (ImGui::Button("Copy"))
        copyComponent(state, entity, *descriptor);

    ImGui::SameLine();
    ImGui::BeginDisabled(!resetAvailable);
    if (ImGui::Button("Reset"))
        resetComponent(state, entity, *descriptor);
    ImGui::EndDisabled();
    if (!resetAvailable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("当前值已经是默认值");

    if (descriptor->removable && !canRemove)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("%s is managed by its creation flow.", label);
    }
    else if (canRemove)
    {
        ImGui::SameLine();
        if (ImGui::Button("Remove Component"))
        {
            std::optional<scene::ComponentRecord> before =
                scene->readComponent(entity, type);
            if (before)
            {
                state.commands.execute(std::make_unique<SetComponentRecordCommand>(
                    *scene, entity, type, std::move(before), std::nullopt,
                    "Remove Component"));
                state.markDirty();
            }
        }
    }
    ImGui::PopID();
}
} // namespace

void InspectorPanel::draw(EditorState& state)
{
    if (!ImGui::Begin("Inspector", &visible))
    {
        ImGui::End();
        return;
    }

    entt::registry& registry = *state.services.registry;

    // E1：多选时只给摘要与批量操作，单实体编辑器留到后续版本。
    if (state.selection.size() > 1)
    {
        ImGui::Text("%d entities selected", static_cast<int>(state.selection.size()));
        ImGui::Separator();

        if (ImGui::Button("Duplicate"))
        {
            std::vector<std::unique_ptr<Command>> children;
            std::vector<DuplicateEntityCommand*> raw;
            for (entt::entity selected : state.selection.entityIds())
            {
                if (!registry.valid(selected) ||
                    !DuplicateEntityCommand::canDuplicate(registry, selected))
                    continue;
                children.push_back(std::make_unique<DuplicateEntityCommand>(
                    registry, state.services.scene, selected));
                raw.push_back(static_cast<DuplicateEntityCommand*>(children.back().get()));
            }
            if (!children.empty())
            {
                state.commands.execute(std::make_unique<CompositeCommand>(
                    "Duplicate Entities", std::move(children)));
                state.selection.clear();
                for (DuplicateEntityCommand* command : raw)
                {
                    if (command->duplicatedRoot() != entt::null)
                        state.selection.add(command->duplicatedRoot());
                }
                state.markDirty();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Delete"))
        {
            std::vector<std::unique_ptr<Command>> children;
            const entt::entity cameraEntity = state.services.scene->getCameraEntity();
            for (entt::entity selected : state.selection.entityIds())
            {
                if (!registry.valid(selected) || selected == cameraEntity)
                    continue;
                if (registry.any_of<TerrainChunkComponent>(selected) ||
                    registry.any_of<TerrainStreamingComponent>(selected))
                    continue;
                children.push_back(std::make_unique<DeleteEntityCommand>(
                    registry, selected, state.services.scene));
            }
            if (!children.empty())
            {
                state.selection.clear();
                state.commands.execute(std::make_unique<CompositeCommand>(
                    "Delete Entities", std::move(children)));
                state.markDirty();
            }
        }

        // UX-09：这里原来是两行英文播报，和中文界面混排，也没告诉用户下一步做什么。
        ImGui::TextDisabled("已选中 %d 个对象，Inspector 一次只编辑一个。",
            static_cast<int>(state.selection.size()));
        ImGui::TextDisabled("在 Hierarchy 里点单个对象查看属性；批量删除/复制用上面的按钮。");
        ImGui::End();
        return;
    }

    const entt::entity entity = state.selection.primary();

    if (entity == entt::null || !registry.valid(entity))
    {
        // 没有选中对象时显示“场景级功能组件”：阴影 / Bloom / 雾 / 水面…
        // 它们和实体组件共用同一套组件控件，只是宿主是 Scene 内部的设置实体。
        Scene* scene = state.services.scene;
        if (scene != nullptr && scene->getSceneSettingsEntity() != entt::null)
        {
            drawComponents(state, scene->getSceneSettingsEntity(),
                           scene::ComponentScope::Scene);
        }
        else
        {
            ImGui::TextDisabled("没有选中对象。");
            ImGui::TextDisabled("在 Hierarchy 里点一个对象，或用 Assets 双击模型加进来。");
        }
        ImGui::End();
        return;
    }

    // ---- 名字（可编辑，走命令栈）----
    {
        const auto* nameComp = registry.try_get<NameComponent>(entity);
        std::string current = nameComp ? nameComp->name : std::string("Entity");

        char buffer[128];
        std::snprintf(buffer, sizeof(buffer), "%s", current.c_str());

        ImGui::TextDisabled("Entity");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputText("##name", buffer, sizeof(buffer),
                             ImGuiInputTextFlags_EnterReturnsTrue))
        {
            const std::string newName(buffer);
            if (newName != current)
            {
                state.commands.execute(std::make_unique<RenameEntityCommand>(
                    registry, entity, current, newName));
                state.markDirty();
            }
        }
    }

    ImGui::Separator();

    drawTransform(state, entity);
    drawFogVolume(state, entity);
    drawCharacter(state, entity);
    drawTerrain(state, entity);
    drawStreamingTerrain(state, entity);
    drawMesh(state, entity);
    drawMaterial(state, entity);
    drawRenderTag(state, entity);
    drawComponents(state, entity, scene::ComponentScope::Entity);

    ImGui::End();
}

void InspectorPanel::createFogVolumeEntity(EditorState& state)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr || state.services.registry == nullptr)
        return;

    entt::registry& registry = *state.services.registry;
    const entt::entity created = scene->createEntity();
    registry.emplace_or_replace<NameComponent>(created, NameComponent{ "Fog Volume" });

    // 放在相机前方而不是原点：空场景里原点常常在地底/画面外，用户会以为
    // 按钮没生效。距离取 18m，正好落在默认视距内。
    if (auto* transform = registry.try_get<TransformComponent>(created))
    {
        glm::vec3 position{ 0.0f, 5.0f, 0.0f };
        const entt::entity cameraEntity = scene->getCameraEntity();
        if (cameraEntity != entt::null && registry.valid(cameraEntity))
        {
            const TransformComponent& camera = scene->getCameraTransform();
            const glm::vec3 forward =
                camera.getOrientation() * glm::vec3(0.0f, 0.0f, -1.0f);
            position = camera.getTranslation() + forward * 18.0f;
        }
        transform->setTranslation(position);
    }

    const std::optional<scene::ComponentRecord> record =
        scene->defaultComponentRecord("effects.fogVolume");
    if (record)
        scene->applyComponentRecord(created, *record);

    // 默认盒体偏小、偏淡；新建时给一个更容易看见的尺寸和密度，用户再按需调。
    if (auto* fog = registry.try_get<scene::FogVolumeComponent>(created))
    {
        fog->size = glm::vec3(30.0f, 12.0f, 30.0f);
        fog->density = 0.035f;
    }

    state.selection.select(created);
    state.markDirty();
    state.pushLog(LogEntry::Level::Info,
                  "[Editor] 已创建体积雾对象（Fog Volume）；参数在 Inspector 的 Fog Volume 面板里调。");
}

void InspectorPanel::drawComponents(EditorState& state, entt::entity entity,
                                    scene::ComponentScope scope)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr || state.services.registry == nullptr)
        return;

    entt::registry& registry = *state.services.registry;
    scene::ComponentRegistry& components = scene->getComponentRegistry();
    if (components.empty())
        return;

    const bool sceneScope = scope == scene::ComponentScope::Scene;
    ImGui::Separator();
    if (sceneScope)
    {
        ImGui::TextDisabled("Scene Components");
        ImGui::TextDisabled("场景级功能：添加 / 启用 / 调参 / 移除。移除即关闭该功能。");
    }
    else
    {
        ImGui::TextDisabled("ECS Components");
    }

    // 地形/体素对象由专用面板管理：它们不是“自由实体”，Add Component
    // 里出现旋转、体积雾等通用效果只会让用户误操作。但入口仍然保留：
    // 组件目录要完整可见，用户才知道“有体积雾，只是不能挂在地形上”。
    const bool terrainManaged = !sceneScope && scene->isTerrainManagedEntity(entity);
    if (terrainManaged)
    {
        ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.35f, 1.0f),
                           "地形 / 体素对象由专用面板管理");
        ImGui::TextDisabled("通用组件需要普通实体。可以在这里新建一个空实体：");
        if (ImGui::Button("新建空实体并选中"))
        {
            const entt::entity created = scene->createEntity();
            registry.emplace_or_replace<NameComponent>(created, NameComponent{"Empty"});
            state.selection.select(created);
            state.markDirty();
            state.pushLog(LogEntry::Level::Info,
                          "[Editor] 已创建空实体；现在可以 Add Component → 体积雾");
        }
        ImGui::SameLine();
        ImGui::TextDisabled("然后添加体积雾等组件。");
    }

    // 添加入口放在列表顶部：组件越多，越不应该滚到底部才能加。
    if (ImGui::Button(sceneScope ? "+ Add Scene Component" : "+ Add Component"))
    {
        componentFilter[0] = '\0';
        ImGui::OpenPopup("##add_component");
    }
    if (sceneScope)
    {
        ImGui::SameLine();
        if (ImGui::Button("创建体积雾对象"))
            createFogVolumeEntity(state);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("体积雾是对象组件：新建一个空实体、挂上 Fog Volume，并放到相机前方。");
    }

    const scene::ComponentDescriptor* clipboardDescriptor = nullptr;
    if (state.componentClipboard)
    {
        clipboardDescriptor = components.find(state.componentClipboard->type);
        if (clipboardDescriptor != nullptr && clipboardDescriptor->scope != scope)
            clipboardDescriptor = nullptr;
    }
    if (clipboardDescriptor != nullptr)
    {
        ImGui::SameLine();
        const bool canPaste =
            canPasteComponent(state, *scene, entity, *clipboardDescriptor);
        const std::string label = "Paste " + clipboardDescriptor->label;
        ImGui::BeginDisabled(!canPaste);
        if (ImGui::Button(label.c_str()))
            pasteComponent(state, entity, *clipboardDescriptor);
        ImGui::EndDisabled();
        if (!canPaste && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("剪贴板内容与当前值相同，或该组件不能挂到此实体");
    }

    // B5：整组组件的复制 / 粘贴 / 存成预设 / 套预设。
    ImGui::SameLine();
    if (ImGui::Button("Copy All"))
        copyComponentSet(state, entity, scope);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("把当前实体这一组组件整体复制到剪贴板");

    const bool canPasteSet = canPasteComponentSet(state, *scene, entity, scope);
    ImGui::SameLine();
    ImGui::BeginDisabled(!canPasteSet);
    if (ImGui::Button("Paste All"))
        pasteComponentSet(state, entity, scope);
    ImGui::EndDisabled();
    if (!canPasteSet && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("整组剪贴板为空，或目标实体已经是这组值");

    ImGui::SameLine();
    ImGui::BeginDisabled(state.componentSetClipboard.empty());
    if (ImGui::Button("Save Preset..."))
        ImGui::OpenPopup("##component_preset_save");
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Preset"))
        ImGui::OpenPopup("##component_preset_apply");

    if (ImGui::BeginPopup("##component_preset_save"))
    {
        static char presetLabel[96] = "";
        if (ImGui::IsWindowAppearing())
            presetLabel[0] = '\0';
        ImGui::InputText("Name", presetLabel, sizeof(presetLabel));
        const bool canSave = !state.componentSetClipboard.empty() && presetLabel[0] != '\0';
        ImGui::BeginDisabled(!canSave);
        if (ImGui::Button("Save"))
        {
            std::string error;
            if (componentPresetLibrary().saveComponentPreset(state.componentSetClipboard,
                                                             presetLabel, error))
            {
                state.notifySuccess(std::string("已保存组件预设：") + presetLabel);
                ImGui::CloseCurrentPopup();
            }
            else
            {
                state.notify(LogEntry::Level::Warning, "保存组件预设失败：" + error);
            }
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopup("##component_preset_apply"))
    {
        bool any = false;
        for (const PresetEntry& entry : componentPresetLibrary().entries())
        {
            if (entry.kind != "components")
                continue;
            any = true;
            if (ImGui::MenuItem(entry.label.c_str()))
                applyComponentPreset(state, entity, entry, scope);
        }
        if (!any)
            ImGui::TextDisabled("config/presets/components 里还没有组件预设。");
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopup("##add_component"))
    {
        ImGui::TextDisabled(sceneScope ? "添加场景组件" : "添加对象组件");
        ImGui::SetNextItemWidth(320.0f);
        // 打开就聚焦搜索框：组件多时直接输入比滚动更快。
        if (ImGui::IsWindowAppearing())
            ImGui::SetKeyboardFocusHere();
        ImGui::InputTextWithHint("##component_search", "搜索名称 / 分类 / id",
                                 componentFilter, IM_ARRAYSIZE(componentFilter));
        ImGui::Separator();

        const std::string query = lowercase(componentFilter);

        // 先收集当前 scope 下所有 exposed 组件，包括已经挂载的。已挂载项
        // 不隐藏，而是打勾置灰：这样弹窗同时是一张完整的组件目录，不会
        // 出现“点开什么都没有”的空白窗口，也方便用户发现体积雾。
        std::vector<const scene::ComponentDescriptor*> matches;
        for (const scene::ComponentDescriptor& descriptor : components.descriptors())
        {
            if (descriptor.scope != scope || !descriptor.exposed)
                continue;
            if (!matchesComponentFilter(descriptor, query))
                continue;
            matches.push_back(&descriptor);
        }

        if (terrainManaged)
        {
            ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.35f, 1.0f),
                               "当前对象是地形 / 体素；灰色项不能挂到这里。");
            ImGui::TextDisabled("先点上面的「新建空实体并选中」，再添加体积雾。");
            ImGui::Separator();
        }
        else if (sceneScope)
        {
            ImGui::TextDisabled("✓ = 场景里已经启用；参数在下方组件列表里编辑。");
            ImGui::TextWrapped(
                "体积雾 / 粒子是对象组件，不在这个列表里：先选中普通实体，"
                "或关闭弹窗后点「创建体积雾对象」。");
        }
        else
        {
            ImGui::TextDisabled("✓ = 已挂载；体积雾在「体积效果」分类下。");
        }

        if (matches.empty())
        {
            ImGui::TextDisabled(query.empty() ? "没有可显示的组件。"
                                              : "没有匹配的组件。试试「雾」或「fog」。");
        }
        else
        {
            // 按分类聚合，而不是只合并相邻项：注册顺序变化时分类仍然完整。
            std::vector<std::string> categories;
            for (const scene::ComponentDescriptor* descriptor : matches)
            {
                if (std::find(categories.begin(), categories.end(), descriptor->category) ==
                    categories.end())
                    categories.push_back(descriptor->category);
            }

            for (const std::string& category : categories)
            {
                ImGui::SeparatorText(category.c_str());
                for (const scene::ComponentDescriptor* descriptor : matches)
                {
                    if (descriptor->category != category)
                        continue;

                    ImGui::PushID(descriptor->type.c_str());
                    const bool mounted = descriptor->has(registry, entity);
                    // 已挂载项不再问 canAddComponent（它对已挂载返回 true），
                    // 直接显示为打勾置灰，避免用户重复点。
                    const std::string blockReason = mounted
                        ? std::string()
                        : scene->componentAddBlockReason(entity, descriptor->type);
                    const bool addable = !mounted && blockReason.empty();

                    if (ImGui::MenuItem(descriptor->label.c_str(),
                                        mounted ? "已添加" : nullptr,
                                        mounted, addable))
                    {
                        std::optional<scene::ComponentRecord> after =
                            scene->defaultComponentRecord(descriptor->type);
                        if (after)
                        {
                            state.commands.execute(std::make_unique<SetComponentRecordCommand>(
                                *scene, entity, descriptor->type, std::nullopt,
                                std::move(after), "Add Component"));
                            state.markDirty();
                        }
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    {
                        if (mounted)
                            ImGui::SetTooltip("已添加；在下方组件列表里编辑参数。");
                        else if (!blockReason.empty())
                            ImGui::SetTooltip("%s", blockReason.c_str());
                        else if (!descriptor->description.empty())
                            ImGui::SetTooltip("%s", descriptor->description.c_str());
                    }
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndPopup();
    }

    bool drewAny = false;
    for (const scene::ComponentDescriptor& descriptor : components.descriptors())
    {
        if (descriptor.scope != scope)
            continue;
        if (!descriptor.has(registry, entity))
            continue;
        drewAny = true;
        // 原生组件由固定面板绘制（Transform / Character / Render Tag…），
        // 这里只负责元数据扩展组件，避免同一份字段出现两次。
        if (!descriptor.drawProperties)
            continue;

        ImGui::PushID(descriptor.type.c_str());
        const bool open =
            ImGui::CollapsingHeader(descriptor.label.c_str(), ImGuiTreeNodeFlags_DefaultOpen);

        // 右键菜单同时承担复制 / 粘贴 / 重置 / 移除：都是对整份属性快照操作，
        // 因此和属性拖拽一样走 SetComponentRecordCommand，可撤销。
        if (ImGui::BeginPopupContextItem("##component_menu"))
        {
            if (ImGui::MenuItem("复制组件"))
                copyComponent(state, entity, descriptor);

            const bool pasteAvailable =
                canPasteComponent(state, *scene, entity, descriptor);
            if (ImGui::MenuItem("粘贴组件", nullptr, false, pasteAvailable))
                pasteComponent(state, entity, descriptor);
            if (!pasteAvailable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("剪贴板没有同类型组件，或当前值与剪贴板相同");

            const bool resetAvailable =
                canResetComponent(*scene, entity, descriptor);
            if (ImGui::MenuItem("重置为默认值", nullptr, false, resetAvailable))
                resetComponent(state, entity, descriptor);
            if (!resetAvailable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("当前值已经是默认值");

            ImGui::Separator();
            const bool canRemove = descriptor.removable &&
                (!descriptor.canRemove || descriptor.canRemove(registry, entity));
            if (canRemove && ImGui::MenuItem("移除组件"))
            {
                std::optional<scene::ComponentRecord> before =
                    scene->readComponent(entity, descriptor.type);
                if (before)
                {
                    state.commands.execute(std::make_unique<SetComponentRecordCommand>(
                        *scene, entity, descriptor.type, std::move(before), std::nullopt,
                        "Remove Component"));
                    state.markDirty();
                }
                ImGui::EndPopup();
                ImGui::PopID();
                continue;
            }
            ImGui::EndPopup();
        }

        if (open)
        {
            std::optional<scene::ComponentRecord> beforeRecord =
                scene->readComponent(entity, descriptor.type);
            if (beforeRecord)
            {
                scene::ComponentRecord afterRecord = *beforeRecord;
                const std::optional<scene::ComponentRecord> defaults =
                    scene->defaultComponentRecord(descriptor.type);
                bool changed = false;
                // 粒子贴图是资源选择器，不是普通字符串输入；放在参数最上面。
                if (descriptor.type == "effects.particles")
                    changed |= drawParticleTextureWidget(afterRecord);

                changed |= drawPropertyWidgets(afterRecord, descriptor,
                                               defaults ? &*defaults : nullptr);

                if (changed && !afterRecord.equivalentTo(*beforeRecord))
                {
                    state.commands.execute(std::make_unique<SetComponentRecordCommand>(
                        *scene, entity, descriptor.type, std::move(beforeRecord),
                        std::move(afterRecord), "Modify Component"));
                    state.markDirty();
                }
            }
        }

        ImGui::PopID();
    }

    if (!drewAny && sceneScope)
    {
        ImGui::TextDisabled("当前场景没有功能组件，渲染使用引擎默认。");
        ImGui::TextDisabled("点上面的 + Add Scene Component 添加阴影、Bloom、距离雾等。");
        ImGui::TextDisabled("体积雾是对象组件：用上面的「创建体积雾对象」。");
    }
}

void InspectorPanel::drawFogVolume(EditorState& state, entt::entity entity)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr || state.services.registry == nullptr)
        return;

    entt::registry& registry = *state.services.registry;
    const scene::ComponentDescriptor* descriptor =
        scene->getComponentRegistry().find("effects.fogVolume");
    if (descriptor == nullptr || !descriptor->has(registry, entity))
        return;

    if (!ImGui::CollapsingHeader("Fog Volume", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    std::optional<scene::ComponentRecord> before =
        scene->readComponent(entity, descriptor->type);
    if (!before)
        return;
    scene::ComponentRecord after = *before;
    const std::optional<scene::ComponentRecord> defaults =
        scene->defaultComponentRecord(descriptor->type);
    const scene::ComponentRecord* defaultRecord = defaults ? &*defaults : nullptr;

    bool changed = false;

    // 顶部只放启用开关，避免和 Placement 的大段参数混在一起。
    const scene::ComponentDescriptor enabledGroup =
        makePropertyGroup(*descriptor, { "enabled" });
    changed |= drawPropertyWidgets(after, enabledGroup, defaultRecord);
    ImGui::SameLine();
    ImGui::TextDisabled("局部体积雾盒");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", descriptor->description.c_str());

    ImGui::TextWrapped("%s", descriptor->description.c_str());

    if (ImGui::CollapsingHeader("Placement", ImGuiTreeNodeFlags_DefaultOpen))
    {
        const scene::ComponentDescriptor placement =
            makePropertyGroup(*descriptor, { "center", "size", "rotation" });
        changed |= drawPropertyWidgets(after, placement, defaultRecord);

        ImGui::TextDisabled("Size presets");
        struct SizePreset { const char* label; glm::vec3 size; };
        static const SizePreset presets[] = {
            { "20 x 8 x 20", glm::vec3(20.0f, 8.0f, 20.0f) },
            { "40 x 12 x 40", glm::vec3(40.0f, 12.0f, 40.0f) },
            { "80 x 20 x 80", glm::vec3(80.0f, 20.0f, 80.0f) },
        };
        for (int i = 0; i < 3; ++i)
        {
            if (i > 0)
                ImGui::SameLine();
            ImGui::PushID(i);
            if (ImGui::Button(presets[i].label))
            {
                setVec3Property(after, "size", presets[i].size);
                changed = true;
            }
            ImGui::PopID();
        }

        ImGui::TextDisabled("Center / Size / Rotation 是相对实体的局部空间；");
        ImGui::TextDisabled("整体移动或旋转请用上面的 Transform。视口里青色线框就是实际盒体。");
    }

    if (ImGui::CollapsingHeader("Appearance", ImGuiTreeNodeFlags_DefaultOpen))
    {
        const scene::ComponentDescriptor appearance = makePropertyGroup(
            *descriptor,
            { "density", "color", "heightFalloff", "noiseStrength",
              "noiseScale", "wind", "edgeSoftness" });
        changed |= drawPropertyWidgets(after, appearance, defaultRecord);
    }

    if (ImGui::CollapsingHeader("Lighting"))
    {
        const scene::ComponentDescriptor lighting =
            makePropertyGroup(*descriptor, { "anisotropy", "ambient" });
        changed |= drawPropertyWidgets(after, lighting, defaultRecord);
    }

    if (ImGui::CollapsingHeader("Quality"))
    {
        const scene::ComponentDescriptor quality =
            makePropertyGroup(*descriptor, { "steps" });
        changed |= drawPropertyWidgets(after, quality, defaultRecord);
    }

    if (changed && !after.equivalentTo(*before))
    {
        state.commands.execute(std::make_unique<SetComponentRecordCommand>(
            *scene, entity, descriptor->type, std::move(before), std::move(after),
            "Modify Fog Volume"));
        state.markDirty();
    }

    drawNativeComponentFooter(state, entity, descriptor->type.c_str(), "Fog Volume");
}

void InspectorPanel::drawTransform(EditorState& state, entt::entity entity)
{
    entt::registry& registry = *state.services.registry;
    auto* transform = registry.try_get<TransformComponent>(entity);
    if (!transform)
        return;

    if (!ImGui::CollapsingHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    // 先保存旧值，编辑结束后如果有变化就提交一条命令。
    // 为什么用 DragFloat 的返回值而不是 IsItemDeactivatedAfterEdit：
    // 拖拽过程中每帧都要看到变化，所以每帧都可能提交 —— 依靠 CommandStack
    // 的合并窗口把连续拖拽压成一条命令。
    const glm::vec3 oldTranslation = transform->getTranslation();
    const glm::vec3 oldRotation = transform->getEuler();
    const glm::vec3 oldScale = transform->getScale();
    // 欧拉角在万向节附近可能不是唯一表示；撤销要回到**原来的四元数**，
    // 不能从 oldRotation 反算（反算会丢掉一个自由度）。
    const glm::quat oldOrientation = transform->getOrientation();

    glm::vec3 translation = oldTranslation;
    glm::vec3 rotationDegrees = glm::degrees(oldRotation);
    glm::vec3 scale = oldScale;

    // E6：数值行统一成"拖动修改 + Ctrl 点击输入精确值 + 右键重置"。
    // 之前只有 DragFloat3 本体，用户想回默认值只能手敲三个 0/1。
    auto dragRow = [](const char* label, glm::vec3& value, float speed, const char* format,
                      const glm::vec3& resetValue, const char* tip) -> bool
    {
        bool moved = ImGui::DragFloat3(label, glm::value_ptr(value), speed, 0.0f, 0.0f, format);
        if (ImGui::BeginPopupContextItem(label))
        {
            if (ImGui::MenuItem("重置"))
            {
                value = resetValue;
                moved = true;
            }
            ImGui::EndPopup();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("%s | 拖动修改 Ctrl+点击输入精确值 右键重置", tip);
        return moved;
    };

    bool changed = false;
    changed |= dragRow("Translation", translation, 0.05f, "%.3f", glm::vec3(0.0f),
                       "世界坐标（父级旋转时是父级空间）");
    changed |= dragRow("Rotation", rotationDegrees, 0.5f, "%.1f", glm::vec3(0.0f),
                       "欧拉角，单位度");
    changed |= dragRow("Scale", scale, 0.05f, "%.3f", glm::vec3(1.0f), "局部缩放，最小 0.001");

    if (changed)
    {
        if (scale.x < 0.001f) scale.x = 0.001f;
        if (scale.y < 0.001f) scale.y = 0.001f;
        if (scale.z < 0.001f) scale.z = 0.001f;

        const glm::vec3 newRotation = glm::radians(rotationDegrees);
        state.commands.execute(std::make_unique<SetTransformCommand>(
            registry, entity,
            oldTranslation, translation,
            oldRotation, newRotation,
            oldScale, scale,
            oldOrientation, TransformComponent::quatFromEuler(newRotation),
            state.services.scene));
        state.markDirty();
        state.transformRefreshPending = true;
    }
}

void InspectorPanel::drawCharacter(EditorState& state, entt::entity entity)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr)
        return;

    entt::registry& registry = *state.services.registry;
    const auto* controller = registry.try_get<CharacterControllerComponent>(entity);
    if (!controller)
        return;

    if (!ImGui::CollapsingHeader("Character Controller", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    ImGui::TextDisabled("Kinematic heightfield controller");

    const scene::ComponentDescriptor* descriptor =
        scene->getComponentRegistry().find("native.characterController");
    if (descriptor != nullptr)
    {
        std::optional<scene::ComponentRecord> before =
            scene->readComponent(entity, "native.characterController");
        if (before)
        {
            scene::ComponentRecord after = *before;
            const std::optional<scene::ComponentRecord> defaults =
                scene->defaultComponentRecord("native.characterController");
            if (drawPropertyWidgets(after, *descriptor, defaults ? &*defaults : nullptr) &&
                !after.equivalentTo(*before))
            {
                state.commands.execute(std::make_unique<SetComponentRecordCommand>(
                    *scene, entity, "native.characterController", std::move(before),
                    std::move(after), "Modify Character"));
                state.markDirty();
            }
        }
    }

    ImGui::TextColored(ImVec4(0.55f, 0.9f, 0.55f, 1.0f),
                       "%s | ground %s",
                       controller->grounded ? "Grounded" : "Airborne",
                       controller->groundEntity == entt::null ? "none" : "yes");
    ImGui::TextDisabled("Play mode: WASD move, Space jump.");
    drawNativeComponentFooter(state, entity, "native.characterController",
                              "Character Controller");
}

void InspectorPanel::drawTerrain(EditorState& state, entt::entity entity)
{
    entt::registry& registry = *state.services.registry;
    auto* terrainComp = registry.try_get<TerrainComponent>(entity);
    if (!terrainComp)
        return;

    if (!ImGui::CollapsingHeader("Terrain", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    const terrain::TerrainConfig oldConfig = terrainComp->config;
    terrain::TerrainConfig edited = oldConfig;
    bool changed = false;

    ImGui::SetNextItemWidth(-110.0f);
    changed |= ImGui::InputScalar("Seed", ImGuiDataType_U32, &edited.seed);
    ImGui::SameLine();
    if (ImGui::Button("Randomize"))
    {
        std::random_device randomDevice;
        std::uniform_int_distribution<uint32_t> distribution;
        edited.seed = distribution(randomDevice);
        changed = true;
    }

    int resolutionX = static_cast<int>(edited.resolutionX);
    int resolutionZ = static_cast<int>(edited.resolutionZ);
    changed |= ImGui::DragInt("Resolution X", &resolutionX, 1.0f, 2, static_cast<int>(terrain::TerrainConfig::kMaxResolution));
    changed |= ImGui::DragInt("Resolution Z", &resolutionZ, 1.0f, 2, static_cast<int>(terrain::TerrainConfig::kMaxResolution));
    edited.resolutionX = static_cast<uint32_t>(resolutionX);
    edited.resolutionZ = static_cast<uint32_t>(resolutionZ);
    if (ImGui::Button("High Detail 1025"))
    {
        resolutionX = static_cast<int>(terrain::TerrainConfig::kMaxResolution);
        resolutionZ = static_cast<int>(terrain::TerrainConfig::kMaxResolution);
        edited.resolutionX = terrain::TerrainConfig::kMaxResolution;
        edited.resolutionZ = terrain::TerrainConfig::kMaxResolution;
        changed = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Use before Generate for near-view geometry.");

    changed |= ImGui::DragFloat("Size X", &edited.sizeX, 0.5f, 0.01f, 16384.0f);
    changed |= ImGui::DragFloat("Size Z", &edited.sizeZ, 0.5f, 0.01f, 16384.0f);
    changed |= ImGui::DragFloat("Base Height", &edited.baseHeight, 0.1f, -10000.0f, 10000.0f);
    changed |= ImGui::DragFloat("Height Scale", &edited.heightScale, 0.1f, 0.0f, 1000.0f);

    if (ImGui::TreeNode("Noise"))
    {
        changed |= ImGui::DragFloat("Frequency", &edited.noiseFrequency, 0.0001f,
                                    0.0001f, 10.0f, "%.4f");
        int octaves = static_cast<int>(edited.octaveCount);
        changed |= ImGui::SliderInt("Octaves", &octaves, 1, 8);
        edited.octaveCount = static_cast<uint32_t>(octaves);
        changed |= ImGui::SliderFloat("Persistence", &edited.persistence, 0.05f, 0.95f);
        changed |= ImGui::DragFloat("Lacunarity", &edited.lacunarity, 0.01f, 1.1f, 4.0f);
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Shape"))
    {
        changed |= ImGui::DragFloat("Height Curve", &edited.heightCurve, 0.01f, 0.25f, 4.0f);
        changed |= ImGui::SliderFloat("Island Weight", &edited.islandWeight, 0.0f, 1.0f);
        changed |= ImGui::SliderFloat("Island Radius", &edited.islandRadius, 0.1f, 1.0f);
        changed |= ImGui::DragFloat("Ridge Sharpness", &edited.ridgeSharpness, 0.01f, 0.25f, 4.0f);
        changed |= ImGui::DragFloat("Detail Frequency", &edited.detailFrequency, 0.01f, 1.0f, 8.0f);
        changed |= ImGui::SliderFloat("Ridge Weight", &edited.ridgeWeight, 0.0f, 1.0f);
        changed |= ImGui::SliderFloat("Detail Weight", &edited.detailWeight, 0.0f, 1.0f);
        changed |= ImGui::SliderFloat("Edge Falloff", &edited.edgeFalloff, 0.0f, 1.0f);
        int chunkGridX = static_cast<int>(edited.chunkGridX);
        int chunkGridZ = static_cast<int>(edited.chunkGridZ);
        changed |= ImGui::DragInt("Chunk Grid X", &chunkGridX, 0.1f, 1, 4);
        changed |= ImGui::DragInt("Chunk Grid Z", &chunkGridZ, 0.1f, 1, 4);
        edited.chunkGridX = static_cast<uint32_t>(chunkGridX);
        edited.chunkGridZ = static_cast<uint32_t>(chunkGridZ);
        int lodLevelCount = static_cast<int>(edited.lodLevelCount);
        changed |= ImGui::DragInt("LOD Levels", &lodLevelCount, 0.05f, 1, 3);
        edited.lodLevelCount = static_cast<uint32_t>(lodLevelCount);
        changed |= ImGui::SliderFloat("LOD Distance", &edited.lodDistanceScale, 0.25f, 4.0f);
        changed |= ImGui::Checkbox("Debug Skirts (fallback)", &edited.skirtsEnabled);
        changed |= ImGui::SliderFloat("Surface Detail", &edited.materialDetailStrength, 0.0f, 1.0f);
        changed |= ImGui::DragFloat("UV Tiling", &edited.uvTiling, 0.01f, 0.01f, 100.0f);
        int surfaceStyle = static_cast<int>(edited.surfaceStyle);
        const char* surfaceStyles[] = {
            terrain::terrainSurfaceStyleLabel(0),
            terrain::terrainSurfaceStyleLabel(1),
            terrain::terrainSurfaceStyleLabel(2),
            terrain::terrainSurfaceStyleLabel(3)
        };
        changed |= ImGui::Combo("Surface Style", &surfaceStyle, surfaceStyles, 4);
        edited.surfaceStyle = static_cast<terrain::TerrainSurfaceStyle>(surfaceStyle);

        int materialSet = static_cast<int>(edited.materialSetIndex);
        const char* materialSets[] = {
            "Set 0 (default)", "Set 1", "Set 2", "Set 3"
        };
        if (ImGui::Combo("Material Set", &materialSet, materialSets, 4))
        {
            std::string materialError;
            Scene* scene = state.services.scene;
            if (scene && scene->ensureTerrainMaterialSet(
                    static_cast<uint32_t>(materialSet), materialError))
            {
                edited.materialSetIndex = static_cast<uint32_t>(materialSet);
                changed = true;
            }
            else
            {
                state.pushLog(LogEntry::Level::Error,
                              "[Editor] terrain material set failed: " + materialError);
            }
        }
        ImGui::TreePop();
    }

    ImGui::TextDisabled("Near view: raise Resolution X/Z to 193-1025.");

    // Parameter edits are undoable but do not rebuild the mesh. The command
    // stack's merge window collapses a drag into one logical undo step.
    if (changed && edited != oldConfig)
    {
        state.commands.execute(std::make_unique<SetTerrainConfigCommand>(
            registry, entity, oldConfig, edited));
        state.markDirty();
    }

    if (ImGui::Button("Generate"))
        generateTerrain(state, entity);
    ImGui::SameLine();
    if (ImGui::Button("Reset"))
    {
        const terrain::TerrainConfig defaults;
        if (terrainComp->config != defaults)
        {
            state.commands.execute(std::make_unique<SetTerrainConfigCommand>(
                registry, entity, terrainComp->config, defaults));
            state.markDirty();
        }
    }

    if (terrainComp->generating)
    {
        ImGui::TextColored(ImVec4(0.65f, 0.85f, 1.0f, 1.0f),
                           "Generating on JobSystem... press Generate to replace.");
    }
    else if (!terrainComp->config.geometryEquals(terrainComp->generatedConfig))
    {
        ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f),
                           "Parameters changed, press Generate.");
    }

    if (!terrainComp->lastError.empty())
    {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.3f, 1.0f), "Error: %s",
                           terrainComp->lastError.c_str());
    }

    if (terrainComp->generated)
    {
        ImGui::TextColored(ImVec4(0.55f, 0.9f, 0.55f, 1.0f),
                           "Ready | generated in %.2f ms | revision %llu",
                           terrainComp->lastGenerationMs,
                           static_cast<unsigned long long>(terrainComp->revision));
        ImGui::Text("Chunks: %ux%u | LODs: %u",
                    terrainComp->config.chunkGridX, terrainComp->config.chunkGridZ,
                    terrainComp->config.lodLevelCount);
        ImGui::Text("Vertices (%s): %u | Indices: %u",
                    terrainComp->config.skirtsEnabled ? "all LODs + skirts" : "all LODs, stitched",
                    terrainComp->vertexCount, terrainComp->indexCount);
    }
    else
    {
        ImGui::TextDisabled("Not generated yet.");
    }

    drawTerrainBrushControls(state);
    drawVoxelBrushControls(state);
}

void InspectorPanel::drawStreamingTerrain(EditorState& state, entt::entity entity)
{
    entt::registry& registry = *state.services.registry;
    const auto* streaming = registry.try_get<TerrainStreamingComponent>(entity);
    if (!streaming)
        return;

    if (!ImGui::CollapsingHeader("Streamed Terrain", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    ImGui::TextDisabled("Runtime chunks are hidden from Hierarchy.");
    ImGui::Text("Load radius: %d | Unload padding: %d",
                streaming->loadRadius, streaming->unloadPadding);
    ImGui::Text("Max loads/frame: %u", streaming->maxLoadsPerFrame);
    if (state.services.scene)
    {
        ImGui::Text("Mapped chunks: %zu | GPU height in flight: %u",
                    state.services.scene->getStreamingTerrainChunkCount(),
                    state.services.scene->getInFlightTerrainGpuRequests());
        ImGui::Text("Streaming update: %.3f ms (max %.3f ms)",
                    state.services.scene->getLastStreamingUpdateMs(),
                    state.services.scene->getMaxStreamingUpdateMs());
    }
    ImGui::TextDisabled("Delete removes the whole streamed world and is undoable.");
    drawTerrainBrushControls(state);
}

void InspectorPanel::generateTerrain(EditorState& state, entt::entity entity)
{
    entt::registry& registry = *state.services.registry;
    Scene& scene = *state.services.scene;
    auto* terrain = registry.try_get<TerrainComponent>(entity);
    auto* oldMesh = registry.try_get<MeshComponent>(entity);
    auto* oldBounds = registry.try_get<BoundsComponent>(entity);
    auto* oldTag = registry.try_get<RenderTagComponent>(entity);
    if (!terrain || !oldMesh || !oldBounds || !oldTag)
    {
        state.pushLog(LogEntry::Level::Error,
                      "[Editor] terrain is missing Mesh/Bounds/RenderTag components");
        return;
    }

    // Snapshots must survive until the worker finishes: the old mesh is still
    // bound by the current TerrainComponent while CPU generation runs.
    const TerrainComponent oldTerrain = *terrain;
    const MeshComponent oldMeshSnapshot = *oldMesh;
    const BoundsComponent oldBoundsSnapshot = *oldBounds;
    const RenderTagComponent oldTagSnapshot = *oldTag;

    EditorState* statePtr = &state;
    const bool submitted = scene.requestRegenerateTerrain(
        entity,
        [statePtr, entity, oldTerrain, oldMeshSnapshot,
         oldBoundsSnapshot, oldTagSnapshot](bool success, const std::string& errorMessage)
        {
            entt::registry& registry = *statePtr->services.registry;
            if (!registry.valid(entity))
                return;

            if (!success)
            {
                statePtr->pushLog(LogEntry::Level::Error,
                                  "[Editor] terrain generate failed: " + errorMessage);
                return;
            }

            auto* newTerrain = registry.try_get<TerrainComponent>(entity);
            auto* newMesh = registry.try_get<MeshComponent>(entity);
            auto* newBounds = registry.try_get<BoundsComponent>(entity);
            auto* newTag = registry.try_get<RenderTagComponent>(entity);
            if (!newTerrain || !newMesh || !newBounds || !newTag)
            {
                statePtr->pushLog(LogEntry::Level::Error,
                                  "[Editor] async terrain completed without expected components");
                return;
            }

            statePtr->commands.execute(std::make_unique<RegenerateTerrainCommand>(
                registry, *statePtr->services.scene, entity,
                oldTerrain, *newTerrain,
                oldMeshSnapshot, *newMesh,
                oldBoundsSnapshot, *newBounds,
                oldTagSnapshot, *newTag));
            statePtr->markDirty();

            char buffer[256];
            std::snprintf(buffer, sizeof(buffer),
                          "[Editor] terrain generated async | %ux%u, vertices=%u, indices=%u, %.2f ms",
                          newTerrain->config.resolutionX, newTerrain->config.resolutionZ,
                          newTerrain->vertexCount, newTerrain->indexCount,
                          newTerrain->lastGenerationMs);
            statePtr->pushLog(LogEntry::Level::Info, buffer);
        });

    if (!submitted)
    {
        const std::string error = terrain->lastError.empty()
            ? "could not submit terrain generation job"
            : terrain->lastError;
        state.pushLog(LogEntry::Level::Error, "[Editor] terrain generate failed: " + error);
        return;
    }

    state.pushLog(LogEntry::Level::Info,
                  "[Editor] terrain generation submitted to JobSystem");
}

void InspectorPanel::drawMesh(EditorState& state, entt::entity entity)
{
    entt::registry& registry = *state.services.registry;
    const auto* mesh = registry.try_get<MeshComponent>(entity);
    if (!ImGui::CollapsingHeader("Mesh"))
        return;

    if (mesh && mesh->model)
    {
        ImGui::Text("Path: %s", mesh->model->getSourcePath().c_str());
        ImGui::Text("Vertices: %u", mesh->model->getVertexCount());
        ImGui::Text("Indices : %u", mesh->model->getIndexCount());
        ImGui::Text("SubMeshes: %d", static_cast<int>(mesh->model->getSubMeshes().size()));
    }
    else
    {
        ImGui::TextDisabled("(no mesh)");
    }
}

void InspectorPanel::drawMaterial(EditorState& state, entt::entity entity)
{
    entt::registry& registry = *state.services.registry;
    auto* materialComp = registry.try_get<MaterialComponent>(entity);
    if (!materialComp || !materialComp->material)
        return;

    // E6：材质默认展开 —— 「做出效果」十次有八次是从这里开始的。
    if (!ImGui::CollapsingHeader("Material", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    // B10（决策 186）：有实例时显示实例的因子，否则显示共享材质。
    Material& m = materialComp->effectiveMaterial();

    ImGui::Text("Name: %s", m.name.c_str());
    ImGui::Text("Slot: %u", materialComp->materialSetIndex);

    // E3：材质参数走命令栈。
    //
    // 先拍快照，拖动的是局部副本；只有真的变了才提交一条 SetMaterialCommand。
    // CommandStack 的合并窗口（按实体）会把拖滑杆期间的多帧命令压成一条撤销，
    // 所以既不会污染历史，也不会每帧写盘。
    MaterialSnapshot before;
    before.baseColor = m.baseColorFactor;
    before.metallic = m.metallicFactor;
    before.roughness = m.roughnessFactor;
    before.alphaCutoff = m.alphaCutoff;
    before.alphaMode = static_cast<int>(m.alphaMode);

    MaterialSnapshot after = before;
    ImGui::ColorEdit4("Base Color", glm::value_ptr(after.baseColor));
    ImGui::SliderFloat("Metallic", &after.metallic, 0.0f, 1.0f);
    ImGui::SliderFloat("Roughness", &after.roughness, 0.0f, 1.0f);

    const char* alphaModes[] = { "Opaque", "Mask", "Blend" };
    int alphaModeIndex = after.alphaMode;
    if (ImGui::Combo("Alpha Mode", &alphaModeIndex, alphaModes, 3))
        after.alphaMode = alphaModeIndex;
    if (after.alphaMode == static_cast<int>(AlphaMode::MASK_MODE))
        ImGui::SliderFloat("Alpha Cutoff", &after.alphaCutoff, 0.0f, 1.0f);

    const bool colorChanged = !glm::all(glm::equal(after.baseColor, before.baseColor));
    if (colorChanged || after.metallic != before.metallic ||
        after.roughness != before.roughness || after.alphaCutoff != before.alphaCutoff ||
        after.alphaMode != before.alphaMode)
    {
        state.commands.execute(std::make_unique<SetMaterialCommand>(
            registry, entity, before, after, state.services.scene));
        state.markDirty();
    }

    // E6：贴图可以换 —— 之前只显示路径，等于告诉用户"这里有什么"却不让改。
    // 颜色贴图走 sRGB，法线/金属粗糙度/AO 是数据贴图，必须保持 UNORM。
    ImGui::SeparatorText("贴图");
    drawTextureRow(state, entity, m, "Albedo", SetMaterialTextureCommand::Slot::Albedo, true);
    drawTextureRow(state, entity, m, "Normal", SetMaterialTextureCommand::Slot::Normal, false);
    drawTextureRow(state, entity, m, "MetalRough",
                   SetMaterialTextureCommand::Slot::MetallicRoughness, false);
    drawTextureRow(state, entity, m, "Emissive", SetMaterialTextureCommand::Slot::Emissive, true);
    drawTextureRow(state, entity, m, "AO", SetMaterialTextureCommand::Slot::Ao, false);
}

void InspectorPanel::drawTextureRow(EditorState& state, entt::entity entity, Material& material,
                                    const char* label, SetMaterialTextureCommand::Slot slot,
                                    bool srgb)
{
    ImGui::PushID(label);

    const std::shared_ptr<Texture>& current = SetMaterialTextureCommand::slotTexture(material, slot);
    const std::string currentName = current ? std::filesystem::path(current->getPath()).filename().string()
                                            : std::string("(none)");

    ImGui::TextUnformatted(label);
    ImGui::SameLine(92.0f);
    if (current)
        ImGui::TextDisabled("%s", currentName.c_str());
    else
        ImGui::TextDisabled("(none)");

    ImGui::SameLine();
    const bool pickClicked = ImGui::SmallButton("选择…");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("从 Resources/Texture 里选一张%s；当前：%s", srgb ? "颜色贴图" : "数据贴图", current ? current->getPath().c_str() : "未设置");

    if (pickClicked)
    {
        if (!texturesScanned)
        {
            textures.refresh();
            texturesScanned = true;
        }
        ImGui::OpenPopup("##texture_picker");
    }

    bool clearRequested = false;
    std::string chosenPath;
    if (ImGui::BeginPopup("##texture_picker"))
    {
        ImGui::TextDisabled("%s · %zu 张", textures.scannedRoot().c_str(), textures.entries().size());
        ImGui::SetNextItemWidth(320.0f);
        ImGui::InputTextWithHint("##tex_filter", "过滤…", textureFilter, IM_ARRAYSIZE(textureFilter));
        if (ImGui::Button("重新扫描"))
            textures.refresh();
        ImGui::SameLine();
        if (ImGui::Button("清除"))
            clearRequested = true;

        ImGui::BeginChild("##tex_list", ImVec2(360.0f, 260.0f));
        std::string filter = textureFilter;
        std::transform(filter.begin(), filter.end(), filter.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (const TextureEntry& entry : textures.entries())
        {
            if (!filter.empty())
            {
                std::string name = entry.displayName;
                std::transform(name.begin(), name.end(), name.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (name.find(filter) == std::string::npos)
                    continue;
            }
            if (ImGui::Selectable(entry.displayName.c_str()))
                chosenPath = entry.absolutePath;
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }

    if (clearRequested || !chosenPath.empty())
    {
        std::shared_ptr<Texture> next;
        if (!chosenPath.empty())
        {
            if (state.services.scene == nullptr)
            {
                state.notify(LogEntry::Level::Error, "无法加载贴图：场景不可用");
            }
            else if ((next = state.services.scene->loadMaterialTexture(chosenPath, srgb)) == nullptr)
            {
                state.notify(LogEntry::Level::Error, "贴图加载失败：" + chosenPath);
            }
        }

        if (clearRequested || next != nullptr)
        {
            state.commands.execute(std::make_unique<SetMaterialTextureCommand>(
                *state.services.registry, entity, slot, next, state.services.scene));
            state.markDirty();
            if (clearRequested)
                state.notifySuccess(std::string("已清除 ") + label + " 贴图");
            else
                state.notifySuccess(std::string("已更换 ") + label + " 贴图");
        }
    }

    ImGui::PopID();
}

bool InspectorPanel::drawParticleTextureWidget(scene::ComponentRecord& record)
{
    scene::NamedProperty* value = record.find("texture");
    if (value == nullptr)
        return false;

    ImGui::PushID("texture");
    std::string current = value->value.asString();
    std::string currentGeneric = current;
    std::replace(currentGeneric.begin(), currentGeneric.end(), '\\', '/');
    const std::string currentName = currentGeneric.empty()
        ? std::string("(程序化圆形)")
        : std::filesystem::path(currentGeneric).filename().string();

    ImGui::TextUnformatted("粒子贴图");
    ImGui::SameLine(92.0f);
    ImGui::TextDisabled("%s", currentName.c_str());
    if (!currentGeneric.empty() && ImGui::IsItemHovered())
        ImGui::SetTooltip("%s\n空表示程序化圆形；启动时预加载，新增文件需重启", currentGeneric.c_str());

    ImGui::SameLine();
    bool pickClicked = ImGui::SmallButton("选择…");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("从 Resources/Texture/Particles 选择粒子 sprite");
    if (!currentGeneric.empty())
    {
        ImGui::SameLine();
        if (ImGui::SmallButton("清除"))
        {
            value->value = scene::PropertyValue::fromString(std::string());
            ImGui::PopID();
            return true;
        }
    }

    if (pickClicked)
    {
        if (!texturesScanned)
        {
            textures.refresh();
            texturesScanned = true;
        }
        textureFilter[0] = '\0';
        ImGui::OpenPopup("##particle_texture_picker");
    }

    bool changed = false;
    std::string chosen;
    if (ImGui::BeginPopup("##particle_texture_picker"))
    {
        size_t particleCount = 0;
        for (const TextureEntry& entry : textures.entries())
        {
            std::string rel = entry.displayName;
            std::replace(rel.begin(), rel.end(), '\\', '/');
            if (rel.rfind("Particles/", 0) == 0)
                ++particleCount;
        }

        ImGui::TextDisabled("Particles · %zu 张 · %s", particleCount,
                            textures.scannedRoot().c_str());
        ImGui::SetNextItemWidth(320.0f);
        ImGui::InputTextWithHint("##particle_tex_filter", "过滤…", textureFilter,
                                 IM_ARRAYSIZE(textureFilter));
        if (ImGui::Button("重新扫描"))
            textures.refresh();

        ImGui::BeginChild("##particle_tex_list", ImVec2(360.0f, 260.0f));
        std::string filter = textureFilter;
        std::transform(filter.begin(), filter.end(), filter.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

        size_t listed = 0;
        for (const TextureEntry& entry : textures.entries())
        {
            std::string rel = entry.displayName;
            std::replace(rel.begin(), rel.end(), '\\', '/');
            if (rel.rfind("Particles/", 0) != 0)
                continue;
            if (!filter.empty())
            {
                std::string lower = rel;
                std::transform(lower.begin(), lower.end(), lower.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (lower.find(filter) == std::string::npos)
                    continue;
            }
            ++listed;
            const bool selected = rel == currentGeneric;
            if (ImGui::Selectable(rel.c_str(), selected))
                chosen = rel;
        }
        if (listed == 0)
            ImGui::TextDisabled("没有匹配的粒子贴图。");
        ImGui::EndChild();
        ImGui::EndPopup();
    }

    if (!chosen.empty())
    {
        value->value = scene::PropertyValue::fromString(chosen);
        changed = true;
    }

    ImGui::PopID();
    return changed;
}

void InspectorPanel::drawRenderTag(EditorState& state, entt::entity entity)
{
    entt::registry& registry = *state.services.registry;
    auto* tag = registry.try_get<RenderTagComponent>(entity);
    if (!tag)
        return;

    if (!ImGui::CollapsingHeader("Render Tag"))
        return;

    // E3：Render Tag 也走命令栈（它直接决定这一帧怎么画，不是纯元数据）。
    bool skybox = tag->isSkybox;
    bool grid = tag->isGrid;
    ImGui::Checkbox("Skybox", &skybox);
    ImGui::Checkbox("Grid", &grid);
    if (tag->isTerrain)
        ImGui::TextDisabled("Terrain: vertex-color mode (geometry pipeline)");
    if (skybox != tag->isSkybox || grid != tag->isGrid)
    {
        state.commands.execute(std::make_unique<SetRenderTagCommand>(
            registry, entity, tag->isSkybox, tag->isGrid, skybox, grid));
        state.markDirty();
    }

    drawNativeComponentFooter(state, entity, "native.renderTag", "Render Tag");
}

} // namespace editor
