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

#include "Editor/EditorLayerSupport.h"

namespace editor
{

using namespace detail;

void EditorLayer::setEditorMode(EditorState::EditorMode mode)
{
    if (state.mode == mode)
        return;
    state.mode = mode;
    if (mode == EditorState::EditorMode::Runtime)
    {
        // 运行模式不改数据也不改选中：把选中清掉，Inspector 自然变成空态。
        state.selection.clear();
        enterRuntimeMode();
        state.notify(LogEntry::Level::Info, "运行模式：左键挖方块 / 地形笔刷，右键放方块（F8 回编辑模式）");
    }
    else
    {
        exitRuntimeMode();
        state.notify(LogEntry::Level::Info, "编辑模式：左键选中、手柄拖拽、面板改参数");
    }
}

void EditorLayer::startInRuntimeMode()
{
    setEditorMode(EditorState::EditorMode::Runtime);
}

void EditorLayer::enterRuntimeMode()
{
    Scene* scene = state.services.scene;
    entt::registry* registry = state.services.registry;
    if (scene == nullptr || registry == nullptr || !state.runtimeCharacter.isNull())
        return;

    TransformComponent& camera = scene->getCameraTransform();
    state.runtimeSavedCameraPosition = camera.getTranslation();
    state.runtimeSavedCameraEuler = camera.getEuler();
    // 相机 euler 用的是弧度；runtimeYaw/runtimePitch 必须原样保存，
    // 不能再按“度”转一次，否则角度会缩小约 57 倍（W/S/A/D 全部反向）。
    state.runtimeYaw = camera.getEuler().y;
    state.runtimePitch = glm::clamp(camera.getEuler().x,
        -glm::radians(85.0f), glm::radians(85.0f));

    // 出生点优先取「相机视线打到地面的位置」，这样俯视地形/体素世界时
    // 角色会站进画面里，而不是落在镜头前方两米的空气里一路坠落。
    const float cosPitch = std::cos(state.runtimePitch);
    const glm::vec3 viewForward{
        std::sin(state.runtimeYaw) * cosPitch,
        -std::sin(state.runtimePitch),
        std::cos(state.runtimeYaw) * cosPitch
    };
    glm::vec3 spawn = camera.getTranslation() +
        glm::vec3(std::sin(state.runtimeYaw), 0.0f, std::cos(state.runtimeYaw)) * 2.0f;
    spawn.y -= 1.62f;
    bool spawnOnGround = false;
    for (float distance = 2.0f; distance <= 180.0f; distance += 1.0f)
    {
        const glm::vec3 probe = camera.getTranslation() + viewForward * distance;
        float ground = 0.0f;
        entt::entity groundEntity = entt::null;
        if (scene->sampleTerrainGroundHeightWorld(probe.x, probe.z, ground, &groundEntity) &&
            probe.y <= ground + 0.1f && probe.y >= ground - 6.0f)
        {
            spawn = glm::vec3(probe.x, ground, probe.z);
            spawnOnGround = true;
            break;
        }
    }
    if (!spawnOnGround)
    {
        float ground = 0.0f;
        entt::entity groundEntity = entt::null;
        if (scene->sampleTerrainGroundHeightWorld(spawn.x, spawn.z, ground, &groundEntity))
        {
            spawn.y = ground;
            spawnOnGround = true;
        }
    }

    state.runtimeCharacter = scene::EntityHandle(scene->createCharacterEntity("Runtime Player", spawn));
    // 初始朝向与进入运行模式时的视线一致，避免角色先面向镜头再被第一步转过去。
    registry->get<TransformComponent>(state.runtimeCharacter.entity()).setEuler(
        glm::vec3(0.0f, state.runtimeYaw, 0.0f));
    std::cout << "[Runtime] spawn=" << spawn.x << "," << spawn.y << "," << spawn.z
              << " onGround=" << (spawnOnGround ? 1 : 0) << std::endl;
    const bool modelAttached = scene->attachCharacterModel(
        state.runtimeCharacter.entity(),
        std::string(TINY_RESOURCE_DIR) + "Models/Character/Character.glb",
        0.5f);
    state.notify(LogEntry::Level::Info,
        modelAttached
            ? "运行模式：WASD 走、Shift 跑、空格跳、中键拖动看、左键挖 / 右键放（F8 回编辑）"
            : "运行模式：角色模型加载失败，使用空控制器（WASD 走、空格跳、F8 回编辑）");
}

void EditorLayer::exitRuntimeMode()
{
    Scene* scene = state.services.scene;
    entt::registry* registry = state.services.registry;
    if (scene == nullptr || registry == nullptr)
        return;

    if (!state.runtimeCharacter.isNull() && registry->valid(state.runtimeCharacter.entity()))
        scene->destroyEntity(state.runtimeCharacter.entity());
    state.runtimeCharacter.clear();

    TransformComponent& camera = scene->getCameraTransform();
    camera.setTranslation(state.runtimeSavedCameraPosition);
    camera.setEuler(state.runtimeSavedCameraEuler);
    scene->markTransformDirty(scene->getCameraEntity());
}

void EditorLayer::applyRuntimeCameraPose()
{
    Scene* scene = state.services.scene;
    entt::registry* registry = state.services.registry;
    if (scene == nullptr || registry == nullptr || state.runtimeCharacter.isNull() ||
        !registry->valid(state.runtimeCharacter.entity()))
        return;

    const TransformComponent* feet = registry->try_get<TransformComponent>(state.runtimeCharacter.entity());
    if (feet == nullptr)
        return;

    // 第三人称：相机沿“视线反方向”退到角色身后，焦点在胸口高度。
    // 引擎相机的前方是 +w = (sin(yaw)cos(pitch), -sin(pitch), cos(yaw)cos(pitch))，
    // pitch 为正表示向下看。
    // M1-D3c：相机必须跟"正在渲染的那一帧"的角色位置走。
    // 角色网格是按 alpha 在上一 tick 与当前 tick 之间插值的，而这里原来直接读
    // TransformComponent（当前 tick 的最终位置）—— 两者最多差一个 tick 的位移
    // （6 m/s 时约 10cm）。每个 tick 相机会先跳到终点、再等网格追上来，画面上
    // 就是角色在相机焦点前后高频抖动。改用同一套插值结果后角色相对相机恒定。
    glm::vec3 feetPosition = feet->getTranslation();
    if (const auto* feetWorld = registry->try_get<WorldTransformComponent>(state.runtimeCharacter.entity());
        feetWorld != nullptr)
    {
        const float alpha = scene->renderInterpolationAlpha();
        if (scene::shouldInterpolateTransform(*feetWorld, alpha, scene->simulationTick()))
        {
            feetPosition = glm::vec3(scene::interpolateTransform(
                feetWorld->previousMatrix, feetWorld->matrix, alpha)[3]);
        }
    }
    const glm::vec3 focus = feetPosition + glm::vec3(0.0f, 1.25f, 0.0f);
    const float cosPitch = std::cos(state.runtimePitch);
    const glm::vec3 viewForward{
        std::sin(state.runtimeYaw) * cosPitch,
        -std::sin(state.runtimePitch),
        std::cos(state.runtimeYaw) * cosPitch
    };
    glm::vec3 cameraPosition = focus - viewForward * 4.0f;
    cameraPosition.y = std::max(cameraPosition.y, feetPosition.y + 0.6f);

    TransformComponent& camera = scene->getCameraTransform();
    camera.setTranslation(cameraPosition);
    camera.setEuler(glm::vec3(state.runtimePitch, state.runtimeYaw, 0.0f));
    scene->markTransformDirty(scene->getCameraEntity());
}

void EditorLayer::updateRuntimeMode(float dt)
{
    Scene* scene = state.services.scene;
    entt::registry* registry = state.services.registry;
    if (!state.isRuntime() || scene == nullptr || registry == nullptr ||
        state.runtimeCharacter.isNull() || !registry->valid(state.runtimeCharacter.entity()) ||
        dt <= 0.0f)
        return;

    ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f))
    {
        // 与 CameraController 保持同一套符号：dx 向右转，dy 向下看。
        state.runtimeYaw += io.MouseDelta.x * 0.01f;
        state.runtimePitch = glm::clamp(state.runtimePitch + io.MouseDelta.y * 0.01f,
            -glm::radians(85.0f), glm::radians(85.0f));
    }

    glm::vec3 move{ 0.0f };
    if (!io.WantTextInput)
    {
        const glm::vec3 forward{ std::sin(state.runtimeYaw), 0.0f, std::cos(state.runtimeYaw) };
        const glm::vec3 right{ std::cos(state.runtimeYaw), 0.0f, -std::sin(state.runtimeYaw) };
        if (ImGui::IsKeyDown(ImGuiKey_W)) move += forward;
        if (ImGui::IsKeyDown(ImGuiKey_S)) move -= forward;
        if (ImGui::IsKeyDown(ImGuiKey_D)) move += right;
        if (ImGui::IsKeyDown(ImGuiKey_A)) move -= right;
    }

    const bool jump = !io.WantTextInput && ImGui::IsKeyDown(ImGuiKey_Space);
    // Win32/远程桌面下 Shift 可能只上报通用修饰键，不一定落到 LeftShift/RightShift
    // 两个具体键上，所以 io.KeyShift 也要认。
    const bool sprint = !io.WantTextInput &&
        (io.KeyShift || ImGui::IsKeyDown(ImGuiKey_LeftShift) ||
         ImGui::IsKeyDown(ImGuiKey_RightShift));
    // M1-C1b：与播放态同一套时钟；鼠标转向仍按帧更新（相机不进 tick）。
    scene::InputCmd cmd;
    cmd.moveWorld = move;
    cmd.jump = jump;
    cmd.sprint = sprint;

    const float speedMultiplier = sprint ? 1.35f : 0.55f;
    CharacterMoveResult result;
    simulationClock.advance(dt, cmd,
        [&](const scene::InputCmd& current, float fixedDt)
        {
            if (scene->updateCharacterController(state.runtimeCharacter.entity(), current.moveWorld,
                                                 current.jump, fixedDt, result, speedMultiplier))
                state.transformRefreshPending = true;
            replayRecorder.record(current);
            scene->stepSimulation(fixedDt);
        });

    // C1c：运行模式同样把插值权重交给渲染侧。
    scene->setRenderInterpolationAlpha(simulationClock.tick() > 0 ? simulationClock.alpha() : 0.0f);

    applyRuntimeCameraPose();

    static std::string lastRuntimeClip;
    const auto* animation = registry->try_get<CharacterAnimationComponent>(state.runtimeCharacter.entity());
    if (animation != nullptr && animation->currentClipName != lastRuntimeClip)
    {
        lastRuntimeClip = animation->currentClipName;
        const glm::vec3 feet = registry->get<TransformComponent>(state.runtimeCharacter.entity()).getTranslation();
        std::cout << "[Runtime] clip=" << lastRuntimeClip
                  << " feet=" << feet.x << "," << feet.y << "," << feet.z
                  << " grounded=" << (result.grounded ? 1 : 0) << "\n";
    }
}

