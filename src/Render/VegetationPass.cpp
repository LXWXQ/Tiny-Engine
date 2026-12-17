#include "VegetationPass.h"

#include "AssetPaths.h"
#include "RHI/GBuffer.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"
#include "Vegetation/VegetationGenerator.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <unordered_map>

namespace
{
constexpr VkDeviceSize kGrassInstanceBytes =
    static_cast<VkDeviceSize>(vegetation::kMaxGrassInstances) *
    sizeof(vegetation::Instance);
constexpr VkDeviceSize kTreeInstanceBytes =
    static_cast<VkDeviceSize>(vegetation::kMaxTreeInstances) *
    sizeof(vegetation::Instance);

float smoothStep(float edge0, float edge1, float x)
{
    const float t = glm::clamp((x - edge0) / glm::max(edge1 - edge0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Mirrors terrainHash21 / terrainValueNoise / terrainFbm in shaders/mrt.frag
// so the scatter follows the same climate fields the terrain shader uses to
// paint the biome colours.
float terrainHash21(const glm::vec2& p)
{
    glm::vec2 q = glm::fract(p * glm::vec2(127.1f, 311.7f));
    q += glm::dot(q, glm::vec2(q.y, q.x) + 34.23f);
    return glm::fract(q.x * q.y);
}

float terrainValueNoise(const glm::vec2& p)
{
    const glm::vec2 i = glm::floor(p);
    const glm::vec2 f = glm::fract(p);
    const glm::vec2 u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    const float ha = terrainHash21(i) * 6.2831853f;
    const float hb = terrainHash21(i + glm::vec2(1.0f, 0.0f)) * 6.2831853f;
    const float hc = terrainHash21(i + glm::vec2(0.0f, 1.0f)) * 6.2831853f;
    const float hd = terrainHash21(i + glm::vec2(1.0f, 1.0f)) * 6.2831853f;
    const float a = std::cos(ha) * f.x + std::sin(ha) * f.y;
    const float b = std::cos(hb) * (f.x - 1.0f) + std::sin(hb) * f.y;
    const float c = std::cos(hc) * f.x + std::sin(hc) * (f.y - 1.0f);
    const float d = std::cos(hd) * (f.x - 1.0f) + std::sin(hd) * (f.y - 1.0f);
    const float n = glm::mix(glm::mix(a, b, u.x), glm::mix(c, d, u.x), u.y);
    return glm::clamp(0.567f + n * 0.95f, 0.0f, 1.0f);
}

float terrainFbm(const glm::vec2& p)
{
    const glm::vec2 r1(0.80f, 0.60f);
    const glm::vec2 r2(-0.60f, 0.80f);
    const glm::vec2 p1(glm::dot(p, r1), glm::dot(p, glm::vec2(-r1.y, r1.x)));
    const glm::vec2 p2(glm::dot(p, r2), glm::dot(p, glm::vec2(-r2.y, r2.x)));
    return 0.50f * terrainValueNoise(p) +
        0.30f * terrainValueNoise(p1 * 2.03f + glm::vec2(17.1f, 9.2f)) +
        0.20f * terrainValueNoise(p2 * 5.11f + glm::vec2(-7.7f, 23.4f));
}

// Same anchor/range as GeometrySystem::terrainShadingRange (private there):
// shoreline at the water level when it sits inside the heightfield.
void terrainShadingRangeLocal(const TerrainComponent& terrain, const EngineSettings& settings,
                              float& outMinY, float& outRange)
{
    float minY = terrain.config.baseHeight;
    float maxY = terrain.config.baseHeight + std::max(terrain.config.heightScale, 1e-4f);
    const terrain::HeightField* field = terrain.cpuHeightField.get();
    if (field != nullptr && field->maxValue > field->minValue)
    {
        minY = terrain.config.baseHeight + terrain.config.heightScale * field->minValue;
        maxY = terrain.config.baseHeight + terrain.config.heightScale * field->maxValue;
    }
    if (settings.waterEnabled && settings.waterLevel > minY + 0.05f &&
        settings.waterLevel < maxY - 0.5f)
    {
        minY = settings.waterLevel;
    }
    outMinY = minY;
    outRange = std::max(maxY - minY, 1e-4f);
}

// Biome density for a candidate scatter point: wet belts carry forest, dry
// belts carry scattered trees / thin meadow, beach and alpine rock stay bare.
float vegetationBiomeWeight(const glm::vec2& worldXZ, float height, float minY,
                            float heightRange, bool tree)
{
    const float range = glm::max(heightRange, 1e-4f);
    const float hRaw = glm::clamp((height - minY) / range, 0.0f, 1.0f);
    const float climateMid = terrainFbm(worldXZ * 0.0047f + glm::vec2(-4.1f, 9.2f));
    const float climateMoist = terrainFbm(
        (worldXZ + (climateMid - 0.5f) * 1500.0f) * 0.0011f + glm::vec2(7.3f, -2.9f));
    const float climateFine = terrainFbm(
        (worldXZ + (climateMoist - 0.5f) * 420.0f + (climateMid - 0.5f) * 160.0f) * 0.0170f +
        glm::vec2(3.6f, 1.4f));
    const float wetness = climateMoist + (climateMid - 0.5f) * 0.30f +
        (climateFine - 0.5f) * 0.12f;
    const float beltWet = smoothStep(0.485f, 0.575f, wetness);
    const float beltDry = smoothStep(0.485f, 0.575f, 1.0f - wetness);
    const float altLow = 1.0f - smoothStep(0.40f, 0.66f, hRaw);
    if (tree)
    {
        const float forest = beltWet * (0.20f + 1.05f * climateFine) * altLow;
        const float scatter = beltDry * (0.10f + 0.60f * (1.0f - climateFine)) * altLow * 0.45f;
        return glm::clamp(forest + scatter, 0.0f, 1.0f);
    }
    // Grass never grows on the beach band or in the alpine zone; bare-soil
    // climate thins it and the wet belts thicken it.
    const float beachTop = glm::clamp(range * 0.016f, 0.12f, 24.0f) * 0.60f;
    if (hRaw * range < beachTop || hRaw > 0.72f)
        return 0.0f;
    const float bareSoil = smoothStep(0.56f, 0.72f, climateFine * 0.55f + climateMid * 0.45f);
    const float thin = glm::mix(1.0f, 0.22f, bareSoil);
    const float belt = glm::mix(0.35f, 1.0f, glm::max(beltWet, 1.0f - beltDry * 0.5f));
    return glm::clamp(thin * belt * (0.40f + 0.60f * altLow), 0.0f, 1.0f);
}

bool sameParams(const vegetation::Params& a, const vegetation::Params& b)
{
    return a.grassDensity == b.grassDensity &&
           a.grassDistance == b.grassDistance &&
           a.grassHeight == b.grassHeight &&
           a.treeDensity == b.treeDensity &&
           a.treeDistance == b.treeDistance &&
           a.treeHeight == b.treeHeight &&
           a.windStrength == b.windStrength &&
           a.seed == b.seed &&
           a.grassColor == b.grassColor &&
           a.treeColor == b.treeColor &&
           a.trunkColor == b.trunkColor &&
           a.waterEnabled == b.waterEnabled &&
           a.waterLevel == b.waterLevel;
}

struct VegetationShadowPushConstantData
{
    alignas(16) glm::mat4 lightViewProjection{ 1.0f };
    alignas(16) glm::vec4 timeWind{ 0.0f }; // x=time, y=wind, z=mode
};
static_assert(sizeof(VegetationShadowPushConstantData) == 80,
              "vegetation shadow push constants must stay tightly packed");

struct TerrainHeightSampler
{
    struct Surface
    {
        glm::mat4 world{ 1.0f };
        glm::mat4 inverse{ 1.0f };
        float halfX = 0.0f;
        float halfZ = 0.0f;
        float boundRadius = 0.0f;
        glm::vec3 center{ 0.0f };
        const terrain::HeightField* field = nullptr;
    };

    static constexpr float kCellSize = 32.0f;
    std::vector<Surface> surfaces;
    std::unordered_map<uint64_t, std::vector<uint32_t>> cells;

    static uint64_t cellKey(int32_t x, int32_t z)
    {
        return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) |
            static_cast<uint32_t>(z);
    }

    explicit TerrainHeightSampler(const entt::registry& registry)
    {
        auto view = registry.view<TerrainComponent, WorldTransformComponent>();
        surfaces.reserve(view.size_hint());
        for (const entt::entity entity : view)
        {
            const TerrainComponent& terrain = view.get<TerrainComponent>(entity);
            const WorldTransformComponent& world = view.get<WorldTransformComponent>(entity);
            if (!terrain.generated || terrain.generating || !terrain.cpuHeightField ||
                !world.valid)
                continue;
            const terrain::HeightField& field = *terrain.cpuHeightField;
            if (field.width < 2u || field.height < 2u ||
                field.sizeX <= 0.0f || field.sizeZ <= 0.0f)
                continue;

            Surface surface;
            surface.world = world.matrix;
            surface.inverse = glm::inverse(world.matrix);
            surface.halfX = field.sizeX * 0.5f;
            surface.halfZ = field.sizeZ * 0.5f;
            const float radiusX = surface.halfX * glm::length(glm::vec3(world.matrix[0]));
            const float radiusZ = surface.halfZ * glm::length(glm::vec3(world.matrix[2]));
            surface.boundRadius = std::sqrt(radiusX * radiusX + radiusZ * radiusZ) + 0.01f;
            surface.center = glm::vec3(world.matrix[3]);
            surface.field = &field;
            surfaces.push_back(surface);
        }

        // 49 个流送 chunk 时逐点遍历所有 surface 仍然是主要开销；按 32m
        // 世界网格建一份粗索引，查询时只检查覆盖该格的 1~4 个 chunk。
        for (uint32_t i = 0; i < static_cast<uint32_t>(surfaces.size()); ++i)
        {
            const Surface& surface = surfaces[i];
            const int32_t minX = static_cast<int32_t>(std::floor(
                (surface.center.x - surface.boundRadius) / kCellSize));
            const int32_t maxX = static_cast<int32_t>(std::floor(
                (surface.center.x + surface.boundRadius) / kCellSize));
            const int32_t minZ = static_cast<int32_t>(std::floor(
                (surface.center.z - surface.boundRadius) / kCellSize));
            const int32_t maxZ = static_cast<int32_t>(std::floor(
                (surface.center.z + surface.boundRadius) / kCellSize));
            for (int32_t z = minZ; z <= maxZ; ++z)
                for (int32_t x = minX; x <= maxX; ++x)
                    cells[cellKey(x, z)].push_back(i);
        }
    }

    bool sample(float worldX, float worldZ, float& outHeight) const
    {
        const int32_t cellX = static_cast<int32_t>(std::floor(worldX / kCellSize));
        const int32_t cellZ = static_cast<int32_t>(std::floor(worldZ / kCellSize));
        const auto it = cells.find(cellKey(cellX, cellZ));
        if (it == cells.end())
            return false;

        bool found = false;
        for (const uint32_t index : it->second)
        {
            const Surface& surface = surfaces[index];
            if (std::abs(worldX - surface.center.x) > surface.boundRadius ||
                std::abs(worldZ - surface.center.z) > surface.boundRadius)
                continue;

            const glm::vec3 local = glm::vec3(surface.inverse *
                glm::vec4(worldX, 0.0f, worldZ, 1.0f));
            if (!std::isfinite(local.x) || !std::isfinite(local.z) ||
                local.x < -surface.halfX || local.x > surface.halfX ||
                local.z < -surface.halfZ || local.z > surface.halfZ)
                continue;

            const float localHeight = surface.field->worldHeightAt(local.x, local.z);
            const glm::vec3 worldPoint = glm::vec3(surface.world *
                glm::vec4(local.x, localHeight, local.z, 1.0f));
            if (!std::isfinite(worldPoint.y))
                continue;
            if (!found || worldPoint.y > outHeight)
            {
                found = true;
                outHeight = worldPoint.y;
            }
        }
        return found;
    }
};

uint64_t terrainSignature(const entt::registry& registry)
{
    uint64_t signature = 1469598103934665603ull;
    auto view = registry.view<TerrainComponent>();
    for (const entt::entity entity : view)
    {
        const TerrainComponent& terrain = view.get<TerrainComponent>(entity);
        signature ^= terrain.revision + 0x9e3779b97f4a7c15ull +
                     (signature << 6) + (signature >> 2);
        signature ^= static_cast<uint64_t>(terrain.generated ? 1u : 0u);
    }
    return signature;
}
} // namespace

VegetationPass::VegetationPass(Device& device, RenderGraph& graph,
                               RenderResources& resources,
                               VkDescriptorSetLayout globalSetLayout,
                               VkFormat depthFormat, Scene* scene)
    : device(device), renderGraph(graph), resources(resources), scene(scene),
      globalSetLayout(globalSetLayout), depthFormat(depthFormat)
{
    placement.grass.reserve(vegetation::kMaxGrassInstances);
    placement.trees.reserve(vegetation::kMaxTreeInstances);
}

VegetationPass::~VegetationPass()
{
    shadowPipeline.reset();
    vegetationPipeline.reset();
    if (shadowPipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), shadowPipelineLayout, nullptr);
        shadowPipelineLayout = VK_NULL_HANDLE;
    }
    if (pipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    destroyBuffers();
}

void VegetationPass::init()
{
    createBuffers();
    createPipeline();
    createShadowPipeline();
}

void VegetationPass::createHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                      const char* name, GpuBuffer& out)
{
    if (size == 0)
        throw std::runtime_error("VegetationPass: refusing to create an empty buffer");

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = usage;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                      VMA_ALLOCATION_CREATE_MAPPED_BIT | tiny_vmaNameFlag();
    allocInfo.pUserData = const_cast<char*>(name);

    VmaAllocationInfo allocationInfo{};
    if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &allocInfo,
                        &out.buffer, &out.allocation, &allocationInfo) != VK_SUCCESS)
        throw std::runtime_error(std::string("VegetationPass: buffer creation failed: ") + name);
    out.mapped = allocationInfo.pMappedData;
    out.size = size;
    if (out.mapped == nullptr)
        throw std::runtime_error(std::string("VegetationPass: buffer not mapped: ") + name);
}

