#include "WorldMemoryState.h"

#include <cmath>
#include <algorithm>
#include <charconv>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

WorldMemoryState::ClockResult WorldMemoryState::OwnerClock(const double aDays, const bool aNewSession, const double aElapsedSeconds, const bool aCommit, const double aLoad)
{
    if (!std::isfinite(aDays) || aDays < 0.0)
        return m_paused ? ClockResult::kRefused : ClockResult::kNormal;

    m_ownerOnline = true;

    const bool loading = aLoad >= 0;
    if ((loading && (!std::isfinite(aLoad) || aLoad > aDays)) || (HasClock() && loading && aLoad < m_first - kMargin))
    {
        m_paused = true;
        m_low = -1;
        return ClockResult::kRefused;
    }
    if (!HasClock())
    {
        m_first = m_sessionStart = loading ? aLoad : aDays;
        m_clock = aDays;
        return ClockResult::kNormal;
    }

    if (aDays < m_first - kMargin)
    {
        m_low = -1.0;
        m_paused = true;
        return ClockResult::kRefused;
    }
    const bool older = loading ? aLoad < m_clock || HasLaterDeaths(aLoad) : aDays < m_clock - kMargin;
    // In the server's preview phase, even a jump back to the present must
    // settle before we release the pending list. No commit is needed on recovery.
    if (older || (!aCommit && m_paused))
    {
        // The game's clock can read oddly for a moment while a save loads: believe it when it says so twice.
        m_paused = true;
        // Permit faster-than-default timescales, never a wait, loading jump or stale sample.
        if (aNewSession || m_low < 0.0 || aElapsedSeconds < 1 || aElapsedSeconds > 12 ||
            aDays < m_low || aDays - m_low > (60 * aElapsedSeconds + 6) / 86400)
        {
            m_low = aDays;
            return ClockResult::kUnconfirmed;
        }
    }
    if (older)
    {
        // The server verifies a durable backup between preview and commit.
        if (!aCommit)
            return ClockResult::kRolledBack;
        m_paused = false;
        RollBackTo(loading ? aLoad : std::max(m_first, m_low), loading);
        m_clock = std::max(m_first, aDays);
        m_sessionStart = std::max(m_first, loading ? aLoad : m_low);
        m_low = -1.0;
        return ClockResult::kRolledBack;
    }

    m_low = -1.0;
    if (aNewSession || m_paused)
        m_sessionStart = std::max(m_first, loading ? aLoad : aDays);
    m_paused = false;
    if (aDays > m_clock)
        m_clock = std::max(m_first, aDays);
    return ClockResult::kNormal;
}

void WorldMemoryState::OwnerLeft()
{
    m_ownerOnline = false;
    m_paused = false;
    m_low = -1.0;
}

double WorldMemoryState::Stamp(double aSampleAge) const noexcept
{
    // While the owner is away their clock stands still, and they usually come back a little before it: the last
    // minutes they didn't save. That must not undo what others did meanwhile, so it counts as done when their last
    // session began. Only an owner save from before that session undoes it.
    if (!m_ownerOnline)
        return m_sessionStart;
    // Doors and stalls can delay the next sample. Bias towards forgetting,
    // never towards killing an NPC that was alive at the save boundary.
    const double window = (60. * std::max(3., aSampleAge) + 6.) / 86400.;
    return std::min(100000. + kSample, m_clock + window);
}

std::string WorldMemoryState::Canonical(std::string aPlugin)
{
    for (char& c : aPlugin)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return aPlugin;
}

bool WorldMemoryState::ValidKey(const Key& acKey, bool aLite)
{
    const auto& [name, id] = acKey;
    return name.size() > 4 && name.size() <= 255 && name == Canonical(name) &&
           (name.ends_with(".esm") || name.ends_with(".esp") || name.ends_with(".esl")) &&
           name.find_first_of("|/\\:") == std::string::npos &&
           std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; }) &&
           id && id <= ((aLite || name.ends_with(".esl")) ? 0xfffu : 0xffffffu) &&
           !(name == "skyrim.esm" && (id == 0x14 || id == 7));
}

bool WorldMemoryState::Bind(uint64_t aIdentity) noexcept
{
    if (!aIdentity || (m_identity && m_identity != aIdentity))
        return false;
    m_identity = aIdentity;
    return true;
}

bool WorldMemoryState::CanRestore(const WorldMemoryState& acOther) const noexcept
{
    if (!HasClock() || !acOther.HasClock() || m_identity != acOther.m_identity || m_first != acOther.m_first)
        return false;
    size_t count = m_records.size();
    for (const auto& [key, record] : acOther.m_records)
        if (!m_records.contains(key) && ++count > kMaxRecords)
            return false;
    return true;
}

