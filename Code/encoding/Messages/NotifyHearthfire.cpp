#include <Messages/NotifyHearthfire.h>

void NotifyHearthfire::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    if (Valid())
        Payload.Serialize(aWriter);
    else
        aWriter.WriteBits(0, 32);
}

void NotifyHearthfire::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ServerMessage::DeserializeRaw(aReader);

    Payload.Deserialize(aReader);
    if (!Valid())
        Payload = {};
}
