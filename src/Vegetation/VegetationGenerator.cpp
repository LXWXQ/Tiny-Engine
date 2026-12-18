#include "Vegetation/VegetationGenerator.h"

#include <algorithm>
#include <cmath>

namespace vegetation
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

uint32_t mixBits(uint32_t value)
{
    value ^= value >> 16;
    value *= 0x7feb352dU;
    value ^= value >> 15;
    value *= 0x846ca68bU;
    value ^= value >> 16;
    return value;
}

float hash01(uint32_t value)
{
    return static_cast<float>(mixBits(value) & 0x00ffffffU) / 16777215.0f;
}

uint32_t cellSeed(int seed, int ix, int iz, uint32_t salt)
{
    uint32_t h = static_cast<uint32_t>(seed) * 0x9e3779b9U + salt;
    h ^= static_cast<uint32_t>(ix) * 0x85ebca6bU;
    h ^= static_cast<uint32_t>(iz) * 0xc2b2ae35U;
    return mixBits(h);
}

// 植被图集：tools/PrepareVegetationTextures.py 生成的 2x2 图集（每格 512）。
// UV 原点在图像左上角，v 向下增大。
constexpr float kAtlasCell = 0.5f;
// 针叶枝在图集格内的宽度占比（4 格里最宽的实测 0.385，取上限）。
constexpr float kNeedleAtlasStrip = 0.38f;

glm::vec2 atlasCellOrigin(uint32_t hv)
{
    return glm::vec2((hv & 1u) != 0u ? kAtlasCell : 0.0f,
                     (hv & 2u) != 0u ? kAtlasCell : 0.0f);
}

Vertex vertex(const glm::vec3& position, const glm::vec3& normal,
              const glm::vec2& uv, float canopyMask, float shade, float shadowDisc = 0.0f)
{
    Vertex out{};
    out.position = position;
    out.normal = normal;
    out.uv = uv;
    // r = canopy mask (tree only), g = shade (tree) / blade random (grass),
    // b = shadow disc flag (tree only).
    out.color = glm::vec3(canopyMask, shade, shadowDisc);
    return out;
}

// ---------------------------------------------------------------------------
// 草：交叉卡片簇（2x2 草簇图集 alpha cutout，CC0 ambientCG Foliage001 预处理）。
// 每张卡 = 3 排顶点的竖平面（y = 0 / 0.55 / 1，顶排让风摆弯曲），uv 直接烘焙到图集格；
// 贴图缺失时片元着色器按格内程序化叶片回退（不依赖贴图也能看出草叶轮廓）。
// ---------------------------------------------------------------------------

void addGrassCard(std::vector<Vertex>& verts, std::vector<uint32_t>& indices,
                  uint32_t cell, float yaw, float halfWidth, uint32_t seed)
{
    const glm::vec3 dir(std::cos(yaw), 0.0f, std::sin(yaw));
    const glm::vec3 side(-dir.z, 0.0f, dir.x);
    const glm::vec3 normal = glm::normalize(glm::vec3(0.0f, 0.82f, 0.0f) + side * 0.34f);
    const float lean = (hash01(seed ^ 0x3c6ef372U) - 0.5f) * 0.30f;
    const float shade = 0.42f + 0.30f * hash01(seed ^ 0x1b56c4e9U);
    const float u0 = static_cast<float>(cell & 1u) * kAtlasCell;
    const float rowTop = static_cast<float>((cell >> 1) & 1u) * kAtlasCell;
    static const float kRows[3] = { 0.0f, 0.55f, 1.0f };
    const uint32_t baseVertex = static_cast<uint32_t>(verts.size());
    for (int r = 0; r < 3; ++r)
    {
        const float t = kRows[r];
        const glm::vec3 center = glm::vec3(0.0f, t, 0.0f) + side * (lean * t * t);
        // 卡片底边（t=0，叶根）→ 图集格底部（v 大）；叶尖（t=1）→ 格顶（v 小）。
        const float v = rowTop + (1.0f - t) * kAtlasCell;
        verts.push_back(vertex(center - dir * halfWidth, normal, { u0, v }, 0.0f, shade));
        verts.push_back(vertex(center + dir * halfWidth, normal,
                               { u0 + kAtlasCell, v }, 0.0f, shade));
    }
    for (int r = 0; r < 2; ++r)
    {
        const uint32_t a = baseVertex + static_cast<uint32_t>(r) * 2u;
        const uint32_t b = a + 2u;
        indices.insert(indices.end(), { a, a + 1u, b + 1u, a, b + 1u, b });
    }
}

void buildGrassLod(std::vector<Vertex>& verts, std::vector<uint32_t>& indices,
                   uint32_t lod, LodRange& range)
{
    // 每 lod 的卡片数 / 卡片半宽 / 卡片朝向（交叉角度）/ 图集格变体（2x2：4 格）。
    static const int kCards[kGrassLodCount] = { 4, 2, 2 };
    static const float kHalfWidth[kGrassLodCount] = { 0.56f, 0.88f, 1.16f };
    static const float kYaw[kGrassLodCount][4] = {
        { 0.0f, 0.7854f, 1.5708f, 2.3562f },   // 0° / 45° / 90° / 135°
        { 0.0f, 1.5708f, 0.0f, 0.0f },         // 0° / 90°
        { 0.0f, 1.5708f, 0.0f, 0.0f },
    };
    static const uint32_t kCell[kGrassLodCount] = { 0u, 3u, 1u };
    range.indexOffset = static_cast<uint32_t>(indices.size());
    for (int c = 0; c < kCards[lod]; ++c)
    {
        const uint32_t cell = (kCell[lod] + static_cast<uint32_t>(c)) & 3u;
        addGrassCard(verts, indices, cell, kYaw[lod][c], kHalfWidth[lod] * 0.5f,
                     0x51ed270bU + static_cast<uint32_t>(c) * 0x9e3779b9U + lod * 0x7f4a7c15U);
    }
    range.indexCount = static_cast<uint32_t>(indices.size()) - range.indexOffset;
}

