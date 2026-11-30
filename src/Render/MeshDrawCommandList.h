#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

// P3 遗留（S-M3 于 2026-11-30 冻结）：先把"每个可见批次一条 draw"落成可单测的数据层。
// GPU 侧接线留在下一波 —— 那 6 处 vkCmdDraw* 在 src/Render/GeometrySystem.cpp，本波归 P6-3 簇剔除。
// 字段只增不改：P6-4 的每簇 indirect draw 会在这张表上再包一层。
namespace tiny::mesh
{
    // 一条绘制命令。前 8 个字段与 vkCmdDrawIndexedIndirect 的参数一一对应；
    // 后 4 个是排序/诊断用的 key，不进 VkDrawIndexedIndirectCommand。
    struct MeshDrawCommand
    {
        VkBuffer vertexBuffer = VK_NULL_HANDLE;
        VkBuffer indexBuffer = VK_NULL_HANDLE;
        VkDeviceSize indexOffset = 0;
        uint32_t indexCount = 0;
        uint32_t instanceCount = 1;
        uint32_t firstInstance = 0;
        int32_t vertexOffset = 0;
        uint32_t materialId = 0;
        uint32_t pipelineKey = 0;
        uint32_t depthKey = 0;
        uint32_t sortKey = 0; // 由 sortMeshDrawCommands 写回，调用方不要填
    };

    struct MeshDrawCommandStats
    {
        uint32_t commands = 0;
        uint32_t pipelineSwitches = 0;
        uint32_t materialSwitches = 0;
        uint32_t distinctPipelines = 0;
        uint32_t distinctMaterials = 0;
    };

    // 桶排序口径（冻结）：pipelineKey 升序 -> materialId 升序 -> depthKey 降序（远到近），
    // 同键必须保持输入顺序（稳定）。只重排元素，不改除 sortKey 外的任何字段。
    // sortKey = (pipelineKey << 16) | (materialId & 0xFFFF)，写回供诊断与 P6-4 预留。
    // 返回排序后的条数。
    uint32_t sortMeshDrawCommands(std::vector<MeshDrawCommand>& commands);

    // 统计相邻条目的 pipeline/material 切换次数，用来证明排序真的压掉了状态切换。
    MeshDrawCommandStats summarizeMeshDrawCommands(const std::vector<MeshDrawCommand>& commands);

    // 纯 CPU 自检，不建窗口、不建设备；--draw-command-list-selftest 的退出码就是判据。
    bool selfTest(std::string& report);
}