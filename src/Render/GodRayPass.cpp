#include "Render/GodRayPass.h"

#include "AssetPaths.h"
#include "Render/CloudPass.h"
#include "Scene/SceneComponents.h"

#include "Core/CVar.h"

#include <iostream>
#include <stdexcept>


GodRayPass::GodRayPass(Device& device, RenderGraph& graph, RenderResources& resources,
                       VkDescriptorSetLayout globalSetLayout, DescriptorManager* descriptorManager)
    : device(device), renderGraph(graph), resources(resources),
      globalSetLayout(globalSetLayout), descriptorManager(descriptorManager)
{
}

GodRayPass::~GodRayPass()
{
    if (pipeline) pipeline.reset();
    if (pipelineLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
    if (setLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device.getDevice(), setLayout, nullptr);
    if (depthSampler != VK_NULL_HANDLE)
        vkDestroySampler(device.getDevice(), depthSampler, nullptr);
    if (cloudShadowSampler != VK_NULL_HANDLE)
        vkDestroySampler(device.getDevice(), cloudShadowSampler, nullptr);
}

void GodRayPass::init()
{
    createDescriptorLayout();
    createSampler();
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        sets[frame] = descriptorManager->allocateSet(setLayout);
        updateDescriptor(frame);
    }
    createPipeline();
    std::cout << "[GodRay] initialized | depth-driven shafts, up to 32 samples" << std::endl;
}

void GodRayPass::createDescriptorLayout()
{
    // binding 0 = G-Buffer 深度（判天空），binding 1 = 云影覆盖度图（TD-35 云遮挡）。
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
        throw std::runtime_error("GodRayPass: 描述符集布局创建失败");
}

void GodRayPass::createSampler()
{
    // 与 SunFlarePass 同理：只判「是不是天空」，最近邻避免山脊与天空被平均出假值。
    VkSamplerCreateInfo info{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    info.magFilter = VK_FILTER_NEAREST;
    info.minFilter = VK_FILTER_NEAREST;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxAnisotropy = 1.0f;
    if (vkCreateSampler(device.getDevice(), &info, nullptr, &depthSampler) != VK_SUCCESS)
        throw std::runtime_error("GodRayPass: 深度采样器创建失败");

    // 云影是连续的覆盖率，线性过滤 + clamp（图外按 1 = 无云处理，见 shader 里的边界判断）。
    info.magFilter = VK_FILTER_LINEAR;
    info.minFilter = VK_FILTER_LINEAR;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    if (vkCreateSampler(device.getDevice(), &info, nullptr, &cloudShadowSampler) != VK_SUCCESS)
        throw std::runtime_error("GodRayPass: 云影采样器创建失败");
}

void GodRayPass::updateDescriptor(uint32_t frame)
{
    // 两个 binding 都必须写：任何被着色器静态使用的 binding 没写过，
    // 开验证层时 draw 会报「descriptor not updated」（lighting 的 set1 踩过同样的坑）。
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

void GodRayPass::createPipeline()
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
        throw std::runtime_error("GodRayPass: 管线布局创建失败");

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    config.pipelineLayout = pipelineLayout;
    config.colorAttachmentFormats = { kHdrSceneFormat };
    config.bindingDescriptions.clear();
    config.attributeDescriptions.clear();
    config.depthStencilInfo.depthTestEnable = VK_FALSE;
    config.depthStencilInfo.depthWriteEnable = VK_FALSE;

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
        TINY_SHADER_DIR "godray.frag.spv", config);
}

void GodRayPass::resize(VkExtent2D /*extent*/)
{
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
        updateDescriptor(frame);
}

void GodRayPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    const EngineSettings& s = frameInfo.settings;
    const uint32_t frame = frameInfo.frameInFlightIndex;

    auto& cvars = tiny::cvar::Registry::instance();
    // 场景组件 scene.godrays 与 CVar：显式 --set / --no-xxx 过的 CVar 优先，否则跟组件（见 cvar::Registry::get*Or）。
    const bool cvarOn = !cvars.getBoolOr("r.render.noGodRays", !s.godRaysEnabled);
    const float intensity = float(cvars.getFloatOr("r.godray.intensity", s.godRaysIntensity));
    if (!cvarOn || intensity <= 0.0f)
    {
        active = false;
        if (!loggedDisabled)
        {
            loggedDisabled = true;
            std::cout << "[GodRay] disabled | cvar=" << (cvarOn ? 1 : 0)
                      << " intensity=" << intensity << std::endl;
        }
        return;
    }

    // 决策 177：场景文件 authored 时 syncSceneSettings 不跑（决策 170 的 else 分支），
    // settings.directionalLightDir 会停在 engine.json 默认值 —— 所以这里优先读组件。
    glm::vec3 lightDirection = glm::vec3(s.directionalLightDir);
    {
        const auto view = frameInfo.registry.view<const scene::SceneEnvironmentComponent>();
        for (const entt::entity entity : view)
        {
            const auto& environment = view.get<const scene::SceneEnvironmentComponent>(entity);
            if (environment.enabled && glm::length(environment.lightDirection) > 1e-4f)
            {
                lightDirection = environment.lightDirection;
                break;
            }
        }
    }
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

    if (inFront < 0.5f)
    {
        active = false; // 太阳在背后：没有光路可言，直接不注册
        return;
    }

    // 太阳明显在画面外也不做：屏幕空间的径向 march 只在太阳落在画面内才有意义，
    // 否则 clamp 到边界的采样会把光糊在屏幕边缘（也顺手把这类帧的既有金标隔离在外）。
    if (sunU < 0.0f || sunU > 1.0f || sunV < 0.0f || sunV > 1.0f)
    {
        active = false;
        return;
    }

    const float aspect = std::abs(frameInfo.projectionMatrix[0][0]) > 1e-6f
        ? std::abs(frameInfo.projectionMatrix[1][1] / frameInfo.projectionMatrix[0][0])
        : 1.7777778f;

    active = true;

    auto& pass = graph.addGraphicsPass("GodRay");
    pass.read(resources.gbDepth[frame]);
    // TD-35：只有云影真的会画出来时才声明读，否则渲染图会报「读了没人写」
    // （与 LightingPass 同一条规矩）。
    const CloudPass::ShadowMapping mapping =
        CloudPass::ShadowMappingOf(s, frameInfo.viewMatrix);
    // TD-35: r.cloud.shadow.occlusion only gates whether god rays / sun disk consume
    // the cloud shadow map. It must not zero the map strength, or terrain cloud shadows
    // (A27) would die with it.
    const bool occlusionOn = tiny::cvar::Registry::instance().getBool("r.cloud.shadow.occlusion");
    const bool cloudShadowOn = occlusionOn && mapping.strength > 1.0e-4f && CloudPass::ShadowActive(s);
    // TD-35：不画云影时 binding 1 改绑 gbDepth（本 Pass 本来就读它，布局一定是对的）。
    cloudShadowFallbackView = cloudShadowOn ? VK_NULL_HANDLE : renderGraph.getView(resources.gbDepth[frame]);
    // 描述符在 prepareFrame 里已经写过一次，这里按本帧的映射结果重写一次，
    // 否则 binding 1 仍指着布局为 UNDEFINED 的云影图。
    updateDescriptor(frame);
    if (cloudShadowOn)
        pass.read(resources.cloudShadow[frame], VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    pass.writeColor(resources.taaOutput[frame], VK_ATTACHMENT_LOAD_OP_LOAD);

    PushConstants push{};
    push.sunUVParams = glm::vec4(sunU, sunV, aspect, inFront);
    push.params0 = glm::vec4(intensity,
                             float(cvars.getFloatOr("r.godray.density", s.godRaysDensity)),
                             float(cvars.getFloatOr("r.godray.decay", s.godRaysDecay)),
                             float(cvars.getFloatOr("r.godray.weight", s.godRaysWeight)));
    push.params1 = glm::vec4(float(cvars.getFloatOr("r.godray.threshold", s.godRaysThreshold)),
                             float(cvars.getIntOr("r.godray.samples", s.godRaysSamples)), 400.0f,
                             float(cvars.getFloatOr("r.godray.falloff", s.godRaysFalloff)));
    push.color = s.godRaysColor;

    push.inverseProjectionView = glm::inverse(viewProjection);
    push.cloudShadowMap = glm::vec4(mapping.center.x, mapping.center.y, mapping.worldSize,
                                    cloudShadowOn ? mapping.strength : 0.0f);
    push.cloudShadowLayer = glm::vec4(mapping.layerY, 0.0f, 0.0f, 0.0f);

    const VkDescriptorSet globalSet = descriptorManager->getGlobalSet(frame);
    const VkDescriptorSet localSet = sets[frame];
    if (!loggedFirstDraw)
    {
        loggedFirstDraw = true;
        std::cout << "[GodRay] first draw | intensity=" << intensity
                  << " decay=" << cvars.getFloatOr("r.godray.decay", s.godRaysDecay)
                  << " samples=" << cvars.getIntOr("r.godray.samples", s.godRaysSamples) << " sunUV=(" << sunU << "," << sunV
                  << ") inFront=" << inFront << "\n";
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