// ---------------------------------------------------------------------------
// 树共用部件
// ---------------------------------------------------------------------------

void addShadowDisc(std::vector<Vertex>& verts, std::vector<uint32_t>& indices,
                   float radius, float y)
{
    // 接触阴影圆盘：CSM/VSM 没覆盖到的树脚下也有一块压暗，避免「浮空树」。
    constexpr int kSides = 12;
    const uint32_t centerIndex = static_cast<uint32_t>(verts.size());
    verts.push_back(vertex(glm::vec3(0.0f, y, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f),
                           glm::vec2(0.5f), 0.0f, 0.0f, 1.0f));
    for (int side = 0; side < kSides; ++side)
    {
        const float angle = kTwoPi * static_cast<float>(side) / static_cast<float>(kSides);
        const float cx = std::cos(angle);
        const float cz = std::sin(angle);
        verts.push_back(vertex(glm::vec3(cx * radius, y, cz * radius),
                               glm::vec3(0.0f, 1.0f, 0.0f),
                               glm::vec2(0.5f + 0.5f * cx, 0.5f + 0.5f * cz),
                               0.0f, 0.0f, 1.0f));
    }
    for (int side = 0; side < kSides; ++side)
    {
        const uint32_t a = centerIndex + 1u + static_cast<uint32_t>(side);
        const uint32_t b = centerIndex + 1u + static_cast<uint32_t>((side + 1) % kSides);
        indices.insert(indices.end(), { centerIndex, a, b });
    }
}

void addTrunkTube(std::vector<Vertex>& verts, std::vector<uint32_t>& indices, int sides,
                  float baseRadius, float topY, float topRadius, float bendX, float bendZ)
{
    const int rings = 3;
    const uint32_t baseVertex = static_cast<uint32_t>(verts.size());
    for (int r = 0; r < rings; ++r)
    {
        const float t = static_cast<float>(r) / static_cast<float>(rings - 1);
        const float y = topY * t;
        const float flare = r == 0 ? 1.28f : 1.0f;
        const float radius = glm::mix(baseRadius, topRadius, t) * flare;
        const glm::vec3 center(bendX * t * t, y, bendZ * t * t);
        for (int side = 0; side < sides; ++side)
        {
            const float a0 = kTwoPi * static_cast<float>(side) / static_cast<float>(sides);
            const glm::vec3 d(std::cos(a0), 0.0f, std::sin(a0));
            verts.push_back(vertex(center + d * radius, d,
                                   { static_cast<float>(side) / static_cast<float>(sides), t },
                                   0.0f, 0.26f + 0.26f * t));
        }
    }
    for (int r = 0; r < rings - 1; ++r)
    {
        for (int side = 0; side < sides; ++side)
        {
            const int next = (side + 1) % sides;
            const uint32_t a = baseVertex + static_cast<uint32_t>(r * sides + side);
            const uint32_t b = baseVertex + static_cast<uint32_t>(r * sides + next);
            const uint32_t c = baseVertex + static_cast<uint32_t>((r + 1) * sides + next);
            const uint32_t d = baseVertex + static_cast<uint32_t>((r + 1) * sides + side);
            indices.insert(indices.end(), { a, b, c, a, c, d });
        }
    }
}

void addBranchTube(std::vector<Vertex>& verts, std::vector<uint32_t>& indices, int sides,
                   const glm::vec3& from, const glm::vec3& to, float r0, float r1)
{
    const glm::vec3 dir = glm::normalize(to - from);
    const glm::vec3 ref = std::abs(dir.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f)
                                                 : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 u = glm::normalize(glm::cross(dir, ref));
    const glm::vec3 v = glm::cross(dir, u);
    const uint32_t baseVertex = static_cast<uint32_t>(verts.size());
    for (int ring = 0; ring < 2; ++ring)
    {
        const float t = static_cast<float>(ring);
        const glm::vec3 center = glm::mix(from, to, t);
        const float radius = glm::mix(r0, r1, t);
        for (int side = 0; side < sides; ++side)
        {
            const float a0 = kTwoPi * static_cast<float>(side) / static_cast<float>(sides);
            const glm::vec3 n = u * std::cos(a0) + v * std::sin(a0);
            verts.push_back(vertex(center + n * radius, n,
                                   { static_cast<float>(side) / static_cast<float>(sides), 0.5f },
                                   0.0f, 0.42f));
        }
    }
    for (int side = 0; side < sides; ++side)
    {
        const int next = (side + 1) % sides;
        const uint32_t a = baseVertex + static_cast<uint32_t>(side);
        const uint32_t b = baseVertex + static_cast<uint32_t>(next);
        const uint32_t c = baseVertex + static_cast<uint32_t>(sides + next);
        const uint32_t d = baseVertex + static_cast<uint32_t>(sides + side);
        indices.insert(indices.end(), { a, b, c, a, c, d });
    }
}

// ---------------------------------------------------------------------------
// 针叶树：弯干 + 多层锯齿垂枝裙（每层外向垂落的裙边 + 收向树尖的内环）
// ---------------------------------------------------------------------------
// 针叶树零件：树梢收尖锥 + 轮生垂枝（见 addConiferBranch）
// ---------------------------------------------------------------------------