void VegetationPass::createBuffers()
{
    vegetation::MeshData grassMesh;
    vegetation::MeshData coniferMesh;
    vegetation::MeshData broadleafMesh;
    std::string error;
    if (!vegetation::buildMeshes(grassMesh, coniferMesh, broadleafMesh, &error))
        throw std::runtime_error("VegetationPass: " + error);

    createHostBuffer(static_cast<VkDeviceSize>(grassMesh.vertices.size()) *
                         sizeof(Vertex),
                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                     "Vegetation.GrassVertices", grassVertexBuffer);
    std::memcpy(grassVertexBuffer.mapped, grassMesh.vertices.data(),
                grassMesh.vertices.size() * sizeof(Vertex));

    createHostBuffer(static_cast<VkDeviceSize>(grassMesh.indices.size()) *
                         sizeof(uint32_t),
                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                     "Vegetation.GrassIndices", grassIndexBuffer);
    std::memcpy(grassIndexBuffer.mapped, grassMesh.indices.data(),
                grassMesh.indices.size() * sizeof(uint32_t));
    grassIndexCount = static_cast<uint32_t>(grassMesh.indices.size());

    createHostBuffer(static_cast<VkDeviceSize>(coniferMesh.vertices.size()) *
                         sizeof(Vertex),
                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                     "Vegetation.ConiferVertices", treeVertexBuffer);
    std::memcpy(treeVertexBuffer.mapped, coniferMesh.vertices.data(),
                coniferMesh.vertices.size() * sizeof(Vertex));

    createHostBuffer(static_cast<VkDeviceSize>(coniferMesh.indices.size()) *
                         sizeof(uint32_t),
                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                     "Vegetation.ConiferIndices", treeIndexBuffer);
    std::memcpy(treeIndexBuffer.mapped, coniferMesh.indices.data(),
                coniferMesh.indices.size() * sizeof(uint32_t));
    treeIndexCount = static_cast<uint32_t>(coniferMesh.indices.size());

    createHostBuffer(static_cast<VkDeviceSize>(broadleafMesh.vertices.size()) *
                         sizeof(Vertex),
                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                     "Vegetation.BroadleafVertices", broadleafVertexBuffer);
    std::memcpy(broadleafVertexBuffer.mapped, broadleafMesh.vertices.data(),
                broadleafMesh.vertices.size() * sizeof(Vertex));

    createHostBuffer(static_cast<VkDeviceSize>(broadleafMesh.indices.size()) *
                         sizeof(uint32_t),
                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                     "Vegetation.BroadleafIndices", broadleafIndexBuffer);
    std::memcpy(broadleafIndexBuffer.mapped, broadleafMesh.indices.data(),
                broadleafMesh.indices.size() * sizeof(uint32_t));
    broadleafIndexCount = static_cast<uint32_t>(broadleafMesh.indices.size());

    static const char* const grassNames[kFramesInFlight] = {
        "Vegetation.GrassInstances.Frame0", "Vegetation.GrassInstances.Frame1"
    };
    static const char* const treeNames[kFramesInFlight] = {
        "Vegetation.TreeInstances.Frame0", "Vegetation.TreeInstances.Frame1"
    };
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        createHostBuffer(kGrassInstanceBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                         grassNames[frame], grassInstanceBuffers[frame]);
        createHostBuffer(kTreeInstanceBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                         treeNames[frame], treeInstanceBuffers[frame]);
    }

    std::cout << "[Vegetation] meshes | grassVerts=" << grassMesh.vertices.size()
              << " grassIndices=" << grassMesh.indices.size()
              << " coniferVerts=" << coniferMesh.vertices.size()
              << " coniferIndices=" << coniferMesh.indices.size()
              << " broadleafVerts=" << broadleafMesh.vertices.size()
              << " broadleafIndices=" << broadleafMesh.indices.size()
              << " maxGrass=" << vegetation::kMaxGrassInstances
              << " maxTrees=" << vegetation::kMaxTreeInstances << "\n";
}

