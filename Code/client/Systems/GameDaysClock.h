#pragma once

#include <cstdint>

// The game stores GameDaysPassed as a float. On long saves a whole frame can be
// smaller than half a float step, so round only the value published to the game.
class GameDaysClock final
{
public:
    void Reset() noexcept { m_lastTick = 0; }

    // Return the same elapsed milliseconds for the calendar display. Zero is
    // the transport's unsynchronized tick, not the start of server uptime.
    [[nodiscard]] uint64_t Advance(uint64_t aTick, float aTimeScale, float& aGameDaysPassed) noexcept
    {
        // Also respect a newly restored global before the load notification arrives.
        if (!m_lastTick || !aTick || aGameDaysPassed != static_cast<float>(m_daysPassed))
        {
            m_daysPassed = aGameDaysPassed;
            m_lastTick = aTick;
            return 0;
        }

        // A network clock correction must not count the same interval twice.
        if (aTick <= m_lastTick)
            return 0;

        const uint64_t delta = aTick - m_lastTick;
        m_lastTick = aTick;
        m_daysPassed += static_cast<double>(delta) * aTimeScale / 86'400'000.0;
        aGameDaysPassed = static_cast<float>(m_daysPassed);
        return delta;
    }

private:
    double m_daysPassed{};
    uint64_t m_lastTick{};
};
