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

// ---------------------------------------------------------------------------
// 场景描述：导出 / 重建（编辑器与序列化共用）
// ---------------------------------------------------------------------------
scene::SceneDescription Scene::captureDescription() const
{
    return captureDescription(entt::null);
}

scene::SceneDescription Scene::captureDescription(entt::entity root) const
{
    scene::SceneDescription description;
    description.version = 1;

    if (root != entt::null && !registry.valid(root))
        return description;

    // Streamed chunk entities are runtime derivatives of the manager; only the
    // manager template is serialized so load can reconstruct the active set.
    std::vector<entt::entity> serializableEntities;
    if (root == entt::null)
    {
        for (entt::entity entity : registry.view<TransformComponent>())
        {
            // 体素 chunk 与地形 chunk 一样是运行期派生物，由世界管理器重建，
            // 不能当普通实体写进场景（否则载入后会多出一堆空实体）。
            if (!registry.any_of<TerrainChunkComponent>(entity) &&
                !registry.any_of<VoxelChunkComponent>(entity))
                serializableEntities.push_back(entity);
        }
    }
    else
    {
        // 预制体只导出选中实体及其后代。DFS 保证父一定排在子之前，
        // 这样 parentIndex 可以继续用“已导出数组下标”表达。
        std::unordered_set<entt::entity> visited;
        std::function<void(entt::entity)> collect = [&](entt::entity entity)
        {
            if (entity == entt::null || !registry.valid(entity) || !visited.insert(entity).second)
                return;
            if (!registry.any_of<TerrainChunkComponent>(entity) &&
                !registry.any_of<VoxelChunkComponent>(entity))
                serializableEntities.push_back(entity);
            if (const auto* hierarchy = registry.try_get<HierarchyComponent>(entity))
                for (entt::entity child : hierarchy->children)
                    collect(child);
        };
        collect(root);
    }

    // 建立 "实体 -> 下标" 映射。父子关系用下标表示，因为实体 ID 跨进程不稳定。
    std::unordered_map<uint32_t, int> idToIndex;
    int nextIndex = 0;
    for (entt::entity entity : serializableEntities)
        idToIndex[static_cast<uint32_t>(entity)] = nextIndex++;

    description.entities.reserve(idToIndex.size());

    for (entt::entity entity : serializableEntities)
    {
        scene::EntityDescription e;
        e.name = registry.try_get<NameComponent>(entity)
            ? registry.get<NameComponent>(entity).name
            : std::string("Entity");

        const TransformComponent& transform = registry.get<TransformComponent>(entity);
        e.translation = transform.getTranslation();
        e.rotation = transform.getEuler();
        e.scale = transform.getScale();

        if (const auto* hierarchy = registry.try_get<HierarchyComponent>(entity))
        {
            if (hierarchy->parent != entt::null)
            {
                const auto it = idToIndex.find(static_cast<uint32_t>(hierarchy->parent));
                if (it != idToIndex.end())
                    e.parentIndex = it->second;
            }
        }

        if (const auto* mesh = registry.try_get<MeshComponent>(entity))
        {
            if (mesh->model)
                e.meshPath = mesh->model->getSourcePath();
        }

        if (const auto* tag = registry.try_get<RenderTagComponent>(entity))
        {
            e.isSkybox = tag->isSkybox;
            e.isGrid = tag->isGrid;
            e.isSkyGeometry = tag->isSkyGeometry;
            e.isTerrain = tag->isTerrain;
        }

        if (const auto* streaming = registry.try_get<TerrainStreamingComponent>(entity))
        {
            e.isTerrainWorld = true;
            e.terrainWorldConfig = streaming->chunkConfig;
            e.terrainLoadRadius = streaming->loadRadius;
            e.terrainUnloadPadding = streaming->unloadPadding;
            e.terrainMaxLoadsPerFrame = streaming->maxLoadsPerFrame;
        }
        else if (const auto* terrainComp = registry.try_get<TerrainComponent>(entity))
        {
            e.isTerrain = true;
            e.terrainConfig = terrainComp->config;
            // B4：std::map 本身有序，直接展开成升序的 indices/heights。
            if (!terrainComp->sculptEdits.empty())
            {
                e.terrainSculpt.indices.reserve(terrainComp->sculptEdits.size());
                e.terrainSculpt.heights.reserve(terrainComp->sculptEdits.size());
                for (const auto& [index, height] : terrainComp->sculptEdits)
                {
                    e.terrainSculpt.indices.push_back(index);
                    e.terrainSculpt.heights.push_back(height);
                }
            }
            // TD#10：绘材质权重跟高度差分一起进存档，否则重载后材质被抹平。
            if (!terrainComp->paintEdits.empty())
            {
                e.terrainPaint.indices.reserve(terrainComp->paintEdits.size());
                e.terrainPaint.paint.reserve(terrainComp->paintEdits.size());
                for (const auto& [index, weight] : terrainComp->paintEdits)
                {
                    e.terrainPaint.indices.push_back(index);
                    e.terrainPaint.paint.push_back(weight);
                }
            }
        }
        if (const auto* character = registry.try_get<CharacterControllerComponent>(entity))
        {
            e.isCharacter = true;
            e.characterRadius = character->radius;
            e.characterHeight = character->height;
            e.characterMoveSpeed = character->moveSpeed;
            e.characterJumpSpeed = character->jumpSpeed;
            e.characterGravity = character->gravity;
            e.characterMaxSlopeAngle = character->maxSlopeAngle;
            e.characterStepHeight = character->stepHeight;
            e.characterGroundSnapDistance = character->groundSnapDistance;
        }

        // CameraComponent 是空 tag 组件，用 any_of 判断存在性。
        e.isCamera = registry.any_of<CameraComponent>(entity);

        if (const auto* materialComp = registry.try_get<MaterialComponent>(entity))
        {
            if (materialComp->material)
            {
                const Material& m = *materialComp->material;
                e.material.present = true;
                e.material.name = m.name;
                e.material.baseColorFactor = m.baseColorFactor;
                e.material.metallicFactor = m.metallicFactor;
                e.material.roughnessFactor = m.roughnessFactor;
                e.material.alphaCutoff = m.alphaCutoff;
                e.material.alphaMode = static_cast<int>(m.alphaMode);
                if (m.albedoMap)            e.material.albedoMap = m.albedoMap->getPath();
                if (m.normalMap)            e.material.normalMap = m.normalMap->getPath();
                if (m.metallicRoughnessMap) e.material.metallicRoughnessMap = m.metallicRoughnessMap->getPath();
            }
        }

        // 元数据注册过的扩展组件（Spin / Orbit / 以后新增的效果）。
        // 顺序由 ComponentRegistry 的注册顺序决定，序列化与撤销都按 type 匹配。
        e.components = captureComponentRecords(entity);

        // 注意：这里用 push_back，顺序必须与我上面 enum 的顺序一致。
        // 因为 idToIndex 也是按同一个 view 顺序建的，所以两边一致。
        description.entities.push_back(std::move(e));
    }

    // 场景级功能也属于场景文档：保存时总是写 sceneComponents（即使为空）。
    // 空数组是“用户把功能全删了”的明确状态，和旧文件“没有这个字段”不同。
    if (root == entt::null)
    {
        description.sceneComponents = captureSceneComponents();
        description.sceneComponentsAuthored = true;
    }

    // F3：体素世界按 seed + 差分存盘。差分用"按同一 seed 重新生成一份"对比得到，
    // 不用维护第二套 dirty 记录，也不会漏掉任何改动路径（挖、放、撤销、脚本）。
    // 预制体是子树，不能携带世界级差分，否则实例化会把整个体素世界重播一遍。
    if (root == entt::null)
    {
        for (entt::entity worldEntity : registry.view<VoxelWorldComponent>())
        {
            const VoxelWorldComponent& world = registry.get<VoxelWorldComponent>(worldEntity);
            scene::VoxelWorldDescription worldDesc;
            worldDesc.seed = world.seed;
            worldDesc.radiusChunks = world.radiusChunks;
            worldDesc.baseY = world.baseY;

            for (auto [chunkEntity, chunkComp] : registry.view<VoxelChunkComponent>().each())
            {
                (void)chunkEntity;
                if (chunkComp.world != worldEntity || !chunkComp.chunk)
                    continue;

                voxel::Chunk reference;
                reference.generate(world.seed, chunkComp.chunkX, chunkComp.chunkZ, world.baseY);

                scene::VoxelChunkDescription chunkDesc;
                chunkDesc.chunkX = chunkComp.chunkX;
                chunkDesc.chunkZ = chunkComp.chunkZ;
                for (int32_t y = 0; y < voxel::Chunk::kSize; ++y)
                    for (int32_t z = 0; z < voxel::Chunk::kSize; ++z)
                        for (int32_t x = 0; x < voxel::Chunk::kSize; ++x)
                        {
                            const uint8_t current = chunkComp.chunk->get(x, y, z);
                            if (current != reference.get(x, y, z))
                                chunkDesc.edits.push_back(scene::VoxelBlockEdit{ x, y, z, current });
                        }

                if (!chunkDesc.edits.empty())
                    worldDesc.chunks.push_back(std::move(chunkDesc));
            }

            description.voxelWorlds.push_back(std::move(worldDesc));
        }
    }

    return description;
}

