#include "Scene/Scene.h"
#include "Scene/RockCollision.h"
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

size_t Scene::TerrainChunkCoordHash::operator()(const Scene::TerrainChunkCoord& coord)
        const noexcept
    {
        uint64_t h = static_cast<uint64_t>(coord.x) * 0x9e3779b97f4a7c15ull;
        h ^= static_cast<uint64_t>(coord.z) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdull;
        h ^= h >> 33;
    return static_cast<size_t>(h);
}

Scene::~Scene() = default;

Scene::Scene()
{
    // 纯 CPU 注册，不依赖设备；selfTest 直接构造 Scene 也能拿到同样的类型表。
    scene::registerFeatureComponents(componentRegistry);
    scene::registerNativeComponents(componentRegistry);
    scene::registerSceneComponents(componentRegistry);
    scene::registerFeatureSystems(systemScheduler);

    // 场景级组件需要一个不参与 Transform/父子/渲染的宿主实体。
    // 不挂 Name 与 Hierarchy，所以 Hierarchy 面板和场景实体遍历都看不到它。
    sceneSettingsEntity = registry.create();
    scene::resetSceneComponentsFromSettings(registry, sceneSettingsEntity, engineSettings);
}

bool Scene::acceptsComponentTarget(entt::entity entity,
                                   const scene::ComponentDescriptor& descriptor) const
{
    if (!registry.valid(entity))
        return false;
    if (descriptor.scope == scene::ComponentScope::Scene)
        return entity == sceneSettingsEntity;
    return entity != sceneSettingsEntity;
}

bool Scene::addSceneComponent(const std::string& type)
{
    return addComponent(sceneSettingsEntity, type);
}

bool Scene::removeSceneComponent(const std::string& type)
{
    return removeComponent(sceneSettingsEntity, type);
}

bool Scene::hasSceneComponent(const std::string& type) const
{
    return hasComponent(sceneSettingsEntity, type);
}

std::vector<scene::ComponentRecord> Scene::captureSceneComponents() const
{
    return captureComponentRecords(sceneSettingsEntity);
}

void Scene::resetSceneComponentsFromSettings()
{
    scene::resetSceneComponentsFromSettings(registry, sceneSettingsEntity, engineSettings);
    syncSceneSettings();
}

void Scene::clearSceneComponents()
{
    scene::clearSceneComponents(registry, sceneSettingsEntity);
    syncSceneSettings();
}

void Scene::syncSceneSettings()
{
    scene::syncSceneSettings(registry, sceneSettingsEntity, engineSettings);
    // 外部（如气候带逐帧混合）靠版本号判断自己的基线快照是否已被这次同步刷新。
    ++settingsSyncRevision_;
}

bool Scene::isTerrainManagedEntity(entt::entity entity) const
{
    if (!registry.valid(entity))
        return false;
    // 地形与体素世界都不是普通“可自由挂组件”的对象：它们由 Terrain / Voxel
    // 专用面板管理，Add Component 里出现 Effects 组件只会让用户误操作。
    return registry.any_of<TerrainComponent>(entity) ||
           registry.any_of<TerrainStreamingComponent>(entity) ||
           registry.any_of<TerrainChunkComponent>(entity) ||
           registry.any_of<VoxelWorldComponent>(entity) ||
           registry.any_of<VoxelChunkComponent>(entity);
}

bool Scene::canAddComponent(entt::entity entity, const std::string& type) const
{
    if (!registry.valid(entity))
        return false;
    const scene::ComponentDescriptor* descriptor = componentRegistry.find(type);
    if (!descriptor || !descriptor->addable || !acceptsComponentTarget(entity, *descriptor))
        return false;
    // 已经挂载的组件允许重复调用 addComponent（幂等），也允许继续编辑。
    if (descriptor->has(registry, entity))
        return true;
    if (descriptor->requiresTransform && !registry.all_of<TransformComponent>(entity))
        return false;
    if (!descriptor->allowOnTerrain && isTerrainManagedEntity(entity))
        return false;
    return true;
}

