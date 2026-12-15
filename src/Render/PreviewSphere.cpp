#include "Render/PreviewSphere.h"

#include "Core/AssetPath.h"

#include <stb_image.h>
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace
{
constexpr float kPi = 3.14159265358979323846f;

glm::vec3 environmentColor(const glm::vec3& dir)
{
    // 编辑器里没有场景，改用一条简单的天空/地面渐变当作 IBL 替身：
    // 上冷下暖，金属球靠它才有「反射到东西」的观感。
    const float up = std::clamp(dir.y * 0.5f + 0.5f, 0.0f, 1.0f);
    const glm::vec3 ground(0.035f, 0.033f, 0.030f);
    const glm::vec3 sky(0.16f, 0.19f, 0.24f);
    return glm::mix(ground, sky, up);
}

float luma(const glm::vec3& color)
{
    return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
}

// TD#33：贴图解码缓存。键 = 路径 + 字节数 + 最后写入时间，所以同一路径被改写
// （导入器覆盖同名图）也会重新解码。
std::mutex& decodeMutex()
{
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, std::shared_ptr<const MaterialPreviewSphere::PreviewImage>>& decodeCache()
{
    static std::unordered_map<std::string, std::shared_ptr<const MaterialPreviewSphere::PreviewImage>> cache;
    return cache;
}

// 双线性采样，uv 走 repeat。srgb=true 时逐通道 pow 2.2 转线性。
glm::vec4 sampleImage(const MaterialPreviewSphere::PreviewImage& image, float u, float v, bool srgb)
{
    const float w = static_cast<float>(image.width);
    const float h = static_cast<float>(image.height);
    const float fx = (u - std::floor(u)) * w - 0.5f;
    const float fy = (v - std::floor(v)) * h - 0.5f;
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const auto texel = [&](int x, int y) -> glm::vec4
    {
        const int ix = ((x % static_cast<int>(image.width)) + static_cast<int>(image.width)) % static_cast<int>(image.width);
        const int iy = ((y % static_cast<int>(image.height)) + static_cast<int>(image.height)) % static_cast<int>(image.height);
        const size_t offset = (static_cast<size_t>(iy) * image.width + static_cast<size_t>(ix)) * 4u;
        return glm::vec4(image.rgba[offset + 0], image.rgba[offset + 1],
            image.rgba[offset + 2], image.rgba[offset + 3]) / 255.0f;
    };

    glm::vec4 c = glm::mix(glm::mix(texel(x0, y0), texel(x0 + 1, y0), tx),
        glm::mix(texel(x0, y0 + 1), texel(x0 + 1, y0 + 1), tx), ty);
    if (srgb)
    {
        c.r = std::pow(std::clamp(c.r, 0.0f, 1.0f), 2.2f);
        c.g = std::pow(std::clamp(c.g, 0.0f, 1.0f), 2.2f);
        c.b = std::pow(std::clamp(c.b, 0.0f, 1.0f), 2.2f);
    }
    return c;
}

struct ShadingInputs
{
    glm::vec3 baseColor{ 1.0f };
    glm::vec3 shadingNormal{ 0.0f, 0.0f, 1.0f };
    float metallic = 0.0f;
    float roughness = 0.5f;
};
} // namespace

bool MaterialPreviewSphere::Key::operator==(const Key& other) const
{
    return baseColor == other.baseColor
        && metallic == other.metallic
        && roughness == other.roughness
        && albedoPath == other.albedoPath
        && normalPath == other.normalPath
        && metallicRoughnessPath == other.metallicRoughnessPath;
}

MaterialPreviewSphere::Key MaterialPreviewSphere::Key::fromMaterial(const Material& material)
{
    Key key;
    key.baseColor = material.baseColorFactor;
    key.metallic = material.metallicFactor;
    key.roughness = material.roughnessFactor;
    key.albedoPath = material.albedoMap ? material.albedoMap->getPath() : std::string();
    key.normalPath = material.normalMap ? material.normalMap->getPath() : std::string();
    key.metallicRoughnessPath = material.metallicRoughnessMap ? material.metallicRoughnessMap->getPath() : std::string();
    return key;
}

std::shared_ptr<const MaterialPreviewSphere::PreviewImage> MaterialPreviewSphere::decodeImage(const std::string& path)
{
    if (path.empty())
    {
        return {};
    }

    std::error_code ec;
    std::filesystem::path resolved(path);
    if (!std::filesystem::exists(resolved, ec))
    {
        // Texture::getPath() 多半是绝路径；相对路径按「资源根上一级」再试一次，
        // 与 AssetThumbnailCache 的缓存落点口径一致。
        const std::filesystem::path root = tiny::assetpath::resourceRoot();
        const std::filesystem::path candidate = root.parent_path() / resolved;
        if (std::filesystem::exists(candidate, ec))
        {
            resolved = candidate;
        }
    }
    if (!std::filesystem::exists(resolved, ec))
    {
        return {};
    }

    const uint64_t bytes = static_cast<uint64_t>(std::filesystem::file_size(resolved, ec));
    const auto writeTime = std::filesystem::last_write_time(resolved, ec);
    const std::string cacheKey = resolved.string() + "|" + std::to_string(bytes) + "|"
        + std::to_string(static_cast<long long>(writeTime.time_since_epoch().count()));
    {
        std::lock_guard<std::mutex> lock(decodeMutex());
        auto& cache = decodeCache();
        const auto it = cache.find(cacheKey);
        if (it != cache.end())
        {
            return it->second;
        }
    }

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load(resolved.string().c_str(), &width, &height, &channels, 4);
    if (pixels == nullptr || width <= 0 || height <= 0)
    {
        if (pixels != nullptr)
        {
            stbi_image_free(pixels);
        }
        return {};
    }

    auto image = std::make_shared<PreviewImage>();
    image->width = static_cast<uint32_t>(width);
    image->height = static_cast<uint32_t>(height);
    image->rgba.assign(pixels, pixels + static_cast<size_t>(width) * height * 4u);
    stbi_image_free(pixels);

    {
        std::lock_guard<std::mutex> lock(decodeMutex());
        auto& cache = decodeCache();
        if (cache.size() >= 64)
        {
            cache.clear();
        }
        cache[cacheKey] = image;
    }
    return image;
}

MaterialPreviewSphere::TextureSet MaterialPreviewSphere::texturesFromMaterial(const Material& material)
{
    TextureSet set;
    if (material.albedoMap)
    {
        set.albedo = decodeImage(material.albedoMap->getPath());
    }
    if (material.normalMap)
    {
        set.normal = decodeImage(material.normalMap->getPath());
    }
    if (material.metallicRoughnessMap)
    {
        set.metallicRoughness = decodeImage(material.metallicRoughnessMap->getPath());
    }
    return set;
}

MaterialPreviewSphere::MaterialPreviewSphere(Device& device, VkCommandPool commandPool)
    : vulkanDevice(device), pool(commandPool)
{
}

void MaterialPreviewSphere::renderPixels(const Key& key, uint32_t size, std::vector<uint8_t>& rgba,
    const TextureSet* textures)
{
    const uint32_t side = std::max<uint32_t>(size, 8);
    rgba.resize(static_cast<size_t>(side) * side * 4u);

    // TD#33：没传 textures 就按 Key 里的路径从缓存解析（面板路径由 update(Material)
    // 显式传，自检传内存图，两条路共用同一套采样口径）。
    TextureSet resolved;
    if (textures == nullptr)
    {
        resolved.albedo = decodeImage(key.albedoPath);
        resolved.normal = decodeImage(key.normalPath);
        resolved.metallicRoughness = decodeImage(key.metallicRoughnessPath);
        textures = &resolved;
    }
    const PreviewImage* albedoMap = textures->albedo ? textures->albedo.get() : nullptr;
    const PreviewImage* normalMap = textures->normal ? textures->normal.get() : nullptr;
    const PreviewImage* mrMap = textures->metallicRoughness ? textures->metallicRoughness.get() : nullptr;
    if (albedoMap != nullptr && !albedoMap->valid()) albedoMap = nullptr;
    if (normalMap != nullptr && !normalMap->valid()) normalMap = nullptr;
    if (mrMap != nullptr && !mrMap->valid()) mrMap = nullptr;

    const glm::vec3 base(std::clamp(key.baseColor.x, 0.0f, 1.0f),
        std::clamp(key.baseColor.y, 0.0f, 1.0f),
        std::clamp(key.baseColor.z, 0.0f, 1.0f));
    const float metallic = std::clamp(key.metallic, 0.0f, 1.0f);
    const float roughness = std::clamp(key.roughness, 0.04f, 1.0f);

    const glm::vec3 lightDirs[2] = {
        glm::normalize(glm::vec3(0.45f, 0.65f, 0.60f)),
        glm::normalize(glm::vec3(-0.55f, 0.15f, 0.40f)),
    };
    const float lightPower[2] = { 3.4f, 0.9f };

    const glm::vec3 origin(0.0f, 0.0f, 3.0f);
    for (uint32_t y = 0; y < side; ++y)
    {
        for (uint32_t x = 0; x < side; ++x)
        {
            const float fx = (static_cast<float>(x) + 0.5f) / static_cast<float>(side) * 2.0f - 1.0f;
            const float fy = 1.0f - (static_cast<float>(y) + 0.5f) / static_cast<float>(side) * 2.0f;
            const glm::vec3 dir = glm::normalize(glm::vec3(fx * 0.62f, fy * 0.62f, -1.0f));

            glm::vec3 color;
            const float b = 2.0f * glm::dot(origin, dir);
            const float c = glm::dot(origin, origin) - 1.0f;
            const float disc = b * b - 4.0f * c;
            if (disc <= 0.0f)
            {
                color = environmentColor(dir) * 0.55f;
            }
            else
            {
                const float t = (-b - std::sqrt(disc)) * 0.5f;
                const glm::vec3 hit = origin + dir * t;
                const glm::vec3 normal = glm::normalize(hit);
                const glm::vec3 view = -dir;

                ShadingInputs in;
                in.baseColor = base;
                in.metallic = metallic;
                in.roughness = roughness;
                in.shadingNormal = normal;

                // TD#33：球面等距 UV（u 绕 Y 轴、v 从北极向下），贴图按 UV 采样。
                const float u = 0.5f + std::atan2(normal.x, normal.z) / (2.0f * kPi);
                const float v = std::acos(std::clamp(normal.y, -1.0f, 1.0f)) / kPi;
                if (albedoMap != nullptr)
                {
                    const glm::vec4 texel = sampleImage(*albedoMap, u, v, true);
                    in.baseColor = base * glm::vec3(texel.r, texel.g, texel.b);
                }
                if (mrMap != nullptr)
                {
                    const glm::vec4 texel = sampleImage(*mrMap, u, v, false);
                    in.roughness = std::clamp(roughness * texel.g, 0.04f, 1.0f);
                    in.metallic = std::clamp(metallic * texel.b, 0.0f, 1.0f);
                }
                if (normalMap != nullptr)
                {
                    const glm::vec4 texel = sampleImage(*normalMap, u, v, false);
                    const glm::vec3 tangent = glm::normalize(glm::vec3(normal.z, 0.0f, -normal.x));
                    const glm::vec3 bitangent = glm::cross(normal, tangent);
                    const glm::vec3 tn = glm::vec3(texel.r, texel.g, texel.b) * 2.0f - 1.0f;
                    in.shadingNormal = glm::normalize(tangent * tn.x + bitangent * tn.y
                        + normal * std::max(tn.z, 0.05f));
                }

                const glm::vec3 f0 = glm::mix(glm::vec3(0.04f), in.baseColor, in.metallic);
                const float shininess = glm::mix(512.0f, 4.0f, in.roughness * in.roughness);
                const float NoV = std::max(glm::dot(in.shadingNormal, view), 1e-4f);

                glm::vec3 ambient = environmentColor(in.shadingNormal) * (1.0f - in.metallic) * 0.75f;
                color = in.baseColor * ambient;

                for (int i = 0; i < 2; ++i)
                {
                    const glm::vec3 lightDir = lightDirs[i];
                    const float NoL = std::max(glm::dot(in.shadingNormal, lightDir), 0.0f);
                    if (NoL <= 0.0f)
                    {
                        continue;
                    }
                    const glm::vec3 halfway = glm::normalize(lightDir + view);
                    const float NoH = std::max(glm::dot(in.shadingNormal, halfway), 0.0f);
                    const float spec = std::pow(NoH, shininess) * (shininess + 8.0f) / 8.0f;

                    color += in.baseColor * (1.0f - in.metallic) * lightPower[i] * NoL;
                    color += f0 * spec * lightPower[i] * NoL;
                }

                const glm::vec3 reflected = glm::reflect(-view, in.shadingNormal);
                const glm::vec3 envSpec = environmentColor(reflected) * (1.0f - in.roughness * 0.80f);
                const float fresnel = std::pow(1.0f - NoV, 5.0f);
                color += envSpec * (f0 + (glm::vec3(1.0f) - f0) * fresnel) * 2.4f;

                // 一点点轮廓光，让球体边缘不至于和背景糊在一起。
                color += in.baseColor * std::pow(1.0f - NoV, 3.0f) * 0.25f;
            }

            // Reinhard + gamma：预览要和最终画面的观感一致，不能直接输出线性值。
            glm::vec3 mapped = color / (glm::vec3(1.0f) + color);
            mapped = glm::pow(glm::clamp(mapped, 0.0f, 1.0f), glm::vec3(1.0f / 2.2f));

            const size_t offset = (static_cast<size_t>(y) * side + x) * 4u;
            rgba[offset + 0] = static_cast<uint8_t>(std::clamp(mapped.r, 0.0f, 1.0f) * 255.0f + 0.5f);
            rgba[offset + 1] = static_cast<uint8_t>(std::clamp(mapped.g, 0.0f, 1.0f) * 255.0f + 0.5f);
            rgba[offset + 2] = static_cast<uint8_t>(std::clamp(mapped.b, 0.0f, 1.0f) * 255.0f + 0.5f);
            rgba[offset + 3] = 255u;
        }
    }
}

bool MaterialPreviewSphere::update(const Material& material)
{
    const Key key = Key::fromMaterial(material);
    if (hasRendered && key == rendered)
    {
        return false;
    }
    const TextureSet textures = texturesFromMaterial(material);
    renderPixels(key, kResolution, pixels, &textures);
    previewTexture = std::make_unique<Texture>(vulkanDevice,
        pixels.data(),
        kResolution,
        kResolution,
        VK_FORMAT_R8G8B8A8_UNORM,
        pool);
    previewTexture->setPath("preview://material-sphere");

    rendered = key;
    hasRendered = true;
    return true;
}

bool MaterialPreviewSphere::update(const Key& key, const TextureSet* textures)
{
    if (hasRendered && key == rendered)
    {
        return false;
    }

    renderPixels(key, kResolution, pixels, textures);
    previewTexture = std::make_unique<Texture>(vulkanDevice,
        pixels.data(),
        kResolution,
        kResolution,
        VK_FORMAT_R8G8B8A8_UNORM,
        pool);
    previewTexture->setPath("preview://material-sphere");

    rendered = key;
    hasRendered = true;
    return true;
}

bool MaterialPreviewSphere::dumpPreviewPng(const Key& key, const std::string& outPath, std::string& report)
{
    const TextureSet textures = TextureSet{ decodeImage(key.albedoPath), decodeImage(key.normalPath),
        decodeImage(key.metallicRoughnessPath) };
    std::vector<uint8_t> pixels;
    renderPixels(key, kResolution, pixels, &textures);

    double meanLuma = 0.0;
    for (size_t i = 0; i + 3 < pixels.size(); i += 4)
    {
        meanLuma += 0.2126 * pixels[i + 0] + 0.7152 * pixels[i + 1] + 0.0722 * pixels[i + 2];
    }
    meanLuma /= static_cast<double>(pixels.size() / 4u);

    const bool written = stbi_write_png(outPath.c_str(), static_cast<int>(kResolution),
        static_cast<int>(kResolution), 4, pixels.data(), static_cast<int>(kResolution * 4u)) != 0;

    std::ostringstream stream;
    stream << (written ? "PASS" : "FAIL")
        << " | albedo=" << (key.albedoPath.empty() ? "-" : (textures.albedo ? "ok" : "missing"))
        << " normal=" << (key.normalPath.empty() ? "-" : (textures.normal ? "ok" : "missing"))
        << " mr=" << (key.metallicRoughnessPath.empty() ? "-" : (textures.metallicRoughness ? "ok" : "missing"))
        << " size=" << kResolution << "x" << kResolution
        << " meanLuma=" << meanLuma
        << " out=" << outPath;
    report = stream.str();
    return written;
}

bool MaterialPreviewSphere::selfTest(std::string& report)
{
    std::vector<uint8_t> red;
    std::vector<uint8_t> blue;
    Key redKey;
    redKey.baseColor = glm::vec4(0.90f, 0.10f, 0.10f, 1.0f);
    redKey.metallic = 0.0f;
    redKey.roughness = 0.45f;
    Key blueKey = redKey;
    blueKey.baseColor = glm::vec4(0.10f, 0.15f, 0.90f, 1.0f);

    constexpr uint32_t side = 32;
    renderPixels(redKey, side, red);
    renderPixels(blueKey, side, blue);

    double redR = 0.0, redB = 0.0, blueR = 0.0, blueB = 0.0;
    for (size_t i = 0; i < red.size(); i += 4)
    {
        redR += red[i + 0];
        redB += red[i + 2];
        blueR += blue[i + 0];
        blueB += blue[i + 2];
    }
    const double count = static_cast<double>(red.size() / 4);
    redR /= count;
    redB /= count;
    blueR /= count;
    blueB /= count;

    // 粗糙度必须能从均值上看出来：金属球的观感几乎只由环境反射的锐利程度决定，
    // 所以用 metallic=1 的镜面档（0.05）与全粗糙档（0.95）对比。
    Key mirrorKey;
    mirrorKey.baseColor = glm::vec4(0.95f, 0.80f, 0.55f, 1.0f);
    mirrorKey.metallic = 1.0f;
    mirrorKey.roughness = 0.05f;
    Key roughKey = mirrorKey;
    roughKey.roughness = 0.95f;
    std::vector<uint8_t> mirrorPixels;
    std::vector<uint8_t> roughPixels;
    renderPixels(mirrorKey, side, mirrorPixels);
    renderPixels(roughKey, side, roughPixels);
    double mirrorMean = 0.0;
    double roughMean = 0.0;
    double mirrorMax = 0.0;
    double roughMax = 0.0;
    for (size_t i = 0; i < mirrorPixels.size(); i += 4)
    {
        mirrorMean += mirrorPixels[i + 0] + mirrorPixels[i + 1] + mirrorPixels[i + 2];
        roughMean += roughPixels[i + 0] + roughPixels[i + 1] + roughPixels[i + 2];
        const double mirrorLuma = 0.2126 * mirrorPixels[i + 0] + 0.7152 * mirrorPixels[i + 1] + 0.0722 * mirrorPixels[i + 2];
        const double roughLuma = 0.2126 * roughPixels[i + 0] + 0.7152 * roughPixels[i + 1] + 0.0722 * roughPixels[i + 2];
        mirrorMax = std::max(mirrorMax, mirrorLuma);
        roughMax = std::max(roughMax, roughLuma);
    }
    mirrorMean /= count * 3.0;
    roughMean /= count * 3.0;
    const double roughnessShift = roughMean - mirrorMean;

    // 粗糙度的判据：整体均值必须随粗糙度上升而下降（镜面档把环境反射集中在高光里，
    // 峰值会饱和到 255，所以峰值不可用；均值差 >= 1/255 才说明不是抖动）。
    const bool scalarOk = (redR > redB + 4.0) && (blueB > blueR + 4.0)
        && (roughnessShift < -1.0) && (mirrorMax >= roughMax);

    // TD#33：贴图采样三件套 —— 内存图（不依赖资源目录），逐项与「不带贴图」对比。
    auto makeImage = [](uint32_t width, uint32_t height, int pattern) -> std::shared_ptr<PreviewImage>
    {
        auto image = std::make_shared<PreviewImage>();
        image->width = width;
        image->height = height;
        image->rgba.assign(static_cast<size_t>(width) * height * 4u, 255u);
        for (uint32_t y = 0; y < height; ++y)
        {
            for (uint32_t x = 0; x < width; ++x)
            {
                const size_t o = (static_cast<size_t>(y) * width + x) * 4u;
                uint8_t r = 128, g = 128, b = 255;
                if (pattern == 0) // albedo: 4x4 棋盘
                {
                    const int cell = static_cast<int>((x / 4u) + (y / 4u)) & 1;
                    r = g = b = cell ? 235 : 30;
                }
                else if (pattern == 3) // albedo: 纯白（乘法恒等元）
                {
                    r = g = b = 255;
                }
                else if (pattern == 1) // normal: 朝 +T 斜 0.25 的平面法线
                {
                    r = 160; g = 128; b = 255;
                }
                else // metallicRoughness: 左半镜面金属、右半粗糙介质
                {
                    if (x < width / 2u)
                    {
                        r = 255; g = 20; b = 255;
                    }
                    else
                    {
                        r = 255; g = 235; b = 0;
                    }
                }
                image->rgba[o + 0] = r;
                image->rgba[o + 1] = g;
                image->rgba[o + 2] = b;
            }
        }
        return image;
    };

    const auto stats = [&](const std::vector<uint8_t>& pixels, double& meanOut, double& stdOut)
    {
        const size_t n = pixels.size() / 4u;
        double sum = 0.0;
        double sumSq = 0.0;
        for (size_t i = 0; i + 3 < pixels.size(); i += 4)
        {
            const double l = 0.2126 * pixels[i + 0] + 0.7152 * pixels[i + 1] + 0.0722 * pixels[i + 2];
            sum += l;
            sumSq += l * l;
        }
        meanOut = sum / static_cast<double>(n);
        stdOut = std::sqrt(std::max(sumSq / static_cast<double>(n) - meanOut * meanOut, 0.0));
    };

    Key texturedKey;
    texturedKey.baseColor = glm::vec4(0.85f, 0.85f, 0.85f, 1.0f);
    texturedKey.metallic = 0.0f;
    texturedKey.roughness = 0.5f;
    std::vector<uint8_t> plainPixels;
    renderPixels(texturedKey, side, plainPixels);

    TextureSet albedoSet;
    albedoSet.albedo = makeImage(16, 16, 0);
    std::vector<uint8_t> albedoPixels;
    renderPixels(texturedKey, side, albedoPixels, &albedoSet);

    TextureSet normalSet;
    normalSet.normal = makeImage(8, 8, 1);
    std::vector<uint8_t> normalPixels;
    renderPixels(texturedKey, side, normalPixels, &normalSet);
    TextureSet flatNormalSet;
    auto flatNormal = std::make_shared<PreviewImage>();
    flatNormal->width = 8;
    flatNormal->height = 8;
    flatNormal->rgba.assign(8u * 8u * 4u, 255u);
    for (size_t i = 0; i < 8u * 8u; ++i)
    {
        flatNormal->rgba[i * 4u + 0] = 128;
        flatNormal->rgba[i * 4u + 1] = 128;
        flatNormal->rgba[i * 4u + 2] = 255;
    }
    flatNormalSet.normal = flatNormal;
    std::vector<uint8_t> flatNormalPixels;
    renderPixels(texturedKey, side, flatNormalPixels, &flatNormalSet);

    Key mrKey;
    mrKey.baseColor = glm::vec4(0.85f, 0.85f, 0.85f, 1.0f);
    mrKey.metallic = 1.0f;
    mrKey.roughness = 0.5f;
    TextureSet mrSet;
    mrSet.metallicRoughness = makeImage(16, 16, 2);
    std::vector<uint8_t> mrPlainPixels;
    std::vector<uint8_t> mrPixels;
    renderPixels(mrKey, side, mrPlainPixels);
    renderPixels(mrKey, side, mrPixels, &mrSet);

    double plainMean = 0.0, plainStd = 0.0;
    double albedoMean = 0.0, albedoStd = 0.0;
    double normalMean = 0.0, normalStd = 0.0;
    double flatNormalMean = 0.0, flatNormalStd = 0.0;
    double mrPlainMean = 0.0, mrPlainStd = 0.0;
    double mrMean = 0.0, mrStd = 0.0;
    stats(plainPixels, plainMean, plainStd);
    stats(albedoPixels, albedoMean, albedoStd);
    stats(normalPixels, normalMean, normalStd);
    stats(flatNormalPixels, flatNormalMean, flatNormalStd);
    stats(mrPlainPixels, mrPlainMean, mrPlainStd);
    stats(mrPixels, mrMean, mrStd);

    // 白色 albedo 必须与「不带贴图」逐像素一致（albedo 是乘性的，白=1.0）——
    // 这条同时卡住采样坐标、sRGB 转换与乘法口径。
    TextureSet whiteSet;
    whiteSet.albedo = makeImage(4, 4, 3);
    std::vector<uint8_t> whitePixels;
    renderPixels(texturedKey, side, whitePixels, &whiteSet);
    int whiteMaxDiff = 0;
    for (size_t i = 0; i < whitePixels.size(); ++i)
    {
        whiteMaxDiff = std::max(whiteMaxDiff, std::abs(static_cast<int>(whitePixels[i]) - static_cast<int>(plainPixels[i])));
    }

    const double albedoShift = albedoMean - plainMean;
    const double normalShift = normalMean - flatNormalMean;
    const double mrShift = mrMean - mrPlainMean;
    const double flatNormalDelta = flatNormalMean - plainMean;
    const bool textureOk = (whiteMaxDiff == 0)
        && (std::abs(albedoShift) > 2.0)
        && (std::abs(flatNormalDelta) < 1.0)
        && (std::abs(normalShift) > 0.2)
        && (std::abs(mrShift) > 1.0);

    const bool ok = scalarOk && textureOk;
    std::ostringstream stream;
    stream << (ok ? "PASS" : "FAIL")
        << " | red=(r " << redR << " b " << redB << ")"
        << " blue=(r " << blueR << " b " << blueB << ")"
        << " mirror=" << mirrorMean << " rough=" << roughMean
        << " peak=(mirror " << mirrorMax << " rough " << roughMax << ")"
        << " roughness_shift=" << roughnessShift
        << " | tex albedoShift=" << albedoShift << " whiteMaxDiff=" << whiteMaxDiff
        << " flatNormalDelta=" << flatNormalDelta
        << " normalShift=" << normalShift
        << " mrShift=" << mrShift
        << " texOk=" << (textureOk ? 1 : 0);
    report = stream.str();
    return ok;
}
