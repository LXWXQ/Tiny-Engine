#include "ReflectionPass.h"

#include "Core/CVar.h"
#include "Core/DescriptorManager.h"
#include "Render/Atmosphere.h"
#include "Render/GeometrySystem.h"
#include "Render/SceneGpuBatch.h"
#include "Render/LightingSystem.h"
#include "Render/PondPass.h"
#include "RHI/CommandUtils.h"
#include "Scene/Components.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
constexpr float kDefaultReflectionScale = 0.35f;
constexpr float kMinReflectionScale = 0.2f;
constexpr float kMaxReflectionScale = 0.5f;
constexpr std::int64_t kDefaultReflectionInterval = 2;
constexpr std::int64_t kMaxReflectionInterval = 4;

// 平面反射缓冲相对主渲染尺寸的缩放（决策 252：原来固定 /2 = 0.5，现在可调）。
VkExtent2D scaledExtent(VkExtent2D extent, float scale)
{
    const float clamped = std::clamp(scale, kMinReflectionScale, kMaxReflectionScale);
    return VkExtent2D{
        std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(extent.width) * clamped))),
        std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(extent.height) * clamped)))
    };
}

// 直接读注册表条目而不是 getFloat()：单测/工具在不经过 Application 的情况下构造本 Pass 时
// CVar 可能还没注册，这里返回内置默认值即可。
float reflectionResolutionScale()
{
    const tiny::cvar::Entry* entry =
        tiny::cvar::Registry::instance().find("r.reflection.resolutionScale");
    if (entry == nullptr)
        return kDefaultReflectionScale;
    return std::clamp(static_cast<float>(entry->floatValue), kMinReflectionScale, kMaxReflectionScale);
}

std::int64_t reflectionInterval()
{
    const tiny::cvar::Entry* entry =
        tiny::cvar::Registry::instance().find("r.reflection.interval");
    if (entry == nullptr)
        return kDefaultReflectionInterval;
    return std::clamp<std::int64_t>(entry->intValue, 1, kMaxReflectionInterval);
}
}

ReflectionPass::ReflectionPass(Device& device, RenderGraph& graph, RenderResources& resources,
                               DescriptorManager* descriptorManager,
                               VkDescriptorSetLayout globalSetLayout, VkFormat depthFormat)
    : device(device), renderGraph(graph), resources(resources),
      descriptorManager(descriptorManager), globalSetLayout(globalSetLayout),
      depthFormat(depthFormat)
{
    uboBuffers.fill(VK_NULL_HANDLE);
    uboAllocations.fill(VK_NULL_HANDLE);
    uboMapped.fill(nullptr);
    reflectionSets.fill(VK_NULL_HANDLE);
    shadowViews.fill(VK_NULL_HANDLE);
}

ReflectionPass::~ReflectionPass()
{
    lightingSystem.reset();
    destroyUniformBuffers();

    // B18：探头捕获自己的 UBO（立方体由 unique_ptr 释放，描述符随池回收）。
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (probeUboBuffers[frame] != VK_NULL_HANDLE)
        {
            vmaDestroyBuffer(device.getVmaAllocator(), probeUboBuffers[frame], probeUboAllocations[frame]);
            probeUboBuffers[frame] = VK_NULL_HANDLE;
            probeUboAllocations[frame] = VK_NULL_HANDLE;
            probeUboMapped[frame] = nullptr;
        }
    }

    if (colorSampler != VK_NULL_HANDLE)
        vkDestroySampler(device.getDevice(), colorSampler, nullptr);
    if (gbufferSampler != VK_NULL_HANDLE)
        vkDestroySampler(device.getDevice(), gbufferSampler, nullptr);

    // TD-35：set 1 的占位资源（见 createLightingSkyDescriptors）。
    if (lightingSkyPool != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorPool(device.getDevice(), lightingSkyPool, nullptr);
        lightingSkyPool = VK_NULL_HANDLE;
    }
    if (lightingSkySetLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(device.getDevice(), lightingSkySetLayout, nullptr);
        lightingSkySetLayout = VK_NULL_HANDLE;
    }
    if (lightingSkyAtmosphere != VK_NULL_HANDLE)
    {
        vkDestroyBuffer(device.getDevice(), lightingSkyAtmosphere, nullptr);
        lightingSkyAtmosphere = VK_NULL_HANDLE;
    }
    if (lightingSkyAtmosphereMemory != VK_NULL_HANDLE)
    {
        vkFreeMemory(device.getDevice(), lightingSkyAtmosphereMemory, nullptr);
        lightingSkyAtmosphereMemory = VK_NULL_HANDLE;
    }
    if (lightingSkyDummyDecal != VK_NULL_HANDLE)
    {
        vkDestroyBuffer(device.getDevice(), lightingSkyDummyDecal, nullptr);
        lightingSkyDummyDecal = VK_NULL_HANDLE;
    }
    if (lightingSkyDummyDecalMemory != VK_NULL_HANDLE)
    {
        vkFreeMemory(device.getDevice(), lightingSkyDummyDecalMemory, nullptr);
        lightingSkyDummyDecalMemory = VK_NULL_HANDLE;
    }
    if (lightingSkyProbeParamsMapped != nullptr)
    {
        vkUnmapMemory(device.getDevice(), lightingSkyProbeParamsMemory);
        lightingSkyProbeParamsMapped = nullptr;
    }
    if (lightingSkyProbeParams != VK_NULL_HANDLE)
    {
        vkDestroyBuffer(device.getDevice(), lightingSkyProbeParams, nullptr);
        lightingSkyProbeParams = VK_NULL_HANDLE;
    }
    if (lightingSkyProbeParamsMemory != VK_NULL_HANDLE)
    {
        vkFreeMemory(device.getDevice(), lightingSkyProbeParamsMemory, nullptr);
        lightingSkyProbeParamsMemory = VK_NULL_HANDLE;
    }
    if (lightingSkyDummyStorage != VK_NULL_HANDLE)
    {
        vkDestroyBuffer(device.getDevice(), lightingSkyDummyStorage, nullptr);
        lightingSkyDummyStorage = VK_NULL_HANDLE;
    }
    if (lightingSkyDummyMemory != VK_NULL_HANDLE)
    {
        vkFreeMemory(device.getDevice(), lightingSkyDummyMemory, nullptr);
        lightingSkyDummyMemory = VK_NULL_HANDLE;
    }
}

