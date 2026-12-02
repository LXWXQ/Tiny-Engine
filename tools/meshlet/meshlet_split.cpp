// tools/meshlet/meshlet_split.cpp
// Offline meshlet splitter for clusters.idx v1 (P6-1, owner W-1).
// C++17, standard library only. ASCII-only source.
//
// Format authority is src/Render/Meshlet.h (frozen seam). This tool reads the
// constants and MeshletClusterPacked layout from that header only; it does not
// include or copy logic from src/Render/MeshletPacking.cpp (owned by W-2).
//
// File layout written by this tool (clusters.idx v1 + 属性段):
//   header 32B: magic, version, clusterCount, vertexCount, indexCount,
//               lodCount, sourceTriangles, fileFlags
//   clusterCount * 48B MeshletClusterPacked
//   vertexCount * 12B float3 (global vertex table)
//   indexCount  * 1B u8  (cluster-local index; resolves as
//                         globalVertex[vertexOffset + localIndex])
//   [fileFlags bit 0] vertexCount * 4B 法线：int8 x/y/z + 1B 对齐（-127..127 归一化）
//   [fileFlags bit 0] vertexCount * 4B UV：uint16 u/v（UNORM，[0,1]）
//
// 属性段（决策 120）让切分器把「法线」和「UV」烘进资产：OBJ 有 vn/vt 就用文件里的，
// 没有就用面积加权几何法线 + 包围盒 XZ 平面投影兜底。父层簇的法线由被合并顶点的
// 法线平均得到，UV 取保留端点的那一份。
//
// Hierarchy convention (not encoded in v1 fields, documented here and in
// tools/meshlet/README.md): clusters are stored level-major, level 0 first.
// Level L+1 cluster i owns level L clusters [4*i, min(4*i+4, N_L)) and is the
// deterministic edge-collapse simplification of their union. N_{L+1} is
// ceil(N_L / 4); the chain stops at one cluster or at --lod-levels.
//
// Determinism: no randomness, no timestamps, no unordered_map iteration. All
// decisions use ordered containers and total-order tie-breaks.

#define _CRT_SECURE_NO_WARNINGS

#include "Render/Meshlet.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
namespace msh = tiny::meshlet;

constexpr uint32_t kGroupSize = 4u;   // default only; --group-size overrides (decision 124)
constexpr uint32_t kIndexBits = 8u;

struct Vec3
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Tri
{
    uint32_t a = 0;
    uint32_t b = 0;
    uint32_t c = 0;
};

struct PosKey
{
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t z = 0;

    bool operator==(const PosKey& o) const { return x == o.x && y == o.y && z == o.z; }
    bool operator<(const PosKey& o) const
    {
        if (x != o.x) { return x < o.x; }
        if (y != o.y) { return y < o.y; }
        return z < o.z;
    }
};

uint32_t bitsOf(float v)
{
    uint32_t u = 0;
    std::memcpy(&u, &v, sizeof(u));
    return u;
}

float floatOf(uint32_t u)
{
    float v = 0.0f;
    std::memcpy(&v, &u, sizeof(v));
    return v;
}

// -0.0f and +0.0f are the same position; canonicalize so welding and the
// bit-identical sharing check compare one representation.
uint32_t canonBits(float v)
{
    return (v == 0.0f) ? 0u : bitsOf(v);
}

PosKey keyOf(const Vec3& p)
{
    PosKey k;
    k.x = canonBits(p.x);
    k.y = canonBits(p.y);
    k.z = canonBits(p.z);
    return k;
}