void addConiferTier(std::vector<Vertex>& verts, std::vector<uint32_t>& indices,
                    float baseY, float radius, float apexY, int sides, uint32_t seed,
                    float droop, float tierShade, bool simple)
{
    const uint32_t baseVertex = static_cast<uint32_t>(verts.size());
    const float phase = kTwoPi * hash01(seed ^ 0x1234567U);
    auto wobble = [&](int side)
    {
        return 0.62f + 0.62f * hash01(seed + static_cast<uint32_t>(side) * 2654435761U);
    };
    for (int side = 0; side < sides; ++side)
    {
        const float a = phase + kTwoPi * static_cast<float>(side) / static_cast<float>(sides);
        const float wob = wobble(side);
        const float drop = droop * (0.35f + 0.95f *
            hash01(seed + static_cast<uint32_t>(side) * 2246822519U));
        const glm::vec3 p(std::cos(a) * radius * wob, baseY - drop,
                          std::sin(a) * radius * wob);
        const float outer = (wob - 0.62f) / 0.62f;
        verts.push_back(vertex(p, glm::normalize(glm::vec3(p.x, 0.42f, p.z)),
                               { static_cast<float>(side) / static_cast<float>(sides), 0.0f },
                               1.0f,
                               glm::clamp(0.34f + 0.50f * outer * (0.70f + 0.30f * tierShade),
                                          0.0f, 1.0f)));
    }
    const uint32_t apexIndex = static_cast<uint32_t>(verts.size());
    if (simple)
    {
        verts.push_back(vertex(glm::vec3(0.0f, apexY, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f),
                               { 0.5f, 1.0f }, 1.0f,
                               glm::clamp(0.18f + 0.22f * tierShade, 0.0f, 1.0f)));
        for (int side = 0; side < sides; ++side)
        {
            const int next = (side + 1) % sides;
            indices.insert(indices.end(), { baseVertex + static_cast<uint32_t>(side),
                                            baseVertex + static_cast<uint32_t>(next), apexIndex });
        }
        return;
    }
    // 内环：把锥裙分成「垂落外沿 → 收拢中环 → 树尖」三段，轮廓更圆润。
    const uint32_t midStart = static_cast<uint32_t>(verts.size());
    for (int side = 0; side < sides; ++side)
    {
        const float a = phase + kTwoPi * static_cast<float>(side) / static_cast<float>(sides);
        const float wob = wobble(side);
        const float midY = glm::mix(baseY - droop, apexY, 0.50f);
        const glm::vec3 p(std::cos(a) * radius * wob * 0.50f, midY,
                          std::sin(a) * radius * wob * 0.50f);
        verts.push_back(vertex(p, glm::normalize(glm::vec3(p.x, 0.95f, p.z)),
                               { static_cast<float>(side) / static_cast<float>(sides), 0.55f },
                               1.0f,
                               glm::clamp(0.22f + 0.30f * tierShade, 0.0f, 1.0f)));
    }
    const uint32_t midApex = static_cast<uint32_t>(verts.size());
    verts.push_back(vertex(glm::vec3(0.0f, apexY, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f),
                           { 0.5f, 1.0f }, 1.0f,
                           glm::clamp(0.16f + 0.20f * tierShade, 0.0f, 1.0f)));
    for (int side = 0; side < sides; ++side)
    {
        const int next = (side + 1) % sides;
        const uint32_t r0 = baseVertex + static_cast<uint32_t>(side);
        const uint32_t r1 = baseVertex + static_cast<uint32_t>(next);
        const uint32_t m0 = midStart + static_cast<uint32_t>(side);
        const uint32_t m1 = midStart + static_cast<uint32_t>(next);
        indices.insert(indices.end(), { r0, r1, m1, r0, m1, m0, m0, m1, midApex });
    }
}

void addConiferBranch(std::vector<Vertex>& verts, std::vector<uint32_t>& indices,
                      float baseY, float angle, float length, float lift, float droop,
                      float widthRoot, uint32_t seed, float tierShade, int sections,
                      float radialStart = 0.0f);

