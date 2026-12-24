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
#include "Editor/panels/CommandPalettePanel.h"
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

bool EditorLayer::selfTest()
{
    entt::registry registry;

    // ---- 0) Gizmo 数学：投影/反投影往返、射线-轴最近点、射线-平面求交 ----
    if (!Gizmo::selfTest())
        return false;

    // ---- 0a) E5-b：渲染设置面板的输入夹取（纯函数） ----
    if (!RenderSettingsPanel::selfTest())
        return false;

    // ---- 0ab) 命令行选项面板：目录非空 + 搜索过滤大小写折叠 ----
    if (!CliReferencePanel::selfTest())
        return false;

    // ---- 0ad) E6：资产拖放落点 + 贴图库扩展名过滤 ----
    {
        const glm::vec3 camera{ 10.0f, 5.0f, 20.0f };
        const glm::vec3 forward{ 0.0f, 0.0f, 1.0f };
        const glm::vec3 groundHit{ 3.0f, 1.5f, 7.0f };
        const glm::vec3 onTerrain = ViewportPanel::assetDropPosition(true, groundHit, camera, forward);
        const glm::vec3 inAir = ViewportPanel::assetDropPosition(false, groundHit, camera, forward);
        const bool terrainUsesHit = onTerrain == groundHit;
        const bool airUsesCameraFront = inAir == camera + forward * 8.0f;
        if (!terrainUsesHit || !airUsesCameraFront)
        {
            std::cerr << "[Editor] asset drop selfTest FAIL | terrain=" << terrainUsesHit
                      << " air=" << airUsesCameraFront << std::endl;
            return false;
        }
        std::cout << "[Editor] asset drop selfTest PASS | terrain hit point, otherwise camera + 8"
                  << std::endl;
    }

    if (!TextureLibrary::selfTest())
        return false;

    // ---- 0ab) B6：Console 过滤判据（级别开关 + 关键字大小写折叠） ----
    if (!ConsolePanel::selfTest())
        return false;

    // ---- 0ac) B6：地形创建的两阶段请求（先画忙碌帧，再执行） ----
    {
        bool pending = true;
        int waitFrames = 0;
        const bool firstCallRunsNow = advanceTerrainCreateRequest(pending, waitFrames);
        const bool firstFrameStillQueued = pending && waitFrames == 1;
        const bool secondCallRunsNow = advanceTerrainCreateRequest(pending, waitFrames);
        const bool clearedAfterRun = !pending && waitFrames == 0;
        const bool idleStaysIdle = !advanceTerrainCreateRequest(pending, waitFrames);
        if (firstCallRunsNow || !firstFrameStillQueued || !secondCallRunsNow ||
            !clearedAfterRun || !idleStaysIdle)
        {
            std::cerr << "[Editor] terrain create request selfTest FAIL | run1=" << firstCallRunsNow
                      << " queued=" << firstFrameStillQueued << " run2=" << secondCallRunsNow
                      << " cleared=" << clearedAfterRun << " idle=" << idleStaysIdle << std::endl;
            return false;
        }
        std::cout << "[Editor] terrain create request selfTest PASS | busy frame first, build on the next"
                  << std::endl;
    }

    // ---- 0aa) B2：空状态判据（UX-01）。天空盒与相机不算内容，地形 chunk 算。 ----
    {
        entt::registry probe;
        const bool emptyAtStart = isSceneEmpty(probe);

        const entt::entity skybox = probe.create();
        probe.emplace<MeshComponent>(skybox, MeshComponent{});
        RenderTagComponent skyTag{};
        skyTag.isSkybox = true;
        probe.emplace<RenderTagComponent>(skybox, skyTag);
        const bool emptyWithSkyboxOnly = isSceneEmpty(probe);

        const entt::entity realMesh = probe.create();
        probe.emplace<MeshComponent>(realMesh, MeshComponent{});
        probe.emplace<RenderTagComponent>(realMesh, RenderTagComponent{});
        const bool notEmptyWithMesh = isSceneEmpty(probe);

        if (!emptyAtStart || !emptyWithSkyboxOnly || notEmptyWithMesh)
        {
            std::cerr << "[Editor] empty state selfTest FAIL | empty=" << emptyAtStart
                << " skyboxOnly=" << emptyWithSkyboxOnly << " withMesh=" << notEmptyWithMesh << std::endl;
            return false;
        }
        std::cout << "[Editor] empty state selfTest PASS | skybox+empty ignored, real mesh counts" << std::endl;
    }

    // ---- 0ab) B3：通知状态机（Toast / 最近错误 / 未读计数 / 打开失败重试） ----
    {
        EditorState probe;
        probe.notify(LogEntry::Level::Error, "boom");
        const bool raised = probe.toast.remaining > 0.0f && probe.unreadErrors == 1 &&
            probe.lastErrorSummary == "boom" && probe.lastErrorLogIndex == 0;

        probe.tickNotices(1.0f);
        const bool ticking = probe.toast.remaining > 0.0f && probe.lastErrorAge > 0.9f;

        probe.tickNotices(10.0f);
        const bool expired = probe.toast.remaining == 0.0f;

        probe.notify(LogEntry::Level::Error, "boom 2");
        const bool counted = probe.unreadErrors == 2;
        probe.notifySuccess("ok");
        const bool cleared = probe.lastErrorSummary.empty() && probe.toast.remaining > 0.0f;
        const bool stillUnread = probe.unreadErrors == 2;

        probe.failedOpenPath = "missing.scene.json";
        probe.failedOpenError = "file not found";
        const bool failedOpen = probe.hasFailedOpen();
        probe.clearFailedOpen();
        const bool failedCleared = !probe.hasFailedOpen();

        if (!raised || !ticking || !expired || !counted || !cleared || !stillUnread ||
            !failedOpen || !failedCleared)
        {
            std::cerr << "[Editor] notices selfTest FAIL | raised=" << raised
                << " ticking=" << ticking << " expired=" << expired
                << " counted=" << counted << " cleared=" << cleared
                << " stillUnread=" << stillUnread
                << " failedOpen=" << failedOpen << " failedCleared=" << failedCleared << std::endl;
            return false;
        }
        std::cout << "[Editor] notices selfTest PASS | toast decay + error summary + unread badge" << std::endl;
    }

    // ---- 0ac) B5：状态栏数量缩写 + 日志时间戳（纯逻辑） ----
    {
        char small[16];
        char kilo[16];
        char mega[16];
        formatCount(small, sizeof small, 42u);
        formatCount(kilo, sizeof kilo, 270459u);
        formatCount(mega, sizeof mega, 2704590u);
        if (std::strcmp(small, "42") != 0 || std::strcmp(kilo, "270.5k") != 0 ||
            std::strcmp(mega, "2.7M") != 0)
        {
            std::cerr << "[Editor] status bar selfTest FAIL: count formatting " << small << " / "
                      << kilo << " / " << mega << std::endl;
            return false;
        }
        const std::string clock = currentLogClock();
        if (clock.size() != 8 || clock[2] != ':' || clock[5] != ':')
        {
            std::cerr << "[Editor] status bar selfTest FAIL: log clock " << clock << std::endl;
            return false;
        }
        std::cout << "[Editor] status bar selfTest PASS | counts k/M + log clock " << clock
                  << std::endl;
    }

    // ---- 0b) E4-b：偏好文件往返（纯逻辑，不碰磁盘） ----
    if (!EditorPreferences::selfTest())
        return false;

    // ---- 0c) E4-c / UX-13：快捷键表是唯一数据源，顺手校验没有空项与键位冲突 ----
    {
        if (kShortcutEntryCount < 12)
        {
            std::cerr << "[Editor] shortcut sheet selfTest FAIL: table too small" << std::endl;
            return false;
        }
        for (size_t i = 0; i < kShortcutEntryCount; ++i)
        {
            const ShortcutEntry& entry = kShortcutEntries[i];
            if (entry.group == nullptr || entry.actionText == nullptr ||
                entry.group[0] == 0 || entry.actionText[0] == 0)
            {
                std::cerr << "[Editor] shortcut sheet selfTest FAIL: empty entry at " << i << std::endl;
                return false;
            }
            if (shortcutKeys(entry).empty())
            {
                std::cerr << "[Editor] shortcut sheet selfTest FAIL: no key label at " << i << std::endl;
                return false;
            }
            for (size_t j = i + 1; j < kShortcutEntryCount; ++j)
            {
                const ShortcutEntry& other = kShortcutEntries[j];
                if (entry.key == other.key && entry.ctrl == other.ctrl && entry.shift == other.shift)
                {
                    std::cerr << "[Editor] shortcut sheet selfTest FAIL: conflicting binding "
                              << shortcutKeys(entry) << std::endl;
                    return false;
                }
            }
        }
        std::cout << "[Editor] shortcut sheet selfTest PASS | entries=" << kShortcutEntryCount
                  << " conflicts=0" << std::endl;
    }

    // ---- 0e) E8：编辑 / 运行模式是输入归属开关 ----
    {
        EditorState probe;
        if (!probe.allowsSelection() || probe.isRuntime())
        {
            std::cerr << "[Editor] editor mode selfTest FAIL: edit mode must allow selection" << std::endl;
            return false;
        }
        probe.mode = EditorState::EditorMode::Runtime;
        if (probe.allowsSelection() || !probe.isRuntime())
        {
            std::cerr << "[Editor] editor mode selfTest FAIL: runtime mode must block selection" << std::endl;
            return false;
        }
        bool hasToggle = false;
        for (size_t i = 0; i < kShortcutEntryCount; ++i)
            hasToggle = hasToggle || kShortcutEntries[i].action == ShortcutAction::ToggleMode;
        if (!hasToggle)
        {
            std::cerr << "[Editor] editor mode selfTest FAIL: no shortcut for mode toggle" << std::endl;
            return false;
        }
        std::cout << "[Editor] editor mode selfTest PASS | runtime blocks selection, edit allows" << std::endl;
    }

    // ---- 0d) E4-d：历史跳转。jumpTo 必须一步步 apply/revert，不能整段搬运 ----
    {
        struct CountingCommand : Command
        {
            int* value = nullptr;
            int delta = 0;
            void apply() override { *value += delta; }
            void revert() override { *value -= delta; }
            const char* name() const override { return "Counting"; }
        };

        CommandStack stack;
        int value = 0;
        for (int i = 0; i < 3; ++i)
        {
            auto command = std::make_unique<CountingCommand>();
            command->value = &value;
            command->delta = 1;
            stack.execute(std::move(command));
        }
        if (value != 3 || stack.undoCount() != 3 || stack.undoEntries().size() != 3)
        {
            std::cerr << "[Editor] history jump selfTest FAIL: setup" << std::endl;
            return false;
        }

        stack.jumpTo(0);
        if (value != 0 || stack.undoCount() != 0 || stack.redoCount() != 3)
        {
            std::cerr << "[Editor] history jump selfTest FAIL: jump to 0" << std::endl;
            return false;
        }

        stack.jumpTo(3);
        if (value != 3 || stack.undoCount() != 3 || stack.redoCount() != 0)
        {
            std::cerr << "[Editor] history jump selfTest FAIL: jump to 3" << std::endl;
            return false;
        }

        stack.jumpTo(99);   // 超出范围要 clamp 到总深度，不能越界
        if (stack.undoCount() != 3)
        {
            std::cerr << "[Editor] history jump selfTest FAIL: clamp" << std::endl;
            return false;
        }

        std::cout << "[Editor] history jump selfTest PASS | depth 0 -> 3 -> clamp" << std::endl;
    }

    // ---- 1) 命令栈：精确撤销 ----
    {
        const entt::entity entity = registry.create();
        const glm::vec3 original{ 1.0f, 2.0f, 3.0f };
        TransformComponent initialTransform;
        initialTransform.setTranslation(original);
        registry.emplace<TransformComponent>(entity, initialTransform);

        CommandStack stack;
        const glm::vec3 target{ 4.0f, 5.0f, 6.0f };
        stack.execute(std::make_unique<SetTransformCommand>(
            registry, entity, original, target, glm::vec3(0.0f), glm::vec3(0.0f),
            glm::vec3(1.0f), glm::vec3(1.0f)));

        const glm::vec3 afterApply = registry.get<TransformComponent>(entity).getTranslation();
        if (afterApply != target)
        {
            std::cerr << "[Editor] selfTest FAIL: transform not applied\n";
            return false;
        }

        stack.undo();
        const glm::vec3 afterUndo = registry.get<TransformComponent>(entity).getTranslation();
        // 必须**精确**相等，不能有 epsilon —— 命令存的是旧值拷贝，不是增量。
        if (afterUndo != original)
        {
            std::cerr << "[Editor] selfTest FAIL: undo not exact ("
                      << afterUndo.x << "," << afterUndo.y << "," << afterUndo.z << ")\n";
            return false;
        }

        stack.redo();
        if (registry.get<TransformComponent>(entity).getTranslation() != target)
        {
            std::cerr << "[Editor] selfTest FAIL: redo failed\n";
            return false;
        }

        // B-06 exception: this command-stack selfTest owns a standalone
        // entt::registry, not a Scene. Production destruction must go through
        // Scene::destroyEntity so meshes/indexes/streaming maps are cleaned up.
        registry.destroy(entity);
        stack.clear();
    }

    // ---- 2) 删除实体：撤销后子树重建 ----
    {
        const entt::entity root = registry.create();
        registry.emplace<TransformComponent>(root);
        registry.emplace<HierarchyComponent>(root);
        registry.emplace<NameComponent>(root, NameComponent{ "Root" });

        const entt::entity child = registry.create();
        registry.emplace<TransformComponent>(child);
        registry.emplace<HierarchyComponent>(child);
        registry.emplace<NameComponent>(child, NameComponent{ "Child" });
        registry.get<HierarchyComponent>(child).parent = root;
        registry.get<HierarchyComponent>(root).children.push_back(child);

        CommandStack stack;
        stack.execute(std::make_unique<DeleteEntityCommand>(registry, root));

        if (registry.valid(root) || registry.valid(child))
        {
            std::cerr << "[Editor] selfTest FAIL: delete did not remove subtree\n";
            return false;
        }

        stack.undo();

        // 重建后 ID 变了，所以要按名字找回来
        entt::entity restoredRoot = entt::null;
        entt::entity restoredChild = entt::null;
        for (entt::entity e : registry.view<NameComponent>())
        {
            const std::string& name = registry.get<NameComponent>(e).name;
            if (name == "Root") restoredRoot = e;
            if (name == "Child") restoredChild = e;
        }

        if (restoredRoot == entt::null || restoredChild == entt::null)
        {
            std::cerr << "[Editor] selfTest FAIL: undo did not restore both entities\n";
            return false;
        }

        // 父子关系必须恢复，否则"撤销删除"之后物体会飘到世界原点
        const auto* parentOfChild = registry.try_get<HierarchyComponent>(restoredChild);
        if (!parentOfChild || parentOfChild->parent != restoredRoot)
        {
            std::cerr << "[Editor] selfTest FAIL: parent link not restored\n";
            return false;
        }

        const auto& childrenOfRoot = registry.get<HierarchyComponent>(restoredRoot).children;
        if (childrenOfRoot.size() != 1 || childrenOfRoot.front() != restoredChild)
        {
            std::cerr << "[Editor] selfTest FAIL: children list not restored\n";
            return false;
        }
    }

    // ---- 2b) E1：批量删除 + 复制（子树） ----
    {
        const entt::entity root = registry.create();
        registry.emplace<TransformComponent>(root);
        registry.emplace<HierarchyComponent>(root);
        registry.emplace<NameComponent>(root, NameComponent{ "BatchRoot" });

        const entt::entity child = registry.create();
        registry.emplace<TransformComponent>(child);
        registry.emplace<HierarchyComponent>(child);
        registry.emplace<NameComponent>(child, NameComponent{ "BatchChild" });
        registry.get<HierarchyComponent>(child).parent = root;
        registry.get<HierarchyComponent>(root).children.push_back(child);

        const entt::entity peer = registry.create();
        registry.emplace<TransformComponent>(peer);
        registry.emplace<NameComponent>(peer, NameComponent{ "BatchPeer" });

        CommandStack stack;
        {
            std::vector<std::unique_ptr<Command>> childrenCommands;
            childrenCommands.push_back(std::make_unique<DeleteEntityCommand>(registry, root));
            childrenCommands.push_back(std::make_unique<DeleteEntityCommand>(registry, peer));
            stack.execute(std::make_unique<CompositeCommand>(
                "Delete Entities", std::move(childrenCommands)));
        }

        if (registry.valid(root) || registry.valid(child) || registry.valid(peer))
        {
            std::cerr << "[Editor] selfTest FAIL: composite delete left entities alive (batch)\n";
            return false;
        }
        if (stack.undoCount() != 1)
        {
            std::cerr << "[Editor] selfTest FAIL: composite delete pushed "
                      << stack.undoCount() << " commands (batch)\n";
            return false;
        }

        stack.undo();

        entt::entity restoredRoot = entt::null;
        entt::entity restoredPeer = entt::null;
        for (entt::entity e : registry.view<NameComponent>())
        {
            const std::string& name = registry.get<NameComponent>(e).name;
            if (name == "BatchRoot") restoredRoot = e;
            if (name == "BatchPeer") restoredPeer = e;
        }
        if (restoredRoot == entt::null || restoredPeer == entt::null)
        {
            std::cerr << "[Editor] selfTest FAIL: composite undo did not restore entities\n";
            return false;
        }

        auto duplicate = std::make_unique<DuplicateEntityCommand>(registry, nullptr, restoredRoot);
        DuplicateEntityCommand* raw = duplicate.get();
        stack.execute(std::move(duplicate));

        const entt::entity copyRoot = raw->duplicatedRoot();
        if (copyRoot == entt::null || !registry.valid(copyRoot))
        {
            std::cerr << "[Editor] selfTest FAIL: duplicate did not create a root\n";
            return false;
        }
        const auto* copyName = registry.try_get<NameComponent>(copyRoot);
        if (copyName == nullptr || copyName->name != "BatchRoot Copy")
        {
            std::cerr << "[Editor] selfTest FAIL: duplicate name not renamed\n";
            return false;
        }
        entt::entity copyChild = entt::null;
        for (entt::entity e : registry.view<NameComponent>())
            if (registry.get<NameComponent>(e).name == "BatchChild Copy") copyChild = e;
        if (copyChild == entt::null)
        {
            std::cerr << "[Editor] selfTest FAIL: duplicate did not copy the subtree\n";
            return false;
        }
        const auto* copyHierarchy = registry.try_get<HierarchyComponent>(copyChild);
        if (copyHierarchy == nullptr || copyHierarchy->parent != copyRoot)
        {
            std::cerr << "[Editor] selfTest FAIL: duplicate parent link wrong\n";
            return false;
        }

        stack.undo();
        if (registry.valid(copyRoot) || registry.valid(copyChild))
        {
            std::cerr << "[Editor] selfTest FAIL: duplicate undo left copies alive\n";
            return false;
        }

        for (entt::entity e : registry.view<NameComponent>())
        {
            const std::string& name = registry.get<NameComponent>(e).name;
            if (name == "BatchRoot" || name == "BatchChild" || name == "BatchPeer")
                registry.destroy(e);
        }
        stack.clear();
    }

    // ---- 2c) E2：多对象变换一条命令 ----
    {
        const entt::entity a = registry.create();
        registry.emplace<TransformComponent>(a);
        registry.emplace<NameComponent>(a, NameComponent{ "BatchMoveA" });
        const entt::entity b = registry.create();
        registry.emplace<TransformComponent>(b);
        registry.emplace<NameComponent>(b, NameComponent{ "BatchMoveB" });

        auto* transformA = &registry.get<TransformComponent>(a);
        auto* transformB = &registry.get<TransformComponent>(b);
        const TransformPose poseA{ a, glm::vec3(0.0f), glm::vec3(1.0f, 2.0f, 3.0f),
                                   glm::vec3(0.0f), glm::vec3(0.0f, 0.5f, 0.0f),
                                   glm::vec3(1.0f), glm::vec3(2.0f),
                                   glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                   glm::angleAxis(0.5f, glm::vec3(0.0f, 1.0f, 0.0f)) };
        const TransformPose poseB{ b, glm::vec3(5.0f), glm::vec3(-1.0f, 0.0f, 0.0f),
                                   glm::vec3(0.0f), glm::vec3(0.0f),
                                   glm::vec3(1.0f), glm::vec3(1.0f),
                                   glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                   glm::quat(1.0f, 0.0f, 0.0f, 0.0f) };

        CommandStack moveStack;
        moveStack.execute(std::make_unique<SetTransformsCommand>(
            registry, std::vector<TransformPose>{ poseA, poseB }, nullptr));

        if (glm::distance(transformA->getTranslation(), glm::vec3(1.0f, 2.0f, 3.0f)) > 1e-4f ||
            glm::distance(transformB->getTranslation(), glm::vec3(-1.0f, 0.0f, 0.0f)) > 1e-4f)
        {
            std::cerr << "[Editor] selfTest FAIL: batch transform did not move both entities" << std::endl;
            return false;
        }
        if (moveStack.undoCount() != 1)
        {
            std::cerr << "[Editor] selfTest FAIL: batch transform pushed " << moveStack.undoCount() << " commands (multi)" << std::endl;
            return false;
        }

        // B4 判据：多选旋转后每实体朝向一致 —— 这里钉住"命令把 pose 里的朝向原样写下去"，
        // 朝向本身的复合顺序由 Gizmo::selfTest 的 3 实体用例负责。
        if (std::abs(glm::dot(transformA->getOrientation(), poseA.newOrientation)) < 0.9999f ||
            std::abs(glm::dot(transformB->getOrientation(), poseB.newOrientation)) < 0.9999f)
        {
            std::cerr << "[Editor] selfTest FAIL: batch transform did not apply orientations" << std::endl;
            return false;
        }

        moveStack.undo();
        if (glm::distance(transformA->getTranslation(), glm::vec3(0.0f)) > 1e-4f ||
            glm::distance(transformB->getTranslation(), glm::vec3(5.0f)) > 1e-4f)
        {
            std::cerr << "[Editor] selfTest FAIL: batch transform undo did not restore poses" << std::endl;
            return false;
        }
        // 「撤销一次全退」也要退朝向，不然多选旋转撤销后物体朝向会留在转过的状态。
        if (std::abs(glm::dot(transformA->getOrientation(), poseA.oldOrientation)) < 0.9999f ||
            std::abs(glm::dot(transformB->getOrientation(), poseB.oldOrientation)) < 0.9999f)
        {
            std::cerr << "[Editor] selfTest FAIL: batch transform undo did not restore orientations" << std::endl;
            return false;
        }

        const SetTransformsCommand sameOrder(registry, std::vector<TransformPose>{ poseA, poseB }, nullptr);
        const SetTransformsCommand otherOrder(registry, std::vector<TransformPose>{ poseB, poseA }, nullptr);
        if (!sameOrder.mergeWith(SetTransformsCommand(registry, std::vector<TransformPose>{ poseA, poseB }, nullptr)))
        {
            std::cerr << "[Editor] selfTest FAIL: batch transform merge rejected same entities" << std::endl;
            return false;
        }
        if (otherOrder.mergeWith(SetTransformsCommand(registry, std::vector<TransformPose>{ poseA, poseB }, nullptr)))
        {
            std::cerr << "[Editor] selfTest FAIL: batch transform merge accepted a different selection" << std::endl;
            return false;
        }

        registry.destroy(a);
        registry.destroy(b);
        moveStack.clear();
    }

    // ---- 2d) E3：材质参数 + Render Tag 一条命令 ----
    {
        const entt::entity e = registry.create();
        auto material = std::make_shared<Material>();
        material->baseColorFactor = glm::vec4(1.0f);
        material->metallicFactor = 1.0f;
        material->roughnessFactor = 1.0f;
        MaterialComponent materialComp;
        materialComp.material = material;
        registry.emplace<MaterialComponent>(e, materialComp);
        registry.emplace<RenderTagComponent>(e);

        MaterialSnapshot before;
        before.baseColor = material->baseColorFactor;
        before.metallic = material->metallicFactor;
        before.roughness = material->roughnessFactor;
        before.alphaCutoff = material->alphaCutoff;
        before.alphaMode = static_cast<int>(material->alphaMode);

        MaterialSnapshot after = before;
        after.baseColor = glm::vec4(0.25f, 0.5f, 0.75f, 1.0f);
        after.metallic = 0.2f;
        after.roughness = 0.8f;

        CommandStack materialStack;
        materialStack.execute(std::make_unique<SetMaterialCommand>(
            registry, e, before, after, nullptr));
        if (material->metallicFactor != 0.2f || material->roughnessFactor != 0.8f ||
            materialStack.undoCount() != 1)
        {
            std::cerr << "[Editor] selfTest FAIL: material command did not apply (E3)" << std::endl;
            return false;
        }
        materialStack.undo();
        if (material->metallicFactor != 1.0f || material->baseColorFactor.z != 1.0f)
        {
            std::cerr << "[Editor] selfTest FAIL: material undo did not restore factors (E3)" << std::endl;
            return false;
        }

        auto* tag = registry.try_get<RenderTagComponent>(e);
        materialStack.execute(std::make_unique<SetRenderTagCommand>(
            registry, e, tag->isSkybox, tag->isGrid, true, false));
        if (!tag->isSkybox)
        {
            std::cerr << "[Editor] selfTest FAIL: render tag command did not apply (E3)" << std::endl;
            return false;
        }
        materialStack.undo();
        if (tag->isSkybox)
        {
            std::cerr << "[Editor] selfTest FAIL: render tag undo did not restore flags (E3)" << std::endl;
            return false;
        }

        // 同一实体的连续编辑必须能合并（拖滑杆只留一条撤销）。
        const SetMaterialCommand first(registry, e, before, after, nullptr);
        const SetMaterialCommand second(registry, e, after, before, nullptr);
        if (!second.mergeWith(first))
        {
            std::cerr << "[Editor] selfTest FAIL: material commands did not merge (E3)" << std::endl;
            return false;
        }

        registry.destroy(e);
        materialStack.clear();
    }

    // ---- 3) 场景描述 <-> JSON 往返 ----
    {
        scene::SceneDescription input;

        scene::EntityDescription a;
        a.name = "Root";
        a.translation = { 1.5f, -2.25f, 0.125f };
        a.rotation = { 0.1f, 0.2f, 0.3f };
        a.scale = { 2.0f, 2.0f, 2.0f };
        a.parentIndex = -1;
        a.meshPath = TINY_RESOURCE_DIR "Models/sphere.obj";
        a.isSkybox = false;
        // v3：六种 PropertyType 都要能进 JSON 再原值回来。这里用未注册的
        // 类型名，序列化层只负责语法往返；注册与否由 Scene 加载时决定。
        scene::ComponentRecord probe;
        probe.type = "test.sixTypes";
        probe.properties.push_back({ "flag", "Flag", scene::PropertyValue::fromBool(true) });
        probe.properties.push_back({ "count", "Count", scene::PropertyValue::fromInt(-7) });
        probe.properties.push_back({ "speed", "Speed", scene::PropertyValue::fromFloat(1.25f) });
        probe.properties.push_back({ "offset", "Offset", scene::PropertyValue::fromVec3(glm::vec3(0.5f, -2.0f, 3.25f)) });
        probe.properties.push_back({ "tint", "Tint", scene::PropertyValue::fromColor(glm::vec4(0.25f, 0.5f, 0.75f, 1.0f)) });
        probe.properties.push_back({ "note", "Note", scene::PropertyValue::fromString("ecs") });
        a.components.push_back(std::move(probe));
        input.entities.push_back(a);

        scene::EntityDescription b;
        b.name = "Child With Space";
        b.parentIndex = 0;                 // 引用数组下标
        b.meshPath = TINY_RESOURCE_DIR "Models/DamagedHelmet/DamagedHelmet.obj";
        b.material.present = true;
        b.material.name = "glTF/Default";
        b.material.baseColorFactor = { 0.2f, 0.4f, 0.6f, 1.0f };
        b.material.metallicFactor = 0.75f;
        b.material.roughnessFactor = 0.35f;
        input.entities.push_back(b);



        scene::EntityDescription terrain;
        terrain.name = "Terrain";
        terrain.isTerrain = true;
        terrain.terrainConfig.seed = 98765u;
        terrain.terrainConfig.resolutionX = 33;
        terrain.terrainConfig.resolutionZ = 31;
        terrain.terrainConfig.sizeX = 120.0f;
        terrain.terrainConfig.sizeZ = 80.0f;
        terrain.terrainConfig.heightScale = 12.5f;
        terrain.terrainConfig.octaveCount = 5;
        terrain.terrainConfig.ridgeWeight = 0.4f;
        terrain.terrainConfig.heightCurve = 1.35f;
        terrain.terrainConfig.islandWeight = 0.7f;
        terrain.terrainConfig.islandRadius = 0.55f;
        terrain.terrainConfig.ridgeSharpness = 2.2f;
        terrain.terrainConfig.detailFrequency = 3.1f;
        terrain.terrainConfig.materialDetailStrength = 0.8f;
        terrain.terrainConfig.uvTiling = 1.7f;
        terrain.terrainConfig.chunkGridX = 3u;
        terrain.terrainConfig.chunkGridZ = 2u;
        terrain.terrainConfig.lodLevelCount = 2u;
        terrain.terrainConfig.lodDistanceScale = 1.6f;
        terrain.terrainConfig.surfaceStyle = terrain::TerrainSurfaceStyle::Alpine;
        input.entities.push_back(terrain);

        // D3b 的 3D 天空标记必须跟着场景存读（否则重新打开后天空退化成普通网格）。
        input.entities[0].isSkyGeometry = true;

        scene::SceneDescription output;
        std::string error;
        if (!SceneSerializer::roundTrip(input, output, error))
        {
            std::cerr << "[Editor] selfTest FAIL: roundTrip -> " << error << "\n";
            return false;
        }

        if (output.entities.size() != 3)
        {
            std::cerr << "[Editor] selfTest FAIL: entity count mismatch\n";
            return false;
        }
        if (!output.entities[0].isSkyGeometry || output.entities[1].isSkyGeometry ||
            output.entities[2].isSkyGeometry)
        {
            std::cerr << "[Editor] selfTest FAIL: skyGeometry flag lost in round trip\n";
            return false;
        }
        if (output.entities[1].parentIndex != 0)
        {
            std::cerr << "[Editor] selfTest FAIL: parentIndex lost in round trip\n";
            return false;
        }
        if (output.entities[0].translation != input.entities[0].translation)
        {
            std::cerr << "[Editor] selfTest FAIL: translation not preserved\n";
            return false;
        }
        if (output.entities[1].material.metallicFactor != 0.75f)
        {
            std::cerr << "[Editor] selfTest FAIL: material factor not preserved\n";
            return false;
        }
        if (output.entities[0].components.size() != 1 ||
            !output.entities[0].components[0].equivalentTo(input.entities[0].components[0]))
        {
            std::cerr << "[Editor] selfTest FAIL: component record not preserved in round trip\n";
            return false;
        }
        // 路径必须被还原成绝对路径（存盘时写相对，读回时拼回资源根）
        if (output.entities[0].meshPath != input.entities[0].meshPath)

        {

            std::cerr << "[Editor] selfTest FAIL: mesh path round trip mismatch: '"

                      << output.entities[0].meshPath << "'\n";

            return false;

        }

        if (!output.entities[2].isTerrain ||
            output.entities[2].terrainConfig.seed != 98765u ||
            output.entities[2].terrainConfig.resolutionX != 33u ||
            output.entities[2].terrainConfig.resolutionZ != 31u ||
            output.entities[2].terrainConfig.sizeX != 120.0f ||
            output.entities[2].terrainConfig.sizeZ != 80.0f ||
            output.entities[2].terrainConfig.heightScale != 12.5f ||
            output.entities[2].terrainConfig.octaveCount != 5u ||
            output.entities[2].terrainConfig.ridgeWeight != 0.4f ||
            output.entities[2].terrainConfig.heightCurve != 1.35f ||
            output.entities[2].terrainConfig.islandWeight != 0.7f ||
            output.entities[2].terrainConfig.islandRadius != 0.55f ||
            output.entities[2].terrainConfig.ridgeSharpness != 2.2f ||
            output.entities[2].terrainConfig.detailFrequency != 3.1f ||
            output.entities[2].terrainConfig.materialDetailStrength != 0.8f ||
            output.entities[2].terrainConfig.uvTiling != 1.7f ||
            output.entities[2].terrainConfig.chunkGridX != 3u ||
            output.entities[2].terrainConfig.chunkGridZ != 2u ||
            output.entities[2].terrainConfig.lodLevelCount != 2u ||
            output.entities[2].terrainConfig.lodDistanceScale != 1.6f ||
            output.entities[2].terrainConfig.surfaceStyle != terrain::TerrainSurfaceStyle::Alpine)
        {
            std::cerr << "[Editor] selfTest FAIL: terrain params lost in round trip\n";
            return false;
        }
        if (!output.entities[2].meshPath.empty())
        {
            std::cerr << "[Editor] selfTest FAIL: terrain wrote a GPU mesh path\n";
            return false;
        }
    }

    return true;
}

