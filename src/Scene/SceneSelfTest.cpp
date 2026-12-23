#include "Scene/Scene.h"
#include "AssetPaths.h"
#include "RHI/Texture.h"
#include "RHI/CommandUtils.h"
#include "Scene/GLTFLoader.h"
#include "Scene/FeatureComponents.h"
#include "Scene/NativeComponents.h"
#include "Scene/SceneComponents.h"
#include "Scene/CharacterCollision.h"
#include "Scene/CharacterSimulation.h"
#include "Render/TerrainMaterial.h"
#include "Render/TerrainComputeGenerator.h"
#include "Render/SubMeshCulling.h"
#include "Terrain/TerrainHeightField.h"
#include "Terrain/TerrainMeshBuilder.h"
#include "Terrain/TerrainBrush.h"
#include <glm/gtc/matrix_inverse.hpp>
#include "Terrain/TerrainSelfTest.h"
#include "Core/JobSystem.h"
#include <unordered_map>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

#include "Scene/SceneInternal.h"

bool Scene::selfTest()
{
    bool ok = true;

    // F2 / D-18: CPU terrain algorithms and mesh invariants.
    if (!terrain::selfTest())
        ok = false;

    entt::registry registry;
    const entt::entity parent = createTransformEntity(registry);
    const entt::entity child = createTransformEntity(registry);
    const entt::entity grandchild = createTransformEntity(registry);

    registry.get<TransformComponent>(parent).setTranslation({ 1.0f, 2.0f, 3.0f });
    registry.get<TransformComponent>(child).setTranslation({ 0.0f, 1.0f, 0.0f });
    registry.get<TransformComponent>(grandchild).setTranslation({ 0.0f, 0.0f, 2.0f });

    registry.get<HierarchyComponent>(parent).children.push_back(child);
    registry.get<HierarchyComponent>(child).parent = parent;
    registry.get<HierarchyComponent>(child).children.push_back(grandchild);
    registry.get<HierarchyComponent>(grandchild).parent = child;

    const uint32_t initialTransformUpdates = updateAllWorldTransforms(registry);
    const uint32_t cleanTransformUpdates = updateAllWorldTransforms(registry);

    glm::vec3 childPos = registry.get<WorldTransformComponent>(child).worldPosition;
    glm::vec3 grandchildPos = registry.get<WorldTransformComponent>(grandchild).worldPosition;
    if (initialTransformUpdates != 3u || cleanTransformUpdates != 0u ||
        glm::length(childPos - glm::vec3(1.0f, 3.0f, 3.0f)) > 0.0001f ||
        glm::length(grandchildPos - glm::vec3(1.0f, 3.0f, 5.0f)) > 0.0001f)
    {
        std::cerr << "[Scene] selfTest FAIL: hierarchy dirty-transform update mismatch\n";
        ok = false;
    }

    // Dirty child only: exactly one matrix rebuild; descendants follow.
    auto& childTransform = registry.get<TransformComponent>(child);
    childTransform.setTranslation({ 0.0f, 2.0f, 0.0f });
    if (updateAllWorldTransforms(registry) != 2u)
    {
        std::cerr << "[Scene] selfTest FAIL: dirty child subtree rebuilt wrong transform count\n";
        ok = false;
    }
    childPos = registry.get<WorldTransformComponent>(child).worldPosition;
    grandchildPos = registry.get<WorldTransformComponent>(grandchild).worldPosition;
    if (glm::length(childPos - glm::vec3(1.0f, 4.0f, 3.0f)) > 0.0001f ||
        glm::length(grandchildPos - glm::vec3(1.0f, 4.0f, 5.0f)) > 0.0001f)
    {
        std::cerr << "[Scene] selfTest FAIL: dirty child world position mismatch\n";
        ok = false;
    }

    // Dirty parent forces the whole subtree to rebuild, even if children are clean.
    registry.get<TransformComponent>(parent).setTranslation({ 2.0f, 2.0f, 3.0f });
    if (updateAllWorldTransforms(registry) != 3u)
    {
        std::cerr << "[Scene] selfTest FAIL: dirty parent did not rebuild subtree\n";
        ok = false;
    }
    childPos = registry.get<WorldTransformComponent>(child).worldPosition;
    grandchildPos = registry.get<WorldTransformComponent>(grandchild).worldPosition;
    if (glm::length(childPos - glm::vec3(2.0f, 4.0f, 3.0f)) > 0.0001f ||
        glm::length(grandchildPos - glm::vec3(2.0f, 4.0f, 5.0f)) > 0.0001f)
    {
        std::cerr << "[Scene] selfTest FAIL: parent-propagated world position mismatch\n";
        ok = false;
    }

    const auto& childWorld = registry.get<WorldTransformComponent>(child);
    if (childWorld.sourceRevision != childTransform.getLocalRevision() || !childWorld.valid)
    {
        std::cerr << "[Scene] selfTest FAIL: world transform revision not synchronized\n";
        ok = false;
    }

    SpatialIndex index(4.0f);
    const entt::entity nearEntity = registry.create();
    const entt::entity farEntity = registry.create();
    index.insert(nearEntity, AABB{ { 0.0f, 0.0f, 0.0f }, { 3.0f, 3.0f, 3.0f }, true });
    index.insert(farEntity, AABB{ { 100.0f, 100.0f, 100.0f }, { 104.0f, 104.0f, 104.0f }, true });

    std::vector<entt::entity> result;
    index.query(AABB{ { 1.0f, 1.0f, 1.0f }, { 2.0f, 2.0f, 2.0f }, true }, result);
    if (result.size() != 1 || result[0] != nearEntity)
    {
        std::cerr << "[Scene] selfTest FAIL: spatial index query mismatch\n";
        ok = false;
    }

    // Incremental upsert/remove: moving an entity must leave no stale bucket.
    index.insert(nearEntity, AABB{ { 101.0f, 101.0f, 101.0f }, { 102.0f, 102.0f, 102.0f }, true });
    index.query(AABB{ { 1.0f, 1.0f, 1.0f }, { 2.0f, 2.0f, 2.0f }, true }, result);
    if (!result.empty())
    {
        std::cerr << "[Scene] selfTest FAIL: spatial index left stale bucket after upsert\n";
        ok = false;
    }
    index.query(AABB{ { 100.0f, 100.0f, 100.0f }, { 103.0f, 103.0f, 103.0f }, true }, result);
    if (result.size() != 2 || index.entryCount() != 2)
    {
        std::cerr << "[Scene] selfTest FAIL: spatial index upsert/entry count mismatch\n";
        ok = false;
    }
    // B-06: region buckets are derived from the same world AABBs. Changing the
    // region size must rebuild existing entries, and remove() must clear both
    // the fine cells and the coarse region buckets.
    index.setRegionSize(10.0f);
    std::vector<entt::entity> regionResult;
    index.queryRegion(0, 0, regionResult);
    if (!regionResult.empty())
    {
        std::cerr << "[Scene] selfTest FAIL: empty spatial region returned candidates\n";
        ok = false;
    }
    index.queryRegion(10, 10, regionResult);
    if (regionResult.size() != 2 || index.regionCellCount() == 0)
    {
        std::cerr << "[Scene] selfTest FAIL: spatial region query mismatch\n";
        ok = false;
    }
    index.queryRegionRange(0, 0, 100, 100, regionResult);
    if (regionResult.size() != 2)
    {
        std::cerr << "[Scene] selfTest FAIL: spatial region range query mismatch\n";
        ok = false;
    }

    if (!index.remove(nearEntity) || index.remove(nearEntity) ||
        index.entryCount() != 1)
    {
        std::cerr << "[Scene] selfTest FAIL: spatial index remove semantics mismatch\n";
        ok = false;
    }

    index.queryRegion(10, 10, regionResult);
    if (regionResult.size() != 1 || regionResult[0] != farEntity)
    {
        std::cerr << "[Scene] selfTest FAIL: spatial region remove left stale bucket\n";
        ok = false;
    }

    // Per-chunk submesh culling must keep the visible center chunk and reject
    // a chunk fully outside the camera frustum.
    {
        const glm::mat4 identity(1.0f);
        render::SubMeshCuller culler(identity);
        if (!culler.intersects(glm::vec3(0.0f), glm::vec3(0.5f), identity))
        {
            std::cerr << "[Scene] selfTest FAIL: visible chunk was frustum-culled\n";
            ok = false;
        }
        if (culler.intersects(glm::vec3(1000.0f, 0.0f, 0.0f),
                              glm::vec3(1010.0f, 10.0f, 10.0f), identity))
        {
            std::cerr << "[Scene] selfTest FAIL: chunk outside frustum survived culling\n";
            ok = false;
        }

        if (render::selectTerrainLod(50.0f, 50.0f, 1.0f, 3u) != 0u ||
            render::selectTerrainLod(100.0f, 50.0f, 1.0f, 3u) != 1u ||
            render::selectTerrainLod(200.0f, 50.0f, 1.0f, 3u) != 2u ||
            render::selectTerrainLod(200.0f, 50.0f, 1.0f, 1u) != 0u)
        {
            std::cerr << "[Scene] selfTest FAIL: terrain LOD distance selection mismatch\n";
            ok = false;
        }

        // 15% hysteresis: stay on LOD0 at 70m but coarsen at 80m.
        if (render::selectTerrainLodHysteresis(70.0f, 50.0f, 1.0f, 3u, 0) != 0u ||
            render::selectTerrainLodHysteresis(80.0f, 50.0f, 1.0f, 3u, 0) != 1u ||
            render::selectTerrainLodHysteresis(60.0f, 50.0f, 1.0f, 3u, 1) != 1u ||
            render::selectTerrainLodHysteresis(40.0f, 50.0f, 1.0f, 3u, 1) != 0u)
        {
            std::cerr << "[Scene] selfTest FAIL: terrain LOD hysteresis mismatch\n";
            ok = false;
        }

        render::TerrainLodState transition;
        render::TerrainLodSelection initial = render::updateTerrainLodSelection(
            100.0f, 50.0f, 1.0f, 3u, 0.0f, transition);
        render::TerrainLodSelection refine = render::updateTerrainLodSelection(
            40.0f, 50.0f, 1.0f, 3u, 0.1f, transition);
        render::TerrainLodSelection midBlend = render::updateTerrainLodSelection(
            40.0f, 50.0f, 1.0f, 3u, 0.1f, transition);
        const render::TerrainLodSelection lateBlend =
            render::updateTerrainLodSelection(
                40.0f, 50.0f, 1.0f, 3u, 0.1f, transition);
        render::TerrainLodSelection done = render::updateTerrainLodSelection(
            40.0f, 50.0f, 1.0f, 3u, 0.1f, transition);
        if (initial.blending || initial.lodA != 1u ||
            !refine.blending || refine.lodA != 1u || refine.lodB != 0u ||
            !midBlend.blending || !(midBlend.blend > 0.0f && midBlend.blend < 1.0f) ||
            !lateBlend.blending || !(lateBlend.blend > midBlend.blend) ||
            done.blending || done.lodA != 0u)
        {
            std::cerr << "[Scene] selfTest FAIL: terrain LOD dither transition mismatch\n";
            ok = false;
        }
    }

    // 旋转现在以四元数为准，欧拉角只是显示值。这里钉住三件事：
    //   1. setEuler -> orientation -> eulerFromQuat 往返一致（非万向节区）；
    //   2. 四元数矩阵与旧的 T*Ry*Rx*Rz*S 完全等价（不能悄悄改变旋转约定）；
    //   3. 万向节附近 orientation 仍然有效，矩阵不是 NaN。
    {
        TransformComponent rotationTest;
        const glm::vec3 euler{ 0.31f, -0.72f, 1.13f };
        rotationTest.setEuler(euler);
        const glm::vec3 roundTrip = TransformComponent::eulerFromQuat(rotationTest.getOrientation());
        if (glm::length(roundTrip - euler) > 1e-4f)
        {
            std::cerr << "[Scene] selfTest FAIL: quaternion/euler round trip mismatch\n";
            ok = false;
        }

        glm::mat4 legacy = glm::translate(glm::mat4{ 1.0f }, rotationTest.getTranslation());
        legacy = glm::rotate(legacy, euler.y, glm::vec3(0.0f, 1.0f, 0.0f));
        legacy = glm::rotate(legacy, euler.x, glm::vec3(1.0f, 0.0f, 0.0f));
        legacy = glm::rotate(legacy, euler.z, glm::vec3(0.0f, 0.0f, 1.0f));
        legacy = glm::scale(legacy, rotationTest.getScale());
        const glm::mat4 fromQuat = rotationTest.localMatrix();
        float maxDiff = 0.0f;
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 4; ++row)
                maxDiff = std::max(maxDiff, std::abs(legacy[column][row] - fromQuat[column][row]));
        if (maxDiff > 1e-5f)
        {
            std::cerr << "[Scene] selfTest FAIL: quaternion matrix differs from legacy Euler order\n";
            ok = false;
        }

        // pitch 到 90° 是欧拉角的奇异点；四元数必须仍然能生成有限矩阵。
        TransformComponent gimbalTest;
        gimbalTest.setOrientation(glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f)) *
                                  TransformComponent::quatFromEuler({ 0.2f, 0.3f, 0.4f }));
        const glm::mat4 gimbalMatrix = gimbalTest.localMatrix();
        bool finite = true;
        for (int column = 0; column < 4; ++column)
            for (int row = 0; row < 4; ++row)
                finite = finite && std::isfinite(gimbalMatrix[column][row]);
        if (!finite)
        {
            std::cerr << "[Scene] selfTest FAIL: gimbal-lock orientation produced NaN\n";
            ok = false;
        }

        // 单轴旋转反解只能落在对应分量上；拖 X 手柄时 Inspector 不应该同时跳 Y/Z。
        const glm::vec3 axes[3] = {
            { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }
        };
        for (int axis = 0; axis < 3; ++axis)
        {
            const glm::vec3 e = TransformComponent::eulerFromQuat(
                glm::angleAxis(0.4f, axes[axis]));
            glm::vec3 expected(0.0f);
            expected[axis] = 0.4f;
            if (glm::length(e - expected) > 1e-4f)
            {
                std::cerr << "[Scene] selfTest FAIL: single-axis euler extraction mismatch\n";
                ok = false;
            }
        }
    }

    // ---- 元数据驱动 ECS：组件注册 / 属性读写 / 系统更新 ----
    // 这段不建 Vulkan 设备，直接构造一个 Scene（构造函数只注册组件和系统）
    // 就能覆盖编辑器依赖的全部纯 CPU 路径。
    std::size_t componentCount = 0;
    std::size_t systemCount = 0;
    {
        Scene scene;
        scene.getRegistry();
        componentCount = scene.getComponentRegistry().descriptors().size();
        systemCount = scene.getSystemScheduler().systemCount();
        // C4b 之后是 32 个组件（新增 audio.source / audio.listener）与 9 个系统（新增 audio.sources）。
        // M1-A1 新增 light.point，变成 35 个组件；A4 新增 effects.fxVolume，变成 36 个；A20 新增 scene.weather，变成 37 个；A7 新增 fx.decal，变成 38 个；
        // B18 新增 effects.reflectionProbe，变成 39 个（探头本身没有系统：它只被面板与光照读取）。
        // 本轮补齐 11 个场景组件（scene.godrays/ssgi/gtao/contact/npr/grade/lens/dof/distort/atmosphere/sky）。
        // 39 → 50 个组件；系统数仍为 9。
        // 决策 257 新增 effects.climateZone（局部气候带），50 → 53 个组件（52 → 53）；系统数仍为 9。
        if (componentCount != 53 || systemCount != 9)
        {
            std::cerr << "[Scene] selfTest FAIL: built-in component/system registration mismatch\n";
            ok = false;
        }

        // M1-C1c：静态实体的 changedTick 不能跟着 tick 前进。否则渲染端会拿一个
        // 陈旧的 previousMatrix 一直插值 —— 地形 chunk 就是这么朝原点收缩、
        // 在运行模式里闪烁的。
        {
            const entt::entity staticEntity = scene.getRegistry().create();
            scene.getRegistry().emplace<TransformComponent>(staticEntity);
            scene.getRegistry().get<TransformComponent>(staticEntity)
                .setTranslation(glm::vec3(30.0f, 0.0f, -20.0f));
            scene.markTransformDirty(staticEntity);

            scene.stepSimulation(1.0f / 60.0f);
            const uint64_t firstTick = scene.simulationTick();
            scene.stepSimulation(1.0f / 60.0f);

            const auto& world =
                scene.getRegistry().get<WorldTransformComponent>(staticEntity);
            if (scene.simulationTick() != firstTick + 1u)
            {
                std::cerr << "[Scene] selfTest FAIL: simulation tick did not advance\n";
                ok = false;
            }
            if (world.changedTick == scene.simulationTick())
            {
                std::cerr << "[Scene] selfTest FAIL: static entity kept a fresh changedTick\n";
                ok = false;
            }
            if (world.previousMatrix != world.matrix)
            {
                std::cerr << "[Scene] selfTest FAIL: static entity previous pose drifted\n";
                ok = false;
            }
            scene.getRegistry().destroy(staticEntity);
        }

        // 决策 260（修正六·续）：同一模拟 tick 内的二次刷新（固定步之后脚本改写朝向）必须保留
        // 本 tick 之前的 previousMatrix —— 否则渲染插值会在"移动朝向 / 瞄准朝向"两个位姿之间来回
        // slerp，移动时角色就绕竖轴抖动。
        {
            const entt::entity scripted = scene.getRegistry().create();
            TransformComponent& scriptedTransform =
                scene.getRegistry().emplace<TransformComponent>(scripted);
            scene.attachDirtyTracking(scripted);
            scriptedTransform.setTranslation(glm::vec3(3.0f, 0.0f, 2.0f));
            scriptedTransform.setEuler(glm::vec3(0.0f, 0.30f, 0.0f));
            scene.stepSimulation(1.0f / 60.0f);                        // tick N：固定步刷新（控制器写移动朝向）
            scriptedTransform.setEuler(glm::vec3(0.0f, 1.10f, 0.0f));   // 同 tick：脚本改写朝向（Combat::update）
            scene.refreshTransformsAndVisibility();                    // 同 tick 二次刷新

            const auto& scriptedWorld =
                scene.getRegistry().get<WorldTransformComponent>(scripted);
            // glm 列主序：前向 +Z = 第 3 列（m[2]），yaw 取自该列在 XZ 平面上的分量。
            const float previousYaw = std::atan2(scriptedWorld.previousMatrix[2][0],
                                                 scriptedWorld.previousMatrix[2][2]);
            const float currentYaw = std::atan2(scriptedWorld.matrix[2][0],
                                                scriptedWorld.matrix[2][2]);
            if (scriptedWorld.changedTick != scene.simulationTick() ||
                std::fabs(previousYaw - 0.30f) > 1.0e-3f ||
                std::fabs(currentYaw - 1.10f) > 1.0e-3f)
            {
                std::cerr << "[Scene] selfTest FAIL: same-tick refresh clobbered previous pose\n";
                ok = false;
            }
            scene.getRegistry().destroy(scripted);
        }

        const auto defaultSpin = scene.defaultComponentRecord("effects.spin");
        if (!defaultSpin || defaultSpin->type != "effects.spin" ||
            defaultSpin->properties.size() != 3)
        {
            std::cerr << "[Scene] selfTest FAIL: Spin default record mismatch\n";
            ok = false;
        }

        // F5-05：属性 UI 元数据必须随注册表一起可用，否则 Inspector 只能猜范围。
        auto findProperty = [](const scene::ComponentRegistry& registry,
                               const char* type, const char* name)
            -> const scene::PropertyDescriptor*
        {
            const scene::ComponentDescriptor* descriptor = registry.find(type);
            if (descriptor == nullptr)
                return nullptr;
            for (const scene::PropertyDescriptor& property : descriptor->properties)
            {
                if (property.name == name)
                    return &property;
            }
            return nullptr;
        };

        const scene::PropertyDescriptor* spinSpeed =
            findProperty(scene.getComponentRegistry(), "effects.spin", "degreesPerSecond");
        if (spinSpeed == nullptr || !spinSpeed->hasRange ||
            spinSpeed->minimum != -3600.0f || spinSpeed->maximum != 3600.0f ||
            spinSpeed->dragSpeed != 0.5f || spinSpeed->tooltip.empty())
        {
            std::cerr << "[Scene] selfTest FAIL: effect property metadata mismatch\n";
            ok = false;
        }

        const scene::PropertyDescriptor* characterHeight =
            findProperty(scene.getComponentRegistry(), "native.characterController", "height");
        if (characterHeight == nullptr || !characterHeight->hasRange ||
            characterHeight->minimum != 0.2f || characterHeight->maximum != 10.0f ||
            characterHeight->tooltip.empty())
        {
            std::cerr << "[Scene] selfTest FAIL: native property metadata mismatch\n";
            ok = false;
        }

        // F6-08：雾盒是实体组件，属性必须完整暴露给 Inspector；默认值也要
        // 与 shader/Pass 的语义一致（density=0.02 表示 1/m 消光）。
        const scene::PropertyDescriptor* fogDensity =
            findProperty(scene.getComponentRegistry(), "effects.fogVolume", "density");
        if (fogDensity == nullptr || !fogDensity->hasRange ||
            fogDensity->minimum != 0.0f || fogDensity->maximum != 0.2f ||
            fogDensity->tooltip.empty())
        {
            std::cerr << "[Scene] selfTest FAIL: fog volume property metadata mismatch\n";
            ok = false;
        }
        const auto fogDefaults = scene.defaultComponentRecord("effects.fogVolume");
        const scene::NamedProperty* fogDefaultDensity =
            fogDefaults ? fogDefaults->find("density") : nullptr;
        const scene::NamedProperty* fogDefaultCenter =
            fogDefaults ? fogDefaults->find("center") : nullptr;
        const scene::NamedProperty* fogDefaultSize =
            fogDefaults ? fogDefaults->find("size") : nullptr;
        const scene::NamedProperty* fogDefaultRotation =
            fogDefaults ? fogDefaults->find("rotation") : nullptr;
        const auto nearlyEqual = [](const glm::vec3& a, const glm::vec3& b)
        {
            return glm::length(a - b) < 1e-5f;
        };
        if (!fogDefaults || fogDefaults->properties.size() != 14 ||
            !fogDefaultDensity || fogDefaultDensity->value.asFloat() != 0.02f ||
            !fogDefaultCenter || !nearlyEqual(fogDefaultCenter->value.asVec3(), glm::vec3(0.0f)) ||
            !fogDefaultSize || !nearlyEqual(fogDefaultSize->value.asVec3(), glm::vec3(20.0f, 8.0f, 20.0f)) ||
            !fogDefaultRotation || !nearlyEqual(fogDefaultRotation->value.asVec3(), glm::vec3(0.0f)))
        {
            std::cerr << "[Scene] selfTest FAIL: fog volume default record mismatch\n";
            ok = false;
        }

        entt::registry& testRegistry = scene.getRegistry();
        const entt::entity testEntity = testRegistry.create();
        testRegistry.emplace<TransformComponent>(testEntity);

        if (scene.readComponent(testEntity, "effects.spin").has_value())
        {
            std::cerr << "[Scene] selfTest FAIL: unregistered component read returned a record\n";
            ok = false;
        }

        if (!scene.addComponent(testEntity, "effects.spin") ||
            !scene.hasComponent(testEntity, "effects.spin"))
        {
            std::cerr << "[Scene] selfTest FAIL: addComponent failed\n";
            ok = false;
        }

        auto spin = scene.readComponent(testEntity, "effects.spin");
        if (!spin)
        {
            std::cerr << "[Scene] selfTest FAIL: readComponent returned no record\n";
            ok = false;
        }
        else
        {
            scene::NamedProperty* speed = spin->find("degreesPerSecond");
            if (!speed || speed->value.asFloat() != 45.0f)
            {
                std::cerr << "[Scene] selfTest FAIL: Spin default speed mismatch\n";
                ok = false;
            }
            else
            {
                speed->value = scene::PropertyValue::fromFloat(90.0f);
                if (!scene.applyComponentRecord(testEntity, *spin))
                {
                    std::cerr << "[Scene] selfTest FAIL: applyComponentRecord failed\n";
                    ok = false;
                }
                const auto updated = scene.readComponent(testEntity, "effects.spin");
                const scene::NamedProperty* updatedSpeed =
                    updated ? updated->find("degreesPerSecond") : nullptr;
                if (!updatedSpeed || updatedSpeed->value.asFloat() != 90.0f)
                {
                    std::cerr << "[Scene] selfTest FAIL: component property round trip mismatch\n";
                    ok = false;
                }
            }
        }

        // Spin 以 90°/s 跑 0.5s：四元数应变化，但幅度必须是 45°（点积≈cos22.5°）。
        const glm::quat beforeOrientation =
            testRegistry.get<TransformComponent>(testEntity).getOrientation();
        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::Simulation, 0.5f);
        const glm::quat afterOrientation =
            testRegistry.get<TransformComponent>(testEntity).getOrientation();
        const float dot = std::abs(glm::dot(beforeOrientation, afterOrientation));
        if (dot > 0.9999f || dot < 0.9f)
        {
            std::cerr << "[Scene] selfTest FAIL: spin system rotation mismatch\n";
            ok = false;
        }

        if (!scene.removeComponent(testEntity, "effects.spin") ||
            scene.hasComponent(testEntity, "effects.spin"))
        {
            std::cerr << "[Scene] selfTest FAIL: removeComponent semantics mismatch\n";
            ok = false;
        }

        // 雾盒走同一条 addComponent/readComponent 路径，确保编辑器里能添加。
        if (!scene.addComponent(testEntity, "effects.fogVolume") ||
            !scene.hasComponent(testEntity, "effects.fogVolume"))
        {
            std::cerr << "[Scene] selfTest FAIL: fog volume addComponent failed\n";
            ok = false;
        }
        else
        {
            const auto fog = scene.readComponent(testEntity, "effects.fogVolume");
            const scene::NamedProperty* fogDensityValue = fog ? fog->find("density") : nullptr;
            const scene::NamedProperty* fogSizeValue = fog ? fog->find("size") : nullptr;
            if (!fogDensityValue || fogDensityValue->value.asFloat() != 0.02f ||
                !fogSizeValue ||
                glm::length(fogSizeValue->value.asVec3() - glm::vec3(20.0f, 8.0f, 20.0f)) > 1e-5f)
            {
                std::cerr << "[Scene] selfTest FAIL: fog volume readComponent mismatch\n";
                ok = false;
            }
        }

        // 编辑器兼容性门禁：地形/体素对象由专用面板管理，不能挂通用效果；
        // 需要 Transform 的组件（如雾盒）也不能加到没有 Transform 的实体上。
        const entt::entity terrainTestEntity = testRegistry.create();
        testRegistry.emplace<TransformComponent>(terrainTestEntity);
        testRegistry.emplace<TerrainComponent>(terrainTestEntity);
        if (!scene.isTerrainManagedEntity(terrainTestEntity) ||
            scene.canAddComponent(terrainTestEntity, "effects.spin") ||
            scene.componentAddBlockReason(terrainTestEntity, "effects.spin").empty())
        {
            std::cerr << "[Scene] selfTest FAIL: terrain component compatibility mismatch\n";
            ok = false;
        }

        const entt::entity noTransformEntity = testRegistry.create();
        if (scene.canAddComponent(noTransformEntity, "effects.fogVolume") ||
            scene.componentAddBlockReason(noTransformEntity, "effects.fogVolume").empty())
        {
            std::cerr << "[Scene] selfTest FAIL: transform requirement mismatch\n";
            ok = false;
        }
        testRegistry.destroy(terrainTestEntity);
        testRegistry.destroy(noTransformEntity);

        // 第一批效果组件：每个系统跑一个完整周期，验证动作发生且能回到原位。
        const auto makeEffectEntity = [&testRegistry]()
        {
            const entt::entity entity = testRegistry.create();
            testRegistry.emplace<TransformComponent>(entity);
            return entity;
        };

        const entt::entity bobEntity = makeEffectEntity();
        if (!scene.addComponent(bobEntity, "effects.bob"))
        {
            std::cerr << "[Scene] selfTest FAIL: Bob addComponent failed\n";
            ok = false;
        }
        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::Simulation, 0.25f);
        const float bobY =
            testRegistry.get<TransformComponent>(bobEntity).getTranslation().y;
        if (std::abs(bobY - 0.25f) > 1e-3f)
        {
            std::cerr << "[Scene] selfTest FAIL: Bob displacement mismatch\n";
            ok = false;
        }
        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::Simulation, 0.75f);
        if (std::abs(testRegistry.get<TransformComponent>(bobEntity).getTranslation().y) > 2e-3f)
        {
            std::cerr << "[Scene] selfTest FAIL: Bob did not return to origin\n";
            ok = false;
        }

        const entt::entity pulseEntity = makeEffectEntity();
        if (!scene.addComponent(pulseEntity, "effects.pulse"))
        {
            std::cerr << "[Scene] selfTest FAIL: Pulse addComponent failed\n";
            ok = false;
        }
        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::Simulation, 0.25f);
        const float pulseScale =
            testRegistry.get<TransformComponent>(pulseEntity).getScale().x;
        if (std::abs(pulseScale - 1.15f) > 1e-3f)
        {
            std::cerr << "[Scene] selfTest FAIL: Pulse scale mismatch\n";
            ok = false;
        }
        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::Simulation, 0.75f);
        if (std::abs(testRegistry.get<TransformComponent>(pulseEntity).getScale().x - 1.0f) > 2e-3f)
        {
            std::cerr << "[Scene] selfTest FAIL: Pulse did not return to unit scale\n";
            ok = false;
        }

        const entt::entity swayEntity = makeEffectEntity();
        if (!scene.addComponent(swayEntity, "effects.sway"))
        {
            std::cerr << "[Scene] selfTest FAIL: Sway addComponent failed\n";
            ok = false;
        }
        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::Simulation, 0.25f);
        const float swayMidDot = std::abs(glm::dot(
            glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
            testRegistry.get<TransformComponent>(swayEntity).getOrientation()));
        if (swayMidDot > 0.99999f)
        {
            std::cerr << "[Scene] selfTest FAIL: Sway did not rotate\n";
            ok = false;
        }
        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::Simulation, 0.75f);
        const float swayEndDot = std::abs(glm::dot(
            glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
            testRegistry.get<TransformComponent>(swayEntity).getOrientation()));
        if (swayEndDot < 0.9999f)
        {
            std::cerr << "[Scene] selfTest FAIL: Sway did not return to identity\n";
            ok = false;
        }

        const entt::entity lookAtEntity = makeEffectEntity();
        if (!scene.addComponent(lookAtEntity, "effects.lookAt"))
        {
            std::cerr << "[Scene] selfTest FAIL: Look At addComponent failed\n";
            ok = false;
        }
        auto lookAtRecord = scene.readComponent(lookAtEntity, "effects.lookAt");
        if (lookAtRecord)
        {
            if (scene::NamedProperty* target = lookAtRecord->find("target"))
                target->value = scene::PropertyValue::fromVec3(glm::vec3(10.0f, 0.0f, 0.0f));
            scene.applyComponentRecord(lookAtEntity, *lookAtRecord);
        }
        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::Simulation, 0.016f);
        const glm::vec3 lookDirection =
            glm::mat3_cast(testRegistry.get<TransformComponent>(lookAtEntity).getOrientation()) *
            glm::vec3(0.0f, 0.0f, -1.0f);
        if (lookDirection.x < 0.99f)
        {
            std::cerr << "[Scene] selfTest FAIL: Look At forward axis mismatch\n";
            ok = false;
        }

        const entt::entity followEntity = makeEffectEntity();
        if (!scene.addComponent(followEntity, "effects.follow"))
        {
            std::cerr << "[Scene] selfTest FAIL: Follow addComponent failed\n";
            ok = false;
        }
        auto followRecord = scene.readComponent(followEntity, "effects.follow");
        if (followRecord)
        {
            if (scene::NamedProperty* target = followRecord->find("target"))
                target->value = scene::PropertyValue::fromVec3(glm::vec3(10.0f, 0.0f, 0.0f));
            if (scene::NamedProperty* speed = followRecord->find("speed"))
                speed->value = scene::PropertyValue::fromFloat(2.0f);
            scene.applyComponentRecord(followEntity, *followRecord);
        }
        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::Simulation, 1.0f);
        if (std::abs(testRegistry.get<TransformComponent>(followEntity).getTranslation().x - 2.0f) >
            1e-3f)
        {
            std::cerr << "[Scene] selfTest FAIL: Follow speed mismatch\n";
            ok = false;
        }
        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::Simulation, 4.0f);
        if (std::abs(testRegistry.get<TransformComponent>(followEntity).getTranslation().x - 9.9f) >
            2e-3f)
        {
            std::cerr << "[Scene] selfTest FAIL: Follow stop distance mismatch\n";
            ok = false;
        }

        // F5：粒子发射器。属性元数据、发射、寿命淘汰都走纯 CPU 路径；
        // 渲染由 ParticlePass 消费同一个 particles 数组。
        const entt::entity particleEntity = makeEffectEntity();
        if (!scene.addComponent(particleEntity, "effects.particles"))
        {
            std::cerr << "[Scene] selfTest FAIL: Particle Emitter addComponent failed\n";
            ok = false;
        }
        auto particleRecord = scene.readComponent(particleEntity, "effects.particles");
        // B15 追加 14 个曲线属性（4 停靠点时间 + 4 停靠点颜色 + 4 尺寸系数 + 2 个开关）。
        if (!particleRecord || particleRecord->properties.size() != 31 ||
            particleRecord->find("texture") == nullptr)
        {
            std::cerr << "[Scene] selfTest FAIL: Particle Emitter default record mismatch\n";
            ok = false;
        }
        else
        {
            auto setFloat = [&particleRecord](const char* name, float value)
            {
                if (auto* property = particleRecord->find(name))
                    property->value = scene::PropertyValue::fromFloat(value);
            };
            auto setInt = [&particleRecord](const char* name, int value)
            {
                if (auto* property = particleRecord->find(name))
                    property->value = scene::PropertyValue::fromInt(value);
            };
            setFloat("emissionRate", 120.0f);
            setInt("maxParticles", 64);
            setFloat("lifetime", 0.4f);
            setFloat("lifetimeVariation", 0.0f);
            setFloat("initialSpeed", 0.4f);
            setFloat("speedVariation", 0.0f);
            setFloat("spreadAngle", 0.0f);
            setFloat("emissionRadius", 0.0f);
            setFloat("startSize", 0.1f);
            setFloat("endSize", 0.1f);
            if (!scene.applyComponentRecord(particleEntity, *particleRecord))
            {
                std::cerr << "[Scene] selfTest FAIL: Particle Emitter apply failed\n";
                ok = false;
            }
        }

        auto& particleWorld = testRegistry.emplace<WorldTransformComponent>(particleEntity);
        particleWorld.matrix = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 2.0f, 0.0f));
        particleWorld.worldPosition = glm::vec3(0.0f, 2.0f, 0.0f);
        particleWorld.valid = true;

        scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::PostTransform, 0.5f);
        if (testRegistry.get<scene::ParticleEmitterComponent>(particleEntity).particles.empty())
        {
            std::cerr << "[Scene] selfTest FAIL: Particle Emitter produced no particles\n";
            ok = false;
        }

        auto& particleEmitter =
            testRegistry.get<scene::ParticleEmitterComponent>(particleEntity);
        particleEmitter.enabled = false;
        for (int step = 0; step < 10 && !particleEmitter.particles.empty(); ++step)
            scene.getSystemScheduler().run(testRegistry, scene::SystemPhase::PostTransform, 0.1f);
        if (!particleEmitter.particles.empty())
        {
            std::cerr << "[Scene] selfTest FAIL: disabled Particle Emitter did not expire particles\n";
            ok = false;
        }

        // 第二批原生组件：可添加/移除的 Character / RenderTag 与必需组件守卫。
        if (!scene.addComponent(testEntity, "native.characterController") ||
            !scene.hasComponent(testEntity, "native.characterController"))
        {
            std::cerr << "[Scene] selfTest FAIL: native Character Controller add failed\n";
            ok = false;
        }
        auto characterRecord = scene.readComponent(testEntity, "native.characterController");
        if (!characterRecord)
        {
            std::cerr << "[Scene] selfTest FAIL: native Character Controller read failed\n";
            ok = false;
        }
        else
        {
            const scene::NamedProperty* radius = characterRecord->find("radius");
            if (radius == nullptr || std::abs(radius->value.asFloat() - 0.35f) > 1e-4f)
            {
                std::cerr << "[Scene] selfTest FAIL: native Character default radius mismatch\n";
                ok = false;
            }
            else
            {
                scene::NamedProperty* editable = characterRecord->find("radius");
                editable->value = scene::PropertyValue::fromFloat(0.42f);
                if (!scene.applyComponentRecord(testEntity, *characterRecord))
                {
                    std::cerr << "[Scene] selfTest FAIL: native Character apply failed\n";
                    ok = false;
                }
                const auto updated = scene.readComponent(testEntity, "native.characterController");
                const scene::NamedProperty* updatedRadius =
                    updated ? updated->find("radius") : nullptr;
                if (updatedRadius == nullptr ||
                    std::abs(updatedRadius->value.asFloat() - 0.42f) > 1e-4f)
                {
                    std::cerr << "[Scene] selfTest FAIL: native Character round trip mismatch\n";
                    ok = false;
                }
            }
        }
        if (!scene.addComponent(testEntity, "native.renderTag") ||
            !scene.removeComponent(testEntity, "native.renderTag"))
        {
            std::cerr << "[Scene] selfTest FAIL: native Render Tag add/remove failed\n";
            ok = false;
        }

        // 原生组件不进通用 components 数组（序列化去重）。
        const std::vector<scene::ComponentRecord> nativeCapture =
            scene.captureComponentRecords(testEntity);
        if (std::any_of(nativeCapture.begin(), nativeCapture.end(),
                        [](const scene::ComponentRecord& record)
                        {
                            return record.type.rfind("native.", 0) == 0;
                        }))
        {
            std::cerr << "[Scene] selfTest FAIL: native component leaked into v3 components\n";
            ok = false;
        }

        // 必需组件不能被加/删。
        if (scene.addComponent(testEntity, "native.transform") ||
            scene.removeComponent(testEntity, "native.transform"))
        {
            std::cerr << "[Scene] selfTest FAIL: required component guard failed\n";
            ok = false;
        }

        if (!scene.removeComponent(testEntity, "native.characterController") ||
            scene.hasComponent(testEntity, "native.characterController"))
        {
            std::cerr << "[Scene] selfTest FAIL: native Character remove failed\n";
            ok = false;
        }

        if (scene.addComponent(testEntity, "missing.component"))
        {
            std::cerr << "[Scene] selfTest FAIL: unknown component was accepted\n";
            ok = false;
        }

        if (!defaultSpin || !scene.defaultComponentRecord("effects.spin") ||
            !defaultSpin->equivalentTo(*scene.defaultComponentRecord("effects.spin")))
        {
            std::cerr << "[Scene] selfTest FAIL: default record equivalence mismatch\n";
            ok = false;
        }

        // 场景级组件：和实体组件共用同一套 descriptor / record，但只能挂在
        // 隐藏的场景设置实体上，并且值变化会立即同步到 EngineSettings。
        const entt::entity settingsEntity = scene.getSceneSettingsEntity();
        std::size_t sceneDescriptorCount = 0;
        std::size_t mountedSceneComponents = 0;
        for (const scene::ComponentDescriptor& descriptor : scene.getComponentRegistry().descriptors())
        {
            if (descriptor.scope != scene::ComponentScope::Scene)
                continue;
            ++sceneDescriptorCount;
            if (scene.hasSceneComponent(descriptor.type))
                ++mountedSceneComponents;
        }
        // A20 新增 scene.weather（13 个）；本轮补齐 godrays/ssgi/gtao/contact/npr/grade/lens/dof/distort/atmosphere/sky 共 24 个。
        if (sceneDescriptorCount != 26 || mountedSceneComponents != 26 ||
            settingsEntity == entt::null || !testRegistry.valid(settingsEntity) ||
            testRegistry.any_of<TransformComponent>(settingsEntity) ||
            testRegistry.any_of<HierarchyComponent>(settingsEntity) ||
            testRegistry.any_of<NameComponent>(settingsEntity))
        {
            std::cerr << "[Scene] selfTest FAIL: scene component registration/host mismatch"
                      << " | descriptors=" << sceneDescriptorCount
                      << " mounted=" << mountedSceneComponents << "\n";
            ok = false;
        }

        // scope 是硬约束：场景组件不能挂普通实体，实体组件也不能挂设置实体。
        if (scene.addComponent(testEntity, "scene.shadows") ||
            scene.hasComponent(testEntity, "scene.shadows") ||
            scene.readComponent(testEntity, "scene.shadows").has_value() ||
            scene.addComponent(settingsEntity, "effects.spin") ||
            scene.hasComponent(settingsEntity, "effects.spin"))
        {
            std::cerr << "[Scene] selfTest FAIL: component scope guard failed\n";
            ok = false;
        }
        if (const auto spinDefault = scene.defaultComponentRecord("effects.spin");
            spinDefault && scene.applyComponentRecord(settingsEntity, *spinDefault))
        {
            std::cerr << "[Scene] selfTest FAIL: entity record applied to scene settings entity\n";
            ok = false;
        }

        // 调参立即写回 EngineSettings；禁用 = 功能关闭但参数仍保留。
        auto environmentRecord = scene.readComponent(settingsEntity, "scene.environment");
        if (!environmentRecord)
        {
            std::cerr << "[Scene] selfTest FAIL: scene environment component missing\n";
            ok = false;
        }
        else if (scene::NamedProperty* exposure = environmentRecord->find("exposure"))
        {
            exposure->value = scene::PropertyValue::fromFloat(1.75f);
            if (!scene.applyComponentRecord(settingsEntity, *environmentRecord) ||
                std::abs(scene.getSettings().exposure - 1.75f) > 1e-4f)
            {
                std::cerr << "[Scene] selfTest FAIL: scene exposure did not sync\n";
                ok = false;
            }
        }
        else
        {
            std::cerr << "[Scene] selfTest FAIL: scene exposure property missing\n";
            ok = false;
        }

        auto bloomRecord = scene.readComponent(settingsEntity, "scene.bloom");
        if (!bloomRecord)
        {
            std::cerr << "[Scene] selfTest FAIL: scene bloom component missing\n";
            ok = false;
        }
        else if (scene::NamedProperty* enabled = bloomRecord->find("enabled"))
        {
            enabled->value = scene::PropertyValue::fromBool(false);
            if (!scene.applyComponentRecord(settingsEntity, *bloomRecord) ||
                scene.getSettings().bloomEnabled)
            {
                std::cerr << "[Scene] selfTest FAIL: disabled bloom still enabled\n";
                ok = false;
            }
            enabled = bloomRecord->find("enabled");
            enabled->value = scene::PropertyValue::fromBool(true);
            if (!scene.applyComponentRecord(settingsEntity, *bloomRecord) ||
                !scene.getSettings().bloomEnabled)
            {
                std::cerr << "[Scene] selfTest FAIL: bloom re-enable failed\n";
                ok = false;
            }
        }
        else
        {
            std::cerr << "[Scene] selfTest FAIL: scene bloom enabled property missing\n";
            ok = false;
        }

        // 移除 = 关闭；重新添加 = 默认值并重新启用。
        if (!scene.removeSceneComponent("scene.fog") || scene.getSettings().fogEnabled ||
            !scene.addSceneComponent("scene.fog") || !scene.getSettings().fogEnabled)
        {
            std::cerr << "[Scene] selfTest FAIL: scene fog add/remove semantics mismatch\n";
            ok = false;
        }

        if (!scene.removeSceneComponent("scene.clouds") || scene.getSettings().cloudEnabled ||
            !scene.addSceneComponent("scene.clouds") || !scene.getSettings().cloudEnabled)
        {
            std::cerr << "[Scene] selfTest FAIL: scene clouds add/remove semantics mismatch\n";
            ok = false;
        }

        const auto defaultClouds = scene.defaultComponentRecord("scene.clouds");
        if (!defaultClouds || defaultClouds->properties.size() != 10)
        {
            std::cerr << "[Scene] selfTest FAIL: scene clouds default record mismatch\n";
            ok = false;
        }

        if (!scene.removeSceneComponent("scene.sun") || scene.getSettings().sunEnabled ||
            !scene.addSceneComponent("scene.sun") || !scene.getSettings().sunEnabled)
        {
            std::cerr << "[Scene] selfTest FAIL: scene sun add/remove semantics mismatch\n";
            ok = false;
        }

        const auto defaultSun = scene.defaultComponentRecord("scene.sun");
        if (!defaultSun || defaultSun->properties.size() != 8)
        {
            std::cerr << "[Scene] selfTest FAIL: scene sun default record mismatch\n";
            ok = false;
        }

        if (!scene.removeSceneComponent("scene.vegetation") ||
            scene.getSettings().vegetationEnabled ||
            !scene.addSceneComponent("scene.vegetation") ||
            !scene.getSettings().vegetationEnabled)
        {
            std::cerr << "[Scene] selfTest FAIL: scene vegetation add/remove semantics mismatch\n";
            ok = false;
        }

        const auto defaultVegetation = scene.defaultComponentRecord("scene.vegetation");
        if (!defaultVegetation || defaultVegetation->properties.size() != 14)
        {
            std::cerr << "[Scene] selfTest FAIL: scene vegetation default record mismatch\n";
            ok = false;
        }

        // 整场景导出：sceneComponents 总是 authored，且包含全部 14 项。
        const scene::SceneDescription captured = scene.captureDescription();
        bool capturedExposure = false;
        for (const scene::ComponentRecord& record : captured.sceneComponents)
        {
            if (record.type != "scene.environment")
                continue;
            const scene::NamedProperty* exposure = record.find("exposure");
            capturedExposure = exposure &&
                               std::abs(exposure->value.asFloat() - 1.75f) < 1e-4f;
        }
        if (!captured.sceneComponentsAuthored || captured.sceneComponents.size() != 26 ||
            !capturedExposure)
        {
            std::cerr << "[Scene] selfTest FAIL: scene component capture mismatch | authored="
                      << captured.sceneComponentsAuthored
                      << " count=" << captured.sceneComponents.size() << "\n";
            ok = false;
        }

        // 清空 = 全部功能关闭；reset 从 EngineSettings 恢复整套默认组件。
        scene.clearSceneComponents();
        if (!scene.captureSceneComponents().empty() ||
            scene.getSettings().shadowEnabled || scene.getSettings().bloomEnabled ||
            scene.getSettings().fogEnabled ||
            std::abs(scene.getSettings().exposure - EngineSettings{}.exposure) > 1e-4f)
        {
            std::cerr << "[Scene] selfTest FAIL: clearing scene components left features enabled\n";
            ok = false;
        }
        // 从一份真实的 engine.json 默认值恢复（clear 已把当前 settings 改成全关）。
        scene.getSettings() = EngineSettings{};
        scene.resetSceneComponentsFromSettings();
        if (scene.captureSceneComponents().size() != 26 ||
            !scene.getSettings().shadowEnabled || !scene.getSettings().bloomEnabled ||
            !scene.getSettings().fogEnabled)
        {
            std::cerr << "[Scene] selfTest FAIL: scene component reset did not restore defaults\n";
            ok = false;
        }

        // 隐藏设置实体不能被普通删除路径销毁。
        scene.destroyEntity(settingsEntity);
        if (!scene.getRegistry().valid(settingsEntity) ||
            !scene.hasSceneComponent("scene.shadows"))
        {
            std::cerr << "[Scene] selfTest FAIL: scene settings entity was destroyed\n";
            ok = false;
        }
    }

    std::cout << "[Scene] ECS/spatial selfTest " << (ok ? "PASS" : "FAIL")
              << " | hierarchy=T*Ry*Rx*Rz*S | grid cells=" << index.cellCount() << "\n";
    std::cout << "[Scene] ECS component selfTest " << (ok ? "PASS" : "FAIL")
              << " | components=" << componentCount << " | systems=" << systemCount << "\n";
    return ok;
}
