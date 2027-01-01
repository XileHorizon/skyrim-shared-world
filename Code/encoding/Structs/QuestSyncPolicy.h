#pragma once

#include <Structs/QuestSnapshot.h>
#include <algorithm>
#include <optional>

namespace QuestSync
{
// Reliable transport orders packets from one sender, not requests crossing a save load on another client.
inline bool AcceptSnapshot(bool aOwner, uint32_t aEpoch, const QuestSnapshot& acData) noexcept
{
    return aOwner && aEpoch && acData.Epoch == aEpoch && acData.Kind == QuestSnapshot::Type::Snapshot && acData.Valid();
}

// Live events are scoped to the connection, party and loaded game, not
// the snapshot epoch. A failed ledger must not close either direction.
inline bool LiveReady(bool aOnline, bool aInParty, bool aLoading, uint32_t aQueued, uint32_t aCurrent) noexcept
{
    return aOnline && aInParty && !aLoading && aQueued == aCurrent;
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
        return !aStopped; // Completion may precede cleanup stages and Stop().
    return aStopped && (!aRunOnce || (!aHasHistory && !aFinished));
}

inline bool Contains(const QuestProgress& acQuest, uint16_t aStage) noexcept
{
    return std::find(acQuest.Done.begin(), acQuest.Done.end(), aStage) != acQuest.Done.end();
}

// A pending fragment is not evidence that it produced a different stage.
inline bool RepairEcho(bool aReplayed, const QuestProgress* apJobOwner, uint16_t aStage) noexcept
{
    return aReplayed || (apJobOwner && Contains(*apJobOwner, aStage));
}

using Stages = TiltedPhoques::Vector<uint16_t>;

enum class Kind
{
    Match,
    Behind,
    Gap,
    Conflict,
    Unplayed
};

struct Difference
{
    Kind Type{};
    Stages Missing{};
    bool NeverStarted{};

