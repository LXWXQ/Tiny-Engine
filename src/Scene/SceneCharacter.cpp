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

entt::entity Scene::createCharacterEntity(const std::string& name,
                                              const glm::vec3& spawnPosition)
{
    const entt::entity entity = createTransformEntity(registry);
    attachDirtyTracking(entity);
    auto& transform = registry.get<TransformComponent>(entity);
    transform.setTranslation(spawnPosition);
    registry.emplace<NameComponent>(entity, NameComponent{ name });
    registry.emplace<CharacterControllerComponent>(entity,
                                                   CharacterControllerComponent{});
    markTransformDirty(entity);
    refreshTransformsAndVisibility();
    return entity;
}

bool Scene::attachCharacterModel(entt::entity entity,
                                 const std::string& glbPath,
                                 float uniformScale)
{
    if (!registry.valid(entity) || glbPath.empty() || !device)
        return false;

    tiny::GLTFLoadContext ctx;
    ctx.device = device;
    ctx.commandPool = commandPool;
    ctx.materialSystem = &materialSystem;
    ctx.descriptorManager = descriptorManager;

    const std::shared_ptr<Model> model = tiny::loadGLTFModel(ctx, glbPath);
    if (!model || !model->isSkinned())
    {
        std::cerr << "[Character] model attach failed | path=" << glbPath << "\n";
        return false;
    }

    std::shared_ptr<Model> previousModel;
    if (const auto* previousMesh = registry.try_get<MeshComponent>(entity))
        previousModel = previousMesh->model;
    registry.emplace_or_replace<MeshComponent>(entity, MeshComponent{ model });
    retireModel(previousModel);

    auto& transform = registry.get<TransformComponent>(entity);
    const float scale = uniformScale > 0.0f ? uniformScale : 1.0f;
    transform.setScale(glm::vec3(scale));

    CharacterAnimationComponent animation;
    animation.model = model;
    animation.currentClip = model->findAnimation(animation.idleClip);
    if (animation.currentClip >= 0)
    {
        animation.currentClipName = animation.idleClip;
        model->applyAnimation(animation.currentClip, 0.0f);
    }
    registry.emplace_or_replace<CharacterAnimationComponent>(entity,
                                                            std::move(animation));

    setModelBounds(registry, entity, model, &dirtySpatialEntities);
    attachDirtyTracking(entity);
    markTransformDirty(entity);
    refreshTransformsAndVisibility();

    std::cout << "[Character] model attached | " << glbPath
              << " | skinned=1 animations=" << model->getAnimations().size()
              << " scale=" << scale << "\n";
    return true;
}

