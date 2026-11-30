#include "Render/Meshlet.h"

namespace tiny::meshlet
{
// SEAM 桩（P6-2 未落地）：本文件整份由 W-2 替换。桩只做格式层自检，
// 让 --meshlet-selftest 在接缝当天就能跑出可判定的 PASS 行。
bool packCluster(const MeshletClusterInput&, MeshletClusterPacked&, std::string& error)
{
    error = "meshlet packing: stub (P6-2 not implemented)";
    return false;
}

bool unpackCluster(const MeshletClusterPacked&, MeshletClusterInput&, std::string& error)
{
    error = "meshlet packing: stub (P6-2 not implemented)";
    return false;
}

bool selfTest(std::string& report)
{
    report.clear();
    bool ok = true;
    const uint32_t w0 = packWord0(kMaxClusterVertices, kPositionOffsetMask);
    if (unpackVertexCount(w0) != kMaxClusterVertices) { report += "format: word0 vertexCount FAIL\n"; ok = false; }
    if (unpackPositionOffset(w0) != kPositionOffsetMask) { report += "format: word0 positionOffset FAIL\n"; ok = false; }
    const uint32_t w1 = packWord1(kMaxClusterTriangles, kDefaultIndexBits, 3u, kClusterFlagLeaf);
    if (unpackTriangleCount(w1) != kMaxClusterTriangles) { report += "format: word1 triangleCount FAIL\n"; ok = false; }
    if (unpackIndexBits(w1) != kDefaultIndexBits) { report += "format: word1 indexBits FAIL\n"; ok = false; }
    if (unpackLodLevel(w1) != 3u) { report += "format: word1 lodLevel FAIL\n"; ok = false; }
    if (unpackClusterFlags(w1) != kClusterFlagLeaf) { report += "format: word1 flags FAIL\n"; ok = false; }
    if (sizeof(MeshletClusterPacked) != kClusterBytes) { report += "format: cluster size FAIL\n"; ok = false; }
    const float probe = 0.5f;
    const float back = decodePositionOffset(encodePositionOffset(probe));
    const float tolerance = 1.0f / static_cast<float>(1u << kPositionOffsetBits);
    if (!(back <= probe + tolerance && back >= probe - tolerance)) { report += "format: positionOffset round-trip FAIL\n"; ok = false; }
    report += "meshlet format v1: cluster=48B maxVertex=64 maxTriangle=124 indexBits=8\n";
    report += "packing: stub (P6-2 pending)\n";
    report += ok ? "format checks: PASS" : "format checks: FAIL";
    return ok;
}
} // namespace tiny::meshlet