std::string Scene::componentAddBlockReason(entt::entity entity, const std::string& type) const
{
    if (!registry.valid(entity))
        return "无效实体";
    const scene::ComponentDescriptor* descriptor = componentRegistry.find(type);
    if (descriptor == nullptr)
        return "未知组件";
    if (!descriptor->addable)
        return descriptor->unavailableReason.empty() ? "该组件不能单独添加"
                                                     : descriptor->unavailableReason;
    if (!acceptsComponentTarget(entity, *descriptor))
        return "该组件不能挂到这个对象上";
    if (descriptor->has(registry, entity))
        return {};
    if (descriptor->requiresTransform && !registry.all_of<TransformComponent>(entity))
        return "该对象没有 Transform，不能添加此组件";
    if (!descriptor->allowOnTerrain && isTerrainManagedEntity(entity))
        return "地形 / 体素对象由专用面板管理，不能挂载通用组件";
    return {};
}

bool Scene::addComponent(entt::entity entity, const std::string& type)
{
    if (!canAddComponent(entity, type))
        return false;
    const scene::ComponentDescriptor* descriptor = componentRegistry.find(type);
    if (descriptor == nullptr)
        return false;
    descriptor->addDefault(registry, entity);
    if (descriptor->scope == scene::ComponentScope::Scene)
        syncSceneSettings();
    return descriptor->has(registry, entity);
}

bool Scene::removeComponent(entt::entity entity, const std::string& type)
{
    if (!registry.valid(entity))
        return false;
    const scene::ComponentDescriptor* descriptor = componentRegistry.find(type);
    if (!descriptor || !descriptor->has(registry, entity) ||
        !acceptsComponentTarget(entity, *descriptor))
        return false;
    if (descriptor->required || !descriptor->removable)
        return false;
    if (descriptor->canRemove && !descriptor->canRemove(registry, entity))
        return false;
    descriptor->remove(registry, entity);
    if (descriptor->scope == scene::ComponentScope::Scene)
        syncSceneSettings();
    return true;
}

bool Scene::hasComponent(entt::entity entity, const std::string& type) const
{
    if (!registry.valid(entity))
        return false;
    const scene::ComponentDescriptor* descriptor = componentRegistry.find(type);
    return descriptor && acceptsComponentTarget(entity, *descriptor) &&
           descriptor->has(registry, entity);
}

std::optional<scene::ComponentRecord> Scene::readComponent(entt::entity entity,
                                                           const std::string& type) const
{
    if (!registry.valid(entity))
        return std::nullopt;
    const scene::ComponentDescriptor* descriptor = componentRegistry.find(type);
    if (!descriptor || !acceptsComponentTarget(entity, *descriptor) ||
        !descriptor->has(registry, entity))
        return std::nullopt;
    scene::ComponentRecord record = descriptor->read(registry, entity);
    if (record.type.empty())
        record.type = type;
    return record;
}

std::optional<scene::ComponentRecord> Scene::defaultComponentRecord(const std::string& type) const
{
    const scene::ComponentDescriptor* descriptor = componentRegistry.find(type);
    if (!descriptor)
        return std::nullopt;
    scene::ComponentRecord record = descriptor->defaults();
    if (record.type.empty())
        record.type = type;
    return record;
}

bool Scene::applyComponentRecord(entt::entity entity, const scene::ComponentRecord& record)
{
    if (!registry.valid(entity) || record.type.empty())
        return false;
    const scene::ComponentDescriptor* descriptor = componentRegistry.find(record.type);
    if (!descriptor || !acceptsComponentTarget(entity, *descriptor))
        return false;
    // 粘贴 / 反序列化也是“添加”路径：组件还不存在时同样要过兼容性检查。
    if (!descriptor->has(registry, entity) && !canAddComponent(entity, record.type))
        return false;
    descriptor->write(registry, entity, record);
    if (descriptor->scope == scene::ComponentScope::Scene)
        syncSceneSettings();
    return descriptor->has(registry, entity);
}

std::vector<scene::ComponentRecord> Scene::captureComponentRecords(entt::entity entity) const
{
    std::vector<scene::ComponentRecord> records;
    if (!registry.valid(entity))
        return records;
    for (const scene::ComponentDescriptor& descriptor : componentRegistry.descriptors())
    {
        // 原生组件的字段已经由 EntityDescription 的专用字段保存，不再重复
        // 写进 v3 的通用 components 数组。
        if (!descriptor.serialized)
            continue;
        if (!acceptsComponentTarget(entity, descriptor))
            continue;
        if (!descriptor.has(registry, entity))
            continue;
        scene::ComponentRecord record = descriptor.read(registry, entity);
        if (!record.type.empty())
            records.push_back(std::move(record));
    }
    return records;
}

