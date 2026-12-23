#include "VegetationPass.h"

#include "AssetPaths.h"
#include "RHI/GBuffer.h"
#include "RHI/Texture.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"
#include "Vegetation/VegetationGenerator.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <chrono>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <unordered_map>

#include <stb_image.h>

namespace
{
constexpr VkDeviceSize kGrassInstanceBytes =
    static_cast<VkDeviceSize>(vegetation::kMaxGrassInstances) *
    sizeof(vegetation::Instance);
constexpr VkDeviceSize kTreeInstanceBytes =
    static_cast<VkDeviceSize>(vegetation::kMaxTreeInstances) *
    sizeof(vegetation::Instance);

// 16m 分块流送：每帧时间预算（毫秒）与单帧硬上限，相机瞬移时把补建摊到多帧。
constexpr double kStreamBudgetMs = 1.5;
constexpr size_t kMaxChunksPerPrepare = 24;

// 远景树格（kFarTreeChunkSize 米）同时挂起的异步生成作业数。
constexpr size_t kMaxFarJobsInFlight = 8;

float smoothStep(float edge0, float edge1, float x)
{
    const float t = glm::clamp((x - edge0) / glm::max(edge1 - edge0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Mirrors terrainHash21 / terrainValueNoise / terrainFbm in shaders/mrt.frag
// so the scatter follows the same climate fields the terrain shader uses to
// paint the biome colours.
float terrainHash21(const glm::vec2& p)
{
    glm::vec2 q = glm::fract(p * glm::vec2(127.1f, 311.7f));
    q += glm::dot(q, glm::vec2(q.y, q.x) + 34.23f);
    return glm::fract(q.x * q.y);
}

float terrainValueNoise(const glm::vec2& p)
{
    const glm::vec2 i = glm::floor(p);
    const glm::vec2 f = glm::fract(p);
    const glm::vec2 u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    const float ha = terrainHash21(i) * 6.2831853f;
    const float hb = terrainHash21(i + glm::vec2(1.0f, 0.0f)) * 6.2831853f;
    const float hc = terrainHash21(i + glm::vec2(0.0f, 1.0f)) * 6.2831853f;
    const float hd = terrainHash21(i + glm::vec2(1.0f, 1.0f)) * 6.2831853f;
    const float a = std::cos(ha) * f.x + std::sin(ha) * f.y;
    const float b = std::cos(hb) * (f.x - 1.0f) + std::sin(hb) * f.y;
    const float c = std::cos(hc) * f.x + std::sin(hc) * (f.y - 1.0f);
    const float d = std::cos(hd) * (f.x - 1.0f) + std::sin(hd) * (f.y - 1.0f);
    const float n = glm::mix(glm::mix(a, b, u.x), glm::mix(c, d, u.x), u.y);
    return glm::clamp(0.567f + n * 0.95f, 0.0f, 1.0f);
}

float terrainFbm(const glm::vec2& p)
{
    const glm::vec2 r1(0.80f, 0.60f);
    const glm::vec2 r2(-0.60f, 0.80f);
    const glm::vec2 p1(glm::dot(p, r1), glm::dot(p, glm::vec2(-r1.y, r1.x)));
    const glm::vec2 p2(glm::dot(p, r2), glm::dot(p, glm::vec2(-r2.y, r2.x)));
    return 0.50f * terrainValueNoise(p) +
        0.30f * terrainValueNoise(p1 * 2.03f + glm::vec2(17.1f, 9.2f)) +
        0.20f * terrainValueNoise(p2 * 5.11f + glm::vec2(-7.7f, 23.4f));
}

// Same anchor/range as GeometrySystem::terrainShadingRange (private there):
// shoreline at the water level when it sits inside the heightfield.
void terrainShadingRangeLocal(const TerrainComponent& terrain, const EngineSettings& settings,
                              float& outMinY, float& outRange)
{
    float minY = terrain.config.baseHeight;
    float maxY = terrain.config.baseHeight + std::max(terrain.config.heightScale, 1e-4f);
    const terrain::HeightField* field = terrain.cpuHeightField.get();
    if (field != nullptr && field->maxValue > field->minValue)
    {
        minY = terrain.config.baseHeight + terrain.config.heightScale * field->minValue;
        maxY = terrain.config.baseHeight + terrain.config.heightScale * field->maxValue;
    }
    if (settings.waterEnabled && settings.waterLevel > minY + 0.05f &&
        settings.waterLevel < maxY - 0.5f)
    {
        minY = settings.waterLevel;
    }
    outMinY = minY;
    outRange = std::max(maxY - minY, 1e-4f);
}

// 生态密度：与 shaders/mrt.frag 用同一套气候/坡度/岩石/沙地/裸土掩码。
// 返回候选格点被接受的概率（0 = 这里不该长草/长树）。
float vegetationBiomeWeight(const glm::vec2& worldXZ, float height, float minY,
                            float heightRange, float slopeRaw, bool isTree)
{
    const float range = glm::max(heightRange, 1e-4f);
    const float hRaw = glm::clamp((height - minY) / range, 0.0f, 1.0f);

    const float climateMid = terrainFbm(worldXZ * 0.0047f + glm::vec2(-4.1f, 9.2f));
    const float climateMoist = terrainFbm(
        (worldXZ + (climateMid - 0.5f) * 1500.0f) * 0.0011f + glm::vec2(7.3f, -2.9f));
    const float climateFine = terrainFbm(
        (worldXZ + (climateMoist - 0.5f) * 420.0f + (climateMid - 0.5f) * 160.0f) * 0.0170f +
        glm::vec2(3.6f, 1.4f));
    const float wetness = climateMoist + (climateMid - 0.5f) * 0.30f +
        (climateFine - 0.5f) * 0.12f;
    const float beltWet = smoothStep(0.485f, 0.575f, wetness);
    const float beltDry = smoothStep(0.485f, 0.575f, 1.0f - wetness);
    const float altLow = 1.0f - smoothStep(0.40f, 0.66f, hRaw);

    const float breakLarge = terrainFbm(worldXZ * 0.043f + glm::vec2(4.3f, 1.7f)) - 0.5f;
    const float breakSmall = terrainFbm(worldXZ * 0.21f + glm::vec2(-2.9f, 6.1f)) - 0.5f;

    // 岩石 / 沙地 / 裸土（与地形着色同阈值），植被不长在这些地方。
    const float slopeRockW = smoothStep(0.075f, 0.25f, slopeRaw + breakSmall * 0.12f);
    const float highRockW = smoothStep(0.55f, 0.88f, hRaw + breakLarge * 0.15f) * 0.65f;
    const float outcropW = smoothStep(0.64f, 0.80f, climateFine * 0.55f + climateMid * 0.45f) *
        smoothStep(0.05f, 0.16f, slopeRaw + breakSmall * 0.06f) * 0.90f;
    const float rockW = glm::clamp(glm::max(glm::max(slopeRockW, highRockW), outcropW), 0.0f, 1.0f);
    const float sandTop = glm::clamp(glm::max(glm::min(range * 0.12f, 16.0f), range * 0.008f),
                                     0.12f, 16.0f);
    const float elevNoisy = hRaw * range + breakLarge * glm::min(8.0f, range * 0.018f) +
        breakSmall * 0.30f;
    const float sandW = 1.0f - smoothStep(sandTop * 0.25f, sandTop,
                                          elevNoisy + breakLarge * sandTop * 0.60f);
    const float dirtShare = smoothStep(0.56f, 0.72f,
        climateFine * 0.55f + climateMid * 0.45f + slopeRaw * 1.20f) *
        (1.0f - smoothStep(0.55f, 0.80f, hRaw));

    if (isTree)
    {
        // 森林：湿润带 + 低海拔 + 缓坡 + 林窗（climateFine 高的地方林冠更密）。
        const float canopy = smoothStep(0.30f, 0.62f, climateFine + breakLarge * 0.20f);
        const float bare = glm::clamp(glm::max(rockW, glm::max(sandW, dirtShare * 0.80f)), 0.0f, 1.0f);
        const float forest = beltWet * altLow * (1.0f - smoothStep(0.16f, 0.34f, slopeRaw)) *
            (1.0f - bare) * (0.42f + 0.88f * canopy);
        // 干旱带零星树，沿缓坡/沟谷成小群。
        const float scatter = beltDry * altLow * (1.0f - smoothStep(0.14f, 0.28f, slopeRaw)) *
            (1.0f - bare) * (0.05f + 0.30f * (1.0f - climateFine)) * 0.55f;
        // 高山林线：0.60~0.76 之间渐隐，雪线以上无树。
        const float treeline = 1.0f - smoothStep(0.60f, 0.76f, hRaw + breakLarge * 0.10f);
        return glm::clamp((forest + scatter) * treeline, 0.0f, 1.0f);
    }

    // 草：沙滩 / 岩面 / 裸土不长；雪线以上不长。
    if (sandW > 0.55f || rockW > 0.55f || dirtShare > 0.65f)
        return 0.0f;
    const float alpine = 1.0f - smoothStep(0.66f, 0.86f, hRaw + breakLarge * 0.12f);
    if (alpine <= 0.0f)
        return 0.0f;
    const float open = 1.0f - smoothStep(0.35f, 0.60f, glm::max(glm::max(rockW, sandW), dirtShare * 0.8f));
    // 成簇：细尺度噪声让草一丛丛地长，留出裸地/泥土间隙（不再是均匀铺满）。
    // 斑块：~12 m 尺度的成丛噪声 × 细气候 → 一片片草丛，中间露出裸土/碎草，
    // 不再均匀铺满。
    const float patch = terrainFbm(worldXZ * 0.085f + glm::vec2(13.7f, -6.1f));
    const float clump = smoothStep(0.34f, 0.58f, patch * 0.62f + climateFine * 0.38f);
    const float lush = glm::mix(0.55f, 1.0f, beltWet * (0.6f + 0.4f * climateFine));
    const float dryThin = glm::mix(1.0f, 0.32f, beltDry * (0.5f + 0.5f * (1.0f - climateFine)));
    return glm::clamp(open * alpine * clump * lush * dryThin, 0.0f, 1.0f);
}

// ---------------- 远景树广告牌 impostor 烘焙 ----------------
// 启动时把 LOD0 针叶/阔叶树网格正交投影光栅化到 2x1 图集（每格 256x256，RGBA8）：
// 树冠三角形用针叶/叶簇图集的 alpha 做 cutout，树干采样树皮；只烘焙颜色与覆盖率，
// 光照/雾/色调在 vegetation.frag 里按当前帧状态完成。这样中远景树用 2 个三角形的
// 朝向相机 quad 代替 50~90 个三角形的 LOD2/LOD3 网格。
struct ImpostorSourceAtlas
{
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
};

bool loadImpostorSource(const std::string& path, ImpostorSourceAtlas& out)
{
    int w = 0, h = 0, channels = 0;
    stbi_uc* data = stbi_load(path.c_str(), &w, &h, &channels, 4);
    if (data == nullptr || w <= 0 || h <= 0)
    {
        if (data != nullptr)
            stbi_image_free(data);
        return false;
    }
    out.width = w;
    out.height = h;
    out.rgba.assign(data, data + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    stbi_image_free(data);
    return true;
}

inline float impostorSrgbToLinear(float c)
{
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

inline uint8_t impostorLinearToSrgb8(float c)
{
    c = glm::clamp(c, 0.0f, 1.0f);
    const float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(glm::clamp(s, 0.0f, 1.0f) * 255.0f + 0.5f);
}

void sampleImpostorAtlas(const ImpostorSourceAtlas& atlas, float u, float v, float out[4])
{
    const int x = ((static_cast<int>(std::floor(u * atlas.width)) % atlas.width) + atlas.width) % atlas.width;
    const int y = ((static_cast<int>(std::floor(v * atlas.height)) % atlas.height) + atlas.height) % atlas.height;
    const uint8_t* p = atlas.rgba.data() + (static_cast<size_t>(y) * atlas.width + x) * 4u;
    for (int i = 0; i < 4; ++i)
        out[i] = static_cast<float>(p[i]) / 255.0f;
}

void rasterizeImpostorCell(const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices,
                           const vegetation::LodRange& range, bool broadleaf,
                           const ImpostorSourceAtlas& needle, const ImpostorSourceAtlas& leaf,
                           const ImpostorSourceAtlas& bark,
                           uint8_t* cellPixels, uint32_t cellSize)
{
    // 世界窗口（单位 = 实例高度 w）：y ∈ [0, 1.5]（含每株 0.80~1.24 的 stretch），x ∈ [-0.75, 0.75]。
    const float yMax = 1.5f;
    const float xHalf = 0.75f;
    const size_t pixelCount = static_cast<size_t>(cellSize) * cellSize;
    std::vector<float> depth(pixelCount, std::numeric_limits<float>::infinity());
    std::vector<uint8_t> coverage(pixelCount, 0u);
    for (uint32_t i = 0; i + 2 < range.indexCount; i += 3)
    {
        const Vertex& a = vertices[indices[range.indexOffset + i]];
        const Vertex& b = vertices[indices[range.indexOffset + i + 1]];
        const Vertex& c = vertices[indices[range.indexOffset + i + 2]];
        if (a.color.b > 0.5f && b.color.b > 0.5f && c.color.b > 0.5f)
            continue;   // 树脚接触阴影盘不进 impostor（广告牌不写接触阴影）
        auto toScreen = [&](const Vertex& v) -> glm::vec3
        {
            const float sx = (v.position.x + xHalf) / (2.0f * xHalf) * static_cast<float>(cellSize);
            const float sy = (yMax - v.position.y) / yMax * static_cast<float>(cellSize);
            return glm::vec3(sx, sy, v.position.z);
        };
        const glm::vec3 p0 = toScreen(a);
        const glm::vec3 p1 = toScreen(b);
        const glm::vec3 p2 = toScreen(c);
        const float area = (p1.x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (p1.y - p0.y);
        if (std::fabs(area) < 1e-6f)
            continue;
        const int minX = std::max(0, static_cast<int>(std::floor(std::min({ p0.x, p1.x, p2.x }))));
        const int maxX = std::min(static_cast<int>(cellSize) - 1, static_cast<int>(std::ceil(std::max({ p0.x, p1.x, p2.x }))));
        const int minY = std::max(0, static_cast<int>(std::floor(std::min({ p0.y, p1.y, p2.y }))));
        const int maxY = std::min(static_cast<int>(cellSize) - 1, static_cast<int>(std::ceil(std::max({ p0.y, p1.y, p2.y }))));
        for (int py = minY; py <= maxY; ++py)
        {
            for (int px = minX; px <= maxX; ++px)
            {
                const float fx = static_cast<float>(px) + 0.5f;
                const float fy = static_cast<float>(py) + 0.5f;
                const float w0 = ((p1.x - fx) * (p2.y - fy) - (p2.x - fx) * (p1.y - fy)) / area;
                const float w1 = ((p2.x - fx) * (p0.y - fy) - (p0.x - fx) * (p2.y - fy)) / area;
                const float w2 = 1.0f - w0 - w1;
                if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f)
                    continue;
                const float z = w0 * p0.z + w1 * p1.z + w2 * p2.z;
                const size_t pixel = static_cast<size_t>(py) * cellSize + static_cast<size_t>(px);
                if (z >= depth[pixel])
                    continue;
                const float canopy = w0 * a.color.r + w1 * b.color.r + w2 * c.color.r;
                const float shade = w0 * a.color.g + w1 * b.color.g + w2 * c.color.g;
                const float disc = w0 * a.color.b + w1 * b.color.b + w2 * c.color.b;
                if (disc > 0.5f)
                    continue;
                const float u = w0 * a.uv.x + w1 * b.uv.x + w2 * c.uv.x;
                const float v = w0 * a.uv.y + w1 * b.uv.y + w2 * c.uv.y;
                const float localY = w0 * a.position.y + w1 * b.position.y + w2 * c.position.y;
                const float ny = w0 * a.normal.y + w1 * b.normal.y + w2 * c.normal.y;
                const float up = glm::clamp(ny * 0.5f + 0.5f, 0.0f, 1.0f);
                float sample[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                float lr = 0.0f, lg = 0.0f, lb = 0.0f;
                if (canopy > 0.5f)
                {
                    sampleImpostorAtlas(broadleaf ? leaf : needle, u, v, sample);
                    if (sample[3] < (broadleaf ? 0.32f : 0.30f))
                        continue;
                    const float sh = broadleaf
                        ? glm::mix(0.42f, 1.08f, glm::clamp(shade, 0.0f, 1.0f))
                        : glm::mix(0.34f, 1.08f, glm::clamp(shade, 0.0f, 1.0f));
                    const float factor = sh * glm::mix(0.60f, 1.05f, up);
                    lr = impostorSrgbToLinear(sample[0]) * factor;
                    lg = impostorSrgbToLinear(sample[1]) * factor;
                    lb = impostorSrgbToLinear(sample[2]) * factor;
                }
                else
                {
                    sampleImpostorAtlas(bark, u * 2.0f, localY * 5.0f, sample);
                    const float foot = glm::mix(0.55f, 1.0f, glm::smoothstep(0.0f, 0.22f, localY));
                    const float lit = (0.78f + 0.28f * up) * foot;
                    lr = impostorSrgbToLinear(sample[0]) * 1.000f * lit;
                    lg = impostorSrgbToLinear(sample[1]) * 0.836f * lit;
                    lb = impostorSrgbToLinear(sample[2]) * 0.716f * lit;
                }
                uint8_t* dst = cellPixels + pixel * 4u;
                dst[0] = impostorLinearToSrgb8(lr);
                dst[1] = impostorLinearToSrgb8(lg);
                dst[2] = impostorLinearToSrgb8(lb);
                dst[3] = 255u;
                depth[pixel] = z;
                coverage[pixel] = 1u;
            }
        }
    }
    // 透明像素颜色扩散：给 alpha=0 的像素填邻近颜色，避免线性过滤/mip 时边缘发黑。
    std::vector<uint8_t> filled(coverage);
    for (int pass = 0; pass < 6; ++pass)
    {
        bool changed = false;
        for (uint32_t py = 0; py < cellSize; ++py)
        {
            for (uint32_t px = 0; px < cellSize; ++px)
            {
                const size_t pixel = static_cast<size_t>(py) * cellSize + px;
                if (coverage[pixel])
                    continue;
                int count = 0;
                int sr = 0, sg = 0, sb = 0;
                for (int dy = -1; dy <= 1; ++dy)
                {
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        const int nx = static_cast<int>(px) + dx;
                        const int nyp = static_cast<int>(py) + dy;
                        if (nx < 0 || nyp < 0 || nx >= static_cast<int>(cellSize) || nyp >= static_cast<int>(cellSize))
                            continue;
                        const size_t np = static_cast<size_t>(nyp) * cellSize + static_cast<size_t>(nx);
                        if (!coverage[np])
                            continue;
                        sr += cellPixels[np * 4u + 0];
                        sg += cellPixels[np * 4u + 1];
                        sb += cellPixels[np * 4u + 2];
                        ++count;
                    }
                }
                if (count > 0)
                {
                    cellPixels[pixel * 4u + 0] = static_cast<uint8_t>(sr / count);
                    cellPixels[pixel * 4u + 1] = static_cast<uint8_t>(sg / count);
                    cellPixels[pixel * 4u + 2] = static_cast<uint8_t>(sb / count);
                    filled[pixel] = 1u;
                    changed = true;
                }
            }
        }
        coverage.swap(filled);
        if (!changed)
            break;
    }
}

bool bakeTreeImpostorAtlas(const vegetation::MeshSet& meshes, const std::string& directory,
                           std::vector<uint8_t>& outPixels, uint32_t& outSize)
{
    ImpostorSourceAtlas needle, leaf, bark;
    if (!loadImpostorSource(directory + "needle_atlas.png", needle) ||
        !loadImpostorSource(directory + "leaf_atlas.png", leaf) ||
        !loadImpostorSource(directory + "bark_albedo.png", bark))
        return false;
    if (meshes.coniferLods[0].indexCount == 0 || meshes.broadleafLods[0].indexCount == 0)
        return false;
    const uint32_t cell = 256;
    const uint32_t size = cell * 2;
    std::vector<uint8_t> cellConifer(static_cast<size_t>(cell) * cell * 4u, 0u);
    std::vector<uint8_t> cellBroadleaf(static_cast<size_t>(cell) * cell * 4u, 0u);
    rasterizeImpostorCell(meshes.coniferVertices, meshes.coniferIndices, meshes.coniferLods[0], false,
                          needle, leaf, bark, cellConifer.data(), cell);
    rasterizeImpostorCell(meshes.broadleafVertices, meshes.broadleafIndices, meshes.broadleafLods[0], true,
                          needle, leaf, bark, cellBroadleaf.data(), cell);
    outPixels.assign(static_cast<size_t>(size) * size * 4u, 0u);
    for (uint32_t y = 0; y < cell; ++y)
    {
        std::memcpy(outPixels.data() + (static_cast<size_t>(y) * size) * 4u,
                    cellConifer.data() + static_cast<size_t>(y) * cell * 4u, cell * 4u);
        std::memcpy(outPixels.data() + (static_cast<size_t>(y) * size + cell) * 4u,
                    cellBroadleaf.data() + static_cast<size_t>(y) * cell * 4u, cell * 4u);
    }
    outSize = size;
    return true;
}

bool sameParams(const vegetation::Params& a, const vegetation::Params& b)
{
    return a.grassDensity == b.grassDensity &&
           a.grassDistance == b.grassDistance &&
           a.grassMaxDistance == b.grassMaxDistance &&
           a.grassHeight == b.grassHeight &&
           a.treeDensity == b.treeDensity &&
           a.treeDistance == b.treeDistance &&
           a.treeBillboardDistance == b.treeBillboardDistance &&
           a.treeHeight == b.treeHeight &&
           a.windStrength == b.windStrength &&
           a.seed == b.seed &&
           a.grassColor == b.grassColor &&
           a.treeColor == b.treeColor &&
           a.trunkColor == b.trunkColor &&
           a.waterEnabled == b.waterEnabled &&
           a.waterLevel == b.waterLevel;
}

struct VegetationShadowPushConstantData
{
    alignas(16) glm::mat4 lightViewProjection{ 1.0f };
    alignas(16) glm::vec4 timeWind{ 0.0f };       // x=time, y=wind, z=mode
    alignas(16) glm::vec4 textureParams{ 0.0f };  // x=1：植被贴图已就绪（alpha cutout）
};
static_assert(sizeof(VegetationShadowPushConstantData) == 96,
              "vegetation shadow push constants must stay tightly packed");

uint64_t terrainSignature(const entt::registry& registry)
{
    uint64_t signature = 1469598103934665603ull;
    auto mix = [&signature](uint64_t value)
    {
        signature ^= value + 0x9e3779b97f4a7c15ull + (signature << 6) + (signature >> 2);
    };
    auto view = registry.view<TerrainComponent>();
    for (const entt::entity entity : view)
    {
        const TerrainComponent& terrain = view.get<TerrainComponent>(entity);
        mix(terrain.revision);
        mix(static_cast<uint64_t>(terrain.generated ? 1u : 0u));
        // 浮动原点 rebase（相机快速远移）或编辑器移动地形会改 WorldTransform：
        // 高度采样器缓存的世界矩阵、近景块与远景格的 world 坐标都跟着地面平移，
        // 不进签名就会在 rebase 后保留旧坐标的植被 —— 地形在走、草树留在原地/悬空。
        if (const WorldTransformComponent* world =
                registry.try_get<WorldTransformComponent>(entity))
        {
            const glm::mat4& matrix = world->matrix;
            for (int column = 0; column < 4; ++column)
            {
                for (int row = 0; row < 4; ++row)
                {
                    uint32_t bits = 0u;
                    const float value = matrix[column][row];
                    std::memcpy(&bits, &value, sizeof(bits));
                    mix(static_cast<uint64_t>(bits));
                }
            }
        }
    }
    return signature;
}


uint64_t chunkKey(int32_t cx, int32_t cz)
{
    return (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) |
        static_cast<uint32_t>(cz);
}

int32_t chunkKeyX(uint64_t key)
{
    return static_cast<int32_t>(static_cast<uint32_t>(key >> 32));
}

int32_t chunkKeyZ(uint64_t key)
{
    return static_cast<int32_t>(static_cast<uint32_t>(key & 0xFFFFFFFFull));
}

struct FrustumPlanes
{
    glm::vec4 planes[6];
};

// 与 SubMeshCuller（SubMeshCulling.cpp）同一套 Vulkan [0,1] 深度口径：
// near = row2，far = row3 - row2，其余 row3 ± row0/row1。
FrustumPlanes makeFrustum(const glm::mat4& viewProjection)
{
    const glm::vec4 row0(viewProjection[0][0], viewProjection[1][0], viewProjection[2][0], viewProjection[3][0]);
    const glm::vec4 row1(viewProjection[0][1], viewProjection[1][1], viewProjection[2][1], viewProjection[3][1]);
    const glm::vec4 row2(viewProjection[0][2], viewProjection[1][2], viewProjection[2][2], viewProjection[3][2]);
    const glm::vec4 row3(viewProjection[0][3], viewProjection[1][3], viewProjection[2][3], viewProjection[3][3]);

    FrustumPlanes frustum{};
    frustum.planes[0] = row3 + row0;
    frustum.planes[1] = row3 - row0;
    frustum.planes[2] = row3 + row1;
    frustum.planes[3] = row3 - row1;
    frustum.planes[4] = row2;
    frustum.planes[5] = row3 - row2;
    return frustum;
}

bool sphereVisible(const FrustumPlanes& frustum, const glm::vec3& center, float radius)
{
    for (const glm::vec4& plane : frustum.planes)
    {
        if (plane.x * center.x + plane.y * center.y + plane.z * center.z + plane.w < -radius)
            return false;
    }
    return true;
}

void computeChunkBounds(const vegetation::ChunkData& data, glm::vec3& outCenter,
                        float& outRadius, bool& outHasBounds)
{
    glm::vec3 lo(std::numeric_limits<float>::max());
    glm::vec3 hi(std::numeric_limits<float>::lowest());
    bool any = false;
    auto expand = [&](const vegetation::Instance& instance, float horizontal, float top)
    {
        const glm::vec3 p(instance.positionScale.x, instance.positionScale.y, instance.positionScale.z);
        const float s = instance.positionScale.w;
        const float extent = horizontal * s + 0.5f;
        lo = glm::min(lo, glm::vec3(p.x - extent, p.y - 0.5f, p.z - extent));
        hi = glm::max(hi, glm::vec3(p.x + extent, p.y + s * top, p.z + extent));
        any = true;
    };
    for (const vegetation::Instance& grass : data.grass)
        expand(grass, 0.75f, 1.15f);
    for (const vegetation::Instance& tree : data.trees)
        expand(tree, 0.65f, 1.35f);

    outHasBounds = any;
    if (!any)
    {
        outCenter = glm::vec3(0.0f);
        outRadius = 0.0f;
        return;
    }
    outCenter = (lo + hi) * 0.5f;
    outRadius = glm::length(hi - lo) * 0.5f + 0.5f;
}

float chunkNearestDistance(const glm::vec3& cameraPosition, int32_t cx, int32_t cz)
{
    const float chunkSize = vegetation::kChunkSize;
    const float centerX = (static_cast<float>(cx) + 0.5f) * chunkSize;
    const float centerZ = (static_cast<float>(cz) + 0.5f) * chunkSize;
    const float dx = glm::max(glm::abs(cameraPosition.x - centerX) - chunkSize * 0.5f, 0.0f);
    const float dz = glm::max(glm::abs(cameraPosition.z - centerZ) - chunkSize * 0.5f, 0.0f);
    return std::sqrt(dx * dx + dz * dz);
}

bool sameMat4(const glm::mat4& a, const glm::mat4& b)
{
    return std::memcmp(&a, &b, sizeof(glm::mat4)) == 0;
}

uint64_t heightCellKey(int32_t x, int32_t z)
{
    return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) |
        static_cast<uint32_t>(z);
}

} // namespace

void VegetationHeightSampler::build(const entt::registry& registry)
{
    auto built = std::make_shared<Index>();
    auto view = registry.view<TerrainComponent, WorldTransformComponent>();
    built->surfaces.reserve(view.size_hint());
    for (const entt::entity entity : view)
    {
        const TerrainComponent& terrain = view.get<TerrainComponent>(entity);
        const WorldTransformComponent& world = view.get<WorldTransformComponent>(entity);
        if (!terrain.generated || terrain.generating || !terrain.cpuHeightField ||
            !world.valid)
            continue;
        const terrain::HeightField& field = *terrain.cpuHeightField;
        if (field.width < 2u || field.height < 2u ||
            field.sizeX <= 0.0f || field.sizeZ <= 0.0f)
            continue;

        Surface surface;
        surface.world = world.matrix;
        surface.inverse = glm::inverse(world.matrix);
        surface.halfX = field.sizeX * 0.5f;
        surface.halfZ = field.sizeZ * 0.5f;
        const float radiusX = surface.halfX * glm::length(glm::vec3(world.matrix[0]));
        const float radiusZ = surface.halfZ * glm::length(glm::vec3(world.matrix[2]));
        surface.boundRadius = std::sqrt(radiusX * radiusX + radiusZ * radiusZ) + 0.01f;
        surface.center = glm::vec3(world.matrix[3]);
        surface.field = &field;
        built->surfaces.push_back(surface);
    }

    // 按 32m 世界网格建一份粗索引，查询时只检查覆盖该格的 1~4 个 chunk。
    for (uint32_t i = 0; i < static_cast<uint32_t>(built->surfaces.size()); ++i)
    {
        const Surface& surface = built->surfaces[i];
        const int32_t minX = static_cast<int32_t>(std::floor(
            (surface.center.x - surface.boundRadius) / kCellSize));
        const int32_t maxX = static_cast<int32_t>(std::floor(
            (surface.center.x + surface.boundRadius) / kCellSize));
        const int32_t minZ = static_cast<int32_t>(std::floor(
            (surface.center.z - surface.boundRadius) / kCellSize));
        const int32_t maxZ = static_cast<int32_t>(std::floor(
            (surface.center.z + surface.boundRadius) / kCellSize));
        for (int32_t z = minZ; z <= maxZ; ++z)
            for (int32_t x = minX; x <= maxX; ++x)
                built->cells[heightCellKey(x, z)].push_back(i);
    }
    index = std::move(built);
}

bool VegetationHeightSampler::sample(float worldX, float worldZ, float& outHeight) const
{
    if (!index)
        return false;
    const int32_t cellX = static_cast<int32_t>(std::floor(worldX / kCellSize));
    const int32_t cellZ = static_cast<int32_t>(std::floor(worldZ / kCellSize));
    const auto it = index->cells.find(heightCellKey(cellX, cellZ));
    if (it == index->cells.end())
        return false;

    bool found = false;
    for (const uint32_t i : it->second)
    {
        const Surface& surface = index->surfaces[i];
        if (std::abs(worldX - surface.center.x) > surface.boundRadius ||
            std::abs(worldZ - surface.center.z) > surface.boundRadius)
            continue;

        const glm::vec3 local = glm::vec3(surface.inverse *
            glm::vec4(worldX, 0.0f, worldZ, 1.0f));
        if (!std::isfinite(local.x) || !std::isfinite(local.z) ||
            local.x < -surface.halfX || local.x > surface.halfX ||
            local.z < -surface.halfZ || local.z > surface.halfZ)
            continue;

        const float localHeight = surface.field->worldHeightAt(local.x, local.z);
        const glm::vec3 worldPoint = glm::vec3(surface.world *
            glm::vec4(local.x, localHeight, local.z, 1.0f));
        if (!std::isfinite(worldPoint.y))
            continue;
        if (!found || worldPoint.y > outHeight)
        {
            found = true;
            outHeight = worldPoint.y;
        }
    }
    return found;
}

VegetationPass::VegetationPass(Device& device, RenderGraph& graph,
                               RenderResources& resources,
                               VkDescriptorSetLayout globalSetLayout,
                               VkFormat depthFormat, Scene* scene,
                               DescriptorManager* descriptorManager, VkCommandPool commandPool)
    : device(device), renderGraph(graph), resources(resources), scene(scene),
      globalSetLayout(globalSetLayout), depthFormat(depthFormat),
      descriptorManager(descriptorManager), commandPool(commandPool)
{
    grassPack.reserve(vegetation::kMaxGrassInstances);
    treePack.reserve(vegetation::kMaxTreeInstances);
}

VegetationPass::~VegetationPass()
{
    // 异步远景作业可能仍在采样地形/写结果：先等它们结束再销毁缓冲。
    waitFarJobs();
    shadowPipeline.reset();
    vegetationPipeline.reset();
    destroyTextures();
    if (shadowPipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), shadowPipelineLayout, nullptr);
        shadowPipelineLayout = VK_NULL_HANDLE;
    }
    if (pipelineLayout != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(device.getDevice(), pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    destroyBuffers();
}

void VegetationPass::init()
{
    createBuffers();
    createTextures();
    createTextureSet();
    createPipeline();
    createShadowPipeline();
}

void VegetationPass::createTextures()
{
    vegetationTexturesReady = false;
    if (commandPool == VK_NULL_HANDLE || descriptorManager == nullptr)
        return;

    const std::string directory = std::string(TINY_RESOURCE_DIR) + "Texture/Vegetation/";
    try
    {
        // 图集用普通 mip 链（tileableMips=false），避免相邻格在低 mip 互相串色。
        leafAtlasTexture = std::make_unique<Texture>(device, directory + "leaf_atlas.png",
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
        needleAtlasTexture = std::make_unique<Texture>(device, directory + "needle_atlas.png",
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
        barkTexture = std::make_unique<Texture>(device, directory + "bark_albedo.png",
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, true);
        grassAtlasTexture = std::make_unique<Texture>(device, directory + "grass_atlas.png",
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
        vegetationTexturesReady = true;
    }
    catch (const std::exception& error)
    {
        std::cout << "[Vegetation] texture load failed, procedural fallback: "
                  << error.what() << "\n";
        leafAtlasTexture.reset();
        needleAtlasTexture.reset();
        barkTexture.reset();
        grassAtlasTexture.reset();
    }

    if (vegetationTexturesReady)
    {
        try
        {
            std::vector<uint8_t> impostorPixels;
            uint32_t impostorSize = 0;
            if (bakeTreeImpostorAtlas(meshes, directory, impostorPixels, impostorSize))
            {
                impostorAtlasTexture = std::make_unique<Texture>(device, impostorPixels.data(),
                    impostorSize, impostorSize, VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
                impostorAtlasReady = true;
            }
        }
        catch (const std::exception& error)
        {
            std::cout << "[Vegetation] impostor bake failed: " << error.what() << "\n";
            impostorAtlasTexture.reset();
            impostorAtlasReady = false;
        }
    }
    if (!vegetationTexturesReady)
    {
        // 1x1 白色占位：描述符集合始终有效；着色器在 textureParams.x=0 时不会采样。
        static const uint8_t white[4] = { 255, 255, 255, 255 };
        leafAtlasTexture = std::make_unique<Texture>(device, white, 1, 1,
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
        needleAtlasTexture = std::make_unique<Texture>(device, white, 1, 1,
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
        barkTexture = std::make_unique<Texture>(device, white, 1, 1,
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
        grassAtlasTexture = std::make_unique<Texture>(device, white, 1, 1,
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
    }
    if (impostorAtlasTexture == nullptr)
    {
        static const uint8_t white[4] = { 255, 255, 255, 255 };
        impostorAtlasTexture = std::make_unique<Texture>(device, white, 1, 1,
            VK_FORMAT_R8G8B8A8_SRGB, commandPool, false, false);
        impostorAtlasReady = false;
    }

    std::cout << "[Vegetation] textures | leaf_atlas=" << (vegetationTexturesReady ? "external" : "fallback")
              << " needle_atlas=" << (vegetationTexturesReady ? "external" : "fallback")
              << " bark=" << (vegetationTexturesReady ? "external" : "fallback")
              << " grass_atlas=" << (vegetationTexturesReady ? "external" : "fallback")
              << " impostor=" << (impostorAtlasReady ? "baked" : "fallback") << "\n";
}

void VegetationPass::createTextureSet()
{
    if (descriptorManager == nullptr)
        return;

    VkDescriptorSetLayoutBinding bindings[5]{};
    for (uint32_t i = 0; i < 5; ++i)
    {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    textureSetLayout = descriptorManager->createSetLayout(
        std::vector<VkDescriptorSetLayoutBinding>(std::begin(bindings), std::end(bindings)));
    textureSet = descriptorManager->allocateSet(textureSetLayout);

    if (leafAtlasTexture == nullptr || needleAtlasTexture == nullptr || barkTexture == nullptr ||
        grassAtlasTexture == nullptr || impostorAtlasTexture == nullptr)
        return;

    const VkDescriptorImageInfo infos[5] = {
        { leafAtlasTexture->getSampler(), leafAtlasTexture->getView(),
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { needleAtlasTexture->getSampler(), needleAtlasTexture->getView(),
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { barkTexture->getSampler(), barkTexture->getView(),
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { grassAtlasTexture->getSampler(), grassAtlasTexture->getView(),
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { impostorAtlasTexture->getSampler(), impostorAtlasTexture->getView(),
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    std::vector<VkWriteDescriptorSet> writes(5);
    for (uint32_t i = 0; i < 5; ++i)
    {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = textureSet;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &infos[i];
    }
    descriptorManager->writeSet(textureSet, writes);
}

void VegetationPass::destroyTextures()
{
    leafAtlasTexture.reset();
    needleAtlasTexture.reset();
    barkTexture.reset();
    grassAtlasTexture.reset();
    impostorAtlasTexture.reset();
    impostorAtlasReady = false;
    if (textureSetLayout != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorSetLayout(device.getDevice(), textureSetLayout, nullptr);
        textureSetLayout = VK_NULL_HANDLE;
    }
    textureSet = VK_NULL_HANDLE;
    vegetationTexturesReady = false;
}

void VegetationPass::createHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                      const char* name, GpuBuffer& out)
{
    if (size == 0)
        throw std::runtime_error("VegetationPass: refusing to create an empty buffer");

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = usage;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                      VMA_ALLOCATION_CREATE_MAPPED_BIT | tiny_vmaNameFlag();
    allocInfo.pUserData = const_cast<char*>(name);

    VmaAllocationInfo allocationInfo{};
    if (vmaCreateBuffer(device.getVmaAllocator(), &bufferInfo, &allocInfo,
                        &out.buffer, &out.allocation, &allocationInfo) != VK_SUCCESS)
        throw std::runtime_error(std::string("VegetationPass: buffer creation failed: ") + name);
    out.mapped = allocationInfo.pMappedData;
    out.size = size;
    if (out.mapped == nullptr)
        throw std::runtime_error(std::string("VegetationPass: buffer not mapped: ") + name);
}

void VegetationPass::createBuffers()
{
    std::string error;
    if (!vegetation::buildMeshes(meshes, &error))
        throw std::runtime_error("VegetationPass: " + error);

    auto uploadVertices = [this](const std::vector<Vertex>& vertices, const char* name,
                                 GpuBuffer& out)
    {
        createHostBuffer(static_cast<VkDeviceSize>(vertices.size()) * sizeof(Vertex),
                         VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, name, out);
        std::memcpy(out.mapped, vertices.data(), vertices.size() * sizeof(Vertex));
    };
    auto uploadIndices = [this](const std::vector<uint32_t>& indices, const char* name,
                                GpuBuffer& out)
    {
        createHostBuffer(static_cast<VkDeviceSize>(indices.size()) * sizeof(uint32_t),
                         VK_BUFFER_USAGE_INDEX_BUFFER_BIT, name, out);
        std::memcpy(out.mapped, indices.data(), indices.size() * sizeof(uint32_t));
    };

    uploadVertices(meshes.grassVertices, "Vegetation.GrassVertices", grassVertexBuffer);
    uploadIndices(meshes.grassIndices, "Vegetation.GrassIndices", grassIndexBuffer);
    uploadVertices(meshes.coniferVertices, "Vegetation.ConiferVertices", coniferVertexBuffer);
    uploadIndices(meshes.coniferIndices, "Vegetation.ConiferIndices", coniferIndexBuffer);
    uploadVertices(meshes.broadleafVertices, "Vegetation.BroadleafVertices", broadleafVertexBuffer);
    uploadIndices(meshes.broadleafIndices, "Vegetation.BroadleafIndices", broadleafIndexBuffer);

    static const char* const grassNames[kFramesInFlight] = {
        "Vegetation.GrassInstances.Frame0", "Vegetation.GrassInstances.Frame1"
    };
    static const char* const treeNames[kFramesInFlight] = {
        "Vegetation.TreeInstances.Frame0", "Vegetation.TreeInstances.Frame1"
    };
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        createHostBuffer(kGrassInstanceBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                         grassNames[frame], grassInstanceBuffers[frame]);
        createHostBuffer(kTreeInstanceBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                         treeNames[frame], treeInstanceBuffers[frame]);
    }
    createHostBuffer(static_cast<VkDeviceSize>(vegetation::kMaxFarTreeInstances) *
                         sizeof(vegetation::Instance),
                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, "Vegetation.FarTreeInstances",
                     farTreeInstanceBuffer);
    // 广告牌 quad 索引：corner 0=(0,0) 1=(1,0) 2=(0,1) 3=(1,1)。
    static const uint32_t billboardIndices[6] = { 0, 1, 2, 2, 1, 3 };
    createHostBuffer(sizeof(billboardIndices), VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                     "Vegetation.BillboardIndices", billboardIndexBuffer);
    std::memcpy(billboardIndexBuffer.mapped, billboardIndices, sizeof(billboardIndices));

    std::cout << "[Vegetation] meshes | grassVerts=" << meshes.grassVertices.size()
              << " grassIndices=" << meshes.grassIndices.size()
              << " coniferVerts=" << meshes.coniferVertices.size()
              << " coniferIndices=" << meshes.coniferIndices.size()
              << " broadleafVerts=" << meshes.broadleafVertices.size()
              << " broadleafIndices=" << meshes.broadleafIndices.size()
              << " grassLods=" << vegetation::kGrassLodCount
              << " treeLods=" << vegetation::kTreeLodCount
              << " maxGrass=" << vegetation::kMaxGrassInstances
              << " maxTrees=" << vegetation::kMaxTreeInstances
              << " maxFarTrees=" << vegetation::kMaxFarTreeInstances << "\n";
    for (uint32_t lod = 0; lod < vegetation::kTreeLodCount; ++lod)
        std::cout << "[Vegetation] treeLod " << lod
                  << " | coniferTris=" << (meshes.coniferLods[lod].indexCount / 3u)
                  << " broadleafTris=" << (meshes.broadleafLods[lod].indexCount / 3u) << "\n";
}

void VegetationPass::destroyBuffers()
{
    auto destroy = [this](GpuBuffer& buffer)
    {
        if (buffer.buffer != VK_NULL_HANDLE)
            vmaDestroyBuffer(device.getVmaAllocator(), buffer.buffer, buffer.allocation);
        buffer = {};
    };
    destroy(grassVertexBuffer);
    destroy(grassIndexBuffer);
    destroy(coniferVertexBuffer);
    destroy(coniferIndexBuffer);
    destroy(broadleafVertexBuffer);
    destroy(broadleafIndexBuffer);
    for (uint32_t frame = 0; frame < kFramesInFlight; ++frame)
    {
        destroy(grassInstanceBuffers[frame]);
        destroy(treeInstanceBuffers[frame]);
    }
    destroy(farTreeInstanceBuffer);
    destroy(billboardIndexBuffer);
}

void VegetationPass::createPipeline()
{
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(VegetationPushConstantData);

    const VkDescriptorSetLayout setLayouts[2] = { globalSetLayout, textureSetLayout };
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = textureSetLayout != VK_NULL_HANDLE ? 2u : 1u;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(device.getDevice(), &layoutInfo, nullptr,
                               &pipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("VegetationPass: pipeline layout creation failed");

    VkVertexInputBindingDescription bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].stride = sizeof(Vertex);
    bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    bindings[1].binding = 1;
    bindings[1].stride = sizeof(vegetation::Instance);
    bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

    VkVertexInputAttributeDescription attributes[7]{};
    attributes[0] = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, position)) };
    attributes[1] = { 1, 0, VK_FORMAT_R32G32B32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, color)) };
    attributes[2] = { 2, 0, VK_FORMAT_R32G32B32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, normal)) };
    attributes[3] = { 3, 0, VK_FORMAT_R32G32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, uv)) };
    attributes[4] = { 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, positionScale)) };
    attributes[5] = { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, rotationTint)) };
    attributes[6] = { 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, color)) };

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, WIDTH, HEIGHT);
    config.pipelineLayout = pipelineLayout;
    config.colorAttachmentFormats = {
        GBufferFormat::Position, GBufferFormat::Normal,
        GBufferFormat::Albedo, GBufferFormat::Pbr,
        GBufferFormat::Velocity
    };
    config.depthAttachmentFormat = depthFormat;
    config.bindingDescriptions.assign(std::begin(bindings), std::end(bindings));
    config.attributeDescriptions.assign(std::begin(attributes), std::end(attributes));

    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    attachment.blendEnable = VK_FALSE;
    config.colorBlendAttachments.assign(5, attachment);
    config.colorBlendInfo.attachmentCount = 5;
    config.colorBlendInfo.pAttachments = config.colorBlendAttachments.data();

    // 植被必须遮挡后面的几何，也参与深度测试；草叶是锥形真几何不需要 alpha test。
    config.depthStencilInfo.depthTestEnable = VK_TRUE;
    config.depthStencilInfo.depthWriteEnable = VK_TRUE;
    config.depthStencilInfo.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    config.rasterizationInfo.cullMode = VK_CULL_MODE_NONE;

    vegetationPipeline = std::make_unique<Pipeline>(
        device, TINY_SHADER_DIR "vegetation.vert.spv",
        TINY_SHADER_DIR "vegetation.frag.spv", config);
}

void VegetationPass::createShadowPipeline()
{
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(VegetationShadowPushConstantData);

    // 阴影只用自己的贴图集合（set 0）：alpha cutout 需要叶簇/针叶图集。
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = textureSetLayout != VK_NULL_HANDLE ? 1u : 0u;
    layoutInfo.pSetLayouts = &textureSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(device.getDevice(), &layoutInfo, nullptr,
                               &shadowPipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("VegetationPass: shadow pipeline layout creation failed");

    VkVertexInputBindingDescription bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].stride = sizeof(Vertex);
    bindings[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    bindings[1].binding = 1;
    bindings[1].stride = sizeof(vegetation::Instance);
    bindings[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

    // 阴影消费位置 + color（树冠/受风权重）+ uv（贴图 alpha cutout）+ 实例变换与树类型。
    VkVertexInputAttributeDescription attributes[6]{};
    attributes[0] = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, position)) };
    attributes[1] = { 1, 0, VK_FORMAT_R32G32B32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, color)) };
    attributes[2] = { 3, 0, VK_FORMAT_R32G32_SFLOAT,
                      static_cast<uint32_t>(offsetof(Vertex, uv)) };
    attributes[3] = { 4, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, positionScale)) };
    attributes[4] = { 5, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, rotationTint)) };
    attributes[5] = { 6, 1, VK_FORMAT_R32G32B32A32_SFLOAT,
                      static_cast<uint32_t>(offsetof(vegetation::Instance, color)) };

    PipelineConfigInfo config{};
    Pipeline::defaultPipelineConfigInfo(config, 2048, 2048);
    config.pipelineLayout = shadowPipelineLayout;
    config.colorAttachmentFormats.clear();
    config.colorBlendAttachments.clear();
    config.colorBlendInfo.attachmentCount = 0;
    config.colorBlendInfo.pAttachments = nullptr;
    config.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
    config.depthStencilInfo.depthTestEnable = VK_TRUE;
    config.depthStencilInfo.depthWriteEnable = VK_TRUE;
    config.depthStencilInfo.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    config.rasterizationInfo.cullMode = VK_CULL_MODE_NONE;
    config.rasterizationInfo.depthBiasEnable = VK_FALSE;
    config.bindingDescriptions.assign(std::begin(bindings), std::end(bindings));
    config.attributeDescriptions.assign(std::begin(attributes), std::end(attributes));

    shadowPipeline = std::make_unique<Pipeline>(
        device, TINY_SHADER_DIR "vegetation_shadow.vert.spv",
        TINY_SHADER_DIR "vegetation_shadow.frag.spv", config);
}

