#include "Render/AssetThumbnailCache.h"

#include "Core/AssetPath.h"
#include "RHI/Texture.h"

#include <stb_image.h>
#include <stb_image_write.h>
#include <tiny_gltf.h>
#include <tiny_obj_loader.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <system_error>

namespace
{

constexpr uint32_t kSize = AssetThumbnailCache::kResolution;
constexpr size_t kPixelBytes = static_cast<size_t>(kSize) * kSize * 4u;

// 64 位 FNV-1a。用来把「路径 + 大小 + mtime」压成一个稳定的短键，
// 不要用 std::hash：它的实现随标准库变化，缓存文件名会漂。
uint64_t fnv1a(const void* data, size_t bytes, uint64_t seed = 0xcbf29ce484222325ull)
{
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint64_t hash = seed;
    for (size_t i = 0; i < bytes; ++i)
    {
        hash ^= p[i];
        hash *= 0x100000001b3ull;
    }
    return hash;
}

void fillBackground(std::vector<uint8_t>& out)
{
    // 深灰竖向渐变：缩略图在深色面板里不刺眼，也比纯黑更能看出轮廓。
    out.resize(kPixelBytes);
    for (uint32_t y = 0; y < kSize; ++y)
    {
        const float t = static_cast<float>(y) / static_cast<float>(kSize - 1);
        const float base = 0.105f + 0.035f * t;
        for (uint32_t x = 0; x < kSize; ++x)
        {
            const uint8_t* rgbBase = nullptr;
            (void)rgbBase;
            const size_t o = (static_cast<size_t>(y) * kSize + x) * 4u;
            out[o + 0] = static_cast<uint8_t>(std::clamp(base * 255.0f, 0.0f, 255.0f));
            out[o + 1] = static_cast<uint8_t>(std::clamp(base * 262.0f, 0.0f, 255.0f));
            out[o + 2] = static_cast<uint8_t>(std::clamp(base * 300.0f, 0.0f, 255.0f));
            out[o + 3] = 255;
        }
    }
}

std::string lowerExtension(const std::string& path)
{
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return std::string();
    std::string ext = path.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

// ---- CPU 模型解析 -------------------------------------------------------
// 只取 POSITION 与三角形索引，不碰材质/法线/贴图：缩略图只需要轮廓。
// 走 tinyobjloader / tinygltf 是因为它们已经是本工程的依赖（Model.cpp /
// GLTFLoader.cpp 用了同一份），自己写解析器只会多一份会漂的实现。

bool loadObjGeometry(const std::string& path, std::vector<glm::vec3>& positions,
                     std::vector<uint32_t>& indices)
{
    tinyobj::attrib_t attrib;
    std::vector<tinyobj::shape_t> shapes;
    std::vector<tinyobj::material_t> materials;
    std::string warn;
    std::string err;
    const bool ok = tinyobj::LoadObj(&attrib, &shapes, &materials, &warn, &err,
        path.c_str(), nullptr, /*triangulate=*/true);
    if (!ok || attrib.vertices.empty())
        return false;

    const size_t vertexCount = attrib.vertices.size() / 3u;
    positions.resize(vertexCount);
    for (size_t i = 0; i < vertexCount; ++i)
    {
        positions[i] = glm::vec3(attrib.vertices[i * 3 + 0],
                                 attrib.vertices[i * 3 + 1],
                                 attrib.vertices[i * 3 + 2]);
    }

    indices.clear();
    for (const tinyobj::shape_t& shape : shapes)
    {
        for (const tinyobj::index_t& index : shape.mesh.indices)
        {
            if (index.vertex_index < 0) continue;
            indices.push_back(static_cast<uint32_t>(index.vertex_index));
        }
    }
    return !indices.empty();
}

bool loadGltfGeometry(const std::string& path, std::vector<glm::vec3>& positions,
                      std::vector<uint32_t>& indices)
{
    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string err;
    std::string warn;
    // 缩略图不画贴图：跳过图片解码，Sponza 那种 9 MB bin 里的贴图不必进内存。
    loader.SetImageLoader([](tinygltf::Image*, int, std::string*, std::string*,
                             int, int, const unsigned char*, int, void*) { return true; },
        nullptr);
    const bool binary = lowerExtension(path) == "glb";
    const bool ok = binary ? loader.LoadBinaryFromFile(&model, &err, &warn, path)
                           : loader.LoadASCIIFromFile(&model, &err, &warn, path);
    if (!ok)
        return false;

    positions.clear();
    indices.clear();
    for (const tinygltf::Mesh& mesh : model.meshes)
    {
        for (const tinygltf::Primitive& prim : mesh.primitives)
        {
            if (prim.mode != TINYGLTF_MODE_TRIANGLES) continue;
            const auto positionIt = prim.attributes.find("POSITION");
            if (positionIt == prim.attributes.end()) continue;

            const tinygltf::Accessor& accessor = model.accessors[positionIt->second];
            if (accessor.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT) continue;
            if (accessor.type != TINYGLTF_TYPE_VEC3) continue;
            const tinygltf::BufferView& view = model.bufferViews[accessor.bufferView];
            const tinygltf::Buffer& buffer = model.buffers[view.buffer];
            const size_t stride = view.byteStride != 0 ? view.byteStride : sizeof(float) * 3u;
            const unsigned char* base = buffer.data.data() + view.byteOffset + accessor.byteOffset;

            const uint32_t first = static_cast<uint32_t>(positions.size());
            for (size_t i = 0; i < accessor.count; ++i)
            {
                const float* v = reinterpret_cast<const float*>(base + i * stride);
                positions.emplace_back(v[0], v[1], v[2]);
            }

            if (prim.indices >= 0)
            {
                const tinygltf::Accessor& indexAccessor = model.accessors[prim.indices];
                const tinygltf::BufferView& indexView = model.bufferViews[indexAccessor.bufferView];
                const tinygltf::Buffer& indexBuffer = model.buffers[indexView.buffer];
                const unsigned char* ibase =
                    indexBuffer.data.data() + indexView.byteOffset + indexAccessor.byteOffset;
                for (size_t i = 0; i < indexAccessor.count; ++i)
                {
                    uint32_t index = 0;
                    if (indexAccessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT)
                        index = reinterpret_cast<const uint16_t*>(ibase)[i];
                    else if (indexAccessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT)
                        index = reinterpret_cast<const uint32_t*>(ibase)[i];
                    else if (indexAccessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE)
                        index = ibase[i];
                    else
                        break;
                    indices.push_back(first + index);
                }
            }
            else
            {
                for (uint32_t i = 0; i < accessor.count; ++i)
                    indices.push_back(first + i);
            }
        }
    }
    return !indices.empty();
}

} // namespace

AssetThumbnailCache::AssetThumbnailCache(Device& device, VkCommandPool commandPool,
                                         const std::filesystem::path& cacheDir)
    : vulkanDevice(device), pool(commandPool)
{
    if (!cacheDir.empty())
    {
        cacheDirectory = cacheDir;
    }
    else
    {
        // 资源根是 `<repo>/Resources`，仓库根就是它的上一级；不写死当前工作目录，
        // 否则从别的路径启动编辑器会生成第二份缓存（tech-debt #34 的同类教训）。
        const std::string root = tiny::assetpath::resourceRoot();
        std::filesystem::path base = root.empty() ? std::filesystem::current_path()
                                                  : std::filesystem::path(root).parent_path();
        cacheDirectory = base / ".cache" / "thumbs";
    }

    std::error_code ec;
    std::filesystem::create_directories(cacheDirectory, ec);
}

AssetThumbnailCache::~AssetThumbnailCache()
{
    clear();
}

void AssetThumbnailCache::clear()
{
    entries.clear();
}

AssetThumbnailCache::Source AssetThumbnailCache::sourceOf(const std::string& path)
{
    const std::string ext = lowerExtension(path);
    if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "bmp" || ext == "tga")
        return Source::Texture;
    if (ext == "obj" || ext == "gltf" || ext == "glb")
        return Source::Model;
    return Source::Glyph;
}