void buildConiferLod(std::vector<Vertex>& verts, std::vector<uint32_t>& indices,
                     uint32_t lod, LodRange& range)
{
    range.indexOffset = static_cast<uint32_t>(indices.size());
    if (lod >= kTreeHorizonLod)
    {
        // 地平线 LOD3（> kTreeHorizonDistance）：只留两层收尖锥（约 9 个三角），
        // 树干在这个距离不足 1 像素，直接省掉。
        addConiferTier(verts, indices, 0.20f, 0.36f, 1.06f, 5, 0x51a3c7e1U, 0.05f, 0.72f, true);
        addConiferTier(verts, indices, 0.56f, 0.25f, 1.16f, 4, 0x7b2d9a43U, 0.04f, 0.92f, true);
        range.indexCount = static_cast<uint32_t>(indices.size()) - range.indexOffset;
        return;
    }
    const bool simple = lod > 0;
    const bool farLod = lod >= 2;
    const int trunkSides = farLod ? 4 : (simple ? 5 : 8);
    addTrunkTube(verts, indices, trunkSides, 0.024f, 0.94f, 0.005f, 0.012f, -0.010f);
    if (!farLod)
        addShadowDisc(verts, indices, simple ? 0.10f : 0.14f, 0.010f);

    // 轮生层：每层 3~6 根向外下方垂落的针叶枝，层间留空（可以看到树干与枝间空隙），
    // 轮廓由「一根根枝」而不是「一圈圆锥裙」构成。
    // 远景 LOD2 沿用 LOD1 的层/枝布局（种子只看 lod 奇偶），但每根枝只留 1 个截面（2 三角），
    // 远景只保留树冠剪影，LOD 切换时剪影不跳变。
    const int tiers = simple ? 7 : 12;
    const int sections = farLod ? 1 : (simple ? 2 : 3);
    const int maxBranches = simple ? 5 : 8;
    const uint32_t lodSeed = (lod & 1u) * 0x51ed270bU;
    for (int i = 0; i < tiers; ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(tiers - 1);
        const uint32_t seed = 0x4a1b3c5dU + static_cast<uint32_t>(i) * 0x9e3779b9U + lodSeed;
        const float baseY = 0.14f + 0.04f * hash01(seed ^ 0x11U) + 0.78f * t;
        const float taper = std::pow(1.0f - t, 0.86f);
        const float radius = 0.42f * taper * (0.80f + 0.36f * hash01(seed ^ 0x77U)) + 0.018f;
        const int count = std::max(3, static_cast<int>(std::lround(
            static_cast<float>(maxBranches) * (0.72f + 0.45f * hash01(seed ^ 0x2bU)))));
        const float phase = kTwoPi * hash01(seed ^ 0x3dU);
        for (int b = 0; b < count; ++b)
        {
            const uint32_t bs = seed + static_cast<uint32_t>(b) * 2654435761U;
            const float angle = phase + kTwoPi * static_cast<float>(b) / static_cast<float>(count) +
                                0.40f * (hash01(bs ^ 0x91U) - 0.5f);
            const float len = radius * (0.56f + 0.42f * hash01(bs ^ 0x57U));
            const float lift = 0.040f + 0.070f * hash01(bs ^ 0x6aU) + 0.05f * t;
            const float droop = len * (0.34f + 0.36f * hash01(bs ^ 0x8cU)) + 0.02f;
            const float width = len * (0.15f + 0.08f * hash01(bs ^ 0xafU)) + 0.007f;
            addConiferBranch(verts, indices, baseY, angle, len, lift, droop,
                             width, bs, t, sections);
            if (!simple)
            {
                // 侧枝：主枝中段左右各分出一根小枝，形成羽状分叉的树冠轮廓。
                for (int sb = 0; sb < 2; ++sb)
                {
                    const uint32_t ss = bs ^ (0x3b9aca07U +
                        static_cast<uint32_t>(sb) * 0x27d4eb2dU);
                    const float sideSign = sb == 0 ? -1.0f : 1.0f;
                    const float subAngle = angle +
                        sideSign * (0.42f + 0.30f * hash01(ss ^ 0xd1U));
                    const float frac = 0.24f + 0.22f * hash01(ss ^ 0xe4U);
                    const float subStart = len * frac;
                    const float subLen = len * (0.50f + 0.26f * hash01(ss ^ 0xf7U));
                    const float subBase = baseY + lift * frac -
                                          droop * std::pow(frac, 1.65f) * 0.55f;
                    addConiferBranch(verts, indices, subBase, subAngle, subLen,
                                     lift * 0.40f, droop * 0.70f, width * 0.72f, ss, t, 2,
                                     subStart);
                }
            }
        }
    }
    // 树梢：小号收尖锥，补上最上层枝中间的空洞。
    addConiferTier(verts, indices, 0.88f, 0.036f, 1.16f, simple ? 4 : 6,
                   0x7c1e5a3bU, 0.010f, 1.0f, true);
    range.indexCount = static_cast<uint32_t>(indices.size()) - range.indexOffset;
}

