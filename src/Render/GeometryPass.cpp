#include "GeometryPass.h"
#include "Core/DescriptorManager.h"
#include "Render/TerrainTileSystem.h"
#include <iostream>

GeometryPass::GeometryPass(Device& device, const std::array<GBuffer*, kFramesInFlight>& gBuffers,
                           RenderGraph& graph, RenderResources& resources,
                           VkDescriptorSetLayout globalSetLayout,
                           VkDescriptorSetLayout materialSetLayout,
                           VkDescriptorSetLayout terrainSetLayout,
                           TerrainMeshArena* terrainMeshArena)
    : vulkanDevice(device), gBuffers(gBuffers), renderGraph(graph), resources(resources),
      globalSetLayout(globalSetLayout), materialSetLayout(materialSetLayout),
      terrainSetLayout(terrainSetLayout), terrainMeshArena(terrainMeshArena)
{
}

GeometryPass::~GeometryPass() = default;

void GeometryPass::init()
{
    // D-4：每帧槽位导入自己的一套 G-Buffer。
    // initialLayout 用 UNDEFINED：它们每帧都会被完整重写，内容不需要保留。
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        GBuffer& gBuffer = *gBuffers[frame];
        auto import = [&](const char* name, const FrameBufferAttachment& att, VkImageUsageFlags usage)
        {
            RenderGraph::TextureDesc desc;
            desc.name = std::string(name) + ".Frame" + std::to_string(frame);
            desc.format = att.format;
            desc.extent = gBuffer.getExtent();
            desc.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
            return renderGraph.importTexture(desc, att.image, att.view, VK_IMAGE_LAYOUT_UNDEFINED);
        };

        const VkImageUsageFlags colorUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        const VkImageUsageFlags depthUsage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;

        resources.gbPosition[frame] = import("GBuffer.Position", gBuffer.getPosition(), colorUsage);
        resources.gbNormal[frame]   = import("GBuffer.Normal",   gBuffer.getNormal(),   colorUsage);
        resources.gbAlbedo[frame]   = import("GBuffer.Albedo",   gBuffer.getAlbedo(),   colorUsage);
        resources.gbPbr[frame]      = import("GBuffer.Pbr",      gBuffer.getPbr(),      colorUsage);
        resources.gbVelocity[frame] = import("GBuffer.Velocity", gBuffer.getVelocity(), colorUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        resources.gbDepth[frame]    = import("GBuffer.Depth",    gBuffer.getDepth(),    depthUsage);
    }

    // F1：GPU 驱动提交。先建实例缓冲，再把它的布局与裸指针交给几何系统
    // （set 3 必须是管线布局的一部分，插不了管道，只能建的时候一起给出）。
    sceneGpuBatch = std::make_unique<SceneGpuBatch>(vulkanDevice);

    // 所有 G-Buffer 的格式相同，几何管线只建一份。
    geometrySystem = std::make_unique<GeometrySystem>(vulkanDevice, gBuffers[0]->getDepth().format,
                                                      globalSetLayout, materialSetLayout, terrainSetLayout,
                                                      sceneGpuBatch->getInstanceSetLayout(),
                                                      sceneGpuBatch.get(),
                                                      terrainMeshArena);
    // A5：瓦片系统接管地形后，旧的地形实体/合批路径在 GeometrySystem 内自动退场。
    geometrySystem->setTerrainTiles(terrainTiles);
    // P6-3 复辟（2A）：Hi-Z 生产者的缓冲与管线段。尺寸跟深度附件走，
    // 所以这里和 resize 都传 gBuffer 的 extent。
    geometrySystem->initHizPyramid(gBuffers[0]->getExtent());

    // P6-5 ⑤：可见性图接进 G-Buffer —— 单张 R32_UINT，所有帧槽共用（与 Hi-Z 同口径）。
    // 片元 imageStore 写它（set 2 binding 3），诊断/自检路径读回。
    geometrySystem->initVisibilityBuffer(gBuffers[0]->getExtent());
    {
        RenderGraph::TextureDesc desc;
        desc.name = "Visibility.Buffer";
        desc.format = VK_FORMAT_R32_UINT;
        desc.extent = gBuffers[0]->getExtent();
        desc.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        resources.visBuffer = renderGraph.importTexture(desc, geometrySystem->visibilityImage(),
                                                        geometrySystem->visibilityView(), VK_IMAGE_LAYOUT_UNDEFINED);
    }
}

