#include "Render/FaunaPass.h"

#include "AssetPaths.h"
#include "Core/CVar.h"
#include "Core/FrameInfo.h"
#include "Gameplay/Fauna.h"

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{

bool faunaEnabled()
{
    const tiny::cvar::Entry* entry = tiny::cvar::Registry::instance().find("r.fauna.enabled");
    if (entry == nullptr)
        return true;
    return entry->boolValue;
}

constexpr uint32_t kInitialInstanceCapacity = 1024;

} // namespace

FaunaPass::FaunaPass(Device& device, RenderGraph& graph, RenderResources& resources,
                     VkDescriptorSetLayout globalSetLayout, VkFormat depthFormat,
                     DescriptorManager* descriptorManager, VkCommandPool commandPool)
    : device(device), renderGraph(graph), resources(resources),
      globalSetLayout(globalSetLayout), depthFormat(depthFormat),
      descriptorManager(descriptorManager), commandPool(commandPool)
{
}

FaunaPass::~FaunaPass()
{
    pipeline.reset();
    if (pipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    destroyBuffers();
    if (animSetLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(device.getDevice(), animSetLayout, nullptr);
        animSetLayout = VK_NULL_HANDLE;
    }
}

void FaunaPass::init()
{
    if (descriptorManager == nullptr || commandPool == VK_NULL_HANDLE)
        return;
    createBuffers();
    createPipeline();
}

void FaunaPass::createHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage, const char* name, GpuBuffer& out)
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
        throw std::runtime_error(std::string("FaunaPass: buffer creation failed: ") + name);
    out.mapped = allocationInfo.pMappedData;
    out.size = size;
}

void FaunaPass::destroyBuffers()
{
    const auto destroy = [this](GpuBuffer& buffer) {
        if (buffer.buffer != VK_NULL_HANDLE)
        {
            vmaDestroyBuffer(device.getVmaAllocator(), buffer.buffer, buffer.allocation);
            buffer = GpuBuffer{};
        }
    };
    destroy(vertexBuffer);
    destroy(indexBuffer);
    destroy(animBuffer);
    for (GpuBuffer& buffer : kindVertexBuffers)
        destroy(buffer);
    for (GpuBuffer& buffer : kindIndexBuffers)
        destroy(buffer);
    for (GpuBuffer& buffer : instanceBuffers)
        destroy(buffer);
    instanceCapacity = 0;
}

