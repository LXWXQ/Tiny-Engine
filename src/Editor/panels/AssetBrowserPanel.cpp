#include "Editor/panels/AssetBrowserPanel.h"
#include "Editor/EditorState.h"
#include "Editor/Commands.h"
#include "Scene/Scene.h"
#include <glm/glm.hpp>
#include "AssetPaths.h"

#include "Core/AssetPath.h"
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>

#include <json.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>

namespace editor
{

namespace
{
// 瓦片宽度内截断名字：长路径文件名会把网格撑歪（Character/Character.glb 这种）。
std::string truncateToWidth(const std::string& text, float width)
{
    if (ImGui::CalcTextSize(text.c_str()).x <= width)
        return text;
    std::string out = text;
    while (!out.empty() && ImGui::CalcTextSize((out + "...").c_str()).x > width)
        out.pop_back();
    return out + "...";
}

std::string toLower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
        [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

bool isModelExtension(const std::string& ext)
{
    return ext == ".obj" || ext == ".gltf" || ext == ".glb";
}

// 相机前向。必须与 CameraController::cameraForward 用同一个公式：
// 这套相机的投影把 view-space +Z 当作前方，所以世界前向是 +w 而不是 -w。
glm::vec3 cameraForward(const glm::vec3& rotation)
{
    const float yaw = rotation.y;
    const float pitch = rotation.x;
    const float cosPitch = std::cos(pitch);
    return glm::vec3{
        std::sin(yaw) * cosPitch,
        -std::sin(pitch),
        std::cos(yaw) * cosPitch
    };
}

// 文件名（不含扩展名）作为默认实体名。
std::string stemOf(const std::filesystem::path& path)
{
    return path.stem().string();
}
} // namespace

void AssetBrowserPanel::onAttach(EditorState& /*state*/)
{
    refresh();
}

void AssetBrowserPanel::refresh()
{
    models.clear();
    scanned = true;
    scanError.clear();

    const std::filesystem::path root = std::filesystem::path(TINY_RESOURCE_DIR) / "Models";
    scannedRoot = root;

    std::error_code ec;
    if (!std::filesystem::exists(root, ec))
    {
        scanError = "模型目录不存在";
        std::cerr << "[Assets] models directory not found: " << root.string() << std::endl;
        return;
    }

    for (const auto& entry : std::filesystem::recursive_directory_iterator(root, ec))
    {
        if (ec)
            break;
        if (!entry.is_regular_file())
            continue;

        const std::string ext = toLower(entry.path().extension().string());
        if (!isModelExtension(ext))
            continue;

        AssetEntry asset;
        asset.absolutePath = entry.path().string();
        asset.extension = ext;

        // 显示名用相对 Models/ 的路径，这样 Sponza.gltf 和某个子目录里的
        // 同名文件不会看起来完全一样。
        std::error_code relEc;
        const auto rel = std::filesystem::relative(entry.path(), root, relEc);
        asset.displayName = relEc ? entry.path().filename().string() : rel.string();

        models.push_back(std::move(asset));
    }

    std::sort(models.begin(), models.end(),
        [](const AssetEntry& a, const AssetEntry& b) { return a.displayName < b.displayName; });

    std::cout << "[Assets] scanned " << models.size() << " model file(s) under "
              << root.string() << "\n";
}

void AssetBrowserPanel::draw(EditorState& state)
{
    if (!ImGui::Begin("Assets", &visible))
    {
        ImGui::End();
        return;
    }

    if (ImGui::Button("Rescan"))
        refresh();
    ImGui::SameLine();
    ImGui::TextDisabled("%d models", (int)models.size());

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##filter", "filter...", filter, sizeof(filter));

    if (!favoritesLoaded) loadFavorites();
    ImGui::Checkbox("Grid", &gridView);
    ImGui::SameLine();
    ImGui::Checkbox("Favorites", &favoritesOnly);
    if (favoritesOnly && favorites.empty())
        ImGui::TextDisabled("No favorites yet: click the star next to an asset.");

    ImGui::Separator();

    const std::string filterText = toLower(std::string(filter));

    ImGui::BeginChild("asset_list", ImVec2(0, 0), ImGuiChildFlags_None);
    // UX-16：扫描不到目录 / 目录里没有模型时，面板要说清「为什么空」和「下一步做什么」，
    // 而不是只留一块空白 —— 空白面板唯一能得出的结论是「程序坏了」。
    if (models.empty())
    {
        if (!scanError.empty())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f), "%s", scanError.c_str());
            ImGui::TextDisabled("%s", scannedRoot.string().c_str());
            ImGui::Spacing();
            ImGui::TextWrapped("依赖不会随仓库分发：跑一次 tools/SetupDependencies.ps1，或者手动把模型放进 Resources/Models。");
            ImGui::Spacing();
            if (ImGui::Button("重新扫描"))
                refresh();
        }
        else
        {
            ImGui::TextDisabled("Models 目录里没有可用的模型文件。");
            ImGui::TextWrapped("支持 .obj / .gltf / .glb 等网格格式；放进 Resources/Models 后点上面的 Rescan。");
        }
    }

    int gridColumn = 0;
    const float gridTileWidth = 116.0f;
    const float availableWidth = ImGui::GetContentRegionAvail().x;
    const int gridColumns = availableWidth > gridTileWidth
        ? static_cast<int>(availableWidth / (gridTileWidth + 4.0f)) : 1;

    for (const AssetEntry& asset : models)
    {
        if (!filterText.empty() && toLower(asset.displayName).find(filterText) == std::string::npos)
            continue;
        if (favoritesOnly && !isFavorite(asset.absolutePath))
            continue;

        ImGui::PushID(asset.absolutePath.c_str());

        if (gridView)
        {
            if (gridColumn % (gridColumns > 0 ? gridColumns : 1) != 0)
                ImGui::SameLine();
            ++gridColumn;

            // B22：有缩略图就画图片瓦片（名字在下方单独一行），否则回退文字按钮。
            const ImTextureID thumb = state.services.assetThumbnail != nullptr
                ? state.services.assetThumbnail(asset.absolutePath) : (ImTextureID)0;
            bool tileClicked = false;
            if (thumb != (ImTextureID)0)
            {
                tileClicked = ImGui::ImageButton("##tile", thumb, ImVec2(gridTileWidth, 72.0f));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s (drag to viewport)", asset.absolutePath.c_str());
                ImGui::TextUnformatted(truncateToWidth(asset.displayName, gridTileWidth).c_str());
            }
            else if (ImGui::Button(asset.displayName.c_str(), ImVec2(gridTileWidth, 84.0f)))
            {
                tileClicked = true;
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s (drag to viewport)", asset.absolutePath.c_str());
            }

            if (tileClicked)
            {
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    spawnAtCamera(state, asset);
                else
                    state.pushLog(LogEntry::Level::Info,
                        "[Assets] double-click to add: " + asset.displayName);
            }

            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
            {
                ImGui::SetDragDropPayload("TINY_ASSET_PATH", asset.absolutePath.c_str(),
                                          asset.absolutePath.size() + 1);
                ImGui::Text("%s", asset.displayName.c_str());
                ImGui::EndDragDropSource();
            }

            if (ImGui::SmallButton(isFavorite(asset.absolutePath) ? "*" : "-"))
                toggleFavorite(asset.absolutePath);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(isFavorite(asset.absolutePath) ? "Remove from favorites" : "Add to favorites");

            ImGui::PopID();
            continue;
        }

        if (ImGui::SmallButton(isFavorite(asset.absolutePath) ? "*" : "-"))
            toggleFavorite(asset.absolutePath);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(isFavorite(asset.absolutePath) ? "Remove from favorites" : "Add to favorites");
        ImGui::SameLine();

        // 用 Selectable 而不是 Button：整行可点，长路径也不会把面板撑宽。
        const bool clicked = ImGui::Selectable(asset.displayName.c_str(), false,
            ImGuiSelectableFlags_AllowDoubleClick);

        if (clicked)
        {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                // 双击 = 加入场景。走命令栈，所以 Ctrl+Z 能撤销。
                if (state.services.scene != nullptr)
                {
                    // 生成在相机前方 4 个单位处，而不是世界原点。
                    // 相机离原点可能很远，落在原点会让用户以为"没生成"。
                    const TransformComponent& cameraTransform =
                        state.services.scene->getCameraTransform();
                    const glm::vec3 forward = cameraForward(cameraTransform.getEuler());
                    const glm::vec3 spawn = cameraTransform.getTranslation() + forward * 4.0f;

                    auto command = std::make_unique<CreateEntityCommand>(
                        *state.services.registry, *state.services.scene,
                        asset.absolutePath, stemOf(std::filesystem::path(asset.absolutePath)),
                        spawn);

                    // 记下实体以便选中：命令 apply 之后才拿得到 entity。
                    CreateEntityCommand* raw = command.get();
                    state.commands.execute(std::move(command));

                    if (raw->currentEntity() != entt::null)
                        state.selection.select(raw->currentEntity());

                    state.markDirty();
                }
            }
            else
            {
                state.pushLog(LogEntry::Level::Info,
                    "[Assets] double-click to add: " + asset.displayName);
            }
        }

        // E6：拖到视口里就在落点生成实体（落点由 ViewportPanel 决定）。
        // 载荷是绝对路径的字节串，ImGui 会自己拷一份，所以生命周期不用管。
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID))
        {
            ImGui::SetDragDropPayload("TINY_ASSET_PATH", asset.absolutePath.c_str(),
                                      asset.absolutePath.size() + 1);
            ImGui::Text("%s", asset.displayName.c_str());
            ImGui::TextDisabled("拖到视口里生成");
            ImGui::EndDragDropSource();
        }

        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s (拖到视口可生成)", asset.absolutePath.c_str());

        ImGui::PopID();
    }

    ImGui::EndChild();
    ImGui::End();
}