// 单根针叶枝：沿 dir 伸出 length，基部略抬、外梢下垂；截面 3 顶点（左缘-中脊-右缘），
// 中脊抬起成 V 形，受光有明暗对比。uv.x = 0/0.5/1 横跨枝宽，uv.y = 0..1 沿枝长。
void addConiferBranch(std::vector<Vertex>& verts, std::vector<uint32_t>& indices,
                      float baseY, float angle, float length, float lift, float droop,
                      float widthRoot, uint32_t seed, float tierShade, int sections,
                      float radialStart)
{
    const glm::vec3 dir(std::cos(angle), 0.0f, std::sin(angle));
    const glm::vec3 side(-dir.z, 0.0f, dir.x);
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const float wobble = 0.86f + 0.28f * hash01(seed ^ 0x51u);
    const uint32_t baseVertex = static_cast<uint32_t>(verts.size());

    // 针叶枝图集：seed 决定落在 2x2 图的哪一格、是否水平镜像。
    const uint32_t atlasHash = mixBits(seed ^ 0x9e3779b9U);
    const glm::vec2 atlasOrigin = atlasCellOrigin(atlasHash);
    const bool atlasFlipU = ((atlasHash >> 2) & 1u) != 0u;
    auto branchUV = [&](float u, float t) -> glm::vec2
    {
        float uc = 0.5f + (u - 0.5f) * kNeedleAtlasStrip;
        if (atlasFlipU)
            uc = 1.0f - uc;
        // 枝根（t=0）在格底 v=1，枝梢（t=1）在格顶 v=0。
        return glm::vec2(atlasOrigin.x + uc * kAtlasCell,
                         atlasOrigin.y + (1.0f - t) * kAtlasCell);
    };

    auto spine = [&](float t, glm::vec3& out, float& halfWidth, float& shade)
    {
        const float radial = radialStart + 0.010f + length * t * wobble;
        const float y = baseY + lift * t - droop * std::pow(t, 1.65f);
        out = dir * radial + up * y;
        halfWidth = widthRoot * std::pow(1.0f - t, 0.70f) + 0.004f;
        shade = glm::clamp(0.26f + 0.66f * t * (0.74f + 0.32f * tierShade), 0.0f, 1.0f);
    };

    for (int s = 0; s < sections; ++s)
    {
        const float t = static_cast<float>(s) / static_cast<float>(sections);
        glm::vec3 c;
        float w = 0.0f;
        float sh = 0.0f;
        spine(t, c, w, sh);
        const float ridge = w * 0.55f + 0.004f;
        const glm::vec3 nL = glm::normalize(up * 1.05f - side * 0.55f + dir * 0.28f);
        const glm::vec3 nC = glm::normalize(up * 1.15f + dir * 0.25f);
        const glm::vec3 nR = glm::normalize(up * 1.05f + side * 0.55f + dir * 0.28f);
        verts.push_back(vertex(c - side * w, nL, branchUV(0.0f, t), 1.0f, sh));
        verts.push_back(vertex(c + up * ridge, nC, branchUV(0.5f, t), 1.0f,
                               std::min(1.0f, sh * 1.08f)));
        verts.push_back(vertex(c + side * w, nR, branchUV(1.0f, t), 1.0f, sh));
    }
    const uint32_t tipIndex = static_cast<uint32_t>(verts.size());
    {
        glm::vec3 c;
        float w = 0.0f;
        float sh = 0.0f;
        spine(1.0f, c, w, sh);
        verts.push_back(vertex(c + up * 0.002f, glm::normalize(up * 1.1f + dir * 0.4f),
                               branchUV(0.5f, 1.0f), 1.0f,
                               glm::clamp(sh + 0.08f, 0.0f, 1.0f)));
    }
    for (int s = 0; s < sections; ++s)
    {
        const uint32_t r = baseVertex + static_cast<uint32_t>(s) * 3u;
        if (s + 1 < sections)
        {
            const uint32_t r2 = r + 3u;
            indices.insert(indices.end(), { r, r + 1u, r2 + 1u, r, r2 + 1u, r2 });
            indices.insert(indices.end(), { r + 1u, r + 2u, r2 + 2u, r + 1u, r2 + 2u, r2 + 1u });
        }
        else
        {
            indices.insert(indices.end(), { r, r + 1u, tipIndex });
            indices.insert(indices.end(), { r + 1u, r + 2u, tipIndex });
        }
    }
}

// ---------------------------------------------------------------------------
// 阔叶树：弯干 + 主枝 + 叶团卡片（卡片在片元里用程序化叶片簇蒙版裁形）
// ---------------------------------------------------------------------------

void addLeafCard(std::vector<Vertex>& verts, std::vector<uint32_t>& indices,
                 const glm::vec3& center, float size, const glm::vec3& faceNormal,
                 const glm::vec3& clumpCenter, uint32_t seed, float shadeBase)
{
    const glm::vec3 n = glm::normalize(faceNormal);
    glm::vec3 tangent = glm::cross(n, glm::vec3(0.0f, 1.0f, 0.0f));
    if (glm::dot(tangent, tangent) < 1e-4f)
        tangent = glm::cross(n, glm::vec3(1.0f, 0.0f, 0.0f));
    tangent = glm::normalize(tangent);
    const glm::vec3 bitangent = glm::normalize(glm::cross(n, tangent));
    const float roll = kTwoPi * hash01(seed ^ 0x2bU);
    const glm::vec3 ax = tangent * std::cos(roll) + bitangent * std::sin(roll);
    const glm::vec3 ay = bitangent * std::cos(roll) - tangent * std::sin(roll);
    const float sx = size * (0.82f + 0.36f * hash01(seed ^ 0x4dU));
    const float sy = size * (0.78f + 0.36f * hash01(seed ^ 0x6eU));

    // 叶簇图集（2x2）：seed 决定变体格与翻转，避免整片林子一个样。
    const uint32_t atlasHash = mixBits(seed ^ 0x85ebca6bU);
    const glm::vec2 atlasOrigin = atlasCellOrigin(atlasHash);
    const bool atlasFlipU = ((atlasHash >> 2) & 1u) != 0u;
    const bool atlasFlipV = ((atlasHash >> 3) & 1u) != 0u;

    const glm::vec3 corners[4] = {
        center - ax * sx - ay * sy,
        center + ax * sx - ay * sy,
        center + ax * sx + ay * sy,
        center - ax * sx + ay * sy,
    };
    const glm::vec2 uvs[4] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    const float cornerShade[4] = { 0.30f, 0.30f, 0.92f, 0.92f };
    const uint32_t baseVertex = static_cast<uint32_t>(verts.size());
    for (int c = 0; c < 4; ++c)
    {
        // 法线做成「球状叶团」方向：外 + 上，让叶团整体像一团圆润的叶冠受光。
        const glm::vec3 outward = glm::normalize(corners[c] - clumpCenter + glm::vec3(1e-4f, 0.0f, 0.0f));
        const glm::vec3 nv = glm::normalize(outward * 0.50f + glm::vec3(0.0f, 0.86f, 0.0f) +
                                             n * 0.12f);
        const float cardVar = 0.84f + 0.32f * hash01(seed ^ 0x99U);
        const float shade = glm::clamp((shadeBase * 0.55f + 0.50f * cornerShade[c]) * cardVar,
                                      0.0f, 1.0f);
        // 卡片底边（v=0）对应叶柄：图集格里叶柄在底部（格内 v 大）。
        const float uc = atlasFlipU ? 1.0f - uvs[c].x : uvs[c].x;
        const float vc = atlasFlipV ? uvs[c].y : 1.0f - uvs[c].y;
        const glm::vec2 atlasUV(atlasOrigin.x + uc * kAtlasCell,
                                atlasOrigin.y + vc * kAtlasCell);
        verts.push_back(vertex(corners[c], nv, atlasUV, 1.0f, shade, 0.0f));
    }
    indices.insert(indices.end(), { baseVertex, baseVertex + 1u, baseVertex + 2u,
                                    baseVertex, baseVertex + 2u, baseVertex + 3u });
}

