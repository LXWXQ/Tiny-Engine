#include "Render/MeshletCullPass.h"

// TINY_SHADER_DIR 由 CMake 生成的 AssetPaths.h 提供（构建期路径宏）。
#include "AssetPaths.h"
#include "Core/FrameInFlight.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

// P6-3: cluster culling (frustum -> Hi-Z -> LOD), CPU reference implementation.
//
// The three stages run in rejection order, exactly like the GPU cluster_cull
// pass is meant to run them:
//
//   1. frustum: six planes extracted from MeshletCullView::viewProjection
//      (Gribb-Hartmann, Vulkan clip space z in [0,1]). A cluster is rejected
//      only when the sphere is strictly outside a plane, so a sphere tangent to
//      a plane stays visible and the decision cannot flicker.
//   2. Hi-Z: runs only when hzbTexelX and hzbTexelY are both > 0 and
//      kCullViewFlagHzb is set. The hull of the cluster sphere is sampled
//      against a hierarchical max-depth pyramid; a cluster is rejected only when
//      every covered texel is closer than the sphere's nearest depth.
//   3. LOD: one level per lineage. Cluster families follow the clusters.idx v1
//      convention written by tools/meshlet/meshlet_split.cpp: clusters are
//      stored level-major (level 0 = leaves first) and the four children of a
//      level L+1 cluster i are the level L clusters [4*i, 4*i+4). A lineage
//      therefore emits exactly one cluster, never two levels of one chain.
//
// The frozen MeshletCullView carries no depth texture, so the runtime Hi-Z stage
// is a pass-through unless a pyramid is installed (see gCpuHzb below); the GPU
// path will bind the real pyramid instead. Everything here is deterministic: no
// hash ordering, allocation order or floating point state leaks into the output.

namespace tiny::meshlet
{
namespace
{
    constexpr uint32_t kGroupSize = 4u;

    // Screen radius in pixels that maps to LOD 0. Every coarser level halves it.
    // Decision 125: QEM assets made level 1/2 usable, so the default LOD base moved 64 -> 128 px
// (measured: -24.6% submitted triangles for a 0.56% pixel difference against all-L0).
constexpr float kLodBaseRadiusPixels = 128.0f;

    // Depths closer than this count as the same surface, so geometry sitting
    // exactly on an occluder keeps its stable decision.
    constexpr float kDepthBias = 1.0e-5f;

    // Guards the homogeneous divide when a sphere center lands on the eye plane.
    constexpr float kMinW = 1.0e-6f;

    struct Plane
    {
        float a = 0.0f;
        float b = 0.0f;
        float c = 0.0f;
        float d = 0.0f;
    };

    struct Frustum
    {
        Plane planes[6];
        bool valid = false;
    };

    struct ClipPoint
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float w = 0.0f;
    };

    ClipPoint projectPoint(const float* vp, const float p[3])
    {
        ClipPoint c;
        c.x = vp[0] * p[0] + vp[4] * p[1] + vp[8] * p[2] + vp[12];
        c.y = vp[1] * p[0] + vp[5] * p[1] + vp[9] * p[2] + vp[13];
        c.z = vp[2] * p[0] + vp[6] * p[1] + vp[10] * p[2] + vp[14];
        c.w = vp[3] * p[0] + vp[7] * p[1] + vp[11] * p[2] + vp[15];
        return c;
    }

    bool makePlane(const float* primary, const float* secondary, float secondarySign, Plane& out)
    {
        out.a = primary[0] + secondarySign * secondary[0];
        out.b = primary[1] + secondarySign * secondary[1];
        out.c = primary[2] + secondarySign * secondary[2];
        out.d = primary[3] + secondarySign * secondary[3];
        const float len = std::sqrt(out.a * out.a + out.b * out.b + out.c * out.c);
        if (!(len > 1.0e-12f))
        {
            return false;
        }
        const float inv = 1.0f / len;
        out.a *= inv;
        out.b *= inv;
        out.c *= inv;
        out.d *= inv;
        return true;
    }

    // viewProjection is column-major: vp[column * 4 + row].
    Frustum buildFrustum(const float* vp)
    {
        float row[4][4];
        for (int r = 0; r < 4; ++r)
        {
            for (int c = 0; c < 4; ++c)
            {
                row[r][c] = vp[c * 4 + r];
            }
        }

        Frustum frustum;
        frustum.valid = true;
        // left, right, bottom, top, near, far
        frustum.valid = makePlane(row[3], row[0], +1.0f, frustum.planes[0]) && frustum.valid;
        frustum.valid = makePlane(row[3], row[0], -1.0f, frustum.planes[1]) && frustum.valid;
        frustum.valid = makePlane(row[3], row[1], +1.0f, frustum.planes[2]) && frustum.valid;
        frustum.valid = makePlane(row[3], row[1], -1.0f, frustum.planes[3]) && frustum.valid;
        // Vulkan clip space has z in [0,1], so the near plane is row2 alone.
        frustum.valid = makePlane(row[2], row[2], 0.0f, frustum.planes[4]) && frustum.valid;
        frustum.valid = makePlane(row[3], row[2], -1.0f, frustum.planes[5]) && frustum.valid;
        return frustum;
    }

    // Strict comparison: a sphere tangent to the plane (distance == -radius) is
    // still inside, which keeps the decision stable across resubmissions.
    bool sphereOutsidePlane(const Plane& plane, const float center[3], float radius)
    {
        const float dist = plane.a * center[0] + plane.b * center[1] + plane.c * center[2] + plane.d;
        return dist < -radius;
    }

    bool sphereOutsideFrustum(const Frustum& frustum, const float center[3], float radius)
    {
        if (!frustum.valid)
        {
            return false;
        }
        for (int i = 0; i < 6; ++i)
        {
            if (sphereOutsidePlane(frustum.planes[i], center, radius))
            {
                return true;
            }
        }
        return false;
    }

    // Screen-space radius in pixels. A center on or behind the eye plane reports
    // infinity, which selects the finest level instead of a meaningless size.
    float screenRadiusPixels(const float* vp, const float center[3], float radius, uint32_t viewportHeight)
    {
        const ClipPoint c = projectPoint(vp, center);
        if (!(c.w > kMinW))
        {
            return std::numeric_limits<float>::infinity();
        }
        const float scaleY = std::sqrt(vp[1] * vp[1] + vp[5] * vp[5] + vp[9] * vp[9]);
        return radius * 0.5f * static_cast<float>(viewportHeight) * scaleY / c.w;
    }

    // level 0 is the finest (leaves); a larger screen radius means a finer level.
    uint32_t selectLodLevel(float pixelRadius, float basePixels, uint32_t lodBias, uint32_t levelCount)
    {
        if (levelCount <= 1u)
        {
            return 0u;
        }
        uint32_t level = 0u;
        if (pixelRadius > 0.0f && std::isfinite(pixelRadius))
        {
            const float base = (basePixels > 1.0f) ? basePixels : kLodBaseRadiusPixels;
            const float ratio = base / pixelRadius;
            while (level + 1u < levelCount && ratio >= static_cast<float>(1u << (level + 1u)))
            {
                ++level;
            }
        }
        const uint64_t biased = static_cast<uint64_t>(level) + static_cast<uint64_t>(lodBias);
        if (biased >= static_cast<uint64_t>(levelCount))
        {
            return levelCount - 1u;
        }
        return static_cast<uint32_t>(biased);
    }

    // ---------------------------------------------------------------------
    // Hi-Z
    // ---------------------------------------------------------------------
    // Max-depth pyramid: level 0 is hzbTexelX x hzbTexelY, every further level
    // halves both dimensions with a max reduction (down to 1x1).
    struct HzbPyramid
    {
        std::vector<float> mips;
        std::array<uint32_t, 16> offsets{};
        std::array<uint32_t, 16> widths{};
        std::array<uint32_t, 16> heights{};
        uint32_t levels = 0;
    };

    // Only the CPU self-test installs a pyramid: the frozen MeshletCullView has
    // no depth binding, so production frames run with this empty and the Hi-Z
    // stage is a pass-through until the GPU path binds the real pyramid.
    HzbPyramid gCpuHzb;

    void clearCpuHzb()
    {
        gCpuHzb = HzbPyramid{};
    }

    void buildHzbPyramid(const std::vector<float>& base, uint32_t width, uint32_t height, HzbPyramid& out)
    {
        out = HzbPyramid{};
        if (width == 0u || height == 0u || base.size() < static_cast<size_t>(width) * height)
        {
            return;
        }
        out.widths[0] = width;
        out.heights[0] = height;
        out.offsets[0] = 0;
        out.mips = base;
        out.levels = 1;
        while (out.levels < out.widths.size())
        {
            const uint32_t prevLevel = out.levels - 1u;
            const uint32_t pw = out.widths[prevLevel];
            const uint32_t ph = out.heights[prevLevel];
            if (pw <= 1u && ph <= 1u)
            {
                break;
            }
            const uint32_t w = std::max(1u, pw / 2u);
            const uint32_t h = std::max(1u, ph / 2u);
            const uint32_t offset = static_cast<uint32_t>(out.mips.size());
            out.mips.resize(out.mips.size() + static_cast<size_t>(w) * h);
            for (uint32_t y = 0; y < h; ++y)
            {
                for (uint32_t x = 0; x < w; ++x)
                {
                    float m = 0.0f;
                    for (uint32_t dy = 0; dy < 2u; ++dy)
                    {
                        for (uint32_t dx = 0; dx < 2u; ++dx)
                        {
                            const uint32_t sx = std::min(pw - 1u, x * 2u + dx);
                            const uint32_t sy = std::min(ph - 1u, y * 2u + dy);
                            m = std::max(m, out.mips[out.offsets[prevLevel] + sy * pw + sx]);
                        }
                    }
                    out.mips[offset + y * w + x] = m;
                }
            }
            out.offsets[out.levels] = offset;
            out.widths[out.levels] = w;
            out.heights[out.levels] = h;
            ++out.levels;
        }
    }