void VegetationPass::destroyBuffers()
{
    auto destroy = [this](GpuBuffer& buffer)
    {
        if (buffer.buffer != VK_NULL_HANDLE)
            vmaDestroyBuffer(device.getVmaAllocator(), buffer.buffer, buffer.allocation);
        buffer = {};
    };
    destroy(grassVertexBuffer);
    destroy(grassIndexBuffer);
    destroy(treeVertexBuffer);
    destroy(treeIndexBuffer);
    destroy(broadleafVertexBuffer);
    destroy(broadleafIndexBuffer);
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        destroy(grassInstanceBuffers[frame]);
        destroy(treeInstanceBuffers[frame]);
    }
}

void VegetationPass::createPipeline()
{
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(VegetationPushConstantData);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &globalSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(device.getDevice(), &layoutInfo, nullptr,
                               &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("VegetationPass: pipeline layout creation failed");

    VkVertexInputBindingDescription bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].stride = sizeof(Vertex);
    bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    bindings[1].binding = 1;
    bindings[1].stride = sizeof(vegetation::Instance);
    bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

    VkVertexInputAttributeDescription attributes[7]{};
    attributes[0] = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, position)) };
    attributes[1] = { 1, 0, VK_FORMAT_R32G32B32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, color)) };
    attributes[2] = { 2, 0, VK_FORMAT_R32G32B32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, normal)) };
    attributes[3] = { 3, 0, VK_FORMAT_R32G32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, uv)) };
    attributes[4] = { 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, positionScale)) };
    attributes[5] = { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, rotationTint)) };
    attributes[6] = { 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, color)) };

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    config.pipelineLayout = pipelineLayout;
    config.colorAttachmentFormats = {
        GBufferFormat::Position, GBufferFormat::Normal,
        GBufferFormat::Albedo, GBufferFormat::Pbr,
        GBufferFormat::Velocity
    };
    config.depthAttachmentFormat = depthFormat;
    config.bindingDescriptions.assign(std::begin(bindings), std::end(bindings));
    config.attributeDescriptions.assign(std::begin(attributes), std::end(attributes));

    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    attachment.blendEnable = VK_FALSE;
    config.colorBlendAttachments.assign(5, attachment);
    config.colorBlendInfo.attachmentCount = 5;
    config.colorBlendInfo.pAttachments = config.colorBlendAttachments.data();

    // 植被必须遮挡后面的几何，也参与深度测试；alpha test 在片元里 discard，
    // 所以不需要按透明物体排序，也不会污染 G-Buffer 的深度。
    config.depthStencilInfo.depthTestEnable = VK_TRUE;
    config.depthStencilInfo.depthWriteEnable = VK_TRUE;
    config.depthStencilInfo.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    config.rasterizationInfo.cullMode = VK_CULL_MODE_NONE;

    vegetationPipeline = std::make_unique<Pipeline>(
        device, TINY_SHADER_DIR "vegetation.vert.spv",
        TINY_SHADER_DIR "vegetation.frag.spv", config);
}

