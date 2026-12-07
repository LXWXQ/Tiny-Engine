#include "Render/GodRayPass.h"

#include "AssetPaths.h"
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
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    info.bindingCount = 1;
    info.pBindings = &binding;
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
}

void GodRayPass::updateDescriptor(uint32_t frame)
{
    VkDescriptorImageInfo depthInfo{ depthSampler, renderGraph.getView(resources.gbDepth[frame]),
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = sets[frame];
    write.dstBinding = 0;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.descriptorCount = 1;
    write.pImageInfo = &depthInfo;
    vkUpdateDescriptorSets(device.getDevice(), 1, &write, 0, nullptr);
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
    const bool cvarOn = !cvars.getBool("r.render.noGodRays");
    const float intensity = cvars.getFloat("r.godray.intensity");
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
    pass.writeColor(resources.taaOutput[frame], VK_ATTACHMENT_LOAD_OP_LOAD);

    PushConstants push{};
    push.sunUVParams = glm::vec4(sunU, sunV, aspect, inFront);
    push.params0 = glm::vec4(intensity, cvars.getFloat("r.godray.density"),
                             cvars.getFloat("r.godray.decay"), cvars.getFloat("r.godray.weight"));
    push.params1 = glm::vec4(cvars.getFloat("r.godray.threshold"),
                             float(cvars.getInt("r.godray.samples")), 400.0f,
                             cvars.getFloat("r.godray.falloff"));
    push.color = glm::vec4(1.0f, 0.95f, 0.85f, 1.0f);

    const VkDescriptorSet globalSet = descriptorManager->getGlobalSet(frame);
    const VkDescriptorSet localSet = sets[frame];
    if (!loggedFirstDraw)
    {
        loggedFirstDraw = true;
        std::cout << "[GodRay] first draw | intensity=" << intensity
                  << " decay=" << cvars.getFloat("r.godray.decay")
                  << " samples=" << cvars.getInt("r.godray.samples") << " sunUV=(" << sunU << "," << sunV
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