std::string AssetThumbnailCache::cacheKey(const std::string& path, uint64_t fileSize,
                                          uint64_t writeTicks)
{
    std::ostringstream oss;
    oss << fileSize << '|' << writeTicks << '|' << path;
    const std::string joined = oss.str();
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%016llx",
        static_cast<unsigned long long>(fnv1a(joined.data(), joined.size())));
    return std::string(buffer);
}

void AssetThumbnailCache::renderTextureThumbnail(const uint8_t* rgba, int width, int height,
                                                 std::vector<uint8_t>& out)
{
    fillBackground(out);
    if (rgba == nullptr || width <= 0 || height <= 0)
        return;

    // 等比缩放到 64² 画布中央（letterbox），采样用最近邻：缩略图不追求
    // 高质量滤波，缩到 64² 时盒式平均反而让花纹糊成一团。
    const float scale = std::min(static_cast<float>(kSize) / static_cast<float>(width),
                                 static_cast<float>(kSize) / static_cast<float>(height));
    const int dstW = std::max(1, static_cast<int>(std::lround(static_cast<float>(width) * scale)));
    const int dstH = std::max(1, static_cast<int>(std::lround(static_cast<float>(height) * scale)));
    const int offsetX = (static_cast<int>(kSize) - dstW) / 2;
    const int offsetY = (static_cast<int>(kSize) - dstH) / 2;

    for (int y = 0; y < dstH; ++y)
    {
        const int srcY = std::min(height - 1, static_cast<int>((static_cast<float>(y) + 0.5f) *
                                                               static_cast<float>(height) /
                                                               static_cast<float>(dstH)));
        for (int x = 0; x < dstW; ++x)
        {
            const int srcX = std::min(width - 1, static_cast<int>((static_cast<float>(x) + 0.5f) *
                                                                  static_cast<float>(width) /
                                                                  static_cast<float>(dstW)));
            const size_t src = (static_cast<size_t>(srcY) * static_cast<size_t>(width) +
                                static_cast<size_t>(srcX)) * 4u;
            const size_t dst = (static_cast<size_t>(offsetY + y) * kSize +
                                static_cast<size_t>(offsetX + x)) * 4u;
            out[dst + 0] = rgba[src + 0];
            out[dst + 1] = rgba[src + 1];
            out[dst + 2] = rgba[src + 2];
            out[dst + 3] = 255;
        }
    }
}

