#pragma once

#include <TiltedCore/Buffer.hpp>
#include <TiltedCore/Stl.hpp>
#include <string_view>

using TiltedPhoques::String;
using TiltedPhoques::Vector;

// State retains value 1 for existing HHF1 files. There is no automatic surrender message.
enum class HearthfireKind : uint8_t
{
    Hello,
    State,
    Paused,
    Clear,
    Invalid
};

struct HearthfirePayload
{
    static constexpr uint8_t kHouses = 3;
    static constexpr size_t kMaxBuilt = 1024;
    static constexpr size_t kMaxName = 128;

    bool operator==(const HearthfirePayload&) const noexcept = default;
    static bool ValidName(std::string_view aName) noexcept;
    bool ValidState() const noexcept;
    bool Valid() const noexcept;

    void Serialize(TiltedPhoques::Buffer::Writer& aWriter) const noexcept;
    void Deserialize(TiltedPhoques::Buffer::Reader& aReader) noexcept;

    // Legacy disk records don't include the per-save nonce.
    void WriteRecord(TiltedPhoques::Buffer::Writer& aWriter) const noexcept;
    static bool ReadRecord(TiltedPhoques::Buffer::Reader& aReader, HearthfirePayload& aResult) noexcept;

    HearthfireKind Kind{HearthfireKind::Invalid};
    uint8_t House{};
    String Owner{}; // Hello/State: exact character name, checked against the connection
    Vector<uint32_t> Built{};
    uint32_t Nonce{};
};