void EditorLayer::enterPlay()
{
    if (!state.services.scene || state.playState != PlayState::Editing)
        return;

    // 播放前必须先把"未保存的修改"落进快照，否则 Stop 会丢改动
    replayRecorder.clear();
    state.playSnapshot = state.services.scene->captureDescription();
    state.hasPlaySnapshot = true;
    state.playState = PlayState::Playing;
    simulationClock.reset();
    state.commands.clear();          // 运行期的操作不该能撤销回编辑态
    state.notify(LogEntry::Level::Info, "开始播放（F7 停止并恢复）");
}

void EditorLayer::pausePlay()
{
    if (state.playState != PlayState::Playing)
        return;
    state.playState = PlayState::Paused;
    simulationClock.reset();          // 决策 5：暂停清空 accumulator，恢复后不追帧
    // C1c：暂停后姿态不再变化，插值权重必须归零，否则会停在两个 tick 中间。
    if (state.services.scene != nullptr)
        state.services.scene->setRenderInterpolationAlpha(0.0f);
    state.pushLog(LogEntry::Level::Info, "[Editor] paused");
}

void EditorLayer::resumePlay()
{
    if (state.playState != PlayState::Paused)
        return;
    state.playState = PlayState::Playing;
    simulationClock.reset();
    state.pushLog(LogEntry::Level::Info, "[Editor] resumed");
}

