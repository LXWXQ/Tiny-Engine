#include "Core/CVar.h"
#include "RHI/RenderGraphBlackboard.h"
#include "Render/FramePayloads.h"
#include "Scene/SceneComponents.h"
#include "PresentPass.h"
#include "AssetPaths.h"
#include <algorithm>
#include <stdexcept>

PresentPass::PresentPass(Device& device, Swapchain& swapchain, RenderGraph& graph,
                         RenderResources& resources, DescriptorManager* descMgr,
                         VkDescriptorSetLayout globalSetLayout)
    : device(device), swapchain(swapchain), renderGraph(graph),
      resources(resources), descriptorManager(descMgr),
      globalSetLayout(globalSetLayout)
{
}

PresentPass::~PresentPass()
{
    pipeline.reset();
    noBloomPipeline.reset();
    if (pipelineLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
    if (noBloomPipelineLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device.getDevice(), noBloomPipelineLayout, nullptr);
    if (setLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device.getDevice(), setLayout, nullptr);
    if (noBloomSetLayout != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device.getDevice(), noBloomSetLayout, nullptr);
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (lensBuffers[frame] != VK_NULL_HANDLE)
            vmaDestroyBuffer(device.getVmaAllocator(), lensBuffers[frame], lensAllocations[frame]);
        lensBuffers[frame] = VK_NULL_HANDLE;
        lensAllocations[frame] = VK_NULL_HANDLE;
        lensMapped[frame] = nullptr;
    }
    if (sampler != VK_NULL_HANDLE)
        vkDestroySampler(device.getDevice(), sampler, nullptr);
    if (positionSampler != VK_NULL_HANDLE)
        vkDestroySampler(device.getDevice(), positionSampler, nullptr);
}

void PresentPass::init()
{
    createDescriptorLayout();

    VkSamplerCreateInfo si{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxAnisotropy = 1.0f;
    if (vkCreateSampler(device.getDevice(), &si, nullptr, &sampler) != VK_SUCCESS)
        throw std::runtime_error("PresentPass: color sampler creation failed");

    // World-position data must not be interpolated across silhouettes.
    si.magFilter = VK_FILTER_NEAREST;
    si.minFilter = VK_FILTER_NEAREST;
    if (vkCreateSampler(device.getDevice(), &si, nullptr, &positionSampler) != VK_SUCCESS)
        throw std::runtime_error("PresentPass: position sampler creation failed");

    createLensBuffers();

    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        sets[frame] = descriptorManager->allocateSet(setLayout);
        noBloomSets[frame] = descriptorManager->allocateSet(noBloomSetLayout);
        updateBloomDescriptor(frame);
        updateNoBloomDescriptor(frame);
    }

    resources.hdrSampler = sampler;
    createPipeline();
}

