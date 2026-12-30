#pragma once

#include <Structs/GameId.h>

struct QuestProgress
{
    GameId Id{};
    uint16_t Current{};
    bool Running{};
    bool Completed{};
    bool Failed{};
    // Only done stages. Historical stages ascending, then observed events in order.
    TiltedPhoques::Vector<uint16_t> Done{};

    bool operator==(const QuestProgress&) const noexcept = default;
};

struct QuestSnapshot
{
    // At most 15 bytes per quest and 2 per done stage, plus a small header. Client send buffer: 64 KiB.
    static constexpr size_t kMaxQuests = 1024;
    static constexpr size_t kMaxStages = 512;
    static constexpr size_t kMaxTotal = 20000;

    enum class Type : uint8_t
    {
        Invalid,
        Hello,    // client loaded a save
        Pause,    // no verified publisher; invalidate old work
        OwnerLoading, // do not release pre-load deferred work on timeout
        Reset,    // server invalidates previous snapshots
        Publish,  // reset and ask the owner to publish
        Snapshot, // complete replacement, never a merge
        Report    // guest repair summary
    };

    Type Kind{};
    uint32_t Epoch{};
    uint16_t Applied{};
    uint16_t Unsafe{};
    TiltedPhoques::Vector<QuestProgress> Quests{};

    bool operator==(const QuestSnapshot&) const noexcept = default;
    bool Valid() const noexcept;
    void Serialize(Buffer::Writer&) const noexcept;
    void Deserialize(Buffer::Reader&) noexcept;
};
