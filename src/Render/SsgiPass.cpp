#include "Render/SsgiPass.h"
#include "Core/CVar.h"
#include "Core/DescriptorManager.h"
#include "AssetPaths.h"

#include <cstring>
#include <stdexcept>

namespace
{
    // 半分辨率：宽高各取一半，至少 1 像素。
    VkExtent2D halfOf(VkExtent2D e)
    {
        return { e.width > 1 ? e.width / 2 : 1u, e.height > 1 ? e.height / 2 : 1u };
    }
}

SsgiPass::SsgiPass(Device& device, RenderGraph& graph, RenderResources& resources,
                   VkDescriptorSetLayout globalLayout)
    : device(device), renderGraph(graph), resources(resources), globalSetLayout(globalLayout)
{
}

SsgiPass::~SsgiPass()
{
    if (outputSampler != VK_NULL_HANDLE)
    {
        vkDestroySampler(device.getDevice(), outputSampler, nullptr);
        outputSampler = VK_NULL_HANDLE;
    }
    if (pipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
}

VkImageView SsgiPass::getOutputImageView(uint32_t frameInFlightIndex) const
{
    return renderGraph.getView(resources.ssgi[frameInFlightIndex]);
}

void SsgiPass::init()
{
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        if (g_singleFrameTargets && frame > 0)
        {
            resources.ssgi[frame] = resources.ssgi[0];
            continue;
        }

        RenderGraph::TextureDesc desc;
        desc.name = "SSGI.Frame" + std::to_string(frame);
        // 间接光是有颜色的、可以超过 1（彩色墙的渗色），所以走 HDR 格式而不是 R8。
        desc.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        desc.extent = halfOf(renderGraph.getExtent(resources.gbPosition[frame]));
        desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        resources.ssgi[frame] = renderGraph.createTexture(desc);
    }

    // 半分辨率上采样靠它：线性过滤即是 2x2 双线性插值，lighting 用全分辨率 UV 采样即可。
    VkSamplerCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxAnisotropy = 1.0f;
    if (vkCreateSampler(device.getDevice(), &si, nullptr, &outputSampler) != VK_SUCCESS)
        throw std::runtime_error("SsgiPass: 输出采样器创建失败");

    createPipeline();
}

void SsgiPass::createPipeline()
{
    // 只要全局集合（G-Buffer + SSAO 都在里面），参数走 push 常量。
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    push.offset = 0;
    push.size = sizeof(glm::mat4) + 2 * sizeof(glm::vec4);   // 96 B

    VkPipelineLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &globalSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device.getDevice(), &layoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("SsgiPass: pipeline layout 创建失败");

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    config.colorAttachmentFormats = { VK_FORMAT_R16G16B16A16_SFLOAT };
    config.pipelineLayout = pipelineLayout;
    config.bindingDescriptions.clear();
    config.attributeDescriptions.clear();
    config.depthStencilInfo.depthTestEnable = VK_FALSE;
    config.depthStencilInfo.depthWriteEnable = VK_FALSE;

    ssgiPipeline = std::make_unique<Pipeline>(device,
        TINY_SHADER_DIR "fullscreen.vert.spv", TINY_SHADER_DIR "ssgi.frag.spv", config);
}

void SsgiPass::resize(VkExtent2D extent)
{
    const VkExtent2D half = halfOf(extent);
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
        renderGraph.resizeOwnedTexture(resources.ssgi[frame], half);
}

void SsgiPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    const uint32_t frame = frameInfo.frameInFlightIndex;

    auto& cvar = tiny::cvar::Registry::instance();
    const bool enabled = cvar.getBool("r.ssgi.enabled");
    const float strength = static_cast<float>(cvar.getFloat("r.ssgi.strength"));
    const float radius = static_cast<float>(cvar.getFloat("r.ssgi.radius"));

    struct SsgiPush
    {
        glm::mat4 viewProjection{ 1.0f };
        glm::vec4 params{ 0.0f, 0.0f, 12.0f, 0.0f };
        glm::vec4 screen{ 0.0f };
    } push;
    push.viewProjection = frameInfo.projectionMatrix * frameInfo.viewMatrix;
    push.params = glm::vec4(radius, strength, 12.0f, enabled ? 1.0f : 0.0f);
    const VkExtent2D extent = renderGraph.getExtent(resources.ssgi[frame]);
    // 半分辨率目标：把它的尺寸传给着色器（当前只用得上倒数，留 zw 给后续 kernel 归一化）。
    push.screen = glm::vec4(1.0f / static_cast<float>(extent.width),
                            1.0f / static_cast<float>(extent.height),
                            static_cast<float>(extent.width), static_cast<float>(extent.height));

    auto& pass = graph.addGraphicsPass("SSGI");
    pass.read(resources.gbPosition[frame]);
    pass.read(resources.gbNormal[frame]);
    pass.read(resources.gbAlbedo[frame]);
    pass.read(resources.ssao[frame], VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
              VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    pass.writeColor(resources.ssgi[frame], VK_ATTACHMENT_LOAD_OP_DONT_CARE);

    pass.execute([this, &frameInfo, frame, push](VkCommandBuffer cmd) mutable
    {
        ssgiPipeline->bind(cmd);
        VkDescriptorSet globalSet = frameInfo.descriptorManager->getGlobalSet(frame);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &globalSet, 0, nullptr);
        vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    });
}
