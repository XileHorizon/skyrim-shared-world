#include <Structs/QuestSnapshot.h>

#include <unordered_set>

bool QuestSnapshot::Valid() const noexcept
{
    if (Kind < Type::Hello || Kind > Type::Report || (Kind != Type::Hello && !Epoch))
        return false;
    if (Kind != Type::Report && (Applied || Unsafe))
        return false;
    if (Kind != Type::Snapshot && !Quests.empty())
        return false;
    if (Quests.size() > kMaxQuests || Applied > kMaxTotal || Unsafe > kMaxQuests)
        return false;

    std::unordered_set<GameId> ids;
    size_t total = 0;
    for (const auto& quest : Quests)
    {
        total += quest.Done.size();
        if (!quest.Id.BaseId || quest.Id.BaseId > 0xFFFFFF || !ids.insert(quest.Id).second ||
            total > kMaxTotal || quest.Done.size() > kMaxStages)
            return false;

        std::unordered_set<uint16_t> seen;
        for (uint16_t stage : quest.Done)
            if (!seen.insert(stage).second)
                return false;
    }
    return true;
}

void QuestSnapshot::Serialize(Buffer::Writer& aWriter) const noexcept
{
    if (!Valid())
    {
        aWriter.WriteBits(0, 8);
        return;
    }
    aWriter.WriteBits(static_cast<uint8_t>(Kind), 8);
    aWriter.WriteBits(Epoch, 32);
    aWriter.WriteBits(Applied, 16);
    aWriter.WriteBits(Unsafe, 16);
    aWriter.WriteBits(Quests.size(), 16);
    for (const auto& quest : Quests)
    {
        aWriter.WriteBits(quest.Id.ModId, 32);
        aWriter.WriteBits(quest.Id.BaseId, 32);
        aWriter.WriteBits(quest.Current, 16);
        aWriter.WriteBits(quest.Running | (quest.Completed << 1) | (quest.Failed << 2), 8);
        aWriter.WriteBits(quest.Done.size(), 16);
        for (uint16_t stage : quest.Done)
            aWriter.WriteBits(stage, 16);
    }
}

void QuestSnapshot::Deserialize(Buffer::Reader& aReader) noexcept
{
    // Don't expose a partial snapshot, even if decoding into an existing object.
    *this = {};
    QuestSnapshot result;
    uint64_t kind{}, epoch{}, applied{}, unsafe{}, count{};
    if (!aReader.ReadBits(kind, 8) || !kind || kind > static_cast<uint8_t>(Type::Report) ||
        !aReader.ReadBits(epoch, 32) || !aReader.ReadBits(applied, 16) || !aReader.ReadBits(unsafe, 16) ||
        !aReader.ReadBits(count, 16) || count > kMaxQuests)
        return;
    result.Kind = static_cast<Type>(kind);
    result.Epoch = static_cast<uint32_t>(epoch);
    result.Applied = static_cast<uint16_t>(applied);
    result.Unsafe = static_cast<uint16_t>(unsafe);
    size_t total = 0;
    for (size_t i = 0; i < count; ++i)
    {
        uint64_t mod{}, base{}, current{}, flags{}, stages{};
        if (!aReader.ReadBits(mod, 32) || !aReader.ReadBits(base, 32) || !aReader.ReadBits(current, 16) ||
            !aReader.ReadBits(flags, 8) || flags > 7 || !aReader.ReadBits(stages, 16) ||
            stages > kMaxStages || total + stages > kMaxTotal)
            return;
        total += stages;
        auto& quest = result.Quests.emplace_back();
        quest.Id = GameId(static_cast<uint32_t>(mod), static_cast<uint32_t>(base));
        quest.Current = static_cast<uint16_t>(current);
        quest.Running = (flags & 1) != 0;
        quest.Completed = (flags & 2) != 0;
        quest.Failed = (flags & 4) != 0;
        for (size_t j = 0; j < stages; ++j)
        {
            uint64_t stage{};
            if (!aReader.ReadBits(stage, 16))
                return;
            quest.Done.push_back(static_cast<uint16_t>(stage));
        }
    }
    if (result.Valid())
        *this = std::move(result);
}
