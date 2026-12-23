#include "Editor/EditorLayer.h"
#include "Editor/SceneTemplates.h"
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
#include "Editor/panels/StatsPanel.h"
#include "Editor/panels/CliReferencePanel.h"
#include "Editor/panels/PresetPanel.h"
#include "Editor/panels/LightingPanel.h"
#include "Editor/panels/MaterialPanel.h"
#include "Editor/panels/ParticlePanel.h"
#include "Editor/panels/ProbePanel.h"
#include "Editor/panels/CommandPalettePanel.h"
#include "Render/EffectRegistry.h"
#include "Editor/EditorSceneQuery.h"

#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Core/Material.h"

#include <imgui.h>
#include <imgui_internal.h>
#include "AssetPaths.h"
#include "Core/AssetPath.h"
#include <iostream>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>
#include "Editor/EditorLayerSupport.h"
#include "Core/FrameTiming.h"

namespace editor
{
using namespace detail;

EditorLayer::EditorLayer() = default;
EditorLayer::~EditorLayer() = default;

void EditorLayer::initialize(const EngineServices& services, const std::string& defaultScenePath, bool preferDefaultScene)
{
    state.services = services;
    state.documentPath.clear();
    state.playState = PlayState::Editing;
    state.documentDirty = false;
    // 视口左上角的模式徽标通过这个回调切换，确保仍走 setEditorMode() 的
    // 相机/角色接管与通知逻辑，而不是面板直接改 mode。
    state.toggleEditorMode = [this]()
    {
        setEditorMode(state.isRuntime() ? EditorState::EditorMode::Edit
                                        : EditorState::EditorMode::Runtime);
    };

    // E4-b：本机偏好。读不到就当首次运行，用默认值，不阻塞启动。
    preferencesPath = TINY_EDITOR_CONFIG_PATH;
    {
        std::string preferencesError;
        if (preferences.load(preferencesPath, preferencesError))
            state.pushLog(LogEntry::Level::Info, "[Editor] preferences: " + preferencesPath);
        else
            state.pushLog(LogEntry::Level::Info, "[Editor] preferences default (" + preferencesError + ")");
    }

    createDefaultPanels();

    for (auto& panel : panels)
        panel->onAttach(state);

    // 必须等面板建好之后再套：applyPreferences() 按名字找面板，先套等于没有面板可套。
    applyPreferences();
    rebuildCommandPalette();

    // 恢复上次退出时的场景；没有记录或文件缺失时回退到默认场景。
    restoreInitialScene(defaultScenePath, preferDefaultScene);

    state.pushLog(LogEntry::Level::Info, "[Editor] initialized");
    if (!defaultScenePath.empty())
        state.pushLog(LogEntry::Level::Info, "[Editor] scene: " + defaultScenePath);

    initialized = true;
    active = true;
}

void EditorLayer::createDefaultPanels()
{
    // 加新面板只需要在这里 +1 行，然后在 drawPanels()/View 菜单里按名字引用。
    registerPanel<ViewportPanel>();
    registerPanel<HierarchyPanel>();
    registerPanel<AssetBrowserPanel>();
    registerPanel<InspectorPanel>();
    registerPanel<ConsolePanel>();
    // E4-d：撤销历史。放在右栏下半部分，和 Inspector 一起构成"属性 + 历史"。
    registerPanel<HistoryPanel>();
    // E5-b：渲染设置。浮动工具窗（不参与固定布局），默认可见。
    registerPanel<RenderSettingsPanel>();
    // 帮助 -> 命令行选项：查阅型浮动窗，默认隐藏（构造里把 visible 置 false）。
    registerPanel<CliReferencePanel>();    registerPanel<PresetPanel>();
    registerPanel<StatsPanel>();
    // M1-B2 / M1-B9：光照与材质面板。默认隐藏（View 菜单里打开），
    // 避免和 Inspector 抢默认布局。
    registerPanel<LightingPanel>();
    registerPanel<MaterialPanel>();
    // B15：粒子曲线面板。默认隐藏（构造里 visible=false），从「视图」菜单打开。
    registerPanel<ParticlePanel>();
    registerPanel<ProbePanel>();
    // B24：命令面板。默认隐藏（构造里 visible=false），Ctrl+K 或「视图」菜单打开。
    commandPalette = registerPanel<CommandPalettePanel>();
    commandPalette->onExecuted = [this]() { preferencesDirty = true; };

}

EditorPanel* EditorLayer::findPanel(const char* panelName) const
{
    const auto it = panelsByName.find(panelName);
    return it == panelsByName.end() ? nullptr : it->second;
}


void EditorLayer::beginFrame(float dt, bool viewportHovered)
{
    if (!initialized || !active)
        return;
    // F2：快速重命名当前场景（不抢占输入框的键盘）。
    if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F2, false) &&
        state.documentWritable() && !state.documentPath.empty())
    {
        requestRenameScene();
    }

    lastFrameDelta = dt;
    state.viewportHovered = viewportHovered;

    // M1-C1b：播放/暂停与运行模式由编辑器按固定 tick 驱动模拟，编辑态仍走
    // Scene::update 的可变 dt 路径（回归用例全在编辑态，行为不变）。
    if (state.services.scene != nullptr)
    {
        const bool drivenByEditor = state.playState != PlayState::Editing || state.isRuntime();
        state.services.scene->setSimulationDrivenExternally(drivenByEditor);
        if (!drivenByEditor)
            simulationClock.reset();
    }

    // 用它来门控快捷键，避免"在 InputText 里打字触发 Delete 删除实体"这种事故。
    ImGuiIO& io = ImGui::GetIO();
    state.wantsKeyboard = io.WantTextInput;

    updateWindowTitle();

    // F3：场景里可能已经有体素世界（例如 --voxel-world 启动或打开存档），
    // 笔刷要认它 —— 首次见到就记住，之后由「创建 -> 体素世界」更新。
    // 体素世界会随「停止播放 / 打开场景」被重建，旧实体句柄随即失效，
    // 所以这里同时检查 null 与 valid，否则笔刷会一直指向一个已销毁的实体。
    // A1: 选择跨帧持有句柄，实体被销毁/槽位复用后立刻剪掉，Inspector 不会改到别人身上。
    if (state.services.registry != nullptr)
        state.selection.pruneDestroyed(*state.services.registry);

    if (state.services.registry != nullptr &&
        (state.voxelWorld.isNull() || !state.services.registry->valid(state.voxelWorld.entity())))
    {
        auto view = state.services.registry->view<VoxelWorldComponent>();
        state.voxelWorld = view.empty() ? scene::EntityHandle{} : scene::EntityHandle(*view.begin());
    }

    if (advanceTerrainCreateRequest(state.terrainCreatePending, state.terrainCreateWaitFrames))
        createTerrainFromUi();

    // tech-debt #19：异步地形构建的收尾播报（每帧最多看一次）。
    if (!state.pendingTerrainBuild.isNull() && state.services.registry != nullptr)
    {
        const entt::entity building = state.pendingTerrainBuild.entity();
        const auto* terrain = state.services.registry->try_get<TerrainComponent>(building);
        if (terrain == nullptr)
        {
            state.pendingTerrainBuild.clear();
        }
        else if (!terrain->generating)
        {
            std::string error = terrain->lastError;
            char buffer[256];
            if (terrain->generated)
            {
                std::snprintf(buffer, sizeof(buffer),
                              "地形生成完成 | %ux%u, vertices=%u, indices=%u, %.2f ms",
                              terrain->generatedConfig.resolutionX,
                              terrain->generatedConfig.resolutionZ,
                              terrain->vertexCount, terrain->indexCount,
                              terrain->lastGenerationMs);
                state.notifySuccess(buffer);
            }
            else
            {
                state.notify(LogEntry::Level::Error,
                             "地形生成失败：" + (error.empty() ? std::string("未知原因") : error));
            }
            state.pendingTerrainBuild.clear();
        }
    }

    handleShortcuts();
    updatePlayState(dt);
    updateRuntimeMode(dt);
}