bool WorldMemoryState::RecordDeath(const Key& acKey, const std::string& acName, double aSampleAge)
{
    if (!std::isfinite(aSampleAge) || aSampleAge < 0 || !HasClock() || m_paused || !ValidKey(acKey) || acName.size() > 128 || IsDead(acKey) ||
        (!m_records.contains(acKey) && m_records.size() >= kMaxRecords))
        return false;
    m_records[acKey] = Record{true, Stamp(aSampleAge), acName};
    return true;
}

bool WorldMemoryState::HasLaterDeaths(double aDays) const noexcept
{
    return std::any_of(m_records.begin(), m_records.end(), [aDays](const auto& entry) {
        return entry.second.Dead && entry.second.Stamp > aDays;
    });
}

bool WorldMemoryState::ConfirmCorpse(const Key& acKey, double aLoad, bool aVerified)
{
    const auto it = m_records.find(acKey);
    if (!aVerified || !m_ownerOnline || m_paused || aLoad < 0 || std::max(m_first, aLoad) != m_sessionStart ||
        it == m_records.end() || it->second.Dead)
        return false;
    it->second.Dead = true;
    it->second.Stamp = m_sessionStart;
    return true;
}

void WorldMemoryState::RollBackTo(const double aDays, bool aExactLoad)
{
    // With only periodic readings, retain the legacy last-sample tolerance.
    // An explicit load instead cuts at L itself, even within a single sample.
    const double cutoff = aExactLoad ? aDays : aDays + kMargin + kSample;
    for (auto& [key, record] : m_records)
    {
        if (record.Dead && record.Stamp > cutoff)
            record.Dead = false;
        record.Stamp = std::min(record.Stamp, std::max(m_first, aDays));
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
    if (m_identity)
        out << "worldmemory 2 " << m_identity << '\n';
    else
        out << "worldmemory 1\n";
    out << "clock " << m_first << ' ' << m_clock << ' ' << m_sessionStart << '\n';
    // dead or undone | owner's clock | plugin | id in the plugin | name (only there to be read)
    for (const auto& [key, record] : m_records)
    {
        std::string name = record.Name;
        for (char& c : name)
            if (static_cast<unsigned char>(c) < 0x20 || c == '|')
                c = ' ';
        // Explicitly mark a delayed sample; keep legacy dead/undone bounds strict.
        const bool late = record.Dead && record.Stamp > m_clock + kSample;
        out << (late ? "late|" : record.Dead ? "dead|" : "undone|") << record.Stamp << '|' << key.first << '|' << std::hex << key.second << std::dec << '|' << name << '\n';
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

    WorldMemoryState loaded;
    if (!cNext())
        return false;
    if (line != "worldmemory 1")
    {
        if (!line.starts_with("worldmemory 2 "))
            return false;
        const char* end = line.data() + line.size();
        const auto result = std::from_chars(line.data() + 14, end, loaded.m_identity);
        if (result.ec != std::errc{} || result.ptr != end || !loaded.m_identity)
            return false;
    }
    if (!cNext())
        return false;
    {
        std::istringstream clock(line);
        clock.imbue(std::locale::classic());
        std::string word;
        if (!(clock >> word >> loaded.m_first >> loaded.m_clock >> loaded.m_sessionStart) || word != "clock" || !clock.eof() ||
            !std::isfinite(loaded.m_first) || !std::isfinite(loaded.m_clock) || !std::isfinite(loaded.m_sessionStart) ||
            loaded.m_first < 0 || loaded.m_clock > 100000 || loaded.m_sessionStart < loaded.m_first || loaded.m_sessionStart > loaded.m_clock)
            return false;
    }

    while (cNext())
    {
        if (line.rfind("end ", 0) == 0)
        {
            if (line != "end " + std::to_string(loaded.m_records.size()) || in.peek() != EOF)
                return false;
            m_identity = loaded.m_identity;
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
        if (std::count(line.begin(), line.end(), '|') != 4 || name.size() > 128 ||
            std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; }) ||
            parts.size() != 4 || (parts[0] != "dead" && parts[0] != "late" && parts[0] != "undone") || parts[2].empty())
            return false;

        Record record;
        const bool late = parts[0] == "late";
        record.Dead = late || parts[0] == "dead";
        record.Name = name;
        uint32_t id = 0;
        std::istringstream stamp(parts[1]), hex(parts[3]);
        stamp.imbue(std::locale::classic());
        if (!(stamp >> record.Stamp) || !stamp.eof() || !std::isfinite(record.Stamp) ||
            record.Stamp < loaded.m_first || record.Stamp > 100000. + kSample ||
            late != (record.Stamp > loaded.m_clock + kSample) ||
            parts[3].find_first_not_of("0123456789abcdefABCDEF") != std::string::npos ||
            !(hex >> std::hex >> id) || !hex.eof())
            return false;
        Key key{Canonical(parts[2]), id};
        if (!ValidKey(key) || loaded.m_records.size() >= kMaxRecords || !loaded.m_records.emplace(key, record).second)
            return false;
    }
    return false; // cut off
}