    bool Automatic() const noexcept { return Type == Kind::Behind && !NeverStarted && Missing.size() <= 8; }
    bool Listed() const noexcept { return Type == Kind::Behind || Type == Kind::Gap || Type == Kind::Conflict; }
};

// A running quest, no local-only decisions and an entirely forward suffix are
// evidence of the same run, not proof: engine instance IDs are local to a save.
// Preserve the owner's event order even if a later fragment sets a lower stage.
inline Difference Compare(const QuestProgress& acOwner, const QuestProgress& acLocal, bool aHistory) noexcept
{
    Difference diff;
    if (acLocal.Id != acOwner.Id)
        return diff;

    diff.NeverStarted = !aHistory && !acLocal.Running && !acLocal.Completed && !acLocal.Failed &&
                        !acLocal.Current && acLocal.Done.empty();
    const bool ownerActive = acOwner.Running && !acOwner.Completed && !acOwner.Failed;
    // An already completed guest can still follow cleanup on the same run.
    const bool localActive = acLocal.Running && !acLocal.Failed && (!acLocal.Completed || acOwner.Completed);
    if (!ownerActive && !localActive)
    {
        if (diff.NeverStarted)
            diff.Type = Kind::Unplayed;
        return diff;
    }

    // Current can be ahead even without a Done bit. Never offer the
    // owner's other missing stages as a repair across that divergence.
    bool conflict = (!localActive && !diff.NeverStarted) || acOwner.Failed ||
                    (acLocal.Current > acOwner.Current && !Contains(acOwner, acLocal.Current));
    uint16_t highest = acLocal.Current;
    for (uint16_t stage : acLocal.Done)
    {
        highest = std::max(highest, stage);
        if (!Contains(acOwner, stage))
            conflict = true;
    }

    bool gap = false;
    for (uint16_t stage : acOwner.Done)
    {
        if (Contains(acLocal, stage))
            continue;
        diff.Missing.push_back(stage);
        // ScriptSetStage refuses current == stage even without a Done bit.
        // Never bypass that check or mistake it for a successful repair.
        if (stage == acLocal.Current && !diff.NeverStarted)
            conflict = true;
        gap |= stage < highest;
    }

    if (diff.NeverStarted && ownerActive && diff.Missing.empty())
        diff.Type = Kind::Behind; // running at stage zero; list even without a Done bit
    else if (conflict || (diff.Missing.empty() && (acOwner.Running != acLocal.Running ||
                                            acOwner.Completed != acLocal.Completed || acLocal.Current != acOwner.Current)))
        diff.Type = Kind::Conflict;
    else if (!diff.Missing.empty())
        diff.Type = gap ? Kind::Gap : Kind::Behind;
    return diff;
}

// Only an observed, successful new run may inherit a stale Completed bit.
// Once the bit clears, a subsequent completion is real, even on a repeatable quest.
inline bool InheritedCompletion(bool aRunOnce, bool aRunning, bool aCompleted, bool aFailed) noexcept
{
    return !aRunOnce && aRunning && aCompleted && !aFailed;
}

// Never infer completion from a high stage. Only mirror terminal state after
// playing the entire suffix and verifying the actual done sets on both sides.
enum class Terminal
{
    None,
    Complete,
    Stop,
    Conflict
};

inline Terminal FinishRun(const QuestProgress& acOwner, const QuestProgress& acLocal) noexcept
{
    if (acOwner.Id != acLocal.Id || acOwner.Failed || acLocal.Failed || acOwner.Current != acLocal.Current ||
        acOwner.Done.size() != acLocal.Done.size())
        return Terminal::Conflict;
    for (uint16_t stage : acOwner.Done)
        if (!Contains(acLocal, stage))
            return Terminal::Conflict;
    if ((!acOwner.Completed && acLocal.Completed) || (acOwner.Running && !acLocal.Running))
        return Terminal::Conflict;
    if (acOwner.Completed && !acLocal.Completed)
        return acLocal.Running ? Terminal::Complete : Terminal::Conflict;
    if (!acOwner.Running && acLocal.Running)
        return Terminal::Stop;
    return Terminal::None;
}

enum class MissedStart { Ignore, Stock, Queue, TooLong, StartNow };

inline MissedStart OnFirstLiveStage(const QuestProgress* apOwner, const QuestProgress& acLocal, bool aHistory, bool aVerified)
{
    if (aHistory || acLocal.Running || acLocal.Completed || acLocal.Failed || acLocal.Current || !acLocal.Done.empty())
        return MissedStart::Ignore;
    if (!aVerified)
        return MissedStart::Stock;
    // Snapshots are up to 30 seconds old. A live stage of a quest the last one doesn't
    // show as played means it started since then.
    if (!apOwner || (apOwner->Id == acLocal.Id && !apOwner->Running && !apOwner->Completed && !apOwner->Failed && apOwner->Done.empty()))
        return MissedStart::StartNow;
    if (apOwner->Id != acLocal.Id || !apOwner->Running || apOwner->Completed || apOwner->Failed)
        return MissedStart::Ignore;
    return apOwner->Done.size() <= 8 ? MissedStart::Queue : MissedStart::TooLong;
}

inline bool FinishedElsewhere(const QuestProgress& acOwner, const Difference& acDiff) noexcept
{
    return acDiff.Type == Kind::Unplayed && (acOwner.Completed || acOwner.Failed);
}

struct Repair
{
    QuestProgress Owner{};
    Stages Remaining{};
    bool Manual{};
    bool Start{};
    bool Single{};
    double Pause{};
    double SceneSeconds{};
    std::optional<uint16_t> Last{};
    QuestProgress Before{};
    bool ConfirmedGap{};
    bool Starting{}; // asked the game to start the quest, not running yet
    size_t Applied{};
    bool Limited{};

    // Only accept an ordered extension of the same run. Keep a manual
    // selection fixed even when the referenced owner snapshot moves on.
    bool Refresh(const QuestProgress& acOwner) noexcept
    {
        if (Owner == acOwner)
            return true;
        if (Owner.Id != acOwner.Id || acOwner.Failed || (!Owner.Running && acOwner.Running) ||
            (Owner.Completed && !acOwner.Completed) || Owner.Done.size() > acOwner.Done.size() ||
            !std::equal(Owner.Done.begin(), Owner.Done.end(), acOwner.Done.begin()))
            return false;
        const auto first = acOwner.Done.begin() + Owner.Done.size();
        if (acOwner.Current != Owner.Current && std::find(first, acOwner.Done.end(), acOwner.Current) == acOwner.Done.end())
            return false;
        if (!Manual && !Limited)
        {
            for (auto it = first; it != acOwner.Done.end(); ++it)
            {
                if (Applied + Remaining.size() >= 8)
                {
                    Limited = true;
                    break;
                }
                Remaining.push_back(*it);
            }
        }
        Owner = acOwner;
        return true;
    }