void FaunaPass::createBuffers()
{
    std::string error;
    const std::string assetPath = std::string(TINY_RESOURCE_DIR) + "Fauna/fauna.bin";
    assets = fauna::AssetSet{};
    if (fauna::loadAssetSet(assetPath, assets, &error) && assets.species[0].valid() && assets.species[1].valid() &&
        assets.species[2].valid() && assets.species[3].valid())
    {
        std::cout << "[Fauna] high-detail assets loaded | path=" << assetPath << " bytes=" << (assets.words.size() * 4u)
                  << " fishVerts=" << assets.species[0].vertices.size() << " birdVerts=" << assets.species[1].vertices.size()
                  << " rabbitVerts=" << assets.species[2].vertices.size() << " deerVerts=" << assets.species[3].vertices.size()
                  << "\n";
        for (uint32_t kind = 0; kind < static_cast<uint32_t>(fauna::kKindCount); ++kind)
        {
            const fauna::AssetSpecies& sp = assets.species[kind];
            createHostBuffer(sp.vertices.size() * sizeof(Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                             "fauna.kind.vertices", kindVertexBuffers[kind]);
            std::memcpy(kindVertexBuffers[kind].mapped, sp.vertices.data(), sp.vertices.size() * sizeof(Vertex));
            createHostBuffer(sp.indices.size() * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                             "fauna.kind.indices", kindIndexBuffers[kind]);
            std::memcpy(kindIndexBuffers[kind].mapped, sp.indices.data(), sp.indices.size() * sizeof(uint32_t));
        }
        createHostBuffer(assets.words.size() * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                         "fauna.animation", animBuffer);
        std::memcpy(animBuffer.mapped, assets.words.data(), assets.words.size() * sizeof(uint32_t));
        vmaFlushAllocation(device.getVmaAllocator(), animBuffer.allocation, 0, VK_WHOLE_SIZE);
        createAnimDescriptors();
    }
    else
    {
        std::cout << "[Fauna] high-detail assets unavailable (" << error << "), using procedural meshes\n";
        assets = fauna::AssetSet{};
        if (!fauna::buildMeshes(meshes, &error))
            throw std::runtime_error("FaunaPass: mesh generation failed: " + error);

        createHostBuffer(meshes.vertices.size() * sizeof(Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                         "fauna.vertices", vertexBuffer);
        std::memcpy(vertexBuffer.mapped, meshes.vertices.data(), meshes.vertices.size() * sizeof(Vertex));

        createHostBuffer(meshes.indices.size() * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                         "fauna.indices", indexBuffer);
        std::memcpy(indexBuffer.mapped, meshes.indices.data(), meshes.indices.size() * sizeof(uint32_t));
    }

    instanceCapacity = kInitialInstanceCapacity;
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
        createHostBuffer(instanceCapacity * sizeof(fauna::Instance), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                         "fauna.instances", instanceBuffers[frame]);
}

void FaunaPass::createAnimDescriptors()
{
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    layoutInfo.bindingCount = 1;
    layoutInfo.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(device.getDevice(), &layoutInfo, nullptr, &animSetLayout) != VK_SUCCESS)
        throw std::runtime_error("FaunaPass: animation descriptor set layout creation failed");

    animSet = descriptorManager->allocateSet(animSetLayout);
    VkDescriptorBufferInfo bufferInfo{ animBuffer.buffer, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    write.dstSet = animSet;
    write.dstBinding = 0;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.descriptorCount = 1;
    write.pBufferInfo = &bufferInfo;
    vkUpdateDescriptorSets(device.getDevice(), 1, &write, 0, nullptr);
}

void FaunaPass::ensureInstanceCapacity(uint32_t required)
{
    if (required <= instanceCapacity)
        return;
    uint32_t capacity = instanceCapacity == 0 ? kInitialInstanceCapacity : instanceCapacity;
    while (capacity < required)
        capacity *= 2;
    for (GpuBuffer& buffer : instanceBuffers)
    {
        if (buffer.buffer != VK_NULL_HANDLE)
            vmaDestroyBuffer(device.getVmaAllocator(), buffer.buffer, buffer.allocation);
        buffer = GpuBuffer{};
    }
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
        createHostBuffer(capacity * sizeof(fauna::Instance), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                         "fauna.instances", instanceBuffers[frame]);
    instanceCapacity = capacity;
}

void FaunaPass::createPipeline()
{
    const VkDescriptorSetLayout setLayouts[2] = { globalSetLayout, animSetLayout };
    const uint32_t setLayoutCount = (assets.loaded && animSetLayout != VK_NULL_HANDLE) ? 2u : 1u;
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(FaunaPushConstantData);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = setLayoutCount;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(device.getDevice(), &layoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("FaunaPass: pipeline layout creation failed");

    VkVertexInputBindingDescription bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].stride = sizeof(Vertex);
    bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    bindings[1].binding = 1;
    bindings[1].stride = sizeof(fauna::Instance);
    bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

    VkVertexInputAttributeDescription attributes[8]{};
    attributes[0] = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, position)) };
    attributes[1] = { 1, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, color)) };
    attributes[2] = { 2, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, normal)) };
    attributes[3] = { 3, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, uv)) };
    attributes[4] = { 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(fauna::Instance, posScale)) };
    attributes[5] = { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(fauna::Instance, yawPhase)) };
    attributes[6] = { 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(fauna::Instance, colorMix)) };
    attributes[7] = { 7, 1, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<uint32_t>(offsetof(fauna::Instance, anim)) };

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    config.pipelineLayout = pipelineLayout;
    config.colorAttachmentFormats = { kHdrSceneFormat };
    config.depthAttachmentFormat = depthFormat;
    config.bindingDescriptions.assign(std::begin(bindings), std::end(bindings));
    config.attributeDescriptions.assign(std::begin(attributes), std::end(attributes));

    // alpha 混合：鱼的半透明与远景空气透视都靠片元 alpha。
    // 深度必须写：模型是闭合体；不写深度 + 不裁剪背面时，同一表面先画近面后画远面（索引顺序任意）
    // 会让背面三角形盖住正面，看起来像身上一片片三角形色块/破洞。写深度后最近面获胜。
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    attachment.blendEnable = VK_TRUE;
    attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    attachment.colorBlendOp = VK_BLEND_OP_ADD;
    attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    attachment.alphaBlendOp = VK_BLEND_OP_ADD;
    config.colorBlendAttachments.assign(1, attachment);
    config.colorBlendInfo.attachmentCount = 1;
    config.colorBlendInfo.pAttachments = config.colorBlendAttachments.data();

    config.depthStencilInfo.depthTestEnable = VK_TRUE;
    config.depthStencilInfo.depthWriteEnable = VK_TRUE;
    config.depthStencilInfo.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    config.rasterizationInfo.cullMode = VK_CULL_MODE_NONE;

    pipeline = std::make_unique<Pipeline>(
        device, TINY_SHADER_DIR "fauna.vert.spv", TINY_SHADER_DIR "fauna.frag.spv", config);
}

