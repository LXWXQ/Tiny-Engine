#include "SunFlarePass.h"
#include "AssetPaths.h"
#include "Core/CVar.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

static_assert(sizeof(SunFlarePass::PushConstants) == 32,
              "SunFlarePass::PushConstants 必须与 sunflare.frag 的 push_constant 等大");

// UE 默认值（Engine/Private/Scene.cpp:537-540）：LensFlareBokehSize = 3.0，单位是画面宽度的百分比，
// 换算到像素就是 KernelSize = 3% * width（UE AddLensFlaresPass:  KernelSize = BokehSizePercent * 0.01 * ViewSize.X）。
// LensFlareThreshold 在 UE 里是曝光后空间的 8.0；本引擎的阈值直接复用场景的 bloomThreshold ——
// 两边是同一句「什么算亮源」（都是曝光前的 HDR 口径），换成 8.0 会让光晕永远出不来（本引擎日盘封顶 9.6）。
namespace
{
constexpr float kLensFlareBokehPercent = 3.0f;
}

SunFlarePass::SunFlarePass(Device& device, RenderGraph& graph, RenderResources& resources,
                           VkDescriptorSetLayout globalSetLayout, DescriptorManager* descriptorManager)
    : device(device), renderGraph(graph), resources(resources),
      globalSetLayout(globalSetLayout), descriptorManager(descriptorManager)
{
}

SunFlarePass::~SunFlarePass()
{
    if (pipelineLayout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
    if (setLayout != VK_NULL_HANDLE)      vkDestroyDescriptorSetLayout(device.getDevice(), setLayout, nullptr);
    if (sourceSampler != VK_NULL_HANDLE)  vkDestroySampler(device.getDevice(), sourceSampler, nullptr);
    if (depthSampler != VK_NULL_HANDLE)   vkDestroySampler(device.getDevice(), depthSampler, nullptr);
}

void SunFlarePass::init()
{
    createDescriptorLayout();
    createSampler();
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        sets[frame] = descriptorManager->allocateSet(setLayout);
        updateDescriptor(frame);
    }
    createPipeline();
    std::cout << "[Sun] initialized | lensFlare=UE AddLensFlaresPass bokehPercent="
              << kLensFlareBokehPercent << std::endl;
}

void SunFlarePass::createDescriptorLayout()
{
    // 唯一的输入是 resources.hdrScene（亮源）。不再读深度和云影图：
    // 云、雾、水面都已经合成进 hdrScene，日盘被挡这件事由那张图自己回答。
    // binding 0 = hdrScene（亮源）；binding 1 = G-Buffer 深度（天空遮挡判据：只有天空像素才接受散景）
    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    info.bindingCount = 2;
    info.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device.getDevice(), &info, nullptr, &setLayout) != VK_SUCCESS)
        throw std::runtime_error("SunFlarePass: 描述符集布局创建失败");
}

