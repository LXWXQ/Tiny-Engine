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

bool Scene::applyVoxelChunkMesh(entt::entity entity, const terrain::TerrainMeshData& mesh,
	const voxel::MeshStats& stats, const std::shared_ptr<terrain::TerrainMeshData>& glassMesh,
	const voxel::GlassStats& glassStats, const std::shared_ptr<Material>& material)
{
	if (entity == entt::null || !registry.valid(entity))
		return false;

	const bool hasOpaque = !mesh.vertices.empty();
	const bool hasGlass = glassMesh && !glassMesh->vertices.empty();

	// V-01：只有玻璃的 chunk 也是合法状态 —— 不建不透明 Model，只把玻璃网格
	// 挂在组件上；等 GlassPass 接上后直接消费，不透明管线完全不碰它。
	std::shared_ptr<Model> model;
	uint32_t arenaVertexBase = TerrainMeshArena::kInvalidOffset;
	uint32_t arenaIndexBase = TerrainMeshArena::kInvalidOffset;
	uint32_t arenaVertexCount = 0u;
	uint32_t arenaIndexCount = 0u;
	if (hasOpaque)
	{
		try
		{
			Model::Builder builder;
			builder.vertices.reserve(mesh.vertices.size());
			for (const terrain::TerrainVertex& vertex : mesh.vertices)
				builder.vertices.push_back(Vertex{ vertex.position, vertex.color, vertex.normal, vertex.uv });
			builder.indices = mesh.indices;
			builder.subMeshes.reserve(mesh.subMeshes.size());
			for (const terrain::TerrainSubMesh& source : mesh.subMeshes)
			{
				SubMesh subMesh;
				subMesh.firstIndex = source.firstIndex;
				subMesh.indexCount = source.indexCount;
				subMesh.hasBounds = true;
				subMesh.boundsMin = source.boundsMin;
				subMesh.boundsMax = source.boundsMax;
				builder.subMeshes.push_back(subMesh);
			}
			model = std::make_shared<Model>(*device, commandPool, builder);
		}
		catch (const std::exception& ex)
		{
			std::cerr << "[Voxel] chunk mesh upload failed: " << ex.what() << std::endl;
			return false;
		}
		if (!model)
			return false;

		// V-04：不透明几何优先拷进共享 arena，Model 只保留 CPU 几何给拾取/编辑。
		// 失败时保留 Model 自己的 GPU 缓冲，下面仍走逐实体绘制，不会丢画面。
		if (terrainMeshArena && terrainMeshArena->isAvailable() && model->hasGpuBuffers())
		{
			TerrainMeshArena::Slice slice{};
			if (terrainMeshArena->acquire(static_cast<uint32_t>(mesh.vertices.size()),
			                              static_cast<uint32_t>(mesh.indices.size()), slice))
			{
				const VkCommandBuffer arenaCmd =
					cmdBeginSingleTime(device->getDevice(), commandPool);
				if (arenaCmd != VK_NULL_HANDLE)
				{
					terrainMeshArena->copyInto(arenaCmd, slice,
					                           model->getVertexBufferHandle(),
					                           model->getIndexBufferHandle());
					cmdEndSingleTime(device->getDevice(), device->getGraphicsQueue(),
					                 commandPool, arenaCmd);
					arenaVertexBase = slice.vertexOffset;
					arenaIndexBase = slice.indexOffset;
					arenaVertexCount = slice.vertexCount;
					arenaIndexCount = slice.indexCount;
					model->releaseGpuBuffers();
				}
				else
				{
					terrainMeshArena->release(slice);
				}
			}
		}
	}

	// 重建前归还旧切片；否则编辑体素会把 arena 一点点吃满。
	if (auto* previous = registry.try_get<VoxelChunkComponent>(entity))
	{
		if (terrainMeshArena && previous->arenaIndexBase != TerrainMeshArena::kInvalidOffset)
		{
			TerrainMeshArena::Slice slice{};
			slice.vertexOffset = previous->arenaVertexBase;
			slice.vertexCount = previous->arenaVertexCount;
			slice.indexOffset = previous->arenaIndexBase;
			slice.indexCount = previous->arenaIndexCount;
			terrainMeshArena->release(slice);
		}
		previous->arenaVertexBase = TerrainMeshArena::kInvalidOffset;
		previous->arenaIndexBase = TerrainMeshArena::kInvalidOffset;
		previous->arenaVertexCount = 0u;
		previous->arenaIndexCount = 0u;
	}

	if (model)
	{
		registry.emplace_or_replace<MeshComponent>(entity, MeshComponent{ model });
	}
	else if (const auto* oldMesh = registry.try_get<MeshComponent>(entity))
	{
		// V-01/V-04：块内不透明方块全被挖掉后只剩玻璃，旧的不透明网格必须移除，
		// 否则它会继续画着已经不存在的地形。
		retireModel(oldMesh->model);
		registry.remove<MeshComponent>(entity);
	}
	// V-01：玻璃也必须有材质槽 —— GlassPass 从 materialSetIndex 取图集/因子。
	// 只有玻璃的 chunk 没有 MeshComponent，但材质照旧要分配（否则没有槽位可采样）。
	if (model || hasGlass)
	{
		MaterialComponent& materialComp = registry.get_or_emplace<MaterialComponent>(entity);
		materialComp.material = material;
		if (materialComp.materialSetIndex == kInvalidMaterialSlot)
			materialComp.materialSetIndex = descriptorManager->allocateMaterialSet(*material);
	}
	if (auto* chunkComp = registry.try_get<VoxelChunkComponent>(entity))
	{
		chunkComp->revision += 1;
		chunkComp->faceCount = stats.faces;
		chunkComp->glassFaceCount = glassStats.faces;
		chunkComp->glassMesh = hasGlass ? glassMesh : nullptr;
		chunkComp->arenaVertexBase = arenaVertexBase;
		chunkComp->arenaIndexBase = arenaIndexBase;
		chunkComp->arenaVertexCount = arenaVertexCount;
		chunkComp->arenaIndexCount = arenaIndexCount;
	}
	if (model)
	{
		// F3-g 异步路径：chunk 实体在 createVoxelWorld() 里已经刷新过一次变换，
		// 作业完成时它的 transform/bounds 都不再是脏的。这里必须写进 Scene 持久的
		// dirtySpatialEntities，否则 refreshSpatialIndex() 不会生成 WorldBoundsComponent，
		// updateVisibility() 会把所有异步上传的 chunk 当成不可见剔除（编辑器打开
		// 体素示例全黑、draw calls=0 就是这个原因）。
		setModelBounds(registry, entity, model, &dirtySpatialEntities);
		attachDirtyTracking(entity);
	}
	return true;
}

