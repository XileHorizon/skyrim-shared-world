#pragma once

#include "WorldFiles.h"
#include <set>
#include "WorldMemoryState.h"

namespace WorldStore
{
namespace fs = std::filesystem;
inline constexpr char kFile[] = "world_memory.txt";
inline constexpr char kEnroll[] = "world_memory_enroll.txt";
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
    std::set<WorldMemoryState::Key> Undone;

    WorldMemoryState::ClockResult Read(const fs::path& acRoot, WorldMemoryState& aState, double aDays, bool aFresh, double aElapsed, double aLoad = -1, bool aReconnect = false)
    {
        using Result = WorldMemoryState::ClockResult;
        Undone.clear();
        const auto result = aState.OwnerClock(aDays, aFresh || m_restart, aElapsed, false, aLoad);
        m_restart = false;
        if (result != Result::kRolledBack)
        {
            if (result == Result::kNormal)
                BackupFailed = false;
            return result;
        }
        // A stale reconnect can pause the ledger but isn't proof of a load.
        if (aReconnect && aLoad < 0)
            return Result::kRefused;
        BackupFailed = !WorldFiles::Backup(acRoot / kBackups, aState.ToText(), "before-rollback");
        if (BackupFailed)
        {
            m_restart = true;
            return Result::kUnconfirmed;
        }
        const auto dead = aState.Dead();
        const auto committed = aState.OwnerClock(aDays, false, aElapsed, true, aLoad);
        for (const auto& key : dead)
            if (!aState.IsDead(key))
                Undone.insert(key);
        return committed;
    }

private:
    bool m_restart{};
};

enum class RestoreResult { Missing, Pending, Applied, Unconsumed };

// Only called for the sole connected, configured owner. Exact comparison
// binds the operator's one-shot request to both the ledger and the live save.
inline RestoreResult Enroll(const fs::path& acRoot, WorldMemoryState& aState, uint64_t aCandidate) noexcept
{
    using Status = WorldFiles::Status;
    const auto path = acRoot / kEnroll;
    std::string request, original, check;
    if (WorldFiles::Read(path, request) != Status::Ok ||
        WorldFiles::Read(acRoot / kRestore, check) != Status::Missing ||
        WorldFiles::Read(acRoot / kFile, original) != Status::Ok)
        return RestoreResult::Pending;

    const auto expected = "enroll " + std::to_string(aState.Identity()) + " " + std::to_string(aCandidate);
    if (request != expected && request != expected + "\n" && request != expected + "\r\n")
        return RestoreResult::Pending;

    WorldMemoryState next = aState;
    WorldMemoryState disk;
    if (!disk.FromText(original) || disk.ToText() != aState.ToText() ||
        !next.Rebind(aState.Identity(), aCandidate) ||
        !WorldFiles::Backup(acRoot / kBackups, original, "before-enroll") ||
        WorldFiles::Read(path, check) != Status::Ok || check != request ||
        !WorldFiles::Write(acRoot / kFile, next.ToText()))
        return RestoreResult::Pending;

    aState = std::move(next);
    std::error_code error;
    if (WorldFiles::Read(path, check) != Status::Ok || check != request || !fs::remove(path, error))
        return RestoreResult::Unconsumed;
    return RestoreResult::Applied;
}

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
