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
class MaterialPreviewSphere {
public:
static constexpr uint32_t kResolution = 128;

struct Key {
glm::vec4 baseColor{ 1.0f, 1.0f, 1.0f, 1.0f };
float metallic = 1.0f;
float roughness = 1.0f;

bool operator==(const Key& other) const;
bool operator!=(const Key& other) const { return !(*this == other); }

static Key fromMaterial(const Material& material);
};

MaterialPreviewSphere(Device& device, VkCommandPool commandPool);

/// 参数变化时重算并重建纹理；返回 true 表示预览图已经换过。
bool update(const Material& material);
bool update(const Key& key);

Texture* texture() const { return previewTexture.get(); }
const Key& renderedKey() const { return rendered; }
bool hasImage() const { return previewTexture != nullptr; }

/// 纯函数形式，自检与后续 GPU 版本共用同一套着色口径。
static void renderPixels(const Key& key, uint32_t size, std::vector<uint8_t>& rgba);
static bool selfTest(std::string& report);

private:
Device& vulkanDevice;
VkCommandPool pool = VK_NULL_HANDLE;
std::unique_ptr<Texture> previewTexture;
Key rendered{};
std::vector<uint8_t> pixels;
bool hasRendered = false;
};
