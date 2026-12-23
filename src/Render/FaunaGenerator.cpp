#include "Render/FaunaGenerator.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace fauna
{
namespace
{

constexpr float kPi = 3.14159265358979323846f;

struct Builder
{
    Meshes& mesh;

    uint32_t add(const glm::vec3& p, const glm::vec3& n, const glm::vec3& c)
    {
        Vertex v{};
        v.position = p;
        v.color = c;
        v.normal = n;
        v.uv = glm::vec2(p.z + 0.5f, 0.0f);
        mesh.vertices.push_back(v);
        return static_cast<uint32_t>(mesh.vertices.size() - 1);
    }

    void tri(uint32_t a, uint32_t b, uint32_t c)
    {
        mesh.indices.push_back(a);
        mesh.indices.push_back(b);
        mesh.indices.push_back(c);
    }
};

struct AxisFrame
{
    glm::vec3 u{ 1.0f, 0.0f, 0.0f };
    glm::vec3 w{ 0.0f, 1.0f, 0.0f };
};

AxisFrame frameFor(const glm::vec3& axis)
{
    const glm::vec3 ref = std::abs(axis.y) > 0.92f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
    AxisFrame f;
    f.u = glm::normalize(glm::cross(ref, axis));
    f.w = glm::cross(axis, f.u);
    return f;
}

// 椭圆截面圆台：p0→p1，两端半径 (rx, ry) 分别是 u / w 方向。颜色沿轴 c0→c1 渐变，
// 并按截面法线的"朝上程度"做背深腹浅的立体感（朝上压暗、朝下提亮）。
void tube(Builder& b, const glm::vec3& p0, const glm::vec3& p1, float rx0, float ry0, float rx1, float ry1,
          uint32_t sides, const glm::vec3& c0, const glm::vec3& c1, bool cap0, bool cap1)
{
    const glm::vec3 delta = p1 - p0;
    const float len = glm::length(delta);
    if (len < 1e-6f || sides < 3)
        return;
    const glm::vec3 axis = delta / len;
    const AxisFrame f = frameFor(axis);

    const uint32_t ring0 = static_cast<uint32_t>(b.mesh.vertices.size());
    for (uint32_t i = 0; i < sides; ++i)
    {
        const float a = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(sides);
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        const glm::vec3 d = f.u * ca + f.w * sa;
        const float shade = glm::mix(1.08f, 0.70f, glm::clamp(d.y * 0.5f + 0.5f, 0.0f, 1.0f));
        b.add(p0 + f.u * (ca * rx0) + f.w * (sa * ry0), d, c0 * shade);
    }
    const uint32_t ring1 = static_cast<uint32_t>(b.mesh.vertices.size());
    for (uint32_t i = 0; i < sides; ++i)
    {
        const float a = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(sides);
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        const glm::vec3 d = f.u * ca + f.w * sa;
        const float shade = glm::mix(1.08f, 0.70f, glm::clamp(d.y * 0.5f + 0.5f, 0.0f, 1.0f));
        b.add(p1 + f.u * (ca * rx1) + f.w * (sa * ry1), d, c1 * shade);
    }
    for (uint32_t i = 0; i < sides; ++i)
    {
        const uint32_t j = (i + 1) % sides;
        b.tri(ring0 + i, ring0 + j, ring1 + j);
        b.tri(ring0 + i, ring1 + j, ring1 + i);
    }
    if (cap0)
    {
        const uint32_t center = b.add(p0, -axis, c0 * 0.82f);
        for (uint32_t i = 0; i < sides; ++i)
        {
            const uint32_t j = (i + 1) % sides;
            b.tri(center, ring0 + j, ring0 + i);
        }
    }
    if (cap1)
    {
        const uint32_t center = b.add(p1, axis, c1 * 0.82f);
        for (uint32_t i = 0; i < sides; ++i)
        {
            const uint32_t j = (i + 1) % sides;
            b.tri(center, ring1 + i, ring1 + j);
        }
    }
}

void triSolid(Builder& b, const glm::vec3& a, const glm::vec3& c, const glm::vec3& d, const glm::vec3& color)
{
    glm::vec3 n = glm::cross(c - a, d - a);
    const float len = glm::length(n);
    n = len > 1e-8f ? n / len : glm::vec3(0.0f, 1.0f, 0.0f);
    const uint32_t i0 = b.add(a, n, color);
    const uint32_t i1 = b.add(c, n, color);
    const uint32_t i2 = b.add(d, n, color);
    b.tri(i0, i1, i2);
}

void buildFish(Builder& b)
{
    const glm::vec3 body(0.62f, 0.68f, 0.70f);
    const glm::vec3 belly(0.95f, 0.96f, 0.93f);
    const glm::vec3 fin(0.48f, 0.53f, 0.56f);

    struct Node
    {
        float z;
        float rx;
        float ry;
        float y;
    };
    const Node nodes[] = {
        { -0.36f, 0.020f, 0.045f, 0.000f },
        { -0.22f, 0.050f, 0.090f, 0.000f },
        { -0.04f, 0.075f, 0.140f, 0.004f },
        { 0.14f, 0.070f, 0.135f, 0.004f },
        { 0.30f, 0.045f, 0.090f, 0.000f },
        { 0.46f, 0.012f, 0.022f, -0.004f },
    };
    const size_t count = sizeof(nodes) / sizeof(nodes[0]);
    for (size_t i = 0; i + 1 < count; ++i)
    {
        const glm::vec3 c0 = glm::mix(body, belly, static_cast<float>(i) / static_cast<float>(count - 1) * 0.4f);
        const glm::vec3 c1 = glm::mix(body, belly, static_cast<float>(i + 1) / static_cast<float>(count - 1) * 0.4f);
        tube(b, glm::vec3(0.0f, nodes[i].y, nodes[i].z), glm::vec3(0.0f, nodes[i + 1].y, nodes[i + 1].z),
             nodes[i].rx, nodes[i].ry, nodes[i + 1].rx, nodes[i + 1].ry, 7, c0, c1, i == 0, false);
    }
    tube(b, glm::vec3(0.0f, -0.004f, 0.46f), glm::vec3(0.0f, -0.006f, 0.52f), 0.012f, 0.022f, 0.002f, 0.002f, 7, body, body, false, true);

    // 尾鳍（竖直双叶）
    triSolid(b, glm::vec3(0.0f, 0.0f, -0.33f), glm::vec3(0.0f, 0.02f, -0.47f), glm::vec3(0.0f, 0.20f, -0.56f), fin);
    triSolid(b, glm::vec3(0.0f, 0.0f, -0.33f), glm::vec3(0.0f, -0.20f, -0.56f), glm::vec3(0.0f, -0.02f, -0.47f), fin);
    triSolid(b, glm::vec3(0.0f, 0.0f, -0.33f), glm::vec3(0.0f, -0.02f, -0.47f), glm::vec3(0.0f, 0.02f, -0.47f), fin * 0.9f);
    // 背鳍
    triSolid(b, glm::vec3(0.0f, 0.12f, 0.00f), glm::vec3(0.0f, 0.13f, 0.22f), glm::vec3(0.0f, 0.27f, 0.05f), fin);
    // 腹鳍
    triSolid(b, glm::vec3(0.0f, -0.12f, 0.02f), glm::vec3(0.0f, -0.13f, 0.16f), glm::vec3(0.0f, -0.24f, 0.06f), fin * 0.9f);
    // 胸鳍（左右）
    triSolid(b, glm::vec3(0.07f, -0.03f, 0.16f), glm::vec3(0.19f, -0.09f, 0.00f), glm::vec3(0.055f, -0.07f, 0.04f), fin);
    triSolid(b, glm::vec3(-0.07f, -0.03f, 0.16f), glm::vec3(-0.19f, -0.09f, 0.00f), glm::vec3(-0.055f, -0.07f, 0.04f), fin);
    // 眼睛（两小块深色）
    triSolid(b, glm::vec3(0.045f, 0.030f, 0.315f), glm::vec3(0.048f, 0.018f, 0.300f), glm::vec3(0.036f, 0.024f, 0.300f), glm::vec3(0.04f, 0.04f, 0.05f));
    triSolid(b, glm::vec3(-0.045f, 0.030f, 0.315f), glm::vec3(-0.036f, 0.024f, 0.300f), glm::vec3(-0.048f, 0.018f, 0.300f), glm::vec3(0.04f, 0.04f, 0.05f));
}

void buildBird(Builder& b)
{
    const glm::vec3 back(0.50f, 0.50f, 0.54f);
    const glm::vec3 belly(0.92f, 0.91f, 0.87f);

    tube(b, glm::vec3(0.0f, 0.0f, -0.26f), glm::vec3(0.0f, 0.01f, -0.06f), 0.028f, 0.028f, 0.075f, 0.065f, 7, back, belly, true, false);
    tube(b, glm::vec3(0.0f, 0.01f, -0.06f), glm::vec3(0.0f, 0.02f, 0.15f), 0.075f, 0.065f, 0.055f, 0.055f, 7, belly, belly, false, false);
    tube(b, glm::vec3(0.0f, 0.02f, 0.15f), glm::vec3(0.0f, 0.03f, 0.28f), 0.055f, 0.055f, 0.042f, 0.042f, 7, belly, back, false, false);
    tube(b, glm::vec3(0.0f, 0.03f, 0.28f), glm::vec3(0.0f, 0.045f, 0.38f), 0.042f, 0.042f, 0.010f, 0.010f, 7, back, back, false, false);
    tube(b, glm::vec3(0.0f, 0.025f, 0.37f), glm::vec3(0.0f, 0.008f, 0.47f), 0.024f, 0.016f, 0.002f, 0.002f, 5, glm::vec3(0.95f, 0.72f, 0.25f), glm::vec3(0.82f, 0.52f, 0.14f), false, true);

    // 两翼（上反角略抬起，翼尖后掠）
    for (const float side : { -1.0f, 1.0f })
    {
        const glm::vec3 a(side * 0.07f, 0.035f, 0.13f);
        const glm::vec3 bb(side * 0.34f, 0.055f, 0.15f);
        const glm::vec3 c(side * 0.68f, 0.080f, -0.10f);
        const glm::vec3 d(side * 0.27f, 0.050f, -0.21f);
        const glm::vec3 e(side * 0.08f, 0.035f, -0.14f);
        triSolid(b, a, bb, d, glm::mix(back, glm::vec3(0.30f, 0.30f, 0.34f), 0.45f));
        triSolid(b, bb, c, d, glm::mix(back, glm::vec3(0.20f, 0.20f, 0.24f), 0.70f));
        triSolid(b, a, d, e, glm::mix(back, glm::vec3(0.28f, 0.28f, 0.32f), 0.35f));
    }
    // 尾羽
    triSolid(b, glm::vec3(0.0f, 0.0f, -0.22f), glm::vec3(0.12f, 0.02f, -0.42f), glm::vec3(0.0f, 0.01f, -0.35f), back * 0.85f);
    triSolid(b, glm::vec3(0.0f, 0.0f, -0.22f), glm::vec3(0.0f, 0.01f, -0.35f), glm::vec3(-0.12f, 0.02f, -0.42f), back * 0.85f);
}

void buildRabbit(Builder& b)
{
    const glm::vec3 fur(0.58f, 0.46f, 0.34f);
    const glm::vec3 belly(0.86f, 0.80f, 0.70f);
    const float dy = 0.17f; // 脚底抬到 y=0

    tube(b, glm::vec3(0.0f, 0.02f + dy, -0.31f), glm::vec3(0.0f, 0.06f + dy, -0.15f), 0.035f, 0.045f, 0.150f, 0.155f, 8, fur, fur, true, false);
    tube(b, glm::vec3(0.0f, 0.06f + dy, -0.15f), glm::vec3(0.0f, 0.07f + dy, 0.08f), 0.150f, 0.155f, 0.165f, 0.175f, 8, fur, belly, false, false);
    tube(b, glm::vec3(0.0f, 0.07f + dy, 0.08f), glm::vec3(0.0f, 0.06f + dy, 0.23f), 0.165f, 0.175f, 0.105f, 0.110f, 8, belly, fur, false, false);
    // 头 + 口鼻
    tube(b, glm::vec3(0.0f, 0.08f + dy, 0.20f), glm::vec3(0.0f, 0.10f + dy, 0.35f), 0.075f, 0.075f, 0.105f, 0.100f, 8, fur, fur, false, false);
    tube(b, glm::vec3(0.0f, 0.10f + dy, 0.35f), glm::vec3(0.0f, 0.08f + dy, 0.47f), 0.105f, 0.100f, 0.020f, 0.022f, 8, fur, belly, false, true);
    // 耳（长、略后倾）
    for (const float s : { -1.0f, 1.0f })
    {
        tube(b, glm::vec3(s * 0.050f, 0.16f + dy, 0.31f), glm::vec3(s * 0.075f, 0.42f + dy, 0.22f), 0.036f, 0.022f, 0.010f, 0.006f, 6, fur, fur * 0.85f, false, true);
        triSolid(b, glm::vec3(s * 0.040f, 0.19f + dy, 0.32f), glm::vec3(s * 0.062f, 0.39f + dy, 0.25f), glm::vec3(s * 0.085f, 0.20f + dy, 0.30f), glm::vec3(0.78f, 0.60f, 0.58f));
    }
    // 尾
    tube(b, glm::vec3(0.0f, 0.06f + dy, -0.29f), glm::vec3(0.0f, 0.10f + dy, -0.38f), 0.050f, 0.050f, 0.020f, 0.020f, 6, belly, belly, false, true);
    // 后腿（蹲坐状：大腿椭圆）
    for (const float s : { -1.0f, 1.0f })
    {
        tube(b, glm::vec3(s * 0.135f, 0.05f + dy, -0.22f), glm::vec3(s * 0.145f, 0.06f + dy, 0.02f), 0.050f, 0.085f, 0.035f, 0.060f, 7, fur, fur * 0.9f, true, true);
        tube(b, glm::vec3(s * 0.145f, 0.03f + dy, -0.02f), glm::vec3(s * 0.145f, 0.015f + dy, 0.16f), 0.035f, 0.030f, 0.040f, 0.025f, 6, fur * 0.9f, belly, false, true);
        // 前腿
        tube(b, glm::vec3(s * 0.070f, 0.04f + dy, 0.19f), glm::vec3(s * 0.070f, 0.012f + dy, 0.26f), 0.036f, 0.036f, 0.028f, 0.040f, 6, fur, belly, false, true);
    }
}

void buildDeer(Builder& b)
{
    const glm::vec3 coat(0.56f, 0.39f, 0.25f);
    const glm::vec3 light(0.82f, 0.70f, 0.54f);
    const glm::vec3 dark(0.30f, 0.21f, 0.14f);
    const glm::vec3 bone(0.80f, 0.74f, 0.60f);

    // 躯干（z 从 -0.85 尾到 +0.45 胸）
    tube(b, glm::vec3(0.0f, 0.98f, -0.86f), glm::vec3(0.0f, 1.02f, -0.48f), 0.16f, 0.20f, 0.29f, 0.32f, 9, coat, coat, true, false);
    tube(b, glm::vec3(0.0f, 1.02f, -0.48f), glm::vec3(0.0f, 1.04f, 0.05f), 0.29f, 0.32f, 0.30f, 0.34f, 9, coat, coat, false, false);
    tube(b, glm::vec3(0.0f, 1.04f, 0.05f), glm::vec3(0.0f, 1.06f, 0.46f), 0.30f, 0.34f, 0.24f, 0.28f, 9, coat, light, false, false);
    // 颈
    tube(b, glm::vec3(0.0f, 1.10f, 0.42f), glm::vec3(0.0f, 1.46f, 0.70f), 0.17f, 0.17f, 0.105f, 0.105f, 8, coat, coat, false, false);
    // 头 + 吻
    tube(b, glm::vec3(0.0f, 1.47f, 0.68f), glm::vec3(0.0f, 1.46f, 0.88f), 0.105f, 0.11f, 0.085f, 0.085f, 8, coat, coat, false, false);
    tube(b, glm::vec3(0.0f, 1.46f, 0.88f), glm::vec3(0.0f, 1.40f, 1.08f), 0.085f, 0.085f, 0.045f, 0.050f, 8, coat, light, false, true);
    // 耳
    for (const float s : { -1.0f, 1.0f })
    {
        tube(b, glm::vec3(s * 0.085f, 1.55f, 0.78f), glm::vec3(s * 0.26f, 1.70f, 0.66f), 0.045f, 0.030f, 0.008f, 0.005f, 6, coat, dark, false, true);
        // 角（两叉）
        tube(b, glm::vec3(s * 0.050f, 1.55f, 0.76f), glm::vec3(s * 0.24f, 1.88f, 0.64f), 0.030f, 0.030f, 0.010f, 0.010f, 5, bone, bone, false, true);
        tube(b, glm::vec3(s * 0.16f, 1.75f, 0.70f), glm::vec3(s * 0.34f, 1.98f, 0.86f), 0.018f, 0.018f, 0.006f, 0.006f, 5, bone, bone, false, true);
        tube(b, glm::vec3(s * 0.09f, 1.64f, 0.74f), glm::vec3(s * 0.06f, 1.86f, 0.86f), 0.016f, 0.016f, 0.005f, 0.005f, 5, bone, bone, false, true);
    }
    // 尾
    tube(b, glm::vec3(0.0f, 1.08f, -0.86f), glm::vec3(0.0f, 1.02f, -0.98f), 0.060f, 0.050f, 0.020f, 0.018f, 6, light, light, false, true);
    // 四肢：前腿 z=0.42，后腿 z=-0.60
    for (const float s : { -1.0f, 1.0f })
    {
        // 前腿
        tube(b, glm::vec3(s * 0.17f, 0.92f, 0.40f), glm::vec3(s * 0.17f, 0.48f, 0.44f), 0.105f, 0.105f, 0.055f, 0.050f, 7, coat, coat, false, false);
        tube(b, glm::vec3(s * 0.17f, 0.48f, 0.44f), glm::vec3(s * 0.17f, 0.06f, 0.42f), 0.052f, 0.048f, 0.036f, 0.036f, 7, coat, dark, false, false);
        tube(b, glm::vec3(s * 0.17f, 0.06f, 0.42f), glm::vec3(s * 0.17f, 0.0f, 0.44f), 0.045f, 0.050f, 0.050f, 0.060f, 6, dark, dark, false, true);
        // 后腿（大腿 + 飞节 + 蹄）
        tube(b, glm::vec3(s * 0.19f, 0.94f, -0.56f), glm::vec3(s * 0.20f, 0.55f, -0.62f), 0.135f, 0.150f, 0.070f, 0.075f, 7, coat, coat, false, false);
        tube(b, glm::vec3(s * 0.20f, 0.55f, -0.62f), glm::vec3(s * 0.20f, 0.22f, -0.74f), 0.060f, 0.060f, 0.036f, 0.036f, 7, coat, coat, false, false);
        tube(b, glm::vec3(s * 0.20f, 0.22f, -0.74f), glm::vec3(s * 0.20f, 0.0f, -0.70f), 0.036f, 0.036f, 0.048f, 0.058f, 6, dark, dark, false, true);
    }
}

} // namespace

bool buildMeshes(Meshes& out, std::string* error)
{
    out.vertices.clear();
    out.indices.clear();
    for (MeshRange& r : out.ranges)
        r = MeshRange{};

    Builder b{ out };

    const auto begin = [&](uint32_t kind) {
        out.ranges[kind].firstIndex = static_cast<uint32_t>(out.indices.size());
    };
    const auto end = [&](uint32_t kind) {
        out.ranges[kind].indexCount = static_cast<uint32_t>(out.indices.size()) - out.ranges[kind].firstIndex;
    };

    begin(kKindFish);
    buildFish(b);
    end(kKindFish);

    begin(kKindBird);
    buildBird(b);
    end(kKindBird);

    begin(kKindRabbit);
    buildRabbit(b);
    end(kKindRabbit);

    begin(kKindDeer);
    buildDeer(b);
    end(kKindDeer);

    for (uint32_t k = 0; k < kKindCount; ++k)
    {
        if (out.ranges[k].indexCount == 0)
        {
            if (error != nullptr)
                *error = "fauna mesh kind " + std::to_string(k) + " is empty";
            return false;
        }
    }
    if (out.vertices.empty() || out.indices.empty())
    {
        if (error != nullptr)
            *error = "fauna mesh is empty";
        return false;
    }
    return true;
}

} // namespace fauna