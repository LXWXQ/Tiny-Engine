#include "Scene/CameraBookmarks.h"

#pragma warning(push)
#pragma warning(disable : 4244 4267 4996 5054 4127 4324)
#include <json.hpp>
#pragma warning(pop)

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <cerrno>
#include <cstring>
#include <system_error>

namespace scene
{
namespace
{
using json = nlohmann::json;

// glm 与 json 之间没有内置转换，单独写一个读 vec3 的小工具。
glm::vec3 readVec3(const json& node, const char* key, const glm::vec3& fallback)
{
    const auto it = node.find(key);
    if (it == node.end() || !it->is_array() || it->size() != 3)
        return fallback;
    glm::vec3 value(0.0f);
    for (int axis = 0; axis < 3; ++axis)
    {
        const json& component = (*it)[axis];
        value[axis] = component.is_number() ? component.get<float>() : fallback[axis];
    }
    return value;
}

json writeVec3(const glm::vec3& value)
{
    return json::array({ value.x, value.y, value.z });
}
} // namespace

CameraBookmarks::CameraBookmarks(std::filesystem::path filePath)
    : path(std::move(filePath))
{
}

bool CameraBookmarks::load(std::string& error)
{
    error.clear();
    bookmarks.clear();

    std::ifstream stream(path.string(), std::ios::binary);
    if (!stream)
    {
        std::error_code ignored;
        if (!std::filesystem::exists(path, ignored))
            return true;   // 还没有书签文件：空表，不是错误
        error = "cannot open " + path.string();
        return false;
    }

    std::ostringstream buffer;
    buffer << stream.rdbuf();
    const std::string text = buffer.str();
    if (text.empty())
        return true;

    int skipped = 0;
    try
    {
        const json root = json::parse(text);
        json list = json::array();
        if (root.is_array())
            list = root;
        else if (root.is_object())
            list = root.value("bookmarks", json::array());

        for (const json& item : list)
        {
            if (!item.is_object())
            {
                ++skipped;
                continue;
            }
            CameraBookmark bookmark;
            bookmark.name = item.value("name", std::string());
            if (bookmark.name.empty())
            {
                ++skipped;
                continue;
            }
            bookmark.position = readVec3(item, "position", glm::vec3(0.0f));
            bookmark.rotation = readVec3(item, "rotation", glm::vec3(0.0f));
            bookmark.fovDegrees = item.value("fovDegrees", 60.0f);
            bookmarks.push_back(bookmark);
        }
    }
    catch (const std::exception& parseError)
    {
        error = std::string("parse error: ") + parseError.what();
        bookmarks.clear();
        return false;
    }

    if (skipped > 0)
        std::cout << "[B6] 书签文件里有 " << skipped << " 条记录缺 name，已跳过 ("
            << path.string() << ")\n";
    return true;
}

bool CameraBookmarks::save(std::string& error) const
{
    error.clear();

    json list = json::array();
    for (const CameraBookmark& bookmark : bookmarks)
    {
        json item = json::object();
        item["name"] = bookmark.name;
        item["position"] = writeVec3(bookmark.position);
        item["rotation"] = writeVec3(bookmark.rotation);
        item["fovDegrees"] = bookmark.fovDegrees;
        list.push_back(item);
    }
    json root = json::object();
    root["version"] = 1;
    root["bookmarks"] = list;

    std::error_code ignored;
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty())
        std::filesystem::create_directories(parent, ignored);

    std::ofstream stream(path.string(), std::ios::binary | std::ios::trunc | std::ios::out);
    if (!stream)
    {
        error = "cannot write " + path.string() + " errno=" + std::to_string(errno) + " (" + std::strerror(errno) + ")" + " exists=" + (std::filesystem::exists(path) ? "1" : "0") + " parent=" + (std::filesystem::exists(path.parent_path()) ? "1" : "0");
        return false;
    }
    stream << root.dump(2) << "\n";
    if (!stream.good())
    {
        error = "write failed " + path.string();
        return false;
    }
    return true;
}

bool CameraBookmarks::upsert(const CameraBookmark& bookmark)
{
    for (CameraBookmark& existing : bookmarks)
    {
        if (existing.name == bookmark.name)
        {
            existing = bookmark;
            return false;
        }
    }
    bookmarks.push_back(bookmark);
    return true;
}

const CameraBookmark* CameraBookmarks::find(const std::string& name) const
{
    for (const CameraBookmark& bookmark : bookmarks)
    {
        if (bookmark.name == name)
            return &bookmark;
    }
    return nullptr;
}