void VegetationPass::createShadowPipeline()
{
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(VegetationShadowPushConstantData);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 0;
    layoutInfo.pSetLayouts = nullptr;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(device.getDevice(), &layoutInfo, nullptr,
                               &shadowPipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("VegetationPass: shadow pipeline layout creation failed");

    VkVertexInputBindingDescription bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].stride = sizeof(Vertex);
    bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    bindings[1].binding = 1;
    bindings[1].stride = sizeof(vegetation::Instance);
    bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

    // The shadow shader only consumes position plus the instance transform;
    // color.r is still needed there as the trunk/canopy wind mask.
    VkVertexInputAttributeDescription attributes[4]{};
    attributes[0] = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, position)) };
    attributes[1] = { 1, 0, VK_FORMAT_R32G32B32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, color)) };
    attributes[2] = { 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, positionScale)) };
    attributes[3] = { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, rotationTint)) };

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, 2048, 2048);
    config.pipelineLayout = shadowPipelineLayout;
    config.colorAttachmentFormats.clear();
    config.colorBlendAttachments.clear();
    config.colorBlendInfo.attachmentCount = 0;
    config.colorBlendInfo.pAttachments = nullptr;
    config.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
    config.depthStencilInfo.depthTestEnable = VK_TRUE;
    config.depthStencilInfo.depthWriteEnable = VK_TRUE;
    config.depthStencilInfo.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    config.rasterizationInfo.cullMode = VK_CULL_MODE_NONE;
    config.rasterizationInfo.depthBiasEnable = VK_FALSE;
    config.bindingDescriptions.assign(std::begin(bindings), std::end(bindings));
    config.attributeDescriptions.assign(std::begin(attributes), std::end(attributes));

    shadowPipeline = std::make_unique<Pipeline>(
        device, TINY_SHADER_DIR "vegetation_shadow.vert.spv",
        TINY_SHADER_DIR "shadow.frag.spv", config);
}