bool Scene::applyMeshAndMaterialFromDescription(const scene::EntityDescription& e,
                                                      entt::entity entity,
                                                      std::string& errorMessage)
{
    if (entity == entt::null || !registry.valid(entity))
    {
        errorMessage = "invalid entity while applying prefab mesh";
        return false;
    }

    // 地形网格由 buildFromDescription 自己生成（需要 heightfield / GPU 构建器），
    // 这里不能重复加载，也不能给地形分配普通材质槽位。
    if (e.isTerrain)
        return true;

    if (!e.meshPath.empty())
    {
        std::shared_ptr<Model> model;
        try
        {
            model = Model::createModelFromFile(*device, commandPool, e.meshPath);
        }
        catch (const std::exception& ex)
        {
            errorMessage = std::string("failed to load mesh '") + e.meshPath + "': " + ex.what();
            return false;
        }
        if (!model)
        {
            errorMessage = "mesh loader returned null for '" + e.meshPath + "'";
            return false;
        }

        registry.emplace_or_replace<MeshComponent>(entity, MeshComponent{ model });
        RenderTagComponent tag;
        tag.isSkybox = e.isSkybox;
        tag.isGrid = e.isGrid;
        tag.isSkyGeometry = e.isSkyGeometry;
        registry.emplace_or_replace<RenderTagComponent>(entity, tag);
        setModelBounds(registry, entity, model, &dirtySpatialEntities);
    }
    else if (e.isSkybox || e.isGrid)
    {
        // 天空盒/网格辅助实体只有 tag，没有 MeshComponent。
        RenderTagComponent tag;
        tag.isSkybox = e.isSkybox;
        tag.isGrid = e.isGrid;
        tag.isSkyGeometry = e.isSkyGeometry;
        registry.emplace_or_replace<RenderTagComponent>(entity, tag);
    }

    if (registry.try_get<MeshComponent>(entity))
    {
        MaterialComponent& materialComp = registry.get_or_emplace<MaterialComponent>(entity);
        materialComp.material = materialSystem.getOrCreateMaterial(
            e.material.present ? e.material.name : std::string("scene_default"));
        if (!materialComp.material)
        {
            errorMessage = "material system returned null for '" + e.material.name + "'";
            return false;
        }

        materialComp.material->baseColorFactor = e.material.baseColorFactor;
        materialComp.material->metallicFactor = e.material.metallicFactor;
        materialComp.material->roughnessFactor = e.material.roughnessFactor;
        materialComp.material->alphaCutoff = e.material.alphaCutoff;
        materialComp.material->alphaMode = static_cast<AlphaMode>(e.material.alphaMode);

        auto loadIfAny = [&](const std::string& path, bool srgb) -> std::shared_ptr<Texture>
        {
            if (path.empty())
                return nullptr;
            return materialSystem.loadTexture(path, *device, commandPool, srgb);
        };
        if (!e.material.albedoMap.empty())
            materialComp.material->albedoMap = loadIfAny(e.material.albedoMap, true);
        if (!e.material.normalMap.empty())
            materialComp.material->normalMap = loadIfAny(e.material.normalMap, false);
            // shaderFlags bit1 = 有法线贴图：mrt.frag 只有在置位时才做切线空间变换，
            // 没贴图的材质继续走几何法线（flatNormal 纹理解出来就是 (0,0,1)）。
            if (materialComp.material->normalMap)
                materialComp.material->shaderFlags += 2.0f;
        if (!e.material.metallicRoughnessMap.empty())
            materialComp.material->metallicRoughnessMap = loadIfAny(e.material.metallicRoughnessMap, false);

        // 槽位是运行期分发的，序列化不存；每次实例化都要重新分配。
        materialComp.materialSetIndex = descriptorManager->allocateMaterialSet(*materialComp.material);
    }

    return true;
}

