#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

/**
 * @brief What the shared world remembers between sessions, and how it follows one player's saves (the world owner).
 *
 * Every death is stamped with the owner's game clock (days passed, which only ever goes forward within a playthrough).
 * When the owner turns up with an earlier clock they loaded an older save, and everything after it is undone.
 * No game or server dependencies, so it can be tested on its own.
 */
struct WorldMemoryState
{
    // Plugin file name in lower case and the form id inside that plugin: the same in every load order.
    using Key = std::pair<std::string, uint32_t>;

    enum class ClockResult
    {
        kNormal,
        kUnconfirmed, // looks like an older save: waiting for a second reading before undoing anything
        kRolledBack,
        kRefused // from before this world's memory began, so probably another playthrough: memory is paused
    };

    // One game minute.
    static constexpr double kMargin = 1.0 / 1440.0;

    // The owner's clock. aNewSession: they just joined.
    ClockResult OwnerClock(double aDays, bool aNewSession);
    void OwnerLeft();

    // Remembers a death. False if it was known already or memory is off (no owner seen yet, or paused).
    bool RecordDeath(const Key& acKey, const std::string& acName);
    // Undoes everything after aDays; whoever died since is listed as alive again.
    void RollBackTo(double aDays);
    // Takes the deaths of another (older) memory, keeping our own clock. Whoever is dead now but not there is alive again.
    void RestoreFrom(const WorldMemoryState& acOther);

    [[nodiscard]] std::vector<Key> Dead() const;
    // Undone deaths: a game that still has them dead should bring them back.
    [[nodiscard]] std::vector<Key> Undone() const;
    [[nodiscard]] bool IsDead(const Key& acKey) const;

    [[nodiscard]] bool HasClock() const noexcept { return m_first >= 0.0; }
    [[nodiscard]] bool IsPaused() const noexcept { return m_paused; }
    [[nodiscard]] double Clock() const noexcept { return m_clock; }

    [[nodiscard]] std::string ToText() const;
    // Leaves the state alone and returns false if the text isn't a complete memory file.
    bool FromText(const std::string& acText);

private:
    struct Record
    {
        bool Dead{};
        double Stamp{};
        std::string Name{};
    };

    [[nodiscard]] double Stamp() const noexcept;

    std::map<Key, Record> m_records;
    double m_first{-1.0};        // the owner's clock when this memory began
    double m_clock{-1.0};        // their latest
    double m_sessionStart{-1.0}; // and at the start of their latest session
    double m_low{-1.0};          // an earlier clock waiting to be confirmed
    bool m_ownerOnline{};
    bool m_paused{};
};