bool EditorLayer::selfTestWithScene()
{
    if (!state.services.scene || !state.services.registry)
    {
        std::cerr << "[Editor] selfTestWithScene FAIL: no scene bound\n";
        return false;
    }

    std::string gpuTerrainError;
    if (!state.services.scene->selfTestTerrainCompute(gpuTerrainError))
    {
        std::cerr << "[Editor] selfTestWithScene FAIL: GPU terrain compute: "
                  << gpuTerrainError << "\n";
        return false;
    }

    entt::registry& registry = *state.services.registry;
    const std::string cubePath = std::string(TINY_RESOURCE_DIR) + "Models/debug_cube.obj";

    const size_t meshesBefore = registry.view<MeshComponent>().size();
    const size_t entitiesBefore = registry.view<TransformComponent>().size();

    // 用命令创建，而不是直接调 createMeshEntity —— 要验证的正是"命令能撤销"。
    auto command = std::make_unique<CreateEntityCommand>(
        registry, *state.services.scene, cubePath, "EditorSelfTestCube");
    CreateEntityCommand* raw = command.get();
    state.commands.execute(std::move(command));

    const entt::entity created = raw->currentEntity();
    if (created == entt::null)
    {
        std::cerr << "[Editor] selfTestWithScene FAIL: CreateEntityCommand produced null entity\n";
        return false;
    }
    if (registry.view<MeshComponent>().size() != meshesBefore + 1)
    {
        std::cerr << "[Editor] selfTestWithScene FAIL: mesh count not incremented\n";
        return false;
    }

    // 撤销：实体必须消失，且模型不能泄漏（这里只看实体数）
    state.commands.undo();
    if (registry.view<MeshComponent>().size() != meshesBefore ||
        registry.view<TransformComponent>().size() != entitiesBefore)
    {
        std::cerr << "[Editor] selfTestWithScene FAIL: undo did not remove entity\n";
        return false;
    }

    // 重做：走快照路径（不重新读盘），实体必须回来
    state.commands.redo();
    if (registry.view<MeshComponent>().size() != meshesBefore + 1)
    {
        std::cerr << "[Editor] selfTestWithScene FAIL: redo did not restore entity\n";
        return false;
    }

    // 清理：撤销回原状并清空历史，避免影响后续帧与截图
    state.commands.undo();
    state.commands.clear();
    state.selection.clear();

    if (registry.view<MeshComponent>().size() != meshesBefore)
    {
        std::cerr << "[Editor] selfTestWithScene FAIL: scene not restored after cleanup\n";
        return false;
    }

    // ---- F2 / D-18: terrain command, snapshot redo, and regeneration ----
    {
        terrain::TerrainConfig config;
        config.seed = 777u;
        config.resolutionX = 33;
        config.resolutionZ = 33;
        config.sizeX = 40.0f;
        config.sizeZ = 40.0f;
        config.heightScale = 8.0f;

        auto terrainCommand = std::make_unique<CreateTerrainCommand>(
            registry, *state.services.scene, config, "EditorSelfTestTerrain",
            glm::vec3(0.0f));
        CreateTerrainCommand* terrainCommandRaw = terrainCommand.get();
        state.commands.execute(std::move(terrainCommand));

        entt::entity terrainEntity = terrainCommandRaw->currentEntity();
        if (terrainEntity == entt::null || !registry.valid(terrainEntity))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: CreateTerrainCommand produced null entity\n";
            return false;
        }

        auto* terrainComp = registry.try_get<TerrainComponent>(terrainEntity);
        auto* terrainMesh = registry.try_get<MeshComponent>(terrainEntity);
        auto* terrainBounds = registry.try_get<BoundsComponent>(terrainEntity);
        if (!terrainComp || !terrainMesh || !terrainMesh->model || !terrainBounds ||
            !terrainBounds->getLocal().valid)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: terrain components incomplete\n";
            return false;
        }
        const auto& terrainSubMeshes = terrainMesh->model->getSubMeshes();
        bool chunkBoundsValid = terrainSubMeshes.size() == 12u;
        uint32_t lodSubMeshCounts[3] = {};
        for (const SubMesh& subMesh : terrainSubMeshes)
        {
            chunkBoundsValid = chunkBoundsValid && subMesh.hasBounds &&
                subMesh.isTerrainChunk && subMesh.terrainLod < 3u &&
                subMesh.indexCount > 0u &&
                subMesh.terrainSurfaceIndexCount > 0u &&
                subMesh.terrainSurfaceIndexCount <= subMesh.indexCount &&
                subMesh.boundsMin.x <= subMesh.boundsMax.x &&
                subMesh.boundsMin.z <= subMesh.boundsMax.z;
            if (subMesh.terrainLod < 3u)
                lodSubMeshCounts[subMesh.terrainLod] += 1u;
        }
        chunkBoundsValid = chunkBoundsValid &&
            lodSubMeshCounts[0] == 4u && lodSubMeshCounts[1] == 4u &&
            lodSubMeshCounts[2] == 4u;

        if (!terrainComp->generated ||
            terrainComp->vertexCount == 0u ||
            terrainComp->indexCount == 0u ||
            terrainMesh->model->getVertexCount() != terrainComp->vertexCount ||
            terrainMesh->model->getIndexCount() != terrainComp->indexCount ||
            !chunkBoundsValid)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: terrain counts/generated state mismatch\n";
            return false;
        }
        if (registry.any_of<MaterialComponent>(terrainEntity))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: terrain unexpectedly owns a material slot\n";
            return false;
        }

        if (!terrainComp->cpuHeightField ||
            !terrainComp->cpuHeightField->generatedOnGpu ||
            terrainComp->cpuHeightField->width != config.resolutionX ||
            terrainComp->cpuHeightField->height != config.resolutionZ)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: GPU terrain collision HeightField missing\n";
            return false;
        }

        // ---- B17：五种笔刷各一条操作记录，撤销全部可逆 ----
        // 用一块独立地形跑笔画：上面那条 CreateTerrainCommand 的撤销/重做断言
        // 要求复用模型指针与 revision，任何后加的地形编辑都会把它撞坏。
        {
            EditorState& editorState = state;
            Scene& brushScene = *state.services.scene;
            const entt::entity brushEntity = brushScene.createTerrainEntity(
                config, std::string("B17 brush terrain"), glm::vec3(0.0f, 0.0f, -200.0f));
            brushScene.waitForTerrainGeneration();
            Scene::TerrainEditSnapshot original;
            if (brushEntity == entt::null ||
                !brushScene.getRegistry().any_of<TerrainComponent>(brushEntity) ||
                !brushScene.captureTerrainEdits(brushEntity, original))
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: B17 capture original\n";
                return false;
            }

            const terrain::TerrainBrushMode brushModes[5] = {
                terrain::TerrainBrushMode::Raise,
                terrain::TerrainBrushMode::Lower,
                terrain::TerrainBrushMode::Smooth,
                terrain::TerrainBrushMode::Flatten,
                terrain::TerrainBrushMode::Paint
            };
            const terrain::TerrainBrushFalloff brushFalloffs[5] = {
                terrain::TerrainBrushFalloff::Smooth,
                terrain::TerrainBrushFalloff::Linear,
                terrain::TerrainBrushFalloff::Sharp,
                terrain::TerrainBrushFalloff::Constant,
                terrain::TerrainBrushFalloff::Smooth
            };

            std::vector<Scene::TerrainEditSnapshot> afterStrokes;
            for (int strokeIndex = 0; strokeIndex < 5; ++strokeIndex)
            {
                editor::TerrainBrushStroke stroke;
                if (!stroke.begin(brushScene))
                {
                    std::cerr << "[Editor] selfTestWithScene FAIL: B17 stroke did not begin\n";
                    return false;
                }

                terrain::TerrainBrushSettings brush;
                brush.center = glm::vec3(0.0f, 0.0f, -200.0f);
                brush.radius = 6.0f;
                brush.strength = (brushModes[strokeIndex] == terrain::TerrainBrushMode::Smooth ||
                                  brushModes[strokeIndex] == terrain::TerrainBrushMode::Flatten)
                    ? 0.7f : 3.0f;
                brush.paintAmount = 0.8f;
                brush.mode = brushModes[strokeIndex];
                brush.falloff = brushFalloffs[strokeIndex];

                Scene::TerrainSculptResult result;
                std::string errorMessage;
                if (!stroke.apply(brushScene, brush, result, errorMessage) ||
                    result.modifiedVertices == 0u)
                {
                    std::cerr << "[Editor] selfTestWithScene FAIL: B17 stroke "
                              << strokeIndex << " applied nothing (" << errorMessage << ")\n";
                    return false;
                }

                std::unique_ptr<Command> command = stroke.end(brushScene);
                if (!command)
                {
                    std::cerr << "[Editor] selfTestWithScene FAIL: B17 stroke "
                              << strokeIndex << " produced no command\n";
                    return false;
                }
                editorState.commands.execute(std::move(command));

                Scene::TerrainEditSnapshot after;
                if (!brushScene.captureTerrainEdits(brushEntity, after))
                {
                    std::cerr << "[Editor] selfTestWithScene FAIL: B17 capture after\n";
                    return false;
                }
                afterStrokes.push_back(std::move(after));
            }

            // 撤 5 次必须精确回到落笔前：多一条记录会留有高度，少一条会多退。
            for (int undoIndex = 0; undoIndex < 5; ++undoIndex)
            {
                if (!editorState.commands.canUndo())
                {
                    std::cerr << "[Editor] selfTestWithScene FAIL: B17 undo stack ran dry at "
                              << undoIndex << "\n";
                    return false;
                }
                editorState.commands.undo();
            }
            Scene::TerrainEditSnapshot restored;
            brushScene.captureTerrainEdits(brushEntity, restored);
            if (!(restored == original))
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: B17 undo did not restore heights/paint"
                          << " | heights=" << restored.heights.size()
                          << "/" << original.heights.size()
                          << " paint=" << restored.paint.size()
                          << "/" << original.paint.size() << "\n";
                return false;
            }

            for (int redoIndex = 0; redoIndex < 5; ++redoIndex)
                editorState.commands.redo();
            Scene::TerrainEditSnapshot redone;
            brushScene.captureTerrainEdits(brushEntity, redone);
            if (!(redone == afterStrokes.back()))
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: B17 redo did not reach the last stroke\n";
                return false;
            }
            for (int undoIndex = 0; undoIndex < 5; ++undoIndex)
                editorState.commands.undo();

            std::cout << "[Editor] terrain brush B17 PASS | strokes=5 records=5"
                      << " heights=" << original.heights.size()
                      << " paint=" << afterStrokes.back().paint.size() << "\n";

            // 收掉测试地形，别把多出来的实体/网格留给后面的计数断言。
            brushScene.destroyEntity(brushEntity);
            brushScene.waitForTerrainGeneration();
        }

        const terrain::HeightField& collisionField = *terrainComp->cpuHeightField;
        const float expectedCenterHeight = collisionField.worldHeightAt(0.0f, 0.0f);
        float localHeight = 0.0f;
        float worldHeight = 0.0f;
        glm::vec3 terrainHit{};
        float terrainDistance = 0.0f;
        if (!state.services.scene->sampleTerrainHeightLocal(
                terrainEntity, 0.0f, 0.0f, localHeight) ||
            std::abs(localHeight - expectedCenterHeight) > 1e-4f ||
            !state.services.scene->sampleTerrainHeightWorld(
                terrainEntity, 0.0f, 0.0f, worldHeight) ||
            std::abs(worldHeight - expectedCenterHeight) > 1e-2f ||
            !state.services.scene->raycastTerrain(
                terrainEntity, glm::vec3(0.0f, 100.0f, 0.0f),
                glm::vec3(0.0f, -1.0f, 0.0f), terrainHit, terrainDistance) ||
            std::abs(terrainHit.y - expectedCenterHeight) > 1e-2f ||
            terrainDistance <= 0.0f)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: terrain collision query mismatch\n";
            return false;
        }
        if (state.services.scene->sampleTerrainHeightLocal(
                terrainEntity, config.sizeX, 0.0f, localHeight) ||
            state.services.scene->raycastTerrain(
                terrainEntity, glm::vec3(config.sizeX, 100.0f, 0.0f),
                glm::vec3(0.0f, -1.0f, 0.0f), terrainHit, terrainDistance))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: terrain collision accepted out-of-bounds query\n";
            return false;
        }

        const std::shared_ptr<Model> firstModel = terrainMesh->model;
        const uint64_t firstRevision = terrainComp->revision;

        state.commands.undo();
        if (registry.valid(terrainEntity) ||
            registry.view<MeshComponent>().size() != meshesBefore ||
            registry.view<TransformComponent>().size() != entitiesBefore)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: terrain undo did not remove entity\n";
            return false;
        }

        state.commands.redo();
        terrainEntity = terrainCommandRaw->currentEntity();
        terrainComp = registry.try_get<TerrainComponent>(terrainEntity);
        terrainMesh = registry.try_get<MeshComponent>(terrainEntity);
        if (!terrainComp || !terrainMesh || terrainMesh->model != firstModel ||
            terrainComp->revision != firstRevision)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: terrain redo did not reuse snapshots\n";
            return false;
        }

        // Simulate a config edit (normally SetTerrainConfigCommand), then build
        // the new mesh outside the command and wrap both states in a command.
        terrainComp->config.seed = 778u;
        const TerrainComponent oldTerrain = *terrainComp;
        const MeshComponent oldMesh = *terrainMesh;
        auto* oldBounds = registry.try_get<BoundsComponent>(terrainEntity);
        auto* oldTag = registry.try_get<RenderTagComponent>(terrainEntity);
        if (!oldBounds || !oldTag)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: terrain snapshot components missing\n";
            return false;
        }
        const BoundsComponent oldBoundsSnapshot = *oldBounds;
        const RenderTagComponent oldTagSnapshot = *oldTag;

        std::string terrainError;
        if (!state.services.scene->regenerateTerrain(terrainEntity, terrainError))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: regenerateTerrain -> "
                      << terrainError << "\n";
            return false;
        }

        const TerrainComponent newTerrain = registry.get<TerrainComponent>(terrainEntity);
        const MeshComponent newMesh = registry.get<MeshComponent>(terrainEntity);
        const BoundsComponent newBounds = registry.get<BoundsComponent>(terrainEntity);
        const RenderTagComponent newTag = registry.get<RenderTagComponent>(terrainEntity);
        if (newMesh.model == oldMesh.model ||
            newTerrain.revision != oldTerrain.revision + 1u ||
            newTerrain.generatedConfig.seed != 778u)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: terrain was not regenerated\n";
            return false;
        }
        if (state.services.scene->getRetiredModelCount() == 0u)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: old terrain Model was not deferred\n";
            return false;
        }

        state.commands.execute(std::make_unique<RegenerateTerrainCommand>(
            registry, *state.services.scene, terrainEntity,
            oldTerrain, newTerrain,
            oldMesh, newMesh,
            oldBoundsSnapshot, newBounds,
            oldTagSnapshot, newTag));

        state.commands.undo();
        auto* undoneMesh = registry.try_get<MeshComponent>(terrainEntity);
        auto* undoneTerrain = registry.try_get<TerrainComponent>(terrainEntity);
        if (!undoneMesh || !undoneTerrain || undoneMesh->model != oldMesh.model ||
            undoneTerrain->generatedConfig.seed != 777u ||
            undoneTerrain->cpuHeightField != oldTerrain.cpuHeightField)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: regenerate undo did not restore old mesh\n";
            return false;
        }

        state.commands.redo();
        auto* redoneMesh = registry.try_get<MeshComponent>(terrainEntity);
        auto* redoneTerrain = registry.try_get<TerrainComponent>(terrainEntity);
        if (!redoneMesh || !redoneTerrain || redoneMesh->model != newMesh.model ||
            redoneTerrain->generatedConfig.seed != 778u)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: regenerate redo did not restore new mesh\n";
            return false;
        }

        // Stage 7: async CPU generation, main-thread upload, and stale-result
        // discard. Two requests are submitted back-to-back; only the newer one
        // may install a mesh and invoke its callback.
        auto* asyncTerrain = registry.try_get<TerrainComponent>(terrainEntity);
        auto* asyncMeshBefore = registry.try_get<MeshComponent>(terrainEntity);
        if (!asyncTerrain || !asyncMeshBefore || !asyncMeshBefore->model)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: async terrain pre-state missing\n";
            return false;
        }
        const uint64_t asyncRevisionBefore = asyncTerrain->revision;
        const std::shared_ptr<Model> asyncModelBefore = asyncMeshBefore->model;

        bool firstCallback = false;
        bool secondCallback = false;
        bool secondSuccess = false;
        asyncTerrain->config.seed = 779u;
        const bool firstSubmitted = state.services.scene->requestRegenerateTerrain(
            terrainEntity, [&firstCallback](bool, const std::string&)
            {
                firstCallback = true;
            });

        asyncTerrain->config.seed = 780u;
        const bool secondSubmitted = state.services.scene->requestRegenerateTerrain(
            terrainEntity, [&secondCallback, &secondSuccess](bool success, const std::string&)
            {
                secondCallback = true;
                secondSuccess = success;
            });

        if (!asyncTerrain->generating)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: async request did not mark generating\n";
            return false;
        }

        state.services.scene->waitForTerrainGeneration();

        auto* asyncTerrainAfter = registry.try_get<TerrainComponent>(terrainEntity);
        auto* asyncMeshAfter = registry.try_get<MeshComponent>(terrainEntity);
        if (!firstSubmitted || !secondSubmitted || firstCallback ||
            !secondCallback || !secondSuccess ||
            !asyncTerrainAfter || !asyncMeshAfter || !asyncMeshAfter->model)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: async terrain request/callback mismatch\n";
            return false;
        }
        if (asyncTerrainAfter->generating ||
            asyncTerrainAfter->revision != asyncRevisionBefore + 1u ||
            asyncTerrainAfter->generatedConfig.seed != 780u ||
            asyncMeshAfter->model == asyncModelBefore ||
            asyncTerrainAfter->lastGenerationMs <= 0.0)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: async terrain result/stale discard mismatch\n";
            return false;
        }
        std::cout << "[Editor] async terrain generation PASS"
                  << " | stale discarded, revision=" << asyncTerrainAfter->revision << "\n";

        // Undo regeneration, then the terrain creation command.
        state.commands.undo();
        state.commands.undo();
        state.commands.clear();
        state.selection.clear();
        if (registry.view<MeshComponent>().size() != meshesBefore ||
            registry.view<TransformComponent>().size() != entitiesBefore)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: terrain test cleanup failed\n";
            return false;
        }
    }

    // ---- 2j) F3：挖一格 / 放回去（VoxelEditCommand）----
    {
        Scene* testScene = state.services.scene;
        if (testScene == nullptr)
        {
            std::cerr << "[Editor] selfTest FAIL: voxel edit requires a scene" << std::endl;
            return false;
        }

        const entt::entity voxelWorld = testScene->createVoxelWorld(9090ull, 0, 0);
        testScene->waitForVoxelBuilds();
        if (voxelWorld == entt::null)
        {
            std::cerr << "[Editor] selfTest FAIL: voxel world creation failed" << std::endl;
            return false;
        }

        glm::ivec3 hitBlock(0);
        glm::ivec3 hitNormal(0);
        float hitDistance = 0.0f;
        const bool hit = testScene->raycastVoxelWorld(
            glm::vec3(16.5f, 60.0f, 16.5f), glm::vec3(0.0f, -1.0f, 0.0f), 100.0f,
            hitBlock, hitNormal, hitDistance, nullptr, voxelWorld);

        const uint8_t before = testScene->getVoxelBlock(
            voxelWorld, hitBlock.x, hitBlock.y, hitBlock.z);

        // 视口里点中 chunk 实体时必须解析到世界管理器，否则删除/变换会落到
        // 一个随时会被重建的内部实体上（Ctrl+左键多选与笔刷也因此不打架）。
        entt::entity pickedChunk = entt::null;
        for (auto [entity, chunk] : registry.view<VoxelChunkComponent>().each())
        {
            if (chunk.world == voxelWorld)
            {
                pickedChunk = entity;
                break;
            }
        }
        const bool resolvesToWorld = pickedChunk != entt::null &&
            testScene->resolveVoxelChunkOwner(pickedChunk) == voxelWorld;

        CommandStack voxelStack;
        voxelStack.execute(std::make_unique<VoxelEditCommand>(
            *testScene, voxelWorld, hitBlock.x, hitBlock.y, hitBlock.z, before, 0));
        const bool dug = before != 0u && hit &&
                         testScene->getVoxelBlock(voxelWorld, hitBlock.x, hitBlock.y, hitBlock.z) == 0u &&
                         voxelStack.undoCount() == 1;
        // 持久化（tech-debt #19）：挖掉后 capture 必须正好记下这一格 Air。
        bool captureOk = false;
        {
            const scene::SceneDescription captured = testScene->captureDescription();
            for (const scene::VoxelWorldDescription& world : captured.voxelWorlds)
            {
                if (world.seed != 9090ull)
                    continue;
                for (const scene::VoxelChunkDescription& chunk : world.chunks)
                    for (const scene::VoxelBlockEdit& edit : chunk.edits)
                        if (edit.x == voxel::Chunk::toLocal(hitBlock.x) &&
                            edit.y == voxel::Chunk::toLocal(hitBlock.y) &&
                            edit.z == voxel::Chunk::toLocal(hitBlock.z) &&
                            edit.block == 0u)
                            captureOk = true;
            }
        }

        voxelStack.undo();
        const bool restored = testScene->getVoxelBlock(
            voxelWorld, hitBlock.x, hitBlock.y, hitBlock.z) == before;

        // JSON 往返：手搓一个只含体素差分的描述，序列化再读回必须逐字段一致。
        scene::SceneDescription voxelOnly;
        scene::VoxelWorldDescription worldDesc;
        worldDesc.seed = 9090ull;
        worldDesc.radiusChunks = 1;
        worldDesc.baseY = 2;
        scene::VoxelChunkDescription chunkDesc;
        chunkDesc.chunkX = -1;
        chunkDesc.chunkZ = 3;
        chunkDesc.edits.push_back(scene::VoxelBlockEdit{
            4, 5, 6, static_cast<uint8_t>(voxel::BlockId::Brick) });
        worldDesc.chunks.push_back(chunkDesc);
        voxelOnly.voxelWorlds.push_back(worldDesc);

        scene::SceneDescription roundTripped;
        std::string roundTripError;
        bool jsonOk = SceneSerializer::roundTrip(voxelOnly, roundTripped, roundTripError);
        if (jsonOk)
        {
            jsonOk = roundTripped.voxelWorlds.size() == 1 &&
                     roundTripped.voxelWorlds[0].seed == 9090ull &&
                     roundTripped.voxelWorlds[0].radiusChunks == 1 &&
                     roundTripped.voxelWorlds[0].baseY == 2 &&
                     roundTripped.voxelWorlds[0].chunks.size() == 1 &&
                     roundTripped.voxelWorlds[0].chunks[0].chunkX == -1 &&
                     roundTripped.voxelWorlds[0].chunks[0].chunkZ == 3 &&
                     roundTripped.voxelWorlds[0].chunks[0].edits.size() == 1 &&
                     roundTripped.voxelWorlds[0].chunks[0].edits[0].x == 4 &&
                     roundTripped.voxelWorlds[0].chunks[0].edits[0].y == 5 &&
                     roundTripped.voxelWorlds[0].chunks[0].edits[0].z == 6 &&
                     roundTripped.voxelWorlds[0].chunks[0].edits[0].block ==
                         static_cast<uint8_t>(voxel::BlockId::Brick);
        }

        // 清理：体素世界是独立管理器 + chunk 实体，测试结束要全删掉。
        std::vector<entt::entity> chunks;
        for (auto [entity, chunk] : registry.view<VoxelChunkComponent>().each())
        {
            if (chunk.world == voxelWorld)
                chunks.push_back(entity);
        }
        for (entt::entity entity : chunks)
            testScene->destroyEntity(entity);
        testScene->destroyEntity(voxelWorld);

        if (!hit || !dug || !restored || !resolvesToWorld || !captureOk || !jsonOk)
        {
            std::cerr << "[Editor] selfTest FAIL: voxel dig/undo (hit=" << hit
                      << " dug=" << dug << " restored=" << restored
                      << " resolve=" << resolvesToWorld << " capture=" << captureOk
                      << " json=" << jsonOk << " jsonError=" << roundTripError << ")" << std::endl;
            return false;
        }
        std::cout << "[Editor] voxel edit selfTest PASS | dug and restored ("
                  << hitBlock.x << "," << hitBlock.y << "," << hitBlock.z
                  << "), capture + json round trip" << std::endl;
    }

    // ---- 2i) tech-debt #19：异步创建地形（实体先出现，几何后台合成） ----
    {
        Scene& scene = *state.services.scene;
        const size_t meshesBefore = registry.view<MeshComponent>().size();

        // 用 UI 默认档（257x257）量，这才是"点一下创建地形"的真实成本。
        terrain::TerrainConfig asyncConfig;
        asyncConfig.seed = 4321u;
        asyncConfig.localColorRange = false;

        // 同配置先量一次同步创建，作为"异步到底省了多少"的对照。
        const auto syncStart = std::chrono::steady_clock::now();
        const entt::entity syncCreated = scene.createTerrainEntity(
            asyncConfig, "SyncTerrainProbe", glm::vec3(0.0f));
        const double syncMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - syncStart).count();
        if (syncCreated != entt::null)
            scene.destroyEntity(syncCreated);

        const auto submitStart = std::chrono::steady_clock::now();
        const entt::entity created = scene.createTerrainEntityAsync(
            asyncConfig, "AsyncTerrain", glm::vec3(0.0f));
        const double submitMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - submitStart).count();

        const auto* whileGenerating = registry.try_get<TerrainComponent>(created);
        const bool entityExistsImmediately = created != entt::null && registry.valid(created);
        const bool stillGenerating = whileGenerating != nullptr &&
                                     whileGenerating->generating && !whileGenerating->generated;
        const bool noMeshYet = registry.try_get<MeshComponent>(created) == nullptr;

        scene.waitForTerrainGeneration();

        const auto* built = registry.try_get<TerrainComponent>(created);
        const auto* builtMesh = registry.try_get<MeshComponent>(created);
        const bool geometryReady = built != nullptr && built->generated && !built->generating &&
                                   built->vertexCount > 0u && builtMesh != nullptr &&
                                   builtMesh->model != nullptr;

        if (!entityExistsImmediately || !stillGenerating || !noMeshYet || !geometryReady)
        {
            std::cerr << "[Scene] async terrain create selfTest FAIL | exists="
                      << entityExistsImmediately << " generating=" << stillGenerating
                      << " noMesh=" << noMeshYet << " ready=" << geometryReady << std::endl;
            return false;
        }
        std::cout << "[Scene] async terrain create selfTest PASS | sync=" << syncMs
                  << " ms, async submit=" << submitMs
                  << " ms, vertices=" << built->vertexCount << std::endl;

        scene.destroyEntity(created);
        if (registry.view<MeshComponent>().size() != meshesBefore)
        {
            std::cerr << "[Scene] async terrain create selfTest FAIL: cleanup mismatch" << std::endl;
            return false;
        }
    }

    // ---- B-01: independent streaming chunks + manager serialization ----
    {
        Scene& scene = *state.services.scene;
        // 这个块只关心"自己创建的 chunk 是否清干净"，所以基线要在这里取：
        // 更早的用例（新建场景 / 体素世界）可能已经改变过 MeshComponent 总数。
        const size_t streamingMeshesBefore = registry.view<MeshComponent>().size();
        const glm::vec3 cameraBefore = scene.getCameraTransform().getTranslation();

        terrain::TerrainConfig chunkConfig;
        chunkConfig.seed = 9001u;
        chunkConfig.resolutionX = 17u;
        chunkConfig.resolutionZ = 17u;
        chunkConfig.sizeX = 16.0f;
        chunkConfig.sizeZ = 16.0f;
        chunkConfig.heightScale = 3.0f;
        chunkConfig.lodLevelCount = 2u;
        chunkConfig.localColorRange = false;
        chunkConfig.skirtsEnabled = false;

        const entt::entity manager = scene.createStreamingTerrain(
            chunkConfig, 1, 2, "StreamingSelfTest");
        if (manager == entt::null || !scene.hasStreamingTerrain())
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming terrain manager missing\n";
            return false;
        }
        const int32_t centerX = static_cast<int32_t>(
            std::floor(cameraBefore.x / chunkConfig.sizeX));
        const int32_t centerZ = static_cast<int32_t>(
            std::floor(cameraBefore.z / chunkConfig.sizeZ));
        const auto chunkKey = [](int32_t x, int32_t z)
        {
            return (static_cast<int64_t>(static_cast<uint32_t>(x)) << 32) |
                   static_cast<uint32_t>(z);
        };

        const auto countLoadedChunks = [&registry]()
        {
            size_t loaded = 0;
            for (auto [entity, chunk, terrain, mesh] :
                 registry.view<TerrainChunkComponent, TerrainComponent, MeshComponent>().each())
            {
                (void)entity;
                (void)chunk;
                if (terrain.generated && !terrain.generating && mesh.model &&
                    terrain.meshGeneratedOnGpu &&
                    terrain.cpuHeightField && terrain.cpuHeightField->generatedOnGpu)
                    ++loaded;
            }
            return loaded;
        };

        if (scene.getInFlightTerrainGpuRequests() == 0u ||
            countLoadedChunks() != 0u)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming heightfield stage did not stay async\n";
            return false;
        }

        constexpr size_t expectedChunks = 9u;
        for (uint32_t frame = 0; frame < 20 && countLoadedChunks() < expectedChunks; ++frame)
        {
            scene.refreshStreamingTerrain();
            scene.waitForTerrainGeneration();
        }

        if (scene.getStreamingTerrainChunkCount() != expectedChunks ||
            countLoadedChunks() != expectedChunks)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streamed chunk set did not settle | "
                      << "mapped=" << scene.getStreamingTerrainChunkCount()
                      << " loaded=" << countLoadedChunks() << "\n";
            return false;
        }

        std::unordered_set<const Model*> chunkModels;
        std::unordered_map<int64_t, entt::entity> chunksByKey;
        for (auto [entity, chunk, terrain, mesh] :
             registry.view<TerrainChunkComponent, TerrainComponent, MeshComponent>().each())
        {
            chunkModels.insert(mesh.model.get());
            chunksByKey[chunkKey(chunk.chunkX, chunk.chunkZ)] = entity;
            if (mesh.model->getSubMeshes().size() != chunkConfig.lodLevelCount)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: streamed chunk LOD count mismatch\n";
                return false;
            }
        }
        if (chunkModels.size() != expectedChunks)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streamed chunks do not own independent Models\n";
            return false;
        }

        const auto leftIt = chunksByKey.find(chunkKey(centerX, centerZ));
        const auto rightIt = chunksByKey.find(chunkKey(centerX + 1, centerZ));
        if (leftIt == chunksByKey.end() || rightIt == chunksByKey.end())
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: adjacent streamed chunks missing\n";
            return false;
        }
        const TerrainComponent& left = registry.get<TerrainComponent>(leftIt->second);
        const TerrainComponent& right = registry.get<TerrainComponent>(rightIt->second);
        for (uint32_t sample = 0; sample <= 4u; ++sample)
        {
            const float t = static_cast<float>(sample) / 4.0f;
            const float leftLocalZ = -chunkConfig.sizeZ * 0.5f + t * chunkConfig.sizeZ;
            const float globalZ = left.config.sampleOriginZ + leftLocalZ;
            const float rightLocalZ = globalZ - right.config.sampleOriginZ;
            const float leftHeight = left.cpuHeightField->worldHeightAt(
                chunkConfig.sizeX * 0.5f, leftLocalZ);
            const float rightHeight = right.cpuHeightField->worldHeightAt(
                -chunkConfig.sizeX * 0.5f, rightLocalZ);
            if (std::abs(leftHeight - rightHeight) > 1e-4f)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: streamed chunk seam height mismatch | "
                          << leftHeight << " vs " << rightHeight << "\n";
                return false;
            }
        }

        const entt::entity pickedChunk = leftIt->second;
        const auto* pickedTransform = registry.try_get<TransformComponent>(pickedChunk);
        glm::vec3 pickedHit{};
        float pickedDistance = 0.0f;
        if (!pickedTransform ||
            !scene.raycastTerrain(
                pickedChunk,
                glm::vec3(pickedTransform->getTranslation().x, 100.0f,
                          pickedTransform->getTranslation().z),
                glm::vec3(0.0f, -1.0f, 0.0f), pickedHit, pickedDistance) ||
            pickedDistance <= 0.0f ||
            scene.resolveTerrainChunkOwner(pickedChunk) != manager)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streamed chunk picking/owner mismatch\n";
            return false;
        }

        const double initialStreamingMaxMs = scene.getMaxStreamingUpdateMs();

        // Move three chunks: old ring must unload and the new radius must stream in.
        scene.getCameraTransform().setTranslation(
            cameraBefore + glm::vec3(chunkConfig.sizeX * 4.0f, 0.0f, 0.0f));
        const int32_t movedCenterX = centerX + 4;
        for (uint32_t frame = 0; frame < 20; ++frame)
        {
            scene.refreshStreamingTerrain();
            scene.waitForTerrainGeneration();
        }

        const double movedStreamingMaxMs = scene.getMaxStreamingUpdateMs();
        if (initialStreamingMaxMs <= 0.0 || movedStreamingMaxMs <= 0.0 ||
            !std::isfinite(movedStreamingMaxMs))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming update timing invalid\n";
            return false;
        }

        bool movedSetValid = scene.getStreamingTerrainChunkCount() == expectedChunks;
        for (auto [entity, chunk] : registry.view<TerrainChunkComponent>().each())
        {
            (void)entity;
            if (std::max(std::abs(chunk.chunkX - movedCenterX),
                         std::abs(chunk.chunkZ - centerZ)) > 1)
                movedSetValid = false;
        }
        if (!movedSetValid || countLoadedChunks() != expectedChunks)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming unload/reload set invalid"
                      << " | mapped=" << scene.getStreamingTerrainChunkCount()
                      << " loaded=" << countLoadedChunks()
                      << " center=" << movedCenterX << "," << centerZ
                      << " valid=" << movedSetValid << "\n";
            for (auto [entity, chunk] : registry.view<TerrainChunkComponent>().each())
            {
                (void)entity;
                std::cerr << "  chunk " << chunk.chunkX << "," << chunk.chunkZ << "\n";
            }
            return false;
        }

        const entt::entity serializedCharacter = scene.createCharacterEntity(
            "B07 Serialized Character",
            scene.getCameraTransform().getTranslation() + glm::vec3(0.0f, 2.0f, 0.0f));
        if (serializedCharacter == entt::null)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: could not create serialized character\n";
            return false;
        }

        // F5-01：元数据组件必须走完整的 capture -> JSON -> build 链路。
        // 这里用默认 record 而不是包含 FeatureComponents.h，验证的是公开 API。
        std::optional<scene::ComponentRecord> spinBefore =
            scene.defaultComponentRecord("effects.spin");
        if (!spinBefore || !spinBefore->find("degreesPerSecond"))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: effects.spin not registered\n";
            return false;
        }
        spinBefore->find("degreesPerSecond")->value = scene::PropertyValue::fromFloat(90.0f);
        if (!scene.applyComponentRecord(serializedCharacter, *spinBefore) ||
            !scene.hasComponent(serializedCharacter, "effects.spin"))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: could not attach metadata component\n";
            return false;
        }

        // 场景级组件属于场景文档：改一个值，保存/加载后必须原样恢复。
        auto environment = scene.readComponent(scene.getSceneSettingsEntity(),
                                               "scene.environment");
        if (!environment || !environment->find("exposure"))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: scene environment missing\n";
            return false;
        }
        environment->find("exposure")->value = scene::PropertyValue::fromFloat(1.35f);
        if (!scene.applyComponentRecord(scene.getSceneSettingsEntity(), *environment))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: scene environment apply\n";
            return false;
        }

        const scene::SceneDescription captured = scene.captureDescription();
        int worldManagers = 0;
        int capturedChunks = 0;
        int capturedCharacters = 0;
        int capturedSpinComponents = 0;
        for (const scene::EntityDescription& entity : captured.entities)
        {
            if (entity.isTerrainWorld)
                ++worldManagers;
            if (entity.isTerrain && entity.terrainConfig.chunkGridX == 1u)
                ++capturedChunks;
            if (entity.isCharacter)
            {
                ++capturedCharacters;
                if (std::abs(entity.characterRadius - 0.35f) > 1e-5f ||
                    std::abs(entity.characterHeight - 1.8f) > 1e-5f)
                {
                    std::cerr << "[Editor] selfTestWithScene FAIL: character fields lost\n";
                    return false;
                }
            }
            for (const scene::ComponentRecord& record : entity.components)
            {
                if (record.type != "effects.spin")
                    continue;
                const scene::NamedProperty* property = record.find("degreesPerSecond");
                if (!property || std::abs(property->value.asFloat() - 90.0f) > 1e-5f)
                {
                    std::cerr << "[Editor] selfTestWithScene FAIL: metadata component value lost\n";
                    return false;
                }
                ++capturedSpinComponents;
            }
        }
        if (capturedSpinComponents != 1)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: metadata component not captured\n";
            return false;
        }
        if (!captured.sceneComponentsAuthored || captured.sceneComponents.size() != 26)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: scene components not captured | count="
                      << captured.sceneComponents.size() << "\n";
            return false;
        }
        scene::SceneDescription serialized;
        std::string serializationError;
        const bool roundTripOk = SceneSerializer::roundTrip(captured, serialized, serializationError);
        // 断言语义（2026-12-22 修正）：往返前后「地形流式管理器 / 单块地形 / 角色 / 场景级组件 / 实体总数」必须一致。
        // 旧写法把 1 / 0 / 1 / 24 写死：场景模板后来加了 3 个气候带实体（决策 257）、场景级组件从 24 涨到 26
        // （决策 250~260），硬编码就失真了。同时清掉了曾被旧版自检写进 test.scene.json 的 Runtime Player 实体。
        int rttManagers = 0;
        int rttChunks = 0;
        int rttCharacters = 0;
        for (const scene::EntityDescription& entity : serialized.entities)
        {
            if (entity.isTerrainWorld)
                ++rttManagers;
            if (entity.isTerrain && entity.terrainConfig.chunkGridX == 1u)
                ++rttChunks;
            if (entity.isCharacter)
                ++rttCharacters;
        }
        if (!roundTripOk || worldManagers != 1 || capturedCharacters < 1 ||
            !serialized.sceneComponentsAuthored ||
            serialized.sceneComponents.size() != captured.sceneComponents.size() ||
            serialized.entities.size() != captured.entities.size() ||
            rttManagers != worldManagers || rttChunks != capturedChunks ||
            rttCharacters != capturedCharacters)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming serialization | "
                      << serializationError << " | sceneComponents="
                      << serialized.sceneComponents.size() << "/" << captured.sceneComponents.size()
                      << " authored=" << serialized.sceneComponentsAuthored
                      << " worldManagers=" << rttManagers << "/" << worldManagers
                      << " chunks=" << rttChunks << "/" << capturedChunks
                      << " characters=" << rttCharacters << "/" << capturedCharacters
                      << " entities=" << serialized.entities.size() << "/" << captured.entities.size()
                      << "\n";
            return false;
        }
        {
            bool exposureRoundTrip = false;
            for (const scene::ComponentRecord& record : serialized.sceneComponents)
            {
                if (record.type != "scene.environment")
                    continue;
                const scene::NamedProperty* exposure = record.find("exposure");
                exposureRoundTrip = exposure &&
                    std::abs(exposure->value.asFloat() - 1.35f) <= 1e-4f;
            }
            if (!exposureRoundTrip)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: scene component value lost\n";
                return false;
            }
        }
        int roundTripManagers = 0;
        for (const scene::EntityDescription& entity : serialized.entities)
        {
            if (entity.isTerrainWorld)
            {
                ++roundTripManagers;
                if (entity.terrainLoadRadius != 1 ||
                    entity.terrainMaxLoadsPerFrame != 2u ||
                    entity.terrainWorldConfig.sizeX != chunkConfig.sizeX)
                {
                    std::cerr << "[Editor] selfTestWithScene FAIL: streaming manager fields lost\n";
                    return false;
                }
            }
        }
        if (roundTripManagers != 1)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming manager round-trip missing\n";
            return false;
        }

        // File-level save/load smoke, not only in-memory roundTrip. Some Windows
        // setups deny writes to the user TEMP directory (errno 13) even though it
        // is listed as writable, so fall back to a repo-local scratch directory.
        std::string fileError;
        std::filesystem::path scenePath =
            std::filesystem::temp_directory_path() / "tiny_streaming_selftest.scene.json";
        bool saved = SceneSerializer::saveToFile(serialized, scenePath.string(), fileError);
        if (!saved)
        {
            std::error_code scratchError;
            const std::filesystem::path scratchRoot =
                std::filesystem::current_path(scratchError) / ".tiny-streaming-selftest";
            if (!scratchError)
            {
                std::filesystem::create_directories(scratchRoot, scratchError);
                if (!scratchError)
                {
                    scenePath = scratchRoot / "tiny_streaming_selftest.scene.json";
                    saved = SceneSerializer::saveToFile(serialized, scenePath.string(), fileError);
                }
            }
        }
        if (!saved)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming save -> "
                      << fileError << "\n";
            return false;
        }
        scene::SceneDescription fileDescription;
        if (!SceneSerializer::loadFromFile(scenePath.string(), fileDescription, fileError))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming load -> "
                      << fileError << "\n";
            return false;
        }
        bool loadedSpin = false;
        for (const scene::EntityDescription& entity : fileDescription.entities)
        {
            for (const scene::ComponentRecord& record : entity.components)
            {
                if (record.type != "effects.spin")
                    continue;
                const scene::NamedProperty* property = record.find("degreesPerSecond");
                if (property && std::abs(property->value.asFloat() - 90.0f) <= 1e-5f)
                    loadedSpin = true;
            }
        }
        if (!loadedSpin)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: metadata component missing after load\n";
            return false;
        }
        std::error_code removeError;
        std::filesystem::remove(scenePath, removeError);

        // 父目录不存在时必须自动创建：编辑器默认文档路径是
        // Resources/Scenes/main.scene.json，而全新检出里该目录并不存在。
        {
            const std::filesystem::path nestedParent = ".tmp/editor-save-nested";
            std::error_code nestedErrorCode;
            std::filesystem::remove_all(nestedParent, nestedErrorCode);
            const std::filesystem::path nestedPath = nestedParent / "scene.json";

            std::string nestedError;
            if (!SceneSerializer::saveToFile(serialized, nestedPath.string(), nestedError))
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: save into missing parent -> "
                          << nestedError << "\n";
                return false;
            }
            if (!std::filesystem::exists(nestedPath))
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: missing parent save produced no file\n";
                return false;
            }
            std::filesystem::remove_all(nestedParent, nestedErrorCode);
            std::cout << "[Editor] scene save missing parent selfTest PASS | parent created"
                      << std::endl;
        }

        // Rebuild the scene from the serialized manager template. This clears
        // the old chunk set and must stream a fresh 3x3 set around the camera.
        const glm::vec3 movedCamera = scene.getCameraTransform().getTranslation();
        std::string rebuildError;
        if (!scene.buildFromDescription(fileDescription, rebuildError) ||
            !scene.hasStreamingTerrain())
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming rebuild -> "
                      << rebuildError << "\n";
            return false;
        }
        if (std::abs(scene.getSettings().exposure - 1.35f) > 1e-4f ||
            scene.captureSceneComponents().size() != 26)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: scene components missing after rebuild |"
                      << " exposure=" << scene.getSettings().exposure
                      << " count=" << scene.captureSceneComponents().size() << "\n";
            return false;
        }

        entt::entity restoredCharacter = entt::null;
        for (auto [entity, controller] : registry.view<CharacterControllerComponent>().each())
        {
            (void)controller;
            // 场景文件里可能本来就有其它角色实体（例如地图自带的 Runtime Player），
            // 这里要找回的是本测试创建的、带 effects.spin 元数据组件的那个角色。
            if (scene.hasComponent(entity, "effects.spin"))
            {
                restoredCharacter = entity;
                break;
            }
        }
        if (restoredCharacter == entt::null)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: character missing after rebuild\n";
            return false;
        }
        const auto* restoredController = registry.try_get<CharacterControllerComponent>(restoredCharacter);
        if (!restoredController ||
            std::abs(restoredController->radius - 0.35f) > 1e-5f ||
            std::abs(restoredController->height - 1.8f) > 1e-5f)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: character fields changed after rebuild\n";
            return false;
        }
        std::optional<scene::ComponentRecord> restoredSpin =
            scene.readComponent(restoredCharacter, "effects.spin");
        if (!restoredSpin || !restoredSpin->find("degreesPerSecond") ||
            std::abs(restoredSpin->find("degreesPerSecond")->value.asFloat() - 90.0f) > 1e-5f)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: metadata component missing after rebuild\n";
            return false;
        }

        // SetComponentRecordCommand 覆盖改值/撤销/重做；最后停在保存时的 90 度。
        std::optional<scene::ComponentRecord> spinAfter = restoredSpin;
        spinAfter->find("degreesPerSecond")->value = scene::PropertyValue::fromFloat(180.0f);
        state.commands.execute(std::make_unique<SetComponentRecordCommand>(
            scene, restoredCharacter, "effects.spin", restoredSpin, spinAfter, "Modify Component"));
        const auto spinEquals = [&scene, restoredCharacter](float expected) {
            const auto record = scene.readComponent(restoredCharacter, "effects.spin");
            if (!record)
                return false;
            const scene::NamedProperty* property = record->find("degreesPerSecond");
            return property && std::abs(property->value.asFloat() - expected) <= 1e-5f;
        };
        if (!spinEquals(180.0f))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: component command apply\n";
            return false;
        }
        state.commands.undo();
        if (!spinEquals(90.0f))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: component command undo\n";
            return false;
        }
        state.commands.redo();
        if (!spinEquals(180.0f))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: component command redo\n";
            return false;
        }
        state.commands.undo();
        state.commands.clear();

        // Render 面板的组件现在是即时编辑：控件一变就 apply。这条用例钉住它依赖的
        // 语义 —— 同一实体、同一组件的连续修改落在命令栈的合并窗口内，只留一条
        // 撤销记录（一次拖拽 = 一条 Ctrl+Z）。
        std::optional<scene::ComponentRecord> spinMerge =
            scene.readComponent(restoredCharacter, "effects.spin");
        if (!spinMerge)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: live edit source record missing\n";
            return false;
        }
        for (const float value : { 120.0f, 150.0f })
        {
            std::optional<scene::ComponentRecord> next = spinMerge;
            next->find("degreesPerSecond")->value = scene::PropertyValue::fromFloat(value);
            state.commands.execute(std::make_unique<SetComponentRecordCommand>(
                scene, restoredCharacter, "effects.spin", spinMerge, next, "Modify Component"));
            spinMerge = next;
        }
        if (!spinEquals(150.0f))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: live edit did not apply\n";
            return false;
        }
        state.commands.undo();
        if (!spinEquals(90.0f))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: live edit merged into one undo step\n";
            return false;
        }
        state.commands.clear();

        scene.destroyEntity(restoredCharacter);
        for (uint32_t frame = 0; frame < 20 && countLoadedChunks() < expectedChunks; ++frame)
        {
            scene.refreshStreamingTerrain();
            scene.waitForTerrainGeneration();
        }
        if (scene.getStreamingTerrainChunkCount() != expectedChunks ||
            countLoadedChunks() != expectedChunks)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming rebuild chunk set invalid\n";
            return false;
        }
        std::unordered_set<const Model*> rebuiltModels;
        for (auto [entity, chunk, terrain, mesh] :
             registry.view<TerrainChunkComponent, TerrainComponent, MeshComponent>().each())
        {
            (void)entity;
            (void)chunk;
            (void)terrain;
            rebuiltModels.insert(mesh.model.get());
        }
        if (rebuiltModels.size() != expectedChunks)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming rebuild Models not independent\n";
            return false;
        }

        const entt::entity rebuiltManager = scene.getStreamingTerrainEntity();
        auto deleteWorld = std::make_unique<DeleteEntityCommand>(
            registry, rebuiltManager, &scene);
        state.commands.execute(std::move(deleteWorld));
        if (scene.hasStreamingTerrain() ||
            registry.view<TerrainChunkComponent>().size() != 0u ||
            registry.valid(rebuiltManager))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: deleting streamed world leaked chunks\n";
            return false;
        }

        state.commands.undo();
        const entt::entity restoredManager = scene.getStreamingTerrainEntity();
        if (restoredManager == entt::null || !scene.hasStreamingTerrain())
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming delete undo did not re-adopt manager\n";
            return false;
        }
        for (uint32_t frame = 0; frame < 20 && countLoadedChunks() < expectedChunks; ++frame)
        {
            scene.refreshStreamingTerrain();
            scene.waitForTerrainGeneration();
        }
        if (scene.getStreamingTerrainChunkCount() != expectedChunks ||
            countLoadedChunks() != expectedChunks)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming delete undo did not restore chunks\n";
            return false;
        }

        state.commands.redo();
        if (scene.hasStreamingTerrain() ||
            registry.view<TerrainChunkComponent>().size() != 0u)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming delete redo left chunks\n";
            return false;
        }
        state.commands.undo();
        state.commands.clear();

        scene.destroyEntity(scene.getStreamingTerrainEntity());
        scene.getCameraTransform().setTranslation(cameraBefore);
        scene.refreshTransformsAndVisibility();
        // 这里只断言"流送 chunk 清干净"，不能比较全局 MeshComponent 数量：
        // 上面的 buildFromDescription() 会 clearEntities() 重建整个场景，体素世界等
        // 未进序列化的内容本来就会被清掉（见 docs/70-status/tech-debt.md 的体素持久化条目）。
        if (scene.hasStreamingTerrain() ||
            registry.view<TerrainChunkComponent>().size() != 0u)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: streaming manager cleanup leaked chunks"
                      << " (hasStreaming=" << scene.hasStreamingTerrain()
                      << " terrainChunks=" << registry.view<TerrainChunkComponent>().size()
                      << ")" << std::endl;
            return false;
        }
        std::cout << "[Editor] streamed terrain PASS | chunks=9 independentModels=9 "
                  << "seam=OK stitch=OK skirts=off gpuMesh=OK unload=OK rebuild=OK picking=OK deleteUndo=OK "
                  << "maxUpdateMs=" << movedStreamingMaxMs << "\n";
    }

    std::cout << "[Editor] scene selfTest PASS | create/undo/redo + terrain create/generate/collision/autodirty/gpucompute/streaming"
              << " (meshes=" << meshesBefore << ")\n";
    // ---- 4) 精确拾取：射线必须命中"更近"的球，而不是把相机包在里面的 Sponza ----
    // 这是 AABB 拾取失效的典型场景：Sponza 的 AABB 把相机包住，
    // 射线与它的入射距离恒为 0，于是点任何东西都选中 Sponza。
    if (state.services.scene && state.services.registry)
    {
        entt::registry& registry = *state.services.registry;
        Scene& scene = *state.services.scene;

        // 注意：不能用 sphere.obj —— 那是半径 1000 的天空盒球。
        const std::string spherePath = std::string(TINY_RESOURCE_DIR) + "Models/debug_cube.obj";
        const entt::entity sphere = scene.createMeshEntity(spherePath, "PickTestCube");
        if (sphere == entt::null)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: could not create test mesh\n";
            return false;
        }

        // 把球放到相机前方 6 个单位
        const TransformComponent& cameraTransform = scene.getCameraTransform();
        const glm::vec3 forward = glm::vec3{
            std::sin(cameraTransform.getEuler().y) * std::cos(cameraTransform.getEuler().x),
            -std::sin(cameraTransform.getEuler().x),
            std::cos(cameraTransform.getEuler().y) * std::cos(cameraTransform.getEuler().x)
        };
        const glm::vec3 spherePos = cameraTransform.getTranslation() + forward * 6.0f;
        registry.get<TransformComponent>(sphere).setTranslation(spherePos);
        registry.get<TransformComponent>(sphere).setScale(glm::vec3(1.0f));
        scene.markTransformDirty(sphere);

        // 刷新世界变换与包围盒，否则测试读到的是上一帧的旧数据
        scene.refreshTransformsAndVisibility();

        // 从相机中心朝球心打一条射线
        const glm::vec3 rayOrigin = cameraTransform.getTranslation();
        const glm::vec3 rayDir = glm::normalize(spherePos - rayOrigin);

        float hitDistance = 0.0f;
        const auto* worldTransform = registry.try_get<WorldTransformComponent>(sphere);
        const auto* meshComp = registry.try_get<MeshComponent>(sphere);
        if (!worldTransform || !meshComp || !meshComp->model)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: test mesh has no model\n";
            return false;
        }

        if (!meshComp->model->intersectRay(worldTransform->matrix, rayOrigin, rayDir, hitDistance))
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: ray missed the test mesh\n";
            return false;
        }

        // 命中点必须在"物体中心之前"（近侧），否则说明射线穿过去命中了别的东西。
        // 距离中心 6 个单位，所以近侧命中应 < 6。
        if (hitDistance <= 0.0f || hitDistance >= 6.0f)
        {
            std::cerr << "[Editor] selfTestWithScene FAIL: hit distance="
                      << hitDistance << " expected the near side (< 6)\n";
            return false;
        }

        // ---- 5) 包围盒必须跟随变换（否则拖拽时白框会留在原地）----
        // 这正是"拖动时包围盒和物体分开"的回归守卫：
        // 改完 TransformComponent 后必须 refreshTransformsAndVisibility()，
        // 否则 WorldBoundsComponent 停在上一帧。
        {
            auto* transform = registry.try_get<TransformComponent>(sphere);
            const auto* boundsBefore = registry.try_get<WorldBoundsComponent>(sphere);
            if (!transform || !boundsBefore || !boundsBefore->world.valid)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: sphere bounds missing\n";
                return false;
            }

            const glm::vec3 centerBefore = boundsBefore->world.center();

            // 模拟一次拖拽：沿世界 +Y 平移 3 个单位
            const glm::vec3 delta{ 0.0f, 3.0f, 0.0f };
            // No explicit markTransformDirty(): the component owner callback
            // must schedule the Scene dirty queue by itself.
            transform->setTranslation(transform->getTranslation() + delta);
            scene.refreshTransformsAndVisibility();

            const auto* boundsAfter = registry.try_get<WorldBoundsComponent>(sphere);
            if (!boundsAfter || !boundsAfter->world.valid)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: bounds missing after move\n";
                return false;
            }

            const glm::vec3 centerAfter = boundsAfter->world.center();
            if (glm::length((centerAfter - centerBefore) - delta) > 1e-3f)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: bounds did not follow transform (moved "
                          << glm::length(centerAfter - centerBefore) << ", expected 3)\n";
                return false;
            }

            if (scene.getLastWorldTransformUpdates() != 1u ||
                scene.getLastSpatialIndexUpdates() != 1u)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: dirty transform/spatial update count mismatch\n";
                return false;
            }
            scene.refreshTransformsAndVisibility();
            if (scene.getLastWorldTransformUpdates() != 0u ||
                scene.getLastSpatialIndexUpdates() != 0u)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: clean scene still rebuilt transforms/bounds\n";
                return false;
            }

            // BoundsComponent::markDirty() must enqueue spatial refresh without
            // an explicit Scene::markSpatialDirty().
            auto* changedBounds = registry.try_get<BoundsComponent>(sphere);
            if (!changedBounds)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: bounds missing before dirty callback test\n";
                return false;
            }
            AABB changedLocal = changedBounds->getLocal();
            changedLocal.min.y -= 1.0f;
            changedLocal.max.y += 1.0f;
            changedBounds->setLocal(changedLocal);
            scene.refreshTransformsAndVisibility();
            if (scene.getLastWorldTransformUpdates() != 0u ||
                scene.getLastSpatialIndexUpdates() != 1u)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: bounds dirty callback did not enqueue spatial refresh\n";
                return false;
            }
        }

        scene.destroyEntity(sphere);
        scene.refreshTransformsAndVisibility();
    }

    // ---- 2e) E3b：播放期间文档只读（快照不落盘，也不被 New/Open 盖掉）----
    {
        const PlayState savedPlayState = state.playState;
        const bool writableBefore = state.documentWritable();

        state.playState = PlayState::Playing;
        if (state.documentWritable())
        {
            std::cerr << "[Editor] selfTest FAIL: document must be read-only while playing" << std::endl;
            return false;
        }

        state.log.clear();
        if (saveScene() || newScene())
        {
            std::cerr << "[Editor] selfTest FAIL: save/new must be blocked while playing" << std::endl;
            return false;
        }
        if (state.log.empty() || state.log.back().text.find("播放中") == std::string::npos)
        {
            std::cerr << "[Editor] selfTest FAIL: blocked document ops must log a reason" << std::endl;
            return false;
        }

        std::string playLockError;
        if (loadSceneFromPath(".tmp/play-lock-missing.scene.json", playLockError) ||
            playLockError.find("播放中") == std::string::npos)
        {
            std::cerr << "[Editor] selfTest FAIL: open must be blocked while playing" << std::endl;
            return false;
        }

        state.playState = savedPlayState;
        if (state.documentWritable() != writableBefore)
        {
            std::cerr << "[Editor] selfTest FAIL: play state not restored after lock test" << std::endl;
            return false;
        }

        std::cout << "[Editor] play document lock selfTest PASS | save/new/open blocked while playing" << std::endl;
    }

    // ---- 2f) E4：脏文档的操作确认（不执行、不丢意图）----
    {
        const bool dirtyBefore = state.documentDirty;
        const EditorState::PendingDocumentAction pendingBefore = state.pendingDocumentAction;
        const size_t namesBefore = registry.view<NameComponent>().size();

        state.documentDirty = true;
        requestDocumentAction(EditorState::PendingDocumentAction::New);
        if (state.pendingDocumentAction != EditorState::PendingDocumentAction::New)
        {
            std::cerr << "[Editor] selfTest FAIL: dirty document must queue the action" << std::endl;
            return false;
        }
        if (registry.view<NameComponent>().size() != namesBefore)
        {
            std::cerr << "[Editor] selfTest FAIL: dirty document performed the action anyway" << std::endl;
            return false;
        }

        cancelPendingDocumentAction();
        if (state.pendingDocumentAction != EditorState::PendingDocumentAction::None)
        {
            std::cerr << "[Editor] selfTest FAIL: cancel did not clear the pending action" << std::endl;
            return false;
        }

        // 标题必须带脏标记，且只在变化时推给引擎。
        if (state.services.setWindowTitle)
        {
            updateWindowTitle();
            if (lastWindowTitle.find(" *") == std::string::npos)
            {
                std::cerr << "[Editor] selfTest FAIL: dirty title missing marker: " << lastWindowTitle << std::endl;
                return false;
            }
            state.documentDirty = false;
            updateWindowTitle();
            if (lastWindowTitle.find(" *") != std::string::npos)
            {
                std::cerr << "[Editor] selfTest FAIL: clean title keeps dirty marker" << std::endl;
                return false;
            }
        }

        state.documentDirty = dirtyBefore;
        state.pendingDocumentAction = pendingBefore;
        std::cout << "[Editor] unsaved changes prompt selfTest PASS | dirty blocks new/open/exit until resolved" << std::endl;
    }

    // ---- 2g) E4-b：偏好落盘往返（真写一次文件，但落在 .tmp 下） ----
    {
        std::error_code code;
        std::filesystem::create_directories(".tmp", code);
        const std::string path = ".tmp/editor-preferences-selftest.json";

        EditorPreferences prefs;
        prefs.setPanelVisible("Console", false);
        prefs.gizmoMode = 2;
        prefs.pushRecent("Resources/Scenes/main.scene.json");
        std::string error;
        if (!prefs.save(path, error))
        {
            std::cerr << "[Editor] preferences file selfTest FAIL: save: " << error << std::endl;
            return false;
        }

        EditorPreferences loaded;
        if (!loaded.load(path, error))
        {
            std::cerr << "[Editor] preferences file selfTest FAIL: load: " << error << std::endl;
            return false;
        }
        if (loaded.gizmoMode != 2 || loaded.panelVisible("Console") ||
            loaded.recentScenes.size() != 1 ||
            loaded.recentScenes[0] != "Resources/Scenes/main.scene.json")
        {
            std::cerr << "[Editor] preferences file selfTest FAIL: values lost on disk" << std::endl;
            return false;
        }

        std::cout << "[Editor] preferences file selfTest PASS | save + load + recent round trip" << std::endl;
    }

    // 自检会故意触发"播放中禁止写文档"这类守卫：留下的 Toast 与错误摘要不该跟着进截图，
    // 但 Console 里的日志行保留 —— 它是这条守卫真的被触发过的证据。
    // ---- 0f) E9：运行模式接管角色 ----
    {
        Scene* scene = state.services.scene;
        entt::registry* registry = state.services.registry;
        if (scene == nullptr || registry == nullptr)
        {
            std::cerr << "[Editor] runtime character selfTest FAIL: no scene bound" << std::endl;
            return false;
        }

        const glm::vec3 savedPosition = scene->getCameraTransform().getTranslation();
        setEditorMode(EditorState::EditorMode::Runtime);
        if (state.runtimeCharacter.isNull() || !registry->valid(state.runtimeCharacter.entity()))
        {
            std::cerr << "[Editor] runtime character selfTest FAIL: character not spawned" << std::endl;
            return false;
        }

        // runtimeYaw/runtimePitch 必须存相机 euler 的原始弧度值；这里多转一次
        // 弧度→度会把 yaw=π 缩成 0.055，W/S/A/D 全部反向（用户报的方向错）。
        const glm::vec3 enteredEuler = scene->getCameraTransform().getEuler();
        const bool yawPreserved = std::abs(state.runtimeYaw - enteredEuler.y) < 1e-5f;
        const bool pitchPreserved =
            std::abs(state.runtimePitch - glm::clamp(enteredEuler.x,
                -glm::radians(85.0f), glm::radians(85.0f))) < 1e-5f;

        auto* animation = registry->try_get<CharacterAnimationComponent>(state.runtimeCharacter.entity());
        const bool skinned = animation != nullptr && animation->model != nullptr &&
            animation->model->isSkinned();
        const size_t animations = (animation != nullptr && animation->model != nullptr)
            ? animation->model->getAnimations().size() : 0u;
        // Quaternius 的 clip 名带 "CharacterArmature|" 前缀；加载时必须剥掉，
        // 否则 findAnimation("Idle"/"Walk"/...) 全部落空，角色停在绑定姿态。
        // 决策 260：枪战开启时运行模式挂高精度玩家模型（修正十五换为 Hero.glb：67 个 clip，
        // 玩家 clip 名为 UAL 命名 Idle_Loop / Walk_Loop / Sprint_Loop / Jump_Start / Jump_Loop /
        // Jump_Land，由 Combat::begin 写进 CharacterAnimationComponent），枪战关闭退回
        // Quaternius Character.glb（18 个 clip，Idle / Walk / Run / Jump / Jump_Idle / Jump_Land）。
        // 因此这里不再假设固定名字，而是按组件上配置的 clip 名去模型里查，验证「配置 ↔ 资产」一致。
        const bool combatRuntime = gameplayPtr != nullptr && state.runtimeCombatActive;
        const int idleClip = (animation && animation->model)
            ? animation->model->findAnimation(animation->idleClip) : -1;
        const bool clipsFound = animation && animation->model &&
            idleClip >= 0 &&
            animation->model->findAnimation(animation->walkClip) >= 0 &&
            animation->model->findAnimation(animation->runClip) >= 0 &&
            (combatRuntime ||
                (animation->model->findAnimation(animation->jumpClip) >= 0 &&
                 animation->model->findAnimation(animation->jumpIdleClip) >= 0 &&
                 animation->model->findAnimation(animation->jumpLandClip) >= 0));
        const bool idleActive = animation && clipsFound &&
            animation->currentClip == idleClip && animation->currentClipName == animation->idleClip;
        const bool animationCountOk = combatRuntime ? (animations >= 4u) : (animations == 18u);

        TransformComponent* feet = registry->try_get<TransformComponent>(state.runtimeCharacter.entity());
        if (feet == nullptr)
        {
            std::cerr << "[Editor] runtime character selfTest FAIL: character has no transform" << std::endl;
            return false;
        }
        feet->setTranslation(glm::vec3(4.0f, 3.0f, 4.0f));
        applyRuntimeCameraPose();
        const glm::vec3 cameraPosition = scene->getCameraTransform().getTranslation();
        const glm::vec3 toCamera = cameraPosition - feet->getTranslation();
        const glm::vec3 flatForward{ std::sin(state.runtimeYaw), 0.0f, std::cos(state.runtimeYaw) };
        // 第一人称（决策 260）：相机 = 脚下 + (0,1.70,0) + flatForward*0.14，在角色前上方；
        // 第三人称越肩 / 正后方：相机在角色后上方（dot < -0.1）。
        const bool follows = combatRuntime
            ? (std::abs(cameraPosition.y - (feet->getTranslation().y + 1.70f)) < 0.05f &&
               glm::dot(toCamera, flatForward) > 0.05f)
            : (cameraPosition.y > feet->getTranslation().y + 0.5f &&
               glm::dot(toCamera, flatForward) < -0.1f);

        // M1-D3c：相机必须跟"渲染出来的"角色位置（插值后的），而不是当前 tick 的
        // 终点。之前两者差最多一个 tick 的位移，运行模式下角色会在相机焦点前后
        // 高频抖动。这里把 alpha 设成 0.5、给角色造一对跨 8m 的前后矩阵，断言相机
        // 更靠近中点而不是终点。
        bool interpolatedFollows = true;
        if (auto* feetWorld = registry->try_get<WorldTransformComponent>(state.runtimeCharacter.entity()))
        {
            feetWorld->previousMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 3.0f, 0.0f));
            feetWorld->matrix = glm::translate(glm::mat4(1.0f), glm::vec3(8.0f, 3.0f, 0.0f));
            feetWorld->changedTick = scene->simulationTick();
            feetWorld->valid = true;
            scene->setRenderInterpolationAlpha(0.5f);
            applyRuntimeCameraPose();
            const glm::vec3 interpolatedCamera = scene->getCameraTransform().getTranslation();
            if (combatRuntime)
            {
                // 第一人称：相机 = 插值后的脚下 + (0,1.70,0) + flatForward*0.14，反推脚下位置应落在 x=4 而不是 8。
                const glm::vec3 interpolatedFeet =
                    interpolatedCamera - glm::vec3(0.0f, 1.70f, 0.0f) - flatForward * 0.14f;
                const float feetError = glm::length(interpolatedFeet - glm::vec3(4.0f, 3.0f, 0.0f));
                const float currentError = glm::length(interpolatedFeet - glm::vec3(8.0f, 3.0f, 0.0f));
                interpolatedFollows = feetError < 0.35f && feetError < currentError * 0.5f;
            }
            else
            {
                // 用相机反推焦点：focus = camera + viewForward * 4（与 applyRuntimeCameraPose 同一公式）。
                const float cosPitch = std::cos(state.runtimePitch);
                const glm::vec3 viewForward{
                    std::sin(state.runtimeYaw) * cosPitch,
                    -std::sin(state.runtimePitch),
                    std::cos(state.runtimeYaw) * cosPitch
                };
                const glm::vec3 reconstructedFocus = interpolatedCamera + viewForward * 4.0f;
                const glm::vec3 expectedFocus{ 4.0f, 3.0f + 1.25f, 0.0f };
                const glm::vec3 currentFocus{ 8.0f, 3.0f + 1.25f, 0.0f };
                const float focusError = glm::length(reconstructedFocus - expectedFocus);
                const float currentError = glm::length(reconstructedFocus - currentFocus);
                interpolatedFollows = focusError < 0.35f && focusError < currentError * 0.5f;
            }
            scene->setRenderInterpolationAlpha(0.0f);
            applyRuntimeCameraPose();
        }

        setEditorMode(EditorState::EditorMode::Edit);
        const bool restored = state.runtimeCharacter.isNull() &&
            glm::length(scene->getCameraTransform().getTranslation() - savedPosition) < 1e-4f;
        if (!follows || !interpolatedFollows || !restored || !yawPreserved || !pitchPreserved ||
            !skinned || !animationCountOk || !clipsFound || !idleActive)
        {
            std::cerr << "[Editor] runtime character selfTest FAIL: follows=" << follows
                      << " interpolatedFollows=" << interpolatedFollows
                      << " restored=" << restored
                      << " yawPreserved=" << yawPreserved
                      << " pitchPreserved=" << pitchPreserved
                      << " skinned=" << skinned
                      << " animations=" << animations
                      << " clipsFound=" << clipsFound
                      << " idleActive=" << idleActive << std::endl;
            return false;
        }
        std::cout << "[Editor] runtime character selfTest PASS | camera follows interpolated feet, exit restores pose"
                  << " | skinned=" << (skinned ? 1 : 0) << " animations=" << animations
                  << " clips=" << animation->idleClip << "/" << animation->walkClip << "/" << animation->runClip
                  << "/" << animation->jumpClip << "/" << animation->jumpIdleClip << "/" << animation->jumpLandClip
                  << " active=" << animation->currentClipName
                  << std::endl;
    }

    // ---- 2h) F5-02：预制体保存 / 载入 / 实例化 / 撤销重做 ----
    {
        Scene* scene = state.services.scene;
        entt::registry* registry = state.services.registry;
        if (scene == nullptr || registry == nullptr)
        {
            std::cerr << "[Editor] prefab selfTest FAIL: no scene bound" << std::endl;
            return false;
        }

        std::error_code code;
        std::filesystem::create_directories(".tmp", code);
        const std::string prefabPath = ".tmp/prefab-selftest.prefab.json";
        std::filesystem::remove(prefabPath, code);

        const size_t baselineMeshes = registry->view<MeshComponent>().size();
        const entt::entity parent = scene->createMeshEntity(cubePath, "PrefabSelfTestParent");
        const entt::entity child = scene->createMeshEntity(cubePath, "PrefabSelfTestChild");
        if (parent == entt::null || child == entt::null)
        {
            std::cerr << "[Editor] prefab selfTest FAIL: could not create source entities" << std::endl;
            return false;
        }

        scene->setParent(child, parent);
        registry->get<TransformComponent>(child).setTranslation(glm::vec3(1.0f, 2.0f, 0.0f));
        scene->refreshTransformsAndVisibility();

        scene::ComponentRecord spin = scene->defaultComponentRecord("effects.spin").value_or(scene::ComponentRecord{});
        if (auto* degrees = spin.find("degreesPerSecond"))
            degrees->value = scene::PropertyValue::fromFloat(90.0f);
        if (!scene->applyComponentRecord(child, spin))
        {
            std::cerr << "[Editor] prefab selfTest FAIL: could not attach effects.spin" << std::endl;
            return false;
        }

        // 原生组件：走专用字段（isCharacter/characterRadius），不能重复进 components。
        if (!scene->addComponent(child, "native.characterController"))
        {
            std::cerr << "[Editor] prefab selfTest FAIL: could not attach native character" << std::endl;
            return false;
        }
        auto characterRecord = scene->readComponent(child, "native.characterController");
        if (!characterRecord)
        {
            std::cerr << "[Editor] prefab selfTest FAIL: native character record missing" << std::endl;
            return false;
        }
        if (scene::NamedProperty* radius = characterRecord->find("radius"))
            radius->value = scene::PropertyValue::fromFloat(0.42f);
        if (!scene->applyComponentRecord(child, *characterRecord))
        {
            std::cerr << "[Editor] prefab selfTest FAIL: native character apply failed" << std::endl;
            return false;
        }

        const scene::SceneDescription captured = scene->captureDescription(parent);
        if (captured.entities.size() != 2 || captured.entities[0].parentIndex != -1 ||
            captured.entities[1].parentIndex != 0 || !captured.entities[1].isCharacter ||
            captured.entities[1].components.size() != 1)
        {
            std::cerr << "[Editor] prefab selfTest FAIL: capture ordering/parent index/native dedupe"
                      << std::endl;
            return false;
        }

        std::string error;
        if (!prefab::save(*scene, parent, prefabPath, error))
        {
            std::cerr << "[Editor] prefab selfTest FAIL: save: " << error << std::endl;
            return false;
        }

        scene::SceneDescription loaded;
        if (!prefab::load(prefabPath, loaded, error))
        {
            std::cerr << "[Editor] prefab selfTest FAIL: load: " << error << std::endl;
            return false;
        }
        if (loaded.entities.size() != 2 ||
            std::abs(loaded.entities[1].translation.x - 1.0f) > 1e-4f ||
            !loaded.entities[1].isCharacter ||
            std::abs(loaded.entities[1].characterRadius - 0.42f) > 1e-4f ||
            loaded.entities[1].components.size() != 1 ||
            loaded.entities[1].components[0].type != "effects.spin")
        {
            std::cerr << "[Editor] prefab selfTest FAIL: loaded data changed" << std::endl;
            return false;
        }

        auto command = std::make_unique<InstantiatePrefabCommand>(*scene, loaded, entt::null);
        InstantiatePrefabCommand* raw = command.get();
        if (!raw->succeeded() || raw->createdEntities().size() != 2)
        {
            std::cerr << "[Editor] prefab selfTest FAIL: instantiate: " << raw->errorMessage() << std::endl;
            return false;
        }

        const entt::entity instanceRoot = raw->currentRoot();
        const entt::entity instanceChild = raw->createdEntities()[1];
        state.commands.execute(std::move(command));

        const auto* hierarchy = registry->try_get<HierarchyComponent>(instanceChild);
        const auto instanceSpin = scene->readComponent(instanceChild, "effects.spin");
        const float* spinDegrees = nullptr;
        if (instanceSpin)
        {
            if (const auto* property = instanceSpin->find("degreesPerSecond"))
                spinDegrees = &property->value.floatValue;
        }
        const auto instanceCharacter =
            scene->readComponent(instanceChild, "native.characterController");
        const float* instanceRadius = nullptr;
        if (instanceCharacter)
        {
            if (const auto* property = instanceCharacter->find("radius"))
                instanceRadius = &property->value.floatValue;
        }
        if (hierarchy == nullptr || hierarchy->parent != instanceRoot ||
            !scene->hasComponent(instanceChild, "effects.spin") ||
            spinDegrees == nullptr || std::abs(*spinDegrees - 90.0f) > 1e-4f ||
            instanceRadius == nullptr || std::abs(*instanceRadius - 0.42f) > 1e-4f ||
            registry->view<MeshComponent>().size() != baselineMeshes + 4)
        {
            std::cerr << "[Editor] prefab selfTest FAIL: instance hierarchy/component/mesh mismatch" << std::endl;
            return false;
        }

        state.commands.undo();
        if (registry->valid(instanceRoot) || registry->view<MeshComponent>().size() != baselineMeshes + 2)
        {
            std::cerr << "[Editor] prefab selfTest FAIL: undo left instance entities" << std::endl;
            return false;
        }

        state.commands.redo();
        // 重做是重新实例化（新实体 ID），不能拿撤销前的旧 ID 判定。
        const entt::entity redoRoot = raw->currentRoot();
        if (!registry->valid(redoRoot) ||
            registry->view<MeshComponent>().size() != baselineMeshes + 4)
        {
            std::cerr << "[Editor] prefab selfTest FAIL: redo did not recreate instance" << std::endl;
            return false;
        }

        state.commands.undo();
        scene->destroyEntity(child);
        scene->destroyEntity(parent);
        scene->refreshTransformsAndVisibility();
        state.commands.clear();
        state.selection.clear();
        std::filesystem::remove(prefabPath, code);

        if (registry->view<MeshComponent>().size() != baselineMeshes)
        {
            std::cerr << "[Editor] prefab selfTest FAIL: cleanup did not restore mesh count" << std::endl;
            return false;
        }

        std::cout << "[Editor] prefab selfTest PASS | save/load/instantiate/undo/redo" << std::endl;
    }

    // ---- 2g2) A1/A3：选择集合的句柄剪枝、统一射线入口 ----
    {
        Scene* scene = state.services.scene;
        entt::registry* registry = state.services.registry;
        if (scene && registry)
        {
            const std::string cubePath = std::string(TINY_RESOURCE_DIR) + "Models/debug_cube.obj";
            const entt::entity probe = scene->createMeshEntity(cubePath, "SelectionPruneProbe");
            if (probe == entt::null)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: selection probe is null\n";
                return false;
            }

            // 放到相机正前方 6 个单位，供 A3 真实命中用
            const TransformComponent& cameraTransform = scene->getCameraTransform();
            const glm::vec3 forward = glm::vec3{
                std::sin(cameraTransform.getEuler().y) * std::cos(cameraTransform.getEuler().x),
                -std::sin(cameraTransform.getEuler().x),
                std::cos(cameraTransform.getEuler().y) * std::cos(cameraTransform.getEuler().x)
            };
            const glm::vec3 probePos = cameraTransform.getTranslation() + forward * 6.0f;
            registry->get<TransformComponent>(probe).setTranslation(probePos);
            registry->get<TransformComponent>(probe).setScale(glm::vec3(1.0f));
            scene->markTransformDirty(probe);
            scene->refreshTransformsAndVisibility();

            // A1：选中 → 销毁 → prune，选择必须为空
            state.selection.clear();
            state.selection.select(probe);
            if (state.selection.size() != 1 || state.selection.primary() != probe)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: selection did not hold the probe\n";
                return false;
            }

            // A3：统一射线入口必须命中该实体，且句柄能用
            scene::TraceRequest request;
            request.start = cameraTransform.getTranslation();
            request.delta = forward * 12.0f;
            request.surfaces = scene::TraceSurface::Model;
            const scene::TraceResult hit = scene->traceRay(request);
            if (!hit.hit() || hit.surface != scene::TraceSurface::Model ||
                hit.entity.entity() != probe)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: traceRay did not return the probe entity\n";
                return false;
            }
            if (!(hit.fraction > 0.0f) || !(hit.fraction < 1.0f))
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: traceRay fraction out of range | "
                          << hit.fraction << "\n";
                return false;
            }

            scene->destroyEntity(probe);
            state.selection.pruneDestroyed(*registry);
            if (!state.selection.empty() || state.selection.primary() != entt::null)
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: pruned selection still holds a dead handle\n";
                return false;
            }

            // 退化输入：零位移不能命中，且 endPos 就是起点
            scene::TraceRequest degenerate;
            degenerate.start = glm::vec3(1.0f, 2.0f, 3.0f);
            const scene::TraceResult degenerateHit = scene->traceRay(degenerate);
            if (degenerateHit.hit() || !scene::sameVector(degenerateHit.endPos, degenerate.start))
            {
                std::cerr << "[Editor] selfTestWithScene FAIL: degenerate trace should not hit\n";
                return false;
            }
        }
    }

    // ---- 2h) 帮助 → 示例：预设场景能替换世界并自动取景 ----
    {
        Scene* scene = state.services.scene;
        entt::registry* registry = state.services.registry;
        if (scene == nullptr || registry == nullptr)
        {
            std::cerr << "[Editor] example presets selfTest FAIL: no scene bound" << std::endl;
            return false;
        }

        // 先验证菜单路径：脏文档必须只登记意图，取消后连示例 id 一起清掉。
        state.documentDirty = true;
        requestExample("voxel-glass");
        const bool gated = state.pendingDocumentAction == EditorState::PendingDocumentAction::Example &&
            state.pendingExampleId == "voxel-glass";
        cancelPendingDocumentAction();
        const bool cancelled = state.pendingDocumentAction == EditorState::PendingDocumentAction::None &&
            state.pendingExampleId.empty();
        state.documentDirty = false;
        if (!gated || !cancelled)
        {
            std::cerr << "[Editor] example presets selfTest FAIL: dirty document gating"
                      << " gated=" << gated << " cancelled=" << cancelled << std::endl;
            return false;
        }

        if (!loadExample("voxel-glass"))
        {
            std::cerr << "[Editor] example presets selfTest FAIL: loadExample returned false" << std::endl;
            return false;
        }
        scene->waitForVoxelBuilds();

        uint64_t glassFaces = 0;
        for (auto [entity, chunk] : registry->view<VoxelChunkComponent>().each())
        {
            (void)entity;
            glassFaces += chunk.glassFaceCount;
        }
        const glm::vec3 camera = scene->getCameraTransform().getTranslation();
        const bool cameraPlaced = glm::length(camera - glm::vec3(16.0f, 22.0f, 54.0f)) < 0.01f;
        const bool worldPlaced = registry->view<VoxelWorldComponent>().size() == 1;
        if (glassFaces == 0 || !cameraPlaced || !worldPlaced || state.documentDirty)
        {
            std::cerr << "[Editor] example presets selfTest FAIL: glassFaces=" << glassFaces
                      << " cameraPlaced=" << cameraPlaced
                      << " worldPlaced=" << worldPlaced
                      << " dirty=" << state.documentDirty << std::endl;
            return false;
        }
        std::cout << "[Editor] example presets selfTest PASS | glass faces=" << glassFaces << std::endl;

        // 再加载一次 voxel-world：用户报的“打开示例全黑”就是这条路径。
        // 9 个 chunk 必须同时有 MeshComponent 和 WorldBoundsComponent，
        // 后者缺失时 updateVisibility() 会把它们全部剔除（draw calls=0）。
        newScene(false);
        if (!loadExample("voxel-world"))
        {
            std::cerr << "[Editor] example presets selfTest FAIL: voxel-world loadExample returned false"
                      << std::endl;
            return false;
        }
        scene->waitForVoxelBuilds();
        entt::entity worldRoot = entt::null;
        for (auto [entity, worldComp] : registry->view<VoxelWorldComponent>().each())
        {
            (void)worldComp;
            worldRoot = entity;
        }
        size_t worldMeshes = 0;
        size_t worldBounds = 0;
        size_t worldParented = 0;
        for (auto [entity, chunk] : registry->view<VoxelChunkComponent>().each())
        {
            (void)chunk;
            if (registry->all_of<MeshComponent>(entity))
                ++worldMeshes;
            if (registry->all_of<WorldBoundsComponent>(entity))
                ++worldBounds;
            const auto* hierarchy = registry->try_get<HierarchyComponent>(entity);
            if (hierarchy != nullptr && hierarchy->parent == worldRoot)
                ++worldParented;
        }
        const glm::vec3 worldCamera = scene->getCameraTransform().getTranslation();
        const bool worldCameraPlaced =
            glm::length(worldCamera - glm::vec3(16.0f, 46.0f, 118.0f)) < 0.01f;
        if (worldMeshes != 9 || worldBounds != 9 || worldParented != 9 || !worldCameraPlaced)
        {
            std::cerr << "[Editor] example presets selfTest FAIL: voxel-world meshes=" << worldMeshes
                      << " bounds=" << worldBounds << " parented=" << worldParented
                      << " cameraPlaced=" << worldCameraPlaced << std::endl;
            return false;
        }
        std::cout << "[Editor] example presets selfTest PASS | voxel-world meshes=" << worldMeshes
                  << " bounds=" << worldBounds << " parented=" << worldParented << std::endl;

        // 清掉示例，避免后面的截图/测试带着一个 3x3 体素世界。
        newScene(false);
    }

    // B24：命令面板必须覆盖面板表里的每一块面板 —— 卡片验收是"任意面板按钮都能在
    // 命令面板里找到并等价执行"，面板这一层最容易漏，所以按名字对一遍；效果 / CVar /
    // 场景操作只断言"条数非零 / 不少于 10"，具体条数随注册表增长，不写死。
    if (commandPalette == nullptr)
    {
        std::cerr << "[Editor] command palette selfTest FAIL: panel not registered\n";
        return false;
    }
    rebuildCommandPalette();
    {
        const PaletteModel& model = commandPalette->model();
        size_t panelCommands = 0;
        size_t effectCommands = 0;
        size_t cvarCommands = 0;
        size_t sceneCommands = 0;
        for (const PaletteCommand& command : model.commands())
        {
            if (command.category == "Panel")
                ++panelCommands;
            else if (command.category == "Effect")
                ++effectCommands;
            else if (command.category == "CVar")
                ++cvarCommands;
            else if (command.category == "Scene")
                ++sceneCommands;
        }

        size_t missing = 0;
        for (const auto& panel : panels)
        {
            if (!panel)
                continue;
            const std::string id = std::string("panel.") + panel->name();
            const auto hit = std::find_if(model.commands().begin(), model.commands().end(),
                                          [&id](const PaletteCommand& command)
                                          { return command.id == id; });
            if (hit == model.commands().end())
            {
                std::cerr << "[Editor] command palette missing panel command: " << panel->name()
                          << "\n";
                ++missing;
            }
        }

        // 空搜索必须给出完整列表；搜 "panel" 必须能筛到面板项。
        const auto all = model.query("");
        const auto panelsOnly = model.query("panel");
        if (missing != 0 || panelCommands != panels.size() || effectCommands == 0 ||
            cvarCommands == 0 || sceneCommands < 10 || all.size() != model.size() ||
            panelsOnly.size() < panelCommands)
        {
            std::cerr << "[Editor] command palette selfTest FAIL: panels=" << panelCommands
                      << "/" << panels.size() << " effects=" << effectCommands
                      << " cvars=" << cvarCommands << " scene=" << sceneCommands
                      << " all=" << all.size() << "/" << model.size()
                      << " panelHits=" << panelsOnly.size() << std::endl;
            return false;
        }
        std::cout << "[Editor] command palette selfTest PASS | panels=" << panelCommands
                  << " effects=" << effectCommands << " cvars=" << cvarCommands
                  << " scene=" << sceneCommands << " total=" << model.size() << std::endl;
    }

    state.dismissToast();
    state.lastErrorSummary.clear();

    return true;
}

} // namespace editor
