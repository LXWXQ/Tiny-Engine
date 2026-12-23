#include "Render/ShadowPass.h"

#include "Render/SceneGpuBatch.h"
#include "Render/VirtualShadowMap.h"

#include "RHI/ResourceStats.h"

#include "Render/VegetationPass.h"

#include "AssetPaths.h"
#include "Core/FrameInFlight.h"
#include "Core/FrameInfo.h"
#include "RHI/Pipeline.h"
#include "RHI/StateCache.h"
#include "RHI/RenderGraph.h"
#include "Render/TerrainMeshArena.h"
#include "Render/TerrainTileSystem.h"
#include "Scene/Components.h"

// P4-5：三个级联各占一个视图槽（2/3/4），必须装得进 SceneGpuBatch 的槽位数。
static_assert(ShadowPass::kShadowViewBase + ShadowPass::kCascadeCount <= SceneGpuBatch::kMaxViews,
              "shadow cascades must fit the remaining SceneGpuBatch view slots");

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>
#include <cstdint>

namespace
{
// 逐模型路径：模型矩阵 + 光空间矩阵。
struct PushData
{
    glm::mat4 model;
    glm::mat4 lightViewProjection;
};
static_assert(sizeof(PushData) == 128u, "ShadowPush 布局必须与 shadow.vert 一致");

// GPU 批量路径：模型矩阵来自实例表，只推光空间矩阵。
struct GpuPushData
{
    glm::mat4 lightViewProjection;
};
static_assert(sizeof(GpuPushData) == 64u, "ShadowGpuPush 布局必须与 shadow_gpu.vert 一致");

// 级联划分：对数与线性各占一半。纯对数在近处过度精细、远处稀疏得能看见锯齿；
// 纯线性则是反过来的问题。0.5 是工程上常用的折中。
constexpr float kSplitLambda = 0.5f;
// 超过这个距离不再投影（阴影贴图分辨率固定，更远的级联只会糊成一团）。
constexpr float kMaxShadowDistance = 90.0f;

struct CameraIntrinsics
{
    float nearZ = 0.1f;
    float farZ = 100.0f;
    float tanX = 1.0f;
    float tanY = 1.0f;
};

// 从投影矩阵反推 near / far / 半角正切。工程用 GLM_FORCE_DEPTH_ZERO_TO_ONE，
// 所以这里按 [0,1] 深度约定取：near = P[3][2] / P[2][2]，far = P[3][2] / (P[2][2] + 1)。
CameraIntrinsics extractIntrinsics(const glm::mat4& projection)
{
    CameraIntrinsics result{};
    const float p22 = projection[2][2];
    const float p32 = projection[3][2];
    if (std::abs(p22) > 1.0e-6f)
        result.nearZ = p32 / p22;
    if (std::abs(p22 + 1.0f) > 1.0e-6f)
        result.farZ = p32 / (p22 + 1.0f);
    if (result.nearZ <= 0.0f || !std::isfinite(result.nearZ))
        result.nearZ = 0.1f;
    if (result.farZ <= result.nearZ || !std::isfinite(result.farZ))
        result.farZ = 100.0f;
    result.tanX = std::abs(projection[0][0]) > 1.0e-6f ? 1.0f / projection[0][0] : 1.0f;
    result.tanY = std::abs(projection[1][1]) > 1.0e-6f ? 1.0f / projection[1][1] : 1.0f;
    return result;
}

// 视空间里一段 [nearZ, farZ] 的视锥 8 角点（返回世界坐标）。
std::array<glm::vec3, 8> frustumCorners(const glm::mat4& inverseView, float nearZ, float farZ,
                                       float tanX, float tanY)
{
    std::array<glm::vec3, 8> corners{};
    const float depth[2] = { nearZ, farZ };
    int index = 0;
    for (int plane = 0; plane < 2; ++plane)
    {
        const float z = depth[plane];
        for (int y = -1; y <= 1; y += 2)
        {
            for (int x = -1; x <= 1; x += 2)
            {
                const glm::vec3 viewPoint(tanX * z * static_cast<float>(x),
                                          tanY * z * static_cast<float>(y), -z);
                corners[index++] = glm::vec3(inverseView * glm::vec4(viewPoint, 1.0f));
            }
        }
    }
    return corners;
}

// 单级联：把视锥角点包成一个球的包围盒，用正交光相机覆盖它。
ShadowPass::Cascade buildCascade(const std::array<glm::vec3, 8>& corners, float splitDistance,
                                const glm::vec3& lightDirection, uint32_t resolution)
{
    glm::vec3 center(0.0f);
    for (const glm::vec3& corner : corners)
        center += corner;
    center /= static_cast<float>(corners.size());

    float radius = 0.0f;
    for (const glm::vec3& corner : corners)
        radius = std::max(radius, glm::length(corner - center));
    radius = std::max(radius, 0.5f);

    glm::vec3 direction = glm::normalize(lightDirection);
    if (glm::length(direction) < 1.0e-4f)
        direction = glm::vec3(0.0f, -1.0f, 0.0f);

    glm::vec3 up(0.0f, 1.0f, 0.0f);
    if (std::abs(glm::dot(direction, up)) > 0.99f)
        up = glm::vec3(0.0f, 0.0f, 1.0f);
    const glm::vec3 right = glm::normalize(glm::cross(direction, up));
    const glm::vec3 lightUp = glm::cross(right, direction);

    // 纹素对齐：光空间里把包围球中心吸到纹素栅格上，否则相机一移动阴影边缘就会「爬行」。
    const float texelSize = (2.0f * radius) / static_cast<float>(resolution);
    const glm::vec3 centerLight = glm::vec3(glm::dot(right, center), glm::dot(lightUp, center), 0.0f);
    const float snappedX = std::round(centerLight.x / texelSize) * texelSize;
    const float snappedY = std::round(centerLight.y / texelSize) * texelSize;
    center += right * (snappedX - centerLight.x);
    center += lightUp * (snappedY - centerLight.y);

    const glm::vec3 eye = center - direction * (radius * 2.0f);
    const glm::mat4 lightView = glm::lookAt(eye, center, lightUp);
    // 手写正交投影，不依赖 glm::ortho 在 ZERO_TO_ONE + 右手视图空间下的参数约定：
    // 光相机在 center 后方 2r 处，要覆盖「距相机 r .. 3r」这一段，
    // 所以深度按 dist = -z_view 线性映射到 [0,1]：z_ndc = (-z_view - r) / (2r)。
    // x/y 直接按包围球半径归一化（对称框，左右手性不影响覆盖范围）。
    glm::mat4 lightProjection(1.0f);
    lightProjection[0][0] = 1.0f / radius;
    lightProjection[1][1] = 1.0f / radius;
    lightProjection[2][2] = -1.0f / (2.0f * radius);
    lightProjection[3][2] = -0.5f;

    ShadowPass::Cascade cascade{};
    cascade.viewProjection = lightProjection * lightView;
    cascade.splitDistance = splitDistance;
    return cascade;
}

std::array<ShadowPass::Cascade, ShadowPass::kCascadeCount> buildCascades(
    const glm::mat4& cameraView, const CameraIntrinsics& intrinsics,
    const glm::vec3& lightDirection, uint32_t resolution, uint32_t cascadeCount)
{
    // A24（决策 184）：分级的分母是**实际级联数**而不是上限——否则 1 级联只覆盖 1/3 视锥。
    cascadeCount = cascadeCount < 1u ? 1u
                 : (cascadeCount > ShadowPass::kCascadeCount ? ShadowPass::kCascadeCount : cascadeCount);
    std::array<ShadowPass::Cascade, ShadowPass::kCascadeCount> result{};
    const glm::mat4 inverseView = glm::inverse(cameraView);
    const float farUsed = std::min(intrinsics.farZ, kMaxShadowDistance);
    const float nearZ = intrinsics.nearZ;

    float previous = nearZ;
    for (uint32_t i = 0; i < cascadeCount; ++i)
    {
        const float fraction = static_cast<float>(i + 1) / static_cast<float>(cascadeCount);
        const float linearSplit = nearZ + (farUsed - nearZ) * fraction;
        const float logSplit = nearZ * std::pow(farUsed / std::max(nearZ, 1.0e-4f), fraction);
        const float split = kSplitLambda * logSplit + (1.0f - kSplitLambda) * linearSplit;

        const auto corners = frustumCorners(inverseView, previous, split, intrinsics.tanX, intrinsics.tanY);
        result[i] = buildCascade(corners, split, lightDirection, resolution);
        previous = split;
    }
    // 未启用的槽位复刻最后一级，而不是清零：shader 仍按「就近 range」选级联，
    // 空级联会让远处像素选到 range=[0,0] 的槽位，阴影整块消失。
    for (uint32_t i = cascadeCount; i < ShadowPass::kCascadeCount; ++i)
        result[i] = result[cascadeCount - 1];
    return result;
}
}   // namespace

