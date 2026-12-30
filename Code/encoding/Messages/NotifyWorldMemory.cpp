#include <Messages/NotifyWorldMemory.h>
#include <Messages/WorldWire.h>

bool NotifyWorldMemory::Valid() const noexcept
{
    if (CheckCorpses > Undone.size() || ((OwnerRolledBack || CheckCorpses) && Mode != State::Active) || (OwnerRolledBack && CheckCorpses) || !Nonce || Note.size() > WorldWire::kMaxText || Note.find('\0') != String::npos ||
        Dead.size() + Undone.size() > WorldWire::kMaxIds)
        return false;
    if (Mode != State::Active && (!Dead.empty() || !Undone.empty()))
        return false;
    if (Mode == State::Receipt)
        return WorldWire::ValidId(Ack) && Note.empty();
    if ((Mode != State::Active && Mode != State::Pending) || Ack != GameId{})
        return false;
    std::set<uint64_t> seen;
    for (const auto* list : {&Dead, &Undone})
        for (const GameId& id : *list)
            if (!WorldWire::ValidId(id) || !seen.emplace(id.LogFormat()).second)
                return false;
    return true;
}

void NotifyWorldMemory::SerializeRaw(Buffer::Writer& aWriter) const noexcept
{
    if (!Valid())
    {
        aWriter.WriteBits(0, 8);
        return;
    }
    aWriter.WriteBits(static_cast<uint8_t>(Mode), 8);
    aWriter.WriteBits(Nonce, 32);
    if (Mode == State::Receipt)
        return WorldWire::WriteId(aWriter, Ack);
    for (const auto* list : {&Dead, &Undone})
    {
        aWriter.WriteBits(list->size(), 16);
        for (const GameId& id : *list)
            WorldWire::WriteId(aWriter, id);
    }
    WorldWire::WriteText(aWriter, Note);
    aWriter.WriteBits(OwnerRolledBack, 8);
    aWriter.WriteBits(CheckCorpses, 16);
}

void NotifyWorldMemory::DeserializeRaw(Buffer::Reader& aReader) noexcept
{
    WorldWire::Decoder in{aReader};
    NotifyWorldMemory parsed;
    parsed.Mode = static_cast<State>(in.Bits(8));
    parsed.Nonce = in.Bits(32);
    if (parsed.Mode == State::Receipt)
        parsed.Ack = in.Id();
    else if (!in.List(parsed.Dead, WorldWire::kMaxIds) || !in.List(parsed.Undone, WorldWire::kMaxIds - parsed.Dead.size()) || !in.Text(parsed.Note))
        in.Good = false;
    else
    {
        const uint32_t rollback = in.Bits(8);
        in.Good = in.Good && rollback <= 1;
        parsed.CheckCorpses = static_cast<uint16_t>(in.Bits(16));
        parsed.OwnerRolledBack = rollback == 1;
    }
    *this = in.Good && aReader.GetBytePosition() == aReader.GetBuffer()->GetSize() && parsed.Valid() ? parsed : NotifyWorldMemory{};
}
