#include "Render/Extensions/SkyOcclusionDebugExtension.h"

#include "AssetPaths.h"   // TINY_SHADER_DIR
#include "Core/CVar.h"
#include "Render/DistanceField.h"
#include "Render/RenderResources.h"
#include "Render/SkyOcclusion.h"
#include "Render/SceneDistanceField.h"
#include "Scene/Scene.h"

#include <chrono>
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
// 决策 164：相机离体积中心超过「半径的一半」才重烘 —— 阈值太小会让一次摇镜
// 每帧都在烘（48³ 一次约 3~5 ms），太大则相机走到边缘才补，遮挡会先空一块。
constexpr float kFollowThreshold = 0.5f;
// 决策 164：质心探测只取少量三角形就够（只要方向对，不需要完整装配）。
constexpr std::size_t kProbeTriangles = 256;

double nowMillis()
{
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double, std::milli>(clock::now().time_since_epoch()).count();
}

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
    (void)gpuIntegrator.release();
    // 决策 170 补：漏掉这一个就是 TD-26 的根因 —— DistanceFieldGpu 的析构会
    // vmaDestroyBuffer，而那时 allocator 已经随 Device 销毁，于是进程在退出时
    // 抛 ACCESS_VIOLATION（0xC0000005），截图与自检都正常、只有退出码非 0，
    // 表现成 Golden.ps1 报 CAPTURE-FAIL。
    (void)gpuField.release();
}

