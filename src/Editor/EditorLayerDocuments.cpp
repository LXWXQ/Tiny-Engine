#include "Editor/EditorLayer.h"
#include "Editor/SceneSerializer.h"
#include "Editor/SceneTemplates.h"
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

#include "Editor/EditorLayerSupport.h"

namespace editor
{

using namespace detail;

entt::entity EditorLayer::createCharacterFromUi()
{
    if (!state.services.scene || !state.services.registry)
        return entt::null;

    glm::vec3 spawn = state.services.scene->getCameraTransform().getTranslation();
    float ground = 0.0f;
    if (state.services.scene->sampleTerrainGroundHeightWorld(spawn.x, spawn.z, ground))
        spawn.y = ground;

    auto command = std::make_unique<CreateCharacterCommand>(
        *state.services.registry, *state.services.scene, "Character", spawn);
    CreateCharacterCommand* raw = command.get();
    state.commands.execute(std::move(command));
    const entt::entity entity = raw->currentEntity();
    if (entity == entt::null || !state.services.registry->valid(entity))
    {
        state.notify(LogEntry::Level::Error, "创建角色失败：请查看 Console");
        return entt::null;
    }

    state.selection.select(entity);
    state.transformRefreshPending = true;
    state.markDirty();
    state.notifySuccess("已创建角色（运动学控制器）");
    return entity;
}

void EditorLayer::requestTerrainCreate()
{
    if (state.terrainCreatePending)
        return;      // 已经排队：连点不会叠出两块地形
    state.terrainCreatePending = true;
    state.terrainCreateWaitFrames = 0;
    // 这条提示是"已经收下请求"，不是"已经生成完"；完成时还会再来一条带尺寸与耗时的。
    state.notify(LogEntry::Level::Info, "正在生成地形…");
}

entt::entity EditorLayer::createTerrainFromUi()
{
    if (!state.services.scene || !state.services.registry)
        return entt::null;

    // 默认就是一块可玩的大世界：8192 m 见方、1025×1025 高度场（格距 8 m）。
    // chunkGrid=1×1 才会走 GPU 高度场 + GPU 网格装配。
    terrain::TerrainConfig config;
    config.resolutionX = 1025;
    config.resolutionZ = 1025;
    config.sizeX = 8192.0f;
    config.sizeZ = 8192.0f;
    config.baseHeight = -60.0f;
    config.heightScale = 700.0f;
    config.octaveCount = 6;
    config.persistence = 0.55f;
    config.noiseFrequency = 0.00045f;
    config.ridgeWeight = 0.70f;
    config.ridgeSharpness = 2.6f;
    config.detailWeight = 0.3f;
    config.heightCurve = 1.7f;
    config.islandWeight = 0.85f;
    config.islandRadius = 0.48f;
    config.edgeFalloff = 0.3f;
    config.uvTiling = 0.25f;
    config.lodLevelCount = 3;
    config.chunkGridX = 1;
    config.chunkGridZ = 1;
    // tech-debt #19：作业系统可用时就异步建 —— 实体当帧出现，几何后台合成，
    // 一帧内的主线程成本只剩"建实体 + 提交作业"。
    const bool asyncBuild = state.services.scene->supportsAsyncTerrainBuild();
    const entt::entity entity = createTerrainThroughCommand(
        *state.services.registry, *state.services.scene, state.commands,
        config, "Terrain", asyncBuild);

    if (entity == entt::null)
    {
        state.notify(LogEntry::Level::Error, "创建地形失败：请查看 Console");
        return entt::null;
    }

    state.selection.select(entity);
    state.markDirty();
    if (const auto* terrain = state.services.registry->try_get<TerrainComponent>(entity))
    {
        if (terrain->generating)
        {
            // 异步路径：几何还没好，先盯住它，完成后由 beginFrame 里的轮询播报。
            state.pendingTerrainBuild = scene::EntityHandle(entity);
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer),
                          "地形已创建（后台生成 %ux%u）",
                          terrain->config.resolutionX, terrain->config.resolutionZ);
            state.notify(LogEntry::Level::Info, buffer);
        }
        else
        {
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer),
                          "[Editor] created Terrain | %ux%u, vertices=%u, indices=%u, %.2f ms",
                          terrain->config.resolutionX, terrain->config.resolutionZ,
                          terrain->vertexCount, terrain->indexCount,
                          terrain->lastGenerationMs);
            state.notifySuccess(buffer);
        }
    }
    return entity;
}