Vec3 sub3(const Vec3& a, const Vec3& b)
{
    return Vec3{a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3 cross3(const Vec3& a, const Vec3& b)
{
    return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

double dot3(const Vec3& a, const Vec3& b)
{
    return static_cast<double>(a.x) * a.x + static_cast<double>(a.y) * a.y +
           static_cast<double>(a.z) * b.z;
}

// Squared length of (b-a) x (c-a); > 0 means non-degenerate.
double triArea2(const Vec3& a, const Vec3& b, const Vec3& c)
{
    const Vec3 cr = cross3(sub3(b, a), sub3(c, a));
    return dot3(cr, cr);
}

struct Bounds
{
    float center[3] = {0.0f, 0.0f, 0.0f};
    float radius = 0.0f;
};

Bounds computeBounds(const std::vector<Vec3>& pos)
{
    Bounds b;
    if (pos.empty()) { return b; }
    double mn[3] = {1e300, 1e300, 1e300};
    double mx[3] = {-1e300, -1e300, -1e300};
    for (const Vec3& p : pos)
    {
        const double v[3] = {p.x, p.y, p.z};
        for (int i = 0; i < 3; ++i)
        {
            if (v[i] < mn[i]) { mn[i] = v[i]; }
            if (v[i] > mx[i]) { mx[i] = v[i]; }
        }
    }
    for (int i = 0; i < 3; ++i)
    {
        b.center[i] = static_cast<float>((mn[i] + mx[i]) * 0.5);
    }
    double r2max = 0.0;
    for (const Vec3& p : pos)
    {
        const double dx = static_cast<double>(p.x) - b.center[0];
        const double dy = static_cast<double>(p.y) - b.center[1];
        const double dz = static_cast<double>(p.z) - b.center[2];
        const double r2 = dx * dx + dy * dy + dz * dz;
        if (r2 > r2max) { r2max = r2; }
    }
    b.radius = static_cast<float>(std::sqrt(r2max));
    return b;
}

// Decision 125: QEM can relocate a survivor outside the children's union, so a parent's
// conservative sphere has to cover both the children and the simplified slice.
Bounds mergeBounds(const Bounds& a, const Bounds& b)
{
    std::vector<Vec3> pts;
    pts.reserve(16u);
    for (const Bounds* p : {&a, &b})
    {
        for (int sx = -1; sx <= 1; sx += 2)
        {
            for (int sy = -1; sy <= 1; sy += 2)
            {
                for (int sz = -1; sz <= 1; sz += 2)
                {
                    pts.push_back(Vec3{p->center[0] + static_cast<float>(sx) * p->radius,
                                       p->center[1] + static_cast<float>(sy) * p->radius,
                                       p->center[2] + static_cast<float>(sz) * p->radius});
                }
            }
        }
    }
    return computeBounds(pts);
}

struct Vec2
{
    float x = 0.0f;
    float y = 0.0f;
};

Vec3 normalize3(const Vec3& v)
{
    const double len2 = static_cast<double>(v.x) * v.x + static_cast<double>(v.y) * v.y +
                        static_cast<double>(v.z) * v.z;
    if (!(len2 > 1e-24)) { return Vec3{0.0f, 1.0f, 0.0f}; }
    const double inv = 1.0 / std::sqrt(len2);
    return Vec3{static_cast<float>(v.x * inv), static_cast<float>(v.y * inv),
                static_cast<float>(v.z * inv)};
}

// int8 归一化：clamp 到 [-1,1] 后乘 127 四舍五入。runtime 侧用 R8G8B8A8_SNORM 读回来。
int8_t quantizeSNorm8(float v)
{
    if (!(v > -1.0f)) { return static_cast<int8_t>(-127); }
    if (!(v < 1.0f)) { return static_cast<int8_t>(127); }
    const int q = static_cast<int>(v * 127.0f + (v >= 0.0f ? 0.5f : -0.5f));
    if (q > 127) { return static_cast<int8_t>(127); }
    if (q < -127) { return static_cast<int8_t>(-127); }
    return static_cast<int8_t>(q);
}

// 采样器的 address mode 是 REPEAT（见 src/RHI/Texture.cpp:536），所以 UV 先折回 [0,1)
// 再量化：OBJ 里超出 0..1 的平铺 UV（茶壶的 vt 就是负数/大于一的）在重复采样下等价。
uint16_t quantizeUNorm16(float v)
{
    if (!std::isfinite(v)) { return 0u; }
    float wrapped = v - std::floor(v);
    if (!(wrapped > 0.0f)) { return 0u; }
    if (!(wrapped < 1.0f)) { return 65535u; }
    return static_cast<uint16_t>(wrapped * 65535.0f + 0.5f);
}

struct ObjMesh
{
    std::vector<Vec3> positions;   // welded positions; index = weld id
    std::vector<Tri> triangles;    // weld ids
    uint32_t rawTriangles = 0;     // fan triangles emitted by f lines
    uint32_t droppedTriangles = 0; // repeated index or zero area after welding

    // 属性段（决策 120）：per welded vertex。
    std::vector<uint32_t> cornerUv; // 3 per accepted triangle: index into vt list or UINT32_MAX
    std::vector<uint32_t> cornerNrm; // 3 per accepted triangle: index into vn list or UINT32_MAX
    std::vector<Vec3> normals;     // 单位长度；文件有 vn 用文件，否则面积加权几何法线
    std::vector<Vec2> uvs;         // 文件有 vt 用文件，否则包围盒 XZ 平面投影
    bool normalsFromFile = false;
    bool uvsFromFile = false;
};

bool loadObj(const std::string& path, ObjMesh& mesh, std::string& error)
{
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file)
    {
        error = "cannot open input: " + path;
        return false;
    }
    std::map<PosKey, uint32_t> weld;
    std::vector<uint32_t> weldOfVertex;
    std::vector<uint32_t> face;
    std::vector<std::array<float, 2>> vtList;
    std::vector<Vec3> vnList;
    std::vector<uint32_t> faceUv;
    std::vector<uint32_t> faceNrm;
    char line[4096];
    while (std::fgets(line, static_cast<int>(sizeof(line)), file))
    {
        size_t len = std::strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
        {
            line[--len] = '\0';
        }
        const char* p = line;
        while (*p == ' ' || *p == '\t') { ++p; }
        if (p[0] == 'v' && p[1] == 't' && (p[2] == ' ' || p[2] == '\t'))
        {
            char* end = nullptr;
            const char* q = p + 2;
            const float u = std::strtof(q, &end);
            if (end == q) { error = "bad vt line in input"; std::fclose(file); return false; }
            q = end;
            const float v = std::strtof(q, &end);
            if (end == q) { error = "bad vt line in input"; std::fclose(file); return false; }
            vtList.push_back(std::array<float, 2>{u, v});
        }
        else if (p[0] == 'v' && p[1] == 'n' && (p[2] == ' ' || p[2] == '\t'))
        {
            char* end = nullptr;
            const char* q = p + 2;
            const float x = std::strtof(q, &end);
            if (end == q) { error = "bad vn line in input"; std::fclose(file); return false; }
            q = end;
            const float y = std::strtof(q, &end);
            if (end == q) { error = "bad vn line in input"; std::fclose(file); return false; }
            q = end;
            const float z = std::strtof(q, &end);
            if (end == q) { error = "bad vn line in input"; std::fclose(file); return false; }
            vnList.push_back(Vec3{x, y, z});
        }
        else if (p[0] == 'v' && (p[1] == ' ' || p[1] == '\t'))
        {
            char* end = nullptr;
            const char* q = p + 1;
            const float x = std::strtof(q, &end);
            if (end == q) { error = "bad v line in input"; std::fclose(file); return false; }
            q = end;
            const float y = std::strtof(q, &end);
            if (end == q) { error = "bad v line in input"; std::fclose(file); return false; }
            q = end;
            const float z = std::strtof(q, &end);
            if (end == q) { error = "bad v line in input"; std::fclose(file); return false; }
            const Vec3 v{x, y, z};
            const PosKey k = keyOf(v);
            const auto it = weld.find(k);
            uint32_t id = 0;
            if (it == weld.end())
            {
                id = static_cast<uint32_t>(mesh.positions.size());
                mesh.positions.push_back(v);
                weld.emplace(k, id);
            }
            else
            {
                id = it->second;
            }
            weldOfVertex.push_back(id);
        }
        else if (p[0] == 'f' && (p[1] == ' ' || p[1] == '\t'))
        {
            face.clear();
            faceUv.clear();
            faceNrm.clear();
            const char* q = p + 1;
            while (*q)
            {
                while (*q == ' ' || *q == '\t') { ++q; }
                if (!*q) { break; }
                char* end = nullptr;
                const long idx = std::strtol(q, &end, 10);
                if (end == q)
                {
                    error = "bad f token in input";
                    std::fclose(file);
                    return false;
                }
                if (idx == 0)
                {
                    error = "OBJ index 0 is invalid";
                    std::fclose(file);
                    return false;
                }
                const long resolved = (idx > 0) ? (idx - 1)
                                                : (static_cast<long>(weldOfVertex.size()) + idx);
                if (resolved < 0 || resolved >= static_cast<long>(weldOfVertex.size()))
                {
                    error = "OBJ face index out of range";
                    std::fclose(file);
                    return false;
                }
                face.push_back(weldOfVertex[static_cast<size_t>(resolved)]);
                // v/vt/vn：只有 v 是必需的，其余缺失记 UINT32_MAX。
                uint32_t uvId = UINT32_MAX;
                uint32_t nrmId = UINT32_MAX;
                q = end;
                if (*q == '/')
                {
                    const char* t = q + 1;
                    if (*t != '/')
                    {
                        char* endUv = nullptr;
                        const long uv = std::strtol(t, &endUv, 10);
                        if (endUv != t && uv > 0 &&
                            uv <= static_cast<long>(vtList.size()))
                        {
                            uvId = static_cast<uint32_t>(uv - 1);
                        }
                        t = endUv;
                    }
                    if (*t == '/')
                    {
                        ++t;
                        char* endNrm = nullptr;
                        const long nrm = std::strtol(t, &endNrm, 10);
                        if (endNrm != t && nrm > 0 &&
                            nrm <= static_cast<long>(vnList.size()))
                        {
                            nrmId = static_cast<uint32_t>(nrm - 1);
                        }
                    }
                }
                faceUv.push_back(uvId);
                faceNrm.push_back(nrmId);
                while (*q && *q != ' ' && *q != '\t') { ++q; }
            }
            if (face.size() < 3)
            {
                error = "f line with fewer than 3 vertices";
                std::fclose(file);
                return false;
            }
            for (size_t i = 1; i + 1 < face.size(); ++i)
            {
                ++mesh.rawTriangles;
                const Tri t{face[0], face[i], face[i + 1]};
                if (t.a == t.b || t.b == t.c || t.a == t.c)
                {
                    ++mesh.droppedTriangles;
                    continue;
                }
                const double area2 = triArea2(mesh.positions[t.a], mesh.positions[t.b], mesh.positions[t.c]);
                if (!(area2 > 0.0))
                {
                    ++mesh.droppedTriangles;
                    continue;
                }
                mesh.triangles.push_back(t);
                mesh.cornerUv.push_back(faceUv[0]);
                mesh.cornerUv.push_back(faceUv[i]);
                mesh.cornerUv.push_back(faceUv[i + 1]);
                mesh.cornerNrm.push_back(faceNrm[0]);
                mesh.cornerNrm.push_back(faceNrm[i]);
                mesh.cornerNrm.push_back(faceNrm[i + 1]);
            }
        }
    }
    std::fclose(file);

    // ---- 属性段（决策 120）：法线 + UV -------------------------------------
    // 法线优先用文件里的 vn（按焊接顶点平均），没有就用面积加权的几何法线；
    // UV 优先用文件里的 vt（每顶点取第一个引用它的角），没有就按包围盒 XZ 平面投影。
    const size_t vertexTotal = mesh.positions.size();
    mesh.normals.assign(vertexTotal, Vec3{0.0f, 0.0f, 0.0f});
    std::vector<Vec3> fileNrm(vertexTotal, Vec3{0.0f, 0.0f, 0.0f});
    std::vector<uint8_t> fileNrmCount(vertexTotal, 0u);
    std::vector<Vec2> fileUv(vertexTotal, Vec2{0.0f, 0.0f});
    std::vector<uint8_t> hasUv(vertexTotal, 0u);

    for (size_t t = 0; t < mesh.triangles.size(); ++t)
    {
        const Tri& tr = mesh.triangles[t];
        const Vec3 cr = cross3(sub3(mesh.positions[tr.b], mesh.positions[tr.a]),
                               sub3(mesh.positions[tr.c], mesh.positions[tr.a]));
        const uint32_t ids[3] = {tr.a, tr.b, tr.c};
        for (uint32_t id : ids)
        {
            Vec3& acc = mesh.normals[id];
            acc.x += cr.x; acc.y += cr.y; acc.z += cr.z;
        }
    }

    // 角与顶点一一对应：corner 记录按 f 展开顺序（每三角形 3 个）排列。
    for (size_t t = 0; t < mesh.triangles.size(); ++t)
    {
        const Tri& tr = mesh.triangles[t];
        const uint32_t ids[3] = {tr.a, tr.b, tr.c};
        for (uint32_t k = 0; k < 3u; ++k)
        {
            const size_t corner = t * 3u + k;
            const uint32_t nrmId = mesh.cornerNrm[corner];
            if (nrmId != UINT32_MAX && nrmId < vnList.size())
            {
                Vec3& acc = fileNrm[ids[k]];
                acc.x += vnList[nrmId].x; acc.y += vnList[nrmId].y; acc.z += vnList[nrmId].z;
                ++fileNrmCount[ids[k]];
            }
            const uint32_t uvId = mesh.cornerUv[corner];
            if (uvId != UINT32_MAX && uvId < vtList.size() && hasUv[ids[k]] == 0u)
            {
                // 与 src/Scene/Model.cpp:955-960 同口径：Vulkan 的 UV 原点在左上，
                // OBJ 在左下，装载时统一 v = 1 - v，这样 meshlet 与普通绘制的贴图朝向一致。
                fileUv[ids[k]] = Vec2{vtList[uvId][0], 1.0f - vtList[uvId][1]};
                hasUv[ids[k]] = 1u;
            }
        }
    }

    for (size_t i = 0; i < vertexTotal; ++i)
    {
        if (fileNrmCount[i] > 0u) { mesh.normals[i] = fileNrm[i]; }
        mesh.normals[i] = normalize3(mesh.normals[i]);
        mesh.normalsFromFile = mesh.normalsFromFile || (fileNrmCount[i] > 0u);
    }

    mesh.uvs.assign(vertexTotal, Vec2{0.0f, 0.0f});
    bool anyUv = false;
    for (size_t i = 0; i < vertexTotal; ++i)
    {
        if (hasUv[i] != 0u) { mesh.uvs[i] = fileUv[i]; anyUv = true; }
    }
    mesh.uvsFromFile = anyUv;
    if (!anyUv)
    {
        double mn[2] = {1e300, 1e300};
        double mx[2] = {-1e300, -1e300};
        for (const Vec3& v : mesh.positions)
        {
            const double xz[2] = {v.x, v.z};
            for (int a = 0; a < 2; ++a)
            {
                if (xz[a] < mn[a]) { mn[a] = xz[a]; }
                if (xz[a] > mx[a]) { mx[a] = xz[a]; }
            }
        }
        for (int a = 0; a < 2; ++a)
        {
            if (!(mx[a] > mn[a])) { mx[a] = mn[a] + 1.0; }
        }
        for (size_t i = 0; i < vertexTotal; ++i)
        {
            mesh.uvs[i] = Vec2{static_cast<float>((mesh.positions[i].x - mn[0]) / (mx[0] - mn[0])),
                               static_cast<float>((mesh.positions[i].z - mn[1]) / (mx[1] - mn[1]))};
        }
    }

    if (mesh.positions.empty())
    {
        error = "input has no vertices";
        return false;
    }
    if (mesh.triangles.empty())
    {
        error = "input has no non-degenerate triangles";
        return false;
    }
    return true;
}
struct RawCluster
{
    uint32_t level = 0;
    std::vector<Vec3> pos;   // cluster-local vertex table
    std::vector<Tri> tris;   // indices into pos
    std::vector<Vec3> nrm;   // per-vertex unit normal (attribute section, 决策 120)
    std::vector<Vec2> uv;    // per-vertex uv (attribute section, 决策 120)
    float lodError = 0.0f;   // world-unit error bound; 0 for leaves
    // 保守包围球（决策 120）：叶子用自己的顶点，父层用「被合并的子层顶点并集」，
    // 保证父层的球一定罩住所有子层顶点。原来的实现用简化后的顶点算球，不保守。
    Bounds covBounds;
};

// Sort a cluster's vertices by position bits and remap its triangles. This is
// the canonical form both the writer and --verify consume, so parent building
// never depends on in-memory order that the file would not preserve.
void canonicalizeCluster(RawCluster& c)
{
    const size_t n = c.pos.size();
    std::vector<uint32_t> order(n);
    for (size_t i = 0; i < n; ++i) { order[i] = static_cast<uint32_t>(i); }
    std::sort(order.begin(), order.end(), [&c](uint32_t a, uint32_t b) {
        return keyOf(c.pos[a]) < keyOf(c.pos[b]);
    });
    std::vector<uint32_t> remap(n);
    std::vector<Vec3> sorted(n);
    std::vector<Vec3> sortedNrm(n);
    std::vector<Vec2> sortedUv(n);
    const bool hasNrm = (c.nrm.size() == n);
    const bool hasUv = (c.uv.size() == n);
    for (size_t k = 0; k < n; ++k)
    {
        remap[order[k]] = static_cast<uint32_t>(k);
        sorted[k] = c.pos[order[k]];
        if (hasNrm) { sortedNrm[k] = c.nrm[order[k]]; }
        if (hasUv) { sortedUv[k] = c.uv[order[k]]; }
    }
    for (Tri& t : c.tris)
    {
        t.a = remap[t.a];
        t.b = remap[t.b];
        t.c = remap[t.c];
    }
    c.pos.swap(sorted);
    if (hasNrm) { c.nrm.swap(sortedNrm); }
    if (hasUv) { c.uv.swap(sortedUv); }
}

// Greedy connected clustering: seed = lowest unassigned triangle, grow through
// edge-adjacent triangles in ascending triangle-index order while the vertex
// and triangle caps hold. Deterministic by construction.
bool buildLeaves(const ObjMesh& mesh, uint32_t maxVerts, uint32_t maxTris,
                 std::vector<RawCluster>& out, std::string& error)
{
    const uint32_t triCount = static_cast<uint32_t>(mesh.triangles.size());
    auto edgeKey = [](uint32_t a, uint32_t b) -> uint64_t {
        if (a > b) { std::swap(a, b); }
        return (static_cast<uint64_t>(a) << 32) | b;
    };

    std::map<uint64_t, std::vector<uint32_t>> edgeTris;
    for (uint32_t t = 0; t < triCount; ++t)
    {
        const Tri& tr = mesh.triangles[t];
        edgeTris[edgeKey(tr.a, tr.b)].push_back(t);
        edgeTris[edgeKey(tr.b, tr.c)].push_back(t);
        edgeTris[edgeKey(tr.a, tr.c)].push_back(t);
    }

    std::vector<uint8_t> assigned(triCount, 0);
    std::vector<int32_t> localOf(mesh.positions.size(), -1);

    for (uint32_t seed = 0; seed < triCount; ++seed)
    {
        if (assigned[seed]) { continue; }
        RawCluster cluster;
        cluster.level = 0;
        std::vector<uint32_t> used;
        std::vector<uint32_t> triList;
        std::set<uint32_t> frontier;
        uint32_t triIn = 0;

        auto tryAdd = [&](uint32_t t) -> bool {
            const Tri& tr = mesh.triangles[t];
            uint32_t add = 0;
            if (localOf[tr.a] < 0) { ++add; }
            if (localOf[tr.b] < 0 && tr.b != tr.a) { ++add; }
            if (localOf[tr.c] < 0 && tr.c != tr.a && tr.c != tr.b) { ++add; }
            if (static_cast<uint32_t>(used.size()) + add > maxVerts) { return false; }
            if (triIn + 1 > maxTris) { return false; }
            if (localOf[tr.a] < 0) { localOf[tr.a] = static_cast<int32_t>(used.size()); used.push_back(tr.a); }
            if (localOf[tr.b] < 0) { localOf[tr.b] = static_cast<int32_t>(used.size()); used.push_back(tr.b); }
            if (localOf[tr.c] < 0) { localOf[tr.c] = static_cast<int32_t>(used.size()); used.push_back(tr.c); }
            ++triIn;
            triList.push_back(t);
            assigned[t] = 1;
            return true;
        };

        auto pushNeighbors = [&](uint32_t t) {
            const Tri& tr = mesh.triangles[t];
            const uint64_t keys[3] = {edgeKey(tr.a, tr.b), edgeKey(tr.b, tr.c), edgeKey(tr.a, tr.c)};
            for (uint64_t k : keys)
            {
                for (uint32_t nt : edgeTris[k])
                {
                    if (!assigned[nt]) { frontier.insert(nt); }
                }
            }
        };

        if (!tryAdd(seed))
        {
            error = "seed triangle does not fit the caps";
            return false;
        }
        pushNeighbors(seed);

        while (!frontier.empty())
        {
            const uint32_t t = *frontier.begin();
            frontier.erase(frontier.begin());
            if (assigned[t]) { continue; }
            // A triangle rejected for caps can never fit later in this cluster
            // (caps only shrink), so it is not re-queued.
            if (!tryAdd(t)) { continue; }
            pushNeighbors(t);
        }

        std::vector<uint32_t> sortedUsed = used;
        std::sort(sortedUsed.begin(), sortedUsed.end());
        std::vector<uint32_t> newLocalOf(mesh.positions.size(), UINT32_MAX);
        cluster.pos.resize(sortedUsed.size());
        cluster.nrm.resize(sortedUsed.size());
        cluster.uv.resize(sortedUsed.size());
        for (size_t k = 0; k < sortedUsed.size(); ++k)
        {
            newLocalOf[sortedUsed[k]] = static_cast<uint32_t>(k);
            cluster.pos[k] = mesh.positions[sortedUsed[k]];
            cluster.nrm[k] = mesh.normals[sortedUsed[k]];
            cluster.uv[k] = mesh.uvs[sortedUsed[k]];
        }
        cluster.covBounds = computeBounds(cluster.pos);
        cluster.tris.reserve(triList.size());
        for (uint32_t t : triList)
        {
            const Tri& tr = mesh.triangles[t];
            cluster.tris.push_back(Tri{newLocalOf[tr.a], newLocalOf[tr.b], newLocalOf[tr.c]});
        }
        for (uint32_t id : used) { localOf[id] = -1; }

        canonicalizeCluster(cluster);
        out.push_back(std::move(cluster));
    }
    if (out.empty())
    {
        error = "no clusters produced";
        return false;
    }
    return true;
}
struct SimResult
{
    std::vector<Vec3> pos;
    std::vector<Tri> tris;
    std::vector<Vec3> nrm;
    std::vector<Vec2> uv;
    float error = 0.0f;
};

struct EdgeRec
{
    double len2 = 0.0;
    uint32_t a = 0;
    uint32_t b = 0;

    bool operator<(const EdgeRec& o) const
    {
        if (len2 != o.len2) { return len2 < o.len2; }
        if (a != o.a) { return a < o.a; }
        return b < o.b;
    }
};

std::array<uint32_t, 3> canonTri(const Tri& t)
{
    uint32_t v[3] = {t.a, t.b, t.c};
    std::sort(v, v + 3);
    return std::array<uint32_t, 3>{v[0], v[1], v[2]};
}

// Decision 125: quadric error metric (QEM) simplification.
//
// The previous shortest-edge collapse (decision 124) dropped the two triangles that shared the
// collapsed edge and never let the surrounding fan grow back, so a 4:1 parent kept its bounding
// box but lost ~35% of its area to interior holes (measured: level 1 area/ref = 0.647 even with
// the full 128/255 budget). QEM orders the collapses by geometric error and relocates the survivor
// to the position that minimises the summed quadric, which is exactly the move that lets the
// remaining fan expand over the removed wedge.
struct Quadric
{
    double m[10] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};

    void addPlane(double nx, double ny, double nz, double d, double w)
    {
        m[0] += w * nx * nx;
        m[1] += w * nx * ny;
        m[2] += w * nx * nz;
        m[3] += w * nx * d;
        m[4] += w * ny * ny;
        m[5] += w * ny * nz;
        m[6] += w * ny * d;
        m[7] += w * nz * nz;
        m[8] += w * nz * d;
        m[9] += w * d * d;
    }

    void add(const Quadric& o)
    {
        for (uint32_t i = 0; i < 10u; ++i) { m[i] += o.m[i]; }
    }

    double eval(const Vec3& p) const
    {
        const double x = p.x;
        const double y = p.y;
        const double z = p.z;
        return m[0] * x * x + 2.0 * m[1] * x * y + 2.0 * m[2] * x * z + 2.0 * m[3] * x +
               m[4] * y * y + 2.0 * m[5] * y * z + 2.0 * m[6] * y +
               m[7] * z * z + 2.0 * m[8] * z + m[9];
    }
};

Quadric planeQuadric(const Vec3& a, const Vec3& b, const Vec3& c)
{
    const Vec3 u{b.x - a.x, b.y - a.y, b.z - a.z};
    const Vec3 v{c.x - a.x, c.y - a.y, c.z - a.z};
    const Vec3 n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
    const double len = std::sqrt(static_cast<double>(n.x) * n.x + static_cast<double>(n.y) * n.y +
                                 static_cast<double>(n.z) * n.z);
    Quadric q;
    if (!(len > 1e-20)) { return q; }
    const double nx = n.x / len;
    const double ny = n.y / len;
    const double nz = n.z / len;
    const double d = -(nx * a.x + ny * a.y + nz * a.z);
    q.addPlane(nx, ny, nz, d, 0.5 * len); // area weighted
    return q;
}

// Solves the 3x3 quadric system for the error-minimising position. Returns false when the system is
// singular (flat neighbourhood) so the caller can fall back to the best of a few candidates.
bool solveQuadricPosition(const Quadric& q, Vec3& out)
{
    const double a11 = q.m[0];
    const double a12 = q.m[1];
    const double a13 = q.m[2];
    const double a22 = q.m[4];
    const double a23 = q.m[5];
    const double a33 = q.m[7];
    const double b1 = -q.m[3];
    const double b2 = -q.m[6];
    const double b3 = -q.m[8];
    const double det = a11 * (a22 * a33 - a23 * a23) - a12 * (a12 * a33 - a23 * a13) +
                       a13 * (a12 * a23 - a22 * a13);
    const double scale = std::max(std::max(std::fabs(a11), std::fabs(a22)), std::fabs(a33));
    if (!(scale > 0.0) || std::fabs(det) <= 1e-12 * scale * scale * scale) { return false; }
    const double dx = b1 * (a22 * a33 - a23 * a23) - a12 * (b2 * a33 - a23 * b3) +
                      a13 * (b2 * a23 - a22 * b3);
    const double dy = a11 * (b2 * a33 - a23 * b3) - b1 * (a12 * a33 - a13 * a23) +
                      a13 * (a12 * b3 - b2 * a13);
    const double dz = a11 * (a22 * b3 - a23 * b2) - a12 * (a12 * b3 - a13 * b2) +
                      b1 * (a12 * a23 - a22 * a13);
    out = Vec3{static_cast<float>(dx / det), static_cast<float>(dy / det), static_cast<float>(dz / det)};
    return true;
}

// Deterministic QEM simplification of a union triangle set.
// Picks the live edge with the smallest quadric error, relocates the survivor to the optimal
// position (clamped to the edge length so a degenerate solve cannot teleport geometry), refuses
// collapses that break the link condition, flip a triangle or leave a hole, and accumulates a
// conservative world-unit error bound. Stops when both caps hold or no edge remains.
SimResult simplifyUnion(std::vector<Vec3> pos, std::vector<Tri> tris, std::vector<Vec3> nrm,
                        std::vector<Vec2> uv, std::vector<float> verr,
                        uint32_t maxVerts, uint32_t maxTris, bool lockBoundary)
{
    const uint32_t nv = static_cast<uint32_t>(pos.size());
    const uint32_t nt = static_cast<uint32_t>(tris.size());
    std::vector<uint8_t> alive(nv, 1);
    std::vector<uint8_t> triAlive(nt, 0);
    std::set<std::array<uint32_t, 3>> triSet;
    std::vector<std::vector<uint32_t>> trisOfVert(nv);
    uint32_t aliveTris = 0;

    for (uint32_t t = 0; t < nt; ++t)
    {
        const Tri& tr = tris[t];
        if (tr.a == tr.b || tr.b == tr.c || tr.a == tr.c) { continue; }
        if (!(triArea2(pos[tr.a], pos[tr.b], pos[tr.c]) > 0.0)) { continue; }
        if (!triSet.insert(canonTri(tr)).second) { continue; }
        triAlive[t] = 1;
        ++aliveTris;
        trisOfVert[tr.a].push_back(t);
        trisOfVert[tr.b].push_back(t);
        trisOfVert[tr.c].push_back(t);
    }

    std::map<std::pair<uint32_t, uint32_t>, uint32_t> edgeRef;
    auto pairKey = [](uint32_t a, uint32_t b) {
        if (a > b) { std::swap(a, b); }
        return std::make_pair(a, b);
    };

    const auto sub3 = [](const Vec3& a, const Vec3& b) {
        return Vec3{a.x - b.x, a.y - b.y, a.z - b.z};
    };
    const auto cross3 = [](const Vec3& a, const Vec3& b) {
        return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
    };
    const auto dot3 = [](const Vec3& a, const Vec3& b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    };

    // Quadrics: area-weighted face planes per vertex.
    std::vector<Quadric> quad(nv);
    for (uint32_t t = 0; t < nt; ++t)
    {
        if (!triAlive[t]) { continue; }
        const Tri& tr = tris[t];
        const Quadric q = planeQuadric(pos[tr.a], pos[tr.b], pos[tr.c]);
        quad[tr.a].add(q);
        quad[tr.b].add(q);
        quad[tr.c].add(q);
    }

    struct EdgeRec
    {
        double cost = 0.0;
        uint32_t a = 0;
        uint32_t b = 0;

        bool operator<(const EdgeRec& o) const
        {
            if (cost != o.cost) { return cost < o.cost; }
            if (a != o.a) { return a < o.a; }
            return b < o.b;
        }
    };
    std::set<EdgeRec> queue;

    // Optimal position + error for collapsing (a, b). Deterministic: the candidate order is fixed.
    auto collapseCost = [&](uint32_t a, uint32_t b, Vec3& opt) -> double {
        Quadric q = quad[a];
        q.add(quad[b]);
        Vec3 solved{0.0f, 0.0f, 0.0f};
        const Vec3 mid{(pos[a].x + pos[b].x) * 0.5f, (pos[a].y + pos[b].y) * 0.5f,
                       (pos[a].z + pos[b].z) * 0.5f};
        bool havePos = solveQuadricPosition(q, solved);
        if (havePos)
        {
            const double dx = static_cast<double>(solved.x) - mid.x;
            const double dy = static_cast<double>(solved.y) - mid.y;
            const double dz = static_cast<double>(solved.z) - mid.z;
            const double radius2 = (static_cast<double>(pos[a].x) - pos[b].x) *
                                       (static_cast<double>(pos[a].x) - pos[b].x) +
                                   (static_cast<double>(pos[a].y) - pos[b].y) *
                                       (static_cast<double>(pos[a].y) - pos[b].y) +
                                   (static_cast<double>(pos[a].z) - pos[b].z) *
                                       (static_cast<double>(pos[a].z) - pos[b].z);
            if (!(dx * dx + dy * dy + dz * dz <= radius2)) { havePos = false; }
        }
        if (havePos)
        {
            opt = solved;
            return q.eval(solved);
        }
        // Singular or runaway solve: pick the cheapest of midpoint / endpoint a / endpoint b.
        double best = q.eval(mid);
        opt = mid;
        const double ca = q.eval(pos[a]);
        if (ca < best) { best = ca; opt = pos[a]; }
        const double cb = q.eval(pos[b]);
        if (cb < best) { best = cb; opt = pos[b]; }
        return best;
    };

    auto incEdge = [&](uint32_t a, uint32_t b) {
        const auto k = pairKey(a, b);
        const auto it = edgeRef.find(k);
        if (it == edgeRef.end())
        {
            edgeRef.emplace(k, 1u);
            Vec3 opt{0.0f, 0.0f, 0.0f};
            queue.insert(EdgeRec{collapseCost(k.first, k.second, opt), k.first, k.second});
        }
        else
        {
            ++it->second;
        }
    };
    auto decEdge = [&](uint32_t a, uint32_t b) {
        const auto k = pairKey(a, b);
        const auto it = edgeRef.find(k);
        if (it == edgeRef.end()) { return; }
        if (it->second > 1) { --it->second; }
        else { edgeRef.erase(it); }
    };

    for (uint32_t t = 0; t < nt; ++t)
    {
        if (!triAlive[t]) { continue; }
        incEdge(tris[t].a, tris[t].b);
        incEdge(tris[t].b, tris[t].c);
        incEdge(tris[t].a, tris[t].c);
    }

    // Boundary constraint planes: a boundary edge owns a plane perpendicular to its single face, so
    // collapsing along the outline cannot pull the patch inward (that is what kept creating holes).
    for (const auto& kv : edgeRef)
    {
        if (kv.second != 1u) { continue; }
        const uint32_t a = kv.first.first;
        const uint32_t b = kv.first.second;
        const Vec3 edge = sub3(pos[b], pos[a]);
        const double edgeLen = std::sqrt(static_cast<double>(edge.x) * edge.x +
                                         static_cast<double>(edge.y) * edge.y +
                                         static_cast<double>(edge.z) * edge.z);
        if (!(edgeLen > 1e-12)) { continue; }
        for (uint32_t t : trisOfVert[a])
        {
            if (!triAlive[t]) { continue; }
            const Tri& tr = tris[t];
            const bool hasA = (tr.a == a || tr.b == a || tr.c == a);
            const bool hasB = (tr.a == b || tr.b == b || tr.c == b);
            if (!hasA || !hasB) { continue; }
            const Vec3 fn = cross3(sub3(pos[tr.b], pos[tr.a]), sub3(pos[tr.c], pos[tr.a]));
            const Vec3 axis = cross3(edge, fn);
            const double axisLen = std::sqrt(static_cast<double>(axis.x) * axis.x +
                                             static_cast<double>(axis.y) * axis.y +
                                             static_cast<double>(axis.z) * axis.z);
            if (!(axisLen > 1e-20)) { break; }
            const double nx = axis.x / axisLen;
            const double ny = axis.y / axisLen;
            const double nz = axis.z / axisLen;
            const double d = -(nx * pos[a].x + ny * pos[a].y + nz * pos[a].z);
            Quadric bq;
            bq.addPlane(nx, ny, nz, d, 4.0 * edgeLen);
            quad[a].add(bq);
            quad[b].add(bq);
            break;
        }
    }

    float globalErr = 0.0f;
    for (float e : verr) { globalErr = std::max(globalErr, e); }

    uint32_t targetTris = (aliveTris > 1) ? (aliveTris / 2u) : 1u;
    if (targetTris > maxTris) { targetTris = maxTris; }
    if (targetTris < 1u) { targetTris = 1u; }

    std::vector<uint32_t> nbrKeep;
    std::vector<uint32_t> nbrRem;
    const auto neighboursOf = [&](uint32_t v, std::vector<uint32_t>& out) {
        out.clear();
        for (uint32_t t : trisOfVert[v])
        {
            if (!triAlive[t]) { continue; }
            const Tri& tr = tris[t];
            if (tr.a != v) { out.push_back(tr.a); }
            if (tr.b != v) { out.push_back(tr.b); }
            if (tr.c != v) { out.push_back(tr.c); }
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
    };
    std::vector<uint32_t> stamp(nv, 0u);
    uint32_t stampCounter = 0u;
    auto usedVertexCount = [&]() -> uint32_t {
        ++stampCounter;
        uint32_t c = 0;
        for (uint32_t t = 0; t < nt; ++t)
        {
            if (!triAlive[t]) { continue; }
            const Tri& tr = tris[t];
            const uint32_t ids[3] = {tr.a, tr.b, tr.c};
            for (uint32_t id : ids)
            {
                if (stamp[id] != stampCounter) { stamp[id] = stampCounter; ++c; }
            }
        }
        return c;
    };

    uint32_t staleReinserts = 0u;
    while (!queue.empty())
    {
        if (aliveTris <= targetTris && usedVertexCount() <= maxVerts) { break; }
        if (aliveTris <= 1u) { break; }
        const EdgeRec e = *queue.begin();
        queue.erase(queue.begin());
        const uint32_t keep = e.a;
        const uint32_t rem = e.b;
        if (keep >= nv || rem >= nv) { continue; }
        if (!alive[keep] || !alive[rem]) { continue; }
        if (edgeRef.find(std::make_pair(keep, rem)) == edgeRef.end()) { continue; } // stale entry

        Vec3 opt{0.0f, 0.0f, 0.0f};
        const double cost = collapseCost(keep, rem, opt);
        // Lazy queue: the entry is stale when either endpoint's quadric changed since it was pushed.
        if (std::fabs(cost - e.cost) > 1e-12 * (1.0 + std::fabs(cost)) && staleReinserts < 8u * edgeRef.size() + 64u)
        {
            ++staleReinserts;
            queue.insert(EdgeRec{cost, keep, rem});
            continue;
        }

        if (lockBoundary)
        {
            bool onOutline = false;
            for (uint32_t v : {keep, rem})
            {
                for (uint32_t t : trisOfVert[v])
                {
                    if (!triAlive[t] || onOutline) { continue; }
                    const Tri& tr = tris[t];
                    const uint32_t vv[3] = {tr.a, tr.b, tr.c};
                    for (uint32_t k = 0; k < 3u; ++k)
                    {
                        const auto eit = edgeRef.find(pairKey(vv[k], vv[(k + 1u) % 3u]));
                        if (eit != edgeRef.end() && eit->second == 1u) { onOutline = true; break; }
                    }
                }
            }
            if (onOutline) { continue; }
        }

        // Link condition: a manifold-safe collapse needs the two vertex neighbourhoods to intersect
        // in exactly the opposite vertices of the shared triangles.
        neighboursOf(keep, nbrKeep);
        neighboursOf(rem, nbrRem);
        uint32_t common = 0u;
        for (size_t i = 0u, j = 0u; i < nbrKeep.size() && j < nbrRem.size();)
        {
            if (nbrKeep[i] < nbrRem[j]) { ++i; }
            else if (nbrRem[j] < nbrKeep[i]) { ++j; }
            else { ++common; ++i; ++j; }
        }
        uint32_t shared = 0u;
        for (uint32_t t : trisOfVert[rem])
        {
            if (!triAlive[t]) { continue; }
            const Tri& tr = tris[t];
            if (tr.a == keep || tr.b == keep || tr.c == keep) { ++shared; }
        }
        if (common != shared) { continue; }

        std::vector<uint32_t> affected;
        for (uint32_t t : trisOfVert[rem])
        {
            if (!triAlive[t]) { continue; }
            const Tri& tr = tris[t];
            if (tr.a != rem && tr.b != rem && tr.c != rem) { continue; }
            affected.push_back(t);
        }
        if (affected.empty()) { continue; }
        std::sort(affected.begin(), affected.end());
        affected.erase(std::unique(affected.begin(), affected.end()), affected.end());

        // Flip guard: evaluate the rewired fan at the new position, not at the old one.
        bool flips = false;
        for (uint32_t t : affected)
        {
            const Tri& tr = tris[t];
            if (!triAlive[t]) { continue; }
            const Vec3 n0 = cross3(sub3(pos[tr.b], pos[tr.a]), sub3(pos[tr.c], pos[tr.a]));
            const uint32_t a2 = (tr.a == rem) ? keep : tr.a;
            const uint32_t b2 = (tr.b == rem) ? keep : tr.b;
            const uint32_t c2 = (tr.c == rem) ? keep : tr.c;
            if (a2 == b2 || b2 == c2 || a2 == c2) { continue; }
            const Vec3 q0 = (tr.a == rem) ? opt : pos[tr.a];
            const Vec3 q1 = (tr.b == rem) ? opt : pos[tr.b];
            const Vec3 q2 = (tr.c == rem) ? opt : pos[tr.c];
            const Vec3 n1 = cross3(sub3(q1, q0), sub3(q2, q0));
            if (dot3(n0, n1) < 0.0) { flips = true; break; }
        }
        if (flips) { continue; }

        for (uint32_t t : affected)
        {
            const Tri& tr = tris[t];
            decEdge(tr.a, tr.b);
            decEdge(tr.b, tr.c);
            decEdge(tr.a, tr.c);
        }

        const float dx = opt.x - pos[keep].x;
        const float dy = opt.y - pos[keep].y;
        const float dz = opt.z - pos[keep].z;
        const float moved = std::sqrt(dx * dx + dy * dy + dz * dz);
        pos[keep] = opt;
        for (uint32_t t : affected)
        {
            Tri& tr = tris[t];
            triSet.erase(canonTri(tr));
            if (tr.a == rem) { tr.a = keep; }
            else if (tr.b == rem) { tr.b = keep; }
            else { tr.c = keep; }

            bool ok = true;
            if (tr.a == tr.b || tr.b == tr.c || tr.a == tr.c) { ok = false; }
            else if (!(triArea2(pos[tr.a], pos[tr.b], pos[tr.c]) > 0.0)) { ok = false; }
            else if (triSet.find(canonTri(tr)) != triSet.end()) { ok = false; }
            else { triSet.insert(canonTri(tr)); }

            if (!ok)
            {
                triAlive[t] = 0;
                --aliveTris;
                continue;
            }
            trisOfVert[keep].push_back(t);
            incEdge(tr.a, tr.b);
            incEdge(tr.b, tr.c);
            incEdge(tr.a, tr.c);
        }
        alive[rem] = 0;
        quad[keep].add(quad[rem]);
        verr[keep] = std::max(std::max(verr[keep], verr[rem]), moved);
        globalErr = std::max(globalErr, verr[keep]);
        // Attributes (decision 120): average the normals, keep the survivor's UV.
        nrm[keep] = normalize3(Vec3{nrm[keep].x + nrm[rem].x, nrm[keep].y + nrm[rem].y,
                                    nrm[keep].z + nrm[rem].z});
    }

    std::vector<uint8_t> used(nv, 0);
    for (uint32_t t = 0; t < nt; ++t)
    {
        if (!triAlive[t]) { continue; }
        used[tris[t].a] = 1;
        used[tris[t].b] = 1;
        used[tris[t].c] = 1;
    }
    std::vector<uint32_t> usedList;
    for (uint32_t i = 0; i < nv; ++i)
    {
        if (used[i]) { usedList.push_back(i); }
    }
    std::sort(usedList.begin(), usedList.end(), [&pos](uint32_t a, uint32_t b) {
        return keyOf(pos[a]) < keyOf(pos[b]);
    });
    std::vector<uint32_t> remap(nv, UINT32_MAX);
    SimResult result;
    result.pos.resize(usedList.size());
    result.nrm.resize(usedList.size());
    result.uv.resize(usedList.size());
    for (size_t k = 0; k < usedList.size(); ++k)
    {
        remap[usedList[k]] = static_cast<uint32_t>(k);
        result.pos[k] = pos[usedList[k]];
        result.nrm[k] = nrm[usedList[k]];
        result.uv[k] = uv[usedList[k]];
    }
    for (uint32_t t = 0; t < nt; ++t)
    {
        if (!triAlive[t]) { continue; }
        result.tris.push_back(Tri{remap[tris[t].a], remap[tris[t].b], remap[tris[t].c]});
    }
    result.error = globalErr;
    return result;
}

struct BuildResult
{
    std::vector<RawCluster> clusters;   // level-major, level 0 first
    std::vector<uint32_t> levelStart;   // size lodCount + 1
    uint32_t sourceTriangles = 0;
    uint32_t lockFallbacks = 0u;        // groups that could not honour the outline lock
};

uint32_t indexBitsFor(uint32_t vertexCount)
{
    uint32_t bits = 1;
    while ((1u << bits) < vertexCount) { ++bits; }
    return bits;
}

// Builds level 0 greedily, then folds each level into groups of kGroupSize
// children. Parent error is clamped up to the previous level's maximum so the
// per-level error bound never decreases down the hierarchy.
bool buildAll(const ObjMesh& mesh, uint32_t maxVerts, uint32_t maxTris, uint32_t lodLevels,
              uint32_t groupSize, uint32_t parentMaxVerts, uint32_t parentMaxTris, bool lockBoundary,
              BuildResult& build, std::string& error)
{
    build.clusters.clear();
    build.levelStart.clear();
    if (groupSize < 2u) { groupSize = 2u; }   // decision 124: grouping is a knob, not 4:1 forever
    if (!buildLeaves(mesh, maxVerts, maxTris, build.clusters, error)) { return false; }
    build.sourceTriangles = static_cast<uint32_t>(mesh.triangles.size());
    build.levelStart.push_back(0u);
    build.levelStart.push_back(static_cast<uint32_t>(build.clusters.size()));

    while (true)
    {
        const uint32_t level = static_cast<uint32_t>(build.levelStart.size()) - 2u;
        if (level + 1u >= lodLevels) { break; }
        const uint32_t begin = build.levelStart[level];
        const uint32_t end = build.levelStart[level + 1];
        const uint32_t count = end - begin;
        if (count <= 1u) { break; }

        float prevMax = 0.0f;
        for (uint32_t i = begin; i < end; ++i)
        {
            prevMax = std::max(prevMax, build.clusters[i].lodError);
        }

        std::vector<RawCluster> parents;
        parents.reserve((count + groupSize - 1u) / groupSize);
        for (uint32_t groupBegin = 0; groupBegin < count; groupBegin += groupSize)
        {
            const uint32_t groupEnd = std::min(groupBegin + groupSize, count);
            std::vector<Vec3> pos;
            std::vector<Tri> tris;
            std::vector<Vec3> nrm;
            std::vector<Vec2> uv;
            std::vector<float> verr;
            for (uint32_t c = groupBegin; c < groupEnd; ++c)
            {
                const RawCluster& child = build.clusters[begin + c];
                const uint32_t base = static_cast<uint32_t>(pos.size());
                for (const Vec3& p : child.pos) { pos.push_back(p); }
                for (const Tri& t : child.tris)
                {
                    tris.push_back(Tri{t.a + base, t.b + base, t.c + base});
                }
                for (const Vec3& n : child.nrm) { nrm.push_back(n); }
                for (const Vec2& t : child.uv) { uv.push_back(t); }
                for (size_t i = 0; i < child.pos.size(); ++i) { verr.push_back(child.lodError); }
            }
            // 保守包围球必须在简化之前、按子层顶点并集算（决策 120）。
            const Bounds covBounds = computeBounds(pos);
            SimResult sim;
            {
                sim = simplifyUnion(pos, tris, nrm, uv, verr, parentMaxVerts, parentMaxTris,
                                    lockBoundary);
                if (lockBoundary &&
                    (sim.pos.size() > parentMaxVerts || sim.tris.size() > parentMaxTris))
                {
                    // Decision 124: protecting the outline can make the cap unreachable (the patch
                    // keeps every outline vertex, so a dense group cannot shrink below the budget).
                    // Fall back to the unlocked collapse for that group instead of failing the build.
                    ++build.lockFallbacks;
                    sim = simplifyUnion(pos, tris, nrm, uv, verr, parentMaxVerts, parentMaxTris, false);
                }
            }
            if (sim.pos.empty() || sim.tris.empty())
            {
                error = "simplification produced an empty parent cluster";
                return false;
            }
            RawCluster parent;
            parent.level = level + 1u;
            parent.pos = sim.pos;
            parent.tris = sim.tris;
            parent.nrm = sim.nrm;
            parent.uv = sim.uv;
            parent.covBounds = covBounds;
            parent.lodError = std::max(sim.error, prevMax);
            canonicalizeCluster(parent);
            parent.covBounds = mergeBounds(covBounds, computeBounds(parent.pos));
            parents.push_back(std::move(parent));
        }

        for (RawCluster& p : parents) { build.clusters.push_back(std::move(p)); }
        build.levelStart.push_back(static_cast<uint32_t>(build.clusters.size()));
    }

    if (build.levelStart.size() < 3u)
    {
        error = "hierarchy has fewer than 2 LOD levels";
        return false;
    }
    return true;
}

struct IdxHeader
{
    uint32_t magic = msh::kFileMagic;
    uint32_t version = msh::kFileVersion;
    uint32_t clusterCount = 0;
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;
    uint32_t lodCount = 0;
    uint32_t sourceTriangles = 0;
    uint32_t fileFlags = 0;
};

void putU32(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void putF32(std::vector<uint8_t>& out, float f)
{
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    putU32(out, u);
}

uint32_t getU32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

float getF32(const uint8_t* p)
{
    const uint32_t u = getU32(p);
    float f = 0.0f;
    std::memcpy(&f, &u, sizeof(f));
    return f;
}

// Serializes the build result to the v1 byte layout. Offsets are emitted in
// file order: cluster slices are concatenated into the global vertex table and
// the global u8 index array.
bool serialize(const BuildResult& build, std::vector<uint8_t>& out, std::string& error)
{
    IdxHeader header;
    header.clusterCount = static_cast<uint32_t>(build.clusters.size());
    header.lodCount = static_cast<uint32_t>(build.levelStart.size()) - 1u;
    header.sourceTriangles = build.sourceTriangles;
    header.fileFlags = msh::kFileFlagVertexAttributes;

    std::vector<msh::MeshletClusterPacked> packed(header.clusterCount);
    std::vector<uint32_t> vertOffsets(header.clusterCount, 0u);
    std::vector<uint32_t> idxOffsets(header.clusterCount, 0u);

    // v1 的 14 位 vertexCount 只存在于簇内 word0（src/Render/Meshlet.h:50、
    // MeshletPacking.cpp:63），文件头 [12] vertexCount 是完整 u32（Meshlet.h:7 的布局注释、
    // MeshletAsset.cpp:68 直接读 header[3]，并在 MeshletAsset.cpp:111 用 u64 校验
    // vertexOffset + vertices）。因此全局顶点表只受 u32 约束；P6-1 初版在这里误用了
    // 14 位上限，200 万三角形（全局表约 100 万项）会被误判，现改为 u32 溢出检查。
    uint64_t vertexCount64 = 0;
    uint64_t indexCount64 = 0;
    for (uint32_t i = 0; i < header.clusterCount; ++i)
    {
        const RawCluster& c = build.clusters[i];
        vertOffsets[i] = static_cast<uint32_t>(vertexCount64);
        idxOffsets[i] = static_cast<uint32_t>(indexCount64);
        vertexCount64 += static_cast<uint64_t>(c.pos.size());
        indexCount64 += static_cast<uint64_t>(c.tris.size()) * 3u;
    }
    if (vertexCount64 > 0xFFFFFFFFull || indexCount64 > 0xFFFFFFFFull)
    {
        error = "global vertex/index count exceeds the 32-bit header field";
        return false;
    }
    header.vertexCount = static_cast<uint32_t>(vertexCount64);
    header.indexCount = static_cast<uint32_t>(indexCount64);

    for (uint32_t i = 0; i < header.clusterCount; ++i)
    {
        const RawCluster& c = build.clusters[i];
        const uint32_t vb = indexBitsFor(static_cast<uint32_t>(c.pos.size()));
        if (vb > msh::kDefaultIndexBits)
        {
            error = "cluster needs more than 8 index bits";
            return false;
        }
        // 包围球用保守版本（决策 120）：父层罩住子层顶点并集，而不只是简化后的顶点。
        const Bounds b = (c.covBounds.radius > 0.0f) ? c.covBounds : computeBounds(c.pos);
        msh::MeshletClusterPacked p{};
        p.word0 = msh::packWord0(static_cast<uint32_t>(c.pos.size()), 0u);
        p.word1 = msh::packWord1(static_cast<uint32_t>(c.tris.size()), vb, c.level, 0u);
        p.vertexOffset = vertOffsets[i];
        p.indexOffset = idxOffsets[i];
        p.boundsCenter[0] = b.center[0];
        p.boundsCenter[1] = b.center[1];
        p.boundsCenter[2] = b.center[2];
        p.boundsRadius = b.radius;
        p.lodError = c.lodError;
        p.reserved[0] = 0u;
        p.reserved[1] = 0u;
        p.reserved[2] = 0u;
        packed[i] = p;
    }

    // Flags: level 0 clusters are leaves; every non-leaf level carries
    // kClusterFlagHasParent (v1 hierarchy convention, see tools/meshlet/README.md).
    for (uint32_t level = 0; level < header.lodCount; ++level)
    {
        const uint32_t begin = build.levelStart[level];
        const uint32_t end = build.levelStart[level + 1u];
        const uint32_t flags = (level == 0u) ? msh::kClusterFlagLeaf : msh::kClusterFlagHasParent;
        for (uint32_t i = begin; i < end; ++i)
        {
            packed[i].word1 = msh::packWord1(msh::unpackTriangleCount(packed[i].word1),
                                             msh::unpackIndexBits(packed[i].word1), level, flags);
        }
    }

    out.clear();
    out.reserve(msh::kFileHeaderBytes + static_cast<size_t>(header.clusterCount) * msh::kClusterBytes +
                static_cast<size_t>(vertexCount64) * 12u + static_cast<size_t>(indexCount64) +
                static_cast<size_t>(vertexCount64) * (msh::kNormalBytes + msh::kUvBytes));
    putU32(out, header.magic);
    putU32(out, header.version);
    putU32(out, header.clusterCount);
    putU32(out, header.vertexCount);
    putU32(out, header.indexCount);
    putU32(out, header.lodCount);
    putU32(out, header.sourceTriangles);
    putU32(out, header.fileFlags);
    for (const msh::MeshletClusterPacked& p : packed)
    {
        putU32(out, p.word0);
        putU32(out, p.word1);
        putU32(out, p.vertexOffset);
        putU32(out, p.indexOffset);
        putF32(out, p.boundsCenter[0]);
        putF32(out, p.boundsCenter[1]);
        putF32(out, p.boundsCenter[2]);
        putF32(out, p.boundsRadius);
        putF32(out, p.lodError);
        putU32(out, p.reserved[0]);
        putU32(out, p.reserved[1]);
        putU32(out, p.reserved[2]);
    }
    for (const RawCluster& c : build.clusters)
    {
        for (const Vec3& p : c.pos)
        {
            putF32(out, p.x);
            putF32(out, p.y);
            putF32(out, p.z);
        }
    }
    for (const RawCluster& c : build.clusters)
    {
        for (const Tri& t : c.tris)
        {
            out.push_back(static_cast<uint8_t>(t.a));
            out.push_back(static_cast<uint8_t>(t.b));
            out.push_back(static_cast<uint8_t>(t.c));
        }
    }
    // 属性段（决策 120）：法线 int8 xyz + 1B 对齐，然后 UV uint16 u/v。
    for (const RawCluster& c : build.clusters)
    {
        for (const Vec3& n : c.nrm)
        {
            out.push_back(static_cast<uint8_t>(quantizeSNorm8(n.x)));
            out.push_back(static_cast<uint8_t>(quantizeSNorm8(n.y)));
            out.push_back(static_cast<uint8_t>(quantizeSNorm8(n.z)));
            out.push_back(0u);
        }
    }
    for (const RawCluster& c : build.clusters)
    {
        for (const Vec2& t : c.uv)
        {
            const uint16_t u = quantizeUNorm16(t.x);
            const uint16_t v = quantizeUNorm16(t.y);
            out.push_back(static_cast<uint8_t>(u & 0xFFu));
            out.push_back(static_cast<uint8_t>((u >> 8) & 0xFFu));
            out.push_back(static_cast<uint8_t>(v & 0xFFu));
            out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        }
    }
    return true;
}

bool writeFile(const std::string& path, const std::vector<uint8_t>& bytes, std::string& error)
{
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file)
    {
        error = "cannot open output: " + path;
        return false;
    }
    size_t written = 0;
    if (!bytes.empty())
    {
        written = std::fwrite(bytes.data(), 1, bytes.size(), file);
    }
    const bool ok = (written == bytes.size());
    if (std::fclose(file) != 0) { return false; }
    if (!ok)
    {
        error = "short write to output";
        return false;
    }
    return true;
}
struct LoadedIdx
{
    IdxHeader header;
    std::vector<msh::MeshletClusterPacked> clusters;
    std::vector<float> verts;     // 3 floats per global vertex
    std::vector<uint8_t> indices; // global u8 index array
    std::vector<int8_t> normals;  // 4 per global vertex (xyz + pad), fileFlags bit 0
    std::vector<uint16_t> uvs;    // 2 per global vertex (u, v), fileFlags bit 0
    std::vector<uint8_t> raw;     // exact file bytes, for determinism compare
    uint64_t bytes = 0;
    std::vector<uint32_t> levelStart; // derived from lodLevel fields
};

bool loadIdx(const std::string& path, LoadedIdx& idx, std::string& error)
{
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file)
    {
        error = "cannot open for verify: " + path;
        return false;
    }
    if (std::fseek(file, 0, SEEK_END) != 0)
    {
        std::fclose(file);
        error = "cannot size output file";
        return false;
    }
    const long size = std::ftell(file);
    std::rewind(file);
    if (size < static_cast<long>(msh::kFileHeaderBytes))
    {
        std::fclose(file);
        error = "output file shorter than the 32-byte header";
        return false;
    }
    std::vector<uint8_t> raw(static_cast<size_t>(size));
    const size_t got = std::fread(raw.data(), 1, raw.size(), file);
    std::fclose(file);
    if (got != raw.size())
    {
        error = "short read of output file";
        return false;
    }
    idx.bytes = static_cast<uint64_t>(raw.size());
    idx.raw = raw;

    const uint8_t* p = raw.data();
    idx.header.magic = getU32(p + 0);
    idx.header.version = getU32(p + 4);
    idx.header.clusterCount = getU32(p + 8);
    idx.header.vertexCount = getU32(p + 12);
    idx.header.indexCount = getU32(p + 16);
    idx.header.lodCount = getU32(p + 20);
    idx.header.sourceTriangles = getU32(p + 24);
    idx.header.fileFlags = getU32(p + 28);

    const uint64_t attributeBytes =
        ((idx.header.fileFlags & msh::kFileFlagVertexAttributes) != 0u)
            ? static_cast<uint64_t>(idx.header.vertexCount) *
                  static_cast<uint64_t>(msh::kNormalBytes + msh::kUvBytes)
            : 0u;
    const uint64_t expected = static_cast<uint64_t>(msh::kFileHeaderBytes) +
                              static_cast<uint64_t>(idx.header.clusterCount) * msh::kClusterBytes +
                              static_cast<uint64_t>(idx.header.vertexCount) * 12u +
                              static_cast<uint64_t>(idx.header.indexCount) + attributeBytes;
    if (expected != idx.bytes)
    {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "file size %llu does not match 32+48*%u+12*%u+1*%u = %llu",
                      static_cast<unsigned long long>(idx.bytes), idx.header.clusterCount,
                      idx.header.vertexCount, idx.header.indexCount,
                      static_cast<unsigned long long>(expected));
        error = buf;
        return false;
    }

    idx.clusters.resize(idx.header.clusterCount);
    size_t cursor = msh::kFileHeaderBytes;
    for (uint32_t i = 0; i < idx.header.clusterCount; ++i)
    {
        std::memcpy(&idx.clusters[i], raw.data() + cursor, msh::kClusterBytes);
        cursor += msh::kClusterBytes;
    }
    idx.verts.resize(static_cast<size_t>(idx.header.vertexCount) * 3u);
    for (uint32_t i = 0; i < idx.header.vertexCount; ++i)
    {
        idx.verts[static_cast<size_t>(i) * 3u + 0u] = getF32(raw.data() + cursor + 0);
        idx.verts[static_cast<size_t>(i) * 3u + 1u] = getF32(raw.data() + cursor + 4);
        idx.verts[static_cast<size_t>(i) * 3u + 2u] = getF32(raw.data() + cursor + 8);
        cursor += 12u;
    }
    idx.indices.assign(raw.begin() + static_cast<long>(cursor),
                       raw.begin() + static_cast<long>(cursor + idx.header.indexCount));
    cursor += idx.header.indexCount;
    if ((idx.header.fileFlags & msh::kFileFlagVertexAttributes) != 0u)
    {
        idx.normals.resize(static_cast<size_t>(idx.header.vertexCount) * 4u);
        for (uint32_t i = 0; i < idx.header.vertexCount; ++i)
        {
            for (uint32_t k = 0; k < 4u; ++k)
            {
                idx.normals[static_cast<size_t>(i) * 4u + k] = static_cast<int8_t>(raw[cursor + k]);
            }
            cursor += 4u;
        }
        idx.uvs.resize(static_cast<size_t>(idx.header.vertexCount) * 2u);
        for (uint32_t i = 0; i < idx.header.vertexCount; ++i)
        {
            idx.uvs[static_cast<size_t>(i) * 2u + 0u] =
                static_cast<uint16_t>(raw[cursor + 0u] | (raw[cursor + 1u] << 8));
            idx.uvs[static_cast<size_t>(i) * 2u + 1u] =
                static_cast<uint16_t>(raw[cursor + 2u] | (raw[cursor + 3u] << 8));
            cursor += 4u;
        }
    }
    return true;
}

