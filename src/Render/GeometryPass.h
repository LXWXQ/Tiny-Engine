#pragma once
#include "IRenderPass.h"
#include "RHI/Device.h"
#include "RHI/GBuffer.h"
#include "RHI/RenderGraph.h"
#include "Render/RenderResources.h"
#include "GeometrySystem.h"
#include "Render/SceneGpuBatch.h"
#include <memory>
#include <array>
#include "Core/FrameInFlight.h"

class TerrainTileSystem;

// 几何通道：把场景写进 G-Buffer。
// D-1(b) 起不再持有 VkRenderPass / VkFramebuffer，改为把工作声明进渲染图。
class GeometryPass : public IRenderPass
{
public:
    GeometryPass(Device& device, const std::array<GBuffer*, kFramesInFlight>& gBuffers,
                 RenderGraph& graph, RenderResources& resources,
                 VkDescriptorSetLayout globalSetLayout,
                 VkDescriptorSetLayout materialSetLayout,
                 VkDescriptorSetLayout terrainSetLayout,
                 TerrainMeshArena* terrainMeshArena);
    ~GeometryPass() override;

    void init() override;
    void addToGraph(RenderGraph& graph, FrameInfo& frameInfo) override;
    void resize(VkExtent2D extent) override;
    std::string getName() const override { return "Geometry"; }

    // C1：平面反射复用同一套几何提交路径。
    GeometrySystem* getGeometrySystem() const { return geometrySystem.get(); }

    // A5：地形瓦片系统（Application 创建并登记；本类只借用）。
    void setTerrainTiles(TerrainTileSystem* tiles)
    {
        terrainTiles = tiles;
        if (geometrySystem != nullptr)
            geometrySystem->setTerrainTiles(tiles);
    }

    // T-04 / P2 的读数入口：剔除统计在 SceneGpuBatch 里，退出摘要需要它。
    SceneGpuBatch* getSceneGpuBatch() const { return sceneGpuBatch.get(); }

private:
    Device& vulkanDevice;
    std::array<GBuffer*, kFramesInFlight> gBuffers{};
    RenderGraph& renderGraph;
    RenderResources& resources;

    VkDescriptorSetLayout globalSetLayout;
    VkDescriptorSetLayout materialSetLayout;
    VkDescriptorSetLayout terrainSetLayout;

    // F1：GPU 驱动提交的实例/命令/计数缓冲。必须比 geometrySystem 活得久，
    // 因为 GeometrySystem 只持有裸指针。
    std::unique_ptr<SceneGpuBatch> sceneGpuBatch;

    // F2-f：地形几何的 arena 由 Scene 持有，这里只借用。
    TerrainMeshArena* terrainMeshArena = nullptr;

    TerrainTileSystem* terrainTiles = nullptr;
    std::unique_ptr<GeometrySystem> geometrySystem;
};