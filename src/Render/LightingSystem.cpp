#include "LightingSystem.h"
#include "RHI/CommandUtils.h"
#include "Render/RenderResources.h"   // kHdrSceneFormat
#include "AssetPaths.h"
#include <stdexcept>

LightingSystem::LightingSystem(Device& device, VkDescriptorSetLayout globalSetLayout,
                               VkDescriptorSetLayout skySetLayoutIn)
    : vulkanDevice(device), skySetLayout(skySetLayoutIn)
{
    createPipelineLayout(globalSetLayout, skySetLayout);
    createPipeline();
}

LightingSystem::~LightingSystem()
{
    vkDestroyPipelineLayout(vulkanDevice.getDevice(), pipelineLayout, nullptr);
}

void LightingSystem::createPipelineLayout(VkDescriptorSetLayout globalSetLayout, VkDescriptorSetLayout skySetLayoutIn)
{
    std::vector<VkDescriptorSetLayout> descriptorSetLayouts{ globalSetLayout };
    if (skySetLayoutIn != VK_NULL_HANDLE)
        descriptorSetLayouts.push_back(skySetLayoutIn);

    // P7-2：可见度参数走 32 B push 常量（origin + voxelSize + res + enable + strength），
    // 避免为一个 float4x2 再开一个 UBO 描述符。
    VkPushConstantRange skyPush{};
    skyPush.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    skyPush.offset = 0;
    skyPush.size = 32;

    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = static_cast<uint32_t>(descriptorSetLayouts.size());
    pipelineLayoutInfo.pSetLayouts = descriptorSetLayouts.data();
    if (skySetLayoutIn != VK_NULL_HANDLE)
    {
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &skyPush;
    }

    if (vkCreatePipelineLayout(vulkanDevice.getDevice(), &pipelineLayoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("LightingSystem: pipeline layout failed!");
}

void LightingSystem::createPipeline()
{
    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    // D-2：光照的输出不再是交换链，而是线性 HDR 中间目标。
    // 格式必须和 LightingPass 里 createTexture 给的完全一致，
    // 否则管线与附件的格式不匹配（验证层会直接报 VUID 错误）。
    config.colorAttachmentFormats = { kHdrSceneFormat };
    config.pipelineLayout = pipelineLayout;
    config.colorBlendInfo.attachmentCount = 1;
    config.colorBlendInfo.pAttachments = config.colorBlendAttachments.data();
    config.depthStencilInfo.depthTestEnable = VK_FALSE;
    config.depthStencilInfo.depthWriteEnable = VK_FALSE;
    config.bindingDescriptions.clear();
    config.attributeDescriptions.clear();

    lightingPipeline = std::make_unique<Pipeline>(vulkanDevice,
        TINY_SHADER_DIR "lighting.vert.spv", TINY_SHADER_DIR "lighting.frag.spv", config);
}

void LightingSystem::render(VkCommandBuffer commandBuffer, FrameInfo& frameInfo)
{
    (void)frameInfo;
    // 必须使用传入的命令缓冲：平面反射会在同一个主命令缓冲里插入第二遍光照，
    // 如果用 frameInfo.commandBuffer，内层调用依旧画到主目标上。
    lightingPipeline->bind(commandBuffer);
    vkCmdDraw(commandBuffer, 3, 1, 0, 0);
}