ShadowPass::ShadowPass(Device& device, RenderGraph& graph, TerrainMeshArena* arena)
    : vulkanDevice(device), renderGraph(graph), terrainMeshArena(arena)
{
}

ShadowPass::~ShadowPass()
{
    // 渲染管线（unique_ptr<ShadowPass>）在 FirstApp 里先于 Device 析构，
    // 所以这里直接释放是安全的；忘了释放会触发 VMA 的
    // "Some allocations were not freed before destruction of this memory block!"。
    pipeline.reset();
    destroyResources();
    destroyTimingResources();
    if (shadowSampler != VK_NULL_HANDLE)
    {
        vkDestroySampler(vulkanDevice.getDevice(), shadowSampler, nullptr);
        shadowSampler = VK_NULL_HANDLE;
    }
    if (pipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(vulkanDevice.getDevice(), pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
}

void ShadowPass::init()
{
    createResources();
    createPipeline();
    // P4 第零步：不开 --stats-shadow-timing 时这一段什么都不建（queryPool 计数为 0）。
    createTimingResources();

    std::cout << "[Shadow] ready | cascades=" << kCascadeCount
              << " resolution=" << kResolution << "x" << kResolution
              << " (CPU built geometry, manual barriers)" << std::endl;
    if (timingEnabled)
    {
        std::cout << "[Shadow] timing on | cascades=" << kCascadeCount
                  << " queries=" << timingPoolSize
                  << " (per-cascade timestamps, 60-frame window)" << std::endl;
    }
}

void ShadowPass::createResources()
{
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        Frame& slot = frames[frame];
        if (slot.image != VK_NULL_HANDLE)
            continue;

        VkImageCreateInfo imageInfo{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.format = VK_FORMAT_D32_SFLOAT;
        imageInfo.extent = { kResolution, kResolution, 1 };
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = kCascadeCount;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (vmaCreateImage(vulkanDevice.getVmaAllocator(), &imageInfo, &allocInfo,
                           &slot.image, &slot.allocation, nullptr) != VK_SUCCESS)
            throw std::runtime_error("ShadowPass: 阴影图创建失败");
        tiny::resourcestats::countImage();

        VkImageViewCreateInfo arrayInfo{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        arrayInfo.image = slot.image;
        arrayInfo.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        arrayInfo.format = VK_FORMAT_D32_SFLOAT;
        arrayInfo.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, kCascadeCount };
        if (vkCreateImageView(vulkanDevice.getDevice(), &arrayInfo, nullptr, &slot.arrayView) != VK_SUCCESS)
            throw std::runtime_error("ShadowPass: 阴影图层视图创建失败");

        for (uint32_t layer = 0; layer < kCascadeCount; ++layer)
        {
            VkImageViewCreateInfo layerInfo = arrayInfo;
            layerInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            layerInfo.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layer, 1 };
            if (vkCreateImageView(vulkanDevice.getDevice(), &layerInfo, nullptr,
                                  &slot.layerViews[layer]) != VK_SUCCESS)
                throw std::runtime_error("ShadowPass: 阴影单层视图创建失败");
        }
    }

    if (shadowSampler == VK_NULL_HANDLE)
    {
        VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        samplerInfo.magFilter = VK_FILTER_LINEAR;
        samplerInfo.minFilter = VK_FILTER_LINEAR;
        samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        // 边界外按「最远」处理：采样落到阴影图外面就当作没有遮挡，避免远处出现黑边。
        samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        samplerInfo.compareEnable = VK_FALSE;
        samplerInfo.maxLod = 0.0f;
        if (vkCreateSampler(vulkanDevice.getDevice(), &samplerInfo, nullptr, &shadowSampler) != VK_SUCCESS)
            throw std::runtime_error("ShadowPass: 阴影采样器创建失败");
    }
}

void ShadowPass::destroyResources()
{
    for (Frame& slot : frames)
    {
        for (VkImageView view : slot.layerViews)
        {
            if (view != VK_NULL_HANDLE)
                vkDestroyImageView(vulkanDevice.getDevice(), view, nullptr);
        }
        slot.layerViews.fill(VK_NULL_HANDLE);
        if (slot.arrayView != VK_NULL_HANDLE)
            vkDestroyImageView(vulkanDevice.getDevice(), slot.arrayView, nullptr);
        slot.arrayView = VK_NULL_HANDLE;
        if (slot.image != VK_NULL_HANDLE)
            vmaDestroyImage(vulkanDevice.getVmaAllocator(), slot.image, slot.allocation);
        slot.image = VK_NULL_HANDLE;
        slot.allocation = VK_NULL_HANDLE;
    }
}

void ShadowPass::createPipeline()
{
    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    range.offset = 0;
    range.size = sizeof(PushData);   // model + lightViewProjection

    VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    layoutInfo.setLayoutCount = 0;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(vulkanDevice.getDevice(), &layoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("ShadowPass: 管线布局创建失败");

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, kResolution, kResolution);
    config.pipelineLayout = pipelineLayout;
    // 只有深度：动态渲染下把颜色附件清空。
    config.colorAttachmentFormats.clear();
    config.colorBlendAttachments.clear();
    config.colorBlendInfo.attachmentCount = 0;
    config.colorBlendInfo.pAttachments = nullptr;
    config.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
    config.depthStencilInfo.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    config.depthStencilInfo.depthWriteEnable = VK_TRUE;
    // 阴影图的经典配方：深度偏移压住自遮挡，背面剔除用无（薄壁网格不会漏光）。
    // 光栅化阶段的深度偏移在掠射角下会把整个地形往外推几十厘米，等于把接触阴影全抹掉。
    // 偏移改由采样端负责（法线偏移 + 斜率 bias），这里必须关闭。
    config.rasterizationInfo.depthBiasEnable = VK_FALSE;
    config.rasterizationInfo.depthBiasConstantFactor = 0.0f;
    config.rasterizationInfo.depthBiasSlopeFactor = 0.0f;
    config.rasterizationInfo.depthBiasClamp = 0.0f;
    // 剔除背面，只让朝向光源的那一侧进阴影图。经典的"画背面"配方（剔除正面）
    // 能把自遮蔽从几何上消掉，但本工程的地形是单面网格 —— FRONT 剔除会让整个
    // 地形从阴影图里消失，所以这里选 BACK，自遮蔽交给采样端的法线偏移 + 斜率 bias。
    config.rasterizationInfo.cullMode = VK_CULL_MODE_BACK_BIT;
    // 阴影只吃位置：把顶点输入裁到 location 0，否则验证层会对 color/uv/normal
    // 三个"没被顶点着色器消费"的属性各报一条 UNASSIGNED-CoreValidation-Shader-OutputNotConsumed。
    config.bindingDescriptions.clear();
    config.bindingDescriptions.push_back(Vertex::getBindingDescription());
    config.attributeDescriptions.clear();
    config.attributeDescriptions.push_back(VkVertexInputAttributeDescription{
        0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, position)) });

    pipeline = std::make_unique<Pipeline>(vulkanDevice,
        TINY_SHADER_DIR "shadow.vert.spv", TINY_SHADER_DIR "shadow.frag.spv", config);
}

void ShadowPass::updateCascades(const glm::mat4& cameraView, const glm::mat4& cameraProjection,
                               const glm::vec3& lightDirection)
{
    const CameraIntrinsics intrinsics = extractIntrinsics(cameraProjection);
    cascades = buildCascades(cameraView, intrinsics, lightDirection, kResolution, activeCascades);

    cachedLightDirection = lightDirection;
    cascadesDirty = false;
}