void EditorLayer::stopPlay()
{
    if (state.playState == PlayState::Editing)
        return;

    if (state.hasPlaySnapshot && state.services.scene)
    {
        std::string error;
        if (!state.services.scene->buildFromDescription(state.playSnapshot, error))
            state.pushLog(LogEntry::Level::Error, "[Editor] stop failed to restore: " + error);
    }

    simulationClock.reset();
    // 回到编辑态：把播放期间起的声音停掉，避免循环音在编辑态继续响。
    audio::AudioService::instance().stopAll();

    // D2：这一局吃了哪些输入、最终状态哈希是什么 —— 同样的操作跑两遍，哈希应当相同。
    std::cout << "[Sim] replay | ticks=" << replayRecorder.size() << " hash=0x" << std::hex
              << replayRecorder.hash() << std::dec << '\n';
    state.hasPlaySnapshot = false;
    state.playSnapshot = scene::SceneDescription{};
    state.playState = PlayState::Editing;
    // C1c：回到编辑态后渲染必须用精确姿态（回归基线依赖这一点）。
    if (state.services.scene != nullptr)
        state.services.scene->setRenderInterpolationAlpha(0.0f);
    state.selection.clear();
    state.commands.clear();
    state.notifySuccess("已停止播放，场景已恢复");
}

} // namespace editor
