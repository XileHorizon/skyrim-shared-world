#pragma once
#include <Structs/GameId.h>
#include <set>

namespace WorldWire
{
constexpr size_t kMaxIds = 16384;
constexpr size_t kMaxText = 128;

inline bool ValidId(const GameId& acId)
{
    return acId.ModId < 65535 && acId.BaseId && acId.BaseId <= 0xffffff;
}

inline void WriteId(Buffer::Writer& aWriter, GameId aId)
{
    aWriter.WriteBits(aId.ModId, 16);
    aWriter.WriteBits(aId.BaseId, 24);
}

inline void WriteText(Buffer::Writer& aWriter, const TiltedPhoques::String& acValue)
{
    aWriter.WriteBits(acValue.size(), 8);
    for (unsigned char c : acValue)
        aWriter.WriteBits(c, 8);
}

struct Decoder
{
    Buffer::Reader& Reader;
    bool Good{true};

    uint32_t Bits(size_t aCount)
    {
        uint64_t value{};
        Good = Good && Reader.ReadBits(value, aCount);
        return static_cast<uint32_t>(value);
    }

    GameId Id()
    {
        const uint32_t mod = Bits(16);
        return GameId(mod, Bits(24));
    }

    bool List(TiltedPhoques::Vector<GameId>& aList, size_t aLimit)
    {
        const uint32_t count = Bits(16);
        if (!Good || count > aLimit)
            return false;
        for (uint32_t i = 0; i < count && Good; ++i)
            aList.push_back(Id());
        return Good;
    }

    bool Text(TiltedPhoques::String& aValue)
    {
        const uint32_t count = Bits(8);
        if (!Good || count > kMaxText)
            return false;
        for (uint32_t i = 0; i < count && Good; ++i)
            aValue.push_back(static_cast<char>(Bits(8)));
        return Good;
    }
};
}