void VegetationPass::updateStreaming(FrameInfo& frameInfo, const glm::vec3& cameraPosition,
                                     const vegetation::Params& params,
                                     const VegetationHeightSampler& sampler)
{
    (void)frameInfo;
    const float grassR = params.grassDensity > 0.0001f ? glm::max(params.grassDistance, 0.0f) : 0.0f;
    const float treeR = params.treeDensity > 0.0001f ? glm::max(params.treeDistance, 0.0f) : 0.0f;
    const float maxR = glm::max(grassR, treeR);

    if (maxR <= 0.01f)
    {
        if (!chunks.empty())
        {
            chunks.clear();
            drawStateValid = false;
        }
        return;
    }

    const float chunkSize = vegetation::kChunkSize;
    const int32_t cx0 = static_cast<int32_t>(std::floor((cameraPosition.x - maxR) / chunkSize));
    const int32_t cx1 = static_cast<int32_t>(std::floor((cameraPosition.x + maxR) / chunkSize));
    const int32_t cz0 = static_cast<int32_t>(std::floor((cameraPosition.z - maxR) / chunkSize));
    const int32_t cz1 = static_cast<int32_t>(std::floor((cameraPosition.z + maxR) / chunkSize));

    struct Job
    {
        int32_t cx = 0;
        int32_t cz = 0;
        float distance = 0.0f;
        bool needGrass = false;
    };
    std::vector<Job> jobs;
    for (int32_t cz = cz0; cz <= cz1; ++cz)
    {
        for (int32_t cx = cx0; cx <= cx1; ++cx)
        {
            const float nearest = chunkNearestDistance(cameraPosition, cx, cz);
            if (nearest > maxR)
                continue;
            const bool needGrass = grassR > 0.01f && nearest <= grassR;
            const auto it = chunks.find(chunkKey(cx, cz));
            const bool missing = it == chunks.end();
            const bool upgrade = !missing && needGrass && !it->second.hasGrass;
            if (missing || upgrade)
                jobs.push_back(Job{ cx, cz, nearest, needGrass });
        }
    }

    bool removed = false;
    const float keepR = maxR + chunkSize * 2.0f;
    for (auto it = chunks.begin(); it != chunks.end();)
    {
        const float nearest = chunkNearestDistance(cameraPosition, chunkKeyX(it->first),
                                                   chunkKeyZ(it->first));
        if (nearest > keepR)
        {
            it = chunks.erase(it);
            removed = true;
        }
        else
        {
            ++it;
        }
    }
    if (removed)
        drawStateValid = false;

    if (jobs.empty())
        return;

    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b)
    {
        return a.distance < b.distance;
    });

    if (sampler.empty())
        return;

    // 按时间预算补块（不再固定每帧 6 块）：先补最近的 1 块，再用预算控制在
    // 剩余时间内能补多少块——相机瞬移时补块摊到多帧，避免单帧卡顿。
    const auto startTime = std::chrono::steady_clock::now();
    size_t prepared = 0;
    for (const Job& job : jobs)
    {
        if (prepared >= kMaxChunksPerPrepare)
            break;
        if (prepared > 0)
        {
            const double elapsed = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - startTime).count();
            if (elapsed >= kStreamBudgetMs)
                break;
        }
        vegetation::ChunkData data;
        vegetation::generateChunk(job.cx, job.cz, params,
            [&sampler, this](float x, float z, float& height)
            {
                if (!sampler.sample(x, z, height))
                    return false;
                return !pond::insidePond(pondBasins, x, z, height);
            },
            job.needGrass, treeR > 0.01f, data);

        Chunk chunk;
        chunk.data = std::move(data);
        chunk.hasGrass = job.needGrass;
        computeChunkBounds(chunk.data, chunk.center, chunk.radius, chunk.hasBounds);
        chunks[chunkKey(job.cx, job.cz)] = std::move(chunk);
        drawStateValid = false;
        ++prepared;
    }
}