void Scene::init(Device& deviceArg, VkCommandPool commandPoolArg, DescriptorManager& descriptorManagerArg,
                 bool loadDefaultContent, JobSystem* jobSystemArg)
{
    // 编辑器 / 场景重建需要这些依赖（创建网格实体、分配材质槽位）。
    // 存指针而不是让每个调用点都传参，是因为 Scene 已经是"场景所有者"，
    // 它天然应该记得自己是用哪个设备创建出来的。
    device = &deviceArg;
    commandPool = commandPoolArg;
    // F2-f：地形几何的共享 arena 由 Scene 持有，生成完成时直接拷进来。
    terrainMeshArena = std::make_unique<TerrainMeshArena>(deviceArg);
    descriptorManager = &descriptorManagerArg;
    jobSystem = jobSystemArg;

    Device& device = deviceArg;
    VkCommandPool commandPool = commandPoolArg;
    DescriptorManager& descriptorManager = descriptorManagerArg;

    const std::string basePath = TINY_RESOURCE_DIR;

    materialSystem.initDefaultTextures(device, commandPool);
    terrainMaterial = std::make_unique<TerrainMaterial>(
        device, commandPool, descriptorManager, basePath + "Texture/Terrain/");

    try
    {
        terrainComputeGenerator = std::make_unique<TerrainComputeGenerator>(
            device, descriptorManager);
    }
    catch (const std::exception& ex)
    {
        terrainComputeGenerator.reset();
        std::cout << "[Terrain] GPU compute heightfield unavailable; using CPU fallback | "
                  << ex.what() << "\n";
    }

    try
    {
        terrainGpuMeshBuilder = std::make_unique<TerrainGpuMeshBuilder>(
            device, descriptorManager);
    }
    catch (const std::exception& ex)
    {
        terrainGpuMeshBuilder.reset();
        std::cout << "[Terrain] GPU mesh assembly unavailable; using CPU mesh fallback | "
                  << ex.what() << "\n";
    }

    cameraEntity = createTransformEntity(registry);
    registry.emplace<CameraComponent>(cameraEntity);
    // 编辑器层级面板需要一个可读名字。没有 NameComponent 时面板只能显示
    // "Entity 2" 这样的数字 ID，完全看不出哪个是相机、哪个是天空盒。
    registry.emplace<NameComponent>(cameraEntity, NameComponent{ "Camera" });
    attachDirtyTracking(cameraEntity);

    // loadDefaultContent=false 时跳过 Sponza / 兜底模型，只保留相机 + 天空盒。
    // 编辑器默认走这条路径：Sponza 整栋是一个实体、包围盒包住整个场景，
    // 会干扰"点选 / 包围盒 / 手柄"这类交互的观察。
    //
    // 天空盒仍然创建 —— 纯黑背景会让视口看起来像"没渲染出来"。
    std::shared_ptr<Model> heroModel;
    if (loadDefaultContent && kLoadSponza)
    {
        tiny::GLTFLoadContext ctx;
        ctx.device = &device;
        ctx.commandPool = commandPool;
        ctx.materialSystem = &materialSystem;
        ctx.descriptorManager = &descriptorManager;

        heroModel = tiny::loadGLTFModel(ctx, basePath + "Models/Sponza/glTF/Sponza.gltf");
        if (!heroModel)
            std::cerr << "[Scene] Sponza load failed, falling back to DamagedHelmet\n";
    }

    if (heroModel)
    {
        const entt::entity hero = createTransformEntity(registry);
        registry.emplace<MeshComponent>(hero, MeshComponent{ heroModel });
        registry.emplace<NameComponent>(hero, NameComponent{ "Sponza" });
        registry.emplace<RenderTagComponent>(hero);
        setModelBounds(registry, hero, heroModel, &dirtySpatialEntities);
        attachDirtyTracking(hero);

        const glm::vec3 center = heroModel->getBoundsCenter();
        const float radius = heroModel->getBoundsRadius();
        std::cout << "[Scene] Sponza bounds min(" << heroModel->getBoundsMin().x << ", "
                  << heroModel->getBoundsMin().y << ", " << heroModel->getBoundsMin().z
                  << ") max(" << heroModel->getBoundsMax().x << ", "
                  << heroModel->getBoundsMax().y << ", " << heroModel->getBoundsMax().z
                  << ") center(" << center.x << ", " << center.y << ", " << center.z
                  << ") radius " << radius << "\n";

        // Default establishing shot for Sponza. The camera sits inside the
        // central aisle and looks down its long axis; config/engine.json can
        // still override this pose at runtime.
        TransformComponent& cameraTransform = getCameraTransform();
        cameraTransform.setTranslation({ -4.6485233f, 5.2119632f, 0.0523994f });
        cameraTransform.setEuler({ 0.3507974f, -17.3302765f, 0.0f });
    }
    else if (loadDefaultContent)
    {
        const entt::entity helmet = createTransformEntity(registry);
        auto helmetModel = Model::createModelFromFile(device, commandPool,
            basePath + "Models/DamagedHelmet/DamagedHelmet.obj");
        registry.emplace<MeshComponent>(helmet, MeshComponent{ helmetModel });
        registry.emplace<NameComponent>(helmet, NameComponent{ "DamagedHelmet" });
        registry.emplace<RenderTagComponent>(helmet);
        setModelBounds(registry, helmet, helmetModel, &dirtySpatialEntities);
        attachDirtyTracking(helmet);
        getCameraTransform().setTranslation({ 0.0f, 0.0f, -5.0f });
    }

    // Skybox: small sphere; the vertex shader performs depth/w translation.
    createSkyboxEntity();

    markAllTransformsDirty();
    markAllSpatialDirty();
    updateWorldTransforms();
    refreshSpatialIndex();
}

