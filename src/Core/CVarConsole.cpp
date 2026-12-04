#include "Core/CVarConsole.h"

#include "Core/CVar.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace tiny::cvar
{
namespace
{
constexpr std::size_t kMaxHistory = 64;

std::string trim(const std::string& text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r' || text[begin] == '\n'))
    {
        ++begin;
    }
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' ||
                           text[end - 1] == '\n'))
    {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// 「命令 + 剩余」：剩余部分保留原始空白（字符串值里可以有空格），只去掉两端。
void splitCommand(const std::string& line, std::string& command, std::string& rest)
{
    const std::string trimmed = trim(line);
    const std::size_t space = trimmed.find_first_of(" \t");
    if (space == std::string::npos)
    {
        command = lower(trimmed);
        rest.clear();
        return;
    }
    command = lower(trimmed.substr(0, space));
    rest = trim(trimmed.substr(space + 1));
}

std::string valueText(const Entry& entry)
{
    switch (entry.type)
    {
    case Type::Bool:
        return entry.boolValue ? "true" : "false";
    case Type::Int:
        return std::to_string(entry.intValue);
    case Type::Float:
    {
        char buffer[64] = {};
        std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(entry.floatValue));
        return buffer;
    }
    case Type::String:
        return entry.stringValue;
    }
    return {};
}

std::string defaultText(const Entry& entry)
{
    switch (entry.type)
    {
    case Type::Bool:
        return entry.defaultBool ? "true" : "false";
    case Type::Int:
        return std::to_string(entry.defaultInt);
    case Type::Float:
    {
        char buffer[64] = {};
        std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(entry.defaultFloat));
        return buffer;
    }
    case Type::String:
        return entry.defaultString;
    }
    return {};
}

bool isDefault(const Entry& entry)
{
    switch (entry.type)
    {
    case Type::Bool:
        return entry.boolValue == entry.defaultBool;
    case Type::Int:
        return entry.intValue == entry.defaultInt;
    case Type::Float:
        return entry.floatValue == entry.defaultFloat;
    case Type::String:
        return entry.stringValue == entry.defaultString;
    }
    return true;
}

// 「名字 + 值」：只有第一个词是名字，其余整体是值（`set r.ext.name hello world`）。
void splitAssignment(const std::string& rest, std::string& name, std::string& value)
{
    const std::size_t space = rest.find_first_of(" \t");
    if (space == std::string::npos)
    {
        name = rest;
        value.clear();
        return;
    }
    name = rest.substr(0, space);
    value = trim(rest.substr(space + 1));
}

const char* const kHelp =
    "命令：\n"
    "  set <名字> <值>      改一个 CVar（类型与范围在这一步校验）\n"
    "  get <名字>           打印当前值与默认值\n"
    "  list [前缀]          列出条目（缺省全部）\n"
    "  reset <名字> | all   恢复默认值\n"
    "  save [路径] [all]    写 ini（缺省 config/cvars.ini，只写与默认值不同的项）\n"
    "  load [路径]          读 ini，逐行 name = value\n"
    "  exec <文件>          逐行执行脚本（# 注释、空行跳过）\n"
    "  help                 本帮助";

// 自检用的临时 ini。环境里可能只允许写工作区（例如被沙箱或只读目录限制），所以逐个试写一下才算数。
std::filesystem::path selftestTempPath()
{
    std::vector<std::filesystem::path> candidates;
    if (const char* overrideDir = std::getenv("TINY_SELFTEST_TEMP"))
    {
        candidates.emplace_back(overrideDir);
    }
    candidates.emplace_back("build-ninja");
    candidates.emplace_back("build");
    std::error_code ec;
    const std::filesystem::path systemTemp = std::filesystem::temp_directory_path(ec);
    if (!ec)
    {
        candidates.push_back(systemTemp);
    }
    candidates.emplace_back(".");

    for (const std::filesystem::path& dir : candidates)
    {
        const std::filesystem::path probe = dir / "tiny_cvar_console_selftest.ini";
        std::ofstream file(probe, std::ios::binary | std::ios::trunc);
        if (file)
        {
            file.close();
            return probe;
        }
    }
    return std::filesystem::path("tiny_cvar_console_selftest.ini");
}

ConsoleResult fail(const std::string& text)
{
    return ConsoleResult{false, text};
}

ConsoleResult ok(const std::string& text)
{
    return ConsoleResult{true, text};
}
} // namespace

Console& Console::instance()
{
    static Console console;
    return console;
}

std::string Console::defaultIniPath()
{
    return "config/cvars.ini";
}