VkImageView ShadowPass::getShadowView(uint32_t frameInFlightIndex) const
{
    if (frameInFlightIndex >= kFramesInFlight)
        return VK_NULL_HANDLE;
    return frames[frameInFlightIndex].arrayView;
}

void ShadowPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    auto& pass = graph.addGraphicsPass("Shadow");
    // 零附件 Pass：渲染图只保证顺序，阴影图由本类自己管（见类注释）。
    pass.execute([this, &frameInfo](VkCommandBuffer cmd)
    {
        stats = Stats{};
        if (virtualShadowMap != nullptr && virtualShadowMap->isAllocated())
            recordVirtualShadowPages(cmd, frameInfo);

        // P4 第零步：先读回「上一轮用同一个帧槽」的时间戳（那次提交早已过 timeline
        // 等待点），再把本槽的 query 重置 —— 顺序反了会读到未定义值。
        if (timingEnabled)
        {
            collectTiming(frameInfo.frameInFlightIndex);
            if (enabled && pipeline != nullptr)
            {
                const uint32_t timingBase = frameInfo.frameInFlightIndex * kTimingQueriesPerFrame;
                vkCmdResetQueryPool(cmd, timingPool, timingBase, kTimingQueriesPerFrame);
                timingPending[frameInfo.frameInFlightIndex] = true;
            }
        }

        if (!layoutReady)
        {
            // 一次性：把每个帧槽位的 3 层都从 UNDEFINED 转到 SHADER_READ_ONLY。
            // 关掉阴影时也要做 —— 描述符一直绑着这张图，布局错会被验证层抓住。
            std::vector<VkImageMemoryBarrier> barriers;
            barriers.reserve(kFramesInFlight * kCascadeCount);
            for (const Frame& slot : frames)
            {
                if (slot.image == VK_NULL_HANDLE)
                    continue;
                for (uint32_t layer = 0; layer < kCascadeCount; ++layer)
                {
                    VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
                    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.image = slot.image;
                    barrier.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layer, 1 };
                    barrier.srcAccessMask = 0;
                    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                    barriers.push_back(barrier);
                }
            }
            if (!barriers.empty())
            {
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                                     0, nullptr, 0, nullptr,
                                     static_cast<uint32_t>(barriers.size()), barriers.data());
            }
            layoutReady = true;
        }

        if (!enabled || pipeline == nullptr)
            return;

        if (vegetationPass != nullptr)
            vegetationPass->prepareShadow(frameInfo, frameInfo.frameInFlightIndex);

        // P4-5：阴影不看 gpuSceneMinInstances 阈值（主视图对小场景逐子网格更省，阴影却要
        // 每级联把全部子网格重画一遍）。三个级联各做一份剔除，全部在进渲染通道之前派发。
        const bool gpuBatch = sceneGpuBatch != nullptr && frameInfo.settings.shadowGpuBatch &&
                              sceneGpuBatch->isShadowBatchReady();
        if (gpuBatch)
        {
            // A24：只给**启用**的级联派发 GPU batch，未启用层不再准备
            for (uint32_t cascade = 0; cascade < activeCascades; ++cascade)
                sceneGpuBatch->prepareView(cmd, frameInfo, kShadowViewBase + cascade,
                                           cascades[cascade].viewProjection, glm::mat4(1.0f), false);
            if (!reportedGpuBatch)
            {
                reportedGpuBatch = true;
                const SceneGpuBatch::Stats& batchStats = sceneGpuBatch->getStats();
                std::cout << "[Shadow] gpu batch | cascades=" << activeCascades
                          << " viewBase=" << kShadowViewBase
                          << " instances=" << batchStats.submitted
                          << " groups=" << batchStats.groups << std::endl;
            }
        }

        // 每个级联一对时间戳：进用 TOP_OF_PIPE（等前面所有命令做完才落点，
        // 空隙不会被算进本级联），出用 ALL_COMMANDS（本级联的命令全做完）。
        const uint32_t timingBase = frameInfo.frameInFlightIndex * kTimingQueriesPerFrame;
        const bool timingThisFrame = timingEnabled && timingPending[frameInfo.frameInFlightIndex];
        for (uint32_t cascade = 0; cascade < activeCascades; ++cascade)
        {
            if (timingThisFrame)
                vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timingPool,
                                     timingBase + cascade * kTimingQueriesPerCascade);
            recordCascade(cmd, cascade, frameInfo.frameInFlightIndex, frameInfo, gpuBatch);
            if (timingThisFrame)
                vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, timingPool,
                                     timingBase + cascade * kTimingQueriesPerCascade + 1);
        }

        if (!reported)
        {
            std::cout << "[Shadow] first frame | cascades=" << activeCascades
                      << " entities=" << stats.drewEntities
                      << " terrainChunks=" << stats.drewTerrainChunks
                      << " drawCalls=" << stats.drawCalls << std::endl;
            reported = true;
        }
    });
}

void ShadowPass::setSceneGpuBatch(SceneGpuBatch* batch)
{
    if (batch == nullptr)
        return;
    sceneGpuBatch = batch;
    const VkDescriptorSetLayout layout = batch->getInstanceSetLayout();
    if (layout == sceneInstanceSetLayout)
        return;
    sceneInstanceSetLayout = layout;

    // GPU 批量管线：set 3 = 实例表 + remap；0~2 号 set 用同一份布局占位（编号必须
    // 连续，验证层只要求被静态使用的 set 已绑定）。
    VkDescriptorSetLayout setLayouts[4]{};
    for (uint32_t i = 0; i < 4u; ++i)
        setLayouts[i] = sceneInstanceSetLayout;

    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    range.offset = 0;
    range.size = sizeof(GpuPushData);

    VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    layoutInfo.setLayoutCount = 4u;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(vulkanDevice.getDevice(), &layoutInfo, nullptr, &gpuPipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("ShadowPass: GPU 批量管线布局创建失败");

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, kResolution, kResolution);
    config.pipelineLayout = gpuPipelineLayout;
    config.colorAttachmentFormats.clear();
    config.colorBlendAttachments.clear();
    config.colorBlendInfo.attachmentCount = 0;
    config.colorBlendInfo.pAttachments = nullptr;
    config.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
    config.depthStencilInfo.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    config.depthStencilInfo.depthWriteEnable = VK_TRUE;
    config.rasterizationInfo.cullMode = VK_CULL_MODE_BACK_BIT;
    config.bindingDescriptions.clear();
    config.bindingDescriptions.push_back(Vertex::getBindingDescription());
    config.attributeDescriptions.clear();
    config.attributeDescriptions.push_back(VkVertexInputAttributeDescription{
        0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, position)) });
    gpuPipeline = std::make_unique<Pipeline>(vulkanDevice,
        TINY_SHADER_DIR "shadow_gpu.vert.spv", TINY_SHADER_DIR "shadow.frag.spv", config);
}