entt::entity Scene::createVoxelWorld(uint64_t seed, int32_t radiusChunks, int32_t baseY)
{
	radiusChunks = std::clamp(radiusChunks, 1, kMaxVoxelRadius);

	const entt::entity world = createTransformEntity(registry);
	markTransformDirty(world);
	registry.emplace<NameComponent>(world, NameComponent{ "Voxel World" });
	VoxelWorldComponent& worldComp = registry.emplace<VoxelWorldComponent>(world);
	worldComp.seed = seed;
	worldComp.radiusChunks = radiusChunks;
	worldComp.baseY = baseY;

	std::shared_ptr<Material> material = materialSystem.getOrCreateMaterial("voxel");
	material->albedoMap = materialSystem.getVoxelAtlasTexture();
	material->metallicFactor = 0.0f;
	material->roughnessFactor = 0.9f;
	material->shaderFlags = 1.0f;

	const bool asyncBuild = jobSystem != nullptr;
	worldComp.building = asyncBuild;
	worldComp.pendingChunks = 0;

	const auto submitStart = std::chrono::steady_clock::now();
	int32_t created = 0;
	for (int32_t chunkZ = -radiusChunks; chunkZ <= radiusChunks; ++chunkZ)
	{
		for (int32_t chunkX = -radiusChunks; chunkX <= radiusChunks; ++chunkX)
		{
			const entt::entity entity = createTransformEntity(registry);
			// 场景树：chunk 必须挂在世界节点下。否则 Hierarchy 会把它显示成一排
			// 与 Voxel World 并列的根节点；挂成子树后也能按父节点统一移动/删除。
			setParent(entity, world);
			markTransformDirty(entity);
			registry.get<TransformComponent>(entity).setTranslation(glm::vec3(
				static_cast<float>(chunkX * voxel::Chunk::kSize), static_cast<float>(baseY),
				static_cast<float>(chunkZ * voxel::Chunk::kSize)));
			registry.emplace<NameComponent>(entity, NameComponent{
				"Voxel Chunk " + std::to_string(chunkX) + "," + std::to_string(chunkZ) });
			registry.emplace<RenderTagComponent>(entity);

			std::shared_ptr<voxel::Chunk> chunk = std::make_shared<voxel::Chunk>();
			VoxelChunkComponent& chunkComp = registry.emplace<VoxelChunkComponent>(entity);
			chunkComp.world = world;
			chunkComp.chunkX = chunkX;
			chunkComp.chunkZ = chunkZ;
			chunkComp.baseY = baseY;
			chunkComp.chunk = chunk;
			chunkComp.revision = 0;
			chunkComp.faceCount = 0;

			if (asyncBuild)
			{
				auto pending = std::make_shared<PendingVoxelChunk>();
				pending->entity = entity;
				pending->chunk = chunk;
				pending->chunkX = chunkX;
				pending->chunkZ = chunkZ;
				pending->baseY = baseY;
				pending->mesh = std::make_shared<terrain::TerrainMeshData>();
				pending->glassMesh = std::make_shared<terrain::TerrainMeshData>();
				PendingVoxelChunk* raw = pending.get();
				pending->handle = jobSystem->submit([raw, seed]()
				{
					raw->chunk->generate(seed, raw->chunkX, raw->chunkZ, raw->baseY);
					voxel::buildMesh(*raw->chunk, *raw->mesh, &raw->stats);
					voxel::buildGlassMesh(*raw->chunk, *raw->glassMesh, &raw->glassStats);
				});
				pendingVoxelBuilds.push_back(std::move(pending));
				worldComp.pendingChunks += 1;
			}
			else
			{
				chunk->generate(seed, chunkX, chunkZ, baseY);
				terrain::TerrainMeshData mesh;
				voxel::MeshStats stats;
				std::shared_ptr<terrain::TerrainMeshData> glassMesh = std::make_shared<terrain::TerrainMeshData>();
				voxel::GlassStats glassStats;
				if (voxel::buildMesh(*chunk, mesh, &stats) &&
					voxel::buildGlassMesh(*chunk, *glassMesh, &glassStats))
					applyVoxelChunkMesh(entity, mesh, stats, glassMesh, glassStats, material);
			}
			++created;
		}
	}

	// 场景树展示顺序按 chunk 坐标固定下来：Async 完成顺序、存档重建顺序都不该
	// 影响 Hierarchy 里看到的行序，否则同一世界每次打开列表顺序都不一样。
	if (auto* worldHierarchy = registry.try_get<HierarchyComponent>(world))
	{
		std::stable_sort(worldHierarchy->children.begin(), worldHierarchy->children.end(),
			[this](entt::entity lhs, entt::entity rhs)
			{
				const auto* a = registry.try_get<VoxelChunkComponent>(lhs);
				const auto* b = registry.try_get<VoxelChunkComponent>(rhs);
				if (a == nullptr || b == nullptr)
					return lhs < rhs;
				if (a->chunkZ != b->chunkZ)
					return a->chunkZ < b->chunkZ;
				return a->chunkX < b->chunkX;
			});
	}

	updateWorldTransforms();
	refreshSpatialIndex();
	refreshTransformsAndVisibility();
	const double submitMs = std::chrono::duration<double, std::milli>(
		std::chrono::steady_clock::now() - submitStart).count();
	std::cout << "[Voxel] world created | seed=" << seed << " radius=" << radiusChunks
		<< " chunks=" << created << " baseY=" << baseY
		<< (asyncBuild ? " async" : " sync") << " submitMs=" << submitMs << std::endl;
	return world;
}