void FaunaPass::record(VkCommandBuffer cmd, FrameInfo& frameInfo, uint32_t frame)
{
    if (pipeline == nullptr || simWorld == nullptr || !simWorld->probeValid())
        return;
    const std::vector<fauna::Instance>& instances = simWorld->instances();
    if (instances.empty())
        return;

    clock += frameInfo.frameTime;
    ensureInstanceCapacity(static_cast<uint32_t>(instances.size()));
    std::memcpy(instanceBuffers[frame].mapped, instances.data(), instances.size() * sizeof(fauna::Instance));

    pipeline->bind(cmd);
    const VkDescriptorSet global = frameInfo.descriptorManager->getGlobalSet(frame);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &global, 0, nullptr);

    const VkDeviceSize vertexOffset = 0;
    vkCmdBindVertexBuffers(cmd, 1, 1, &instanceBuffers[frame].buffer, &vertexOffset);
    if (assets.loaded && animSet != VK_NULL_HANDLE)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 1, 1, &animSet, 0, nullptr);

    uint32_t drawCalls = 0;
    uint32_t triangles = 0;
    const bool hd = assets.loaded && animSet != VK_NULL_HANDLE;
    for (uint32_t kind = 0; kind < fauna::kKindCount; ++kind)
    {
        const fauna::KindBatch& batch = simWorld->batch(kind);
        const bool kindHd = hd && assets.species[kind].valid();
        const fauna::MeshRange& range = meshes.ranges[kind];
        const uint32_t indexCount = kindHd ? static_cast<uint32_t>(assets.species[kind].indices.size()) : range.indexCount;
        const uint32_t firstIndex = kindHd ? 0u : range.firstIndex;
        if (batch.instanceCount == 0 || indexCount == 0)
            continue;

        const VkBuffer sourceVertex = kindHd ? kindVertexBuffers[kind].buffer : vertexBuffer.buffer;
        const VkBuffer sourceIndex = kindHd ? kindIndexBuffers[kind].buffer : indexBuffer.buffer;
        vkCmdBindVertexBuffers(cmd, 0, 1, &sourceVertex, &vertexOffset);
        vkCmdBindIndexBuffer(cmd, sourceIndex, 0, VK_INDEX_TYPE_UINT32);

        FaunaPushConstantData push;
        push.timeMode = glm::vec4(clock, 0.0f, static_cast<float>(kind), 1.0f);
        push.fade = glm::vec4(kind == fauna::kKindFish ? 0.92f : 1.0f, kindHd ? 1.0f : 0.0f, 0.0f, 0.0f);
        vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(push), &push);
        vkCmdDrawIndexed(cmd, indexCount, batch.instanceCount, firstIndex, 0, batch.firstInstance);
        ++drawCalls;
        triangles += (indexCount / 3u) * batch.instanceCount;
    }
    frameInfo.telemetry.drawCalls += drawCalls;
    frameInfo.telemetry.triangles += triangles;
    frameInfo.telemetry.descriptorBinds += 1u;

    const tiny::cvar::Entry* dbgEntry = tiny::cvar::Registry::instance().find("r.fauna.debug");
    if (dbgEntry != nullptr && dbgEntry->boolValue && frameInfo.frameNumber == 20 && frameInfo.cameraTransform != nullptr)
    {
        const glm::vec3 camPos = frameInfo.cameraTransform->getTranslation();
        static const char* kindNames[fauna::kKindCount] = { "fish", "bird", "rabbit", "deer" };
        std::cout << "[FaunaDbg] camera=(" << camPos.x << "," << camPos.y << "," << camPos.z << ")\n";
        for (uint32_t kind = 0; kind < fauna::kKindCount; ++kind)
        {
            const fauna::KindBatch& batch = simWorld->batch(kind);
            float bestDist = 1e30f;
            uint32_t bestIndex = 0;
            for (uint32_t i = 0; i < batch.instanceCount; ++i)
            {
                const glm::vec3 pos = glm::vec3(instances[batch.firstInstance + i].posScale);
                const float d = glm::length(pos - camPos);
                if (d < bestDist) { bestDist = d; bestIndex = batch.firstInstance + i; }
            }
            if (batch.instanceCount == 0) { std::cout << "[FaunaDbg] " << kindNames[kind] << " none\n"; continue; }
            const fauna::Instance& inst = instances[bestIndex];
            std::cout << "[FaunaDbg] " << kindNames[kind] << " count=" << batch.instanceCount
                      << " pos=(" << inst.posScale.x << "," << inst.posScale.y << "," << inst.posScale.z << ")"
                      << " scale=" << inst.posScale.w << " yaw=" << inst.yawPhase.x << " phase=" << inst.yawPhase.y
                      << " clipA=" << inst.yawPhase.z << " clipB=" << inst.yawPhase.w << " blend=" << inst.anim.w
                      << " dist=" << bestDist << "\n";
        }
    }

    const uint32_t total = static_cast<uint32_t>(instances.size());
    if (!loggedFirst || total != lastLoggedInstances)
    {
        std::cout << "[Fauna] instances=" << total
                  << " fish=" << simWorld->batch(fauna::kKindFish).instanceCount
                  << " birds=" << simWorld->batch(fauna::kKindBird).instanceCount
                  << " rabbits=" << simWorld->batch(fauna::kKindRabbit).instanceCount
                  << " deer=" << simWorld->batch(fauna::kKindDeer).instanceCount
                  << "\n";
        loggedFirst = true;
        lastLoggedInstances = total;
    }
}

void FaunaPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    const uint32_t frame = frameInfo.frameInFlightIndex;
    if (frame >= kFramesInFlight)
        return;

    auto& pass = graph.addGraphicsPass("Fauna");
    pass.writeColor(resources.hdrScene[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeDepth(resources.gbDepth[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.execute([this, &frameInfo, frame](VkCommandBuffer cmd)
    {
        if (!faunaEnabled())
            return;
        record(cmd, frameInfo, frame);
    });
}