entt::entity Scene::instantiatePrefab(const scene::SceneDescription& description,
                                      entt::entity parent,
                                      std::vector<entt::entity>& createdEntities,
                                      std::string& errorMessage)
{
    createdEntities.clear();
    errorMessage.clear();

    if (!device || !descriptorManager)
    {
        errorMessage = "scene is not initialized";
        return entt::null;
    }
    if (description.entities.empty())
    {
        errorMessage = "prefab has no entities";
        return entt::null;
    }
    if (!description.voxelWorlds.empty())
    {
        errorMessage = "prefabs cannot contain voxel world descriptions";
        return entt::null;
    }
    if (parent != entt::null && !registry.valid(parent))
    {
        errorMessage = "prefab parent entity is invalid";
        return entt::null;
    }

    const size_t count = description.entities.size();
    int rootIndex = -1;
    std::vector<int> parentIndices(count, -1);

    for (size_t i = 0; i < count; ++i)
    {
        const scene::EntityDescription& e = description.entities[i];
        if (e.isCamera || e.isTerrain || e.isTerrainWorld || e.isSkybox || e.isGrid)
        {
            errorMessage = "prefab contains a runtime-only entity";
            return entt::null;
        }

        const int parentIndex = e.parentIndex;
        if (parentIndex < -1 || parentIndex >= static_cast<int>(count))
        {
            errorMessage = "prefab has an out-of-range parent index";
            return entt::null;
        }
        if (parentIndex == static_cast<int>(i))
        {
            errorMessage = "prefab entity cannot parent itself";
            return entt::null;
        }
        if (parentIndex < 0)
        {
            if (rootIndex >= 0)
            {
                errorMessage = "prefab must have exactly one root entity";
                return entt::null;
            }
            rootIndex = static_cast<int>(i);
        }
        parentIndices[i] = parentIndex;
    }

    if (rootIndex < 0)
    {
        errorMessage = "prefab has no root entity";
        return entt::null;
    }

    // 防止手改 JSON 造成的环（A→B→A）。每个实体最多走 count 步。
    for (size_t i = 0; i < count; ++i)
    {
        int cursor = parentIndices[i];
        size_t steps = 0;
        while (cursor >= 0)
        {
            if (++steps > count)
            {
                errorMessage = "prefab hierarchy contains a cycle";
                return entt::null;
            }
            cursor = parentIndices[static_cast<size_t>(cursor)];
        }
    }

    const entt::entity nullEntity = entt::null;
    std::vector<entt::entity> created(count, nullEntity);

    auto cleanup = [&]()
    {
        // 逆序销毁：子节点先走，destroyEntity 不会递归整棵子树。
        for (auto it = createdEntities.rbegin(); it != createdEntities.rend(); ++it)
        {
            if (registry.valid(*it))
                destroyEntity(*it);
        }
        createdEntities.clear();
    };

    try
    {
        for (size_t i = 0; i < count; ++i)
        {
            const scene::EntityDescription& e = description.entities[i];
            const entt::entity entity = registry.create();
            created[i] = entity;
            createdEntities.push_back(entity);

            TransformComponent transform;
            transform.setTranslation(e.translation);
            transform.setEuler(e.rotation);
            transform.setScale(e.scale);
            registry.emplace<TransformComponent>(entity, transform);
            registry.emplace<HierarchyComponent>(entity);
            registry.emplace<NameComponent>(entity, NameComponent{ e.name });

            if (e.isCharacter)
            {
                CharacterControllerComponent character;
                character.radius = e.characterRadius;
                character.height = e.characterHeight;
                character.moveSpeed = e.characterMoveSpeed;
                character.jumpSpeed = e.characterJumpSpeed;
                character.gravity = e.characterGravity;
                character.maxSlopeAngle = e.characterMaxSlopeAngle;
                character.stepHeight = e.characterStepHeight;
                character.groundSnapDistance = e.characterGroundSnapDistance;
                registry.emplace<CharacterControllerComponent>(entity, character);
            }

            // 角色与网格可以同时存在：这里不再用 else if，修掉了旧载入路径里
            // “角色带 meshPath 时网格被吞掉”的问题。
            if (!applyMeshAndMaterialFromDescription(e, entity, errorMessage))
            {
                cleanup();
                return entt::null;
            }
        }

        for (entt::entity entity : created)
            attachDirtyTracking(entity);

        for (size_t i = 0; i < count; ++i)
        {
            const scene::EntityDescription& e = description.entities[i];
            for (const scene::ComponentRecord& record : e.components)
            {
                if (!applyComponentRecord(created[i], record))
                {
                    errorMessage = "failed to apply component '" + record.type + "'";
                    cleanup();
                    return entt::null;
                }
            }
        }

        for (size_t i = 0; i < count; ++i)
        {
            if (parentIndices[i] >= 0)
                setParent(created[i], created[static_cast<size_t>(parentIndices[i])]);
        }

        const entt::entity root = created[static_cast<size_t>(rootIndex)];
        if (parent != entt::null)
            setParent(root, parent);

        markAllTransformsDirty();
        updateWorldTransforms();
        markAllSpatialDirty();
        refreshSpatialIndex();
        updateVisibility(camera.getProjection() * camera.getView());
        return root;
    }
    catch (const std::exception& ex)
    {
        errorMessage = std::string("prefab instantiation failed: ") + ex.what();
        cleanup();
        return entt::null;
    }
}