    float hzbMaxOverRect(const HzbPyramid& hzb, uint32_t level, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
    {
        const uint32_t w = hzb.widths[level];
        const uint32_t offset = hzb.offsets[level];
        float m = 0.0f;
        for (uint32_t y = y0; y <= y1; ++y)
        {
            for (uint32_t x = x0; x <= x1; ++x)
            {
                m = std::max(m, hzb.mips[offset + y * w + x]);
            }
        }
        return m;
    }

    // Rejects only when every texel under the hull is strictly closer than the
    // sphere's nearest depth, so an occluder anywhere in the hull keeps the
    // cluster alive.
    bool hzbOccludesSphere(const HzbPyramid& hzb, float rectX0, float rectY0, float rectX1, float rectY1,
                           float nearestDepth)
    {
        if (hzb.levels == 0u)
        {
            return false;
        }
        const uint32_t baseWidth = hzb.widths[0];
        const uint32_t baseHeight = hzb.heights[0];
        const float x0 = std::max(rectX0, 0.0f);
        const float y0 = std::max(rectY0, 0.0f);
        const float x1 = std::min(rectX1, static_cast<float>(baseWidth));
        const float y1 = std::min(rectY1, static_cast<float>(baseHeight));
        if (!(x1 > x0) || !(y1 > y0))
        {
            return false;
        }

        // Coarsest level whose texel still fits twice inside the hull, so the max
        // covers the hull instead of the whole screen.
        uint32_t level = 0u;
        const float rectW = x1 - x0;
        const float rectH = y1 - y0;
        while (level + 1u < hzb.levels)
        {
            const float texel = static_cast<float>(1u << (level + 1u));
            if (texel > rectW || texel > rectH)
            {
                break;
            }
            ++level;
        }

        const uint32_t w = hzb.widths[level];
        const uint32_t h = hzb.heights[level];
        const float invTexel = 1.0f / static_cast<float>(1u << level);
        const uint32_t tx0 = std::min(w - 1u, static_cast<uint32_t>(x0 * invTexel));
        const uint32_t ty0 = std::min(h - 1u, static_cast<uint32_t>(y0 * invTexel));
        const uint32_t tx1 = std::min(w - 1u, static_cast<uint32_t>(x1 * invTexel));
        const uint32_t ty1 = std::min(h - 1u, static_cast<uint32_t>(y1 * invTexel));
        const float occluder = hzbMaxOverRect(hzb, level, tx0, ty0, tx1, ty1);
        return nearestDepth > occluder + kDepthBias;
    }

    // Conservative Hi-Z query for one cluster. Returns false whenever the view
    // does not actually carry a pyramid, which is the production case today.
    bool hzbCullsCluster(const MeshletCullView& view, const MeshletClusterPacked& cluster)
    {
        if (gCpuHzb.levels == 0u)
        {
            return false;
        }
        const uint32_t width = gCpuHzb.widths[0];
        const uint32_t height = gCpuHzb.heights[0];
        if (width == 0u || height == 0u)
        {
            return false;
        }

        const ClipPoint c = projectPoint(view.viewProjection, cluster.boundsCenter);
        if (!(c.w > kMinW))
        {
            // Center on or behind the eye: the hull is unbounded, so Hi-Z cannot
            // conclude occlusion.
            return false;
        }
        const float ndcX = c.x / c.w;
        const float ndcY = c.y / c.w;
        const float ndcZ = c.z / c.w;
        const float scaleY = std::sqrt(view.viewProjection[1] * view.viewProjection[1] +
                                      view.viewProjection[5] * view.viewProjection[5] +
                                      view.viewProjection[9] * view.viewProjection[9]);
        const float scaleZ = std::sqrt(view.viewProjection[2] * view.viewProjection[2] +
                                       view.viewProjection[6] * view.viewProjection[6] +
                                       view.viewProjection[10] * view.viewProjection[10]);
        const float radiusNdc = cluster.boundsRadius * scaleY / c.w;
        const float radiusDepth = cluster.boundsRadius * scaleZ / c.w;

        const float toTexelX = 0.5f * static_cast<float>(width);
        const float toTexelY = 0.5f * static_cast<float>(height);
        const float rectX0 = (ndcX - radiusNdc + 1.0f) * toTexelX;
        const float rectX1 = (ndcX + radiusNdc + 1.0f) * toTexelX;
        const float rectY0 = (ndcY - radiusNdc + 1.0f) * toTexelY;
        const float rectY1 = (ndcY + radiusNdc + 1.0f) * toTexelY;
        const float nearestDepth = ndcZ - radiusDepth;
        return hzbOccludesSphere(gCpuHzb, rectX0, rectY0, rectX1, rectY1, nearestDepth);
    }

    MeshletDrawCommand makeCommand(const MeshletClusterPacked& cluster, uint32_t clusterIndex)
    {
        MeshletDrawCommand cmd;
        cmd.indexCount = unpackTriangleCount(cluster.word1) * 3u;
        cmd.instanceCount = 1u;
        cmd.firstIndex = cluster.indexOffset;
        cmd.vertexOffset = static_cast<int32_t>(cluster.vertexOffset);
        cmd.firstInstance = clusterIndex;
        return cmd;
    }

    struct LevelBands
    {
        std::vector<uint32_t> start; // start[level] .. start[level + 1]
        uint32_t count = 0;
        bool levelMajor = false;
    };

    // Rebuilds the level bands from the packed lodLevel field. The file format is
    // level-major; if a caller hands over something else the bands collapse into
    // one level so culling stays correct (just without LOD selection).
    LevelBands collectLevelBands(const std::vector<MeshletClusterPacked>& clusters)
    {
        LevelBands bands;
        if (clusters.empty())
        {
            return bands;
        }
        bands.start.push_back(0u);
        bool monotonic = true;
        for (size_t i = 1; i < clusters.size(); ++i)
        {
            const uint32_t prev = unpackLodLevel(clusters[i - 1u].word1);
            const uint32_t cur = unpackLodLevel(clusters[i].word1);
            if (cur < prev)
            {
                monotonic = false;
                break;
            }
            if (cur != prev)
            {
                bands.start.push_back(static_cast<uint32_t>(i));
            }
        }
        if (!monotonic)
        {
            bands.start.clear();
            bands.start.push_back(0u);
            bands.start.push_back(static_cast<uint32_t>(clusters.size()));
            bands.count = 1u;
            bands.levelMajor = false;
            return bands;
        }
        bands.start.push_back(static_cast<uint32_t>(clusters.size()));
        bands.count = static_cast<uint32_t>(bands.start.size()) - 1u;
        bands.levelMajor = true;
        return bands;
    }

    uint32_t bandBegin(const LevelBands& bands, uint32_t level)
    {
        if (level >= bands.count)
        {
            return 0u;
        }
        return bands.start[level];
    }

    uint32_t bandSize(const LevelBands& bands, uint32_t level)
    {
        if (level >= bands.count)
        {
            return 0u;
        }
        return bands.start[level + 1u] - bands.start[level];
    }

    // Leaf coverage of a node, used to prove that no two emitted clusters cover
    // the same leaf range (one level per lineage).
    void leafRange(uint32_t level, uint32_t index, uint32_t& begin, uint32_t& end)
    {
        begin = index;
        for (uint32_t i = 0; i < level; ++i)
        {
            begin *= kGroupSize;
        }
        uint32_t span = 1u;
        for (uint32_t i = 0; i < level; ++i)
        {
            span *= kGroupSize;
        }
        end = begin + span;
    }

    // Top-down selection: a node is emitted when some leaf below it asks for its
    // level, otherwise the walk descends. Invisible nodes are dropped with their
    // whole subtree, which is what the GPU does too.
    void selectNode(const std::vector<MeshletClusterPacked>& clusters,
                    const LevelBands& bands,
                    const std::vector<uint8_t>& visible,
                    const std::vector<std::vector<uint32_t>>& agg,
                    uint32_t level,
                    uint32_t index,
                    std::vector<uint32_t>& out)
    {
        if (level >= bands.count)
        {
            return;
        }
        if (index >= bandSize(bands, level))
        {
            return;
        }
        const uint32_t clusterIndex = bandBegin(bands, level) + index;
        if (clusterIndex >= clusters.size())
        {
            return;
        }
        // 决策 118：只有「本节点可见且被选中」才拦截子树。节点自己被剔除时继续往下问，
        // 因为粗层的包围球不是细层顶点的保守上界（详见 shaders/cluster_cull.comp 的
        // stageSelect 注释），把子层一起丢掉会让画面出现条带空洞。
        const bool nodeVisible = visible[clusterIndex];
        if (nodeVisible && (agg[level][index] >= level || level == 0u))
        {
            out.push_back(clusterIndex);
            return;
        }
        if (level == 0u)
        {
            return;
        }
        for (uint32_t child = 0; child < kGroupSize; ++child)
        {
            selectNode(clusters, bands, visible, agg, level - 1u, index * kGroupSize + child, out);
        }
    }

    void fillIdentityViewProjection(float* vp)
    {
        for (int i = 0; i < 16; ++i)
        {
            vp[i] = 0.0f;
        }
        vp[0] = 1.0f;
        vp[5] = 1.0f;
        vp[10] = 1.0f;
        vp[15] = 1.0f;
    }

    // Vulkan-style perspective, camera at the origin looking down -z.
    void fillPerspective(float* vp, float fovYRadians, float aspect, float nearZ, float farZ)
    {
        for (int i = 0; i < 16; ++i)
        {
            vp[i] = 0.0f;
        }
        const float f = 1.0f / std::tan(fovYRadians * 0.5f);
        vp[0] = f / aspect;
        vp[5] = f;
        vp[10] = farZ / (nearZ - farZ);
        vp[11] = -1.0f;
        vp[14] = nearZ * farZ / (nearZ - farZ);
    }

    struct SceneBuilder
    {
        std::vector<MeshletClusterPacked> clusters;

        void add(uint32_t level, uint32_t flags, uint32_t vertexOffset, uint32_t indexOffset, uint32_t vertexCount,
                 uint32_t triangleCount, float cx, float cy, float cz, float radius, float lodError)
        {
            MeshletClusterPacked c{};
            c.word0 = packWord0(vertexCount, 0u);
            c.word1 = packWord1(triangleCount, 8u, level, flags);
            c.vertexOffset = vertexOffset;
            c.indexOffset = indexOffset;
            c.boundsCenter[0] = cx;
            c.boundsCenter[1] = cy;
            c.boundsCenter[2] = cz;
            c.boundsRadius = radius;
            c.lodError = lodError;
            clusters.push_back(c);
        }
    };

    // GPU/CPU 一致性自检的产物：checks 逐条并进 selfTest 的编号，lines 是报告里的
    // 说明行（设备名、skip 原因、真实资产路径）。
    struct GpuParityReport
    {
        bool available = false;
        bool ran = false;
        std::string note;
        std::vector<std::pair<bool, std::string>> checks;
        std::vector<std::string> lines;
    };

    GpuParityReport runGpuParity();

    bool sameCommand(const MeshletDrawCommand& a, const MeshletDrawCommand& b)
    {
        return a.indexCount == b.indexCount && a.instanceCount == b.instanceCount && a.firstIndex == b.firstIndex &&
               a.vertexOffset == b.vertexOffset && a.firstInstance == b.firstInstance;
    }
} // namespace

// =========================================================================
// P6-3 runtime: GPU path (cluster_cull.comp)
// =========================================================================
//
// Layout contract between this file and shaders/cluster_cull.comp:
//   set 0, binding 0  clusters   MeshletClusterPacked[clusterCount]   (48 B each)
//   set 0, binding 1  commands   VkDrawIndexedIndirectCommand[]       (20 B each)
//   set 0, binding 2  hzb        float[maxDepthPyramidTexels]         (max-depth, level 0 first)
//   set 0, binding 3  state      uint[clusterCount]                   (scratch: visible/emitted/dead/demand/agg)
//   set 0, binding 4  bands      uint[levelCount + 1]                 (level -> first cluster index)
//   set 0, binding 5  counters   uint[viewCount]                      (commands written per view)
//   set 0, binding 6  scratch    uint[2*numChunks + 2*numSupers]      (parallel compaction, stages 5..9)
//   set 0, binding 7  indexBase  uint32[clusterCount + 1]             (per cluster start in the
//                                                                      expanded index table; the run
//                                                                      arm commands point into it)
//
// The Hi-Z buffer is a flat max-depth pyramid: level 0 is hzbTexelX x hzbTexelY,
// every further level halves both dimensions (floor, clamped to 1) exactly like
// buildHzbPyramid does on the CPU.
namespace
{
    constexpr uint32_t kCullWorkgroupSize = 64u;

    // 最近一次 GPU 初始化/录制的失败原因，selfTest 用它写报告。
    std::string gLastGpuError;

    // std430 / C++ layout shared with the shader's push constant block.
    struct CullPushConstants
    {
        float viewProjection[16];
        uint32_t clusterCount;
        uint32_t levelCount;
        uint32_t level;
        uint32_t stage;
        uint32_t viewIndex;
        uint32_t maxCommands;
        uint32_t flags;
        uint32_t lodBias;
        float viewportHeight;
        float hzbWidth;
        float hzbHeight;
        uint32_t mode;
        uint32_t debugInstances;
        float lodBasePixels;
    };
    static_assert(sizeof(CullPushConstants) == 120u, "cluster_cull.comp 的 push constant 必须是 120 字节");
    static_assert(offsetof(CullPushConstants, mode) == 108u, "mode 之后只剩 debugInstances 一个字段");
    static_assert(offsetof(CullPushConstants, debugInstances) == 112u, "debugInstances 必须在 mode 之后");
    static_assert(offsetof(CullPushConstants, lodBasePixels) == 116u, "lodBasePixels 必须在 debugInstances 之后");

    struct GpuBuffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
    };

    uint32_t findMemoryTypeIndex(VkPhysicalDevice physical, uint32_t typeBits, VkMemoryPropertyFlags props)
    {
        VkPhysicalDeviceMemoryProperties memoryProperties{};
        vkGetPhysicalDeviceMemoryProperties(physical, &memoryProperties);
        for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i)
        {
            if ((typeBits & (1u << i)) != 0u &&
                (memoryProperties.memoryTypes[i].propertyFlags & props) == props)
            {
                return i;
            }
        }
        return UINT32_MAX;
    }

    GpuBuffer createGpuBuffer(VkDevice device, VkPhysicalDevice physical, VkDeviceSize size,
                              VkBufferUsageFlags usage, VkMemoryPropertyFlags props, std::string& error)
    {
        GpuBuffer out;
        out.size = (size == 0u) ? 16u : size;
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = out.size;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device, &info, nullptr, &out.buffer) != VK_SUCCESS)
        {
            error = "vkCreateBuffer failed";
            return out;
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, out.buffer, &requirements);
        const uint32_t typeIndex = findMemoryTypeIndex(physical, requirements.memoryTypeBits, props);
        if (typeIndex == UINT32_MAX)
        {
            error = "no memory type for buffer";
            vkDestroyBuffer(device, out.buffer, nullptr);
            out.buffer = VK_NULL_HANDLE;
            return out;
        }
        VkMemoryAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = typeIndex;
        if (vkAllocateMemory(device, &allocate, nullptr, &out.memory) != VK_SUCCESS)
        {
            error = "vkAllocateMemory failed";
            vkDestroyBuffer(device, out.buffer, nullptr);
            out.buffer = VK_NULL_HANDLE;
            return out;
        }
        if (vkBindBufferMemory(device, out.buffer, out.memory, 0) != VK_SUCCESS)
        {
            error = "vkBindBufferMemory failed";
            vkDestroyBuffer(device, out.buffer, nullptr);
            vkFreeMemory(device, out.memory, nullptr);
            out.buffer = VK_NULL_HANDLE;
            out.memory = VK_NULL_HANDLE;
            return out;
        }
        return out;
    }

    void destroyGpuBuffer(VkDevice device, GpuBuffer& buffer)
    {
        if (buffer.buffer != VK_NULL_HANDLE)
        {
            vkDestroyBuffer(device, buffer.buffer, nullptr);
        }
        if (buffer.memory != VK_NULL_HANDLE)
        {
            vkFreeMemory(device, buffer.memory, nullptr);
        }
        buffer = GpuBuffer{};
    }

    bool writeGpuBuffer(VkDevice device, const GpuBuffer& buffer, const void* data, VkDeviceSize size)
    {
        if (buffer.buffer == VK_NULL_HANDLE || data == nullptr || size > buffer.size)
        {
            return false;
        }
        void* mapped = nullptr;
        if (vkMapMemory(device, buffer.memory, 0, size, 0, &mapped) != VK_SUCCESS)
        {
            return false;
        }
        std::memcpy(mapped, data, static_cast<size_t>(size));
        vkUnmapMemory(device, buffer.memory);
        return true;
    }

    bool readGpuBuffer(VkDevice device, const GpuBuffer& buffer, void* data, VkDeviceSize size)
    {
        if (buffer.buffer == VK_NULL_HANDLE || data == nullptr || size > buffer.size)
        {
            return false;
        }
        void* mapped = nullptr;
        if (vkMapMemory(device, buffer.memory, 0, size, 0, &mapped) != VK_SUCCESS)
        {
            return false;
        }
        std::memcpy(data, mapped, static_cast<size_t>(size));
        vkUnmapMemory(device, buffer.memory);
        return true;
    }

    std::vector<uint8_t> readSpirvFile(const char* path, std::string& error)
    {
        std::vector<uint8_t> bytes;
        std::FILE* file = std::fopen(path, "rb");
        if (file == nullptr)
        {
            error = std::string("cannot open shader ") + path;
            return bytes;
        }
        std::fseek(file, 0, SEEK_END);
        const long length = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);
        if (length > 0)
        {
            bytes.resize(static_cast<size_t>(length));
            if (std::fread(bytes.data(), 1u, bytes.size(), file) != bytes.size())
            {
                error = std::string("cannot read shader ") + path;
                bytes.clear();
            }
        }
        std::fclose(file);
        if (bytes.size() % 4u != 0u)
        {
            error = std::string("shader size is not a multiple of 4: ") + path;
            bytes.clear();
        }
        return bytes;
    }
}

