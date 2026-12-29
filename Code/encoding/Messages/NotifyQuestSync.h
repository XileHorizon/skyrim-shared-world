#pragma once

#include "Message.h"
#include <Structs/QuestSnapshot.h>

struct NotifyQuestSync final : ServerMessage
{
    static constexpr ServerOpcode Opcode = kNotifyQuestSync;

    NotifyQuestSync()
        : ServerMessage(Opcode)
    {
    }

    void SerializeRaw(Buffer::Writer& aWriter) const noexcept override { Data.Serialize(aWriter); }
    void DeserializeRaw(Buffer::Reader& aReader) noexcept override { Data.Deserialize(aReader); }

    QuestSnapshot Data{};
};
