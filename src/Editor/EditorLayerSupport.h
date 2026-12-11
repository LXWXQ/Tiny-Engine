#pragma once

#include "Editor/EditorLayer.h"
#include "Editor/SceneSerializer.h"
#include "Editor/Commands.h"
#include "Audio/AudioService.h"
#include "Scene/RenderInterpolation.h"
#include "Editor/Prefab.h"

#include "Editor/panels/HierarchyPanel.h"
#include "Editor/panels/InspectorPanel.h"
#include "Editor/TextureLibrary.h"
#include "Editor/panels/ConsolePanel.h"
#include "Editor/panels/ViewportPanel.h"
#include "Editor/panels/AssetBrowserPanel.h"
#include "Editor/panels/HistoryPanel.h"
#include "Editor/panels/RenderSettingsPanel.h"
#include "Editor/panels/CliReferencePanel.h"
#include "Editor/EditorSceneQuery.h"

#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Core/Material.h"

#include <imgui.h>
#include <imgui_internal.h>
#include "AssetPaths.h"
#include <iostream>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

#include <imgui.h>
#include <string>
#include <vector>

namespace editor::detail
{

// 前者由流送系统回收，后者是整块高度场的宿主。
inline bool isBatchExcluded(entt::registry& registry, entt::entity entity)
{
    return registry.any_of<TerrainChunkComponent>(entity) ||
           registry.any_of<TerrainStreamingComponent>(entity) ||
           registry.any_of<VoxelChunkComponent>(entity);
}

// 只保留"父节点没有被同时选中"的根，否则同一棵子树会被删两次。
inline std::vector<entt::entity> selectionRoots(EditorState& state)
{
    entt::registry& registry = *state.services.registry;
    const std::vector<entt::entity> selected = state.selection.entityIds();
    std::vector<entt::entity> roots;
    for (entt::entity entity : selected)
    {
        if (!registry.valid(entity) || isBatchExcluded(registry, entity))
            continue;

        bool coveredByAncestor = false;
        const auto* hierarchy = registry.try_get<HierarchyComponent>(entity);
        while (hierarchy != nullptr && hierarchy->parent != entt::null)
        {
            const entt::entity parent = hierarchy->parent;
            if (std::find(selected.begin(), selected.end(), parent) != selected.end())
            {
                coveredByAncestor = true;
                break;
            }
            hierarchy = registry.try_get<HierarchyComponent>(parent);
        }
        if (!coveredByAncestor)
            roots.push_back(entity);
    }
    return roots;
}

inline void deleteSelection(EditorState& state)
{
    const std::vector<entt::entity> roots = selectionRoots(state);
    if (roots.empty())
        return;

    const entt::entity cameraEntity = state.services.scene->getCameraEntity();
    std::vector<std::unique_ptr<Command>> children;
    for (entt::entity entity : roots)
    {
        if (entity == cameraEntity)
            continue;
        children.push_back(std::make_unique<DeleteEntityCommand>(
            *state.services.registry, entity, state.services.scene));
    }
    if (children.empty())
        return;

    state.selection.clear();
    const size_t count = children.size();
    state.commands.execute(std::make_unique<CompositeCommand>("Delete Entities", std::move(children)));
    state.markDirty();
    state.notifySuccess("已删除 " + std::to_string(count) + " 个对象（Ctrl+Z 可撤销）");
}

inline void duplicateSelection(EditorState& state)
{
    const std::vector<entt::entity> roots = selectionRoots(state);
    if (roots.empty())
        return;

    std::vector<std::unique_ptr<Command>> children;
    std::vector<DuplicateEntityCommand*> raw;
    for (entt::entity entity : roots)
    {
        if (!DuplicateEntityCommand::canDuplicate(*state.services.registry, entity))
            continue;
        children.push_back(std::make_unique<DuplicateEntityCommand>(
            *state.services.registry, state.services.scene, entity));
        raw.push_back(static_cast<DuplicateEntityCommand*>(children.back().get()));
    }
    if (children.empty())
        return;

    const bool single = children.size() == 1;
    if (single)
    {
        DuplicateEntityCommand* command = raw.front();
        state.commands.execute(std::move(children.front()));
        state.selection.select(command->duplicatedRoot());
    }
    else
    {
        state.commands.execute(std::make_unique<CompositeCommand>("Duplicate Entities", std::move(children)));
        state.selection.clear();
        for (DuplicateEntityCommand* command : raw)
        {
            if (command->duplicatedRoot() != entt::null)
                state.selection.add(command->duplicatedRoot());
        }
    }
    state.markDirty();
}

// F：把相机沿当前视线退到"选中集包围球刚好占满视野"的位置，方向不变。
inline void focusSelection(EditorState& state)
{
    entt::registry& registry = *state.services.registry;
    const std::vector<entt::entity> selected = state.selection.entityIds();

    bool hasBounds = false;
    glm::vec3 boundsMin{ 0.0f };
    glm::vec3 boundsMax{ 0.0f };
    for (entt::entity entity : selected)
    {
        if (!registry.valid(entity))
            continue;
        if (const auto* bounds = registry.try_get<WorldBoundsComponent>(entity);
            bounds != nullptr && bounds->world.valid)
        {
            boundsMin = hasBounds ? glm::min(boundsMin, bounds->world.min) : bounds->world.min;
            boundsMax = hasBounds ? glm::max(boundsMax, bounds->world.max) : bounds->world.max;
            hasBounds = true;
        }
        else if (const auto* world = registry.try_get<WorldTransformComponent>(entity))
        {
            const glm::vec3 point = world->worldPosition;
            boundsMin = hasBounds ? glm::min(boundsMin, point) : point;
            boundsMax = hasBounds ? glm::max(boundsMax, point) : point;
            hasBounds = true;
        }
    }
    if (!hasBounds)
        return;

    const glm::vec3 center = (boundsMin + boundsMax) * 0.5f;
    const float radius = glm::max(glm::length(boundsMax - boundsMin) * 0.5f, 1.0f);
    const float distance = radius * 3.0f + 2.0f;

    TransformComponent& camera = state.services.scene->getCameraTransform();
    const glm::vec3 euler = camera.getEuler();
    const float cosPitch = std::cos(euler.x);
    const glm::vec3 forward{ std::sin(euler.y) * cosPitch, -std::sin(euler.x), std::cos(euler.y) * cosPitch };

    camera.setTranslation(center - forward * distance);
    state.transformRefreshPending = true;
    state.pushLog(LogEntry::Level::Info, "[Editor] focused selection | radius=" + std::to_string(radius));
}

// Ctrl+A：只选"有名字、不是流送 chunk"的实体，避免把地形块全部选中。
inline void selectAllEntities(EditorState& state)
{
    entt::registry& registry = *state.services.registry;
    const entt::entity cameraEntity = state.services.scene->getCameraEntity();
    state.selection.clear();
    for (auto [entity, name] : registry.view<NameComponent>().each())
    {
        (void)name;
        if (entity == cameraEntity || isBatchExcluded(registry, entity))
            continue;
        state.selection.add(entity);
    }
    state.pushLog(LogEntry::Level::Info,
                  "[Editor] selected " + std::to_string(state.selection.size()) + " entities");
}

// E4-c / UX-13：快捷键只有这一张表 —— 速查表按它排版，handleShortcuts 也按它分发，
// 键位文本由 key + 修饰键现算（shortcutKeys），不再另写一份字符串，避免两份代码漂移。
enum class ShortcutAction
{
    NewScene,
    OpenScene,
    SaveScene,
    Undo,
    Redo,
    SelectAll,
    Duplicate,
    DeleteSelection,
    FocusSelection,
    ModeTranslate,
    ModeRotate,
    ModeScale,
    Play,
    PauseResume,
    Stop,
    ToggleShortcutSheet,
    CloseShortcutSheet,
    FocusConsoleSearch,
    ToggleMode,
    OpenCommandPalette,
};

struct ShortcutEntry
{
    const char* group;
    ImGuiKey key;
    bool ctrl;
    bool shift;
    ShortcutAction action;
    const char* actionText;
};

inline const ShortcutEntry kShortcutEntries[] =
{
    { "文档", ImGuiKey_N, true, false, ShortcutAction::NewScene, "新建场景（有未保存修改时先确认）" },
    { "文档", ImGuiKey_O, true, false, ShortcutAction::OpenScene, "打开场景" },
    { "文档", ImGuiKey_S, true, false, ShortcutAction::SaveScene, "保存" },
    { "文档", ImGuiKey_Z, true, false, ShortcutAction::Undo, "撤销" },
    { "文档", ImGuiKey_Z, true, true, ShortcutAction::Redo, "重做（同 Ctrl+Y）" },
    { "文档", ImGuiKey_Y, true, false, ShortcutAction::Redo, "重做" },
    { "选择", ImGuiKey_A, true, false, ShortcutAction::SelectAll, "全选（跳过地形 chunk 与相机）" },
    { "选择", ImGuiKey_D, true, false, ShortcutAction::Duplicate, "复制选中（含子树）" },
    { "选择", ImGuiKey_Delete, false, false, ShortcutAction::DeleteSelection, "删除选中" },
    { "选择", ImGuiKey_F, false, false, ShortcutAction::FocusSelection, "把相机聚焦到选中" },
    { "变换", ImGuiKey_W, false, false, ShortcutAction::ModeTranslate, "移动手柄（多选时整组一起变）" },
    { "变换", ImGuiKey_E, false, false, ShortcutAction::ModeRotate, "旋转手柄" },
    { "变换", ImGuiKey_R, false, false, ShortcutAction::ModeScale, "缩放手柄" },
    { "播放", ImGuiKey_F5, false, false, ShortcutAction::Play, "开始播放" },
    { "播放", ImGuiKey_F6, false, false, ShortcutAction::PauseResume, "暂停 / 继续" },
    { "播放", ImGuiKey_F7, false, false, ShortcutAction::Stop, "停止并恢复快照" },
    { "视图", ImGuiKey_Slash, false, true, ShortcutAction::ToggleShortcutSheet, "打开 / 关闭本速查表（Shift+/ 就是 ?）" },
    { "视图", ImGuiKey_Escape, false, false, ShortcutAction::CloseShortcutSheet, "关闭速查表" },
    { "视图", ImGuiKey_F, true, false, ShortcutAction::FocusConsoleSearch, "跳到 Console 的日志搜索框" },
    { "模式", ImGuiKey_F8, false, false, ShortcutAction::ToggleMode, "编辑 / 运行模式切换（运行模式：左键挖、右键放）" },
    { "视图", ImGuiKey_K, true, false, ShortcutAction::OpenCommandPalette, "命令面板（Ctrl+K，输入框里也响应）" },
};

constexpr size_t kShortcutEntryCount = sizeof(kShortcutEntries) / sizeof(kShortcutEntries[0]);

// 帮助 → 示例：菜单项与加载分支共用这张表，增删示例时不会两边各改一半。
struct ExampleEntry
{
    const char* id;
    const char* label;
    bool separatorBefore;
};

inline const ExampleEntry kEditorExamples[] =
{
    { "voxel-glass", "体素玻璃（V-01）", false },
    { "voxel-world", "体素世界（3×3 chunk）", false },
    { "terrain", "程序化地形 257×257", true },
    { "streaming", "流送地形（围绕相机加载）", false },
};

inline bool isKnownExampleId(const std::string& id)
{
    for (const ExampleEntry& example : kEditorExamples)
    {
        if (id == example.id)
            return true;
    }
    return false;
}

// 显示用键位文本：唯一来源是 key + 修饰键，速查表与自检都调它。
inline std::string shortcutKeys(const ShortcutEntry& entry)
{
    std::string text;
    if (entry.ctrl)
        text += "Ctrl+";
    if (entry.shift)
        text += "Shift+";
    const char* keyName = ImGui::GetKeyName(entry.key);
    text += (keyName != nullptr) ? keyName : "?";
    return text;
}

// E5：工具栏与状态栏的固定高度。面板默认矩形、视口矩形都要减掉它们，
// 所以必须是常量 —— 让它们按内容自适应的话，视口会跟着文字宽度抖动。
// UX-08：地形创建的两阶段请求。返回 true 表示"这一帧该真正执行了"。
// 第 1 次调用只把 waitFrames 抬到 1（这一帧用于把"生成中"画出来并 present），
// 第 2 次调用才返回 true 并清空状态。抽成自由函数是为了自检能直接驱动它。
inline bool advanceTerrainCreateRequest(bool& pending, int& waitFrames)
{
    if (!pending)
        return false;
    if (waitFrames < 1)
    {
        ++waitFrames;
        return false;
    }
    pending = false;
    waitFrames = 0;
    return true;
}

constexpr float kToolbarHeight = 34.0f;
constexpr float kStatusBarHeight = 26.0f;

// UX-19：布局常量要跟着字体一起放大。字体是按 content scale 加载的，
// 反过来用字号倒推缩放因子，就不用把 uiScale 从 ImGuiSystem 一路传进来。
// 100% 缩放的机器上恒为 1.0，布局与旧版本逐像素一致。
inline float uiScaleFactor()
{
    const float size = ImGui::GetFontSize();
    return size > 16.0f ? size / 16.0f : 1.0f;
}

inline float toolbarHeight() { return kToolbarHeight * uiScaleFactor(); }
inline float statusBarHeight() { return kStatusBarHeight * uiScaleFactor(); }

inline const ImGuiWindowFlags kBarFlags =
    ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
    ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNav;

// 一枚"当前生效"按钮：生效时用按下配色，鼠标停上去给说明。
// 用法上它自己吃掉一个 SameLine，所以调用后可以直接画下一个。
inline bool barToggle(const char* label, bool active, const char* tooltip)
{
    if (active)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    }
    const bool pressed = ImGui::Button(label);
    if (active)
        ImGui::PopStyleColor(2);
    if (tooltip != nullptr && ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tooltip);
    ImGui::SameLine();
    return pressed;
}

// UX-15：状态栏里的数量用 k/M 缩写（270.5k、2.7M），精确值放 tooltip。
inline void formatCount(char* out, size_t size, unsigned int value)
{
    if (value >= 1000000u)
        std::snprintf(out, size, "%.1fM", static_cast<double>(value) / 1000000.0);
    else if (value >= 10000u)
        std::snprintf(out, size, "%.1fk", static_cast<double>(value) / 1000.0);
    else
        std::snprintf(out, size, "%u", value);
}

inline const char* gizmoModeLabel(GizmoMode mode)
{
    return (mode == GizmoMode::Translate) ? "移动"
         : (mode == GizmoMode::Rotate) ? "旋转" : "缩放";
}

} // namespace editor::detail