// GPU 资源只在 .cpp 里定义：头文件保持纯接口，CPU-only 调用方不需要看到任何
// Vulkan 句柄或分配细节。
struct MeshletCullPass::GpuState
{
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kFramesInFlight> sets{};
    uint32_t setCursor = 0u;

    GpuBuffer clusterTable;
    GpuBuffer state;
    GpuBuffer bands;
    GpuBuffer commands;
    GpuBuffer counters;
    GpuBuffer hzbDummy;
    GpuBuffer compact;

    std::vector<uint32_t> bandStarts;
    uint32_t clusterCount = 0;
    uint32_t levelCount = 1;
    uint32_t mode = 0;
    uint32_t maxCommands = 0;

    void destroy(VkDevice dev)
    {
        destroyGpuBuffer(dev, clusterTable);
        destroyGpuBuffer(dev, state);
        destroyGpuBuffer(dev, bands);
        destroyGpuBuffer(dev, commands);
        destroyGpuBuffer(dev, counters);
        destroyGpuBuffer(dev, hzbDummy);
        destroyGpuBuffer(dev, compact);
        if (pool != VK_NULL_HANDLE) { vkDestroyDescriptorPool(dev, pool, nullptr); pool = VK_NULL_HANDLE; }
        if (pipeline != VK_NULL_HANDLE) { vkDestroyPipeline(dev, pipeline, nullptr); pipeline = VK_NULL_HANDLE; }
        if (pipelineLayout != VK_NULL_HANDLE) { vkDestroyPipelineLayout(dev, pipelineLayout, nullptr); pipelineLayout = VK_NULL_HANDLE; }
        if (setLayout != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(dev, setLayout, nullptr); setLayout = VK_NULL_HANDLE; }
    }
};

bool MeshletCullPass::init(const MeshletClusterPacked* clusters, uint32_t clusterCount)
{
    clusters_.clear();
    if (clusters != nullptr && clusterCount > 0u)
    {
        clusters_.assign(clusters, clusters + clusterCount);
    }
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
    outCommands.clear();
    outStats = MeshletCullStats{};

    const uint32_t total = static_cast<uint32_t>(clusters_.size());
    outStats.clustersTotal = total;
    if (total == 0u)
    {
        return;
    }

    const LevelBands bands = collectLevelBands(clusters_);
    const Frustum frustum = buildFrustum(view.viewProjection);
    const bool frustumEnabled = frustum.valid && ((view.flags & kCullViewFlagFrustum) != 0u);
    const bool hzbEnabled =
        ((view.flags & kCullViewFlagHzb) != 0u) && view.hzbTexelX > 0.0f && view.hzbTexelY > 0.0f;

    // Stage 1 and 2 run over every cluster, so the stats buckets always add up
    // to clustersTotal no matter which level the LOD stage later picks.
    std::vector<uint8_t> visible(total, 0u);
    for (uint32_t i = 0; i < total; ++i)
    {
        const MeshletClusterPacked& cluster = clusters_[i];
        if (frustumEnabled && sphereOutsideFrustum(frustum, cluster.boundsCenter, cluster.boundsRadius))
        {
            ++outStats.clustersFrustumCulled;
            continue;
        }
        if (hzbEnabled && hzbCullsCluster(view, cluster))
        {
            ++outStats.clustersHzbCulled;
            continue;
        }
        visible[i] = 1u;
    }

    std::vector<uint32_t> emitted;
    emitted.reserve(total);
    if (bands.levelMajor && bands.count >= 2u)
    {
        // Stage 3: pick one level per lineage. Without kCullViewFlagLod every
        // lineage drops to its finest level, which is the safest choice when the
        // caller has not asked for distance based LOD.
        const bool lodEnabled = (view.flags & kCullViewFlagLod) != 0u;
        std::vector<std::vector<uint32_t>> agg(bands.count);
        const uint32_t leafCount = bandSize(bands, 0u);
        agg[0].assign(leafCount, 0u);
        for (uint32_t i = 0; i < leafCount; ++i)
        {
            const MeshletClusterPacked& leaf = clusters_[bandBegin(bands, 0u) + i];
            if (!lodEnabled)
            {
                agg[0][i] = 0u;
                continue;
            }
            const float pixelRadius = screenRadiusPixels(view.viewProjection, leaf.boundsCenter, leaf.boundsRadius,
                                                         view.viewportHeight);
            agg[0][i] = selectLodLevel(pixelRadius, view.lodBasePixels, view.lodBias, bands.count);
        }
        for (uint32_t level = 1u; level < bands.count; ++level)
        {
            const uint32_t size = bandSize(bands, level);
            agg[level].assign(size, 0u);
            for (uint32_t i = 0; i < size; ++i)
            {
                uint32_t best = 0u;
                for (uint32_t child = 0; child < kGroupSize; ++child)
                {
                    const uint32_t childIndex = i * kGroupSize + child;
                    if (childIndex < agg[level - 1u].size())
                    {
                        best = std::max(best, agg[level - 1u][childIndex]);
                    }
                }
                agg[level][i] = best;
            }
        }
        const uint32_t top = bands.count - 1u;
        for (uint32_t i = 0; i < bandSize(bands, top); ++i)
        {
            selectNode(clusters_, bands, visible, agg, top, i, emitted);
        }
    }
    else
    {
        for (uint32_t i = 0; i < total; ++i)
        {
            if (visible[i] != 0u)
            {
                emitted.push_back(i);
            }
        }
    }

    std::sort(emitted.begin(), emitted.end());
    outCommands.reserve(emitted.size());
    for (uint32_t index : emitted)
    {
        outCommands.push_back(makeCommand(clusters_[index], index));
    }

    uint32_t visibleCount = 0u;
    for (uint32_t i = 0; i < total; ++i)
    {
        if (visible[i] != 0u)
        {
            ++visibleCount;
        }
    }
    const uint32_t emittedCount = static_cast<uint32_t>(outCommands.size());
    outStats.clustersEmitted = emittedCount;
    outStats.clustersLodCulled = (visibleCount >= emittedCount) ? (visibleCount - emittedCount) : 0u;
}

