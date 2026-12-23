#include "Render/RockPass.h"
#include "AssetPaths.h"

#include "Core/FrameInfo.h"
#include "Render/TerrainSignature.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{

struct FrustumPlanes
{
    glm::vec4 planes[6];
};

FrustumPlanes makeFrustum(const glm::mat4& viewProjection)
{
    FrustumPlanes frustum{};
    const glm::vec4 row0(viewProjection[0][0], viewProjection[1][0], viewProjection[2][0], viewProjection[3][0]);
    const glm::vec4 row1(viewProjection[0][1], viewProjection[1][1], viewProjection[2][1], viewProjection[3][1]);
    const glm::vec4 row2(viewProjection[0][2], viewProjection[1][2], viewProjection[2][2], viewProjection[3][2]);
    const glm::vec4 row3(viewProjection[0][3], viewProjection[1][3], viewProjection[2][3], viewProjection[3][3]);
    frustum.planes[0] = row3 + row0;
    frustum.planes[1] = row3 - row0;
    frustum.planes[2] = row3 + row1;
    frustum.planes[3] = row3 - row1;
    frustum.planes[4] = row2;
    frustum.planes[5] = row3 - row2;
    // 归一化：投影矩阵的行组合出来的平面法线长度不是 1（左右/上下平面约 2~3 倍），
    // 不归一化时 sphereVisible 的 -radius 阈值会被放大，贴近相机或靠屏幕边缘的
    // 岩石与其所在格会被提前剔除（表现为"岩石走近就消失"）。
    for (glm::vec4& plane : frustum.planes)
    {
        const float length = glm::length(glm::vec3(plane));
        if (length > 1e-8f)
            plane /= length;
    }
    return frustum;
}

bool sphereVisible(const FrustumPlanes& frustum, const glm::vec3& center, float radius)
{
    for (const glm::vec4& plane : frustum.planes)
    {
        if (plane.x * center.x + plane.y * center.y + plane.z * center.z + plane.w < -radius)
            return false;
    }
    return true;
}

uint64_t cellKey(int32_t cx, int32_t cz)
{
    return (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) |
        static_cast<uint32_t>(cz);
}

constexpr uint32_t kCellsPerFrame = 48;

} // namespace

RockPass::RockPass(Device& device, RenderGraph& graph, RenderResources& resources,
                   VkDescriptorSetLayout globalSetLayout, VkFormat depthFormat,
                   DescriptorManager* descriptorManager, VkCommandPool commandPool)
    : device(device), renderGraph(graph), resources(resources),
      globalSetLayout(globalSetLayout), depthFormat(depthFormat),
      descriptorManager(descriptorManager), commandPool(commandPool)
{
}

RockPass::~RockPass()
{
    rockPipeline.reset();
    albedoA.reset();
    normalA.reset();
    albedoB.reset();
    normalB.reset();
    if (pipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    destroyBuffers();
}

void RockPass::init()
{
    if (descriptorManager == nullptr || commandPool == VK_NULL_HANDLE)
        return;
    createBuffers();
    createTextures();
    createTextureSets();
    createPipeline();
}

void RockPass::createHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage, const char* name,
                                GpuBuffer& out)
{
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
        throw std::runtime_error(std::string("RockPass: buffer creation failed: ") + name);
    out.mapped = allocationInfo.pMappedData;
    out.size = size;
    if (out.mapped == nullptr)
        throw std::runtime_error(std::string("RockPass: buffer not mapped: ") + name);
}

void RockPass::createBuffers()
{
    std::string error;
    if (!rock::buildMeshes(meshes, &error))
        throw std::runtime_error("RockPass: " + error);

    createHostBuffer(static_cast<VkDeviceSize>(meshes.vertices.size()) * sizeof(Vertex),
                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, "Rocks.Vertices", vertexBuffer);
    std::memcpy(vertexBuffer.mapped, meshes.vertices.data(), meshes.vertices.size() * sizeof(Vertex));

    createHostBuffer(static_cast<VkDeviceSize>(meshes.indices.size()) * sizeof(uint32_t),
                     VK_BUFFER_USAGE_INDEX_BUFFER_BIT, "Rocks.Indices", indexBuffer);
    std::memcpy(indexBuffer.mapped, meshes.indices.data(), meshes.indices.size() * sizeof(uint32_t));
    vmaFlushAllocation(device.getVmaAllocator(), indexBuffer.allocation, 0, VK_WHOLE_SIZE);

    for (uint32_t variant = 0; variant < rock::kRockVariantCount; ++variant)
        for (uint32_t lod = 0; lod < rock::kRockLodCount; ++lod)
            lodRanges[variant][lod] = meshes.lods[variant][lod];

    static const char* const names[kFramesInFlight] = {
        "Rocks.Instances.Frame0", "Rocks.Instances.Frame1"
    };
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        createHostBuffer(static_cast<VkDeviceSize>(rock::kMaxInstances) * sizeof(rock::Instance),
                         VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, names[frame], instanceBuffers[frame]);
    }

    std::cout << "[Rocks] meshes | verts=" << meshes.vertices.size()
              << " indices=" << meshes.indices.size()
              << " variants=" << rock::kRockVariantCount
              << " lods=" << rock::kRockLodCount
              << " maxInstances=" << rock::kMaxInstances << "\n";
}