void VegetationPass::updatePlacement(FrameInfo& frameInfo,
                                     const glm::vec3& cameraPosition)
{
    if (scene == nullptr)
        return;

    vegetation::Params params;
    params.grassDensity = frameInfo.settings.vegetationGrassDensity;
    params.grassDistance = frameInfo.settings.vegetationGrassDistance;
    params.grassHeight = frameInfo.settings.vegetationGrassHeight;
    params.treeDensity = frameInfo.settings.vegetationTreeDensity;
    params.treeDistance = frameInfo.settings.vegetationTreeDistance;
    params.treeHeight = frameInfo.settings.vegetationTreeHeight;
    params.windStrength = frameInfo.settings.vegetationWindStrength;
    params.seed = frameInfo.settings.vegetationSeed;
    params.grassColor = frameInfo.settings.vegetationGrassColor;
    params.treeColor = frameInfo.settings.vegetationTreeColor;
    params.trunkColor = frameInfo.settings.vegetationTrunkColor;
    params.waterEnabled = frameInfo.settings.waterEnabled;
    params.waterLevel = frameInfo.settings.waterLevel;

    // Biome gate: mirror the terrain shader's climate split so trees claim the
    // wet belts, dry belts stay sparse, and the beach / alpine zones stay bare.
    float biomeMinY = 0.0f;
    float biomeRange = 1.0f;
    bool hasBiome = false;
    {
        auto terrainView = frameInfo.registry.view<TerrainComponent>();
        for (const entt::entity entity : terrainView)
        {
            terrainShadingRangeLocal(terrainView.get<TerrainComponent>(entity),
                                     frameInfo.settings, biomeMinY, biomeRange);
            hasBiome = true;
            break;
        }
    }
    if (hasBiome)
    {
        params.biomeWeight = [biomeMinY, biomeRange](float x, float z, float height,
                                                     bool tree) -> float
        {
            return vegetationBiomeWeight(glm::vec2(x, z), height, biomeMinY, biomeRange, tree);
        };
    }

    const uint64_t signature = terrainSignature(frameInfo.registry);
    sinceLastPlacement += frameInfo.frameTime;
    if (!hasTerrainSignature || signature != lastTerrainSignature)
    {
        // 流送期间 chunk 一直在增删：短暂等签名稳定再重排。连续编辑/流送时
        // 不能无限等待，下面的 forceRefresh 会保证最迟 0.5 秒刷新一次。
        lastTerrainSignature = signature;
        hasTerrainSignature = true;
        terrainStableSeconds = 0.0f;
    }
    else
    {
        terrainStableSeconds += frameInfo.frameTime;
    }

    const bool moved = !hasLastCamera ||
        glm::distance(cameraPosition, lastCameraPosition) > 6.0f;
    const bool paramsChanged = !sameParams(params, lastParams);
    const bool placementStale = !placementValid || moved || paramsChanged ||
        signature != placedTerrainSignature;
    const bool settled = terrainStableSeconds >= 0.15f;
    const bool forceRefresh = signature != placedTerrainSignature &&
        sinceLastPlacement >= 0.5f;
    if (!placementStale || (!settled && !forceRefresh))
        return;

    const TerrainHeightSampler sampler(frameInfo.registry);
    placement = vegetation::generate(
        cameraPosition, params,
        [&sampler](float x, float z, float& height)
        {
            return sampler.sample(x, z, height);
        });

    std::cout << "[Vegetation] regenerated | grass=" << placement.grass.size()
              << " trees=" << placement.trees.size()
              << " surfaces=" << sampler.surfaces.size() << "\n";

    sinceLastPlacement = 0.0f;
    lastParams = params;
    lastCameraPosition = cameraPosition;
    hasLastCamera = true;
    placedTerrainSignature = signature;
    placementValid = true;

    const uint32_t grassCount = static_cast<uint32_t>(placement.grass.size());
    const uint32_t treeCount = static_cast<uint32_t>(placement.trees.size());
    if (grassCount != lastLoggedGrass || treeCount != lastLoggedTrees)
    {
        std::cout << "[Vegetation] placed | grass=" << grassCount
                  << " trees=" << treeCount
                  << " grassRadius=" << params.grassDistance
                  << " treeRadius=" << params.treeDistance
                  << " seed=" << params.seed << "\n";
        lastLoggedGrass = grassCount;
        lastLoggedTrees = treeCount;
    }
    if (grassCount >= vegetation::kMaxGrassInstances)
        std::cout << "[Vegetation] warning: grass instance cap reached ("
                  << vegetation::kMaxGrassInstances << ")\n";
    if (treeCount >= vegetation::kMaxTreeInstances)
        std::cout << "[Vegetation] warning: tree instance cap reached ("
                  << vegetation::kMaxTreeInstances << ")\n";
}