void ReflectionPass::init()
{
    VkExtent2D baseExtent{ 1, 1 };
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (frame < resources.hdrScene.size() && resources.hdrScene[frame].valid())
        {
            baseExtent = renderGraph.getExtent(resources.hdrScene[frame]);
            break;
        }
    }
    mainExtent = baseExtent;
    appliedScale = reflectionResolutionScale();
    createTextures(scaledExtent(baseExtent, appliedScale));
    createUniformBuffers();

    VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxAnisotropy = 1.0f;
    if (vkCreateSampler(device.getDevice(), &samplerInfo, nullptr, &colorSampler) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: color sampler creation failed");

    samplerInfo.magFilter = VK_FILTER_NEAREST;
    samplerInfo.minFilter = VK_FILTER_NEAREST;
    if (vkCreateSampler(device.getDevice(), &samplerInfo, nullptr, &gbufferSampler) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: gbuffer sampler creation failed");

    createLightingSkyDescriptors();
    lightingSystem = std::make_unique<LightingSystem>(device, globalSetLayout, lightingSkySetLayout);

    const std::int64_t interval = g_singleFrameTargets ? reflectionInterval() : 1;
    std::cout << "[Reflection] planar reflection initialized | extent="
              << currentExtent.width << "x" << currentExtent.height
              << " scale=" << appliedScale << " interval=" << interval << "\n";
    loggedInit = true;
}

void ReflectionPass::createLightingSkyDescriptors()
{
    // 16 字节的占位 SSBO：set 1 binding 0 必须在任何时刻都是有效缓冲，
    // 否则 vkUpdateDescriptorSets 会报 VUID-VkDescriptorBufferInfo-buffer-02998。
    VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bufferInfo.size = 16u;
    // B18：同一块占位既当 SSBO（binding 0）又当 UBO（binding 6），usage 必须两个都带上。
    bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device.getDevice(), &bufferInfo, nullptr, &lightingSkyDummyStorage) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: sky dummy buffer creation failed");

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device.getDevice(), lightingSkyDummyStorage, &requirements);
    VkMemoryAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    allocInfo.allocationSize = requirements.size;
    allocInfo.memoryTypeIndex = device.findMemoryType(requirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(device.getDevice(), &allocInfo, nullptr, &lightingSkyDummyMemory) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: sky dummy memory allocation failed");
    if (vkBindBufferMemory(device.getDevice(), lightingSkyDummyStorage, lightingSkyDummyMemory, 0) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: sky dummy buffer bind failed");

    // B18：探头参数 UBO，常驻映射。
    {
        VkBufferCreateInfo probeCreate{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        probeCreate.size = sizeof(glm::vec4);
        probeCreate.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        probeCreate.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device.getDevice(), &probeCreate, nullptr, &lightingSkyProbeParams) != VK_SUCCESS)
            throw std::runtime_error("ReflectionPass: probe param buffer creation failed");
        VkMemoryRequirements probeReq{};
        vkGetBufferMemoryRequirements(device.getDevice(), lightingSkyProbeParams, &probeReq);
        VkMemoryAllocateInfo probeAlloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        probeAlloc.allocationSize = probeReq.size;
        probeAlloc.memoryTypeIndex = device.findMemoryType(probeReq.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(device.getDevice(), &probeAlloc, nullptr, &lightingSkyProbeParamsMemory) != VK_SUCCESS)
            throw std::runtime_error("ReflectionPass: probe param memory allocation failed");
        if (vkBindBufferMemory(device.getDevice(), lightingSkyProbeParams, lightingSkyProbeParamsMemory, 0) != VK_SUCCESS)
            throw std::runtime_error("ReflectionPass: probe param buffer bind failed");
        if (vkMapMemory(device.getDevice(), lightingSkyProbeParamsMemory, 0, sizeof(glm::vec4), 0,
                        &lightingSkyProbeParamsMapped) != VK_SUCCESS)
            throw std::runtime_error("ReflectionPass: probe param map failed");
        std::memset(lightingSkyProbeParamsMapped, 0, sizeof(glm::vec4));
    }

    // A7：贴花 UBO 占位（784 = vec4 + 8 × 96）。全 0 表示「本帧没有贴花」。
    VkBufferCreateInfo decalInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    decalInfo.size = 16u + 8u * 96u;
    decalInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    decalInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device.getDevice(), &decalInfo, nullptr, &lightingSkyDummyDecal) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: decal dummy buffer creation failed");
    VkMemoryRequirements decalRequirements{};
    vkGetBufferMemoryRequirements(device.getDevice(), lightingSkyDummyDecal, &decalRequirements);
    VkMemoryAllocateInfo decalAlloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    decalAlloc.allocationSize = decalRequirements.size;
    decalAlloc.memoryTypeIndex = device.findMemoryType(decalRequirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(device.getDevice(), &decalAlloc, nullptr, &lightingSkyDummyDecalMemory) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: decal dummy memory allocation failed");
    if (vkBindBufferMemory(device.getDevice(), lightingSkyDummyDecal, lightingSkyDummyDecalMemory, 0) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: decal dummy buffer bind failed");
    {
        void* decalMapped = nullptr;
        if (vkMapMemory(device.getDevice(), lightingSkyDummyDecalMemory, 0, VK_WHOLE_SIZE, 0, &decalMapped) == VK_SUCCESS)
        {
            std::memset(decalMapped, 0, static_cast<size_t>(16u + 8u * 96u));
            vkUnmapMemory(device.getDevice(), lightingSkyDummyDecalMemory);
        }
    }

    // A15：大气 LUT。反射路径查同一张表，内容与 LightingPass 里那份一致。
    {
        VkBufferCreateInfo atmoInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        atmoInfo.size = tiny::atmosphere::kLutBytes;
        atmoInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        atmoInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device.getDevice(), &atmoInfo, nullptr, &lightingSkyAtmosphere) != VK_SUCCESS)
            throw std::runtime_error("ReflectionPass: atmosphere LUT buffer creation failed");
        VkMemoryRequirements atmoRequirements{};
        vkGetBufferMemoryRequirements(device.getDevice(), lightingSkyAtmosphere, &atmoRequirements);
        VkMemoryAllocateInfo atmoAlloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        atmoAlloc.allocationSize = atmoRequirements.size;
        atmoAlloc.memoryTypeIndex = device.findMemoryType(atmoRequirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(device.getDevice(), &atmoAlloc, nullptr, &lightingSkyAtmosphereMemory) != VK_SUCCESS)
            throw std::runtime_error("ReflectionPass: atmosphere LUT memory allocation failed");
        if (vkBindBufferMemory(device.getDevice(), lightingSkyAtmosphere, lightingSkyAtmosphereMemory, 0) != VK_SUCCESS)
            throw std::runtime_error("ReflectionPass: atmosphere LUT buffer bind failed");
        void* atmoMapped = nullptr;
        if (vkMapMemory(device.getDevice(), lightingSkyAtmosphereMemory, 0, VK_WHOLE_SIZE, 0, &atmoMapped) == VK_SUCCESS)
        {
            const std::vector<float> lut = tiny::atmosphere::BuildLutFloats();
            std::memcpy(atmoMapped, lut.data(), tiny::atmosphere::kLutBytes);
            vkUnmapMemory(device.getDevice(), lightingSkyAtmosphereMemory);
        }
    }

    VkDescriptorSetLayoutBinding bindings[7]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // A21：lighting.frag 现在静态声明 set 1 binding 2（SSGI 颜色图），
    // 反射路径也要有这项，否则 vkCreateGraphicsPipelines 报 layout-07988。
    bindings[2].binding = 2;
    bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[2].descriptorCount = 1;
    bindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[3].binding = 3;
    bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[3].descriptorCount = 1;
    bindings[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // A15：lighting.frag 静态声明 set 1 binding 4（大气 LUT），反射路径同样要有。
    bindings[4].binding = 4;
    bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[4].descriptorCount = 1;
    bindings[4].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // B18：lighting.frag 静态声明 set 1 binding 5（探头立方体）。
    bindings[5].binding = 5;
    bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[5].descriptorCount = 1;
    bindings[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // B18：探头参数 UBO。反射/捕获视角不接探头，绑一块全 0 的占位。
    bindings[6].binding = 6;
    bindings[6].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[6].descriptorCount = 1;
    bindings[6].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    layoutInfo.bindingCount = 7;
    layoutInfo.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device.getDevice(), &layoutInfo, nullptr, &lightingSkySetLayout) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: lighting sky set layout failed");

    VkDescriptorPoolSize poolSizes[7]{};
    poolSizes[0] = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kFramesInFlight };
    poolSizes[1] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFramesInFlight };
    poolSizes[2] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFramesInFlight };
    poolSizes[3] = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kFramesInFlight };
    poolSizes[4] = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kFramesInFlight };
    poolSizes[5] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFramesInFlight };
    VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    poolInfo.maxSets = kFramesInFlight;
    poolInfo.poolSizeCount = 6;
    poolInfo.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(device.getDevice(), &poolInfo, nullptr, &lightingSkyPool) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: lighting sky pool failed");

    std::array<VkDescriptorSetLayout, kFramesInFlight> layouts{};
    layouts.fill(lightingSkySetLayout);
    VkDescriptorSetAllocateInfo allocate{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    allocate.descriptorPool = lightingSkyPool;
    allocate.descriptorSetCount = kFramesInFlight;
    allocate.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(device.getDevice(), &allocate, lightingSkySets.data()) != VK_SUCCESS)
        throw std::runtime_error("ReflectionPass: lighting sky sets failed");
}