entt::entity Scene::createSkyboxEntity()
{
    const std::string basePath = TINY_RESOURCE_DIR;

    // Skybox: small sphere; the vertex shader performs depth/w translation.
    const entt::entity skybox = createTransformEntity(registry);
    auto skyboxModel = Model::createModelFromFile(*device, commandPool,
        basePath + "Models/sphere.obj");
    registry.emplace<MeshComponent>(skybox, MeshComponent{ skyboxModel });
    registry.emplace<NameComponent>(skybox, NameComponent{ "Skybox" });
    RenderTagComponent tag;
    tag.isSkybox = true;
    registry.emplace<RenderTagComponent>(skybox, tag);
    registry.get<TransformComponent>(skybox).setScale({ 0.1f, 0.1f, 0.1f });
    setModelBounds(registry, skybox, skyboxModel, &dirtySpatialEntities);
    attachDirtyTracking(skybox);

    markAllTransformsDirty();
    markAllSpatialDirty();
    updateWorldTransforms();
    refreshSpatialIndex();
    return skybox;
}

entt::entity Scene::createEntity()
{
    const entt::entity entity = createTransformEntity(registry);
    attachDirtyTracking(entity);
    markTransformDirty(entity);
    return entity;
}

void Scene::destroyEntity(entt::entity entity)
{
    if (!registry.valid(entity))
        return;

    // 场景级组件的宿主不接受普通销毁；它随 Scene 生命周期存在。
    if (entity == sceneSettingsEntity)
        return;

    if (entity == terrainStreamingEntity)
    {
        std::vector<entt::entity> chunks;
        chunks.reserve(streamingTerrainChunks.size());
        for (const auto& [key, chunk] : streamingTerrainChunks)
        {
            (void)key;
            if (registry.valid(chunk))
                chunks.push_back(chunk);
        }
        terrainStreamingEntity = entt::null;
        streamingTerrainChunks.clear();
        pendingStreamingTerrainChunks.clear();
        for (entt::entity chunk : chunks)
            destroyEntity(chunk);
    }
    else if (const auto* chunk = registry.try_get<TerrainChunkComponent>(entity))
    {
        const TerrainChunkCoord key = terrainChunkCoord(chunk->chunkX, chunk->chunkZ);
        streamingTerrainChunks.erase(key);
        pendingStreamingTerrainChunks.erase(key);
    }

    latestTerrainRequest.erase(entity);

    if (auto* hierarchy = registry.try_get<HierarchyComponent>(entity))
    {
        if (hierarchy->parent != entt::null && registry.valid(hierarchy->parent))
        {
            auto& siblings = registry.get<HierarchyComponent>(hierarchy->parent).children;
            siblings.erase(std::remove(siblings.begin(), siblings.end(), entity), siblings.end());
        }

        for (entt::entity child : hierarchy->children)
        {
            if (registry.valid(child))
            {
                auto* childHierarchy = registry.try_get<HierarchyComponent>(child);
                if (childHierarchy)
                    childHierarchy->parent = entt::null;
            }
        }
    }

    // F2-g：销毁 chunk 时把 arena 切片交还，否则流送来回跑会把显存吃满。
    if (auto* terrain = registry.try_get<TerrainComponent>(entity))
    {
        if (terrainMeshArena && terrain->arenaIndexBase != TerrainMeshArena::kInvalidOffset)
        {
            TerrainMeshArena::Slice slice{};
            slice.vertexOffset = terrain->arenaVertexBase;
            slice.vertexCount = terrain->arenaVertexCount;
            slice.indexOffset = terrain->arenaIndexBase;
            slice.indexCount = terrain->arenaIndexCount;
            terrainMeshArena->release(slice);
        }
        terrain->arenaVertexBase = TerrainMeshArena::kInvalidOffset;
        terrain->arenaIndexBase = TerrainMeshArena::kInvalidOffset;
        terrain->arenaVertexCount = 0u;
        terrain->arenaIndexCount = 0u;
    }

    // V-04：体素不透明几何也走共享 arena，销毁实体时必须交还切片。
    if (auto* voxel = registry.try_get<VoxelChunkComponent>(entity))
    {
        if (terrainMeshArena && voxel->arenaIndexBase != TerrainMeshArena::kInvalidOffset)
        {
            TerrainMeshArena::Slice slice{};
            slice.vertexOffset = voxel->arenaVertexBase;
            slice.vertexCount = voxel->arenaVertexCount;
            slice.indexOffset = voxel->arenaIndexBase;
            slice.indexCount = voxel->arenaIndexCount;
            terrainMeshArena->release(slice);
        }
        voxel->arenaVertexBase = TerrainMeshArena::kInvalidOffset;
        voxel->arenaIndexBase = TerrainMeshArena::kInvalidOffset;
        voxel->arenaVertexCount = 0u;
        voxel->arenaIndexCount = 0u;
    }

    if (const auto* mesh = registry.try_get<MeshComponent>(entity))
        retireModel(mesh->model);

    spatialIndex.remove(entity);
    indexedBounds.erase(entity);
    dirtyTransformEntities.erase(entity);
    dirtySpatialEntities.erase(entity);
    registry.destroy(entity);
}

