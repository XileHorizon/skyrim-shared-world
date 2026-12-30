#pragma once

#include "WorldFiles.h"
#include "WorldMemoryState.h"

namespace WorldStore
{
namespace fs = std::filesystem;
inline constexpr char kFile[] = "world_memory.txt";
inline constexpr char kRestore[] = "world_memory_restore.txt";
inline constexpr char kBackups[] = "world_memory_backups";

struct Writes
{
    bool Dirty{};
    bool Failed{};
    uint64_t Last{};

    bool Due(uint64_t aTick) const noexcept { return Dirty && (Failed || aTick - Last >= 30000); }

    bool Save(const fs::path& acRoot, const WorldMemoryState& acState, uint64_t aTick) noexcept
    {
        Last = aTick;
        Failed = Dirty = !WorldFiles::Write(acRoot / kFile, acState.ToText());
        return !Failed;
    }
};

// Preview leaves a potential rollback paused. Only a verified backup
// authorizes the commit, and a failed attempt starts a new pair of samples.
struct ClockCheck
{
    bool BackupFailed{};

    WorldMemoryState::ClockResult Read(const fs::path& acRoot, WorldMemoryState& aState, double aDays, bool aFresh, double aElapsed)
    {
        using Result = WorldMemoryState::ClockResult;
        const auto result = aState.OwnerClock(aDays, aFresh || m_restart, aElapsed, false);
        m_restart = false;
        if (result != Result::kRolledBack)
        {
            if (result == Result::kNormal)
                BackupFailed = false;
            return result;
        }
        BackupFailed = !WorldFiles::Backup(acRoot / kBackups, aState.ToText(), "before-rollback");
        if (BackupFailed)
        {
            m_restart = true;
            return Result::kUnconfirmed;
        }
        return aState.OwnerClock(aDays, false, aElapsed);
    }

private:
    bool m_restart{};
};

enum class RestoreResult { Missing, Pending, Applied, Unconsumed };

inline RestoreResult Restore(const fs::path& acRoot, WorldMemoryState& aState, Writes& aWrites) noexcept
{
    using Status = WorldFiles::Status;
    const auto path = acRoot / kRestore;
    std::string text;
    const auto status = WorldFiles::Read(path, text);
    if (status == Status::Missing)
        return RestoreResult::Missing;
    WorldMemoryState wanted;
    if (status != Status::Ok || aWrites.Failed || aState.IsPaused() || !aState.Identity() ||
        !wanted.FromText(text) || !aState.CanRestore(wanted))
        return RestoreResult::Pending;

    WorldMemoryState next = aState;
    next.RestoreFrom(wanted);
    if (!WorldFiles::Backup(acRoot / kBackups, aState.ToText(), "before-restore") ||
        !WorldFiles::Write(acRoot / kFile, next.ToText()))
        return RestoreResult::Pending;
    aState = std::move(next);
    aWrites.Dirty = false;
    std::error_code error;
    std::string check;
    if (WorldFiles::Read(path, check) != Status::Ok || check != text || !fs::remove(path, error))
        return RestoreResult::Unconsumed;
    return RestoreResult::Applied;
}
}