bool MeshletCullPass::selfTest(std::string& report) const
{
    report.clear();
    clearCpuHzb();

    uint32_t checks = 0u;
    bool gpuParityAvailable = false;
    auto expect = [&](bool condition, const char* what) -> bool {
        ++checks;
        char line[256];
        std::snprintf(line, sizeof(line), "[meshlet-cull] check %u %s: %s\n", checks, what,
                      condition ? "ok" : "FAIL");
        report += line;
        return condition;
    };
    auto fail = [&](const char* what) {
        report += "[meshlet-cull] selfTest aborted at ";
        report += what;
        report += "\n";
        clearCpuHzb();
        return false;
    };

    // 1. empty input must produce no work and no commands.
    {
        MeshletCullPass pass;
        if (!expect(pass.init(nullptr, 0u) && pass.ready(), "empty input init")) { return fail("check 1"); }
        MeshletCullView view;
        fillIdentityViewProjection(view.viewProjection);
        std::vector<MeshletDrawCommand> commands;
        MeshletCullStats stats;
        pass.cullCpu(view, commands, stats);
        const bool ok = stats.clustersTotal == 0u && stats.clustersFrustumCulled == 0u &&
                        stats.clustersHzbCulled == 0u && stats.clustersLodCulled == 0u &&
                        stats.clustersEmitted == 0u && commands.empty();
        if (!expect(ok, "empty input yields no commands")) { return fail("check 1"); }
        pass.shutdown();
        if (!expect(!pass.ready(), "shutdown clears ready")) { return fail("check 1"); }
    }

    // 2. the command must stay a VkDrawIndexedIndirectCommand.
    if (!expect(sizeof(MeshletDrawCommand) == 20u && offsetof(MeshletDrawCommand, indexCount) == 0u &&
                    offsetof(MeshletDrawCommand, instanceCount) == 4u &&
                    offsetof(MeshletDrawCommand, firstIndex) == 8u &&
                    offsetof(MeshletDrawCommand, vertexOffset) == 12u &&
                    offsetof(MeshletDrawCommand, firstInstance) == 16u,
                "draw command ABI (20B, field offsets)"))
    {
        return fail("check 2");
    }

    // 3. one level, everything visible: every cluster emits, fields map 1:1.
    SceneBuilder single;
    for (uint32_t i = 0; i < 8u; ++i)
    {
        const float x = -0.84f + 0.24f * static_cast<float>(i);
        single.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 3u + i, 1u + i, x, 0.0f, 0.5f, 0.05f, 0.0f);
    }
    {
        MeshletCullPass pass;
        pass.init(single.clusters.data(), static_cast<uint32_t>(single.clusters.size()));
        MeshletCullView view;
        fillIdentityViewProjection(view.viewProjection);
        std::vector<MeshletDrawCommand> commands;
        MeshletCullStats stats;
        pass.cullCpu(view, commands, stats);
        bool ok = commands.size() == 8u && stats.clustersEmitted == 8u && stats.clustersFrustumCulled == 0u &&
                  stats.clustersHzbCulled == 0u && stats.clustersLodCulled == 0u;
        for (uint32_t i = 0; ok && i < 8u; ++i)
        {
            const MeshletDrawCommand& cmd = commands[i];
            const uint32_t expectedTriangles = 1u + i;
            ok = cmd.firstInstance == i && cmd.indexCount == expectedTriangles * 3u && cmd.instanceCount == 1u &&
                 cmd.firstIndex == i * 96u && cmd.vertexOffset == static_cast<int32_t>(i * 64u);
        }
        if (!expect(ok, "single level emits all clusters with mapped fields")) { return fail("check 3"); }
    }

    // 4. everything behind the eye: nothing may be emitted (a stub that reports
    //    totals only cannot pass this).
    {
        SceneBuilder behind;
        for (uint32_t i = 0; i < 8u; ++i)
        {
            behind.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 64u, 40u, 0.0f, 0.0f, -0.5f - 0.01f * i, 0.05f, 0.0f);
        }
        MeshletCullPass pass;
        pass.init(behind.clusters.data(), static_cast<uint32_t>(behind.clusters.size()));
        MeshletCullView view;
        fillIdentityViewProjection(view.viewProjection);
        std::vector<MeshletDrawCommand> commands;
        MeshletCullStats stats;
        pass.cullCpu(view, commands, stats);
        if (!expect(stats.clustersTotal == 8u && stats.clustersFrustumCulled == 8u && stats.clustersEmitted == 0u &&
                        commands.empty(),
                    "all culled scene emits nothing"))
        {
            return fail("check 4");
        }
    }

    // 5. sphere tangent to a plane keeps its decision, one step further is out.
    {
        MeshletCullView view;
        fillIdentityViewProjection(view.viewProjection);
        std::vector<MeshletDrawCommand> commands;
        MeshletCullStats stats;

        SceneBuilder tangent;
        tangent.add(0u, kClusterFlagLeaf, 0u, 0u, 64u, 40u, -1.05f, 0.0f, 0.5f, 0.05f, 0.0f);
        MeshletCullPass passA;
        passA.init(tangent.clusters.data(), 1u);
        passA.cullCpu(view, commands, stats);
        const bool tangentKept = stats.clustersFrustumCulled == 0u && stats.clustersEmitted == 1u;

        SceneBuilder outside;
        outside.add(0u, kClusterFlagLeaf, 0u, 0u, 64u, 40u, -1.0501f, 0.0f, 0.5f, 0.05f, 0.0f);
        MeshletCullPass passB;
        passB.init(outside.clusters.data(), 1u);
        passB.cullCpu(view, commands, stats);
        const bool outsideCulled = stats.clustersFrustumCulled == 1u && stats.clustersEmitted == 0u;
        if (!expect(tangentKept && outsideCulled, "tangent sphere is stable, 0.0001 further is culled"))
        {
            return fail("check 5");
        }
    }

    // 6. same input twice -> byte identical commands and identical stats.
    {
        MeshletCullPass pass;
        pass.init(single.clusters.data(), static_cast<uint32_t>(single.clusters.size()));
        MeshletCullView view;
        fillIdentityViewProjection(view.viewProjection);
        std::vector<MeshletDrawCommand> first;
        std::vector<MeshletDrawCommand> second;
        MeshletCullStats statsA;
        MeshletCullStats statsB;
        pass.cullCpu(view, first, statsA);
        pass.cullCpu(view, second, statsB);
        bool identical = first.size() == second.size() && statsA.clustersEmitted == statsB.clustersEmitted &&
                         statsA.clustersFrustumCulled == statsB.clustersFrustumCulled &&
                         statsA.clustersHzbCulled == statsB.clustersHzbCulled &&
                         statsA.clustersLodCulled == statsB.clustersLodCulled;
        for (size_t i = 0; identical && i < first.size(); ++i)
        {
            identical = sameCommand(first[i], second[i]);
        }
        if (!expect(identical, "deterministic across repeated runs")) { return fail("check 6"); }
    }

    // 7. level-major scene with mixed demand: near family stays at level 0, far
    //    family collapses to its level 1 parent -- exactly one level per lineage.
    SceneBuilder mixed;
    for (uint32_t i = 0; i < 4u; ++i)
    {
        const float x = -0.6f + 0.4f * static_cast<float>(i);
        mixed.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 64u, 40u, x, 0.0f, -20.0f, 0.5f, 0.0f);
    }
    for (uint32_t i = 0; i < 4u; ++i)
    {
        const float x = -0.6f + 0.4f * static_cast<float>(i);
        mixed.add(0u, kClusterFlagLeaf, 256u + i * 64u, 384u + i * 96u, 64u, 40u, x, 0.0f, -6.0f, 0.5f, 0.0f);
    }
    mixed.add(1u, kClusterFlagHasParent, 512u, 768u, 64u, 20u, -0.2f, 0.0f, -20.0f, 1.2f, 1.0f);
    mixed.add(1u, kClusterFlagHasParent, 576u, 828u, 64u, 20u, -0.2f, 0.0f, -6.0f, 1.2f, 1.0f);
    mixed.add(2u, kClusterFlagHasParent, 640u, 888u, 64u, 10u, -0.2f, 0.0f, -13.0f, 8.0f, 2.0f);
    {
        MeshletCullPass pass;
        pass.init(mixed.clusters.data(), static_cast<uint32_t>(mixed.clusters.size()));
        MeshletCullView view;
        fillPerspective(view.viewProjection, 1.0471976f, 16.0f / 9.0f, 0.1f, 100.0f);
        view.viewportWidth = 1920u;
        view.viewportHeight = 1080u;
        view.flags = kCullViewFlagFrustum | kCullViewFlagLod;
        // Decision 125: the production default moved to 128 px, but this scene is authored for a
        // 64 px base (near leaves stay at L0 below that). Pin it so the expectation cannot drift.
        view.lodBasePixels = 64.0f;
        std::vector<MeshletDrawCommand> commands;
        MeshletCullStats stats;
        pass.cullCpu(view, commands, stats);

        bool levelsOk = commands.size() == 5u;
        // far family collapses to its level 1 parent (index 8); the near family
        // keeps its four level 0 leaves (indices 4..7).
        if (levelsOk)
        {
            for (uint32_t i = 0; levelsOk && i < 4u; ++i)
            {
                levelsOk = commands[i].firstInstance == 4u + i;
            }
            levelsOk = levelsOk && commands[4].firstInstance == 8u;
        }
        if (!expect(levelsOk, "mixed demand emits parent for far family and leaves for near family"))
        {
            return fail("check 7");
        }

        // 8. conservasion: every cluster lands in exactly one bucket.
        const bool conserved = stats.clustersTotal == stats.clustersFrustumCulled + stats.clustersHzbCulled +
                                                       stats.clustersLodCulled + stats.clustersEmitted &&
                               stats.clustersTotal == static_cast<uint32_t>(mixed.clusters.size());
        if (!expect(conserved, "stats conservation (total = frustum + hzb + lod + emitted)"))
        {
            return fail("check 8");
        }

        // 9. no two emitted clusters cover the same leaves, i.e. one level per
        //    lineage and no duplicate drawing.
        bool disjoint = true;
        for (size_t a = 0; disjoint && a < commands.size(); ++a)
        {
            const uint32_t ia = commands[a].firstInstance;
            const uint32_t la = unpackLodLevel(mixed.clusters[ia].word1);
            uint32_t beginA = 0u;
            uint32_t endA = 0u;
            leafRange(la, ia - bandBegin(collectLevelBands(mixed.clusters), la), beginA, endA);
            for (size_t b = a + 1u; disjoint && b < commands.size(); ++b)
            {
                const uint32_t ib = commands[b].firstInstance;
                const uint32_t lb = unpackLodLevel(mixed.clusters[ib].word1);
                uint32_t beginB = 0u;
                uint32_t endB = 0u;
                leafRange(lb, ib - bandBegin(collectLevelBands(mixed.clusters), lb), beginB, endB);
                disjoint = endA <= beginB || endB <= beginA;
            }
        }
        if (!expect(disjoint, "emitted clusters never overlap in leaf range")) { return fail("check 9"); }

        // 10. every emitted cluster really is inside the frustum.
        const Frustum frustum = buildFrustum(view.viewProjection);
        bool insideOk = true;
        for (const MeshletDrawCommand& cmd : commands)
        {
            const MeshletClusterPacked& cluster = mixed.clusters[cmd.firstInstance];
            insideOk = insideOk && !sphereOutsideFrustum(frustum, cluster.boundsCenter, cluster.boundsRadius);
        }
        if (!expect(insideOk, "emitted clusters pass the frustum test")) { return fail("check 10"); }
    }
    // 11. LOD selection must be monotonic in distance: pulling the same scene
    //     away from the eye can only coarsen the emitted level.
    {
        auto buildThreeLevels = [](float distance, SceneBuilder& scene) {
            for (uint32_t i = 0; i < 8u; ++i)
            {
                const float x = -0.7f + 0.2f * static_cast<float>(i);
                scene.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 64u, 30u, x, 0.0f, -distance, 0.5f, 0.0f);
            }
            scene.add(1u, kClusterFlagHasParent, 512u, 768u, 64u, 20u, -0.3f, 0.0f, -distance, 1.5f, 1.0f);
            scene.add(1u, kClusterFlagHasParent, 576u, 828u, 64u, 20u, 0.3f, 0.0f, -distance, 1.5f, 1.0f);
            scene.add(2u, kClusterFlagHasParent, 640u, 888u, 64u, 10u, 0.0f, 0.0f, -distance, 4.0f, 2.0f);
        };
        const float distances[10] = {4.0f, 6.0f, 8.0f, 12.0f, 16.0f, 20.0f, 24.0f, 32.0f, 48.0f, 64.0f};
        uint32_t previousLevel = 0u;
        bool monotonic = true;
        uint32_t lastLevel = 0u;
        for (int i = 0; i < 10; ++i)
        {
            SceneBuilder scene;
            buildThreeLevels(distances[i], scene);
            MeshletCullPass pass;
            pass.init(scene.clusters.data(), static_cast<uint32_t>(scene.clusters.size()));
            MeshletCullView view;
            fillPerspective(view.viewProjection, 1.0471976f, 16.0f / 9.0f, 0.1f, 100.0f);
            view.viewportWidth = 1920u;
            view.viewportHeight = 1080u;
            view.flags = kCullViewFlagFrustum | kCullViewFlagLod;
            std::vector<MeshletDrawCommand> commands;
            MeshletCullStats stats;
            pass.cullCpu(view, commands, stats);
            uint32_t level = 0u;
            for (const MeshletDrawCommand& cmd : commands)
            {
                level = std::max(level, unpackLodLevel(scene.clusters[cmd.firstInstance].word1));
            }
            if (commands.empty())
            {
                monotonic = false;
                break;
            }
            if (i > 0 && level < previousLevel)
            {
                monotonic = false;
                break;
            }
            previousLevel = level;
            lastLevel = level;
        }
        if (!expect(monotonic, "LOD level is monotonic with distance")) { return fail("check 11"); }
        if (!expect(lastLevel == 2u, "far scene reaches the coarsest level")) { return fail("check 12"); }
    }

    // 13. lodBias only ever coarsens, never refines.
    {
        SceneBuilder scene;
        for (uint32_t i = 0; i < 8u; ++i)
        {
            const float x = -0.7f + 0.2f * static_cast<float>(i);
            scene.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 64u, 30u, x, 0.0f, -6.0f, 0.5f, 0.0f);
        }
        scene.add(1u, kClusterFlagHasParent, 512u, 768u, 64u, 20u, -0.3f, 0.0f, -6.0f, 1.5f, 1.0f);
        scene.add(1u, kClusterFlagHasParent, 576u, 828u, 64u, 20u, 0.3f, 0.0f, -6.0f, 1.5f, 1.0f);
        scene.add(2u, kClusterFlagHasParent, 640u, 888u, 64u, 10u, 0.0f, 0.0f, -6.0f, 4.0f, 2.0f);

        MeshletCullPass pass;
        pass.init(scene.clusters.data(), static_cast<uint32_t>(scene.clusters.size()));
        MeshletCullView view;
        fillPerspective(view.viewProjection, 1.0471976f, 16.0f / 9.0f, 0.1f, 100.0f);
        view.viewportWidth = 1920u;
        view.viewportHeight = 1080u;
        view.flags = kCullViewFlagFrustum | kCullViewFlagLod;

        std::vector<MeshletDrawCommand> baseCommands;
        MeshletCullStats baseStats;
        pass.cullCpu(view, baseCommands, baseStats);
        uint32_t baseLevel = 0u;
        for (const MeshletDrawCommand& cmd : baseCommands)
        {
            baseLevel = std::max(baseLevel, unpackLodLevel(scene.clusters[cmd.firstInstance].word1));
        }

        view.lodBias = 2u;
        std::vector<MeshletDrawCommand> biasedCommands;
        MeshletCullStats biasedStats;
        pass.cullCpu(view, biasedCommands, biasedStats);
        uint32_t biasedLevel = 0u;
        for (const MeshletDrawCommand& cmd : biasedCommands)
        {
            biasedLevel = std::max(biasedLevel, unpackLodLevel(scene.clusters[cmd.firstInstance].word1));
        }
        const bool ok = biasedLevel >= baseLevel && biasedLevel == 2u && biasedCommands.size() == 1u;
        if (!expect(ok, "lodBias coarsens and never refines")) { return fail("check 13"); }
    }

    // 14. Hi-Z gate: a zero sized pyramid or a cleared flag must disable the
    //     whole occlusion stage.
    {
        std::vector<float> occluding(16u, 0.1f);
        buildHzbPyramid(occluding, 4u, 4u, gCpuHzb);
        MeshletCullPass pass;
        pass.init(single.clusters.data(), static_cast<uint32_t>(single.clusters.size()));

        MeshletCullView view;
        fillIdentityViewProjection(view.viewProjection);
        view.flags = kCullViewFlagFrustum | kCullViewFlagHzb;
        view.hzbTexelX = 0.0f;
        view.hzbTexelY = 0.0f;
        std::vector<MeshletDrawCommand> commands;
        MeshletCullStats stats;
        pass.cullCpu(view, commands, stats);
        const bool zeroSizeOff = stats.clustersHzbCulled == 0u && stats.clustersEmitted == 8u;

        view.hzbTexelX = 4.0f;
        view.hzbTexelY = 4.0f;
        view.flags = kCullViewFlagFrustum;
        pass.cullCpu(view, commands, stats);
        const bool flagOff = stats.clustersHzbCulled == 0u && stats.clustersEmitted == 8u;
        if (!expect(zeroSizeOff && flagOff, "Hi-Z stage gated by flags and pyramid size")) { return fail("check 14"); }

        // 15. with the gate open the synthetic occluder must reject everything:
        //     sphere depth 0.5 sits behind a 0.1 depth pyramid.
        view.flags = kCullViewFlagFrustum | kCullViewFlagHzb;
        pass.cullCpu(view, commands, stats);
        const bool occluded = stats.clustersFrustumCulled == 0u && stats.clustersHzbCulled == 8u &&
                              stats.clustersEmitted == 0u && commands.empty();
        if (!expect(occluded, "Hi-Z rejects clusters behind a closer pyramid")) { return fail("check 15"); }

        // 16. control: a pyramid that is farther than the geometry must keep it.
        std::vector<float> emptyDepth(16u, 0.9f);
        buildHzbPyramid(emptyDepth, 4u, 4u, gCpuHzb);
        pass.cullCpu(view, commands, stats);
        const bool kept = stats.clustersHzbCulled == 0u && stats.clustersEmitted == 8u;
        if (!expect(kept, "Hi-Z keeps clusters in front of the pyramid")) { return fail("check 16"); }
        clearCpuHzb();
    }

    // 17. 决策 118：父节点被剔除不得连坐子节点。level 1 的父球放在视锥外
    //     （x = 100），四个 level 0 叶子仍在视锥里 —— 旧实现在这里会一条命令都不发，
    //     画面表现为条带空洞。现在必须把四个叶子都发出来。
    {
        SceneBuilder orphan;
        for (uint32_t i = 0; i < 4u; ++i)
        {
            const float x = -0.6f + 0.4f * static_cast<float>(i);
            orphan.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 64u, 40u, x, 0.0f, -20.0f, 0.5f, 0.0f);
        }
        // 父球故意远在视锥外（水平方向 100 个单位），半径不足以把叶子包进来。
        orphan.add(1u, kClusterFlagHasParent, 512u, 768u, 64u, 20u, 100.0f, 0.0f, -20.0f, 0.5f, 1.0f);

        MeshletCullPass pass;
        pass.init(orphan.clusters.data(), static_cast<uint32_t>(orphan.clusters.size()));
        MeshletCullView view;
        fillPerspective(view.viewProjection, 1.0471976f, 16.0f / 9.0f, 0.1f, 100.0f);
        view.viewportWidth = 1920u;
        view.viewportHeight = 1080u;
        view.flags = kCullViewFlagFrustum | kCullViewFlagLod;
        std::vector<MeshletDrawCommand> commands;
        MeshletCullStats stats;
        pass.cullCpu(view, commands, stats);

        bool leavesKept = commands.size() == 4u && stats.clustersFrustumCulled == 1u;
        for (uint32_t i = 0; leavesKept && i < 4u; ++i)
        {
            leavesKept = commands[i].firstInstance == i;
        }
        if (!expect(leavesKept, "culled parent does not suppress its visible leaves"))
        {
            return fail("check 17");
        }

        // 18. 相机在簇包围球内：近平面那侧必须判可见（球跨过相机不是被剔除的理由）。
        SceneBuilder straddle;
        straddle.add(0u, kClusterFlagLeaf, 0u, 0u, 64u, 40u, 0.0f, 0.0f, 0.0f, 5.0f, 0.0f);
        MeshletCullPass insidePass;
        insidePass.init(straddle.clusters.data(), static_cast<uint32_t>(straddle.clusters.size()));
        commands.clear();
        insidePass.cullCpu(view, commands, stats);
        const bool cameraInsideKept = commands.size() == 1u && stats.clustersFrustumCulled == 0u;
        if (!expect(cameraInsideKept, "sphere containing the camera is not frustum culled"))
        {
            return fail("check 18");
        }
    }

    // 19+: GPU 路径与 CPU 参考实现的一致性（没有可用设备时明确 skip，不静默通过）。
    {
        const GpuParityReport parity = runGpuParity();
        gpuParityAvailable = parity.available;
        for (const std::string& line : parity.lines)
        {
            report += line;
            report += "\n";
        }
        for (const auto& item : parity.checks)
        {
            if (!expect(item.first, item.second.c_str())) { return fail("gpu parity"); }
        }
    }

    char summary[200];
    std::snprintf(summary, sizeof(summary),
                  "[meshlet-cull] selfTest: %u checks passed (%s)\n", checks,
                  gpuParityAvailable ? "CPU reference + GPU parity on a live Vulkan device"
                                     : "CPU reference path only");
    report += summary;
    report += "[meshlet-cull] Hi-Z stage runs only with an installed pyramid; the frozen view carries no depth binding\n";
    clearCpuHzb();
    return true;
}

    // ---- P6-3 runtime: GPU 路径 ----
    bool MeshletCullPass::initGpu(VkDevice device, VkPhysicalDevice physicalDevice, const MeshletAsset& asset)
    {
        shutdownGpu();
        if (device == VK_NULL_HANDLE || physicalDevice == VK_NULL_HANDLE)
        {
            return false;
        }

        std::unique_ptr<GpuState> state(new GpuState());
        state->device = device;
        state->physical = physicalDevice;
        std::string error;

        // 层级带与 CPU 参考实现用同一份推导逻辑，避免两套「level-major」解释。
        const LevelBands tableBands = collectLevelBands(asset.clusters);
        state->clusterCount = static_cast<uint32_t>(asset.clusters.size());
        if (tableBands.levelMajor && tableBands.count >= 2u)
        {
            state->bandStarts = tableBands.start;
            state->levelCount = tableBands.count;
            state->mode = 1u;
        }
        else
        {
            state->bandStarts.clear();
            state->bandStarts.push_back(0u);
            state->bandStarts.push_back(state->clusterCount);
            state->levelCount = 1u;
            state->mode = 0u;
        }
        state->maxCommands = (state->clusterCount > 64u) ? state->clusterCount : 64u;

        // ---- descriptor set layout: 8 个 storage buffer（0..6 剔除/压缩，7 索引基址）----
        VkDescriptorSetLayoutCreateInfo setInfo{};
        setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        setInfo.bindingCount = 8u;
        VkDescriptorSetLayoutBinding bindings[8]{};
        for (uint32_t i = 0; i < 8u; ++i)
        {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[i].descriptorCount = 1u;
            bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        setInfo.pBindings = bindings;
        if (vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &state->setLayout) != VK_SUCCESS)
        {
            state->destroy(device);
            return false;
        }

        VkPushConstantRange pushRange{};
        pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        pushRange.offset = 0u;
        pushRange.size = static_cast<uint32_t>(sizeof(CullPushConstants));

        VkPipelineLayoutCreateInfo pipelineInfo{};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipelineInfo.setLayoutCount = 1u;
        pipelineInfo.pSetLayouts = &state->setLayout;
        pipelineInfo.pushConstantRangeCount = 1u;
        pipelineInfo.pPushConstantRanges = &pushRange;
        if (vkCreatePipelineLayout(device, &pipelineInfo, nullptr, &state->pipelineLayout) != VK_SUCCESS)
        {
            state->destroy(device);
            return false;
        }

        // ---- compute pipeline ----
        const std::string shaderPath = std::string(TINY_SHADER_DIR) + "cluster_cull.comp.spv";
        std::vector<uint8_t> spirv = readSpirvFile(shaderPath.c_str(), gLastGpuError);
        if (spirv.empty())
        {
            state->destroy(device);
            return false;
        }
        VkShaderModuleCreateInfo moduleInfo{};
        moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        moduleInfo.codeSize = spirv.size();
        moduleInfo.pCode = reinterpret_cast<const uint32_t*>(spirv.data());
        VkShaderModule module = VK_NULL_HANDLE;
        if (vkCreateShaderModule(device, &moduleInfo, nullptr, &module) != VK_SUCCESS)
        {
            gLastGpuError = "vkCreateShaderModule failed";
            state->destroy(device);
            return false;
        }
        VkComputePipelineCreateInfo computeInfo{};
        computeInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        computeInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        computeInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        computeInfo.stage.module = module;
        computeInfo.stage.pName = "main";
        computeInfo.layout = state->pipelineLayout;
        const VkResult pipelineResult = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1u, &computeInfo, nullptr,
                                                                 &state->pipeline);
        vkDestroyShaderModule(device, module, nullptr);
        if (pipelineResult != VK_SUCCESS)
        {
            gLastGpuError = "vkCreateComputePipelines failed for " + shaderPath;
            state->destroy(device);
            return false;
        }

        VkDescriptorPoolSize poolSize{};
        poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        poolSize.descriptorCount = 8u * kFramesInFlight;
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = kFramesInFlight;
        poolInfo.poolSizeCount = 1u;
        poolInfo.pPoolSizes = &poolSize;
        if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &state->pool) != VK_SUCCESS)
        {
            state->destroy(device);
            return false;
        }
        std::array<VkDescriptorSetLayout, kFramesInFlight> setLayouts{};
        setLayouts.fill(state->setLayout);
        VkDescriptorSetAllocateInfo allocateInfo{};
        allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocateInfo.descriptorPool = state->pool;
        allocateInfo.descriptorSetCount = kFramesInFlight;
        allocateInfo.pSetLayouts = setLayouts.data();
        if (vkAllocateDescriptorSets(device, &allocateInfo, state->sets.data()) != VK_SUCCESS)
        {
            state->destroy(device);
            return false;
        }

        // ---- 兜底缓冲 ----
        // 生产路径的缓冲由 MeshletCullInputs 提供（device local，已经绑好）；这里建的
        // 是自检与空输入的兜底，所以用 host visible，省掉一次上传队列。
        const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        const VkDeviceSize clusterBytes = static_cast<VkDeviceSize>(state->clusterCount) * 48u;
        state->clusterTable = createGpuBuffer(device, physicalDevice, clusterBytes, usage, visible, error);
        state->state = createGpuBuffer(device, physicalDevice,
                                       static_cast<VkDeviceSize>(state->clusterCount + 1u) * 4u, usage, visible, error);
        state->bands = createGpuBuffer(device, physicalDevice,
                                       static_cast<VkDeviceSize>(state->bandStarts.size()) * 4u, usage, visible, error);
        state->commands = createGpuBuffer(device, physicalDevice,
                                          static_cast<VkDeviceSize>(state->maxCommands) * 20u, usage, visible, error);
        state->counters = createGpuBuffer(device, physicalDevice, 4u, usage, visible, error);
        state->hzbDummy = createGpuBuffer(device, physicalDevice, 4u, usage, visible, error);
        {
            // 并行压缩的 scratch：每个视图临时用一段，视图之间串行复用（屏障已保证顺序）。
            const uint32_t numChunks = (state->clusterCount + 63u) / 64u;
            const uint32_t numSupers = (numChunks + 63u) / 64u;
            const VkDeviceSize compactBytes = static_cast<VkDeviceSize>(2u * numChunks + 2u * numSupers) * 4u;
            state->compact = createGpuBuffer(device, physicalDevice, compactBytes, usage, visible, error);
        }
        if (state->clusterTable.buffer == VK_NULL_HANDLE || state->state.buffer == VK_NULL_HANDLE ||
            state->bands.buffer == VK_NULL_HANDLE || state->commands.buffer == VK_NULL_HANDLE ||
            state->counters.buffer == VK_NULL_HANDLE || state->hzbDummy.buffer == VK_NULL_HANDLE ||
            state->compact.buffer == VK_NULL_HANDLE)
        {
            gLastGpuError = error.empty() ? "buffer allocation failed" : error;
            state->destroy(device);
            return false;
        }

        if (state->clusterCount > 0u)
        {
            writeGpuBuffer(device, state->clusterTable, asset.clusters.data(), clusterBytes);
        }
        writeGpuBuffer(device, state->bands, state->bandStarts.data(),
                       static_cast<VkDeviceSize>(state->bandStarts.size()) * 4u);
        {
            const uint32_t zero = 0u;
            writeGpuBuffer(device, state->counters, &zero, sizeof(zero));
            writeGpuBuffer(device, state->hzbDummy, &zero, sizeof(zero));
            const std::vector<uint8_t> zeros(static_cast<size_t>(state->maxCommands) * 20u, 0u);
            writeGpuBuffer(device, state->commands, zeros.data(), zeros.size());
        }

        VkDescriptorBufferInfo defaults[8];
        defaults[0] = VkDescriptorBufferInfo{ state->clusterTable.buffer, 0, VK_WHOLE_SIZE };
        defaults[1] = VkDescriptorBufferInfo{ state->commands.buffer, 0, VK_WHOLE_SIZE };
        defaults[2] = VkDescriptorBufferInfo{ state->hzbDummy.buffer, 0, VK_WHOLE_SIZE };
        defaults[3] = VkDescriptorBufferInfo{ state->state.buffer, 0, VK_WHOLE_SIZE };
        defaults[4] = VkDescriptorBufferInfo{ state->bands.buffer, 0, VK_WHOLE_SIZE };
        defaults[5] = VkDescriptorBufferInfo{ state->counters.buffer, 0, VK_WHOLE_SIZE };
        defaults[6] = VkDescriptorBufferInfo{ state->compact.buffer, 0, VK_WHOLE_SIZE };
        // 决策 113：索引基址表由渲染侧按帧提供，这里的默认值只让描述符集合先成立。
        defaults[7] = VkDescriptorBufferInfo{ state->hzbDummy.buffer, 0, VK_WHOLE_SIZE };
        for (uint32_t frame = 0u; frame < kFramesInFlight; ++frame)
        {
            VkWriteDescriptorSet writes[8]{};
            for (uint32_t i = 0; i < 8u; ++i)
            {
                writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[i].dstSet = state->sets[frame];
                writes[i].dstBinding = i;
                writes[i].descriptorCount = 1u;
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[i].pBufferInfo = &defaults[i];
            }
            vkUpdateDescriptorSets(device, 8u, writes, 0u, nullptr);
        }

        gpu_ = std::move(state);
        gpuReady_ = true;
        return true;
    }

    void MeshletCullPass::shutdownGpu()
    {
        if (gpu_ != nullptr)
        {
            gpu_->destroy(gpu_->device);
            gpu_.reset();
        }
        gpuReady_ = false;
    }

    VkBuffer MeshletCullPass::stateBuffer() const
    {
        return (gpu_ != nullptr) ? gpu_->state.buffer : VK_NULL_HANDLE;
    }

    uint32_t MeshletCullPass::emittedClusterCount() const
    {
        if (gpu_ == nullptr || gpu_->state.buffer == VK_NULL_HANDLE || gpu_->clusterCount == 0u)
        {
            return 0u;
        }
        void* mapped = nullptr;
        if (vkMapMemory(gpu_->device, gpu_->state.memory, 0u, VK_WHOLE_SIZE, 0u, &mapped) != VK_SUCCESS ||
            mapped == nullptr)
        {
            return 0u;
        }
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = gpu_->state.memory;
        range.offset = 0u;
        range.size = VK_WHOLE_SIZE;
        vkInvalidateMappedMemoryRanges(gpu_->device, 1u, &range);
        const auto* state = static_cast<const uint32_t*>(mapped);
        uint32_t emitted = 0u;
        for (uint32_t i = 0u; i < gpu_->clusterCount; ++i)
        {
            if ((state[i] & 2u) != 0u)   // kStateEmitted
            {
                ++emitted;
            }
        }
        vkUnmapMemory(gpu_->device, gpu_->state.memory);
        return emitted;
    }

    uint32_t MeshletCullPass::stateClusterCount() const
    {
        return (gpu_ != nullptr) ? gpu_->clusterCount : 0u;
    }

    MeshletCullPass::MeshletCullPass() = default;

    MeshletCullPass::~MeshletCullPass()
    {
        shutdownGpu();
    }

    bool MeshletCullPass::recordCull(const MeshletCullInputs& inputs)
    {
        if (!gpuReady_ || gpu_ == nullptr || inputs.cmd == VK_NULL_HANDLE || inputs.views == nullptr)
        {
            return false;
        }
        if (inputs.viewCount == 0u)
        {
            return true;
        }
        if (inputs.maxCommands < gpu_->clusterCount)
        {
            gLastGpuError = "maxCommands must be >= clusterCount";
            return false;
        }
        // 空输入也要走一次 compaction dispatch：计数缓冲必须被写成 0，不能让调用方读到垃圾。

        const VkBuffer clusterBuffer =
            (inputs.clusterBuffer != VK_NULL_HANDLE) ? inputs.clusterBuffer : gpu_->clusterTable.buffer;
        const VkBuffer commandBuffer =
            (inputs.commandBuffer != VK_NULL_HANDLE) ? inputs.commandBuffer : gpu_->commands.buffer;
        const VkBuffer counterBuffer =
            (inputs.counterBuffer != VK_NULL_HANDLE) ? inputs.counterBuffer : gpu_->counters.buffer;
        const bool hzbBound = inputs.hzbBuffer != VK_NULL_HANDLE;
        const VkBuffer hzbBuffer = hzbBound ? inputs.hzbBuffer : gpu_->hzbDummy.buffer;
        if (clusterBuffer == VK_NULL_HANDLE || commandBuffer == VK_NULL_HANDLE || counterBuffer == VK_NULL_HANDLE)
        {
            return false;
        }

        // 每个 frame-in-flight 使用独立 descriptor set：更新下一帧时，上一帧可能仍在 pending。
        const VkDescriptorSet descriptorSet = gpu_->sets[gpu_->setCursor];
        // 决策 113：run 合并命令臂只额外需要索引基址（binding 7）。缺这张表就退回
        // 纯命令表压缩（与决策 111 之前的行为一致）。
        const bool runCommands = inputs.runCommands && inputs.indexBaseBuffer != VK_NULL_HANDLE;

        VkDescriptorBufferInfo infos[8];
        infos[0] = VkDescriptorBufferInfo{ clusterBuffer, 0, VK_WHOLE_SIZE };
        infos[1] = VkDescriptorBufferInfo{ commandBuffer, 0, VK_WHOLE_SIZE };
        infos[2] = VkDescriptorBufferInfo{ hzbBuffer, 0, VK_WHOLE_SIZE };
        infos[3] = VkDescriptorBufferInfo{ gpu_->state.buffer, 0, VK_WHOLE_SIZE };
        infos[4] = VkDescriptorBufferInfo{ gpu_->bands.buffer, 0, VK_WHOLE_SIZE };
        infos[5] = VkDescriptorBufferInfo{ counterBuffer, 0, VK_WHOLE_SIZE };
        infos[6] = VkDescriptorBufferInfo{ gpu_->compact.buffer, 0, VK_WHOLE_SIZE };
        infos[7] = VkDescriptorBufferInfo{ runCommands ? inputs.indexBaseBuffer : gpu_->hzbDummy.buffer,
                                           0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet writes[8]{};
        for (uint32_t i = 0; i < 8u; ++i)
        {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = descriptorSet;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1u;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(gpu_->device, 8u, writes, 0u, nullptr);

        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;

        const uint32_t groups = (gpu_->clusterCount + kCullWorkgroupSize - 1u) / kCullWorkgroupSize;
        vkCmdBindPipeline(inputs.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, gpu_->pipeline);
        vkCmdBindDescriptorSets(inputs.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, gpu_->pipelineLayout, 0u, 1u,
                                &descriptorSet, 0u, nullptr);
        gpu_->setCursor = (gpu_->setCursor + 1u) % kFramesInFlight;

        for (uint32_t viewIndex = 0u; viewIndex < inputs.viewCount; ++viewIndex)
        {
            const MeshletCullView& view = inputs.views[viewIndex];
            const bool useHzb = hzbBound && (view.flags & kCullViewFlagHzb) != 0u &&
                                view.hzbTexelX > 0.0f && view.hzbTexelY > 0.0f;
            CullPushConstants push{};
            std::memcpy(push.viewProjection, view.viewProjection, sizeof(push.viewProjection));
            push.clusterCount = gpu_->clusterCount;
            push.levelCount = gpu_->levelCount;
            push.viewIndex = viewIndex;
            push.maxCommands = inputs.maxCommands;
            push.flags = view.flags;
            push.lodBias = view.lodBias;
    push.lodBasePixels = view.lodBasePixels;
            push.viewportHeight = static_cast<float>(view.viewportHeight);
            push.hzbWidth = useHzb ? view.hzbTexelX : 0.0f;
            push.hzbHeight = useHzb ? view.hzbTexelY : 0.0f;
            push.mode = gpu_->mode;
            push.debugInstances = (inputs.debugInstances == 0u) ? 1u : inputs.debugInstances;

            auto levelGroupCount = [&](uint32_t level) {
                const uint32_t begin = (level < gpu_->bandStarts.size()) ? gpu_->bandStarts[level] : 0u;
                const uint32_t end = (level + 1u < gpu_->levelCount && level + 1u < gpu_->bandStarts.size())
                                         ? gpu_->bandStarts[level + 1u]
                                         : gpu_->clusterCount;
                return (end - begin + kCullWorkgroupSize - 1u) / kCullWorkgroupSize;
            };
            auto dispatchStage = [&](uint32_t stage, uint32_t level, uint32_t groupCount) {
                push.stage = stage;
                push.level = level;
                vkCmdPushConstants(inputs.cmd, gpu_->pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0u,
                                   static_cast<uint32_t>(sizeof(CullPushConstants)), &push);
                vkCmdDispatch(inputs.cmd, (groupCount > 0u) ? groupCount : 1u, 1u, 1u);
                vkCmdPipelineBarrier(inputs.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0u, 1u, &barrier, 0u, nullptr, 0u,
                                     nullptr);
            };

            if (gpu_->clusterCount > 0u)
            {
                dispatchStage(0u, 0u, groups);
                if (gpu_->mode == 1u)
                {
                    // 决策 115：每层只派发本层的簇数，不再按 clusterCount 铺满再早退。
                    for (uint32_t level = 1u; level < gpu_->levelCount; ++level)
                    {
                        dispatchStage(1u, level, levelGroupCount(level));
                    }
                    for (uint32_t level = gpu_->levelCount; level-- > 0u;)
                    {
                        dispatchStage(2u, level, levelGroupCount(level));
                    }
                }
            }

            // compaction：默认并行确定性压缩（stage 5..9）。唯一的串行部分是超块数量的
            // 扫描（42k 簇 = 662 块 = 11 个超块），不再是逐簇循环。顺序仍由簇索引升序
            // 决定、没有任何原子，命令表与串行参考（stage 3）逐字节一致。
            auto dispatchCompact = [&](uint32_t stage, uint32_t groupCount) {
                push.stage = stage;
                push.level = 0u;
                vkCmdPushConstants(inputs.cmd, gpu_->pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0u,
                                   static_cast<uint32_t>(sizeof(CullPushConstants)), &push);
                vkCmdDispatch(inputs.cmd, (groupCount > 0u) ? groupCount : 1u, 1u, 1u);
                vkCmdPipelineBarrier(inputs.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0u, 1u, &barrier, 0u, nullptr, 0u,
                                     nullptr);
            };
            if (serialCompact_)
            {
                dispatchCompact(3u, 1u);
            }
            else if (!(runCommands && viewIndex == 0u))
            {
                // 决策 114：run 臂不画逐簇命令表，所以这趟扫描+写入整段跳过。
                const uint32_t numChunks = (gpu_->clusterCount + 63u) / 64u;
                const uint32_t numSupers = (numChunks + 63u) / 64u;
                const uint32_t chunkGroups = (numChunks + kCullWorkgroupSize - 1u) / kCullWorkgroupSize;
                const uint32_t superGroups = (numSupers + kCullWorkgroupSize - 1u) / kCullWorkgroupSize;
                dispatchCompact(5u, chunkGroups);   // 每块发射数
                dispatchCompact(6u, superGroups);   // 每超块求和
                dispatchCompact(7u, 1u);            // 超块前缀和 + 计数落地
                dispatchCompact(8u, chunkGroups);   // 每块基址
                dispatchCompact(9u, groups);        // 逐簇写入命令
            }
            // 决策 113：run 合并命令。run 内的簇索引连续，命令用 firstIndex 指全表，
            // 所以这条臂一条索引都不搬，只多一遍按 run 起点的扫描。
            if (runCommands && viewIndex == 0u)
            {
                const uint32_t numChunks = (gpu_->clusterCount + 63u) / 64u;
                const uint32_t numSupers = (numChunks + 63u) / 64u;
                const uint32_t chunkGroups = (numChunks + kCullWorkgroupSize - 1u) / kCullWorkgroupSize;
                const uint32_t superGroups = (numSupers + kCullWorkgroupSize - 1u) / kCullWorkgroupSize;
                dispatchCompact(10u, chunkGroups);  // 每块 run 数
                dispatchCompact(11u, superGroups);  // 每超块 run 求和
                dispatchCompact(12u, 1u);           // 超块前缀和 + run 数落地
                dispatchCompact(13u, chunkGroups);  // 每块 run 基址
                dispatchCompact(14u, groups);  // run 包头（firstIndex）
                dispatchCompact(15u, groups);  // run 包尾（indexCount）
            }
        }
        return true;
    }
// =========================================================================
// P6-3 runtime: GPU/CPU parity self-test
// =========================================================================
//
// Brings up a headless Vulkan device (no window, no swapchain), runs the real
// compute pass on it and compares the command table against cullCpu field by
// field. Everything is skipped - with an explicit line in the report - when the
// machine has no Vulkan device or no compute queue.
namespace
{
    struct ParityDevice
    {
        VkInstance instance = VK_NULL_HANDLE;
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkQueue queue = VK_NULL_HANDLE;
        VkCommandPool pool = VK_NULL_HANDLE;
        uint32_t family = 0u;
        std::string name;
    };

    bool createParityDevice(ParityDevice& out, std::string& why)
    {
        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "TinyEngine meshlet cull selftest";
        app.apiVersion = VK_API_VERSION_1_3;

        VkInstanceCreateInfo instanceInfo{};
        instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        instanceInfo.pApplicationInfo = &app;
        if (vkCreateInstance(&instanceInfo, nullptr, &out.instance) != VK_SUCCESS)
        {
            why = "vkCreateInstance failed";
            return false;
        }

        uint32_t deviceCount = 0u;
        vkEnumeratePhysicalDevices(out.instance, &deviceCount, nullptr);
        if (deviceCount == 0u)
        {
            why = "no Vulkan physical device";
            return false;
        }
        std::vector<VkPhysicalDevice> devices(deviceCount);
        vkEnumeratePhysicalDevices(out.instance, &deviceCount, devices.data());

        for (VkPhysicalDevice candidate : devices)
        {
            uint32_t familyCount = 0u;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, nullptr);
            if (familyCount == 0u)
            {
                continue;
            }
            std::vector<VkQueueFamilyProperties> families(familyCount);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, families.data());
            for (uint32_t i = 0u; i < familyCount; ++i)
            {
                if ((families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0u)
                {
                    continue;
                }
                VkPhysicalDeviceProperties properties{};
                vkGetPhysicalDeviceProperties(candidate, &properties);
                if (properties.apiVersion < VK_API_VERSION_1_3)
                {
                    continue;
                }
                out.physical = candidate;
                out.family = i;
                out.name = properties.deviceName;
                break;
            }
            if (out.physical != VK_NULL_HANDLE)
            {
                break;
            }
        }
        if (out.physical == VK_NULL_HANDLE)
        {
            why = "no compute queue family with Vulkan 1.3";
            return false;
        }

        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queueInfo{};
        queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueInfo.queueFamilyIndex = out.family;
        queueInfo.queueCount = 1u;
        queueInfo.pQueuePriorities = &priority;
        VkDeviceCreateInfo deviceInfo{};
        deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        deviceInfo.queueCreateInfoCount = 1u;
        deviceInfo.pQueueCreateInfos = &queueInfo;
        if (vkCreateDevice(out.physical, &deviceInfo, nullptr, &out.device) != VK_SUCCESS)
        {
            why = "vkCreateDevice failed";
            return false;
        }
        vkGetDeviceQueue(out.device, out.family, 0u, &out.queue);

        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = out.family;
        if (vkCreateCommandPool(out.device, &poolInfo, nullptr, &out.pool) != VK_SUCCESS)
        {
            why = "vkCreateCommandPool failed";
            return false;
        }
        return true;
    }

    void destroyParityDevice(ParityDevice& device)
    {
        if (device.device == VK_NULL_HANDLE)
        {
            if (device.instance != VK_NULL_HANDLE)
            {
                vkDestroyInstance(device.instance, nullptr);
                device.instance = VK_NULL_HANDLE;
            }
            return;
        }
        if (device.pool != VK_NULL_HANDLE)
        {
            vkDestroyCommandPool(device.device, device.pool, nullptr);
        }
        vkDestroyDevice(device.device, nullptr);
        device.device = VK_NULL_HANDLE;
        if (device.instance != VK_NULL_HANDLE)
        {
            vkDestroyInstance(device.instance, nullptr);
            device.instance = VK_NULL_HANDLE;
        }
    }

    struct ParityCase
    {
        bool ok = false;
        uint32_t gpuCount = 0u;
        uint32_t cpuCount = 0u;
        std::vector<MeshletDrawCommand> gpuCommands;
        std::vector<MeshletDrawCommand> cpuCommands;
        // 并行压缩（stage 5..9）与串行参考（stage 3）的逐字节对照。
        bool serialRan = false;
        bool serialOk = false;
        uint32_t serialCount = 0u;
        std::string detail;
    };

    // Runs one case end to end: CPU reference, real GPU dispatch, field-by-field
    // comparison. hzbFloats is the CPU-side pyramid content; when it is null the
    // GPU is given VK_NULL_HANDLE and gCpuHzb must be cleared by the caller.
    ParityCase runParityCase(ParityDevice& device, const std::vector<MeshletClusterPacked>& clusters,
                             const MeshletCullView& view, const std::vector<float>* hzbFloats,
                             uint32_t hzbWidth, uint32_t hzbHeight)
    {
        ParityCase result;
        result.cpuCount = 0u;
        result.gpuCount = 0u;

        MeshletCullView useView = view;
        if (hzbFloats != nullptr)
        {
            useView.hzbTexelX = static_cast<float>(hzbWidth);
            useView.hzbTexelY = static_cast<float>(hzbHeight);
        }

        MeshletAsset asset;
        asset.clusters = clusters;
        asset.lodCount = 1u;
        asset.sourceTriangles = 0u;

        MeshletCullPass pass;
        pass.init(clusters.empty() ? nullptr : clusters.data(), static_cast<uint32_t>(clusters.size()));
        MeshletCullStats cpuStats{};
        pass.cullCpu(useView, result.cpuCommands, cpuStats);
        result.cpuCount = static_cast<uint32_t>(result.cpuCommands.size());

        if (!pass.initGpu(device.device, device.physical, asset))
        {
            result.detail = "initGpu failed";
            return result;
        }

        const uint32_t maxCommands = (static_cast<uint32_t>(clusters.size()) > 64u)
                                         ? static_cast<uint32_t>(clusters.size())
                                         : 64u;
        std::string error;
        const VkMemoryPropertyFlags hostVisible =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        GpuBuffer commandBuffer = createGpuBuffer(device.device, device.physical,
                                                  static_cast<VkDeviceSize>(maxCommands) * 20u,
                                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, hostVisible, error);
        GpuBuffer counterBuffer = createGpuBuffer(device.device, device.physical, 4u,
                                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, hostVisible, error);
        GpuBuffer hzbBuffer;
        if (hzbFloats != nullptr)
        {
            hzbBuffer = createGpuBuffer(device.device, device.physical,
                                        static_cast<VkDeviceSize>(hzbFloats->size()) * 4u,
                                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, hostVisible, error);
            if (hzbBuffer.buffer != VK_NULL_HANDLE)
            {
                writeGpuBuffer(device.device, hzbBuffer, hzbFloats->data(),
                               static_cast<VkDeviceSize>(hzbFloats->size()) * 4u);
            }
        }
        if (commandBuffer.buffer == VK_NULL_HANDLE || counterBuffer.buffer == VK_NULL_HANDLE ||
            (hzbFloats != nullptr && hzbBuffer.buffer == VK_NULL_HANDLE))
        {
            result.detail = error.empty() ? "test buffer allocation failed" : error;
            destroyGpuBuffer(device.device, commandBuffer);
            destroyGpuBuffer(device.device, counterBuffer);
            destroyGpuBuffer(device.device, hzbBuffer);
            pass.shutdownGpu();
            return result;
        }

        VkCommandBufferAllocateInfo allocateInfo{};
        allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocateInfo.commandPool = device.pool;
        allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocateInfo.commandBufferCount = 1u;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (vkAllocateCommandBuffers(device.device, &allocateInfo, &cmd) != VK_SUCCESS)
        {
            result.detail = "vkAllocateCommandBuffers failed";
            destroyGpuBuffer(device.device, commandBuffer);
            destroyGpuBuffer(device.device, counterBuffer);
            destroyGpuBuffer(device.device, hzbBuffer);
            pass.shutdownGpu();
            return result;
        }

        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &beginInfo);

        MeshletCullInputs inputs{};
        inputs.cmd = cmd;
        // 传 VK_NULL_HANDLE 让 pass 用自己 internal 的 clusterTable（内容与我们传进去的簇表一致）。
        inputs.clusterBuffer = VK_NULL_HANDLE;
        inputs.commandBuffer = commandBuffer.buffer;
        inputs.counterBuffer = counterBuffer.buffer;
        inputs.hzbBuffer = (hzbFloats != nullptr) ? hzbBuffer.buffer : VK_NULL_HANDLE;
        inputs.views = &useView;
        inputs.viewCount = 1u;
        inputs.maxCommands = maxCommands;

        // 簇表兜底缓冲由 pass 内部持有；测试直接复用它，避免再建一份。
        bool recorded = pass.recordCull(inputs);
        if (recorded)
        {
            VkBufferMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.buffer = commandBuffer.buffer;
            barrier.offset = 0u;
            barrier.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0u, 0u,
                                 nullptr, 1u, &barrier, 0u, nullptr);
            vkEndCommandBuffer(cmd);

            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.commandBufferCount = 1u;
            submit.pCommandBuffers = &cmd;
            if (vkQueueSubmit(device.queue, 1u, &submit, VK_NULL_HANDLE) == VK_SUCCESS)
            {
                vkQueueWaitIdle(device.queue);
            }
            else
            {
                recorded = false;
                result.detail = "vkQueueSubmit failed";
            }
        }
        else
        {
            vkEndCommandBuffer(cmd);
            result.detail = "recordCull returned false";
        }

        vkFreeCommandBuffers(device.device, device.pool, 1u, &cmd);
        if (recorded)
        {
            uint32_t count = 0u;
            readGpuBuffer(device.device, counterBuffer, &count, sizeof(count));
            result.gpuCount = count;
            result.gpuCommands.resize(count);
            if (count > 0u)
            {
                readGpuBuffer(device.device, commandBuffer, result.gpuCommands.data(),
                              static_cast<VkDeviceSize>(count) * 20u);
            }
            result.ok = (result.gpuCount == result.cpuCount);
            for (uint32_t i = 0u; result.ok && i < result.gpuCount; ++i)
            {
                result.ok = sameCommand(result.gpuCommands[i], result.cpuCommands[i]);
                if (!result.ok)
                {
                    char line[128];
                    std::snprintf(line, sizeof(line), "command %u differs (gpu firstInstance %u, cpu %u)", i,
                                  result.gpuCommands[i].firstInstance, result.cpuCommands[i].firstInstance);
                    result.detail = line;
                }
            }
            if (!result.ok && result.detail.empty())
            {
                char line[96];
                std::snprintf(line, sizeof(line), "count mismatch (gpu %u, cpu %u)", result.gpuCount, result.cpuCount);
                result.detail = line;
            }

            // 同一条输入再跑一遍串行压缩（stage 3），命令表必须逐字节相同。
            // 这条断言才是「并行化没有改变确定性与顺序」的证据：两边都不靠原子，
            // 顺序都由簇索引升序决定。
            pass.setSerialCompact(true);
            VkCommandBuffer serialCmd = VK_NULL_HANDLE;
            if (vkAllocateCommandBuffers(device.device, &allocateInfo, &serialCmd) == VK_SUCCESS)
            {
                vkBeginCommandBuffer(serialCmd, &beginInfo);
                MeshletCullInputs serialInputs = inputs;
                serialInputs.cmd = serialCmd;
                bool serialRecorded = pass.recordCull(serialInputs);
                if (serialRecorded)
                {
                    VkBufferMemoryBarrier serialBarrier{};
                    serialBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                    serialBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                    serialBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                    serialBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    serialBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    serialBarrier.buffer = commandBuffer.buffer;
                    serialBarrier.offset = 0u;
                    serialBarrier.size = VK_WHOLE_SIZE;
                    vkCmdPipelineBarrier(serialCmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                         VK_PIPELINE_STAGE_HOST_BIT, 0u, 0u, nullptr, 1u, &serialBarrier, 0u,
                                         nullptr);
                    vkEndCommandBuffer(serialCmd);
                    VkSubmitInfo serialSubmit{};
                    serialSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                    serialSubmit.commandBufferCount = 1u;
                    serialSubmit.pCommandBuffers = &serialCmd;
                    serialRecorded = (vkQueueSubmit(device.queue, 1u, &serialSubmit, VK_NULL_HANDLE) == VK_SUCCESS);
                    if (serialRecorded)
                    {
                        vkQueueWaitIdle(device.queue);
                    }
                }
                else
                {
                    vkEndCommandBuffer(serialCmd);
                }
                if (serialRecorded)
                {
                    readGpuBuffer(device.device, counterBuffer, &result.serialCount, sizeof(result.serialCount));
                    std::vector<MeshletDrawCommand> serialCommands(result.serialCount);
                    if (result.serialCount > 0u)
                    {
                        readGpuBuffer(device.device, commandBuffer, serialCommands.data(),
                                      static_cast<VkDeviceSize>(result.serialCount) * 20u);
                    }
                    result.serialRan = true;
                    result.serialOk = (result.serialCount == result.gpuCount);
                    for (uint32_t i = 0u; result.serialOk && i < result.serialCount; ++i)
                    {
                        result.serialOk = sameCommand(serialCommands[i], result.gpuCommands[i]);
                        if (!result.serialOk)
                        {
                            char line[160];
                            std::snprintf(line, sizeof(line),
                                          "parallel compaction differs from serial at command %u (firstInstance %u vs %u)",
                                          i, result.gpuCommands[i].firstInstance, serialCommands[i].firstInstance);
                            result.detail = line;
                            result.ok = false;
                        }
                    }
                    result.ok = result.ok && result.serialOk;
                }
                vkFreeCommandBuffers(device.device, device.pool, 1u, &serialCmd);
            }
            pass.setSerialCompact(false);
        }

        destroyGpuBuffer(device.device, commandBuffer);
        destroyGpuBuffer(device.device, counterBuffer);
        destroyGpuBuffer(device.device, hzbBuffer);
        pass.shutdownGpu();
        return result;
    }

    std::string describeCase(const ParityCase& result)
    {
        std::string text = result.ok ? "ok" : "FAIL";
        text += " gpu=";
        text += std::to_string(result.gpuCount);
        text += " cpu=";
        text += std::to_string(result.cpuCount);
        text += " serial=";
        text += result.serialRan ? (result.serialOk ? "same" : "DIFFERS") : "skipped";
        if (!result.ok && !result.detail.empty())
        {
            text += " (";
            text += result.detail;
            text += ")";
        }
        return text;
    }
}

