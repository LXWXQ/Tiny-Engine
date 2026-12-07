#include "Render/PreviewSphere.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace
{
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
} // namespace

bool MaterialPreviewSphere::Key::operator==(const Key& other) const
{
return baseColor == other.baseColor
&& metallic == other.metallic
&& roughness == other.roughness;
}

MaterialPreviewSphere::Key MaterialPreviewSphere::Key::fromMaterial(const Material& material)
{
Key key;
key.baseColor = material.baseColorFactor;
key.metallic = material.metallicFactor;
key.roughness = material.roughnessFactor;
return key;
}

MaterialPreviewSphere::MaterialPreviewSphere(Device& device, VkCommandPool commandPool)
: vulkanDevice(device), pool(commandPool)
{
}

void MaterialPreviewSphere::renderPixels(const Key& key, uint32_t size, std::vector<uint8_t>& rgba)
{
const uint32_t side = std::max<uint32_t>(size, 8);
rgba.resize(static_cast<size_t>(side) * side * 4u);

const glm::vec3 base(std::clamp(key.baseColor.x, 0.0f, 1.0f),
std::clamp(key.baseColor.y, 0.0f, 1.0f),
std::clamp(key.baseColor.z, 0.0f, 1.0f));
const float metallic = std::clamp(key.metallic, 0.0f, 1.0f);
const float roughness = std::clamp(key.roughness, 0.04f, 1.0f);

const glm::vec3 f0 = glm::mix(glm::vec3(0.04f), base, metallic);
const float shininess = glm::mix(512.0f, 4.0f, roughness * roughness);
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
const float NoV = std::max(glm::dot(normal, view), 1e-4f);

glm::vec3 ambient = environmentColor(normal) * (1.0f - metallic) * 0.75f;
color = base * ambient;

for (int i = 0; i < 2; ++i)
{
const glm::vec3 lightDir = lightDirs[i];
const float NoL = std::max(glm::dot(normal, lightDir), 0.0f);
if (NoL <= 0.0f)
{
continue;
}
const glm::vec3 halfway = glm::normalize(lightDir + view);
const float NoH = std::max(glm::dot(normal, halfway), 0.0f);
const float spec = std::pow(NoH, shininess) * (shininess + 8.0f) / 8.0f;

color += base * (1.0f - metallic) * lightPower[i] * NoL;
color += f0 * spec * lightPower[i] * NoL;
}

const glm::vec3 reflected = glm::reflect(-view, normal);
const glm::vec3 envSpec = environmentColor(reflected) * (1.0f - roughness * 0.80f);
const float fresnel = std::pow(1.0f - NoV, 5.0f);
color += envSpec * (f0 + (glm::vec3(1.0f) - f0) * fresnel) * 2.4f;

// 一点点轮廓光，让球体边缘不至于和背景糊在一起。
color += base * std::pow(1.0f - NoV, 3.0f) * 0.25f;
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
return update(Key::fromMaterial(material));
}

bool MaterialPreviewSphere::update(const Key& key)
{
if (hasRendered && key == rendered)
{
return false;
}

renderPixels(key, kResolution, pixels);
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
    // 峰值会饱和到 255，所以峰值不可用；均值差 ≥ 1/255 才说明不是抖动）。
    const bool ok = (redR > redB + 4.0) && (blueB > blueR + 4.0)
        && (roughnessShift < -1.0) && (mirrorMax >= roughMax);
    std::ostringstream stream;
    stream << (ok ? "PASS" : "FAIL")
        << " | red=(r " << redR << " b " << redB << ")"
        << " blue=(r " << blueR << " b " << blueB << ")"
        << " mirror=" << mirrorMean << " rough=" << roughMean
        << " peak=(mirror " << mirrorMax << " rough " << roughMax << ")"
        << " roughness_shift=" << roughnessShift;
    report = stream.str();
    return ok;
}
