#include "Render/PondGenerator.h"

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pond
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

struct Candidate
{
    int32_t i = 0;
    int32_t j = 0;
    float score = 0.0f;
};

} // namespace

void findBasins(const Params& params,
                const std::function<bool(float, float, float&)>& ground,
                std::vector<Basin>& out)
{
    out.clear();
    if (params.count <= 0 || !ground)
        return;
    const float minR = std::max(3.0f, std::min(params.minRadius, params.maxRadius));
    const float maxR = std::max(minR, params.maxRadius);
    const float depthCap = std::max(0.4f, params.maxDepth);
    const float minLevel = params.waterLevel + 0.55f;

    // ---- 1) 粗扫：24 m 网格（大地图自动放大格距，上限约 640×640）----
    const float minX = params.bounds.x;
    const float minZ = params.bounds.y;
    const float maxX = params.bounds.z;
    const float maxZ = params.bounds.w;
    const float width = maxX - minX;
    const float depth = maxZ - minZ;
    if (width < 96.0f || depth < 96.0f)
        return;
    const float cell = std::max(24.0f, std::max(width, depth) / 640.0f);
    const int32_t nx = static_cast<int32_t>(std::floor(width / cell));
    const int32_t nz = static_cast<int32_t>(std::floor(depth / cell));
    if (nx < 4 || nz < 4)
        return;

    std::vector<float> heights(static_cast<size_t>(nx) * nz, 0.0f);
    std::vector<uint8_t> valid(static_cast<size_t>(nx) * nz, 0u);
    for (int32_t j = 0; j < nz; ++j)
    {
        for (int32_t i = 0; i < nx; ++i)
        {
            const float wx = minX + (static_cast<float>(i) + 0.5f) * cell;
            const float wz = minZ + (static_cast<float>(j) + 0.5f) * cell;
            float h = 0.0f;
            if (ground(wx, wz, h))
            {
                heights[static_cast<size_t>(j) * nx + i] = h;
                valid[static_cast<size_t>(j) * nx + i] = 1u;
            }
        }
    }

    std::vector<Candidate> candidates;
    const uint32_t seed = static_cast<uint32_t>(params.seed);
    for (int32_t j = 1; j + 1 < nz; ++j)
    {
        for (int32_t i = 1; i + 1 < nx; ++i)
        {
            const size_t index = static_cast<size_t>(j) * nx + i;
            if (valid[index] == 0u)
                continue;
            bool neighboursValid = true;
            float minNeighbour = 1e30f;
            float sumNeighbour = 0.0f;
            for (int32_t dj = -1; dj <= 1 && neighboursValid; ++dj)
            {
                for (int32_t di = -1; di <= 1; ++di)
                {
                    if (di == 0 && dj == 0)
                        continue;
                    const size_t n = static_cast<size_t>(j + dj) * nx + (i + di);
                    if (valid[n] == 0u)
                    {
                        neighboursValid = false;
                        break;
                    }
                    const float hn = heights[n];
                    minNeighbour = std::min(minNeighbour, hn);
                    sumNeighbour += hn;
                }
            }
            if (!neighboursValid)
                continue;
            const float h = heights[index];
            if (h >= minNeighbour || h < minLevel)
                continue;
            const float score = (sumNeighbour / 8.0f) - h;
            if (score < 0.12f)
                continue;
            // 用哈希抖动打分，避免总是挑同几个最深洼地，增加随机感。
            const float jitter = 0.55f + 0.90f * hash01(hash4(static_cast<uint32_t>(i),
                                                              static_cast<uint32_t>(j), seed, 0x9e37u));
            candidates.push_back({ i, j, score * jitter });
        }
    }
    if (candidates.empty())
        return;
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
    if (candidates.size() > 1200u)
        candidates.resize(1200u);

    const float areaMax = glm::pi<float>() * (maxR * 1.30f) * (maxR * 1.30f);
    const float minArea = glm::pi<float>() * minR * minR * 0.35f;
    const uint32_t segmentCount = kSegments;

    for (const Candidate& candidate : candidates)
    {
        // ---- 2a) 精细下降到洼底 ----
        float cx = minX + (static_cast<float>(candidate.i) + 0.5f) * cell;
        float cz = minZ + (static_cast<float>(candidate.j) + 0.5f) * cell;
        float bottom = 0.0f;
        if (!ground(cx, cz, bottom))
            continue;
        for (int step = 0; step < 80; ++step)
        {
            float bestH = bottom;
            float bestX = cx;
            float bestZ = cz;
            for (int d = 0; d < 8; ++d)
            {
                const float angle = static_cast<float>(d) * (glm::pi<float>() * 0.25f);
                const float px = cx + std::cos(angle) * 1.5f;
                const float pz = cz + std::sin(angle) * 1.5f;
                float h = 0.0f;
                if (!ground(px, pz, h))
                    continue;
                if (h < bestH - 0.0015f)
                {
                    bestH = h;
                    bestX = px;
                    bestZ = pz;
                }
            }
            if (bestX == cx && bestZ == cz)
                break;
            cx = bestX;
            cz = bestZ;
            bottom = bestH;
        }
        if (bottom < minLevel)
            continue;

        // ---- 2b) 目标半径：按 r^1.25 偏小（小池塘多、小湖少）----
        const float pick = hash01(hash4(static_cast<uint32_t>(candidate.i),
                                        static_cast<uint32_t>(candidate.j), seed, 0x51edu));
        const float targetR = minR + (maxR - minR) * std::pow(pick, 1.45f);

        // ---- 2c) 与已接受池塘保持间距：两池半径之和 + 12 m 岸带 ----
        // （旧版用全局 maxR*0.75+8 做间距，小池塘也被大地图半径推开，导致全图只有 6 个池。）
        bool tooClose = false;
        for (const Basin& basin : out)
        {
            const float dx = static_cast<float>(basin.center.x) - cx;
            const float dz = static_cast<float>(basin.center.y) - cz;
            const float need = (basin.radius + targetR) * 1.08f + 7.0f;
            if (dx * dx + dz * dz < need * need)
            {
                tooClose = true;
                break;
            }
        }
        if (tooClose)
            continue;

        const float targetArea = glm::pi<float>() * targetR * targetR;

        // 放射状面积：从洼底沿 rays 条射线走到 h >= level 的位置，r² * Δθ / 2 求和。
        // 全部射线都必须在 maxR*1.44 内碰到岸（否则是开放坡地，不构成洼地）。
        auto areaAt = [&](float level, uint32_t rays, float* radii) -> float
        {
            const float dTheta = glm::two_pi<float>() / static_cast<float>(rays);
            float area2 = 0.0f;
            for (uint32_t s = 0; s < rays; ++s)
            {
                const float angle = (static_cast<float>(s) + 0.5f) * dTheta;
                const float dirX = std::cos(angle);
                const float dirZ = std::sin(angle);
                float previous = 0.0f;
                float r = 0.0f;
                float boundary = maxR * 1.44f;
                bool found = false;
                const float limit = maxR * 1.44f;
                while (r < limit)
                {
                    r = std::min(r + 1.25f, limit);
                    float h = 0.0f;
                    if (!ground(cx + dirX * r, cz + dirZ * r, h))
                        break;
                    if (h >= level)
                    {
                        float lo = previous;
                        float hi = r;
                        for (int it = 0; it < 6; ++it)
                        {
                            const float mid = 0.5f * (lo + hi);
                            float hm = 0.0f;
                            if (ground(cx + dirX * mid, cz + dirZ * mid, hm) && hm >= level)
                                hi = mid;
                            else
                                lo = mid;
                        }
                        boundary = 0.5f * (lo + hi);
                        found = true;
                        break;
                    }
                    previous = r;
                }
                if (radii != nullptr)
                    radii[s] = found ? boundary : maxR * 1.50f;  // 1.50 = "开放" 标记
                area2 += boundary * boundary;
            }
            return 0.5f * area2 * dTheta;
        };

        const float topLevel = bottom + depthCap;
        const float areaTop = areaAt(topLevel, 16u, nullptr);
        if (areaTop < minArea || areaTop > areaMax)
        {
            // areaTop 超出上限：深水时已经漫出 maxR 范围 → 坡地/大河谷，不是闭合洼地
            continue;
        }
        float level = topLevel;
        if (areaTop > targetArea)
        {
            float lo = bottom + 0.25f;
            float hi = topLevel;
            for (int it = 0; it < 11; ++it)
            {
                const float mid = 0.5f * (lo + hi);
                const float a = areaAt(mid, 16u, nullptr);
                if (a < targetArea)
                    lo = mid;
                else
                    hi = mid;
            }
            level = 0.5f * (lo + hi);
        }
        // 水面在解出的水平面上再抬 kWaterLift：渲染地形在水平面附近 ±0.18 m 的浅滩起伏会被压到水下，
        // 避免俯视时水面里冒出发绿的碎斑、掠射时与水面共面产生深度精度条纹；岸线取抬升后水位处的真实等值线。
        float waterLevel = level + kWaterLift;
        if (waterLevel < minLevel || waterLevel - bottom < 0.40f)
            continue;

        // ---- 2e) 精确岸线（56 射线）+ 溢流口限制 ----
        // 岸线 boundary[] 直接采用水位处的真实地形等值线（h=waterLevel），不做向内塑形收缩。
        //
        // 溢流口（最低岸脊）限制：旧版只按目标面积定水位，完全不看洼地四周的岸脊高度。
        // 只要某一侧是低于水位的沟谷/缓坡，水位就会顺着它漫出几十米，56 条射线在那个方向找到的是
        // 远处谷壁（≤ maxR*1.44），同心环网格于是从塘心拉出一条扇形长楔（像运河/长勺），
        // 面积上限也抓不住（细长扇区面积很小）。真实洼地注水到最低鞍点（岸脊）就溢出，水面不可能高过它。
        // 做法：对每个候选都沿 56 条射线求各自翻出洼地前的最高点（岸脊），取最低的一条（spill）；
        // 只要它低于当前水位就把水位压到它以下重新求岸线（最多 2 次尝试，压完面积不够 / 太浅则丢弃）。
        // 没有更低岸脊（封闭洼地）时才只看形状：超过 kHardShoreAspect 倍丢弃；压过之后仍超过
        // kMaxShoreAspect 倍（地形本身就是长沟/峡谷）也丢弃。
        const float dTheta = glm::two_pi<float>() / static_cast<float>(segmentCount);
        auto rimHeight = [&](uint32_t s) -> float
        {
            const float angle = (static_cast<float>(s) + 0.5f) * dTheta;
            const float dirX = std::cos(angle);
            const float dirZ = std::sin(angle);
            float peak = bottom;
            float r = 0.0f;
            const float limit = maxR * 1.44f;
            while (r < limit)
            {
                r = std::min(r + 1.25f, limit);
                float h = 0.0f;
                if (!ground(cx + dirX * r, cz + dirZ * r, h))
                    return 1e30f;
                peak = std::max(peak, h);
                // 爬上坑壁（高出洼底 0.25 m 以上）后回落 0.35 m 以上 → 这条射线翻过了岸脊，脊高 = peak。
                if (peak > bottom + 0.25f && h < peak - 0.35f)
                    return peak;
            }
            return 1e30f; // 一路没有明显回落：该方向没有低于水位的溢流口
        };
        const float kMaxShoreAspect = 1.9f;  // 压过水位后岸线最长射线 / 等效半径仍超过它 → 地形本身是长沟，丢弃
        const float kHardShoreAspect = 2.4f; // 封闭洼地（没有更低岸脊可压）的上限，超过它丢弃

        Basin basin;
        float area = 0.0f;
        bool accepted = false;
        for (int attempt = 0; attempt < 2 && !accepted; ++attempt)
        {
            area = areaAt(waterLevel, segmentCount, basin.boundary);
            bool open = false;
            for (uint32_t s = 0; s < segmentCount; ++s)
            {
                if (basin.boundary[s] >= maxR * 1.45f)
                {
                    open = true;
                    break;
                }
            }
            if (open || area < minArea || area > areaMax)
                break;
            basin.boundaryMax = 0.0f;
            for (uint32_t s = 0; s < segmentCount; ++s)
                basin.boundaryMax = std::max(basin.boundaryMax, basin.boundary[s]);
            const float eqRadius = std::sqrt(area / glm::pi<float>());
            const float aspect = basin.boundaryMax / std::max(eqRadius, 1e-3f);
            if (attempt == 0)
            {
                // 不论长短，先查最低岸脊（溢流口）：只要它低于当前水位，水面就不该高过它。
                // 这样也能清掉"宽主体 + 窄细尾"的泄漏（aspect 不一定大，但个别射线翻过岸脊后一路下坡）。
                float spill = 1e30f;
                for (uint32_t s = 0; s < segmentCount; ++s)
                    spill = std::min(spill, rimHeight(s));
                const float clamped = spill - 0.08f;
                if (clamped < waterLevel)
                {
                    waterLevel = clamped;
                    if (waterLevel < minLevel || waterLevel - bottom < 0.40f)
                        break;
                    continue; // 压低水位后重求岸线
                }
                // 没有低于当前水位的岸脊（洼地本来是封闭的）：形状确实偏长，不超过硬上限就接受。
                if (aspect <= kHardShoreAspect)
                    accepted = true;
                break;
            }
            // 压到最低岸脊以下之后仍过长 → 地形本身是长沟/峡谷
            if (aspect <= kMaxShoreAspect)
                accepted = true;
            break;
        }
        if (!accepted)
            continue;

        basin.center = glm::dvec2(cx, cz);
        basin.level = waterLevel;
        basin.radius = std::sqrt(area / glm::pi<float>());
        basin.depth = waterLevel - bottom;

        // ---- 2g) 每池观感：6 套色相偏移（乘在浅/深水色上）+ 波纹倍率 + 清澈度倍率 ----
        {
            const uint32_t styleHash = hash4(static_cast<uint32_t>(candidate.i),
                                             static_cast<uint32_t>(candidate.j), seed, 0xa41fu);
            const float hue = hash01(hashU(styleHash ^ 0x11u));
            const uint32_t palette = std::min(static_cast<uint32_t>(hue * 9.0f), 8u);
            static const glm::vec3 kShallowShifts[9] = {
                glm::vec3(1.00f, 1.00f, 1.00f),  // 0 青绿（与配置同色）
                glm::vec3(0.62f, 1.02f, 1.90f),  // 1 湛蓝
                glm::vec3(0.70f, 1.35f, 0.55f),  // 2 翠绿
                glm::vec3(0.45f, 0.72f, 0.85f),  // 3 幽蓝深潭
                glm::vec3(1.75f, 1.35f, 0.55f),  // 4 高原乳黄
                glm::vec3(1.20f, 1.45f, 1.15f),  // 5 浅碧
                glm::vec3(0.50f, 0.70f, 0.72f),  // 6 墨青
                glm::vec3(0.75f, 1.15f, 1.75f),  // 7 天青冰川
                glm::vec3(1.25f, 1.20f, 0.65f),  // 8 橄榄绿
            };
            static const glm::vec3 kDeepShifts[9] = {
                glm::vec3(1.00f, 1.00f, 1.00f),
                glm::vec3(0.50f, 0.95f, 2.60f),
                glm::vec3(0.50f, 1.55f, 0.45f),
                glm::vec3(0.35f, 0.55f, 0.70f),
                glm::vec3(1.30f, 0.95f, 0.45f),
                glm::vec3(0.75f, 1.30f, 1.10f),
                glm::vec3(0.30f, 0.45f, 0.50f),
                glm::vec3(0.45f, 1.00f, 2.20f),
                glm::vec3(0.85f, 0.95f, 0.45f),
            };
            const float gain = 0.88f + 0.30f * hash01(hashU(styleHash ^ 0x15u));
            basin.shallowShift = kShallowShifts[palette] * gain;
            basin.deepShift = kDeepShifts[palette] * gain;
            basin.rippleScale = 0.55f + 1.00f * hash01(hashU(styleHash ^ 0x12u));
            basin.clarityScale = 0.65f + 1.35f * hash01(hashU(styleHash ^ 0x13u));
        }
        out.push_back(basin);
        if (static_cast<int>(out.size()) >= params.count)
            break;
    }
}

