#pragma once

#include <Structs/QuestSnapshot.h>

namespace QuestSync
{
// Reliable transport orders packets from one sender, not requests crossing a save load on another client.
inline bool AcceptSnapshot(bool aOwner, uint32_t aEpoch, const QuestSnapshot& acData) noexcept
{
    return aOwner && aEpoch && acData.Epoch == aEpoch && acData.Kind == QuestSnapshot::Type::Snapshot && acData.Valid();
}
}