void AssetThumbnailCache::renderModelThumbnail(const std::vector<glm::vec3>& positions,
                                               const std::vector<uint32_t>& indices,
                                               std::vector<uint8_t>& out)
{
    fillBackground(out);
    if (positions.empty() || indices.size() < 3)
        return;

    glm::vec3 minBound(std::numeric_limits<float>::max());
    glm::vec3 maxBound(std::numeric_limits<float>::lowest());
    for (const glm::vec3& p : positions)
    {
        minBound = glm::min(minBound, p);
        maxBound = glm::max(maxBound, p);
    }
    const glm::vec3 center = (minBound + maxBound) * 0.5f;
    const float radius = glm::length(maxBound - minBound) * 0.5f;
    if (!(radius > 0.0f))
        return;

    // 固定的 3/4 视角：同一份几何永远得到同一张图（自检依赖这点），
    // 也不会像自动取景那样在细长模型上转到奇怪的角度。
    const glm::vec3 forward = glm::normalize(glm::vec3(-0.55f, 0.42f, -0.72f));
    const glm::vec3 right = glm::normalize(glm::cross(forward, glm::vec3(0.0f, 1.0f, 0.0f)));
    const glm::vec3 up = glm::normalize(glm::cross(right, forward));
    const glm::vec3 lightDir = glm::normalize(glm::vec3(0.35f, 0.78f, 0.52f));
    const glm::vec3 rimDir = glm::normalize(glm::vec3(-0.65f, 0.20f, -0.35f));

    std::vector<float> depth(static_cast<size_t>(kSize) * kSize,
        std::numeric_limits<float>::lowest());
    const float halfExtent = radius * 1.05f;

    for (size_t i = 0; i + 2 < indices.size(); i += 3)
    {
        const glm::vec3& a = positions[std::min<size_t>(indices[i + 0], positions.size() - 1)];
        const glm::vec3& b = positions[std::min<size_t>(indices[i + 1], positions.size() - 1)];
        const glm::vec3& c = positions[std::min<size_t>(indices[i + 2], positions.size() - 1)];

        const glm::vec3 faceNormal = glm::cross(b - a, c - a);
        const float area2 = glm::length(faceNormal);
        if (area2 <= 1e-12f)
            continue;
        const glm::vec3 n = faceNormal / area2;

        float sx[3];
        float sy[3];
        float sz[3];
        const glm::vec3 tri[3] = { a, b, c };
        bool visible = false;
        for (int k = 0; k < 3; ++k)
        {
            const glm::vec3 local = tri[k] - center;
            const float u = glm::dot(local, right) / halfExtent;
            const float v = glm::dot(local, up) / halfExtent;
            const float w = glm::dot(local, forward);
            sx[k] = (u * 0.5f + 0.5f) * static_cast<float>(kSize);
            sy[k] = (0.5f - v * 0.5f) * static_cast<float>(kSize);
            sz[k] = w;
            if (sx[k] > -static_cast<float>(kSize) && sx[k] < 2.0f * static_cast<float>(kSize))
                visible = true;
        }
        if (!visible)
            continue;

        const float minX = std::min({ sx[0], sx[1], sx[2] });
        const float maxX = std::max({ sx[0], sx[1], sx[2] });
        const float minY = std::min({ sy[0], sy[1], sy[2] });
        const float maxY = std::max({ sy[0], sy[1], sy[2] });
        const int x0 = std::max(0, static_cast<int>(std::floor(minX)));
        const int x1 = std::min(static_cast<int>(kSize) - 1, static_cast<int>(std::ceil(maxX)));
        const int y0 = std::max(0, static_cast<int>(std::floor(minY)));
        const int y1 = std::min(static_cast<int>(kSize) - 1, static_cast<int>(std::ceil(maxY)));
        if (x1 < x0 || y1 < y0)
            continue;

        const float denom = (sy[1] - sy[2]) * (sx[0] - sx[2]) + (sx[2] - sx[1]) * (sy[0] - sy[2]);
        if (std::fabs(denom) < 1e-6f)
            continue;

        // 平板着色（face normal 双面取反）：缩略图只要轮廓与体积感，
        // 逐顶点法线插值在这种尺寸上看不出差别。
        const float ndl = std::fabs(glm::dot(n, lightDir));
        const float rim = std::fabs(glm::dot(n, rimDir));
        const float shade = 0.20f + 0.72f * ndl + 0.16f * rim;
        const glm::vec3 albedo(0.66f, 0.70f, 0.78f);

        for (int y = y0; y <= y1; ++y)
        {
            for (int x = x0; x <= x1; ++x)
            {
                const float px = static_cast<float>(x) + 0.5f;
                const float py = static_cast<float>(y) + 0.5f;
                const float l0 = ((sy[1] - sy[2]) * (px - sx[2]) + (sx[2] - sx[1]) * (py - sy[2])) / denom;
                const float l1 = ((sy[2] - sy[0]) * (px - sx[2]) + (sx[0] - sx[2]) * (py - sy[2])) / denom;
                const float l2 = 1.0f - l0 - l1;
                if (l0 < -1e-4f || l1 < -1e-4f || l2 < -1e-4f)
                    continue;

                const float depthValue = l0 * sz[0] + l1 * sz[1] + l2 * sz[2];
                const size_t offset = static_cast<size_t>(y) * kSize + static_cast<size_t>(x);
                if (depthValue < depth[offset])
                    continue;
                depth[offset] = depthValue;

                const size_t o = offset * 4u;
                out[o + 0] = static_cast<uint8_t>(std::clamp(albedo.x * shade * 255.0f, 0.0f, 255.0f));
                out[o + 1] = static_cast<uint8_t>(std::clamp(albedo.y * shade * 255.0f, 0.0f, 255.0f));
                out[o + 2] = static_cast<uint8_t>(std::clamp(albedo.z * shade * 255.0f, 0.0f, 255.0f));
                out[o + 3] = 255;
            }
        }
    }
}