void buildBroadleafLod(std::vector<Vertex>& verts, std::vector<uint32_t>& indices,
                       uint32_t lod, LodRange& range)
{
    range.indexOffset = static_cast<uint32_t>(indices.size());
    if (lod >= kTreeHorizonLod)
    {
        // 地平线 LOD3（> kTreeHorizonDistance）：树冠用三向交叉叶卡片（6 个三角），
        // 树干不足 1 像素直接省掉；卡片带叶簇图集 alpha，任意水平方向都有轮廓。
        const glm::vec3 canopyCenter(0.0f, 0.84f, 0.0f);
        for (int k = 0; k < 3; ++k)
        {
            const float yaw = kTwoPi * static_cast<float>(k) / 6.0f;
            const glm::vec3 face(std::sin(yaw), 0.16f, std::cos(yaw));
            addLeafCard(verts, indices, canopyCenter, 0.44f, face, canopyCenter,
                        0x2f1c9b3dU + static_cast<uint32_t>(k) * 0x9e3779b9U, 0.80f);
        }
        range.indexCount = static_cast<uint32_t>(indices.size()) - range.indexOffset;
        return;
    }
    const bool simple = lod > 0;
    const bool farLod = lod >= 2;
    struct ClumpDef
    {
        glm::vec3 center;
        float radius;
        float shade;
    };
    const ClumpDef detailClumps[9] = {
        { {  0.00f, 0.88f,  0.00f }, 0.22f, 0.74f },
        { {  0.24f, 0.80f,  0.05f }, 0.20f, 0.82f },
        { { -0.23f, 0.78f, -0.05f }, 0.19f, 0.68f },
        { {  0.05f, 0.66f,  0.20f }, 0.18f, 0.50f },
        { { -0.07f, 0.68f, -0.20f }, 0.17f, 0.48f },
        { {  0.02f, 1.02f, -0.02f }, 0.17f, 0.96f },
        { {  0.30f, 0.70f, -0.18f }, 0.16f, 0.60f },
        { { -0.30f, 0.72f,  0.16f }, 0.16f, 0.58f },
        { {  0.02f, 0.62f,  0.00f }, 0.18f, 0.42f },
    };
    const ClumpDef simpleClumps[5] = {
        { {  0.00f, 0.86f,  0.00f }, 0.27f, 0.70f },
        { {  0.22f, 0.78f,  0.06f }, 0.24f, 0.82f },
        { { -0.21f, 0.76f, -0.05f }, 0.23f, 0.64f },
        { {  0.02f, 0.98f,  0.00f }, 0.21f, 0.96f },
        { {  0.28f, 0.70f, -0.16f }, 0.19f, 0.58f },
    };
    const ClumpDef* clumps = simple ? simpleClumps : detailClumps;
    const int clumpCount = simple ? 5 : 9;

    const int trunkSides = farLod ? 4 : (simple ? 5 : 8);
    addTrunkTube(verts, indices, trunkSides, 0.030f, 0.55f, 0.014f, -0.010f, 0.010f);
    if (!farLod)
    {
        addShadowDisc(verts, indices, simple ? 0.11f : 0.15f, 0.010f);
        for (int c = 0; c < clumpCount; ++c)
            addBranchTube(verts, indices, simple ? 3 : 4, glm::vec3(0.0f, 0.42f, 0.0f),
                          glm::vec3(clumps[c].center.x * 0.80f, clumps[c].center.y * 0.90f,
                                    clumps[c].center.z * 0.80f),
                          0.012f, 0.004f);
    }

    // 远景 LOD2：沿用 LOD1 的叶团与卡片随机流（种子只看 lod 奇偶），每团只留 4 张更大的卡。
    const uint32_t lodSeed = (lod & 1u) * 0x3c6ef372U;
    for (int c = 0; c < clumpCount; ++c)
    {
        const int cards = farLod ? 4 : (simple ? 10 : 34);
        for (int k = 0; k < cards; ++k)
        {
            const uint32_t seed = 0x7b1e2d3fU + static_cast<uint32_t>(c) * 0x9e3779b9U +
                                  static_cast<uint32_t>(k) * 0x85ebca6bU + lodSeed;
            const float zc = 2.0f * hash01(seed ^ 0x11U) - 1.0f;
            const float ang = kTwoPi * hash01(seed ^ 0x22U);
            const float rr = std::sqrt(std::max(0.0f, 1.0f - zc * zc));
            const glm::vec3 d(rr * std::cos(ang), zc, rr * std::sin(ang));
            const float dist = clumps[c].radius * (0.22f + 0.88f * hash01(seed ^ 0x33U));
            const glm::vec3 pos = clumps[c].center + d * dist + glm::vec3(0.0f, 0.02f, 0.0f);
            const float size = clumps[c].radius *
                (farLod ? (0.26f + 0.20f * hash01(seed ^ 0x44U))
                        : (0.11f + 0.12f * hash01(seed ^ 0x44U)));
            // 卡片朝向随机化（整体仍偏外/偏上），避免叶团看起来像一层层水平搁板。
            const glm::vec3 rnd(hash01(seed ^ 0x55U) - 0.5f,
                                hash01(seed ^ 0x66U) - 0.5f,
                                hash01(seed ^ 0x77U) - 0.5f);
            const glm::vec3 face = glm::normalize(d * 0.65f + rnd * 1.15f +
                                                  glm::vec3(0.0f, 0.30f, 0.0f));
            addLeafCard(verts, indices, pos, size, face, clumps[c].center, seed,
                        clumps[c].shade);
        }
    }
    range.indexCount = static_cast<uint32_t>(indices.size()) - range.indexOffset;
}