void Scene::processVoxelChunkBuilds()
{
	if (pendingVoxelBuilds.empty())
		return;

	constexpr size_t kMaxUploadsPerFrame = 4;
	std::shared_ptr<Material> material = materialSystem.getOrCreateMaterial("voxel");
	size_t uploads = 0;
	bool finishedAny = false;

	for (auto it = pendingVoxelBuilds.begin(); it != pendingVoxelBuilds.end();)
	{
		const std::shared_ptr<PendingVoxelChunk>& pending = *it;
		if (!pending->handle.isComplete())
		{
			++it;
			continue;
		}
		pending->handle.wait();
		if (!pending->cancelled && pending->entity != entt::null && registry.valid(pending->entity))
		{
			applyVoxelChunkMesh(pending->entity, *pending->mesh, pending->stats,
				pending->glassMesh, pending->glassStats, material);
			if (auto* chunkComp = registry.try_get<VoxelChunkComponent>(pending->entity))
			{
				if (auto* worldComp = registry.try_get<VoxelWorldComponent>(chunkComp->world))
				{
					if (worldComp->pendingChunks > 0)
						worldComp->pendingChunks -= 1;
					if (worldComp->pendingChunks == 0)
					{
						worldComp->building = false;
						finishedAny = true;
						// V-04：整世界落地后统计 arena 覆盖率；容量不够时一眼能看到
						// 有多少块回退成独立 GPU 缓冲，而不是等 draw call 数偏高才猜。
						uint32_t totalChunks = 0u;
						uint32_t arenaChunks = 0u;
						uint64_t arenaVertices = 0u;
						uint64_t arenaIndices = 0u;
						for (auto [chunkEntity, stats] :
						     registry.view<VoxelChunkComponent>().each())
						{
							(void)chunkEntity;
							if (stats.world != chunkComp->world)
								continue;
							totalChunks += 1u;
							if (stats.arenaIndexBase != TerrainMeshArena::kInvalidOffset)
							{
								arenaChunks += 1u;
								arenaVertices += stats.arenaVertexCount;
								arenaIndices += stats.arenaIndexCount;
							}
						}
						std::cout << "[Voxel] world build complete | chunks=" << totalChunks
						          << " arena=" << arenaChunks << " vertices=" << arenaVertices
						          << " indices=" << arenaIndices << std::endl;
					}
				}
			}
		}
		it = pendingVoxelBuilds.erase(it);
		if (++uploads >= kMaxUploadsPerFrame)
			break;
	}

	if (finishedAny || uploads > 0)
	{
		refreshSpatialIndex();
		refreshTransformsAndVisibility();
	}
}

void Scene::waitForVoxelBuilds()
{
	while (!pendingVoxelBuilds.empty())
	{
		processVoxelChunkBuilds();
		if (!pendingVoxelBuilds.empty())
			std::this_thread::yield();
	}
}


entt::entity Scene::findVoxelChunk(entt::entity world, int32_t chunkX, int32_t chunkZ) const
{
    for (auto [entity, chunk] : registry.view<VoxelChunkComponent>().each())
    {
        if (chunk.world == world && chunk.chunkX == chunkX && chunk.chunkZ == chunkZ)
            return entity;
    }
    return entt::null;
}

uint8_t Scene::getVoxelBlock(entt::entity world, int32_t x, int32_t y, int32_t z) const
{
    const int32_t chunkX = static_cast<int32_t>(x >> voxel::Chunk::kSizeShift);
    const int32_t chunkZ = static_cast<int32_t>(z >> voxel::Chunk::kSizeShift);
    const entt::entity chunkEntity = findVoxelChunk(world, chunkX, chunkZ);
    if (chunkEntity == entt::null)
        return static_cast<uint8_t>(voxel::BlockId::Air);
    const VoxelChunkComponent& chunkComp = registry.get<VoxelChunkComponent>(chunkEntity);
    if (!chunkComp.chunk)
        return static_cast<uint8_t>(voxel::BlockId::Air);
    return chunkComp.chunk->get(x & voxel::Chunk::kSizeMask, y, z & voxel::Chunk::kSizeMask);
}

