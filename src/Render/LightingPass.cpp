#include "LightingPass.h"
#include "Render/Atmosphere.h"
#include <cmath>
#include <cstring>
#include <vector>
#include "Core/DescriptorManager.h"
#include "Render/CloudPass.h"
#include "Core/CVar.h"
#include "Scene/FeatureComponents.h"   // A7：贴花组件
#include <glm/glm.hpp>   // A27：共享 ShadowActive 谓词（云影开没开，两边必须同一个判断）
#include <iostream>
#include <stdexcept>
#include <array>

LightingPass::LightingPass(Device& device, GBuffer& gBuffer, Swapchain& swapchain,
                           RenderGraph& graph, RenderResources& resources,
                           VkDescriptorSetLayout globalLayout)
    : vulkanDevice(device), gBuffer(gBuffer), vulkanSwapchain(swapchain),
      renderGraph(graph), resources(resources), globalSetLayout(globalLayout)
{
}

LightingPass::~LightingPass()
{
    // 管线布局持有 skySetLayout，必须先把它放掉再销毁 layout。
    lightingSystem.reset();
    if (decalMapped != nullptr)
    {
        vkUnmapMemory(vulkanDevice.getDevice(), decalMemory);
        decalMapped = nullptr;
    }
    if (decalBuffer != VK_NULL_HANDLE)
    {
        vkDestroyBuffer(vulkanDevice.getDevice(), decalBuffer, nullptr);
        decalBuffer = VK_NULL_HANDLE;
    }
    if (decalMemory != VK_NULL_HANDLE)
    {
        vkFreeMemory(vulkanDevice.getDevice(), decalMemory, nullptr);
        decalMemory = VK_NULL_HANDLE;
    }
    if (skyPool != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorPool(vulkanDevice.getDevice(), skyPool, nullptr);
        skyPool = VK_NULL_HANDLE;
    }
    if (skySetLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(vulkanDevice.getDevice(), skySetLayout, nullptr);
        skySetLayout = VK_NULL_HANDLE;
    }
    if (cloudShadowSampler != VK_NULL_HANDLE)
    {
        vkDestroySampler(vulkanDevice.getDevice(), cloudShadowSampler, nullptr);
        cloudShadowSampler = VK_NULL_HANDLE;
    }
    if (atmosphereMapped != nullptr)
    {
        vkUnmapMemory(vulkanDevice.getDevice(), atmosphereMemory);
        atmosphereMapped = nullptr;
    }
    if (atmosphereBuffer != VK_NULL_HANDLE)
    {
        vkDestroyBuffer(vulkanDevice.getDevice(), atmosphereBuffer, nullptr);
        atmosphereBuffer = VK_NULL_HANDLE;
    }
    if (atmosphereMemory != VK_NULL_HANDLE)
    {
        vkFreeMemory(vulkanDevice.getDevice(), atmosphereMemory, nullptr);
        atmosphereMemory = VK_NULL_HANDLE;
    }
    if (skyDummyStorage != VK_NULL_HANDLE)
    {
        vkDestroyBuffer(vulkanDevice.getDevice(), skyDummyStorage, nullptr);
        skyDummyStorage = VK_NULL_HANDLE;
    }
    if (skyDummyMemory != VK_NULL_HANDLE)
    {
        vkFreeMemory(vulkanDevice.getDevice(), skyDummyMemory, nullptr);
        skyDummyMemory = VK_NULL_HANDLE;
    }
    if (probeCubeFallbackSampler != VK_NULL_HANDLE)
    {
        vkDestroySampler(vulkanDevice.getDevice(), probeCubeFallbackSampler, nullptr);
        probeCubeFallbackSampler = VK_NULL_HANDLE;
    }
    if (skyProbeMapped != nullptr)
    {
        vkUnmapMemory(vulkanDevice.getDevice(), skyProbeMemory);
        skyProbeMapped = nullptr;
    }
    if (skyProbeBuffer != VK_NULL_HANDLE)
    {
        vkDestroyBuffer(vulkanDevice.getDevice(), skyProbeBuffer, nullptr);
        skyProbeBuffer = VK_NULL_HANDLE;
    }
    if (skyProbeMemory != VK_NULL_HANDLE)
    {
        vkFreeMemory(vulkanDevice.getDevice(), skyProbeMemory, nullptr);
        skyProbeMemory = VK_NULL_HANDLE;
    }
}