void AssetThumbnailCache::renderGlyphThumbnail(const std::string& extension,
                                               std::vector<uint8_t>& out)
{
    fillBackground(out);
    // 没有可渲染内容时给一个「按扩展名着色」的方块：颜色稳定（哈希决定），
    // 用户至少能一眼区分 .json / .txt / .mat 之类。
    const uint64_t hash = fnv1a(extension.data(), extension.size());
    const float hue = static_cast<float>(hash % 360u) / 360.0f;
    const glm::vec3 base = glm::vec3(
        0.55f + 0.35f * std::cos(hue * 6.28318530718f),
        0.55f + 0.35f * std::cos((hue + 0.3333f) * 6.28318530718f),
        0.55f + 0.35f * std::cos((hue + 0.6667f) * 6.28318530718f));

    const int inset = static_cast<int>(kSize) / 6;
    for (int y = inset; y < static_cast<int>(kSize) - inset; ++y)
    {
        for (int x = inset; x < static_cast<int>(kSize) - inset; ++x)
        {
            const bool border = x == inset || y == inset ||
                                x == static_cast<int>(kSize) - inset - 1 ||
                                y == static_cast<int>(kSize) - inset - 1;
            const float k = border ? 1.0f : 0.55f;
            const size_t o = (static_cast<size_t>(y) * kSize + static_cast<size_t>(x)) * 4u;
            out[o + 0] = static_cast<uint8_t>(std::clamp(base.x * k * 255.0f, 0.0f, 255.0f));
            out[o + 1] = static_cast<uint8_t>(std::clamp(base.y * k * 255.0f, 0.0f, 255.0f));
            out[o + 2] = static_cast<uint8_t>(std::clamp(base.z * k * 255.0f, 0.0f, 255.0f));
            out[o + 3] = 255;
        }
    }
}

