#include "Editor/PresetLibrary.h"

#include "Editor/SceneSerializer.h"
#include "Editor/CommandStack.h"
#include "Editor/Commands.h"
#include "Scene/Scene.h"

#include <json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace editor
{
namespace
{
using json = nlohmann::json;

std::string readTextFile(const std::filesystem::path& path, std::string& error)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        error = "cannot open " + path.string();
        return {};
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}
} // namespace

PresetLibrary::PresetLibrary(std::filesystem::path directory)
    : root(std::move(directory))
{
}

std::string PresetLibrary::slugify(const std::string& label)
{
    std::string slug;
    slug.reserve(label.size());
    for (const char ch : label)
    {
        const unsigned char value = static_cast<unsigned char>(ch);
        if (std::isalnum(value) != 0)
        {
            slug.push_back(static_cast<char>(std::tolower(value)));
        }
        else if (slug.empty() == false && slug.back() != '-')
        {
            slug.push_back('-');
        }
    }
    while (slug.empty() == false && slug.back() == '-')
    {
        slug.pop_back();
    }
    return slug.empty() ? std::string("preset") : slug;
}

void PresetLibrary::rescan(std::string& error)
{
    error.clear();
    items.clear();
    std::error_code code;
    if (!std::filesystem::exists(root, code))
    {
        std::filesystem::create_directories(root, code);
        std::filesystem::create_directories(root / "components", code);
        if (code)
        {
            error = "cannot create " + root.string() + ": " + code.message();
            return;
        }
        return;
    }

    // B5：场景预设在 root，组件预设在 root/components，一次扫完。
    for (const std::filesystem::path& directory :
        std::vector<std::filesystem::path>{root, root / "components"})
    for (const auto& entry : std::filesystem::directory_iterator(directory, code))
    {
        if (code)
        {
            error = "cannot scan " + root.string() + ": " + code.message();
            return;
        }
        if (!entry.is_regular_file() || entry.path().extension() != ".json")
        {
            continue;
        }

        const std::string text = readTextFile(entry.path(), error);
        if (text.empty())
        {
            error.clear();
            continue; // 坏文件不阻塞整个库
        }

        PresetEntry preset;
        preset.path = entry.path().string();
        preset.label = entry.path().stem().string();
        preset.kind = "unknown";
        try
        {
            const json rootJson = json::parse(text);
            preset.label = rootJson.value("label", preset.label);
            preset.kind = rootJson.value("kind", preset.kind);
        }
        catch (const std::exception&)
        {
            // 解析失败的文件仍然列出来（kind=unknown），让用户能看到并删掉。
        }
        items.push_back(std::move(preset));
    }

    std::sort(items.begin(), items.end(), [](const PresetEntry& a, const PresetEntry& b)
    {
        if (a.kind != b.kind)
        {
            return a.kind < b.kind;
        }
        return a.label < b.label;
    });
}

bool PresetLibrary::saveScenePreset(const Scene& scene, const std::string& label, std::string& error)
{
    const std::vector<scene::ComponentRecord> records = scene.captureSceneComponents();
    if (records.empty())
    {
        error = "scene has no settings components to save";
        return false;
    }

    std::string recordsJson;
    if (!SceneSerializer::writeComponentRecordsJson(records, recordsJson, error))
    {
        return false;
    }

    json rootJson;
    rootJson["version"] = 1;
    rootJson["kind"] = "scene";
    rootJson["label"] = label.empty() ? std::string("preset") : label;
    rootJson["components"] = json::parse(recordsJson);

    std::error_code code;
    std::filesystem::create_directories(root, code);
    if (code)
    {
        error = "cannot create " + root.string() + ": " + code.message();
        return false;
    }

    const std::filesystem::path path = root / (slugify(label) + ".json");
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream)
    {
        error = "cannot write " + path.string();
        return false;
    }
    stream << rootJson.dump(2);
    stream.close();

    items.clear();
    rescan(error);
    error.clear();
    return true;
}

bool PresetLibrary::loadScenePreset(const PresetEntry& entry,
    std::vector<scene::ComponentRecord>& records,
    std::string& error) const
{
    records.clear();
    const std::string text = readTextFile(entry.path, error);
    if (text.empty())
    {
        return false;
    }

    json rootJson;
    try
    {
        rootJson = json::parse(text);
    }
    catch (const std::exception& exception)
    {
        error = std::string("invalid preset json: ") + exception.what();
        return false;
    }

    const std::string kind = rootJson.value("kind", std::string());
    if (kind != "scene")
    {
        error = "preset kind is '" + kind + "', only 'scene' presets can be applied here";
        return false;
    }
    if (!rootJson.contains("components"))
    {
        error = "preset has no components array";
        return false;
    }

    return SceneSerializer::readComponentRecordsJson(rootJson["components"].dump(), records, error);
}