    // A fragment can call SetStage itself. Never replay that work or grow a
    // manual selection. Missing previous progress still signals a different run.
    bool Reconcile(const QuestProgress& acNow, Stages& aExtra) noexcept
    {
        aExtra.clear();
        if (!Last)
            return Before == acNow;
        if (acNow.Id != Owner.Id || !Contains(acNow, *Last))
            return false;
        for (uint16_t stage : Before.Done)
            if (!Contains(acNow, stage))
                return false;
        bool compatible = true;
        for (uint16_t stage : acNow.Done)
        {
            if (stage == *Last || Contains(Before, stage))
                continue;
            aExtra.push_back(stage);
            if (!Contains(Owner, stage))
                compatible = false;
        }
        if (!compatible)
            return false;
        std::erase_if(Remaining, [&](uint16_t stage) { return Contains(acNow, stage); });
        Before = acNow;
        return true;
    }

    bool Ready(double aSeconds, bool aWaiting) noexcept
    {
        Pause = std::max(0., Pause - aSeconds);
        return !aWaiting && Pause == 0.;
    }

    void Advance() noexcept
    {
        ++Applied;
        Last = Remaining.front();
        Remaining.erase(Remaining.begin());
        Pause = .5;
        SceneSeconds = 0.;
    }

    // Recheck the original selection against live progress. Never extend a
    // confirmed selection to include new stages, or replay a stage that vanished.
    bool ValidFor(const QuestProgress& acOwner, const Difference& acDiff) const noexcept
    {
        if (Owner != acOwner || acDiff.Type == Kind::Conflict || acDiff.NeverStarted != Start)
            return false;
        // Starting a never-played quest may itself set stages. Only a
        // confirmed gap or our own ordered suffix may go below them.
        if (acDiff.Type == Kind::Gap && !Last && !ConfirmedGap)
            return false;
        for (uint16_t stage : acDiff.Missing)
            if (!Manual && !Limited && std::find(Remaining.begin(), Remaining.end(), stage) == Remaining.end())
                return false;
        return true;
    }
};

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

    // A guest can receive live updates before the first owner snapshot,
    // during a pause, or while a different quest is being repaired. The
    // tail must not itself block the repair whose fragments it waits for.
    bool StartOnLive{}; // only armed by a real live stage on an untouched guest quest
    bool AfterRepair{};
    double DeferredSeconds{};
    bool AwaitSnapshot{};
    bool OwnerLoading{};

    void ResetView(bool aLoad) noexcept
    {
        if (!AfterRepair)
        {
            if (!aLoad || (Stages.empty() && !StopAfter))
                return;
            // A plain scene/fragment tail belongs to the old save too.
            AfterRepair = true;
            DeferredSeconds = 0.;
        }
        AwaitSnapshot = true;
        OwnerLoading |= aLoad; // later resets must not downgrade a known save boundary
    }

    // A deferred tail is evidence from a previous view. Only the new
    // complete snapshot can vouch for it, including an explicit stop.
    size_t Revalidate(const QuestProgress* apOwner) noexcept
    {
        if (!AwaitSnapshot)
            return 0;
        AwaitSnapshot = OwnerLoading = false;
        const size_t before = Stages.size() + StopAfter;
        std::erase_if(Stages, [&](uint16_t stage) { return !apOwner || !Contains(*apOwner, stage); });
        StopAfter = StopAfter && apOwner && !apOwner->Running;
        return before - Stages.size() - StopAfter;
    }

    // A repeat start orders the previous stop before AllowLive sees the
    // engine's running flag. No stage or fragment belongs to both runs.
    bool TakeStopForRestart(bool aStart, bool aRunOnce) noexcept
    {
        if (OwnerLoading || !aStart || aRunOnce || !StopAfter)
            return false;
        *this = {};
        return true;
    }

    bool BlocksRepair() const noexcept { return !PendingItems.empty() || (!AfterRepair && (!Stages.empty() || StopAfter)); }

    static bool ShouldDefer(bool aVerifiedView, bool aReceived, bool aRepairing, const Difference& acDiff) noexcept
    {
        return aVerifiedView && (!aReceived || aRepairing || acDiff.Automatic());
    }

    static constexpr double kDeferralLimit = 60.;

    bool Defer() noexcept
    {
        // Adding another stage or stop must never restart this queue's deadline.
        AfterRepair = DeferredSeconds < kDeferralLimit;
        return AfterRepair;
    }

    bool ExpireDeferral(double aSeconds) noexcept
    {
        if (!AfterRepair)
            return false;
        DeferredSeconds += aSeconds;
        if (DeferredSeconds < kDeferralLimit)
            return false;
        AfterRepair = false;
        if (OwnerLoading)
            Revalidate(nullptr);
        AwaitSnapshot = OwnerLoading = false;
        return true;
    }