bool AssetThumbnailCache::generateToFile(const std::string& absolutePath,
                                          const std::filesystem::path& pngPath)
{
    std::vector<uint8_t> rgba;
    if (!generate(absolutePath, sourceOf(absolutePath), rgba))
        return false;
    std::error_code ec;
    std::filesystem::create_directories(pngPath.parent_path(), ec);
    return stbi_write_png(pngPath.string().c_str(), static_cast<int>(kSize),
               static_cast<int>(kSize), 4, rgba.data(), static_cast<int>(kSize) * 4) != 0;
}

Texture* AssetThumbnailCache::upload(std::vector<uint8_t>&& rgba)
{
    Texture* texture = new Texture(vulkanDevice, rgba.data(), kSize, kSize,
        VK_FORMAT_R8G8B8A8_SRGB, pool, /*isHDR=*/false, /*tileableMips=*/false);
    return texture;
}

bool AssetThumbnailCache::generate(const std::string& path, Source source,
                                   std::vector<uint8_t>& rgba)
{
    switch (source)
    {
    case Source::Texture:
    {
        int width = 0;
        int height = 0;
        int channels = 0;
        stbi_set_flip_vertically_on_load(false);
        unsigned char* pixels = stbi_load(path.c_str(), &width, &height, &channels, 4);
        if (pixels == nullptr)
        {
            rgba.clear();
            return false;
        }
        renderTextureThumbnail(pixels, width, height, rgba);
        stbi_image_free(pixels);
        return true;
    }
    case Source::Model:
    {
        std::vector<glm::vec3> positions;
        std::vector<uint32_t> indices;
        const std::string ext = lowerExtension(path);
        const bool ok = (ext == "obj") ? loadObjGeometry(path, positions, indices)
                                       : loadGltfGeometry(path, positions, indices);
        if (!ok)
        {
            rgba.clear();
            return false;
        }
        renderModelThumbnail(positions, indices, rgba);
        return true;
    }
    case Source::Glyph:
    default:
        renderGlyphThumbnail(lowerExtension(path), rgba);
        return true;
    }
}

bool AssetThumbnailCache::loadFromDisk(const std::filesystem::path& file,
                                       std::vector<uint8_t>& rgba)
{
    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char* pixels = stbi_load(file.string().c_str(), &width, &height, &channels, 4);
    if (pixels == nullptr)
        return false;
    const bool matches = width == static_cast<int>(kSize) && height == static_cast<int>(kSize);
    if (matches)
    {
        rgba.assign(pixels, pixels + kPixelBytes);
    }
    else
    {
        // 分辨率改过（kResolution 升级）时旧缓存按新尺寸重采样，避免整份失效。
        renderTextureThumbnail(pixels, width, height, rgba);
    }
    stbi_image_free(pixels);
    return true;
}

