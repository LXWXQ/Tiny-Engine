#include "Render/Extensions/SkyOcclusionDebugExtension.h"

#include "AssetPaths.h"   // TINY_SHADER_DIR
#include "Core/CVar.h"
#include "Render/DistanceField.h"
#include "Render/RenderResources.h"
#include "Render/SkyOcclusion.h"
#include "Render/SceneDistanceField.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace tiny::viewext
{

namespace
{
constexpr VkFormat kSliceFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

// 切片视图用的是一份「人工装配」的距离体积：地面 + 一堵墙 + 一个球。
// 选择它而不是当前场景，是因为这一步要验证的是「体积在 GPU 上可采样」，
// 不是「场景烘烤对不对」；场景那一层要等光照消费接上之后再加。
constexpr int32_t kBakeResolution = 48;
constexpr float kBakeMaxDistance = 3.0f;
constexpr std::size_t kMaxSceneTriangles = 40000;

struct SlicePush
{
    glm::vec4 originAndVoxelSize;
    glm::vec4 params;
};

std::vector<glm::vec3> makeAssembly()
{
    std::vector<glm::vec3> triangles;

    // 地面：8x8 的方格，从 (-4, 0, -4) 到 (4, 0, 4)。
    const int32_t cells = 8;
    const float step = 8.0f / static_cast<float>(cells);
    for (int32_t z = 0; z < cells; ++z)
    {
        for (int32_t x = 0; x < cells; ++x)
        {
            const float x0 = -4.0f + static_cast<float>(x) * step;
            const float z0 = -4.0f + static_cast<float>(z) * step;
            const float x1 = x0 + step;
            const float z1 = z0 + step;
            triangles.push_back(glm::vec3(x0, 0.0f, z0));
            triangles.push_back(glm::vec3(x1, 0.0f, z0));
            triangles.push_back(glm::vec3(x1, 0.0f, z1));
            triangles.push_back(glm::vec3(x0, 0.0f, z0));
            triangles.push_back(glm::vec3(x1, 0.0f, z1));
            triangles.push_back(glm::vec3(x0, 0.0f, z1));
        }
    }

    // 墙：x = 0.5 的一张 2x2 竖板。
    triangles.push_back(glm::vec3(0.5f, 0.0f, -1.0f));
    triangles.push_back(glm::vec3(0.5f, 2.0f, -1.0f));
    triangles.push_back(glm::vec3(0.5f, 2.0f, 1.0f));
    triangles.push_back(glm::vec3(0.5f, 0.0f, -1.0f));
    triangles.push_back(glm::vec3(0.5f, 2.0f, 1.0f));
    triangles.push_back(glm::vec3(0.5f, 0.0f, 1.0f));

    // 球：半径 0.6，悬在 (-1.6, 1.1, 0.6)。
    const int32_t segments = 32;
    const int32_t rings = 16;
    const glm::vec3 center(-1.6f, 1.1f, 0.6f);
    const float radius = 0.6f;
    const auto point = [&](int32_t ring, int32_t segment) {
        const float theta = (static_cast<float>(ring) / static_cast<float>(rings)) * 3.14159265358979f;
        const float phi = (static_cast<float>(segment) / static_cast<float>(segments)) * 6.28318530717959f;
        return center + glm::vec3(std::sin(theta) * std::cos(phi), std::cos(theta),
                                  std::sin(theta) * std::sin(phi)) * radius;
    };
    for (int32_t ring = 0; ring < rings; ++ring)
    {
        for (int32_t segment = 0; segment < segments; ++segment)
        {
            const glm::vec3 a = point(ring, segment);
            const glm::vec3 b = point(ring + 1, segment);
            const glm::vec3 c = point(ring + 1, segment + 1);
            const glm::vec3 d = point(ring, segment + 1);
            triangles.push_back(a); triangles.push_back(b); triangles.push_back(c);
            triangles.push_back(a); triangles.push_back(c); triangles.push_back(d);
        }
    }
    return triangles;
}
} // namespace

SkyOcclusionDebugExtension::SkyOcclusionDebugExtension(Device& device, RenderGraph& graph, RenderResources& resources)
    : device(device), renderGraph(graph), resources(resources)
{
}

SkyOcclusionDebugExtension::~SkyOcclusionDebugExtension()
{
    // 与 P8-3 的两处教训一致：这个对象比设备活得久，析构里不碰 Vulkan。
    (void)pipeline.release();
}

void SkyOcclusionDebugExtension::init(ExtensionRegistry& registry)
{
    registry.subscribePostProcess(name(), Stage::BeforePresent,
        [this](RenderGraph& graph, RenderGraphBlackboard& blackboard)
        {
            insertPass(graph, blackboard);
        }, 0, "P7 visibility slice");
}

void SkyOcclusionDebugExtension::setupView(ViewInfo& view)
{
    viewportExtent = view.extent;
}

void SkyOcclusionDebugExtension::bakeVolume()
{
    DistanceField field(kBakeResolution);
    const int32_t source = static_cast<int32_t>(tiny::cvar::Registry::instance().getInt("r.p7.volumeSource"));
    const float radius = static_cast<float>(tiny::cvar::Registry::instance().getFloat("r.p7.volumeRadius"));

    std::vector<glm::vec3> assembly = makeAssembly();
    glm::vec3 boundsMin(-4.0f, -0.5f, -4.0f);
    glm::vec3 boundsMax(4.0f, 2.5f, 4.0f);
    if (source >= 1 && scene_ != nullptr)
    {
        tiny::SceneTriangleSoup soup;
        std::string sourceError;
        const glm::vec3 center(0.0f);
        if (tiny::collectSceneTriangles(*scene_, center, radius, kMaxSceneTriangles, soup, sourceError))
        {
            assembly = soup.triangles;
            const glm::vec3 margin(0.25f);
            boundsMin = soup.boundsMin - margin;
            boundsMax = soup.boundsMax + margin;
            std::printf("[p7] scene volume source | entities=%d triangles=%d outside_region=%d truncated=%d radius=%.2f\n",
                static_cast<int32_t>(soup.entities), static_cast<int32_t>(soup.triangles.size() / 3),
                static_cast<int32_t>(soup.trianglesOutsideRegion), soup.truncated ? 1 : 0, static_cast<double>(radius));
        }
        else
        {
            std::fprintf(stderr, "[p7] scene volume source failed (%s); falling back to assembly\n", sourceError.c_str());
        }
    }

    std::string buildError;
    if (!field.build(assembly, boundsMin, boundsMax, buildError, kBakeMaxDistance))
    {
        std::fprintf(stderr, "[p7] visibility volume build failed: %s\n", buildError.c_str());
        return;
    }

    std::vector<float> visibility;
    SkyOcclusion::integrateCpu(field.values(), field.resolution(), field.origin(), field.voxelSize(),
                               kBakeMaxDistance, 24, visibility);
    if (visibility.empty())
        return;

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(visibility.size()) * sizeof(float);
    if (volumeBuffer != VK_NULL_HANDLE && bytes != volumeBytes)
    {
        vmaDestroyBuffer(device.getVmaAllocator(), volumeBuffer, volumeAllocation);
        volumeBuffer = VK_NULL_HANDLE;
        volumeAllocation = VK_NULL_HANDLE;
        volumeMapped = nullptr;
    }
    if (volumeBuffer == VK_NULL_HANDLE)
    {
        VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bufferInfo.size = bytes;
        bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                          VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &allocInfo,
                            &volumeBuffer, &volumeAllocation, &info) != VK_SUCCESS)
        {
            std::fprintf(stderr, "[p7] visibility volume buffer creation failed\n");
            return;
        }
        volumeMapped = info.pMappedData;
        volumeBytes = bytes;
    }
    if (volumeMapped == nullptr)
        return;

    std::memcpy(volumeMapped, visibility.data(), static_cast<size_t>(bytes));
    vmaFlushAllocation(device.getVmaAllocator(), volumeAllocation, 0, bytes);

    volumeResolutionValue = field.resolution();
    origin = field.origin();
    voxelSize = field.voxelSize();
    baked = true;

    float minValue = 1.0f;
    float maxValue = 0.0f;
    for (float value : visibility)
    {
        minValue = std::fmin(minValue, value);
        maxValue = std::fmax(maxValue, value);
    }
    std::printf("[p7] visibility volume | resolution=%d voxel=%.4f triangles=%d visibility=[%.3f, %.3f]\n",
        volumeResolutionValue, static_cast<double>(voxelSize), static_cast<int32_t>(assembly.size() / 3),
        static_cast<double>(minValue), static_cast<double>(maxValue));
}