bool Scene::queryGroundAtWorld(float worldX, float worldZ, float& outHeight,
                               entt::entity& outEntity,
                               float* outSlopeDegrees) const
{
    outHeight = 0.0f;
    outEntity = entt::null;
    if (outSlopeDegrees)
        *outSlopeDegrees = 0.0f;
    if (!std::isfinite(worldX) || !std::isfinite(worldZ))
        return false;

    bool found = false;
    for (auto [entity, terrain, world] :
         registry.view<TerrainComponent, WorldTransformComponent>().each())
    {
        if (!terrain.generated || terrain.generating || !terrain.cpuHeightField ||
            !world.valid)
            continue;

        const terrain::HeightField& field = *terrain.cpuHeightField;
        if (field.width < 2u || field.height < 2u ||
            field.sizeX <= 0.0f || field.sizeZ <= 0.0f)
            continue;

        // 49 个流送 chunk 时，逐点求逆会很贵；先用保守包围球剔除。
        const glm::vec3 worldCenter = glm::vec3(world.matrix[3]);
        const float radiusX = field.sizeX * 0.5f *
            glm::length(glm::vec3(world.matrix[0]));
        const float radiusZ = field.sizeZ * 0.5f *
            glm::length(glm::vec3(world.matrix[2]));
        const float boundRadius = std::sqrt(radiusX * radiusX +
                                            radiusZ * radiusZ) + 0.01f;
        if (std::abs(worldX - worldCenter.x) > boundRadius ||
            std::abs(worldZ - worldCenter.z) > boundRadius)
            continue;

        const glm::mat4 inverseWorld = glm::inverse(world.matrix);
        const glm::vec3 local = glm::vec3(inverseWorld *
            glm::vec4(worldX, 0.0f, worldZ, 1.0f));
        const float halfX = field.sizeX * 0.5f;
        const float halfZ = field.sizeZ * 0.5f;
        if (!std::isfinite(local.x) || !std::isfinite(local.z) ||
            local.x < -halfX || local.x > halfX ||
            local.z < -halfZ || local.z > halfZ)
            continue;

        const float localHeight = field.worldHeightAt(local.x, local.z);
        const glm::vec3 worldPoint = glm::vec3(world.matrix *
            glm::vec4(local.x, localHeight, local.z, 1.0f));
        if (!std::isfinite(worldPoint.y))
            continue;
        if (!found || worldPoint.y > outHeight)
        {
            found = true;
            outHeight = worldPoint.y;
            outEntity = entity;
        }
    }

    // F3：体素方块也是地面。方块网格与世界上轴对齐，所以直接把 XZ 落到整数格，
    // 取该列最高实心方块的上表面；比地形高就赢。
    {
        const int32_t blockX = static_cast<int32_t>(std::floor(worldX));
        const int32_t blockZ = static_cast<int32_t>(std::floor(worldZ));
        int32_t voxelTop = 0;
        entt::entity voxelChunk = entt::null;
        if (sampleVoxelGroundHeight(blockX, blockZ, voxelTop, &voxelChunk))
        {
            const float voxelHeight = static_cast<float>(voxelTop);
            if (!found || voxelHeight > outHeight)
            {
                found = true;
                outHeight = voxelHeight;
                outEntity = voxelChunk;
            }
        }
    }

    if (found && outSlopeDegrees)
    {
        const float epsilon = 0.5f;
        float hLeft = 0.0f, hRight = 0.0f, hBack = 0.0f, hFront = 0.0f;
        entt::entity ignored = entt::null;
        if (queryGroundAtWorld(worldX - epsilon, worldZ, hLeft, ignored, nullptr) &&
            queryGroundAtWorld(worldX + epsilon, worldZ, hRight, ignored, nullptr) &&
            queryGroundAtWorld(worldX, worldZ - epsilon, hBack, ignored, nullptr) &&
            queryGroundAtWorld(worldX, worldZ + epsilon, hFront, ignored, nullptr))
        {
            const float slopeX = (hRight - hLeft) / (2.0f * epsilon);
            const float slopeZ = (hFront - hBack) / (2.0f * epsilon);
            const float slopeRadians = std::atan(std::sqrt(slopeX * slopeX +
                                                           slopeZ * slopeZ));
            *outSlopeDegrees = glm::degrees(slopeRadians);
        }
    }
    return found;
}

bool Scene::sampleTerrainGroundHeightWorld(float worldX, float worldZ,
                                           float& outHeight,
                                           entt::entity* outEntity) const
{
    entt::entity entity = entt::null;
    const bool found = queryGroundAtWorld(worldX, worldZ, outHeight, entity, nullptr);
    if (outEntity)
        *outEntity = entity;
    return found;
}

bool Scene::sampleTerrainOnlyGroundHeightWorld(float worldX, float worldZ,
                                               float& outHeight) const
{
    entt::entity entity = entt::null;
    if (!queryGroundAtWorld(worldX, worldZ, outHeight, entity, nullptr))
        return false;
    return entity != entt::null && registry.all_of<TerrainComponent>(entity);
}