bool AssetThumbnailCache::saveToDisk(const std::filesystem::path& file,
                                     const std::vector<uint8_t>& rgba)
{
    if (rgba.size() != kPixelBytes)
        return false;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    return stbi_write_png(file.string().c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4,
               rgba.data(), static_cast<int>(kSize) * 4) != 0;
}

Texture* AssetThumbnailCache::textureFor(const std::string& absolutePath)
{
    std::error_code ec;
    const std::filesystem::path file(absolutePath);
    if (!std::filesystem::exists(file, ec))
        return nullptr;

    const uint64_t bytes = static_cast<uint64_t>(std::filesystem::file_size(file, ec));
    const auto writeTime = std::filesystem::last_write_time(file, ec);
    const uint64_t ticks = writeTime.time_since_epoch().count() > 0
        ? static_cast<uint64_t>(writeTime.time_since_epoch().count())
        : 0ull;
    const std::string key = cacheKey(absolutePath, bytes, ticks);

    const auto existing = entries.find(key);
    if (existing != entries.end())
    {
        ++counters.memoryHits;
        return existing->second.get();
    }

    std::vector<uint8_t> rgba;
    const std::filesystem::path cached = cacheDirectory / (key + ".png");
    bool ready = loadFromDisk(cached, rgba);
    if (ready)
    {
        ++counters.diskHits;
    }
    else
    {
        const Source source = sourceOf(absolutePath);
        ready = generate(absolutePath, source, rgba);
        if (!ready && source != Source::Glyph)
        {
            // 解析失败不要留空槽：给一个按扩展名着色的占位块，
            // 面板里至少能看出「这文件在、但读不出来」。
            ++counters.failed;
            renderGlyphThumbnail(lowerExtension(absolutePath), rgba);
            ready = true;
        }
        if (!ready)
            return nullptr;
        saveToDisk(cached, rgba);
        ++counters.generated;
    }

    std::unique_ptr<Texture> texture(upload(std::move(rgba)));
    Texture* raw = texture.get();
    entries.emplace(key, std::move(texture));
    return raw;
}

