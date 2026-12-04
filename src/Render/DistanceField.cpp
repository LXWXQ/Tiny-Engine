#include "Render/DistanceField.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <limits>

namespace tiny
{
namespace
{
constexpr double kInfinity = 1.0e20;

// Felzenszwalb 一维平方距离变换：f 是输入代价，d 是输出。
void edt1d(const std::vector<double>& f, std::vector<double>& d, std::vector<int>& v,
           std::vector<double>& z)
{
    const int n = static_cast<int>(f.size());
    int k = 0;
    v[0] = 0;
    z[0] = -kInfinity;
    z[1] = kInfinity;
    for (int q = 1; q < n; ++q)
    {
        double s = ((f[q] + static_cast<double>(q) * q) -
                    (f[v[k]] + static_cast<double>(v[k]) * v[k])) /
                   (2.0 * q - 2.0 * v[k]);
        while (k > 0 && s <= z[k])
        {
            --k;
            s = ((f[q] + static_cast<double>(q) * q) -
                 (f[v[k]] + static_cast<double>(v[k]) * v[k])) /
                (2.0 * q - 2.0 * v[k]);
        }
        ++k;
        v[k] = q;
        z[k] = s;
        z[k + 1] = kInfinity;
    }
    k = 0;
    for (int q = 0; q < n; ++q)
    {
        while (z[k + 1] < static_cast<double>(q))
            ++k;
        const double delta = static_cast<double>(q - v[k]);
        d[q] = delta * delta + f[v[k]];
    }
}

std::vector<glm::vec3> makeSphere(const glm::vec3& center, float radius, int slices, int stacks)
{
    std::vector<glm::vec3> out;
    auto point = [&](int i, int j)
    {
        const float theta = 3.14159265358979f * static_cast<float>(j) / static_cast<float>(stacks);
        const float phi = 6.28318530717959f * static_cast<float>(i) / static_cast<float>(slices);
        return center + glm::vec3(radius * std::sin(theta) * std::cos(phi), radius * std::cos(theta),
                                  radius * std::sin(theta) * std::sin(phi));
    };
    for (int j = 0; j < stacks; ++j)
    {
        for (int i = 0; i < slices; ++i)
        {
            const glm::vec3 a = point(i, j);
            const glm::vec3 b = point(i + 1, j);
            const glm::vec3 c = point(i + 1, j + 1);
            const glm::vec3 d = point(i, j + 1);
            out.push_back(a);
            out.push_back(b);
            out.push_back(c);
            out.push_back(a);
            out.push_back(c);
            out.push_back(d);
        }
    }
    return out;
}

std::vector<glm::vec3> makeBox(const glm::vec3& center, const glm::vec3& halfExtents)
{
    const glm::vec3 p[8] = {
        center + glm::vec3(-halfExtents.x, -halfExtents.y, -halfExtents.z),
        center + glm::vec3(halfExtents.x, -halfExtents.y, -halfExtents.z),
        center + glm::vec3(halfExtents.x, halfExtents.y, -halfExtents.z),
        center + glm::vec3(-halfExtents.x, halfExtents.y, -halfExtents.z),
        center + glm::vec3(-halfExtents.x, -halfExtents.y, halfExtents.z),
        center + glm::vec3(halfExtents.x, -halfExtents.y, halfExtents.z),
        center + glm::vec3(halfExtents.x, halfExtents.y, halfExtents.z),
        center + glm::vec3(-halfExtents.x, halfExtents.y, halfExtents.z),
    };
    static const int faces[6][4] = {{0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4},
                                    {3, 2, 6, 7}, {0, 3, 7, 4}, {1, 2, 6, 5}};
    std::vector<glm::vec3> out;
    for (const auto& face : faces)
    {
        out.push_back(p[face[0]]);
        out.push_back(p[face[1]]);
        out.push_back(p[face[2]]);
        out.push_back(p[face[0]]);
        out.push_back(p[face[2]]);
        out.push_back(p[face[3]]);
    }
    return out;
}
} // namespace

DistanceField::DistanceField(int32_t resolution)
    : resolution_(std::clamp(resolution, 8, 128))
{
    distance_.assign(static_cast<std::size_t>(resolution_) * resolution_ * resolution_, 0.0f);
    stats_.resolution = resolution_;
}

bool DistanceField::build(const std::vector<glm::vec3>& triangleVertices, const glm::vec3& boundsMin,
                          const glm::vec3& boundsMax, std::string& error, float maxDistance)
{
    const auto started = std::chrono::steady_clock::now();
    if (triangleVertices.empty() || triangleVertices.size() % 3u != 0u)
    {
        error = "distance field: triangle vertex list must be a non-empty multiple of 3";
        return false;
    }

    const glm::vec3 paddedMin = glm::min(boundsMin, boundsMax);
    const glm::vec3 paddedMax = glm::max(boundsMin, boundsMax);
    glm::vec3 diagonal = paddedMax - paddedMin;
    if (diagonal.x <= 0.0f && diagonal.y <= 0.0f && diagonal.z <= 0.0f)
        diagonal = glm::vec3(1.0f);
    const float maxExtent = std::max(diagonal.x, std::max(diagonal.y, diagonal.z));
    const int32_t res = resolution_;
    maxDistance_ = maxDistance > 0.0f ? maxDistance : 2.0f * maxExtent;
    // 外侧留出足够厚的空白：体积要能回答「离表面 d 有多远」这个问题，而采样点
    // 常常落在包围盒之外（例如天空遮蔽会沿法线走出去一两个单位）。padding 取
    // 0.75 倍对角线与 maxDistance 的较小者，保证体积边界上的值已经饱和。
    const float padding = std::min(0.75f * maxExtent, maxDistance_);
    voxelSize_ = (maxExtent + 2.0f * padding) / static_cast<float>(res - 1);
    origin_ = paddedMin - glm::vec3(padding);
    extent_ = diagonal + glm::vec3(2.0f * padding);

    const std::size_t total = static_cast<std::size_t>(res) * res * res;
    std::vector<std::uint8_t> occupied(total, 0u);

    auto markVoxel = [&](const glm::vec3& p)
    {
        const glm::vec3 local = (p - origin_) / voxelSize_;
        const int32_t x = static_cast<int32_t>(std::floor(local.x));
        const int32_t y = static_cast<int32_t>(std::floor(local.y));
        const int32_t z = static_cast<int32_t>(std::floor(local.z));
        if (x < 0 || y < 0 || z < 0 || x >= res || y >= res || z >= res)
            return;
        occupied[static_cast<std::size_t>(index(x, y, z))] = 1u;
    };

    // 体素化：三角形上按半个体素取样，够密到不漏薄墙（自检里有一面单层薄墙）。
    const float stepSize = voxelSize_ * 0.5f;
    const std::size_t triangles = triangleVertices.size() / 3u;
    for (std::size_t t = 0; t < triangles; ++t)
    {
        const glm::vec3& a = triangleVertices[t * 3u + 0u];
        const glm::vec3& b = triangleVertices[t * 3u + 1u];
        const glm::vec3& c = triangleVertices[t * 3u + 2u];
        const float longest = std::max({glm::length(b - a), glm::length(c - b), glm::length(a - c)});
        const int steps = std::clamp(static_cast<int>(std::ceil(longest / stepSize)), 1, 4096);
        for (int i = 0; i <= steps; ++i)
        {
            const float u = static_cast<float>(i) / static_cast<float>(steps);
            for (int j = 0; j <= steps - i; ++j)
            {
                const float v = static_cast<float>(j) / static_cast<float>(steps);
                const float w = 1.0f - u - v;
                if (w < 0.0f)
                    continue;
                markVoxel(a * w + b * u + c * v);
            }
        }
    }

    // 外部泛洪：从边界未占用体素出发，泛不到的未占用体素就是内部。
    std::vector<std::uint8_t> exterior(total, 0u);
    std::deque<std::size_t> queue;
    auto tryPush = [&](int32_t x, int32_t y, int32_t z)
    {
        if (x < 0 || y < 0 || z < 0 || x >= res || y >= res || z >= res)
            return;
        const std::size_t i = static_cast<std::size_t>(index(x, y, z));
        if (exterior[i] != 0u || occupied[i] != 0u)
            return;
        exterior[i] = 1u;
        queue.push_back(i);
    };
    for (int32_t z = 0; z < res; ++z)
        for (int32_t y = 0; y < res; ++y)
        {
            tryPush(0, y, z);
            tryPush(res - 1, y, z);
        }
    for (int32_t z = 0; z < res; ++z)
        for (int32_t x = 0; x < res; ++x)
        {
            tryPush(x, 0, z);
            tryPush(x, res - 1, z);
        }
    for (int32_t y = 0; y < res; ++y)
        for (int32_t x = 0; x < res; ++x)
        {
            tryPush(x, y, 0);
            tryPush(x, y, res - 1);
        }
    while (!queue.empty())
    {
        const std::size_t i = queue.front();
        queue.pop_front();
        const int32_t x = static_cast<int32_t>(i % static_cast<std::size_t>(res));
        const int32_t y = static_cast<int32_t>((i / static_cast<std::size_t>(res)) %
                                               static_cast<std::size_t>(res));
        const int32_t z = static_cast<int32_t>(i / (static_cast<std::size_t>(res) * res));
        tryPush(x - 1, y, z);
        tryPush(x + 1, y, z);
        tryPush(x, y - 1, z);
        tryPush(x, y + 1, z);
        tryPush(x, y, z - 1);
        tryPush(x, y, z + 1);
    }

    std::vector<double> grid(total, 0.0);
    int32_t interiorVoxels = 0;
    int32_t occupiedVoxels = 0;
    for (std::size_t i = 0; i < total; ++i)
    {
        if (occupied[i] != 0u)
            ++occupiedVoxels;
        if (occupied[i] != 0u)
            grid[i] = 0.0;
        else if (exterior[i] != 0u)
            grid[i] = kInfinity;
        else
        {
            grid[i] = kInfinity;
            ++interiorVoxels;
        }
    }

    // 可分离平方距离变换：x → y → z。
    std::vector<double> f(static_cast<std::size_t>(res));
    std::vector<double> d(static_cast<std::size_t>(res));
    std::vector<int> v(static_cast<std::size_t>(res) + 1u);
    std::vector<double> z(static_cast<std::size_t>(res) + 1u);
    for (int32_t zi = 0; zi < res; ++zi)
        for (int32_t yi = 0; yi < res; ++yi)
        {
            for (int32_t x = 0; x < res; ++x)
                f[static_cast<std::size_t>(x)] = grid[static_cast<std::size_t>(index(x, yi, zi))];
            edt1d(f, d, v, z);
            for (int32_t x = 0; x < res; ++x)
                grid[static_cast<std::size_t>(index(x, yi, zi))] = d[static_cast<std::size_t>(x)];
        }
    for (int32_t zi = 0; zi < res; ++zi)
        for (int32_t xi = 0; xi < res; ++xi)
        {
            for (int32_t y = 0; y < res; ++y)
                f[static_cast<std::size_t>(y)] = grid[static_cast<std::size_t>(index(xi, y, zi))];
            edt1d(f, d, v, z);
            for (int32_t y = 0; y < res; ++y)
                grid[static_cast<std::size_t>(index(xi, y, zi))] = d[static_cast<std::size_t>(y)];
        }
    for (int32_t yi = 0; yi < res; ++yi)
        for (int32_t xi = 0; xi < res; ++xi)
        {
            for (int32_t zi = 0; zi < res; ++zi)
                f[static_cast<std::size_t>(zi)] = grid[static_cast<std::size_t>(index(xi, yi, zi))];
            edt1d(f, d, v, z);
            for (int32_t zi = 0; zi < res; ++zi)
                grid[static_cast<std::size_t>(index(xi, yi, zi))] = d[static_cast<std::size_t>(zi)];
        }

    distance_.assign(total, maxDistance_);
    for (std::size_t i = 0; i < total; ++i)
    {
        float value = static_cast<float>(std::sqrt(grid[i]) * static_cast<double>(voxelSize_));
        if (!std::isfinite(value))
            value = maxDistance_;
        value = std::min(value, maxDistance_);
        if (exterior[i] == 0u && occupied[i] == 0u)
            value = -value;
        distance_[i] = value;
    }

    const auto finished = std::chrono::steady_clock::now();
    stats_.resolution = res;
    stats_.occupiedVoxels = occupiedVoxels;
    stats_.interiorVoxels = interiorVoxels;
    stats_.voxelSize = voxelSize_;
    stats_.buildMilliseconds =
        std::chrono::duration<double, std::milli>(finished - started).count();
    return true;
}

float DistanceField::valueAt(int32_t x, int32_t y, int32_t z) const
{
    return distance_[static_cast<std::size_t>(index(x, y, z))];
}

float DistanceField::sample(const glm::vec3& worldPosition) const
{
    if (distance_.empty())
        return maxDistance_;
    const glm::vec3 local = (worldPosition - origin_) / voxelSize_;
    if (local.x < 0.0f || local.y < 0.0f || local.z < 0.0f || local.x >= float(resolution_ - 1) ||
        local.y >= float(resolution_ - 1) || local.z >= float(resolution_ - 1))
        return maxDistance_;

    const int32_t x0 = static_cast<int32_t>(std::floor(local.x));
    const int32_t y0 = static_cast<int32_t>(std::floor(local.y));
    const int32_t z0 = static_cast<int32_t>(std::floor(local.z));
    const int32_t x1 = std::min(x0 + 1, resolution_ - 1);
    const int32_t y1 = std::min(y0 + 1, resolution_ - 1);
    const int32_t z1 = std::min(z0 + 1, resolution_ - 1);
    const glm::vec3 t = local - glm::vec3(static_cast<float>(x0), static_cast<float>(y0),
                                          static_cast<float>(z0));

    const float c000 = valueAt(x0, y0, z0);
    const float c100 = valueAt(x1, y0, z0);
    const float c010 = valueAt(x0, y1, z0);
    const float c110 = valueAt(x1, y1, z0);
    const float c001 = valueAt(x0, y0, z1);
    const float c101 = valueAt(x1, y0, z1);
    const float c011 = valueAt(x0, y1, z1);
    const float c111 = valueAt(x1, y1, z1);
    const float c00 = c000 + (c100 - c000) * t.x;
    const float c10 = c010 + (c110 - c010) * t.x;
    const float c01 = c001 + (c101 - c001) * t.x;
    const float c11 = c011 + (c111 - c011) * t.x;
    const float c0 = c00 + (c10 - c00) * t.y;
    const float c1 = c01 + (c11 - c01) * t.y;
    return c0 + (c1 - c0) * t.z;
}

glm::vec3 DistanceField::sampleGradient(const glm::vec3& worldPosition, float step) const
{
    const float h = step > 0.0f ? step : voxelSize_;
    return glm::vec3(sample(worldPosition + glm::vec3(h, 0.0f, 0.0f)) -
                         sample(worldPosition - glm::vec3(h, 0.0f, 0.0f)),
                     sample(worldPosition + glm::vec3(0.0f, h, 0.0f)) -
                         sample(worldPosition - glm::vec3(0.0f, h, 0.0f)),
                     sample(worldPosition + glm::vec3(0.0f, 0.0f, h)) -
                         sample(worldPosition - glm::vec3(0.0f, 0.0f, h))) /
           (2.0f * h);
}

bool DistanceField::selfTest(std::string& report)
{
    report.clear();
    int checks = 0;
    int failures = 0;
    auto expect = [&](bool ok, const std::string& text)
    {
        ++checks;
        if (!ok)
            ++failures;
        report += std::string(ok ? "[ok] " : "[FAIL] ") + text + "\n";
    };
    auto near = [](float value, float expected, float tolerance)
    {
        return std::abs(value - expected) <= tolerance;
    };

    {
        const float radius = 1.0f;
        const auto triangles = makeSphere(glm::vec3(0.0f), radius, 48, 24);
        DistanceField field(96);
        std::string error;
        const bool built = field.build(triangles, glm::vec3(-radius), glm::vec3(radius), error);
        expect(built, "sphere build" + (built ? std::string() : (" failed: " + error)));
        if (built)
        {
            const float center = field.sample(glm::vec3(0.0f));
            expect(near(center, -radius, 0.15f),
                   "sphere center distance " + std::to_string(center) + " (expect ~-1)");
            const float outside = field.sample(glm::vec3(0.0f, 0.0f, 1.5f));
            expect(near(outside, 0.5f, 0.12f),
                   "sphere surface+0.5 distance " + std::to_string(outside) + " (expect ~0.5)");
            const float far = field.sample(glm::vec3(0.0f, 0.0f, 2.2f));
            expect(far > 1.0f, "sphere far distance " + std::to_string(far) + " (expect >1)");
            const glm::vec3 gradient = field.sampleGradient(glm::vec3(0.0f, 0.0f, 1.5f));
            expect(gradient.z > 0.5f && std::abs(gradient.x) < 0.2f,
                   "sphere gradient points outward (z=" + std::to_string(gradient.z) + ")");
            expect(field.stats().interiorVoxels > 1000,
                   "sphere interior voxels " + std::to_string(field.stats().interiorVoxels));
        }
    }
    {
        const glm::vec3 half(0.5f);
        const auto triangles = makeBox(glm::vec3(0.0f), half);
        DistanceField field(96);
        std::string error;
        const bool built = field.build(triangles, -half, half, error);
        expect(built, "box build" + (built ? std::string() : (" failed: " + error)));
        if (built)
        {
            const float center = field.sample(glm::vec3(0.0f));
            expect(near(center, -0.5f, 0.12f),
                   "box center distance " + std::to_string(center) + " (expect ~-0.5)");
            const float face = field.sample(glm::vec3(0.0f, 0.0f, 1.0f));
            expect(near(face, 0.5f, 0.12f),
                   "box face+0.5 distance " + std::to_string(face) + " (expect ~0.5)");
            const float corner = field.sample(glm::vec3(1.0f, 1.0f, 1.0f));
            expect(near(corner, 0.8660254f, 0.2f),
                   "box corner distance " + std::to_string(corner) + " (expect ~0.866)");
        }
    }
    {
        // 薄墙：一张 2x2 的四边形，验证体素化没有漏面。
        std::vector<glm::vec3> wall = {glm::vec3(-1.0f, -1.0f, 0.0f), glm::vec3(1.0f, -1.0f, 0.0f),
                                       glm::vec3(1.0f, 1.0f, 0.0f), glm::vec3(-1.0f, -1.0f, 0.0f),
                                       glm::vec3(1.0f, 1.0f, 0.0f), glm::vec3(-1.0f, 1.0f, 0.0f)};
        DistanceField field(96);
        std::string error;
        const bool built = field.build(wall, glm::vec3(-1.0f), glm::vec3(1.0f), error);
        expect(built, "wall build" + (built ? std::string() : (" failed: " + error)));
        if (built)
        {
            const float near = field.sample(glm::vec3(0.0f, 0.0f, 0.5f));
            expect(near > 0.2f && near < 0.7f,
                   "wall distance at 0.5 " + std::to_string(near) + " (expect 0.3~0.6)");
            const float behind = field.sample(glm::vec3(0.0f, 0.0f, -0.5f));
            expect(behind > 0.2f, "wall has no fake interior (behind=" + std::to_string(behind) + ")");
            expect(field.stats().occupiedVoxels > 100,
                   "wall occupied voxels " + std::to_string(field.stats().occupiedVoxels));
        }
    }
    {
        DistanceField field(32);
        std::string error;
        expect(!field.build({}, glm::vec3(0.0f), glm::vec3(1.0f), error),
               "empty triangle list is rejected");
    }

    char summary[160];
    std::snprintf(summary, sizeof(summary), "[distfield] %s | checks=%d failures=%d",
                  failures == 0 ? "PASS" : "FAIL", checks, failures);
    report += summary;
    report += "\n";
    return failures == 0;
}

} // namespace tiny