void SunFlarePass::createSampler()
{
    // 散景斑要对源像素做亚像素偏移（黄金角螺旋），最近邻会让 48 个 tap 落到同一texel 上出现台阶。
    VkSamplerCreateInfo info{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    info.magFilter = VK_FILTER_LINEAR;
    info.minFilter = VK_FILTER_LINEAR;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxAnisotropy = 1.0f;
    if (vkCreateSampler(device.getDevice(), &info, nullptr, &sourceSampler) != VK_SUCCESS)
        throw std::runtime_error("SunFlarePass: 亮源采样器创建失败");

    // 深度只需判「是不是天空」：最近点采样 + clamp，不需要过滤
    VkSamplerCreateInfo depthInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    depthInfo.magFilter = VK_FILTER_NEAREST;
    depthInfo.minFilter = VK_FILTER_NEAREST;
    depthInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    depthInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    depthInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    depthInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    depthInfo.maxAnisotropy = 1.0f;
    if (vkCreateSampler(device.getDevice(), &depthInfo, nullptr, &depthSampler) != VK_SUCCESS)
        throw std::runtime_error("SunFlarePass: 深度采样器创建失败");
}

void SunFlarePass::updateDescriptor(uint32_t frame)
{
    VkDescriptorImageInfo sourceInfo{ sourceSampler, renderGraph.getView(resources.hdrScene[frame]),
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo depthInfo{ depthSampler, renderGraph.getView(resources.gbDepth[frame]),
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };

    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = sets[frame];
    writes[0].dstBinding = 0;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].descriptorCount = 1;
    writes[0].pImageInfo = &sourceInfo;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = sets[frame];
    writes[1].dstBinding = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].descriptorCount = 1;
    writes[1].pImageInfo = &depthInfo;
    vkUpdateDescriptorSets(device.getDevice(), 2, writes, 0, nullptr);
}
void SunFlarePass::createPipeline()
{
    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    range.offset = 0;
    range.size = sizeof(PushConstants);

    VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    const VkDescriptorSetLayout layouts[2] = { globalSetLayout, setLayout };
    layoutInfo.setLayoutCount = 2;
    layoutInfo.pSetLayouts = layouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device.getDevice(), &layoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("SunFlarePass: 管线布局创建失败");

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    config.pipelineLayout = pipelineLayout;
    config.colorAttachmentFormats = { kHdrSceneFormat };
    config.bindingDescriptions.clear();
    config.attributeDescriptions.clear();
    config.depthStencilInfo.depthTestEnable = VK_FALSE;
    config.depthStencilInfo.depthWriteEnable = VK_FALSE;

    // 纯加色：把镜头光晕叠到已经完成 TAA 的 HDR 上。alpha 用 ZERO/ONE 保持不变 ——
    // taaOutput 的 alpha 存世界半径，后面的 Bloom 不读它。
    VkPipelineColorBlendAttachmentState& blend = config.colorBlendAttachments[0];
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    pipeline = std::make_unique<Pipeline>(device,
        TINY_SHADER_DIR "fullscreen.vert.spv",
        TINY_SHADER_DIR "sunflare.frag.spv", config);
}

void SunFlarePass::resize(VkExtent2D /*extent*/)
{
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
        updateDescriptor(frame);
}
void SunFlarePass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    // G1：同 fog，给 "sun" 一条纯渲染期开关（场景里的 scene.sun 组件决定太阳参数）。
    if (tiny::cvar::Registry::instance().getFloat("r.sun.flare") <= 0.5f)
        return;

    const EngineSettings& s = frameInfo.settings;
    const uint32_t frame = frameInfo.frameInFlightIndex;

    if (!s.sunEnabled)
    {
        active = false;
        if (!loggedDisabled)
        {
            loggedDisabled = true;
            std::cout << "[Sun] disabled | settings.sunEnabled=0" << std::endl;
        }
        return;
    }

    active = true;

    const VkExtent2D extent = graph.getExtent(resources.hdrScene[frame]);
    const float kernelSize = std::max(kLensFlareBokehPercent * 0.01f * static_cast<float>(extent.width), 1.0f);

    auto& pass = graph.addGraphicsPass("SunFlare");
    // 亮源 = hdrScene（LightingPass 之后、TAA 之前那张 HDR 场景图，本 pass 注册在 TAA 之后）。
    pass.read(resources.hdrScene[frame], VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
              VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    // G-Buffer 深度（天空判据）：读法与 GodRayPass 相同，只用来把非天空像素上的散景乘 0
    pass.read(resources.gbDepth[frame]);
    updateDescriptor(frame);
    pass.writeColor(resources.taaOutput[frame], VK_ATTACHMENT_LOAD_OP_LOAD);

    PushConstants push{};
    // LensFlareTint 默认白（UE Scene.cpp:539）；这里跟场景太阳色走，光晕和日盘不脱节。
    push.flareColor = glm::vec4(glm::vec3(s.sunColor), s.sunFlareIntensity);
    push.params = glm::vec4(kernelSize, s.bloomThreshold, 0.0f, 0.0f);

    const VkDescriptorSet globalSet = descriptorManager->getGlobalSet(frame);
    const VkDescriptorSet localSet = sets[frame];
    if (!loggedFirstDraw)
    {
        loggedFirstDraw = true;
        std::cout << "[Sun] first draw | lensFlare=1 bokehPercent=" << kLensFlareBokehPercent
                  << " kernelSize=" << kernelSize
                  << " threshold=" << s.bloomThreshold
                  << " flare=" << s.sunFlareIntensity
                  << " angular=" << s.sunAngularRadius << " depthMask=1\n";
    }

    pass.execute([this, push, globalSet, localSet](VkCommandBuffer cmd)
    {
        pipeline->bind(cmd);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
            0, 1, &globalSet, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
            1, 1, &localSet, 0, nullptr);
        vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    });
}
