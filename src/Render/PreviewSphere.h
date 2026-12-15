#pragma once

#include "Core/Material.h"
#include "RHI/Texture.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

/// B16：材质预览球。
///
/// 任务书 `docs/80-roadmap/fx-tool-taskbook.md` §3 的 B16 卡片要求「面板里即时预览，
/// 不依赖场景里的物体」，判据是「改 baseColorFactor 后同帧预览变化」。
///
/// 这里刻意做成 **CPU 着色 + 纹理上传**，而不是独立的离屏 GPU Pass：
/// 预览球需要的信息只有 baseColor / metallic / roughness 三个标量，128² 的逐像素
/// GGX 在 CPU 上不到 1 ms，而且只在参数变化时算一次；换成离屏 Pass 要额外带来
/// 管线、描述符、命令缓冲三套生命周期，收益只有几毫秒。升级入口留在 renderPixels()。
///
/// TD#33（决策 222）：预览球补上 albedoMap / normalMap / metallicRoughnessMap 采样，
/// 并且补了可自动化出图的口径（`--material-preview-dump <out.png>`）—— 以前预览只在
/// MaterialPanel 里画、`--screenshot` 选不中实体，整条贴图链路零覆盖。
class MaterialPreviewSphere {
public:
    static constexpr uint32_t kResolution = 128;

    /// TD#33：解码后的 RGBA8 图。sRGB 原样保留，着色时再转线性。
    struct PreviewImage {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint8_t> rgba;

        bool valid() const
        {
            return width > 0 && height > 0
                && rgba.size() >= static_cast<size_t>(width) * height * 4u;
        }
    };

    /// 三张可选贴图。自检用内存图（不碰磁盘），面板走 texturesFromMaterial()。
    struct TextureSet {
        std::shared_ptr<const PreviewImage> albedo;
        std::shared_ptr<const PreviewImage> normal;
        std::shared_ptr<const PreviewImage> metallicRoughness;
    };

    struct Key {
        glm::vec4 baseColor{ 1.0f, 1.0f, 1.0f, 1.0f };
        float metallic = 1.0f;
        float roughness = 1.0f;
        // TD#33：贴图走路径进 Key —— 换贴图（路径变了）也要触发重算，
        // 否则面板里给材质重新指定 albedoMap 时预览会停在旧图上。
        std::string albedoPath;
        std::string normalPath;
        std::string metallicRoughnessPath;

        bool operator==(const Key& other) const;
        bool operator!=(const Key& other) const { return !(*this == other); }

        static Key fromMaterial(const Material& material);
    };

    MaterialPreviewSphere(Device& device, VkCommandPool commandPool);

    /// 参数变化时重算并重建纹理；返回 true 表示预览图已经换过。
    bool update(const Material& material);
    bool update(const Key& key, const TextureSet* textures = nullptr);

    Texture* texture() const { return previewTexture.get(); }
    const Key& renderedKey() const { return rendered; }
    bool hasImage() const { return previewTexture != nullptr; }

    /// 纯函数形式，自检与后续 GPU 版本共用同一套着色口径。
    /// textures 为空时按 key 里的路径查解码缓存（TTL 依路径+文件时间戳）。
    static void renderPixels(const Key& key, uint32_t size, std::vector<uint8_t>& rgba,
        const TextureSet* textures = nullptr);

    /// TD#33：把 Material 的贴图指针翻成解码图（带缓存，按路径+大小+时间戳作键）。
    static TextureSet texturesFromMaterial(const Material& material);
    static std::shared_ptr<const PreviewImage> decodeImage(const std::string& path);

    /// TD#33：纯 CPU 出图（不建纹理、不碰设备），供 `--material-preview-dump` 用。
    /// 吃 Key 而不是 Material —— 早退 CLI 路径还没有 Device，造不出 Texture 指针。
    static bool dumpPreviewPng(const Key& key, const std::string& outPath, std::string& report);

    static bool selfTest(std::string& report);

private:
    Device& vulkanDevice;
    VkCommandPool pool = VK_NULL_HANDLE;
    std::unique_ptr<Texture> previewTexture;
    Key rendered{};
    std::vector<uint8_t> pixels;
    bool hasRendered = false;
};