void ShadowPass::createTimingResources()
{
    if (!timingRequested || timingPool != VK_NULL_HANDLE)
        return;

#ifndef TINY_ENABLE_GPU_TIMING
    // 与 GpuTimer 同一套开关模型：编译期关掉时运行期给了参数也不生效。
    std::cout << "[Shadow] --stats-shadow-timing not compiled in (TINY_ENABLE_GPU_TIMING=OFF)\n";
    return;
#else
    const auto families = vulkanDevice.findPhysicalQueueFamilies();
    if (!families.graphicsFamily.has_value())
        return;
    const uint32_t family = families.graphicsFamily.value();

    // 时间戳是按队列族单独支持的：timestampValidBits == 0 表示这条队列写不了。
    uint32_t familyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(vulkanDevice.getPhysicalDevice(), &familyCount, nullptr);
    if (family >= familyCount)
        return;
    std::vector<VkQueueFamilyProperties> familyProps(familyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(vulkanDevice.getPhysicalDevice(), &familyCount,
                                             familyProps.data());
    if (familyProps[family].timestampValidBits == 0)
    {
        std::cout << "[Shadow] graphics queue family 不支持 timestamp，--stats-shadow-timing 关闭\n";
        return;
    }

    VkPhysicalDeviceProperties deviceProps{};
    vkGetPhysicalDeviceProperties(vulkanDevice.getPhysicalDevice(), &deviceProps);
    timestampPeriodNs = deviceProps.limits.timestampPeriod;

    timingPoolSize = kFramesInFlight * kTimingQueriesPerFrame;
    VkQueryPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    poolInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    poolInfo.queryCount = timingPoolSize;
    if (vkCreateQueryPool(vulkanDevice.getDevice(), &poolInfo, nullptr, &timingPool) != VK_SUCCESS)
    {
        timingPool = VK_NULL_HANDLE;
        timingPoolSize = 0;
        std::cout << "[Shadow] 创建 timestamp query pool 失败，--stats-shadow-timing 关闭\n";
        return;
    }

    totalMsMin = std::numeric_limits<double>::max();
    timingEnabled = true;
#endif
}

void ShadowPass::destroyTimingResources()
{
    if (timingPool != VK_NULL_HANDLE)
    {
        vkDestroyQueryPool(vulkanDevice.getDevice(), timingPool, nullptr);
        timingPool = VK_NULL_HANDLE;
    }
    timingPoolSize = 0;
    timingEnabled = false;
    timingPending.fill(false);
}

void ShadowPass::collectTiming(uint32_t frameInFlightIndex)
{
    if (!timingEnabled || frameInFlightIndex >= kFramesInFlight)
        return;
    if (!timingPending[frameInFlightIndex])
        return;
    timingPending[frameInFlightIndex] = false;

    std::array<uint64_t, kTimingQueriesPerFrame> ticks{};
    const uint32_t base = frameInFlightIndex * kTimingQueriesPerFrame;
    // WAIT_BIT 在这里是安全的：这个帧槽的上一轮提交早就过了 timeline 等待点，
    // 结果本来就绪；它只是省掉「没就绪先跳过」的分支。
    const VkResult result = vkGetQueryPoolResults(vulkanDevice.getDevice(), timingPool, base,
                                                  kTimingQueriesPerFrame, sizeof(ticks), ticks.data(),
                                                  sizeof(uint64_t),
                                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    if (result != VK_SUCCESS)
        return;

    double total = 0.0;
    for (uint32_t cascade = 0; cascade < kCascadeCount; ++cascade)
    {
        const uint64_t begin = ticks[cascade * kTimingQueriesPerCascade];
        const uint64_t end = ticks[cascade * kTimingQueriesPerCascade + 1];
        if (end <= begin)
            continue;
        const double ms = static_cast<double>(end - begin) *
                          static_cast<double>(timestampPeriodNs) / 1.0e6;
        lastCascadeMs[cascade] = ms;
        cascadeMsSum[cascade] += ms;
        windowCascadeSum[cascade] += ms;
        total += ms;
    }

    lastTotalMs = total;
    totalMsSum += total;
    windowTotalSum += total;
    ++timingFrameCount;
    ++windowFrames;
    if (timingFrameCount == 1 || total < totalMsMin)
        totalMsMin = total;
    if (timingFrameCount == 1 || total > totalMsMax)
        totalMsMax = total;

    if (windowFrames >= kTimingReportInterval)
    {
        const double inv = 1.0 / static_cast<double>(windowFrames);
        std::printf("[Shadow] timing | cascade0=%.3fms cascade1=%.3fms cascade2=%.3fms "
                    "total=%.3fms | avg(%u frames)\n",
                    windowCascadeSum[0] * inv, windowCascadeSum[1] * inv, windowCascadeSum[2] * inv,
                    windowTotalSum * inv, windowFrames);
        windowCascadeSum.fill(0.0);
        windowTotalSum = 0.0;
        windowFrames = 0;
    }
}

void ShadowPass::reportTimingSummary()
{
    if (!timingEnabled)
        return;

    // 最后几帧的样本还没轮到「下一轮同槽」去收集，先等 GPU 停下再读干净。
    vkDeviceWaitIdle(vulkanDevice.getDevice());
    for (uint32_t slot = 0; slot < kFramesInFlight; ++slot)
        collectTiming(slot);

    if (timingFrameCount == 0)
    {
        std::printf("[Shadow] timing summary | frames=0（没有样本：阴影被关掉了？）\n");
        return;
    }

    const double inv = 1.0 / static_cast<double>(timingFrameCount);
    std::printf("[Shadow] timing summary | frames=%llu | cascade0=%.3fms cascade1=%.3fms "
                "cascade2=%.3fms total=%.3fms | min=%.3fms max=%.3fms\n",
                static_cast<unsigned long long>(timingFrameCount),
                cascadeMsSum[0] * inv, cascadeMsSum[1] * inv, cascadeMsSum[2] * inv,
                totalMsSum * inv, totalMsMin, totalMsMax);
}

namespace
{
    // 投影者身份：变换的 16 个 float 逐位混进一个 64 位哈希，再叠上 alpha 模式。
    // 任何一个变了就说明这个投影者这一帧的阴影内容可能变了。
    // P4-4c：外部实例的投影者身份与 ECS 分两个命名空间 —— ECS 用「实体号 x 64 + 子网格号」，
    // 外部实例用最高位打底 + 实例下标，两者不会撞。
    constexpr uint32_t kExternalCasterIdBase = 0x80000000u;

    uint64_t casterVersionHash(const glm::mat4& matrix, bool alphaMasked, float alphaCutoff)
    {
        uint64_t hash = 1469598103934665603ull;
        for (int i = 0; i < 16; ++i)
        {
            uint32_t bits = 0;
            std::memcpy(&bits, &matrix[i / 4][i % 4], sizeof(bits));
            hash ^= static_cast<uint64_t>(bits);
            hash *= 1099511628211ull;
        }
        if (alphaMasked)
            hash ^= 0x9e3779b97f4a7c15ull;
        hash ^= static_cast<uint64_t>(static_cast<int32_t>(alphaCutoff * 1000.0f)) << 32;
        return hash;
    }
}

void ShadowPass::recordVirtualShadowPages(VkCommandBuffer cmd, FrameInfo& frameInfo)
{
    VirtualShadowMap& map = *virtualShadowMap;
    entt::registry& registry = frameInfo.registry;

    // 一个投影者的一次绘制需要的东西：模型（顶点/索引缓冲）、子网格、实例矩阵。
    struct PageCaster
    {
        const Model* model = nullptr;
        const SubMesh* subMesh = nullptr;
        glm::mat4 instanceMatrix{ 1.0f };
    };

    std::vector<PageCaster> pageCasters;
    std::vector<VirtualShadowMap::CasterBounds> bounds;

    for (auto [entity, mesh] : registry.view<MeshComponent>().each())
    {
        if (!mesh.model)
            continue;
        const auto* world = registry.try_get<WorldTransformComponent>(entity);
        if (world == nullptr || !world->valid)
            continue;
        const auto* tag = registry.try_get<RenderTagComponent>(entity);
        if (tag != nullptr && (tag->isSkybox || tag->isSkyGeometry))
            continue;

        const auto& subMeshes = mesh.model->getSubMeshes();
        for (uint32_t index = 0; index < static_cast<uint32_t>(subMeshes.size()); ++index)
        {
            const SubMesh& subMesh = subMeshes[index];
            if (subMesh.indexCount == 0u)
                continue;

            glm::vec3 localMin = mesh.model->getBoundsMin();
            glm::vec3 localMax = mesh.model->getBoundsMax();
            if (subMesh.hasBounds)
            {
                localMin = subMesh.boundsMin;
                localMax = subMesh.boundsMax;
            }
            else if (subMesh.node != kNoModelNode)
            {
                glm::vec3 nodeMin(0.0f);
                glm::vec3 nodeMax(0.0f);
                if (mesh.model->getNodeBounds(subMesh.node, nodeMin, nodeMax))
                {
                    localMin = nodeMin;
                    localMax = nodeMax;
                }
            }

            const glm::mat4 instanceMatrix = (subMesh.node == kNoModelNode)
                ? world->matrix
                : world->matrix * mesh.model->getNodeWorldMatrix(subMesh.node);

            glm::vec3 worldMin(std::numeric_limits<float>::max());
            glm::vec3 worldMax(-std::numeric_limits<float>::max());
            for (int corner = 0; corner < 8; ++corner)
            {
                const glm::vec3 local((corner & 1) != 0 ? localMax.x : localMin.x,
                                      (corner & 2) != 0 ? localMax.y : localMin.y,
                                      (corner & 4) != 0 ? localMax.z : localMin.z);
                const glm::vec3 world = glm::vec3(instanceMatrix * glm::vec4(local, 1.0f));
                worldMin = glm::min(worldMin, world);
                worldMax = glm::max(worldMax, world);
            }

            VirtualShadowMap::CasterBounds caster;
            caster.id = static_cast<uint32_t>(entity) * 64u + index;
            caster.version = casterVersionHash(instanceMatrix, subMesh.alphaMasked, subMesh.alphaCutoff);
            caster.center = (worldMin + worldMax) * 0.5f;
            caster.halfExtent = (worldMax - worldMin) * 0.5f;
            bounds.push_back(caster);

            PageCaster draw;
            draw.model = mesh.model.get();
            draw.subMesh = &subMesh;
            draw.instanceMatrix = instanceMatrix;
            pageCasters.push_back(draw);
        }
    }

    // P4-4c：外部实例（--cube-field / 粒子 / 体素块）没有 ECS 实体，页标记与图集绘制只能从
    // SceneGpuBatch 的实例表取。它们的变换每帧都可能不同，版本哈希自然跟着变 —— 立方体阵列
    // 一动画就把覆盖到的页全部标脏，这正是页失效判据「投影者变了」的预期行为。
    if (sceneGpuBatch != nullptr)
    {
        const std::vector<SceneGpuBatch::ExternalInstance>& externals = sceneGpuBatch->getExternalInstances();
        for (uint32_t externalIndex = 0; externalIndex < static_cast<uint32_t>(externals.size()); ++externalIndex)
        {
            const SceneGpuBatch::ExternalInstance& external = externals[externalIndex];
            const Model* model = external.model;
            if (model == nullptr || model->getIndexCount() == 0u)
                continue;
            const std::vector<SubMesh>& subMeshes = model->getSubMeshes();
            if (external.subMeshIndex >= static_cast<uint32_t>(subMeshes.size()))
                continue;
            const SubMesh& subMesh = subMeshes[external.subMeshIndex];
            if (subMesh.indexCount == 0u || subMesh.isTerrainChunk)
                continue;

            glm::vec3 localMin = model->getBoundsMin();
            glm::vec3 localMax = model->getBoundsMax();
            if (subMesh.hasBounds)
            {
                localMin = subMesh.boundsMin;
                localMax = subMesh.boundsMax;
            }
            else if (subMesh.node != kNoModelNode)
            {
                glm::vec3 nodeMin(0.0f);
                glm::vec3 nodeMax(0.0f);
                if (model->getNodeBounds(subMesh.node, nodeMin, nodeMax))
                {
                    localMin = nodeMin;
                    localMax = nodeMax;
                }
            }

            // 这条路径绑的是模型自己的顶点/索引缓冲，节点局部变换必须乘进实例矩阵；
            // SceneGpuBatch 的合并批次则是把节点变换烘进合并顶点、实例矩阵只放外部变换。
            const glm::mat4 instanceMatrix = (subMesh.node == kNoModelNode)
                ? external.transform
                : external.transform * model->getNodeWorldMatrix(subMesh.node);

            glm::vec3 worldMin(std::numeric_limits<float>::max());
            glm::vec3 worldMax(std::numeric_limits<float>::lowest());
            for (int corner = 0; corner < 8; ++corner)
            {
                const glm::vec3 local((corner & 1) != 0 ? localMax.x : localMin.x,
                                      (corner & 2) != 0 ? localMax.y : localMin.y,
                                      (corner & 4) != 0 ? localMax.z : localMin.z);
                const glm::vec3 world = glm::vec3(instanceMatrix * glm::vec4(local, 1.0f));
                worldMin = glm::min(worldMin, world);
                worldMax = glm::max(worldMax, world);
            }

            VirtualShadowMap::CasterBounds caster;
            caster.id = kExternalCasterIdBase + externalIndex;
            caster.version = casterVersionHash(instanceMatrix, subMesh.alphaMasked, subMesh.alphaCutoff);
            caster.center = (worldMin + worldMax) * 0.5f;
            caster.halfExtent = (worldMax - worldMin) * 0.5f;
            bounds.push_back(caster);

            PageCaster draw;
            draw.model = model;
            draw.subMesh = &subMesh;
            draw.instanceMatrix = instanceMatrix;
            pageCasters.push_back(draw);
        }
    }

    const glm::vec3 lightDirection = frameInfo.settings.directionalLightDir;
    map.markPages(lightDirection, bounds);

    const VirtualShadowMap::PageMarkStats& marks = map.getPageMarkStats();
    ++vsmDrawFrames;
    if (marks.dirtyPages == 0u)
    {
        // 稳态：一页都没变，所以这里一条命令都不发。VSM 相对 CSM 的全部收益都出自这一行。
        ++vsmSkipFrames;
        return;
    }

    // ---- 逐页分桶：CSR（计数 -> 前缀和 -> 填充），一页一份投影者下标列表 ----
    constexpr uint32_t kPages = VirtualShadowMap::kPageTableEntries;
    const uint32_t levels = VirtualShadowMap::kClipmapLevels;
    const size_t cells = static_cast<size_t>(levels) * kPages;
    pageCellCounts.assign(cells, 0u);

    for (size_t caster = 0; caster < bounds.size(); ++caster)
    {
        for (uint32_t level = 0; level < levels; ++level)
        {
            uint32_t minX = 0, minY = 0, maxX = 0, maxY = 0;
            if (!VirtualShadowMap::pageRangeForBounds(map.getClipmap(level), lightDirection,
                                                     bounds[caster].center, bounds[caster].halfExtent,
                                                     minX, minY, maxX, maxY))
                continue;
            for (uint32_t y = minY; y <= maxY; ++y)
                for (uint32_t x = minX; x <= maxX; ++x)
                    ++pageCellCounts[static_cast<size_t>(level) * kPages +
                                     VirtualShadowMap::pageTableIndex(x, y)];
        }
    }

    pageCellOffsets.assign(cells + 1u, 0u);
    for (size_t cell = 0; cell < cells; ++cell)
        pageCellOffsets[cell + 1u] = pageCellOffsets[cell] + pageCellCounts[cell];
    pageCellItems.assign(pageCellOffsets[cells], 0u);

    // 复用 counts 当写指针（先备份每格起点，用 offsets 回填）。
    std::vector<uint32_t> writeCursor(pageCellOffsets.begin(), pageCellOffsets.end());
    for (size_t caster = 0; caster < bounds.size(); ++caster)
    {
        for (uint32_t level = 0; level < levels; ++level)
        {
            uint32_t minX = 0, minY = 0, maxX = 0, maxY = 0;
            if (!VirtualShadowMap::pageRangeForBounds(map.getClipmap(level), lightDirection,
                                                     bounds[caster].center, bounds[caster].halfExtent,
                                                     minX, minY, maxX, maxY))
                continue;
            for (uint32_t y = minY; y <= maxY; ++y)
            {
                for (uint32_t x = minX; x <= maxX; ++x)
                {
                    const size_t cell = static_cast<size_t>(level) * kPages +
                                        VirtualShadowMap::pageTableIndex(x, y);
                    pageCellItems[writeCursor[cell]++] = static_cast<uint32_t>(caster);
                }
            }
        }
    }

    // ---- 图集从上一帧的采样布局过渡到深度附件（第一次是 UNDEFINED）----
    {
        VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        // P4-6：上一帧末尾已经把它转成 SHADER_READ_ONLY（光照 Pass 要采样），
        // 所以这一帧进来时它在采样布局，不是深度附件布局。
        barrier.oldLayout = vsmAtlasReadable ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                             : VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = map.getDepthAtlas();
        barrier.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
        barrier.srcAccessMask = vsmAtlasReadable ? VK_ACCESS_SHADER_READ_BIT : 0;
        barrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,
                             vsmAtlasReadable ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                              : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &barrier);
    }

    const bool fullClear = marks.dirtyPages >= marks.livePages;
    VkRenderingAttachmentInfo depthAttachment{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    depthAttachment.imageView = map.getDepthView();
    depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depthAttachment.loadOp = fullClear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depthAttachment.clearValue.depthStencil = { 1.0f, 0 };

    VkRenderingInfo renderingInfo{ VK_STRUCTURE_TYPE_RENDERING_INFO };
    renderingInfo.renderArea.offset = { 0, 0 };
    renderingInfo.renderArea.extent = { VirtualShadowMap::kAtlasResolution,
                                        VirtualShadowMap::kAtlasResolution };
    renderingInfo.layerCount = 1;
    renderingInfo.colorAttachmentCount = 0;
    renderingInfo.pDepthAttachment = &depthAttachment;
    vkCmdBeginRendering(cmd, &renderingInfo);

    pipeline->bind(cmd);

    uint32_t levelDrawnPages[VirtualShadowMap::kClipmapLevels] = { 0u, 0u, 0u, 0u };
    uint64_t drawnPages = 0;
    uint64_t drawCalls = 0;

    uint32_t fastLevels = 0;

    for (uint32_t level = 0; level < levels; ++level)
    {
        const VirtualShadowMap::ClipmapLevel& clipmap = map.getClipmap(level);
        const uint32_t levelDirty = map.getDirtyPageCount(level);
        if (levelDirty == 0u)
            continue;

        if (levelDirty >= VirtualShadowMap::kPageTableEntries)
        {
            // 整级都脏（光源转了、或者这一级跟着相机滚过一页）：这一级的 32x32 页在图集里
            // 是一块连续的 4096x4096 矩形，所以一条全级绘制就够 —— 每个投影者只发一次。
            uint32_t blockX = 0;
            uint32_t blockY = 0;
            VirtualShadowMap::levelAtlasOrigin(level, blockX, blockY);
            VkViewport viewport{ static_cast<float>(blockX), static_cast<float>(blockY),
                                  static_cast<float>(VirtualShadowMap::kAtlasBlockSize),
                                  static_cast<float>(VirtualShadowMap::kAtlasBlockSize), 0.0f, 1.0f };
            VkRect2D scissor{ { static_cast<int32_t>(blockX), static_cast<int32_t>(blockY) },
                              { VirtualShadowMap::kAtlasBlockSize, VirtualShadowMap::kAtlasBlockSize } };
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &scissor);

            const Model* boundModel = nullptr;
            for (size_t caster = 0; caster < bounds.size(); ++caster)
            {
                uint32_t minX = 0, minY = 0, maxX = 0, maxY = 0;
                if (!VirtualShadowMap::pageRangeForBounds(clipmap, lightDirection,
                                                          bounds[caster].center, bounds[caster].halfExtent,
                                                          minX, minY, maxX, maxY))
                    continue;
                const PageCaster& draw = pageCasters[caster];
                if (draw.model != boundModel)
                {
                    draw.model->bind(cmd);
                    boundModel = draw.model;
                }
                PushData push{ draw.instanceMatrix, clipmap.lightViewProjection };
                vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                                   sizeof(PushData), &push);
                draw.model->drawSubMesh(cmd, *draw.subMesh);
                ++drawCalls;
            }
            ++fastLevels;
            drawnPages += VirtualShadowMap::kPageTableEntries;
            levelDrawnPages[level] = VirtualShadowMap::kPageTableEntries;
            continue;
        }

        for (uint32_t pageY = 0; pageY < VirtualShadowMap::kPageTableAxis; ++pageY)
        {
            for (uint32_t pageX = 0; pageX < VirtualShadowMap::kPageTableAxis; ++pageX)
            {
                if (!map.isPageDirty(level, pageX, pageY))
                    continue;
                const uint32_t pageIndex = VirtualShadowMap::pageTableIndex(pageX, pageY);
                const uint32_t globalPage = level * VirtualShadowMap::kPageTableEntries + pageIndex;
                const size_t cell = static_cast<size_t>(level) * kPages + pageIndex;
                const uint32_t begin = pageCellOffsets[cell];
                const uint32_t count = pageCellOffsets[cell + 1u] - begin;
                if (count == 0u)
                    continue;   // 这一页没有投影者：脏了也只是清成 1.0，跳过

                const uint32_t originX = VirtualShadowMap::pageOriginX(globalPage);
                const uint32_t originY = VirtualShadowMap::pageOriginY(globalPage);
                VkViewport viewport{ static_cast<float>(originX), static_cast<float>(originY),
                                     static_cast<float>(VirtualShadowMap::kPageSize),
                                     static_cast<float>(VirtualShadowMap::kPageSize), 0.0f, 1.0f };
                VkRect2D scissor{ { static_cast<int32_t>(originX), static_cast<int32_t>(originY) },
                                  { VirtualShadowMap::kPageSize, VirtualShadowMap::kPageSize } };
                vkCmdSetViewport(cmd, 0, 1, &viewport);
                vkCmdSetScissor(cmd, 0, 1, &scissor);

                const glm::mat4 pageViewProjection =
                    VirtualShadowMap::pageViewProjection(clipmap, pageX, pageY);

                const Model* boundModel = nullptr;
                for (uint32_t i = 0; i < count; ++i)
                {
                    const PageCaster& caster = pageCasters[pageCellItems[begin + i]];
                    if (caster.model != boundModel)
                    {
                        caster.model->bind(cmd);
                        boundModel = caster.model;
                    }
                    PushData push{ caster.instanceMatrix, pageViewProjection };
                    vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                                       sizeof(PushData), &push);
                    caster.model->drawSubMesh(cmd, *caster.subMesh);
                    ++drawCalls;
                }
                ++drawnPages;
                ++levelDrawnPages[level];
            }
        }
    }

    vkCmdEndRendering(cmd);

    // P4-6：画完立刻转成可采样 —— 同一帧稍后的光照 Pass 就要读它。
    // （CSM 那条路是在几何 Pass 之后统一转，这里 VSM 自己管自己的布局。）
    {
        VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        barrier.oldLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = map.getDepthAtlas();
        barrier.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
        barrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &barrier);
    }
    vsmAtlasReadable = true;
    vsmDrawnPages += drawnPages;
    vsmDrawCalls += drawCalls;

    if ((vsmDrawFrames % 60ull) == 1ull)
    {
        std::string perLevel;
        for (uint32_t level = 0; level < VirtualShadowMap::kClipmapLevels; ++level)
        {
            char item[32] = {};
            std::snprintf(item, sizeof(item), " level%u=%u", level, levelDrawnPages[level]);
            perLevel += item;
        }
        std::printf("[VSM] draw | frame=%llu dirty=%u/%u fullClear=%d pages=%llu draws=%llu fast=%u |%s | skippedFrames=%llu\n",
                    static_cast<unsigned long long>(vsmDrawFrames), marks.dirtyPages, marks.livePages,
                    fullClear ? 1 : 0, static_cast<unsigned long long>(drawnPages),
                    static_cast<unsigned long long>(drawCalls), fastLevels, perLevel.c_str(),
                    static_cast<unsigned long long>(vsmSkipFrames));
    }
}

