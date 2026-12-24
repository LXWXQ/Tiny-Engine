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

// 决策 155：Scene.cpp 拆分后，原文件里的匿名名字空间助手集中在本头文件里。
//
// 这些助手是 Scene 的私有实现：外部没有任何翻译单元需要它们，所以继续放在
// 匿名名字空间里（内部链接）。代价是每个 TU 各自编译一份，只声明不调用的函数
// 不会产生代码；换来的是拆分时函数体一字未改、不需要给几十个助手逐个补 inline
// 或处理跨 TU 的名字冲突。
namespace
{
    constexpr bool kLoadSponza = true;
    constexpr int32_t kMaxTerrainStreamingRadius = Scene::kMaxStreamingRadius;
    constexpr uint32_t kMaxTerrainStreamingLoadsPerFrame = 16;

    Scene::TerrainChunkCoord terrainChunkCoord(int64_t x, int64_t z)
    {
        return Scene::TerrainChunkCoord{ x, z };
    }

    void notifyTransformDirty(void* context, entt::entity entity)
    {
        if (context)
            static_cast<Scene*>(context)->markTransformDirty(entity);
    }

    void notifySpatialDirty(void* context, entt::entity entity)
    {
        if (context)
            static_cast<Scene*>(context)->markSpatialDirty(entity);
    }

    bool buildTerrainMeshFromHeightField(const terrain::TerrainConfig& config,
                                         const terrain::HeightField& heightField,
                                         terrain::TerrainMeshData& outMesh,
                                         std::string& errorMessage,
                                         const std::atomic<bool>* cancelFlag = nullptr)
    {
        outMesh = {};
        errorMessage.clear();
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
        {
            errorMessage = "terrain generation cancelled";
            return false;
        }
        return terrain::TerrainMeshBuilder::build(
            config, heightField, outMesh, errorMessage, cancelFlag);
    }

    bool generateTerrainHeightField(const terrain::TerrainConfig& config,
                                    std::shared_ptr<terrain::HeightField>& outHeightField,
                                    double& outGenerationMs,
                                    std::string& errorMessage,
                                    const std::atomic<bool>* cancelFlag,
                                    TerrainComputeGenerator* gpuGenerator)
    {
        outHeightField.reset();
        outGenerationMs = 0.0;
        errorMessage.clear();
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
        {
            errorMessage = "terrain generation cancelled";
            return false;
        }

        const auto start = std::chrono::steady_clock::now();
        auto heightField = std::make_shared<terrain::HeightField>();
        bool generated = false;
        if (gpuGenerator && gpuGenerator->isAvailable())
        {
            generated = gpuGenerator->generate(config, *heightField, errorMessage);
            if (!generated)
            {
                static bool reportedGpuFallback = false;
                if (!reportedGpuFallback)
                {
                    reportedGpuFallback = true;
                    std::cout << "[Terrain] GPU height generation failed; falling back to CPU | "
                              << errorMessage << "\n";
                }
            }
        }
        if (!generated &&
            !heightField->build(config, errorMessage, cancelFlag))
            return false;

        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
        {
            errorMessage = "terrain generation cancelled";
            return false;
        }

        outHeightField = std::move(heightField);
        const auto end = std::chrono::steady_clock::now();
        outGenerationMs = std::chrono::duration<double, std::milli>(end - start).count();
        return true;
    }

    bool generateTerrainMeshCpu(const terrain::TerrainConfig& config,
                                terrain::TerrainMeshData& outMesh,
                                double& outGenerationMs,
                                std::string& errorMessage,
                                const std::atomic<bool>* cancelFlag,
                                std::shared_ptr<terrain::HeightField>* outHeightField,
                                TerrainComputeGenerator* gpuGenerator)
    {
        outMesh = {};
        outGenerationMs = 0.0;
        errorMessage.clear();
        if (outHeightField)
            outHeightField->reset();

        std::shared_ptr<terrain::HeightField> heightField;
        double heightMs = 0.0;
        if (!generateTerrainHeightField(config, heightField, heightMs, errorMessage,
                                        cancelFlag, gpuGenerator))
            return false;

        const auto meshStart = std::chrono::steady_clock::now();
        if (!buildTerrainMeshFromHeightField(config, *heightField, outMesh,
                                             errorMessage, cancelFlag))
            return false;
        const auto meshEnd = std::chrono::steady_clock::now();

        outGenerationMs = heightMs +
            std::chrono::duration<double, std::milli>(meshEnd - meshStart).count();
        if (outHeightField)
            *outHeightField = std::move(heightField);
        return true;
    }