struct TriKey
{
    PosKey p[3];

    bool operator<(const TriKey& o) const
    {
        for (int i = 0; i < 3; ++i)
        {
            if (p[i] < o.p[i]) { return true; }
            if (o.p[i] < p[i]) { return false; }
        }
        return false;
    }
};

TriKey makeTriKey(const Vec3& a, const Vec3& b, const Vec3& c)
{
    PosKey k[3] = {keyOf(a), keyOf(b), keyOf(c)};
    std::sort(k, k + 3);
    TriKey out;
    out.p[0] = k[0];
    out.p[1] = k[1];
    out.p[2] = k[2];
    return out;
}

Vec3 vertexAt(const std::vector<float>& verts, uint32_t i)
{
    const size_t o = static_cast<size_t>(i) * 3u;
    return Vec3{verts[o + 0u], verts[o + 1u], verts[o + 2u]};
}

bool fail(std::string& error, const std::string& message)
{
    error = message;
    return false;
}
struct VerifyParams
{
    uint32_t maxVertices = msh::kMaxClusterVertices;
    uint32_t maxTriangles = msh::kMaxClusterTriangles;
    uint32_t lodLevels = 3u;
    uint32_t groupSize = kGroupSize;
    uint32_t parentMaxVertices = msh::kMaxClusterVertices;
    uint32_t parentMaxTriangles = msh::kMaxClusterTriangles;
    bool lockBoundary = false;
};