void Scene::setParent(entt::entity child, entt::entity parent)
{
    if (!registry.valid(child))
        throw std::runtime_error("Scene::setParent: invalid child entity");
    if (parent != entt::null && !registry.valid(parent))
        throw std::runtime_error("Scene::setParent: invalid parent entity");
    if (child == parent)
        throw std::runtime_error("Scene::setParent: entity cannot parent itself");
    if (parent != entt::null && isDescendant(registry, parent, child))
        throw std::runtime_error("Scene::setParent: cycle detected");

    auto& childHierarchy = registry.get_or_emplace<HierarchyComponent>(child);
    if (childHierarchy.parent != entt::null && registry.valid(childHierarchy.parent))
    {
        auto& oldChildren = registry.get<HierarchyComponent>(childHierarchy.parent).children;
        oldChildren.erase(std::remove(oldChildren.begin(), oldChildren.end(), child), oldChildren.end());
    }

    childHierarchy.parent = parent;
    if (parent != entt::null)
        registry.get_or_emplace<HierarchyComponent>(parent).children.push_back(child);
    markTransformDirty(child);
}

void Scene::update(float dt, GLFWwindow* window, float aspectRatio, bool allowCameraInput)
{
    ++frameCounter;
    collectRetiredModels();
    const auto terrainPollStart = std::chrono::steady_clock::now();
    processTerrainGeneration();
    const double genPollMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - terrainPollStart).count();
    recordTerrainPollMs(genPollMs);

    TransformComponent& cameraTransform = getCameraTransform();
    cameraController.inputEnabled = allowCameraInput;
    cameraController.processPCInput(window, dt, cameraTransform);
    if (cameraTransform.isDirty())
        markTransformDirty(cameraEntity);

    maybeRebaseWorldOrigin();
    camera.setViewYXZ(cameraTransform.getTranslation(), cameraTransform.getEuler());

    // 大世界地形：远裁剪面跟着地形包围盒走。8 km 见方的地图站在岛外看，半个岛在
    // 5000 m 之外会被直接裁掉；没有地形或地形在 5000 m 内（既有标定场景）就保持
    // 5000 / 近面 0.1，投影矩阵与改动前逐位一致，金标不受影响。
    cameraFarPlane = 5000.0f;
    float cameraNearPlane = 0.1f;
    {
        const glm::vec3 cameraPosition = cameraTransform.getTranslation();
        const auto terrainView = registry.view<TerrainComponent>();
        for (const entt::entity terrainEntity : terrainView)
        {
            const TerrainComponent& terrain = terrainView.get<TerrainComponent>(terrainEntity);
            const TransformComponent* terrainTransform =
                registry.try_get<TransformComponent>(terrainEntity);
            const glm::vec3 center = terrainTransform != nullptr
                ? terrainTransform->getTranslation() : glm::vec3(0.0f);
            const terrain::TerrainConfig& terrainConfig = terrain.config;
            const float halfX = terrainConfig.sizeX * 0.5f;
            const float halfZ = terrainConfig.sizeZ * 0.5f;
            const float lowY = terrainConfig.baseHeight;
            const float highY = terrainConfig.baseHeight +
                std::max(terrainConfig.heightScale, 1e-4f);
            float farthest = 0.0f;
            for (int corner = 0; corner < 8; ++corner)
            {
                const glm::vec3 point(
                    center.x + ((corner & 1) != 0 ? halfX : -halfX),
                    center.y + ((corner & 2) != 0 ? highY : lowY),
                    center.z + ((corner & 4) != 0 ? halfZ : -halfZ));
                farthest = std::max(farthest, glm::length(point - cameraPosition));
            }
            cameraFarPlane = std::max(cameraFarPlane, farthest + 256.0f);
        }
        // 远裁剪面拉远后深度精度按 far/near 同比变差：近面跟着抬高一点，
        // 5000 m 处的地形/水面深度分辨率才够用（默认场景仍是 0.1）。
        if (cameraFarPlane > 5000.0f)
            cameraNearPlane = std::clamp(cameraFarPlane * 2.0e-5f, 0.1f, 2.0f);
        // 决策 260（修正十一）：第一人称持枪时由 Combat / EditorLayerRuntime 设近面上限（0.03 m），
        // 否则大世界地形下自动近面 0.1~2.0 m 会把枪的照门 / 机匣裁掉。
        if (cameraNearOverride > 0.0f)
            cameraNearPlane = std::min(cameraNearPlane, cameraNearOverride);
    }
    camera.setPerspectiveProjection(glm::radians(cameraFovDegrees), aspectRatio,
                                    cameraNearPlane, cameraFarPlane);

    // F2 收尾：分阶段计时（默认关闭，计时器在关闭时也被跳过）。
    double streamingMs = 0.0;
    double worldMs = 0.0;
    double spatialMs = 0.0;
    double visibilityMs = 0.0;
    if (updateProfiling)
    {
        const auto streamingStart = std::chrono::steady_clock::now();
        refreshStreamingTerrain();
        streamingMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - streamingStart).count();

        const auto worldStart = std::chrono::steady_clock::now();
        if (!simulationDrivenExternally_)
            stepSimulation(dt);
        worldMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - worldStart).count();

        const auto spatialStart = std::chrono::steady_clock::now();
        refreshSpatialIndex();
        spatialMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - spatialStart).count();

        const auto visibilityStart = std::chrono::steady_clock::now();
        updateVisibility(camera.getProjection() * camera.getView());
        visibilityMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - visibilityStart).count();

        reportUpdateProfile(genPollMs * 1000.0, streamingMs * 1000.0, worldMs * 1000.0,
                            spatialMs * 1000.0, visibilityMs * 1000.0);
        return;
    }

    refreshStreamingTerrain();
    processVoxelChunkBuilds();

    if (!simulationDrivenExternally_)
        stepSimulation(dt);
    refreshSpatialIndex();
    updateVisibility(camera.getProjection() * camera.getView());
}

