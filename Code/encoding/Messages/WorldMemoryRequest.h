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
        Loading, // revoke the previous save before the next settled Hello
        LoadedDead, // verified owner confirms a corpse present at load
        Count
    };

    WorldMemoryRequest()
        : ClientMessage(Opcode)
    {
    }

    virtual ~WorldMemoryRequest() = default;

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const WorldMemoryRequest& acRhs) const noexcept { return GetOpcode() == acRhs.GetOpcode() && Nonce == acRhs.Nonce && Identity == acRhs.Identity && Entity == acRhs.Entity && Epoch == acRhs.Epoch && Kind == acRhs.Kind && Clock == acRhs.Clock && Load == acRhs.Load && Id == acRhs.Id && Name == acRhs.Name; }

    bool Valid() const noexcept;
    uint32_t Nonce{};
    uint64_t Identity{};
    uint32_t Entity{};
    uint32_t Epoch{};
    Type Kind{Type::Count};
    float Clock{}; // days passed in this playthrough
    float Load{-1}; // first main-thread save frame; Hello only
    GameId Id{};   // the character's reference
    String Name{};
};