void VegetationPass::buildDrawState(FrameInfo& frameInfo, const glm::vec3& cameraPosition,
                                    const vegetation::Params& params)
{
    for (uint32_t lod = 0; lod < vegetation::kGrassLodCount; ++lod)
        grassTemp[lod].clear();
    for (uint32_t lod = 0; lod < vegetation::kTreeLodCount; ++lod)
    {
        coniferTemp[lod].clear();
        broadleafTemp[lod].clear();
    }
    grassPack.clear();
    treePack.clear();
    for (uint32_t lod = 0; lod < vegetation::kGrassLodCount; ++lod)
        grassGroups[lod] = {};
    for (uint32_t lod = 0; lod < vegetation::kTreeLodCount; ++lod)
    {
        coniferGroups[lod] = {};
        broadleafGroups[lod] = {};
    }
    farConiferDraws.clear();
    farBroadleafDraws.clear();

    const float grassR = params.grassDensity > 0.0001f ? params.grassDistance : 0.0f;
    const float treeR = params.treeDensity > 0.0001f ? params.treeDistance : 0.0f;
    // 草：LOD 分档仍按 grassDistance，但实际只绘制到 grassCut（grassMaxDistance 硬上限）。
    const float grassCut = params.grassMaxDistance > 0.01f
        ? std::min(grassR, params.grassMaxDistance) : grassR;
    grassFadeRadius = grassCut;
    const float grassR2 = grassCut * grassCut;
    // 树：3D 网格只画到 nearTreeRadius（treeBillboardDistance），之外全由远景格广告牌接管。
    const float nearTreeR = params.treeBillboardDistance > 0.01f
        ? std::min(treeR, params.treeBillboardDistance) : treeR;
    nearTreeRadius = nearTreeR;
    const float treeR2 = nearTreeR * nearTreeR;
    const float grassLod0 = vegetation::grassLod0Distance(grassR);
    const float grassLod1 = vegetation::grassLod1Distance(grassR);
    const float treeLod0 = vegetation::treeLod0Distance(treeR);
    const FrustumPlanes frustum = makeFrustum(frameInfo.projectionMatrix * frameInfo.viewMatrix);

    for (const auto& entry : chunks)
    {
        const Chunk& chunk = entry.second;

        // 草：整块做视锥剔除（球体），再按距离分 LOD + 远环按实例哈希稀疏。
        if (chunk.hasGrass && grassR > 0.01f && !chunk.data.grass.empty())
        {
            const bool visible = !chunk.hasBounds ||
                sphereVisible(frustum, chunk.center, chunk.radius);
            if (visible)
            {
                for (const vegetation::Instance& instance : chunk.data.grass)
                {
                    const float dx = instance.positionScale.x - cameraPosition.x;
                    const float dz = instance.positionScale.z - cameraPosition.z;
                    const float d2 = dx * dx + dz * dz;
                    if (d2 > grassR2)
                        continue;
                    const float d = std::sqrt(d2);
                    uint32_t lod = 0;
                    if (d >= grassLod1)
                        lod = vegetation::kGrassLodCount - 1;
                    else if (d >= grassLod0)
                        lod = 1;
                    if (lod == vegetation::kGrassLodCount - 1)
                    {
                        // color.a 是稳定的实例哈希 [0,1]：远景只保留哈希落在
                        // 保留率以内的实例，同一棵草不会随相机移动忽隐忽现。
                        const float keep = vegetation::grassFarKeep(d, grassR);
                        if (instance.color.a >= keep)
                            continue;
                    }
                    grassTemp[lod].push_back(instance);
                }
            }
        }

        // 树：数量少（半径内几百棵），只按距离筛选/分 LOD，不做分块视锥剔除，
        // 以免视锥外但树影落在画面里的树被剔掉。
        if (treeR > 0.01f && !chunk.data.trees.empty())
        {
            for (const vegetation::Instance& instance : chunk.data.trees)
            {
                const float dx = instance.positionScale.x - cameraPosition.x;
                const float dz = instance.positionScale.z - cameraPosition.z;
                const float d2 = dx * dx + dz * dz;
                if (d2 > treeR2 || d2 < 2.25f) // < 1.5 m 不画，避免树穿镜头
                    continue;
                const float d = std::sqrt(d2);
                const uint32_t lod = d < treeLod0 ? 0u : 1u;
                // 单株视锥剔除（球体）：树冠半径按实例高度保守放大。
                const float trunkH = instance.positionScale.w;
                const glm::vec3 treeCenter(instance.positionScale.x,
                                           instance.positionScale.y + trunkH * 0.55f,
                                           instance.positionScale.z);
                if (!sphereVisible(frustum, treeCenter, trunkH * 0.72f))
                    continue;
                if (instance.color.a >= 0.5f)
                    broadleafTemp[lod].push_back(instance);
                else
                    coniferTemp[lod].push_back(instance);
            }
        }
    }
    // 远景格（kFarTreeChunkSize 米）：全部树实例常驻静态缓冲，整格视锥剔除后以广告牌提交
    // （每格每类 1 个 draw）。落在 nearTreeRadius 内的实例由顶点着色器折叠，与近景分块
    // 3D 树（d2 <= nearTreeR2）精确互补，不重不漏。
    if (treeR > 0.01f)
    {
        for (const auto& entry : farCells)
        {
            const FarCell& cell = entry.second;
            if (!sphereVisible(frustum, cell.center, cell.radius))
                continue;
            if (cell.coniferCount > 0)
                farConiferDraws.push_back(
                    FarCellDraw{ cell.coniferFirst, cell.coniferCount, vegetation::kTreeFarLod });
            if (cell.broadleafCount > 0)
                farBroadleafDraws.push_back(
                    FarCellDraw{ cell.broadleafFirst, cell.broadleafCount, vegetation::kTreeFarLod });
        }
    }


    // 打包：草的实例按 LOD 从近到远排；树按（LOD, 类型）排成
    // [针叶0][阔叶0][针叶1][阔叶1]，各 draw 用 firstInstance 取自己的区间。
    uint32_t grassRemaining = vegetation::kMaxGrassInstances;
    for (uint32_t lod = 0; lod < vegetation::kGrassLodCount; ++lod)
    {
        const uint32_t available = static_cast<uint32_t>(grassTemp[lod].size());
        const uint32_t take = std::min(available, grassRemaining);
        grassGroups[lod].first = static_cast<uint32_t>(grassPack.size());
        grassGroups[lod].count = take;
        grassPack.insert(grassPack.end(), grassTemp[lod].begin(),
                         grassTemp[lod].begin() + take);
        grassRemaining -= take;
    }
    grassTotal = static_cast<uint32_t>(grassPack.size());

    uint32_t treeRemaining = vegetation::kMaxTreeInstances;
    for (uint32_t lod = 0; lod < vegetation::kTreeLodCount; ++lod)
    {
        const uint32_t coniferAvailable = static_cast<uint32_t>(coniferTemp[lod].size());
        const uint32_t coniferTake = std::min(coniferAvailable, treeRemaining);
        coniferGroups[lod].first = static_cast<uint32_t>(treePack.size());
        coniferGroups[lod].count = coniferTake;
        treePack.insert(treePack.end(), coniferTemp[lod].begin(),
                        coniferTemp[lod].begin() + coniferTake);
        treeRemaining -= coniferTake;

        const uint32_t broadleafAvailable = static_cast<uint32_t>(broadleafTemp[lod].size());
        const uint32_t broadleafTake = std::min(broadleafAvailable, treeRemaining);
        broadleafGroups[lod].first = static_cast<uint32_t>(treePack.size());
        broadleafGroups[lod].count = broadleafTake;
        treePack.insert(treePack.end(), broadleafTemp[lod].begin(),
                        broadleafTemp[lod].begin() + broadleafTake);
        treeRemaining -= broadleafTake;
    }
    coniferTotal = 0;
    broadleafTotal = 0;
    for (uint32_t lod = 0; lod < vegetation::kTreeLodCount; ++lod)
    {
        coniferTotal += coniferGroups[lod].count;
        broadleafTotal += broadleafGroups[lod].count;
    }

    const uint32_t grassCount = grassTotal;
    const uint32_t treeCount = coniferTotal + broadleafTotal;
    const uint32_t chunkCount = static_cast<uint32_t>(chunks.size());
    const uint32_t farCellsCount = static_cast<uint32_t>(farCells.size());
    const uint32_t farDrawsCount =
        static_cast<uint32_t>(farConiferDraws.size() + farBroadleafDraws.size());

    // 诊断：绘制构成（草 / 近景树各 LOD / 远景树各 LOD 的实例数与三角形数），仅变化时打印。
    uint64_t grassTris = 0;
    uint64_t nearTris = 0;
    uint64_t farTris = 0;
    uint32_t nearLod0 = 0;
    uint32_t nearLod1 = 0;
    uint32_t farLod2 = 0;
    uint32_t farLod3 = 0;
    for (uint32_t lod = 0; lod < vegetation::kGrassLodCount; ++lod)
        grassTris += static_cast<uint64_t>(grassGroups[lod].count) *
            (meshes.grassLods[lod].indexCount / 3u);
    for (uint32_t lod = 0; lod < vegetation::kTreeLodCount; ++lod)
    {
        nearTris += static_cast<uint64_t>(coniferGroups[lod].count) *
                        (meshes.coniferLods[lod].indexCount / 3u) +
            static_cast<uint64_t>(broadleafGroups[lod].count) *
                (meshes.broadleafLods[lod].indexCount / 3u);
        if (lod == 0)
            nearLod0 += coniferGroups[lod].count + broadleafGroups[lod].count;
        else
            nearLod1 += coniferGroups[lod].count + broadleafGroups[lod].count;
    }
    for (const FarCellDraw& d : farConiferDraws)
    {
        farTris += static_cast<uint64_t>(d.count) * 2ull;
        farLod2 += d.count;
    }
    for (const FarCellDraw& d : farBroadleafDraws)
    {
        farTris += static_cast<uint64_t>(d.count) * 2ull;
        farLod2 += d.count;
    }
    const uint64_t drawMix = static_cast<uint64_t>(nearLod0) * 1000003ull +
        static_cast<uint64_t>(nearLod1) * 10007ull + static_cast<uint64_t>(farLod2) * 1009ull +
        static_cast<uint64_t>(farLod3) * 101ull + grassTris + nearTris + farTris;
    if (drawMix != lastLoggedDrawMix)
    {
        std::cout << "[Vegetation] drawmix | grassInst=" << grassCount
                  << " grassTris=" << grassTris
                  << " nearLod0=" << nearLod0 << " nearLod1=" << nearLod1
                  << " nearTris=" << nearTris
                  << " farBillboards=" << farLod2
                  << " farTris=" << farTris << "\n";
        lastLoggedDrawMix = drawMix;
    }
    if (grassCount != lastLoggedGrass || treeCount != lastLoggedTrees ||
        chunkCount != lastLoggedChunks || farCellsCount != lastLoggedFarCells)
    {
        std::cout << "[Vegetation] placed | grass=" << grassCount
                  << " trees=" << treeCount
                  << " farTrees=" << farTreeCount
                  << " farCells=" << farCellsCount
                  << " farDraws=" << farDrawsCount
                  << " grassRadius=" << params.grassDistance
                  << " grassFade=" << grassCut
                  << " treeRadius=" << params.treeDistance
                  << " nearTreeRadius=" << nearTreeR
                  << " seed=" << params.seed
                  << " chunks=" << chunkCount << "\n";
        lastLoggedGrass = grassCount;
        lastLoggedTrees = treeCount;
        lastLoggedChunks = chunkCount;
        lastLoggedFarCells = farCellsCount;
    }
    if (grassCount >= vegetation::kMaxGrassInstances)
        std::cout << "[Vegetation] warning: grass instance cap reached ("
                  << vegetation::kMaxGrassInstances << ")\n";
    if (treeCount >= vegetation::kMaxTreeInstances)
        std::cout << "[Vegetation] warning: tree instance cap reached ("
                  << vegetation::kMaxTreeInstances << ")\n";
    ++packRevision;
}

