// P6-3 装配第一步：整批簇的间接绘制 + 无窗口自检。设计约束见 MeshletRenderPath.h。

#include "Render/MeshletRenderPath.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#include "AssetPaths.h"  // TINY_SHADER_DIR：构建期生成，指向编译后的 .spv 目录
#include "Render/MeshletRenderPathInternal.h"
#include "Core/CVar.h"
#include "Core/FrameInFlight.h"
#include "RHI/GBuffer.h"  // GBufferFormat：管线附件格式必须与几何 pass 一致

namespace tiny::meshletrender
{
    using namespace detail;
    using tiny::meshlet::MeshletAsset;
    using tiny::meshlet::MeshletClusterPacked;
    using tiny::meshlet::loadMeshletAsset;
    using tiny::meshlet::unpackTriangleCount;


    // 决策 115/119/120：展开表顶点。放在文件作用域，是因为初始化与切档重建共用建管线代码，
    // 顶点输入格式两边必须完全一致。
        struct PackedVertex
        {
            uint16_t position[3];
            uint16_t cluster;
            uint16_t uv[2];
            int8_t normal[4];
        };

    struct MeshletRenderPath::Impl
    {
        VkDevice device = VK_NULL_HANDLE;
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        Buffer vertices;
        Buffer indices;
        Buffer commands;
        Buffer clusters;
        Buffer counters;
        std::array<Buffer, kFramesInFlight> gpuCommands{};
        std::array<Buffer, kFramesInFlight> gpuCounters{};
        // 决策 111 探针（④ 全索引单命令）：顶点按簇展开、索引换成全局下标，于是「整批簇」
        // 可以用一条 vkCmdDrawIndexed 画完；剔除结果由 VS 读 state[] 自己消化。
        Buffer singleVertices;   // 顶点 {float x,y,z; uint cluster}，16 字节
        Buffer singleIndices;    // uint32 全局下标（簇局部 u8 + 该簇展开基址）
        // 决策 113（④ 第三步）：run 合并命令。连续被选中的簇在簇序上连续、索引表也是按簇
        // 累积的，所以一段连续可见簇的索引本身就是连续的 —— 命令用 firstIndex 直接指全表。
        // indexBase 因此只需要「每簇第一段索引的起点」，末项是哨兵 singleIndexCount。
        Buffer indexBase;        // uint32[clusterCount+1]
        VkPipeline singlePipeline = VK_NULL_HANDLE;
        VkPipeline singlePipelineCheap = VK_NULL_HANDLE;  // 决策 127 归因探针（常量片元）
        VkShaderModule fragModuleCheap = VK_NULL_HANDLE;
        VkDescriptorSetLayout stateSetLayout = VK_NULL_HANDLE;
        VkDescriptorPool stateSetPool = VK_NULL_HANDLE;
        VkDescriptorSet stateSet = VK_NULL_HANDLE;
        VkBuffer stateBuffer = VK_NULL_HANDLE;
        uint32_t stateCount = 0u;
        // 决策 117：set 0 让给渲染器的全局描述符集（材质因子表在 binding 10），剔除状态挪到 set 1。
        // 自检等没有渲染器的调用点拿不到全局布局，就在 init 里造一个只含材质表的替代布局，
        // 并写一份恒零的表进去 —— 片元着色器里那句 set 0 binding 10 永远合法。
        VkDescriptorSetLayout globalSetLayout = VK_NULL_HANDLE;
        bool ownsGlobalSetLayout = false;
        VkDescriptorSet dummyGlobalSet = VK_NULL_HANDLE;
        Buffer dummyMaterial;
        // 决策 119：set 1 让给渲染器的材质贴图集（4 个 bindless 数组），剔除状态挪到 set 2。
        // 自检路径拿不到材质布局，就造一个「只声明、不写」的替代布局（4 个 PARTIALLY_BOUND 绑定）：
        // 材质无效时片元着色器根本不去采样，所以空集合是合法的。
        VkDescriptorSetLayout materialSetLayout = VK_NULL_HANDLE;
        bool ownsMaterialSetLayout = false;
        VkDescriptorPool materialSetPool = VK_NULL_HANDLE;
        VkDescriptorSet dummyMaterialSet = VK_NULL_HANDLE;
        uint32_t singleIndexCount = 0u;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkShaderModule vertModule = VK_NULL_HANDLE;
        VkShaderModule fragModule = VK_NULL_HANDLE;
        uint32_t clusterCount = 0u;
        float boundsRadius = 0.0f;
        float boundsCenter[3] = {0.0f, 0.0f, 0.0f};
        // 决策 115：单命令臂的顶点被量化进 uint16，world = bias + q * scale。
        float positionScale[3] = {1.0f, 1.0f, 1.0f};
        float positionBias[3] = {0.0f, 0.0f, 0.0f};
        // 决策 119：资产 v1 没有 UV 段，先按包围盒 XZ 平面投影：uv = (p - bias) * scale，落在 [0,1]。
        Buffer normalMatrix;        // 决策 120：set 2 binding 1，世界法线变换（inverse-transpose）
        float prevViewProjectionModelCache[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                                    0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        float normalMatrixCache[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                       0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        float uvBias[2] = {0.0f, 0.0f};
        float uvScale[2] = {1.0f, 1.0f};
        uint32_t indexCount = 0u;
        uint32_t vertexCount = 0u;

        // P6-5：set 2 binding 2/3 —— indexBase 表与 R32_UINT 可见性图。
        // 没有 indexBase 臂（未走 device-local）时 binding 2 指向这块 16 字节占位；
        // binding 3 声明成 PARTIALLY_BOUND，没绑真图时就不写，着色器也不去碰（push 开关关着）。
        Buffer dummyIndexBase;
        VkImageView visibilityView = VK_NULL_HANDLE;

        void writeVisibilityBindings()
        {
            if (stateSet == VK_NULL_HANDLE)
            {
                return;
            }
            // binding 2 永远写：占位表 16 字节全 0，越界也只会算出 0 号三角形。
            VkDescriptorBufferInfo indexInfo{(indexBase.buffer != VK_NULL_HANDLE) ? indexBase.buffer : dummyIndexBase.buffer,
                                             0u, VK_WHOLE_SIZE};
            VkWriteDescriptorSet writes[2]{};
            uint32_t writeCount = 0u;
            writes[writeCount].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[writeCount].dstSet = stateSet;
            writes[writeCount].dstBinding = 2u;
            writes[writeCount].descriptorCount = 1u;
            writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[writeCount].pBufferInfo = &indexInfo;
            // imageInfo 必须活在 vkUpdateDescriptorSets 调用之前（放在 if 里会悬垂）。
            VkDescriptorImageInfo imageInfo{};
            ++writeCount;
            if (visibilityView != VK_NULL_HANDLE)
            {
                imageInfo.imageView = visibilityView;
                imageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                writes[writeCount].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[writeCount].dstSet = stateSet;
                writes[writeCount].dstBinding = 3u;
                writes[writeCount].descriptorCount = 1u;
                writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                writes[writeCount].pImageInfo = &imageInfo;
                ++writeCount;
            }
            vkUpdateDescriptorSets(device, writeCount, writes, 0u, nullptr);
        }

        bool buildPipelines(bool wireframe, std::string& error);

        // 决策 219：切档后热重建三条管线（多边形模式不是动态状态）。
        bool recreatePipelines(bool wireframe, std::string& error)
        {
            if (device == VK_NULL_HANDLE)
            {
                setError(error, "meshlet render: pipelines not initialized");
                return false;
            }
            if (pipeline != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(device, pipeline, nullptr);
                pipeline = VK_NULL_HANDLE;
            }
            if (singlePipeline != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(device, singlePipeline, nullptr);
                singlePipeline = VK_NULL_HANDLE;
            }
            if (singlePipelineCheap != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(device, singlePipelineCheap, nullptr);
                singlePipelineCheap = VK_NULL_HANDLE;
            }
            if (fragModuleCheap != VK_NULL_HANDLE)
            {
                vkDestroyShaderModule(device, fragModuleCheap, nullptr);
                fragModuleCheap = VK_NULL_HANDLE;
            }
            error.clear();
            return buildPipelines(wireframe, error);
        }

        void destroy()
        {
            if (device == VK_NULL_HANDLE)
            {
                return;
            }
            if (pipeline != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(device, pipeline, nullptr);
            }
            if (singlePipelineCheap != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(device, singlePipelineCheap, nullptr);
            }
            if (singlePipeline != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(device, singlePipeline, nullptr);
            }
            if (stateSetPool != VK_NULL_HANDLE)
            {
                vkDestroyDescriptorPool(device, stateSetPool, nullptr);
            }
            destroyBuffer(device, normalMatrix);
            if (stateSetLayout != VK_NULL_HANDLE)
            {
                vkDestroyDescriptorSetLayout(device, stateSetLayout, nullptr);
            }
            destroyBuffer(device, singleVertices);
            destroyBuffer(device, singleIndices);
            destroyBuffer(device, indexBase);
            destroyBuffer(device, dummyIndexBase);
            destroyBuffer(device, dummyMaterial);
            if (materialSetPool != VK_NULL_HANDLE)
            {
                vkDestroyDescriptorPool(device, materialSetPool, nullptr);
            }
            if (ownsMaterialSetLayout && materialSetLayout != VK_NULL_HANDLE)
            {
                vkDestroyDescriptorSetLayout(device, materialSetLayout, nullptr);
            }
            if (layout != VK_NULL_HANDLE)
            {
                vkDestroyPipelineLayout(device, layout, nullptr);
            }
            if (ownsGlobalSetLayout && globalSetLayout != VK_NULL_HANDLE)
            {
                vkDestroyDescriptorSetLayout(device, globalSetLayout, nullptr);
            }
            if (vertModule != VK_NULL_HANDLE)
            {
                vkDestroyShaderModule(device, vertModule, nullptr);
            }
            if (fragModuleCheap != VK_NULL_HANDLE)
            {
                vkDestroyShaderModule(device, fragModuleCheap, nullptr);
            }
            if (fragModule != VK_NULL_HANDLE)
            {
                vkDestroyShaderModule(device, fragModule, nullptr);
            }
            destroyBuffer(device, vertices);
            destroyBuffer(device, indices);
            destroyBuffer(device, commands);
            destroyBuffer(device, clusters);
            destroyBuffer(device, counters);
            for (uint32_t frame = 0u; frame < kFramesInFlight; ++frame)
            {
                destroyBuffer(device, gpuCommands[frame]);
                destroyBuffer(device, gpuCounters[frame]);
            }
            pipeline = VK_NULL_HANDLE;
            layout = VK_NULL_HANDLE;
            singlePipeline = VK_NULL_HANDLE;
            singlePipelineCheap = VK_NULL_HANDLE;
            fragModuleCheap = VK_NULL_HANDLE;
            stateSetPool = VK_NULL_HANDLE;
            stateSetLayout = VK_NULL_HANDLE;
            stateSet = VK_NULL_HANDLE;
            stateBuffer = VK_NULL_HANDLE;
            visibilityView = VK_NULL_HANDLE;
            globalSetLayout = VK_NULL_HANDLE;
            ownsGlobalSetLayout = false;
            dummyGlobalSet = VK_NULL_HANDLE;
            vertModule = VK_NULL_HANDLE;
            fragModule = VK_NULL_HANDLE;
        }
    };

    MeshletRenderPath::MeshletRenderPath() = default;

    MeshletRenderPath::~MeshletRenderPath()
    {
        shutdown();
    }

    bool MeshletRenderPath::init(VkDevice device, VkPhysicalDevice physicalDevice, const MeshletAsset& asset,
                                 std::string& error, VkQueue uploadQueue, uint32_t uploadQueueFamily,
                                 VkDescriptorSetLayout globalSetLayout, VkDescriptorSetLayout materialSetLayout)
    {
        if (device == VK_NULL_HANDLE || physicalDevice == VK_NULL_HANDLE)
        {
            setError(error, "meshlet render: init needs a device and a physical device");
            return false;
        }
        if (asset.empty())
        {
            setError(error, "meshlet render: asset is empty");
            return false;
        }
        if (impl_)
        {
            setError(error, "meshlet render: init called twice on the same object");
            return false;
        }

        auto impl = std::make_unique<Impl>();
        impl->device = device;
        impl->physical = physicalDevice;
        impl->clusterCount = static_cast<uint32_t>(asset.clusters.size());
        impl->vertexCount = static_cast<uint32_t>(asset.positions.size() / 3u);
        impl->indexCount = static_cast<uint32_t>(asset.indices.size());
        // 包围球半径：装配按它把整颗几何摆在相机前方（v1 没有模型矩阵，摆位只能靠这里算）。
        float minBounds[3] = {1.0e30f, 1.0e30f, 1.0e30f};
        float maxBounds[3] = {-1.0e30f, -1.0e30f, -1.0e30f};
        for (size_t i = 0u; i + 2u < asset.positions.size(); i += 3u)
        {
            for (uint32_t axis = 0u; axis < 3u; ++axis)
            {
                minBounds[axis] = std::min(minBounds[axis], asset.positions[i + axis]);
                maxBounds[axis] = std::max(maxBounds[axis], asset.positions[i + axis]);
            }
        }
        float boundsCenter[3] = {0.0f, 0.0f, 0.0f};
        for (uint32_t axis = 0u; axis < 3u; ++axis)
        {
            boundsCenter[axis] = 0.5f * (minBounds[axis] + maxBounds[axis]);
        }
        float squaredRadius = 0.0f;
        for (size_t i = 0u; i + 2u < asset.positions.size(); i += 3u)
        {
            const float dx = asset.positions[i + 0u] - boundsCenter[0];
            const float dy = asset.positions[i + 1u] - boundsCenter[1];
            const float dz = asset.positions[i + 2u] - boundsCenter[2];
            squaredRadius = std::max(squaredRadius, dx * dx + dy * dy + dz * dz);
        }
        impl->boundsRadius = std::sqrt(squaredRadius);
        impl->boundsCenter[0] = boundsCenter[0];
        impl->boundsCenter[1] = boundsCenter[1];
        impl->boundsCenter[2] = boundsCenter[2];
        for (uint32_t axis = 0u; axis < 3u; ++axis)
        {
            const float extent = maxBounds[axis] - minBounds[axis];
            const float span = (extent > 0.0f) ? extent : 1.0f;
            impl->positionScale[axis] = span / 65535.0f;
            impl->positionBias[axis] = minBounds[axis];
        }
        // 决策 119：v1 资产没有 UV 段（p6-2m.obj 连 vt 都没有），先按包围盒 XZ 平面投影出 [0,1]。
        // 横向轴 = 世界 X，纵向轴 = 世界 Z；v2 资产带上真 UV 之后这段和 PackedVertex.uv 一起删。
        for (uint32_t axis = 0u; axis < 2u; ++axis)
        {
            const uint32_t worldAxis = (axis == 0u) ? 0u : 2u;
            const float uvExtent = maxBounds[worldAxis] - minBounds[worldAxis];
            impl->uvBias[axis] = minBounds[worldAxis];
            impl->uvScale[axis] = (uvExtent > 0.0f) ? (1.0f / uvExtent) : 0.0f;
        }

        // 有队列就走 device-local（几十 MB 的表放 host-visible 会被顶点阶段拖死），
        // 没有队列（自检的老调用点）退回 host-visible，行为正确只是慢。
        const bool useDeviceLocal = (uploadQueue != VK_NULL_HANDLE);
        const auto createTable = [&](VkBufferUsageFlags usage, const void* data, VkDeviceSize bytes,
                                     Buffer& target) {
            if (useDeviceLocal)
            {
                return createDeviceBuffer(device, physicalDevice, bytes, usage, data, target, error,
                                          uploadQueue, uploadQueueFamily);
            }
            if (!createHostBuffer(device, physicalDevice, bytes, usage, target, error))
            {
                return false;
            }
            std::memcpy(target.mapped, data, static_cast<size_t>(bytes));
            return true;
        };
        // 决策 115：逐簇臂的顶点/索引表也放 device-local —— 6M 顶点 × 12 B 挂在 host-visible
        // 上，逐簇命令表那条对照臂每帧都要从 PCIe 取一遍。
        if (!createTable(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, asset.positions.data(),
                         static_cast<VkDeviceSize>(impl->vertexCount) * 3u * sizeof(float),
                         impl->vertices))
        {
            return false;
        }

        // u8 -> u16：单簇最多 64 个顶点，u16 足够；不依赖 VK_EXT_index_type_uint8。
        std::vector<uint16_t> indices16(static_cast<size_t>(impl->indexCount));
        for (size_t i = 0u; i < indices16.size(); ++i)
        {
            indices16[i] = static_cast<uint16_t>(asset.indices[i]);
        }
        if (!createTable(VK_BUFFER_USAGE_INDEX_BUFFER_BIT, indices16.data(),
                         static_cast<VkDeviceSize>(indices16.size()) * sizeof(uint16_t), impl->indices))
        {
            impl->destroy();
            return false;
        }

        // 决策 111：按簇展开的顶点/索引表。资产里的索引是簇局部 u8，逐簇命令靠 vertexOffset
        // 重定位；单命令没有逐簇 vertexOffset，所以每个簇的顶点复制一份到展开表，
        // 索引改成全局下标，同时给每个顶点记上它属于哪个簇（VS 用它读 state[]）。
        // 决策 115：每顶点 8 字节 —— 位置按资产包围盒量化成 3 × uint16，簇号 1 × uint16
        // （42,347 簇，uint16 够）。16 字节版本每帧要被顶点阶段拉 20 MB。
        // 决策 119：再加 2 × uint16 的 UV（包围盒 XZ 投影），变成 12 字节。
        // 决策 120（资产 v2）：再加上 4 × int8 的世界法线（w 是填充），16 字节。
        // 法线全 0 表示资产没带属性段，着色器回退到逐面导数。
        std::vector<PackedVertex> expandedVertices;
        std::vector<uint32_t> expandedIndices;
        expandedIndices.reserve(impl->indexCount);
        {
            uint32_t vertexCursor = 0u;
            for (uint32_t c = 0u; c < impl->clusterCount; ++c)
            {
                const MeshletClusterPacked& cluster = asset.clusters[c];
                const uint32_t clusterVertices = tiny::meshlet::unpackVertexCount(cluster.word0);
                const uint32_t clusterIndices = unpackTriangleCount(cluster.word1) * 3u;
                const uint32_t base = vertexCursor;
                for (uint32_t v = 0u; v < clusterVertices; ++v)
                {
                    const size_t source = (static_cast<size_t>(cluster.vertexOffset) + v) * 3u;
                    if (source + 2u >= asset.positions.size())
                    {
                        setError(error, "meshlet render: cluster vertex range is outside the asset");
                        impl->destroy();
                        return false;
                    }
                    PackedVertex packed{};
                    for (uint32_t axis = 0u; axis < 3u; ++axis)
                    {
                        const float normalized = (asset.positions[source + axis] - impl->positionBias[axis]) /
                                                 impl->positionScale[axis];
                        const float clamped = std::min(std::max(normalized, 0.0f), 65535.0f);
                        packed.position[axis] = static_cast<uint16_t>(clamped + 0.5f);
                    }
                    packed.cluster = static_cast<uint16_t>(c);
                    const size_t globalVertex = static_cast<size_t>(cluster.vertexOffset) + v;
                    if (asset.hasVertexAttributes() && asset.uvs.size() >= (globalVertex + 1u) * 2u)
                    {
                        packed.uv[0] = asset.uvs[globalVertex * 2u + 0u];
                        packed.uv[1] = asset.uvs[globalVertex * 2u + 1u];
                    }
                    else
                    {
                        for (uint32_t axis = 0u; axis < 2u; ++axis)
                        {
                            const uint32_t worldAxis = (axis == 0u) ? 0u : 2u;
                            const float normalized =
                                (asset.positions[source + worldAxis] - impl->uvBias[axis]) * impl->uvScale[axis];
                            const float clamped = std::min(std::max(normalized, 0.0f), 1.0f);
                            packed.uv[axis] = static_cast<uint16_t>(clamped * 65535.0f + 0.5f);
                        }
                    }
                    if (asset.hasVertexAttributes() && asset.normals.size() >= (globalVertex + 1u) * 4u)
                    {
                        packed.normal[0] = asset.normals[globalVertex * 4u + 0u];
                        packed.normal[1] = asset.normals[globalVertex * 4u + 1u];
                        packed.normal[2] = asset.normals[globalVertex * 4u + 2u];
                        packed.normal[3] = 127;
                    }
                    expandedVertices.push_back(packed);
                }
                for (uint32_t i = 0u; i < clusterIndices; ++i)
                {
                    const size_t source = static_cast<size_t>(cluster.indexOffset) + i;
                    if (source >= asset.indices.size())
                    {
                        setError(error, "meshlet render: cluster index range is outside the asset");
                        impl->destroy();
                        return false;
                    }
                    uint32_t local = static_cast<uint32_t>(asset.indices[source]);
                    if (local >= clusterVertices)
                    {
                        setError(error, "meshlet render: cluster index exceeds its vertex count");
                        impl->destroy();
                        return false;
                    }
                    expandedIndices.push_back(base + local);
                }
                vertexCursor += clusterVertices;
            }
            impl->singleIndexCount = static_cast<uint32_t>(expandedIndices.size());
        }
        if (expandedVertices.empty() || expandedIndices.empty())
        {
            setError(error, "meshlet render: expanded cluster table is empty");
            impl->destroy();
            return false;
        }
        if (!createTable(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, expandedVertices.data(),
                         static_cast<VkDeviceSize>(expandedVertices.size()) * sizeof(PackedVertex),
                         impl->singleVertices) ||
            !createTable(VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                         expandedIndices.data(),
                         static_cast<VkDeviceSize>(expandedIndices.size()) * sizeof(uint32_t),
                         impl->singleIndices))
        {
            impl->destroy();
            return false;
        }

        // 决策 112：紧凑索引臂的三张表。只有拿到上传队列（production 路径）才建，
        // 自检的老调用点不跑这条臂，省掉一张 30 MB 的空表。
        if (useDeviceLocal)
        {
            std::vector<uint32_t> indexBase;
            // 决策 113：多存一项哨兵（=singleIndexCount），run 臂才能用
            // indexBase[end] - indexBase[start] 直接算出一条 run 命令的 indexCount。
            indexBase.reserve(impl->clusterCount + 1u);
            uint32_t cursor = 0u;
            for (const MeshletClusterPacked& cluster : asset.clusters)
            {
                indexBase.push_back(cursor);
                cursor += unpackTriangleCount(cluster.word1) * 3u;
            }
            indexBase.push_back(cursor);
            if (cursor != impl->singleIndexCount)
            {
                setError(error, "meshlet render: index base table disagrees with the expanded table");
                impl->destroy();
                return false;
            }
            if (!createTable(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, indexBase.data(),
                             static_cast<VkDeviceSize>(indexBase.size()) * sizeof(uint32_t),
                             impl->indexBase))
            {
                impl->destroy();
                return false;
            }
        }

        std::vector<VkDrawIndexedIndirectCommand> cmds;
        cmds.reserve(impl->clusterCount);
        for (const MeshletClusterPacked& cluster : asset.clusters)
        {
            VkDrawIndexedIndirectCommand command{};
            command.indexCount = unpackTriangleCount(cluster.word1) * 3u;
            command.instanceCount = 1u;
            command.firstIndex = cluster.indexOffset;
            command.vertexOffset = static_cast<int32_t>(cluster.vertexOffset);
            command.firstInstance = 0u;
            cmds.push_back(command);
        }
        if (!createHostBuffer(device, physicalDevice,
                              static_cast<VkDeviceSize>(cmds.size()) * sizeof(VkDrawIndexedIndirectCommand),
                              VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, impl->commands, error))
        {
            impl->destroy();
            return false;
        }
        std::memcpy(impl->commands.mapped, cmds.data(), cmds.size() * sizeof(VkDrawIndexedIndirectCommand));
        // 决策 115：簇表是剔除 compute 每帧都要读的 2 MB（42k 簇 × 48 B）。放在
        // host-visible 上等于每帧从 PCIe 上取一遍，实测把 stage 0 从 6 µs 拖到 0.2 ms。
        if (!createTable(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, asset.clusters.data(),
                         static_cast<VkDeviceSize>(asset.clusters.size()) * sizeof(MeshletClusterPacked),
                         impl->clusters))
        {
            impl->destroy();
            return false;
        }

        const uint32_t zeroCounter = 0u;
        if (!createHostBuffer(device, physicalDevice, sizeof(uint32_t),
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                              impl->counters, error))
        {
            impl->destroy();
            return false;
        }
        std::memcpy(impl->counters.mapped, &zeroCounter, sizeof(zeroCounter));

        // GPU 剔除每帧写命令与计数；槽数必须覆盖仍在执行的帧。
        const std::vector<VkDrawIndexedIndirectCommand> emptyCommands(impl->clusterCount);
        for (uint32_t frame = 0u; frame < kFramesInFlight; ++frame)
        {
            if (!createHostBuffer(device, physicalDevice,
                                  static_cast<VkDeviceSize>(emptyCommands.size()) * sizeof(VkDrawIndexedIndirectCommand),
                                  VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                  impl->gpuCommands[frame], error) ||
                !createHostBuffer(device, physicalDevice, sizeof(uint32_t),
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                                  impl->gpuCounters[frame], error))
            {
                impl->destroy();
                return false;
            }
            std::memcpy(impl->gpuCommands[frame].mapped, emptyCommands.data(),
                        emptyCommands.size() * sizeof(VkDrawIndexedIndirectCommand));
            std::memcpy(impl->gpuCounters[frame].mapped, &zeroCounter, sizeof(zeroCounter));
        }
        impl->vertModule = createShaderModule(device, std::string(TINY_SHADER_DIR) + "meshlet.vert.spv", error);
        if (impl->vertModule == VK_NULL_HANDLE)
        {
            impl->destroy();
            return false;
        }
        impl->fragModule = createShaderModule(device, std::string(TINY_SHADER_DIR) + "meshlet.frag.spv", error);
        if (impl->fragModule == VK_NULL_HANDLE)
        {
            impl->destroy();
            return false;
        }

        // 决策 111：单命令模式的 VS 读剔除状态（binding 0 = uint state[clusterCount]）。
        // 逐簇管线不声明这个 set，绑不绑都合法，所以两条管线共用同一个 pipeline layout。
        {
            VkDescriptorSetLayoutBinding stateBinding{};
            stateBinding.binding = 0u;
            stateBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            stateBinding.descriptorCount = 1u;
            stateBinding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
            // 决策 120：binding 1 = 世界法线变换（std140 mat4），顶点阶段把 int8 法线转成世界法线。
            VkDescriptorSetLayoutBinding normalBinding{};
            normalBinding.binding = 1u;
            normalBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            normalBinding.descriptorCount = 1u;
            normalBinding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
            // P6-5：binding 2 = 每簇索引起点（片元用 globalPrimitive - 起点/3 算簇内三角形号），
            // binding 3 = R32_UINT 可见性图（片元 imageStore 写入）。
            VkDescriptorSetLayoutBinding indexBaseBinding{};
            indexBaseBinding.binding = 2u;
            indexBaseBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            indexBaseBinding.descriptorCount = 1u;
            indexBaseBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            VkDescriptorSetLayoutBinding visibilityBinding{};
            visibilityBinding.binding = 3u;
            visibilityBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            visibilityBinding.descriptorCount = 1u;
            visibilityBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            const VkDescriptorSetLayoutBinding stateBindings[4] = {stateBinding, normalBinding, indexBaseBinding,
                                                                   visibilityBinding};
            // binding 3 允许不写：没绑可见性图时它保持未初始化，着色器也不会碰（push 开关关着）。
            const VkDescriptorBindingFlags stateBindingFlags[4] = {0u, 0u, 0u, VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT};
            VkDescriptorSetLayoutBindingFlagsCreateInfo setLayoutFlags{};
            setLayoutFlags.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
            setLayoutFlags.bindingCount = 4u;
            setLayoutFlags.pBindingFlags = stateBindingFlags;
            VkDescriptorSetLayoutCreateInfo setLayoutInfo{};
            setLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            setLayoutInfo.pNext = &setLayoutFlags;
            setLayoutInfo.bindingCount = 4u;
            setLayoutInfo.pBindings = stateBindings;
            if (vkCreateDescriptorSetLayout(device, &setLayoutInfo, nullptr, &impl->stateSetLayout) != VK_SUCCESS)
            {
                setError(error, "meshlet render: vkCreateDescriptorSetLayout failed");
                impl->destroy();
                return false;
            }
            VkDescriptorPoolSize poolSizes[3]{};
            poolSizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            poolSizes[0].descriptorCount = 6u;
            poolSizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            poolSizes[1].descriptorCount = 2u;
            poolSizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            poolSizes[2].descriptorCount = 2u;
            VkDescriptorPoolCreateInfo poolInfo{};
            poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            poolInfo.maxSets = 2u;
            poolInfo.poolSizeCount = 3u;
            poolInfo.pPoolSizes = poolSizes;
            if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &impl->stateSetPool) != VK_SUCCESS)
            {
                setError(error, "meshlet render: vkCreateDescriptorPool failed");
                impl->destroy();
                return false;
            }
            VkDescriptorSetAllocateInfo allocateInfo{};
            allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            allocateInfo.descriptorPool = impl->stateSetPool;
            allocateInfo.descriptorSetCount = 1u;
            allocateInfo.pSetLayouts = &impl->stateSetLayout;
            if (vkAllocateDescriptorSets(device, &allocateInfo, &impl->stateSet) != VK_SUCCESS)
            {
                setError(error, "meshlet render: vkAllocateDescriptorSets failed");
                impl->destroy();
                return false;
            }
            // P6-5：可见性接线的默认占位。binding 2 先指一块 16 字节全零表（indexBase 存在时改指它），
            // binding 3 留空（PARTIALLY_BOUND），等 GeometrySystem 调 bindVisibilityView 才写。
            if (!createHostBuffer(device, physicalDevice, 16u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                  impl->dummyIndexBase, error))
            {
                impl->destroy();
                return false;
            }
            std::memset(impl->dummyIndexBase.mapped, 0, 16u);
            impl->writeVisibilityBindings();

            // 决策 128：set 2 binding 1 现在装两块矩阵（法线 + 上一帧 MVP），共 128 B。
            if (!createHostBuffer(device, physicalDevice, static_cast<VkDeviceSize>(sizeof(float) * 32u),
                                  VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, impl->normalMatrix, error))
            {
                impl->destroy();
                return false;
            }
            std::memcpy(impl->normalMatrix.mapped, impl->normalMatrixCache, sizeof(impl->normalMatrixCache));
            std::memcpy(static_cast<char*>(impl->normalMatrix.mapped) + sizeof(impl->normalMatrixCache),
                        impl->prevViewProjectionModelCache, sizeof(impl->prevViewProjectionModelCache));

            if (globalSetLayout != VK_NULL_HANDLE)
            {
                impl->globalSetLayout = globalSetLayout;
            }
            else
            {
                VkDescriptorSetLayoutBinding materialBinding{};
                materialBinding.binding = 10u;
                materialBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                materialBinding.descriptorCount = 1u;
                materialBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
                VkDescriptorSetLayoutCreateInfo materialLayoutInfo{};
                materialLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
                materialLayoutInfo.bindingCount = 1u;
                materialLayoutInfo.pBindings = &materialBinding;
                if (vkCreateDescriptorSetLayout(device, &materialLayoutInfo, nullptr, &impl->globalSetLayout) !=
                    VK_SUCCESS)
                {
                    setError(error, "meshlet render: vkCreateDescriptorSetLayout(material) failed");
                    impl->destroy();
                    return false;
                }
                impl->ownsGlobalSetLayout = true;

                const float defaultFactors[8] = {1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f};
                if (!createHostBuffer(device, physicalDevice, sizeof(defaultFactors),
                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, impl->dummyMaterial, error))
                {
                    impl->destroy();
                    return false;
                }
                std::memcpy(impl->dummyMaterial.mapped, defaultFactors, sizeof(defaultFactors));

                VkDescriptorSetAllocateInfo dummyAllocate{};
                dummyAllocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                dummyAllocate.descriptorPool = impl->stateSetPool;
                dummyAllocate.descriptorSetCount = 1u;
                dummyAllocate.pSetLayouts = &impl->globalSetLayout;
                if (vkAllocateDescriptorSets(device, &dummyAllocate, &impl->dummyGlobalSet) != VK_SUCCESS)
                {
                    setError(error, "meshlet render: vkAllocateDescriptorSets(material) failed");
                    impl->destroy();
                    return false;
                }
                VkDescriptorBufferInfo materialInfo{impl->dummyMaterial.buffer, 0u, VK_WHOLE_SIZE};
                VkWriteDescriptorSet materialWrite{};
                materialWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                materialWrite.dstSet = impl->dummyGlobalSet;
                materialWrite.dstBinding = 10u;
                materialWrite.descriptorCount = 1u;
                materialWrite.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                materialWrite.pBufferInfo = &materialInfo;
                vkUpdateDescriptorSets(device, 1u, &materialWrite, 0u, nullptr);
            }

            // 决策 119：set 1 = 材质贴图集。渲染器会给真的布局；自检路径造一个只声明不写的替代布局。
            if (materialSetLayout != VK_NULL_HANDLE)
            {
                impl->materialSetLayout = materialSetLayout;
            }
            else
            {
                VkDescriptorSetLayoutBinding mapBindings[4]{};
                VkDescriptorBindingFlags mapFlags[4]{};
                for (uint32_t i = 0u; i < 4u; ++i)
                {
                    mapBindings[i].binding = i;
                    mapBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    mapBindings[i].descriptorCount = 1u;
                    mapBindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
                    mapFlags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
                }
                VkDescriptorSetLayoutBindingFlagsCreateInfo mapFlagsInfo{};
                mapFlagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
                mapFlagsInfo.bindingCount = 4u;
                mapFlagsInfo.pBindingFlags = mapFlags;
                VkDescriptorSetLayoutCreateInfo mapLayoutInfo{};
                mapLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
                mapLayoutInfo.pNext = &mapFlagsInfo;
                mapLayoutInfo.bindingCount = 4u;
                mapLayoutInfo.pBindings = mapBindings;
                if (vkCreateDescriptorSetLayout(device, &mapLayoutInfo, nullptr, &impl->materialSetLayout) !=
                    VK_SUCCESS)
                {
                    setError(error, "meshlet render: vkCreateDescriptorSetLayout(textures) failed");
                    impl->destroy();
                    return false;
                }
                impl->ownsMaterialSetLayout = true;
                VkDescriptorPoolSize mapPoolSize{};
                mapPoolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                mapPoolSize.descriptorCount = 4u;
                VkDescriptorPoolCreateInfo mapPoolInfo{};
                mapPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
                mapPoolInfo.maxSets = 1u;
                mapPoolInfo.poolSizeCount = 1u;
                mapPoolInfo.pPoolSizes = &mapPoolSize;
                if (vkCreateDescriptorPool(device, &mapPoolInfo, nullptr, &impl->materialSetPool) != VK_SUCCESS)
                {
                    setError(error, "meshlet render: vkCreateDescriptorPool(textures) failed");
                    impl->destroy();
                    return false;
                }
                VkDescriptorSetAllocateInfo mapAllocate{};
                mapAllocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                mapAllocate.descriptorPool = impl->materialSetPool;
                mapAllocate.descriptorSetCount = 1u;
                mapAllocate.pSetLayouts = &impl->materialSetLayout;
                if (vkAllocateDescriptorSets(device, &mapAllocate, &impl->dummyMaterialSet) != VK_SUCCESS)
                {
                    setError(error, "meshlet render: vkAllocateDescriptorSets(textures) failed");
                    impl->destroy();
                    return false;
                }
            }
        }