void Scene::stepSimulation(float dt)
{
    // 效果系统（Spin / Orbit…）先改局部 Transform，再统一刷新世界矩阵。
    // PostTransform 预留给依赖世界坐标的系统（当前无内置系统）。
    ++simulationTick_;
    systemScheduler.run(registry, scene::SystemPhase::Simulation, dt);
    updateWorldTransforms();
    systemScheduler.run(registry, scene::SystemPhase::PostTransform, dt);
}

void Scene::markTransformDirty(entt::entity entity)
{
    if (!registry.valid(entity))
        return;
    const auto* transform = registry.try_get<TransformComponent>(entity);
    if (!transform)
        return;
    // Explicit calls always enqueue: callers may have written public fields
    // directly and then notified manually, so component dirty/revision alone
    // cannot prove the data is unchanged.
    dirtyTransformEntities.insert(entity);
}

void Scene::setRenderDriven(entt::entity entity, bool renderDriven)
{
    if (!registry.valid(entity))
        return;
    WorldTransformComponent& worldTransform =
        registry.get_or_emplace<WorldTransformComponent>(entity);
    worldTransform.renderDriven = renderDriven;
}

void Scene::markSpatialDirty(entt::entity entity)
{
    if (registry.valid(entity))
        dirtySpatialEntities.insert(entity);
}

