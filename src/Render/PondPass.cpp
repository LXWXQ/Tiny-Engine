#include "Render/PondPass.h"
#include "AssetPaths.h"

#include "Core/CVar.h"
#include "Core/FrameInfo.h"
#include "Render/ReflectionPass.h"
#include "Render/TerrainSignature.h"
#include "Scene/Components.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace
{

VkExtent2D halfExtent(VkExtent2D extent)
{
    return VkExtent2D{ std::max(1u, extent.width / 2u), std::max(1u, extent.height / 2u) };
}

// 直接读注册表条目：单测 / 工具在不经过 Application 的情况下构造本 Pass 时 CVar 可能还没注册。
bool pondScreenReflectionEnabled()
{
    const tiny::cvar::Entry* entry = tiny::cvar::Registry::instance().find("r.ponds.screenReflection");
    if (entry == nullptr)
        return true;
    return entry->boolValue;
}

uint64_t hashBits(uint64_t h, uint64_t v)
{
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h;
}

uint64_t hashFloat(uint64_t h, float f)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    return hashBits(h, static_cast<uint64_t>(bits));
}

uint64_t pondSignature(const EngineSettings& settings)
{
    uint64_t h = 0xc2b2ae3d27d4eb4fULL;
    h = hashBits(h, static_cast<uint64_t>(settings.pondsCount));
    h = hashFloat(h, settings.pondsMinRadius);
    h = hashFloat(h, settings.pondsMaxRadius);
    h = hashFloat(h, settings.pondsMaxDepth);
    h = hashBits(h, static_cast<uint64_t>(static_cast<uint32_t>(settings.pondsSeed)));
    h = hashFloat(h, settings.waterLevel);
    return h;
}

} // namespace

// 决策 254：池塘是否借用平面反射通道。直接读注册表条目（单测/工具里 CVar 可能还没注册）。
bool pondPlanarReflectionEnabled()
{
    const tiny::cvar::Entry* entry = tiny::cvar::Registry::instance().find("r.ponds.planarReflection");
    if (entry == nullptr)
        return true;
    return entry->boolValue;
}

float PondPass::selectMirrorLevel(const glm::vec3& cameraPos, float seaLevel) const
{
    float bestLevel = seaLevel;
    float bestScore = 1e30f;
    for (const pond::Basin& basin : basins)
    {
        // 相机在水面以下/贴着水面：没有可反射的水面，保持默认水位。
        if (cameraPos.y < basin.level + 0.15f)
            continue;
        const float dx = cameraPos.x - static_cast<float>(basin.center.x);
        const float dz = cameraPos.z - static_cast<float>(basin.center.y);
        const float dist = std::sqrt(dx * dx + dz * dz);
        // 作用范围：湖面本身 + 岸边一圈（大湖 radius 85 → 约 206 m）。
        const float reach = basin.radius * 1.6f + 70.0f;
        if (dist > reach)
            continue;
        // 优先最靠近镜头（相对湖面半径）的那个池塘。
        const float score = dist - basin.radius;
        if (score < bestScore)
        {
            bestScore = score;
            bestLevel = basin.level;
        }
    }
    return bestLevel;
}

PondPass::PondPass(Device& device, RenderGraph& graph, RenderResources& resources,
                   VkDescriptorSetLayout globalSetLayout, DescriptorManager* descriptorManager,
                   VkFormat depthFormat)
    : device(device), renderGraph(graph), resources(resources),
      descriptorManager(descriptorManager), globalSetLayout(globalSetLayout),
      depthFormat(depthFormat)
{
    sceneCopySets.fill(VK_NULL_HANDLE);
    copySets.fill(VK_NULL_HANDLE);
}

PondPass::~PondPass()
{
    destroyBuffers();
    if (pondPipeline != nullptr)
        pondPipeline.reset();
    if (pipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    if (copyPipeline != nullptr)
        copyPipeline.reset();
    if (copyPipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), copyPipelineLayout, nullptr);
        copyPipelineLayout = VK_NULL_HANDLE;
    }
    if (sceneCopySetLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(device.getDevice(), sceneCopySetLayout, nullptr);
        sceneCopySetLayout = VK_NULL_HANDLE;
    }
    if (sceneCopySampler != VK_NULL_HANDLE)
    {
        vkDestroySampler(device.getDevice(), sceneCopySampler, nullptr);
        sceneCopySampler = VK_NULL_HANDLE;
    }
}