void Console::pushHistory(const std::string& line)
{
    const std::string trimmed = trim(line);
    if (trimmed.empty())
    {
        return;
    }
    if (!history_.empty() && history_.back() == trimmed)
    {
        return;
    }
    history_.push_back(trimmed);
    while (history_.size() > kMaxHistory)
    {
        history_.erase(history_.begin());
    }
}

ConsoleResult Console::execute(const std::string& line)
{
    std::string command;
    std::string rest;
    splitCommand(line, command, rest);

    if (command.empty())
    {
        return ok(std::string());
    }

    Registry& registry = Registry::instance();

    if (command == "help")
    {
        return ok(kHelp);
    }

    if (command == "set")
    {
        std::string name;
        std::string value;
        splitAssignment(rest, name, value);
        if (name.empty() || value.empty())
        {
            return fail("用法：set <名字> <值>");
        }
        std::string error;
        if (!registry.set(name, value, error))
        {
            return fail(error);
        }
        const Entry* entry = registry.find(name);
        const std::string shown = entry != nullptr ? valueText(*entry) : value;
        return ok(name + " = " + shown);
    }

    if (command == "get")
    {
        if (rest.empty())
        {
            return fail("用法：get <名字>");
        }
        const Entry* entry = registry.find(rest);
        if (entry == nullptr)
        {
            return fail("未注册的 CVar：" + rest);
        }
        std::string text = entry->name + " = " + valueText(*entry) + "（" + Registry::typeName(entry->type) + "，默认 " +
                           defaultText(*entry) + "）";
        if (!entry->help.empty())
        {
            text += "\n  " + entry->help;
        }
        return ok(text);
    }

    if (command == "list")
    {
        const std::vector<const Entry*> sorted = registry.sortedEntries();
        std::string text;
        std::size_t matched = 0;
        for (const Entry* entry : sorted)
        {
            if (entry == nullptr)
            {
                continue;
            }
            if (!rest.empty() && entry->name.compare(0, rest.size(), rest) != 0)
            {
                continue;
            }
            ++matched;
            text += entry->name + " = " + valueText(*entry);
            if (!isDefault(*entry))
            {
                text += "（默认 " + defaultText(*entry) + "）";
            }
            text += "\n";
        }
        if (matched == 0)
        {
            return fail(rest.empty() ? std::string("注册表是空的") : "没有匹配 \"" + rest + "\" 的条目");
        }
        text += "共 " + std::to_string(matched) + " 项";
        return ok(text);
    }

    if (command == "reset")
    {
        if (rest.empty())
        {
            return fail("用法：reset <名字> | all");
        }
        if (lower(rest) == "all")
        {
            const std::size_t count = registry.entries().size();
            registry.resetAll();
            return ok("已把 " + std::to_string(count) + " 项恢复默认值");
        }
        const Entry* entry = registry.find(rest);
        if (entry == nullptr)
        {
            return fail("未注册的 CVar：" + rest);
        }
        std::string error;
        if (!registry.set(rest, defaultText(*entry), error))
        {
            return fail(error);
        }
        return ok(rest + " = " + defaultText(*entry) + "（默认值）");
    }

    if (command == "save")
    {
        // 路径里可能有空格（`C:\Users\Admin\Desktop\Vs code Demo\x.ini`），所以不能按空白切成
        // 「名字 + 值」：整段 rest 都是路径，只有尾部恰好是 ` all` 时才当关键字剥掉。
        std::string path = trim(rest);
        bool includeDefaults = false;
        if (path.size() > 4 && lower(path.substr(path.size() - 4)) == " all")
        {
            includeDefaults = true;
            path = trim(path.substr(0, path.size() - 4));
        }
        if (path.empty())
        {
            path = defaultIniPath();
        }
        std::string error;
        if (!saveIni(path, includeDefaults, error))
        {
            return fail(error);
        }
        return ok("已写 " + path + (includeDefaults ? "（含默认值）" : "（只写与默认值不同的项）"));
    }

    if (command == "load")
    {
        const std::string path = rest.empty() ? defaultIniPath() : rest;
        std::string report;
        if (!loadIni(path, report))
        {
            return fail(report);
        }
        return ok(report);
    }

    if (command == "exec")
    {
        if (rest.empty())
        {
            return fail("用法：exec <文件>");
        }
        return executeScript(rest);
    }

    return fail("未知命令 \"" + command + "\"（输入 help 看可用命令）");
}