void EditorLayer::handleShortcuts()
{
    ImGuiIO& io = ImGui::GetIO();

    // B24：Ctrl+K 打开命令面板。放在 WantTextInput 之前 —— 正在输入时也该能用它跳走。
    if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_K, false) &&
        commandPalette != nullptr)
    {
        rebuildCommandPalette();
        commandPalette->visible = true;
        commandPalette->requestOpen();
        return;
    }

    if (io.WantTextInput)
        return;      // 正在输入文字，快捷键全部让路

    const bool ctrl = io.KeyCtrl;
    const bool shift = io.KeyShift;

    // UX-13：按表分发。修饰键必须精确匹配，所以 Ctrl+Z 不会顺带触发 Ctrl+Shift+Z。
    for (const ShortcutEntry& entry : kShortcutEntries)
    {
        if (entry.ctrl != ctrl || entry.shift != shift)
            continue;
        if (!ImGui::IsKeyPressed(entry.key, false))
            continue;

        switch (entry.action)
        {
        case ShortcutAction::NewScene:
            requestDocumentAction(EditorState::PendingDocumentAction::New);
            break;
        case ShortcutAction::OpenScene:
            requestDocumentAction(EditorState::PendingDocumentAction::Open);
            break;
        case ShortcutAction::SaveScene:
            saveScene();
            break;
        case ShortcutAction::Undo:
            if (state.commands.canUndo())
            {
                state.commands.undo();
                state.markDirty();
            }
            break;
        case ShortcutAction::Redo:
            if (state.commands.canRedo())
            {
                state.commands.redo();
                state.markDirty();
            }
            break;
        case ShortcutAction::SelectAll:
            selectAllEntities(state);
            break;
        case ShortcutAction::Duplicate:
            duplicateSelection(state);
            break;
        case ShortcutAction::DeleteSelection:
            // E1：删除整个选中集合（父节点被选中时子节点自动跳过，避免重复删除）。
            deleteSelection(state);
            break;
        case ShortcutAction::FocusSelection:
            focusSelection(state);
            break;
        case ShortcutAction::ModeTranslate:
            state.gizmo.mode = GizmoMode::Translate;
            break;
        case ShortcutAction::ModeRotate:
            state.gizmo.mode = GizmoMode::Rotate;
            break;
        case ShortcutAction::ModeScale:
            state.gizmo.mode = GizmoMode::Scale;
            break;
        case ShortcutAction::Play:
            if (state.playState == PlayState::Editing)
                enterPlay();
            break;
        case ShortcutAction::PauseResume:
            if (state.playState == PlayState::Playing)
                pausePlay();
            else if (state.playState == PlayState::Paused)
                resumePlay();
            break;
        case ShortcutAction::Stop:
            if (state.playState != PlayState::Editing)
                stopPlay();
            break;
        case ShortcutAction::ToggleShortcutSheet:
            showShortcutSheet = !showShortcutSheet;
            break;
        case ShortcutAction::CloseShortcutSheet:
            if (showShortcutSheet)
                showShortcutSheet = false;
            break;
        case ShortcutAction::ToggleMode:
            setEditorMode(state.isRuntime() ? EditorState::EditorMode::Edit
                                             : EditorState::EditorMode::Runtime);
            return;
        case ShortcutAction::OpenCommandPalette:
            // B24：Ctrl+K 的正常入口在 handleShortcuts 的开头（输入框里也要响应），
            // 这里保留一支等价实现，让速查表里这一行不是"文档摆设"。
            if (commandPalette != nullptr)
            {
                rebuildCommandPalette();
                commandPalette->visible = true;
                commandPalette->requestOpen();
            }
            break;
        case ShortcutAction::FocusConsoleSearch:
            if (EditorPanel* console = findPanel("Console"); console != nullptr)
            {
                console->visible = true;
                state.consoleSearchFocusRequest = true;
            }
            break;
        }
        return;      // 一帧只处理一个快捷键，避免多个动作互相踩
    }
}

void EditorLayer::updatePlayState(float dt)
{
    if (state.playState != PlayState::Playing ||
        !state.services.scene || !state.services.registry || dt <= 0.0f)
        return;

    entt::registry& registry = *state.services.registry;
    entt::entity controlled = state.selection.primary();
    if (controlled == entt::null || !registry.valid(controlled) ||
        !registry.try_get<CharacterControllerComponent>(controlled))
    {
        controlled = entt::null;
        for (auto [entity, controller] : registry.view<CharacterControllerComponent>().each())
        {
            (void)controller;
            controlled = entity;
            break;
        }
    }
    if (controlled == entt::null)
        return;

    ImGuiIO& io = ImGui::GetIO();
    glm::vec3 move{ 0.0f };
    if (!io.WantTextInput)
    {
        const float yaw = state.services.scene->getCameraTransform().getEuler().y;
        const glm::vec3 forward{ std::sin(yaw), 0.0f, std::cos(yaw) };
        const glm::vec3 right{ std::cos(yaw), 0.0f, -std::sin(yaw) };

        if (ImGui::IsKeyDown(ImGuiKey_W)) move += forward;
        if (ImGui::IsKeyDown(ImGuiKey_S)) move -= forward;
        if (ImGui::IsKeyDown(ImGuiKey_D)) move += right;
        if (ImGui::IsKeyDown(ImGuiKey_A)) move -= right;
    }

    const bool jump = !io.WantTextInput &&
                      ImGui::IsKeyPressed(ImGuiKey_Space, false);

    // M1-C1b：帧间隔只决定这一帧跑几个 tick，模拟本身恒用 1/60。
    scene::InputCmd cmd;
    cmd.moveWorld = move;
    cmd.jump = jump;

    Scene* scene = state.services.scene;
    simulationClock.advance(dt, cmd,
        [&](const scene::InputCmd& current, float fixedDt)
        {
            CharacterMoveResult result;
            if (scene->updateCharacterController(controlled, current.moveWorld,
                                                 current.jump, fixedDt, result))
            {
                state.transformRefreshPending = true;
            }
            replayRecorder.record(current);
            scene->stepSimulation(fixedDt);
        });

    // C1c：把"距上一个 tick 过去了多少"交给渲染侧。tick 还没跑过时保持 0，
    // 避免首帧把单位矩阵和当前姿态插出一次假动作。
    scene->setRenderInterpolationAlpha(simulationClock.tick() > 0 ? simulationClock.alpha() : 0.0f);
}

void EditorLayer::drawUI()
{
    if (!initialized || !active)
        return;

    // 菜单栏必须用 ImGui 的主视口尺寸铺满顶部。
    // 没有 docking 分支时，这是把菜单栏固定在窗口顶部的标准做法。
    if (ImGui::BeginMainMenuBar())
    {
        drawMenuBar();
        ImGui::EndMainMenuBar();
    }

    // B3：Toast 的倒计时与「最近错误」的年龄都按帧推进，
    // 放在 UI 构建的最前面，保证同一帧里做的动作立刻可见。
    state.tickNotices(ImGui::GetIO().DeltaTime);

    drawToolbar();

    drawPanels();
    // BeginMainMenuBar 在第一帧还没把主视口的 WorkPos 下推（此时 WorkPos.y == 0），
    // 这一帧算出来的面板矩形会整体偏高一个菜单栏高度。所以布局标志要多留一帧：
    // 等工作区稳定之后再落位，否则第一帧的错位置会被 imgui.ini 记住。
    if (ImGui::GetMainViewport()->WorkPos.y > 0.5f)
        layoutNeedsReset = false;

    drawStatusBar();

    // 玩法 HUD：只在运行模式（第三人称探索）里显示。
    if (state.isRuntime())
    {
        if (state.runtimeCombatActive)
            drawCombatHud();
        else
            drawGameplayHud();
    }

    drawToast();
    drawOpenFailurePrompt();

    // Console 已经画出来 = 用户能看到这些错误了；清掉未读与高亮请求，
    // 否则徽标会一直挂着，而高亮会把滚动位置钉死在那一行。
    if (EditorPanel* console = findPanel("Console"); console != nullptr && console->visible)
    {
        if (!state.errorRaisedThisFrame)
            state.markErrorsRead();
        state.focusConsoleRequest = false;
    }

    drawShortcutSheet();
    drawAboutWindow();

    // 未保存确认放在所有面板之后：它要盖在最上层，且本帧的改动要先算进 dirty。
    drawRenameScenePrompt();
    drawCameraBookmarkPrompt();

    // 未保存确认放在所有面板之后：它要盖在最上层，且本帧的改动要先算进 dirty。
    drawUnsavedPrompt();

    // 本帧有面板改过变换 -> 在提交渲染之前把世界变换与包围盒算准。
    // 放在这里而不是各个面板里，是为了"多个面板同帧改动只刷新一次"。
    if (state.transformRefreshPending)
    {
        state.transformRefreshPending = false;
        if (state.services.scene)
            state.services.scene->refreshTransformsAndVisibility();
    }
}

// ---- B6（决策 192）：相机书签 ----

bool EditorLayer::ensureCameraBookmarks()
{
    if (cameraBookmarks)
        return true;

    // 与命令行 --bookmark 共用同一个文件：编辑器里存好的视角，
    // tools/Screenshot.ps1 -Bookmark 能直接回放，反过来也一样。
    cameraBookmarks = std::make_unique<scene::CameraBookmarks>(
        tiny::assetpath::resolve("config://camera-bookmarks.json"));

    std::string error;
    if (!cameraBookmarks->load(error))
    {
        cameraBookmarkError = error;
        return false;
    }
    cameraBookmarkError.clear();
    return true;
}

