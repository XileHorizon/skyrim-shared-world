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

    void SerializeRaw(Buffer::Writer& aWriter) const noexcept override { aWriter.WriteBits(Nonce, 32); Data.Serialize(aWriter); }
    void DeserializeRaw(Buffer::Reader& aReader) noexcept override {
        uint64_t nonce{};
        Data = {};
        Nonce = 0;
        if (aReader.ReadBits(nonce, 32))
        {
            Data.Deserialize(aReader);
            if (Data.Valid())
                Nonce = static_cast<uint32_t>(nonce);
        }
    }

    uint32_t Nonce{};

    QuestSnapshot Data{};
};
