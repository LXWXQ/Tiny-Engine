#include "RHI/StatRegistry.h"

#include <cstring>
#include <sstream>

namespace tiny::stats
{
    const char* kindName(Kind kind)
    {
        switch (kind)
        {
        case Kind::Timer: return "timer";
        case Kind::Counter: return "counter";
        case Kind::Gauge: return "gauge";
        }
        return "?";
    }

    Registry& Registry::instance()
    {
        static Registry registry;
        return registry;
    }

    Entry& Registry::fetch(const char* name, const char* group, const char* unit, Kind kind)
    {
        // 线性查找：条目数在几十的量级，比哈希表少一次分配，而且登记顺序就是
        // HUD 的显示顺序（与执行顺序一致，读起来顺）。
        for (Entry& entry : items)
        {
            if (std::strcmp(entry.name.c_str(), name) == 0)
            {
                if (entry.seenThisFrame)
                    return entry;
                // 名字撞了但没在本帧出现过：沿用登记时的时间类型即可，不改 kind。
                if (entry.kind == Kind::Counter && kind != Kind::Counter)
                    entry.kind = kind;
                return entry;
            }
        }
        Entry entry;
        entry.name = name;
        entry.group = group;
        entry.unit = unit;
        entry.kind = kind;
        items.push_back(std::move(entry));
        return items.back();
    }

    void Registry::accumulate(const char* name, const char* group, const char* unit, double delta)
    {
        if (!enabledFlag || name == nullptr || name[0] == '\0')
            return;
        Entry& entry = fetch(name, group != nullptr ? group : "其它", unit != nullptr ? unit : "count", Kind::Counter);
        entry.pending += delta;
        entry.seenThisFrame = true;
    }

    void Registry::observe(const char* name, const char* group, const char* unit, double value, Kind kind)
    {
        if (!enabledFlag || name == nullptr || name[0] == '\0')
            return;
        Entry& entry = fetch(name, group != nullptr ? group : "其它", unit != nullptr ? unit : "count", kind);
        entry.pending = value;
        entry.seenThisFrame = true;
    }

    void Registry::beginFrame()
    {
        for (Entry& entry : items)
        {
            entry.pending = 0.0;
            entry.seenThisFrame = false;
        }
    }

    void Registry::endFrame()
    {
        constexpr double kEmaAlpha = 1.0 / 8.0;
        for (Entry& entry : items)
        {
            if (!entry.seenThisFrame)
            {
                entry.pending = 0.0;
                continue;   // 本帧没有写入的条目不参与平滑，否则会慢慢漂向 0
            }
            entry.value = entry.pending;
            entry.pending = 0.0;
            entry.average += (entry.value - entry.average) * kEmaAlpha;
            if (entry.value > entry.peak)
                entry.peak = entry.value;
            entry.total += entry.value;
            ++entry.frames;
            entry.seenThisFrame = false;
        }
    }

    const Entry* Registry::find(const std::string& name) const
    {
        for (const Entry& entry : items)
        {
            if (entry.name == name)
                return &entry;
        }
        return nullptr;
    }

    void Registry::reset()
    {
        items.clear();
    }

    bool Registry::selfTest(std::string& report)
    {
        std::ostringstream out;
        bool ok = true;
        Registry registry;

        registry.accumulate("t.counter", "g", "count", 3.0);
        registry.accumulate("t.counter", "g", "count", 4.0);
        const Entry* counter = registry.find("t.counter");
        if (counter == nullptr || counter->pending != 7.0 || counter->value != 0.0 || !counter->seenThisFrame)
        {
            out << "FAIL counter accumulate: " << (counter ? counter->pending : -1.0) << "\n";
            ok = false;
        }
        else
        {
            out << "[ok] counter accumulate = 7\n";
        }

        registry.observe("t.timer", "gpu", "ms", 1.5, Kind::Timer);
        registry.observe("t.timer", "gpu", "ms", 0.5, Kind::Timer);
        const Entry* timer = registry.find("t.timer");
        if (timer == nullptr || timer->pending != 0.5 || timer->kind != Kind::Timer)
        {
            out << "FAIL timer overwrite\n";
            ok = false;
        }
        else
        {
            out << "[ok] timer overwrite = 0.5\n";
        }

        registry.endFrame();
        counter = registry.find("t.counter");
        timer = registry.find("t.timer");
        if (counter == nullptr || counter->frames != 1 || counter->peak != 7.0 ||
            counter->average != 7.0 / 8.0)
        {
            out << "FAIL endFrame settle\n";
            ok = false;
        }
        else
        {
            out << "[ok] endFrame: frames=1 peak=7 ema=0.875\n";
        }
        if (timer == nullptr || timer->peak != 0.5)
        {
            out << "FAIL peak tracking\n";
            ok = false;
        }
        else
        {
            out << "[ok] peak tracking = 0.5\n";
        }

        registry.beginFrame();
        counter = registry.find("t.counter");
        if (counter == nullptr || counter->pending != 0.0 || counter->seenThisFrame || counter->value != 7.0)
        {
            out << "FAIL beginFrame reset\n";
            ok = false;
        }
        else
        {
            out << "[ok] beginFrame clears value, keeps ema = " << counter->average << "\n";
        }

        // 本帧没写入的条目不能参与平滑（否则空闲项会漂向 0）。
        const double emaBefore = counter != nullptr ? counter->average : -1.0;
        registry.endFrame();
        counter = registry.find("t.counter");
        if (counter == nullptr || counter->average != emaBefore || counter->frames != 1)
        {
            out << "FAIL unseen entry must not drift\n";
            ok = false;
        }
        else
        {
            out << "[ok] unseen entry keeps ema\n";
        }

        registry.setEnabled(false);
        registry.accumulate("t.disabled", "g", "count", 1.0);
        if (registry.find("t.disabled") != nullptr)
        {
            out << "FAIL disabled registry must not register\n";
            ok = false;
        }
        else
        {
            out << "[ok] disabled registry ignores writes\n";
        }
        registry.setEnabled(true);

        registry.reset();
        if (!registry.entries().empty() || registry.find("t.counter") != nullptr)
        {
            out << "FAIL reset\n";
            ok = false;
        }
        else
        {
            out << "[ok] reset clears entries\n";
        }

        out << "[statreg] " << (ok ? "PASS" : "FAIL") << " | checks=8\n";
        report = out.str();
        return ok;
    }
}