bool PresetLibrary::saveComponentPreset(const std::vector<scene::ComponentRecord>& records,
    const std::string& label, std::string& error)
{
    if (records.empty())
    {
        error = "component set is empty";
        return false;
    }

    std::string recordsJson;
    if (!SceneSerializer::writeComponentRecordsJson(records, recordsJson, error))
    {
        return false;
    }

    json rootJson;
    rootJson["version"] = 1;
    rootJson["kind"] = "components";
    rootJson["label"] = label.empty() ? std::string("preset") : label;
    rootJson["components"] = json::parse(recordsJson);

    std::error_code code;
    const std::filesystem::path directory = root / "components";
    std::filesystem::create_directories(directory, code);
    if (code)
    {
        error = "cannot create " + directory.string() + ": " + code.message();
        return false;
    }

    const std::filesystem::path path = directory / (slugify(label) + ".json");
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream)
    {
        error = "cannot write " + path.string();
        return false;
    }
    stream << rootJson.dump(2);
    stream.close();

    rescan(error);
    error.clear();
    return true;
}

bool PresetLibrary::loadComponentPreset(const PresetEntry& entry,
    std::vector<scene::ComponentRecord>& records,
    std::string& error) const
{
    records.clear();
    const std::string text = readTextFile(entry.path, error);
    if (text.empty())
    {
        return false;
    }

    json rootJson;
    try
    {
        rootJson = json::parse(text);
    }
    catch (const std::exception& exception)
    {
        error = std::string("invalid preset json: ") + exception.what();
        return false;
    }

    const std::string kind = rootJson.value("kind", std::string());
    if (kind != "components")
    {
        error = "preset kind is '" + kind + "', only 'components' presets can be pasted here";
        return false;
    }
    if (!rootJson.contains("components"))
    {
        error = "preset has no components array";
        return false;
    }

    return SceneSerializer::readComponentRecordsJson(rootJson["components"].dump(), records, error);
}

bool PresetLibrary::selfTest(std::string& report)
{
    std::vector<scene::ComponentRecord> records;
    scene::ComponentRecord record;
    record.type = "scene.environment";
    scene::NamedProperty exposure;
    exposure.name = "exposure";
    exposure.label = "exposure";
    exposure.value = scene::PropertyValue::fromFloat(1.25f);
    records.push_back(record);
    records.back().properties.push_back(exposure);

    std::string error;
    std::string text;
    const bool written = SceneSerializer::writeComponentRecordsJson(records, text, error);

    std::vector<scene::ComponentRecord> roundTripped;
    const bool read = written && SceneSerializer::readComponentRecordsJson(text, roundTripped, error);

    bool matched = read && roundTripped.size() == 1
        && roundTripped[0].type == "scene.environment"
        && roundTripped[0].properties.size() == 1
        && roundTripped[0].properties[0].name == "exposure"
        && std::fabs(roundTripped[0].properties[0].value.asFloat() - 1.25f) < 1e-4f;

    // B5：一组组件（kind=components）也要能整组往返。
    std::vector<scene::ComponentRecord> setRecords = records;
    setRecords.push_back(records.front());
    setRecords.back().properties[0].value = scene::PropertyValue::fromFloat(0.5f);
    std::string setText;
    const bool setWritten = SceneSerializer::writeComponentRecordsJson(setRecords, setText, error);
    std::vector<scene::ComponentRecord> setBack;
    const bool setRead = setWritten && SceneSerializer::readComponentRecordsJson(setText, setBack, error);
    const bool setOk = setRead && setBack.size() == 2
        && setBack[0].type == setRecords[0].type
        && std::fabs(setBack[1].properties[0].value.asFloat() - 0.5f) < 1e-4f;

    const std::string slug = slugify("My Golden Hour 01");
    const bool slugOk = slug == "my-golden-hour-01";

    std::ostringstream stream;
    stream << (matched && slugOk && setOk ? "PASS" : "FAIL")
        << " | records=" << roundTripped.size()
        << " set=" << setBack.size()
        << " slug=" << slug
        << " error=" << (error.empty() ? std::string("-") : error);
    report = stream.str();
    return matched && slugOk && setOk;
}