// Reads back the file and asserts acceptance items 1-7. Every check prints its
// own line; any violation stores the first failure message and returns false.
bool verifyAll(const LoadedIdx& idx, const ObjMesh& mesh, const VerifyParams& vp,
               std::string& error)
{
    const IdxHeader& h = idx.header;
    const uint32_t clusterCount = h.clusterCount;

    // ---- item 7: header self-consistency --------------------------------
    if (h.magic != msh::kFileMagic)
    {
        return fail(error, "check 7: magic is not 0x4C43534D");
    }
    if (h.version != msh::kFileVersion)
    {
        return fail(error, "check 7: version is not 1");
    }
    if (clusterCount == 0u)
    {
        return fail(error, "check 7: clusterCount is zero");
    }
    if (h.vertexCount == 0u || h.indexCount == 0u)
    {
        return fail(error, "check 7: empty vertex or index array");
    }
    if (h.lodCount < 2u)
    {
        return fail(error, "check 5/7: lodCount < 2");
    }
    if (h.fileFlags != msh::kFileFlagVertexAttributes)
    {
        return fail(error, "check 7: fileFlags must be kFileFlagVertexAttributes for v2 output");
    }
    std::printf("[meshlet-split] check 7 header: ok (clusters=%u vertices=%u indices=%u lod=%u tris=%u bytes=%llu)\n",
                h.clusterCount, h.vertexCount, h.indexCount, h.lodCount, h.sourceTriangles,
                static_cast<unsigned long long>(idx.bytes));

    // ---- level bands (level-major, contiguous) ---------------------------
    std::vector<uint32_t> perLevel(h.lodCount, 0u);
    for (uint32_t i = 0; i < clusterCount; ++i)
    {
        const uint32_t level = msh::unpackLodLevel(idx.clusters[i].word1);
        if (level >= h.lodCount)
        {
            return fail(error, "check 5: cluster lodLevel exceeds lodCount");
        }
        ++perLevel[level];
    }
    std::vector<uint32_t> levelStart(h.lodCount + 1u, 0u);
    for (uint32_t l = 0; l < h.lodCount; ++l)
    {
        if (perLevel[l] == 0u)
        {
            return fail(error, "check 5: lod level has no clusters");
        }
        levelStart[l + 1u] = levelStart[l] + perLevel[l];
    }
    for (uint32_t i = 0; i < clusterCount; ++i)
    {
        const uint32_t level = msh::unpackLodLevel(idx.clusters[i].word1);
        if (i < levelStart[level] || i >= levelStart[level + 1u])
        {
            return fail(error, "check 5: clusters are not stored level-major");
        }
    }
    for (uint32_t l = 0; l + 1u < h.lodCount; ++l)
    {
        const uint32_t n = levelStart[l + 1u] - levelStart[l];
        const uint32_t expect = (n + vp.groupSize - 1u) / vp.groupSize;
        const uint32_t got = levelStart[l + 2u] - levelStart[l + 1u];
        if (got != expect)
        {
            return fail(error, "check 5: level size does not follow the groups-of-N convention");
        }
    }
    if (levelStart[h.lodCount] != clusterCount)
    {
        return fail(error, "check 5: level bands do not cover every cluster");
    }

    // ---- items 1, 3, 4: per-cluster structure ----------------------------
    uint32_t maxVertsSeen = 0;
    uint32_t maxTrisSeen = 0;
    uint64_t indexSum = 0;
    std::set<TriKey> level0Tris;
    uint32_t level0TriCount = 0;
    std::map<PosKey, std::vector<uint32_t>> posClusters;
    uint32_t runningVertOffset = 0u;
    uint32_t runningIndexOffset = 0u;

    for (uint32_t i = 0; i < clusterCount; ++i)
    {
        const msh::MeshletClusterPacked& c = idx.clusters[i];
        const uint32_t level = msh::unpackLodLevel(c.word1);
        const uint32_t vc = msh::unpackVertexCount(c.word0);
        const uint32_t tc = msh::unpackTriangleCount(c.word1);
        const uint32_t bits = msh::unpackIndexBits(c.word1);
        const uint32_t flags = msh::unpackClusterFlags(c.word1);

        const uint32_t vertCap = (level == 0u) ? vp.maxVertices : vp.parentMaxVertices;
        const uint32_t triCap = (level == 0u) ? vp.maxTriangles : vp.parentMaxTriangles;
        if (vc > vertCap || vc > msh::kMaxClusterVertices)
        {
            return fail(error, "check 1: cluster vertexCount exceeds the cap");
        }
        if (tc > triCap || tc > msh::kMaxClusterTriangles)
        {
            return fail(error, "check 1: cluster triangleCount exceeds the cap");
        }
        if (vc == 0u)
        {
            return fail(error, "check 1: cluster has no vertices");
        }
        maxVertsSeen = std::max(maxVertsSeen, vc);
        maxTrisSeen = std::max(maxTrisSeen, tc);

        if (c.vertexOffset > h.vertexCount || c.vertexOffset + vc > h.vertexCount)
        {
            return fail(error, "check 2: cluster vertex slice is outside the global vertex table");
        }
        if (c.indexOffset > h.indexCount || c.indexOffset + tc * 3u > h.indexCount)
        {
            return fail(error, "check 2: cluster index slice is outside the global index array");
        }
        indexSum += static_cast<uint64_t>(tc) * 3u;

        if (bits == 0u || bits > msh::kDefaultIndexBits || bits > msh::kIndexBitsMask)
        {
            return fail(error, "check 4: indexBits is out of the 1..8 range");
        }
        if (c.reserved[0] != 0u || c.reserved[1] != 0u || c.reserved[2] != 0u)
        {
            return fail(error, "check 7: reserved words must be zero");
        }
        if (!(c.lodError >= 0.0f) || !(c.boundsRadius >= 0.0f))
        {
            return fail(error, "check 7: negative lodError or boundsRadius");
        }

        uint32_t maxIndex = 0;
        for (uint32_t k = 0; k < tc; ++k)
        {
            const size_t base = static_cast<size_t>(c.indexOffset) + static_cast<size_t>(k) * 3u;
            const uint32_t ia = idx.indices[base + 0u];
            const uint32_t ib = idx.indices[base + 1u];
            const uint32_t ic = idx.indices[base + 2u];
            maxIndex = std::max(maxIndex, std::max(ia, std::max(ib, ic)));
            if (ia >= vc || ib >= vc || ic >= vc)
            {
                return fail(error, "check 2: local index exceeds cluster vertexCount");
            }
            if (ia == ib || ib == ic || ia == ic)
            {
                return fail(error, "check 3: triangle repeats a vertex index");
            }
            const Vec3 pa = vertexAt(idx.verts, c.vertexOffset + ia);
            const Vec3 pb = vertexAt(idx.verts, c.vertexOffset + ib);
            const Vec3 pc = vertexAt(idx.verts, c.vertexOffset + ic);
            if (!(triArea2(pa, pb, pc) > 0.0))
            {
                return fail(error, "check 3: degenerate (zero area) triangle");
            }
            if (level == 0u)
            {
                level0Tris.insert(makeTriKey(pa, pb, pc));
                ++level0TriCount;
            }
        }
        if (maxIndex >= (1u << bits))
        {
            return fail(error, "check 4: max local index does not fit indexBits");
        }

        // Bounds must describe exactly this cluster's vertex slice.
        std::vector<Vec3> slice;
        slice.reserve(vc);
        for (uint32_t k = 0; k < vc; ++k) { slice.push_back(vertexAt(idx.verts, c.vertexOffset + k)); }
        const Bounds b = computeBounds(slice);
        if (level == 0u)
        {
            // 叶子簇的球就是自己顶点算出来的，必须逐位相同。
            if (b.center[0] != c.boundsCenter[0] || b.center[1] != c.boundsCenter[1] ||
                b.center[2] != c.boundsCenter[2] || b.radius != c.boundsRadius)
            {
                return fail(error, "check 7: leaf cluster bounds do not match its vertex slice");
            }
        }
        else
        {
            // 父层是「子层顶点并集」的保守球（决策 120）：判据只看每个顶点是否落在球内。
            // 注意不能拿「切片自己的包围球」去比 (dist(center) + radius) —— 两个球都在
            // 并集球里并不代表切片球被并集球包住（切片可以横跨并集球两侧）。
            (void)b;
            const double limit = static_cast<double>(c.boundsRadius) +
                                 1e-4 * std::max(1.0, static_cast<double>(c.boundsRadius));
            for (const Vec3& p : slice)
            {
                const double dx = static_cast<double>(p.x) - c.boundsCenter[0];
                const double dy = static_cast<double>(p.y) - c.boundsCenter[1];
                const double dz = static_cast<double>(p.z) - c.boundsCenter[2];
                if (std::sqrt(dx * dx + dy * dy + dz * dz) > limit)
                {
                    return fail(error, "check 7: parent bounds do not contain its own vertex slice");
                }
            }
        }

        // Slice tables must be packed in file order (global table = concat).
        if (c.vertexOffset != runningVertOffset || c.indexOffset != runningIndexOffset)
        {
            return fail(error, "check 7: cluster slices are not packed consecutively");
        }

        // item 5 flags (checked per level bands below as well).
        if (level == 0u && (flags & msh::kClusterFlagLeaf) == 0u)
        {
            return fail(error, "check 5: level 0 cluster is missing kClusterFlagLeaf");
        }
        if (level > 0u && (flags & msh::kClusterFlagHasParent) == 0u)
        {
            return fail(error, "check 5: non-leaf cluster is missing kClusterFlagHasParent");
        }

        std::printf("[meshlet-split] cluster %u level=%u verts=%u tris=%u err=%.6f bits=%u flags=0x%04X\n",
                    i, level, vc, tc, static_cast<double>(c.lodError), bits, flags);

        std::set<PosKey> local;
        for (uint32_t k = 0; k < vc; ++k)
        {
            local.insert(keyOf(vertexAt(idx.verts, c.vertexOffset + k)));
        }
        for (const PosKey& k : local) { posClusters[k].push_back(i); }
        runningVertOffset += vc;
        runningIndexOffset += tc * 3u;
    }

    uint32_t vertexSum = 0;
    for (const msh::MeshletClusterPacked& c : idx.clusters)
    {
        vertexSum += msh::unpackVertexCount(c.word0);
    }
    if (vertexSum != h.vertexCount)
    {
        return fail(error, "check 7: vertexCount is not the sum of cluster vertex counts");
    }
    if (indexSum != h.indexCount)
    {
        return fail(error, "check 7: indexCount is not 3x the sum of cluster triangle counts");
    }
    if (h.sourceTriangles != static_cast<uint32_t>(mesh.triangles.size()))
    {
        return fail(error, "check 7: sourceTriangles does not match the welded input");
    }
    std::printf("[meshlet-split] check 1 caps: ok (max verts=%u, max tris=%u)\n", maxVertsSeen, maxTrisSeen);
    std::printf("[meshlet-split] check 4 index width: ok (indexBits <= 8, max index < 2^bits)\n");

    // ---- item 2: boundary sharing against the welded input --------------
    if (level0TriCount != static_cast<uint32_t>(mesh.triangles.size()))
    {
        return fail(error, "check 2: level 0 triangles do not partition the input");
    }
    std::set<TriKey> inputTris;
    for (const Tri& t : mesh.triangles)
    {
        inputTris.insert(makeTriKey(mesh.positions[t.a], mesh.positions[t.b], mesh.positions[t.c]));
    }
    if (inputTris.size() != level0Tris.size() || !std::equal(inputTris.begin(), inputTris.end(), level0Tris.begin(), [](const TriKey& x, const TriKey& y) { return !(x < y) && !(y < x); }))
    {
        return fail(error, "check 2: level 0 triangle positions differ from the welded input");
    }

    uint64_t sharedAny = 0;
    uint64_t sharedLevel0 = 0;
    uint64_t sharedCrossLevel = 0;
    for (const auto& entry : posClusters)
    {
        const std::vector<uint32_t>& owners = entry.second;
        if (owners.size() < 2u) { continue; }
        ++sharedAny;
        uint32_t level0Owners = 0;
        uint32_t otherOwners = 0;
        for (uint32_t cid : owners)
        {
            if (msh::unpackLodLevel(idx.clusters[cid].word1) == 0u) { ++level0Owners; }
            else { ++otherOwners; }
        }
        if (level0Owners >= 2u) { ++sharedLevel0; }
        if (level0Owners >= 1u && otherOwners >= 1u) { ++sharedCrossLevel; }
    }
    std::printf("[meshlet-split] boundary sharing: positions in >1 cluster = %llu (level0 = %llu, cross-level = %llu)\n",
                static_cast<unsigned long long>(sharedAny),
                static_cast<unsigned long long>(sharedLevel0),
                static_cast<unsigned long long>(sharedCrossLevel));
    if (sharedLevel0 == 0u && sharedAny == 0u)
    {
        return fail(error, "check 2: no boundary vertex is shared between clusters");
    }
    std::printf("[meshlet-split] check 2 sharing: ok (bit-identical positions, shared count > 0)\n");
    // ---- item 3 summary line --------------------------------------------
    std::printf("[meshlet-split] check 3 degeneracy: ok (all triangles have 3 distinct vertices, area > 0)\n");

    // ---- item 5: error monotonicity along levels ------------------------
    float previousMaxError = 0.0f;
    for (uint32_t level = 0; level < h.lodCount; ++level)
    {
        const uint32_t begin = levelStart[level];
        const uint32_t end = levelStart[level + 1u];
        float levelMin = 1e30f;
        float levelMax = -1e30f;
        for (uint32_t i = begin; i < end; ++i)
        {
            const float e = idx.clusters[i].lodError;
            levelMin = std::min(levelMin, e);
            levelMax = std::max(levelMax, e);
        }
        if (level > 0u && levelMin < previousMaxError - 1e-6f)
        {
            return fail(error, "check 5: lodError is not monotonic non-decreasing along levels");
        }
        previousMaxError = levelMax;
        std::printf("[meshlet-split] level %u: clusters=%u err[min=%.6f max=%.6f]\n", level, end - begin,
                    static_cast<double>(levelMin), static_cast<double>(levelMax));
    }

    // ---- item 5: parent triangle set = simplification of the children ---
    uint32_t lockFallbacksSeen = 0u;
    for (uint32_t level = 1; level < h.lodCount; ++level)
    {
        const uint32_t childBegin = levelStart[level - 1u];
        const uint32_t childEnd = levelStart[level];
        const uint32_t parentBegin = levelStart[level];
        const uint32_t parentEnd = levelStart[level + 1u];
        float prevMax = 0.0f;
        for (uint32_t c = childBegin; c < childEnd; ++c)
        {
            prevMax = std::max(prevMax, idx.clusters[c].lodError);
        }
        for (uint32_t p = 0; p < parentEnd - parentBegin; ++p)
        {
            const uint32_t groupBegin = childBegin + p * vp.groupSize;
            const uint32_t groupEnd = std::min(groupBegin + vp.groupSize, childEnd);

            std::vector<Vec3> pos;
            std::vector<Tri> tris;
            std::vector<float> verr;
            for (uint32_t g = groupBegin; g < groupEnd; ++g)
            {
                const msh::MeshletClusterPacked& child = idx.clusters[g];
                const uint32_t vc = msh::unpackVertexCount(child.word0);
                const uint32_t tc = msh::unpackTriangleCount(child.word1);
                const uint32_t base = static_cast<uint32_t>(pos.size());
                for (uint32_t k = 0; k < vc; ++k)
                {
                    pos.push_back(vertexAt(idx.verts, child.vertexOffset + k));
                    verr.push_back(child.lodError);
                }
                for (uint32_t k = 0; k < tc; ++k)
                {
                    const size_t o = static_cast<size_t>(child.indexOffset) + static_cast<size_t>(k) * 3u;
                    tris.push_back(Tri{static_cast<uint32_t>(idx.indices[o + 0u]) + base,
                                       static_cast<uint32_t>(idx.indices[o + 1u]) + base,
                                       static_cast<uint32_t>(idx.indices[o + 2u]) + base});
                }
            }

            // 校验只比位置与三角形，属性传中性值即可（法线 +Y、UV 0）。
            std::vector<Vec3> nrm(pos.size(), Vec3{0.0f, 1.0f, 0.0f});
            std::vector<Vec2> uv(pos.size(), Vec2{0.0f, 0.0f});
            const msh::MeshletClusterPacked& parent = idx.clusters[parentBegin + p];
            const uint32_t pvc = msh::unpackVertexCount(parent.word0);
            const uint32_t ptc = msh::unpackTriangleCount(parent.word1);
            SimResult sim;
            {
                sim = simplifyUnion(pos, tris, nrm, uv, verr, vp.parentMaxVertices,
                                    vp.parentMaxTriangles, vp.lockBoundary);
                if (vp.lockBoundary &&
                    (sim.pos.size() > vp.parentMaxVertices || sim.tris.size() > vp.parentMaxTriangles))
                {
                    ++lockFallbacksSeen;
                    sim = simplifyUnion(pos, tris, nrm, uv, verr, vp.parentMaxVertices,
                                        vp.parentMaxTriangles, false);
                }
            }
            if (pvc != static_cast<uint32_t>(sim.pos.size()) ||
                ptc != static_cast<uint32_t>(sim.tris.size()))
            {
                return fail(error, "check 5: parent cluster size is not the simplified union size");
            }

            std::vector<PosKey> wantPos;
            wantPos.reserve(sim.pos.size());
            for (const Vec3& v : sim.pos) { wantPos.push_back(keyOf(v)); }
            std::vector<PosKey> gotPos;
            gotPos.reserve(pvc);
            for (uint32_t k = 0; k < pvc; ++k)
            {
                gotPos.push_back(keyOf(vertexAt(idx.verts, parent.vertexOffset + k)));
            }
            if (wantPos != gotPos)
            {
                return fail(error, "check 5: parent vertex table is not the simplified union table");
            }

            std::multiset<TriKey> wantTris;
            for (const Tri& t : sim.tris)
            {
                wantTris.insert(makeTriKey(sim.pos[t.a], sim.pos[t.b], sim.pos[t.c]));
            }
            std::multiset<TriKey> gotTris;
            for (uint32_t k = 0; k < ptc; ++k)
            {
                const size_t o = static_cast<size_t>(parent.indexOffset) + static_cast<size_t>(k) * 3u;
                gotTris.insert(makeTriKey(vertexAt(idx.verts, parent.vertexOffset + idx.indices[o + 0u]),
                                          vertexAt(idx.verts, parent.vertexOffset + idx.indices[o + 1u]),
                                          vertexAt(idx.verts, parent.vertexOffset + idx.indices[o + 2u])));
            }
            if (wantTris.size() != gotTris.size() || !std::equal(wantTris.begin(), wantTris.end(), gotTris.begin(), [](const TriKey& x, const TriKey& y) { return !(x < y) && !(y < x); }))
            {
                return fail(error, "check 5: parent triangle set is not the simplification of its children");
            }

            const float expectErr = std::max(sim.error, prevMax);
            const float tolerance = 1e-6f * std::max(1.0f, expectErr);
            if (std::fabs(parent.lodError - expectErr) > tolerance)
            {
                return fail(error, "check 5: parent lodError is not max(child errors, collapse error)");
            }
        }
    }
    std::printf("[meshlet-split] check 5 hierarchy: ok (levels=%u, parents = groups-of-%u simplification, "
                "lockFallbacks=%u, lodError monotonic)\n",
                h.lodCount, vp.groupSize, lockFallbacksSeen);

    // ---- item 6: determinism -------------------------------------------
    {
        std::vector<uint8_t> firstPass;
        for (int pass = 0; pass < 2; ++pass)
        {
            BuildResult rebuilt;
            if (!buildAll(mesh, vp.maxVertices, vp.maxTriangles, vp.lodLevels, vp.groupSize,
                          vp.parentMaxVertices, vp.parentMaxTriangles, vp.lockBoundary, rebuilt, error))
            {
                return false;
            }
            std::vector<uint8_t> bytes;
            if (!serialize(rebuilt, bytes, error)) { return false; }
            if (pass == 0) { firstPass.swap(bytes); }
            else if (firstPass != bytes)
            {
                return fail(error, "check 6: two runs on the same input differ");
            }
        }
        if (firstPass != idx.raw)
        {
            return fail(error, "check 6: rebuilt bytes differ from the file on disk");
        }
    }
    std::printf("[meshlet-split] check 6 determinism: ok (two rebuilds byte-identical to the file)\n");

    std::printf("[meshlet-split] PASS\n");
    return true;
}