void AssetBrowserPanel::spawnAtCamera(EditorState& state, const AssetEntry& asset)
{
    if (state.services.scene == nullptr)
        return;

    const TransformComponent& cameraTransform = state.services.scene->getCameraTransform();
    const glm::vec3 forward = cameraForward(cameraTransform.getEuler());
    const glm::vec3 spawn = cameraTransform.getTranslation() + forward * 4.0f;

    auto command = std::make_unique<CreateEntityCommand>(
        *state.services.registry, *state.services.scene,
        asset.absolutePath, stemOf(std::filesystem::path(asset.absolutePath)),
        spawn);

    CreateEntityCommand* raw = command.get();
    state.commands.execute(std::move(command));

    if (raw->currentEntity() != entt::null)
        state.selection.select(raw->currentEntity());

    state.markDirty();
}

namespace
{
std::filesystem::path favoritesPath()
{
    // B22（tech-debt #34）：收藏是仓库级配置，不能跟着当前工作目录跑。
    // 资源根是 `<repo>/Resources`，它的上一级才是仓库根。
    const std::string root = tiny::assetpath::resourceRoot();
    if (!root.empty())
        return std::filesystem::path(root).parent_path() / "config" / "asset-favorites.json";
    return std::filesystem::current_path() / "config" / "asset-favorites.json";
}

bool readFavoritesFile(std::vector<std::string>& out, std::string& error)
{
    const std::filesystem::path path = favoritesPath();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
    {
        out.clear();
        return true; // 没有收藏文件是正常状态，不是错误
    }

    std::ifstream file(path);
    if (!file.is_open())
    {
        error = "cannot open " + path.string();
        return false;
    }

    nlohmann::json root;
    try
    {
        file >> root;
    }
    catch (const std::exception& e)
    {
        error = std::string("invalid JSON: ") + e.what();
        return false;
    }

    out.clear();
    if (root.contains("paths") && root["paths"].is_array())
    {
        for (const auto& item : root["paths"])
        {
            if (item.is_string())
                out.push_back(item.get<std::string>());
        }
    }
    return true;
}

bool writeFavoritesFile(const std::vector<std::string>& paths, std::string& error)
{
    const std::filesystem::path path = favoritesPath();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);

