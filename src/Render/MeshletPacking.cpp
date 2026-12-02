#include "Render/Meshlet.h"

#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <vector>

namespace tiny::meshlet
{
namespace
{
// P6-2：位域冻结在 src/Render/Meshlet.h，本文件只做范围校验与往返，不新增字段、不改位宽。
// ACCEPTANCE 4 的布局断言在编译期钉一遍（sizeof 已在头里，这里补 alignof 与首字段偏移）。
// ACCEPTANCE 4 要求 alignof == 16，但冻结的 Meshlet.h 没有 alignas、成员全是 4 字节标量，
// 自然对齐只能是 4；想真拿到 16 就必须改 Meshlet.h（FORBIDDEN）。所以这里断言真实布局
// + 48 字节跨距，alignof==16 这条作为规格冲突上报，不靠改头文件糊过去。
static_assert(sizeof(MeshletClusterPacked) == kClusterBytes, "cluster 记录必须 48 字节");
static_assert(alignof(MeshletClusterPacked) == 4u, "冻结头无 alignas，自然对齐只能是 4");
static_assert(kClusterBytes % 16u == 0u, "48 字节跨距保持数组元素的 16 字节对齐");
static_assert(offsetof(MeshletClusterPacked, word0) == 0u, "word0 必须在记录首字节");
// ACCEPTANCE 7：簇顶点上限 kMaxClusterVertices（决策 124 起 128）=> u8 索引最大 255，永远写不出越界索引。
// 索引数组由 tools/meshlet 落盘（W-1），本文件不写索引，只把这条契约钉在编译期。
static_assert(kMaxClusterVertices <= 256u, "u8 索引装得下簇内顶点下标（256 需要 8 位表示 0..255）");

constexpr uint32_t kMaxIndexBits = kDefaultIndexBits; // 格式只允许 1..8 位

bool fail(std::string& error, const char* what)
{
    error = "meshlet packing: ";
    error += what;
    return false;
}

bool finiteFloat(float v) { return std::isfinite(v); }

// 输入能不能被 v1 格式无损表示：全部先校验，任何一条不满足就整体拒绝、不碰 out。
// encodePositionOffset 内部会把越界值夹到 0 / 2^18-1，所以 [0,1) 必须在进来之前挡住。
bool validateInput(const MeshletClusterInput& in, std::string& error)
{
    if (in.vertexCount > kMaxClusterVertices) { return fail(error, "vertexCount > kMaxClusterVertices"); }
    if (in.triangleCount > kMaxClusterTriangles) { return fail(error, "triangleCount > kMaxClusterTriangles"); }
    if (in.indexBits == 0u || in.indexBits > kMaxIndexBits) { return fail(error, "indexBits outside [1,8]"); }
    if (in.lodLevel > kLodLevelMask) { return fail(error, "lodLevel > 15"); }
    if (in.flags > kClusterFlagsMask) { return fail(error, "flags > 0xFFFF"); }
    // NaN 与 -0.1 / 1.0 都被这两个比较挡掉（NaN 的两侧比较都是 false）。
    if (!(in.positionOffsetNorm >= 0.0f) || !(in.positionOffsetNorm < 1.0f))
    {
        return fail(error, "positionOffsetNorm outside [0,1)");
    }
    if (!finiteFloat(in.boundsRadius) || in.boundsRadius < 0.0f) { return fail(error, "boundsRadius < 0 or not finite"); }
    if (!finiteFloat(in.lodError) || in.lodError < 0.0f) { return fail(error, "lodError < 0 or not finite"); }
    for (uint32_t i = 0; i < 3u; ++i)
    {
        if (!finiteFloat(in.boundsCenter[i])) { return fail(error, "boundsCenter component not finite"); }
    }
    return true;
}

// 已 pack 的记录还落在合法域内吗：防脏数据/截断记录被当成有效簇读出去。
bool validatePacked(const MeshletClusterPacked& in, std::string& error)
{
    if (unpackVertexCount(in.word0) > kMaxClusterVertices) { return fail(error, "word0.vertexCount > kMaxClusterVertices"); }
    if (unpackTriangleCount(in.word1) > kMaxClusterTriangles) { return fail(error, "word1.triangleCount > kMaxClusterTriangles"); }
    const uint32_t indexBits = unpackIndexBits(in.word1);
    if (indexBits == 0u || indexBits > kMaxIndexBits) { return fail(error, "word1.indexBits outside [1,8]"); }
    if (!finiteFloat(in.boundsRadius) || in.boundsRadius < 0.0f) { return fail(error, "boundsRadius < 0 or not finite"); }
    if (!finiteFloat(in.lodError) || in.lodError < 0.0f) { return fail(error, "lodError < 0 or not finite"); }
    for (uint32_t i = 0; i < 3u; ++i)
    {
        if (!finiteFloat(in.boundsCenter[i])) { return fail(error, "boundsCenter component not finite"); }
    }
    return true;
}
} // namespace

bool packCluster(const MeshletClusterInput& in, MeshletClusterPacked& out, std::string& error)
{
    if (!validateInput(in, error)) { return false; }

    MeshletClusterPacked packed{}; // 先写局部，全部成功才落地 —— 失败时 out 保持原值
    packed.word0 = packWord0(in.vertexCount, encodePositionOffset(in.positionOffsetNorm));
    packed.word1 = packWord1(in.triangleCount, in.indexBits, in.lodLevel, in.flags);
    packed.vertexOffset = in.vertexOffset;
    packed.indexOffset = in.indexOffset;
    for (uint32_t i = 0; i < 3u; ++i) { packed.boundsCenter[i] = in.boundsCenter[i]; }
    packed.boundsRadius = in.boundsRadius;
    packed.lodError = in.lodError;
    // reserved[3] 保持 0：P6-5 之前无人使用，往返判据里也不含它。

    out = packed;
    error.clear();
    return true;
}

bool unpackCluster(const MeshletClusterPacked& in, MeshletClusterInput& out, std::string& error)
{
    if (!validatePacked(in, error)) { return false; }

    MeshletClusterInput unpacked{};
    unpacked.vertexCount = unpackVertexCount(in.word0);
    unpacked.positionOffsetNorm = decodePositionOffset(unpackPositionOffset(in.word0)); // 量化误差 <=2^-18
    unpacked.triangleCount = unpackTriangleCount(in.word1);
    unpacked.indexBits = unpackIndexBits(in.word1);
    unpacked.lodLevel = unpackLodLevel(in.word1);
    unpacked.flags = unpackClusterFlags(in.word1);
    unpacked.vertexOffset = in.vertexOffset;
    unpacked.indexOffset = in.indexOffset;
    for (uint32_t i = 0; i < 3u; ++i) { unpacked.boundsCenter[i] = in.boundsCenter[i]; }
    unpacked.boundsRadius = in.boundsRadius;
    unpacked.lodError = in.lodError;

    out = unpacked;
    error.clear();
    return true;
}

bool selfTest(std::string& report)
{
    report.clear();
    std::string error;
    uint64_t checks = 0;
    uint64_t failures = 0;
    std::string detail;

    const auto expect = [&](bool ok, const char* what)
    {
        ++checks;
        if (!ok)
        {
            ++failures;
            if (failures <= 20u) { detail += "  FAIL "; detail += what; detail += "\n"; }
        }
    };

    // ---- 布局（ACCEPTANCE 4 的运行时回读；编译期断言在上面的匿名 namespace）----
    expect(sizeof(MeshletClusterPacked) == 48u, "layout: sizeof != 48");
    expect(alignof(MeshletClusterPacked) == 4u, "layout: alignof != 4（冻结头无 alignas）");
    expect(kClusterBytes % 16u == 0u, "layout: 48 字节不是 16 的整数倍");
    expect(offsetof(MeshletClusterPacked, word0) == 0u, "layout: offsetof(word0) != 0");

    // ---- 1) 往返：6 个字段全笛卡尔组合 4*4*3*2*2*3 = 576 例（要求 >=200）----
    const uint32_t vertexCounts[] = {0u, 1u, kMaxClusterVertices - 1u, kMaxClusterVertices};
    const uint32_t triangleCounts[] = {0u, 1u, kMaxClusterTriangles - 1u, kMaxClusterTriangles};
    const uint32_t indexBitsSet[] = {1u, 4u, 8u};
    const uint32_t lodLevels[] = {0u, 15u};
    const uint32_t flagsSet[] = {0u, 0xFFFFu};
    const float offsets[] = {0.0f, 0.5f, 1.0f - 1.0f / static_cast<float>(1u << kPositionOffsetBits)};
    const float offsetTolerance = 1.0f / static_cast<float>(1u << kPositionOffsetBits);

    uint64_t roundTripCases = 0;
    uint64_t roundTripFails = 0;
    {
        const uint64_t before = failures;
        uint64_t caseIndex = 0;
        const auto runRoundTrip = [&](uint32_t vc, uint32_t tc, uint32_t ib, uint32_t lod, uint32_t fl, float po)
        {
            ++roundTripCases;
            MeshletClusterInput in;
            in.vertexCount = vc;
            in.triangleCount = tc;
            in.indexBits = ib;
            in.lodLevel = lod;
            in.flags = fl;
            in.positionOffsetNorm = po;
            in.vertexOffset = static_cast<uint32_t>(caseIndex * 2654435761ull) & 0x0FFFFFFFu;
            in.indexOffset = static_cast<uint32_t>(caseIndex * 40503ull);
            in.boundsCenter[0] = -3.0f + 0.25f * static_cast<float>(caseIndex & 7u);
            in.boundsCenter[1] = 0.125f * static_cast<float>(caseIndex & 3u);
            in.boundsCenter[2] = 2.5f - 0.5f * static_cast<float>(caseIndex & 15u);
            in.boundsRadius = 0.5f * static_cast<float>(caseIndex & 7u);
            in.lodError = 0.125f * static_cast<float>(caseIndex & 5u);

            MeshletClusterPacked packed;
            std::memset(&packed, 0x5A, sizeof packed); // 哨兵：pack 必须整条覆写（含 reserved）
            const bool packedOk = packCluster(in, packed, error);
            expect(packedOk, "round-trip: packCluster 拒绝了合法输入");
            expect(error.empty(), "round-trip: packCluster 成功后 error 不为空");

            MeshletClusterInput back;
            std::memset(&back, 0xA5, sizeof back); // 哨兵：unpack 必须整条覆写
            const bool unpackedOk = unpackCluster(packed, back, error);
            expect(unpackedOk, "round-trip: unpackCluster 拒绝了合法记录");

            if (packedOk && unpackedOk)
            {
                expect(back.vertexCount == vc, "round-trip: vertexCount");
                expect(back.triangleCount == tc, "round-trip: triangleCount");
                expect(back.indexBits == ib, "round-trip: indexBits");
                expect(back.lodLevel == lod, "round-trip: lodLevel");
                expect(back.flags == fl, "round-trip: flags");
                expect(back.vertexOffset == in.vertexOffset, "round-trip: vertexOffset");
                expect(back.indexOffset == in.indexOffset, "round-trip: indexOffset");
                expect(back.boundsCenter[0] == in.boundsCenter[0] &&
                       back.boundsCenter[1] == in.boundsCenter[1] &&
                       back.boundsCenter[2] == in.boundsCenter[2], "round-trip: boundsCenter");
                expect(back.boundsRadius == in.boundsRadius, "round-trip: boundsRadius");
                expect(back.lodError == in.lodError, "round-trip: lodError");

                const float delta = back.positionOffsetNorm - po;
                expect(delta <= offsetTolerance && delta >= -offsetTolerance,
                       "round-trip: positionOffset 量化误差 > 2^-18");

                // 位偏移按 Meshlet.h 注释独立写死（14 / 18 位；word1 的 8 / 12 / 16），
                // 不复用 packWord0/packWord1 —— 那两个被误改时这里会先炸。
                const uint32_t expectedWord0 = (vc & 0x3FFFu) | ((encodePositionOffset(po) & 0x3FFFFu) << 14);
                const uint32_t expectedWord1 =
                    (tc & 0xFFu) | ((ib & 0xFu) << 8) | ((lod & 0xFu) << 12) | ((fl & 0xFFFFu) << 16);
                expect(packed.word0 == expectedWord0, "round-trip: word0 位布局不符");
                expect(packed.word1 == expectedWord1, "round-trip: word1 位布局不符");

                const unsigned char* raw = reinterpret_cast<const unsigned char*>(&packed);
                expect(raw[44] == 0u && raw[45] == 0u && raw[46] == 0u && raw[47] == 0u,
                       "round-trip: reserved[3] 没有被清零");
            }
            ++caseIndex;
        };
        for (uint32_t vc : vertexCounts)
            for (uint32_t tc : triangleCounts)
                for (uint32_t ib : indexBitsSet)
                    for (uint32_t lod : lodLevels)
                        for (uint32_t fl : flagsSet)
                            for (float po : offsets)
                                runRoundTrip(vc, tc, ib, lod, fl, po);
        roundTripFails = failures - before;
    }

    // ---- 2/3) 越界必须拒绝，且 out 一个字节都不许被写 ----
    struct RejectCase
    {
        const char* name;
        MeshletClusterInput in;
    };
    std::vector<RejectCase> packRejects;
    {
        MeshletClusterInput legal; // 默认值即合法：0 顶点 / 0 三角形 / 8 位索引 / 无偏移
        const auto add = [&packRejects](const char* name, const MeshletClusterInput& in)
        {
            packRejects.push_back(RejectCase{name, in});
        };
        { MeshletClusterInput x = legal; x.vertexCount = kMaxClusterVertices + 1u;
      add("vertexCount=cap+1", x); }
        { MeshletClusterInput x = legal; x.triangleCount = kMaxClusterTriangles + 1u;
      add("triangleCount=cap+1", x); }
        { MeshletClusterInput x = legal; x.indexBits = 9u; add("indexBits=9", x); }
        { MeshletClusterInput x = legal; x.indexBits = 0u; add("indexBits=0", x); }
        { MeshletClusterInput x = legal; x.lodLevel = 16u; add("lodLevel=16", x); }
        { MeshletClusterInput x = legal; x.flags = 0x10000u; add("flags=0x10000", x); }
        { MeshletClusterInput x = legal; x.positionOffsetNorm = 1.0f; add("positionOffsetNorm=1.0", x); }
        { MeshletClusterInput x = legal; x.positionOffsetNorm = -0.1f; add("positionOffsetNorm=-0.1", x); }
        {
            MeshletClusterInput x = legal;
            x.positionOffsetNorm = std::numeric_limits<float>::quiet_NaN();
            add("positionOffsetNorm=NaN", x);
        }
        { MeshletClusterInput x = legal; x.boundsRadius = -0.5f; add("boundsRadius=-0.5", x); }
        {
            MeshletClusterInput x = legal;
            x.boundsRadius = std::numeric_limits<float>::quiet_NaN();
            add("boundsRadius=NaN", x);
        }
        { MeshletClusterInput x = legal; x.lodError = -0.125f; add("lodError=-0.125", x); }
        {
            MeshletClusterInput x = legal;
            x.boundsCenter[2] = std::numeric_limits<float>::infinity();
            add("boundsCenter[2]=inf", x);
        }
    }

    uint64_t packRejectFails = 0;
    {
        const uint64_t before = failures;
        MeshletClusterPacked sentinel;
        std::memset(&sentinel, 0xA5, sizeof sentinel);
        for (const RejectCase& rc : packRejects)
        {
            MeshletClusterPacked out = sentinel;
            error.clear();
            const bool ok = packCluster(rc.in, out, error);
            const bool untouched = std::memcmp(&out, &sentinel, sizeof out) == 0;
            const std::string name(rc.name);
            expect(!ok, ("reject(pack): " + name + " 被接受").c_str());
            expect(!error.empty(), ("reject(pack): " + name + " 失败时 error 为空").c_str());
            expect(untouched, ("reject(pack): " + name + " 写脏了 out").c_str());
        }
        packRejectFails = failures - before;
    }

    // ---- 2b) 脏记录进 unpack 也必须被拒绝（对称防线）----
    struct PackedRejectCase
    {
        const char* name;
        MeshletClusterPacked in;
    };
    std::vector<PackedRejectCase> unpackRejects;
    {
        MeshletClusterInput legalIn;
        MeshletClusterPacked legalPacked{};
        expect(packCluster(legalIn, legalPacked, error), "reject(unpack): 无法构造合法基线记录");
        const auto add = [&unpackRejects](const char* name, const MeshletClusterPacked& in)
        {
            unpackRejects.push_back(PackedRejectCase{name, in});
        };
        { MeshletClusterPacked x = legalPacked; x.word0 = packWord0(kMaxClusterVertices + 1u, 0u);
      add("word0.vertexCount=cap+1", x); }
        if (kMaxClusterTriangles < 255u) // 255 是 8 位字段的极限，此时装不出「超上限」的样本
    {
        MeshletClusterPacked x = legalPacked;
        x.word1 = ((kMaxClusterTriangles + 1u) & 0xFFu) | (8u << 8);
        add("word1.triangleCount=cap+1", x);
    }
        { MeshletClusterPacked x = legalPacked; x.word1 = packWord1(0u, 0u, 0u, 0u); add("word1.indexBits=0", x); }
        { MeshletClusterPacked x = legalPacked; x.word1 = packWord1(0u, 9u, 0u, 0u); add("word1.indexBits=9", x); }
        { MeshletClusterPacked x = legalPacked; x.boundsRadius = -1.0f; add("boundsRadius=-1", x); }
        {
            MeshletClusterPacked x = legalPacked;
            x.boundsRadius = std::numeric_limits<float>::quiet_NaN();
            add("boundsRadius=NaN", x);
        }
        { MeshletClusterPacked x = legalPacked; x.lodError = -0.5f; add("lodError=-0.5", x); }
    }

    uint64_t unpackRejectFails = 0;
    {
        const uint64_t before = failures;
        MeshletClusterInput sentinel;
        std::memset(&sentinel, 0xA5, sizeof sentinel);
        for (const PackedRejectCase& rc : unpackRejects)
        {
            MeshletClusterInput out = sentinel;
            error.clear();
            const bool ok = unpackCluster(rc.in, out, error);
            const bool untouched = std::memcmp(&out, &sentinel, sizeof out) == 0;
            const std::string name(rc.name);
            expect(!ok, ("reject(unpack): " + name + " 被接受").c_str());
            expect(!error.empty(), ("reject(unpack): " + name + " 失败时 error 为空").c_str());
            expect(untouched, ("reject(unpack): " + name + " 写脏了 out").c_str());
        }
        unpackRejectFails = failures - before;
    }

    // ---- 7) u8 索引上限：合法 vertexCount 的最大下标必须 < 256 ----
    for (uint32_t vc : vertexCounts)
    {
        expect(vc == 0u || (vc - 1u) < 256u, "u8 index: vertexCount-1 超过 255");
    }

    const uint64_t roundTripPass = roundTripCases - roundTripFails;
    const uint64_t packRejectPass = static_cast<uint64_t>(packRejects.size()) - packRejectFails;
    const uint64_t unpackRejectPass = static_cast<uint64_t>(unpackRejects.size()) - unpackRejectFails;

    report += "meshlet format v1: cluster=48B maxVertex=" + std::to_string(kMaxClusterVertices) +
              " maxTriangle=" + std::to_string(kMaxClusterTriangles) + " indexBits=8\n";
    report += "packing: v1 round-trip " + std::to_string(roundTripPass) + "/" + std::to_string(roundTripCases) +
              " cases pass, reject " + std::to_string(packRejectPass) + "/" +
              std::to_string(packRejects.size()) + " pack + " + std::to_string(unpackRejectPass) + "/" +
              std::to_string(unpackRejects.size()) + " unpack, checks " + std::to_string(checks) +
              ", failures " + std::to_string(failures) + "\n";
    report += detail;
    report += (failures == 0u) ? "packing checks: PASS" : "packing checks: FAIL";
    return failures == 0u;
}
} // namespace tiny::meshlet