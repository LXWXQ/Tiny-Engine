#include "SunFlarePass.h"
#include "AssetPaths.h"
#include "Render/CloudPass.h"
#include "Core/CVar.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

static_assert(sizeof(SunFlarePass::PushConstants) == 160,
              "SunFlarePass::PushConstants 必须与 sunflare.frag 的 push_constant 等大");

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
    if (depthSampler != VK_NULL_HANDLE)   vkDestroySampler(device.getDevice(), depthSampler, nullptr);
    if (cloudShadowSampler != VK_NULL_HANDLE) vkDestroySampler(device.getDevice(), cloudShadowSampler, nullptr);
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
    std::cout << "[Sun] initialized | ghostLimit=8" << std::endl;
}

void SunFlarePass::createDescriptorLayout()
{
    // binding 0 = G-Buffer 深度（山/建筑挡太阳），binding 1 = 云影图（TD-35 云挡太阳）。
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
    // 深度只做“这一点是不是天空”的判定，用最近邻 + clamp 就够；
    // 线性过滤会把山脊和天空平均出一个假的 0.5，反而让日盘边缘抖。
    VkSamplerCreateInfo info{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    info.magFilter = VK_FILTER_NEAREST;
    info.minFilter = VK_FILTER_NEAREST;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxAnisotropy = 1.0f;
    if (vkCreateSampler(device.getDevice(), &info, nullptr, &depthSampler) != VK_SUCCESS)
        throw std::runtime_error("SunFlarePass: 深度采样器创建失败");

    // 云影图相反：连续覆盖率必须线性过滤，最近邻会让云边在日盘上留下硬台阶。
    info.magFilter = VK_FILTER_LINEAR;
    info.minFilter = VK_FILTER_LINEAR;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    if (vkCreateSampler(device.getDevice(), &info, nullptr, &cloudShadowSampler) != VK_SUCCESS)
        throw std::runtime_error("SunFlarePass: 云影采样器创建失败");
}

void SunFlarePass::updateDescriptor(uint32_t frame)
{
    VkDescriptorImageInfo depthInfo{ depthSampler, renderGraph.getView(resources.gbDepth[frame]),
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo cloudInfo{ cloudShadowSampler,
                                     cloudShadowFallbackView != VK_NULL_HANDLE
                                         ? cloudShadowFallbackView
                                         : renderGraph.getView(resources.cloudShadow[frame]),
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };

    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = sets[frame];
    writes[0].dstBinding = 0;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].descriptorCount = 1;
    writes[0].pImageInfo = &depthInfo;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = sets[frame];
    writes[1].dstBinding = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].descriptorCount = 1;
    writes[1].pImageInfo = &cloudInfo;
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

    // 纯加色：把太阳能量叠到已经完成 TAA 的 HDR 上。alpha 用 ZERO/ONE
    // 保持不变 —— taaOutput 的 alpha 存世界半径，后面的 Bloom 不读它，
    // 但保留原语义，避免以后有人把光晕插到 TAA 之前时踩坑。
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
    // G1：同 fog，给 "sun" 一条纯渲染期开关（组件 scene.sun 决定太阳参数）。
    if (tiny::cvar::Registry::instance().getFloat("r.sun.flare") <= 0.5)
        return;

    const EngineSettings& s = frameInfo.settings;
    const uint32_t frame = frameInfo.frameInFlightIndex;

    if (!s.sunEnabled)
    {
        active = false;
        if (!loggedDisabled && !s.sunEnabled)
        {
            loggedDisabled = true;
            std::cout << "[Sun] disabled | settings.sunEnabled=0" << std::endl;
        }
        return;
    }

    active = true;

    glm::vec3 lightDirection = glm::vec3(s.directionalLightDir);
    if (glm::length(lightDirection) < 1e-4f)
        lightDirection = glm::vec3(0.0f, -1.0f, 0.0f);
    lightDirection = glm::normalize(lightDirection);
    const glm::vec3 toSun = -lightDirection;

    const glm::vec3 camera = frameInfo.cameraTransform != nullptr
        ? frameInfo.cameraTransform->getTranslation()
        : glm::vec3(0.0f);
    const glm::mat4 viewProjection = frameInfo.projectionMatrix * frameInfo.viewMatrix;
    const glm::vec4 sunClip = viewProjection * glm::vec4(camera + toSun * 10000.0f, 1.0f);

    float sunU = 0.5f;
    float sunV = 0.5f;
    float inFront = 0.0f;
    if (std::abs(sunClip.w) > 1e-5f && sunClip.w > 0.0f)
    {
        const glm::vec2 ndc = glm::vec2(sunClip.x, sunClip.y) / sunClip.w;
        sunU = ndc.x * 0.5f + 0.5f;
        sunV = ndc.y * 0.5f + 0.5f;
        inFront = 1.0f;
    }

    const float aspect = std::abs(frameInfo.projectionMatrix[0][0]) > 1e-6f
        ? std::abs(frameInfo.projectionMatrix[1][1] / frameInfo.projectionMatrix[0][0])
        : 1.7777778f;

    auto& pass = graph.addGraphicsPass("SunFlare");
    pass.read(resources.gbDepth[frame]);
    // TD-35：云影真的会画时才声明读（与 Lighting/GodRay 同一条规矩）。
    const CloudPass::ShadowMapping cloudMapping =
        CloudPass::ShadowMappingOf(s, frameInfo.viewMatrix);
    // TD-35: r.cloud.shadow.occlusion only gates whether god rays / sun disk consume
    // the cloud shadow map. It must not zero the map strength, or terrain cloud shadows
    // (A27) would die with it.
    const bool occlusionOn = tiny::cvar::Registry::instance().getBool("r.cloud.shadow.occlusion");
    const bool cloudOcclusion = occlusionOn && cloudMapping.strength > 1.0e-4f && CloudPass::ShadowActive(s);
    // TD-35：不画云影时 binding 1 改绑 gbDepth（本 Pass 本来就读它，布局一定是对的）。
    cloudShadowFallbackView = cloudOcclusion ? VK_NULL_HANDLE : renderGraph.getView(resources.gbDepth[frame]);
    // 同 GodRayPass：按本帧结果重写一次描述符（prepareFrame 那次写的是云影图）。
    updateDescriptor(frame);
    if (cloudOcclusion)
        pass.read(resources.cloudShadow[frame], VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    pass.writeColor(resources.taaOutput[frame], VK_ATTACHMENT_LOAD_OP_LOAD);

    PushConstants push{};
    push.inverseProjectionView = glm::inverse(viewProjection);
    push.sunDirectionRadius = glm::vec4(toSun, glm::radians(std::max(s.sunAngularRadius, 0.05f)));
    push.params0 = glm::vec4(s.sunIntensity, s.sunGlow, s.sunFlareIntensity,
                             s.sunOcclusion ? 1.0f : 0.0f);
    push.params1 = glm::vec4(float(s.sunFlareGhosts), aspect, sunU, sunV);
    push.color = glm::vec4(glm::vec3(s.sunColor), inFront);
    push.cloudShadowMap = glm::vec4(cloudMapping.center.x, cloudMapping.center.y, cloudMapping.worldSize,
                                    cloudOcclusion ? cloudMapping.strength : 0.0f);
    push.cloudShadowLayer = glm::vec4(cloudMapping.layerY, 0.0f, 0.0f, 0.0f);

    const VkDescriptorSet globalSet = descriptorManager->getGlobalSet(frame);
    const VkDescriptorSet localSet = sets[frame];
    if (!loggedFirstDraw)
    {
        loggedFirstDraw = true;
        std::cout << "[Sun] first draw | intensity=" << s.sunIntensity
                  << " angular=" << s.sunAngularRadius
                  << " flare=" << s.sunFlareIntensity
                  << " ghosts=" << s.sunFlareGhosts
                  << " inFront=" << inFront << "\n";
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
