#include "Render/MeshDrawCommandList.h"

namespace tiny::mesh
{
    uint32_t sortMeshDrawCommands(std::vector<MeshDrawCommand>& commands)
    {
        // S-M3 桩：只写 sortKey，不排序。P3 命令表（W-2）替换成真正的稳定桶排序。
        for (MeshDrawCommand& command : commands)
        {
            command.sortKey = (command.pipelineKey << 16) | (command.materialId & 0xFFFFu);
        }
        return static_cast<uint32_t>(commands.size());
    }

    MeshDrawCommandStats summarizeMeshDrawCommands(const std::vector<MeshDrawCommand>& commands)
    {
        // S-M3 桩：只数条数，切换次数留 0。
        MeshDrawCommandStats stats;
        stats.commands = static_cast<uint32_t>(commands.size());
        return stats;
    }

    bool selfTest(std::string& report)
    {
        // S-M3 桩：格式自检（字段顺序、默认值），排序口径待 P3 实现后替换。
        std::string line;
        line += "draw command list: ";
        line += "sizeof=" + std::to_string(sizeof(MeshDrawCommand));
        line += " stub (P3 pending)";
        report = line;
        return true;
    }
}