void ReflectionPass::createTextures(VkExtent2D extent)
{
    static const char* const gbufferNames[kFramesInFlight][5] = {
        { "Reflection.Position.0", "Reflection.Normal.0", "Reflection.Albedo.0", "Reflection.Pbr.0",
          "Reflection.Velocity.0" },
        { "Reflection.Position.1", "Reflection.Normal.1", "Reflection.Albedo.1", "Reflection.Pbr.1",
          "Reflection.Velocity.1" }
    };
    static const char* const depthNames[kFramesInFlight] = {
        "Reflection.Depth.0", "Reflection.Depth.1"
    };
    static const char* const colorNames[kFramesInFlight] = {
        "Reflection.Color.0", "Reflection.Color.1"
    };
    // 第 5 个是 P5-1 的 velocity：主视图的管线声明了 5 个颜色附件，反射复用同一批管线，
    // 所以它的渲染通道也必须是 5 个附件（否则 VUID-vkCmdDrawIndexed-Indirect-colorAttachmentCount-06179）。
    // 反射不需要运动矢量，这张图不参与任何读取。
    const VkFormat gbufferFormats[5] = {
        GBufferFormat::Position, GBufferFormat::Normal,
        GBufferFormat::Albedo, GBufferFormat::Pbr,
        GBufferFormat::Velocity
    };

    currentExtent = extent;

    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (g_singleFrameTargets && frame > 0)
        {
            // 平面反射的这些图只在本帧内（反射 G-Buffer -> 反射 Pass -> SSR/Glass/Water）读写，
            // 合成一份就够；其余槽直接引用槽 0 的句柄。
            for (uint32_t i = 0; i < 5; ++i)
                gbufferTextures[frame][i] = gbufferTextures[0][i];
            depthTextures[frame] = depthTextures[0];
            colorTextures[frame] = colorTextures[0];
            continue;
        }

        for (uint32_t i = 0; i < 5; ++i)
        {
            RenderGraph::TextureDesc desc{};
            desc.name = gbufferNames[frame][i];
            desc.format = gbufferFormats[i];
            desc.extent = extent;
            desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            gbufferTextures[frame][i] = renderGraph.createTexture(desc);
        }

        RenderGraph::TextureDesc depthDesc{};
        depthDesc.name = depthNames[frame];
        depthDesc.format = depthFormat;
        depthDesc.extent = extent;
        depthDesc.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        depthTextures[frame] = renderGraph.createTexture(depthDesc);

        RenderGraph::TextureDesc colorDesc{};
        colorDesc.name = colorNames[frame];
        colorDesc.format = kHdrSceneFormat;
        colorDesc.extent = extent;
        colorDesc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        // 决策 252：平面反射降频后，跳过帧 Water 仍要读这张图而本帧没有 Pass 写它。
        // 标成 persistent（常驻、跨帧保留布局与内容）才满足 RenderGraph 的写覆盖校验，
        // 否则 validateWriteCoverage 会报「读取了瞬时纹理但本帧无人写入」。
        colorDesc.persistent = true;
        colorTextures[frame] = renderGraph.createTexture(colorDesc);
    }
}

void ReflectionPass::createUniformBuffers()
{
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bufferInfo.size = sizeof(GlobalUbo);
        // B18：探头捕获要用 vkCmdUpdateBuffer 在命令缓冲里按顺序改 UBO，
        // 所以多要一个 TRANSFER_DST（memcpy 是录制期写，同一帧两路会互相顶掉）。
        bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                          VMA_ALLOCATION_CREATE_MAPPED_BIT;

        if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &allocInfo,
                            &uboBuffers[frame], &uboAllocations[frame], nullptr) != VK_SUCCESS)
            throw std::runtime_error("ReflectionPass: reflection UBO creation failed");

        VmaAllocationInfo info{};
        vmaGetAllocationInfo(device.getVmaAllocator(), uboAllocations[frame], &info);
        uboMapped[frame] = info.pMappedData;
    }
}

void ReflectionPass::destroyUniformBuffers()
{
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (uboBuffers[frame] != VK_NULL_HANDLE)
            vmaDestroyBuffer(device.getVmaAllocator(), uboBuffers[frame], uboAllocations[frame]);
        uboBuffers[frame] = VK_NULL_HANDLE;
        uboAllocations[frame] = VK_NULL_HANDLE;
        uboMapped[frame] = nullptr;
    }
}

void ReflectionPass::prepareFrame(const GlobalUbo& mainUbo, const glm::mat4& view,
                                  const glm::mat4& unjitteredProjection, float level)
{
    frameUbo = mainUbo;
    mainView = view;
    projection = unjitteredProjection;
    // 决策 254：镜面平面换了水位（海平面 ↔ 池塘）必须重渲，不能沿用节流帧里另一平面的反射图。
    if (hasRendered && std::fabs(level - renderedLevel) > 0.08f)
        hasRendered = false;
    waterLevel = level;
}

void ReflectionPass::resizeTextures(VkExtent2D extent)
{
    if (extent.width == currentExtent.width && extent.height == currentExtent.height)
        return;

    currentExtent = extent;
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        for (uint32_t i = 0; i < 5; ++i)
        {
            if (gbufferTextures[frame][i].valid())
                renderGraph.resizeOwnedTexture(gbufferTextures[frame][i], extent);
        }
        if (depthTextures[frame].valid())
            renderGraph.resizeOwnedTexture(depthTextures[frame], extent);
        if (colorTextures[frame].valid())
            renderGraph.resizeOwnedTexture(colorTextures[frame], extent);
    }

    loggedFirstDraw = false;
    // 新图内容未定义：下一帧必须真渲一遍，节流状态跟着失效。
    hasRendered = false;
}

void ReflectionPass::resize(VkExtent2D extent)
{
    mainExtent = extent;
    appliedScale = reflectionResolutionScale();
    const VkExtent2D target = scaledExtent(extent, appliedScale);
    if (target.width == currentExtent.width && target.height == currentExtent.height)
        return;

    resizeTextures(target);
    std::cout << "[Reflection] resize | extent=" << target.width << "x" << target.height
              << " | base=" << extent.width << "x" << extent.height
              << " scale=" << appliedScale << "\n";
}

void ReflectionPass::setSharedInputs(const VkDescriptorImageInfo& env,
                                     const VkDescriptorImageInfo& irradiance,
                                     const VkDescriptorImageInfo& prefiltered,
                                     const VkDescriptorImageInfo& brdfLut,
                                     const VkDescriptorImageInfo& ssao,
                                     VkSampler shadowSamplerIn,
                                     const std::array<VkImageView, kFramesInFlight>& shadowViewsIn,
                                     VkSampler vsmSamplerIn,
                                     const std::array<VkImageView, kFramesInFlight>& vsmViewsIn,
                                     const std::array<VkBuffer, kFramesInFlight>& vsmPageTablesIn,
                                     const VkDescriptorImageInfo& skyInfoIn)
{
    envInfo = env;
    skyInfo = skyInfoIn;
    irradianceInfo = irradiance;
    prefilteredInfo = prefiltered;
    brdfLutInfo = brdfLut;
    ssaoInfo = ssao;
    shadowSampler = shadowSamplerIn;
    shadowViews = shadowViewsIn;
    vsmSampler = vsmSamplerIn;
    vsmViews = vsmViewsIn;
    vsmPageTables = vsmPageTablesIn;
}