void Scene::attachDirtyTracking(entt::entity entity)
{
    if (!registry.valid(entity))
        return;
    if (auto* transform = registry.try_get<TransformComponent>(entity))
        transform->setDirtyOwner(this, &notifyTransformDirty, entity);
    if (auto* bounds = registry.try_get<BoundsComponent>(entity))
        bounds->setDirtyOwner(this, &notifySpatialDirty, entity);
}

void Scene::markAllTransformsDirty()
{
    for (entt::entity entity : registry.view<TransformComponent>())
        dirtyTransformEntities.insert(entity);
}

void Scene::markAllSpatialDirty()
{
    for (entt::entity entity : registry.view<MeshComponent>())
        dirtySpatialEntities.insert(entity);
}

void Scene::retireModel(const std::shared_ptr<Model>& model)
{
    if (!model)
        return;
    retiredModels.push_back(RetiredModel{ model, frameCounter + 4u });
}

void Scene::collectRetiredModels()
{
    retiredModels.erase(
        std::remove_if(retiredModels.begin(), retiredModels.end(),
                       [this](const RetiredModel& retired)
                       {
                           return retired.releaseFrame <= frameCounter;
                       }),
        retiredModels.end());
}

void Scene::updateWorldTransforms()
{
    lastWorldTransformUpdates = updateAllWorldTransforms(
        registry, &dirtyTransformEntities, &dirtySpatialEntities,
        simulationTick_);
}