void EditorLayer::restoreInitialScene(const std::string& fallbackPath, bool preferFallback)
{
    std::string lastError;
    const auto tryLoad = [&](const std::string& path, bool recordRecent) -> bool
    {
        if (path.empty())
            return false;

        std::error_code existsError;
        if (!std::filesystem::is_regular_file(path, existsError))
        {
            lastError = "文件不存在: " + path;
            return false;
        }

        std::string loadError;
        if (!loadSceneFromPath(path, loadError, recordRecent))
        {
            lastError = loadError;
            state.pushLog(LogEntry::Level::Error,
                          "[Editor] 恢复场景失败 " + path + ": " + loadError);
            return false;
        }

        state.pushLog(LogEntry::Level::Info, "[Editor] restored scene: " + path);
        return true;
    };

    // 命令行 --scene 显式指定了场景时以它为准，不被上次记住的 lastScenePath 覆盖；
    // 否则 `--editor --scene X` 会打开别的场景（编辑器自检也会因组件数对不上而失败）。
    if (preferFallback && tryLoad(fallbackPath, true))
        return;

    if (tryLoad(preferences.lastScenePath, true))
        return;

    if (!fallbackPath.empty() && fallbackPath != preferences.lastScenePath &&
        tryLoad(fallbackPath, true))
        return;

    state.documentPath.clear();
    if (!lastError.empty())
        state.pushLog(LogEntry::Level::Warning,
                      "[Editor] 没有可恢复的场景，已新建空场景（" + lastError + "）");
    else
        state.pushLog(LogEntry::Level::Info, "[Editor] 没有可恢复的场景，已新建空场景");
}

bool EditorLayer::newScene(bool announce)
{
    if (!state.documentWritable())
    {
        state.notify(LogEntry::Level::Warning, "播放中不能新建场景：先按 F7 停止");
        return false;
    }

    if (!state.services.scene)
        return false;

    state.services.scene->clearEntities();
    // 新建场景恢复整套场景功能组件（用当前引擎设置作为默认值）。
    state.services.scene->resetSceneComponentsFromSettings();
    state.selection.clear();
    state.commands.clear();
    state.documentPath.clear();
    state.documentDirty = false;
    state.pendingExampleId.clear();
    if (announce)
        state.notifySuccess("新建空场景");
    return true;
}

bool EditorLayer::newSceneFromTemplate(const std::string& templateId)
{
    if (!state.documentWritable())
    {
        state.notify(LogEntry::Level::Warning, "播放中不能新建场景：先按 F7 停止");
        return false;
    }

    if (!state.services.scene)
        return false;

    std::string error;
    if (!editor::buildSceneFromTemplate(*state.services.scene, templateId, error))
    {
        state.notify(LogEntry::Level::Error, "[Editor] 模板新建失败：" + error);
        return false;
    }

    state.selection.clear();
    state.commands.clear();
    state.documentPath.clear();
    state.documentDirty = true;
    state.pendingExampleId.clear();
    const editor::SceneTemplateInfo* info = editor::findSceneTemplate(templateId);
    state.notifySuccess(std::string("从模板新建：") + (info != nullptr ? info->label : templateId));
    return true;
}

void EditorLayer::requestExample(const char* id)
{
    if (id == nullptr || !isKnownExampleId(id))
        return;
    state.pendingExampleId = id;
    requestDocumentAction(EditorState::PendingDocumentAction::Example);
}