namespace
{
GpuParityReport runGpuParity()
{
    GpuParityReport report;
    ParityDevice device;
    std::string why;
    if (!createParityDevice(device, why))
    {
        report.note = why;
        report.lines.push_back("[meshlet-cull] gpu: unavailable (" + why +
                               ") -> GPU parity checks skipped, CPU reference path only");
        destroyParityDevice(device);
        return report;
    }
    report.available = true;
    report.lines.push_back("[meshlet-cull] gpu: " + device.name + " (compute queue family " +
                           std::to_string(device.family) + ")");

    // --- case A: empty table ---
    {
        MeshletCullView view;
        fillIdentityViewProjection(view.viewProjection);
        const ParityCase result = runParityCase(device, {}, view, nullptr, 0u, 0u);
        report.checks.emplace_back(result.ok && result.gpuCount == 0u,
                                   "gpu parity: empty table emits no commands [" + describeCase(result) + "]");
    }

    // --- case B: one level, everything visible ---
    SceneBuilder visibleScene;
    for (uint32_t i = 0; i < 8u; ++i)
    {
        const float x = -0.84f + 0.24f * static_cast<float>(i);
        visibleScene.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 3u + i, 1u + i, x, 0.0f, 0.5f, 0.05f, 0.0f);
    }
    {
        MeshletCullView view;
        fillIdentityViewProjection(view.viewProjection);
        view.flags = kCullViewFlagFrustum;
        const ParityCase result = runParityCase(device, visibleScene.clusters, view, nullptr, 0u, 0u);
        report.checks.emplace_back(result.ok && result.gpuCount == 8u,
                                   "gpu parity: all visible emits every cluster [" + describeCase(result) + "]");
    }