void EditorLayer::applyCameraBookmark(const scene::CameraBookmark& bookmark)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr)
        return;

    // 书签存绝对坐标（存的时候加回了 worldOrigin），回放时再减掉 —— 浮动原点
    // rebase 之后直接写绝对坐标会让视角整体偏出去。
    const glm::vec3 origin(scene->getWorldOrigin());
    TransformComponent& camera = scene->getCameraTransform();
    camera.setTranslation(bookmark.position - origin);
    camera.setEuler(bookmark.rotation);
    scene->setCameraFovDegrees(bookmark.fovDegrees);

    // 已知小瑕疵：编辑器里瞬移视角没有清 TAA 历史，视口会有一两帧残影。
    // 命令行回放（--bookmark）是精确的 —— Application 那边会置
    // hasPreviousViewProjection = false，按「剪辑」处理。
}

void EditorLayer::saveCameraBookmark(const std::string& name)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr)
    {
        cameraBookmarkError = "没有打开的场景";
        return;
    }
    if (name.empty())
    {
        cameraBookmarkError = "书签名字不能为空";
        return;
    }
    // 读盘失败时不要再往下写：那会把用户手改坏的文件覆盖成空表，书签就全丢了。
    if (!ensureCameraBookmarks())
        return;

    scene::CameraBookmark bookmark;
    bookmark.name = name;
    bookmark.position = scene->getCameraTransform().getTranslation() +
                        glm::vec3(scene->getWorldOrigin());
    bookmark.rotation = scene->getCameraTransform().getEuler();
    bookmark.fovDegrees = scene->getCameraFovDegrees();
    cameraBookmarks->upsert(bookmark);

    std::string error;
    if (!cameraBookmarks->save(error))
    {
        cameraBookmarkError = error;
        return;
    }
    cameraBookmarkError.clear();
}