bool buildMesh(const std::vector<Basin>& basins, Mesh& out)
{
    out.vertices.clear();
    out.indices.clear();
    out.pondCount = 0;
    for (const Basin& basin : basins)
    {
        if (out.pondCount >= kMaxPonds)
            break;
        const uint32_t baseVertex = static_cast<uint32_t>(out.vertices.size());
        const uint32_t firstIndex = static_cast<uint32_t>(out.indices.size());
        const float cx = static_cast<float>(basin.center.x);
        const float cz = static_cast<float>(basin.center.y);
        const float level = basin.level;

        auto pushVertex = [&](float x, float z, float ringFraction, float angleFraction)
        {
            Vertex vertex{};
            vertex.position = glm::vec3(x, level, z);
            vertex.color = glm::vec3(1.0f);
            vertex.normal = glm::vec3(0.0f, 1.0f, 0.0f);
            vertex.uv = glm::vec2(ringFraction, angleFraction);
            out.vertices.push_back(vertex);
        };

        pushVertex(cx, cz, 0.0f, 0.0f);
        for (uint32_t ring = 1; ring <= kRings; ++ring)
        {
            const float fraction = static_cast<float>(ring) / static_cast<float>(kRings);
            // 外圈多伸 kShoreSkirt 米埋进岸里：地形稍高处会靠深度测试自然裁掉，掩盖 56 边形弦差。
            const float extra = ring == kRings ? kShoreSkirt : 0.0f;
            for (uint32_t s = 0; s < kSegments; ++s)
            {
                const float angle = glm::two_pi<float>() * static_cast<float>(s) / static_cast<float>(kSegments);
                const float r = basin.boundary[s] * fraction + extra;
                pushVertex(cx + std::cos(angle) * r, cz + std::sin(angle) * r,
                           fraction, static_cast<float>(s) / static_cast<float>(kSegments));
            }
        }

        auto ringVertex = [&](uint32_t ring, uint32_t s) -> uint32_t
        {
            return baseVertex + 1u + (ring - 1u) * kSegments + (s % kSegments);
        };
        for (uint32_t s = 0; s < kSegments; ++s)
        {
            const uint32_t a = baseVertex;
            const uint32_t b = ringVertex(1u, s);
            const uint32_t c = ringVertex(1u, s + 1u);
            out.indices.insert(out.indices.end(), { a, b, c });
        }
        for (uint32_t ring = 1; ring < kRings; ++ring)
        {
            for (uint32_t s = 0; s < kSegments; ++s)
            {
                const uint32_t a = ringVertex(ring, s);
                const uint32_t b = ringVertex(ring + 1u, s);
                const uint32_t c = ringVertex(ring + 1u, s + 1u);
                const uint32_t d = ringVertex(ring, s + 1u);
                out.indices.insert(out.indices.end(), { a, b, c, a, c, d });
            }
        }
        out.ranges[out.pondCount].firstIndex = firstIndex;
        out.ranges[out.pondCount].indexCount = static_cast<uint32_t>(out.indices.size()) - firstIndex;
        ++out.pondCount;
    }
    return out.pondCount > 0;
}