void PondPass::init()
{
    if (descriptorManager == nullptr)
        return;
    createBuffers();
    createSceneCopyResources();
    createCopyPipeline();
    createPipeline();
}

void PondPass::createSceneCopyResources()
{
    // 决策 253：PondPass 自有的半分辨率 RGBA16F 场景副本（写=场景拷贝通道，读=pond.frag set1）。
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (g_singleFrameTargets && frame > 0)
        {
            sceneCopyTextures[frame] = sceneCopyTextures[0];
            continue;
        }
        if (frame >= resources.hdrScene.size() || !resources.hdrScene[frame].valid())
            continue;
        RenderGraph::TextureDesc desc;
        desc.name = "Ponds.SceneCopy.Frame" + std::to_string(frame);
        desc.format = kHdrSceneFormat;
        desc.extent = halfExtent(renderGraph.getExtent(resources.hdrScene[frame]));
        desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        sceneCopyTextures[frame] = renderGraph.createTexture(desc);
    }

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    layoutInfo.bindingCount = 1;
    layoutInfo.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(device.getDevice(), &layoutInfo, nullptr, &sceneCopySetLayout) != VK_SUCCESS)
        throw std::runtime_error("PondPass: scene copy descriptor set layout creation failed");

    VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxAnisotropy = 1.0f;
    if (vkCreateSampler(device.getDevice(), &samplerInfo, nullptr, &sceneCopySampler) != VK_SUCCESS)
        throw std::runtime_error("PondPass: scene copy sampler creation failed");

    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        copySets[frame] = descriptorManager->allocateSet(sceneCopySetLayout);
        sceneCopySets[frame] = descriptorManager->allocateSet(sceneCopySetLayout);
        updateSceneCopyDescriptors(frame);
    }
}

void PondPass::updateSceneCopyDescriptors(uint32_t frame)
{
    if (sceneCopySampler == VK_NULL_HANDLE || sceneCopySetLayout == VK_NULL_HANDLE)
        return;
    if (frame < copySets.size() && copySets[frame] != VK_NULL_HANDLE &&
        frame < resources.hdrScene.size() && resources.hdrScene[frame].valid())
    {
        VkDescriptorImageInfo imageInfo{ sceneCopySampler, renderGraph.getView(resources.hdrScene[frame]),
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        write.dstSet = copySets[frame];
        write.dstBinding = 0;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.descriptorCount = 1;
        write.pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(device.getDevice(), 1, &write, 0, nullptr);
    }
    if (frame < sceneCopySets.size() && sceneCopySets[frame] != VK_NULL_HANDLE &&
        frame < sceneCopyTextures.size() && sceneCopyTextures[frame].valid())
    {
        VkDescriptorImageInfo imageInfo{ sceneCopySampler, renderGraph.getView(sceneCopyTextures[frame]),
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        write.dstSet = sceneCopySets[frame];
        write.dstBinding = 0;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.descriptorCount = 1;
        write.pImageInfo = &imageInfo;
        vkUpdateDescriptorSets(device.getDevice(), 1, &write, 0, nullptr);
    }
}

void PondPass::resize(VkExtent2D extent)
{
    const VkExtent2D half = halfExtent(extent);
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (sceneCopyTextures[frame].valid())
        {
            bool aliased = false;
            for (uint32_t prev = 0; prev < frame; ++prev)
            {
                if (sceneCopyTextures[prev].id == sceneCopyTextures[frame].id)
                {
                    aliased = true;
                    break;
                }
            }
            if (!aliased)
                renderGraph.resizeOwnedTexture(sceneCopyTextures[frame], half);
        }
        updateSceneCopyDescriptors(frame);
    }
}

void PondPass::createCopyPipeline()
{
    if (sceneCopySetLayout == VK_NULL_HANDLE)
        return;
    VkDescriptorSetLayout layouts[1] = { sceneCopySetLayout };
    VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = layouts;
    if (vkCreatePipelineLayout(device.getDevice(), &layoutInfo, nullptr, &copyPipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("PondPass: scene copy pipeline layout creation failed");

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    config.pipelineLayout = copyPipelineLayout;
    config.colorAttachmentFormats = { kHdrSceneFormat };
    config.bindingDescriptions.clear();
    config.attributeDescriptions.clear();
    config.depthStencilInfo.depthTestEnable = VK_FALSE;
    config.depthStencilInfo.depthWriteEnable = VK_FALSE;

    copyPipeline = std::make_unique<Pipeline>(device,
        TINY_SHADER_DIR "fullscreen.vert.spv", TINY_SHADER_DIR "pond_scene_copy.frag.spv", config);
}

void PondPass::createBuffers()
{
    const VkDeviceSize vertexBytes = static_cast<VkDeviceSize>(pond::kVerticesPerPond) *
        pond::kMaxPonds * sizeof(Vertex);
    const VkDeviceSize indexBytes = static_cast<VkDeviceSize>(pond::kIndicesPerPond) *
        pond::kMaxPonds * sizeof(uint32_t);

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    bufferInfo.size = vertexBytes;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
        VMA_ALLOCATION_CREATE_MAPPED_BIT;

    VmaAllocationInfo allocationInfo{};
    if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &allocInfo, &vertexBuffer,
                        &vertexAllocation, &allocationInfo) != VK_SUCCESS)
        throw std::runtime_error("PondPass: vertex buffer creation failed");
    vertexMapped = allocationInfo.pMappedData;
    vertexCapacity = pond::kVerticesPerPond * pond::kMaxPonds;

    bufferInfo.usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    bufferInfo.size = indexBytes;
    if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &allocInfo, &indexBuffer,
                        &indexAllocation, &allocationInfo) != VK_SUCCESS)
        throw std::runtime_error("PondPass: index buffer creation failed");
    indexMapped = allocationInfo.pMappedData;
    indexCapacity = pond::kIndicesPerPond * pond::kMaxPonds;
}