void Scene::refreshSpatialIndex()
{
    lastSpatialIndexUpdates = 0;

    const auto sameBounds = [](const AABB& a, const AABB& b)
    {
        if (a.valid != b.valid)
            return false;
        if (!a.valid)
            return true;
        const glm::vec3 dmin = glm::abs(a.min - b.min);
        const glm::vec3 dmax = glm::abs(a.max - b.max);
        constexpr float kEpsilon = 1e-5f;
        return dmin.x <= kEpsilon && dmin.y <= kEpsilon && dmin.z <= kEpsilon &&
               dmax.x <= kEpsilon && dmax.y <= kEpsilon && dmax.z <= kEpsilon;
    };

    for (auto it = dirtySpatialEntities.begin(); it != dirtySpatialEntities.end();)
    {
        const entt::entity entity = *it;
        if (!registry.valid(entity))
        {
            spatialIndex.remove(entity);
            indexedBounds.erase(entity);
            it = dirtySpatialEntities.erase(it);
            continue;
        }

        const MeshComponent* mesh = registry.try_get<MeshComponent>(entity);
        const RenderTagComponent* tag = registry.try_get<RenderTagComponent>(entity);
        if (!mesh || !mesh->model || (tag && (tag->isSkybox || tag->isSkyGeometry)))
        {
            spatialIndex.remove(entity);
            indexedBounds.erase(entity);
            it = dirtySpatialEntities.erase(it);
            continue;
        }

        BoundsComponent& bounds = registry.get_or_emplace<BoundsComponent>(entity);
        if (!bounds.getLocal().valid)
        {
            AABB localBounds = bounds.getLocal();
            localBounds.min = mesh->model->getBoundsMin();
            localBounds.max = mesh->model->getBoundsMax();
            localBounds.valid = true;
            bounds.setLocal(localBounds);
        }

        const WorldTransformComponent& world =
            registry.get_or_emplace<WorldTransformComponent>(entity);
        if (!world.valid)
        {
            // The entity was inserted between updateWorldTransforms() and this
            // pass. Keep it queued; the next update will make the world matrix.
            markTransformDirty(entity);
            ++it;
            continue;
        }

        WorldBoundsComponent& worldBounds =
            registry.get_or_emplace<WorldBoundsComponent>(entity);
        worldBounds.world = transformAABB(bounds.getLocal(), world.matrix);
        worldBounds.dirty = false;
        bounds.clearDirty();
        ++lastSpatialIndexUpdates;

        auto indexed = indexedBounds.find(entity);
        if (indexed == indexedBounds.end() ||
            !sameBounds(indexed->second, worldBounds.world))
        {
            spatialIndex.insert(entity, worldBounds.world);
            indexedBounds[entity] = worldBounds.world;
        }
        it = dirtySpatialEntities.erase(it);
    }
}

void Scene::updateVisibility(const glm::mat4& viewProjection)
{
    visibleEntities.clear();

    const Frustum frustum = extractFrustum(viewProjection);

    // F2 收尾：直接线性扫描 renderable，不再走 spatialIndex.query(broadBounds)。
    //
    // 旧路径的问题：宽包围盒在小 cell 上经常超过 4096 个 cell，于是退化成
    // collectAll() —— 按 cell 把同一实体重复展开（半径 24 时 2401 个 chunk
    // 展开成约 1.5 万条），再 sortUnique() 排序去重。这两步在半径 24 时占了
    // Scene::update() 的大头，而且每帧还要算一次 viewProjection 的逆。
    // 线性扫描是 O(n)、无重复、无排序，剔除判据（6 个平面 vs 世界 AABB）不变。
    for (auto [entity, mesh] : registry.view<MeshComponent>().each())
    {
        (void)mesh;
        const auto* tag = registry.try_get<RenderTagComponent>(entity);
        if (tag != nullptr && (tag->isSkybox || tag->isSkyGeometry))
        {
            // 天空盒跟相机走，永远要画。
            visibleEntities.push_back(entity);
            continue;
        }

        const auto* worldBounds = registry.try_get<WorldBoundsComponent>(entity);
        if (worldBounds == nullptr)
            continue;

        if (intersectsAABB(frustum, worldBounds->world))
            visibleEntities.push_back(entity);
    }
}

void Scene::cleanup()
{
    cancelPendingTerrainGenerations();

    // 与 clearEntities() 同理：作业仍持有 PendingVoxelChunk 的裸指针，
    // 这里只标记取消，由 JobSystem 在销毁时等待作业结束，避免 UAF。
    for (const std::shared_ptr<PendingVoxelChunk>& pending : pendingVoxelBuilds)
    {
        pending->cancelled = true;
        pending->entity = entt::null;
    }
    terrainComputeGenerator.reset();
    terrainGpuMeshBuilder.reset();
    terrainMaterial.reset();
    materialSystem.cleanup();
    registry.clear();
    spatialIndex.clear();
    indexedBounds.clear();
    retiredModels.clear();
    visibleEntities.clear();
    cameraEntity = entt::null;
}

void Scene::refreshTransformsAndVisibility()
{
    updateWorldTransforms();
    refreshSpatialIndex();
    updateVisibility(camera.getProjection() * camera.getView());
}

std::shared_ptr<Texture> Scene::loadMaterialTexture(const std::string& filepath, bool srgb)
{
    if (device == nullptr || commandPool == VK_NULL_HANDLE || filepath.empty())
        return nullptr;
    return materialSystem.loadTexture(filepath, *device, commandPool, srgb);
}