bool EditorLayer::loadExample(const std::string& id)
{
    Scene* scene = state.services.scene;
    if (scene == nullptr || !isKnownExampleId(id))
    {
        state.notify(LogEntry::Level::Error, "示例加载失败：未知示例 " + id);
        return false;
    }

    // 运行模式下相机由角色接管、世界可能已被玩家改动；先回编辑模式。
    // setEditorMode 会把相机恢复到进入运行模式前的位姿，后面的预设再覆盖它。
    if (state.isRuntime())
        setEditorMode(EditorState::EditorMode::Edit);

    // 示例等同"打开一份新场景"，复用同一条新建路径；未保存确认已经在
    // requestDocumentAction 里做过。这里不播报"新建空场景"，
    // 免得和紧随其后的示例提示叠在一起。
    if (!newScene(false))
        return false;

    state.voxelWorld.clear();
    state.pendingTerrainBuild.clear();
    state.terrainCreatePending = false;
    state.terrainCreateWaitFrames = 0;
    state.selection.clear();
    state.commands.clear();

    const auto placeCamera = [scene](const glm::vec3& position, const glm::vec3& euler)
    {
        TransformComponent& camera = scene->getCameraTransform();
        camera.setTranslation(position);
        camera.setEuler(euler);
        camera.setScale(glm::vec3(1.0f));
        scene->markTransformDirty(scene->getCameraEntity());
    };
    constexpr float kPi = 3.14159265358979323846f;

    if (id == "voxel-glass" || id == "voxel-world")
    {
        const entt::entity world = scene->createVoxelWorld(20251104ull, 1, 0);
        if (world == entt::null)
        {
            state.notify(LogEntry::Level::Error, "示例加载失败：体素世界创建失败");
            return false;
        }
        state.voxelWorld = scene::EntityHandle(world);

        // 首轮体素网格是异步生成的：先等全部落地再摆玻璃/相机，否则
        // placeVoxelGlassDemo() 写入的玻璃会被仍在跑的旧作业用旧网格覆盖。
        scene->waitForVoxelBuilds();

        if (id == "voxel-glass")
        {
            const int32_t blocks = scene->placeVoxelGlassDemo(world);
            if (blocks <= 0)
            {
                state.notify(LogEntry::Level::Error, "示例加载失败：玻璃演示没有写入方块");
                return false;
            }
            placeCamera(glm::vec3(16.0f, 22.0f, 54.0f), glm::vec3(0.20f, kPi, 0.0f));
            char buffer[160];
            std::snprintf(buffer, sizeof(buffer), "示例：体素玻璃（%d 个方块，观察透明排序）", blocks);
            state.notifySuccess(buffer);
        }
        else
        {
            placeCamera(glm::vec3(16.0f, 46.0f, 118.0f), glm::vec3(0.42f, kPi, 0.0f));
            state.notifySuccess("示例：体素世界（3×3 chunk）");
        }
    }
    else if (id == "terrain")
    {
        // createTerrainFromUi 用相机前方定位地形中心，所以先把相机摆好；
        // 这里不用 requestTerrainCreate 的两帧延迟，否则示例会先显示一帧空场景。
        placeCamera(glm::vec3(0.0f, 760.0f, 3300.0f), glm::vec3(0.30f, kPi, 0.0f));
        if (createTerrainFromUi() == entt::null)
            return false;
        state.selection.clear();
        state.commands.clear();
    }
    else if (id == "streaming")
    {
        // 流送地形围绕相机做初始加载，相机必须在地形创建之前就位。
        placeCamera(glm::vec3(0.0f, 18.0f, 56.0f), glm::vec3(0.30f, kPi, 0.0f));

        terrain::TerrainConfig config;
        config.seed = 9001;
        config.resolutionX = 33;
        config.resolutionZ = 33;
        config.sizeX = 32.0f;
        config.sizeZ = 32.0f;
        config.heightScale = 12.0f;
        config.lodLevelCount = 3;
        config.skirtsEnabled = false;
        config.localColorRange = false;

        const entt::entity streaming = scene->createStreamingTerrain(
            config, 3, 4, "StreamingWorld（示例）");
        if (streaming == entt::null)
        {
            state.notify(LogEntry::Level::Error, "示例加载失败：流送地形创建失败");
            return false;
        }
        state.notifySuccess("示例：流送地形（移动相机时会继续加载周边 chunk）");
    }

    // 示例本身视为未修改文档：浏览时切换/新建不该反复弹"未保存"。
    state.documentDirty = false;
    state.transformRefreshPending = true;
    return true;
}

bool EditorLayer::saveScene()
{
    // 播放期间场景是运行期状态，写盘会把玩家跑出来的位姿存进文档。
    if (!state.documentWritable())
    {
        state.notify(LogEntry::Level::Warning, "播放中不写入文档：先按 F7 停止再保存");
        return false;
    }

    if (state.documentPath.empty())
        return saveSceneAs();

    if (!state.services.scene)
        return false;

    const scene::SceneDescription description = state.services.scene->captureDescription();
    std::string error;
    if (!SceneSerializer::saveToFile(description, state.documentPath, error))
    {
        state.notify(LogEntry::Level::Error, "保存失败：" + error);
        return false;
    }

    state.documentDirty = false;
    state.notifySuccess("已保存 " + state.documentPath);
    return true;
}

