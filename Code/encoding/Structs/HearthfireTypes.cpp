#include <Structs/HearthfireTypes.h>
#include <TiltedCore/Serialization.hpp>
#include "../../client/Services/HearthfireData.h" // generated constants only

#include <algorithm>
#include <span>

using TiltedPhoques::Serialization;

namespace
{
constexpr std::span<const uint32_t> kRefs[] = {
    HearthfireData::kLakeviewRefs, HearthfireData::kWindstadRefs, HearthfireData::kHeljarchenRefs};

// Read canonical unsigned LEB128 with explicit failure, unlike ReadVarInt's zero on EOF.
bool ReadNumber(TiltedPhoques::Buffer::Reader& aReader, uint32_t& aResult) noexcept
{
    aResult = 0;
    for (unsigned shift = 0; shift <= 28; shift += 7)
    {
        uint64_t byte{};
        if (!aReader.ReadBits(byte, 8) || (shift == 28 && byte > 15))
            return false;
        aResult |= static_cast<uint32_t>(byte & 127) << shift;
        if (byte < 128)
            return !shift || byte;
    }
    return false;
}
} // namespace

bool HearthfirePayload::ValidName(std::string_view aName) noexcept
{
    return aName.size() <= kMaxName && aName.find_first_not_of(' ') != std::string_view::npos &&
           std::none_of(aName.begin(), aName.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool HearthfirePayload::ValidState() const noexcept
{
    if (Kind != HearthfireKind::State || House >= kHouses || !ValidName(Owner) || Built.size() > kMaxBuilt)
        return false;
    const auto cRefs = kRefs[House];
    return std::is_sorted(Built.begin(), Built.end()) && std::includes(cRefs.begin(), cRefs.end(), Built.begin(), Built.end());
}

bool HearthfirePayload::Valid() const noexcept
{
    if (!Nonce || House >= kHouses)
        return false;
    switch (Kind)
    {
    case HearthfireKind::State: return ValidState();
    case HearthfireKind::Hello: return !House && ValidName(Owner) && Built.empty();
    case HearthfireKind::Paused: return !House && Owner.empty() && Built.empty();
    case HearthfireKind::Clear: return Owner.empty() && Built.empty();
    default: return false;
    }
}

void HearthfirePayload::WriteRecord(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    aWriter.WriteBits(static_cast<uint8_t>(Kind), 8);
    aWriter.WriteBits(House, 8);
    Serialization::WriteString(aWriter, Owner);
    Serialization::WriteVarInt(aWriter, Built.size());
    uint32_t previous = 0;
    for (uint32_t id : Built)
    {
        Serialization::WriteVarInt(aWriter, id - previous);
        previous = id;
    }
}

bool HearthfirePayload::ReadRecord(TiltedPhoques::Buffer::Reader& aReader, HearthfirePayload& aResult) noexcept
{
    uint64_t kind{}, house{};
    uint32_t length{}, count{};
    if (!aReader.ReadBits(kind, 8) || !aReader.ReadBits(house, 8) || house >= kHouses || !ReadNumber(aReader, length) || length > kMaxName)
        return false;

    HearthfirePayload result;
    result.Kind = static_cast<HearthfireKind>(kind);
    result.House = static_cast<uint8_t>(house);
    result.Owner.resize(length);
    if (length && !aReader.ReadBytes(reinterpret_cast<uint8_t*>(result.Owner.data()), length))
        return false;
    if (!ReadNumber(aReader, count) || count > kMaxBuilt)
        return false;
    uint32_t previous = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t delta{};
        if (!ReadNumber(aReader, delta) || !delta || delta > 0xFFFFFFu - previous)
            return false;
        previous += delta;
        result.Built.push_back(previous);
    }
    aResult = std::move(result);
    return true;
}

void HearthfirePayload::Serialize(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    if (!Valid())
    {
        aWriter.WriteBits(0, 32);
        return;
    }
    aWriter.WriteBits(Nonce, 32);
    WriteRecord(aWriter);
}

void HearthfirePayload::Deserialize(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    *this = {};
    uint64_t nonce{};
    HearthfirePayload result;
    if (!aReader.ReadBits(nonce, 32) || !ReadRecord(aReader, result) || aReader.GetBytePosition() != aReader.GetBuffer()->GetSize())
        return;
    result.Nonce = static_cast<uint32_t>(nonce);
    if (result.Valid())
        *this = std::move(result);
}
