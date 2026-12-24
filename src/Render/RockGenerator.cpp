#include "Render/RockGenerator.h"

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace rock
{
namespace
{

uint32_t hashU(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

uint32_t hash4(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    uint32_t h = 0x9e3779b9u;
    h = hashU(h ^ a);
    h = hashU(h ^ (b + 0x85ebca6bu));
    h = hashU(h ^ (c + 0xc2b2ae35u));
    h = hashU(h ^ (d + 0x27d4eb2fu));
    return h;
}

float hash01(uint32_t h)
{
    return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
}

float lattice(uint32_t x, uint32_t y, uint32_t z, uint32_t seed)
{
    return hash01(hash4(x, y, z, seed)) * 2.0f - 1.0f;
}

// 3D 值噪声：格点哈希 + smoothstep 三线性插值，范围约 [-1, 1]。
float valueNoise3(const glm::vec3& p, uint32_t seed)
{
    const glm::vec3 floored = glm::floor(p);
    const glm::vec3 f = p - floored;
    const glm::vec3 u = f * f * (3.0f - 2.0f * f);
    const int32_t ix = static_cast<int32_t>(floored.x);
    const int32_t iy = static_cast<int32_t>(floored.y);
    const int32_t iz = static_cast<int32_t>(floored.z);
    auto at = [&](int32_t dx, int32_t dy, int32_t dz)
    {
        return lattice(static_cast<uint32_t>(ix + dx), static_cast<uint32_t>(iy + dy),
                       static_cast<uint32_t>(iz + dz), seed);
    };
    const float x00 = glm::mix(at(0, 0, 0), at(1, 0, 0), u.x);
    const float x10 = glm::mix(at(0, 1, 0), at(1, 1, 0), u.x);
    const float x01 = glm::mix(at(0, 0, 1), at(1, 0, 1), u.x);
    const float x11 = glm::mix(at(0, 1, 1), at(1, 1, 1), u.x);
    return glm::mix(glm::mix(x00, x10, u.y), glm::mix(x01, x11, u.y), u.z);
}

float fbm3(const glm::vec3& p, uint32_t seed)
{
    float sum = 0.0f;
    float amplitude = 1.0f;
    float frequency = 1.0f;
    float norm = 0.0f;
    for (int octave = 0; octave < 3; ++octave)
    {
        sum += valueNoise3(p * frequency, seed + static_cast<uint32_t>(octave) * 131u) * amplitude;
        norm += amplitude;
        amplitude *= 0.5f;
        frequency *= 2.07f;
    }
    return sum / norm;
}

// 正二十面体（12 顶点 / 20 面）。
void buildIcosahedron(std::vector<glm::vec3>& vertices, std::vector<uint32_t>& faces)
{
    const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
    vertices = {
        glm::normalize(glm::vec3(-1.0f,  t, 0.0f)), glm::normalize(glm::vec3( 1.0f,  t, 0.0f)),
        glm::normalize(glm::vec3(-1.0f, -t, 0.0f)), glm::normalize(glm::vec3( 1.0f, -t, 0.0f)),
        glm::normalize(glm::vec3( 0.0f, -1.0f,  t)), glm::normalize(glm::vec3( 0.0f,  1.0f,  t)),
        glm::normalize(glm::vec3( 0.0f, -1.0f, -t)), glm::normalize(glm::vec3( 0.0f,  1.0f, -t)),
        glm::normalize(glm::vec3( t, 0.0f, -1.0f)), glm::normalize(glm::vec3( t, 0.0f,  1.0f)),
        glm::normalize(glm::vec3(-t, 0.0f, -1.0f)), glm::normalize(glm::vec3(-t, 0.0f,  1.0f)),
    };
    faces = {
        0, 11, 5,   0, 5, 1,    0, 1, 7,    0, 7, 10,   0, 10, 11,
        1, 5, 9,    5, 11, 4,   11, 10, 2,  10, 7, 6,   7, 1, 8,
        3, 9, 4,    3, 4, 2,    3, 2, 6,    3, 6, 8,    3, 8, 9,
        4, 9, 5,    2, 4, 11,   6, 2, 10,   8, 6, 7,    9, 8, 1,
    };
}

// 一次细分：每个三角形拆成 4 个，边中点按顶点对缓存共享。
void subdivideOnce(std::vector<glm::vec3>& vertices, std::vector<uint32_t>& faces)
{
    std::unordered_map<uint64_t, uint32_t> cache;
    auto midpoint = [&](uint32_t a, uint32_t b) -> uint32_t
    {
        const uint64_t key = (static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
        const auto found = cache.find(key);
        if (found != cache.end())
            return found->second;
        const uint32_t index = static_cast<uint32_t>(vertices.size());
        vertices.push_back(glm::normalize(vertices[a] + vertices[b]));
        cache.emplace(key, index);
        return index;
    };
    std::vector<uint32_t> next;
    next.reserve(faces.size() * 4);
    for (size_t i = 0; i + 2 < faces.size(); i += 3)
    {
        const uint32_t a = faces[i];
        const uint32_t b = faces[i + 1];
        const uint32_t c = faces[i + 2];
        const uint32_t ab = midpoint(a, b);
        const uint32_t bc = midpoint(b, c);
        const uint32_t ca = midpoint(c, a);
        next.insert(next.end(), { a, ab, ca, b, bc, ab, c, ca, bc, ab, bc, ca });
    }
    faces.swap(next);
}

struct ShapeSpec
{
    glm::vec3 stretch{ 1.0f };
    float amplitude = 0.2f;
    float frequency = 1.4f;
    uint32_t seedOffset = 0u;
    bool flattenTop = false;    // 板岩：压平顶部
    bool ridges = false;        // 尖石：竖向脊
    bool layered = false;       // 层叠石：横向层理
    float facet = 0.0f;         // 0..1：把噪声量化成台阶 → 棱角切面
    float lobe = 0.0f;          // 0..0.5：朝固定方向鼓出的第二峰（双峰石 / 苔石）
    glm::vec3 tint{ 1.0f };     // 该变体的基础色调（乘到实例反照率）
    float scaleMul = 1.0f;      // 该类岩石的半径倍率
};

ShapeSpec specForVariant(uint32_t variant)
{
    switch (variant % kRockVariantCount)
    {
    case 0:  return { glm::vec3(1.00f, 0.82f, 0.95f), 0.20f, 1.35f, 11u,  false, false, false, 0.00f, 0.00f, glm::vec3(1.00f, 1.00f, 1.00f), 1.00f }; // 圆巨石（灰）
    case 1:  return { glm::vec3(0.95f, 0.74f, 0.90f), 0.24f, 1.50f, 37u,  false, false, false, 0.00f, 0.00f, glm::vec3(1.00f, 0.94f, 0.86f), 1.00f }; // 圆巨石（褐）
    case 2:  return { glm::vec3(1.32f, 0.42f, 1.02f), 0.15f, 1.18f, 53u,  true,  false, false, 0.00f, 0.00f, glm::vec3(0.96f, 0.90f, 0.84f), 1.05f }; // 板岩（褐）
    case 3:  return { glm::vec3(0.80f, 1.36f, 0.80f), 0.26f, 1.60f, 71u,  false, true,  false, 0.00f, 0.00f, glm::vec3(1.00f, 1.00f, 1.02f), 0.78f }; // 尖石（灰）
    case 4:  return { glm::vec3(1.10f, 0.86f, 1.05f), 0.16f, 1.30f, 97u,  false, false, true,  0.00f, 0.00f, glm::vec3(1.04f, 0.92f, 0.80f), 0.95f }; // 层叠石（褐）
    case 5:  return { glm::vec3(1.00f, 0.78f, 1.00f), 0.24f, 1.10f, 113u, false, false, false, 0.85f, 0.00f, glm::vec3(0.90f, 0.93f, 0.98f), 0.90f }; // 棱角碎石（灰）
    case 6:  return { glm::vec3(1.12f, 0.70f, 0.92f), 0.18f, 1.25f, 131u, false, false, false, 0.00f, 0.42f, glm::vec3(0.96f, 0.99f, 1.00f), 1.05f }; // 双峰石（灰）
    case 7:  return { glm::vec3(0.62f, 1.62f, 0.66f), 0.17f, 1.45f, 149u, false, false, false, 0.45f, 0.00f, glm::vec3(0.88f, 0.91f, 0.95f), 0.80f }; // 立石（灰）
    case 8:  return { glm::vec3(1.25f, 0.40f, 1.18f), 0.18f, 1.40f, 167u, false, false, false, 0.00f, 0.00f, glm::vec3(0.99f, 0.97f, 0.90f), 1.00f }; // 扁圆卵石（灰）
    case 9:  return { glm::vec3(1.08f, 0.72f, 0.92f), 0.20f, 1.20f, 181u, false, false, false, 0.70f, 0.00f, glm::vec3(1.08f, 0.80f, 0.66f), 0.92f }; // 红砂岩块（褐）
    case 10: return { glm::vec3(1.00f, 0.64f, 0.94f), 0.26f, 1.42f, 199u, false, false, false, 0.00f, 0.18f, glm::vec3(0.80f, 0.94f, 0.70f), 0.95f }; // 苔石（褐）
    default: return { glm::vec3(0.95f, 0.66f, 0.86f), 0.28f, 1.55f, 223u, false, true,  false, 0.80f, 0.00f, glm::vec3(0.84f, 0.86f, 0.90f), 0.88f }; // 碎岩块（灰）
    }
}

void appendVariant(Meshes& out, uint32_t variant, uint32_t lod)
{
    std::vector<glm::vec3> directions;
    std::vector<uint32_t> faces;
    buildIcosahedron(directions, faces);
    if (lod == 0)
        subdivideOnce(directions, faces);

    const ShapeSpec spec = specForVariant(variant);
    const uint32_t seed = 0x51ed270bu + spec.seedOffset * 977u + variant * 31u;
    std::vector<glm::vec3> positions(directions.size());
    for (size_t i = 0; i < directions.size(); ++i)
    {
        const glm::vec3 d = directions[i];
        const float n = fbm3(d * spec.frequency + glm::vec3(3.1f, 7.7f, 1.3f), seed);
        float radius = 1.0f + spec.amplitude * n;
        if (spec.facet > 0.0f)
        {
            // 噪声量化成台阶：顶点落进几个平面，形成被敲碎的棱角切面。
            const float stepped = std::round(n * 2.4f) / 2.4f;
            radius = 1.0f + spec.amplitude * glm::mix(n, stepped, spec.facet);
        }
        if (spec.ridges)
        {
            const float angle = std::atan2(d.z, d.x);
            radius *= 1.0f + 0.11f * (std::abs(std::sin(angle * 3.0f + n * 1.7f)) - 0.5f);
        }
        if (spec.layered)
            radius *= 1.0f + 0.085f * std::sin(d.y * 7.5f + n * 1.4f);
        if (spec.lobe > 0.0f)
        {
            const glm::vec3 lobeDir = glm::normalize(glm::vec3(0.55f, 0.35f, 0.75f));
            const float k = std::max(glm::dot(d, lobeDir), 0.0f);
            radius *= 1.0f + spec.lobe * (k * k - 0.22f);
        }
        glm::vec3 p = d * radius * spec.stretch;
        if (spec.flattenTop && p.y > 0.34f)
            p.y = 0.34f + (p.y - 0.34f) * 0.22f;
        positions[i] = p;
    }

    // 底部压平到 -0.42：实例放在地面高度时约 42% 半径埋进土里，避免斜坡上悬空。
    float minY = positions[0].y;
    for (const glm::vec3& p : positions)
        minY = std::min(minY, p.y);
    const float shift = minY + 0.42f;
    for (glm::vec3& p : positions)
        p.y -= shift;

    // LOD0 的包围盒：碰撞（SceneRocks.cpp）与拾取直接用网格真实边界，避免与形状漂移。
    if (lod == 0)
    {
        Bounds bounds;
        bounds.min = positions[0];
        bounds.max = positions[0];
        for (const glm::vec3& p : positions)
        {
            bounds.min = glm::min(bounds.min, p);
            bounds.max = glm::max(bounds.max, p);
        }
        out.bounds[variant] = bounds;
    }

    // 面积加权平滑法线。
    std::vector<glm::vec3> normals(positions.size(), glm::vec3(0.0f));
    for (size_t i = 0; i + 2 < faces.size(); i += 3)
    {
        const glm::vec3& a = positions[faces[i]];
        const glm::vec3& b = positions[faces[i + 1]];
        const glm::vec3& c = positions[faces[i + 2]];
        const glm::vec3 faceNormal = glm::cross(b - a, c - a);
        normals[faces[i]] += faceNormal;
        normals[faces[i + 1]] += faceNormal;
        normals[faces[i + 2]] += faceNormal;
    }

    // 顶点色烘焙竖向环境遮蔽：越靠底部越暗，着色器直接乘到反照率上。
    float maxY = positions[0].y;
    for (const glm::vec3& p : positions)
        maxY = std::max(maxY, p.y);
    const float span = std::max(maxY - minY, 1e-3f);

    const uint32_t baseVertex = static_cast<uint32_t>(out.vertices.size());
    const uint32_t firstIndex = static_cast<uint32_t>(out.indices.size());
    for (size_t i = 0; i < positions.size(); ++i)
    {
        const float height01 = (positions[i].y - (minY - shift)) / span;
        const float ao = 0.58f + 0.42f * glm::smoothstep(0.15f, 0.72f, height01);
        Vertex vertex{};
        vertex.position = positions[i];
        vertex.color = glm::vec3(ao);
        vertex.normal = glm::length(normals[i]) > 1e-6f ? glm::normalize(normals[i]) : directions[i];
        vertex.uv = glm::vec2(0.0f);
        out.vertices.push_back(vertex);
    }
    for (uint32_t index : faces)
        out.indices.push_back(baseVertex + index);

    out.lods[variant][lod].firstIndex = firstIndex;
    out.lods[variant][lod].indexCount = static_cast<uint32_t>(faces.size());
}

} // namespace

bool buildMeshes(Meshes& out, std::string* error)
{
    out = Meshes{};
    out.vertices.reserve(kRockVariantCount * (kRockLod0Vertices + 12));
    out.indices.reserve(kRockVariantCount * (kRockLod0Indices + 60));
    for (uint32_t variant = 0; variant < kRockVariantCount; ++variant)
    {
        appendVariant(out, variant, 0);
        appendVariant(out, variant, 1);
    }
    if (out.vertices.empty() || out.indices.empty())
    {
        if (error != nullptr)
            *error = "rock mesh generation produced no geometry";
        return false;
    }
    return true;
}

const Bounds& variantBounds(uint32_t variant)
{
    static const Meshes meshes = []
    {
        Meshes result;
        std::string error;
        buildMeshes(result, &error);
        return result;
    }();
    return meshes.bounds[variant % kRockVariantCount];
}

void generateCell(int32_t cx, int32_t cz, const Params& params,
                  const std::function<bool(float, float, float&)>& ground,
                  std::vector<Instance>& out)
{
    out.clear();
    if (params.density <= 0.0f || !ground)
        return;

    const float expected = params.density * (kCellSize * kCellSize / 1000.0f);
    if (expected <= 0.0f)
        return;
    const uint32_t candidates = std::max(1u, static_cast<uint32_t>(std::ceil(expected + 0.5f)));
    const float chance = std::min(1.0f, expected / static_cast<float>(candidates));
    const uint32_t ucx = static_cast<uint32_t>(cx);
    const uint32_t ucz = static_cast<uint32_t>(cz);
    const uint32_t useed = static_cast<uint32_t>(params.seed);

    for (uint32_t i = 0; i < candidates; ++i)
    {
        const uint32_t h = hash4(ucx, ucz, i, useed);
        if (hash01(h) > chance)
            continue;
        const float px = static_cast<float>(cx) * kCellSize + hash01(hash4(ucx, ucz, i, useed ^ 0x68bc21ebu)) * kCellSize;
        const float pz = static_cast<float>(cz) * kCellSize + hash01(hash4(ucx, ucz, i, useed ^ 0x02e5be93u)) * kCellSize;

        float gy = 0.0f;
        if (!ground(px, pz, gy))
            continue;
        // 水线附近和水下不放：岸边石头由地形材质自己表现。
        if (gy < params.waterLevel + 0.2f)
            continue;

        float hx1 = 0.0f, hx0 = 0.0f, hz1 = 0.0f, hz0 = 0.0f;
        const float probe = 1.5f;
        if (!ground(px + probe, pz, hx1) || !ground(px - probe, pz, hx0) ||
            !ground(px, pz + probe, hz1) || !ground(px, pz - probe, hz0))
            continue;
        const float dHdx = (hx1 - hx0) / (2.0f * probe);
        const float dHdz = (hz1 - hz0) / (2.0f * probe);
        const glm::vec3 normal = glm::normalize(glm::vec3(-dHdx, 1.0f, -dHdz));
        const float slope = 1.0f - normal.y;      // 0 = 平地，1 = 垂直
        if (slope > 0.80f)
            continue;                              // 悬崖面不挂石头

        const float r1 = hash01(hash4(ucx, ucz, i, useed ^ 0x1b873593u));
        const float r2 = hash01(hash4(ucx, ucz, i, useed ^ 0xcc9e2d51u));
        // 12 类岩石的出现权重：平缓地面以圆石 / 卵石 / 苔石 / 棱角碎石为主，
        // 陡坡更多尖石 / 立石 / 板岩 / 棱角碎石。
        static const float kFlatWeights[kRockVariantCount] = {
            0.16f, 0.11f, 0.09f, 0.05f, 0.07f, 0.09f, 0.08f, 0.03f, 0.10f, 0.07f, 0.07f, 0.08f };
        static const float kSteepWeights[kRockVariantCount] = {
            0.05f, 0.05f, 0.13f, 0.15f, 0.10f, 0.15f, 0.04f, 0.11f, 0.02f, 0.08f, 0.03f, 0.09f };
        const float* weights = slope > 0.28f ? kSteepWeights : kFlatWeights;
        uint32_t variant = kRockVariantCount - 1u;
        float weightAcc = 0.0f;
        for (uint32_t v = 0; v < kRockVariantCount; ++v)
        {
            weightAcc += weights[v];
            if (r1 <= weightAcc)
            {
                variant = v;
                break;
            }
        }
        const ShapeSpec spec = specForVariant(variant);

        // 半径按 r^2.0 偏小：绝大多数是小石块，偶尔出现 2~3 m 级大石。
        const float scale01 = std::pow(hash01(hash4(ucx, ucz, i, useed ^ 0x7f4a7c15u)), 2.0f);
        float scale = glm::mix(params.minScale, params.maxScale, scale01) * spec.scaleMul;

        const glm::vec3 stretch(
            0.86f + 0.28f * hash01(hash4(ucx, ucz, i, useed ^ 0x94d049bbu)),
            0.82f + 0.36f * hash01(hash4(ucx, ucz, i, useed ^ 0x2545f491u)),
            0.86f + 0.28f * hash01(hash4(ucx, ucz, i, useed ^ 0x369dea0fu)));
        const float yaw = hash01(hash4(ucx, ucz, i, useed ^ 0xd1b54a35u)) * glm::two_pi<float>();

        // 变体基础色调 × 明暗 × 轻微冷暖：同一套贴图也有个体差异。
        const float brightness = 0.74f + 0.32f * r2;
        const float warm = hash01(hash4(ucx, ucz, i, useed ^ 0x045d9f3bu)) - 0.5f;
        Instance instance;
        instance.positionScale = glm::vec4(px, gy, pz, scale);
        instance.rotationTint = glm::vec4(yaw, stretch.x, stretch.y, stretch.z);
        // a 通道存变体编号：RockPass 打包时按变体/贴图套分桶，着色器不读这个分量。
        instance.color = glm::vec4(spec.tint.r * brightness * (1.0f + 0.10f * warm),
                                   spec.tint.g * brightness,
                                   spec.tint.b * brightness * (1.0f - 0.10f * warm),
                                   static_cast<float>(variant));
        out.push_back(instance);
    }
}

} // namespace rock