void VegetationPass::uploadInstances(uint32_t frame)
{
    if (frame >= kFramesInFlight)
        return;
    // 实例缓冲只有打包内容变化（packRevision）时才需要重新上传。
    if (uploadedRevision[frame] == packRevision)
        return;

    if (!grassPack.empty())
    {
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(grassPack.size()) *
                                   sizeof(vegetation::Instance);
        std::memcpy(grassInstanceBuffers[frame].mapped, grassPack.data(), bytes);
        vmaFlushAllocation(device.getVmaAllocator(), grassInstanceBuffers[frame].allocation,
                           0, bytes);
    }
    if (!treePack.empty())
    {
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(treePack.size()) *
                                   sizeof(vegetation::Instance);
        std::memcpy(treeInstanceBuffers[frame].mapped, treePack.data(), bytes);
        vmaFlushAllocation(device.getVmaAllocator(), treeInstanceBuffers[frame].allocation,
                           0, bytes);
    }
    uploadedRevision[frame] = packRevision;
}

void VegetationPass::waitFarJobs()
{
    for (FarCellJob& job : farJobs)
    {
        if (!job.handle.valid())
            continue;
        try
        {
            job.handle.wait();
        }
        catch (const std::exception& error)
        {
            std::cout << "[Vegetation] far tree job failed: " << error.what() << "\n";
        }
    }
    farJobs.clear();
}