bool CameraBookmarks::remove(const std::string& name)
{
    const auto it = std::find_if(bookmarks.begin(), bookmarks.end(),
        [&name](const CameraBookmark& bookmark) { return bookmark.name == name; });
    if (it == bookmarks.end())
        return false;
    bookmarks.erase(it);
    return true;
}

bool CameraBookmarks::selfTest(std::string& report)
{
    namespace fs = std::filesystem;

    int checks = 0;
    int failures = 0;
    std::ostringstream log;
    const auto record = [&](bool ok, const std::string& what)
    {
        ++checks;
        if (!ok)
        {
            ++failures;
            log << "  FAIL " << what << "\n";
        }
    };

    fs::path directory = fs::current_path() / ".tmp" / "bookmark-selftest";
    std::error_code ignored;
    fs::remove_all(directory, ignored);
    fs::create_directories(directory, ignored);
    const fs::path file = directory / "bookmarks.json";

    std::string error;

    CameraBookmarks missing(file);
    record(missing.load(error), "missing file loads without error");
    record(missing.all().empty(), "missing file gives an empty table");

    CameraBookmark hero;
    hero.name = "showcase-hero";
    hero.position = glm::vec3(0.0f, 3.6f, -14.0f);
    hero.rotation = glm::vec3(0.5f, 2.36f, 0.0f);
    hero.fovDegrees = 60.0f;

    CameraBookmark low;
    low.name = "p6-low";
    low.position = glm::vec3(12.0f, 1.5f, 8.0f);
    low.rotation = glm::vec3(-0.1f, 1.0f, 0.0f);
    low.fovDegrees = 45.0f;

    std::error_code fileEc;
    if (fs::exists(file, fileEc))
        fs::remove(file, fileEc);

    CameraBookmarks store(file);
    record(store.upsert(hero), "first insert reports new");
    record(store.upsert(low), "second insert reports new");
    const bool savedOnce = store.save(error);
    record(savedOnce, std::string("save writes the file (") + error + ")");
    record(fs::exists(file), "file exists after save");

    CameraBookmarks reloaded(file);
    const bool reloadedOnce = reloaded.load(error);
    record(reloadedOnce, std::string("reload parses the file (") + error + ")");
    record(reloaded.all().size() == 2, "reload keeps both entries");
    const CameraBookmark* heroBack = reloaded.find("showcase-hero");
    record(heroBack != nullptr, "reload finds an entry by name");
    if (heroBack != nullptr)
    {
        record(glm::length(heroBack->position - hero.position) < 1e-4f, "position round trips exactly");
        record(glm::length(heroBack->rotation - hero.rotation) < 1e-4f, "rotation round trips exactly");
        record(std::abs(heroBack->fovDegrees - hero.fovDegrees) < 1e-4f, "fov round trips exactly");
    }

    CameraBookmark heroMoved = hero;
    heroMoved.position = glm::vec3(1.0f, 2.0f, 3.0f);
    heroMoved.fovDegrees = 30.0f;
    record(!reloaded.upsert(heroMoved), "same name overwrites instead of appending");
    record(reloaded.all().size() == 2, "overwrite keeps the entry count");
    const CameraBookmark* movedBack = reloaded.find("showcase-hero");
    record(movedBack != nullptr && glm::length(movedBack->position - heroMoved.position) < 1e-4f,
        "overwrite replaces the stored pose");
    record(movedBack != nullptr && std::abs(movedBack->fovDegrees - 30.0f) < 1e-4f,
        "overwrite replaces the stored fov");

    record(reloaded.remove("p6-low"), "remove drops an entry");
    record(reloaded.all().size() == 1, "remove shrinks the table");
    record(reloaded.find("p6-low") == nullptr, "removed entry is gone");
    const bool savedAfterRemove = reloaded.save(error);
    record(savedAfterRemove, std::string("save after remove (") + error + ")");

    {
        std::ofstream broken(file.string(), std::ios::binary | std::ios::trunc);
        broken << "{ this is not json";
    }
    CameraBookmarks brokenReader(file);
    const bool brokenRejected = !brokenReader.load(error);
    record(brokenRejected, std::string("malformed file is reported as an error (") + error + ")");
    record(brokenReader.all().empty(), "malformed file leaves the table empty");

    fs::remove_all(directory, ignored);

    std::ostringstream summary;
    summary << "[B6] 相机书签自检 checks=" << checks << " pass=" << (checks - failures)
                << " fail=" << failures << "\n";
    summary << log.str();
    report = summary.str();
    return failures == 0;
}
}