void PondPass::destroyBuffers()
{
    if (vertexBuffer != VK_NULL_HANDLE)
        vmaDestroyBuffer(device.getVmaAllocator(), vertexBuffer, vertexAllocation);
    vertexBuffer = VK_NULL_HANDLE;
    vertexAllocation = VK_NULL_HANDLE;
    vertexMapped = nullptr;
    if (indexBuffer != VK_NULL_HANDLE)
        vmaDestroyBuffer(device.getVmaAllocator(), indexBuffer, indexAllocation);
    indexBuffer = VK_NULL_HANDLE;
    indexAllocation = VK_NULL_HANDLE;
    indexMapped = nullptr;
    vertexCapacity = 0;
    indexCapacity = 0;
}

void PondPass::createPipeline()
{
    static_assert(sizeof(PushConstantData) == 96,
                  "PondPass::PushConstantData must match the push_constant block in shaders/pond.frag");
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(PushConstantData);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    const VkDescriptorSetLayout setLayouts[2] = { globalSetLayout, sceneCopySetLayout };
    layoutInfo.setLayoutCount = sceneCopySetLayout != VK_NULL_HANDLE ? 2u : 1u;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(device.getDevice(), &layoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("PondPass: pipeline layout creation failed");

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    config.pipelineLayout = pipelineLayout;
    config.colorAttachmentFormats = { kHdrSceneFormat };
    config.depthAttachmentFormat = depthFormat;
    VkPipelineColorBlendAttachmentState& blend = config.colorBlendAttachments[0];
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    config.colorBlendInfo.attachmentCount = 1;
    config.colorBlendInfo.pAttachments = config.colorBlendAttachments.data();

    config.depthStencilInfo.depthTestEnable = VK_TRUE;
    config.depthStencilInfo.depthWriteEnable = VK_FALSE;
    config.depthStencilInfo.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    config.rasterizationInfo.cullMode = VK_CULL_MODE_NONE;
    // 深度偏移：浅水区水网格与渲染地形近乎共面，深度缓冲量化后处于同一台阶。正偏移会把水面推远、
    // 输掉深度测试而露出绿色底床（横条/碎斑）；这里用负偏移把水面往相机方向拉几个量化单位，保证水面赢。
    config.rasterizationInfo.depthBiasEnable = VK_TRUE;
    config.rasterizationInfo.depthBiasConstantFactor = -8.0f;
    config.rasterizationInfo.depthBiasSlopeFactor = -1.0f;
    config.rasterizationInfo.depthBiasClamp = 0.0f;

    config.bindingDescriptions = { Vertex::getBindingDescription() };
    const auto& attributes = Vertex::getAttributeDescriptions();
    config.attributeDescriptions.assign(attributes.begin(), attributes.end());

    pondPipeline = std::make_unique<Pipeline>(device,
        TINY_SHADER_DIR "pond.vert.spv", TINY_SHADER_DIR "pond.frag.spv", config);
}

void PondPass::uploadMesh()
{
    if (vertexBuffer == VK_NULL_HANDLE || indexBuffer == VK_NULL_HANDLE || vertexMapped == nullptr || indexMapped == nullptr)
        return;
    const uint32_t vertexCount = static_cast<uint32_t>(std::min<size_t>(mesh.vertices.size(), vertexCapacity));
    const uint32_t indexCount = static_cast<uint32_t>(std::min<size_t>(mesh.indices.size(), indexCapacity));
    if (vertexCount > 0u)
        std::memcpy(vertexMapped, mesh.vertices.data(), static_cast<size_t>(vertexCount) * sizeof(Vertex));
    if (indexCount > 0u)
        std::memcpy(indexMapped, mesh.indices.data(), static_cast<size_t>(indexCount) * sizeof(uint32_t));
    vmaFlushAllocation(device.getVmaAllocator(), vertexAllocation, 0, VK_WHOLE_SIZE);
    vmaFlushAllocation(device.getVmaAllocator(), indexAllocation, 0, VK_WHOLE_SIZE);
}

void PondPass::rebuildPonds(FrameInfo& frameInfo)
{
    basins.clear();
    mesh.vertices.clear();
    mesh.indices.clear();
    mesh.pondCount = 0;
    vertexCount = 0;
    indexCount = 0;
    pondCount = 0;
    if (!heightSampler.empty())
    {
        glm::vec4 bounds(1e30f, 1e30f, -1e30f, -1e30f);
        for (const auto& surface : heightSampler.index->surfaces)
        {
            bounds.x = std::min(bounds.x, surface.center.x - surface.boundRadius);
            bounds.y = std::min(bounds.y, surface.center.z - surface.boundRadius);
            bounds.z = std::max(bounds.z, surface.center.x + surface.boundRadius);
            bounds.w = std::max(bounds.w, surface.center.z + surface.boundRadius);
        }
        pond::Params params;
        const EngineSettings& settings = frameInfo.settings;
        params.count = std::max(settings.pondsCount, 0);
        params.minRadius = std::max(settings.pondsMinRadius, 1.0f);
        params.maxRadius = std::max(settings.pondsMaxRadius, params.minRadius);
        params.maxDepth = std::max(settings.pondsMaxDepth, 0.5f);
        params.seed = settings.pondsSeed;
        params.waterLevel = settings.waterLevel;
        params.bounds = bounds;
        pond::findBasins(params, [this](float wx, float wz, float& h)
        {
            return heightSampler.sample(wx, wz, h);
        }, basins);
        pond::setRuntimeBasins(basins);
        if (pond::buildMesh(basins, mesh))
        {
            uploadMesh();
            pondCount = mesh.pondCount;
            vertexCount = static_cast<uint32_t>(mesh.vertices.size());
            indexCount = static_cast<uint32_t>(mesh.indices.size());
        }
    }
    if (basins.empty())
        pond::setRuntimeBasins(basins);
    if (lastLoggedPonds != pondCount)
    {
        lastLoggedPonds = pondCount;
        std::cout << "[Ponds] placed | ponds=" << pondCount << " basins=" << basins.size();
        if (!basins.empty())
        {
            std::cout << " largest=" << basins[0].radius << "m level=" << basins[0].level;
        }
        std::cout << " vertices=" << vertexCount << " indices=" << indexCount << "\n";
        for (size_t i = 0; i < basins.size(); ++i)
        {
            std::cout << "[Ponds] basin[" << i << "] | center=(" << basins[i].center.x << ","
                      << basins[i].center.y << ") radius=" << basins[i].radius
                      << " boundaryMax=" << basins[i].boundaryMax
                      << " level=" << basins[i].level << " depth=" << basins[i].depth << "\n";
        }
    }
}

void PondPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    if (!frameInfo.settings.pondsEnabled)
    {
        if (!loggedDisabled)
        {
            std::cout << "[Ponds] disabled\n";
            loggedDisabled = true;
        }
        return;
    }
    if (frameInfo.registry.view<TerrainComponent>().size() == 0)
        return;
    const uint32_t frame = frameInfo.frameInFlightIndex;
    if (frame >= kFramesInFlight || frame >= resources.hdrScene.size() ||
        frame >= resources.gbDepth.size() || vertexBuffer == VK_NULL_HANDLE ||
        indexBuffer == VK_NULL_HANDLE || pondPipeline == nullptr)
        return;

    timeSeconds += std::min(std::max(frameInfo.frameTime, 0.0f), 0.1f);

    const uint64_t signature = hashBits(render::terrainWorldSignature(frameInfo.registry),
                                        pondSignature(frameInfo.settings));
    if (!hasTerrainSignature || signature != terrainSignature)
    {
        hasTerrainSignature = true;
        terrainSignature = signature;
        heightSampler.build(frameInfo.registry);
        rebuildPonds(frameInfo);
    }
    if (pondCount == 0u)
        return;

    // 决策 253：半分辨率 HDR 场景副本可用时，池塘着色器做折射（湖底）与屏幕空间反射；
    // 不可用（CVar 关闭 / 资源缺失）时退回旧式环境反射 + alpha 混合。
    const bool screenReflection = pondScreenReflectionEnabled() && copyPipeline != nullptr &&
        copyPipelineLayout != VK_NULL_HANDLE && sceneCopySetLayout != VK_NULL_HANDLE &&
        frame < sceneCopyTextures.size() && sceneCopyTextures[frame].valid() &&
        sceneCopySets[frame] != VK_NULL_HANDLE && copySets[frame] != VK_NULL_HANDLE;
    if (screenReflection)
    {
        auto& copyPass = graph.addGraphicsPass("Ponds.SceneCopy");
        copyPass.read(resources.hdrScene[frame]);
        copyPass.writeColor(sceneCopyTextures[frame], VK_ATTACHMENT_LOAD_OP_DONT_CARE);
        copyPass.execute([this, frame](VkCommandBuffer cmd)
        {
            recordSceneCopy(cmd, frame);
        });
    }

    auto& pass = graph.addGraphicsPass("Ponds");
    pass.writeColor(resources.hdrScene[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeDepth(resources.gbDepth[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    if (screenReflection)
        pass.read(sceneCopyTextures[frame]);
    // 决策 254：本帧镜面水位若落在某个池塘上，Ponds 会采样平面反射图 → 把读依赖/布局转换排进去。
    if (reflectionPass != nullptr && frameInfo.planarReflectionActive)
    {
        const RenderGraph::TextureHandle reflectionHandle = reflectionPass->getColorHandle(frame);
        if (reflectionHandle.valid())
            pass.read(reflectionHandle);
    }
    const float time = timeSeconds;
    pass.execute([this, &frameInfo, frame, time, screenReflection](VkCommandBuffer cmd)
    {
        record(cmd, frameInfo, frame, time, screenReflection);
    });
}

void PondPass::recordSceneCopy(VkCommandBuffer cmd, uint32_t frame)
{
    if (copyPipeline == nullptr || copyPipelineLayout == VK_NULL_HANDLE ||
        frame >= copySets.size() || copySets[frame] == VK_NULL_HANDLE)
        return;
    copyPipeline->bind(cmd);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, copyPipelineLayout,
                            0, 1, &copySets[frame], 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

void PondPass::record(VkCommandBuffer cmd, FrameInfo& frameInfo, uint32_t frame, float time,
                      bool screenReflection)
{
    if (pondCount == 0u || pondPipeline == nullptr)
        return;
    const EngineSettings& settings = frameInfo.settings;
    pondPipeline->bind(cmd);

    VkDescriptorSet boundSets[2] = { frameInfo.descriptorManager->getGlobalSet(frame),
                                     frame < sceneCopySets.size() ? sceneCopySets[frame] : VK_NULL_HANDLE };
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
                            0, 2, boundSets, 0, nullptr);

    VkBuffer vertexBuffers[] = { vertexBuffer };
    VkDeviceSize offsets[] = { 0 };
    vkCmdBindVertexBuffers(cmd, 0, 1, vertexBuffers, offsets);
    vkCmdBindIndexBuffer(cmd, indexBuffer, 0, VK_INDEX_TYPE_UINT32);

    PushConstantData push{};
    const float fogStart = settings.fogEnabled ? std::max(settings.fogStart, 0.0f) : 0.0f;
    const float fogDensity = settings.fogEnabled ? std::max(settings.fogDensity, 0.0f) : 0.0f;
    const VkExtent2D copyExtent = (frame < sceneCopyTextures.size() && sceneCopyTextures[frame].valid())
        ? renderGraph.getExtent(sceneCopyTextures[frame]) : VkExtent2D{ 1u, 1u };

    for (uint32_t i = 0; i < pondCount && i < pond::kMaxPonds; ++i)
    {
        const pond::Basin& basin = basins[i];
        const pond::Mesh::Range& range = mesh.ranges[i];
        if (range.indexCount == 0u)
            continue;
        // 每池的颜色 / 波纹 / 清澈度 = 场景配置 × 该池的个性倍率（PondGenerator 2g）。
        push.params = glm::vec4(time, settings.pondsRippleStrength * basin.rippleScale,
                                fogStart, fogDensity);
        push.shallow = glm::vec4(settings.pondsShallowColor.x * basin.shallowShift.r,
                                 settings.pondsShallowColor.y * basin.shallowShift.g,
                                 settings.pondsShallowColor.z * basin.shallowShift.b,
                                 std::clamp(settings.pondsShallowColor.w * basin.clarityScale, 0.05f, 4.0f));
        push.deep = glm::vec4(settings.pondsDeepColor.x * basin.deepShift.r,
                              settings.pondsDeepColor.y * basin.deepShift.g,
                              settings.pondsDeepColor.z * basin.deepShift.b,
                              0.0f);
        push.pond = glm::vec4(static_cast<float>(basin.center.x),
                              static_cast<float>(basin.center.y),
                              basin.radius, basin.level);
        // 决策 253：小池塘波长细一点（0.45×）、大湖粗一点（≤1.6×）；湖越大反射步进允许越远。
        push.screen = glm::vec4(1.0f / static_cast<float>(std::max(copyExtent.width, 1u)),
                                1.0f / static_cast<float>(std::max(copyExtent.height, 1u)),
                                screenReflection ? 1.0f : 0.0f,
                                std::clamp(basin.radius * 4.5f + 30.0f, 55.0f, 320.0f));
        // 决策 254：只有当本帧平面反射的镜面水位正好是这个池塘的水位时才启用平面反射采样。
        const bool planarReady = frameInfo.planarReflectionActive &&
            std::fabs(frameInfo.planarReflectionLevel - basin.level) < 0.08f;
        push.render = glm::vec4(std::clamp(basin.radius * 0.022f, 0.45f, 1.6f), pond::kWaterLift,
                                planarReady ? 1.0f : 0.0f, 0.0f);
        vkCmdPushConstants(cmd, pipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(PushConstantData), &push);
        vkCmdDrawIndexed(cmd, range.indexCount, 1, range.firstIndex, 0, 0);
    }

    frameInfo.telemetry.drawCalls += pondCount;
    frameInfo.telemetry.triangles += indexCount / 3u;
    frameInfo.telemetry.vertices += vertexCount;
    frameInfo.telemetry.descriptorBinds += 1;

    if (!loggedFirstDraw)
    {
        loggedFirstDraw = true;
        std::cout << "[Ponds] first draw | ponds=" << pondCount
                  << " vertices=" << vertexCount << " indices=" << indexCount
                  << " rippleStrength=" << settings.pondsRippleStrength
                  << " sceneCopy=" << (screenReflection ? "on" : "off")
                  << " mirrorLevel=" << frameInfo.planarReflectionLevel
                  << " planarActive=" << (frameInfo.planarReflectionActive ? "on" : "off") << "\n";
    }
}