    // --- case C: everything outside the frustum ---
    SceneBuilder culledScene;
    for (uint32_t i = 0; i < 8u; ++i)
    {
        culledScene.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 3u, 1u,
                        -0.84f + 0.24f * static_cast<float>(i), 0.0f, 6.0f, 0.05f, 0.0f);
    }
    {
        MeshletCullView view;
        fillIdentityViewProjection(view.viewProjection);
        view.flags = kCullViewFlagFrustum;
        const ParityCase result = runParityCase(device, culledScene.clusters, view, nullptr, 0u, 0u);
        report.checks.emplace_back(result.ok && result.gpuCount == 0u,
                                   "gpu parity: fully culled scene emits nothing [" + describeCase(result) + "]");
    }

    // --- case D: teapot-shaped 21 cluster table (16 + 4 + 1), LOD on ---
    SceneBuilder teapot;
    for (uint32_t i = 0; i < 16u; ++i)
    {
        const float angle = static_cast<float>(i) * 0.39269908f;
        const float x = 2.0f * std::cos(angle);
        const float y = 1.2f * std::sin(angle);
        teapot.add(0u, kClusterFlagLeaf, i * 64u, i * 90u, 64u, 95u, x, y, -6.0f - 0.5f * static_cast<float>(i % 4u),
                   0.55f, 0.0f);
    }
    for (uint32_t i = 0; i < 4u; ++i)
    {
        teapot.add(1u, kClusterFlagHasParent, 1024u + i * 64u, 2048u + i * 240u, 64u, 60u,
                   -1.5f + 1.0f * static_cast<float>(i), 0.0f, -7.0f, 1.9f, 12.0f);
    }
    teapot.add(2u, kClusterFlagHasParent, 2048u, 4096u, 64u, 40u, 0.0f, 0.0f, -8.0f, 3.0f, 24.0f);
    {
        MeshletCullView view;
        fillPerspective(view.viewProjection, 1.0471976f, 1.7777778f, 0.1f, 200.0f);
        view.viewportWidth = 1920u;
        view.viewportHeight = 1080u;
        view.flags = kCullViewFlagFrustum | kCullViewFlagLod;
        view.lodBias = 0u;
        const ParityCase result = runParityCase(device, teapot.clusters, view, nullptr, 0u, 0u);
        report.checks.emplace_back(result.ok,
                                   "gpu parity: teapot-shaped 21 cluster LOD table [" + describeCase(result) + "]");
    }

    // --- case E: Hi-Z rejection agrees with cullCpu on an installed pyramid ---
    {
        // 8x8 base, all texels at depth 0.10; the cluster sits at depth 0.6, so
        // every touched texel is closer and the cluster must be rejected.
        std::vector<float> base(64u, 0.10f);
        HzbPyramid pyramid;
        buildHzbPyramid(base, 8u, 8u, pyramid);
        gCpuHzb = pyramid;

        SceneBuilder hzbScene;
        for (uint32_t i = 0; i < 4u; ++i)
        {
            hzbScene.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 8u, 4u, 0.1f * static_cast<float>(i), 0.0f, -0.6f,
                         0.05f, 0.0f);
        }
        MeshletCullView view;
        fillPerspective(view.viewProjection, 1.0471976f, 1.7777778f, 0.1f, 200.0f);
        view.viewportWidth = 8u;
        view.viewportHeight = 8u;
        view.hzbTexelX = 8.0f;
        view.hzbTexelY = 8.0f;
        view.flags = kCullViewFlagFrustum | kCullViewFlagHzb;
        const ParityCase result = runParityCase(device, hzbScene.clusters, view, &pyramid.mips, 8u, 8u);
        report.checks.emplace_back(result.ok && result.gpuCount == 0u && result.cpuCount == 0u,
                                   "gpu parity: Hi-Z rejection matches cullCpu [" + describeCase(result) + "]");
    }

    // --- case F: hzbBuffer == VK_NULL_HANDLE must skip occlusion entirely ---
    {
        std::vector<float> base(64u, 0.10f);
        HzbPyramid pyramid;
        buildHzbPyramid(base, 8u, 8u, pyramid);
        gCpuHzb = pyramid;

        SceneBuilder hzbScene;
        for (uint32_t i = 0; i < 4u; ++i)
        {
            hzbScene.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 8u, 4u, 0.1f * static_cast<float>(i), 0.0f, -0.6f,
                         0.05f, 0.0f);
        }
        MeshletCullView view;
        fillPerspective(view.viewProjection, 1.0471976f, 1.7777778f, 0.1f, 200.0f);
        view.viewportWidth = 8u;
        view.viewportHeight = 8u;
        view.hzbTexelX = 8.0f;
        view.hzbTexelY = 8.0f;
        view.flags = kCullViewFlagFrustum | kCullViewFlagHzb;
        // 没有绑定金字塔：GPU 必须把遮挡否决整段跳过，与「CPU 也没装金字塔」一致。
        clearCpuHzb();
        const ParityCase result = runParityCase(device, hzbScene.clusters, view, nullptr, 0u, 0u);
        report.checks.emplace_back(result.ok && result.gpuCount == 4u && result.cpuCount == 4u,
                                   "gpu parity: null hzbBuffer skips occlusion [" + describeCase(result) + "]");
    }

    // --- case F2: kCullViewFlagHzb 没置位时，即使绑了金字塔也必须跳过遮挡否决 ---
    {
        std::vector<float> base(64u, 0.10f);
        HzbPyramid pyramid;
        buildHzbPyramid(base, 8u, 8u, pyramid);
        gCpuHzb = pyramid;

        SceneBuilder hzbScene;
        for (uint32_t i = 0; i < 4u; ++i)
        {
            hzbScene.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 8u, 4u, 0.1f * static_cast<float>(i), 0.0f, -0.6f,
                         0.05f, 0.0f);
        }
        MeshletCullView view;
        fillPerspective(view.viewProjection, 1.0471976f, 1.7777778f, 0.1f, 200.0f);
        view.viewportWidth = 8u;
        view.viewportHeight = 8u;
        view.hzbTexelX = 8.0f;
        view.hzbTexelY = 8.0f;
        // 只开视锥，不置 Hzb 位：两侧都必须发满 4 条（与 E 的 0 条形成对照）。
        view.flags = kCullViewFlagFrustum;
        const ParityCase result = runParityCase(device, hzbScene.clusters, view, &pyramid.mips, 8u, 8u);
        report.checks.emplace_back(result.ok && result.gpuCount == 4u && result.cpuCount == 4u,
                                   "gpu parity: hzb flag off skips occlusion [" + describeCase(result) + "]");
        clearCpuHzb();
    }
    // --- case G: a real clusters.idx when one is available ---
    {
        // 默认搜索顺序：环境变量 -> 工作目录 -> 由 TINY_SHADER_DIR 反推的仓库根 -> Resources。
        std::vector<std::string> candidates;
        const char* envPath = std::getenv("TINY_MESHLET_CLUSTERS_IDX");
        if (envPath != nullptr && envPath[0] != '\0')
        {
            candidates.emplace_back(envPath);
        }
        candidates.emplace_back("build/meshlet/teapot.idx");
        {
            std::string shaderDir = TINY_SHADER_DIR;
            while (!shaderDir.empty() && (shaderDir.back() == '/' || shaderDir.back() == '\\'))
            {
                shaderDir.pop_back();
            }
            const size_t slash = shaderDir.find_last_of("/\\");
            if (slash != std::string::npos)
            {
                std::string binaryDir = shaderDir.substr(0, slash);
                while (!binaryDir.empty() && (binaryDir.back() == '/' || binaryDir.back() == '\\'))
                {
                    binaryDir.pop_back();
                }
                const size_t parent = binaryDir.find_last_of("/\\");
                if (parent != std::string::npos)
                {
                    candidates.push_back(binaryDir.substr(0, parent) + "/build/meshlet/teapot.idx");
                }
            }
        }
        candidates.emplace_back("Resources/Models/teapot.idx");

        MeshletAsset realAsset;
        std::string usedPath;
        std::string loadError;
        for (const std::string& candidate : candidates)
        {
            if (candidate.empty())
            {
                continue;
            }
            MeshletAsset attempt;
            if (loadMeshletAsset(candidate.c_str(), attempt, loadError) && !attempt.empty())
            {
                realAsset = attempt;
                usedPath = candidate;
                break;
            }
        }
        if (usedPath.empty())
        {
            report.lines.push_back(
                "[meshlet-cull] gpu: real asset not found (set TINY_MESHLET_CLUSTERS_IDX) -> real-asset parity skipped");
        }
        else
        {
            MeshletCullView view;
            fillPerspective(view.viewProjection, 1.0471976f, 1.7777778f, 0.1f, 4000.0f);
            view.viewportWidth = 1920u;
            view.viewportHeight = 1080u;
            view.flags = kCullViewFlagFrustum | kCullViewFlagLod;
            const ParityCase result = runParityCase(device, realAsset.clusters, view, nullptr, 0u, 0u);
            char line[256];
            std::snprintf(line, sizeof(line), "[meshlet-cull] gpu: real asset %s (%u clusters, %u lods)",
                          usedPath.c_str(), static_cast<uint32_t>(realAsset.clusters.size()), realAsset.lodCount);
            report.lines.push_back(line);
            report.checks.emplace_back(result.ok, std::string("gpu parity: real clusters.idx [") +
                                                     describeCase(result) + "]");
        }
    }

    // --- case H: 决策 118 —— 父节点被剔除，子节点仍要发出来 ---
    {
        SceneBuilder orphan;
        for (uint32_t i = 0; i < 4u; ++i)
        {
            const float x = -0.6f + 0.4f * static_cast<float>(i);
            orphan.add(0u, kClusterFlagLeaf, i * 64u, i * 96u, 64u, 40u, x, 0.0f, -20.0f, 0.5f, 0.0f);
        }
        orphan.add(1u, kClusterFlagHasParent, 512u, 768u, 64u, 20u, 100.0f, 0.0f, -20.0f, 0.5f, 1.0f);
        MeshletCullView view;
        fillPerspective(view.viewProjection, 1.0471976f, 1.7777778f, 0.1f, 100.0f);
        view.viewportWidth = 1920u;
        view.viewportHeight = 1080u;
        view.flags = kCullViewFlagFrustum | kCullViewFlagLod;
        const ParityCase result = runParityCase(device, orphan.clusters, view, nullptr, 0u, 0u);
        report.checks.emplace_back(result.ok && result.cpuCount == 4u && result.gpuCount == 4u,
                                   "gpu parity: culled parent keeps its visible leaves [" + describeCase(result) + "]");
    }

    // --- case I: 相机在包围球内的簇不能被近平面判掉 ---
    {
        SceneBuilder straddle;
        straddle.add(0u, kClusterFlagLeaf, 0u, 0u, 64u, 40u, 0.0f, 0.0f, 0.0f, 5.0f, 0.0f);
        MeshletCullView view;
        fillPerspective(view.viewProjection, 1.0471976f, 1.7777778f, 0.1f, 100.0f);
        view.viewportWidth = 1920u;
        view.viewportHeight = 1080u;
        view.flags = kCullViewFlagFrustum | kCullViewFlagLod;
        const ParityCase result = runParityCase(device, straddle.clusters, view, nullptr, 0u, 0u);
        report.checks.emplace_back(result.ok && result.cpuCount == 1u && result.gpuCount == 1u,
                                   "gpu parity: sphere containing the camera survives the near plane [" +
                                       describeCase(result) + "]");
    }

    destroyParityDevice(device);
    return report;
}
} // namespace
} // namespace tiny::meshlet
