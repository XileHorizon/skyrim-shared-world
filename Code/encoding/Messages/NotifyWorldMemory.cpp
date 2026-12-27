#include <Messages/NotifyWorldMemory.h>
#include <TiltedCore/Serialization.hpp>

namespace
{
// Skyrim has a few thousand unique characters; more is a broken message.
constexpr uint64_t kMaxIds = 16384;

void WriteIds(TiltedPhoques::Buffer::Writer& aWriter, const Vector<GameId>& acIds) noexcept
{
    Serialization::WriteVarInt(aWriter, acIds.size());
    for (const GameId& id : acIds)
        id.Serialize(aWriter);
}

bool ReadIds(TiltedPhoques::Buffer::Reader& aReader, Vector<GameId>& aIds) noexcept
{
    aIds.clear();
    const uint64_t cCount = Serialization::ReadVarInt(aReader);
    if (cCount > kMaxIds)
        return false;
    aIds.resize(static_cast<size_t>(cCount));
    for (GameId& id : aIds)
        id.Deserialize(aReader);
    return true;
}
} // namespace

void NotifyWorldMemory::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    WriteIds(aWriter, Dead);
    WriteIds(aWriter, Undone);
    Serialization::WriteString(aWriter, Note);
}

void NotifyWorldMemory::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ServerMessage::DeserializeRaw(aReader);

    if (ReadIds(aReader, Dead) && ReadIds(aReader, Undone))
        Note = Serialization::ReadString(aReader);
}