void RockPass::destroyBuffers()
{
    auto destroy = [this](GpuBuffer& buffer)
    {
        if (buffer.buffer != VK_NULL_HANDLE)
            vmaDestroyBuffer(device.getVmaAllocator(), buffer.buffer, buffer.allocation);
        buffer = {};
    };
    destroy(vertexBuffer);
    destroy(indexBuffer);
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
        destroy(instanceBuffers[frame]);
}

void RockPass::createTextures()
{
    rockTexturesReady = false;
    const std::string directory = std::string(TINY_RESOURCE_DIR) + "Texture/Rock/";
    try
    {
        // 反照率 sRGB；法线+粗糙度是线性数据（RGBA8 UNORM），mip 用可平铺路径。
        albedoA = std::make_unique<Texture>(device, directory + "rock_a_albedo.png",
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, true);
        normalA = std::make_unique<Texture>(device, directory + "rock_a_normal.png",
            VK_FORMAT_R8G8B8A8_UNORM, commandPool, false, true);
        albedoB = std::make_unique<Texture>(device, directory + "rock_b_albedo.png",
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, true);
        normalB = std::make_unique<Texture>(device, directory + "rock_b_normal.png",
            VK_FORMAT_R8G8B8A8_UNORM, commandPool, false, true);
        rockTexturesReady = true;
    }
    catch (const std::exception& error)
    {
        std::cout << "[Rocks] texture load failed, white fallback: " << error.what() << "\n";
        albedoA.reset();
        normalA.reset();
        albedoB.reset();
        normalB.reset();
    }
    if (!rockTexturesReady)
    {
        static const uint8_t white[4] = { 255, 255, 255, 255 };
        albedoA = std::make_unique<Texture>(device, white, 1, 1, VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
        normalA = std::make_unique<Texture>(device, white, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, commandPool, false, false);
        albedoB = std::make_unique<Texture>(device, white, 1, 1, VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
        normalB = std::make_unique<Texture>(device, white, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, commandPool, false, false);
    }
    std::cout << "[Rocks] textures | rock_a=" << (rockTexturesReady ? "external" : "fallback")
              << " rock_b=" << (rockTexturesReady ? "external" : "fallback") << "\n";
}

void RockPass::createTextureSets()
{
    VkDescriptorSetLayoutBinding bindings[2]{};
    for (uint32_t i = 0; i < 2; ++i)
    {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    textureSetLayout = descriptorManager->createSetLayout(
        std::vector<VkDescriptorSetLayoutBinding>(std::begin(bindings), std::end(bindings)));
    textureSetA = descriptorManager->allocateSet(textureSetLayout);
    textureSetB = descriptorManager->allocateSet(textureSetLayout);

    auto writeSet = [this](VkDescriptorSet set, Texture& albedo, Texture& normal)
    {
        const VkDescriptorImageInfo infos[2] = {
            { albedo.getSampler(), albedo.getView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
            { normal.getSampler(), normal.getView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        };
        std::vector<VkWriteDescriptorSet> writes(2);
        for (uint32_t i = 0; i < 2; ++i)
        {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = &infos[i];
        }
        descriptorManager->writeSet(set, writes);
    };
    if (albedoA && normalA && albedoB && normalB)
    {
        writeSet(textureSetA, *albedoA, *normalA);
        writeSet(textureSetB, *albedoB, *normalB);
    }
}

void RockPass::createPipeline()
{
    const VkDescriptorSetLayout setLayouts[2] = { globalSetLayout, textureSetLayout };
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 2;
    layoutInfo.pSetLayouts = setLayouts;
    if (vkCreatePipelineLayout(device.getDevice(), &layoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("RockPass: pipeline layout creation failed");

    VkVertexInputBindingDescription bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].stride = sizeof(Vertex);
    bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    bindings[1].binding = 1;
    bindings[1].stride = sizeof(rock::Instance);
    bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

    VkVertexInputAttributeDescription attributes[7]{};
    attributes[0] = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, position)) };
    attributes[1] = { 1, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, color)) };
    attributes[2] = { 2, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, normal)) };
    attributes[3] = { 3, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, uv)) };
    attributes[4] = { 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(rock::Instance, positionScale)) };
    attributes[5] = { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(rock::Instance, rotationTint)) };
    attributes[6] = { 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(rock::Instance, color)) };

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

    // 不透明实体：深度测试 + 写入；双面绘制（岩石网格在陡峭变形下不保证绕序一致）。
    config.depthStencilInfo.depthTestEnable = VK_TRUE;
    config.depthStencilInfo.depthWriteEnable = VK_TRUE;
    config.depthStencilInfo.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    config.rasterizationInfo.cullMode = VK_CULL_MODE_NONE;

    rockPipeline = std::make_unique<Pipeline>(
        device, TINY_SHADER_DIR "rock.vert.spv", TINY_SHADER_DIR "rock.frag.spv", config);
}