void EditorLayer::drawCameraBookmarkMenu()
{
    if (!ImGui::BeginMenu("相机书签"))
        return;

    ensureCameraBookmarks();

    if (!cameraBookmarkError.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", cameraBookmarkError.c_str());

    if (cameraBookmarks)
    {
        const std::vector<scene::CameraBookmark>& all = cameraBookmarks->all();
        if (all.empty())
            ImGui::TextDisabled("还没有书签");
        for (const scene::CameraBookmark& bookmark : all)
        {
            if (ImGui::MenuItem(bookmark.name.c_str()))
                applyCameraBookmark(bookmark);
        }
        ImGui::Separator();
    }

    // 名字默认带序号，连按两次不会互相覆盖。
    const int nextIndex = cameraBookmarks ? static_cast<int>(cameraBookmarks->all().size()) + 1 : 1;
    if (ImGui::MenuItem("保存当前视角…", nullptr, false, state.services.scene != nullptr))
    {
        std::snprintf(cameraBookmarkNameBuffer, sizeof(cameraBookmarkNameBuffer), "view-%d", nextIndex);
        cameraBookmarkPromptRequested = true;
    }
    ImGui::EndMenu();
}

void EditorLayer::drawCameraBookmarkPrompt()
{
    constexpr const char* kPopupId = "保存相机书签";

    if (cameraBookmarkPromptRequested)
    {
        ImGui::OpenPopup(kPopupId);
        cameraBookmarkPromptRequested = false;
    }

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(kPopupId, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    ImGui::TextUnformatted("为当前视角起个名字（同名会覆盖）：");
    ImGui::SetNextItemWidth(320.0f);
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    const bool submitted = ImGui::InputText("##bookmark_name", cameraBookmarkNameBuffer,
                                            sizeof(cameraBookmarkNameBuffer),
                                            ImGuiInputTextFlags_EnterReturnsTrue);

    if (!cameraBookmarkError.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", cameraBookmarkError.c_str());

    if (submitted || ImGui::Button("保存", ImVec2(120.0f, 0.0f)))
    {
        saveCameraBookmark(cameraBookmarkNameBuffer);
        if (cameraBookmarkError.empty())
        {
            state.services.pushLog(std::string("[书签] 已保存视角 ") + cameraBookmarkNameBuffer);
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("取消", ImVec2(120.0f, 0.0f)))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void EditorLayer::drawMenuBar()
{
    ImGuiIO& io = ImGui::GetIO();

    if (ImGui::BeginMenu("文件"))
    {
        const bool writable = state.documentWritable();
        if (ImGui::MenuItem("新建场景", "Ctrl+N", false, writable))
            requestDocumentAction(EditorState::PendingDocumentAction::New);
        if (ImGui::BeginMenu("从模板新建", writable))
        {
            for (const editor::SceneTemplateInfo& info : editor::sceneTemplateCatalog())
            {
                if (ImGui::MenuItem(info.label, nullptr, false, writable))
                    newSceneFromTemplate(info.id);
                if (ImGui::IsItemHovered() && info.hint != nullptr)
                    ImGui::SetTooltip("%s", info.hint);
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("打开场景...", "Ctrl+O", false, writable))
            requestDocumentAction(EditorState::PendingDocumentAction::Open);
        if (ImGui::BeginMenu("最近打开", writable && !state.recentScenes.empty()))
        {
            for (const std::string& recent : state.recentScenes)
            {
                const std::string label = std::filesystem::path(recent).filename().string();
                if (ImGui::MenuItem(label.c_str(), nullptr, false, writable))
                    requestOpenScene(recent);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", recent.c_str());
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("保存", "Ctrl+S", false, writable)) saveScene();
        if (ImGui::MenuItem("另存为...", nullptr, false, writable)) saveSceneAs();
        if (ImGui::MenuItem("重命名场景...", "F2", false, writable && !state.documentPath.empty()))
            requestRenameScene();
        if (ImGui::MenuItem("保存选中为预制体...", nullptr, false,
                            writable && state.services.scene != nullptr && !state.selection.empty()))
            savePrefabFromSelection();
        ImGui::Separator();
        if (ImGui::MenuItem("重新加载配置") && state.services.reloadConfig)
            state.services.reloadConfig();
        if (ImGui::MenuItem("保存配置") && state.services.saveConfig)
            state.services.saveConfig();
        ImGui::Separator();
        if (ImGui::MenuItem("退出"))
            requestDocumentAction(EditorState::PendingDocumentAction::Exit);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("编辑"))
    {
        if (ImGui::MenuItem(state.commands.canUndo() ? "撤销" : "撤销（没有可撤销的操作）", "Ctrl+Z",
                            false, state.commands.canUndo()))
        {
            state.commands.undo();
            state.markDirty();
        }
        if (ImGui::MenuItem(state.commands.canRedo() ? "重做" : "重做（没有可重做的操作）", "Ctrl+Y",
                            false, state.commands.canRedo()))
        {
            state.commands.redo();
            state.markDirty();
        }
        ImGui::Separator();
        ImGui::TextDisabled("历史：%d 步可撤销 / %d 步可重做",
                            static_cast<int>(state.commands.undoCount()),
                            static_cast<int>(state.commands.redoCount()));
        ImGui::Separator();
        if (ImGui::MenuItem("移动 (W)", nullptr, state.gizmo.mode == GizmoMode::Translate))
            state.gizmo.mode = GizmoMode::Translate;
        if (ImGui::MenuItem("旋转 (E)", nullptr, state.gizmo.mode == GizmoMode::Rotate))
            state.gizmo.mode = GizmoMode::Rotate;
        if (ImGui::MenuItem("缩放 (R)", nullptr, state.gizmo.mode == GizmoMode::Scale))
            state.gizmo.mode = GizmoMode::Scale;
        ImGui::Separator();
        // UX-06：这四个以前只活在快捷键里，菜单里补上门面。
        const bool hasSelection = !state.selection.empty();
        if (ImGui::MenuItem("复制选中", "Ctrl+D", false, hasSelection))
            duplicateSelection(state);
        if (ImGui::MenuItem("删除选中", "Del", false, hasSelection))
            deleteSelection(state);
        if (ImGui::MenuItem("聚焦选中", "F", false, hasSelection))
            focusSelection(state);
        if (ImGui::MenuItem("全选", "Ctrl+A", false, state.services.registry != nullptr))
            selectAllEntities(state);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("创建"))
    {
        if (ImGui::MenuItem("地形", nullptr, false,
                            !state.terrainCreatePending && state.services.scene != nullptr))
            requestTerrainCreate();
        if (ImGui::MenuItem("角色"))
            createCharacterFromUi();
        ImGui::Separator();
        if (ImGui::MenuItem("实例化预制体...", nullptr, false,
                            state.documentWritable() && state.services.scene != nullptr))
            instantiatePrefabDialog();
        if (ImGui::MenuItem("体素世界", nullptr, false, state.services.scene != nullptr))
        {
            const entt::entity world = state.services.scene->createVoxelWorld(20251104ull, 1, 0);
            if (world != entt::null)
            {
                state.voxelWorld = scene::EntityHandle(world);
                state.notifySuccess("已创建体素世界（3x3 chunk）");
            }
            else
            {
                state.notify(LogEntry::Level::Error, "体素世界创建失败");
            }
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("播放"))
    {
        const bool editing = (state.playState == PlayState::Editing);
        const bool playing = (state.playState == PlayState::Playing);
        const bool paused = (state.playState == PlayState::Paused);

        if (ImGui::MenuItem("播放", "F5", false, editing))
            enterPlay();
        if (ImGui::MenuItem("暂停", "F6", false, playing))
            pausePlay();
        if (ImGui::MenuItem("继续", "F6", false, paused))
            resumePlay();
        if (ImGui::MenuItem("停止", "F7", false, !editing))
            stopPlay();
        ImGui::Separator();
        ImGui::TextDisabled("状态：%s",
                            editing ? "编辑中" : (playing ? "播放中" : "已暂停"));
        ImGui::EndMenu();

    }

    if (ImGui::BeginMenu("视图"))
    {
        if (auto* panel = findPanel("Viewport"))
            ImGui::MenuItem("Viewport", nullptr, &panel->visible);
        if (auto* panel = findPanel("Assets"))
            ImGui::MenuItem("Assets", nullptr, &panel->visible);
        if (auto* panel = findPanel("Hierarchy"))
            ImGui::MenuItem("Hierarchy", nullptr, &panel->visible);
        if (auto* panel = findPanel("Inspector"))
            ImGui::MenuItem("Inspector", nullptr, &panel->visible);
        if (auto* panel = findPanel("Console"))
            ImGui::MenuItem("Console", nullptr, &panel->visible);
        if (auto* panel = findPanel("History"))
            ImGui::MenuItem("History", nullptr, &panel->visible);
        if (auto* panel = findPanel("Render"))
        {
            if (ImGui::MenuItem("渲染设置", nullptr, &panel->visible) && panel->visible)
                focusRenderPanel = true;
        }
        if (auto* panel = findPanel("Particle"))
            ImGui::MenuItem("粒子曲线", nullptr, &panel->visible);
        if (auto* panel = findPanel("Command Palette"))
            ImGui::MenuItem("命令面板", "Ctrl+K", &panel->visible);
        if (auto* panel = findPanel("Reflection Probes"))
            ImGui::MenuItem("反射探头", nullptr, &panel->visible);
        ImGui::Separator();
        drawCameraBookmarkMenu();
        ImGui::Separator();
        if (ImGui::MenuItem("重置布局"))
        {
            layoutNeedsReset = true;
            forceDockLayoutReset = true;
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("帮助"))
    {
        if (ImGui::BeginMenu("示例"))
        {
            const bool canLoad = state.documentWritable() && state.services.scene != nullptr;
            for (const ExampleEntry& example : kEditorExamples)
            {
                if (example.separatorBefore)
                    ImGui::Separator();
                if (ImGui::MenuItem(example.label, nullptr, false, canLoad))
                    requestExample(example.id);
            }
            ImGui::Separator();
            ImGui::TextDisabled("示例会替换当前场景；有未保存修改时先确认");
            ImGui::EndMenu();
        }
        ImGui::Separator();
        ImGui::MenuItem("键盘快捷键", "?", &showShortcutSheet);
        if (CliReferencePanel* cliPanel = static_cast<CliReferencePanel*>(findPanel("Cli")))
        {
            // 面板默认隐藏，这里用指针直接翻转 —— 与「视图」菜单翻 visible 是同一件事。
            if (ImGui::MenuItem("命令行选项", nullptr, cliPanel->visible))
                cliPanel->visible = !cliPanel->visible;
        }
        if (ImGui::MenuItem("打开控制台并跳到最近错误", nullptr, false, !state.lastErrorSummary.empty()))
            openConsoleAtLastError();
        if (ImGui::MenuItem("复制诊断信息"))
            copyDiagnostics();
        if (ImGui::MenuItem("关于 Tiny Editor"))
            showAboutWindow = true;
        ImGui::Separator();
        ImGui::TextDisabled("Tiny Editor");
        ImGui::TextDisabled("Tiny Engine (Vulkan)");
        ImGui::EndMenu();
    }

    // 右侧只留文档身份。播放状态与帧率在工具栏右侧，帧数据在底部状态栏，
    // 撤销深度在 History 面板 —— 同一件事写三处就是噪音，而且改动时容易漏改一处。
    const std::string documentName = std::filesystem::path(state.documentPath).filename().string();
    char documentLabel[192];
    std::snprintf(documentLabel, sizeof documentLabel, "%s%s%s",
                  state.documentDirty ? "* " : "",
                  documentName.empty() ? "untitled" : documentName.c_str(),
                  state.documentDirty ? " (unsaved)" : "");
    const float rightWidth = ImGui::CalcTextSize(documentLabel).x + 12.0f;
    ImGui::SameLine(ImGui::GetWindowWidth() - rightWidth);
    if (state.documentDirty)
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "%s", documentLabel);
    else
        ImGui::TextDisabled("%s", documentLabel);
}




void EditorLayer::drawToolbar()
{

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // 注意：BeginMainMenuBar 已经把主视口的 WorkPos 下推了菜单栏高度，
    // 这里再减一次就会把工具栏顶到面板底下去。
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x, viewport->WorkPos.y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x, toolbarHeight()), ImGuiCond_Always);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 4.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(5.0f, 4.0f));
    if (ImGui::Begin("##toolbar", nullptr, kBarFlags))
    {
        // ---- 播放 ----
        const bool editing = state.playState == PlayState::Editing;
        const bool playing = state.playState == PlayState::Playing;

        // UX-07：命令层统一中文，面板标题保留英文区域名（它同时是 imgui.ini
        // 与偏好文件里的键）。E4-c 起会加载系统 CJK 字体，缺字形只在没装中文字体的机器上退化。
        if (ImGui::Button(editing ? "播放" : (playing ? "暂停" : "继续")))
        {
            if (editing)
                enterPlay();
            else if (playing)
                pausePlay();
            else
                resumePlay();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("F5 播放 / F6 暂停恢复");
        ImGui::SameLine();

        ImGui::BeginDisabled(editing);
        if (ImGui::Button("停止"))
            stopPlay();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("F7 停止并恢复播放前的场景");
        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();

        // ---- 手柄模式 ----
        if (barToggle("移动", state.gizmo.mode == GizmoMode::Translate, "W：移动手柄"))
            state.gizmo.mode = GizmoMode::Translate;
        if (barToggle("旋转", state.gizmo.mode == GizmoMode::Rotate, "E：旋转手柄"))
            state.gizmo.mode = GizmoMode::Rotate;
        if (barToggle("缩放", state.gizmo.mode == GizmoMode::Scale, "R：缩放手柄"))
            state.gizmo.mode = GizmoMode::Scale;

        // ---- B4：坐标系 ----
        // 两个按钮而不是一个 ComboBox：只可能有两态，按钮能一眼看出当前是哪个，
        // 也少一次点击（工具条上的东西按"高频"排序）。
        if (barToggle("世界", state.gizmo.space == GizmoSpace::World,
                      "世界坐标：手柄画在世界轴上，旋转绕世界轴"))
            state.gizmo.space = GizmoSpace::World;
        if (barToggle("局部", state.gizmo.space == GizmoSpace::Local,
                      "局部坐标：手柄跟着物体自己的朝向，摆姿势时更好用"))
            state.gizmo.space = GizmoSpace::Local;
        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();

        // ---- 吸附 ----
        ImGui::Checkbox("吸附", &state.gizmo.snapEnabled);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("平移 %.2f / 旋转 %.0f 度 / 缩放 %.2f；按住 Shift 可临时吸附",
                              state.gizmo.snapTranslate, state.gizmo.snapRotateDegrees,
                              state.gizmo.snapScale);
        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();

        // ---- 渲染设置（浮动工具窗的开关） ----
        if (auto* renderPanel = findPanel("Render"))
        {
            if (barToggle("体素", state.voxelBrushEnabled,
                          "体素笔刷：Alt+左键挖掉方块，Alt+Shift+左键放置方块（Ctrl+左键始终是多选）"))
                state.voxelBrushEnabled = !state.voxelBrushEnabled;
            if (barToggle("渲染", renderPanel->visible, "渲染设置：曝光 / Bloom / SSAO / 方向光"))
            {
                renderPanel->visible = !renderPanel->visible;
                if (renderPanel->visible)
                    focusRenderPanel = true;
            }
        }

        // ---- 聚焦 / 撤销 ----
        ImGui::BeginDisabled(state.selection.size() == 0);
        if (ImGui::Button("聚焦"))
            focusSelection(state);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("F：把相机退到让选中对象占满视野的位置");
        ImGui::SameLine();

        ImGui::BeginDisabled(!state.commands.canUndo());
        if (ImGui::Button("撤销"))
        {
            state.commands.undo();
            state.markDirty();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Ctrl+Z");
        ImGui::SameLine();
        ImGui::BeginDisabled(!state.commands.canRedo());
        if (ImGui::Button("重做"))
        {
            state.commands.redo();
            state.markDirty();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Ctrl+Y");
        ImGui::SameLine();

        // UX-08：同步生成会占满一帧，忙碌提示必须在此之前就画出来（两阶段请求）。
        // UX-08：同步生成会占满一帧，忙碌提示必须在此之前就画出来（两阶段请求）。
        // tech-debt #19：异步构建期间（pendingTerrainBuild）同样要显示。
        if (state.terrainCreatePending || !state.pendingTerrainBuild.isNull())
        {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.35f, 1.0f), "地形生成中…");
            ImGui::SameLine();
        }

        // B3 / UX-12：Console 关着时，错误必须有可见入口。徽标常驻工具栏右侧。
        if (state.unreadErrors > 0)
        {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.15f, 0.15f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.8f, 0.2f, 0.2f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.9f, 0.25f, 0.25f, 1.0f));
            char badge[48];
            std::snprintf(badge, sizeof badge, "错误 %u", static_cast<unsigned>(state.unreadErrors));
            if (ImGui::Button(badge))
            {
                openConsoleAtLastError();
                state.markErrorsRead();
            }
            ImGui::PopStyleColor(3);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("打开 Console 并跳到最近一次错误");
        }

        const char* playLabel = editing ? "编辑中" : (playing ? "播放中" : "已暂停");
        char right[192];
        std::snprintf(right, sizeof right, "%s · %s",
                      state.documentDirty ? "* 未保存" : "已保存", playLabel);
        const float textWidth = ImGui::CalcTextSize(right).x;
        const float targetX = ImGui::GetWindowWidth() - textWidth - 10.0f;
        if (targetX > ImGui::GetCursorPosX())
            ImGui::SameLine(targetX);
        if (state.documentDirty)
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "%s", right);
        else
            ImGui::TextDisabled("%s", right);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

// B3：把「第几行错了」变成一次点击就能到达的地方。
// 三个入口（Toast、状态栏摘要、工具栏徽标）都走这里，保证行为一致。
bool EditorLayer::openConsoleAtLastError()
{
    EditorPanel* console = findPanel("Console");
    if (console == nullptr)
        return false;
    console->visible = true;
    state.focusConsoleRequest = true;
    state.scrollLogToBottom = true;
    return true;
}

void EditorLayer::drawToast()
{
    if (state.toast.remaining <= 0.0f || state.toast.text.empty())
        return;

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float maxWidth = viewport->WorkSize.x * 0.5f;
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
               viewport->WorkPos.y + viewport->WorkSize.y - statusBarHeight() - 12.0f),
        ImGuiCond_Always, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.92f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;

    bool clicked = false;
    if (ImGui::Begin("##toast", nullptr, flags))
    {
        const bool isError = state.toast.level == LogEntry::Level::Error;
        const bool isWarning = state.toast.level == LogEntry::Level::Warning;
        const ImVec4 color = isError ? ImVec4(1.0f, 0.45f, 0.45f, 1.0f)
            : (isWarning ? ImVec4(1.0f, 0.85f, 0.35f, 1.0f)
                         : ImVec4(0.75f, 0.9f, 1.0f, 1.0f));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + maxWidth);
        ImGui::TextColored(color, "%s", state.toast.text.c_str());
        ImGui::PopTextWrapPos();
        if (isError || isWarning)
        {
            ImGui::SameLine();
            if (ImGui::SmallButton("查看"))
            {
                clicked = true;
                state.markErrorsRead();
                openConsoleAtLastError();
            }
        }
    }
    ImGui::End();

    // 关闭按钮固定用 ImGui 的 NoInputs 之外的方式处理太绕，这里让「查看」就够了：
    // 不点它，Toast 也会在 5 秒后自己消失。
    (void)clicked;
}

// UX-17：打开失败不是终点。给「重试」和「换一个文件」两条出路，
// 而不是要求用户再走一遍 File > Open。
void EditorLayer::drawOpenFailurePrompt()
{
    if (!state.hasFailedOpen())
        return;

    if (!ImGui::IsPopupOpen("无法打开场景"))
        ImGui::OpenPopup("无法打开场景");

    if (ImGui::BeginPopupModal("无法打开场景", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("%s", state.failedOpenPath.c_str());
        ImGui::Spacing();
        ImGui::PushTextWrapPos(520.0f);
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.5f, 1.0f), "%s", state.failedOpenError.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::TextDisabled("文件可能被占用、路径变了，或者不是有效场景文件。");
        ImGui::Separator();

        const std::string retryPath = state.failedOpenPath;
        if (ImGui::Button("重试"))
        {
            state.clearFailedOpen();
            ImGui::CloseCurrentPopup();
            openScene(retryPath);
        }
        ImGui::SameLine();
        if (ImGui::Button("选择其它文件"))
        {
            state.clearFailedOpen();
            ImGui::CloseCurrentPopup();
            openSceneDialog();
        }
        ImGui::SameLine();
        if (ImGui::Button("关闭"))
        {
            state.clearFailedOpen();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void EditorLayer::drawStatusBar()
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float barY = viewport->WorkPos.y + viewport->WorkSize.y - statusBarHeight();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x, barY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x, statusBarHeight()), ImGuiCond_Always);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 3.0f));
    if (ImGui::Begin("##statusbar", nullptr, kBarFlags))
    {
        // UX-15：状态栏分三段，各管一件事 ——
        //   左：选中 / 手柄 / 吸附 / 最近错误（"我现在在编辑什么"）
        //   中：场景统计（"屏幕上画了多少东西"）
        //   右：帧率 / 帧耗时 / 撤销深度（"跑得快不快"）
        // 以前五组数字挤在右边一行，扫读时要一字一字读；分三段后眼睛有落点。
        // E8：模式不再在状态栏重复显示；视口左上角的徽标是唯一常驻入口。
        // 这里只保留当前模式下"左键会发生什么"的上下文说明。
        if (state.isRuntime())
        {
            ImGui::TextDisabled("左键挖方块 / 右键放方块（F8 回编辑）");
        }
        else
        {
            const size_t selected = state.selection.size();
            if (selected == 0)
                ImGui::TextDisabled("没有选中对象");
            else
                ImGui::Text("%zu 个对象选中", selected);
            ImGui::SameLine();
            ImGui::TextDisabled("· %s · %s · 吸附 %s", gizmoModeLabel(state.gizmo.mode),
                                state.gizmo.space == GizmoSpace::World ? "世界" : "局部",
                                state.gizmo.snapEnabled ? "开" : "关（按住 Shift 临时开）");
        }

        // B3 / UX-03、UX-12：错误摘要常驻在状态栏 —— Console 关着也看得见。
        // 30 秒后不算「最近」，颜色变淡但文字保留，直到下一次成功动作把它清掉。
        if (!state.lastErrorSummary.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("·");
            ImGui::SameLine();
            const float alpha = state.lastErrorAge < 30.0f ? 1.0f : 0.55f;
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, alpha));
            if (ImGui::SmallButton("错误"))
            {
                openConsoleAtLastError();
                state.markErrorsRead();
            }
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.6f, 0.6f, alpha));
            ImGui::TextUnformatted(state.lastErrorSummary.c_str());
            ImGui::PopStyleColor();
        }

        const ImGuiIO& io = ImGui::GetIO();
        unsigned int draws = 0;
        unsigned int tris = 0;
        if (state.services.scene != nullptr)
        {
            // beginFrameTelemetry() 每帧开头把上一帧的完整统计搬进 displayTelemetry，
            // 这里必须读它：读 currentTelemetry 的话，UI 先于渲染录制，永远是 0。
            const RenderTelemetry& telemetry = state.services.scene->getDisplayTelemetry();
            draws = telemetry.drawCalls;
            tris = telemetry.triangles;
        }

        // ---- 中区：场景统计。数字用 k/M 缩写，精确值挂在 tooltip 上 ----
        char triText[32];
        formatCount(triText, sizeof triText, tris);
        char center[128];
        std::snprintf(center, sizeof center, "绘制 %u · 三角形 %s", draws, triText);

        const float centerWidth = ImGui::CalcTextSize(center).x;
        const float centerX = viewport->WorkSize.x * 0.45f;
        if (centerX > ImGui::GetCursorPosX() + 8.0f)
        {
            ImGui::SameLine(centerX);
            ImGui::TextUnformatted(center);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("draw calls %u · triangles %u", draws, tris);
        }

        // ---- 右区：帧率 / 帧耗时 / 撤销深度 ----
        // TD#32：和统计面板读同一条来源（注册表 EMA）。没有样本（首帧 / 统计被关）时
        // 才回退到 ImGui 自己的平滑帧率，保证状态栏任何时候都有数。
        char right[128];
        const tiny::frametiming::Sample timing = tiny::frametiming::current();
        if (timing.valid)
            std::snprintf(right, sizeof right, "%.1f FPS · %.2f ms · 撤销 %d",
                          timing.fps, timing.ms,
                          static_cast<int>(state.commands.undoCount()));
        else
            std::snprintf(right, sizeof right, "%.0f FPS · %.2f ms · 撤销 %d",
                          static_cast<double>(io.Framerate),
                          (io.Framerate > 0.0f) ? (1000.0f / io.Framerate) : 0.0f,
                          static_cast<int>(state.commands.undoCount()));
        const float textWidth = ImGui::CalcTextSize(right).x;
        const float targetX = ImGui::GetWindowWidth() - textWidth - 10.0f;
        if (targetX > ImGui::GetCursorPosX() + 8.0f)
            ImGui::SameLine(targetX);
        ImGui::TextDisabled("%s", right);
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