bool EditorLayer::saveSceneAs()
{
    if (!state.services.saveFileDialog)
        return false;

    const std::filesystem::path initialDirectory =
        std::filesystem::path(TINY_RESOURCE_DIR) / "Scenes";
    const std::string initialName = state.documentPath.empty()
        ? std::string("untitled.scene.json")
        : std::filesystem::path(state.documentPath).filename().string();
    const std::string path = state.services.saveFileDialog(
        "Tiny Engine Scene (*.scene.json)\0*.scene.json\0All Files (*.*)\0*.*\0",
        "Save Scene As", (initialDirectory / initialName).string());
    if (path.empty())
        return false;

    const std::string previousPath = state.documentPath;
    state.documentPath = std::filesystem::path(path).generic_string();
    if (!saveScene())
    {
        state.documentPath = previousPath;
        return false;
    }

    preferences.lastScenePath = state.documentPath;
    preferences.pushRecent(state.documentPath);
    state.recentScenes = preferences.recentScenes;
    preferencesDirty = true;
    preferencesSaveDelay = 0.0f;
    return true;
}

bool EditorLayer::openSceneDialog()
{
    if (!state.services.openFileDialog)
        return false;

    const std::string path = state.services.openFileDialog(
        "Tiny Engine Scene (*.scene.json)\0*.scene.json\0All Files (*.*)\0*.*\0",
        "Open Scene", (std::filesystem::path(TINY_RESOURCE_DIR) / "Scenes").string());
    if (path.empty())
        return false;

    return openScene(path);
}

bool EditorLayer::savePrefabFromSelection()
{
    if (!state.documentWritable())
    {
        state.notify(LogEntry::Level::Warning, "播放中不写入预制体：先按 F7 停止");
        return false;
    }
    if (!state.services.scene || !state.services.saveFileDialog)
        return false;

    const entt::entity root = state.selection.primary();
    if (root == entt::null)
    {
        state.notify(LogEntry::Level::Warning, "先选中一个实体，再保存为预制体");
        return false;
    }

    const std::string path = state.services.saveFileDialog(
        "Tiny Engine Prefab (*.prefab.json)\0*.prefab.json\0All Files (*.*)\0*.*\0",
        "Save Prefab As", {});
    if (path.empty())
        return false;

    std::string error;
    if (!prefab::save(*state.services.scene, root, path, error))
    {
        state.notify(LogEntry::Level::Error, "保存预制体失败：" + error);
        return false;
    }

    state.notifySuccess("已保存预制体 " + std::filesystem::path(path).filename().string());
    return true;
}

bool EditorLayer::instantiatePrefabDialog()
{
    if (!state.documentWritable())
    {
        state.notify(LogEntry::Level::Warning, "播放中不能实例化预制体：先按 F7 停止");
        return false;
    }
    if (!state.services.scene || !state.services.openFileDialog)
        return false;

    const std::string path = state.services.openFileDialog(
        "Tiny Engine Prefab (*.prefab.json)\0*.prefab.json\0All Files (*.*)\0*.*\0",
        "Instantiate Prefab", {});
    if (path.empty())
        return false;

    scene::SceneDescription description;
    std::string error;
    if (!prefab::load(path, description, error))
    {
        state.notify(LogEntry::Level::Error, "读取预制体失败：" + error);
        return false;
    }

    auto command = std::make_unique<InstantiatePrefabCommand>(
        *state.services.scene, description, entt::null);
    InstantiatePrefabCommand* raw = command.get();
    if (!raw->succeeded())
    {
        state.notify(LogEntry::Level::Error, "实例化失败：" + raw->errorMessage());
        return false;
    }

    const entt::entity root = raw->currentRoot();
    state.commands.execute(std::move(command));
    state.selection.select(root);
    state.markDirty();
    state.notifySuccess("已实例化预制体 " + std::filesystem::path(path).filename().string());
    return true;
}

