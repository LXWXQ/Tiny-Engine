#pragma once
// P6 接缝（2026-11-30）：meshlet 磁盘/线上格式的唯一权威定义。
// 格式与位宽由集成者定；pack/unpack 在 src/Render/MeshletPacking.cpp（W-2）；
// 离线切分在 tools/meshlet/（W-1）。两边都只能按这里的字段顺序来，不许另立一套。
//
// clusters.idx v1（小端；偏移是"元素下标"不是字节偏移）：
//   [0] magic('MSCL') | [4] version | [8] clusterCount | [12] vertexCount
//   [16] indexCount   | [20] lodCount| [24] sourceTriangles | [28] fileFlags
//   [32] clusterCount*48B：MeshletClusterPacked（按 clusterIndex 顺序）
//   随后 vertexCount*12B：float3 位置；随后 indexCount*1B：u8 索引（指向全局顶点数组）
//   [fileFlags & kFileFlagVertexAttributes] 随后 vertexCount*4B 法线（int8 xyz + 1B 对齐）
//                                          随后 vertexCount*4B UV（uint16 u/v，UNORM）
//   属性段是决策 120 加的扩展：fileFlags 为 0 的旧资产照旧可读，version 保持 1。
// 约束：一个 cluster ≤64 顶点、≤124 三角形（124*3=372 ≤512）；索引位宽固定 8 位。

#include <cstddef>
#include <cstdint>
#include <string>