// UX-18：诊断入口 —— 出错后用户至少要有一条「把现场带走」的路。
// 文本走剪贴板而不是文件：贴进 issue / 聊天窗口是最常见的下一步。
void EditorLayer::copyDiagnostics()
{
    const ImGuiIO& io = ImGui::GetIO();
    unsigned int draws = 0;
    unsigned int tris = 0;
    unsigned int verts = 0;
    if (state.services.scene != nullptr)
    {
        const RenderTelemetry& telemetry = state.services.scene->getDisplayTelemetry();
        draws = telemetry.drawCalls;
        tris = telemetry.triangles;
        verts = telemetry.vertices;
    }

    char buffer[768];
    std::snprintf(buffer, sizeof buffer,
                  "Tiny Editor 诊断%s%s" "\n"
                  "场景：%s\n"
                  "FPS：%.1f（%.2f ms）\n"
                  "draw calls：%u，triangles：%u，vertices：%u\n"
                  "撤销深度：%d（可重做 %d）\n"
                  "最近错误：%s",
                  state.documentPath.empty() ? "" : "：",
                  state.documentPath.empty() ? "（未命名场景）" : state.documentPath.c_str(),
                  state.services.scene != nullptr ? "已加载" : "不可用",
                  static_cast<double>(io.Framerate),
                  (io.Framerate > 0.0f) ? (1000.0f / io.Framerate) : 0.0f,
                  draws, tris, verts,
                  static_cast<int>(state.commands.undoCount()),
                  static_cast<int>(state.commands.redoCount()),
                  state.lastErrorSummary.empty() ? "无" : state.lastErrorSummary.c_str());
    ImGui::SetClipboardText(buffer);
    state.notifySuccess("诊断信息已复制到剪贴板");
}