std::size_t Scene::collectCollisionBoxes(const glm::vec3& center, const glm::vec3& halfExtents,
                                        scene::CollisionBox* out, std::size_t capacity) const
{
    if (out == nullptr || capacity == 0)
        return 0;

    std::size_t count = 0;
    const glm::vec3 lo = center - halfExtents;
    const glm::vec3 hi = center + halfExtents;

    // 体素：逐列找连续实心段，一段一个 AABB。
    // 关键：一列只认**第一个**匹配的 chunk（和 sampleVoxelGroundHeight 的
    // "first chunk wins" 语义一致）。否则场景里同时存在两个体素世界时，
    // 角色会落在另一个世界的方块顶面上，与地面查询给出的高度对不上。
    const int32_t columnX0 = static_cast<int32_t>(std::floor(lo.x));
    const int32_t columnX1 = static_cast<int32_t>(std::floor(hi.x));
    const int32_t columnZ0 = static_cast<int32_t>(std::floor(lo.z));
    const int32_t columnZ1 = static_cast<int32_t>(std::floor(hi.z));
    const int32_t columnY0 = static_cast<int32_t>(std::floor(lo.y));
    const int32_t columnY1 = static_cast<int32_t>(std::floor(hi.y));

    for (int32_t worldX = columnX0; worldX <= columnX1; ++worldX)
    {
        for (int32_t worldZ = columnZ0; worldZ <= columnZ1; ++worldZ)
        {
            const VoxelChunkComponent* column = nullptr;
            entt::entity columnEntity = entt::null;
            for (auto [chunkEntity, chunk] : registry.view<VoxelChunkComponent>().each())
            {
                if (!chunk.chunk)
                    continue;
                if (voxel::Chunk::toChunkCoord(worldX) != chunk.chunkX ||
                    voxel::Chunk::toChunkCoord(worldZ) != chunk.chunkZ)
                    continue;
                column = &chunk;
                columnEntity = chunkEntity;
                break;
            }
            if (column == nullptr || columnEntity == entt::null)
                continue;

            const int32_t localX = voxel::Chunk::toLocal(worldX);
            const int32_t localZ = voxel::Chunk::toLocal(worldZ);
            const int32_t localY0 = std::max(0, columnY0 - column->baseY);
            const int32_t localY1 = std::min(voxel::Chunk::kSize - 1, columnY1 - column->baseY);

            int32_t y = localY0;
            while (y <= localY1)
            {
                if (!voxel::isSolid(column->chunk->get(localX, y, localZ)))
                {
                    ++y;
                    continue;
                }
                const int32_t first = y;
                while (y <= localY1 && voxel::isSolid(column->chunk->get(localX, y, localZ)))
                    ++y;
                const float bottom = static_cast<float>(column->baseY + first);
                const float top = static_cast<float>(column->baseY + y);
                scene::CollisionBox box;
                box.center = glm::vec3(static_cast<float>(worldX) + 0.5f,
                                       (bottom + top) * 0.5f,
                                       static_cast<float>(worldZ) + 0.5f);
                box.halfExtents = glm::vec3(0.5f, (top - bottom) * 0.5f, 0.5f);
                out[count++] = box;
                if (count >= capacity)
                    return count;
            }
        }
    }

    // 模型：用世界 AABB 近似。旋转过的模型会偏保守（挡得比看起来早一点），
    // 这是 D1b 明说的粗粒度取舍；要精确得等每个子网格的 OBB。
    for (auto [entity, mesh, world] : registry.view<MeshComponent, WorldTransformComponent>().each())
    {
        if (!mesh.model || !world.valid || mesh.model->isSkinned())
            continue;
        // 体素/地形 chunk 自己的网格是"渲染用的合并几何"，它的 AABB 会把整块
        // 地形包成一个看不见的盒子（角色会停在半空）。这两类几何已经由
        // 体素实心段与 sampleGround 覆盖，这里跳过。
        if (registry.any_of<VoxelChunkComponent, TerrainChunkComponent, TerrainComponent,
                            VoxelWorldComponent, TerrainStreamingComponent>(entity))
            continue;

        const glm::vec3 localMin = mesh.model->getBoundsMin();
        const glm::vec3 localMax = mesh.model->getBoundsMax();
        glm::vec3 worldMin(std::numeric_limits<float>::max());
        glm::vec3 worldMax(-std::numeric_limits<float>::max());
        for (int corner = 0; corner < 8; ++corner)
        {
            const glm::vec3 local((corner & 1) ? localMax.x : localMin.x,
                                  (corner & 2) ? localMax.y : localMin.y,
                                  (corner & 4) ? localMax.z : localMin.z);
            const glm::vec3 point = glm::vec3(world.matrix * glm::vec4(local, 1.0f));
            worldMin = glm::min(worldMin, point);
            worldMax = glm::max(worldMax, point);
        }
        if (worldMax.x <= lo.x || worldMin.x >= hi.x || worldMax.y <= lo.y ||
            worldMin.y >= hi.y || worldMax.z <= lo.z || worldMin.z >= hi.z)
            continue;

        scene::CollisionBox box;
        box.center = (worldMin + worldMax) * 0.5f;
        box.halfExtents = glm::max((worldMax - worldMin) * 0.5f, glm::vec3(0.01f));
        out[count++] = box;
        if (count >= capacity)
            return count;
    }

    // 决策 260（岩石碰撞）：散石（scene.rocks）。与 RockPass 同一套确定性散布，
    // 按需生成查询附近的 64 m 格并把每个实例的世界 AABB 写进 out（Scene/RockCollision.h）。
    if (count < capacity)
        count += collectRockBoxes(center, halfExtents, out + count, capacity - count);

    return count;
}