void SkyOcclusionDebugExtension::createResources(VkExtent2D viewport)
{
    createdExtent = viewport;

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    layoutInfo.bindingCount = 1;
    layoutInfo.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(device.getDevice(), &layoutInfo, nullptr, &setLayout) != VK_SUCCESS)
        throw std::runtime_error("SkyOcclusionDebugExtension: descriptor set layout creation failed");

    VkDescriptorSetLayout dummyLayout = setLayout;
    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSize.descriptorCount = kFramesInFlight;

    VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    poolInfo.maxSets = kFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(device.getDevice(), &poolInfo, nullptr, &pool) != VK_SUCCESS)
        throw std::runtime_error("SkyOcclusionDebugExtension: descriptor pool creation failed");

    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    range.offset = 0;
    range.size = sizeof(SlicePush);

    VkPipelineLayoutCreateInfo pipelineLayoutInfo{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &dummyLayout;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device.getDevice(), &pipelineLayoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("SkyOcclusionDebugExtension: pipeline layout creation failed");

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, viewport.width, viewport.height);
    config.colorAttachmentFormats = { kSliceFormat };
    config.bindingDescriptions.clear();
    config.attributeDescriptions.clear();
    config.depthStencilInfo.depthTestEnable = VK_FALSE;
    config.depthStencilInfo.depthWriteEnable = VK_FALSE;
    config.pipelineLayout = pipelineLayout;
    pipeline = std::make_unique<Pipeline>(device,
        TINY_SHADER_DIR "fullscreen.vert.spv",
        TINY_SHADER_DIR "sky_visibility_slice.frag.spv", config);

    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        RenderGraph::TextureDesc desc;
        desc.name = "P7.VisibilitySlice.Frame" + std::to_string(frame);
        desc.format = kSliceFormat;
        desc.extent = viewport;
        desc.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        targets[frame] = renderGraph.createTexture(desc);
    }

    bakeVolume();
    created = true;
    std::printf("[p7] visibility slice resources created | %ux%u\n", viewport.width, viewport.height);
}

