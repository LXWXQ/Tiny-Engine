// P6-3 装配第一步：整批簇的间接绘制 + 无窗口自检。设计约束见 MeshletRenderPath.h。

#include "Render/MeshletRenderPath.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

#include "AssetPaths.h"  // TINY_SHADER_DIR：构建期生成，指向编译后的 .spv 目录
#include "Render/MeshletRenderPathInternal.h"
#include "Core/FrameInFlight.h"
#include "RHI/GBuffer.h"  // GBufferFormat：管线附件格式必须与几何 pass 一致

namespace tiny::meshletrender
{
    using namespace detail;
    using tiny::meshlet::MeshletAsset;
    using tiny::meshlet::MeshletClusterPacked;
    using tiny::meshlet::loadMeshletAsset;
    using tiny::meshlet::unpackTriangleCount;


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
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkShaderModule vertModule = VK_NULL_HANDLE;
        VkShaderModule fragModule = VK_NULL_HANDLE;
        uint32_t clusterCount = 0u;
        float boundsRadius = 0.0f;
        float boundsCenter[3] = {0.0f, 0.0f, 0.0f};
        uint32_t indexCount = 0u;
        uint32_t vertexCount = 0u;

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
            if (layout != VK_NULL_HANDLE)
            {
                vkDestroyPipelineLayout(device, layout, nullptr);
            }
            if (vertModule != VK_NULL_HANDLE)
            {
                vkDestroyShaderModule(device, vertModule, nullptr);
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
                                 std::string& error)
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

        if (!createHostBuffer(device, physicalDevice, static_cast<VkDeviceSize>(impl->vertexCount) * 3u * sizeof(float),
                              VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, impl->vertices, error))
        {
            return false;
        }
        std::memcpy(impl->vertices.mapped, asset.positions.data(),
                    static_cast<size_t>(impl->vertexCount) * 3u * sizeof(float));

        // u8 -> u16：单簇最多 64 个顶点，u16 足够；不依赖 VK_EXT_index_type_uint8。
        std::vector<uint16_t> indices16(static_cast<size_t>(impl->indexCount));
        for (size_t i = 0u; i < indices16.size(); ++i)
        {
            indices16[i] = static_cast<uint16_t>(asset.indices[i]);
        }
        if (!createHostBuffer(device, physicalDevice, static_cast<VkDeviceSize>(indices16.size()) * sizeof(uint16_t),
                              VK_BUFFER_USAGE_INDEX_BUFFER_BIT, impl->indices, error))
        {
            impl->destroy();
            return false;
        }
        std::memcpy(impl->indices.mapped, indices16.data(), indices16.size() * sizeof(uint16_t));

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
        // P6-3 装配第二步：GPU 剔除（cluster_cull.comp）要读簇表、写命令表与计数。
        // 簇表、计数缓冲都开 host-visible，第一版不做 staging —— 装配只在打开开关时跑，
        // 等 P6-4 真接进场景再改成 device local + 一次性上传。
        if (!createHostBuffer(device, physicalDevice,
                              static_cast<VkDeviceSize>(asset.clusters.size()) * sizeof(MeshletClusterPacked),
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, impl->clusters, error))
        {
            impl->destroy();
            return false;
        }
        std::memcpy(impl->clusters.mapped, asset.clusters.data(),
                    asset.clusters.size() * sizeof(MeshletClusterPacked));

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

        VkPushConstantRange pushRange{};
        pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        pushRange.offset = 0u;
        pushRange.size = 16u * sizeof(float) + 4u * sizeof(float);

        VkPipelineLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layoutInfo.pushConstantRangeCount = 1u;
        layoutInfo.pPushConstantRanges = &pushRange;
        if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &impl->layout) != VK_SUCCESS)
        {
            setError(error, "meshlet render: vkCreatePipelineLayout failed");
            impl->destroy();
            return false;
        }

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = impl->vertModule;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = impl->fragModule;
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
        raster.polygonMode = VK_POLYGON_MODE_FILL;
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
        pipelineInfo.layout = impl->layout;
        if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1u, &pipelineInfo, nullptr, &impl->pipeline) != VK_SUCCESS)
        {
            setError(error, "meshlet render: vkCreateGraphicsPipelines failed (dynamic rendering 未启用?)");
            impl->destroy();
            return false;
        }

        impl_ = std::move(impl);
        error.clear();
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
                                            uint32_t& outTriangles, uint32_t* outFirstInstanceCount) const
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
        for (uint32_t i = 0u; i < count; ++i)
        {
            triangles += written[i].indexCount / 3u;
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
                                   const float tint[4]) const
    {
        if (!ready() || commandBuffer == VK_NULL_HANDLE)
        {
            return;
        }
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->pipeline);
        const VkDeviceSize offset = 0u;
        vkCmdBindVertexBuffers(commandBuffer, 0u, 1u, &impl_->vertices.buffer, &offset);
        vkCmdBindIndexBuffer(commandBuffer, impl_->indices.buffer, 0u, VK_INDEX_TYPE_UINT16);

        float push[20];
        std::memcpy(push, viewProjection, 16u * sizeof(float));
        std::memcpy(push + 16u, tint, 4u * sizeof(float));
        vkCmdPushConstants(commandBuffer, impl_->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(push), push);

        vkCmdDrawIndexedIndirect(commandBuffer, impl_->commands.buffer, 0u, impl_->clusterCount,
                                 sizeof(VkDrawIndexedIndirectCommand));
    }
    void MeshletRenderPath::recordIndirect(VkCommandBuffer commandBuffer, const float viewProjection[16],
                                           const float tint[4], VkBuffer indirectBuffer, VkBuffer countBuffer,
                                           uint32_t maxCommands) const
    {
        if (!ready() || commandBuffer == VK_NULL_HANDLE || indirectBuffer == VK_NULL_HANDLE ||
            countBuffer == VK_NULL_HANDLE || maxCommands == 0u)
        {
            return;
        }
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, impl_->pipeline);
        const VkDeviceSize offset = 0u;
        vkCmdBindVertexBuffers(commandBuffer, 0u, 1u, &impl_->vertices.buffer, &offset);
        vkCmdBindIndexBuffer(commandBuffer, impl_->indices.buffer, 0u, VK_INDEX_TYPE_UINT16);

        float push[20];
        std::memcpy(push, viewProjection, 16u * sizeof(float));
        std::memcpy(push + 16u, tint, 4u * sizeof(float));
        vkCmdPushConstants(commandBuffer, impl_->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0u, sizeof(push), push);

        // 画几条由 GPU 剔除写进 countBuffer 的计数决定，CPU 不读回、不打断管线。
        vkCmdDrawIndexedIndirectCount(commandBuffer, indirectBuffer, 0u, countBuffer, 0u, maxCommands,
                                      sizeof(VkDrawIndexedIndirectCommand));
    }
} // namespace tiny::meshletrender