void ReflectionPass::writeReflectionSet(VkDescriptorSet set, uint32_t frame,
                                        const VkImageView* gbufferViews, VkBuffer uboBuffer)
{
        VkDescriptorImageInfo gbufferInfos[4]{};
        for (uint32_t i = 0; i < 4; ++i)
        {
            gbufferInfos[i].sampler = gbufferSampler;
            gbufferInfos[i].imageView = gbufferViews[i];
            gbufferInfos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }

        VkDescriptorBufferInfo uboInfo{};
        uboInfo.buffer = uboBuffer;
        uboInfo.offset = 0;
        uboInfo.range = sizeof(GlobalUbo);

        VkDescriptorBufferInfo materialInfo{};
        materialInfo.buffer = descriptorManager->getMaterialFactorBuffer();
        materialInfo.offset = 0;
        materialInfo.range = VK_WHOLE_SIZE;

        VkDescriptorImageInfo shadowInfo{};
        shadowInfo.sampler = shadowSampler;
        shadowInfo.imageView = shadowViews[frame];
        shadowInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkDescriptorImageInfo colorInfo{};
        colorInfo.sampler = colorSampler;
        colorInfo.imageView = getColorView(frame);
        colorInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkDescriptorImageInfo envInfoLocal = envInfo;
        VkDescriptorImageInfo ssaoInfoLocal = ssaoInfo;
        VkDescriptorImageInfo irradianceInfoLocal = irradianceInfo;
        VkDescriptorImageInfo prefilteredInfoLocal = prefilteredInfo;
        VkDescriptorImageInfo brdfLutInfoLocal = brdfLutInfo;
        if (probeExternalStub != VK_NULL_HANDLE)
        {
            // 只替换 2D 类型的导入图：irradiance/prefiltered 是 samplerCube，
            // 用 2D 视图顶替会触发 VUID-vkCmdDraw-viewType-07752（每面 2 条）。
            // 它们始终停在 SHADER_READ_ONLY，直接复用全局那两张立方体即可。
            envInfoLocal.imageView = probeExternalStub;
            ssaoInfoLocal.imageView = probeExternalStub;
            brdfLutInfoLocal.imageView = probeExternalStub;
        }

        std::vector<VkWriteDescriptorSet> writes(13);  // 0~12；15~19 交给 apply*，20/21 单独 push_back
        auto addImage = [&](uint32_t binding, const VkDescriptorImageInfo* info)
        {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = set;
            writes[binding].dstBinding = binding;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].descriptorCount = 1;
            writes[binding].pImageInfo = info;
        };

        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = set;
        writes[0].dstBinding = 0;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[0].descriptorCount = 1;
        writes[0].pBufferInfo = &uboInfo;

        addImage(1, &envInfoLocal);
        addImage(2, &gbufferInfos[0]);
        addImage(3, &gbufferInfos[1]);
        addImage(4, &gbufferInfos[2]);
        addImage(5, &gbufferInfos[3]);
        addImage(6, &ssaoInfoLocal);
        addImage(7, &irradianceInfoLocal);
        addImage(8, &prefilteredInfoLocal);
        addImage(9, &brdfLutInfoLocal);

        writes[10].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[10].dstSet = set;
        writes[10].dstBinding = 10;
        writes[10].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[10].descriptorCount = 1;
        writes[10].pBufferInfo = &materialInfo;

        writes[11].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[11].dstSet = set;
        writes[11].dstBinding = 11;
        writes[11].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[11].descriptorCount = 1;
        writes[11].pImageInfo = &shadowInfo;

        addImage(12, &colorInfo);


        // P4-6：lighting.frag 静态使用 binding 20（VSM 深度图集 sampler2D）与 21（页表
        // SSBO）。图集没开时 binding 20 仍必须是一张 **2D** 视图 —— 拿 CSM 的 2D_ARRAY
        // 视图顶替会触发 VUID-vkCmdDraw-viewType-07752；这里用 G-Buffer 的 2D 视图占位，
        // 着色器由 vsmParams.x 短路，不会真采到。
        VkDescriptorImageInfo vsmInfo{};
        vsmInfo.sampler = vsmSampler != VK_NULL_HANDLE ? vsmSampler : gbufferSampler;
        vsmInfo.imageView = vsmViews[frame] != VK_NULL_HANDLE
            ? vsmViews[frame] : gbufferInfos[0].imageView;
        vsmInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkWriteDescriptorSet vsmWrite{};
        vsmWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        vsmWrite.dstSet = set;
        vsmWrite.dstBinding = 20;
        vsmWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        vsmWrite.descriptorCount = 1;
        vsmWrite.pImageInfo = &vsmInfo;
        writes.push_back(vsmWrite);

        VkDescriptorBufferInfo vsmPageTableInfo{};
        vsmPageTableInfo.buffer = vsmPageTables[frame] != VK_NULL_HANDLE
            ? vsmPageTables[frame] : descriptorManager->getMaterialFactorBuffer();
        vsmPageTableInfo.offset = 0;
        vsmPageTableInfo.range = VK_WHOLE_SIZE;
        VkWriteDescriptorSet vsmPageTableWrite{};
        vsmPageTableWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        vsmPageTableWrite.dstSet = set;
        vsmPageTableWrite.dstBinding = 21;
        vsmPageTableWrite.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        vsmPageTableWrite.descriptorCount = 1;
        vsmPageTableWrite.pBufferInfo = &vsmPageTableInfo;
        writes.push_back(vsmPageTableWrite);

        // 决策 235/254：sky_sphere.frag 在反射通道的 G-Buffer 里采 binding 22（天空球贴图）。
        // 这个自建 set 之前没写 22，采到的是未定义描述符内容 —— 反射图里的天空是一片
        // 没有云、只有暖白渐变的垃圾色，映到池塘上就是棕橙色条带/脏镜子观感。
        VkDescriptorImageInfo skyInfoLocal = skyInfo;
        if (probeExternalStub != VK_NULL_HANDLE)
            skyInfoLocal.imageView = probeExternalStub;
        VkWriteDescriptorSet skyWrite{};
        skyWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        skyWrite.dstSet = set;
        skyWrite.dstBinding = 22;
        skyWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        skyWrite.descriptorCount = 1;
        skyWrite.pImageInfo = &skyInfoLocal;
        writes.push_back(skyWrite);

        descriptorManager->writeSet(set, writes);
        // lighting.frag 静态使用 binding 15~18（聚簇四张表）。这个 set 是反射通道
        // 自己建的，不会被 buildGlobalSet 覆盖，必须显式补齐，否则验证层会报未更新。
        descriptorManager->applyClusterBindings(set);
        // P2-6：lighting.frag 还静态使用 binding 19（点光源数组），这个自建的
        // set 0 同样要补齐，否则验证层报 08114。
    descriptorManager->applyClusterBindings(set);
    // P2-6：lighting.frag 还静态使用 binding 19（点光源数组），这个自建的
    // set 0 同样要补齐，否则验证层报 08114。
    descriptorManager->applyLightBinding(set);
}

void ReflectionPass::rebuildDescriptors()
{
    if (descriptorManager == nullptr || lightingSystem == nullptr || colorSampler == VK_NULL_HANDLE)
        return;

    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (!colorTextures[frame].valid())
            continue;

        if (reflectionSets[frame] == VK_NULL_HANDLE)
            reflectionSets[frame] = descriptorManager->allocateSet(globalSetLayout);
        if (reflectionSets[frame] == VK_NULL_HANDLE)
            throw std::runtime_error("ReflectionPass: reflection descriptor set allocation failed");

        std::array<VkImageView, 4> views{};
        for (uint32_t i = 0; i < 4; ++i)
            views[i] = renderGraph.getView(gbufferTextures[frame][i]);
        writeReflectionSet(reflectionSets[frame], frame, views.data(), uboBuffers[frame]);
    }
}

void ReflectionPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    active = false;

    // 平面反射和探头捕获在同一帧里共存：前者用 memcpy 写 UBO（录制期），
    // 后者用 vkCmdUpdateBuffer（执行期），互不覆盖。也不能只跑探头 ——
    // 跳过平面反射会让下游读它 G-Buffer 的 pass 拿到 UNDEFINED 布局。
    addPlanarPasses(graph, frameInfo);

    if (probeCapturePending)
        addProbeCapturePasses(graph, frameInfo);
}