void SkyOcclusionDebugExtension::shutdown()
{
    // 析构里不能碰 Vulkan（那时 allocator 已经没了），只能在这里放。
    destroyResources();
    // 这三个对象的析构会走 vmaDestroyBuffer / vkDestroy*，而析构函数里为了不碰已死的
    // 设备只能 release()（只丢指针、不删对象）。所以真正的释放点必须在这里 ——
    // 漏了就是 p7 组 4 条 CAPTURE-FAIL 的第二处泄漏。
    gpuIntegrator.reset();
    gpuField.reset();
    pipeline.reset();
    if (bakePool != VK_NULL_HANDLE)
    {
        // 烘烤用的命令池也从来没被销毁过。
        vkDestroyCommandPool(device.getDevice(), bakePool, nullptr);
        bakePool = VK_NULL_HANDLE;
    }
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

// 决策 164：GPU 积分。SkyOcclusion::compute 是「全量回读」的参考接口（自带
// vkQueueWaitIdle），一次重烘虽然仍偏重，但比 CPU 积分（48³ 实测 79.65 ms）快一个
// 数量级；重烘本来就被 r.p7.volumeFollowInterval 节流。不回读的常驻 GPU 体积留给下一步。
// 命令池本对象自己建（Renderer 的池拿不到），进程生命周期内不销毁 —— 与本类其它
// Vulkan 对象同一套约定（设备先于本对象销毁，析构里不碰 Vulkan）。
bool SkyOcclusionDebugExtension::ensureBakePool()
{
    if (bakePool != VK_NULL_HANDLE)
        return true;
    const auto families = device.findPhysicalQueueFamilies();
    if (!families.graphicsFamily.has_value())
        return false;
    VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    poolInfo.queueFamilyIndex = families.graphicsFamily.value();
    return vkCreateCommandPool(device.getDevice(), &poolInfo, nullptr, &bakePool) == VK_SUCCESS;
}

bool SkyOcclusionDebugExtension::integrateGpu(const std::vector<float>& values, int32_t resolution,
                                              const glm::vec3& origin, float voxelSize,
                                              std::vector<float>& visibility)
{
    if (gpuIntegrator == nullptr)
    {
        if (!ensureBakePool())
            return false;
        gpuIntegrator = std::make_unique<SkyOcclusion>(device, bakePool);
    }
    std::string integrateError;
    if (!gpuIntegrator->compute(values, resolution, origin, voxelSize,
                                kBakeMaxDistance, 24, visibility, integrateError))
    {
        std::fprintf(stderr, "[p7] GPU integrate failed (%s); falling back to CPU\n", integrateError.c_str());
        return false;
    }
    return true;
}

// 决策 165：SDF 构建搬上 GPU。origin/voxelSize 的算法必须与 DistanceField::build 逐字一致
// （padding = min(0.75 * maxExtent, maxDistance)、voxel = (maxExtent + 2 * padding) / (res - 1)），
// 否则同一份三角形会烘出略微错位的体积，可见度积分跟着整体偏。
bool SkyOcclusionDebugExtension::buildGpu(const std::vector<glm::vec3>& triangles, const glm::vec3& boundsMin,
                                          const glm::vec3& boundsMax, std::vector<float>& values,
                                          glm::vec3& outOrigin, float& outVoxelSize)
{
    if (triangles.empty() || triangles.size() % 3u != 0u)
        return false;
    const glm::vec3 paddedMin = glm::min(boundsMin, boundsMax);
    const glm::vec3 paddedMax = glm::max(boundsMin, boundsMax);
    glm::vec3 diagonal = paddedMax - paddedMin;
    if (diagonal.x <= 0.0f && diagonal.y <= 0.0f && diagonal.z <= 0.0f)
        diagonal = glm::vec3(1.0f);
    const float maxExtent = std::max(diagonal.x, std::max(diagonal.y, diagonal.z));
    const float padding = std::min(0.75f * maxExtent, kBakeMaxDistance);
    outVoxelSize = (maxExtent + 2.0f * padding) / static_cast<float>(kBakeResolution - 1);
    outOrigin = paddedMin - glm::vec3(padding);
    if (!ensureBakePool())
        return false;
    if (gpuField == nullptr)
        gpuField = std::make_unique<DistanceFieldGpu>(device, bakePool);
    std::string buildGpuError;
    if (!gpuField->bake(triangles, kBakeResolution, outOrigin, outVoxelSize, kBakeMaxDistance, buildGpuError))
    {
        std::fprintf(stderr, "[p7] GPU build failed (%s); falling back to CPU\n", buildGpuError.c_str());
        return false;
    }
    values = gpuField->values();
    lastGpuBakeMs = static_cast<float>(gpuField->lastBakeMilliseconds());
    return true;
}

bool SkyOcclusionDebugExtension::bakeVolume(const glm::vec3& center, uint32_t frameSlot)
{
    if (frameSlot >= kFramesInFlight)
        return false;
    const float bakeStart = nowMillis();
    float collectMs = 0.0f;
    float buildMs = 0.0f;
    float integrateMs = 0.0f;

    DistanceField field(kBakeResolution);
    const int32_t source = static_cast<int32_t>(tiny::cvar::Registry::instance().getInt("r.p7.volumeSource"));
    const float radius = static_cast<float>(tiny::cvar::Registry::instance().getFloat("r.p7.volumeRadius"));
    // 决策 164 修正：场景源模式下如果场景还没注入，宁可本帧不烘，也不要偷偷退回装配体 ——
    // 那会烘出一份「不是这个场景」的体积，而且体积和体素尺寸都会静默换掉（0.1330 -> 0.2979）。
    if (source >= 1 && scene_ == nullptr)
        return false;

    std::vector<glm::vec3> assembly = makeAssembly();
    glm::vec3 boundsMin(-4.0f, -0.5f, -4.0f);
    glm::vec3 boundsMax(4.0f, 2.5f, 4.0f);
    if (source >= 1 && scene_ != nullptr)
    {
        const float collectStart = nowMillis();
        tiny::SceneTriangleSoup soup;
        std::string sourceError;
        if (tiny::collectSceneTriangles(*scene_, center, radius, kMaxSceneTriangles, soup, sourceError))
        {
            assembly = soup.triangles;
            const glm::vec3 margin(0.25f);
            boundsMin = soup.boundsMin - margin;
            boundsMax = soup.boundsMax + margin;
            std::printf("[p7] scene volume source | entities=%d triangles=%d outside_region=%d truncated=%d center=(%.2f, %.2f, %.2f) radius=%.2f\n",
                static_cast<int32_t>(soup.entities), static_cast<int32_t>(soup.triangles.size() / 3),
                static_cast<int32_t>(soup.trianglesOutsideRegion), soup.truncated ? 1 : 0,
                static_cast<double>(center.x), static_cast<double>(center.y), static_cast<double>(center.z),
                static_cast<double>(radius));
        }
        else
        {
            // TD #24：跟随模式里收集不到三角形是很正常的一帧（相机暂时在空处），
            // 此时退回装配体会烘出一份「不是这个场景、也不是这个中心」的体积。
            // 直接跳过本轮，保留上一份体积。
            const bool followMode = tiny::cvar::Registry::instance().getBool("r.p7.volumeFollow");
            if (followMode)
                return false;
            std::fprintf(stderr, "[p7] scene volume source failed (%s); falling back to assembly\n", sourceError.c_str());
        }
        collectMs = nowMillis() - collectStart;
    }

    const float buildStart = nowMillis();
    std::string buildError;
    std::vector<float> gpuValues;
    glm::vec3 gpuOrigin(0.0f);
    float gpuVoxelSize = 0.0f;
    const bool buildGpuPath = tiny::cvar::Registry::instance().getInt("r.p7.volumeBuild") != 0;
    const bool buildGpuOk = buildGpuPath && buildGpu(assembly, boundsMin, boundsMax, gpuValues, gpuOrigin, gpuVoxelSize);
    float cpuBuildMs = 0.0f;
    if (!buildGpuOk)
    {
        const float cpuBuildStart = nowMillis();
        const bool cpuOk = field.build(assembly, boundsMin, boundsMax, buildError, kBakeMaxDistance);
        cpuBuildMs = nowMillis() - cpuBuildStart;
        if (!cpuOk)
        {
            std::fprintf(stderr, "[p7] visibility volume build failed: %s\n", buildError.c_str());
            return false;
        }
    }
    const std::vector<float>& distanceValues = buildGpuOk ? gpuValues : field.values();
    const glm::vec3 distanceOrigin = buildGpuOk ? gpuOrigin : field.origin();
    const float distanceVoxelSize = buildGpuOk ? gpuVoxelSize : field.voxelSize();

    buildMs = nowMillis() - buildStart;

    // 临时对账（r.p7.volumeBuildCompare=1）：同一份三角形再走一遍 CPU 参考，逐体素比距离与符号。
    if (buildGpuOk && tiny::cvar::Registry::instance().getInt("r.p7.volumeBuildCompare") != 0)
    {
        DistanceField refField(kBakeResolution);
        std::string refError;
        const float cmpStart = nowMillis();
        if (refField.build(assembly, boundsMin, boundsMax, refError, kBakeMaxDistance))
        {
            const std::size_t count = refField.values().size();
            double maxErr = 0.0, sumErr = 0.0;
            std::size_t signFlip = 0, big = 0, signFlipBig = 0;
            for (std::size_t i = 0; i < count && i < gpuValues.size(); ++i)
            {
                const double cpu = static_cast<double>(refField.values()[i]);
                const double gpu = static_cast<double>(gpuValues[i]);
                const double err = std::abs(cpu - gpu);
                maxErr = std::max(maxErr, err);
                sumErr += err;
                const bool flipped = (cpu < 0.0) != (gpu < 0.0);
                if (flipped) ++signFlip;
                if (err > static_cast<double>(refField.voxelSize())) ++big;
                if (flipped && err > static_cast<double>(refField.voxelSize())) ++signFlipBig;
            }
            std::printf("[p7] build compare | voxels=%zu maxErr=%.4f meanErr=%.4f voxel=%.4f signFlip=%zu (%.3f%%) errGTvoxel=%zu signFlipAndGTvoxel=%zu originDelta=(%.4f, %.4f, %.4f) voxelDelta=%.6f compare=%.1f ms\n",
                count, maxErr, sumErr / static_cast<double>(count), static_cast<double>(refField.voxelSize()),
                signFlip, 100.0 * static_cast<double>(signFlip) / static_cast<double>(count), big, signFlipBig,
                static_cast<double>(refField.origin().x - distanceOrigin.x),
                static_cast<double>(refField.origin().y - distanceOrigin.y),
                static_cast<double>(refField.origin().z - distanceOrigin.z),
                static_cast<double>(refField.voxelSize() - distanceVoxelSize),
                static_cast<double>(nowMillis() - cmpStart));
        }
        else
        {
            std::fprintf(stderr, "[p7] build compare failed: %s\n", refError.c_str());
        }
    }

    const float integrateStart = nowMillis();
    std::vector<float> visibility;
    const bool gpuPath = tiny::cvar::Registry::instance().getInt("r.p7.volumeIntegrate") != 0;
    const bool gpuOk = gpuPath && integrateGpu(distanceValues, kBakeResolution, distanceOrigin, distanceVoxelSize, visibility);
    if (!gpuOk)
        SkyOcclusion::integrateCpu(distanceValues, kBakeResolution, distanceOrigin, distanceVoxelSize,
                                   kBakeMaxDistance, 24, visibility);
    integrateMs = nowMillis() - integrateStart;
    if (visibility.empty())
        return false;

    if (!uploadVisibilityToDevice(visibility))
        return false;

    volumeResolutionValue = kBakeResolution;
    volumeCenter = center;
    origin = distanceOrigin;
    voxelSize = distanceVoxelSize;
    baked = true;

    float minValue = 1.0f;
    float maxValue = 0.0f;
    for (float value : visibility)
    {
        minValue = std::fmin(minValue, value);
        maxValue = std::fmax(maxValue, value);
    }
    std::printf("[p7] visibility volume | slot=%u bboxOrigin=(%.2f, %.2f, %.2f) center=(%.2f, %.2f, %.2f) resolution=%d voxel=%.4f triangles=%d visibility=[%.3f, %.3f] bake=%.2f ms (collect=%.2f build=%.2f integrate=%.2f path=%s gpuBake=%.2f cpuBuild=%.2f)\n",
        static_cast<unsigned>(frameSlot),
        static_cast<double>(origin.x), static_cast<double>(origin.y), static_cast<double>(origin.z),
        static_cast<double>(center.x), static_cast<double>(center.y), static_cast<double>(center.z),
        volumeResolutionValue, static_cast<double>(voxelSize), static_cast<int32_t>(assembly.size() / 3),
        static_cast<double>(minValue), static_cast<double>(maxValue),
        static_cast<double>(nowMillis() - bakeStart), static_cast<double>(collectMs), static_cast<double>(buildMs), static_cast<double>(integrateMs),
        gpuOk ? (buildGpuOk ? "gpu/gpu" : "gpu/cpu") : (buildGpuOk ? "cpu/gpu" : "cpu/cpu"),
        static_cast<double>(lastGpuBakeMs), static_cast<double>(cpuBuildMs));
    return true;
}

void SkyOcclusionDebugExtension::destroyVolumeBuffers()
{
    if (volumeDeviceBuffer != VK_NULL_HANDLE)
    {
        vmaDestroyBuffer(device.getVmaAllocator(), volumeDeviceBuffer, volumeDeviceAllocation);
        volumeDeviceBuffer = VK_NULL_HANDLE;
        volumeDeviceAllocation = VK_NULL_HANDLE;
    }
    if (volumeStagingBuffer != VK_NULL_HANDLE)
    {
        vmaDestroyBuffer(device.getVmaAllocator(), volumeStagingBuffer, volumeStagingAllocation);
        volumeStagingBuffer = VK_NULL_HANDLE;
        volumeStagingAllocation = VK_NULL_HANDLE;
        volumeStagingMapped = nullptr;
    }
    volumeBytes = 0;
    baked = false;
}

// P7-2 余项（决策 211）：staging → device-local 的一次性拷贝。体积重定心才重烘，
// 所以这里用「分配临时命令缓冲 + 提交 + 等空闲」的简单写法，不进每帧热路径。
bool SkyOcclusionDebugExtension::uploadVisibilityToDevice(const std::vector<float>& visibility)
{
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(visibility.size()) * sizeof(float);
    if (!ensureBakePool())
        return false;
    if (bytes != volumeBytes)
        destroyVolumeBuffers();
    if (volumeDeviceBuffer == VK_NULL_HANDLE)
    {
        VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bufferInfo.size = bytes;
        bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &allocInfo,
                            &volumeDeviceBuffer, &volumeDeviceAllocation, nullptr) != VK_SUCCESS)
        {
            std::fprintf(stderr, "[p7] visibility volume device buffer creation failed\n");
            return false;
        }

        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VmaAllocationCreateInfo stagingInfo{};
        stagingInfo.usage = VMA_MEMORY_USAGE_AUTO;
        stagingInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                            VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo stagingAllocInfo{};
        if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &stagingInfo,
                            &volumeStagingBuffer, &volumeStagingAllocation, &stagingAllocInfo) != VK_SUCCESS)
        {
            std::fprintf(stderr, "[p7] visibility volume staging buffer creation failed\n");
            destroyVolumeBuffers();
            return false;
        }
        volumeStagingMapped = stagingAllocInfo.pMappedData;
        volumeBytes = bytes;
    }
    if (volumeStagingMapped == nullptr)
        return false;

    std::memcpy(volumeStagingMapped, visibility.data(), static_cast<size_t>(bytes));
    vmaFlushAllocation(device.getVmaAllocator(), volumeStagingAllocation, 0, bytes);

    VkCommandBufferAllocateInfo cmdAllocInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cmdAllocInfo.commandPool = bakePool;
    cmdAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAllocInfo.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device.getDevice(), &cmdAllocInfo, &cmd) != VK_SUCCESS)
        return false;
    VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &beginInfo);
    VkBufferCopy region{ 0, 0, bytes };
    vkCmdCopyBuffer(cmd, volumeStagingBuffer, volumeDeviceBuffer, 1, &region);
    vkEndCommandBuffer(cmd);

    VkSubmitInfo submitInfo{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cmd;
    const VkResult result = vkQueueSubmit(device.getGraphicsQueue(), 1, &submitInfo, VK_NULL_HANDLE);
    if (result == VK_SUCCESS)
        vkQueueWaitIdle(device.getGraphicsQueue());
    vkFreeCommandBuffers(device.getDevice(), bakePool, 1, &cmd);
    return result == VK_SUCCESS;
}

