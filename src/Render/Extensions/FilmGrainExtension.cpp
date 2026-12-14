#include "Render/Extensions/FilmGrainExtension.h"

#include "AssetPaths.h"   // TINY_SHADER_DIR
#include "Core/CVar.h"
#include "Render/RenderResources.h"

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace tiny::viewext
{

namespace
{
// 引擎里所有 HDR 中间目标都用这个格式，扩展自建目标必须与它一致，
// 否则 Present 的 tonemap 与前一步的数值范围会对不上。
constexpr VkFormat kGrainFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

struct GrainPush
{
    float strength;
    float frame;
    float resolutionX;
    float resolutionY;
};

float readStrength()
{
    const float value = static_cast<float>(
        tiny::cvar::Registry::instance().getFloat("r.ext.grain.strength"));
    return std::fmin(std::fmax(value, 0.0f), 0.5f);
}
} // namespace

FilmGrainExtension::FilmGrainExtension(Device& device, RenderGraph& graph, RenderResources& resources)
    : device(device), renderGraph(graph), resources(resources)
{
}

FilmGrainExtension::~FilmGrainExtension()
{
    // unique_ptr<Pipeline> 的析构会调 vkDestroyPipeline —— 那时设备已经销毁（同一个坑，
    // 这次是从成员析构里踩到的）。故意把这块显存放掉：进程退出前由驱动回收。
    (void)pipeline.release();
    // 不在这里 destroyResources()：扩展由 FirstApp 的 viewExtensions 持有，
    // 它比 Device 活得久 —— 在这里调 vkDestroy* 是在销毁过的设备上调用（实测 exit code
    // 0xC0000005 访问冲突）。Vulkan 对象随设备一起回收；只有窗口尺寸变化时才重建，
    // 那条路径由 insertPass 里的 destroyResources() 负责，那时设备还活着。
}

void FilmGrainExtension::shutdown()
{
    // 析构里只 release() 不释放（那时设备已经没了）；真正的释放点在这里。
    destroyResources();
    pipeline.reset();
}

void FilmGrainExtension::init(ExtensionRegistry& registry)
{
    registry.subscribePostProcess(name(), Stage::BeforePresent,
        [this](RenderGraph& graph, RenderGraphBlackboard& blackboard)
        {
            insertPass(graph, blackboard);
        }, 0, "film grain");
}

void FilmGrainExtension::setupView(ViewInfo& view)
{
    viewportExtent = view.extent;
}

void FilmGrainExtension::createResources(VkExtent2D viewport)
{
    if (viewport.width == 0 || viewport.height == 0)
        return;

    viewportExtent = viewport;
    createdExtent = viewport;

    VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxAnisotropy = 1.0f;
    if (vkCreateSampler(device.getDevice(), &samplerInfo, nullptr, &sampler) != VK_SUCCESS)
        throw std::runtime_error("FilmGrainExtension: sampler creation failed");

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    layoutInfo.bindingCount = 1;
    layoutInfo.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(device.getDevice(), &layoutInfo, nullptr, &setLayout) != VK_SUCCESS)
        throw std::runtime_error("FilmGrainExtension: descriptor set layout creation failed");

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSize.descriptorCount = kFramesInFlight;

    VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    poolInfo.maxSets = kFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(device.getDevice(), &poolInfo, nullptr, &pool) != VK_SUCCESS)
        throw std::runtime_error("FilmGrainExtension: descriptor pool creation failed");

    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    range.offset = 0;
    range.size = sizeof(GrainPush);

    VkPipelineLayoutCreateInfo pipelineLayoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &setLayout;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device.getDevice(), &pipelineLayoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("FilmGrainExtension: pipeline layout creation failed");

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, viewport.width, viewport.height);
    config.colorAttachmentFormats = { kGrainFormat };
    config.bindingDescriptions.clear();
    config.attributeDescriptions.clear();
    config.depthStencilInfo.depthTestEnable = VK_FALSE;
    config.depthStencilInfo.depthWriteEnable = VK_FALSE;
    config.pipelineLayout = pipelineLayout;
    pipeline = std::make_unique<Pipeline>(device,
        TINY_SHADER_DIR "fullscreen.vert.spv",
        TINY_SHADER_DIR "film_grain.frag.spv", config);

    // 每 frame slot 一张输出目标：两个 slot 的 Pass 可以同时在飞。
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        RenderGraph::TextureDesc desc;
        desc.name = "Ext.FilmGrain.Frame" + std::to_string(frame);
        desc.format = kGrainFormat;
        desc.extent = viewport;
        desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        targets[frame] = renderGraph.createTexture(desc);
    }

    created = true;
    std::printf("[viewext] film-grain resources created | %ux%u | targets=%u\n",
        viewport.width, viewport.height, static_cast<uint32_t>(kFramesInFlight));
}

