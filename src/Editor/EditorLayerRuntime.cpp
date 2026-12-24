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
#include "Scene/SceneComponents.h"
#include "Gameplay/Gameplay.h"
#include "Gameplay/Combat.h"
#include "Render/PondGenerator.h"
#include "Core/CVar.h"
#include "Core/Material.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <GLFW/glfw3.h>
#include "AssetPaths.h"
#include <iostream>
#include <cmath>
#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

#include "Editor/EditorLayerSupport.h"

namespace editor
{

using namespace detail;

namespace
{
// 决策 260：ImGui 的 GLFW 后端把 GLFWwindow* 存在 BackendPlatformUserData 指向的
// ImGui_ImplGlfw_Data 里（第一个成员 Context、第二个成员 Window，见
// 3rdParty/imgui/backends/imgui_impl_glfw.cpp:239-242）。这里只读这两个指针来开关鼠标
// 捕获（GLFW_CURSOR_DISABLED / GLFW_CURSOR_NORMAL），避免为一个 glfwSetInputMode 改第三方后端。
struct ImGuiGlfwWindowShim
{
    ImGuiContext* context;
    GLFWwindow* window;
};

GLFWwindow* runtimeGlfwWindow()
{
    void* raw = ImGui::GetIO().BackendPlatformUserData;
    return raw != nullptr ? reinterpret_cast<ImGuiGlfwWindowShim*>(raw)->window : nullptr;
}

// 决策 260（修正十三）：原始鼠标输入开关（r.combat.rawMouse，默认开）。
// 走 WM_INPUT 的相对计数后，位移不再受 Windows「指针速度」与「提高指针精确度」指针加速影响，
// 也不会被屏幕边缘 / 每帧回中截断——这是 FPS 鼠标手感的根基（GLFW 3.4 在 Win32 上恒支持）。
bool combatRawMouseByCvar()
{
    return tiny::cvar::Registry::instance().getBool("r.combat.rawMouse");
}

// 决策 260（修正十三）：按「捕获 + raw」开关光标模式。GLFW 规定进入 GLFW_CURSOR_DISABLED 时
// 若 window->rawMouseMotion 已为 TRUE 才会注册 WM_INPUT（3rdParty/glfw/src/win32_window.c 的
// _glfwSetCursorModeWin32），所以 RAW 必须先于 CURSOR 设置；释放时先关 raw 再放开光标。
void captureRuntimeMouse(bool captured)
{
    GLFWwindow* window = runtimeGlfwWindow();
    if (window == nullptr)
        return;
    const bool rawSupported = glfwRawMouseMotionSupported() == GLFW_TRUE;
    const bool raw = captured && rawSupported && combatRawMouseByCvar();
    if (rawSupported && glfwGetInputMode(window, GLFW_RAW_MOUSE_MOTION) != (raw ? GLFW_TRUE : GLFW_FALSE))
        glfwSetInputMode(window, GLFW_RAW_MOUSE_MOTION, raw ? GLFW_TRUE : GLFW_FALSE);
    glfwSetInputMode(window, GLFW_CURSOR, captured ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
}

// 决策 260（修正三）：运行模式鼠标捕获的每帧兜底。枪战运行期间光标必须是 GLFW_CURSOR_DISABLED；
// 一旦被别的代码（ImGui 后端、窗口焦点切换、相机控制器）改回 NORMAL，立刻纠正回来。
// 决策 260（修正十三）：同时兜底 raw mouse motion（演示模式 / 窗口失焦恢复后可能被 GLFW 改掉）。
void ensureRuntimeMouseCaptured(bool captured)
{
    GLFWwindow* window = runtimeGlfwWindow();
    if (window == nullptr)
        return;
    const bool rawSupported = glfwRawMouseMotionSupported() == GLFW_TRUE;
    const bool raw = captured && rawSupported && combatRawMouseByCvar();
    const int wantRaw = raw ? GLFW_TRUE : GLFW_FALSE;
    if (rawSupported && glfwGetInputMode(window, GLFW_RAW_MOUSE_MOTION) != wantRaw)
        glfwSetInputMode(window, GLFW_RAW_MOUSE_MOTION, wantRaw);
    const int want = captured ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL;
    if (glfwGetInputMode(window, GLFW_CURSOR) != want)
        glfwSetInputMode(window, GLFW_CURSOR, want);
}

bool combatEnabledByCvar()
{
    return tiny::cvar::Registry::instance().getBool("r.combat.enabled");
}

bool combatDemoByCvar()
{
    return tiny::cvar::Registry::instance().getBool("r.combat.demo");
}

// 决策 260（修正四）：仅截图 / 回归用——强制按住右键精确瞄准（r.combat.demoAim=1）。
bool combatDemoAimByCvar()
{
    return tiny::cvar::Registry::instance().getIntOr("r.combat.demoAim", 0) != 0;
}

// 决策 260（修正十四）：仅截图 / 回归用——跳跃脚本（r.combat.demoJump=1，见 updateRuntimeMode）。
bool combatDemoJumpByCvar()
{
    return tiny::cvar::Registry::instance().getBool("r.combat.demoJump");
}

// 决策 260（修正十八）：仅截图 / 回归用——强制自由视角（角色观察相机，r.combat.freeCamera=1）。
bool combatFreeCameraByCvar()
{
    return tiny::cvar::Registry::instance().getBool("r.combat.freeCamera");
}

// 与 Combat 的散布角同一口径的屏幕像素半径（按 60° 垂直 FOV 近似）。
float spreadRadiusPixels(float spreadDeg, float viewportHeight)
{
    const float halfFov = glm::radians(30.0f);
    return std::tan(glm::radians(std::max(0.0f, spreadDeg))) *
        (viewportHeight * 0.5f / std::tan(halfFov));
}
} // namespace

void EditorLayer::setEditorMode(EditorState::EditorMode mode)
{
    if (state.mode == mode)
        return;
    state.mode = mode;
    if (mode == EditorState::EditorMode::Runtime)
    {
        state.selection.clear();
        enterRuntimeMode();
        if (state.runtimeCombatActive)
        {
            state.notify(LogEntry::Level::Info,
                "枪战模式：鼠标瞄准、左键射击、右键精确瞄准、R 换弹、1-6 / 滚轮切枪、V 切换视角、Tab 释放鼠标、F8 回编辑");
        }
        else
        {
            state.notify(LogEntry::Level::Info, "运行模式：左键挖方块 / 地形笔刷，右键放方块（F8 回编辑模式）");
        }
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

namespace
{
// 决策 260：从 from 出发螺旋向外找最近的一块「不在池塘水面内」的干燥地面（地形采样成功、高度差 < 8 m）。
bool relocateRuntimeSpawnOffWater(Scene* scene, const glm::vec3& from, glm::vec3& outSpawn)
{
    if (scene == nullptr)
        return false;
    const float startY = from.y;
    for (float radius = 2.0f; radius <= 90.0f; radius += 2.0f)
    {
        const int steps = std::max(8, static_cast<int>(radius));
        for (int k = 0; k < steps; ++k)
        {
            const float a = static_cast<float>(k) *
                            (6.28318530717958647692f / static_cast<float>(steps));
            const float x = from.x + std::sin(a) * radius;
            const float z = from.z + std::cos(a) * radius;
            if (pond::isInPondWater(x, z))
                continue;
            float g = 0.0f;
            entt::entity ge = entt::null;
            if (!scene->sampleTerrainGroundHeightWorld(x, z, g, &ge))
                continue;
            if (std::abs(g - startY) > 8.0f)
                continue;
            outSpawn = glm::vec3(x, g, z);
            return true;
        }
    }
    return false;
}
} // namespace

void EditorLayer::enterRuntimeMode()
{
    Scene* scene = state.services.scene;
    entt::registry* registry = state.services.registry;
    if (scene == nullptr || registry == nullptr || !state.runtimeCharacter.isNull())
        return;

    // 运行时把编辑器面板收起来，只留视口、工具栏与玩法 HUD，让湖景 / 天气铺满窗口。
    runtimeSavedPanelVisibility.clear();
    runtimeSavedPanelVisibility.reserve(panels.size());
    for (auto& panel : panels)
    {
        runtimeSavedPanelVisibility.push_back(panel->visible);
        if (std::string(panel->name()) != "Viewport")
            panel->visible = false;
    }

    // 决策 260（修正三）：运行时相机由本文件接管，编辑器相机控制器不再碰光标模式。
    scene->getCameraController().externalCursorControl = true;

    TransformComponent& camera = scene->getCameraTransform();
    state.runtimeSavedCameraPosition = camera.getTranslation();
    state.runtimeSavedCameraEuler = camera.getEuler();
    state.runtimeSavedCameraFovDegrees = scene->getCameraFovDegrees();
    // 相机 euler 用的是弧度；runtimeYaw/runtimePitch 必须原样保存。
    state.runtimeYaw = camera.getEuler().y;
    state.runtimePitch = glm::clamp(camera.getEuler().x,
        -glm::radians(85.0f), glm::radians(85.0f));
    // 决策 260（修正十八）：自由视角状态复位（每次进入运行模式都从普通机位开始；r.combat.freeCamera 可强制开启）。
    state.runtimeFreeCamera = false;
    state.runtimeFreeYawOffset = 0.0f;
    state.runtimeFreePitchOffset = 0.0f;
    state.runtimeFreeDistance = 3.0f;
    state.runtimeFreeRestoreFirstPerson = false;

    // 出生点优先取「相机视线打到地面的位置」。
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

    // 决策 260：枪战模式下玩家不能出生在湖里（相机视线落在池塘水面时，地面采样点在水下）。
    // 池塘盆地表由 PondPass 在第一帧渲染后才登记，这里查不到时把修正延后给 updateRuntimeMode。
    state.runtimeSpawnFixPending = false;
    if (combatEnabledByCvar() && gameplayPtr != nullptr)
    {
        if (pond::hasRuntimeBasins())
        {
            if (pond::isInPondWater(spawn.x, spawn.z))
            {
                glm::vec3 fixed = spawn;
                if (relocateRuntimeSpawnOffWater(scene, spawn, fixed))
                {
                    spawn = fixed;
                    std::cout << "[Runtime] spawn relocated off water | spawn=" << spawn.x << "," << spawn.y << ","
                              << spawn.z << "\n";
                }
            }
        }
        else
        {
            state.runtimeSpawnFixPending = true;
        }
    }

    state.runtimeCharacter = scene::EntityHandle(scene->createCharacterEntity("Runtime Player", spawn));
    registry->get<TransformComponent>(state.runtimeCharacter.entity()).setEuler(
        glm::vec3(0.0f, state.runtimeYaw, 0.0f));
    std::cout << "[Runtime] spawn=" << spawn.x << "," << spawn.y << "," << spawn.z
              << " onGround=" << (spawnOnGround ? 1 : 0) << std::endl;
    state.runtimeCombatActive = false;
    state.runtimeMouseCaptured = false;
    if (gameplayPtr != nullptr)
    {
        gameplayPtr->resetProgress(*scene, spawn);
        gameplayPtr->setRuntimeActive(true);
    }

    // 决策 260（修正十五）：枪战模组 —— 玩家改用资源更细腻、动作更丰富的 Quaternius Superhero_Male（Hero.glb，CC0，
    // UAL1/UAL2 共 67 个 clip：待机 / 行走 / 冲刺 / 起跳 / 滞空 / 落地 / 持枪 / 受击 / 死亡…）；Soldier.glb 留给小怪敌兵。
    // 模型或枪械加载失败时退回原来的探索模式（Character.glb + 体素挖放）。
    bool combatStarted = false;
    bool modelAttached = false;
    if (combatEnabledByCvar() && gameplayPtr != nullptr)
    {
        modelAttached = scene->attachCharacterModel(
            state.runtimeCharacter.entity(),
            std::string(TINY_RESOURCE_DIR) + "Models/Character/Hero.glb",
            1.0f);
        if (modelAttached)
        {
            gameplayPtr->combat().setMouseCaptured(true);
            combatStarted = gameplayPtr->combat().begin(
                *scene, state.runtimeCharacter.entity(), spawn, state.runtimeYaw);
            if (combatStarted)
            {
                state.runtimeCombatActive = true;
                state.runtimeMouseCaptured = true;
                state.runtimeMouseLookLatched = false;
                state.runtimeCameraFeetYInit = false;
                captureRuntimeMouse(true);
            }
            else
            {
                gameplayPtr->combat().end(*scene);
            }
        }
    }
    if (!combatStarted)
    {
        modelAttached = scene->attachCharacterModel(
            state.runtimeCharacter.entity(),
            std::string(TINY_RESOURCE_DIR) + "Models/Character/Character.glb",
            0.5f);
    }
    std::cout << "[Runtime] combat=" << (combatStarted ? 1 : 0)
              << " model=" << (modelAttached ? 1 : 0)
              << " mouseCaptured=" << (state.runtimeMouseCaptured ? 1 : 0) << std::endl;
    state.notify(LogEntry::Level::Info,
        combatStarted
            ? "枪战模式：左键射击、右键瞄准、R 换弹、1-6 切枪、V 切换视角、C 自由视角、Tab 释放鼠标、F8 回编辑"
            : (modelAttached
                ? "运行模式：WASD 走、Shift 跑、空格跳、中键拖动看、C 自由视角、左键挖 / 右键放（F8 回编辑）"
                : "运行模式：角色模型加载失败，使用空控制器（WASD 走、空格跳、F8 回编辑）"));
}

void EditorLayer::exitRuntimeMode()
{
    Scene* scene = state.services.scene;
    entt::registry* registry = state.services.registry;
    if (scene == nullptr || registry == nullptr)
        return;

    if (runtimeSavedPanelVisibility.size() == panels.size())
    {
        for (size_t i = 0; i < panels.size(); ++i)
            panels[i]->visible = runtimeSavedPanelVisibility[i];
    }
    runtimeSavedPanelVisibility.clear();

    // 先收枪战（销毁敌兵 / 武器实体 / 清空效果），再销毁玩家角色。
    if (gameplayPtr != nullptr)
    {
        if (state.runtimeCombatActive || gameplayPtr->combat().active())
            gameplayPtr->combat().end(*scene);
        gameplayPtr->setRuntimeActive(false);
    }
    if (state.runtimeMouseCaptured)
        captureRuntimeMouse(false);
    state.runtimeMouseCaptured = false;
    state.runtimeMouseLookLatched = false;
    state.runtimeCameraFeetYInit = false;
    state.runtimeFreeCamera = false;
    state.runtimeFreeYawOffset = 0.0f;
    state.runtimeFreePitchOffset = 0.0f;
    state.runtimeFreeDistance = 3.0f;
    state.runtimeFreeRestoreFirstPerson = false;
    scene->getCameraController().externalCursorControl = false;
    state.runtimeCombatActive = false;

    if (!state.runtimeCharacter.isNull() && registry->valid(state.runtimeCharacter.entity()))
        scene->destroyEntity(state.runtimeCharacter.entity());
    state.runtimeCharacter.clear();

    TransformComponent& camera = scene->getCameraTransform();
    camera.setTranslation(state.runtimeSavedCameraPosition);
    camera.setEuler(state.runtimeSavedCameraEuler);
    // 决策 260（修正四）：还原进入运行模式前的相机 FOV（精确瞄准会临时收窄 FOV）。
    scene->setCameraFovDegrees(state.runtimeSavedCameraFovDegrees);
    scene->setCameraNearOverride(0.0f);
    scene->markTransformDirty(scene->getCameraEntity());
}

namespace
{
// 决策 260（修正十八）：正常第三人称越肩机位（从 applyRuntimeCameraPose 抽出）。自由视角下 scene 相机只是观察机位，
// 但 Combat 仍需要「玩家相机」（开火起点 / 枪口火光位置），这里给回正常越肩机位，保证开火判定与平时一致。
glm::vec3 thirdPersonRigPosition(const EditorState& state, const gameplay::Combat& combat,
                                 const glm::vec3& feetPosition)
{
    glm::vec3 cameraFeet = feetPosition;
    if (state.runtimeCameraFeetYInit)
        cameraFeet.y = state.runtimeCameraFeetY;
    const glm::vec3 focus = cameraFeet + glm::vec3(0.0f, 1.25f, 0.0f);
    const float viewYaw = state.runtimeYaw + glm::radians(combat.viewRecoilYawDeg());
    const float viewPitch = state.runtimePitch - glm::radians(combat.viewRecoilPitchDeg());
    const float cosPitch = std::cos(viewPitch);
    const glm::vec3 viewForward{
        std::sin(viewYaw) * cosPitch,
        -std::sin(viewPitch),
        std::cos(viewYaw) * cosPitch
    };
    const float aim = combat.aimAmount();
    const glm::vec3 rightAxis{ std::cos(viewYaw), 0.0f, -std::sin(viewYaw) };
    glm::vec3 position = focus - viewForward * (3.0f - 0.7f * aim) +
        rightAxis * (0.58f + 0.14f * aim) + glm::vec3(0.0f, 0.40f + 0.10f * aim, 0.0f);
    position.y += combat.cameraDipMetres();
    position.y = std::max(position.y, cameraFeet.y + 0.6f);
    return position;
}
} // namespace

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

    // 第三人称相机：取"正在渲染的那一帧"的角色位置（按插值权重），焦点在胸口高度。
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
    // 决策 260：枪战时在瞄准角上叠加视觉后坐力，并把相机从正后方改为越肩（瞄准时拉近贴肩）。
    const gameplay::Combat* combat = (gameplayPtr != nullptr && state.runtimeCombatActive)
        ? &gameplayPtr->combat() : nullptr;
    // 决策 260（修正十四）：第三人称相机的竖直锚点改用「阻尼后的脚底高度」（由 updateRuntimeMode 每帧推进）：
    // 角色起跳 0.47 s 的滞空里相机竖直方向只慢半拍跟上，人物在画面里真的离地再落下；水平方向仍刚性跟随。
    glm::vec3 cameraFeet = feetPosition;
    const bool thirdPersonRigidY = combat != nullptr && combat->firstPerson();
    if (!thirdPersonRigidY && state.runtimeCameraFeetYInit)
        cameraFeet.y = state.runtimeCameraFeetY;
    const glm::vec3 focus = cameraFeet + glm::vec3(0.0f, 1.25f, 0.0f);
    float viewYaw = state.runtimeYaw;
    float viewPitch = state.runtimePitch;
    if (combat != nullptr)
    {
        viewYaw += glm::radians(combat->viewRecoilYawDeg());
        viewPitch -= glm::radians(combat->viewRecoilPitchDeg());
    }
    const float cosPitch = std::cos(viewPitch);
    const glm::vec3 viewForward{
        std::sin(viewYaw) * cosPitch,
        -std::sin(viewPitch),
        std::cos(viewYaw) * cosPitch
    };

    // 决策 260（修正十八）：自由视角（角色观察相机）优先于所有运行机位——绕玩家胸口做轨道环绕：
    // 环绕角 = 玩家瞄准朝向 + 偏移（0 = 正后方，180° = 正前方面对面）；焦点用未阻尼的脚底高度（跳跃时角色真的离地）。
    const bool freeCameraCvar = combat != nullptr && combatFreeCameraByCvar();
    const bool freeCamera = state.runtimeFreeCamera || freeCameraCvar;
    glm::vec3 cameraPosition;
    if (freeCamera)
    {
        float yawOffset = state.runtimeFreeYawOffset;
        float pitchOffset = state.runtimeFreePitchOffset;
        float distance = state.runtimeFreeDistance;
        if (freeCameraCvar)
        {
            const auto& cvarRegistry = tiny::cvar::Registry::instance();
            yawOffset = glm::radians(cvarRegistry.getFloat("r.combat.freeCameraYaw"));
            pitchOffset = glm::radians(cvarRegistry.getFloat("r.combat.freeCameraPitch"));
            distance = cvarRegistry.getFloat("r.combat.freeCameraDistance");
        }
        const float freeYaw = state.runtimeYaw + yawOffset;
        const float freePitch = glm::clamp(state.runtimePitch + pitchOffset,
            -glm::radians(85.0f), glm::radians(85.0f));
        const float freeCos = std::cos(freePitch);
        const glm::vec3 orbitForward{
            std::sin(freeYaw) * freeCos, -std::sin(freePitch), std::cos(freeYaw) * freeCos };
        const glm::vec3 orbitFocus = feetPosition + glm::vec3(0.0f, 1.05f, 0.0f);
        cameraPosition = orbitFocus - orbitForward * glm::clamp(distance, 0.5f, 14.0f);
        cameraPosition.y = std::max(cameraPosition.y, feetPosition.y + 0.15f);
        viewYaw = freeYaw;
        viewPitch = freePitch;
    }
    else if (combat != nullptr && combat->firstPerson())
    {
        // 决策 260（第一人称）：相机在角色眼睛位置并略向前挪出脸部（角色本体在相机后方，不会被看到），
        // 枪与双臂由 Combat 在相机坐标系里摆放。
        // 决策 260（修正四）：眼高 1.70 → 1.66（肩膀在 1.37 m，降低 4 cm 换手臂更大的水平可及范围）；
        // 再叠加上落地下沉与步伐 bob（Combat 按当前动作算好的米数）。
        const glm::vec3 flatForward{ std::sin(viewYaw), 0.0f, std::cos(viewYaw) };
        cameraPosition = feetPosition + glm::vec3(0.0f, 1.66f, 0.0f) + flatForward * 0.14f;
        cameraPosition.y += combat->cameraDipMetres();
    }
    else if (combat != nullptr)
    {
        // 决策 260（修正三 / 修正四）：第三人称越肩机位——常态距角色 3.0 m；瞄准时拉近到 2.3 m 并再向右让 0.16 m、抬高 0.08 m，
        // 枪挂在解剖学右肩、机位偏右才能在越肩视角里看到枪身与准星的关系（公式见 thirdPersonRigPosition）。
        cameraPosition = thirdPersonRigPosition(state, *combat, feetPosition);
    }
    else
    {
        cameraPosition = focus - viewForward * 4.0f;
    }
    if (!freeCamera)
    {
        cameraPosition.y = std::max(cameraPosition.y,
            (combat != nullptr && combat->firstPerson() ? feetPosition.y : cameraFeet.y) + 0.6f);
    }

    // 决策 260（修正四）：精确瞄准时收窄 FOV（铁瞄放大）；退出枪战 / 离开运行模式时恢复进入前的 FOV。
    // 决策 260（修正十八）：自由视角是观察相机，不随瞄准收窄 FOV（保持进入运行模式时的 FOV）。
    if (combat != nullptr && !freeCamera)
        scene->setCameraFovDegrees(state.runtimeSavedCameraFovDegrees * combat->cameraFovScale());
    else
        scene->setCameraFovDegrees(state.runtimeSavedCameraFovDegrees);
    // 决策 260（修正十一）：第一人称持枪时近裁剪面上限收到 0.03 m——枪的照门 / 机匣离眼睛只有 0.1~0.2 m，
    // 大世界地形的自动近面（0.1~2 m）会把机械瞄具整个切掉。第三人称 / 编辑器仍用自动值。
    // 决策 260（修正十八）：自由视角可贴近到 0.5 m 拍特写，近裁剪面上限收到 0.05 m 防裁切。
    scene->setCameraNearOverride(freeCamera ? 0.05f
        : ((combat != nullptr && combat->firstPerson()) ? 0.03f : 0.0f));

    TransformComponent& camera = scene->getCameraTransform();
    camera.setTranslation(cameraPosition);
    camera.setEuler(glm::vec3(viewPitch, viewYaw, 0.0f));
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
    gameplay::Combat* combat = (gameplayPtr != nullptr && state.runtimeCombatActive)
        ? &gameplayPtr->combat() : nullptr;
    const bool demo = combat != nullptr && combatDemoByCvar();
    // 决策 260（修正十八）：自由视角（角色观察相机）——C 键开关或 r.combat.freeCamera=1 强制。
    const bool freeCameraCvar = combat != nullptr && combatFreeCameraByCvar();
    bool freeCam = state.runtimeFreeCamera || freeCameraCvar;
    // 决策 260（修正十八）：r.combat.freeCamera=1 强制自由视角时同样先把第一人称切回第三人称（否则只渲染 viewmodel 手臂）。
    if (freeCameraCvar && combat->firstPerson())
    {
        state.runtimeFreeRestoreFirstPerson = true;
        combat->setFirstPerson(false);
    }
    // 决策 260（修正十四）：r.combat.demoJump=1 —— 演示 / 回归用跳跃脚本：固定 1/60 s 步进（与帧率解耦，
    // --screenshot-frame N 就对应第 N 个 tick），每 36 tick 在 tick 12 自动起跳一次（腾空约 28 tick、着地 8 tick 后再跳），
    // 用来在无人值守截图里拍第三人称腾空 / 落地相位。
    const bool demoJump = combatDemoJumpByCvar();
    if (demoJump)
        dt = 1.0f / 60.0f;

    // 决策 260：枪战出生点延后修正（进入运行模式时池塘盆地表还没算出来，首帧渲染后才可用）。
    if (state.runtimeSpawnFixPending && combat != nullptr && pond::hasRuntimeBasins())
    {
        state.runtimeSpawnFixPending = false;
        TransformComponent& feetTr = registry->get<TransformComponent>(state.runtimeCharacter.entity());
        const glm::vec3 feetNow = feetTr.getTranslation();
        if (pond::isInPondWater(feetNow.x, feetNow.z))
        {
            glm::vec3 fixed = feetNow;
            if (relocateRuntimeSpawnOffWater(scene, feetNow, fixed))
            {
                feetTr.setTranslation(fixed);
                scene->markTransformDirty(state.runtimeCharacter.entity());
                state.transformRefreshPending = true;
                std::cout << "[Runtime] spawn relocated off water (late) | spawn=" << fixed.x << "," << fixed.y << ","
                          << fixed.z << "\n";
            }
        }
    }

    // 决策 260（修正十八）：自由视角开关（C）——进入时清环绕偏移（正后方 3 m 平视）；从第一人称进入先临时切到
    // 第三人称（否则相机在眼睛处只看得见 viewmodel 手臂），退出自由视角时恢复原来的第一人称。
    auto toggleFreeCamera = [&]()
    {
        state.runtimeFreeCamera = !state.runtimeFreeCamera;
        freeCam = state.runtimeFreeCamera || freeCameraCvar;
        if (state.runtimeFreeCamera)
        {
            state.runtimeFreeYawOffset = 0.0f;
            state.runtimeFreePitchOffset = 0.0f;
            state.runtimeFreeDistance = 3.0f;
            if (combat != nullptr && combat->firstPerson())
            {
                state.runtimeFreeRestoreFirstPerson = true;
                combat->setFirstPerson(false);
            }
            state.notifySuccess("自由视角：鼠标环绕角色 · 滚轮缩放 · C 退出");
        }
        else
        {
            if (combat != nullptr && state.runtimeFreeRestoreFirstPerson)
            {
                state.runtimeFreeRestoreFirstPerson = false;
                combat->setFirstPerson(true);
            }
            state.notifySuccess("退出自由视角");
        }
        std::cout << "[Combat] freeCamera | " << (state.runtimeFreeCamera ? "on" : "off") << "\n";
    };

    // ---- 视角 ----
    if (combat == nullptr)
    {
        if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_C, false))
            toggleFreeCamera();
        if (freeCam && !freeCameraCvar && !io.WantTextInput && std::abs(io.MouseWheel) > 0.01f)
            state.runtimeFreeDistance = glm::clamp(
                state.runtimeFreeDistance * std::exp(-io.MouseWheel * 0.12f), 0.5f, 14.0f);
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f))
        {
            if (freeCam)
            {
                state.runtimeFreeYawOffset += io.MouseDelta.x * 0.01f;
                state.runtimeFreePitchOffset = glm::clamp(
                    state.runtimeFreePitchOffset + io.MouseDelta.y * 0.01f,
                    -glm::radians(85.0f), glm::radians(85.0f));
            }
            else
            {
                state.runtimeYaw += io.MouseDelta.x * 0.01f;
                state.runtimePitch = glm::clamp(state.runtimePitch + io.MouseDelta.y * 0.01f,
                    -glm::radians(85.0f), glm::radians(85.0f));
            }
        }
    }
    else
    {
        if (!demo && ImGui::IsKeyPressed(ImGuiKey_Tab, false))
        {
            state.runtimeMouseCaptured = !state.runtimeMouseCaptured;
            captureRuntimeMouse(state.runtimeMouseCaptured);
        }
        if (!demo && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_C, false))
            toggleFreeCamera();
        // 自由视角：滚轮 = 缩放（不再切枪）。
        if (freeCam && !freeCameraCvar && !io.WantTextInput && std::abs(io.MouseWheel) > 0.01f)
            state.runtimeFreeDistance = glm::clamp(
                state.runtimeFreeDistance * std::exp(-io.MouseWheel * 0.12f), 0.5f, 14.0f);
        // 决策 260（修正三）：兜底保证运行模式下光标始终被隐藏（右键瞄准 / 松开、Tab 切换后都成立）。
        ensureRuntimeMouseCaptured(state.runtimeMouseCaptured && !demo);
        if (!state.runtimeMouseCaptured || demo)
            state.runtimeMouseLookLatched = false;
        if (state.runtimeMouseCaptured && !demo)
        {
            // 鼠标捕获：直接按位移转视角；灵敏度随精确瞄准收窄。
            // 决策 260（修正十三）：鼠标瞄准手感修复——
            //   ① captureRuntimeMouse / ensureRuntimeMouseCaptured 打开 raw mouse motion（WM_INPUT 相对计数，
            //      不再受 Windows「指针速度」「提高指针精确度」指针加速影响）；
            //   ② 只有「刚捕获 / 窗口刚重新获得焦点」的那一帧位移不可信（光标归位或 ImGui 后端补发旧坐标），
            //      丢弃并建立基线；其余帧不再做旧版的 |Δ|>220px 整帧丢弃——高 DPI（1600/3200）或低帧率下
            //      一次快速甩枪每帧就有几百计数（800 DPI、1 m/s 即约 525 计数/帧），旧逻辑整帧吞掉，
            //      表现就是快速转视角「甩不过去 / 一卡一卡」；
            //   ③ 灵敏度改为 CVar r.combat.sensitivity（度/计数，默认 0.06，旧版硬编码 0.0022 rad/px ≈ 0.126°/px
            //      在 800 DPI 下只要 9 cm 就转 360°，偏飘且不可调）。
            GLFWwindow* lookWindow = runtimeGlfwWindow();
            const bool lookFocused = lookWindow == nullptr || glfwGetWindowAttrib(lookWindow, GLFW_FOCUSED) != 0;
            if (!lookFocused)
            {
                state.runtimeMouseLookLatched = false;
            }
            else if (!state.runtimeMouseLookLatched)
            {
                state.runtimeMouseLookLatched = true;   // 本帧只建立基线，不转视角
            }
            else
            {
                const float degreesPerCount = tiny::cvar::Registry::instance().getFloat("r.combat.sensitivity");
                if (freeCam)
                {
                    // 决策 260（修正十八）：自由视角——鼠标环绕角色（不改玩家瞄准朝向），灵敏度同视角灵敏度、不随开镜缩放。
                    const float orbitSensitivity = glm::radians(degreesPerCount);
                    state.runtimeFreeYawOffset += io.MouseDelta.x * orbitSensitivity;
                    state.runtimeFreePitchOffset = glm::clamp(
                        state.runtimeFreePitchOffset + io.MouseDelta.y * orbitSensitivity,
                        -glm::radians(85.0f), glm::radians(85.0f));
                }
                else
                {
                    const float sensitivity = glm::radians(degreesPerCount) * combat->aimSensitivityScale();
                    state.runtimeYaw += io.MouseDelta.x * sensitivity;
                    state.runtimePitch = glm::clamp(state.runtimePitch + io.MouseDelta.y * sensitivity,
                        -glm::radians(85.0f), glm::radians(85.0f));
                }
            }
        }
        else if (!state.runtimeMouseCaptured && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f))
        {
            if (freeCam)
            {
                state.runtimeFreeYawOffset += io.MouseDelta.x * 0.01f;
                state.runtimeFreePitchOffset = glm::clamp(
                    state.runtimeFreePitchOffset + io.MouseDelta.y * 0.01f,
                    -glm::radians(85.0f), glm::radians(85.0f));
            }
            else
            {
                state.runtimeYaw += io.MouseDelta.x * 0.01f;
                state.runtimePitch = glm::clamp(state.runtimePitch + io.MouseDelta.y * 0.01f,
                    -glm::radians(85.0f), glm::radians(85.0f));
            }
        }

        if (demo)
        {
            // 演示模式（r.combat.demo=1，仅截图 / 回归）：朝最近敌兵自动瞄准。
            glm::vec3 enemyFeet(0.0f);
            if (combat->nearestLivingEnemy(enemyFeet))
            {
                const glm::vec3 feet = registry->get<TransformComponent>(state.runtimeCharacter.entity()).getTranslation();
                const glm::vec3 eye = feet + glm::vec3(0.0f, 1.35f, 0.0f);
                const glm::vec3 toTarget = (enemyFeet + glm::vec3(0.0f, 1.12f, 0.0f)) - eye;
                if (glm::dot(toTarget, toTarget) > 0.01f)
                {
                    const glm::vec3 dir = glm::normalize(toTarget);
                    state.runtimeYaw = std::atan2(dir.x, dir.z);
                    state.runtimePitch = glm::clamp(-std::asin(glm::clamp(dir.y, -1.0f, 1.0f)),
                        -glm::radians(85.0f), glm::radians(85.0f));
                }
            }
        }
    }

    // ---- 移动 ----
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

    // 决策 260（修正十四）：跳跃改成「按下边沿」触发。原来读 IsKeyDown 电平：按住空格时每 tick 一落地就重新起跳
    // （连跳），第三人称里就是一路飘着弹。SimulationClock 的 jumpLatched_ 会把这一帧的边沿锁存到下一个 tick，
    // 高帧率下几个渲染帧才跑 1 tick 也不会丢输入；想再跳必须松开重按。
    const bool jump = demoJump
        ? ((simulationClock.tick() % 36u) == 11u)
        : (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Space, false));
    if (demoJump && jump)
        std::cout << "[Combat] demoJump | tick=" << (simulationClock.tick() + 1u) << "\n";
    // Win32/远程桌面下 Shift 可能只上报通用修饰键，io.KeyShift 也要认。
    const bool sprint = !io.WantTextInput &&
        (io.KeyShift || ImGui::IsKeyDown(ImGuiKey_LeftShift) ||
         ImGui::IsKeyDown(ImGuiKey_RightShift));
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
    // 运行模式同样把插值权重交给渲染侧。
    scene->setRenderInterpolationAlpha(simulationClock.tick() > 0 ? simulationClock.alpha() : 0.0f);

    // 决策 260（修正十四）：推进第三人称相机竖直阻尼（时间常数 1/20 s = 0.05 s）。第一人称 / 退出时清掉，切回第三人称重新起算。
    // 实测（60 Hz 逐 tick 记录）：0.633 m 顶点、0.45 s 滞空的一跳里，阻尼锚点比脚底最低落后 0.14 m（上升段人物在画面里
    // 真的往上走）、着地瞬间高出脚底 0.15 m 并在 0.1 s 内收回（相机吸收落地）——再慢（1/11 s 时落后 0.22 m、着地高出 0.29 m）
    // 就会觉得相机在飘。
    {
        const bool thirdPersonView = combat == nullptr || !combat->firstPerson();
        const TransformComponent* feetTr = thirdPersonView
            ? registry->try_get<TransformComponent>(state.runtimeCharacter.entity()) : nullptr;
        if (feetTr != nullptr)
        {
            const float feetY = feetTr->getTranslation().y;
            if (!state.runtimeCameraFeetYInit)
            {
                state.runtimeCameraFeetY = feetY;
                state.runtimeCameraFeetYInit = true;
            }
            else
            {
                state.runtimeCameraFeetY += (feetY - state.runtimeCameraFeetY) *
                    (1.0f - std::exp(-20.0f * std::min(dt, 0.1f)));
            }
        }
        else
        {
            state.runtimeCameraFeetYInit = false;
        }
    }

    applyRuntimeCameraPose();

    // ---- 枪战：采集输入 -> 模拟开火 / 敌兵 -> 再更新一次相机（带上本帧后坐力）----
    if (combat != nullptr)
    {
        gameplay::CombatInput combatInput;
        // 决策 260（修正四）：r.combat.demoAim=1 强制瞄准（仅截图 / 回归用）。
        combatInput.aimHeld = combatDemoAimByCvar() || (!demo && ImGui::IsMouseDown(ImGuiMouseButton_Right));
        combatInput.fireHeld = demo ? false : ImGui::IsMouseDown(ImGuiMouseButton_Left);
        combatInput.firePressed = !demo && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        if (demo)
        {
            glm::vec3 enemyFeet(0.0f);
            combatInput.fireHeld = combat->nearestLivingEnemy(enemyFeet);
            combatInput.firePressed = combatInput.fireHeld;
        }
        combatInput.reloadPressed = !demo && ImGui::IsKeyPressed(ImGuiKey_R, false);
        // 决策 260（修正五）：V 在第一人称 / 第三人称越肩之间切换（演示与文本输入时屏蔽）。
        if (!demo && !io.WantTextInput && !freeCam && ImGui::IsKeyPressed(ImGuiKey_V, false))
        {
            combat->setFirstPerson(!combat->firstPerson());
            const bool fpNow = combat->firstPerson();
            state.notifySuccess(fpNow ? "视角：第一人称持枪" : "视角：第三人称越肩");
            std::cout << "[Combat] view | " << (fpNow ? "first-person" : "third-person") << "\n";
        }
        // 阵亡后 R / Enter 重新开始（R 同时是换弹键，阵亡时 Combat 只走重开分支）。
        combatInput.restartPressed = ImGui::IsKeyPressed(ImGuiKey_R, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Enter, false);
        if (!demo && !io.WantTextInput)
        {
            static const ImGuiKey weaponKeys[gameplay::Combat::kWeaponCount] = {
                ImGuiKey_1, ImGuiKey_2, ImGuiKey_3, ImGuiKey_4, ImGuiKey_5, ImGuiKey_6
            };
            for (int i = 0; i < gameplay::Combat::kWeaponCount; ++i)
            {
                if (ImGui::IsKeyPressed(weaponKeys[i], false))
                    combatInput.switchTo = i;
            }
            if (!freeCam)
            {
                if (io.MouseWheel > 0.5f)
                    combatInput.switchTo = (combat->weaponIndex() + 1) % gameplay::Combat::kWeaponCount;
                else if (io.MouseWheel < -0.5f)
                    combatInput.switchTo = (combat->weaponIndex() + gameplay::Combat::kWeaponCount - 1) %
                        gameplay::Combat::kWeaponCount;
            }
        }
        // 决策 260（修正十八）：自由视角下 scene 相机是观察机位，不能拿它当玩家相机（否则子弹从观察机位射出）；
        // 给 Combat 传「正常第三人称越肩机位」，开火 / 枪口火光 / 命中判定与平时一致。
        const glm::vec3 cameraPos = freeCam
            ? thirdPersonRigPosition(state, *combat,
                registry->get<TransformComponent>(state.runtimeCharacter.entity()).getTranslation())
            : scene->getCameraTransform().getTranslation();
        combat->setMouseCaptured(state.runtimeMouseCaptured);
        // 决策 260（修正十一）：applyRuntimeCameraPose 把视觉后坐力叠在相机欧拉角上（viewYaw / viewPitch），
        // 这里把同一份后坐角交给枪战：枪身与铁瞄跟着相机一起后坐——否则开枪时相机抬头、照门却留在原地，
        // 准星与枪的准星立刻错开。
        const float combatAimYaw = state.runtimeYaw + glm::radians(combat->viewRecoilYawDeg());
        const float combatAimPitch = state.runtimePitch - glm::radians(combat->viewRecoilPitchDeg());
        combat->update(*scene, state.runtimeCharacter.entity(), cameraPos,
                       combatAimYaw, combatAimPitch, combatInput, dt);
        // 决策 260（修正九）：枪战里武器 / 手臂 / 敌兵每个渲染帧都按渲染帧时间改写局部变换；只在固定 tick 帧刷新
        // 世界矩阵时，渲染帧率高于 60 Hz 的机器上会时不时漏刷一帧，表现为枪 / 手「滞后一帧再追上」的抖动。
        if (state.transformRefreshPending || combat != nullptr)
            scene->refreshTransformsAndVisibility();
        applyRuntimeCameraPose();
    }

    // 玩法：收集光点 / 探访气候带 / 观察生灵，按角色脚底位置判定。
    if (gameplayPtr != nullptr)
    {
        const glm::vec3 feet = registry->get<TransformComponent>(state.runtimeCharacter.entity()).getTranslation();
        gameplayPtr->updateRuntime(*scene, feet, dt);
    }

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
    replayRecorder.clear();
    state.playSnapshot = state.services.scene->captureDescription();
    state.hasPlaySnapshot = true;
    state.playState = PlayState::Playing;
    simulationClock.reset();
    state.commands.clear();
    state.notify(LogEntry::Level::Info, "开始播放（F7 停止并恢复）");
}