// UX-18：关于窗顺带把「语言策略」写进去 —— 这是用户第一次见到项目时最常问的那件事。
void EditorLayer::drawAboutWindow()
{
    if (!showAboutWindow)
        return;
    ImGui::SetNextWindowSize(ImVec2(460.0f, 0.0f), ImGuiCond_Appearing);
    if (!ImGui::Begin("关于 Tiny Editor", &showAboutWindow, ImGuiWindowFlags_NoSavedSettings))
    {
        ImGui::End();
        return;
    }
    ImGui::TextUnformatted("Tiny Engine —— Vulkan 渲染的轻量场景编辑器");
    ImGui::Separator();
    ImGui::TextDisabled("界面用词：命令与提示中文，面板名与行业参数保留英文。");
    ImGui::TextDisabled("快捷键：Shift+/ 打开速查表。");
    ImGui::TextDisabled("渲染设置：工具栏「渲染」按钮。");
    if (ImGui::Button("复制诊断信息"))
        copyDiagnostics();
    ImGui::End();
}
void EditorLayer::drawPanels()
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 dockPos(viewport->WorkPos.x, viewport->WorkPos.y + toolbarHeight());
    const ImVec2 dockSize(viewport->WorkSize.x,
                          viewport->WorkSize.y - toolbarHeight() - statusBarHeight());

    ImGui::SetNextWindowPos(dockPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(dockSize, ImGuiCond_Always);

    const ImGuiWindowFlags hostFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("##DockHost", nullptr, hostFlags);
    ImGui::PopStyleVar(3);

    const ImGuiID dockspaceId = ImGui::GetID("TinyEditorDockSpace");
    if (!dockLayoutChecked)
    {
        dockLayoutChecked = true;
        hasSavedDockLayout = ImGui::DockBuilderGetNode(dockspaceId) != nullptr;
    }
    const bool shouldBuildLayout = forceDockLayoutReset ||
        (layoutNeedsReset && !hasSavedDockLayout);

    // 菜单栏会在第一帧把主视口 WorkPos 下推；等它稳定后再建 dock 节点，
    // 否则节点尺寸会按"菜单栏还没有占位"的错误高度来计算。
    if (shouldBuildLayout && viewport->WorkPos.y > 0.5f)
    {
        ImGui::DockBuilderRemoveNode(dockspaceId);
        ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(dockspaceId, ImGui::GetContentRegionAvail());

        ImGuiID center = dockspaceId;
        ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.21f, nullptr, &center);
        const ImGuiID leftBottom = ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.40f, nullptr, &left);
        ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.25f, nullptr, &center);
        const ImGuiID rightBottom = ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.34f, nullptr, &right);
        const ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.24f, nullptr, &center);

        ImGui::DockBuilderDockWindow("Hierarchy", left);
        ImGui::DockBuilderDockWindow("Assets", leftBottom);
        ImGui::DockBuilderDockWindow("Inspector", right);
        ImGui::DockBuilderDockWindow("Render", right);
        ImGui::DockBuilderDockWindow("History", rightBottom);
        ImGui::DockBuilderDockWindow("Console", bottom);
        ImGui::DockBuilderDockWindow("Viewport", center);
        ImGui::DockBuilderFinish(dockspaceId);
        focusRenderPanel = true;

        forceDockLayoutReset = false;
        layoutNeedsReset = false;
    }
    else if (viewport->WorkPos.y > 0.5f)
    {
        layoutNeedsReset = false;
    }

    ImGui::DockSpace(dockspaceId, ImVec2(0.0f, 0.0f),
                     ImGuiDockNodeFlags_PassthruCentralNode |
                     ImGuiDockNodeFlags_AutoHideTabBar);
    ImGui::End();

    for (auto& panel : panels)
    {
        if (panel->visible)
            panel->draw(state);
    }

    if (focusRenderPanel)
    {
        ImGui::SetWindowFocus("Render");
        focusRenderPanel = false;
    }

    // 视口面板绘制后会用自己的实际矩形覆盖这四个值；这里只是首帧兜底。
    state.viewportX = dockPos.x;
    state.viewportY = dockPos.y;
    state.viewportWidth = dockSize.x;
    state.viewportHeight = dockSize.y;
}
void EditorLayer::endFrame()
{
    if (!initialized || !active)
        return;
    state.scrollLogToBottom = false;

    // E4-b：偏好不逐帧写盘。先同步一次当前状态，变化后等 0.75s 再落盘，
    // 这样连点 View 菜单里的开关只会产生一次 IO。
    syncPreferencesFromState();
    if (preferencesDirty)
    {
        preferencesSaveDelay += ImGui::GetIO().DeltaTime;
        if (preferencesSaveDelay >= 0.75f)
            savePreferences();
    }
}


// ---------------------------------------------------------------------------
// 场景文档操作
// ---------------------------------------------------------------------------