void PresentPass::updateBloomDescriptor(uint32_t frame, VkImageView colorView)
{
    const VkImageView color = colorView != VK_NULL_HANDLE ? colorView : renderGraph.getView(resources.taaOutput[frame]);
    boundColorViews[frame] = color;
    VkDescriptorImageInfo infos[6] = {
        { sampler, color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { sampler, renderGraph.getView(resources.bloomResult[frame]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { positionSampler, renderGraph.getView(resources.gbPosition[frame]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        // 速度图用最近邻取样：线性过滤会把两片不同深度的速度混在一起，拖影会「黏」在轮廓上。
        { positionSampler, renderGraph.getView(resources.gbVelocity[frame]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        // B1（决策 167）：法线视图读 G-Buffer 法线，最近邻足够（只做可视化）。
        { positionSampler, renderGraph.getView(resources.gbNormal[frame]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        // 决策 169：AO 档读 SSAO 结果（线性过滤，避免把 1 像素噪点放大成方块）。
        { sampler, renderGraph.getView(resources.ssao[frame]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };

    VkDescriptorBufferInfo lensInfo{ lensBuffers[frame], 0, sizeof(LensUbo) };
    VkWriteDescriptorSet writes[7]{};
    for (uint32_t i = 0; i < 6; ++i)
    {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = sets[frame];
        writes[i].dstBinding = i;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].descriptorCount = 1;
        writes[i].pImageInfo = &infos[i];
    }
    // A6：镜头参数 UBO（binding 8）。
    writes[6].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[6].dstSet = sets[frame];
    writes[6].dstBinding = 8;
    writes[6].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[6].descriptorCount = 1;
    writes[6].pBufferInfo = &lensInfo;
    vkUpdateDescriptorSets(device.getDevice(), 7, writes, 0, nullptr);
}

void PresentPass::updateNoBloomDescriptor(uint32_t frame, VkImageView colorView)
{
    const VkImageView color = colorView != VK_NULL_HANDLE ? colorView : renderGraph.getView(resources.taaOutput[frame]);
    boundColorViews[frame] = color;
    VkDescriptorImageInfo infos[5] = {
        { sampler, color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { positionSampler, renderGraph.getView(resources.gbPosition[frame]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { positionSampler, renderGraph.getView(resources.gbVelocity[frame]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        // B1（决策 167）：法线视图读 G-Buffer 法线。
        { positionSampler, renderGraph.getView(resources.gbNormal[frame]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        // 决策 169：AO 档读 SSAO 结果。
        { sampler, renderGraph.getView(resources.ssao[frame]), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };

    VkDescriptorBufferInfo lensInfo{ lensBuffers[frame], 0, sizeof(LensUbo) };
    VkWriteDescriptorSet writes[6]{};
    for (uint32_t i = 0; i < 5; ++i)
    {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = noBloomSets[frame];
        writes[i].dstBinding = i;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].descriptorCount = 1;
        writes[i].pImageInfo = &infos[i];
    }
    // A6：镜头参数 UBO（binding 8）。
    writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[5].dstSet = noBloomSets[frame];
    writes[5].dstBinding = 8;
    writes[5].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[5].descriptorCount = 1;
    writes[5].pBufferInfo = &lensInfo;
    vkUpdateDescriptorSets(device.getDevice(), 6, writes, 0, nullptr);
}

void PresentPass::createLensBuffers()
{
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        VkBufferCreateInfo info{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        info.size = sizeof(LensUbo);
        info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        VmaAllocationCreateInfo alloc{};
        alloc.usage = VMA_MEMORY_USAGE_AUTO;
        alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
                    | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo allocInfo{};
        if (vmaCreateBuffer(device.getVmaAllocator(), &info, &alloc,
                            &lensBuffers[frame], &lensAllocations[frame], &allocInfo) != VK_SUCCESS)
            throw std::runtime_error("PresentPass: lens UBO creation failed");
        lensMapped[frame] = allocInfo.pMappedData;
    }
}

void PresentPass::updateLensParams(uint32_t frame, const EngineSettings& settings)
{
    // 每帧从 CVar 读：改了立刻生效，不需要重编管线。
    // 场景组件 scene.lens 与 CVar：显式 --set 过的 CVar 优先，否则跟组件（见 get*Or）。
    auto& registry = tiny::cvar::Registry::instance();
    LensUbo lens{};
    lens.params0 = glm::vec4(
        std::clamp(static_cast<float>(registry.getFloatOr("r.lens.vignette", settings.lensVignette)), 0.0f, 1.0f),
        std::max(static_cast<float>(registry.getFloatOr("r.lens.chroma", settings.lensChroma)), 0.0f),
        std::clamp(static_cast<float>(registry.getFloatOr("r.lens.dirt", settings.lensDirt)), 0.0f, 1.0f),
        0.35f);
    // TD#38：y = 水下折射强度，z = 水面波振幅（米）。Push 已满 128 B，
    // 这两个水下参数没有独立槽位，挂在这里跟镜头参数共用同一个 UBO。
    lens.params1 = glm::vec4(
        3.0f,
        std::clamp(static_cast<float>(registry.getFloat("r.water.refract")), 0.0f, 1.0f),
        std::clamp(static_cast<float>(registry.getFloat("r.water.waveHeight")), 0.0f, 1.0f),
        0.0f);
    if (lensMapped[frame] != nullptr)
        std::memcpy(lensMapped[frame], &lens, sizeof(lens));
}

void PresentPass::createDescriptorLayout()
{
    VkDescriptorSetLayoutBinding bloomBindings[7]{};
    for (uint32_t i = 0; i < 6; ++i)
    {
        bloomBindings[i].binding = i;
        bloomBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bloomBindings[i].descriptorCount = 1;
        bloomBindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    // A6：binding 8 放镜头参数 UBO（7 号留空，避免和图像绑定号混在一起看错）。
    bloomBindings[6].binding = 8;
    bloomBindings[6].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bloomBindings[6].descriptorCount = 1;
    bloomBindings[6].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo bloomInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    bloomInfo.bindingCount = 7;
    bloomInfo.pBindings = bloomBindings;
    if (vkCreateDescriptorSetLayout(device.getDevice(), &bloomInfo, nullptr, &setLayout) != VK_SUCCESS)
        throw std::runtime_error("PresentPass: bloom descriptor layout creation failed");

    VkDescriptorSetLayoutBinding noBloomBindings[6]{};
    for (uint32_t i = 0; i < 5; ++i)
    {
        noBloomBindings[i].binding = i;
        noBloomBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        noBloomBindings[i].descriptorCount = 1;
        noBloomBindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    // A6：同一个 binding 8 承载镜头参数 UBO。
    noBloomBindings[5].binding = 8;
    noBloomBindings[5].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    noBloomBindings[5].descriptorCount = 1;
    noBloomBindings[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo noBloomInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    noBloomInfo.bindingCount = 6;
    noBloomInfo.pBindings = noBloomBindings;
    if (vkCreateDescriptorSetLayout(device.getDevice(), &noBloomInfo, nullptr, &noBloomSetLayout) != VK_SUCCESS)
        throw std::runtime_error("PresentPass: no-bloom descriptor layout creation failed");
}

void PresentPass::createPipeline()
{
    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    range.offset = 0;
    range.size = sizeof(PresentPush);

    VkDescriptorSetLayout bloomSetLayouts[] = { globalSetLayout, setLayout };
    VkPipelineLayoutCreateInfo bloomLayoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    bloomLayoutInfo.setLayoutCount = 2;
    bloomLayoutInfo.pSetLayouts = bloomSetLayouts;
    bloomLayoutInfo.pushConstantRangeCount = 1;
    bloomLayoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device.getDevice(), &bloomLayoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("PresentPass: bloom pipeline layout creation failed");

    VkDescriptorSetLayout noBloomSetLayouts[] = { globalSetLayout, noBloomSetLayout };
    VkPipelineLayoutCreateInfo noBloomLayoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    noBloomLayoutInfo.setLayoutCount = 2;
    noBloomLayoutInfo.pSetLayouts = noBloomSetLayouts;
    noBloomLayoutInfo.pushConstantRangeCount = 1;
    noBloomLayoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device.getDevice(), &noBloomLayoutInfo, nullptr, &noBloomPipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("PresentPass: no-bloom pipeline layout creation failed");

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    config.colorAttachmentFormats = { swapchain.getSwapChainImageFormat() };
    config.bindingDescriptions.clear();
    config.attributeDescriptions.clear();
    config.depthStencilInfo.depthTestEnable = VK_FALSE;
    config.depthStencilInfo.depthWriteEnable = VK_FALSE;

    config.pipelineLayout = pipelineLayout;
    pipeline = std::make_unique<Pipeline>(device,
        TINY_SHADER_DIR "fullscreen.vert.spv",
        TINY_SHADER_DIR "present.frag.spv", config);

    config.pipelineLayout = noBloomPipelineLayout;
    noBloomPipeline = std::make_unique<Pipeline>(device,
        TINY_SHADER_DIR "fullscreen.vert.spv",
        TINY_SHADER_DIR "present_no_bloom.frag.spv", config);

    pipelineSwapchainFormat = swapchain.getSwapChainImageFormat();
}

void PresentPass::resize(VkExtent2D extent)
{
    lastExtent = extent;
    // A19：扭曲是圆形的，圆心要按宽高比校正，所以这里记住当前画面比例。
    aspectRatio = extent.height > 0
        ? static_cast<float>(extent.width) / static_cast<float>(extent.height)
        : 16.0f / 9.0f;
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        updateBloomDescriptor(frame);
        updateNoBloomDescriptor(frame);
    }

    if (pipelineSwapchainFormat != swapchain.getSwapChainImageFormat())
    {
        pipeline.reset();
        noBloomPipeline.reset();
        if (pipelineLayout != VK_NULL_HANDLE)
        {
            vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
            pipelineLayout = VK_NULL_HANDLE;
        }
        if (noBloomPipelineLayout != VK_NULL_HANDLE)
        {
            vkDestroyPipelineLayout(device.getDevice(), noBloomPipelineLayout, nullptr);
            noBloomPipelineLayout = VK_NULL_HANDLE;
        }
        createPipeline();
    }
}

void PresentPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    const uint32_t frame = frameInfo.frameInFlightIndex;
    const bool bloomEnabled = frameInfo.settings.bloomEnabled;
    auto& pass = graph.addGraphicsPass("Present");

    // P8-3 第二步：扩展可以置换 Present 的输入（`viewext::PresentSourceOverride`）。
    // 读不到就退回 taaOutput —— 关闭扩展时这一行等价于旧行为，画面逐字节一致。
    const tiny::viewext::PresentSourceOverride* sourceOverride =
        graph.getBlackboard().find<tiny::viewext::PresentSourceOverride>();
    const bool overrideColor = sourceOverride != nullptr && sourceOverride->texture.valid();
    const RenderGraph::TextureHandle colorSource = overrideColor
        ? sourceOverride->texture
        : resources.taaOutput[frame];
    const VkImageView overrideView = overrideColor ? graph.getView(colorSource) : VK_NULL_HANDLE;
    if (boundColorViews[frame] != (overrideView != VK_NULL_HANDLE ? overrideView : renderGraph.getView(resources.taaOutput[frame])))
    {
        updateBloomDescriptor(frame, overrideView);
        updateNoBloomDescriptor(frame, overrideView);
    }

    pass.read(colorSource);
    if (bloomEnabled)
        pass.read(resources.bloomResult[frame]);
    pass.read(resources.gbPosition[frame]);
    pass.read(resources.gbVelocity[frame]);   // P5-4：运动模糊读逐像素速度
    pass.read(resources.gbNormal[frame]);     // B1：法线视图读 G-Buffer 法线
    pass.read(resources.ssao[frame]);         // 决策 169：AO 视图读 SSAO 结果

    // 输出目标二选一：编辑器离屏视口 or 交换链。
    // 视口纹理按 frame slot 各一张 —— 用 frameInfo.frameInFlightIndex 索引，
    // 与 UiCompositePass 读的那张严格对齐。
    // 两者格式相同（都用交换链格式），所以 present.frag 里手写的 gamma 编码
    // 在两条路径上的语义完全一致，不会出现"编辑器里亮一点"这种差异。
    const RenderGraph::TextureHandle target = resources.editorViewportEnabled
        ? resources.editorViewport[frame]
        : resources.swapchainImages[frameInfo.swapchainImageIndex];
    pass.writeColor(target, VK_ATTACHMENT_LOAD_OP_DONT_CARE);

    PresentPush push{};
    // F6-02：自动曝光给出本帧覆盖值时优先用它（0 = 没开，跟随场景设置）。
    // T-06：曝光覆盖值从图级黑板取（Present 拿得到 graph）。
    const tiny::payload::ExposureOverride* exposure = graph.getBlackboard().find<tiny::payload::ExposureOverride>();
    const float exposureOverride = exposure != nullptr ? exposure->value : 0.0f;
    push.exposure = exposureOverride > 0.0f
        ? exposureOverride
        : frameInfo.settings.exposure;
    push.bloomIntensity = bloomEnabled ? frameInfo.settings.bloomIntensity : 0.0f;
    push.bloomEnabled = bloomEnabled ? 1.0f : 0.0f;
    // TD-39：r.motion.enabled 三态 —— -1（默认）完全跟随 scene.motionBlur 组件（行为不变），
    // 0 强制关、1 强制开（忽略组件，金标对用它）。以前只有组件 + --motion-blur-matrix 诊断开关，
    // 没有能被 --set 的通道，所以运动模糊一直缺 ON/OFF 金标对。
    const double motionChannel = tiny::cvar::Registry::instance().getFloat("r.motion.enabled");
    const bool motionOn = motionChannel < 0.0 ? frameInfo.settings.motionBlurEnabled : motionChannel > 0.5;
    push.motionBlurEnabled = motionOn ? 1.0f : 0.0f;
    push.motionBlurStrength = frameInfo.settings.motionBlurStrength;
    push.motionBlurMaxRadius = frameInfo.settings.motionBlurMaxRadius;
    push.motionBlurFrame = static_cast<float>(frameInfo.frameNumber % 4096u);
    push.motionBlurMatrix = motionBlurMatrix ? 1.0f : 0.0f;

    // A3：每帧从 CVar 读分级参数，改了立刻生效、不需要重编管线。
    const tiny::cvar::Registry& gradeRegistry = tiny::cvar::Registry::instance();
    // 场景组件 scene.grade 与 CVar：显式 --set 过的 CVar 优先，否则跟组件。
    const EngineSettings& settings = frameInfo.settings;
    push.tonemapMode = static_cast<float>(gradeRegistry.getIntOr("r.grade.tonemap", settings.gradeTonemap));
    push.saturation = gradeRegistry.getFloatOr("r.grade.saturation", settings.gradeSaturation);
    push.contrast = gradeRegistry.getFloatOr("r.grade.contrast", settings.gradeContrast);
    push.gamma = gradeRegistry.getFloatOr("r.grade.gamma", settings.gradeGamma);
    push.whiteBalance = gradeRegistry.getBoolOr("r.grade.whiteBalance", settings.gradeWhiteBalance) ? 1.0f : 0.0f;
    push.whiteTemp = gradeRegistry.getFloatOr("r.grade.temp", settings.gradeTemp);
    push.whiteTint = gradeRegistry.getFloatOr("r.grade.tint", settings.gradeTint);
    // B1：3 = Depth。其余模式（Lit / 线框）走各自已有的渲染路径，
    // 不需要 present 侧介入；Normals/AO 还没接进 shader，见 tech-debt。
    // B1：整数值直接传给着色器，1=Depth 2=Depth(旧口径) 3=Normals
    push.debugView = static_cast<float>(gradeRegistry.getInt("r.debug.view"));

    // A22：水下与焦散。三个 CVar 取 -1 时跟场景（settings），0/正数是强制值，
    // 这样 --set r.water.* 能做 A/B 而不必改场景文件。
    // 水下判定用相机世界高度：低于水面 2 cm 才算水下，避免贴着水面抖。
    const int underwaterCvar = gradeRegistry.getInt("r.water.underwater");
    const float bendCvar = gradeRegistry.getFloat("r.water.bend");
    const float causticCvar = gradeRegistry.getFloat("r.water.caustic");
    glm::vec3 waterCameraPos = glm::vec3(glm::inverse(frameInfo.viewMatrix)[3]);
    if (frameInfo.cameraTransform != nullptr)
        waterCameraPos = frameInfo.cameraTransform->getTranslation();
    // 自动判定要「真的画了水面」才有意义：WaterPass 的守卫是 waterEnabled + 有地形/体素，
    // 没有它，任何相机低于 2m 的探针场景（p5/p8 的 helmet 机位 y=1）都会被整帧染成水下。
    const bool hasTerrain =
        frameInfo.registry.view<TerrainComponent>().size() > 0 ||
        frameInfo.registry.view<VoxelChunkComponent>().size() > 0;
    const bool waterPresent = frameInfo.settings.waterEnabled && hasTerrain;
    const bool autoUnderwater =
        waterPresent && waterCameraPos.y < frameInfo.settings.waterLevel - 0.02f;
    push.underwater = (underwaterCvar > 0 || (underwaterCvar < 0 && autoUnderwater)) ? 1.0f : 0.0f;
    push.waterLevel = frameInfo.settings.waterLevel;
    push.waterBendScale = std::max(bendCvar < 0.0f ? frameInfo.settings.waterBendScale : bendCvar, 0.0f);
    push.waterCaustic = std::max(causticCvar < 0.0f ? frameInfo.settings.waterCausticStrength : causticCvar, 0.0f);
    // 固定步长推进相位：不读墙钟，--selftest 截图才可复现。
    waterTime += 0.05f;
    push.waterTime = waterTime;
    push.waterCausticScale = 5.0f;

    // A19：屏幕扭曲。每帧从 CVar 读，改了立刻生效（不用重编管线）。
    // 粒子驱动：运行时改 r.distort.centerX/centerY/strength 即可，写入频率=每帧一次。
    push.distortEnabled = gradeRegistry.getBoolOr("r.distort.enabled", settings.distortEnabled) ? 1.0f : 0.0f;
    push.distortCenterX = gradeRegistry.getFloatOr("r.distort.centerX", settings.distortCenterX);
    push.distortCenterY = gradeRegistry.getFloatOr("r.distort.centerY", settings.distortCenterY);
    const float distortRadiusCvar = static_cast<float>(gradeRegistry.getFloatOr("r.distort.radius", settings.distortRadius));
    const float distortFalloffCvar = static_cast<float>(gradeRegistry.getFloatOr("r.distort.falloff", settings.distortFalloff));
    push.distortRadius = distortRadiusCvar > 0.001f ? distortRadiusCvar : 0.001f;
    push.distortStrength = gradeRegistry.getFloatOr("r.distort.strength", settings.distortStrength);
    push.distortFalloff = distortFalloffCvar < 0.0f ? 0.0f : (distortFalloffCvar > 0.99f ? 0.99f : distortFalloffCvar);
    push.distortAspect = aspectRatio > 0.01f ? aspectRatio : 1.0f;
    // A17（决策 183）：景深参数。关闭时 cocScale = 0，shader 直接走原路径。
    if (gradeRegistry.getBoolOr("r.dof.enabled", settings.dofEnabled))
    {
        const float focus = static_cast<float>(gradeRegistry.getFloatOr("r.dof.focusDistance", settings.dofFocusDistance));
        const float aperture = static_cast<float>(gradeRegistry.getFloatOr("r.dof.aperture", settings.dofAperture));
        const float maxCocPx = static_cast<float>(gradeRegistry.getFloatOr("r.dof.maxCoc", settings.dofMaxCoc));
        push.dofFocus = std::max(focus, 0.05f);
        push.dofCocScale = std::max(aperture, 0.0f);
        const float height = static_cast<float>(std::max(1u, lastExtent.height));
        push.dofMaxCoc = std::clamp(maxCocPx, 0.0f, height * 0.25f) / height;
    }
    else
    {
        push.dofFocus = 1.0f;
        push.dofCocScale = 0.0f;
        push.dofMaxCoc = 0.0f;
    }

    updateLensParams(frame, settings);

    const VkDescriptorSet globalSet = frameInfo.descriptorManager->getGlobalSet(frame);
    pass.execute([this, push, frame, bloomEnabled, globalSet](VkCommandBuffer cmd)
    {
        if (bloomEnabled)
        {
            pipeline->bind(cmd);
            VkDescriptorSet descriptorSets[] = { globalSet, sets[frame] };
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
                0, 2, descriptorSets, 0, nullptr);
            vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
                0, sizeof(push), &push);
        }
        else
        {
            noBloomPipeline->bind(cmd);
            VkDescriptorSet descriptorSets[] = { globalSet, noBloomSets[frame] };
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, noBloomPipelineLayout,
                0, 2, descriptorSets, 0, nullptr);
            vkCmdPushConstants(cmd, noBloomPipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
                0, sizeof(push), &push);
        }

        vkCmdDraw(cmd, 3, 1, 0, 0);

        // 离屏模式（编辑器）下 ImGui 由 UiCompositePass 绘制 —— 它需要先采样
        // 本 Pass 刚写好的视口纹理，两件事不能在同一个 Pass 里做。
        if (renderImGui && imguiSystem != nullptr)
            imguiSystem->renderDrawData(cmd);
    });
}