int32_t Scene::placeVoxelGlassDemo(entt::entity world)
{
    if (registry.try_get<VoxelWorldComponent>(world) == nullptr)
        return 0;

    const uint8_t glass = static_cast<uint8_t>(voxel::BlockId::Glass);
    const int32_t baseY = 12;
    std::vector<entt::entity> dirtyChunks;
    int32_t placed = 0;

    const auto put = [&](int32_t x, int32_t y, int32_t z)
    {
        const entt::entity chunkEntity = findVoxelChunk(world,
            x >> voxel::Chunk::kSizeShift, z >> voxel::Chunk::kSizeShift);
        if (chunkEntity == entt::null)
            return;
        VoxelChunkComponent& chunkComp = registry.get<VoxelChunkComponent>(chunkEntity);
        if (!chunkComp.chunk)
            return;

        const int32_t localX = x & voxel::Chunk::kSizeMask;
        const int32_t localZ = z & voxel::Chunk::kSizeMask;
        if (chunkComp.chunk->get(localX, y, localZ) == glass)
            return;
        chunkComp.chunk->set(localX, y, localZ, glass);
        ++placed;
        if (std::find(dirtyChunks.begin(), dirtyChunks.end(), chunkEntity) == dirtyChunks.end())
            dirtyChunks.push_back(chunkEntity);
    };

    // 十字交叉的两片玻璃墙：交叉处的玻璃-玻璃共面必须被剔除，
    // 从近处看不会出现"自己挡自己"的深色接缝。
    for (int32_t x = 6; x <= 26; ++x)
        for (int32_t y = baseY; y < baseY + 9; ++y)
            put(x, y, 16);
    for (int32_t z = 6; z <= 26; ++z)
        for (int32_t y = baseY; y < baseY + 9; ++y)
            put(16, y, z);

    // 更靠近相机的一片独立玻璃：两片玻璃之间的前后顺序靠这里目测。
    for (int32_t x = 10; x <= 22; ++x)
        for (int32_t y = baseY + 2; y < baseY + 7; ++y)
            put(x, y, 26);

    for (entt::entity chunkEntity : dirtyChunks)
        rebuildVoxelChunk(chunkEntity);

    return placed;
}

bool Scene::setVoxelBlock(entt::entity world, int32_t x, int32_t y, int32_t z, uint8_t blockId)
{
    const int32_t chunkX = static_cast<int32_t>(x >> voxel::Chunk::kSizeShift);
    const int32_t chunkZ = static_cast<int32_t>(z >> voxel::Chunk::kSizeShift);
    const entt::entity chunkEntity = findVoxelChunk(world, chunkX, chunkZ);
    if (chunkEntity == entt::null)
        return false;

    VoxelChunkComponent& chunkComp = registry.get<VoxelChunkComponent>(chunkEntity);
    if (!chunkComp.chunk)
        return false;

    const int32_t localX = x & voxel::Chunk::kSizeMask;
    const int32_t localZ = z & voxel::Chunk::kSizeMask;
    if (chunkComp.chunk->get(localX, y, localZ) == blockId)
        return false;
    chunkComp.chunk->set(localX, y, localZ, blockId);

    rebuildVoxelChunk(chunkEntity);

    // 边界格会改变邻块朝外的面（被挡住 vs 露出），必须一起重建。
    const int32_t maxLocal = voxel::Chunk::kSize - 1;
    const int32_t offsetX = (localX == 0) ? -1 : ((localX == maxLocal) ? 1 : 0);
    const int32_t offsetZ = (localZ == 0) ? -1 : ((localZ == maxLocal) ? 1 : 0);
    if (offsetX != 0)
    {
        const entt::entity other = findVoxelChunk(world, chunkX + offsetX, chunkZ);
        if (other != entt::null)
            rebuildVoxelChunk(other);
    }
    if (offsetZ != 0)
    {
        const entt::entity other = findVoxelChunk(world, chunkX, chunkZ + offsetZ);
        if (other != entt::null)
            rebuildVoxelChunk(other);
    }
    if (offsetX != 0 && offsetZ != 0)
    {
        const entt::entity other = findVoxelChunk(world, chunkX + offsetX, chunkZ + offsetZ);
        if (other != entt::null)
            rebuildVoxelChunk(other);
    }
    return true;
}

bool Scene::sampleVoxelGroundHeight(int32_t x, int32_t z, int32_t& outY,
                                    entt::entity* outChunk,
                                    entt::entity worldFilter) const
{
    for (auto [chunkEntity, chunkComp] : registry.view<VoxelChunkComponent>().each())
    {
        if (!chunkComp.chunk)
            continue;
        if (worldFilter != entt::null && chunkComp.world != worldFilter)
            continue;
        if (static_cast<int32_t>(x >> voxel::Chunk::kSizeShift) != chunkComp.chunkX)
            continue;
        if (static_cast<int32_t>(z >> voxel::Chunk::kSizeShift) != chunkComp.chunkZ)
            continue;

        const int32_t localX = x & voxel::Chunk::kSizeMask;
        const int32_t localZ = z & voxel::Chunk::kSizeMask;
        for (int32_t y = voxel::Chunk::kSize - 1; y >= 0; --y)
        {
            if (voxel::isSolid(chunkComp.chunk->get(localX, y, localZ)))
            {
                outY = chunkComp.baseY + y + 1;
                if (outChunk)
                    *outChunk = chunkEntity;
                return true;
            }
        }
    }
    return false;
}