void VegetationPass::uploadTreeInstances(uint32_t frame)
{
    if (frame >= kFramesInFlight)
        return;

    sortedTrees.clear();
    sortedTrees.reserve(placement.trees.size());
    for (const vegetation::Instance& instance : placement.trees)
    {
        if (instance.color.a < 0.5f)
            sortedTrees.push_back(instance);
    }
    shadowConiferCount = static_cast<uint32_t>(sortedTrees.size());
    for (const vegetation::Instance& instance : placement.trees)
    {
        if (instance.color.a >= 0.5f)
            sortedTrees.push_back(instance);
    }
    shadowBroadleafCount = static_cast<uint32_t>(sortedTrees.size()) - shadowConiferCount;

    if (!sortedTrees.empty())
    {
        std::memcpy(treeInstanceBuffers[frame].mapped, sortedTrees.data(),
                    sortedTrees.size() * sizeof(vegetation::Instance));
        vmaFlushAllocation(device.getVmaAllocator(),
                           treeInstanceBuffers[frame].allocation, 0,
                           static_cast<VkDeviceSize>(sortedTrees.size()) *
                               sizeof(vegetation::Instance));
    }
}

void VegetationPass::prepareShadow(FrameInfo& frameInfo, uint32_t frame)
{
    shadowConiferCount = 0;
    shadowBroadleafCount = 0;
    if (!frameInfo.settings.vegetationEnabled || frame >= kFramesInFlight)
        return;

    const glm::vec3 cameraPosition = frameInfo.cameraTransform != nullptr
        ? frameInfo.cameraTransform->getTranslation()
        : glm::vec3(glm::inverse(frameInfo.viewMatrix)[3]);
    updatePlacement(frameInfo, cameraPosition);
    uploadTreeInstances(frame);
}