        VkPushConstantRange pushRange{};
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pushRange.offset = 0u;
        // 决策 115：mat4 + tint + 位置量化的 scale/bias 两组 vec4 = 112 字节。
        // 决策 117：材质槽位 + 有效位两个 float 接在量化参数后面，共 30 个。
        pushRange.size = 31u * sizeof(float);

        VkPipelineLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        // 决策 119：set 0 = 全局（材质因子表），set 1 = 材质贴图集，set 2 = 剔除状态。
        VkDescriptorSetLayout pipelineSetLayouts[3] = {impl->globalSetLayout, impl->materialSetLayout,
                                                      impl->stateSetLayout};
        layoutInfo.setLayoutCount = 3u;
        layoutInfo.pSetLayouts = pipelineSetLayouts;
        layoutInfo.pushConstantRangeCount = 1u;
        layoutInfo.pPushConstantRanges = &pushRange;
        if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &impl->layout) != VK_SUCCESS)
        {
            setError(error, "meshlet render: vkCreatePipelineLayout failed");
            impl->destroy();
            return false;
        }

        bool fillModeNonSolid = false;
        {
            VkPhysicalDeviceFeatures availableFeatures{};
            vkGetPhysicalDeviceFeatures(physicalDevice, &availableFeatures);
            fillModeNonSolid = availableFeatures.fillModeNonSolid == VK_TRUE;
        }
        const bool meshletWireframe =
            tiny::cvar::Registry::instance().getBool("r.render.wireframeView") && fillModeNonSolid;
        if (!impl->buildPipelines(meshletWireframe, error))
        {
            impl->destroy();
            return false;
        }

        impl_ = std::move(impl);
        error.clear();
        return true;
    }

    bool MeshletRenderPath::Impl::buildPipelines(bool wireframe, std::string& error)
    {
        // 决策 219（TD-29 收尾）：多边形模式在建管线时写死，所以初始化与「切档后重建」共用这一份代码。
        // 三条管线都建成功才算成功；失败时不动已有状态，由调用方决定 destroy。
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertModule;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragModule;
        stages[1].pName = "main";

        VkVertexInputBindingDescription binding{};
        binding.binding = 0u;
        binding.stride = 3u * sizeof(float);
        binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        VkVertexInputAttributeDescription attribute{};
        attribute.location = 0u;
        attribute.binding = 0u;
        attribute.format = VK_FORMAT_R32G32B32_SFLOAT;
        attribute.offset = 0u;

        VkPipelineVertexInputStateCreateInfo vertexInput{};
        vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vertexInput.vertexBindingDescriptionCount = 1u;
        vertexInput.pVertexBindingDescriptions = &binding;
        vertexInput.vertexAttributeDescriptionCount = 1u;
        vertexInput.pVertexAttributeDescriptions = &attribute;

        VkPipelineInputAssemblyStateCreateInfo assembly{};
        assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        VkPipelineViewportStateCreateInfo viewportState{};
        viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewportState.viewportCount = 1u;
        viewportState.scissorCount = 1u;

        VkPipelineRasterizationStateCreateInfo raster{};
        raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        // 决策 169（TD-29 的一部分）：meshlet 装配也吃 B1 线框开关。
        // 这条管线只在初始化时建一次，所以切档仍要重启进程（GeometrySystem 可以热重建）。
        // 决策 219：wireframe 由调用方算好（cvar 与 fillModeNonSolid 一起判）。
        const bool meshletWireframe = wireframe;
        raster.polygonMode = meshletWireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo multisample{};
        multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineDepthStencilStateCreateInfo depthState{};
        depthState.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        depthState.depthTestEnable = VK_TRUE;
        depthState.depthWriteEnable = VK_TRUE;
        depthState.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

        // 这个 pass 跑在 G-Buffer 的渲染作用域里，必须和 GeometrySystem 的 5 个
        // 颜色附件逐个对齐：数量、格式、混合状态任一处不一致，验证层就会判
        // VUID-vkCmdDrawIndexedIndirect-colorAttachmentCount-06179 并让这次 draw 不产生像素。
        VkPipelineColorBlendAttachmentState blendAttachments[5]{};
        for (uint32_t attachmentIndex = 0; attachmentIndex < 5u; ++attachmentIndex)
        {
            blendAttachments[attachmentIndex].colorWriteMask =
                VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            blendAttachments[attachmentIndex].blendEnable = VK_FALSE;
        }
        VkPipelineColorBlendStateCreateInfo blend{};
        blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        blend.attachmentCount = 5u;
        blend.pAttachments = blendAttachments;

        const VkDynamicState dynamicStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{};
        dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamic.dynamicStateCount = 2u;
        dynamic.pDynamicStates = dynamicStates;

        const VkFormat gBufferFormats[5] = {
            GBufferFormat::Position, GBufferFormat::Normal, GBufferFormat::Albedo,
            GBufferFormat::Pbr, GBufferFormat::Velocity};
        VkPipelineRenderingCreateInfo renderingInfo{};
        renderingInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        renderingInfo.colorAttachmentCount = 5u;
        renderingInfo.pColorAttachmentFormats = gBufferFormats;
        renderingInfo.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;

        VkGraphicsPipelineCreateInfo pipelineInfo{};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        pipelineInfo.pNext = &renderingInfo;
        pipelineInfo.stageCount = 2u;
        pipelineInfo.pStages = stages;
        pipelineInfo.pVertexInputState = &vertexInput;
        pipelineInfo.pInputAssemblyState = &assembly;
        pipelineInfo.pViewportState = &viewportState;
        pipelineInfo.pRasterizationState = &raster;
        pipelineInfo.pMultisampleState = &multisample;
        pipelineInfo.pDepthStencilState = &depthState;
        pipelineInfo.pColorBlendState = &blend;
        pipelineInfo.pDynamicState = &dynamic;
        pipelineInfo.layout = layout;
        if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1u, &pipelineInfo, nullptr, &pipeline) != VK_SUCCESS)
        {
            setError(error, "meshlet render: vkCreateGraphicsPipelines failed (dynamic rendering 未启用?)");
            return false;
        }

        // ---- 决策 111：全索引单命令管线 ----
        // 顶点输入换成 {float3 position; uint cluster} 的展开表，VS 用 meshlet_state.vert.spv
        // （同一份 meshlet.vert 加 -DTINY_CLUSTER_STATE 编出来的变体）。
        {
            VkShaderModule stateVertModule =
                createShaderModule(device, std::string(TINY_SHADER_DIR) + "meshlet_state.vert.spv", error);
            if (stateVertModule == VK_NULL_HANDLE)
            {
                return false;
            }
            VkPipelineShaderStageCreateInfo singleStages[2] = {stages[0], stages[1]};
            singleStages[0].module = stateVertModule;

            VkVertexInputBindingDescription singleBinding{};
            singleBinding.binding = 0u;
            singleBinding.stride = sizeof(PackedVertex);
            singleBinding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
            VkVertexInputAttributeDescription singleAttributes[3]{};
            singleAttributes[0].location = 0u;
            singleAttributes[0].binding = 0u;
            singleAttributes[0].format = VK_FORMAT_R16G16B16A16_UINT;
            singleAttributes[0].offset = 0u;
            // 决策 119：UV 是 16 位归一化（0..65535 映射到 0..1）。
            singleAttributes[1].location = 1u;
            singleAttributes[1].binding = 0u;
            singleAttributes[1].format = VK_FORMAT_R16G16_UNORM;
            singleAttributes[1].offset = 8u;
            singleAttributes[2].location = 2u;
            singleAttributes[2].binding = 0u;
            singleAttributes[2].format = VK_FORMAT_R8G8B8A8_SNORM;
            singleAttributes[2].offset = 12u;

            VkPipelineVertexInputStateCreateInfo singleVertexInput{};
            singleVertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            singleVertexInput.vertexBindingDescriptionCount = 1u;
            singleVertexInput.pVertexBindingDescriptions = &singleBinding;
            singleVertexInput.vertexAttributeDescriptionCount = 2u;
            singleVertexInput.vertexAttributeDescriptionCount = 3u;
            singleVertexInput.pVertexAttributeDescriptions = singleAttributes;

            VkGraphicsPipelineCreateInfo singleInfo = pipelineInfo;
            singleInfo.stageCount = 2u;
            singleInfo.pStages = singleStages;
            singleInfo.pVertexInputState = &singleVertexInput;
            const VkResult singleResult =
                vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1u, &singleInfo, nullptr, &singlePipeline);
            if (singleResult != VK_SUCCESS)
            {
                setError(error, "meshlet render: vkCreateGraphicsPipelines failed for the single-command arm");
                return false;
            }

            // 决策 127：同一个 singleInfo 换常量片元，建一份「片元不干活」的管线做归因探针。
            fragModuleCheap = createShaderModule(device, std::string(TINY_SHADER_DIR) + "meshlet_cheap.frag.spv", error);
            if (fragModuleCheap == VK_NULL_HANDLE)
            {
                return false;
            }
            VkPipelineShaderStageCreateInfo cheapStages[2] = {singleStages[0], singleStages[1]};
            cheapStages[1].module = fragModuleCheap;
            VkGraphicsPipelineCreateInfo cheapInfo = singleInfo;
            cheapInfo.pStages = cheapStages;
            const VkResult cheapResult =
                vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1u, &cheapInfo, nullptr, &singlePipelineCheap);
            if (cheapResult != VK_SUCCESS)
            {
                const std::string cheapMessage = std::string("meshlet render: vkCreateGraphicsPipelines failed for the cheap-fragment probe (") +
                                                 std::to_string(static_cast<int>(cheapResult)) + ")";
                setError(error, cheapMessage.c_str());
                return false;
            }
            // 两个管线都建完才能销毁 VS 模块（先销毁会让第二次 vkCreateGraphicsPipelines 拿到失效句柄，返回 VK_ERROR_UNKNOWN）。
            vkDestroyShaderModule(device, stateVertModule, nullptr);
        }

        return true;
    }

    void MeshletRenderPath::shutdown()
    {
        if (impl_)
        {
            impl_->destroy();
            impl_.reset();
        }
    }

    bool MeshletRenderPath::recreatePipelines(bool wireframe, std::string& error)
    {
        if (!impl_)
        {
            setError(error, "meshlet render: not initialized");
            return false;
        }
        bool fillModeNonSolid = false;
        {
            VkPhysicalDeviceFeatures availableFeatures{};
            vkGetPhysicalDeviceFeatures(impl_->physical, &availableFeatures);
            fillModeNonSolid = availableFeatures.fillModeNonSolid == VK_TRUE;
        }
        return impl_->recreatePipelines(wireframe && fillModeNonSolid, error);
    }

    bool MeshletRenderPath::ready() const
    {
        return impl_ != nullptr && impl_->pipeline != VK_NULL_HANDLE;
    }

    uint32_t MeshletRenderPath::clusterCount() const
    {
        return impl_ ? impl_->clusterCount : 0u;
    }

    uint32_t MeshletRenderPath::indexCount() const
    {
        return impl_ ? impl_->indexCount : 0u;
    }

    uint32_t MeshletRenderPath::vertexCount() const
    {
        return impl_ ? impl_->vertexCount : 0u;
    }

    float MeshletRenderPath::boundsRadius() const
    {
        return impl_ ? impl_->boundsRadius : 0.0f;
    }

    const float* MeshletRenderPath::boundsCenter() const
    {
        static const float kZero[3] = {0.0f, 0.0f, 0.0f};
        return impl_ ? impl_->boundsCenter : kZero;
    }

    VkBuffer MeshletRenderPath::indirectCommands() const
    {
        return impl_ ? impl_->commands.buffer : VK_NULL_HANDLE;
    }

    VkBuffer MeshletRenderPath::clusterBuffer() const
    {
        return impl_ ? impl_->clusters.buffer : VK_NULL_HANDLE;
    }

    VkBuffer MeshletRenderPath::vertexBuffer() const
    {
        return impl_ ? impl_->vertices.buffer : VK_NULL_HANDLE;
    }

    VkBuffer MeshletRenderPath::indexBuffer() const
    {
        return impl_ ? impl_->indices.buffer : VK_NULL_HANDLE;
    }

    VkBuffer MeshletRenderPath::counterBuffer() const
    {
        return impl_ ? impl_->counters.buffer : VK_NULL_HANDLE;
    }
    VkBuffer MeshletRenderPath::gpuIndirectCommands(uint32_t frameIndex) const
    {
        return impl_ ? impl_->gpuCommands[frameIndex % kFramesInFlight].buffer : VK_NULL_HANDLE;
    }

    VkBuffer MeshletRenderPath::gpuCounterBuffer(uint32_t frameIndex) const
    {
        return impl_ ? impl_->gpuCounters[frameIndex % kFramesInFlight].buffer : VK_NULL_HANDLE;
    }
    uint32_t MeshletRenderPath::indirectCommandCount() const
    {
        return impl_ ? impl_->clusterCount : 0u;
    }

    bool MeshletRenderPath::lastBatchCounts(uint32_t frameIndex, uint32_t& outClusters,
                                            uint32_t& outTriangles, uint32_t* outFirstInstanceCount,
                                            uint32_t* outVertexSlots) const
    {
        outClusters = 0u;
        outTriangles = 0u;
        if (!impl_)
        {
            return false;
        }
        const detail::Buffer& counters = impl_->gpuCounters[frameIndex % kFramesInFlight];
        const detail::Buffer& commands = impl_->gpuCommands[frameIndex % kFramesInFlight];
        if (counters.mapped == nullptr || commands.mapped == nullptr)
        {
            return false;
        }
        uint32_t count = *static_cast<const uint32_t*>(counters.mapped);
        if (count > impl_->clusterCount)
        {
            count = impl_->clusterCount;
        }
        const auto* written = static_cast<const VkDrawIndexedIndirectCommand*>(commands.mapped);
        uint64_t triangles = 0u;
        uint64_t slots = 0u;
        for (uint32_t i = 0u; i < count; ++i)
        {
            triangles += written[i].indexCount / 3u;
            slots += written[i].indexCount;
        }
        if (outVertexSlots != nullptr)
        {
            *outVertexSlots = static_cast<uint32_t>(slots);
        }
        if (outFirstInstanceCount != nullptr)
        {
            // 第一条命令的 instanceCount 就是 --meshlet-instances 探针的落点，
            // 用它证明「每条命令画 N 遍」确实写进了 GPU 命令表，而不是被谁忽略了。
            *outFirstInstanceCount = (count > 0u) ? written[0].instanceCount : 0u;
        }
        outClusters = count;
        outTriangles = static_cast<uint32_t>(triangles);
        return true;
    }

    void MeshletRenderPath::record(VkCommandBuffer commandBuffer, const float viewProjection[16],
                                   const float tint[4], VkDescriptorSet globalSet, VkDescriptorSet materialSet, uint32_t materialId,
                                   bool materialValid) const
    {
        if (!ready() || commandBuffer == VK_NULL_HANDLE)
        {
            return;
        }
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->pipeline);
        // 决策 117：set 0 = 全局（材质因子表），set 1 = 剔除状态。
        VkDescriptorSet drawSets[3] = {(globalSet != VK_NULL_HANDLE) ? globalSet : impl_->dummyGlobalSet,
                                       (materialSet != VK_NULL_HANDLE) ? materialSet : impl_->dummyMaterialSet,
                                       impl_->stateSet};
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->layout, 0u, 3u, drawSets, 0u, nullptr);
        const VkDeviceSize offset = 0u;
        vkCmdBindVertexBuffers(commandBuffer, 0u, 1u, &impl_->vertices.buffer, &offset);
        vkCmdBindIndexBuffer(commandBuffer, impl_->indices.buffer, 0u, VK_INDEX_TYPE_UINT16);

        float push[31];
        std::memcpy(push, viewProjection, 16u * sizeof(float));
        std::memcpy(push + 16u, tint, 4u * sizeof(float));
        std::memcpy(push + 20u, impl_->positionScale, 3u * sizeof(float));
        push[23] = 0.0f;
        std::memcpy(push + 24u, impl_->positionBias, 3u * sizeof(float));
        push[27] = 0.0f;
        // 决策 117：材质槽位 + 有效位。无效时片元着色器退回 tint（探针着色臂）。
        push[28] = static_cast<float>(materialId);
        push[29] = materialValid ? 1.0f : 0.0f;
        // P6-5：第 31 个 float = 可见性写入开关（> 0.5 时片元写可见性图）。
        push[30] = visibilityWrite_ ? 1.0f : 0.0f;
        vkCmdPushConstants(commandBuffer, impl_->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(push), push);

        vkCmdDrawIndexedIndirect(commandBuffer, impl_->commands.buffer, 0u, impl_->clusterCount,
                                 sizeof(VkDrawIndexedIndirectCommand));
    }
    void MeshletRenderPath::recordIndirect(VkCommandBuffer commandBuffer, const float viewProjection[16],
                                           const float tint[4], VkBuffer indirectBuffer, VkBuffer countBuffer,
                                           uint32_t maxCommands, VkDescriptorSet globalSet, VkDescriptorSet materialSet, uint32_t materialId,
                                           bool materialValid) const
    {
        if (!ready() || commandBuffer == VK_NULL_HANDLE || indirectBuffer == VK_NULL_HANDLE ||
            countBuffer == VK_NULL_HANDLE || maxCommands == 0u)
        {
            return;
        }
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->pipeline);
        // 决策 117：set 0 = 全局（材质因子表），set 1 = 剔除状态。
        VkDescriptorSet drawSets[3] = {(globalSet != VK_NULL_HANDLE) ? globalSet : impl_->dummyGlobalSet,
                                       (materialSet != VK_NULL_HANDLE) ? materialSet : impl_->dummyMaterialSet,
                                       impl_->stateSet};
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->layout, 0u, 3u, drawSets, 0u, nullptr);
        const VkDeviceSize offset = 0u;
        vkCmdBindVertexBuffers(commandBuffer, 0u, 1u, &impl_->vertices.buffer, &offset);
        vkCmdBindIndexBuffer(commandBuffer, impl_->indices.buffer, 0u, VK_INDEX_TYPE_UINT16);

        float push[31];
        std::memcpy(push, viewProjection, 16u * sizeof(float));
        std::memcpy(push + 16u, tint, 4u * sizeof(float));
        std::memcpy(push + 20u, impl_->positionScale, 3u * sizeof(float));
        push[23] = 0.0f;
        std::memcpy(push + 24u, impl_->positionBias, 3u * sizeof(float));
        push[27] = 0.0f;
        // 决策 117：材质槽位 + 有效位。无效时片元着色器退回 tint（探针着色臂）。
        push[28] = static_cast<float>(materialId);
        push[29] = materialValid ? 1.0f : 0.0f;
        // P6-5：第 31 个 float = 可见性写入开关（> 0.5 时片元写可见性图）。
        push[30] = visibilityWrite_ ? 1.0f : 0.0f;
        vkCmdPushConstants(commandBuffer, impl_->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(push), push);

        // 画几条由 GPU 剔除写进 countBuffer 的计数决定，CPU 不读回、不打断管线。
        vkCmdDrawIndexedIndirectCount(commandBuffer, indirectBuffer, 0u, countBuffer, 0u, maxCommands,
                                      sizeof(VkDrawIndexedIndirectCommand));
    }

    uint32_t MeshletRenderPath::singleCommandIndexCount() const
    {
        return impl_ ? impl_->singleIndexCount : 0u;
    }

    bool MeshletRenderPath::bindClusterState(VkBuffer stateBuffer, uint32_t stateCount, std::string& error)
    {
        if (!impl_ || impl_->device == VK_NULL_HANDLE)
        {
            setError(error, "meshlet render: bindClusterState called before init");
            return false;
        }
        if (stateBuffer == VK_NULL_HANDLE)
        {
            setError(error, "meshlet render: bindClusterState needs a state buffer");
            return false;
        }
        if (stateCount < impl_->clusterCount)
        {
            setError(error, "meshlet render: state buffer is smaller than the cluster table");
            return false;
        }
        impl_->stateBuffer = stateBuffer;
        impl_->stateCount = stateCount;
        VkDescriptorBufferInfo info{stateBuffer, 0u, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo normalInfo{impl_->normalMatrix.buffer, 0u, static_cast<VkDeviceSize>(sizeof(float) * 32u)};
        VkWriteDescriptorSet writes[2]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = impl_->stateSet;
        writes[0].dstBinding = 0u;
        writes[0].descriptorCount = 1u;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[0].pBufferInfo = &info;
        writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[1].dstSet = impl_->stateSet;
        writes[1].dstBinding = 1u;
        writes[1].descriptorCount = 1u;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[1].pBufferInfo = &normalInfo;
        vkUpdateDescriptorSets(impl_->device, 2u, writes, 0u, nullptr);
        // P6-5：binding 2/3 跟着重建一次（indexBase 可能刚就位）。
        impl_->writeVisibilityBindings();
        error.clear();
        return true;
    }

    void MeshletRenderPath::setNormalMatrix(const float matrix[16])
    {
        if (!impl_ || matrix == nullptr || impl_->normalMatrix.mapped == nullptr)
        {
            return;
        }
        std::memcpy(impl_->normalMatrixCache, matrix, sizeof(impl_->normalMatrixCache));
        std::memcpy(impl_->normalMatrix.mapped, matrix, sizeof(impl_->normalMatrixCache));
    }

    // 决策 128：上一帧的 projection * view * model，velocity 用。
    void MeshletRenderPath::setPreviousViewProjection(const float matrix[16])
    {
        if (!impl_ || matrix == nullptr || impl_->normalMatrix.mapped == nullptr)
        {
            return;
        }
        std::memcpy(impl_->prevViewProjectionModelCache, matrix, sizeof(impl_->prevViewProjectionModelCache));
        std::memcpy(static_cast<char*>(impl_->normalMatrix.mapped) + sizeof(impl_->normalMatrixCache),
                    matrix, sizeof(impl_->prevViewProjectionModelCache));
    }

    VkBuffer MeshletRenderPath::indexBaseBuffer() const
    {
        return impl_ ? impl_->indexBase.buffer : VK_NULL_HANDLE;
    }

    void MeshletRenderPath::recordSingleRuns(VkCommandBuffer commandBuffer, const float viewProjection[16],
                                            const float tint[4], VkBuffer commands, VkBuffer counts,
                                            uint32_t maxCommands, VkDescriptorSet globalSet, VkDescriptorSet materialSet, uint32_t materialId,
                                            bool materialValid) const
    {
        if (!ready() || commandBuffer == VK_NULL_HANDLE || impl_->singlePipeline == VK_NULL_HANDLE ||
            impl_->stateBuffer == VK_NULL_HANDLE || impl_->indexBase.buffer == VK_NULL_HANDLE ||
            commands == VK_NULL_HANDLE || counts == VK_NULL_HANDLE)
        {
            return;
        }
    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                     cheapFragEnabled_ ? impl_->singlePipelineCheap : impl_->singlePipeline);
        VkDescriptorSet drawSets[3] = {(globalSet != VK_NULL_HANDLE) ? globalSet : impl_->dummyGlobalSet,
                                       (materialSet != VK_NULL_HANDLE) ? materialSet : impl_->dummyMaterialSet,
                                       impl_->stateSet};
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->layout, 0u, 3u, drawSets, 0u, nullptr);
        const VkDeviceSize offset = 0u;
        vkCmdBindVertexBuffers(commandBuffer, 0u, 1u, &impl_->singleVertices.buffer, &offset);
        // 决策 113：直接绑全索引表。命令里的 firstIndex 指向某一段连续可见簇，
        // 所以这一臂一条索引都不搬。
        vkCmdBindIndexBuffer(commandBuffer, impl_->singleIndices.buffer, 0u, VK_INDEX_TYPE_UINT32);

        float push[31];
        std::memcpy(push, viewProjection, 16u * sizeof(float));
        std::memcpy(push + 16u, tint, 4u * sizeof(float));
        std::memcpy(push + 20u, impl_->positionScale, 3u * sizeof(float));
        push[23] = 0.0f;
        std::memcpy(push + 24u, impl_->positionBias, 3u * sizeof(float));
        push[27] = 0.0f;
        // 决策 117：材质槽位 + 有效位。无效时片元着色器退回 tint（探针着色臂）。
        push[28] = static_cast<float>(materialId);
        push[29] = materialValid ? 1.0f : 0.0f;
        // P6-5：第 31 个 float = 可见性写入开关（> 0.5 时片元写可见性图）。
        push[30] = visibilityWrite_ ? 1.0f : 0.0f;
        vkCmdPushConstants(commandBuffer, impl_->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(push), push);

        // 命令数与每条命令的 indexCount 全由 compute 写，CPU 不读回。
        vkCmdDrawIndexedIndirectCount(commandBuffer, commands, 0u, counts, 0u, maxCommands,
                                      sizeof(VkDrawIndexedIndirectCommand));
    }

    void MeshletRenderPath::recordSingle(VkCommandBuffer commandBuffer, const float viewProjection[16],
                                         const float tint[4], VkDescriptorSet globalSet, VkDescriptorSet materialSet, uint32_t materialId,
                                         bool materialValid) const
    {
        if (!ready() || commandBuffer == VK_NULL_HANDLE || impl_->singlePipeline == VK_NULL_HANDLE ||
            impl_->stateBuffer == VK_NULL_HANDLE)
        {
            return;
        }
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->singlePipeline);
        VkDescriptorSet drawSets[3] = {(globalSet != VK_NULL_HANDLE) ? globalSet : impl_->dummyGlobalSet,
                                       (materialSet != VK_NULL_HANDLE) ? materialSet : impl_->dummyMaterialSet,
                                       impl_->stateSet};
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->layout, 0u, 3u, drawSets, 0u, nullptr);
        const VkDeviceSize offset = 0u;
        vkCmdBindVertexBuffers(commandBuffer, 0u, 1u, &impl_->singleVertices.buffer, &offset);
        vkCmdBindIndexBuffer(commandBuffer, impl_->singleIndices.buffer, 0u, VK_INDEX_TYPE_UINT32);

        float push[31];
        std::memcpy(push, viewProjection, 16u * sizeof(float));
        std::memcpy(push + 16u, tint, 4u * sizeof(float));
        std::memcpy(push + 20u, impl_->positionScale, 3u * sizeof(float));
        push[23] = 0.0f;
        std::memcpy(push + 24u, impl_->positionBias, 3u * sizeof(float));
        push[27] = 0.0f;
        // 决策 117：材质槽位 + 有效位。无效时片元着色器退回 tint（探针着色臂）。
        push[28] = static_cast<float>(materialId);
        push[29] = materialValid ? 1.0f : 0.0f;
        // P6-5：第 31 个 float = 可见性写入开关（> 0.5 时片元写可见性图）。
        push[30] = visibilityWrite_ ? 1.0f : 0.0f;
        vkCmdPushConstants(commandBuffer, impl_->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(push), push);

        // 一条命令画全表：可见性由 VS 读 state[] 决定，不可见簇的三角形已经是退化点。
        vkCmdDrawIndexed(commandBuffer, impl_->singleIndexCount, 1u, 0u, 0, 0u);
    }

    bool MeshletRenderPath::bindVisibilityView(VkImageView view, std::string& error)
    {
        if (!impl_ || impl_->device == VK_NULL_HANDLE)
        {
            setError(error, "meshlet render: bindVisibilityView called before init");
            return false;
        }
        if (view == VK_NULL_HANDLE)
        {
            setError(error, "meshlet render: bindVisibilityView needs an image view");
            return false;
        }
        impl_->visibilityView = view;
        impl_->writeVisibilityBindings();
        error.clear();
        return true;
    }
} // namespace tiny::meshletrender