void LightingPass::init()
{
    // 把交换链的所有图像导入渲染图。
    // initialLayout 用 UNDEFINED：present 之后 Vulkan 规定交换链图像布局回到未定义，
    // 每帧都是全新的，所以我们每帧都从 UNDEFINED 开始（内容由 clear 负责）。
    resources.swapchainImages.resize(vulkanSwapchain.imageCount());
    for (uint32_t i = 0; i < vulkanSwapchain.imageCount(); ++i)
    {
        RenderGraph::TextureDesc desc;
        desc.name = "Swapchain[" + std::to_string(i) + "]";
        desc.format = vulkanSwapchain.getSwapChainImageFormat();
        desc.extent = vulkanSwapchain.getSwapChainExtent();
        desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        resources.swapchainImages[i] = renderGraph.importTexture(
            desc, vulkanSwapchain.getImage(i), vulkanSwapchain.getImageView(i),
            VK_IMAGE_LAYOUT_UNDEFINED);
    }

    // D-2：光照的终点是线性 HDR 图，不再是交换链。
    // D-4：每个 frame slot 一张，避免第 N+1 帧覆盖 GPU 仍在读的第 N 帧结果。
    // 这里顺便承担了"交换链资源导入"的职责，所以 PresentPass 依赖 LightingPass 先 init。
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (g_singleFrameTargets && frame > 0)
        {
            resources.hdrScene[frame] = resources.hdrScene[0];
            continue;
        }

        RenderGraph::TextureDesc hdrDesc;
        hdrDesc.name = "HDR.Scene.Frame" + std::to_string(frame);
        hdrDesc.format = kHdrSceneFormat;
        hdrDesc.extent = vulkanSwapchain.getSwapChainExtent();
        hdrDesc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        resources.hdrScene[frame] = renderGraph.createTexture(hdrDesc);
    }

    // P7-2（决策 162）：天光可见度体积的独立描述符集（set 1，单个 storage buffer）。
    // 单独开一个集合的原因：全局集合被二十多个 shader 共用，往里加 binding 等于给
    // 所有 Pass 增加回归面；而这一步只需要「光照能采到体积」。
    VkDescriptorSetLayoutBinding skyBindings[7]{};
    skyBindings[0].binding = 0;
    skyBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    skyBindings[0].descriptorCount = 1;
    skyBindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // A27：binding 1 = 云影覆盖度图。放在这个「照明专用」集合里而不是全局集合，
    // 理由和 P7-2 一样：全局集合二十多个 shader 共用，加一个 binding 就是一轮全量回归。
    skyBindings[1].binding = 1;
    skyBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    skyBindings[1].descriptorCount = 1;
    skyBindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // A21：binding 2 = SSGI 间接光图。同理放进这个照明专用集合。
    skyBindings[2].binding = 2;
    skyBindings[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    skyBindings[2].descriptorCount = 1;
    skyBindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // A7：binding 3 = 贴花 UBO（8 个盒投影贴花）。同样只挂在这个照明专用集合上。
    skyBindings[3].binding = 3;
    skyBindings[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    skyBindings[3].descriptorCount = 1;
    skyBindings[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // A15：binding 4 = 大气 LUT（transmittance + multiscatter，纯 CPU 预计算后直接 memcpy）。
    skyBindings[4].binding = 4;
    skyBindings[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    skyBindings[4].descriptorCount = 1;
    skyBindings[4].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // B18：探头立方体。
    skyBindings[5].binding = 5;
    skyBindings[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    skyBindings[5].descriptorCount = 1;
    skyBindings[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // B18：探头参数走独立 UBO。别的 Pass 也用 lighting.frag，但它们从不写 push 里的这个槽，
    // 用 push 当开关会读到垃圾（p5 面罩被误采样就是这么来的）。
    skyBindings[6].binding = 6;
    skyBindings[6].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    skyBindings[6].descriptorCount = 1;
    skyBindings[6].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    // A7：贴花 UBO —— host visible，每帧直接 memcpy。布局必须和 lighting.frag 的
    // DecalBlock 一致：vec4 header + 8 × (mat4 inverseWorld, vec4 color, vec4 params)。
    {
        VkDeviceSize decalSize = sizeof(glm::vec4) + kMaxDecals * (sizeof(glm::mat4) + 2 * sizeof(glm::vec4));
        VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size = decalSize;
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(vulkanDevice.getDevice(), &bi, nullptr, &decalBuffer) != VK_SUCCESS)
            throw std::runtime_error("LightingPass: decal buffer failed!");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(vulkanDevice.getDevice(), decalBuffer, &req);
        VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = vulkanDevice.findMemoryType(req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(vulkanDevice.getDevice(), &ai, nullptr, &decalMemory) != VK_SUCCESS)
            throw std::runtime_error("LightingPass: decal memory failed!");
        vkBindBufferMemory(vulkanDevice.getDevice(), decalBuffer, decalMemory, 0);
        vkMapMemory(vulkanDevice.getDevice(), decalMemory, 0, decalSize, 0, &decalMapped);
    }

    VkDescriptorSetLayoutCreateInfo skyLayoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    skyLayoutInfo.bindingCount = 7;
    skyLayoutInfo.pBindings = skyBindings;
    if (vkCreateDescriptorSetLayout(vulkanDevice.getDevice(), &skyLayoutInfo, nullptr, &skySetLayout) != VK_SUCCESS)
        throw std::runtime_error("LightingPass: sky visibility set layout failed!");

    VkDescriptorPoolSize skyPoolSizes[7]{};
    skyPoolSizes[0] = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kFramesInFlight };
    skyPoolSizes[1] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFramesInFlight };
    skyPoolSizes[2] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFramesInFlight };
    skyPoolSizes[3] = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kFramesInFlight };
    skyPoolSizes[4] = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kFramesInFlight };
    skyPoolSizes[5] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFramesInFlight };
    skyPoolSizes[6] = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kFramesInFlight };
    VkDescriptorPoolCreateInfo skyPoolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    skyPoolInfo.maxSets = kFramesInFlight;
    skyPoolInfo.poolSizeCount = 6;
    skyPoolInfo.pPoolSizes = skyPoolSizes;
    if (vkCreateDescriptorPool(vulkanDevice.getDevice(), &skyPoolInfo, nullptr, &skyPool) != VK_SUCCESS)
        throw std::runtime_error("LightingPass: sky visibility pool failed!");

    std::array<VkDescriptorSetLayout, kFramesInFlight> skyLayouts{};
    skyLayouts.fill(skySetLayout);
    VkDescriptorSetAllocateInfo skyAllocate{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    skyAllocate.descriptorPool = skyPool;
    skyAllocate.descriptorSetCount = kFramesInFlight;
    skyAllocate.pSetLayouts = skyLayouts.data();
    if (vkAllocateDescriptorSets(vulkanDevice.getDevice(), &skyAllocate, skySets.data()) != VK_SUCCESS)
        throw std::runtime_error("LightingPass: sky visibility sets failed!");

    // A27：云影覆盖度图。在这里创建而不是在 CloudPass 里，是因为 LightingPass::init 是
    // 全工程最早被调用的几个 init 之一（上面 49 行的注释已经说明了这个职责），
    // 云影图必须在两个 pass 各自 addToGraph 之前就有确定的句柄。
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        RenderGraph::TextureDesc desc;
        desc.name = "CloudShadow.Frame" + std::to_string(frame);
        desc.format = VK_FORMAT_R8_UNORM;
        desc.extent = VkExtent2D{ kCloudShadowResolution, kCloudShadowResolution };
        desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        resources.cloudShadow[frame] = renderGraph.createTexture(desc);
    }

    VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxAnisotropy = 1.0f;
    if (vkCreateSampler(vulkanDevice.getDevice(), &samplerInfo, nullptr, &cloudShadowSampler) != VK_SUCCESS)
        throw std::runtime_error("LightingPass: 云影采样器创建失败");

    // A27：占位 SSBO，见头文件里的说明。
    VkBufferCreateInfo dummyInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    dummyInfo.size = 16u;
    dummyInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    dummyInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vulkanDevice.getDevice(), &dummyInfo, nullptr, &skyDummyStorage) != VK_SUCCESS)
        throw std::runtime_error("LightingPass: sky dummy buffer creation failed");
    VkMemoryRequirements dummyRequirements{};
    vkGetBufferMemoryRequirements(vulkanDevice.getDevice(), skyDummyStorage, &dummyRequirements);
    VkMemoryAllocateInfo dummyAllocate{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    dummyAllocate.allocationSize = dummyRequirements.size;
    dummyAllocate.memoryTypeIndex = vulkanDevice.findMemoryType(dummyRequirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (vkAllocateMemory(vulkanDevice.getDevice(), &dummyAllocate, nullptr, &skyDummyMemory) != VK_SUCCESS)
        throw std::runtime_error("LightingPass: sky dummy memory allocation failed");
    if (vkBindBufferMemory(vulkanDevice.getDevice(), skyDummyStorage, skyDummyMemory, 0) != VK_SUCCESS)
        throw std::runtime_error("LightingPass: sky dummy buffer bind failed");

    // B18：探头参数 UBO（set 1 binding 6，16 字节）。常驻映射，每帧 memcpy 一次。
    {
        VkBufferCreateInfo probeInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        probeInfo.size = sizeof(glm::vec4);
        probeInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        probeInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(vulkanDevice.getDevice(), &probeInfo, nullptr, &skyProbeBuffer) != VK_SUCCESS)
            throw std::runtime_error("LightingPass: probe param buffer creation failed");
        VkMemoryRequirements probeRequirements{};
        vkGetBufferMemoryRequirements(vulkanDevice.getDevice(), skyProbeBuffer, &probeRequirements);
        VkMemoryAllocateInfo probeAllocate{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        probeAllocate.allocationSize = probeRequirements.size;
        probeAllocate.memoryTypeIndex = vulkanDevice.findMemoryType(probeRequirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(vulkanDevice.getDevice(), &probeAllocate, nullptr, &skyProbeMemory) != VK_SUCCESS)
            throw std::runtime_error("LightingPass: probe param memory allocation failed");
        if (vkBindBufferMemory(vulkanDevice.getDevice(), skyProbeBuffer, skyProbeMemory, 0) != VK_SUCCESS)
            throw std::runtime_error("LightingPass: probe param buffer bind failed");
        if (vkMapMemory(vulkanDevice.getDevice(), skyProbeMemory, 0, sizeof(glm::vec4), 0, &skyProbeMapped) != VK_SUCCESS)
            throw std::runtime_error("LightingPass: probe param map failed");
        std::memset(skyProbeMapped, 0, sizeof(glm::vec4));
    }

    // A15：大气 LUT。整块（header 4 个 float + 两张表）host visible，init 时 memcpy 一次，
    // 之后每帧只改 header 的前三个 float（开关 / 多重散射强度 / 太阳强度缩放）。
    {
        VkBufferCreateInfo atmoInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        atmoInfo.size = tiny::atmosphere::kLutBytes;
        atmoInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        atmoInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(vulkanDevice.getDevice(), &atmoInfo, nullptr, &atmosphereBuffer) != VK_SUCCESS)
            throw std::runtime_error("LightingPass: atmosphere buffer failed!");
        VkMemoryRequirements atmoReq{};
        vkGetBufferMemoryRequirements(vulkanDevice.getDevice(), atmosphereBuffer, &atmoReq);
        VkMemoryAllocateInfo atmoAlloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        atmoAlloc.allocationSize = atmoReq.size;
        atmoAlloc.memoryTypeIndex = vulkanDevice.findMemoryType(atmoReq.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(vulkanDevice.getDevice(), &atmoAlloc, nullptr, &atmosphereMemory) != VK_SUCCESS)
            throw std::runtime_error("LightingPass: atmosphere memory failed!");
        vkBindBufferMemory(vulkanDevice.getDevice(), atmosphereBuffer, atmosphereMemory, 0);
        vkMapMemory(vulkanDevice.getDevice(), atmosphereMemory, 0, tiny::atmosphere::kLutBytes, 0, &atmosphereMapped);
        const std::vector<float> lut = tiny::atmosphere::BuildLutFloats();
        std::memcpy(atmosphereMapped, lut.data(), tiny::atmosphere::kLutBytes);
        VkMappedMemoryRange lutRange{ VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE };
        lutRange.memory = atmosphereMemory;
        lutRange.offset = 0;
        lutRange.size = tiny::atmosphere::kLutBytes;
        vkFlushMappedMemoryRanges(vulkanDevice.getDevice(), 1, &lutRange);
    }

    {
        // B18：探头立方体用独立采样器 —— 采样 cube 时 U/V/W 必须都是 CLAMP_TO_EDGE，
        // 2D 采样器直接拿来采 cube 是验证层错误。
        VkSamplerCreateInfo info{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        info.magFilter = VK_FILTER_LINEAR;
        info.minFilter = VK_FILTER_LINEAR;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        info.maxLod = 8.0f;
        if (vkCreateSampler(vulkanDevice.getDevice(), &info, nullptr, &probeCubeFallbackSampler) != VK_SUCCESS)
            throw std::runtime_error("LightingPass: probe cube sampler failed!");
    }

    lightingSystem = std::make_unique<LightingSystem>(vulkanDevice, globalSetLayout, skySetLayout);
}

void LightingPass::resize(VkExtent2D extent)
{
    const uint32_t imageCount = vulkanSwapchain.imageCount();
    resources.swapchainImages.resize(imageCount);
    for (uint32_t i = 0; i < imageCount; ++i)
    {
        RenderGraph::TextureDesc desc;
        desc.name = "Swapchain[" + std::to_string(i) + "]";
        desc.format = vulkanSwapchain.getSwapChainImageFormat();
        desc.extent = vulkanSwapchain.getSwapChainExtent();
        desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

        if (!resources.swapchainImages[i].valid())
        {
            resources.swapchainImages[i] = renderGraph.importTexture(
                desc, vulkanSwapchain.getImage(i), vulkanSwapchain.getImageView(i),
                VK_IMAGE_LAYOUT_UNDEFINED);
        }
        else
        {
            renderGraph.updateImportedTexture(resources.swapchainImages[i], desc,
                vulkanSwapchain.getImage(i), vulkanSwapchain.getImageView(i),
                VK_IMAGE_LAYOUT_UNDEFINED);
        }
    }

    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
        renderGraph.resizeOwnedTexture(resources.hdrScene[frame], extent);
}

void LightingPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    VkClearValue clear{};
    clear.color = { { 0.01f, 0.01f, 0.01f, 1.0f } };

    const uint32_t frame = frameInfo.frameInFlightIndex;
    auto& pass = graph.addGraphicsPass("Lighting");

    // 声明所有采样输入 —— 渲染图靠这些声明推导布局转换和屏障，
    // 之前这些依赖是「隐式」的，全靠手工维护，非常容易漏。
    pass.read(resources.gbPosition[frame]);
    pass.read(resources.gbNormal[frame]);
    pass.read(resources.gbAlbedo[frame]);
    pass.read(resources.gbPbr[frame]);
    pass.read(resources.ssao[frame], VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    // A21：SSGI 图由 SsgiPass 在 SSAO 之后写入。采样器缺席（还没接进来）时不声明读，
    // 否则渲染图会报「读了没人写」—— 和云影那条一样的处理。
    const bool ssgiOn = indirectSampler != VK_NULL_HANDLE;
    if (ssgiOn)
        pass.read(resources.ssgi[frame], VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    pass.read(resources.environment);
    pass.read(resources.irradiance);
    pass.read(resources.prefiltered);
    pass.read(resources.brdfLut);

    // A27：只有云影真的会画出来时才声明读，否则渲染图会报「读了没人写」。
    const bool cloudShadowOn = CloudPass::ShadowActive(frameInfo.settings);
    if (cloudShadowOn)
        pass.read(resources.cloudShadow[frame], VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    // A15：每帧刷大气 LUT 的 header（LUT 本体只在 init 写一次）。
    // x = 开关（0 = 天空仍按环境贴图出图）；y = 多重散射强度；z = 太阳强度缩放。
    if (atmosphereMapped != nullptr)
    {
        auto* header = static_cast<float*>(atmosphereMapped);
        // x
        const EngineSettings& lightingSettings = frameInfo.settings;
        header[0] = tiny::cvar::Registry::instance().getFloatOr("r.atmosphere.enabled", lightingSettings.atmosphereEnabled ? 1.0 : 0.0) > 0.5f ? 1.0f : 0.0f;
        header[1] = static_cast<float>(tiny::cvar::Registry::instance().getFloatOr("r.atmosphere.multiscatter", lightingSettings.atmosphereMultiscatter));
        header[2] = static_cast<float>(tiny::cvar::Registry::instance().getFloatOr("r.atmosphere.sunScale", lightingSettings.atmosphereSunScale));
        // 决策 232：w = cos(太阳角半径)。lighting.frag 的日盘（UE GetLightDiskLuminance）拿它做
        // 「这个像素落在盘里吗」的判据。太阳没开时写 1.0：cos 域里 viewDotLight 永远 <= 1，
        // 日盘自然一个像素都不出，不用再加第二条开关分支。大气关（header[0] = 0）时**仍写**
        // cos(半顶角)：天空散射不跑，但日盘要在黑背景上照样出（lighting.frag 里透过率取 1）。
        const float sunHalfApex = glm::radians(std::max(frameInfo.settings.sunAngularRadius, 0.02f));
        header[3] = frameInfo.settings.sunEnabled ? std::cos(sunHalfApex) : 1.0f;
        // 这块内存不保证落在 HOST_COHERENT 堆，必须显式 flush，否则 GPU 读到的是全 0
        // （对 coherent 内存是空操作，可以无条件调用）—— 和 ApplicationRender 里 UBO 那条同理。
        VkMappedMemoryRange flushRange{ VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE };
        flushRange.memory = atmosphereMemory;
        flushRange.offset = 0;
        flushRange.size = 64;   // 必须是 nonCoherentAtomSize(0x40) 的整数倍
        vkFlushMappedMemoryRanges(vulkanDevice.getDevice(), 1, &flushRange);
    }

    // D-2：写 HDR 中间目标。这一句就是"把后效链接进去"的全部代价 ——
    // 交换链不再出现在这里，谁最终写交换链由 PresentPass 决定。
    pass.writeColor(resources.hdrScene[frame], VK_ATTACHMENT_LOAD_OP_CLEAR, clear);

    pass.execute([this, &frameInfo, frame, cloudShadowOn, ssgiOn](VkCommandBuffer cmd)
    {
        VkDescriptorSet globalSet = frameInfo.descriptorManager->getGlobalSet(frame);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
            lightingSystem->getPipelineLayout(), 0, 1, &globalSet, 0, nullptr);

        // P7-2（决策 162）：可见度体积每帧重写描述符 —— 缓冲区句柄可能因扩展重建而变；
        // 体积缺席时推 enable=0，lighting.frag 走一次分支后与旧行为一致。
        const bool skyValid = resources.skyVisibilityBuffer != VK_NULL_HANDLE &&
                              resources.skyVisibilityResolution >= 2 &&
                              skySets[frame] != VK_NULL_HANDLE;
        const VkDescriptorSet skySet = skySets[frame];
        if (skySet != VK_NULL_HANDLE)
        {
            // set 1 一次写两个 binding：0 是体积可见度（可能没有），1 是云影图（可能不画）。
            // 两个都必须写 —— 描述符集里任何被着色器静态使用的 binding 没写过，
            // 在开启验证层时会在 draw 上报「descriptor not updated」。
            const VkBuffer skyBuffer = resources.skyVisibilityBuffer != VK_NULL_HANDLE
                ? resources.skyVisibilityBuffer : skyDummyStorage;
            VkDescriptorBufferInfo skyInfo{ skyBuffer, 0, VK_WHOLE_SIZE };
            // 云影不画时，这个 binding 指向一张「永远在 SHADER_READ_ONLY」的图（brdf LUT），
            // 而不是云影图本身 —— 云影图这一帧没被任何 Pass 声明过，渲染图不会给它做
            // 布局转换，直接采样会报 InvalidImageLayout。strength=0 时着色器不会真读它。
            VkDescriptorImageInfo cloudShadowInfo{ cloudShadowSampler,
                cloudShadowOn ? renderGraph.getView(resources.cloudShadow[frame])
                              : renderGraph.getView(resources.brdfLut),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };

        // A7：把本帧的贴花拷进 UBO。盒投影在照明着色器里做，因为那条管线
        // 读 inPosition 是可靠的（单独开一条 Pass 去读 G-Buffer 位置在本引擎上拿不到数据）。
        struct DecalGpuData { glm::mat4 inverseWorld; glm::vec4 color; glm::vec4 params; };
        int decalCount = 0;
        if (decalMapped != nullptr)
        {
            auto* header = static_cast<glm::vec4*>(decalMapped);
            auto* dst = reinterpret_cast<DecalGpuData*>(header + 1);
            if (tiny::cvar::Registry::instance().getBool("r.decal.enabled"))
            {
                const float opacityScale =
                    static_cast<float>(tiny::cvar::Registry::instance().getFloat("r.decal.opacityScale"));
                auto decalView = frameInfo.registry.view<scene::DecalComponent, WorldTransformComponent>();
                for (auto [entity, decal, worldTransform] : decalView.each())
                {
                    (void)entity;
                    if (!decal.enabled || decalCount >= static_cast<int>(kMaxDecals))
                        continue;
                    const glm::mat4 world = worldTransform.matrix * decal.localMatrix();
                    dst[decalCount].inverseWorld = glm::inverse(world);
                    dst[decalCount].color = decal.color;
                    dst[decalCount].params = glm::vec4(decal.opacity * opacityScale, decal.softness, 0.0f, 0.0f);
                    ++decalCount;
                }
            }
            header->x = static_cast<float>(decalCount);
            header->y = 0.0f;
            header->z = 0.0f;
            header->w = 0.0f;
        }

            VkWriteDescriptorSet writes[7]{};
            writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet = skySet;
            writes[0].dstBinding = 0;
            writes[0].descriptorCount = 1;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[0].pBufferInfo = &skyInfo;
            writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[1].dstSet = skySet;
            writes[1].dstBinding = 1;
            writes[1].descriptorCount = 1;
            writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[1].pImageInfo = &cloudShadowInfo;
            // A21：SSGI 图。没接进来时退回 brdf LUT（永远在 SHADER_READ_ONLY），
            // 强度推 0，着色器不会真读它。
            VkDescriptorImageInfo ssgiInfo{ indirectSampler != VK_NULL_HANDLE ? indirectSampler : cloudShadowSampler,
                ssgiOn ? renderGraph.getView(resources.ssgi[frame])
                       : renderGraph.getView(resources.brdfLut),
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[2].dstSet = skySet;
            writes[2].dstBinding = 2;
            writes[2].descriptorCount = 1;
            writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[2].pImageInfo = &ssgiInfo;
            VkDescriptorBufferInfo decalInfo{ decalBuffer, 0, VK_WHOLE_SIZE };
            writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[3].dstSet = skySet;
            writes[3].dstBinding = 3;
            writes[3].descriptorCount = 1;
            writes[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[3].pBufferInfo = &decalInfo;
            VkDescriptorBufferInfo atmoBufferInfo{ atmosphereBuffer, 0, VK_WHOLE_SIZE };
            writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[4].dstSet = skySet;
            writes[4].dstBinding = 4;
            writes[4].descriptorCount = 1;
            writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[4].pBufferInfo = &atmoBufferInfo;
            // B18：探头立方体。view 为空时退回 irradiance 那张立方体（永远有效）。
            VkDescriptorImageInfo probeInfo{};
            probeInfo.sampler = probeCubeSampler != VK_NULL_HANDLE
                ? probeCubeSampler : probeCubeFallbackSampler;
            probeInfo.imageView = probeCubeView != VK_NULL_HANDLE
                ? probeCubeView : renderGraph.getView(resources.irradiance);
            probeInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[5].dstSet = skySet;
            writes[5].dstBinding = 5;
            writes[5].descriptorCount = 1;
            writes[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[5].pImageInfo = &probeInfo;
            VkDescriptorBufferInfo probeParamInfo{ skyProbeBuffer, 0, sizeof(glm::vec4) };
            writes[6].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[6].dstSet = skySet;
            writes[6].dstBinding = 6;
            writes[6].descriptorCount = 1;
            writes[6].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[6].pBufferInfo = &probeParamInfo;
            vkUpdateDescriptorSets(vulkanDevice.getDevice(), 7, writes, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                lightingSystem->getPipelineLayout(), 1, 1, &skySet, 0, nullptr);
        }

        struct SkyOcclusionPush
        {
            glm::vec4 originAndVoxelSize{ 0.0f };
            glm::vec4 params{ 0.0f, 0.0f, 1.0f, 0.0f };
            glm::vec4 cloudShadowMap{ 0.0f, 0.0f, 1.0f, 0.0f };
            glm::vec4 cloudShadowLayer{ 0.0f };
            glm::vec4 weather{ 0.0f };   // A20：x=积水 y=闪电 z=类型 w=强度
            glm::vec4 ssgiParams{ 0.0f }; // A21：x=SSGI 强度

            glm::vec4 nprParams{ 0.0f };  // A23：x=模式 y=色阶 z=描边 w=1/宽
        } skyPush;
        if (skyProbeMapped != nullptr)
        {
            std::memcpy(skyProbeMapped, &probeParams, sizeof(glm::vec4));
        }

        skyPush.originAndVoxelSize = resources.skyVisibilityOriginAndVoxelSize;
        skyPush.params = glm::vec4(static_cast<float>(resources.skyVisibilityResolution),
                                   (skyValid && resources.skyVisibilityEnabled) ? 1.0f : 0.0f,
                                   resources.skyVisibilityStrength, 0.0f);

        // A27：云影参数。center 必须和 CloudShadowPass 里那份「吸到整数纹素」的算法一致，
        // 否则影子整体会平移半格（相机一动就看得出来）。
        if (cloudShadowOn)
        {
            // 与 CloudShadowPass 共用同一份映射（CloudPass::ShadowMappingOf），
            // 不要再在这里重算 center —— A27 第一版就是重算时漏了纹素吸附。
            const CloudPass::ShadowMapping mapping =
                CloudPass::ShadowMappingOf(frameInfo.settings, frameInfo.viewMatrix);
            skyPush.cloudShadowMap = glm::vec4(mapping.center.x, mapping.center.y,
                                               mapping.worldSize, mapping.strength);
            skyPush.cloudShadowLayer.x = mapping.layerY;
        }
        // A27 调试：把覆盖度图原样输出，用来判断「没效果」是采样为空还是投影错。
        skyPush.cloudShadowLayer.y = tiny::cvar::Registry::instance().getBool("r.cloud.shadow.debug") ? 1.0f : 0.0f;

        // A20 天气：积水程度与闪电脉冲都由 Application 每帧算好放进 settings，
        // 这里只负责搬进 push 常量（光照着色器读它压粗糙度 / 加补光）。
        if (frameInfo.settings.weatherEnabled)
        {
            skyPush.weather = glm::vec4(frameInfo.settings.weatherWetness,
                                       frameInfo.settings.weatherFlash,
                                       static_cast<float>(frameInfo.settings.weatherType),
                                       frameInfo.settings.weatherIntensity);
        }
        // A23：NPR 模式/色阶/描边。默认全 0 = 纯 PBR，着色器里那两条分支都不进。
        // A23 / 场景组件 scene.npr：显式 --set 过的 CVar 优先，否则跟组件。
        skyPush.nprParams = glm::vec4(
            static_cast<float>(tiny::cvar::Registry::instance().getFloatOr("r.npr.mode", frameInfo.settings.nprMode)),
            static_cast<float>(tiny::cvar::Registry::instance().getFloatOr("r.npr.bands", frameInfo.settings.nprBands)),
            static_cast<float>(tiny::cvar::Registry::instance().getFloatOr("r.npr.outline", frameInfo.settings.nprOutline)),
            vulkanSwapchain.getSwapChainExtent().width > 0
                ? 1.0f / static_cast<float>(vulkanSwapchain.getSwapChainExtent().width)
                : 0.0f);
        // A21 / 场景组件 scene.ssgi：显式 --set 过的 CVar 优先；组件关掉时强度按 0 推。
        skyPush.ssgiParams.x = ssgiOn
            ? static_cast<float>(tiny::cvar::Registry::instance().getFloatOr(
                  "r.ssgi.strength", frameInfo.settings.ssgiEnabled ? frameInfo.settings.ssgiStrength : 0.0))
            : 0.0f;
        vkCmdPushConstants(cmd, lightingSystem->getPipelineLayout(), VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(skyPush), &skyPush);

        lightingSystem->render(cmd, frameInfo);
    });
}