void ReflectionPass::addPlanarPasses(RenderGraph& graph, FrameInfo& frameInfo)
{
    const uint32_t frame = frameInfo.frameInFlightIndex;
    // 决策 254：池塘/小湖也可以借用平面反射通道（镜面水位由 Application 选成附近池塘水位）。
    const bool waterWanted = frameInfo.settings.waterEnabled && frameInfo.settings.waterPlanarReflection;
    const bool pondWanted = frameInfo.settings.pondsEnabled && pondPlanarReflectionEnabled();
    const bool wanted = (waterWanted || pondWanted) &&
        lightingSystem != nullptr &&
        (frameInfo.registry.view<TerrainComponent>().size() > 0 ||
         frameInfo.registry.view<VoxelChunkComponent>().size() > 0);
    if (!wanted || frame >= kFramesInFlight || !colorTextures[frame].valid() ||
        reflectionSets[frame] == VK_NULL_HANDLE)
    {
        // 关掉再打开 / 资源没就绪：下一帧必须真渲，不能继续沿用陈旧反射图。
        hasRendered = false;
        frameInfo.planarReflectionActive = false;
        frameInfo.planarReflectionLevel = renderedLevel;
        return;
    }

    // 分辨率倍率热更新（运行中改 CVar）。窗口 resize 走 resize()，随后 Application 会
    // rebuildGlobalDescriptors；这里要自己重建描述符，先等设备空闲以免动到仍在执行的 set。
    const float scale = reflectionResolutionScale();
    const VkExtent2D target = scaledExtent(mainExtent, scale);
    if (target.width != currentExtent.width || target.height != currentExtent.height)
    {
        vkDeviceWaitIdle(device.getDevice());
        appliedScale = scale;
        resizeTextures(target);
        rebuildDescriptors();
        std::cout << "[Reflection] resize | extent=" << target.width << "x" << target.height
                  << " | base=" << mainExtent.width << "x" << mainExtent.height
                  << " scale=" << appliedScale << " (cvar)\n";
    }

    // 降频（决策 252）：间隔 > 1 时非重渲帧不往渲染图里加任何平面反射 Pass，
    // 水面继续采样上一张有效反射图。只有单帧共享目标模式下两帧槽才共用同一张图，
    // 否则另一帧槽的图永不更新，强制每帧重渲。
    const std::int64_t interval = g_singleFrameTargets ? reflectionInterval() : 1;
    if (hasRendered && interval > 1 &&
        frameInfo.frameNumber > lastRenderedFrame &&
        frameInfo.frameNumber - lastRenderedFrame < static_cast<uint64_t>(interval))
    {
        // active 必须保持 true：WaterPass 据此在平面反射与环境贴图之间二选一，
        // 跳过帧若翻成 false，水面会按帧在两套反射之间闪烁。
        active = true;
        // 决策 254：跳过帧沿用上一张反射图 → 下游拿到的镜面水位仍是上次真正渲染的水位。
        frameInfo.planarReflectionActive = true;
        frameInfo.planarReflectionLevel = renderedLevel;
        if (!loggedSkip)
        {
            loggedSkip = true;
            std::cout << "[Reflection] refresh throttled | every " << interval << " frames | frame="
                      << frameInfo.frameNumber << " lastRendered=" << lastRenderedFrame << "\n";
        }
        return;
    }

    active = true;
    hasRendered = true;
    renderedLevel = waterLevel;
    lastRenderedFrame = frameInfo.frameNumber;
    // 决策 254：本帧反射图的镜面水位就是 waterLevel（FrameInfo 早于建图构造，只能在这里回填）。
    frameInfo.planarReflectionActive = true;
    frameInfo.planarReflectionLevel = waterLevel;

    // 镜像反射矩阵：R = T(0, 2*level, 0) * S(1, -1, 1)。
    glm::mat4 mirror(1.0f);
    mirror[1][1] = -1.0f;
    mirror[3][1] = 2.0f * waterLevel;
    const glm::mat4 reflectionView = mainView * mirror;
    const glm::mat4 reflectionProjectionView = projection * reflectionView;
    const glm::vec3 mainCamera(frameUbo.cameraPos);
    const glm::vec3 reflectionCamera(mainCamera.x, 2.0f * waterLevel - mainCamera.y, mainCamera.z);

    // A2：反射视图自己的剔除。compute dispatch 不能出现在渲染通道里，所以单独加一个
    // 不带附件的 pass，在主视图的安全点之后、反射的 G-Buffer 之前跑。
    if (geometrySystem != nullptr)
    {
        SceneGpuBatch* cullBatch = geometrySystem->getSceneGpuBatch();
        if (cullBatch != nullptr && cullBatch->useGpuPath(frameInfo) && cullBatch->hasInstances())
        {
            auto& cullPass = graph.addGraphicsPass("PlanarReflection.Cull");
            cullPass.execute([this, &frameInfo, reflectionProjectionView,
                              reflectionView](VkCommandBuffer cmd)
            {
                SceneGpuBatch* batch = geometrySystem != nullptr
                    ? geometrySystem->getSceneGpuBatch() : nullptr;
                if (batch != nullptr)
                {
                    batch->prepareView(cmd, frameInfo, 1u, reflectionProjectionView, reflectionView);
                }
            });
        }
    }

    auto& gbufferPass = graph.addGraphicsPass("PlanarReflection.GBuffer");
    for (uint32_t i = 0; i < 5; ++i)
        gbufferPass.writeColor(gbufferTextures[frame][i], VK_ATTACHMENT_LOAD_OP_CLEAR);
    VkClearValue depthClear{};
    depthClear.depthStencil = { 1.0f, 0 };
    gbufferPass.writeDepth(depthTextures[frame], VK_ATTACHMENT_LOAD_OP_CLEAR,
                           depthClear, VK_ATTACHMENT_STORE_OP_STORE);
    gbufferPass.setExtent(currentExtent);
    gbufferPass.execute([this, &frameInfo, frame, reflectionProjectionView, reflectionView,
                         reflectionCamera](VkCommandBuffer cmd)
    {
        GlobalUbo reflectionUbo = frameUbo;
        reflectionUbo.projectionView = reflectionProjectionView;
        reflectionUbo.cameraPos = glm::vec4(reflectionCamera, 1.0f);
        // 反射通道走逐灯遍历：它的 set 0 是自己建的，聚簇表的偏移按主视角算，
        // 在这里复用会导致读到与屏幕分块不匹配的区间（实测会挂驱动）。
        reflectionUbo.clusterParams.x = 0.0f;
        std::memcpy(uboMapped[frame], &reflectionUbo, sizeof(reflectionUbo));
        vmaFlushAllocation(device.getVmaAllocator(), uboAllocations[frame], 0, sizeof(reflectionUbo));

        if (geometrySystem == nullptr)
            return;

        GeometrySystem::GeometryViewOverride viewOverride{};
        // 决策 254 修复：平面反射的 G-Buffer 必须绑自己的 set 0（binding 0 = 反射 UBO，
        // 上面刚写入 reflectionProjectionView / reflectionCamera）。以前这里错写成 probeSets[frame]：
        // 探头 set 未分配时回落到主 global set（主相机矩阵，反射图变成主视角画面）；
        // 分配后它的 UBO 里是探头/上一次的数据 —— 反射图天空/几何全错位。
        viewOverride.globalSet = reflectionSets[frame];
        viewOverride.viewProjection = reflectionProjectionView;
        viewOverride.viewMatrix = reflectionView;
        viewOverride.cameraPosition = reflectionCamera;
        viewOverride.clipY = waterLevel;
        viewOverride.clipMode = 1;
        viewOverride.reflection = true;

        // 反射几何的统计不应污染主视角 telemetry（Validate 的 draw call 判据）。
        RenderTelemetry saved = frameInfo.telemetry;
        geometrySystem->render(cmd, frameInfo, &viewOverride);
        frameInfo.telemetry = saved;

        if (!loggedFirstDraw)
        {
            std::cout << "[Reflection] first draw | level=" << waterLevel
                      << " mirrorY=" << reflectionCamera.y
                      << " extent=" << currentExtent.width << "x" << currentExtent.height << "\n";
            loggedFirstDraw = true;
        }
    });


    auto& lightingPass = graph.addGraphicsPass("PlanarReflection.Lighting");
    for (uint32_t i = 0; i < 4; ++i)
        lightingPass.read(gbufferTextures[frame][i]);
    lightingPass.read(resources.environment);
    lightingPass.read(resources.irradiance);
    lightingPass.read(resources.prefiltered);
    lightingPass.read(resources.brdfLut);
    VkClearValue colorClear{};
    colorClear.color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
    lightingPass.writeColor(colorTextures[frame], VK_ATTACHMENT_LOAD_OP_CLEAR, colorClear);
    lightingPass.setExtent(currentExtent);
    lightingPass.execute([this, &frameInfo, frame](VkCommandBuffer cmd)
    {
        VkDescriptorSet set = reflectionSets[frame];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                lightingSystem->getPipelineLayout(), 0, 1, &set, 0, nullptr);
        // A27：这条路径只建了 set0（没有天空可见度、没有云影图），但用的是同一个 lighting.frag，
        // push 块照样会被读。全推 0：天空可见度 enable=0、云影 strength=0，两条分支都不进。
        struct ReflectionLightingPush
        {
            glm::vec4 originAndVoxelSize{ 0.0f };
            glm::vec4 params{ 0.0f, 0.0f, 1.0f, 0.0f };
            glm::vec4 cloudShadowMap{ 0.0f, 0.0f, 1.0f, 0.0f };
            glm::vec4 cloudShadowLayer{ 0.0f };
            glm::vec4 weather{ 0.0f };      // A20：反射里不做天气
            glm::vec4 ssgiParams{ 0.0f };   // A21：反射里不做间接光渗色
            glm::vec4 nprParams{ 0.0f };    // A23：反射里不切 NPR 风格
            glm::vec4 probeParams{ 0.0f };   // B18：反射视角不接探头，但 push 大小必须和着色器一致
        } reflectionPush;
        vkCmdPushConstants(cmd, lightingSystem->getPipelineLayout(), VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(reflectionPush), &reflectionPush);

        // TD-35：把 set 1 补齐并绑定。内容是占位值（上面 push 已把两条分支关掉），
        // 目的只是让管线布局与 lighting.frag 的静态声明一致。
        VkDescriptorSet skySet = lightingSkySets[frame];
        if (skySet != VK_NULL_HANDLE)
        {
            VkDescriptorBufferInfo bufferInfo{ lightingSkyDummyStorage, 0, VK_WHOLE_SIZE };
            VkDescriptorImageInfo imageInfo{ gbufferSampler,
                renderGraph.getView(resources.cloudShadow[frame]),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };

            VkDescriptorBufferInfo decalInfo{ lightingSkyDummyDecal, 0, VK_WHOLE_SIZE };
            VkDescriptorBufferInfo atmoInfo{ lightingSkyAtmosphere, 0, VK_WHOLE_SIZE };
            VkWriteDescriptorSet writes[7]{};
            writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet = skySet;
            writes[0].dstBinding = 0;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[0].pBufferInfo = &bufferInfo;
            writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[1].dstSet = skySet;
            writes[1].dstBinding = 1;
            writes[1].descriptorCount = 1;
            writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[1].pImageInfo = &imageInfo;
            // A21：binding 2 填同一个视图即可 —— 反射路径的 ssgiParams 恒为 0，采样结果不参与运算。
            writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[2].dstSet = skySet;
            writes[2].dstBinding = 2;
            writes[2].descriptorCount = 1;
            writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[2].pImageInfo = &imageInfo;
            // A7：binding 3 是贴花 UBO 占位（全 0 = 没有贴花），反射里不做贴花。
            writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[3].dstSet = skySet;
            writes[3].dstBinding = 3;
            writes[3].descriptorCount = 1;
            writes[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[3].pBufferInfo = &decalInfo;
            // A15：binding 4 = 大气 LUT。header 全 0（关）时着色器不查表。
            writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[4].dstSet = skySet;
            writes[4].dstBinding = 4;
            writes[4].descriptorCount = 1;
            writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[4].pBufferInfo = &atmoInfo;
            // B18：binding 5 = 探头立方体。反射路径的 probeParams 恒为 0（不采），
            // 这里只求一个合法的 cube 句柄，用 irradiance 那张。
            VkDescriptorImageInfo cubeInfo{ irradianceInfo.sampler, irradianceInfo.imageView,
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[5].dstSet = skySet;
            writes[5].dstBinding = 5;
            writes[5].descriptorCount = 1;
            writes[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[5].pImageInfo = &cubeInfo;
            VkDescriptorBufferInfo probeParamInfo{ lightingSkyProbeParams, 0, sizeof(glm::vec4) };
            writes[6].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[6].dstSet = skySet;
            writes[6].dstBinding = 6;
            writes[6].descriptorCount = 1;
            writes[6].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[6].pBufferInfo = &probeParamInfo;
            vkUpdateDescriptorSets(device.getDevice(), 7, writes, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    lightingSystem->getPipelineLayout(), 1, 1, &skySet, 0, nullptr);
        }

        lightingSystem->render(cmd, frameInfo);
    });

}

VkImageView ReflectionPass::getColorView(uint32_t frame) const
{
    if (frame >= kFramesInFlight || !colorTextures[frame].valid())
        return VK_NULL_HANDLE;
    return renderGraph.getView(colorTextures[frame]);
}

RenderGraph::TextureHandle ReflectionPass::getColorHandle(uint32_t frame) const
{
    if (frame >= kFramesInFlight)
        return {};
    return colorTextures[frame];
}

void ReflectionPass::requestProbeCapture(const glm::vec3& position)
{
    if (probeCapturePending)
        return;

    probeCapturePosition = position;
    probeCaptureFace = 0;
    probeCapturePending = true;
    std::cout << "[ProbeCapture] requested | pos=" << position.x << "," << position.y << ","
              << position.z << "\n";
}

bool ReflectionPass::ensureProbeCaptureResources()
{
    if (probeResourcesReady)
        return true;

    probeCube = std::make_unique<CubemapTexture>(device, probeExtent.width, 1u,
                                                VK_FORMAT_R16G16B16A16_SFLOAT, "ProbeCapture");

    // 渲染图把导入纹理当成"整帧停在 SHADER_READ_ONLY"，捕获帧它的屏障会以该布局为
    // 起点；这里先一次性把六面真正转过去，否则首面报 InvalidImageLayout。
    {
        VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        poolInfo.queueFamilyIndex = device.findPhysicalQueueFamilies().graphicsFamily.value();
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        VkCommandPool initPool = VK_NULL_HANDLE;
        vkCreateCommandPool(device.getDevice(), &poolInfo, nullptr, &initPool);
        VkCommandBuffer initCmd = cmdBeginSingleTime(device.getDevice(), initPool);
        VkImageMemoryBarrier cubeInit{};
        cubeInit.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        cubeInit.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        cubeInit.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        cubeInit.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        cubeInit.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        cubeInit.image = probeCube->getImage();
        cubeInit.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6 };
        cubeInit.srcAccessMask = 0;
        cubeInit.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(initCmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &cubeInit);
        cmdEndSingleTime(device.getDevice(), device.getGraphicsQueue(), initPool, initCmd);
        vkDestroyCommandPool(device.getDevice(), initPool, nullptr);
        probeCubeLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    RenderGraph::TextureDesc faceDesc{};
    faceDesc.name = "Probe.FaceRender";
    faceDesc.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    faceDesc.extent = probeExtent;
    faceDesc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
        probeFaceRenderTexture[frame] = renderGraph.createTexture(faceDesc);

    RenderGraph::TextureDesc cubeDesc{};
    cubeDesc.name = "Probe.Cube";
    cubeDesc.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    cubeDesc.extent = probeExtent;
    cubeDesc.arrayLayers = 6;
    cubeDesc.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    cubeDesc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    probeCubeHandle = renderGraph.importTexture(cubeDesc, probeCube->getImage(), probeCube->getView());

    static const VkFormat gbufferFormats[5] = {
        GBufferFormat::Position, GBufferFormat::Normal, GBufferFormat::Albedo,
        GBufferFormat::Pbr, GBufferFormat::Velocity
    };
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        for (uint32_t i = 0; i < 5; ++i)
        {
            RenderGraph::TextureDesc desc{};
            desc.name = "Probe.GBuffer." + std::to_string(frame) + "." + std::to_string(i);
            desc.format = gbufferFormats[i];
            desc.extent = probeExtent;
            desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            probeGbufferTextures[frame][i] = renderGraph.createTexture(desc);
        }
        RenderGraph::TextureDesc depthDesc{};
        depthDesc.name = "Probe.Depth." + std::to_string(frame);
        depthDesc.format = depthFormat;
        depthDesc.extent = probeExtent;
        depthDesc.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        probeDepthTexture[frame] = renderGraph.createTexture(depthDesc);
    }

    // 探头自己的 UBO：不能和平面反射共用（同一帧两路都写，后写的会顶掉前者）。
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bufferInfo.size = sizeof(GlobalUbo);
        bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                          VMA_ALLOCATION_CREATE_MAPPED_BIT;

        if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &allocInfo,
                            &probeUboBuffers[frame], &probeUboAllocations[frame], nullptr) != VK_SUCCESS)
            throw std::runtime_error("ReflectionPass: probe UBO creation failed");

        VmaAllocationInfo info{};
        vmaGetAllocationInfo(device.getVmaAllocator(), probeUboAllocations[frame], &info);
        probeUboMapped[frame] = info.pMappedData;
    }

    // 探头自己的 set 0：binding 1~4 必须指向探头刚渲的那套 G-Buffer。
    // 复用平面反射的 set 会采到别人的缓冲 —— 画面是错的，布局检查也会报。
    if (descriptorManager != nullptr && globalSetLayout != VK_NULL_HANDLE)
    {
        for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
        {
            probeSets[frame] = descriptorManager->allocateSet(globalSetLayout);
            if (probeSets[frame] == VK_NULL_HANDLE)
                throw std::runtime_error("ReflectionPass: probe descriptor set allocation failed");

            // 具体的 G-Buffer 绑定在每面捕获时现写（每面各有一套纹理）。
        }
    }

    probeResourcesReady = true;
    std::cout << "[ProbeCapture] resources created | cube=" << probeExtent.width << "x"
              << probeExtent.height << "\n";
    return true;
}

