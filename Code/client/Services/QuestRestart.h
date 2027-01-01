#pragma once

#include <Messages/NotifyQuestUpdate.h>
#include <Structs/QuestSnapshot.h>

namespace QuestSync
{
// SetStopped clears Enabled, not StageWait. Hold the new run in transport
// order until the engine confirms the old stop; never clear StageWait here.
struct PendingRestart
{
    enum class Action { Wait, Deliver, Discard };
    TiltedPhoques::Vector<NotifyQuestUpdate> Updates{};
    double Seconds{};

    bool Push(const NotifyQuestUpdate& acUpdate) noexcept
    {
        if (Updates.size() >= QuestSnapshot::kMaxStages ||
            (Updates.empty() ? acUpdate.Status != NotifyQuestUpdate::Started : acUpdate.Id != Updates.front().Id))
            return false;
        Updates.push_back(acUpdate);
        return true;
    }

    Action Advance(bool aStopped, double aDelta) noexcept
    {
        if (aStopped)
            return Action::Deliver;
        Seconds += aDelta;
        return Seconds >= 60. ? Action::Discard : Action::Wait;
    }
};

// EnsureQuestStarted only asks: a quest that isn't running yet starts a few
// frames later. Updates that arrive meanwhile keep their order instead of being
// refused because the quest still looks stopped.
struct PendingStart
{
    using Action = PendingRestart::Action;
    TiltedPhoques::Vector<NotifyQuestUpdate> Updates{};
    double Seconds{};

    bool Push(const NotifyQuestUpdate& acUpdate) noexcept
    {
        if (Updates.size() >= QuestSnapshot::kMaxStages || (!Updates.empty() && acUpdate.Id != Updates.front().Id))
            return false;
        Updates.push_back(acUpdate);
        return true;
    }

    Action Advance(bool aRunning, double aDelta) noexcept
    {
        if (aRunning)
            return Action::Deliver;
        Seconds += aDelta;
        return Seconds >= 5. ? Action::Discard : Action::Wait;
    }

    // The run is already open: all a Start still carries is the stage it was at.
    static bool Replay(NotifyQuestUpdate& aUpdate) noexcept
    {
        if (aUpdate.Status != NotifyQuestUpdate::Started)
            return true;
        aUpdate.Status = NotifyQuestUpdate::StageUpdate;
        return aUpdate.Stage != 0;
    }
};
}