bool Console::saveIni(const std::string& path, bool includeDefaults, std::string& error) const
{
    error.clear();
    if (path.empty())
    {
        error = "ini 路径为空";
        return false;
    }

    std::error_code ec;
    const std::filesystem::path target(path);
    if (target.has_parent_path())
    {
        std::filesystem::create_directories(target.parent_path(), ec);
        if (ec)
        {
            error = "无法创建目录 " + target.parent_path().string() + "：" + ec.message();
            return false;
        }
    }

    std::ostringstream out;
    out << "# Tiny Engine CVar overrides\n";
    out << "# 由 tiny::cvar::Console::saveIni 生成（决策 151）。读回用 --cvar-load <path>。\n";
    out << "# 格式：name = value   （# 起到行尾是注释）\n";
    out << "# saveIni 缺省只写「与注册默认值不同」的项，--cvar-save ... all 才写全表。\n";

    const std::vector<const Entry*> sorted = Registry::instance().sortedEntries();
    std::size_t written = 0;
    for (const Entry* entry : sorted)
    {
        if (entry == nullptr)
        {
            continue;
        }
        if (!includeDefaults && isDefault(*entry))
        {
            continue;
        }
        out << entry->name << " = " << valueText(*entry) << "   # default: " << defaultText(*entry) << "\n";
        ++written;
    }
    if (written == 0)
    {
        out << "# （没有与默认值不同的项）\n";
    }

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file)
    {
        error = "无法写入 " + path;
        return false;
    }
    file << out.str();
    if (!file)
    {
        error = "写入 " + path + " 失败";
        return false;
    }
    return true;
}

bool Console::loadIni(const std::string& path, std::string& report)
{
    report.clear();
    if (path.empty())
    {
        report = "ini 路径为空";
        return false;
    }

    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        report = "无法读取 " + path + "（文件不存在？）";
        return false;
    }

    Registry& registry = Registry::instance();
    std::string line;
    std::size_t lineNumber = 0;
    std::size_t applied = 0;
    std::size_t unknown = 0;
    std::size_t failed = 0;
    std::ostringstream problems;

    while (std::getline(file, line))
    {
        ++lineNumber;
        const std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';')
        {
            continue;
        }

        const std::size_t equals = trimmed.find('=');
        if (equals == std::string::npos)
        {
            ++failed;
            problems << "  第 " << lineNumber << " 行缺少 '='：" << trimmed << "\n";
            continue;
        }

        const std::string name = trim(trimmed.substr(0, equals));
        std::string value = trim(trimmed.substr(equals + 1));
        // 行尾注释：值与默认注释之间用空白分隔（值本身含 '#' 的情况不支持，够用且可解释）
        const std::size_t comment = value.find("  #");
        if (comment != std::string::npos)
        {
            value = trim(value.substr(0, comment));
        }
        if (name.empty())
        {
            ++failed;
            problems << "  第 " << lineNumber << " 行名字为空\n";
            continue;
        }

        if (registry.find(name) == nullptr)
        {
            ++unknown;
            problems << "  第 " << lineNumber << " 行未知 CVar \"" << name << "\"（跳过）\n";
            continue;
        }

        std::string error;
        if (!registry.set(name, value, error))
        {
            ++failed;
            problems << "  第 " << lineNumber << " 行 " << error << "\n";
            continue;
        }
        ++applied;
    }

    std::ostringstream summary;
    summary << "载入 " << path << "：应用 " << applied << " 项，跳过未知 " << unknown << " 行，失败 " << failed
            << " 行";
    report = summary.str();
    if (!problems.str().empty())
    {
        report += "\n";
        report += problems.str();
        while (!report.empty() && report.back() == '\n')
        {
            report.pop_back();
        }
    }
    // 未知名字不算失败（前向兼容：老引擎读新配置只是忽略）；已知名字赋值失败才算。
    return failed == 0;
}

ConsoleResult Console::executeScript(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return fail("无法读取脚本 " + path);
    }

    std::string line;
    std::size_t lineNumber = 0;
    std::size_t executed = 0;
    std::size_t failed = 0;
    std::string output;

    while (std::getline(file, line))
    {
        ++lineNumber;
        const std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';')
        {
            continue;
        }
        if (lower(trimmed) == "exec")
        {
            ++failed;
            output += "第 " + std::to_string(lineNumber) + " 行：脚本里不能再 exec（避免递归）\n";
            continue;
        }
        const ConsoleResult result = execute(trimmed);
        ++executed;
        if (!result.success)
        {
            ++failed;
            output += "第 " + std::to_string(lineNumber) + " 行失败：" + result.output + "\n";
        }
        else if (!result.output.empty())
        {
            output += result.output + "\n";
        }
    }

    while (!output.empty() && output.back() == '\n')
    {
        output.pop_back();
    }
    if (failed != 0)
    {
        return fail("脚本 " + path + "：" + std::to_string(executed) + " 条命令，" + std::to_string(failed) +
                    " 条失败\n" + output);
    }
    return ok("脚本 " + path + "：" + std::to_string(executed) + " 条命令全部成功" +
              (output.empty() ? std::string() : "\n" + output));
}

