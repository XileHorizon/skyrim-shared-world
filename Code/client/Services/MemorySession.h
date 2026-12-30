#pragma once

#include <cstdint>
#include <chrono>
#include <map>
#include <set>

// One save, one Hello. A receipt never opens the gate.
struct MemorySession
{
    // ACBS record flags, not runtime Actor flags.
    static bool ManagedBase(uint32_t aFlags) noexcept
    {
        constexpr uint32_t kRespawns = 1u << 3;
        constexpr uint32_t kUnique = 1u << 5;
        return (aFlags & kUnique) && !(aFlags & kRespawns);
    }

    static bool EligibleBase(uint32_t aFlags, bool aEssential, bool aTemplate, bool aTemporary) noexcept
    {
        constexpr uint32_t kProtected = 1u << 11;
        return ManagedBase(aFlags) && !(aFlags & kProtected) && !aEssential && !aTemplate && !aTemporary;
    }

    struct Observation
    {
        bool Alive{};
        bool Pending{};
        bool Warned{};
        bool AwaitingResult{};
        uint8_t Attempts{};
        uint8_t Reports{};
        bool DiedDuringPause{};

        using Clock = std::chrono::steady_clock;
        Clock::time_point BlockedSince{}, LastBlock{};

        bool PersistentBlock(Clock::time_point aNow) noexcept
        {
            if (Attempts >= 2)
                return true; // the second attempt was still unsuccessful on a later scan
            // Ignore isolated busy frames, load screens and gaps away from this actor.
            if (LastBlock == Clock::time_point{} || aNow - LastBlock > std::chrono::seconds(2))
                BlockedSince = aNow;
            LastBlock = aNow;
            return aNow - BlockedSince >= std::chrono::seconds(15);
        }

        void Observe(bool aDead, bool aEvent, bool aRemembered, bool aPaused = false) noexcept
        {
            if (!aDead)
            {
                Alive = true;
                Pending = DiedDuringPause = false;
                return;
            }
            if (!Attempts && (Alive || aEvent))
            {
                if (!aRemembered)
                    Pending = true;
                else if (aPaused)
                    DiedDuringPause = true;
            }
            Alive = false;
            AwaitingResult = false;
        }

        bool TryRepair(bool aAuthoritative, bool aSafe) noexcept
        {
            if (!aAuthoritative || !aSafe || Attempts >= 2)
                return false;
            LastBlock = {};
            ++Attempts;
            AwaitingResult = true;
            return true;
        }
    };

    // A transport reconnect is not evidence that a guest changed saves.
    bool HoldQuests{};
    bool HoldAfterRollback(bool aHold) noexcept
    {
        if (!aHold || HoldQuests)
            return false;
        HoldQuests = true;
        return true; // exactly one guest notice for the loaded save
    }

    uint32_t QuestNonce(bool aLoading = false) const noexcept
    {
        return !aLoading && Hello && Active && !HoldQuests ? Nonce : 0;
    }

    void Reset(bool aNewSave = false)
    {
        if (aNewSave)
            HoldQuests = false;
        if (!++Nonce)
            ++Nonce;
        Hello = Active = false;
        Dead.clear();
        Undone.clear();
        Actors.clear();
    }

    bool Accepts(uint32_t aNonce, bool aLoading) const noexcept
    {
        return Hello && !aLoading && aNonce == Nonce;
    }

    void Snapshot(bool aActive, std::set<uint32_t> aDead, std::set<uint32_t> aUndone)
    {
        Active = aActive;
        if (!Active)
            return; // retain history to distinguish a repair from a new death
        for (uint32_t id : Dead)
            if (!aDead.contains(id))
            {
                // Only an observed new death during the pause may cross the
                // rollback boundary, never an old corpse or an unacked report.
                const bool held = Actors[id].DiedDuringPause;
                Actors.erase(id);
                if (held)
                    Actors[id].Pending = true;
            }
        for (auto& [id, obs] : Actors)
            obs.DiedDuringPause = false;
        Dead.swap(aDead);
        Undone.swap(aUndone);
    }

    // The live grant and the memory must agree. A remote actor additionally
    // needs an authoritative death in this exact ownership epoch.
    bool RepairAllowed(uint32_t aId, uint32_t aLocal, uint32_t aRemote, uint32_t aDeadEpoch, bool aIsRemote) const
    {
        if (!Active || !Dead.contains(aId))
            return false;
        return aIsRemote ? !aLocal && aRemote && aRemote == aDeadEpoch : aLocal && !aRemote;
    }

    bool Report(uint32_t aId, bool aOwner, bool aMapped) const
    {
        const auto it = Actors.find(aId);
        return Active && aOwner && aMapped && it != Actors.end() && it->second.Pending;
    }

    uint32_t Nonce{};
    bool Hello{};
    bool Active{};
    std::set<uint32_t> Dead, Undone;
    std::map<uint32_t, Observation> Actors;
};
