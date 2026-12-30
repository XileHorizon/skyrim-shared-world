#include <Messages/WorldMemoryRequest.h>
#include <Messages/WorldWire.h>
#include <bit>
#include <cmath>

bool WorldMemoryRequest::Valid() const noexcept
{
    if (!Nonce || Name.size() > WorldWire::kMaxText || Name.find('\0') != String::npos)
        return false;
    if (Load != -1 && (Kind != Type::Hello || !std::isfinite(Load) || Load < 0 || Load > Clock))
        return false;
    if (Kind == Type::Loading)
        return !Identity && !Clock && !Epoch && !Entity && Id == GameId{} && Name.empty();
    if (Kind == Type::Death || Kind == Type::LoadedDead)
        return WorldWire::ValidId(Id) && Epoch && !Identity && Clock == 0;
    return (Kind == Type::Hello || Kind == Type::Clock) && std::isfinite(Clock) && Clock >= 0 && Clock <= 100000 &&
           !Epoch && !Entity && Id == GameId{} && Name.empty();
}

void WorldMemoryRequest::SerializeRaw(Buffer::Writer& aWriter) const noexcept
{
    if (!Valid())
    {
        aWriter.WriteBits(static_cast<uint8_t>(Type::Count), 8);
        return;
    }
    aWriter.WriteBits(static_cast<uint8_t>(Kind), 8);
    aWriter.WriteBits(Nonce, 32);
    if (Kind == Type::Death || Kind == Type::LoadedDead)
    {
        WorldWire::WriteId(aWriter, Id);
        aWriter.WriteBits(Entity, 32);
        aWriter.WriteBits(Epoch, 32);
        WorldWire::WriteText(aWriter, Name);
    }
    else
    {
        aWriter.WriteBits(std::bit_cast<uint32_t>(Clock), 32);
        aWriter.WriteBits(static_cast<uint32_t>(Identity), 32);
        aWriter.WriteBits(Identity >> 32, 32);
        if (Kind == Type::Hello)
            aWriter.WriteBits(std::bit_cast<uint32_t>(Load), 32);
    }
}

void WorldMemoryRequest::DeserializeRaw(Buffer::Reader& aReader) noexcept
{
    WorldWire::Decoder in{aReader};
    WorldMemoryRequest parsed;
    parsed.Kind = static_cast<Type>(in.Bits(8));
    parsed.Nonce = in.Bits(32);
    if (parsed.Kind == Type::Death || parsed.Kind == Type::LoadedDead)
    {
        parsed.Id = in.Id();
        parsed.Entity = in.Bits(32);
        parsed.Epoch = in.Bits(32);
        in.Good = in.Text(parsed.Name);
    }
    else
    {
        parsed.Clock = std::bit_cast<float>(in.Bits(32));
        parsed.Identity = in.Bits(32);
        parsed.Identity |= static_cast<uint64_t>(in.Bits(32)) << 32;
        if (parsed.Kind == Type::Hello)
            parsed.Load = std::bit_cast<float>(in.Bits(32));
    }
    *this = in.Good && aReader.GetBytePosition() == aReader.GetBuffer()->GetSize() && parsed.Valid() ? parsed : WorldMemoryRequest{};
}