void VegetationPass::resetFarCells()
{
    if (farTreeCount > 0 || !farCells.empty())
        vkDeviceWaitIdle(device.getDevice());
    farCells.clear();
    farQueue.clear();
    farQueueHead = 0;
    farGridBuilt = false;
    farTreeCount = 0;
    farCapLogged = false;
    farConiferDraws.clear();
    farBroadleafDraws.clear();
    ++farGeneration;
}

void VegetationPass::buildFarQueue(const glm::vec3& cameraPosition)
{
    farQueue.clear();
    farQueueHead = 0;
    farGridBuilt = true;
    if (heightSampler.empty())
        return;

    float minX = std::numeric_limits<float>::max();
    float minZ = std::numeric_limits<float>::max();
    float maxX = std::numeric_limits<float>::lowest();
    float maxZ = std::numeric_limits<float>::lowest();
    for (const VegetationHeightSampler::Surface& surface : heightSampler.index->surfaces)
    {
        minX = std::min(minX, surface.center.x - surface.boundRadius);
        maxX = std::max(maxX, surface.center.x + surface.boundRadius);
        minZ = std::min(minZ, surface.center.z - surface.boundRadius);
        maxZ = std::max(maxZ, surface.center.z + surface.boundRadius);
    }

    const float size = vegetation::kFarTreeChunkSize;
    const int32_t cx0 = static_cast<int32_t>(std::floor(minX / size));
    const int32_t cx1 = static_cast<int32_t>(std::floor(maxX / size));
    const int32_t cz0 = static_cast<int32_t>(std::floor(minZ / size));
    const int32_t cz1 = static_cast<int32_t>(std::floor(maxZ / size));

    struct CellRef
    {
        int32_t cx = 0;
        int32_t cz = 0;
        float dist2 = 0.0f;
    };
    std::vector<CellRef> refs;
    refs.reserve(static_cast<size_t>(cx1 - cx0 + 1) * static_cast<size_t>(cz1 - cz0 + 1));
    for (int32_t cz = cz0; cz <= cz1; ++cz)
    {
        for (int32_t cx = cx0; cx <= cx1; ++cx)
        {
            const float centerX = (static_cast<float>(cx) + 0.5f) * size;
            const float centerZ = (static_cast<float>(cz) + 0.5f) * size;
            const float dx = centerX - cameraPosition.x;
            const float dz = centerZ - cameraPosition.z;
            refs.push_back(CellRef{ cx, cz, dx * dx + dz * dz });
        }
    }
    std::sort(refs.begin(), refs.end(), [](const CellRef& a, const CellRef& b)
    {
        return a.dist2 < b.dist2;
    });
    farQueue.reserve(refs.size());
    for (const CellRef& ref : refs)
        farQueue.push_back(chunkKey(ref.cx, ref.cz));
}

