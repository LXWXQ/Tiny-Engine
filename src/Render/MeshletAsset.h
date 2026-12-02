#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "Render/Meshlet.h"

// P6-3 运行时（S-M4 于 2026-11-30 冻结）：把 P6-1 离线切好的 clusters.idx 读进内存。
// 本接缝只冻结「装载器 + 内存镜像」；GPU 资源（簇缓冲、命令缓冲、pipeline）由 W-1 在
// MeshletCullPass 里自己建，不要往这个头里加 Vulkan 句柄。
namespace tiny::meshlet
{
    struct MeshletAsset
    {
        std::vector<MeshletClusterPacked> clusters;  // 簇记录，顺序与文件一致
        std::vector<float> positions;                // 3 × vertexCount，原始 float32
        std::vector<uint8_t> indices;                // 簇局部 u8，按簇切片首尾相接
        // 决策 120（资产 v2）：fileFlags 带 kFileFlagVertexAttributes 时这两段才有内容。
        std::vector<int8_t> normals;                 // 4 × vertexCount，int8 xyz + 1B 填充
        std::vector<uint16_t> uvs;                   // 2 × vertexCount，uint16 UNORM

        uint32_t lodCount = 0;
        uint32_t sourceTriangles = 0;
        uint32_t fileFlags = 0;

        bool empty() const { return clusters.empty(); }
        uint32_t vertexCount() const { return static_cast<uint32_t>(positions.size() / 3u); }
        uint32_t indexCount() const { return static_cast<uint32_t>(indices.size()); }
        bool hasVertexAttributes() const { return (fileFlags & kFileFlagVertexAttributes) != 0u; }
        void clear()
        {
            clusters.clear();
            positions.clear();
            indices.clear();
            normals.clear();
            uvs.clear();
            lodCount = 0;
            sourceTriangles = 0;
            fileFlags = 0;
        }
    };

    // 读 clusters.idx v1（格式见 src/Render/Meshlet.h）。失败返回 false 并写 error，
    // out 保持调用前的内容不动（调用方可以先填好默认值再读）。
    bool loadMeshletAsset(const char* path, MeshletAsset& out, std::string& error);

    // 纯 CPU 自检：只查格式常量与结构体尺寸，不需要资产文件；不碰文件系统。
    bool selfTestAsset(std::string& report);
}