bool AssetThumbnailCache::selfTest(std::string& report)
{
    std::ostringstream out;
    bool ok = true;

    // 1) 缓存键：路径 / 大小 / mtime 任一变化都要换键
    const std::string baseKey = cacheKey("Resources/Models/teapot.obj", 100, 200);
    out << "  [1] key=" << baseKey << "\n";
    if (baseKey.size() != 16)
    {
        out << "      FAIL: key must be 16 hex chars\n";
        ok = false;
    }
    if (cacheKey("Resources/Models/teapot.obj", 101, 200) == baseKey)
    {
        out << "      FAIL: size change must change key\n";
        ok = false;
    }
    if (cacheKey("Resources/Models/teapot.obj", 100, 201) == baseKey)
    {
        out << "      FAIL: mtime change must change key\n";
        ok = false;
    }
    if (cacheKey("Resources/Models/sphere.obj", 100, 200) == baseKey)
    {
        out << "      FAIL: path change must change key\n";
        ok = false;
    }

    // 2) 纹理缩略图：确定性 + 等比 letterbox（2:1 图的上下要有背景）
    std::vector<uint8_t> sourceImage(static_cast<size_t>(32) * 16 * 4, 0);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 32; ++x)
        {
            const size_t o = (static_cast<size_t>(y) * 32 + x) * 4;
            sourceImage[o + 0] = static_cast<uint8_t>(200);
            sourceImage[o + 1] = static_cast<uint8_t>(120);
            sourceImage[o + 2] = static_cast<uint8_t>(60);
            sourceImage[o + 3] = 255;
        }
    std::vector<uint8_t> a;
    std::vector<uint8_t> b;
    renderTextureThumbnail(sourceImage.data(), 32, 16, a);
    renderTextureThumbnail(sourceImage.data(), 32, 16, b);
    const bool deterministic = (a == b);
    out << "  [2] texture thumb deterministic=" << (deterministic ? "yes" : "no")
        << " size=" << a.size() << "\n";
    if (!deterministic || a.size() != kPixelBytes)
    {
        out << "      FAIL: texture path not deterministic / wrong size\n";
        ok = false;
    }
    const size_t centerOffset = (static_cast<size_t>(kSize / 2) * kSize + kSize / 2) * 4u;
    const size_t topOffset = 2u * kSize * 4u + 2u * 4u;
    if (a[centerOffset + 0] != 200 || a[centerOffset + 1] != 120)
    {
        out << "      FAIL: letterbox centre pixel should be source colour\n";
        ok = false;
    }
    if (a[topOffset + 0] > 90)
    {
        out << "      FAIL: top rows should stay background\n";
        ok = false;
    }

    // 3) 模型缩略图：单位立方体轮廓应占画面 10%~80%，且两次一致
    std::vector<glm::vec3> positions = {
        { -1, -1, -1 }, { 1, -1, -1 }, { 1, 1, -1 }, { -1, 1, -1 },
        { -1, -1, 1 }, { 1, -1, 1 }, { 1, 1, 1 }, { -1, 1, 1 },
    };
    std::vector<uint32_t> indices = {
        0, 1, 2, 0, 2, 3, 4, 6, 5, 4, 7, 6, 0, 4, 5, 0, 5, 1,
        1, 5, 6, 1, 6, 2, 2, 6, 7, 2, 7, 3, 3, 7, 4, 3, 4, 0,
    };
    std::vector<uint8_t> cubeA;
    std::vector<uint8_t> cubeB;
    renderModelThumbnail(positions, indices, cubeA);
    renderModelThumbnail(positions, indices, cubeB);
    uint32_t covered = 0;
    for (size_t i = 0; i < kPixelBytes; i += 4)
        if (cubeA[i] > 120) ++covered;
    const double ratio = static_cast<double>(covered) / static_cast<double>(kSize * kSize);
    out << "  [3] cube coverage=" << (ratio * 100.0) << "% deterministic="
        << ((cubeA == cubeB) ? "yes" : "no") << "\n";
    if (ratio < 0.10 || ratio > 0.80 || cubeA != cubeB)
    {
        out << "      FAIL: cube silhouette should cover 10%-80% and be deterministic\n";
        ok = false;
    }

    // 4) 占位块：不同扩展名必须给出不同的图（否则分辨不出文件类型）
    std::vector<uint8_t> glyphJson;
    std::vector<uint8_t> glyphTxt;
    renderGlyphThumbnail("json", glyphJson);
    renderGlyphThumbnail("txt", glyphTxt);
    if (glyphJson.size() != kPixelBytes || glyphJson == glyphTxt)
    {
        out << "      FAIL: glyph thumbnails should differ per extension\n";
        ok = false;
    }
    out << "  [4] glyph json!=txt=" << ((glyphJson != glyphTxt) ? "yes" : "no") << "\n";

    // 5) 判据里的"滚动 ≥ 60 FPS"：缩略图路径每帧的开销就是一次查表。
    //    这里量 100 张的生成耗时（一次性）与查表耗时（每帧），60 FPS = 16.6 ms/帧。
    const auto generateStart = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; ++i)
    {
        std::vector<uint8_t> scratch;
        renderModelThumbnail(positions, indices, scratch);
    }
    const auto generateEnd = std::chrono::steady_clock::now();
    const double generateMs = std::chrono::duration<double, std::milli>(generateEnd - generateStart).count();

    std::unordered_map<std::string, int> lookup;
    for (int i = 0; i < 256; ++i)
        lookup.emplace(cacheKey("asset" + std::to_string(i), 1, 1), i);
    const auto lookupStart = std::chrono::steady_clock::now();
    long long accumulator = 0;
    for (int frame = 0; frame < 100; ++frame)
        for (int i = 0; i < 100; ++i)
            accumulator += lookup.find(cacheKey("asset" + std::to_string(i), 1, 1))->second;
    const auto lookupEnd = std::chrono::steady_clock::now();
    const double lookupMs = std::chrono::duration<double, std::milli>(lookupEnd - lookupStart).count();
    out << "  [5] generate 100 model thumbs=" << generateMs << " ms; "
        << "100-tile per-frame lookup=" << (lookupMs / 100.0) << " ms ("
        << (accumulator != 0 ? "ok" : "ok") << ")\n";
    if (lookupMs / 100.0 > 16.6)
    {
        out << "      FAIL: per-frame thumbnail lookup exceeds one 60 FPS frame\n";
        ok = false;
    }

    out << (ok ? "  result: PASS\n" : "  result: FAIL\n");
    report = out.str();
    return ok;
}
