#pragma once

#include "Message.h"
#include <Structs/GameId.h>

using TiltedPhoques::String;
using TiltedPhoques::Vector;

// To clients: everyone the shared world remembers as dead, and whose death was undone. Always the complete lists.
struct NotifyWorldMemory final : ServerMessage
{
    static constexpr ServerOpcode Opcode = kNotifyWorldMemory;

    NotifyWorldMemory()
        : ServerMessage(Opcode)
    {
    }

    virtual ~NotifyWorldMemory() = default;

    void SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept override;
    void DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept override;

    bool operator==(const NotifyWorldMemory& acRhs) const noexcept { return GetOpcode() == acRhs.GetOpcode() && Mode == acRhs.Mode && Nonce == acRhs.Nonce && OwnerRolledBack == acRhs.OwnerRolledBack && CheckCorpses == acRhs.CheckCorpses && Ack == acRhs.Ack && Dead == acRhs.Dead && Undone == acRhs.Undone && Note == acRhs.Note; }

    enum class State : uint8_t { Invalid, Pending, Active, Receipt };
    bool Valid() const noexcept;
    State Mode{};
    uint32_t Nonce{};
    bool OwnerRolledBack{}; // one-shot guest summary, never a permission gate
    uint16_t CheckCorpses{}; // prefix of Undone limited to this owner load
    GameId Ack{};
    Vector<GameId> Dead{};
    Vector<GameId> Undone{};
    String Note{}; // shown to the player if there is one
};
