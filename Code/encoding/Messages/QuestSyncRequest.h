#pragma once

#include "Message.h"
#include <Structs/QuestSnapshot.h>

struct QuestSyncRequest final : ClientMessage
{
    static constexpr ClientOpcode Opcode = kQuestSyncRequest;

    QuestSyncRequest()
        : ClientMessage(Opcode)
    {
    }

    void SerializeRaw(Buffer::Writer& aWriter) const noexcept override { Data.Serialize(aWriter); }
    void DeserializeRaw(Buffer::Reader& aReader) noexcept override { Data.Deserialize(aReader); }

    QuestSnapshot Data{};
};