void FilmGrainExtension::destroyResources()
{
    for (auto& target : targets)
    {
        if (target.valid())
        {
            // 目标由 RenderGraph 持有；扩展只放弃句柄（图在销毁时统一释放图像）。
            target = RenderGraph::TextureHandle{};
        }
    }
    if (pipeline)
    {
        pipeline.reset();
    }
    if (pipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    if (pool != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorPool(device.getDevice(), pool, nullptr);
        pool = VK_NULL_HANDLE;
    }
    if (setLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(device.getDevice(), setLayout, nullptr);
        setLayout = VK_NULL_HANDLE;
    }
    if (sampler != VK_NULL_HANDLE)
    {
        vkDestroySampler(device.getDevice(), sampler, nullptr);
        sampler = VK_NULL_HANDLE;
    }
    created = false;
}

void FilmGrainExtension::insertPass(RenderGraph& graph, RenderGraphBlackboard& blackboard)
{
    // 关闭时不插 Pass，Present 也就不置换输入 —— 画面与没有这个扩展时逐字节一致。
    if (!tiny::cvar::Registry::instance().getBool("r.ext.grain"))
        return;

    // 第一帧（或窗口尺寸变了）才建资源：extent 只有 setupView 知道，延迟到订阅里建。
    if (viewportExtent.width == 0 || viewportExtent.height == 0)
        return;
    if (created && (viewportExtent.width != createdExtent.width ||
                   viewportExtent.height != createdExtent.height))
    {
        destroyResources();
    }
    if (!created)
    {
        createResources(viewportExtent);
    }

    const uint32_t frame = graph.frameSlot();
    if (frame >= kFramesInFlight || !targets[frame].valid())
        return;

    VkDescriptorImageInfo imageInfo{};
    imageInfo.sampler = sampler;
    imageInfo.imageView = graph.getView(resources.taaOutput[frame]);
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &imageInfo;

    if (!sets[frame])
    {
        VkDescriptorSetAllocateInfo allocateInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        allocateInfo.descriptorPool = pool;
        allocateInfo.descriptorSetCount = 1;
        allocateInfo.pSetLayouts = &setLayout;
        if (vkAllocateDescriptorSets(device.getDevice(), &allocateInfo, &sets[frame]) != VK_SUCCESS)
            throw std::runtime_error("FilmGrainExtension: descriptor set allocation failed");
    }
    write.dstSet = sets[frame];
    vkUpdateDescriptorSets(device.getDevice(), 1, &write, 0, nullptr);

    auto& pass = graph.addGraphicsPass("ExtFilmGrain");
    pass.read(resources.taaOutput[frame]);
    pass.writeColor(targets[frame], VK_ATTACHMENT_LOAD_OP_DONT_CARE);

    const float strength = readStrength();
    const float frameNumber = static_cast<float>(graph.frameNumber());
    const float width = static_cast<float>(viewportExtent.width);
    const float height = static_cast<float>(viewportExtent.height);
    const VkDescriptorSet set = sets[frame];

    pass.execute([this, set, strength, frameNumber, width, height](VkCommandBuffer cmd)
    {
        pipeline->bind(cmd);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
            0, 1, &set, 0, nullptr);
        GrainPush push{};
        push.strength = strength;
        push.frame = frameNumber;
        push.resolutionX = width;
        push.resolutionY = height;
        vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    });

    // 把「Present 该采样谁」登记到图级黑板：PresentPass 读它，读不到就退回 taaOutput。
    PresentSourceOverride source{};
    source.texture = targets[frame];
    blackboard.set(source);
}

bool FilmGrainExtension::parameters(std::string& report) const
{
    const tiny::cvar::Registry& registry = tiny::cvar::Registry::instance();
    const bool enabled = registry.getBool("r.ext.grain");
    const float strength = readStrength();

    bool ok = true;
    report += "  [ok] 扩展名 film-grain\n";
    report += std::string("  [ok] r.ext.grain = ") + (enabled ? "true" : "false") + "\n";
    if (strength < 0.0f || strength > 0.5f)
    {
        report += "  [FAIL] 颗粒强度必须被夹到 [0, 0.5]\n";
        ok = false;
    }
    else
    {
        report += "  [ok] 颗粒强度被夹到 [0, 0.5]\n";
    }
    if (!created)
        report += "  [ok] 资源尚未创建（关闭时这才是期望状态）\n";
    return ok;
}

} // namespace tiny::viewext