bool Scene::sampleGroundForCharacter(float worldX, float worldZ, float& outHeight,
                                    glm::vec3& outNormal) const
{
    outNormal = glm::vec3(0.0f, 1.0f, 0.0f);
    entt::entity entity = entt::null;
    if (!queryGroundAtWorld(worldX, worldZ, outHeight, entity, nullptr))
        return false;

    // 法线用中心差分：地形与体素都是"高度场 + 台阶"，坡度就够用了。
    const float epsilon = 0.25f;
    float left = 0.0f, right = 0.0f, back = 0.0f, front = 0.0f;
    entt::entity ignored = entt::null;
    if (queryGroundAtWorld(worldX - epsilon, worldZ, left, ignored, nullptr) &&
        queryGroundAtWorld(worldX + epsilon, worldZ, right, ignored, nullptr) &&
        queryGroundAtWorld(worldX, worldZ - epsilon, back, ignored, nullptr) &&
        queryGroundAtWorld(worldX, worldZ + epsilon, front, ignored, nullptr))
    {
        const float slopeX = (right - left) / (2.0f * epsilon);
        const float slopeZ = (front - back) / (2.0f * epsilon);
        const glm::vec3 normal(-slopeX, 1.0f, -slopeZ);
        const float length = glm::length(normal);
        if (std::isfinite(length) && length > 1.0e-4f)
            outNormal = normal / length;
    }
    return true;
}

