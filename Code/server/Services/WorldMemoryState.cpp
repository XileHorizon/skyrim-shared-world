#include "WorldMemoryState.h"

#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

WorldMemoryState::ClockResult WorldMemoryState::OwnerClock(const double aDays, const bool aNewSession)
{
    if (!std::isfinite(aDays) || aDays < 0.0)
        return m_paused ? ClockResult::kRefused : ClockResult::kNormal;

    m_ownerOnline = true;

    if (!HasClock())
    {
        m_first = m_clock = m_sessionStart = aDays;
        return ClockResult::kNormal;
    }

    if (aDays < m_first - kMargin)
    {
        m_low = -1.0;
        m_paused = true;
        return ClockResult::kRefused;
    }
    m_paused = false;

    if (aDays < m_clock - kMargin)
    {
        // The game's clock can read oddly for a moment while a save loads: believe it when it says so twice.
        if (m_low < 0.0 || aDays < m_low - kMargin)
        {
            m_low = aDays;
            return ClockResult::kUnconfirmed;
        }
        RollBackTo(m_low);
        m_clock = aDays;
        m_sessionStart = m_low;
        m_low = -1.0;
        return ClockResult::kRolledBack;
    }

    m_low = -1.0;
    if (aNewSession)
        m_sessionStart = aDays;
    if (aDays > m_clock)
        m_clock = aDays;
    return ClockResult::kNormal;
}

void WorldMemoryState::OwnerLeft()
{
    m_ownerOnline = false;
    m_paused = false;
    m_low = -1.0;
}

double WorldMemoryState::Stamp() const noexcept
{
    if (m_low >= 0.0)
        return m_low;
    // While the owner is away their clock stands still, and they usually come back a little before it: the last
    // minutes they didn't save. That must not undo what others did meanwhile, so it counts as done when their last
    // session began. Only an owner save from before that session undoes it.
    return m_ownerOnline ? m_clock : m_sessionStart;
}

bool WorldMemoryState::RecordDeath(const Key& acKey, const std::string& acName)
{
    if (!HasClock() || m_paused || acKey.first.empty() || IsDead(acKey))
        return false;
    m_records[acKey] = Record{true, Stamp(), acName};
    return true;
}

void WorldMemoryState::RollBackTo(const double aDays)
{
    for (auto& [key, record] : m_records)
    {
        if (record.Dead && record.Stamp > aDays + kMargin)
        {
            record.Dead = false;
            record.Stamp = aDays;
        }
    }
}

void WorldMemoryState::RestoreFrom(const WorldMemoryState& acOther)
{
    auto records = acOther.m_records;
    // The other memory's stamps can be later than our clock (undoing a rollback): they count as done by now.
    for (auto& [key, record] : records)
    {
        if (HasClock() && record.Stamp > m_clock)
            record.Stamp = m_clock;
    }
    for (const auto& [key, record] : m_records)
    {
        if (records.find(key) == records.end())
            records[key] = Record{false, HasClock() ? m_clock : record.Stamp, record.Name};
    }
    m_records = std::move(records);
    if (!HasClock())
    {
        m_first = acOther.m_first;
        m_clock = acOther.m_clock;
        m_sessionStart = acOther.m_sessionStart;
    }
}

std::vector<WorldMemoryState::Key> WorldMemoryState::Dead() const
{
    std::vector<Key> keys;
    for (const auto& [key, record] : m_records)
        if (record.Dead)
            keys.push_back(key);
    return keys;
}

std::vector<WorldMemoryState::Key> WorldMemoryState::Undone() const
{
    std::vector<Key> keys;
    for (const auto& [key, record] : m_records)
        if (!record.Dead)
            keys.push_back(key);
    return keys;
}

bool WorldMemoryState::IsDead(const Key& acKey) const
{
    const auto cItor = m_records.find(acKey);
    return cItor != m_records.end() && cItor->second.Dead;
}

std::string WorldMemoryState::ToText() const
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    out << "worldmemory 1\n" << "clock " << m_first << ' ' << m_clock << ' ' << m_sessionStart << '\n';
    // dead or undone | owner's clock | plugin | id in the plugin | name (only there to be read)
    for (const auto& [key, record] : m_records)
    {
        std::string name = record.Name;
        for (char& c : name)
            if (static_cast<unsigned char>(c) < 0x20 || c == '|')
                c = ' ';
        out << (record.Dead ? "dead|" : "undone|") << record.Stamp << '|' << key.first << '|' << std::hex << key.second << std::dec << '|' << name << '\n';
    }
    out << "end " << m_records.size() << '\n';
    return out.str();
}

bool WorldMemoryState::FromText(const std::string& acText)
{
    std::istringstream in(acText);
    std::string line;
    const auto cNext = [&]
    {
        if (!std::getline(in, line))
            return false;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        return true;
    };

    if (!cNext() || line != "worldmemory 1" || !cNext())
        return false;

    WorldMemoryState loaded;
    {
        std::istringstream clock(line);
        clock.imbue(std::locale::classic());
        std::string word;
        if (!(clock >> word >> loaded.m_first >> loaded.m_clock >> loaded.m_sessionStart) || word != "clock")
            return false;
    }

    while (cNext())
    {
        if (line.rfind("end ", 0) == 0)
        {
            if (line != "end " + std::to_string(loaded.m_records.size()))
                return false;
            m_records = std::move(loaded.m_records);
            m_first = loaded.m_first;
            m_clock = loaded.m_clock;
            m_sessionStart = loaded.m_sessionStart;
            m_low = -1.0;
            m_ownerOnline = m_paused = false;
            return true;
        }

        std::vector<std::string> parts;
        std::istringstream fields(line);
        for (std::string part; parts.size() < 4 && std::getline(fields, part, '|');)
            parts.push_back(part);
        std::string name;
        std::getline(fields, name);
        if (parts.size() != 4 || (parts[0] != "dead" && parts[0] != "undone") || parts[2].empty())
            return false;

        Record record;
        record.Dead = parts[0] == "dead";
        record.Name = name;
        uint32_t id = 0;
        std::istringstream stamp(parts[1]), hex(parts[3]);
        stamp.imbue(std::locale::classic());
        if (!(stamp >> record.Stamp) || !(hex >> std::hex >> id))
            return false;
        loaded.m_records[Key{parts[2], id}] = record;
    }
    return false; // cut off
}