// ---------------------------------------------------------------------------
// 播放状态机
//
// 语义：
//   Editing -> Playing : 拍快照，进入运行态
//   Playing -> Paused  : 只停在当前状态，**不**恢复快照
//   Paused  -> Playing : 继续
//   Playing/Paused -> Editing : 恢复快照（丢弃运行期的所有改动）
//
// 为什么"暂停"不恢复快照：暂停的语义是"停一下"，用户期望再点 Play 能接着跑。
// 如果暂停就恢复快照，那暂停期间看到的东西和回来之后不一样，很难理解。
// ---------------------------------------------------------------------------










// ---------------------------------------------------------------------------
// E4：文档安全（未保存确认 + 窗口标题）
//
// 原来 Ctrl+N / Ctrl+O / File->Exit 会静默丢掉未保存的修改，标题栏也从不显示
// 当前文档与脏标记。现在所有"会替换文档"的入口都先经过 requestDocumentAction()：
//   干净 或 播放中 -> 直接执行（播放中由 saveScene/newScene 的守卫拒绝并打日志）
//   有未保存修改   -> 只记下意图，画模态框，用户选完再执行
// 这样"确认"只有一处实现，菜单与快捷键不会各写一套。
// ---------------------------------------------------------------------------




// ---- E4-c：快捷键速查 ------------------------------------------------------
void EditorLayer::drawShortcutSheet()
{
    if (!showShortcutSheet)
        return;

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(420.0f, 0.0f), ImVec2(720.0f, 900.0f));
    if (!ImGui::Begin("Keyboard Shortcuts", &showShortcutSheet, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::End();
        return;
    }

    const char* currentGroup = nullptr;
    if (ImGui::BeginTable("shortcuts", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
    {
        for (const ShortcutEntry& entry : kShortcutEntries)
        {
            if (currentGroup == nullptr || std::strcmp(currentGroup, entry.group) != 0)
            {
                currentGroup = entry.group;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", entry.group);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted("");
            }

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const std::string keys = shortcutKeys(entry);
            ImGui::TextUnformatted(keys.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(entry.actionText);
        }
        ImGui::EndTable();
    }

    ImGui::Separator();
    ImGui::TextDisabled("输入框获得焦点时快捷键会让路，不会误触。");

    ImGui::End();
}

void EditorLayer::drawUnsavedPrompt()
{
    constexpr const char* kPopupId = "未保存的修改";

    if (unsavedPromptRequested)
    {
        ImGui::OpenPopup(kPopupId);
        unsavedPromptRequested = false;
    }

    if (state.pendingDocumentAction == EditorState::PendingDocumentAction::None)
        return;

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(kPopupId, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    const std::string name = state.documentPath.empty() ? std::string("untitled") : state.documentPath;
    ImGui::TextUnformatted("当前场景有未保存的修改：");
    ImGui::TextUnformatted(name.c_str());
    ImGui::Separator();

    const EditorState::PendingDocumentAction action = state.pendingDocumentAction;

    if (ImGui::Button("保存并继续", ImVec2(120, 0)))
    {
        // 保存失败（没有路径又取消了另存为对话框）就停在提示框里，
        // 不能把用户的意图吞掉 —— 否则"保存并继续"变成了"什么都没发生"。
        if (saveScene())
        {
            state.pendingDocumentAction = EditorState::PendingDocumentAction::None;
            ImGui::CloseCurrentPopup();
            performDocumentAction(action);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("放弃修改", ImVec2(120, 0)))
    {
        state.documentDirty = false;
        state.pendingDocumentAction = EditorState::PendingDocumentAction::None;
        ImGui::CloseCurrentPopup();
        performDocumentAction(action);
    }
    ImGui::SameLine();
    if (ImGui::Button("取消", ImVec2(120, 0)))
    {
        state.pendingDocumentAction = EditorState::PendingDocumentAction::None;
        state.pendingExampleId.clear();
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

// ---------------------------------------------------------------------------
// 场景文件重命名
// ---------------------------------------------------------------------------



void EditorLayer::drawRenameScenePrompt()
{
    constexpr const char* kPopupId = "重命名场景";

    if (renameSceneRequested)
    {
        ImGui::OpenPopup(kPopupId);
        renameSceneRequested = false;
    }

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(kPopupId, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        return;

    ImGui::TextUnformatted("输入新的场景文件名（自动补 .scene.json）：");
    ImGui::SetNextItemWidth(360.0f);
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    const bool submitted = ImGui::InputText("##scene_name", renameSceneBuffer,
                                            sizeof(renameSceneBuffer),
                                            ImGuiInputTextFlags_EnterReturnsTrue);

    if (!renameSceneError.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", renameSceneError.c_str());

    std::string targetPreview;
    char previewBuffer[320];
    if (renameSceneBuffer[0] != '\0')
    {
        std::string previewName(renameSceneBuffer);
        constexpr const char* kPreviewSuffix = ".scene.json";
        if (previewName.size() < 11 ||
            previewName.compare(previewName.size() - 11, 11, kPreviewSuffix) != 0)
            previewName += kPreviewSuffix;
        std::snprintf(previewBuffer, sizeof(previewBuffer),
                      "目标：Resources/Scenes/%s", previewName.c_str());
        targetPreview = previewBuffer;
    }
    if (!targetPreview.empty())
        ImGui::TextDisabled("%s", targetPreview.c_str());

    const bool renameClicked = ImGui::Button("重命名", ImVec2(120.0f, 0.0f));
    ImGui::SameLine();
    const bool cancelClicked = ImGui::Button("取消", ImVec2(120.0f, 0.0f));

    if (renameClicked || submitted)
    {
        std::string error;
        if (renameCurrentScene(renameSceneBuffer, error))
        {
            renameSceneError.clear();
            ImGui::CloseCurrentPopup();
        }
        else
        {
            renameSceneError = error;
        }
    }
    else if (cancelClicked)
    {
        renameSceneError.clear();
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

// ---- E4-b：偏好 ------------------------------------------------------------
//
// 单向同步：EditorState 是"现在是什么样子"，EditorPreferences 是"上次存下来的样子"。
// 每帧把 state 投影到 preferences，两者不同才标记脏 + 重置延迟，避免逐帧写盘。

void EditorLayer::applyPreferences()
{
    for (auto& panel : panels)
    {
        if (!panel)
            continue;
        panel->visible = preferences.panelVisible(panel->name());
    }

    switch (preferences.gizmoMode)
    {
    case 1: state.gizmo.mode = GizmoMode::Rotate; break;
    case 2: state.gizmo.mode = GizmoMode::Scale; break;
    default: state.gizmo.mode = GizmoMode::Translate; break;
    }

    // B4：吸附 + 坐标系。读不到文件时 preferences 里就是默认值，等于没动过。
    state.gizmo.space = (preferences.gizmoSpace == 1) ? GizmoSpace::Local : GizmoSpace::World;
    state.gizmo.snapEnabled = preferences.gizmoSnapEnabled;
    state.gizmo.snapTranslate = preferences.gizmoSnapTranslate;
    state.gizmo.snapRotateDegrees = preferences.gizmoSnapRotateDegrees;
    state.gizmo.snapScale = preferences.gizmoSnapScale;

    state.recentScenes = preferences.recentScenes;

    // B24：命令面板的最近使用也要跨会话恢复。
    if (commandPalette != nullptr)
        commandPalette->model().setRecents(preferences.recentCommands);
}

void EditorLayer::syncPreferencesFromState()
{
    bool changed = false;

    for (const auto& panel : panels)
    {
        if (!panel)
            continue;
        const std::string name = panel->name();
        if (preferences.panelVisible(name) != panel->visible)
        {
            preferences.setPanelVisible(name, panel->visible);
            changed = true;
        }
    }

    const int mode = static_cast<int>(state.gizmo.mode);
    if (preferences.gizmoMode != mode)
    {
        preferences.gizmoMode = mode;
        changed = true;
    }

    // B4：坐标系 / 吸附。浮点用"肉眼可辨"的比较阈值 —— 拖一下步长输入框就会
    // 每帧产生末位抖动，用 != 比会让偏好文件每一帧都变脏、反复写盘。
    const int space = static_cast<int>(state.gizmo.space);
    if (preferences.gizmoSpace != space)
    {
        preferences.gizmoSpace = space;
        changed = true;
    }
    if (preferences.gizmoSnapEnabled != state.gizmo.snapEnabled)
    {
        preferences.gizmoSnapEnabled = state.gizmo.snapEnabled;
        changed = true;
    }
    const auto syncFloat = [&changed](float& target, float value)
    {
        if (std::abs(target - value) > 1e-4f)
        {
            target = value;
            changed = true;
        }
    };
    syncFloat(preferences.gizmoSnapTranslate, state.gizmo.snapTranslate);
    syncFloat(preferences.gizmoSnapRotateDegrees, state.gizmo.snapRotateDegrees);
    syncFloat(preferences.gizmoSnapScale, state.gizmo.snapScale);

    // B24：最近使用命令。只在面板存在时同步，退出流程里面板可能已经没了。
    if (commandPalette != nullptr)
    {
        const std::vector<std::string>& recents = commandPalette->model().recents();
        if (preferences.recentCommands != recents)
        {
            preferences.recentCommands = recents;
            changed = true;
        }
    }

    if (preferences.lastScenePath != state.documentPath)
    {
        preferences.lastScenePath = state.documentPath;
        changed = true;
    }

    if (!changed)
        return;
    preferencesDirty = true;
    preferencesSaveDelay = 0.0f;
}

void EditorLayer::savePreferences()
{
    if (preferencesPath.empty())
        return;

    std::string error;
    if (!preferences.save(preferencesPath, error))
    {
        state.pushLog(LogEntry::Level::Warning, "[Editor] preferences save failed: " + error);
        preferencesDirty = false;
        preferencesSaveDelay = 0.0f;
        return;
    }

    preferencesDirty = false;
    preferencesSaveDelay = 0.0f;
}

void EditorLayer::updateWindowTitle()
{
    if (!state.services.setWindowTitle)
        return;

    std::string name = "untitled";
    if (!state.documentPath.empty())
        name = std::filesystem::path(state.documentPath).filename().string();

    std::string title = name;
    if (state.documentDirty)
        title += " *";
    title += " - Tiny Editor";

    // 标题每帧都会变 → 只在真正变化时调一次引擎回调，避免每帧 glfwSetWindowTitle。
    if (title == lastWindowTitle)
        return;
    lastWindowTitle = title;
    state.services.setWindowTitle(title);
}


// ---------------------------------------------------------------------------
// D-8 自检
//
// 覆盖三条最容易出错的路径：
//   1. 命令栈：execute / undo / redo 的值语义是否精确（浮点不漂移）
//   2. 删除实体：撤销后子树是否完整重建、父子关系是否恢复
//   3. 场景描述 -> JSON -> 场景描述 的往返是否保真
//
// 不碰文件系统、不建 Vulkan 设备 —— 只依赖 entt 与 nlohmann/json，
// 所以能在一帧内跑完，可以进每次回归。
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// 需要真实场景的自检
//
// 为什么单独一个函数：CreateEntityCommand 会真的读盘 + 上传顶点缓冲，
// 必须有 Device / commandPool / 材质系统。静态 selfTest() 只能测纯数据结构。
// ---------------------------------------------------------------------------

void EditorLayer::rebuildCommandPalette()
{
    if (commandPalette == nullptr)
        return;

    PaletteModel& model = commandPalette->model();
    const std::vector<std::string> recents = model.recents();
    model.clear();

    // 1) 面板开关：直接遍历面板表 —— 加面板不用回来改这里。
    for (auto& panel : panels)
    {
        if (!panel)
            continue;
        EditorPanel* raw = panel.get();
        PaletteCommand command;
        command.category = "Panel";
        command.id = "panel." + std::string(raw->name());
        command.label = std::string("Panel: ") + raw->name();
        command.detail = raw->visible ? "visible" : "hidden";
        command.run = [raw, this]() { raw->visible = !raw->visible; };
        model.add(std::move(command));
    }

    // 2) 效果开关：以 B20 注册表为准，onValue/offValue 就是 --set 用的字面量。
    for (const tiny::EffectDescriptor& effect : tiny::EffectRegistry::instance().all())
    {
        if (effect.cvar.empty())
            continue;
        PaletteCommand command;
        command.category = "Effect";
        command.id = "effect." + effect.id;
        command.label = std::string("Effect: ") + effect.label;
        command.detail = effect.cvar;
        const std::string cvarName = effect.cvar;
        const std::string onValue = effect.onValue;
        const std::string offValue = effect.offValue;
        command.run = [cvarName, onValue, offValue]() {
            tiny::cvar::Registry& registry = tiny::cvar::Registry::instance();
            const tiny::cvar::Entry* entry = registry.find(cvarName);
            const bool isOn = (entry != nullptr && entry->type == tiny::cvar::Type::Bool)
                                  ? entry->boolValue
                                  : registry.getString(cvarName) == onValue;
            std::string error;
            registry.set(cvarName, isOn ? offValue : onValue, error);
        };
        model.add(std::move(command));
    }

    // 3) CVar：布尔项执行 = 取反；数值/字符串项执行 = 还原注册默认值。
    auto formatValue = [](const tiny::cvar::Entry& entry, bool useDefault) -> std::string {
        switch (entry.type)
        {
        case tiny::cvar::Type::Bool:
            return (useDefault ? entry.defaultBool : entry.boolValue) ? "true" : "false";
        case tiny::cvar::Type::Int:
            return std::to_string(useDefault ? entry.defaultInt : entry.intValue);
        case tiny::cvar::Type::Float:
        {
            char buffer[32] = {};
            std::snprintf(buffer, sizeof(buffer), "%g",
                          useDefault ? entry.defaultFloat : entry.floatValue);
            return buffer;
        }
        case tiny::cvar::Type::String:
            return useDefault ? entry.defaultString : entry.stringValue;
        }
        return {};
    };

    for (const tiny::cvar::Entry* entry : tiny::cvar::Registry::instance().sortedEntries())
    {
        if (entry == nullptr || entry->name.empty())
            continue;
        PaletteCommand command;
        command.category = "CVar";
        command.id = "cvar." + entry->name;
        command.label = entry->name;
        const std::string current = formatValue(*entry, false);
        command.detail = std::string(tiny::cvar::Registry::typeName(entry->type)) + " = " + current;
        const std::string name = entry->name;
        const bool isBool = entry->type == tiny::cvar::Type::Bool;
        const std::string defaultValue = formatValue(*entry, true);
        command.run = [name, isBool, defaultValue]() {
            tiny::cvar::Registry& registry = tiny::cvar::Registry::instance();
            std::string error;
            if (isBool)
                registry.set(name, registry.getBool(name) ? "false" : "true", error);
            else
                registry.set(name, defaultValue, error);
        };
        model.add(std::move(command));
    }

    // 4) 场景操作：与菜单/快捷键等价（同一批成员函数），不重复实现逻辑。
    auto addSceneCommand = [&model](const char* id, const char* label, const char* detail,
                                    std::function<void()> run) {
        PaletteCommand command;
        command.category = "Scene";
        command.id = std::string("scene.") + id;
        command.label = label;
        command.detail = detail;
        command.run = std::move(run);
        model.add(std::move(command));
    };

    addSceneCommand("new", "New Scene", "replace document", [this]() {
        requestDocumentAction(EditorState::PendingDocumentAction::New);
    });
    addSceneCommand("open", "Open Scene...", "file dialog", [this]() {
        requestDocumentAction(EditorState::PendingDocumentAction::Open);
    });
    addSceneCommand("save", "Save Scene", "Ctrl+S", [this]() { saveScene(); });
    addSceneCommand("saveas", "Save Scene As...", "Ctrl+Shift+S", [this]() { saveSceneAs(); });
    addSceneCommand("undo", "Undo", "Ctrl+Z", [this]() {
        if (state.commands.canUndo())
        {
            state.commands.undo();
            state.markDirty();
        }
    });
    addSceneCommand("redo", "Redo", "Ctrl+Shift+Z", [this]() {
        if (state.commands.canRedo())
        {
            state.commands.redo();
            state.markDirty();
        }
    });
    addSceneCommand("selectall", "Select All", "Ctrl+A", [this]() { selectAllEntities(state); });
    addSceneCommand("duplicate", "Duplicate Selection", "Ctrl+D", [this]() { duplicateSelection(state); });
    addSceneCommand("delete", "Delete Selection", "Del", [this]() { deleteSelection(state); });
    addSceneCommand("focus", "Focus Selection", "F", [this]() { focusSelection(state); });
    addSceneCommand("play", "Play / Pause", "toggle play", [this]() {
        if (state.playState == PlayState::Playing)
            pausePlay();
        else if (state.playState == PlayState::Paused)
            resumePlay();
        else
            enterPlay();
    });
    addSceneCommand("stop", "Stop Play", "restore snapshot", [this]() { stopPlay(); });
    addSceneCommand("runtime", "Toggle Runtime Mode", "first person", [this]() {
        if (state.toggleEditorMode)
            state.toggleEditorMode();
    });
    addSceneCommand("resetlayout", "Reset Layout", "dock windows", [this]() {
        layoutNeedsReset = true;
        forceDockLayoutReset = true;
    });

    model.setRecents(recents);
}

} // namespace editor