bool Scene::updateCharacterController(entt::entity entity,
                                      const glm::vec3& worldMoveDirection,
                                      bool jump,
                                      float dt,
                                      CharacterMoveResult& outResult,
                                      float speedMultiplier)
{
    outResult = {};
    if (!registry.valid(entity) || !std::isfinite(dt) || dt <= 0.0f)
        return false;

    auto* controller = registry.try_get<CharacterControllerComponent>(entity);
    auto* transform = registry.try_get<TransformComponent>(entity);
    if (!controller || !transform)
        return false;

    dt = std::min(dt, 0.1f);
    glm::vec3 position = transform->getTranslation();
    speedMultiplier = std::max(speedMultiplier, 0.0f);

    // D2：一 tick 的角色步进是纯函数（不读 ImGui、不读时间、不碰 registry），
    // 这样同一串输入才能逐 tick 重放对比。这里只负责把结果写回组件。
    scene::CharacterSimSettings settings;
    settings.shape.radius = controller->radius;
    settings.shape.height = controller->height;
    settings.move.maxSlopeAngle = controller->maxSlopeAngle;
    settings.move.stepHeight = controller->stepHeight;
    settings.move.groundSnapDistance = controller->groundSnapDistance;
    settings.moveSpeed = controller->moveSpeed;
    settings.jumpSpeed = controller->jumpSpeed;
    settings.gravity = controller->gravity;

    scene::CharacterSimState simState;
    simState.position = position;
    simState.verticalVelocity = controller->verticalVelocity;
    simState.grounded = controller->grounded;

    SceneCollisionWorldAdapter collisionWorld(*this);
    const scene::CharacterSimStep stepped =
        scene::stepCharacter(collisionWorld, settings, simState, worldMoveDirection, jump, dt,
                             speedMultiplier);

    position = stepped.state.position;
    controller->verticalVelocity = stepped.state.verticalVelocity;
    controller->grounded = stepped.state.grounded;
    const bool blocked = stepped.blocked;

    float currentGround = stepped.solved.groundHeight;
    entt::entity currentGroundEntity = entt::null;
    if (queryGroundAtWorld(position.x, position.z, currentGround, currentGroundEntity, nullptr))
        controller->groundEntity = currentGroundEntity;

    transform->setTranslation(position);

    const float horizontalSpeed = stepped.horizontalSpeed;
    // 决策 260（修正六·续）：枪战运行模式把 faceMovementDirection 关掉，朝向完全交给 Combat::update
    // （瞄准方向 + 侧身）。否则固定步先写"移动方向"、渲染前再写"瞄准方向"，渲染插值在相差约
    // 180°+ 的两个朝向之间来回 slerp，移动时人物就绕竖轴摆动抖动。
    if (controller->faceMovementDirection &&
        glm::dot(stepped.moveDirection, stepped.moveDirection) > 1.0e-8f &&
        horizontalSpeed > 0.05f)
    {
        // 角色只绕 Y 轴转向；前向为 +Z，和 glTF 角色默认朝向一致（截图会复核）。
        transform->setEuler(glm::vec3(0.0f, std::atan2(stepped.moveDirection.x,
                                                      stepped.moveDirection.z), 0.0f));
    }

    updateCharacterAnimation(registry, entity, *controller, horizontalSpeed,
                             stepped.justLanded, dt);

    outResult.grounded = controller->grounded;
    outResult.blocked = blocked;
    outResult.groundHeight = currentGround;
    outResult.groundEntity = currentGroundEntity;
    outResult.position = position;
    return true;
}

