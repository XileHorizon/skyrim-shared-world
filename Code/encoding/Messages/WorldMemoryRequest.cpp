#include <Messages/WorldMemoryRequest.h>
#include <TiltedCore/Serialization.hpp>

void WorldMemoryRequest::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    aWriter.WriteBits(static_cast<uint8_t>(Kind), 8);
    Serialization::WriteFloat(aWriter, Clock);
    Id.Serialize(aWriter);
    Serialization::WriteString(aWriter, Name);
}

void WorldMemoryRequest::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ClientMessage::DeserializeRaw(aReader);

    uint64_t kind = 0;
    aReader.ReadBits(kind, 8);
    Kind = kind < static_cast<uint64_t>(Type::Count) ? static_cast<Type>(kind) : Type::Count;
    Clock = Serialization::ReadFloat(aReader);
    Id.Deserialize(aReader);
    Name = Serialization::ReadString(aReader);
}