void ShadowPass::recordCascade(VkCommandBuffer cmd, uint32_t cascadeIndex, uint32_t frameIndex,
                               FrameInfo& frameInfo, bool gpuBatch)
{
    // P4 验收②的计时实验：--no-csm 时这一级联一条命令都不发，留下的时间戳读数
    // 就是「VSM 替代 CSM 后」阴影 Pass 里 CSM 那部分归零后的结果。
    // 画面不正确（76.8 米外没有阴影），只用来取数。
    if (!frameInfo.settings.csmEnabled)
        return;

    Frame& slot = frames[frameIndex];
    const Cascade& cascade = cascades[cascadeIndex];

    {
        VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = slot.image;
        barrier.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, cascadeIndex, 1 };
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &barrier);
    }

    VkRenderingAttachmentInfo depthAttachment{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    depthAttachment.imageView = slot.layerViews[cascadeIndex];
    depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depthAttachment.clearValue.depthStencil = { 1.0f, 0 };

    VkRenderingInfo renderingInfo{ VK_STRUCTURE_TYPE_RENDERING_INFO };
    renderingInfo.renderArea.offset = { 0, 0 };
    renderingInfo.renderArea.extent = { kResolution, kResolution };
    renderingInfo.layerCount = 1;
    renderingInfo.colorAttachmentCount = 0;
    renderingInfo.pDepthAttachment = &depthAttachment;
    vkCmdBeginRendering(cmd, &renderingInfo);

    VkViewport viewport{ 0.0f, 0.0f, static_cast<float>(kResolution),
                         static_cast<float>(kResolution), 0.0f, 1.0f };
    VkRect2D scissor{ { 0, 0 }, { kResolution, kResolution } };
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    pipeline->bind(cmd);

    if (gpuBatch && gpuPipeline != nullptr)
    {
        // 一条 indirect 覆盖合并网格里所有静态子网格；命令里的 firstInstance 已经是
        // 本级联紧凑区间的起点，模型矩阵由顶点着色器从实例表取。
        gpuPipeline->bind(cmd);
        // 只有 GPU 管线的布局里存在 set 3；逐模型管线的布局是 0 个 set。
        VkDescriptorSet instanceSet =
            sceneGpuBatch->getInstanceSet(frameInfo.frameInFlightIndex, kShadowViewBase + cascadeIndex);
        if (instanceSet != VK_NULL_HANDLE)
        {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gpuPipelineLayout, 3, 1,
                                    &instanceSet, 0, nullptr);
        }
        GpuPushData push{ cascade.viewProjection };
        vkCmdPushConstants(cmd, gpuPipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                           sizeof(GpuPushData), &push);
        sceneGpuBatch->drawMergedIndirect(cmd, frameInfo, kShadowViewBase + cascadeIndex);
        stats.drawCalls += 1;
        // 后面的地形/体素/动态物体仍走逐模型管线。
        pipeline->bind(cmd);
    }

    entt::registry& registry = frameInfo.registry;

    const bool arenaReady = terrainMeshArena != nullptr &&
                            terrainMeshArena->getVertexBuffer() != VK_NULL_HANDLE &&
                            terrainMeshArena->getIndexBuffer() != VK_NULL_HANDLE;

    // ---- A5：地形瓦片（四叉树 LOD）按当前级联的光空间视锥剔除后绘制 ----
    if (terrainTiles != nullptr && terrainTiles->isReady())
    {
        const glm::mat4& terrainWorld = terrainTiles->getTerrainWorldMatrix();
        terrainTiles->gatherVisible(cascade.viewProjection * terrainWorld, terrainTileVisible);
        if (!terrainTileVisible.empty())
        {
            tiny::statecache::bindVertexBuffer(cmd, terrainTiles->getVertexBuffer(), 0);
            vkCmdBindIndexBuffer(cmd, terrainTiles->getIndexBuffer(), 0, VK_INDEX_TYPE_UINT32);
            PushData push{ terrainWorld, cascade.viewProjection };
            vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                               sizeof(PushData), &push);
            const auto& tiles = terrainTiles->getTiles();
            for (uint32_t index : terrainTileVisible)
            {
                const TerrainTileSystem::TileInfo& tile = tiles[index];
                if (tile.indexCount == 0u)
                    continue;
                vkCmdDrawIndexed(cmd, tile.indexCount, 1, tile.firstIndex, tile.baseVertex, 0);
                stats.drawCalls += 1;
                stats.triangles += tile.indexCount / 3;
                stats.drewTerrainChunks += 1;
            }
        }
    }
    else
    {
        // ---- 地形 chunk：几何在 arena 里，subMesh 的 firstIndex 是模型内偏移 ----
        if (arenaReady)
        {
            bool buffersBound = false;
            for (auto [entity, mesh, terrain] : registry.view<MeshComponent, TerrainComponent>().each())
            {
                if (terrain.arenaVertexBase == 0xFFFFFFFFu || terrain.arenaIndexBase == 0xFFFFFFFFu)
                    continue;
                const auto* world = registry.try_get<WorldTransformComponent>(entity);
                if (world == nullptr || !world->valid || !mesh.model)
                    continue;
                // 阴影投射者不能按相机视锥裁剪：视野外的高处物体同样会把阴影投进画面。
                // 所以这里不做剔除，靠深度测试和 4096² 分辨率兜住开销。
                if (!buffersBound)
                {
                    tiny::statecache::bindVertexBuffer(cmd, terrainMeshArena->getVertexBuffer(), 0);
                    vkCmdBindIndexBuffer(cmd, terrainMeshArena->getIndexBuffer(), 0,
                                         VK_INDEX_TYPE_UINT32);
                    buffersBound = true;
                }

                PushData push{ world->matrix, cascade.viewProjection };
                vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                                   sizeof(PushData), &push);

                for (const SubMesh& subMesh : mesh.model->getSubMeshes())
                {
                    // 地形有 LOD 链；阴影只画 LOD 0（4096² 下细节差不出来，且省一半三角形）。
                    if (!subMesh.isTerrainChunk || subMesh.terrainLod != 0u || subMesh.indexCount == 0u)
                        continue;
                    vkCmdDrawIndexed(cmd, subMesh.indexCount, 1,
                                     subMesh.firstIndex + terrain.arenaIndexBase,
                                     static_cast<int32_t>(terrain.arenaVertexBase), 0);
                    stats.drawCalls += 1;
                    stats.triangles += subMesh.indexCount / 3;
                }
                stats.drewTerrainChunks += 1;
            }
        }
    }

    // ---- 普通网格：每个模型绑一次缓冲 ----
    for (auto [entity, mesh] : registry.view<MeshComponent>().each())
    {
        if (!mesh.model || registry.all_of<TerrainComponent>(entity))
            continue;
        if (const auto* tag = registry.try_get<RenderTagComponent>(entity);
            tag != nullptr && (tag->isSkybox || tag->isSkyGeometry))
            continue;
        const auto* world = registry.try_get<WorldTransformComponent>(entity);
        if (world == nullptr || !world->valid)
            continue;
        // 同上：阴影 pass 不做视锥剔除。

        // V-04：体素几何在共享 arena 里，Model 的 GPU 缓冲已释放。
        const auto* voxel = registry.try_get<VoxelChunkComponent>(entity);
        const bool voxelArenaBacked = voxel != nullptr && arenaReady &&
            voxel->arenaIndexBase != 0xFFFFFFFFu;
        // GPU 批量下已经在那条 indirect 里：判据与 SceneGpuBatch 收集可批实体那段同源，
        // 不再是「静态 + 非体素」的本地近似 —— 两边漂移会静默丢阴影。
        if (gpuBatch && sceneGpuBatch->isEntityBatched(frameInfo, entity))
            continue;
        if (voxelArenaBacked)
        {
            tiny::statecache::bindVertexBuffer(cmd, terrainMeshArena->getVertexBuffer(), 0);
            vkCmdBindIndexBuffer(cmd, terrainMeshArena->getIndexBuffer(), 0,
                                 VK_INDEX_TYPE_UINT32);
        }
        else
        {
            mesh.model->bind(cmd);
        }
        for (const SubMesh& subMesh : mesh.model->getSubMeshes())
        {
            if (subMesh.indexCount == 0u)
                continue;
            // F4 的节点变换在这条路径上也要补：glTF 子网格的几何活在节点局部空间
            // （Sponza 的节点带 0.008 缩放），实例表那条路径在 SceneGpuBatch 里乘过
            // nodeMatrix，这条路径没有实例表，只能逐子网格推。漏了它就会把模型按
            // 原始网格尺寸画到离光源相机几百单位的地方 —— 静默画出一张全错的地图。
            const glm::mat4 instanceMatrix = (voxelArenaBacked || subMesh.node == kNoModelNode)
                ? world->matrix
                : world->matrix * mesh.model->getNodeWorldMatrix(subMesh.node);
            PushData push{ instanceMatrix, cascade.viewProjection };
            vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT, 0,
                               sizeof(PushData), &push);
            if (voxelArenaBacked)
            {
                vkCmdDrawIndexed(cmd, subMesh.indexCount, 1,
                                 subMesh.firstIndex + voxel->arenaIndexBase,
                                 voxel->arenaVertexBase, 0);
            }
            else
            {
                mesh.model->drawSubMesh(cmd, subMesh);
            }
            stats.drawCalls += 1;
            stats.triangles += subMesh.indexCount / 3;
        }
        stats.drewEntities += 1;
    }

    if (vegetationPass != nullptr)
    {
        vegetationPass->recordShadow(cmd, cascade.viewProjection, frameIndex,
                                     stats.drawCalls, stats.triangles);
    }

    vkCmdEndRendering(cmd);

    {
        VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        barrier.oldLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = slot.image;
        barrier.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, cascadeIndex, 1 };
        barrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &barrier);
    }
}