scene::TraceResult Scene::traceRay(const scene::TraceRequest& request) const
{
    scene::TraceResult result;
    const float length = request.length();
    if (!std::isfinite(length) || length < 1.0e-8f)
    {
        result.endPos = request.start;
        return result;
    }

    const glm::vec3 direction = request.delta / length;
    float bestFraction = 1.0f;

    // 地形：高度场步进 + 二分，返回最近命中点；法线来自地形斜度。
    if (scene::hasSurface(request.surfaces, scene::TraceSurface::Terrain))
    {
        glm::vec3 hitPoint(0.0f);
        entt::entity hitEntity = entt::null;
        float distance = 0.0f;
        if (raycastTerrainWorld(request.start, direction, hitPoint, hitEntity, distance) &&
            distance >= 0.0f && distance <= length)
        {
            const float fraction = glm::clamp(distance / length, 0.0f, 1.0f);
            if (fraction < bestFraction)
            {
                bestFraction = fraction;
                result.fraction = fraction;
                result.endPos = hitPoint;
                result.surface = scene::TraceSurface::Terrain;
                result.entity = scene::EntityHandle(hitEntity);

                float groundHeight = 0.0f;
                glm::vec3 groundNormal(0.0f, 1.0f, 0.0f);
                if (sampleGroundForCharacter(hitPoint.x, hitPoint.z, groundHeight, groundNormal))
                {
                    result.normal = groundNormal;
                    result.normalValid = true;
                    result.planeDist = glm::dot(groundNormal, hitPoint);
                }
            }
        }
    }

    // 体素：DDA，命中面法线是整数轴向量。
    if (scene::hasSurface(request.surfaces, scene::TraceSurface::Voxel))
    {
        glm::ivec3 block(0);
        glm::ivec3 faceNormal(0);
        float distance = length;
        if (raycastVoxelWorld(request.start, direction, length, block, faceNormal, distance) &&
            distance >= 0.0f && distance <= length)
        {
            const float fraction = glm::clamp(distance / length, 0.0f, 1.0f);
            if (fraction < bestFraction)
            {
                bestFraction = fraction;
                result.fraction = fraction;
                result.endPos = request.start + request.delta * fraction;
                result.normal = glm::vec3(faceNormal);
                result.normalValid = true;
                result.planeDist = glm::dot(result.normal, result.endPos);
                result.surface = scene::TraceSurface::Voxel;
                result.entity = scene::EntityHandle{};
            }
        }
    }

    // 散石（决策 260）：AABB 求交，法线是进入面的轴法线。盒表与 collectCollisionBoxes 共用。
    if (scene::hasSurface(request.surfaces, scene::TraceSurface::Rock))
    {
        glm::vec3 hitPoint(0.0f);
        glm::vec3 hitNormal(0.0f, 1.0f, 0.0f);
        float distance = 0.0f;
        if (raycastRocks(request.start, direction, bestFraction * length, hitPoint, hitNormal,
                         distance) &&
            distance >= 0.0f && distance <= length)
        {
            const float fraction = glm::clamp(distance / length, 0.0f, 1.0f);
            if (fraction < bestFraction)
            {
                bestFraction = fraction;
                result.fraction = fraction;
                result.endPos = hitPoint;
                result.normal = hitNormal;
                result.normalValid = true;
                result.planeDist = glm::dot(hitNormal, hitPoint);
                result.surface = scene::TraceSurface::Rock;
                result.entity = scene::EntityHandle{};
            }
        }
    }

    // 模型：与编辑器拾取同一条路径（包围盒粗筛 + 三角形求交）。
    if (scene::hasSurface(request.surfaces, scene::TraceSurface::Model))
    {
        for (auto [entity, bounds, mesh] : registry.view<WorldBoundsComponent, MeshComponent>().each())
        {
            if (!mesh.model)
                continue;
            if (const auto* tag = registry.try_get<RenderTagComponent>(entity))
            {
                if (tag->isSkybox || tag->isSkyGeometry || tag->isGrid)
                    continue;
            }

            float aabbT = 0.0f;
            if (!rayHitsAabb(request.start, direction, bounds.world, aabbT))
                continue;
            if (aabbT > bestFraction * length)
                continue;

            const auto* worldTransform = registry.try_get<WorldTransformComponent>(entity);
            if (!worldTransform)
                continue;

            float distance = 0.0f;
            if (!mesh.model->intersectRay(worldTransform->matrix, request.start, direction, distance))
                continue;
            if (distance < 0.0f || distance > length)
                continue;

            const float fraction = glm::clamp(distance / length, 0.0f, 1.0f);
            if (fraction >= bestFraction)
                continue;

            bestFraction = fraction;
            result.fraction = fraction;
            result.endPos = request.start + request.delta * fraction;
            result.normal = glm::vec3(0.0f, 1.0f, 0.0f);
            result.normalValid = false; // 三角形法线还没接，不能编一个假的
            result.planeDist = glm::dot(result.normal, result.endPos);
            result.surface = scene::TraceSurface::Model;
            result.entity = scene::EntityHandle(entity);
        }
    }

    if (!result.hit())
    {
        result.fraction = 1.0f;
        result.endPos = request.start + request.delta;
        result.surface = scene::TraceSurface::None;
        result.entity = scene::EntityHandle{};
    }
    return result;
}

