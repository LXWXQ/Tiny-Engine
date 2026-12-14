#pragma once

#include "Editor/EditorPanel.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace editor
{

// 资产浏览器：列出 Resources/Models 下可实例化的网格文件。
//
// 定位：这是"往场景里加东西"的入口。真正的资产管线（导入、依赖、缩略图）
// 是独立的大工程，这里只做"发现文件 + 创建实体"这条最短路径。
//
// 为什么不用资源数据库：当前项目规模下，扫描目录只要几毫秒，
// 而资源数据库需要一套导入/变更检测/序列化格式 —— 收益不成比例。
class AssetBrowserPanel : public EditorPanel
{
public:
    const char* name() const override { return "Assets"; }
    void draw(EditorState& state) override;
    void onAttach(EditorState& state) override;

private:
    void refresh();
    void loadFavorites();
    void saveFavorites();
    bool isFavorite(const std::string& absolutePath) const;
    void toggleFavorite(const std::string& absolutePath);

    struct AssetEntry
    {
        std::string absolutePath;   // 传给 createMeshEntity
        std::string displayName;    // 相对 Models/ 的路径，带子目录便于区分同名文件
        std::string extension;
    };

    void spawnAtCamera(EditorState& state, const AssetEntry& asset);

    std::vector<AssetEntry> models;
    bool scanned = false;
    // UX-16：扫描失败要能在面板里看见，不能只写 cerr —— 面板空白时
    // 用户唯一能得出的结论是「程序坏了」。
    std::string scanError;
    std::filesystem::path scannedRoot;
    char filter[64] = { 0 };
    // B22：网格视图 + 收藏夹。收藏存 config/asset-favorites.json，
    // 让「我常用的那三个模型」不用每次翻目录。
    bool gridView = true;   // B22：默认网格视图（缩略图只在网格里出现）
    bool favoritesOnly = false;
    bool favoritesLoaded = false;
    std::vector<std::string> favorites;

public:
    // B22 自检：收藏读写往返 + 网格布局计算的单次开销。
    static bool favoritesSelfTest(std::string& report);
};

} // namespace editor