bool RockPass::prepareFrame(FrameInfo& frameInfo, uint32_t frame)
{
    batches.clear();
    for (uint32_t variant = 0; variant < rock::kRockVariantCount; ++variant)
        for (uint32_t lod = 0; lod < rock::kRockLodCount; ++lod)
            buckets[variant][lod].clear();
    if (frame >= kFramesInFlight || rockPipeline == nullptr)
        return false;

    const EngineSettings& settings = frameInfo.settings;
    const glm::vec3 cameraPosition = frameInfo.cameraTransform != nullptr
        ? frameInfo.cameraTransform->getTranslation()
        : glm::vec3(glm::inverse(frameInfo.viewMatrix)[3]);

    const uint64_t signature = render::terrainWorldSignature(frameInfo.registry);
    if (!hasTerrainSignature || signature != terrainSignature)
    {
        heightSampler.build(frameInfo.registry);
        terrainSignature = signature;
        hasTerrainSignature = true;
        cells.clear();
        // F6-09：算出池塘盆地，岩石不落进水里。
        pondBasins.clear();
        if (settings.pondsEnabled && !heightSampler.empty())
        {
            pond::Params pondParams;
            pondParams.count = std::max(settings.pondsCount, 0);
            pondParams.minRadius = std::max(settings.pondsMinRadius, 1.0f);
            pondParams.maxRadius = std::max(settings.pondsMaxRadius, pondParams.minRadius);
            pondParams.maxDepth = std::max(settings.pondsMaxDepth, 0.5f);
            pondParams.seed = settings.pondsSeed;
            pondParams.waterLevel = settings.waterLevel;
            glm::vec4 bounds(1e30f, 1e30f, -1e30f, -1e30f);
            for (const auto& surface : heightSampler.index->surfaces)
            {
                bounds.x = std::min(bounds.x, surface.center.x - surface.boundRadius);
                bounds.y = std::min(bounds.y, surface.center.z - surface.boundRadius);
                bounds.z = std::max(bounds.z, surface.center.x + surface.boundRadius);
                bounds.w = std::max(bounds.w, surface.center.z + surface.boundRadius);
            }
            pondParams.bounds = bounds;
            pond::findBasins(pondParams, [this](float wx, float wz, float& h)
            {
                return heightSampler.sample(wx, wz, h);
            }, pondBasins);
        }
    }
    if (heightSampler.empty())
        return false;

    rock::Params params;
    params.density = std::max(0.0f, settings.rocksDensity);
    params.minScale = std::max(0.05f, settings.rocksMinScale);
    params.maxScale = std::max(params.minScale, settings.rocksMaxScale);
    params.seed = settings.rocksSeed;
    params.waterLevel = settings.waterLevel;
    if (params.density <= 0.0f)
        return false;

    const float radius = std::max(0.0f, settings.rocksDrawDistance);
    const float radius2 = radius * radius;
    const int32_t camCellX = static_cast<int32_t>(std::floor(cameraPosition.x / rock::kCellSize));
    const int32_t camCellZ = static_cast<int32_t>(std::floor(cameraPosition.z / rock::kCellSize));
    const int32_t cellRadius = static_cast<int32_t>(std::ceil(radius / rock::kCellSize)) + 1;

    const auto ground = [this](float wx, float wz, float& outHeight)
    {
        return heightSampler.sample(wx, wz, outHeight) &&
            !pond::insidePond(pondBasins, wx, wz, outHeight);
    };

    // 1) 补齐相机周围尚未生成的格（每帧限 kCellsPerFrame 个，防止移动瞬间卡顿）。
    uint32_t generated = 0;
    for (int32_t dz = -cellRadius; dz <= cellRadius; ++dz)
    {
        for (int32_t dx = -cellRadius; dx <= cellRadius; ++dx)
        {
            const int32_t cx = camCellX + dx;
            const int32_t cz = camCellZ + dz;
            const uint64_t key = cellKey(cx, cz);
            if (cells.find(key) != cells.end())
                continue;
            const float minX = static_cast<float>(cx) * rock::kCellSize;
            const float minZ = static_cast<float>(cz) * rock::kCellSize;
            const float nearestX = glm::clamp(cameraPosition.x, minX, minX + rock::kCellSize);
            const float nearestZ = glm::clamp(cameraPosition.z, minZ, minZ + rock::kCellSize);
            const float ndx = nearestX - cameraPosition.x;
            const float ndz = nearestZ - cameraPosition.z;
            if (ndx * ndx + ndz * ndz > (radius + rock::kCellSize) * (radius + rock::kCellSize))
                continue;
            if (generated >= kCellsPerFrame)
                continue;
            rock::generateCell(cx, cz, params, ground, cellScratch);
            // 包围球按格中心 + 四角的真实地形高度取上下界：山里格中心 y 不能假定 0，
            // 否则高处石块会被视锥保守剔除误杀。
            const float cellMidX = minX + rock::kCellSize * 0.5f;
            const float cellMidZ = minZ + rock::kCellSize * 0.5f;
            const float sampleXs[5] = { cellMidX, minX, minX + rock::kCellSize, minX, minX + rock::kCellSize };
            const float sampleZs[5] = { cellMidZ, minZ, minZ, minZ + rock::kCellSize, minZ + rock::kCellSize };
            float cellMinY = 1e30f;
            float cellMaxY = -1e30f;
            bool anyHeight = false;
            for (int corner = 0; corner < 5; ++corner)
            {
                float sampleY = 0.0f;
                if (heightSampler.sample(sampleXs[corner], sampleZs[corner], sampleY))
                {
                    cellMinY = std::min(cellMinY, sampleY);
                    cellMaxY = std::max(cellMaxY, sampleY);
                    anyHeight = true;
                }
            }
            if (!anyHeight)
                continue;
            for (const rock::Instance& inst : cellScratch)
            {
                cellMinY = std::min(cellMinY, inst.positionScale.y);
                cellMaxY = std::max(cellMaxY, inst.positionScale.y);
            }
            Cell cell;
            cell.center = glm::vec3(cellMidX, (cellMinY + cellMaxY) * 0.5f, cellMidZ);
            cell.radius = rock::kCellSize * 0.7072f + (cellMaxY - cellMinY) * 0.5f
                + params.maxScale * 2.2f + 1.0f;
            cell.instances = cellScratch;
            cells.emplace(key, std::move(cell));
            ++generated;
        }
    }

    // 2) 丢弃离相机过远的格（相机移动后旧格不再需要）。
    const float keepLimit = radius + rock::kCellSize * 2.0f;
    for (auto it = cells.begin(); it != cells.end();)
    {
        const float ddx = it->second.center.x - cameraPosition.x;
        const float ddz = it->second.center.z - cameraPosition.z;
        if (ddx * ddx + ddz * ddz > keepLimit * keepLimit)
            it = cells.erase(it);
        else
            ++it;
    }

    // 3) 视锥/距离剔除 + LOD 选择，按 (变体, LOD) 分桶。
    const FrustumPlanes frustum = makeFrustum(frameInfo.projectionMatrix * frameInfo.viewMatrix);
    const float lod0Distance2 = rock::kLod0Distance * rock::kLod0Distance;
    for (const auto& entry : cells)
    {
        const Cell& cell = entry.second;
        if (!sphereVisible(frustum, cell.center, cell.radius))
            continue;
        for (const rock::Instance& inst : cell.instances)
        {
            const float ix = inst.positionScale.x;
            const float iz = inst.positionScale.z;
            const float scale = inst.positionScale.w;
            const float ddx = ix - cameraPosition.x;
            const float ddz = iz - cameraPosition.z;
            const float d2 = ddx * ddx + ddz * ddz;
            const float limit = radius + scale * 1.6f;
            if (d2 > limit * limit)
                continue;
            const glm::vec3 center(ix, inst.positionScale.y + 0.18f * scale, iz);
            if (!sphereVisible(frustum, center, scale * 2.0f + 1.0f))
                continue;
            const uint32_t variant = static_cast<uint32_t>(std::max(0.0f, std::min(
                inst.color.a, static_cast<float>(rock::kRockVariantCount - 1)))) % rock::kRockVariantCount;
            const uint32_t lod = d2 < lod0Distance2 ? 0u : 1u;
            buckets[variant][lod].push_back(inst);
        }
    }

    // 4) 紧挨着打包进 mip 实例缓冲（host 可见、按帧槽各一份）。
    auto* mapped = static_cast<rock::Instance*>(instanceBuffers[frame].mapped);
    uint32_t packed = 0;
    for (uint32_t variant = 0; variant < rock::kRockVariantCount; ++variant)
    {
        for (uint32_t lod = 0; lod < rock::kRockLodCount; ++lod)
        {
            const std::vector<rock::Instance>& bucket = buckets[variant][lod];
            if (bucket.empty())
                continue;
            const uint32_t room = rock::kMaxInstances - packed;
            if (room == 0)
                break;
            const uint32_t count = std::min<uint32_t>(static_cast<uint32_t>(bucket.size()), room);
            std::memcpy(mapped + packed, bucket.data(), static_cast<size_t>(count) * sizeof(rock::Instance));
            DrawBatch batch;
            batch.variant = variant;
            batch.lod = lod;
            batch.firstInstance = packed;
            batch.instanceCount = count;
            batches.push_back(batch);
            packed += count;
        }
    }
    if (packed > 0)
        vmaFlushAllocation(device.getVmaAllocator(), instanceBuffers[frame].allocation,
                           packed * sizeof(rock::Instance), VK_WHOLE_SIZE);

    if (packed != lastLoggedInstances || cells.size() != lastLoggedCells ||
        batches.size() != lastLoggedBatches || !loggedFirst)
    {
        std::cout << "[Rocks] placed | instances=" << packed << " cells=" << cells.size()
                  << " batches=" << batches.size() << " generated=" << generated
                  << " maxInstances=" << rock::kMaxInstances << "\n";
        lastLoggedInstances = packed;
        lastLoggedCells = static_cast<uint32_t>(cells.size());
        lastLoggedBatches = static_cast<uint32_t>(batches.size());
        loggedFirst = true;
    }
    return packed > 0;
}

