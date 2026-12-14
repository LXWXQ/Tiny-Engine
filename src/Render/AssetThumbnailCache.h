#pragma once

#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class Device;
class Texture;

// ===========================================================================
// B22：资产缩略图缓存
//
// 任务书 `docs/80-roadmap/fx-tool-taskbook.md` §3 的 B22 卡片要求「浏览器网格视图 +
// 收藏夹」，数据通路写的是「缩略图离屏渲染一次缓存到 .cache/thumbs」。
//
// 为什么这里的「离屏渲染」是 CPU 着色 + 纹理上传，而不是开一个 GPU 离屏 Pass：
//   与 B16 材质预览球同一个理由（决策 174/175）。缩略图要回答的问题只有
//   「这个资产大概长什么样」，64² 的三角形光栅化在 CPU 上是微秒级，而且每个
//   文件只算一次、结果落盘；开离屏 Pass 要带管线、描述符、命令缓冲三套生命周期，
//   收益只有几毫秒。升级入口留在 renderModelThumbnail()。
//
// 缓存键 = 路径 + 文件大小 + 修改时间。**不要只用路径当键**：模型被替换后
// 缩略图会一直骗人，而 mtime 变化会自动失效。
//
// 本类刻意不 include ImGui：ImGui 描述符集由应用层（ApplicationEditor.cpp）
// 用 `ImGui_ImplVulkan_AddTexture` 包一层，保持渲染层不依赖编辑器 UI。
// ===========================================================================
class AssetThumbnailCache {
public:
static constexpr uint32_t kResolution = 64;

// 缩略图的来源，决定用哪条渲染路径。
enum class Source {
Texture, // .png / .jpg / ... 直接解码 + 最近邻降采样
Model,   // .obj / .gltf / .glb 取 CPU 顶点做正交光栅化
Glyph,   // 其余类型：按扩展名着色的占位块
};

struct Stats {
uint32_t generated = 0;  // 这一进程里 CPU 渲染出来的
uint32_t diskHits = 0;   // 从 .cache/thumbs 读回来的
uint32_t memoryHits = 0; // 已经有纹理了
uint32_t failed = 0;     // 解码/解析失败（会退回 Glyph）
};

// cacheDir 为空时用 `<资源根>/../.cache/thumbs`，即仓库根的 .cache/thumbs。
AssetThumbnailCache(Device& device, VkCommandPool commandPool,
const std::filesystem::path& cacheDir = {});
~AssetThumbnailCache();

AssetThumbnailCache(const AssetThumbnailCache&) = delete;
AssetThumbnailCache& operator=(const AssetThumbnailCache&) = delete;

// 取得缩略图纹理；文件不存在 / 解码失败返回 nullptr。
// 第一次见到某个文件会同步生成（CPU，微秒级）并写盘。
Texture* textureFor(const std::string& absolutePath);

const Stats& stats() const { return counters; }
const std::filesystem::path& directory() const { return cacheDirectory; }

void clear();

static Source sourceOf(const std::string& path);

// 纯函数部分：自检与后续 GPU 版本共用同一套成像口径。
static std::string cacheKey(const std::string& path, uint64_t fileSize,
uint64_t writeTicks);
static void renderTextureThumbnail(const uint8_t* rgba, int width, int height,
std::vector<uint8_t>& out);
static void renderModelThumbnail(const std::vector<glm::vec3>& positions,
const std::vector<uint32_t>& indices,
std::vector<uint8_t>& out);
static void renderGlyphThumbnail(const std::string& extension,
std::vector<uint8_t>& out);

// 自检：缓存键敏感度、三条渲染路径的确定性、模型轮廓覆盖率、
// 每帧查表开销（对应 B22 判据里「滚动 ≥ 60 FPS」的那部分）。
static bool selfTest(std::string& report);

// 把单个资产渲染成 PNG（纯 CPU，不需要 Device）。给 --thumbnail-dump 用：
// 真资产跑一遍才知道 OBJ/glTF 解析和光栅化在真实数据上是什么样。
static bool generateToFile(const std::string& absolutePath,
const std::filesystem::path& pngPath);

private:
static bool generate(const std::string& path, Source source, std::vector<uint8_t>& rgba);
bool loadFromDisk(const std::filesystem::path& file, std::vector<uint8_t>& rgba);
bool saveToDisk(const std::filesystem::path& file, const std::vector<uint8_t>& rgba);
Texture* upload(std::vector<uint8_t>&& rgba);

Device& vulkanDevice;
VkCommandPool pool = VK_NULL_HANDLE;
std::filesystem::path cacheDirectory;
std::unordered_map<std::string, std::unique_ptr<Texture>> entries; // key = cacheKey()
Stats counters;
};