namespace tiny::meshlet
{
inline constexpr uint32_t kFileMagic = 0x4C43534Du; // 'MSCL'
inline constexpr uint32_t kFileVersion = 1u;
inline constexpr uint32_t kFileHeaderBytes = 32u;
inline constexpr uint32_t kClusterBytes = 48u;
inline constexpr uint32_t kFileFlagVertexAttributes = 1u << 0; // 决策 120：法线 + UV 段
inline constexpr uint32_t kNormalBytes = 4u;                   // int8 xyz + 1B 对齐
inline constexpr uint32_t kUvBytes = 4u;                       // uint16 u/v

inline constexpr uint32_t kMaxClusterVertices = 128u;   // 决策 124：给父层顶点预算留头寸（仍是 8 位索引装得下的范围）
inline constexpr uint32_t kMaxClusterTriangles = 255u;  // 决策 124：8 位字段满量程
inline constexpr uint32_t kDefaultIndexBits = 8u;

inline constexpr uint32_t kVertexCountBits = 14u;
inline constexpr uint32_t kPositionOffsetBits = 18u;
inline constexpr uint32_t kTriangleCountBits = 8u;
inline constexpr uint32_t kIndexBitsBits = 4u;
inline constexpr uint32_t kLodLevelBits = 4u;
inline constexpr uint32_t kClusterFlagsBits = 16u;

inline constexpr uint32_t kVertexCountMask = (1u << kVertexCountBits) - 1u;
inline constexpr uint32_t kPositionOffsetMask = (1u << kPositionOffsetBits) - 1u;
inline constexpr uint32_t kTriangleCountMask = (1u << kTriangleCountBits) - 1u;
inline constexpr uint32_t kIndexBitsMask = (1u << kIndexBitsBits) - 1u;
inline constexpr uint32_t kLodLevelMask = (1u << kLodLevelBits) - 1u;
inline constexpr uint32_t kClusterFlagsMask = (1u << kClusterFlagsBits) - 1u;

enum ClusterFlags : uint32_t
{
    kClusterFlagLeaf = 1u << 0,
    kClusterFlagHasParent = 1u << 1,
};

struct MeshletClusterPacked
{
    uint32_t word0;        // [0..13] vertexCount | [14..31] positionOffset
    uint32_t word1;        // [0..7] triCount | [8..11] indexBits | [12..15] lodLevel | [16..31] flags
    uint32_t vertexOffset; // 全局顶点数组元素偏移
    uint32_t indexOffset;  // 全局 u8 索引数组元素偏移
    float boundsCenter[3];
    float boundsRadius;
    float lodError;        // 世界单位误差，0 = 叶子
    uint32_t reserved[3];  // 维持 48 字节 / 16 字节对齐，留给 P6-5 可见性缓冲
};

static_assert(sizeof(MeshletClusterPacked) == kClusterBytes, "cluster 记录必须 48 字节");
static_assert(kClusterBytes % 16u == 0u, "cluster 记录必须 16 字节对齐");
static_assert(kMaxClusterVertices <= kVertexCountMask, "14 位装得下 128 顶点");
static_assert(kMaxClusterTriangles <= kTriangleCountMask, "8 位装得下 255 三角形");
static_assert(kDefaultIndexBits <= kIndexBitsMask, "4 位装得下 8 位索引宽度");

// 位域读写只做掩码与移位；范围检查在 MeshletPacking.cpp（W-2）。
inline uint32_t packWord0(uint32_t vertexCount, uint32_t positionOffset)
{
    return (vertexCount & kVertexCountMask) | ((positionOffset & kPositionOffsetMask) << kVertexCountBits);
}
inline uint32_t unpackVertexCount(uint32_t w) { return w & kVertexCountMask; }
inline uint32_t unpackPositionOffset(uint32_t w) { return (w >> kVertexCountBits) & kPositionOffsetMask; }

inline uint32_t packWord1(uint32_t triangleCount, uint32_t indexBits, uint32_t lodLevel, uint32_t flags)
{
    return (triangleCount & kTriangleCountMask) | ((indexBits & kIndexBitsMask) << kTriangleCountBits) |
           ((lodLevel & kLodLevelMask) << (kTriangleCountBits + kIndexBitsBits)) |
           ((flags & kClusterFlagsMask) << (kTriangleCountBits + kIndexBitsBits + kLodLevelBits));
}
inline uint32_t unpackTriangleCount(uint32_t w) { return w & kTriangleCountMask; }
inline uint32_t unpackIndexBits(uint32_t w) { return (w >> kTriangleCountBits) & kIndexBitsMask; }
inline uint32_t unpackLodLevel(uint32_t w) { return (w >> (kTriangleCountBits + kIndexBitsBits)) & kLodLevelMask; }
inline uint32_t unpackClusterFlags(uint32_t w)
{
    return (w >> (kTriangleCountBits + kIndexBitsBits + kLodLevelBits)) & kClusterFlagsMask;
}

// positionOffset 把 [0,1) 量化成 18 位；解码误差 ≤2^-18，这是 W-2 round-trip 的判据。
inline uint32_t encodePositionOffset(float v)
{
    if (!(v > 0.0f)) { return 0u; }
    const float scaled = v * static_cast<float>(1u << kPositionOffsetBits);
    if (scaled >= static_cast<float>(1u << kPositionOffsetBits)) { return kPositionOffsetMask; }
    return static_cast<uint32_t>(scaled);
}
inline float decodePositionOffset(uint32_t code)
{
    return static_cast<float>(code) / static_cast<float>(1u << kPositionOffsetBits);
}

// pack/unpack 的输入输出；round-trip 逐字段比的就是这一组。
struct MeshletClusterInput
{
    uint32_t vertexCount = 0;
    uint32_t triangleCount = 0;
    uint32_t indexBits = kDefaultIndexBits;
    uint32_t lodLevel = 0;
    uint32_t flags = 0;
    float positionOffsetNorm = 0.0f; // [0,1)
    uint32_t vertexOffset = 0;
    uint32_t indexOffset = 0;
    float boundsCenter[3] = {0.0f, 0.0f, 0.0f};
    float boundsRadius = 0.0f;
    float lodError = 0.0f;
};

// 以下三个由 W-2 在 src/Render/MeshletPacking.cpp 实现；接缝里是桩。
bool packCluster(const MeshletClusterInput& in, MeshletClusterPacked& out, std::string& error);
bool unpackCluster(const MeshletClusterPacked& in, MeshletClusterInput& out, std::string& error);
bool selfTest(std::string& report);
} // namespace tiny::meshlet