bool ShadowPass::cascadeVisible(const glm::mat4& lightViewProjection, const glm::vec3& minimum,
                                const glm::vec3& maximum)
{
    // 光空间正交裁剪体 vs 世界 AABB。
    //
    // 早先的版本拿"包围盒中心 + 包围球半径"做单点判据，对 Sponza 这种
    // 30x12x18 的大模型会把整栋楼剔掉：它的中心落在近级联之外，但有一半
    // 体积其实在框里。改成把 8 个角点投影到光空间 NDC，取变换后的包围盒
    // 与 [-1,1]x[-1,1]x[0,1] 求交 —— 对 AABB 是保守且正确的判据。
    glm::vec3 ndcMin(std::numeric_limits<float>::max());
    glm::vec3 ndcMax(-std::numeric_limits<float>::max());
    for (int corner = 0; corner < 8; ++corner)
    {
        const glm::vec3 world((corner & 1) ? maximum.x : minimum.x,
                              (corner & 2) ? maximum.y : minimum.y,
                              (corner & 4) ? maximum.z : minimum.z);
        const glm::vec4 clip = lightViewProjection * glm::vec4(world, 1.0f);
        if (clip.w <= 1.0e-5f)
            return true;   // 有一个点在光相机背后，交给硬件裁剪，别在这里冒险
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        ndcMin = glm::min(ndcMin, ndc);
        ndcMax = glm::max(ndcMax, ndc);
    }
    if (ndcMax.x < -1.0f || ndcMin.x > 1.0f)
        return false;
    if (ndcMax.y < -1.0f || ndcMin.y > 1.0f)
        return false;
    if (ndcMax.z < 0.0f || ndcMin.z > 1.0f)
        return false;
    return true;
}

