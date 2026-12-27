#pragma once

#include "Message.h"
#include <Structs/GameId.h>

using TiltedPhoques::String;

// Sent by a client: its game clock, and unique characters that died in its game (see the server's WorldMemoryService).
struct WorldMemoryRequest final : ClientMessage
{
    static constexpr ClientOpcode Opcode = kWorldMemoryRequest;

    enum class Type : uint8_t
    {
        Hello, // joined, or loaded a save: Clock. Answered with everything the world remembers
        Clock, // Clock, every few seconds
        Death, // Id and Name
        Count
    };

    WorldMemoryRequest()
        : ClientMessage(Opcode)
    {
    }

    virtual ~WorldMemoryRequest() = default;

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const WorldMemoryRequest& acRhs) const noexcept { return GetOpcode() == acRhs.GetOpcode() && Kind == acRhs.Kind && Clock == acRhs.Clock && Id == acRhs.Id && Name == acRhs.Name; }

    Type Kind{Type::Hello};
    float Clock{}; // days passed in this playthrough
    GameId Id{};   // the character's reference
    String Name{};
};
