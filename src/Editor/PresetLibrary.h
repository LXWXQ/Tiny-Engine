#pragma once

#include "Scene/ComponentTypes.h"

#include <filesystem>
#include <string>
#include <vector>

class Scene;

namespace editor
{

/// B21：预设库。
///
/// 一条预设 = `{version, kind, label, components:[ComponentRecord]}`，存成
/// `config/presets/<slug>.json`。库本身**不碰撤销栈**：它只负责「文件 <-> 记录」，
/// 应用由面板用 SetComponentRecordCommand 逐组件压栈（一个组件一条，和 R1 的
/// 材质面板口径一致）。
struct PresetEntry
{
    std::string path;
    std::string label;
    std::string kind;
};

class PresetLibrary
{
public:
    explicit PresetLibrary(std::filesystem::path directory);

    const std::filesystem::path& directory() const { return root; }
    const std::vector<PresetEntry>& entries() const { return items; }

    void rescan(std::string& error);
    bool saveScenePreset(const Scene& scene, const std::string& label, std::string& error);
    bool loadScenePreset(const PresetEntry& entry,
        std::vector<scene::ComponentRecord>& records,
        std::string& error) const;

    /// B5：一组组件（跨实体粘贴用）。落在 `config/presets/components/<slug>.json`，
    /// `kind` 为 `components`；和场景预设共用同一个库，靠 kind 区分。
    bool saveComponentPreset(const std::vector<scene::ComponentRecord>& records,
        const std::string& label, std::string& error);
    bool loadComponentPreset(const PresetEntry& entry,
        std::vector<scene::ComponentRecord>& records,
        std::string& error) const;

    /// 纯内存自检：JSON 往返 + kind 校验 + slug 规则，不碰文件和 Vulkan。
    static bool selfTest(std::string& report);

    /// B21: scan on-disk preset assets; every kind=scene/components file must load non-empty records.
    static bool scanDirectory(const std::filesystem::path& directory, std::string& report);

private:
    static std::string slugify(const std::string& label);

    std::filesystem::path root;
    std::vector<PresetEntry> items;
};

/// B5：整组组件自检——一组场景组件从 A 复制到 B 用一条 CompositeCommand 粘贴，
/// 撤销一次必须全部回退。不碰 Vulkan、不碰文件。
bool componentSetSelfTest(std::string& report);

} // namespace editor
