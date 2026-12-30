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

    // A 3s sampling window at the maximum supported 60x, plus the same
    // six game seconds of scheduling slack allowed by clock validation.
    static constexpr double kSample = 186.0 / 86400.0;
    bool HasLaterDeaths(double aDays) const noexcept;
    bool ConfirmCorpse(const Key& acKey, double aLoad, bool aVerified);
    // The owner's clock. aNewSession: they just joined.
    ClockResult OwnerClock(double aDays, bool aNewSession, double aElapsedSeconds = 3.0, bool aCommit = true, double aLoad = -1);
    static constexpr size_t kMaxRecords = 16384;
    static bool ValidKey(const Key& acKey, bool aLite = false);
    static std::string Canonical(std::string aPlugin);
    // First enrollment binds the clock to the mapped character appearance, not just a name.
    bool Bind(uint64_t aIdentity) noexcept;
    bool Rebind(uint64_t aPrevious, uint64_t aCandidate) noexcept
    {
        if (!HasClock() || m_identity != aPrevious || !aCandidate || aPrevious == aCandidate)
            return false;
        m_identity = aCandidate;
        return true;
    }
    uint64_t Identity() const noexcept { return m_identity; }
    bool CanRestore(const WorldMemoryState& acOther) const noexcept;
    void OwnerLeft();

    // Remembers a death. False if it was known already or memory is off (no owner seen yet, or paused).
    bool RecordDeath(const Key& acKey, const std::string& acName, double aSampleAge = 3.);
    // Undoes everything after aDays; whoever died since is listed as alive again.
    void RollBackTo(double aDays, bool aExactLoad = false);
    // Takes the deaths of another (older) memory, keeping our own clock. Whoever is dead now but not there is alive again.
    void RestoreFrom(const WorldMemoryState& acOther);

    [[nodiscard]] std::vector<Key> Dead() const;
    // Undone deaths: a game that still has them dead should warn, never reset them.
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

    [[nodiscard]] double Stamp(double aSampleAge) const noexcept;

    std::map<Key, Record> m_records;
    double m_first{-1.0};        // the owner's clock when this memory began
    double m_clock{-1.0};        // their latest
    double m_sessionStart{-1.0}; // and at the start of their latest session
    double m_low{-1.0};          // an earlier clock waiting to be confirmed
    uint64_t m_identity{};
    bool m_ownerOnline{};
    bool m_paused{};
};
