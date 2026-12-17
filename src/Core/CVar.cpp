#include "Core/CVar.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace tiny::cvar
{
namespace
{

std::string lower(std::string text)
{
    for (char& c : text)
    {
        if (c >= 'A' && c <= 'Z')
        {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

bool sameName(const std::string& a, const std::string& b)
{
    return lower(a) == lower(b);
}

Entry* findIn(std::vector<Entry>& entries, const std::string& name)
{
    for (Entry& entry : entries)
    {
        if (sameName(entry.name, name))
        {
            return &entry;
        }
    }
    return nullptr;
}

const Entry* findIn(const std::vector<Entry>& entries, const std::string& name)
{
    for (const Entry& entry : entries)
    {
        if (sameName(entry.name, name))
        {
            return &entry;
        }
    }
    return nullptr;
}

// 决策 130 复核：范围提示用 %g 打印，避免出现「[8.000000, 8192.000000]」这种噪声。
std::string formatNumber(double value)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.10g", value);
    return buffer;
}

bool parseInteger(const std::string& text, std::int64_t& out)
{
    if (text.empty())
    {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const long long value = std::strtoll(text.c_str(), &end, 10);
    if (errno != 0 || end == text.c_str() || *end != '\0')
    {
        return false;
    }
    out = static_cast<std::int64_t>(value);
    return true;
}

bool parseDouble(const std::string& text, double& out)
{
    if (text.empty())
    {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (errno != 0 || end == text.c_str() || *end != '\0' || !std::isfinite(value))
    {
        return false;
    }
    out = value;
    return true;
}

} // namespace

Registry& Registry::instance()
{
    static Registry registry;
    return registry;
}

Entry& Registry::registerBool(const std::string& name, bool defaultValue, const std::string& help)
{
    Entry* existing = findIn(entries_, name);
    // 重复注册只更新元数据，**不覆盖当前值** —— applyEngineCVars() 每次调用都会重新登记，
    // 若这里把当前值打回默认，--set 刚设好的值就会被自己抹掉（决策 129 踩到的第一个坑）。
    const bool fresh = (existing == nullptr);
    if (fresh)
    {
        entries_.push_back(Entry{});
        existing = &entries_.back();
    }
    Entry& entry = *existing;
    entry.name = name;
    entry.help = help;
    entry.type = Type::Bool;
    entry.hasRange = false;
    entry.defaultBool = defaultValue;
    if (fresh)
    {
        entry.boolValue = defaultValue;
    }
    return entry;
}

Entry& Registry::registerInt(const std::string& name, std::int64_t defaultValue, std::int64_t minValue,
                             std::int64_t maxValue, const std::string& help)
{
    const bool freshInt = (findIn(entries_, name) == nullptr);
    Entry& entry = registerBool(name, false, help);
    entry.type = Type::Int;
    entry.hasRange = true;
    entry.minValue = static_cast<double>(minValue);
    entry.maxValue = static_cast<double>(maxValue);
    entry.defaultInt = defaultValue;
    if (freshInt)
    {
        entry.intValue = defaultValue;
    }
    return entry;
}

Entry& Registry::registerFloat(const std::string& name, double defaultValue, double minValue, double maxValue,
                               const std::string& help)
{
    const bool freshFloat = (findIn(entries_, name) == nullptr);
    Entry& entry = registerBool(name, false, help);
    entry.type = Type::Float;
    entry.hasRange = true;
    entry.minValue = minValue;
    entry.maxValue = maxValue;
    entry.defaultFloat = defaultValue;
    if (freshFloat)
    {
        entry.floatValue = defaultValue;
    }
    return entry;
}

Entry& Registry::registerString(const std::string& name, const std::string& defaultValue, const std::string& help)
{
    const bool freshString = (findIn(entries_, name) == nullptr);
    Entry& entry = registerBool(name, false, help);
    entry.type = Type::String;
    entry.hasRange = false;
    entry.defaultString = defaultValue;
    if (freshString)
    {
        entry.stringValue = defaultValue;
    }
    return entry;
}

Entry* Registry::find(const std::string& name)
{
    return findIn(entries_, name);
}

const Entry* Registry::find(const std::string& name) const
{
    // 决策 130 复核：走 const 重载，不再 const_cast（去掉一个未定义行为面）。
    return findIn(entries_, name);
}

bool Registry::parseBool(const std::string& text, bool& out)
{
    const std::string value = lower(text);
    if (value == "1" || value == "true" || value == "on" || value == "yes")
    {
        out = true;
        return true;
    }
    if (value == "0" || value == "false" || value == "off" || value == "no")
    {
        out = false;
        return true;
    }
    return false;
}

bool Registry::set(const std::string& name, const std::string& text, std::string& error)
{
    Entry* entry = find(name);
    if (entry == nullptr)
    {
        error = "未知的 CVar \"" + name + "\"（用 --cvar-list 看全部 " + std::to_string(entries_.size()) + " 项）";
        return false;
    }
    switch (entry->type)
    {
    case Type::Bool:
    {
        bool value = false;
        if (!parseBool(text, value))
        {
            error = "\"" + entry->name + "\" 不是布尔值：\"" + text + "\"（可用 1/0、true/false、on/off、yes/no）";
            return false;
        }
        entry->boolValue = value;
        entry->explicitlySet = true;
        return true;
    }
    case Type::Int:
    {
        std::int64_t value = 0;
        if (!parseInteger(text, value))
        {
            error = "\"" + entry->name + "\" 不是整数：\"" + text + "\"";
            return false;
        }
        if (entry->hasRange && (static_cast<double>(value) < entry->minValue || static_cast<double>(value) > entry->maxValue))
        {
            error = "\"" + entry->name + "\" 超出范围 [" + std::to_string(static_cast<std::int64_t>(entry->minValue)) +
                    ", " + std::to_string(static_cast<std::int64_t>(entry->maxValue)) + "]：" + text;
            return false;
        }
        entry->intValue = value;
        entry->explicitlySet = true;
        return true;
    }
    case Type::Float:
    {
        double value = 0.0;
        if (!parseDouble(text, value))
        {
            error = "\"" + entry->name + "\" 不是数字（或不是有限值）：\"" + text + "\"";
            return false;
        }
        if (entry->hasRange && (value < entry->minValue || value > entry->maxValue))
        {
            error = "\"" + entry->name + "\" 超出范围 [" + formatNumber(entry->minValue) + ", " +
                    formatNumber(entry->maxValue) + "]：" + text;
            return false;
        }
        entry->floatValue = value;
        entry->explicitlySet = true;
        return true;
    }
    case Type::String:
    {
        entry->stringValue = text;
        entry->explicitlySet = true;
        return true;
    }
    }
    error = "\"" + entry->name + "\" 的类型无法解析";
    return false;
}

bool Registry::setFromAssignment(const std::string& assignment, std::string& error)
{
    const std::size_t equals = assignment.find('=');
    if (equals == std::string::npos || equals == 0u)
    {
        error = "--set 需要 name=value 形式，收到 \"" + assignment + "\"";
        return false;
    }
    const std::string name = assignment.substr(0u, equals);
    const std::string text = assignment.substr(equals + 1u);
    return set(name, text, error);
}

bool Registry::getBool(const std::string& name) const
{
    const Entry* entry = find(name);
    return (entry != nullptr && entry->type == Type::Bool) ? entry->boolValue : false;
}

std::int64_t Registry::getInt(const std::string& name) const
{
    const Entry* entry = find(name);
    return (entry != nullptr && entry->type == Type::Int) ? entry->intValue : 0;
}

double Registry::getFloat(const std::string& name) const
{
    const Entry* entry = find(name);
    return (entry != nullptr && entry->type == Type::Float) ? entry->floatValue : 0.0;
}

std::string Registry::getString(const std::string& name) const
{
    const Entry* entry = find(name);
    return (entry != nullptr && entry->type == Type::String) ? entry->stringValue : std::string();
}

bool Registry::isExplicitlySet(const std::string& name) const
{
    const Entry* entry = find(name);
    return entry != nullptr && entry->explicitlySet;
}

bool Registry::getBoolOr(const std::string& name, bool fallback) const
{
    const Entry* entry = find(name);
    if (entry == nullptr || entry->type != Type::Bool || !entry->explicitlySet)
    {
        return fallback;
    }
    return entry->boolValue;
}

std::int64_t Registry::getIntOr(const std::string& name, std::int64_t fallback) const
{
    const Entry* entry = find(name);
    if (entry == nullptr || entry->type != Type::Int || !entry->explicitlySet)
    {
        return fallback;
    }
    return entry->intValue;
}

double Registry::getFloatOr(const std::string& name, double fallback) const
{
    const Entry* entry = find(name);
    if (entry == nullptr || entry->type != Type::Float || !entry->explicitlySet)
    {
        return fallback;
    }
    return entry->floatValue;
}

std::vector<const Entry*> Registry::sortedEntries() const
{
    std::vector<const Entry*> view;
    view.reserve(entries_.size());
    for (const Entry& entry : entries_)
    {
        view.push_back(&entry);
    }
    std::stable_sort(view.begin(), view.end(), [](const Entry* a, const Entry* b) { return a->name < b->name; });
    return view;
}

void Registry::resetAll()
{
    for (Entry& entry : entries_)
    {
        entry.boolValue = entry.defaultBool;
        entry.intValue = entry.defaultInt;
        entry.floatValue = entry.defaultFloat;
        entry.stringValue = entry.defaultString;
        entry.explicitlySet = false;
    }
}

void Registry::clear()
{
    entries_.clear();
}

const char* Registry::typeName(Type type)
{
    switch (type)
    {
    case Type::Bool:
        return "bool";
    case Type::Int:
        return "int";
    case Type::Float:
        return "float";
    case Type::String:
        return "string";
    }
    return "?";
}

bool Registry::selfTest(std::string& report)
{
    Registry registry;
    int failures = 0;
    int checks = 0;
    auto check = [&](bool condition, const char* what) {
        ++checks;
        if (!condition)
        {
            ++failures;
            report += std::string("  FAIL ") + what + "\n";
        }
    };

    registry.registerBool("r.test.flag", true, "布尔");
    registry.registerInt("r.test.count", 4, 1, 8, "整数");
    registry.registerFloat("r.test.scale", 0.5, 0.0, 2.0, "浮点");
    registry.registerString("r.test.name", "abc", "字符串");
    check(registry.entries().size() == 4u, "registered four entries");
    check(registry.getBool("r.test.flag"), "bool default");
    check(registry.getInt("r.test.count") == 4, "int default");
    check(std::abs(registry.getFloat("r.test.scale") - 0.5) < 1e-9, "float default");
    check(registry.getString("r.test.name") == "abc", "string default");

    // 名字大小写不敏感，重复注册覆盖而不是追加。
    registry.registerFloat("R.Test.Scale", 0.25, 0.0, 2.0, "浮点");
    check(registry.entries().size() == 4u, "duplicate registration overwrites");
    // 重复注册只更新元数据，不吃默认值（决策 129 的修复点）：当前值仍是 0.5。
    check(std::abs(registry.getFloat("r.test.scale") - 0.5) < 1e-9, "re-registration keeps current value");
    std::string overwriteError;
    registry.set("r.test.scale", "1.5", overwriteError);
    registry.registerFloat("r.test.scale", 0.25, 0.0, 2.0, "浮点");
    check(std::abs(registry.getFloat("r.test.scale") - 1.5) < 1e-9, "re-registration does not clobber a set value");

    std::string error;
    bool ok = registry.set("r.test.flag", "off", error);
    check(ok && !registry.getBool("r.test.flag"), "parse bool off");
    ok = registry.set("r.test.flag", "TRUE", error);
    check(ok && registry.getBool("r.test.flag"), "parse bool case-insensitive");
    ok = registry.set("r.test.flag", "maybe", error);
    check(!ok && !error.empty(), "reject bad bool");

    ok = registry.set("r.test.count", "8", error);
    check(ok && registry.getInt("r.test.count") == 8, "int upper bound accepted");
    ok = registry.set("r.test.count", "9", error);
    check(!ok && error.find("超出范围") != std::string::npos, "reject int above range");
    ok = registry.set("r.test.count", "3.5", error);
    check(!ok, "reject float text for int");

    ok = registry.set("r.test.scale", "nan", error);
    check(!ok, "reject nan");
    ok = registry.set("r.test.scale", "2.0", error);
    check(ok && std::abs(registry.getFloat("r.test.scale") - 2.0) < 1e-9, "float upper bound accepted");
    ok = registry.set("r.test.scale", "2.5", error);
    check(!ok, "reject float above range");

    ok = registry.set("r.nope", "1", error);
    check(!ok && error.find("未知的 CVar") != std::string::npos, "reject unknown name");

    ok = registry.setFromAssignment("r.test.name=hello", error);
    check(ok && registry.getString("r.test.name") == "hello", "assignment form");
    ok = registry.setFromAssignment("r.test.name", error);
    check(!ok, "reject assignment without equals");

    check(registry.sortedEntries().size() == 4u, "sorted view size");
    check(std::string(Registry::typeName(Type::Float)) == "float", "typeName");

    // 决策 130 复核：原来这里是一个恒真式（!x || x），等于没测；改成「先改值再 reset」。
    ok = registry.set("r.test.flag", "off", error);
    check(ok && !registry.getBool("r.test.flag"), "set bool before resetAll");
    registry.resetAll();
    check(registry.getBool("r.test.flag"), "resetAll restores bool");
    check(registry.getInt("r.test.count") == 4, "resetAll restores int");
    check(std::abs(registry.getFloat("r.test.scale") - 0.25) < 1e-9, "resetAll restores float");
    check(registry.getString("r.test.name") == "abc", "resetAll restores string");

    report += "cvar: " + std::to_string(checks) + " checks, " + std::to_string(failures) + " failures\n";
    return failures == 0;
}

} // namespace tiny::cvar