struct Options
{
    std::string input;
    std::string output;
    VerifyParams vp;
    bool verify = false;
};

int printUsage()
{
    std::printf(
        "usage: meshlet_split --input <obj> --output <idx> [--max-vertices 64] "
        "[--max-triangles 124] [--lod-levels 3] [--group-size 4] "
        "[--parent-max-vertices 128] [--parent-max-triangles 255] [--lock-boundary] [--verify]\n");
    return 2;
}

int failOut(const std::string& message)
{
    std::printf("[meshlet-split] FAIL: %s\n", message.c_str());
    return 1;
}
bool parseU32(const std::string& text, uint32_t& out)
{
    if (text.empty()) { return false; }
    char* end = nullptr;
    const unsigned long value = std::strtoul(text.c_str(), &end, 10);
    if (end != text.c_str() + text.size()) { return false; }
    if (value > 0xFFFFFFFFul) { return false; }
    out = static_cast<uint32_t>(value);
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    Options opts;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        auto takeValue = [&](const char* name) -> std::string {
            if (i + 1 >= argc)
            {
                std::printf("[meshlet-split] FAIL: %s requires a value\n", name);
                std::exit(2);
            }
            return std::string(argv[++i]);
        };
        if (arg == "--input")
        {
            opts.input = takeValue("--input");
        }
        else if (arg == "--output")
        {
            opts.output = takeValue("--output");
        }
        else if (arg == "--max-vertices")
        {
            if (!parseU32(takeValue("--max-vertices"), opts.vp.maxVertices)) { return failOut("bad --max-vertices"); }
        }
        else if (arg == "--max-triangles")
        {
            if (!parseU32(takeValue("--max-triangles"), opts.vp.maxTriangles)) { return failOut("bad --max-triangles"); }
        }
        else if (arg == "--lod-levels")
        {
            if (!parseU32(takeValue("--lod-levels"), opts.vp.lodLevels)) { return failOut("bad --lod-levels"); }
        }
        else if (arg == "--group-size")
        {
            if (!parseU32(takeValue("--group-size"), opts.vp.groupSize)) { return failOut("bad --group-size"); }
        }
        else if (arg == "--parent-max-vertices")
        {
            if (!parseU32(takeValue("--parent-max-vertices"), opts.vp.parentMaxVertices))
            {
                return failOut("bad --parent-max-vertices");
            }
        }
        else if (arg == "--parent-max-triangles")
        {
            if (!parseU32(takeValue("--parent-max-triangles"), opts.vp.parentMaxTriangles))
            {
                return failOut("bad --parent-max-triangles");
            }
        }
        else if (arg == "--lock-boundary")
        {
            opts.vp.lockBoundary = true;
        }
        else if (arg == "--verify")
        {
            opts.verify = true;
        }
        else if (arg == "--help" || arg == "-h")
        {
            return printUsage();
        }
        else
        {
            std::printf("[meshlet-split] FAIL: unknown option %s\n", arg.c_str());
            return printUsage();
        }
    }

    if (opts.input.empty() || opts.output.empty())
    {
        std::printf("[meshlet-split] FAIL: --input and --output are required\n");
        return printUsage();
    }
    if (opts.vp.maxVertices < 3u || opts.vp.maxVertices > msh::kMaxClusterVertices)
    {
        return failOut("--max-vertices must be within 3..kMaxClusterVertices (format cap)");
    }
    if (opts.vp.maxTriangles < 1u || opts.vp.maxTriangles > msh::kMaxClusterTriangles)
    {
        return failOut("--max-triangles must be within 1..kMaxClusterTriangles (format cap)");
    }
    if (opts.vp.lodLevels < 2u || opts.vp.lodLevels > msh::kLodLevelMask)
    {
        return failOut("--lod-levels must be within 2..15 (4-bit lodLevel field)");
    }
    if (opts.vp.groupSize < 2u || opts.vp.groupSize > 16u)
    {
        return failOut("--group-size must be within 2..16");
    }
    if (opts.vp.parentMaxVertices < opts.vp.maxVertices || opts.vp.parentMaxVertices > msh::kMaxClusterVertices)
    {
        return failOut("--parent-max-vertices must be within --max-vertices..kMaxClusterVertices");
    }
    if (opts.vp.parentMaxTriangles < opts.vp.maxTriangles || opts.vp.parentMaxTriangles > msh::kMaxClusterTriangles)
    {
        return failOut("--parent-max-triangles must be within --max-triangles..kMaxClusterTriangles");
    }

    ObjMesh mesh;
    std::string error;
    if (!loadObj(opts.input, mesh, error)) { return failOut(error); }
    std::printf("[meshlet-split] mesh: welded vertices=%zu triangles=%zu (fan=%u dropped=%u)\n",
                mesh.positions.size(), mesh.triangles.size(), mesh.rawTriangles, mesh.droppedTriangles);

    BuildResult build;
    if (!buildAll(mesh, opts.vp.maxVertices, opts.vp.maxTriangles, opts.vp.lodLevels, opts.vp.groupSize,
                  opts.vp.parentMaxVertices, opts.vp.parentMaxTriangles, opts.vp.lockBoundary, build, error))
    {
        return failOut(error);
    }
    std::vector<uint8_t> bytes;
    if (!serialize(build, bytes, error)) { return failOut(error); }
    if (!writeFile(opts.output, bytes, error)) { return failOut(error); }
    std::printf("[meshlet-split] wrote %zu bytes: clusters=%zu lodLevels=%zu groupSize=%u "
                "parentCaps=%u/%u lockBoundary=%d lockFallbacks=%u -> %s\n",
                bytes.size(), build.clusters.size(), build.levelStart.size() - 1u, opts.vp.groupSize,
                opts.vp.parentMaxVertices, opts.vp.parentMaxTriangles, opts.vp.lockBoundary ? 1 : 0,
                build.lockFallbacks, opts.output.c_str());

    if (!opts.verify)
    {
        std::printf("[meshlet-split] OK (pass --verify to self-check the file)\n");
        return 0;
    }

    LoadedIdx idx;
    if (!loadIdx(opts.output, idx, error)) { return failOut(error); }
    if (!verifyAll(idx, mesh, opts.vp, error)) { return failOut(error); }
    return 0;
}