bool EditorLayer::openScene(const std::string& path)
{
    std::string error;
    if (!loadSceneFromPath(path, error))
    {
        // B3：错误要同时进 Toast / 状态栏 / Console，并且留下重试入口（UX-17）。
        state.notify(LogEntry::Level::Error, "打开失败：" + error);
        state.failedOpenPath = path;
        state.failedOpenError = error;
        // 不在这里 OpenPopup：openScene 可能由启动参数在 ImGui 帧之外调用，
        // OpenPopup 必须在帧内。真正的弹窗由 drawOpenFailurePrompt 每帧检查。
        return false;
    }
    state.notifySuccess("已打开 " + path);
    return true;
}

bool EditorLayer::loadSceneFromPath(const std::string& path, std::string& errorMessage, bool recordRecent)
{
    if (!state.documentWritable())
    {
        errorMessage = "播放中不能打开场景：先按 F7 停止播放";
        return false;
    }

    if (!state.services.scene)
    {
        errorMessage = "no scene bound";
        return false;
    }

    const std::string normalizedPath = std::filesystem::path(path).generic_string();
    scene::SceneDescription description;
    if (!SceneSerializer::loadFromFile(normalizedPath, description, errorMessage))
        return false;

    if (!state.services.scene->buildFromDescription(description, errorMessage))
        return false;

    state.selection.clear();
    state.commands.clear();
    state.documentPath = normalizedPath;
    state.documentDirty = false;

    if (recordRecent)
    {
        preferences.lastScenePath = normalizedPath;
        preferences.pushRecent(normalizedPath);
        state.recentScenes = preferences.recentScenes;
        preferencesDirty = true;
        preferencesSaveDelay = 0.0f;
    }

    char buffer[512];
    std::snprintf(buffer, sizeof(buffer), "[Editor] loaded %d entities from %s",
                  static_cast<int>(description.entities.size()), path.c_str());
    state.pushLog(LogEntry::Level::Info, buffer);
    return true;
}

void EditorLayer::requestDocumentAction(EditorState::PendingDocumentAction action)
{
    if (action == EditorState::PendingDocumentAction::None)
        return;


    // 退出时自动保存当前场景，避免用户忘了按 Ctrl+S。
    // 保存失败或另存为对话框被取消时不退出，避免静默丢改动。
    if (action == EditorState::PendingDocumentAction::Exit &&
        state.documentDirty && state.documentWritable())
    {
        if (!saveScene())
            return;
    }

    if (!state.documentDirty || !state.documentWritable())
    {
        performDocumentAction(action);
        return;
    }

    state.pendingDocumentAction = action;
    unsavedPromptRequested = true;
}

void EditorLayer::requestOpenScene(const std::string& path)
{
    if (path.empty())
        return;

    if (!state.documentDirty || !state.documentWritable())
    {
        std::string error;
        if (!loadSceneFromPath(path, error))
            state.pushLog(LogEntry::Level::Error, "[Editor] open failed: " + error);
        return;
    }

    // 有未保存修改：记下目标，等用户在模态框里选完再打开。
    state.pendingDocumentPath = path;
    state.pendingDocumentAction = EditorState::PendingDocumentAction::Open;
    unsavedPromptRequested = true;
}

void EditorLayer::performDocumentAction(EditorState::PendingDocumentAction action)
{
    switch (action)
    {
    case EditorState::PendingDocumentAction::New:
        newScene();
        break;
    case EditorState::PendingDocumentAction::Open:
    {
        // 从 File -> Open Recent 进来时路径已经定了，不要再弹一次对话框。
        const std::string target = state.pendingDocumentPath;
        state.pendingDocumentPath.clear();
        if (target.empty())
        {
            openSceneDialog();
        }
        else
        {
            std::string error;
            if (!loadSceneFromPath(target, error))
                state.pushLog(LogEntry::Level::Error, "[Editor] open failed: " + error);
        }
        break;
    }
    case EditorState::PendingDocumentAction::Exit:
        savePreferences();
        if (state.services.requestExit)
            state.services.requestExit();
        break;
    case EditorState::PendingDocumentAction::Example:
    {
        const std::string id = state.pendingExampleId;
        state.pendingExampleId.clear();
        loadExample(id);
        break;
    }
    case EditorState::PendingDocumentAction::None:
        break;
    }
}

