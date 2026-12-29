#pragma once

#include <Structs/QuestSnapshot.h>
#include <algorithm>

namespace QuestSync
{
// Reliable transport orders packets from one sender, not requests crossing a save load on another client.
inline bool AcceptSnapshot(bool aOwner, uint32_t aEpoch, const QuestSnapshot& acData) noexcept
{
    return aOwner && aEpoch && acData.Epoch == aEpoch && acData.Kind == QuestSnapshot::Type::Snapshot && acData.Valid();
}

// An event's direction is authoritative. The engine's flags can still describe
// the previous state in the start/stop callback.
inline bool SendStart(bool aStarted, bool aRunningNow, bool aFinished) noexcept
{
    return aStarted && aRunningNow && !aFinished;
}

inline bool AllowLive(bool aStart, bool aStopped, bool aFinished, bool aHasHistory, bool aRunOnce) noexcept
{
    // A stage is never a restart request. Only a real start can open a new run.
    if (!aStart)
        return !aStopped && !aFinished;
    return aStopped && (!aRunOnce || (!aHasHistory && !aFinished));
}

inline bool Contains(const QuestProgress& acQuest, uint16_t aStage) noexcept
{
    return std::find(acQuest.Done.begin(), acQuest.Done.end(), aStage) != acQuest.Done.end();
}

struct Decision
{
    uint16_t Stage{};
    const char* Reason{}; // manual review, never call SetStage
    bool Apply{};
};

// No inference from gaps in the stage numbers. A snapshot cannot tell us which
// branch a player chose, or what arbitrary Papyrus code in a log entry will do.
inline Decision Next(const QuestProgress& acOwner, const QuestProgress& acLocal, bool aRunOnce) noexcept
{
    if (acLocal.Id != acOwner.Id)
        return {};

    const auto missing = std::find_if(acOwner.Done.begin(), acOwner.Done.end(),
                                      [&](uint16_t aStage) { return !Contains(acLocal, aStage); });
    if (missing == acOwner.Done.end())
    {
        if ((acOwner.Completed && !acLocal.Completed) || (acOwner.Failed && !acLocal.Failed) ||
            (!acOwner.Running && acLocal.Running) || (acOwner.Running && !acLocal.Running && !acLocal.Completed))
            return {acOwner.Current, "different quest status"};
        return {};
    }

    const uint16_t stage = *missing;
    if (!acLocal.Running || !acOwner.Running || acLocal.Completed || acOwner.Completed || acLocal.Failed || acOwner.Failed)
        return {stage, "not active on both saves"};
    if (!aRunOnce)
        return {stage, "possibly different runs"};
    if (acLocal.Current >= stage || acLocal.Current > acOwner.Current || stage > acOwner.Current ||
        !Contains(acLocal, acLocal.Current) || !Contains(acOwner, acOwner.Current))
        return {stage, "late or inconsistent stage"};
    if (std::any_of(acLocal.Done.begin(), acLocal.Done.end(), [&](uint16_t aStage) { return !Contains(acOwner, aStage); }) ||
        std::any_of(missing, acOwner.Done.end(), [&](uint16_t aStage) { return Contains(acLocal, aStage) || aStage < stage; }))
        return {stage, "different path or out of order"};
    return {stage, nullptr, true};
}

// An absent stage must not be confused with one that has no log entries.
inline Decision CheckStage(Decision aPlan, bool aDefined, uint32_t aItems) noexcept
{
    if (aPlan.Apply && (!aDefined || aItems))
        return {aPlan.Stage, aDefined ? "unverified stage fragment" : "stage not defined"};
    return aPlan;
}

// A stop can arrive while the terminal stage is still executing on a script thread.
// Pending work belongs to this game, not to a connection or a party.
struct LiveQueue
{
    TiltedPhoques::Vector<uint16_t> Stages{};
    TiltedPhoques::Vector<uint16_t> PendingItems{};
    bool StopAfter{};
    bool Detached{};
    double FragmentSeconds{};
    double SceneSeconds{};

    // Count active game frames, not wall time spent loading or disconnected.
    // The item list is an upper bound: conditional entries may never report.
    bool ExpireFragments(double aSeconds) noexcept
    {
        if (PendingItems.empty())
            return false;
        FragmentSeconds += aSeconds;
        if (FragmentSeconds < 5.)
            return false;
        PendingItems.clear();
        return true;
    }

    bool WaitForScene(double aSeconds) noexcept
    {
        SceneSeconds += aSeconds;
        return SceneSeconds < 120.;
    }

    void Track(uint16_t aStage, uint32_t aItems) noexcept
    {
        SceneSeconds = FragmentSeconds = 0.;
        PendingItems.insert(PendingItems.end(), aItems, aStage);
    }

    bool Finish(uint16_t aStage) noexcept
    {
        const auto item = std::find(PendingItems.begin(), PendingItems.end(), aStage);
        if (item == PendingItems.end())
            return false;
        PendingItems.erase(item);
        return true;
    }

    bool Idle() const noexcept { return PendingItems.empty() && Stages.empty(); }
};

// Resetting a network view does NOT forget outstanding game work. Only loading
// another save cancels pending fragments, since the old game no longer exists.
struct View
{
    uint32_t Epoch{};
    bool Publisher{};
    TiltedPhoques::Vector<QuestProgress> Targets{};

    void Reset(uint32_t aEpoch = 0, bool aPublisher = false) noexcept
    {
        Epoch = aEpoch;
        Publisher = aPublisher;
        Targets.clear();
    }

    void Receive(const QuestSnapshot& acData) noexcept
    {
        if (!Publisher && AcceptSnapshot(true, Epoch, acData))
            Targets = acData.Quests;
    }
};
} // namespace QuestSync