void VegetationPass::recordShadow(VkCommandBuffer cmd, const glm::mat4& lightViewProjection,
                                  uint32_t frame, uint32_t& drawCalls, uint32_t& triangles)
{
    if (shadowPipeline == nullptr || frame >= kFramesInFlight)
        return;
    const uint32_t coniferCount = shadowConiferCount;
    const uint32_t broadleafCount = shadowBroadleafCount;
    if (coniferCount == 0 && broadleafCount == 0)
        return;


    shadowPipeline->bind(cmd);
    VegetationShadowPushConstantData push{};
    push.lightViewProjection = lightViewProjection;
    push.timeWind = glm::vec4(elapsedTime, 1.0f, 1.0f, 0.0f);
    vkCmdPushConstants(cmd, shadowPipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                       sizeof(push), &push);

    if (coniferCount > 0)
    {
        VkBuffer vertexBuffers[] = { treeVertexBuffer.buffer,
                                     treeInstanceBuffers[frame].buffer };
        VkDeviceSize offsets[] = { 0, 0 };
        vkCmdBindVertexBuffers(cmd, 0, 2, vertexBuffers, offsets);
        vkCmdBindIndexBuffer(cmd, treeIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, treeIndexCount, coniferCount, 0, 0, 0);
        drawCalls += 1;
        triangles += coniferCount * (treeIndexCount / 3u);
    }
    if (broadleafCount > 0)
    {
        VkBuffer vertexBuffers[] = { broadleafVertexBuffer.buffer,
                                     treeInstanceBuffers[frame].buffer };
        VkDeviceSize offsets[] = { 0, 0 };
        vkCmdBindVertexBuffers(cmd, 0, 2, vertexBuffers, offsets);
        vkCmdBindIndexBuffer(cmd, broadleafIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, broadleafIndexCount, broadleafCount, 0, 0, coniferCount);
        drawCalls += 1;
        triangles += broadleafCount * (broadleafIndexCount / 3u);
    }
}