// 树实例放置（global 格点 + 生态门）：一个 16 m 分块与远景 512 m 格共用同一份逻辑，
// 因此同一棵树在分块流送（近景 LOD0/1）与远景格（LOD2）里位置/形态/树型完全一致。
void generateTreesInRect(float minX, float minZ, float maxX, float maxZ, const Params& params,
                         const std::function<bool(float, float, float&)>& ground,
                         std::vector<Instance>& out)
{
    if (!ground || params.treeDensity <= 0.0001f)
        return;
    const int seed = params.seed;
    const float waterLevel = params.waterEnabled ? params.waterLevel : -1.0e9f;

    auto slopeAt = [&ground](float x, float z, float h, float& slopeRaw) -> bool
    {
        constexpr float e = 1.0f;
        float hx = 0.0f;
        float hz = 0.0f;
        if (!ground(x + e, z, hx) || !ground(x, z + e, hz))
            return false;
        const float dx = (hx - h) / e;
        const float dz = (hz - h) / e;
        const float inv = 1.0f / std::sqrt(dx * dx + 1.0f + dz * dz);
        slopeRaw = glm::clamp(1.0f - inv, 0.0f, 1.0f);
        return true;
    };

    // 树根按四向邻点取最低地面，再下沉一点：坡上的树干不会悬空。
    auto treeGround = [&](float x, float z, float& height) -> bool
    {
        if (!ground(x, z, height))
            return false;
        constexpr float r = 0.5f;
        const float offsets[4][2] = { { r, 0.0f }, { -r, 0.0f }, { 0.0f, r }, { 0.0f, -r } };
        for (const auto& offset : offsets)
        {
            float neighbour = 0.0f;
            if (ground(x + offset[0], z + offset[1], neighbour))
                height = std::min(height, neighbour);
        }
        height -= 0.06f;
        return true;
    };

    constexpr float kCandidateOversample = 6.0f;
    const float spacing = std::sqrt(1000.0f / (params.treeDensity * kCandidateOversample));
    const int ix0 = static_cast<int>(std::ceil(minX / spacing));
    const int ix1 = static_cast<int>(std::ceil(maxX / spacing)) - 1;
    const int iz0 = static_cast<int>(std::ceil(minZ / spacing));
    const int iz1 = static_cast<int>(std::ceil(maxZ / spacing)) - 1;

    for (int iz = iz0; iz <= iz1; ++iz)
    {
        for (int ix = ix0; ix <= ix1; ++ix)
        {
            const uint32_t h = cellSeed(seed, ix, iz, 0x9e3779b9U);
            const float x = (static_cast<float>(ix) + hash01(h ^ 0x3c6ef372U)) * spacing;
            const float z = (static_cast<float>(iz) + hash01(h ^ 0x5a17b1a3U)) * spacing;
            float height = 0.0f;
            if (!treeGround(x, z, height) || height < waterLevel + 0.10f)
                continue;
            float slopeRaw = 0.0f;
            if (!slopeAt(x, z, height, slopeRaw) || slopeRaw > 0.34f)
                continue;
            if (params.biomeWeight)
            {
                const float weight = params.biomeWeight(x, z, height, slopeRaw, true);
                if (weight <= 0.001f || hash01(h ^ 0x6b2f1e9aU) >= weight)
                    continue;
            }

            const float shape = hash01(h ^ 0x7f4a7c15U);
            const float scale = params.treeHeight * (0.68f + 0.70f * shape);
            const float tint = 0.78f + 0.34f * hash01(h ^ 0x94d049bbU);
            const float warmth = hash01(h ^ 0x6a09e667U);
            const float width = 0.84f + 0.32f * hash01(h ^ 0x52dce729U);
            const bool broadleaf = hash01(h ^ 0x0b5e5a7dU) < 0.38f;   // 独立盐值，避免与 x 抖动哈希相关

            Instance instance;
            instance.positionScale = glm::vec4(x, height, z, scale);
            instance.rotationTint = glm::vec4(
                kTwoPi * hash01(h ^ 0x1b56c4e9U), width,
                kTwoPi * hash01(h ^ 0x2545f491U), tint);
            const float cool = hash01(h ^ 0x3f84d5b5U);
            instance.color = glm::vec4(
                params.treeColor.r * tint * (0.82f + 0.26f * warmth),
                params.treeColor.g * tint * (0.90f + 0.14f * (1.0f - warmth)),
                params.treeColor.b * tint * (0.78f + 0.36f * cool),
                broadleaf ? 1.0f : 0.0f);
            out.push_back(instance);
        }
    }
}

} // namespace