void Scene::clearEntities()
{
    discardPendingTerrainCallbacks();

    // F3-g：正在构建的体素 job 不能在这里直接 clear —— 作业 lambda 持有
    // PendingVoxelChunk* 的裸指针，提前销毁 vector 会 UAF。先打取消标记、
    // 摘掉实体 id，让作业自然结束；processVoxelChunkBuilds() 回收时跳过应用。
    for (const std::shared_ptr<PendingVoxelChunk>& pending : pendingVoxelBuilds)
    {
        pending->cancelled = true;
        pending->entity = entt::null;
    }

    terrainStreamingEntity = entt::null;
    streamingTerrainChunks.clear();
    pendingStreamingTerrainChunks.clear();

    // 先归还材质槽位（延迟回收，不阻塞设备），再销毁实体。
    // 不归还的话，反复"新建场景"会慢慢吃满 256 个 bindless 槽位。
    for (entt::entity entity : registry.view<MaterialComponent>())
    {
        auto& materialComp = registry.get<MaterialComponent>(entity);
        if (materialComp.materialSetIndex != kInvalidMaterialSlot)
        {
            descriptorManager->releaseMaterialSet(materialComp.materialSetIndex);
            materialComp.materialSetIndex = kInvalidMaterialSlot;
        }
    }

    const entt::entity keepCamera = cameraEntity;

    std::vector<entt::entity> all;
    for (entt::entity entity : registry.view<TransformComponent>())
        all.push_back(entity);

    for (entt::entity entity : all)
    {
        if (entity == keepCamera)
            continue;
        // B-06: single production destroy path. destroyEntity retires the
        // mesh, removes spatial/index bookkeeping, and clears streaming maps.
        destroyEntity(entity);
    }

    // 相机实体本身也可能带有子节点，重新挂成根
    if (registry.valid(keepCamera))
    {
        auto& hierarchy = registry.get_or_emplace<HierarchyComponent>(keepCamera);
        hierarchy.parent = entt::null;
        hierarchy.children.clear();
    }

    spatialIndex.clear();
    indexedBounds.clear();
    dirtyTransformEntities.clear();
    dirtySpatialEntities.clear();
    visibleEntities.clear();
    updateWorldTransforms();
    refreshSpatialIndex();
}