    bool uploadTerrainMesh(Device& device, VkCommandPool commandPool,
                           const terrain::TerrainMeshData& terrainMesh,
                           std::shared_ptr<Model>& outModel,
                           uint32_t& outVertexCount,
                           uint32_t& outIndexCount,
                           double& outUploadMs,
                           std::string& errorMessage)
    {
        outModel.reset();
        outVertexCount = 0;
        outIndexCount = 0;
        outUploadMs = 0.0;
        errorMessage.clear();

        const auto start = std::chrono::steady_clock::now();
        try
        {
            Model::Builder builder;
            builder.vertices.reserve(terrainMesh.vertices.size());
            for (const terrain::TerrainVertex& vertex : terrainMesh.vertices)
            {
                builder.vertices.push_back(Vertex{
                    vertex.position,
                    vertex.color,
                    vertex.normal,
                    vertex.uv
                });
            }
            builder.indices = terrainMesh.indices;
            builder.subMeshes.reserve(terrainMesh.subMeshes.size());
            for (const terrain::TerrainSubMesh& chunk : terrainMesh.subMeshes)
            {
                SubMesh subMesh;
                subMesh.firstIndex = chunk.firstIndex;
                subMesh.indexCount = chunk.indexCount;
                subMesh.hasBounds = true;
                subMesh.boundsMin = chunk.boundsMin;
                subMesh.boundsMax = chunk.boundsMax;
                subMesh.isTerrainChunk = true;
                subMesh.terrainChunkX = chunk.chunkX;
                subMesh.terrainChunkZ = chunk.chunkZ;
                subMesh.terrainLod = chunk.lod;
                subMesh.terrainSurfaceIndexCount = chunk.surfaceIndexCount;
                builder.subMeshes.push_back(subMesh);
            }

            outModel = std::make_shared<Model>(device, commandPool, builder);
            outVertexCount = static_cast<uint32_t>(builder.vertices.size());
            outIndexCount = static_cast<uint32_t>(builder.indices.size());
        }
        catch (const std::exception& ex)
        {
            outModel.reset();
            errorMessage = std::string("GPU terrain upload failed: ") + ex.what();
            return false;
        }
        catch (...)
        {
            outModel.reset();
            errorMessage = "GPU terrain upload failed with unknown exception";
            return false;
        }

        const auto end = std::chrono::steady_clock::now();
        outUploadMs = std::chrono::duration<double, std::milli>(end - start).count();
        return true;
    }

    entt::entity createTransformEntity(entt::registry& registry)
    {
        const entt::entity entity = registry.create();
        registry.emplace<TransformComponent>(entity);
        registry.emplace<HierarchyComponent>(entity);
        return entity;
    }

    void setModelBounds(entt::registry& registry, entt::entity entity,
                        const std::shared_ptr<Model>& model,
                        std::unordered_set<entt::entity>* dirtySpatial)
    {
        if (!model)
            return;

        BoundsComponent& bounds = registry.get_or_emplace<BoundsComponent>(entity);
        AABB localBounds = bounds.getLocal();
        localBounds.min = model->getBoundsMin();
        localBounds.max = model->getBoundsMax();
        localBounds.valid = true;
        bounds.setLocal(localBounds);
        if (auto* worldBounds = registry.try_get<WorldBoundsComponent>(entity))
            worldBounds->dirty = true;
        if (dirtySpatial)
            dirtySpatial->insert(entity);
    }