bool buildMeshes(MeshSet& meshes, std::string* errorMessage)
{
    meshes = MeshSet{};
    for (uint32_t lod = 0; lod < kGrassLodCount; ++lod)
        buildGrassLod(meshes.grassVertices, meshes.grassIndices, lod, meshes.grassLods[lod]);
    for (uint32_t lod = 0; lod < kTreeLodCount; ++lod)
    {
        buildConiferLod(meshes.coniferVertices, meshes.coniferIndices, lod,
                        meshes.coniferLods[lod]);
        buildBroadleafLod(meshes.broadleafVertices, meshes.broadleafIndices, lod,
                          meshes.broadleafLods[lod]);
    }
    if (meshes.grassVertices.empty() || meshes.grassIndices.empty() ||
        meshes.coniferVertices.empty() || meshes.coniferIndices.empty() ||
        meshes.broadleafVertices.empty() || meshes.broadleafIndices.empty())
    {
        if (errorMessage)
            *errorMessage = "vegetation mesh generation produced empty geometry";
        return false;
    }
    return true;
}

void generateChunk(int chunkX, int chunkZ, const Params& params,
                   const std::function<bool(float, float, float&)>& ground,
                   bool wantGrass, bool wantTrees, ChunkData& out)
{
    out.grass.clear();
    out.trees.clear();
    if (!ground || (!wantGrass && !wantTrees))
        return;

    const int seed = params.seed;
    const float waterLevel = params.waterEnabled ? params.waterLevel : -1.0e9f;
    const float chunkMinX = static_cast<float>(chunkX) * kChunkSize;
    const float chunkMinZ = static_cast<float>(chunkZ) * kChunkSize;

    auto slopeAt = [&ground](float x, float z, float h, float& slopeRaw) -> bool
    {
        constexpr float e = 1.0f;
        float hx = 0.0f;
        float hz = 0.0f;
        if (!ground(x + e, z, hx) || !ground(x, z + e, hz))
            return false;
        const float dx = (hx - h) / e;
        const float dz = (hz - h) / e;
        const float inv = 1.0f / std::sqrt(dx * dx + 1.0f + dz * dz);
        slopeRaw = glm::clamp(1.0f - inv, 0.0f, 1.0f);
        return true;
    };

    if (wantGrass && params.grassDensity > 0.0001f)
    {
        // 生态门平均接受率约 0.35：候选格点加密，让最终密度贴近 grassDensity。
        constexpr float kCandidateOversample = 2.8f;
        const float spacing = 1.0f / std::sqrt(params.grassDensity * kCandidateOversample);
        const int ix0 = static_cast<int>(std::ceil(chunkMinX / spacing));
        const int ix1 = static_cast<int>(std::ceil((chunkMinX + kChunkSize) / spacing)) - 1;
        const int iz0 = static_cast<int>(std::ceil(chunkMinZ / spacing));
        const int iz1 = static_cast<int>(std::ceil((chunkMinZ + kChunkSize) / spacing)) - 1;
        for (int iz = iz0; iz <= iz1; ++iz)
        {
            for (int ix = ix0; ix <= ix1; ++ix)
            {
                const uint32_t h = cellSeed(seed, ix, iz, 0x51ed270bU);
                const float x = (static_cast<float>(ix) + hash01(h ^ 0x68bc21ebU)) * spacing;
                const float z = (static_cast<float>(iz) + hash01(h ^ 0x02e5be93U)) * spacing;
                float height = 0.0f;
                if (!ground(x, z, height) || height < waterLevel + 0.05f)
                    continue;
                float slopeRaw = 0.0f;
                if (!slopeAt(x, z, height, slopeRaw) || slopeRaw > 0.52f)
                    continue;
                float weight = 1.0f;
                if (params.biomeWeight)
                {
                    weight = params.biomeWeight(x, z, height, slopeRaw, false);
                    if (weight <= 0.001f || hash01(h ^ 0x4f1bbcdcU) >= weight)
                        continue;
                }

                const float shape = hash01(h ^ 0x7f4a7c15U);
                // 生态权重也调制草高：群落边缘/稀疏带更矮，成片核心更高。
                // 卡片簇是「整簇」高度（贴图里叶片画满格高），比旧几何叶片略放大 1.2x 保持草丛体量。
                const float scale = params.grassHeight * (0.60f + 0.96f * shape) *
                                    (0.84f + 0.36f * weight) * 1.20f;
                const float sink = 0.04f + 0.22f * scale * slopeRaw;
                const float tint = 0.78f + 0.34f * hash01(h ^ 0x94d049bbU);
                const float warmth = hash01(h ^ 0x2c1b3c6dU);
                const float width = 0.82f + 0.40f * hash01(h ^ 0x6b74b1d3U);

                Instance instance;
                instance.positionScale = glm::vec4(x, height - sink, z, scale);
                instance.rotationTint = glm::vec4(
                    kTwoPi * hash01(h ^ 0x1b56c4e9U), width,
                    kTwoPi * hash01(h ^ 0x2545f491U), tint);
                instance.color = glm::vec4(
                    params.grassColor.r * tint * (0.90f + 0.18f * warmth),
                    params.grassColor.g * tint * (0.92f + 0.12f * (1.0f - warmth)),
                    params.grassColor.b * tint, hash01(h ^ 0x1c9d4e35U));
                out.grass.push_back(instance);
            }
        }
    }

    if (wantTrees)
        generateTreesInRect(chunkMinX, chunkMinZ, chunkMinX + kChunkSize, chunkMinZ + kChunkSize,
                            params, ground, out.trees);

}

void generateFarTrees(float minX, float minZ, float maxX, float maxZ, const Params& params,
                      const std::function<bool(float, float, float&)>& ground,
                      std::vector<Instance>& out)
{
    out.clear();
    generateTreesInRect(minX, minZ, maxX, maxZ, params, ground, out);
}

} // namespace vegetation