bool Scene::raycastTerrain(entt::entity entity, const glm::vec3& rayOrigin,
                           const glm::vec3& rayDirection, glm::vec3& outHitPoint,
                           float& outDistance) const
{
    outHitPoint = glm::vec3(0.0f);
    outDistance = 0.0f;
    if (!registry.valid(entity))
        return false;

    const TerrainComponent* terrain = registry.try_get<TerrainComponent>(entity);
    const WorldTransformComponent* worldTransform =
        registry.try_get<WorldTransformComponent>(entity);
    if (!terrain || !terrain->generated || !worldTransform || !worldTransform->valid)
        return false;

    const float directionLength = glm::length(rayDirection);
    if (!std::isfinite(directionLength) || directionLength < 1.0e-8f)
        return false;
    const glm::vec3 direction = rayDirection / directionLength;

    // The height field is the authoritative surface. Terrain meshes no longer
    // keep a CPU vertex mirror, so there is nothing to fall back to.
    if (terrain->cpuHeightField &&
        raycastHeightField(*terrain->cpuHeightField, worldTransform->matrix,
                           rayOrigin, direction, std::max(5000.0f, cameraFarPlane),
                           outHitPoint, outDistance))
        return true;

    return false;
}

bool Scene::raycastTerrainWorld(const glm::vec3& rayOrigin,
                                const glm::vec3& rayDirection,
                                glm::vec3& outHitPoint,
                                entt::entity& outEntity,
                                float& outDistance) const
{
    outHitPoint = glm::vec3(0.0f);
    outEntity = entt::null;
    outDistance = std::numeric_limits<float>::max();

    const float directionLength = glm::length(rayDirection);
    if (!std::isfinite(directionLength) || directionLength < 1.0e-8f)
    {
        outDistance = 0.0f;
        return false;
    }
    const glm::vec3 direction = rayDirection / directionLength;

    bool found = false;
    for (auto [entity, terrain] : registry.view<TerrainComponent>().each())
    {
        if (!terrain.generated || terrain.generating)
            continue;

        glm::vec3 hitPoint{};
        float distance = 0.0f;
        if (!raycastTerrain(entity, rayOrigin, direction, hitPoint, distance))
            continue;
        if (!found || distance < outDistance)
        {
            found = true;
            outDistance = distance;
            outHitPoint = hitPoint;
            outEntity = entity;
        }
    }

    if (!found)
    {
        outDistance = 0.0f;
        return false;
    }
    return std::isfinite(outDistance) && std::isfinite(outHitPoint.x) &&
           std::isfinite(outHitPoint.y) && std::isfinite(outHitPoint.z);
}

std::shared_ptr<Model> Scene::loadModelAsset(const std::string& glbPath)
{
    if (!device || !descriptorManager || glbPath.empty())
        return nullptr;

    tiny::GLTFLoadContext ctx;
    ctx.device = device;
    ctx.commandPool = commandPool;
    ctx.materialSystem = &materialSystem;
    ctx.descriptorManager = descriptorManager;
    return tiny::loadGLTFModel(ctx, glbPath);
}

entt::entity Scene::createModelEntity(const std::string& name,
                                      const std::shared_ptr<Model>& model,
                                      const glm::vec3& position,
                                      const glm::quat& rotation,
                                      const glm::vec3& scale,
                                      bool withAnimationComponent)
{
    if (!model)
        return entt::null;

    const entt::entity entity = createTransformEntity(registry);
    attachDirtyTracking(entity);
    auto& transform = registry.get<TransformComponent>(entity);
    transform.setTranslation(position);
    transform.setOrientation(glm::normalize(rotation));
    transform.setScale(scale);
    registry.emplace<NameComponent>(entity, NameComponent{ name });
    registry.emplace<MeshComponent>(entity, MeshComponent{ model });
    registry.emplace<RenderTagComponent>(entity, RenderTagComponent{});
    if (withAnimationComponent && model->isSkinned())
    {
        CharacterAnimationComponent animation;
        animation.model = model;
        animation.idleClip = "Idle";
        animation.currentClip = model->findAnimation(animation.idleClip);
        if (animation.currentClip >= 0)
        {
            animation.currentClipName = animation.idleClip;
            model->applyAnimation(animation.currentClip, 0.0f);
        }
        registry.emplace<CharacterAnimationComponent>(entity, std::move(animation));
    }
    setModelBounds(registry, entity, model, &dirtySpatialEntities);
    markTransformDirty(entity);
    refreshTransformsAndVisibility();
    return entity;
}
