#include "Render/MeshletCullPass.h"

namespace tiny::meshlet
{
    bool MeshletCullPass::init(const MeshletClusterPacked* clusters, uint32_t clusterCount)
    {
        if (clusters != nullptr && clusterCount > 0) { clusters_.assign(clusters, clusters + clusterCount); }
        ready_ = true;
        return true;
    }

    void MeshletCullPass::shutdown()
    {
        clusters_.clear();
        ready_ = false;
    }

    void MeshletCullPass::cullCpu(const MeshletCullView& view,
                                  std::vector<MeshletDrawCommand>& outCommands,
                                  MeshletCullStats& outStats) const
    {
        // S-M2 桩：只报总数，不做任何剔除。W-1 在此实现视锥 / Hi-Z / LOD 三级否决。
        (void)view;
        outCommands.clear();
        outStats = MeshletCullStats{};
        outStats.clustersTotal = static_cast<uint32_t>(clusters_.size());
    }

    bool MeshletCullPass::selfTest(std::string& report) const
    {
        // S-M2 桩：格式自检（间接命令布局），剔除判据待 W-1 实现。
        report = "meshlet cull: indirect command 20B, view flags 3, stub (P6-3 pending)";
        return sizeof(MeshletDrawCommand) == 20;
    }
}