bool insidePond(const std::vector<Basin>& basins, float x, float z, float groundY,
                float margin)
{
    const float sector = glm::two_pi<float>() / static_cast<float>(kSegments);
    for (const Basin& basin : basins)
    {
        const float dx = x - static_cast<float>(basin.center.x);
        const float dz = z - static_cast<float>(basin.center.y);
        const float d2 = dx * dx + dz * dz;
        // 岸带余量：网格裙边 + 1 m（地形渲染网格插值误差带），岸线附近地面略高于水位也算池塘，
        // 避免草/石贴着水面长在水里（视觉上像浮在水面上）。
        const float marginBand = kShoreSkirt + 1.0f + margin;
        const float reach = std::max(basin.boundaryMax, basin.radius) + marginBand;
        if (d2 > reach * reach)
            continue;
        // 水面是平的：只要落在岸线等值线内（含裙边余量）就算池塘，不再按地面高度豁免。
        // 旧逻辑对 groundY >= level + 0.45 的洼地内小土包放行，导致草/树立在湖中央的小土包上，看起来像长在水里。
        (void)groundY;
        float angle = std::atan2(dz, dx);
        if (angle < 0.0f)
            angle += glm::two_pi<float>();
        const float t = angle / sector;
        const float slotF = std::floor(t);
        const uint32_t s0 = static_cast<uint32_t>(slotF) % kSegments;
        const uint32_t s1 = (s0 + 1u) % kSegments;
        const float frac = t - slotF;
        // 相邻两方向岸线半径线性插值，近似水网格多边形在该角度上的边缘半径
        const float edge = basin.boundary[s0] * (1.0f - frac) + basin.boundary[s1] * frac;
        const float limit = edge + marginBand;
        // 地形低于水位、且落在外圈裙边以内，属于水面（含被水淹没的浅岸）。
        if (d2 <= limit * limit)
            return true;
    }
    return false;
}

namespace
{
std::vector<Basin> gRuntimeBasins;
}

void setRuntimeBasins(const std::vector<Basin>& basins)
{
    gRuntimeBasins = basins;
}

bool hasRuntimeBasins()
{
    return !gRuntimeBasins.empty();
}

bool isInPondWater(float x, float z, float margin)
{
    if (gRuntimeBasins.empty())
        return false;
    return insidePond(gRuntimeBasins, x, z, 0.0f, margin);
}

} // namespace pond