bool Scene::buildFromDescription(const scene::SceneDescription& description, std::string& errorMessage)
{
    if (!device || !descriptorManager)
    {
        errorMessage = "scene is not initialized";
        return false;
    }

    clearEntities();

    // 注意：不要写成 vector<entt::entity>(n, entt::null)。
    // MSVC 在 vector 的填充构造里会拿 allocator<entity> 去实例化 entt_traits，
    // 报 "entity_type 不是 std::allocator<Entity> 的成员"。
    // 先把 entt::null 转成具名 entt::entity，转换就发生在非模板推导上下文里。
    const entt::entity nullEntity = entt::null;
    std::vector<entt::entity> created(description.entities.size(), nullEntity);
    bool foundCamera = false;

    for (size_t i = 0; i < description.entities.size(); ++i)
    {
        const scene::EntityDescription& e = description.entities[i];

        const entt::entity entity = registry.create();
        created[i] = entity;

        TransformComponent transform;
        transform.setTranslation(e.translation);
        transform.setEuler(e.rotation);
        transform.setScale(e.scale);
        registry.emplace<TransformComponent>(entity, transform);
        registry.emplace<HierarchyComponent>(entity);
        registry.emplace<NameComponent>(entity, NameComponent{ e.name });

        if (e.isCamera && !foundCamera)
        {
            // 复用已有的相机实体，而不是新建 —— Scene 里 cameraEntity 是唯一句柄
            destroyEntity(entity);
            created[i] = cameraEntity;
            registry.get<NameComponent>(cameraEntity).name = e.name;
            TransformComponent& cameraTransform = registry.get<TransformComponent>(cameraEntity);
            cameraTransform.setPose(transform.getTranslation(), transform.getEuler(),
                                    transform.getScale(), transform.getOrientation());
            foundCamera = true;
        }

        if (e.isTerrainWorld)
        {
            const entt::entity target = created[i];
            if (terrainStreamingEntity != entt::null &&
                registry.valid(terrainStreamingEntity))
            {
                errorMessage = "scene contains more than one streaming terrain manager";
                clearEntities();
                return false;
            }
            terrain::TerrainConfig config = e.terrainWorldConfig;
            config.chunkGridX = 1u;
            config.chunkGridZ = 1u;
            config.localColorRange = false;
            std::string configError;
            if (!config.validate(configError))
            {
                errorMessage = "streaming terrain config: " + configError;
                clearEntities();
                return false;
            }
            TerrainStreamingComponent streaming;
            streaming.chunkConfig = config;
            streaming.loadRadius = std::clamp<int32_t>(
                e.terrainLoadRadius, 1, kMaxTerrainStreamingRadius);
            streaming.unloadPadding = std::max(0, e.terrainUnloadPadding);
            streaming.maxLoadsPerFrame = std::clamp<uint32_t>(
                e.terrainMaxLoadsPerFrame, 1u, kMaxTerrainStreamingLoadsPerFrame);
            registry.emplace<TerrainStreamingComponent>(target, streaming);
            terrainStreamingEntity = target;
        }
        else if (e.isTerrain)
        {
            const entt::entity target = created[i];
            std::shared_ptr<Model> terrainModel;
            std::shared_ptr<terrain::HeightField> heightField;
            uint32_t vertexCount = 0;
            uint32_t indexCount = 0;
            double generationMs = 0.0;
            bool meshGeneratedOnGpu = false;
            if (!buildTerrainModel(e.terrainConfig, terrainModel, vertexCount,
                                   indexCount, generationMs, errorMessage,
                                   &heightField, &meshGeneratedOnGpu) || !terrainModel)
            {
                // Do not leave a half-built scene behind after a terrain failure.
                clearEntities();
                return false;
            }

            registry.emplace<MeshComponent>(target, MeshComponent{ terrainModel });
            RenderTagComponent tag;
            tag.isTerrain = true;
            registry.emplace<RenderTagComponent>(target, tag);

            TerrainComponent terrainComponent;
            terrainComponent.config = e.terrainConfig;
            terrainComponent.generatedConfig = e.terrainConfig;
            terrainComponent.revision = 1;
            terrainComponent.vertexCount = vertexCount;
            terrainComponent.indexCount = indexCount;
            terrainComponent.lastGenerationMs = generationMs;
            terrainComponent.generated = true;
            terrainComponent.meshGeneratedOnGpu = meshGeneratedOnGpu;
            terrainComponent.cpuHeightField = std::move(heightField);
            // TD#10：绘材质权重和高度差分一起盖回去，存档重载与 Play 停止快照
            // 都不会再把刷过的材质丢掉。
            if (!e.terrainPaint.empty())
            {
                const auto& field = terrainComponent.cpuHeightField;
                const std::size_t cells = static_cast<std::size_t>(field->width) * field->height;
                if (e.terrainPaint.indices.size() != e.terrainPaint.paint.size())
                {
                    errorMessage = "terrainPaint: indices/weights length mismatch";
                    clearEntities();
                    return false;
                }
                field->paint.assign(cells, 0.0f);
                for (std::size_t edit = 0; edit < e.terrainPaint.indices.size(); ++edit)
                {
                    const uint32_t index = e.terrainPaint.indices[edit];
                    const float weight = e.terrainPaint.paint[edit];
                    if (index >= cells || !std::isfinite(weight) || weight < 0.0f || weight > 1.0f)
                    {
                        errorMessage = "terrainPaint: index or weight out of range";
                        clearEntities();
                        return false;
                    }
                    field->paint[index] = weight;
                    terrainComponent.paintEdits[index] = weight;
                }

            }
            terrainComponent.generationBackend =
                (terrainComponent.cpuHeightField->generatedOnGpu
                    ? (meshGeneratedOnGpu ? "GPU height + GPU mesh" : "GPU height")
                    : (meshGeneratedOnGpu ? "GPU mesh" : "CPU fallback"));
            if (!e.terrainSculpt.empty() || !e.terrainPaint.empty())
            {
                // B4：高度场先盖差分，再按盖完的高度场重建网格，否则网格和碰撞对不上。
                // TD#10：只刷过材质（没有高度差量）时也要重建，材质权重挂在高度场上。
                std::string deltaError;
                bool rebuilt = true;
                if (!e.terrainSculpt.empty())
                    rebuilt = terrain::applySculptDelta(*terrainComponent.cpuHeightField,
                                                        e.terrainSculpt, deltaError);
                if (!rebuilt ||
                    !buildTerrainModelFromHeightField(e.terrainConfig, terrainComponent.cpuHeightField,
                                                      terrainModel, vertexCount, indexCount,
                                                      generationMs, errorMessage,
                                                      &meshGeneratedOnGpu) ||
                    !terrainModel)
                {
                    clearEntities();
                    return false;
                }
                registry.emplace_or_replace<MeshComponent>(target, MeshComponent{ terrainModel });
                terrainComponent.vertexCount = vertexCount;
                terrainComponent.indexCount = indexCount;
                terrainComponent.lastGenerationMs = generationMs;
                terrainComponent.meshGeneratedOnGpu = meshGeneratedOnGpu;
                terrainComponent.generationBackend =
                    (terrainComponent.cpuHeightField->generatedOnGpu
                        ? (meshGeneratedOnGpu ? "GPU height + GPU mesh (sculpted)"
                                              : "GPU height (sculpted)")
                        : (meshGeneratedOnGpu ? "GPU mesh (sculpted)" : "CPU fallback (sculpted)"));
                for (std::size_t edit = 0; edit < e.terrainSculpt.indices.size(); ++edit)
                    terrainComponent.sculptEdits[e.terrainSculpt.indices[edit]] =
                        e.terrainSculpt.heights[edit];
            }

            registry.emplace<TerrainComponent>(target, std::move(terrainComponent));
            setModelBounds(registry, target, terrainModel, &dirtySpatialEntities);
        }
        // 角色组件与网格/材质是两条独立的路径：角色也可以带 meshPath。
        if (e.isCharacter)
        {
            CharacterControllerComponent character;
            character.radius = e.characterRadius;
            character.height = e.characterHeight;
            character.moveSpeed = e.characterMoveSpeed;
            character.jumpSpeed = e.characterJumpSpeed;
            character.gravity = e.characterGravity;
            character.maxSlopeAngle = e.characterMaxSlopeAngle;
            character.stepHeight = e.characterStepHeight;
            character.groundSnapDistance = e.characterGroundSnapDistance;
            registry.emplace<CharacterControllerComponent>(created[i], character);
        }

        // 网格 / RenderTag / Bounds / 材质统一走与预制体相同的 helper。
        if (created[i] != entt::null && registry.valid(created[i]) &&
            !applyMeshAndMaterialFromDescription(e, created[i], errorMessage))
        {
            clearEntities();
            return false;
        }
    }

    for (entt::entity entity : created)
        attachDirtyTracking(entity);

    // 通用组件：相机实体会被复用，先把本次描述之外的注册组件摘掉，保证
    // "载入后的实体 = 文件里的实体"，不会残留上一个场景的 Spin/Orbit。
    for (size_t i = 0; i < description.entities.size(); ++i)
    {
        const entt::entity entity = created[i];
        if (entity == entt::null || !registry.valid(entity))
            continue;

        const scene::EntityDescription& e = description.entities[i];
        for (const scene::ComponentDescriptor& descriptor : componentRegistry.descriptors())
        {
            // 原生组件由专用字段重建（角色/渲染标签/地形……），不参与这段
            // “文件里没有就移除”的通用清理，否则会误删复用相机上的组件。
            if (!descriptor.serialized)
                continue;

            const bool inDescription = std::any_of(
                e.components.begin(), e.components.end(),
                [&descriptor](const scene::ComponentRecord& record)
                {
                    return record.type == descriptor.type;
                });
            if (!inDescription && descriptor.has(registry, entity))
                descriptor.remove(registry, entity);
        }

        for (const scene::ComponentRecord& record : e.components)
        {
            const scene::ComponentDescriptor* descriptor =
                componentRegistry.find(record.type);
            if (descriptor != nullptr && !descriptor->serialized)
            {
                std::cerr << "[Scene] ignoring non-serialized component '" << record.type
                          << "' while loading scene\n";
                continue;
            }
            if (!applyComponentRecord(entity, record))
            {
                std::cerr << "[Scene] failed to apply component '" << record.type
                          << "' while loading scene\n";
            }
        }
    }

    // 场景级组件：文件里明确写过 sceneComponents 就按文件恢复（空数组 =
    // 全部移除）；旧文件没有该字段时从当前 EngineSettings 初始化，画面不变。
    if (description.sceneComponentsAuthored)
    {
        scene::clearSceneComponents(registry, sceneSettingsEntity);
        for (const scene::ComponentRecord& record : description.sceneComponents)
        {
            const scene::ComponentDescriptor* descriptor =
                componentRegistry.find(record.type);
            if (descriptor == nullptr || descriptor->scope != scene::ComponentScope::Scene)
            {
                std::cerr << "[Scene] ignoring non-scene component '" << record.type
                          << "' in sceneComponents\n";
                continue;
            }
            if (!applyComponentRecord(sceneSettingsEntity, record))
            {
                std::cerr << "[Scene] failed to apply scene component '" << record.type
                          << "' while loading scene\n";
            }
        }
    }
    else
    {
        resetSceneComponentsFromSettings();
    }
    syncSceneSettings();

    // 第二遍：挂父子关系（父必须先存在，所以不能和创建放在一个循环里）
    for (size_t i = 0; i < description.entities.size(); ++i)
    {
        const int parentIndex = description.entities[i].parentIndex;
        if (parentIndex < 0 || parentIndex >= static_cast<int>(created.size()))
            continue;

        // 相机实体被复用时 created[i] 指向它，同样要参与挂接
        const entt::entity child = created[i];
        const entt::entity parent = created[parentIndex];
        if (child == entt::null || parent == entt::null)
            continue;
        if (!registry.valid(child) || !registry.valid(parent))
            continue;
        if (child == parent)
            continue;

        registry.get<HierarchyComponent>(child).parent = parent;
        registry.get<HierarchyComponent>(parent).children.push_back(child);
    }

    markAllTransformsDirty();
    markAllSpatialDirty();
    refreshTransformsAndVisibility();
    updateTerrainStreaming();

    // F3：体素世界 —— 先按 seed 生成（createVoxelWorld 内部生成 + 网格化），
    // 再把差分逐块写回，每个受影响的 chunk 只重建一次网格。
    for (const scene::VoxelWorldDescription& worldDesc : description.voxelWorlds)
    {
        const entt::entity worldEntity = createVoxelWorld(
            worldDesc.seed, worldDesc.radiusChunks, worldDesc.baseY);
        waitForVoxelBuilds();
        if (worldEntity == entt::null)
        {
            errorMessage = "voxel world rebuild failed";
            clearEntities();
            return false;
        }

        for (const scene::VoxelChunkDescription& chunkDesc : worldDesc.chunks)
        {
            const entt::entity chunkEntity = findVoxelChunk(worldEntity, chunkDesc.chunkX, chunkDesc.chunkZ);
            if (chunkEntity == entt::null)
                continue;
            auto& chunkComp = registry.get<VoxelChunkComponent>(chunkEntity);
            if (!chunkComp.chunk)
                continue;
            for (const scene::VoxelBlockEdit& edit : chunkDesc.edits)
                chunkComp.chunk->set(edit.x, edit.y, edit.z, edit.block);
            rebuildVoxelChunk(chunkEntity);
        }
    }
    return true;
}