void EditorLayer::pausePlay()
{
    if (state.playState != PlayState::Playing)
        return;
    state.playState = PlayState::Paused;
    simulationClock.reset();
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
    audio::AudioService::instance().stopAll();
    std::cout << "[Sim] replay | ticks=" << replayRecorder.size()
              << " hash=0x" << std::hex << replayRecorder.hash() << std::dec << '\n';
    state.hasPlaySnapshot = false;
    state.playSnapshot = scene::SceneDescription{};
    state.playState = PlayState::Editing;
    if (state.services.scene != nullptr)
        state.services.scene->setRenderInterpolationAlpha(0.0f);
    state.selection.clear();
    state.commands.clear();
    state.notifySuccess("已停止播放，场景已恢复");
}

void EditorLayer::drawGameplayHud()
{
    if (gameplayPtr == nullptr || !initialized)
        return;

    // 运行模式不抢键盘/鼠标：面板常驻左上角、不接收输入。
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs;
    ImGui::SetNextWindowPos(ImVec2(14.0f, 74.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.58f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 10.0f));
    if (ImGui::Begin("##gameplay_hud", nullptr, flags))
    {
        ImGui::TextUnformatted("生灵与探索");
        ImGui::Separator();
        auto mark = [](bool done) { return done ? "[x] " : "[ ] "; };

        ImGui::Text("探访气候带  %d / %d", gameplayPtr->zonesVisited(), gameplayPtr->zonesTotal());
        const char* names[gameplay::Gameplay::kSpeciesCount] = { "鱼群", "飞鸟", "野兔", "鹿", "萤火虫" };
        ImGui::TextUnformatted("生灵图鉴");
        for (int species = 0; species < gameplay::Gameplay::kSpeciesCount; ++species)
        {
            char line[64];
            ImFormatString(line, sizeof(line), "  %s%s", mark(gameplayPtr->speciesSeen(species)), names[species]);
            ImGui::TextUnformatted(line);
        }
        const bool orbsDone = gameplayPtr->orbsTotal() > 0 &&
            gameplayPtr->orbsCollected() >= gameplayPtr->orbsTotal();
        ImGui::Text("自然光点  %s%d / %d", orbsDone ? "[x] " : "",
                    gameplayPtr->orbsCollected(), gameplayPtr->orbsTotal());
        if (gameplayPtr->toastRemaining() > 0.0f && !gameplayPtr->toastText().empty())
        {
            ImGui::Separator();
            ImGui::TextUnformatted(gameplayPtr->toastText().c_str());
        }
        if (gameplayPtr->completed())
            ImGui::TextUnformatted("探索完成。");
        ImGui::TextDisabled(state.runtimeFreeCamera
            ? "自由视角 · 中键拖动环绕角色 · 滚轮缩放 · C 退出"
            : "WASD 行走 / Shift 奔跑 / 空格 跳 / C 自由视角 / F8 回编辑");
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void EditorLayer::drawCombatHud()
{
    if (gameplayPtr == nullptr || !state.runtimeCombatActive || !initialized)
        return;

    const gameplay::Combat& combat = gameplayPtr->combat();
    const gameplay::WeaponSpec& weapon = gameplay::Combat::spec(combat.weaponIndex());

    const float x = state.viewportX;
    const float y = state.viewportY;
    const float w = state.viewportWidth;
    const float h = state.viewportHeight;
    if (w < 64.0f || h < 64.0f)
        return;

    const float cx = x + w * 0.5f;
    const float cy = y + h * 0.5f;
    // 决策 260（修正十八）：自由视角是观察相机——隐藏屏幕中心的准星 / 换弹条（角色正好在画面中心），信息面板给出操作提示。
    const bool freeCam = state.runtimeFreeCamera || combatFreeCameraByCvar();
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    const ImU32 white = IM_COL32(245, 245, 245, 235);
    const ImU32 danger = IM_COL32(232, 72, 64, 245);
    const ImU32 accent = IM_COL32(255, 190, 92, 245);
    const ImU32 shadow = IM_COL32(0, 0, 0, 170);

    auto drawCentered = [&](float centerX, float centerY, float size, ImU32 color, const char* text)
    {
        const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        draw->AddText(font, size, ImVec2(centerX - extent.x * 0.5f, centerY - extent.y * 0.5f), color, text);
    };

    // 受击红边：受伤后短暂在视口四周压暗红色。
    if (combat.hurtFlashRemaining() > 0.0f)
    {
        const float a = ImClamp(combat.hurtFlashRemaining() / 0.45f, 0.0f, 1.0f);
        const float thickness = 24.0f + 26.0f * a;
        const ImU32 edge = IM_COL32(190, 24, 18, static_cast<int>(150.0f * a));
        draw->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + thickness), edge);
        draw->AddRectFilled(ImVec2(x, y + h - thickness), ImVec2(x + w, y + h), edge);
        draw->AddRectFilled(ImVec2(x, y), ImVec2(x + thickness, y + h), edge);
        draw->AddRectFilled(ImVec2(x + w - thickness, y), ImVec2(x + w, y + h), edge);
    }

    if (!combat.gameOver() && !freeCam)
    {
        // 准星：开孔大小跟随当前散布（像素半径按 60° 垂直 FOV 近似）。
        const float gap = 5.0f + spreadRadiusPixels(combat.currentSpreadDeg(), h);
        const float length = 9.0f;
        const float thickness = 2.0f;
        // 决策 260（修正四）：越接近精确瞄准（机械瞄具接管画面）十字准星越淡。
        const int alpha = static_cast<int>((combat.reloading() ? 90.0f : 230.0f) *
            (1.0f - 0.72f * combat.aimAmount()));
        const ImU32 ink = IM_COL32(245, 245, 245, alpha);
        const ImU32 outline = IM_COL32(0, 0, 0, alpha / 2);
        const ImVec2 lines[4][2] = {
            { ImVec2(cx - gap - length, cy), ImVec2(cx - gap, cy) },
            { ImVec2(cx + gap, cy), ImVec2(cx + gap + length, cy) },
            { ImVec2(cx, cy - gap - length), ImVec2(cx, cy - gap) },
            { ImVec2(cx, cy + gap), ImVec2(cx, cy + gap + length) },
        };
        for (const auto& line : lines)
        {
            draw->AddLine(line[0], line[1], outline, thickness + 2.0f);
            draw->AddLine(line[0], line[1], ink, thickness);
        }
        draw->AddCircleFilled(ImVec2(cx, cy), 1.8f, outline);
        draw->AddCircleFilled(ImVec2(cx, cy), 1.2f, ink);

        // 命中标记：命中白叉、击杀红叉并放大。
        if (combat.hitMarkerRemaining() > 0.0f)
        {
            const bool kill = combat.hitMarkerKill();
            const float r = kill ? 16.0f : 11.0f;
            const ImU32 color = kill ? danger : white;
            draw->AddLine(ImVec2(cx - r, cy - r), ImVec2(cx - r * 0.45f, cy - r * 0.45f), color, 2.3f);
            draw->AddLine(ImVec2(cx + r, cy - r), ImVec2(cx + r * 0.45f, cy - r * 0.45f), color, 2.3f);
            draw->AddLine(ImVec2(cx - r, cy + r), ImVec2(cx - r * 0.45f, cy + r * 0.45f), color, 2.3f);
            draw->AddLine(ImVec2(cx + r, cy + r), ImVec2(cx + r * 0.45f, cy + r * 0.45f), color, 2.3f);
        }

        // 换弹进度条。
        if (combat.reloading())
        {
            const float barWidth = 96.0f;
            const ImVec2 barMin(cx - barWidth * 0.5f, cy + 42.0f);
            const ImVec2 barMax(barMin.x + barWidth, barMin.y + 5.0f);
            draw->AddRectFilled(barMin, barMax, IM_COL32(0, 0, 0, 140), 2.5f);
            draw->AddRectFilled(barMin, ImVec2(barMin.x + barWidth * combat.reloadFraction(), barMax.y), accent, 2.5f);
            drawCentered(cx, barMin.y + 20.0f, 15.0f, white, "换弹中");
        }

        if (combat.messageRemaining() > 0.0f && !combat.messageText().empty())
        {
            const float a = ImClamp(combat.messageRemaining() / 0.6f, 0.0f, 1.0f);
            drawCentered(cx, cy + 96.0f, 18.0f, IM_COL32(255, 214, 140, static_cast<int>(235.0f * a)),
                         combat.messageText().c_str());
        }
    }

    // 波次横幅。
    if (combat.bannerRemaining() > 0.0f && !combat.bannerText().empty())
    {
        const float a = ImClamp(combat.bannerRemaining() / 0.6f, 0.0f, 1.0f);
        drawCentered(cx, y + h * 0.24f, 34.0f, IM_COL32(255, 216, 150, static_cast<int>(240.0f * a)),
                     combat.bannerText().c_str());
    }

    // 左下：生命条。
    {
        const float frac = ImClamp(static_cast<float>(combat.hp()) / 100.0f, 0.0f, 1.0f);
        const ImVec2 barMin(x + 28.0f, y + h - 58.0f);
        const ImVec2 barMax(barMin.x + 230.0f, barMin.y + 16.0f);
        draw->AddRectFilled(barMin, barMax, IM_COL32(0, 0, 0, 150), 3.0f);
        const ImU32 fill = frac > 0.5f ? IM_COL32(110, 200, 120, 235)
            : (frac > 0.25f ? IM_COL32(236, 186, 84, 235) : IM_COL32(226, 76, 68, 240));
        draw->AddRectFilled(barMin, ImVec2(barMin.x + 230.0f * frac, barMax.y), fill, 3.0f);
        char hpText[48];
        ImFormatString(hpText, sizeof(hpText), "生命  %d", combat.hp());
        draw->AddText(font, 15.0f, ImVec2(barMin.x, barMin.y - 20.0f), white, hpText);
    }

    // 右下：弹药与武器名。
    {
        const int clip = combat.clipAmmo();
        char ammoText[48];
        ImFormatString(ammoText, sizeof(ammoText), "%d / %d", clip, combat.reserveAmmo());
        const ImVec2 ammoExtent = font->CalcTextSizeA(30.0f, FLT_MAX, 0.0f, ammoText);
        const float rx = x + w - 28.0f;
        const float by = y + h - 58.0f;
        const bool low = clip <= std::max(1, weapon.clipSize / 5);
        draw->AddText(font, 30.0f, ImVec2(rx - ammoExtent.x, by), low ? danger : white, ammoText);
        const ImVec2 nameExtent = font->CalcTextSizeA(15.0f, FLT_MAX, 0.0f, weapon.displayName);
        draw->AddText(font, 15.0f, ImVec2(rx - nameExtent.x, by - 22.0f), accent, weapon.displayName);
        char info[96];
        ImFormatString(info, sizeof(info), "%s · %.0f 伤害 · %.2fs/发", weapon.hl2Class, weapon.damage, weapon.cycleSeconds);
        const ImVec2 infoExtent = font->CalcTextSizeA(12.0f, FLT_MAX, 0.0f, info);
        draw->AddText(font, 12.0f, ImVec2(rx - infoExtent.x, by + 36.0f), IM_COL32(215, 215, 215, 210), info);
    }

    // 阵亡遮罩。
    if (combat.gameOver())
    {
        draw->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(30, 4, 4, 150));
        drawCentered(cx, cy - 70.0f, 52.0f, danger, "阵 亡");
        char stats[128];
        ImFormatString(stats, sizeof(stats), "坚持到第 %d 波 · 击杀 %d · 得分 %d",
                       combat.wave(), combat.kills(), combat.score());
        drawCentered(cx, cy + 4.0f, 20.0f, white, stats);
        drawCentered(cx, cy + 56.0f, 16.0f, IM_COL32(225, 225, 225, 220), "按 R 或 Enter 重新开始 · F8 回编辑");
    }

    // 左上信息面板（不接收输入）。
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs;
    ImGui::SetNextWindowPos(ImVec2(x + 14.0f, y + 14.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.58f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 10.0f));
    if (ImGui::Begin("##combat_hud", nullptr, flags))
    {
        ImGui::Text("枪战模组 · 第 %d 波", combat.wave());
        ImGui::Separator();
        ImGui::Text("敌兵 %d · 击杀 %d · 得分 %d",
                    combat.enemiesAlive() + combat.enemiesPending(), combat.kills(), combat.score());
        ImGui::Text("武器 %d/%d  %s [%s]", combat.weaponIndex() + 1, gameplay::Combat::kWeaponCount,
                    weapon.displayName, weapon.hl2Class);
        if (combat.switching())
            ImGui::Text("切换中 %.0f%%", combat.switchFraction() * 100.0f);
        ImGui::TextDisabled(combat.mouseCaptured()
            ? "鼠标已捕获 · Tab 释放 · F8 回编辑"
            : "Tab 捕获鼠标 · 中键拖动视角 · F8 回编辑");
        if (freeCam)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.74f, 0.36f, 1.0f), "自由视角 · 鼠标环绕角色 · 滚轮缩放 · C 退出");
            ImGui::TextDisabled("WASD 移动 / Space 跳 / Shift 冲刺 / 右键瞄准 / 左键开火 / R 换弹 / 1-6 换枪");
        }
        else
        {
            ImGui::TextDisabled("左键射击 / 右键瞄准 / R 换弹 / 1-6 或滚轮切枪 / V 切换视角 / C 自由视角");
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

} // namespace editor