void RockPass::record(VkCommandBuffer cmd, FrameInfo& frameInfo, uint32_t frame)
{
    if (!prepareFrame(frameInfo, frame))
        return;

    rockPipeline->bind(cmd);
    const VkDescriptorSet global = frameInfo.descriptorManager->getGlobalSet(frame);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &global, 0, nullptr);

    const VkDeviceSize vertexOffset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer.buffer, &vertexOffset);
    vkCmdBindIndexBuffer(cmd, indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdBindVertexBuffers(cmd, 1, 1, &instanceBuffers[frame].buffer, &vertexOffset);

    uint32_t drawCalls = 0;
    uint32_t triangles = 0;
    uint32_t boundSet = 0;
    for (const DrawBatch& batch : batches)
    {
        const rock::LodRange& range = lodRanges[batch.variant][batch.lod];
        if (range.indexCount == 0 || batch.instanceCount == 0)
            continue;
        const uint32_t setIndex = rock::variantTextureSet(batch.variant);
        const VkDescriptorSet texSet = setIndex == 0 ? textureSetA : textureSetB;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 1, 1, &texSet, 0, nullptr);
        vkCmdDrawIndexed(cmd, range.indexCount, batch.instanceCount, range.firstIndex, 0, batch.firstInstance);
        ++drawCalls;
        triangles += (range.indexCount / 3u) * batch.instanceCount;
        ++boundSet;
    }
    frameInfo.telemetry.drawCalls += drawCalls;
    frameInfo.telemetry.triangles += triangles;
    frameInfo.telemetry.descriptorBinds += boundSet * 2u;
}

void RockPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    const uint32_t frame = frameInfo.frameInFlightIndex;
    if (frame >= kFramesInFlight)
        return;

    auto& pass = graph.addGraphicsPass("Rocks");
    pass.writeColor(resources.gbPosition[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbNormal[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbAlbedo[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbPbr[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbVelocity[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeDepth(resources.gbDepth[frame], VK_ATTACHMENT_LOAD_OP_LOAD);

    pass.execute([this, &frameInfo, frame](VkCommandBuffer cmd)
    {
        if (!frameInfo.settings.rocksEnabled)
            return;
        record(cmd, frameInfo, frame);
    });
}