    void updateNodeRecursive(entt::registry& registry, entt::entity entity,
                             const glm::mat4& parentWorld, bool parentChanged,
                             uint32_t& updatedCount,
                             std::unordered_set<entt::entity>* dirtyTransforms,
                             std::unordered_set<entt::entity>* dirtySpatial,
                             uint64_t tick)
    {
        TransformComponent& transform = registry.get<TransformComponent>(entity);
        WorldTransformComponent& worldTransform =
            registry.get_or_emplace<WorldTransformComponent>(entity);

        const bool needsUpdate = parentChanged || transform.isDirty() ||
            !worldTransform.valid ||
            worldTransform.sourceRevision != transform.getLocalRevision();

        glm::mat4 world = worldTransform.matrix;
        if (needsUpdate)
        {
            world = parentWorld * transform.localMatrix();
            // C1c: remember the pose we are leaving so the renderer can blend
            // it with the new one. 首次生效时没有"上一帧"可插值（否则新实体
            // 会从原点飞过来），直接把 previous 设成新矩阵。
            const bool hadPose = worldTransform.valid;
            // 决策 260（修正六·续）：同一模拟 tick 内的二次刷新（固定步之后由脚本改写局部变换，例如枪战
            // 朝向 / 敌兵走位后立即 refreshTransformsAndVisibility）不能把 previousMatrix 覆盖成"本 tick
            // 的中间位姿"——那会让渲染插值在两个朝向之间来回 slerp（移动时角色绕竖轴抖动），也会抹掉
            // 位移插值。同 tick 二次刷新时保留上一 tick 的位姿，插值从上一 tick 直接过渡到最新位姿。
            if (!hadPose)
                worldTransform.previousMatrix = world;
            else if (worldTransform.changedTick != tick)
                worldTransform.previousMatrix = worldTransform.matrix;
            worldTransform.changedTick = tick;
            worldTransform.matrix = world;
            worldTransform.normalMatrix = glm::transpose(glm::inverse(glm::mat3(world)));
            worldTransform.worldPosition = glm::vec3(world * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
            worldTransform.sourceRevision = transform.getLocalRevision();
            worldTransform.valid = true;
            transform.clearDirty();

            if (auto* worldBounds = registry.try_get<WorldBoundsComponent>(entity))
                worldBounds->dirty = true;
            if (dirtySpatial &&
                (registry.any_of<BoundsComponent>(entity) ||
                 registry.any_of<MeshComponent>(entity)))
                dirtySpatial->insert(entity);
            if (dirtyTransforms)
                dirtyTransforms->erase(entity);
            ++updatedCount;
        }

        if (const auto* hierarchy = registry.try_get<HierarchyComponent>(entity))
        {
            for (entt::entity child : hierarchy->children)
            {
                if (registry.valid(child))
                {
                    updateNodeRecursive(registry, child, world, needsUpdate,
                                        updatedCount, dirtyTransforms, dirtySpatial,
                                        tick);
                }
            }
        }
    }

    uint32_t updateAllWorldTransforms(
        entt::registry& registry,
        std::unordered_set<entt::entity>* dirtyTransforms = nullptr,
        std::unordered_set<entt::entity>* dirtySpatial = nullptr,
        uint64_t tick = 0)
    {
        uint32_t updatedCount = 0;

        if (dirtyTransforms)
        {
            if (dirtyTransforms->empty())
                return 0;

            std::unordered_set<entt::entity> roots;
            for (entt::entity entity : *dirtyTransforms)
            {
                if (!registry.valid(entity) ||
                    !registry.any_of<TransformComponent>(entity))
                    continue;

                entt::entity root = entity;
                const auto* hierarchy = registry.try_get<HierarchyComponent>(entity);
                entt::entity parent = hierarchy ? hierarchy->parent : entt::null;
                while (parent != entt::null && registry.valid(parent) &&
                       registry.any_of<TransformComponent>(parent))
                {
                    const auto* parentWorld =
                        registry.try_get<WorldTransformComponent>(parent);
                    if (dirtyTransforms->find(parent) != dirtyTransforms->end() ||
                        parentWorld == nullptr || !parentWorld->valid)
                    {
                        root = parent;
                    }
                    const auto* parentHierarchy =
                        registry.try_get<HierarchyComponent>(parent);
                    parent = parentHierarchy ? parentHierarchy->parent : entt::null;
                }
                roots.insert(root);
            }

            for (entt::entity root : roots)
            {
                glm::mat4 parentWorld{ 1.0f };
                const auto* hierarchy = registry.try_get<HierarchyComponent>(root);
                if (hierarchy && hierarchy->parent != entt::null &&
                    registry.valid(hierarchy->parent))
                {
                    const auto* parentWorldComp =
                        registry.try_get<WorldTransformComponent>(hierarchy->parent);
                    if (parentWorldComp && parentWorldComp->valid)
                        parentWorld = parentWorldComp->matrix;
                }
                updateNodeRecursive(registry, root, parentWorld, false,
                                    updatedCount, dirtyTransforms, dirtySpatial,
                                    tick);
            }

            for (auto it = dirtyTransforms->begin(); it != dirtyTransforms->end();)
            {
                if (!registry.valid(*it) ||
                    !registry.any_of<TransformComponent>(*it))
                    it = dirtyTransforms->erase(it);
                else
                    ++it;
            }
            return updatedCount;
        }

        for (entt::entity entity : registry.view<TransformComponent>())
        {
            const auto* hierarchy = registry.try_get<HierarchyComponent>(entity);
            const bool isRoot = !hierarchy || hierarchy->parent == entt::null ||
                                !registry.valid(hierarchy->parent);
            if (isRoot)
            {
                updateNodeRecursive(registry, entity, glm::mat4{ 1.0f }, false,
                                    updatedCount, nullptr, nullptr, tick);
            }
        }
        return updatedCount;
    }

    struct Plane
    {
        glm::vec3 normal{ 0.0f };
        float distance = 0.0f;
    };

    struct Frustum
    {
        Plane planes[6];
    };

    Plane makePlane(const glm::vec4& equation)
    {
        Plane plane;
        plane.normal = glm::vec3(equation);
        plane.distance = equation.w;
        const float length = glm::length(plane.normal);
        if (length > 0.00001f)
        {
            plane.normal /= length;
            plane.distance /= length;
        }
        return plane;
    }

    Frustum extractFrustum(const glm::mat4& viewProjection)
    {
        const glm::vec4 row0(viewProjection[0][0], viewProjection[1][0], viewProjection[2][0], viewProjection[3][0]);
        const glm::vec4 row1(viewProjection[0][1], viewProjection[1][1], viewProjection[2][1], viewProjection[3][1]);
        const glm::vec4 row2(viewProjection[0][2], viewProjection[1][2], viewProjection[2][2], viewProjection[3][2]);
        const glm::vec4 row3(viewProjection[0][3], viewProjection[1][3], viewProjection[2][3], viewProjection[3][3]);

        Frustum frustum;
        // Vulkan clip space: -w <= x,y <= w and 0 <= z <= w.
        frustum.planes[0] = makePlane(row3 + row0); // left
        frustum.planes[1] = makePlane(row3 - row0); // right
        frustum.planes[2] = makePlane(row3 + row1); // bottom
        frustum.planes[3] = makePlane(row3 - row1); // top
        frustum.planes[4] = makePlane(row2);        // near
        frustum.planes[5] = makePlane(row3 - row2); // far
        return frustum;
    }

    bool intersectsAABB(const Frustum& frustum, const AABB& bounds)
    {
        if (!bounds.valid)
            return false;

        for (const Plane& plane : frustum.planes)
        {
            const glm::vec3 positive{
                plane.normal.x >= 0.0f ? bounds.max.x : bounds.min.x,
                plane.normal.y >= 0.0f ? bounds.max.y : bounds.min.y,
                plane.normal.z >= 0.0f ? bounds.max.z : bounds.min.z,
            };

            if (glm::dot(plane.normal, positive) + plane.distance < 0.0f)
                return false;
        }
        return true;
    }

    AABB frustumBroadBounds(const glm::mat4& viewProjection)
    {
        const glm::mat4 inverse = glm::inverse(viewProjection);
        AABB bounds;
        bounds.valid = true;

        bool first = true;
        for (int z = 0; z <= 1; ++z)
        {
            for (int y = -1; y <= 1; y += 2)
            {
                for (int x = -1; x <= 1; x += 2)
                {
                    glm::vec4 p = inverse * glm::vec4(static_cast<float>(x), static_cast<float>(y),
                                                      static_cast<float>(z), 1.0f);
                    p /= p.w;
                    const glm::vec3 world(p);
                    if (first)
                    {
                        bounds.min = bounds.max = world;
                        first = false;
                    }
                    else
                    {
                        bounds.min = glm::min(bounds.min, world);
                        bounds.max = glm::max(bounds.max, world);
                    }
                }
            }
        }
        return bounds;
    }

    bool isDescendant(entt::registry& registry, entt::entity candidate, entt::entity ancestor)
    {
        entt::entity current = candidate;
        while (current != entt::null && registry.valid(current))
        {
            if (current == ancestor)
                return true;
            const auto* hierarchy = registry.try_get<HierarchyComponent>(current);
            current = hierarchy ? hierarchy->parent : entt::null;
        }
        return false;
    }

void updateCharacterAnimation(entt::registry& registry, entt::entity entity,
                              const CharacterControllerComponent& controller,
                              float horizontalSpeed, bool justLanded, float dt)
{
    auto* animation = registry.try_get<CharacterAnimationComponent>(entity);
    if (!animation || !animation->model)
        return;

    if (justLanded)
        animation->landTimer = 0.45f;
    if (animation->landTimer > 0.0f)
        animation->landTimer = std::max(0.0f, animation->landTimer - dt);

    Model& model = *animation->model;
    std::string clipName;
    bool clipLoops = true;
    if (animation->landTimer > 0.0f && model.findAnimation(animation->jumpLandClip) >= 0)
    {
        clipName = animation->jumpLandClip;
        clipLoops = false;
    }
    else if (!controller.grounded)
    {
        if (controller.verticalVelocity > 0.2f)
        {
            clipName = animation->jumpClip;
            clipLoops = false;
        }
        else
        {
            clipName = animation->jumpIdleClip;
        }
    }
    else if (horizontalSpeed > animation->runSpeedThreshold)
    {
        clipName = animation->runClip;
    }
    else if (horizontalSpeed > 0.2f)
    {
        clipName = animation->walkClip;
    }
    else
    {
        clipName = animation->idleClip;
    }

    int clip = model.findAnimation(clipName);
    if (clip < 0 && clipName != animation->idleClip)
    {
        // 决策 260（修正十四）：模型缺少跳跃 / 落地 clip（Soldier.glb 只有 Idle / Run / TPose / Walk）时
        // 回退到移动 / 待机 clip 继续播放——原来直接 return，角色腾空那一瞬间姿态就「定格」在起跳前的跑姿上，
        // 落地后才接着动。腾空 / 落地的腿骨造型由 Combat::applyPlayerAirPose 程序化补。
        if (!controller.grounded)
            clipName = horizontalSpeed > animation->runSpeedThreshold ? animation->runClip
                     : (horizontalSpeed > 0.2f ? animation->walkClip : animation->idleClip);
        else
            clipName = horizontalSpeed > 0.2f ? animation->walkClip : animation->idleClip;
        clipLoops = true;
        clip = model.findAnimation(clipName);
    }
    if (clip < 0)
        return;

    if (clip != animation->currentClip)
    {
        animation->currentClip = clip;
        animation->currentClipName = clipName;
        animation->time = 0.0f;
    }
    animation->loop = clipLoops;

    const float duration = model.getAnimationDuration(clip);
    animation->time += dt * animation->playbackSpeed;
    if (duration > 0.0f)
    {
        if (clipLoops)
            animation->time = std::fmod(animation->time, duration);
        else
            animation->time = std::min(animation->time, duration);
    }
    else
    {
        animation->time = 0.0f;
    }

    model.applyAnimation(clip, animation->time);
}

class SceneCollisionWorldAdapter final : public scene::CollisionWorld
{
public:
    explicit SceneCollisionWorldAdapter(const Scene& scene) : scene_(scene) {}

    std::size_t collectBoxes(const glm::vec3& center, const glm::vec3& halfExtents,
                             scene::CollisionBox* out, std::size_t capacity) const override
    {
        return scene_.collectCollisionBoxes(center, halfExtents, out, capacity);
    }

    bool sampleGround(float x, float z, float& outHeight, glm::vec3& outNormal) const override
    {
        return scene_.sampleGroundForCharacter(x, z, outHeight, outNormal);
    }

private:
    const Scene& scene_;
};

bool raycastHeightField(const terrain::HeightField& field,
                               const glm::mat4& worldMatrix,
                               const glm::vec3& rayOrigin,
                               const glm::vec3& direction,
                               float maxDistance,
                               glm::vec3& outHitPoint, float& outDistance)
{
    if (field.width < 2u || field.height < 2u || field.sizeX <= 0.0f ||
        field.sizeZ <= 0.0f)
        return false;

    const glm::mat4 inverseWorld = glm::inverse(worldMatrix);
    const glm::vec3 localOrigin = glm::vec3(inverseWorld * glm::vec4(rayOrigin, 1.0f));
    const glm::vec3 localDirRaw = glm::vec3(inverseWorld * glm::vec4(direction, 0.0f));
    const float dirScale = glm::length(localDirRaw);
    if (!std::isfinite(dirScale) || dirScale < 1.0e-8f)
        return false;
    const glm::vec3 localDir = localDirRaw / dirScale;
    const float localMax = maxDistance * dirScale;

    const float halfX = field.sizeX * 0.5f;
    const float halfZ = field.sizeZ * 0.5f;
    float sEnter = 0.0f;
    float sExit = localMax;
    const float axes[2][3] = {
        { localOrigin.x, localDir.x, halfX },
        { localOrigin.z, localDir.z, halfZ },
    };
    for (const auto& axis : axes)
    {
        if (std::abs(axis[1]) < 1.0e-8f)
        {
            if (axis[0] < -axis[2] || axis[0] > axis[2])
                return false;
            continue;
        }
        float t0 = (-axis[2] - axis[0]) / axis[1];
        float t1 = (axis[2] - axis[0]) / axis[1];
        if (t0 > t1)
            std::swap(t0, t1);
        sEnter = std::max(sEnter, t0);
        sExit = std::min(sExit, t1);
        if (sEnter > sExit)
            return false;
    }

    const float cellX = field.sizeX / static_cast<float>(field.width - 1u);
    const float cellZ = field.sizeZ / static_cast<float>(field.height - 1u);
    const float step = std::max(0.25f, std::min(cellX, cellZ));

    auto sampleDiff = [&field](const glm::vec3& local)
    {
        return local.y - field.worldHeightAt(local.x, local.z);
    };

    float previousS = sEnter;
    float previousDiff = sampleDiff(localOrigin + localDir * previousS);
    float hitS = -1.0f;
    float s = sEnter;
    while (s < sExit)
    {
        const float nextS = std::min(s + step, sExit);
        const float diff = sampleDiff(localOrigin + localDir * nextS);
        if (previousDiff > 0.0f && diff <= 0.0f)
        {
            float lo = previousS;
            float hi = nextS;
            for (int i = 0; i < 16; ++i)
            {
                const float mid = 0.5f * (lo + hi);
                if (sampleDiff(localOrigin + localDir * mid) > 0.0f)
                    lo = mid;
                else
                    hi = mid;
            }
            hitS = hi;
            break;
        }
        previousS = nextS;
        previousDiff = diff;
        s = nextS;
    }
    if (hitS < 0.0f)
        return false;

    const glm::vec3 localHit = localOrigin + localDir * hitS;
    const glm::vec3 worldHit = glm::vec3(worldMatrix * glm::vec4(localHit, 1.0f));
    const float distance = glm::distance(rayOrigin, worldHit);
    if (!std::isfinite(distance) || distance <= 0.0f)
        return false;

    outHitPoint = worldHit;
    outDistance = distance;
    return true;
}

bool rayHitsAabb(const glm::vec3& origin, const glm::vec3& dir, const AABB& box, float& outT)
{
    if (!box.valid)
        return false;

    float tMin = 0.0f;
    float tMax = std::numeric_limits<float>::max();
    for (int axis = 0; axis < 3; ++axis)
    {
        const float d = dir[axis];
        const float o = origin[axis];
        const float lo = box.min[axis];
        const float hi = box.max[axis];
        if (std::abs(d) < 1.0e-8f)
        {
            if (o < lo || o > hi)
                return false;
            continue;
        }
        const float inv = 1.0f / d;
        float t1 = (lo - o) * inv;
        float t2 = (hi - o) * inv;
        if (t1 > t2)
            std::swap(t1, t2);
        tMin = std::max(tMin, t1);
        tMax = std::min(tMax, t2);
        if (tMin > tMax)
            return false;
    }
    outT = tMin;
    return true;
}
} // namespace

// 地形生成任务的挂起状态：定义放在这里是为了让拆分出来的每个 TU 都能看到完整类型。
struct Scene::PendingTerrainBuild
{
    entt::entity entity = entt::null;
    uint64_t requestId = 0;
    terrain::TerrainConfig config;
    terrain::TerrainMeshData mesh;
    std::shared_ptr<terrain::HeightField> heightField;
    TerrainGpuMeshBuildResult gpuMesh;
    bool gpuMeshReady = false;
    bool gpuMeshAttempted = false;
    JobSystem::JobHandle handle;
    Scene::TerrainGenerationCallback completion;
    std::string error;
    uint64_t gpuHeightRequest = 0;
    uint64_t gpuMeshRequest = 0;
    bool cpuHeightFallback = false;
    bool meshSubmitted = false;
    bool failed = false;
    double heightGenerationMs = 0.0;
    double cpuGenerationMs = 0.0;
    bool cpuSucceeded = false;
    std::chrono::steady_clock::time_point heightStartTime;
    std::atomic<bool> cancelRequested{ false };
};