void ReflectionPass::addProbeCapturePasses(RenderGraph& graph, FrameInfo& frameInfo)
{
    // 探头捕获在主视角稳定之后才开始：第一帧的相机还没就位、资源也可能还在加载，
    // 那样录进去的立方体会带着黑边。
    if (lightingSystem == nullptr || geometrySystem == nullptr || frameInfo.frameNumber < 24)
        return;
    // 探头的图在第一次捕获那一帧建（和平面反射的 createTextures 同一时机），
    // 在 init 里建会让渲染图在本帧排不上它们的布局转换。
    if (!ensureProbeCaptureResources())
        return;

    const uint32_t frame = frameInfo.frameInFlightIndex;
    if (frame >= kFramesInFlight || probeSets[frame] == VK_NULL_HANDLE ||
        !ensureProbeCaptureResources())
    {
        probeCapturePending = false;
        std::cout << "[ProbeCapture] aborted | probe descriptors unavailable\n";
        return;
    }

    // 立方体六面的朝向（Vulkan 的 +X/-X/+Y/-Y/+Z/-Z 顺序）。
    static const glm::vec3 faceDirections[6] = {
        { 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, -1.0f }
    };

    // B18：把本面的朝向写进 set 1 binding 6 的 UBO（w = -1 让光照给天空像素补全景色）。
    if (lightingSkyProbeParamsMapped != nullptr)
    {
        const glm::vec4 params = probeCapturePending
            ? glm::vec4(faceDirections[probeCaptureFace % 6], -1.0f)
            : glm::vec4(0.0f);
        std::memcpy(lightingSkyProbeParamsMapped, &params, sizeof(glm::vec4));
    }
    static const glm::vec3 faceUpVectors[6] = {
        { 0.0f, -1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, -1.0f },
        { 0.0f, -1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }
    };

    const uint32_t face = probeCaptureFace;
    const glm::vec3 origin = probeCapturePosition;
    const glm::mat4 faceView = glm::lookAt(origin, origin + faceDirections[face], faceUpVectors[face]);
    const glm::mat4 faceProjection = glm::perspective(glm::radians(90.0f), 1.0f, 0.05f, 256.0f);
    const glm::mat4 faceProjectionView = faceProjection * faceView;

    // 每面新建一套 G-Buffer：复用同一批纹理会让渲染图在「上一面留下的
    // SHADER_READ_ONLY」和「本面 CLEAR 写入」之间错判，六面各报四条布局错。
    static const VkFormat probeGbufferFormats[5] = {
        GBufferFormat::Position, GBufferFormat::Normal, GBufferFormat::Albedo,
        GBufferFormat::Pbr, GBufferFormat::Velocity
    };
    std::array<RenderGraph::TextureHandle, 5> faceGbuffer{};
    for (uint32_t i = 0; i < 5; ++i)
    {
        RenderGraph::TextureDesc desc{};
        desc.name = "Probe.GBuffer.F" + std::to_string(face) + "." + std::to_string(i);
        desc.format = probeGbufferFormats[i];
        desc.extent = probeExtent;
        desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        faceGbuffer[i] = graph.createTexture(desc);
    }
    RenderGraph::TextureDesc faceDepthDesc{};
    faceDepthDesc.name = "Probe.Depth.F" + std::to_string(face);
    faceDepthDesc.format = depthFormat;
    faceDepthDesc.extent = probeExtent;
    faceDepthDesc.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const RenderGraph::TextureHandle faceDepth = graph.createTexture(faceDepthDesc);

    // set 0 里的 binding 1~4 必须指向本面这套 G-Buffer（每面一份）。
    if (probeSets[frame] != VK_NULL_HANDLE)
    {
        std::array<VkImageView, 4> faceViews{};
        for (uint32_t i = 0; i < 4; ++i)
            faceViews[i] = renderGraph.getView(faceGbuffer[i]);
        probeExternalStub = faceViews[0];
        writeReflectionSet(probeSets[frame], frame, faceViews.data(), probeUboBuffers[frame]);
        probeExternalStub = VK_NULL_HANDLE;
    }

    auto& gbufferPass = graph.addGraphicsPass("ProbeCapture.GBuffer." + std::to_string(face));
    for (uint32_t i = 0; i < 5; ++i)
        gbufferPass.writeColor(faceGbuffer[i], VK_ATTACHMENT_LOAD_OP_CLEAR);
    VkClearValue depthClear{};
    depthClear.depthStencil = { 1.0f, 0 };
    gbufferPass.writeDepth(faceDepth, VK_ATTACHMENT_LOAD_OP_CLEAR,
                           depthClear, VK_ATTACHMENT_STORE_OP_STORE);
    // 让探头这一帧排在共享输入的布局转换之后（env/IBL/SSAO 是外部导入图，
    // 转换由主通道的 pass 声明；探头 pass 排太早会读到 UNDEFINED）。

    gbufferPass.setExtent(probeExtent);
    gbufferPass.execute([this, &frameInfo, frame, face, faceProjectionView, faceView, origin](VkCommandBuffer cmd)
    {
        GlobalUbo probeUbo = frameUbo;
        probeUbo.projectionView = faceProjectionView;
        probeUbo.cameraPos = glm::vec4(origin, 1.0f);
        // 与平面反射一样：逐灯遍历，不能沿用主视角的聚簇表偏移。
        probeUbo.clusterParams.x = 0.0f;
        std::memcpy(probeUboMapped[frame], &probeUbo, sizeof(probeUbo));
        vmaFlushAllocation(device.getVmaAllocator(), probeUboAllocations[frame], 0, sizeof(probeUbo));

        if (geometrySystem == nullptr)
            return;

        GeometrySystem::GeometryViewOverride viewOverride{};
        viewOverride.globalSet = reflectionSets[frame];
        viewOverride.viewProjection = faceProjectionView;
        viewOverride.viewMatrix = faceView;
        viewOverride.cameraPosition = origin;
        viewOverride.clipMode = 0;
        viewOverride.reflection = true;

        // 探头的绘制不该污染主视角 telemetry。
        RenderTelemetry saved = frameInfo.telemetry;
        geometrySystem->render(cmd, frameInfo, &viewOverride);
        frameInfo.telemetry = saved;
    });

    auto& lightingPass = graph.addGraphicsPass("ProbeCapture.Lighting." + std::to_string(face));
    for (uint32_t i = 0; i < 4; ++i)
        lightingPass.read(faceGbuffer[i]);

    // 不声明 IBL 的 read：这四张图整帧都停在 SHADER_READ_ONLY，声明反而让渲染图
    // 按"从 UNDEFINED 转过来"处理，每面报一条 InvalidImageLayout。
    VkClearValue colorClear{};
    colorClear.color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
    lightingPass.writeColor(probeFaceRenderTexture[frame], VK_ATTACHMENT_LOAD_OP_CLEAR, colorClear);
    lightingPass.setExtent(probeExtent);
    const glm::vec3 probeCaptureFaceDirection = faceDirections[face];
    lightingPass.execute([this, &frameInfo, frame, probeCaptureFaceDirection](VkCommandBuffer cmd)
    {
        VkDescriptorSet set = probeSets[frame];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                lightingSystem->getPipelineLayout(), 0, 1, &set, 0, nullptr);

        // 与平面反射同样的全 0 push：天空可见度、云影、天气、SSGI、NPR 全部关闭。
        struct ProbeLightingPush
        {
            glm::vec4 originAndVoxelSize{ 0.0f };
            glm::vec4 params{ 0.0f, 0.0f, 1.0f, 0.0f };
            glm::vec4 cloudShadowMap{ 0.0f, 0.0f, 1.0f, 0.0f };
            glm::vec4 cloudShadowLayer{ 0.0f };
            glm::vec4 weather{ 0.0f };
            glm::vec4 ssgiParams{ 0.0f };
            glm::vec4 nprParams{ 0.0f };
        } probePush;
        vkCmdPushConstants(cmd, lightingSystem->getPipelineLayout(), VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(probePush), &probePush);

        VkDescriptorSet skySet = lightingSkySets[frame];
        if (skySet != VK_NULL_HANDLE)
        {
            VkDescriptorBufferInfo bufferInfo{ lightingSkyDummyStorage, 0, VK_WHOLE_SIZE };
            // 捕获路径不绑定云影图：这个场景里 CloudShadowPass 可能整帧不跑，
            // 那张图会停在 UNDEFINED，绑上去就是 6 条 InvalidImageLayout（每面一条）。
            // push 里的云影强度已经是 0，绑定谁都不影响结果，这里用本帧确定被读的 brdfLut。
            VkDescriptorImageInfo imageInfo{ gbufferSampler,
                renderGraph.getView(resources.brdfLut),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkDescriptorBufferInfo decalInfo{ lightingSkyDummyDecal, 0, VK_WHOLE_SIZE };
            VkDescriptorBufferInfo atmoInfo{ lightingSkyAtmosphere, 0, VK_WHOLE_SIZE };

            VkWriteDescriptorSet writes[7]{};
            for (uint32_t i = 0; i < 5; ++i)
                writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet = skySet; writes[0].dstBinding = 0; writes[0].descriptorCount = 1;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[0].pBufferInfo = &bufferInfo;
            writes[1].dstSet = skySet; writes[1].dstBinding = 1; writes[1].descriptorCount = 1;
            writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[1].pImageInfo = &imageInfo;
            writes[2].dstSet = skySet; writes[2].dstBinding = 2; writes[2].descriptorCount = 1;
            writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[2].pImageInfo = &imageInfo;
            writes[3].dstSet = skySet; writes[3].dstBinding = 3; writes[3].descriptorCount = 1;
            writes[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[3].pBufferInfo = &decalInfo;
            writes[4].dstSet = skySet; writes[4].dstBinding = 4; writes[4].descriptorCount = 1;
            writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[4].pBufferInfo = &atmoInfo;
            // B18：binding 5 = 探头立方体。反射路径的 probeParams 恒为 0（不采），
            // 这里只求一个合法的 cube 句柄，用 irradiance 那张。
            VkDescriptorImageInfo cubeInfo{ irradianceInfo.sampler, irradianceInfo.imageView,
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[5].dstSet = skySet;
            writes[5].dstBinding = 5;
            writes[5].descriptorCount = 1;
            writes[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[5].pImageInfo = &cubeInfo;
            VkDescriptorBufferInfo probeParamInfo{ lightingSkyProbeParams, 0, sizeof(glm::vec4) };
            writes[6].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[6].dstSet = skySet;
            writes[6].dstBinding = 6;
            writes[6].descriptorCount = 1;
            writes[6].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[6].pBufferInfo = &probeParamInfo;
            vkUpdateDescriptorSets(device.getDevice(), 7, writes, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    lightingSystem->getPipelineLayout(), 1, 1, &skySet, 0, nullptr);
        }

        lightingSystem->render(cmd, frameInfo);
    });

    // 立方体贴图不在渲染图里当附件：显式声明外部状态 + 手工拷贝进第 face 层，
    // 拷完再转回 SHADER_READ_ONLY（下一帧采样用）。
    RenderGraph::ExternalState cubeEnd{};
    cubeEnd.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    cubeEnd.stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    cubeEnd.access = VK_ACCESS_2_SHADER_READ_BIT;
    // 渲染图比较外部纹理的"上一帧交回"与"本帧入口"三元组：layout + stage + access。
    // 只把 layout 写成 SHADER_READ_ONLY 但 stage 留 COPY_BIT 会被判定状态漂移（致命）。
    RenderGraph::ExternalState cubeStart = cubeEnd;
    if (probeCubeLayout == VK_IMAGE_LAYOUT_UNDEFINED)
    {
        cubeStart.layout = VK_IMAGE_LAYOUT_UNDEFINED;
        cubeStart.stage = VK_PIPELINE_STAGE_2_NONE;
        cubeStart.access = VK_ACCESS_2_NONE;
    }
    graph.declareExternalTexture(probeCubeHandle, cubeStart, cubeEnd);

    auto& copyPass = graph.addGraphicsPass("ProbeCapture.Copy." + std::to_string(face));
    copyPass.read(probeFaceRenderTexture[frame]);
    copyPass.execute([this, face, frame](VkCommandBuffer cmd)
    {
        VkImageMemoryBarrier toTransfer[2]{};
        toTransfer[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer[0].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        toTransfer[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toTransfer[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer[0].image = renderGraph.getImage(probeFaceRenderTexture[frame]);
        toTransfer[0].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        toTransfer[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        toTransfer[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

        toTransfer[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer[1].oldLayout = probeCubeLayout;
        toTransfer[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer[1].image = probeCube->getImage();
        toTransfer[1].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, face, 1 };
        toTransfer[1].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        toTransfer[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, toTransfer);

        VkImageCopy region{};
        region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, face, 1 };
        region.extent = { probeExtent.width, probeExtent.height, 1 };
        vkCmdCopyImage(cmd, renderGraph.getImage(probeFaceRenderTexture[frame]),
                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, probeCube->getImage(),
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        VkImageMemoryBarrier back[2]{};
        back[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        back[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        back[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        back[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        back[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        back[0].image = renderGraph.getImage(probeFaceRenderTexture[frame]);
        back[0].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        back[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        back[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        back[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        back[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        back[1].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        back[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        back[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        back[1].image = probeCube->getImage();
        back[1].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, face, 1 };
        back[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        back[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, back);
    });
    probeCubeLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    probeCaptureFace = face + 1;
    if (probeCaptureFace >= 6)
    {
        probeCaptureFace = 0;
        probeCapturePending = false;
        probeCaptureDone = true;
        std::cout << "[ProbeCapture] done | pos=" << origin.x << "," << origin.y << "," << origin.z
                  << " size=" << probeExtent.width << "\n";
    }
}