bool Scene::raycastVoxelWorld(const glm::vec3& rayOrigin, const glm::vec3& rayDirection,
                              float maxDistance, glm::ivec3& outBlock,
                              glm::ivec3& outNormal, float& outDistance,
                              entt::entity* outChunk,
                              entt::entity worldFilter) const
{
    outDistance = maxDistance;
    bool hit = false;

    glm::vec3 direction = rayDirection;
    const float directionLength = glm::length(direction);
    if (directionLength < 1e-6f)
        return false;
    direction /= directionLength;

    // 逐 chunk 先做 AABB 粗筛，再在命中的 chunk 内做 Amanatides-Woo DDA。
    // chunk 数量只有几十，线性遍历足够。
    for (auto [chunkEntity, chunkComp] : registry.view<VoxelChunkComponent>().each())
    {
        if (!chunkComp.chunk)
            continue;
        if (worldFilter != entt::null && chunkComp.world != worldFilter)
            continue;

        const float size = static_cast<float>(voxel::Chunk::kSize);
        const glm::vec3 chunkMin(static_cast<float>(chunkComp.chunkX) * size,
                                 static_cast<float>(chunkComp.baseY),
                                 static_cast<float>(chunkComp.chunkZ) * size);
        const glm::vec3 chunkMax = chunkMin + glm::vec3(size);

        float entry = 0.0f;
        float exitDistance = maxDistance;
        bool intersects = true;
        int entryAxis = -1;
        for (int axis = 0; axis < 3 && intersects; ++axis)
        {
            const float origin = rayOrigin[axis];
            const float dir = direction[axis];
            if (std::abs(dir) < 1e-8f)
            {
                if (origin < chunkMin[axis] || origin > chunkMax[axis])
                    intersects = false;
                continue;
            }
            float near = (chunkMin[axis] - origin) / dir;
            float far = (chunkMax[axis] - origin) / dir;
            if (near > far)
                std::swap(near, far);
            if (near > entry)
            {
                entry = near;
                entryAxis = axis;
            }
            exitDistance = std::min(exitDistance, far);
            if (entry > exitDistance)
                intersects = false;
        }
        if (!intersects)
            continue;

        // 起点抬进 chunk 内部一点，避免浮点恰好落在边界格。
        float t = std::max(entry, 0.0f) + 1e-4f;
        const glm::vec3 position = rayOrigin + direction * t;
        glm::ivec3 cell(static_cast<int32_t>(std::floor(position.x)),
                        static_cast<int32_t>(std::floor(position.y)),
                        static_cast<int32_t>(std::floor(position.z)));
        // 命中格的外法线必须是轴对齐的：放置方块落在“鼠标指向的那一面”外侧。
        // 早期版本直接写 -step，射线斜着走时会得到 (-1,-1,-1) 这样的对角偏移，
        // 方块就会出现在鼠标旁边的斜角上。
        glm::ivec3 faceNormal(0);
        if (entry > 0.0f && entryAxis >= 0)
            faceNormal[entryAxis] = (direction[entryAxis] > 0.0f) ? -1 : 1;
        glm::ivec3 step(0);
        glm::vec3 next(0.0f);
        glm::vec3 delta(0.0f);
        for (int axis = 0; axis < 3; ++axis)
        {
            const float dir = direction[axis];
            if (std::abs(dir) < 1e-8f)
            {
                step[axis] = 0;
                next[axis] = std::numeric_limits<float>::max();
                delta[axis] = std::numeric_limits<float>::max();
                continue;
            }
            step[axis] = (dir > 0.0f) ? 1 : -1;
            const float boundary = static_cast<float>(cell[axis] + (dir > 0.0f ? 1 : 0));
            next[axis] = (boundary - position[axis]) / dir;
            delta[axis] = std::abs(1.0f / dir);
        }

        const glm::ivec3 chunkCellMin(chunkComp.chunkX * voxel::Chunk::kSize,
                                      chunkComp.baseY,
                                      chunkComp.chunkZ * voxel::Chunk::kSize);
        const glm::ivec3 chunkCellMax = chunkCellMin + glm::ivec3(voxel::Chunk::kSize);

        while (true)
        {
            if (cell.x < chunkCellMin.x || cell.x >= chunkCellMax.x ||
                cell.z < chunkCellMin.z || cell.z >= chunkCellMax.z ||
                cell.y < chunkCellMin.y || cell.y >= chunkCellMax.y)
                break;

            const uint8_t block = chunkComp.chunk->get(cell.x - chunkCellMin.x,
                                                       cell.y - chunkCellMin.y,
                                                       cell.z - chunkCellMin.z);
            if (voxel::isSolid(block))
            {
                if (t < outDistance)
                {
                    outDistance = t;
                    outBlock = cell;
                    glm::ivec3 normal = faceNormal;
                    if (normal == glm::ivec3(0))
                    {
                        // 射线起点已经在方块内部（贴脸挖）：没有"进来的那一面"，
                        // 用视线主轴反向兜底，保证放置位置仍是相邻格而不是原地。
                        const glm::vec3 a = glm::abs(direction);
                        const int axis = (a.x > a.y) ? ((a.x > a.z) ? 0 : 2)
                                                        : ((a.y > a.z) ? 1 : 2);
                        normal[axis] = (direction[axis] > 0.0f) ? -1 : 1;
                    }
                    outNormal = normal;
                    if (outChunk)
                        *outChunk = chunkEntity;
                    hit = true;
                }
                break;
            }

            const int axis = (next.x < next.y) ? ((next.x < next.z) ? 0 : 2)
                                               : ((next.y < next.z) ? 1 : 2);
            t = next[axis];
            if (t > exitDistance || t > maxDistance)
                break;
            cell[axis] += step[axis];
            next[axis] += delta[axis];
            faceNormal = glm::ivec3(0);
            faceNormal[axis] = (step[axis] > 0) ? -1 : 1;
        }
    }

    return hit;
}