void VegetationPass::commitFarCell(int32_t cx, int32_t cz,
                                   std::vector<vegetation::Instance>&& trees)
{
    if (trees.empty())
        return;
    const uint32_t capacity = vegetation::kMaxFarTreeInstances;
    if (farTreeCount + static_cast<uint32_t>(trees.size()) > capacity)
    {
        if (!farCapLogged)
        {
            std::cout << "[Vegetation] warning: far tree instance cap reached ("
                      << capacity << ")\n";
            farCapLogged = true;
        }
        return;
    }

    FarCell cell;
    glm::vec3 lo(std::numeric_limits<float>::max());
    glm::vec3 hi(std::numeric_limits<float>::lowest());
    auto* mapped = static_cast<vegetation::Instance*>(farTreeInstanceBuffer.mapped);
    uint32_t cursor = farTreeCount;
    auto expand = [&](const vegetation::Instance& instance)
    {
        const float s = instance.positionScale.w;
        const glm::vec3 p(instance.positionScale.x, instance.positionScale.y,
                          instance.positionScale.z);
        // 广告牌顶部 = p.y + 1.5*s（treeH），底部裙边 = p.y - 0.65*1.5*s = p.y - 0.975*s。
        lo = glm::min(lo, glm::vec3(p.x - 0.65f * s, p.y - 1.0f * s, p.z - 0.65f * s));
        hi = glm::max(hi, glm::vec3(p.x + 0.65f * s, p.y + 1.5f * s, p.z + 0.65f * s));
    };

    // 先针叶后阔叶：静态格按格 draw，每格两类各一个区间。
    cell.coniferFirst = cursor;
    for (const vegetation::Instance& instance : trees)
    {
        if (instance.color.a >= 0.5f)
            continue;
        mapped[cursor++] = instance;
        expand(instance);
    }
    cell.coniferCount = cursor - cell.coniferFirst;
    cell.broadleafFirst = cursor;
    for (const vegetation::Instance& instance : trees)
    {
        if (instance.color.a < 0.5f)
            continue;
        mapped[cursor++] = instance;
        expand(instance);
    }
    cell.broadleafCount = cursor - cell.broadleafFirst;

    const VkDeviceSize offsetBytes =
        static_cast<VkDeviceSize>(farTreeCount) * sizeof(vegetation::Instance);
    const VkDeviceSize bytes =
        static_cast<VkDeviceSize>(cursor - farTreeCount) * sizeof(vegetation::Instance);
    vmaFlushAllocation(device.getVmaAllocator(), farTreeInstanceBuffer.allocation,
                       offsetBytes, bytes);
    farTreeCount = cursor;
    cell.center = (lo + hi) * 0.5f;
    cell.radius = glm::length(hi - lo) * 0.5f + 1.0f;
    cell.trees = std::move(trees);
    farCells[chunkKey(cx, cz)] = std::move(cell);
    drawStateValid = false;
}