void SkyOcclusionDebugExtension::destroyResources()
{
    for (auto& item : targets)
        item = RenderGraph::TextureHandle{};
    if (pipeline)
        pipeline.reset();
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
    if (volumeBuffer != VK_NULL_HANDLE)
    {
        vmaDestroyBuffer(device.getVmaAllocator(), volumeBuffer, volumeAllocation);
        volumeBuffer = VK_NULL_HANDLE;
        volumeAllocation = VK_NULL_HANDLE;
        volumeMapped = nullptr;
        volumeBytes = 0;
    }
    baked = false;
    created = false;
}

void SkyOcclusionDebugExtension::insertPass(RenderGraph& graph, RenderGraphBlackboard& blackboard)
{
    const int32_t slice = static_cast<int32_t>(tiny::cvar::Registry::instance().getInt("r.p7.visibilitySlice"));
    // 决策 162：光照消费也要这份体积，所以「切片关着但光照在采样」时仍要烘出来，
    // 只是不插调试卷。
    const bool lightingConsumption = tiny::cvar::Registry::instance().getBool("r.p7.skyOcclusion");
    if (slice <= 0 && !lightingConsumption)
        return;
    if (viewportExtent.width == 0 || viewportExtent.height == 0)
        return;
    if (created && (viewportExtent.width != createdExtent.width ||
                    viewportExtent.height != createdExtent.height))
    {
        destroyResources();
    }
    if (!created)
        createResources(viewportExtent);
    if (!baked || volumeBuffer == VK_NULL_HANDLE)
        return;
    if (slice <= 0)
        return;   // 体积已备好给光照采样用，本帧不插调试图。

    const uint32_t frame = graph.frameSlot();
    if (frame >= kFramesInFlight || !targets[frame].valid())
        return;

    VkDescriptorBufferInfo bufferInfo{ volumeBuffer, 0, volumeBytes };
    VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &bufferInfo;

    if (!set)
    {
        VkDescriptorSetAllocateInfo allocateInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        allocateInfo.descriptorPool = pool;
        allocateInfo.descriptorSetCount = 1;
        allocateInfo.pSetLayouts = &setLayout;
        if (vkAllocateDescriptorSets(device.getDevice(), &allocateInfo, &set) != VK_SUCCESS)
            throw std::runtime_error("SkyOcclusionDebugExtension: descriptor set allocation failed");
    }
    write.dstSet = set;
    vkUpdateDescriptorSets(device.getDevice(), 1, &write, 0, nullptr);

    auto& pass = graph.addGraphicsPass("P7VisibilitySlice");
    pass.writeColor(targets[frame], VK_ATTACHMENT_LOAD_OP_DONT_CARE);

    SlicePush push{};
    push.originAndVoxelSize = glm::vec4(origin, voxelSize);
    push.params = glm::vec4(static_cast<float>(volumeResolutionValue), static_cast<float>(slice - 1), 0.5f, 0.0f);
    const VkDescriptorSet descriptor = set;

    pass.execute([this, descriptor, push](VkCommandBuffer cmd)
    {
        pipeline->bind(cmd);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
                                0, 1, &descriptor, 0, nullptr);
        vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    });

    PresentSourceOverride source{};
    source.texture = targets[frame];
    blackboard.set(source);
}

bool SkyOcclusionDebugExtension::parameters(std::string& report) const
{
    const int32_t slice = static_cast<int32_t>(tiny::cvar::Registry::instance().getInt("r.p7.visibilitySlice"));
    const bool ok = volumeResolutionValue > 0 && baked;
    report += "  [ok] 扩展名 p7-visibility-slice\n";
    report += "  [" + std::string(ok ? "ok" : "FAIL") + "] 可见度体积 | resolution=" +
              std::to_string(volumeResolutionValue) + " voxel=" + std::to_string(voxelSize) + "\n";
    report += "  [ok] 切片设置 | r.p7.visibilitySlice=" + std::to_string(slice) + "\n";
    return ok;
}

} // namespace tiny::viewext