float ShadowPass::contactPenumbraTexels(float worldGap, float texelWorld, float maxTexels) {
    if (texelWorld <= 0.0f)
        return maxTexels;
    // 0.15 与 shaders/shadow_sample.glsl 里的换算率必须一致。
    const float raw = std::max(worldGap, 0.0f) / texelWorld * 0.15f;
    return std::clamp(raw, 1.0f, std::max(maxTexels, 1.0f));
}

bool ShadowPass::selfTest()
{
    // 纯 CPU：拿一个真实形状的相机，验证级联数学本身。
    const glm::mat4 view = glm::lookAt(glm::vec3(0.0f, 5.0f, 20.0f),
                                       glm::vec3(0.0f, 0.0f, 0.0f),
                                       glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 200.0f);
    const CameraIntrinsics intrinsics = extractIntrinsics(projection);

    if (!(intrinsics.farZ > intrinsics.nearZ) || !(intrinsics.tanY > 0.0f))
    {
        std::cerr << "[Shadow] selfTest FAIL | intrinsics " << intrinsics.nearZ << " / "
                  << intrinsics.farZ << " tanY=" << intrinsics.tanY << std::endl;
        return false;
    }

    const glm::vec3 lightDirection = glm::normalize(glm::vec3(-0.35f, -1.0f, -0.25f));
    const std::array<Cascade, kCascadeCount> cascades =
        buildCascades(view, intrinsics, lightDirection, kResolution, ShadowPass::kCascadeCount);

    // 1) split 必须严格递增，且末级不超过 kMaxShadowDistance（否则每级纹素密度暴跌）。
    bool splitsIncrease = true;
    for (uint32_t index = 1; index < kCascadeCount; ++index)
        splitsIncrease = splitsIncrease &&
                         cascades[index].splitDistance > cascades[index - 1].splitDistance;
    const bool lastSplitClamped = cascades[kCascadeCount - 1].splitDistance <= kMaxShadowDistance + 1.0e-3f;

    // 2) 每级联**自己那一段**的 8 个视锥角点投影进光空间后必须都落在裁剪体内
    //    （正交下即 [-1,1]x[-1,1]x[0,1]）。用最后一级的角点去测第一级会必然失败 ——
    //    第一级只覆盖 near..split0，末级远角点本来就在它外面。
    bool cornersInside = true;
    float previousSplit = intrinsics.nearZ;
    for (uint32_t index = 0; index < kCascadeCount; ++index)
    {
        const std::array<glm::vec3, 8> corners =
            frustumCorners(glm::inverse(view), previousSplit,
                           cascades[index].splitDistance, intrinsics.tanX, intrinsics.tanY);
        previousSplit = cascades[index].splitDistance;
        for (const glm::vec3& corner : corners)
        {
            const glm::vec4 clip = cascades[index].viewProjection * glm::vec4(corner, 1.0f);
            if (clip.w <= 1.0e-5f)
            {
                cornersInside = false;
                break;
            }
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            if (ndc.x < -1.02f || ndc.x > 1.02f || ndc.y < -1.02f || ndc.y > 1.02f ||
                ndc.z < -0.02f || ndc.z > 1.02f)
            {
                cornersInside = false;
                break;
            }
        }
    }

    // 3) 视锥剔除：远处一个巨大的球必须被第一级剔掉，原点附近的球必须留下。
    const bool cullHolds = !cascadeVisible(cascades[0].viewProjection,
                                           glm::vec3(400.0f, 0.0f, 400.0f),
                                           glm::vec3(401.0f, 1.0f, 401.0f)) &&
                           cascadeVisible(cascades[0].viewProjection,
                                          glm::vec3(-1.0f, 0.0f, -1.0f),
                                          glm::vec3(1.0f, 2.0f, 1.0f));

    if (!splitsIncrease || !lastSplitClamped || !cornersInside || !cullHolds)
    {
        std::cerr << "[Shadow] selfTest FAIL | splits=" << splitsIncrease
                  << " clamp=" << lastSplitClamped << " corners=" << cornersInside
                  << " cull=" << cullHolds << std::endl;
        return false;
    }

    // P7-3 接触硬化：两条性质必须成立 —— 接触处退化成 1 纹素、远处封顶，且随深度差单调不减。
    // texelWorld 取第 0 级实测值（[VSM] clipmap 那行：texel=1.172mm）。
    const float chTexelWorld = 0.001172f;
    const float chCap = 24.0f;
    const float chGap0 = contactPenumbraTexels(0.0f, chTexelWorld, chCap);
    const float chGap1 = contactPenumbraTexels(0.02f, chTexelWorld, chCap);
    const float chGap2 = contactPenumbraTexels(1.0f, chTexelWorld, chCap);
    if (!(chGap0 <= 1.0001f && chGap1 >= chGap0 && chGap2 >= chGap1
          && std::abs(chGap2 - chCap) < 1e-3f)) {
        std::cerr << "[Shadow] contact hardening FAIL | gap 0/0.02/1.00 m -> " << chGap0 << " / "
                  << chGap1 << " / " << chGap2 << " texel (cap " << chCap << ")" << std::endl;
        return false;
    }
    std::cout << "[Shadow] contact hardening PASS | gap 0/0.02/1.00 m -> " << chGap0 << " / "
              << chGap1 << " / " << chGap2 << " texel (cap " << chCap
              << ", texel=1.17mm)" << std::endl;

    std::cout << "[Shadow] selfTest PASS | cascades=" << kCascadeCount
              << " lastSplit=" << cascades[kCascadeCount - 1].splitDistance
              << " corners inside, culling holds" << std::endl;
    return true;
}