entt::entity Scene::createMeshEntity(const std::string& absolutePath, const std::string& name)
{
    if (!device || !descriptorManager)
        return entt::null;

    std::shared_ptr<Model> model;
    try
    {
        model = Model::createModelFromFile(*device, commandPool, absolutePath);
    }
    catch (const std::exception& ex)
    {
        std::cerr << "[Scene] createMeshEntity failed: " << ex.what() << "\n";
        return entt::null;
    }
    if (!model)
        return entt::null;

    const entt::entity entity = createTransformEntity(registry);
    markTransformDirty(entity);
    registry.emplace<MeshComponent>(entity, MeshComponent{ model });
    registry.emplace<RenderTagComponent>(entity);
    registry.emplace<NameComponent>(entity, NameComponent{ name });
    setModelBounds(registry, entity, model, &dirtySpatialEntities);
    attachDirtyTracking(entity);

    MaterialComponent& materialComp = registry.get_or_emplace<MaterialComponent>(entity);
    materialComp.material = materialSystem.getOrCreateMaterial(name + "_mat");

    // 实体级槽位归 MaterialComponent 所有：每个实体一个槽位，clearEntities()
    // 按实体归还。不要写 Material::descriptorSetIndex —— 那是材质对象的字段，
    // 同名的多个实体会共享同一个 Material，但各自持有独立的槽位。
    materialComp.materialSetIndex = descriptorManager->allocateMaterialSet(*materialComp.material);

    updateWorldTransforms();
    refreshSpatialIndex();
    return entity;
}

Scene::CubeFieldTemplate Scene::loadCubeFieldTemplate()
{
CubeFieldTemplate result{};
if (!device || !descriptorManager)
return result;

const std::string path = std::string(TINY_RESOURCE_DIR) + "Models/debug_cube.obj";
try
{
result.model = Model::createModelFromFile(*device, commandPool, path);
}
catch (const std::exception& ex)
{
std::cerr << "[Scene] cube field template load failed: " << ex.what() << "\n";
return result;
}
if (!result.model || result.model->getSubMeshes().empty())
{
std::cerr << "[Scene] cube field template has no submesh\n";
result.model.reset();
return result;
}

// 阵列共享一个材质槽：材质是常量（白 albedo、不切贴图），每个立方体各持一个槽位
// 既没必要，也会撞 256 个槽位的上限。
const std::shared_ptr<Material> material = materialSystem.getOrCreateMaterial("CubeField_mat");
if (!material)
return result;
result.materialSlot = descriptorManager->allocateMaterialSet(*material);
result.subMeshIndex = 0;
return result;
}