bool Console::selfTest(std::string& report)
{
    report.clear();
    std::string problems;
    std::size_t checks = 0;
    std::size_t failures = 0;

    auto check = [&](bool condition, const char* label) {
        ++checks;
        if (!condition)
        {
            ++failures;
            problems += "  [fail] ";
            problems += label;
            problems += "\n";
        }
    };

    Registry& registry = Registry::instance();
    registry.clear();
    registry.registerBool("r.test.flag", false, "自检用：布尔");
    registry.registerInt("r.test.count", 7, 0, 16, "自检用：整数");
    registry.registerFloat("r.test.ratio", 0.5, 0.0, 1.0, "自检用：浮点");
    registry.registerString("r.test.name", "hello", "自检用：字符串");

    Console& console = instance();

    ConsoleResult result = console.execute("set r.test.count 12");
    check(result.success, "set 合法整数应成功");
    check(registry.getInt("r.test.count") == 12, "set 后取值应为 12");

    result = console.execute("set r.test.count 99");
    check(!result.success, "set 越界应失败");
    check(registry.getInt("r.test.count") == 12, "越界失败后取值不变");

    result = console.execute("set r.test.flag on");
    check(result.success && registry.getBool("r.test.flag"), "set 布尔 on 应生效");

    result = console.execute("set r.test.flag maybe");
    check(!result.success, "set 非法布尔应失败");

    result = console.execute("set r.test.name two words");
    check(result.success && registry.getString("r.test.name") == "two words", "set 字符串应保留空格");

    result = console.execute("get r.test.count");
    check(result.success && result.output.find("= 12") != std::string::npos, "get 应打印当前值");

    result = console.execute("list r.test.");
    check(result.success, "list 前缀应成功");
    check(result.output.find("r.test.name") != std::string::npos, "list 应包含前缀匹配项");

    result = console.execute("reset r.test.count");
    check(result.success && registry.getInt("r.test.count") == 7, "reset 单项应回默认值");

    result = console.execute("reset all");
    check(result.success && !registry.getBool("r.test.flag"), "reset all 应清掉布尔改动");

    // save → reset all → load 往返
    const std::filesystem::path temp = selftestTempPath();
    console.execute("set r.test.count 15");
    std::string error;
    check(console.saveIni(temp.string(), false, error), "saveIni 应成功");
    std::string text;
    {
        std::ifstream file(temp, std::ios::binary);
        std::ostringstream buffer;
        buffer << file.rdbuf();
        text = buffer.str();
    }
    check(text.find("r.test.count = 15") != std::string::npos, "ini 应含被改动的项");
    check(text.find("r.test.flag") == std::string::npos, "ini 缺省不应含未改动项");

    console.execute("reset all");
    std::string report2;
    check(console.loadIni(temp.string(), report2), "loadIni 应成功");
    check(registry.getInt("r.test.count") == 15, "loadIni 应恢复 saved 值");

    // 未知名字只警告、不算失败
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        file << "r.test.count = 3\n";
        file << "r.unknown.thing = 1\n";
    }
    check(console.loadIni(temp.string(), report2), "未知名字不应导致整体失败");
    check(report2.find("未知") != std::string::npos, "未知名字应出现在报告里");
    check(registry.getInt("r.test.count") == 3, "未知名字之前的行应已应用");

    // 已知名字越界 → 整体失败
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        file << "r.test.count = 999\n";
    }
    check(!console.loadIni(temp.string(), report2), "越界赋值应导致整体失败");

    // 脚本：一条成功 + 一条失败
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        file << "# 注释行\n";
        file << "\n";
        file << "set r.test.count 4\n";
        file << "bogus-command\n";
    }
    result = console.executeScript(temp.string());
    check(!result.success, "脚本含失败命令时整体应失败");
    check(registry.getInt("r.test.count") == 4, "脚本里的成功行应生效");

    result = console.execute("unknown-command");
    check(!result.success && result.output.find("help") != std::string::npos, "未知命令应提示 help");

    console.pushHistory("get r.test.count");
    console.pushHistory("get r.test.count");
    check(console.history().size() == 1, "重复命令不应重复入历史");

    std::error_code ec;
    std::filesystem::remove(temp, ec);
    registry.clear();

    if (failures == 0)
    {
        report = "[cvarconsole] PASS | checks=" + std::to_string(checks) + " failures=0";
        return true;
    }
    report = "[cvarconsole] FAIL | checks=" + std::to_string(checks) + " failures=" + std::to_string(failures) +
             "\n" + problems;
    return false;
}

} // namespace tiny::cvar