void SkyOcclusionDebugExtension::perFrameUpdate(Scene* scene, const glm::vec3& cameraPosition, uint32_t frameSlot)
{
    scene_ = scene;
    if (frameSlot >= kFramesInFlight || !created)
        return;

    const int32_t source = static_cast<int32_t>(tiny::cvar::Registry::instance().getInt("r.p7.volumeSource"));
    const bool followRequested = tiny::cvar::Registry::instance().getBool("r.p7.volumeFollow") &&
                                 source >= 1;
    // TD #24 补：跟随要求场景源，但场景指针要等注入。没有这一步时，注入前的第一帧
    // 会先按装配体烘一份 (0,0,0) 体积，之后相机再怎么动都换不掉它（探不到几何就跳过）。
    if (followRequested && scene_ == nullptr)
        return;
    const bool follow = followRequested && scene_ != nullptr;
    // TD #24：跟随模式下启动帧的相机还在原点，探不到几何 → 退回装配体体积并 baked=true，
    // 之后 desired 恒等于 volumeCenter，drifted 永远为假，「跟随」一次都不会发生。
    // 宁可等相机就绪，也不要用错中心烘一份假体积。
    if (follow && glm::length(cameraPosition) < 1e-3f)
        return;
    const float radius = static_cast<float>(tiny::cvar::Registry::instance().getFloat("r.p7.volumeRadius"));

    const int32_t interval = static_cast<int32_t>(tiny::cvar::Registry::instance().getInt("r.p7.volumeFollowInterval"));
    ++framesSinceRebake;
    const bool slotEmpty = volumeDeviceBuffer == VK_NULL_HANDLE;
    // 中心要和「真正烘过的中心」比，不能和 field.origin() 比 —— 后者是体积的包围盒角点，
    // 拿它做距离判断会每帧都判成「飘走了」（第一版就是这么错的：39 帧 39 次重烘）。
    // 决策 164 修正：中心不能放在相机眼睛上 —— 天光可见度的消费点在相机前方，
    // 眼睛站在模型外 8 个单位时，以眼为心的球（半径 6）会把模型整块排除在外
    // （实测 outside=15452，于是静默退回装配体体积）。改成「眼睛 + 前方 × 半径 × 比例」，
    // 球心落在真正被着色的一片几何上。
    glm::vec3 desired(0.0f);
    glm::vec3 probeCentroid(0.0f);
    bool probeOk = false;
    if (follow && scene_ != nullptr)
    {
        // 决策 164 修正二：不要从视图矩阵里解「前向」—— 行/列、yaw 约定、符号各错一次，
        // 球心第一版飞到相机背后（z=8 时中心跑到 9.8），第二版仍然朝远离模型的方向偏。
        // 改成用数据说话：在眼睛周围探一次几何质心，朝它挪 radius × 比例（默认半个半径）。
        // 这样球心总是落在「真正被着色的那一片几何」上，与相机的旋转约定无关。
        const float leadFraction = static_cast<float>(
            tiny::cvar::Registry::instance().getFloat("r.p7.volumeFollowForward"));
        // 每帧探一次（256 个三角形 ≈ 0.02 ms）：摇镜只转不挪，眼睛位置不变但能看见的
        // 几何变了，靠「眼睛移动多少」判断会漏掉整段旋转。
        {
            SceneTriangleSoup probe;
            std::string probeError;
            // TD #24：探针半径原本是 radius * 1.5（6 m 体积 → 9 m），showcase 那类场景里
            // 被着色的几何常常在相机前方十几米，探针什么都看不到，就退回原中心 ⇒ 跟随停摆。
            // 给一个 24 m 的下限，至少能「看见」场景里真正的几何。
            float probeRadius = glm::max(radius * 1.5f, 24.0f);
            bool probeFound = collectSceneTriangles(*scene_, cameraPosition, probeRadius,
                                                    kProbeTriangles, probe, probeError);
            if (!probeFound)
            {
                // 相机退到 30 m 开外看整个场景时，24 m 的探针也可能空手 —— 再放宽到 200 m，
                // 至少能找到「这个场景里有什么」，否则跟随模式下体积干脆不建，天空遮挡静默失效。
                probeRadius = glm::max(probeRadius, 200.0f);
                probeFound = collectSceneTriangles(*scene_, cameraPosition, probeRadius,
                                                  kProbeTriangles, probe, probeError);
            }
            if (probeFound)
            {
                glm::vec3 mean(0.0f);
                for (const glm::vec3& vertex : probe.triangles)
                    mean += vertex;
                mean /= static_cast<float>(probe.triangles.size());
                probeCentroid = mean;
                probeOk = true;
                const glm::vec3 toGeometry = mean - cameraPosition;
                const float distanceToGeometry = glm::length(toGeometry);
                if (distanceToGeometry > 1e-4f)
                {
                    const float step = glm::min(radius * leadFraction, distanceToGeometry);
                    desired = cameraPosition + toGeometry / distanceToGeometry * step;
                }
                else
                {
                    desired = cameraPosition;
                }
            }
            else
            {
                // TD #24：原来这里是「探不到几何就保持原中心」，但探不到恰恰说明相机已经
                // 离开那片几何了 —— desired 恒等于 volumeCenter ⇒ drifted 恒假 ⇒ 跟随停摆。
                // 改成朝相机挪：真的挪到空处，bakeVolume 会因为收不到三角形而跳过本轮，
                // 体积保持上一份内容，等相机回到有几何的地方再重烘。
                desired = cameraPosition;
            }
        }
    }
    const bool drifted = follow && baked &&
                        (!hasAttemptCenter || glm::distance(desired, lastAttemptCenter) > radius * kFollowThreshold);
    const bool throttled = interval > 0 && framesSinceRebake < static_cast<uint32_t>(interval);
    if (!slotEmpty && !(drifted && !throttled))
        return;

    if (drifted)
    {
        ++recenterCount;
    }
    framesSinceRebake = 0;
    const glm::vec3 center = follow ? desired : glm::vec3(0.0f);
    // TD #24：先按「相机朝几何挪半个半径」的中心烘；如果那一片收不到三角形
    // （相机在空中、或几何都在 lead 点之外），退到探到的几何质心再试一次 ——
    // 否则跟随会在启动帧后就再无可用体积（天空遮挡静默失效）。
    lastAttemptCenter = center;
    hasAttemptCenter = true;
    bool bakedNow = bakeVolume(center, frameSlot);
    if (!bakedNow && follow && probeOk)
        bakedNow = bakeVolume(probeCentroid, frameSlot);
    if (!bakedNow && follow && !probeOk && !baked)
        std::printf("[p7] follow bake pending | camera=(%.2f, %.2f, %.2f) radius=%.2f reason=no-geometry-nearby\n",
            static_cast<double>(cameraPosition.x), static_cast<double>(cameraPosition.y),
            static_cast<double>(cameraPosition.z), static_cast<double>(radius));
    if (drifted && bakedNow)
        std::printf("[p7] volume recentered | center=(%.2f, %.2f, %.2f) radius=%.2f rebakes=%d\n",
            static_cast<double>(volumeCenter.x), static_cast<double>(volumeCenter.y),
            static_cast<double>(volumeCenter.z), static_cast<double>(radius), recenterCount);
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

    // TD #24：跟随模式下不要在这里先按装配体烘一份 (0,0,0) —— 那一份一旦烘成就再也换不掉
    // （探不到几何的那些帧会跳过烘焙），跟随等于永久钉死在原点。
    const bool followRequested = tiny::cvar::Registry::instance().getBool("r.p7.volumeFollow") &&
                                 tiny::cvar::Registry::instance().getInt("r.p7.volumeSource") >= 1;
    if (!followRequested)
        bakeVolume(glm::vec3(0.0f), 0);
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
    destroyVolumeBuffers();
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
    const uint32_t frame = graph.frameSlot();
    if (!baked || frame >= kFramesInFlight || volumeDeviceBuffer == VK_NULL_HANDLE)
        return;
    if (slice <= 0)
        return;   // 体积已备好给光照采样用，本帧不插调试图。

    if (frame >= kFramesInFlight || !targets[frame].valid())
        return;

    VkDescriptorBufferInfo bufferInfo{ volumeDeviceBuffer, 0, volumeBytes };
    VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &bufferInfo;

    if (sliceSets[frame] == VK_NULL_HANDLE)
    {
        VkDescriptorSetAllocateInfo allocateInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        allocateInfo.descriptorPool = pool;
        allocateInfo.descriptorSetCount = 1;
        allocateInfo.pSetLayouts = &setLayout;
        if (vkAllocateDescriptorSets(device.getDevice(), &allocateInfo, &sliceSets[frame]) != VK_SUCCESS)
            throw std::runtime_error("SkyOcclusionDebugExtension: descriptor set allocation failed");
    }
    write.dstSet = sliceSets[frame];
    vkUpdateDescriptorSets(device.getDevice(), 1, &write, 0, nullptr);

    auto& pass = graph.addGraphicsPass("P7VisibilitySlice");
    pass.writeColor(targets[frame], VK_ATTACHMENT_LOAD_OP_DONT_CARE);

    SlicePush push{};
    push.originAndVoxelSize = glm::vec4(origin, voxelSize);
    push.params = glm::vec4(static_cast<float>(volumeResolutionValue), static_cast<float>(slice - 1), 0.5f, 0.0f);
    const VkDescriptorSet descriptor = sliceSets[frame];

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
