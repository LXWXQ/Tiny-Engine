#include "Render/MeshletCullPass.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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
    constexpr float kLodBaseRadiusPixels = 64.0f;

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
    uint32_t selectLodLevel(float pixelRadius, uint32_t lodBias, uint32_t levelCount)
    {
        if (levelCount <= 1u)
        {
            return 0u;
        }
        uint32_t level = 0u;
        if (pixelRadius > 0.0f && std::isfinite(pixelRadius))
        {
            const float ratio = kLodBaseRadiusPixels / pixelRadius;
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
        if (clusterIndex >= clusters.size() || !visible[clusterIndex])
        {
            return;
        }
        if (agg[level][index] >= level || level == 0u)
        {
            out.push_back(clusterIndex);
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

    bool sameCommand(const MeshletDrawCommand& a, const MeshletDrawCommand& b)
    {
        return a.indexCount == b.indexCount && a.instanceCount == b.instanceCount && a.firstIndex == b.firstIndex &&
               a.vertexOffset == b.vertexOffset && a.firstInstance == b.firstInstance;
    }
} // namespace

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
            agg[0][i] = selectLodLevel(pixelRadius, view.lodBias, bands.count);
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

    char summary[160];
    std::snprintf(summary, sizeof(summary), "[meshlet-cull] selfTest: %u checks passed (CPU reference path)\n", checks);
    report += summary;
    report += "[meshlet-cull] Hi-Z stage runs only with an installed pyramid; the frozen view carries no depth binding\n";
    clearCpuHzb();
    return true;
}

    // ---- S-M4：GPU 路径的接缝桩（第三波由 W-1 填实现）----
    bool MeshletCullPass::initGpu(VkDevice device, VkPhysicalDevice physicalDevice, const MeshletAsset& asset)
    {
        (void)device;
        (void)physicalDevice;
        (void)asset;
        return false;
    }

    void MeshletCullPass::shutdownGpu()
    {
    }

    bool MeshletCullPass::recordCull(const MeshletCullInputs& inputs)
    {
        (void)inputs;
        return false;
    }
} // namespace tiny::meshlet