bool Scene::voxelSelfTest()
{
    if (!device || !descriptorManager)
        return false;

    const entt::entity world = createVoxelWorld(4242ull, 1, 0);
    waitForVoxelBuilds();
    if (world == entt::null)
    {
        std::cerr << "[Voxel] selfTest: createVoxelWorld failed" << std::endl;
        return false;
    }

    uint32_t chunkCount = 0;
    for (auto [entity, chunk] : registry.view<VoxelChunkComponent>().each())
    {
        if (chunk.world == world)
            ++chunkCount;
    }

    // F3-g 异步构建：作业全部回收后，每个 chunk 都该挂上 MeshComponent，
    // 世界组件也要退出 building 状态，否则就是"占位实体永远不落地"。
    size_t meshedChunks = 0;
    size_t boundedChunks = 0;
    for (auto [entity, chunk] : registry.view<VoxelChunkComponent>().each())
    {
        if (chunk.world != world)
            continue;
        if (registry.all_of<MeshComponent>(entity))
            ++meshedChunks;
        if (registry.all_of<WorldBoundsComponent>(entity))
            ++boundedChunks;
    }
    bool buildingDone = false;
    if (const auto* worldComp = registry.try_get<VoxelWorldComponent>(world))
        buildingDone = !worldComp->building && worldComp->pendingChunks == 0;

    const auto cleanup = [this, world]()
    {
        std::vector<entt::entity> toDestroy;
        for (auto [entity, chunk] : registry.view<VoxelChunkComponent>().each())
        {
            if (chunk.world == world)
                toDestroy.push_back(entity);
        }
        for (entt::entity entity : toDestroy)
            destroyEntity(entity);
        destroyEntity(world);
    };

    if (meshedChunks != chunkCount || boundedChunks != chunkCount || !buildingDone)
    {
        // bounding 缺失 = updateVisibility() 会把 chunk 全部剔除，画面全黑、
        // draw calls=0。这个断言专门守住 F3-g 异步上传后的空间索引登记。
        std::cerr << "[Voxel] selfTest: async build incomplete (meshed=" << meshedChunks
                  << " bounded=" << boundedChunks << " expected=" << chunkCount
                  << " buildingDone=" << buildingDone << ")" << std::endl;
        cleanup();
        return false;
    }

    if (chunkCount != 9)
    {
        std::cerr << "[Voxel] selfTest: expected 9 chunks, got " << chunkCount << std::endl;
        cleanup();
        return false;
    }

    // 从高空垂直向下打：必须先命中草皮方块，法线朝上。
    glm::ivec3 hitBlock(0);
    glm::ivec3 hitNormal(0);
    float hitDistance = 0.0f;
    const glm::vec3 rayOrigin(16.5f, 60.0f, 16.5f);
    const bool hitGround = raycastVoxelWorld(rayOrigin, glm::vec3(0.0f, -1.0f, 0.0f),
                                             100.0f, hitBlock, hitNormal, hitDistance,
                                             nullptr, world);
    if (!hitGround || hitNormal != glm::ivec3(0, 1, 0))
    {
        std::cerr << "[Voxel] selfTest: raycast did not hit ground from above" << std::endl;
        cleanup();
        return false;
    }

    // 斜射：命中面的外法线必须是轴对齐的（只有一个分量是 ±1）。
    // 之前直接写 -step，斜着看的时候会得到 (-1,-1,-1)，右键放的方块就会
    // 落到命中格的对角位置 —— 用户报的"生成位置和鼠标不一致"就是这个。
    {
        glm::ivec3 sideBlock(0);
        glm::ivec3 sideNormal(0);
        float sideDistance = 0.0f;
        const glm::vec3 sideOrigin(0.5f, 40.0f, 0.5f);
        const glm::vec3 sideDir = glm::normalize(glm::vec3(1.0f, -0.65f, 1.0f));
        const bool sideHit = raycastVoxelWorld(sideOrigin, sideDir, 200.0f, sideBlock,
                                               sideNormal, sideDistance, nullptr, world);
        const int components = (sideNormal.x != 0 ? 1 : 0) + (sideNormal.y != 0 ? 1 : 0) +
                               (sideNormal.z != 0 ? 1 : 0);
        const int magnitude = std::abs(sideNormal.x) + std::abs(sideNormal.y) +
                              std::abs(sideNormal.z);
        const glm::ivec3 placeBlock = sideBlock + sideNormal;
        const int manhattan = std::abs(placeBlock.x - sideBlock.x) +
                              std::abs(placeBlock.y - sideBlock.y) +
                              std::abs(placeBlock.z - sideBlock.z);
        if (!sideHit || components != 1 || magnitude != 1 || manhattan != 1)
        {
            std::cerr << "[Voxel] selfTest: diagonal ray normal must be axis aligned ("
                      << sideNormal.x << "," << sideNormal.y << "," << sideNormal.z << ")"
                      << std::endl;
            cleanup();
            return false;
        }
    }

    const uint8_t original = getVoxelBlock(world, hitBlock.x, hitBlock.y, hitBlock.z);
    if (!voxel::isSolid(original))
    {
        std::cerr << "[Voxel] selfTest: hit block is not solid" << std::endl;
        cleanup();
        return false;
    }

    // V-04：编辑必须重建 arena 切片。早期 rebuildVoxelChunk() 自己建 Model、
    // 不归还旧切片，arenaIndexBase 仍指向旧几何，画面会停在编辑前。
    const int32_t editChunkX = static_cast<int32_t>(hitBlock.x >> voxel::Chunk::kSizeShift);
    const int32_t editChunkZ = static_cast<int32_t>(hitBlock.z >> voxel::Chunk::kSizeShift);
    const entt::entity editedChunk = findVoxelChunk(world, editChunkX, editChunkZ);
    uint32_t arenaIndexBefore = TerrainMeshArena::kInvalidOffset;
    if (editedChunk != entt::null)
    {
        if (const VoxelChunkComponent* edited = registry.try_get<VoxelChunkComponent>(editedChunk))
            arenaIndexBefore = edited->arenaIndexBase;
    }
    const bool hadArenaSlice = arenaIndexBefore != TerrainMeshArena::kInvalidOffset;

    // 挖掉这块之后同一射线必须打到更低的方块（深度必须变大）。
    if (!setVoxelBlock(world, hitBlock.x, hitBlock.y, hitBlock.z,
                       static_cast<uint8_t>(voxel::BlockId::Air)))
    {
        std::cerr << "[Voxel] selfTest: setVoxelBlock(Air) failed" << std::endl;
        cleanup();
        return false;
    }
    glm::ivec3 dugBlock(0);
    glm::ivec3 dugNormal(0);
    float dugDistance = 0.0f;
    const bool hitAfterDig = raycastVoxelWorld(rayOrigin, glm::vec3(0.0f, -1.0f, 0.0f),
                                               100.0f, dugBlock, dugNormal, dugDistance,
                                               nullptr, world);
    const bool dugDeeper = hitAfterDig &&
                           (dugBlock.y < hitBlock.y) &&
                           (dugDistance > hitDistance);
    bool arenaRebuilt = false;
    if (editedChunk != entt::null)
    {
        if (const VoxelChunkComponent* edited = registry.try_get<VoxelChunkComponent>(editedChunk))
        {
            arenaRebuilt = hadArenaSlice &&
                           edited->arenaIndexBase != TerrainMeshArena::kInvalidOffset &&
                           edited->arenaIndexBase != arenaIndexBefore;
        }
    }
    if (!arenaRebuilt)
    {
        std::cerr << "[Voxel] selfTest: edited chunk arena slice not rebuilt (before="
                  << arenaIndexBefore << " hadSlice=" << (hadArenaSlice ? 1 : 0)
                  << " chunk=" << static_cast<uint32_t>(editedChunk) << ")" << std::endl;
    }

    // 放回去（模拟"建造"），同一位置必须恢复成原来的方块。
    if (!setVoxelBlock(world, hitBlock.x, hitBlock.y, hitBlock.z, original))
    {
        std::cerr << "[Voxel] selfTest: setVoxelBlock(restore) failed" << std::endl;
        cleanup();
        return false;
    }
    const bool restored = getVoxelBlock(world, hitBlock.x, hitBlock.y, hitBlock.z) == original;

    // 地面高度查询必须与射线命中的方块一致。
    int32_t groundY = 0;
    const bool sampled = sampleVoxelGroundHeight(hitBlock.x, hitBlock.z, groundY,
                                                 nullptr, world);
    const bool groundMatches = sampled && groundY == hitBlock.y + 1;

    // F3-b：在命中面上"盖一格"，同一列的地面高度必须随之抬升。
    bool placedOnFace = false;
    {
        const int32_t placeY = hitBlock.y + hitNormal.y;
        const uint8_t stone = static_cast<uint8_t>(voxel::BlockId::Stone);
        if (getVoxelBlock(world, hitBlock.x, placeY, hitBlock.z) ==
                static_cast<uint8_t>(voxel::BlockId::Air) &&
            setVoxelBlock(world, hitBlock.x, placeY, hitBlock.z, stone))
        {
            int32_t placedGroundY = 0;
            placedOnFace = sampleVoxelGroundHeight(hitBlock.x, hitBlock.z, placedGroundY,
                                                   nullptr, world) &&
                           placedGroundY == placeY + 1;
            // 收拾干净，后面的断言还按原来的高度算。
            setVoxelBlock(world, hitBlock.x, placeY, hitBlock.z,
                          static_cast<uint8_t>(voxel::BlockId::Air));
        }
    }

    // F3-c：地面查询（角色控制器用的那条路径）也必须看见体素方块。
    float worldHeight = 0.0f;
    entt::entity groundEntity = entt::null;
    const bool groundQuery = queryGroundAtWorld(static_cast<float>(hitBlock.x) + 0.5f,
                                                static_cast<float>(hitBlock.z) + 0.5f,
                                                worldHeight, groundEntity, nullptr);
    const bool groundIsVoxel = groundQuery &&
                               groundEntity != entt::null &&
                               registry.all_of<VoxelChunkComponent>(groundEntity) &&
                               std::abs(worldHeight - static_cast<float>(hitBlock.y + 1)) < 0.01f;

    // F3-c：让角色站在方块顶上。放一个角色在命中列上方 3 米，跑 60 帧它必须落到
    // 方块顶面、而不是穿过去或者停在空中。
    // 场景里可能还叠着地形：地形更高时 queryGroundAtWorld 会返回地形，
    // 这不是体素分支坏了。所以仅在“没有地形”时要求严格命中体素顶面。
    const bool terrainPresent = registry.view<TerrainComponent>().size() > 0;
    bool characterGrounded = false;
    bool characterLanded = false;
    {
        // 场景里可能叠着地形：出生点落在山体内部时角色会被地形碰撞卡住，
        // 既踩不到体素顶面也拿不到 grounded。起始高度取体素顶面与地形表面的较大者。
        float spawnY = static_cast<float>(hitBlock.y) + 3.5f;
        float terrainY = 0.0f;
        if (terrainPresent &&
            sampleTerrainGroundHeightWorld(static_cast<float>(hitBlock.x) + 0.5f,
                                           static_cast<float>(hitBlock.z) + 0.5f,
                                           terrainY) &&
            terrainY + 1.0f > spawnY)
            spawnY = terrainY + 1.0f;
        const entt::entity character = createCharacterEntity(
            "Voxel Test Character",
            glm::vec3(static_cast<float>(hitBlock.x) + 0.5f,
                      spawnY,
                      static_cast<float>(hitBlock.z) + 0.5f));
        for (int frame = 0; frame < 60; ++frame)
        {
            CharacterMoveResult moveResult;
            updateCharacterController(character, glm::vec3(0.0f), false, 1.0f / 60.0f,
                                      moveResult);
        }
        const auto* testTransform = registry.try_get<TransformComponent>(character);
        const auto* testController = registry.try_get<CharacterControllerComponent>(character);
        if (testTransform != nullptr && testController != nullptr)
        {
            const float restingY = testTransform->getTranslation().y;
            characterGrounded = testController->grounded;
            characterLanded = characterGrounded &&
                              std::abs(restingY - (static_cast<float>(hitBlock.y) + 1.0f)) < 0.05f;
        }
        destroyEntity(character);
    }

    // F3 持久化：差分捕获必须精确 —— 挖掉一格恰好产生一条 Air 记录，放回后清零。
    // 这里只验证 capture（序列化本体在编辑器的 JSON 往返用例里覆盖），
    // 避免在自检里 buildFromDescription 把宿主场景整个清掉。
    bool persistCapture = false;
    bool persistRestore = false;
    {
        const int32_t chunkX = voxel::Chunk::toChunkCoord(hitBlock.x);
        const int32_t chunkZ = voxel::Chunk::toChunkCoord(hitBlock.z);
        const int32_t localX = voxel::Chunk::toLocal(hitBlock.x);
        const int32_t localY = voxel::Chunk::toLocal(hitBlock.y);
        const int32_t localZ = voxel::Chunk::toLocal(hitBlock.z);

        auto scanEdits = [&](const scene::SceneDescription& description, bool& foundAir)
        {
            size_t total = 0;
            foundAir = false;
            for (const scene::VoxelWorldDescription& worldDesc : description.voxelWorlds)
            {
                if (worldDesc.seed != 4242ull)
                    continue;
                for (const scene::VoxelChunkDescription& chunkDesc : worldDesc.chunks)
                {
                    if (chunkDesc.chunkX != chunkX || chunkDesc.chunkZ != chunkZ)
                        continue;
                    for (const scene::VoxelBlockEdit& edit : chunkDesc.edits)
                    {
                        ++total;
                        if (edit.x == localX && edit.y == localY && edit.z == localZ &&
                            edit.block == static_cast<uint8_t>(voxel::BlockId::Air))
                            foundAir = true;
                    }
                }
            }
            return total;
        };

        if (setVoxelBlock(world, hitBlock.x, hitBlock.y, hitBlock.z,
                          static_cast<uint8_t>(voxel::BlockId::Air)))
        {
            bool foundAir = false;
            const size_t editsAfterDig = scanEdits(captureDescription(), foundAir);
            persistCapture = foundAir && editsAfterDig == 1;

            setVoxelBlock(world, hitBlock.x, hitBlock.y, hitBlock.z, original);
            bool foundRestored = false;
            const size_t editsAfterRestore = scanEdits(captureDescription(), foundRestored);
            persistRestore = !foundRestored && editsAfterRestore == 0;
        }
    }

    cleanup();

    const bool groundOk = groundIsVoxel || terrainPresent;
    const bool characterOk = characterLanded || (terrainPresent && characterGrounded);
    if (!dugDeeper || !restored || !groundMatches || !groundOk ||
        !characterOk || !placedOnFace || !persistCapture || !persistRestore ||
        !arenaRebuilt)
    {
        std::cerr << "[Voxel] selfTest: dig/place/ground mismatch (groundIsVoxel="
                  << groundIsVoxel << " characterLanded=" << characterLanded
                  << " placedOnFace=" << placedOnFace
                  << " arenaRebuilt=" << (arenaRebuilt ? 1 : 0) << ")" << std::endl;
        return false;
    }

    std::cout << "[Voxel] scene selfTest PASS | chunks=" << chunkCount
              << " hit=(" << hitBlock.x << "," << hitBlock.y << "," << hitBlock.z << ")"
              << " dugDeeper=" << (dugDeeper ? 1 : 0)
              << " restored=" << (restored ? 1 : 0)
              << " groundY=" << groundY
              << " characterLanded=" << (characterLanded ? 1 : 0)
              << " placedOnFace=" << (placedOnFace ? 1 : 0)
              << " arenaRebuilt=" << (arenaRebuilt ? 1 : 0)
              << " persistCapture=" << (persistCapture ? 1 : 0)
              << " persistRestore=" << (persistRestore ? 1 : 0) << std::endl;
    return true;
}