void EditorLayer::cancelPendingDocumentAction()
{
    state.pendingDocumentAction = EditorState::PendingDocumentAction::None;
    state.pendingExampleId.clear();
    unsavedPromptRequested = false;
}

void EditorLayer::requestRenameScene()
{
    if (state.documentPath.empty())
    {
        state.notify(LogEntry::Level::Warning, "当前场景还没有保存，先保存再重命名");
        return;
    }
    if (!state.documentWritable())
    {
        state.notify(LogEntry::Level::Warning, "播放中不能重命名场景：先按 F7 停止");
        return;
    }

    std::string name = std::filesystem::path(state.documentPath).filename().string();
    constexpr const char* kSceneSuffix = ".scene.json";
    constexpr size_t kSuffixLength = 11; // strlen(".scene.json")
    if (name.size() > kSuffixLength &&
        name.compare(name.size() - kSuffixLength, kSuffixLength, kSceneSuffix) == 0)
        name.resize(name.size() - kSuffixLength);

    std::snprintf(renameSceneBuffer, sizeof(renameSceneBuffer), "%s", name.c_str());
    renameSceneError.clear();
    renameSceneRequested = true;
}

bool EditorLayer::renameCurrentScene(const std::string& requestedName, std::string& errorMessage)
{
    std::string name = requestedName;
    const size_t first = name.find_first_not_of(" \t\r\n");
    const size_t last = name.find_last_not_of(" \t\r\n");
    if (first == std::string::npos)
    {
        errorMessage = "文件名不能为空";
        return false;
    }
    name = name.substr(first, last - first + 1);

    if (name == "." || name == "..")
    {
        errorMessage = "文件名不合法";
        return false;
    }
    if (name.find_first_of("\\/:*?\"<>|") != std::string::npos)
    {
        errorMessage = "文件名不能包含 \\ / : * ? \" < > |";
        return false;
    }

    constexpr const char* kSceneSuffix = ".scene.json";
    constexpr size_t kSuffixLength = 11;
    if (name.size() <= kSuffixLength ||
        name.compare(name.size() - kSuffixLength, kSuffixLength, kSceneSuffix) != 0)
        name += kSceneSuffix;

    if (state.documentPath.empty())
    {
        errorMessage = "当前场景还没有保存";
        return false;
    }
    if (!state.documentWritable())
    {
        errorMessage = "播放中不能重命名场景";
        return false;
    }

    const std::filesystem::path oldPath(state.documentPath);
    if (!std::filesystem::is_regular_file(oldPath))
    {
        // 路径存在但文件还没落盘：先保存一次，保证 rename 有源文件。
        if (!saveScene())
        {
            errorMessage = "当前场景保存失败，无法重命名";
            return false;
        }
    }
    else if (state.documentDirty && !saveScene())
    {
        errorMessage = "当前场景保存失败，无法重命名";
        return false;
    }

    const std::filesystem::path directory =
        std::filesystem::path(TINY_RESOURCE_DIR) / "Scenes";
    std::error_code directoryError;
    std::filesystem::create_directories(directory, directoryError);
    if (directoryError)
    {
        errorMessage = "无法创建场景目录：" + directoryError.message();
        return false;
    }

    const std::filesystem::path target = directory / name;
    if (target.lexically_normal() == oldPath.lexically_normal())
    {
        errorMessage = "文件名没有变化";
        return false;
    }

    std::error_code existsError;
    if (std::filesystem::exists(target, existsError))
    {
        errorMessage = "同名场景已存在：" + target.filename().string();
        return false;
    }

    std::error_code renameError;
    std::filesystem::rename(oldPath, target, renameError);
    if (renameError)
    {
        errorMessage = "重命名失败：" + renameError.message();
        return false;
    }

    state.documentPath = target.generic_string();
    preferences.lastScenePath = state.documentPath;

    auto& recent = preferences.recentScenes;
    recent.erase(std::remove(recent.begin(), recent.end(), oldPath.generic_string()), recent.end());
    preferences.pushRecent(state.documentPath);
    state.recentScenes = preferences.recentScenes;
    preferencesDirty = true;
    preferencesSaveDelay = 0.0f;
    savePreferences();
    updateWindowTitle();

    state.notifySuccess("场景已重命名为 " + target.filename().string());
    return true;
}

} // namespace editor
