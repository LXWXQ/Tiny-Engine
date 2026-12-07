#include "Editor/PresetLibrary.h"

#include "Editor/SceneSerializer.h"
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
        if (code)
        {
            error = "cannot create " + root.string() + ": " + code.message();
            return;
        }
        return;
    }

    for (const auto& entry : std::filesystem::directory_iterator(root, code))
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

    const std::string slug = slugify("My Golden Hour 01");
    const bool slugOk = slug == "my-golden-hour-01";

    std::ostringstream stream;
    stream << (matched && slugOk ? "PASS" : "FAIL")
        << " | records=" << roundTripped.size()
        << " slug=" << slug
        << " error=" << (error.empty() ? std::string("-") : error);
    report = stream.str();
    return matched && slugOk;
}

} // namespace editor
