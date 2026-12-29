#include <Messages/HearthfireRequest.h>

void HearthfireRequest::SerializeRaw(TiltedPhoques::Buffer::Writer& aWriter) const noexcept
{
    if (Valid())
        Payload.Serialize(aWriter);
    else
        aWriter.WriteBits(0, 32);
}

void HearthfireRequest::DeserializeRaw(TiltedPhoques::Buffer::Reader& aReader) noexcept
{
    ClientMessage::DeserializeRaw(aReader);

    Payload.Deserialize(aReader);
    if (!Valid())
        Payload = {};
}