    bool SkipStaleHead(uint16_t aCurrent) noexcept
    {
        if (!Detached || Stages.empty() || Stages.front() > aCurrent)
            return false;
        // A later stage and the stop behind it are still real live events.
        Stages.erase(Stages.begin());
        SceneSeconds = 0.;
        return true;
    }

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

// Local-only progress may still be in transit or held by the owner's scene
// for 120 seconds. Count consecutive snapshots, not repeated frame checks.
struct ConflictWindow
{
    QuestProgress Owner{};
    QuestProgress Local{};
    uint64_t LastSnapshot{};
    uint64_t Count{};
    double Since{};

    bool Persistent(const QuestProgress& acOwner, const QuestProgress& acLocal, uint64_t aSnapshot, double aNow) noexcept
    {
        if (!Count || Owner != acOwner || Local != acLocal || aSnapshot > LastSnapshot + 1)
        {
            Owner = acOwner;
            Local = acLocal;
            Since = aNow;
            Count = 1;
        }
        else if (aSnapshot != LastSnapshot)
            ++Count;
        LastSnapshot = aSnapshot;
        return Count >= 3 && aNow - Since >= 180.;
    }
};

// Resetting a network view does NOT forget outstanding game work. Only loading
// another save cancels pending fragments, since the old game no longer exists.
struct View
{
    uint32_t Epoch{};
    bool Publisher{};

    static bool AcceptGate(uint32_t aActive, uint32_t aHello, uint32_t aReply) noexcept
    {
        return aActive && aActive == aHello && aHello == aReply;
    }
    bool Received{};
    size_t Cursor{};
    uint64_t SnapshotNumber{};
    double ActiveSeconds{};
    TiltedPhoques::Map<uint32_t, ConflictWindow> Conflicts{};

    // A summary is informational only. Never turn guest history into
    // relay events or prevent a different quest from catching up.
    TiltedPhoques::Set<uint32_t> RollbackAhead{};

    static bool Ahead(const QuestProgress* apOwner, const QuestProgress& acLocal) noexcept
    {
        if (!apOwner) // the owner may have rolled back to before the quest started
            return acLocal.Running || acLocal.Completed || acLocal.Failed || !acLocal.Done.empty();
        if (apOwner->Id != acLocal.Id)
            return false;
        return (acLocal.Completed && !apOwner->Completed) || (acLocal.Failed && !apOwner->Failed) ||
               (acLocal.Current > apOwner->Current && !Contains(*apOwner, acLocal.Current)) ||
               std::any_of(acLocal.Done.begin(), acLocal.Done.end(), [&](uint16_t stage) { return !Contains(*apOwner, stage); });
    }

    bool Settling(uint32_t aId, Kind aKind, const QuestProgress& acOwner, const QuestProgress& acLocal) noexcept
    {
        if (RollbackAhead.contains(aId))
        {
            if (aKind == Kind::Conflict && Ahead(&acOwner, acLocal))
                return true; // already covered by the rollback summary
            RollbackAhead.erase(aId);
        }
        if (aKind != Kind::Conflict)
        {
            Conflicts.erase(aId);
            return false;
        }
        return !Conflicts[aId].Persistent(acOwner, acLocal, SnapshotNumber, ActiveSeconds);
    }

    // Notifications belong to a loaded save, not a network epoch. Another
    // guest joining or loading a save must not show every warning again.
    TiltedPhoques::Set<uint32_t> Warned{};
    TiltedPhoques::Set<uint32_t> Notified{};

    void NewSave() noexcept
    {
        Reset();
        RollbackAhead.clear();
        Warned.clear();
        Notified.clear();
    }

    const QuestProgress* Find(GameId aId) const noexcept
    {
        for (const auto& quest : Targets)
            if (quest.Id == aId)
                return &quest;
        return nullptr;
    }

    TiltedPhoques::Vector<QuestProgress> Targets{};

    void Reset(uint32_t aEpoch = 0, bool aPublisher = false) noexcept
    {
        Epoch = aEpoch;
        Publisher = aPublisher;
        Received = false;
        Conflicts.clear();
        ActiveSeconds = 0.;
        SnapshotNumber = 0;
        Cursor = 0;
        Targets.clear();
    }

    void Receive(const QuestSnapshot& acData) noexcept
    {
        if (!Publisher && AcceptSnapshot(true, Epoch, acData))
        {
            Received = true;
            ++SnapshotNumber;
            Cursor = 0;
            Targets = acData.Quests;
        }
    }
};
} // namespace QuestSync