bool Scene::rebuildVoxelChunk(entt::entity chunkEntity)
{
    if (!device)
        return false;

    VoxelChunkComponent* chunkComp = registry.try_get<VoxelChunkComponent>(chunkEntity);
    // V-01：glass-only chunk 没有不透明 Model，所以 MeshComponent 是可选的。
    if (chunkComp == nullptr || !chunkComp->chunk)
        return false;

    terrain::TerrainMeshData mesh;
    voxel::MeshStats stats;
    if (!voxel::buildMesh(*chunkComp->chunk, mesh, &stats))
        return false;

    std::shared_ptr<terrain::TerrainMeshData> glassMesh = std::make_shared<terrain::TerrainMeshData>();
    voxel::GlassStats glassStats;
    if (!voxel::buildGlassMesh(*chunkComp->chunk, *glassMesh, &glassStats))
        return false;

    // 编辑后的重建也必须走 applyVoxelChunkMesh()：它负责归还旧 arena 切片、
    // 把临时 Model 拷进共享 arena 并释放 GPU 缓冲、复用已有材质槽。
    // 早期这里自己建 Model 并直接替换 MeshComponent，结果旧切片没归还、
    // arena 基址仍指向旧几何，编辑过的 chunk 会继续画编辑前的网格。
    std::shared_ptr<Material> material;
    if (const MaterialComponent* materialComp = registry.try_get<MaterialComponent>(chunkEntity))
        material = materialComp->material;
    if (!material)
        material = materialSystem.getOrCreateMaterial("voxel");

    if (!applyVoxelChunkMesh(chunkEntity, mesh, stats, glassMesh, glassStats, material))
        return false;

    refreshTransformsAndVisibility();
    return true;
}