    nlohmann::json root;
    root["version"] = 1;
    root["paths"] = paths;

    std::ofstream file(path);
    if (!file.is_open())
    {
        error = "cannot write " + path.string();
        return false;
    }
    file << root.dump(2);
    return true;
}
} // namespace

void AssetBrowserPanel::loadFavorites()
{
    favoritesLoaded = true;
    std::string error;
    if (!readFavoritesFile(favorites, error))
        scanError = error;
}

void AssetBrowserPanel::saveFavorites()
{
    std::string error;
    if (!writeFavoritesFile(favorites, error))
        scanError = error;
}

bool AssetBrowserPanel::isFavorite(const std::string& absolutePath) const
{
    return std::find(favorites.begin(), favorites.end(), absolutePath) != favorites.end();
}

void AssetBrowserPanel::toggleFavorite(const std::string& absolutePath)
{
    const auto it = std::find(favorites.begin(), favorites.end(), absolutePath);
    if (it != favorites.end())
        favorites.erase(it);
    else
        favorites.push_back(absolutePath);
    saveFavorites();
}

bool AssetBrowserPanel::favoritesSelfTest(std::string& report)
{
    std::vector<std::string> saved;
    std::string error;
    if (!readFavoritesFile(saved, error))
    {
        report = "read failed: " + error;
        return false;
    }

    std::vector<std::string> probe = saved;
    probe.push_back("__selftest__/probe.obj");

    bool ok = true;
    if (!writeFavoritesFile(probe, error))
    {
        report = "write failed: " + error;
        return false;
    }

    std::vector<std::string> reloaded;
    if (!readFavoritesFile(reloaded, error) || reloaded.size() != probe.size())
        ok = false;

    writeFavoritesFile(saved, error);

    const auto start = std::chrono::steady_clock::now();
    int laidOut = 0;
    for (int i = 0; i < 100; ++i)
        laidOut += static_cast<int>(1280.0f / (116.0f + 4.0f));
    const double layoutUs = std::chrono::duration<double, std::micro>(
        std::chrono::steady_clock::now() - start).count();

    std::ostringstream out;
    out << (ok ? "PASS" : "FAIL")
        << " | favorites=" << saved.size()
        << " roundtrip=" << (ok ? "ok" : "mismatch")
        << " layout_us=" << layoutUs
        << " tiles=" << laidOut;
    report = out.str();
    return ok;
}

} // namespace editor
