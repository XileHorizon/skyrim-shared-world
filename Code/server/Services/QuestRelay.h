#pragma once

#include <Structs/GameId.h>

// Party-local history for live events only. Snapshot epochs and memory
// availability are not run boundaries; a player loading a save is.
struct QuestRelay
{
    TiltedPhoques::Set<GameId> StoppedQuests{};
    TiltedPhoques::Map<GameId, TiltedPhoques::Set<uint16_t>> QuestStages{};

    void Reset() noexcept
    {
        StoppedQuests.clear();
        QuestStages.clear();
    }

    bool Accept(GameId aId, uint16_t aStage, bool aStart, bool aStop) noexcept
    {
        if (aStart || aStop)
        {
            QuestStages.erase(aId);
            if (aStop)
                return StoppedQuests.insert(aId).second;
            StoppedQuests.erase(aId);
            return true;
        }
        return !StoppedQuests.contains(aId) && QuestStages[aId].insert(aStage).second;
    }
};