bool componentSetSelfTest(std::string& report)
{
    Scene scene;
    const entt::entity source = scene.createEntity();
    const entt::entity target = scene.createEntity();

    // 不写死类型名：挑两个"可添加的对象组件"，复制到 B 再撤销。
    std::vector<scene::ComponentRecord> set;
    const scene::ComponentRegistry& registry = scene.getComponentRegistry();
    for (const scene::ComponentDescriptor& descriptor : registry.descriptors())
    {
        if (set.size() >= 2)
            break;
        if (!descriptor.serialized || !descriptor.addable || descriptor.requiresTransform ||
            descriptor.scope != scene::ComponentScope::Entity)
            continue;
        if (descriptor.type.find("transform") != std::string::npos)
            continue;
        if (!scene.addComponent(source, descriptor.type))
            continue;
        if (std::optional<scene::ComponentRecord> record = scene.readComponent(source, descriptor.type))
            set.push_back(std::move(*record));
    }

    const size_t picked = set.size();
    CommandStack stack;
    std::vector<std::unique_ptr<Command>> children;
    for (const scene::ComponentRecord& record : set)
    {
        std::optional<scene::ComponentRecord> before = scene.readComponent(target, record.type);
        if (!before && !scene.canAddComponent(target, record.type))
            continue;
        children.push_back(std::make_unique<SetComponentRecordCommand>(
            scene, target, record.type, std::move(before), record, "Paste Components"));
    }
    if (!children.empty())
        stack.execute(std::make_unique<CompositeCommand>("Paste Components", std::move(children)));

    size_t afterPaste = 0;
    for (const scene::ComponentRecord& record : set)
    {
        if (scene.readComponent(target, record.type))
            ++afterPaste;
    }

    stack.undo();
    size_t afterUndo = 0;
    for (const scene::ComponentRecord& record : set)
    {
        if (scene.readComponent(target, record.type))
            ++afterUndo;
    }

    // 预设文件往返：写到临时目录（不污染 config/presets），读回要比得出同样多组件。
    // 写到仓库内的临时目录：这台机器的 %TEMP% 对引擎进程是拒绝访问的（实测 ERROR_ACCESS_DENIED）。
    std::error_code code;
    const std::filesystem::path tempRoot =
        std::filesystem::current_path() / ".tmp" / "b5-component-set";
    PresetLibrary library(tempRoot);
    std::string error;
    const bool saved = !tempRoot.empty() && library.saveComponentPreset(set, "tmp set", error);
    std::vector<std::string> presetLabels;
    for (const PresetEntry& entry : library.entries())
    {
        if (entry.kind == "components")
            presetLabels.push_back(entry.label);
    }
    std::vector<scene::ComponentRecord> loaded;
    const bool loadedOk = saved && !library.entries().empty()
        && library.loadComponentPreset(library.entries().front(), loaded, error);
    std::filesystem::remove_all(tempRoot, code);

    const bool ok = picked >= 2 && afterPaste == picked && afterUndo == 0
        && loadedOk && loaded.size() == picked;
    std::ostringstream stream;
    stream << (ok ? "PASS" : "FAIL")
        << " | picked=" << picked
        << " pasted=" << afterPaste
        << " afterUndo=" << afterUndo
        << " preset=" << loaded.size()
        << " error=" << (error.empty() ? std::string("-") : error);
    report = stream.str();
    return ok;
}


bool PresetLibrary::scanDirectory(const std::filesystem::path& directory, std::string& report)
{
    std::ostringstream out;
    PresetLibrary library(directory);
    std::string error;
    library.rescan(error);
    if (!error.empty())
    {
        report = "rescan: " + error;
        return false;
    }

    int scenes = 0;
    int components = 0;
    int recordsTotal = 0;
    int failures = 0;
    for (const PresetEntry& entry : library.entries())
    {
        std::vector<scene::ComponentRecord> records;
        std::string loadError;
        bool ok = false;
        if (entry.kind == "scene")
        {
            ok = library.loadScenePreset(entry, records, loadError);
            ++scenes;
        }
        else if (entry.kind == "components")
        {
            ok = library.loadComponentPreset(entry, records, loadError);
            ++components;
        }
        else
        {
            loadError = "unknown kind '" + entry.kind + "'";
        }

        if (!ok || records.empty())
        {
            ++failures;
            out << "  FAIL [" << entry.kind << "] " << entry.path << "  "
                << (loadError.empty() ? std::string("no components") : loadError) << "\n";
            continue;
        }
        recordsTotal += static_cast<int>(records.size());
        out << "  ok   [" << entry.kind << "] " << records.size() << " component(s)  "
            << entry.label << "\n";
    }

    out << "presets=" << library.entries().size() << " scene=" << scenes
        << " components=" << components << " records=" << recordsTotal
        << " failures=" << failures << "\n";
    report = out.str();
    return failures == 0 && scenes > 0;
}

} // namespace editor
