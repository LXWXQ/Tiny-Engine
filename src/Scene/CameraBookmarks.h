#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace scene
{
// B6（决策 192）：相机书签 —— 把「一个可复现的视角」从命令行数字变成一个名字。
// 存 {name, position, rotation, fovDegrees}。rotation 直接存 TransformComponent::getEuler()
// 的原值、回放时原样 setEuler()：`--camera` 的 pitch/yaw 也是原样透传的，两边必须是同一种
// 「不经换算」的约定，否则命令行与编辑器存出来的书签回放会差一个单位。
// position 一律写**绝对坐标**（加回了 worldOrigin），理由同 EngineConfig 的相机存档：
// 浮动原点 rebase 之后写局部坐标会让下次回放整体偏移。
struct CameraBookmark
{
    std::string name;
    glm::vec3 position{ 0.0f };
    glm::vec3 rotation{ 0.0f };
    float fovDegrees = 60.0f;
};

class CameraBookmarks
{
public:
    explicit CameraBookmarks(std::filesystem::path filePath);

    // 读盘。文件不存在不算错误（返回 true，列表为空）；IO / 解析失败返回 false 并写 error。
    // 单条缺 name 的记录会被跳过而不是整份失败 —— 手改坏一行不该让所有书签失效。
    bool load(std::string& error);
    bool save(std::string& error) const;

    // 同名覆盖；返回 true 表示是新增（false = 覆盖了已有条目）。
    bool upsert(const CameraBookmark& bookmark);
    const CameraBookmark* find(const std::string& name) const;
    bool remove(const std::string& name);

    const std::vector<CameraBookmark>& all() const { return bookmarks; }
    const std::filesystem::path& filePath() const { return path; }

    // 纯逻辑自检（PreCommit 的 bookmark 步骤）：在临时文件上跑一遍「存 -> 读 -> 覆盖 ->
    // 删 -> 拒绝坏文件」，不建窗口、不碰 Vulkan，所以任何机器都能跑。
    static bool selfTest(std::string& report);

private:
    std::filesystem::path path;
    std::vector<CameraBookmark> bookmarks;
};
}
