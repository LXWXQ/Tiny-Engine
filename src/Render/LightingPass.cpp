#include "LightingPass.h"
#include "Core/DescriptorManager.h"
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
    VkDescriptorSetLayoutBinding skyBinding{};
    skyBinding.binding = 0;
    skyBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    skyBinding.descriptorCount = 1;
    skyBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo skyLayoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    skyLayoutInfo.bindingCount = 1;
    skyLayoutInfo.pBindings = &skyBinding;
    if (vkCreateDescriptorSetLayout(vulkanDevice.getDevice(), &skyLayoutInfo, nullptr, &skySetLayout) != VK_SUCCESS)
        throw std::runtime_error("LightingPass: sky visibility set layout failed!");

    VkDescriptorPoolSize skyPoolSize{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kFramesInFlight };
    VkDescriptorPoolCreateInfo skyPoolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    skyPoolInfo.maxSets = kFramesInFlight;
    skyPoolInfo.poolSizeCount = 1;
    skyPoolInfo.pPoolSizes = &skyPoolSize;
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
    pass.read(resources.environment);
    pass.read(resources.irradiance);
    pass.read(resources.prefiltered);
    pass.read(resources.brdfLut);

    // D-2：写 HDR 中间目标。这一句就是"把后效链接进去"的全部代价 ——
    // 交换链不再出现在这里，谁最终写交换链由 PresentPass 决定。
    pass.writeColor(resources.hdrScene[frame], VK_ATTACHMENT_LOAD_OP_CLEAR, clear);

    pass.execute([this, &frameInfo, frame](VkCommandBuffer cmd)
    {
        VkDescriptorSet globalSet = frameInfo.descriptorManager->getGlobalSet(frame);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
            lightingSystem->getPipelineLayout(), 0, 1, &globalSet, 0, nullptr);

        // P7-2（决策 162）：可见度体积每帧重写描述符 —— 缓冲区句柄可能因扩展重建而变；
        // 体积缺席时推 enable=0，lighting.frag 走一次分支后与旧行为一致。
        const bool skyValid = resources.skyVisibilityBuffer != VK_NULL_HANDLE &&
                              resources.skyVisibilityResolution >= 2 &&
                              skySets[frame] != VK_NULL_HANDLE;
        if (skyValid)
        {
            VkDescriptorBufferInfo skyInfo{ resources.skyVisibilityBuffer, 0, VK_WHOLE_SIZE };
            VkWriteDescriptorSet skyWrite{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            skyWrite.dstSet = skySets[frame];
            skyWrite.dstBinding = 0;
            skyWrite.descriptorCount = 1;
            skyWrite.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            skyWrite.pBufferInfo = &skyInfo;
            vkUpdateDescriptorSets(vulkanDevice.getDevice(), 1, &skyWrite, 0, nullptr);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                lightingSystem->getPipelineLayout(), 1, 1, &skySets[frame], 0, nullptr);
        }

        struct SkyOcclusionPush
        {
            glm::vec4 originAndVoxelSize{ 0.0f };
            glm::vec4 params{ 0.0f, 0.0f, 1.0f, 0.0f };
        } skyPush;
        skyPush.originAndVoxelSize = resources.skyVisibilityOriginAndVoxelSize;
        skyPush.params = glm::vec4(static_cast<float>(resources.skyVisibilityResolution),
                                   (skyValid && resources.skyVisibilityEnabled) ? 1.0f : 0.0f,
                                   resources.skyVisibilityStrength, 0.0f);
        vkCmdPushConstants(cmd, lightingSystem->getPipelineLayout(), VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(skyPush), &skyPush);

        lightingSystem->render(cmd, frameInfo);
    });
}