void GeometryPass::resize(VkExtent2D extent)
{
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        GBuffer& gBuffer = *gBuffers[frame];
        auto update = [&](const char* name, const FrameBufferAttachment& att, VkImageUsageFlags usage,
                          RenderGraph::TextureHandle handle)
        {
            RenderGraph::TextureDesc desc;
            desc.name = std::string(name) + ".Frame" + std::to_string(frame);
            desc.format = att.format;
            desc.extent = extent;
            desc.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
            renderGraph.updateImportedTexture(handle, desc, att.image, att.view, VK_IMAGE_LAYOUT_UNDEFINED);
        };

        update("GBuffer.Position", gBuffer.getPosition(), VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, resources.gbPosition[frame]);
        update("GBuffer.Normal",   gBuffer.getNormal(),   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, resources.gbNormal[frame]);
        update("GBuffer.Albedo",   gBuffer.getAlbedo(),   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, resources.gbAlbedo[frame]);
        update("GBuffer.Pbr",      gBuffer.getPbr(),      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, resources.gbPbr[frame]);
        update("GBuffer.Velocity", gBuffer.getVelocity(), VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, resources.gbVelocity[frame]);
        update("GBuffer.Depth",    gBuffer.getDepth(),    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, resources.gbDepth[frame]);
    }
    geometrySystem->resizeHizPyramid(extent);
    // P6-5 ⑤：可见性图跟着交换链尺寸重建，再更新渲染图里的导入。
    geometrySystem->resizeVisibilityBuffer(extent);
    {
        RenderGraph::TextureDesc desc;
        desc.name = "Visibility.Buffer";
        desc.format = VK_FORMAT_R32_UINT;
        desc.extent = extent;
        desc.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        renderGraph.updateImportedTexture(resources.visBuffer, desc, geometrySystem->visibilityImage(),
                                          geometrySystem->visibilityView(), VK_IMAGE_LAYOUT_UNDEFINED);
    }
}

void GeometryPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    const uint32_t frame = frameInfo.frameInFlightIndex;

    // A5：在任何通道录制命令之前准备地形瓦片（地形变化时重建 + 上传、相机移动时重选）。
    if (terrainTiles != nullptr)
        terrainTiles->prepare(frameInfo);

    // 决策 116：替换绘制要在几何摊平之前定下「哪颗模型交给 meshlet」，
    // 否则 SceneGpuBatch::prepare 会先把那颗网格收进合并批次、本帧画两遍。
    geometrySystem->resolveMeshletReplacement(frameInfo);

    VkClearValue clearColor{};
    clearColor.color = { { 0.0f, 0.0f, 0.0f, 0.0f } };
    VkClearValue clearDepth{};
    clearDepth.depthStencil = { 1.0f, 0 };

    // B-03: dispatch GPU terrain selection before dynamic rendering begins.
    // This pass has no attachments, so RenderGraph executes it outside a render
    // pass while still recording onto the graphics command buffer.
    auto& selectionPass = graph.addGraphicsPass("TerrainGpuSelection");
    selectionPass.execute([this, &frameInfo](VkCommandBuffer cmd)
    {
        geometrySystem->prepareTerrainGpuSelection(cmd, frameInfo);
    });

    // F1：普通网格的 GPU 剔除。没有附件，所以在渲染通道之外执行（纯 compute），
    // 必须在 Geometry 之前把间接命令与计数写好。
    auto& cullPass = graph.addGraphicsPass("SceneGpuCull");
    cullPass.execute([this, &frameInfo](VkCommandBuffer cmd)
    {
        sceneGpuBatch->prepare(cmd, frameInfo);
        // P6-3 装配的 GPU 簇剔除也在这里：compute 不能录在动态渲染作用域里。
        geometrySystem->recordMeshletCull(cmd, frameInfo, gBuffers[frameInfo.frameInFlightIndex]->getExtent());
    });

    auto& pass = graph.addGraphicsPass("Geometry");
    pass.writeColor(resources.gbPosition[frame], VK_ATTACHMENT_LOAD_OP_CLEAR, clearColor);
    pass.writeColor(resources.gbNormal[frame],   VK_ATTACHMENT_LOAD_OP_CLEAR, clearColor);
    pass.writeColor(resources.gbAlbedo[frame],   VK_ATTACHMENT_LOAD_OP_CLEAR, clearColor);
    pass.writeColor(resources.gbPbr[frame],      VK_ATTACHMENT_LOAD_OP_CLEAR, clearColor);
    // 速度先清成 0：天空/网格/植被这些不产生运动的着色器不写它，清零等价于「没有运动」。
    pass.writeColor(resources.gbVelocity[frame], VK_ATTACHMENT_LOAD_OP_CLEAR, clearColor);
    pass.writeDepth(resources.gbDepth[frame],    VK_ATTACHMENT_LOAD_OP_CLEAR, clearDepth);
    // P2 探针：给 Geometry pass 套流水线统计查询（只有 --set r.probe.pipelineStats=true 时才真的发查询）。
    pass.setProfileStats(true);
    // P6-5 ⑤：可见性图是本 pass 的片元 imageStore 目标 —— 布局 GENERAL，
    // 访问是 FRAGMENT 阶段的 SHADER_STORAGE_WRITE（读回由诊断路径自己做，不经过渲染图）。
    pass.writeStorage(resources.visBuffer, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

    pass.execute([this, &frameInfo](VkCommandBuffer cmd)
    {
        geometrySystem->render(cmd, frameInfo);
    });

    // P6-3 复辟（2A，决策 191）：几何画完、从本帧深度附件建 Hi-Z 最大深度金字塔。
    // 生产在这一帧的尾巴，消费在下一帧的簇剔除里 —— 同帧内没有比它更晚的深度。
    // 读深度是 compute 采样，所以显式声明 COMPUTE 阶段的 SHADER_SAMPLED_READ；
    // 布局转换由渲染图做（深度附件布局 -> SHADER_READ_ONLY_OPTIMAL）。
    auto& hizPass = graph.addGraphicsPass("Hiz.Build");
    hizPass.read(resources.gbDepth[frame], VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    hizPass.execute([this, &frameInfo, frame](VkCommandBuffer cmd)
    {
        geometrySystem->recordHizBuild(cmd, gBuffers[frame]->getDepth().view, frameInfo);
    });

    // F1-c（2026-12-01 退役）：几何画完重建 Hi-Z 金字塔的那一步已删掉。
    // 组级遮挡随 P2-5 组级剔除一起退役后，shaders/scene_cull.comp 里再没有任何 HZB 读取
    // （只剩一行「仍在建」的注释），MeshletCullView 也不带深度内容，所以这条链生产的是
    // 没人读的金字塔，每帧白付一次 compute dispatch 加它的屏障（0.063 ms）。
    // 决策 107 把 meshlet 的成本定位在「每条 indirect 命令 89 ns」、簇数又已被层级 LOD
    // 压到 19%，遮挡剔除的收益上限远小于这条链的代价，故裁定整条拆掉而不是接给 meshlet。
    // 同批摘掉的还有 SceneGpuBatch 的 buildHiZ / hizBuildPipeline / HiZFrame 与 setHiZSource，
    // 描述符 binding 4 与 hiz_build.comp / hiz_downsample.comp 两个着色器（见决策 109）。
}