void VegetationPass::record(VkCommandBuffer cmd, FrameInfo& frameInfo, uint32_t frame)
{
    if (vegetationPipeline == nullptr || frame >= kFramesInFlight)
        return;

    const glm::vec3 cameraPosition = frameInfo.cameraTransform != nullptr
        ? frameInfo.cameraTransform->getTranslation()
        : glm::vec3(glm::inverse(frameInfo.viewMatrix)[3]);

    updatePlacement(frameInfo, cameraPosition);

    const uint32_t grassCount = static_cast<uint32_t>(std::min<size_t>(
        placement.grass.size(), vegetation::kMaxGrassInstances));
    uploadTreeInstances(frame);
    const uint32_t coniferCount = shadowConiferCount;
    const uint32_t broadleafCount = shadowBroadleafCount;
    const uint32_t treeCount = coniferCount + broadleafCount;
    if (grassCount == 0 && treeCount == 0)
        return;

    if (grassCount > 0)
    {
        std::memcpy(grassInstanceBuffers[frame].mapped, placement.grass.data(),
                    static_cast<size_t>(grassCount) * sizeof(vegetation::Instance));
        vmaFlushAllocation(device.getVmaAllocator(),
                           grassInstanceBuffers[frame].allocation, 0,
                           static_cast<VkDeviceSize>(grassCount) *
                               sizeof(vegetation::Instance));
    }
    vegetationPipeline->bind(cmd);

    const VkDescriptorSet globalSet =
        frameInfo.descriptorManager->getGlobalSet(frame);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0,
                            1, &globalSet, 0, nullptr);

    VegetationPushConstantData push{};
    push.timeWind = glm::vec4(elapsedTime, frameInfo.settings.vegetationWindStrength,
                              0.0f, 0.0f);
    push.grassColor = frameInfo.settings.vegetationGrassColor;
    push.treeColor = frameInfo.settings.vegetationTreeColor;
    push.trunkColor = frameInfo.settings.vegetationTrunkColor;

    if (grassCount > 0)
    {
        push.timeWind.z = 0.0f;
        vkCmdPushConstants(cmd, pipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(push), &push);
        VkBuffer vertexBuffers[] = { grassVertexBuffer.buffer,
                                     grassInstanceBuffers[frame].buffer };
        VkDeviceSize offsets[] = { 0, 0 };
        vkCmdBindVertexBuffers(cmd, 0, 2, vertexBuffers, offsets);
        vkCmdBindIndexBuffer(cmd, grassIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, grassIndexCount, grassCount, 0, 0, 0);
    }

    if (coniferCount > 0 || broadleafCount > 0)
    {
        push.timeWind.z = 1.0f;
        vkCmdPushConstants(cmd, pipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(push), &push);
    }
    if (coniferCount > 0)
    {
        VkBuffer vertexBuffers[] = { treeVertexBuffer.buffer,
                                     treeInstanceBuffers[frame].buffer };
        VkDeviceSize offsets[] = { 0, 0 };
        vkCmdBindVertexBuffers(cmd, 0, 2, vertexBuffers, offsets);
        vkCmdBindIndexBuffer(cmd, treeIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, treeIndexCount, coniferCount, 0, 0, 0);
    }
    if (broadleafCount > 0)
    {
        VkBuffer vertexBuffers[] = { broadleafVertexBuffer.buffer,
                                     treeInstanceBuffers[frame].buffer };
        VkDeviceSize offsets[] = { 0, 0 };
        vkCmdBindVertexBuffers(cmd, 0, 2, vertexBuffers, offsets);
        vkCmdBindIndexBuffer(cmd, broadleafIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, broadleafIndexCount, broadleafCount, 0, 0,
                         coniferCount);
    }

    frameInfo.telemetry.drawCalls += (grassCount > 0 ? 1u : 0u) +
                                     (coniferCount > 0 ? 1u : 0u) +
                                     (broadleafCount > 0 ? 1u : 0u);
    frameInfo.telemetry.triangles +=
        grassCount * (grassIndexCount / 3u) +
        coniferCount * (treeIndexCount / 3u) +
        broadleafCount * (broadleafIndexCount / 3u);
    frameInfo.telemetry.vertices +=
        grassCount * (grassVertexBuffer.size / sizeof(Vertex)) +
        coniferCount * (treeVertexBuffer.size / sizeof(Vertex)) +
        broadleafCount * (broadleafVertexBuffer.size / sizeof(Vertex));
    frameInfo.telemetry.descriptorBinds += 1;

    if (!loggedFirstDraw)
    {
        std::cout << "[Vegetation] first draw | grass=" << grassCount
                  << " conifers=" << coniferCount
                  << " broadleaf=" << broadleafCount << " draws="
                  << ((grassCount > 0 ? 1 : 0) + (coniferCount > 0 ? 1 : 0) +
                      (broadleafCount > 0 ? 1 : 0))
                  << "\n";
        loggedFirstDraw = true;
    }
}

void VegetationPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    const uint32_t frame = frameInfo.frameInFlightIndex;
    if (frame >= kFramesInFlight)
        return;

    auto& pass = graph.addGraphicsPass("Vegetation");
    pass.writeColor(resources.gbPosition[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbNormal[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbAlbedo[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbPbr[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbVelocity[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeDepth(resources.gbDepth[frame], VK_ATTACHMENT_LOAD_OP_LOAD);

    pass.execute([this, &frameInfo, frame](VkCommandBuffer cmd)
    {
        if (!frameInfo.settings.vegetationEnabled)
            return;

        elapsedTime += frameInfo.frameTime;
        record(cmd, frameInfo, frame);
    });
}