void VegetationPass::updateFarCells(FrameInfo& frameInfo, const glm::vec3& cameraPosition,
                                    const vegetation::Params& params)
{
    (void)frameInfo;
    // 回收已完成的作业：先收集全部完成项，再一次性等待 GPU 空闲后写入远景实例缓冲。
    // （farTreeInstanceBuffer 被前几帧的 draw 直接引用，host 写入前必须确认 GPU 已不再读取。）
    struct CompletedFarCell
    {
        int32_t cx = 0;
        int32_t cz = 0;
        std::vector<vegetation::Instance> trees;
    };
    std::vector<CompletedFarCell> completed;
    for (size_t i = 0; i < farJobs.size();)
    {
        FarCellJob& job = farJobs[i];
        if (!job.handle.isComplete())
        {
            ++i;
            continue;
        }
        try
        {
            job.handle.wait();
        }
        catch (const std::exception& error)
        {
            std::cout << "[Vegetation] far tree job failed: " << error.what() << "\n";
        }
        if (job.generation == farGeneration && job.result != nullptr)
            completed.push_back(CompletedFarCell{job.cx, job.cz, std::move(*job.result)});
        farJobs.erase(farJobs.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (!completed.empty())
    {
        vkDeviceWaitIdle(device.getDevice());
        for (CompletedFarCell& cell : completed)
            commitFarCell(cell.cx, cell.cz, std::move(cell.trees));
    }

    const bool wantTrees = params.treeDensity > 0.0001f && !heightSampler.empty();
    if (!wantTrees)
        return;
    if (farTreeCount >= vegetation::kMaxFarTreeInstances)
        return;
    if (!farGridBuilt)
        buildFarQueue(cameraPosition);
    if (farQueueHead >= farQueue.size())
        return;

    JobSystem* jobSystem = scene != nullptr ? scene->getJobSystem() : nullptr;
    while (farJobs.size() < kMaxFarJobsInFlight && farQueueHead < farQueue.size())
    {
        const uint64_t key = farQueue[farQueueHead++];
        const int32_t cx = chunkKeyX(key);
        const int32_t cz = chunkKeyZ(key);
        if (jobSystem == nullptr)
        {
            // 没有线程池（自检/无 JobSystem 的调用方）：每帧同步生成一格。
            const float size = vegetation::kFarTreeChunkSize;
            const float minX = static_cast<float>(cx) * size;
            const float minZ = static_cast<float>(cz) * size;
            std::vector<vegetation::Instance> trees;
            vegetation::generateFarTrees(minX, minZ, minX + size, minZ + size, params,
                [this](float x, float z, float& height)
                {
                    return sampleVegetationGround(x, z, height);
                },
                trees);
            vkDeviceWaitIdle(device.getDevice());
            commitFarCell(cx, cz, std::move(trees));
            return;
        }
        FarCellJob job;
        job.cx = cx;
        job.cz = cz;
        job.generation = farGeneration;
        job.result = std::make_shared<std::vector<vegetation::Instance>>();
        const VegetationHeightSampler samplerCopy = heightSampler;
        const std::vector<pond::Basin> basinsCopy = pondBasins;
        const vegetation::Params paramsCopy = params;
        auto result = job.result;
        // 作业只读共享采样器索引、写自己的 result，不触碰 this。
        job.handle = jobSystem->submit([samplerCopy, basinsCopy, paramsCopy, result, cx, cz]()
        {
            const float size = vegetation::kFarTreeChunkSize;
            const float minX = static_cast<float>(cx) * size;
            const float minZ = static_cast<float>(cz) * size;
            result->reserve(2048);
            vegetation::generateFarTrees(minX, minZ, minX + size, minZ + size, paramsCopy,
                [&samplerCopy, &basinsCopy](float x, float z, float& height)
                {
                    return samplerCopy.sample(x, z, height) &&
                        !pond::insidePond(basinsCopy, x, z, height);
                },
                *result);
        });
        farJobs.push_back(std::move(job));
    }
}

void VegetationPass::prepareFrame(FrameInfo& frameInfo, const glm::vec3& cameraPosition,
                                  uint32_t frame)
{
    if (scene == nullptr || frame >= kFramesInFlight)
        return;
    // 同帧内 prepareShadow 与 record 都会走到这里，只准备一次。
    if (preparedFrameValid && preparedFrame == frameInfo.frameNumber)
        return;

    vegetation::Params params;
    params.grassDensity = frameInfo.settings.vegetationGrassDensity;
    params.grassDistance = frameInfo.settings.vegetationGrassDistance;
    params.grassMaxDistance = frameInfo.settings.vegetationGrassMaxDistance;
    params.grassHeight = frameInfo.settings.vegetationGrassHeight;
    params.treeDensity = frameInfo.settings.vegetationTreeDensity;
    params.treeDistance = frameInfo.settings.vegetationTreeDistance;
    params.treeBillboardDistance = frameInfo.settings.vegetationTreeBillboardDistance;
    params.treeHeight = frameInfo.settings.vegetationTreeHeight;
    params.windStrength = frameInfo.settings.vegetationWindStrength;
    params.seed = frameInfo.settings.vegetationSeed;
    params.grassColor = frameInfo.settings.vegetationGrassColor;
    params.treeColor = frameInfo.settings.vegetationTreeColor;
    params.trunkColor = frameInfo.settings.vegetationTrunkColor;
    params.waterEnabled = frameInfo.settings.waterEnabled;
    params.waterLevel = frameInfo.settings.waterLevel;

    // 生态门：用与地形着色同一套气候/坡度场决定哪里长草、哪里成林。
    auto terrainView = frameInfo.registry.view<TerrainComponent>();
    for (const entt::entity entity : terrainView)
    {
        float minY = 0.0f;
        float range = 1.0f;
        terrainShadingRangeLocal(terrainView.get<TerrainComponent>(entity),
                                 frameInfo.settings, minY, range);
        params.biomeWeight = [minY, range](float x, float z, float height, float slopeRaw,
                                           bool isTree) -> float
        {
            return vegetationBiomeWeight(glm::vec2(x, z), height, minY, range, slopeRaw, isTree);
        };
        break;
    }

    const uint64_t signature = terrainSignature(frameInfo.registry);
    const bool paramsChanged = !paramsValid || !sameParams(params, lastParams);
    const bool terrainChanged = !hasTerrainSignature || signature != lastTerrainSignature;
    if (paramsChanged || terrainChanged)
    {
        // 植被参数或地形变了：作废近景分块/远景格/采样器，并等异步远景作业收尾。
        waitFarJobs();
        resetFarCells();
        chunks.clear();
        drawStateValid = false;
        if (terrainChanged)
        {
            heightSampler = VegetationHeightSampler{};
            heightSamplerValid = false;
            // 决策 247：rebase 平移了整个地形，必须重建采样器/分块/远景格，否则植被留在旧世界坐标与地形分离。
            if (hasTerrainSignature)
            {
                ++terrainReloadCount;
                std::cout << "[Vegetation] terrain moved | rebuild sampler/chunks/far cells | count="
                          << terrainReloadCount << std::endl;
            }
            else
            {
                // 首帧：相机出生点可能在阈值外、初始化前就会 rebase 一次，记下基线避免守卫误报。
                terrainReloadBaseline = scene != nullptr ? scene->getOriginRebaseCount() : 0u;
            }
        }
        lastParams = params;
        paramsValid = true;
        lastTerrainSignature = signature;
        hasTerrainSignature = true;
    }

    if (!heightSamplerValid)
    {
        // 首帧或地形变化后建一次高度采样器缓存，之后复用（旧实现每帧重建约 14 ms）。
        heightSampler.build(frameInfo.registry);
        heightSamplerValid = true;
        // F6-09：顺便算出当前地形的池塘盆地，让草/树/远林避开水面。
        pondBasins.clear();
        if (frameInfo.settings.pondsEnabled && !heightSampler.empty())
        {
            pond::Params pondParams;
            pondParams.count = std::max(frameInfo.settings.pondsCount, 0);
            pondParams.minRadius = std::max(frameInfo.settings.pondsMinRadius, 1.0f);
            pondParams.maxRadius = std::max(frameInfo.settings.pondsMaxRadius, pondParams.minRadius);
            pondParams.maxDepth = std::max(frameInfo.settings.pondsMaxDepth, 0.5f);
            pondParams.seed = frameInfo.settings.pondsSeed;
            pondParams.waterLevel = frameInfo.settings.waterLevel;
            glm::vec4 bounds(1e30f, 1e30f, -1e30f, -1e30f);
            for (const auto& surface : heightSampler.index->surfaces)
            {
                bounds.x = std::min(bounds.x, surface.center.x - surface.boundRadius);
                bounds.y = std::min(bounds.y, surface.center.z - surface.boundRadius);
                bounds.z = std::max(bounds.z, surface.center.x + surface.boundRadius);
                bounds.w = std::max(bounds.w, surface.center.z + surface.boundRadius);
            }
            pondParams.bounds = bounds;
            pond::findBasins(pondParams, [this](float wx, float wz, float& h)
            {
                return heightSampler.sample(wx, wz, h);
            }, pondBasins);
        }
    }

    updateStreaming(frameInfo, cameraPosition, params, heightSampler);
    updateFarCells(frameInfo, cameraPosition, params);

    const bool cameraMoved = !hasLastCamera ||
        !sameMat4(frameInfo.viewMatrix, lastViewMatrix) ||
        !sameMat4(frameInfo.projectionMatrix, lastProjectionMatrix);
    if (!drawStateValid || cameraMoved)
    {
        buildDrawState(frameInfo, cameraPosition, params);
        drawStateValid = true;
        lastCameraPosition = cameraPosition;
        lastViewMatrix = frameInfo.viewMatrix;
        lastProjectionMatrix = frameInfo.projectionMatrix;
        hasLastCamera = true;
    }

    uploadInstances(frame);
    preparedFrame = frameInfo.frameNumber;
    preparedFrameValid = true;
}

bool VegetationPass::sampleVegetationGround(float x, float z, float& height) const
{
    if (!heightSampler.sample(x, z, height))
        return false;
    return !pond::insidePond(pondBasins, x, z, height);
}

void VegetationPass::prepareShadow(FrameInfo& frameInfo, uint32_t frame)
{
    if (!frameInfo.settings.vegetationEnabled || frame >= kFramesInFlight)
        return;
    const glm::vec3 cameraPosition = frameInfo.cameraTransform != nullptr
        ? frameInfo.cameraTransform->getTranslation()
        : glm::vec3(glm::inverse(frameInfo.viewMatrix)[3]);
    prepareFrame(frameInfo, cameraPosition, frame);
}

void VegetationPass::recordShadow(VkCommandBuffer cmd, const glm::mat4& lightViewProjection,
                                  uint32_t frame, uint32_t& drawCalls, uint32_t& triangles)
{
    if (shadowPipeline == nullptr || frame >= kFramesInFlight)
        return;
    if (coniferTotal == 0 && broadleafTotal == 0)
        return;

    shadowPipeline->bind(cmd);
    if (textureSet != VK_NULL_HANDLE)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipelineLayout,
                                0, 1, &textureSet, 0, nullptr);
    VegetationShadowPushConstantData push{};
    push.lightViewProjection = lightViewProjection;
    push.timeWind = glm::vec4(elapsedTime, 1.0f, 1.0f, 0.0f);
    push.textureParams = glm::vec4(vegetationTexturesReady ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    vkCmdPushConstants(cmd, shadowPipelineLayout,
                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(push), &push);

    auto draw = [&](const GpuBuffer& vertexBuffer, const GpuBuffer& indexBuffer,
                    const vegetation::LodRange& lod, const DrawRange& range)
    {
        if (range.count == 0 || lod.indexCount == 0)
            return;
        VkBuffer vertexBuffers[] = { vertexBuffer.buffer, treeInstanceBuffers[frame].buffer };
        VkDeviceSize offsets[] = { 0, 0 };
        vkCmdBindVertexBuffers(cmd, 0, 2, vertexBuffers, offsets);
        vkCmdBindIndexBuffer(cmd, indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, lod.indexCount, range.count, lod.indexOffset, 0, range.first);
        drawCalls += 1;
        triangles += range.count * (lod.indexCount / 3u);
    };

    for (uint32_t lod = 0; lod < vegetation::kTreeShadowLodCount; ++lod)
    {
        draw(coniferVertexBuffer, coniferIndexBuffer, meshes.coniferLods[lod],
             coniferGroups[lod]);
        draw(broadleafVertexBuffer, broadleafIndexBuffer, meshes.broadleafLods[lod],
             broadleafGroups[lod]);
    }
}

void VegetationPass::record(VkCommandBuffer cmd, FrameInfo& frameInfo, uint32_t frame)
{
    if (vegetationPipeline == nullptr || frame >= kFramesInFlight)
        return;

    const glm::vec3 cameraPosition = frameInfo.cameraTransform != nullptr
        ? frameInfo.cameraTransform->getTranslation()
        : glm::vec3(glm::inverse(frameInfo.viewMatrix)[3]);
    prepareFrame(frameInfo, cameraPosition, frame);

    const uint32_t treeCount = coniferTotal + broadleafTotal;
    const bool hasFarTrees = !farConiferDraws.empty() || !farBroadleafDraws.empty();
    if (grassTotal == 0 && treeCount == 0 && !hasFarTrees)
        return;

    vegetationPipeline->bind(cmd);

    const VkDescriptorSet globalSet =
        frameInfo.descriptorManager->getGlobalSet(frame);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0,
                            1, &globalSet, 0, nullptr);
    if (textureSet != VK_NULL_HANDLE)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 1,
                                1, &textureSet, 0, nullptr);

    VegetationPushConstantData push{};
    push.timeWind = glm::vec4(elapsedTime, frameInfo.settings.vegetationWindStrength,
                              0.0f, grassFadeRadius);
    push.grassColor = frameInfo.settings.vegetationGrassColor;
    push.treeColor = frameInfo.settings.vegetationTreeColor;
    push.trunkColor = frameInfo.settings.vegetationTrunkColor;
    push.textureParams = glm::vec4(vegetationTexturesReady ? 1.0f : 0.0f,
                                   impostorAtlasReady ? 1.0f : 0.0f, 0.0f, 0.0f);

    uint32_t drawCount = 0;
    uint32_t triangleCount = 0;
    uint32_t indexCountTotal = 0;

    if (grassTotal > 0)
    {
        push.timeWind.z = 0.0f;
        vkCmdPushConstants(cmd, pipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(push), &push);
        for (uint32_t lod = 0; lod < vegetation::kGrassLodCount; ++lod)
        {
            const DrawRange& range = grassGroups[lod];
            const vegetation::LodRange& mesh = meshes.grassLods[lod];
            if (range.count == 0 || mesh.indexCount == 0)
                continue;
            VkBuffer vertexBuffers[] = { grassVertexBuffer.buffer,
                                         grassInstanceBuffers[frame].buffer };
            VkDeviceSize offsets[] = { 0, 0 };
            vkCmdBindVertexBuffers(cmd, 0, 2, vertexBuffers, offsets);
            vkCmdBindIndexBuffer(cmd, grassIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, mesh.indexCount, range.count, mesh.indexOffset, 0, range.first);
            drawCount += 1;
            triangleCount += range.count * (mesh.indexCount / 3u);
            indexCountTotal += range.count * mesh.indexCount;
        }
    }

    if (treeCount > 0 || hasFarTrees)
    {
        push.timeWind.z = 1.0f;
        vkCmdPushConstants(cmd, pipelineLayout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(push), &push);
        auto drawTrees = [&](const GpuBuffer& vertexBuffer, const GpuBuffer& indexBuffer,
                             const vegetation::LodRange& lod, const DrawRange& range)
        {
            if (range.count == 0 || lod.indexCount == 0)
                return;
            VkBuffer vertexBuffers[] = { vertexBuffer.buffer, treeInstanceBuffers[frame].buffer };
            VkDeviceSize offsets[] = { 0, 0 };
            vkCmdBindVertexBuffers(cmd, 0, 2, vertexBuffers, offsets);
            vkCmdBindIndexBuffer(cmd, indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, lod.indexCount, range.count, lod.indexOffset, 0, range.first);
            drawCount += 1;
            triangleCount += range.count * (lod.indexCount / 3u);
            indexCountTotal += range.count * lod.indexCount;
        };
        for (uint32_t lod = 0; lod < vegetation::kTreeLodCount; ++lod)
        {
            drawTrees(coniferVertexBuffer, coniferIndexBuffer, meshes.coniferLods[lod],
                      coniferGroups[lod]);
            drawTrees(broadleafVertexBuffer, broadleafIndexBuffer, meshes.broadleafLods[lod],
                      broadleafGroups[lod]);
        }
        // 远景树广告牌（mode 2）：quad 顶点在 VS 里由 gl_VertexIndex 生成（billboardIndexBuffer
        // = 0,1,2,2,1,3），实例来自常驻静态缓冲；每格每类一次 instanced draw（6 索引 = 2 三角形）。
        // timeWind.w 传 3D 树半径，VS 把落在该半径内的实例折叠掉（与近景 3D 树互补）。
        if (hasFarTrees)
        {
            push.timeWind.z = 2.0f;
            push.timeWind.w = nearTreeRadius;
            vkCmdPushConstants(cmd, pipelineLayout,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(push), &push);
            auto drawFar = [&](const GpuBuffer& vertexBuffer, const std::vector<FarCellDraw>& draws)
            {
                if (draws.empty())
                    return;
                VkBuffer vertexBuffers[] = { vertexBuffer.buffer, farTreeInstanceBuffer.buffer };
                VkDeviceSize offsets[] = { 0, 0 };
                vkCmdBindVertexBuffers(cmd, 0, 2, vertexBuffers, offsets);
                vkCmdBindIndexBuffer(cmd, billboardIndexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
                for (const FarCellDraw& range : draws)
                {
                    if (range.count == 0)
                        continue;
                    vkCmdDrawIndexed(cmd, 6, range.count, 0, 0, range.first);
                    drawCount += 1;
                    triangleCount += range.count * 2u;
                    indexCountTotal += range.count * 6u;
                }
            };
            drawFar(coniferVertexBuffer, farConiferDraws);
            drawFar(broadleafVertexBuffer, farBroadleafDraws);
        }
    }

    frameInfo.telemetry.drawCalls += drawCount;
    frameInfo.telemetry.triangles += triangleCount;
    frameInfo.telemetry.vertices += indexCountTotal;
    frameInfo.telemetry.descriptorBinds += 1;

    if (!loggedFirstDraw)
    {
        std::cout << "[Vegetation] first draw | grass=" << grassTotal
                  << " conifers=" << coniferTotal
                  << " broadleaf=" << broadleafTotal
                  << " farTrees=" << farTreeCount
                  << " farDraws=" << (farConiferDraws.size() + farBroadleafDraws.size())
                  << " draws=" << drawCount << "\n";
        loggedFirstDraw = true;
    }
}

void VegetationPass::addToGraph(RenderGraph& graph, FrameInfo& frameInfo)
{
    const uint32_t frame = frameInfo.frameInFlightIndex;
    if (frame >= kFramesInFlight)
        return;

    auto& pass = graph.addGraphicsPass("Vegetation");
    pass.writeColor(resources.gbPosition[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbNormal[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbAlbedo[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbPbr[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeColor(resources.gbVelocity[frame], VK_ATTACHMENT_LOAD_OP_LOAD);
    pass.writeDepth(resources.gbDepth[frame], VK_ATTACHMENT_LOAD_OP_LOAD);

    pass.execute([this, &frameInfo, frame](VkCommandBuffer cmd)
    {
        if (!frameInfo.settings.vegetationEnabled)
            return;

        elapsedTime += frameInfo.frameTime;
        record(cmd, frameInfo, frame);
    });
}
