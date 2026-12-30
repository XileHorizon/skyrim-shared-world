#include <catch2/catch.hpp>

#include <WorldFiles.h>

#include <set>

namespace
{
namespace fs = std::filesystem;
using namespace WorldFiles;

struct Scratch
{
    fs::path Dir;

    Scratch()
    {
        std::error_code error;
        Dir = fs::temp_directory_path(error);
        REQUIRE_FALSE(error);
        Dir /= "world-files-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        REQUIRE(fs::create_directory(Dir, error));
    }

    ~Scratch()
    {
        std::error_code error;
        fs::remove_all(Dir, error);
    }
};
} // namespace

TEST_CASE("World files: changing the launch directory doesn't redirect the ledger", "[worldfiles]")
{
    Scratch scratch;
    std::error_code error;
    const fs::path cOld = fs::current_path(error);
    REQUIRE_FALSE(error);
    const fs::path cRoot = Root();
    REQUIRE(cRoot.is_absolute());
    REQUIRE(fs::is_directory(cRoot, error));
    fs::current_path(scratch.Dir, error);
    REQUIRE_FALSE(error);
    const fs::path cAfter = Root();
    fs::current_path(cOld, error);
    REQUIRE_FALSE(error);
    REQUIRE(cAfter == cRoot);
}

TEST_CASE("World files: only a missing file counts as missing", "[worldfiles]")
{
    Scratch scratch;
    const fs::path cFile = scratch.Dir / "world.txt";
    std::string text = "untouched";
    REQUIRE(Read(cFile, text) == Status::Missing);
    REQUIRE(Read(scratch.Dir, text) == Status::Error);
    REQUIRE(Read({}, text) == Status::Error);
    REQUIRE(text == "untouched");
    REQUIRE(Write(cFile, ""));
    REQUIRE(Read(cFile, text) == Status::Ok);
    REQUIRE(text.empty());

#ifndef _WIN32
    std::error_code error;
    fs::permissions(cFile, fs::perms::none, error);
    REQUIRE_FALSE(error);
    if (geteuid() != 0)
        REQUIRE(Read(cFile, text) == Status::Error);
    const fs::path cLink = scratch.Dir / "broken";
    fs::create_symlink(scratch.Dir / "absent", cLink, error);
    REQUIRE_FALSE(error);
    REQUIRE(Read(cLink, text) == Status::Error);
    REQUIRE_FALSE(Write(cLink, "replacement"));
    REQUIRE(fs::is_symlink(cLink, error));
#endif
}

TEST_CASE("World files: replace complete bytes, never truncate the old file in place", "[worldfiles]")
{
    Scratch scratch;
    const fs::path cFile = scratch.Dir / "world.txt";
    const std::string cOld(16384, 'a');
    const std::string cNew("b\0c\r\n", 5);
    REQUIRE(Write(cFile, cOld));
    std::error_code error;
    const fs::path cOther = scratch.Dir / "old.txt";
    fs::create_hard_link(cFile, cOther, error);
    REQUIRE_FALSE(error);
    REQUIRE(Write(cFile, cNew));
    std::string text;
    REQUIRE(Read(cFile, text) == Status::Ok);
    REQUIRE(text == cNew);
    REQUIRE(Read(cOther, text) == Status::Ok);
    REQUIRE(text == cOld);
    REQUIRE_FALSE(Write(scratch.Dir, "not a file"));
    REQUIRE_FALSE(Write(scratch.Dir / "absent" / "world.txt", "no parent"));
    REQUIRE_FALSE(Backup(cFile, "not a folder", "before-restore"));
    REQUIRE(Read(cFile, text) == Status::Ok);
    REQUIRE(text == cNew);
}

TEST_CASE("World files: a blocked replacement preserves the previous ledger", "[worldfiles]")
{
    Scratch scratch;
    const fs::path cFile = scratch.Dir / "world.txt";
    REQUIRE(Write(cFile, "original"));
#ifdef _WIN32
    HANDLE lock = CreateFileW(cFile.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(lock != INVALID_HANDLE_VALUE);
    std::string blocked;
    const Status cRead = Read(cFile, blocked);
    const bool cReplaced = Write(cFile, "replacement");
    REQUIRE(CloseHandle(lock));
    REQUIRE(cRead == Status::Error);
    REQUIRE_FALSE(cReplaced);
#else
    if (geteuid() != 0)
    {
        std::error_code error;
        fs::permissions(scratch.Dir, fs::perms::owner_read | fs::perms::owner_exec, error);
        REQUIRE_FALSE(error);
        const bool cReplaced = Write(cFile, "replacement");
        const bool cBackedUp = Backup(scratch.Dir, "original", "before-restore");
        fs::permissions(scratch.Dir, fs::perms::owner_all, error);
        REQUIRE_FALSE(error);
        REQUIRE_FALSE(cReplaced);
        REQUIRE_FALSE(cBackedUp);
    }
#endif
    std::string text;
    REQUIRE(Read(cFile, text) == Status::Ok);
    REQUIRE(text == "original");
}

TEST_CASE("World files: rapid backups keep the newest sixty and leave unrelated entries alone", "[worldfiles]")
{
    Scratch scratch;
    const fs::path cDir = scratch.Dir / "backups";
    REQUIRE_FALSE(Backup(cDir, "bad", "../escape"));
    REQUIRE(Backup(cDir, "0", "before-rollback"));
    const fs::path cManual = cDir / "000-manual.txt";
    const fs::path cLookalike = cDir / "world-memory-0000000001-not-a-backup.txt";
    const fs::path cSubdir = cDir / "world-memory-0000000001-20200101-000000-joined.txt";
    REQUIRE(Write(cManual, "keep"));
    REQUIRE(Write(cLookalike, "also keep"));
    std::error_code error;
    REQUIRE(fs::create_directory(cSubdir, error));
    for (int i = 1; i < 65; ++i)
        REQUIRE(Backup(cDir, std::to_string(i), "before-rollback"));

    std::string text;
    REQUIRE(Read(cManual, text) == Status::Ok);
    REQUIRE(text == "keep");
    REQUIRE(Read(cLookalike, text) == Status::Ok);
    REQUIRE(text == "also keep");
    REQUIRE(fs::is_directory(cSubdir, error));
    std::set<std::string> saved;
    for (fs::directory_iterator it(cDir, error); !error && it != fs::directory_iterator{}; it.increment(error))
    {
        if (it->path() == cManual || it->path() == cLookalike || it->path() == cSubdir)
            continue;
        REQUIRE(Read(it->path(), text) == Status::Ok);
        REQUIRE(saved.insert(text).second);
    }
    REQUIRE_FALSE(error);
    REQUIRE(saved.size() == 60);
    for (int i = 5; i < 65; ++i)
        REQUIRE(saved.contains(std::to_string(i)));
}

#include <WorldStore.h>

TEST_CASE("World restore transaction retains requests and retries failed writes", "[worldfiles][worldmemory]")
{
    using namespace WorldStore;
    using R = RestoreResult;
    Scratch scratch;
    const auto& root = scratch.Dir;
    WorldMemoryState state;
    Writes writes;
    REQUIRE(state.Bind(42));
    state.OwnerClock(10, true);
    const auto original = state.ToText();
    REQUIRE(state.RecordDeath({"test.esp", 10}, "Test"));
    const auto current = state.ToText();
    REQUIRE(Write(root / kRestore, original));
    REQUIRE(Write(root / kBackups, "blocked"));
    REQUIRE(writes.Save(root, state, 100));
    REQUIRE(Restore(root, state, writes) == R::Pending);
    REQUIRE(state.ToText() == current);
    std::string bytes;
    REQUIRE(Read(root / kFile, bytes) == Status::Ok);
    REQUIRE(bytes == current);
    REQUIRE(fs::remove(root / kBackups));
    fs::rename(root / kFile, root / "previous");
    REQUIRE(fs::create_directory(root / kFile));
    REQUIRE(Restore(root, state, writes) == R::Pending);
    REQUIRE(state.ToText() == current);
    REQUIRE(Read(root / kRestore, bytes) == Status::Ok);
    REQUIRE(bytes == original);
    REQUIRE_FALSE(writes.Save(root, state, 200));
    REQUIRE(writes.Due(201));
    REQUIRE(fs::remove(root / kFile));
    REQUIRE(writes.Save(root, state, 201));
    REQUIRE_FALSE(writes.Due(30201));
    REQUIRE(Restore(root, state, writes) == R::Applied);
    REQUIRE_FALSE(state.IsDead({"test.esp", 10}));
    REQUIRE(Read(root / kFile, bytes) == Status::Ok);
    REQUIRE(bytes == state.ToText());
    REQUIRE(Restore(root, state, writes) == R::Missing);
}

TEST_CASE("Rollback stays pending across a clock rebound or a failed backup", "[worldfiles][worldmemory]")
{
    using namespace WorldStore;
    using Result = WorldMemoryState::ClockResult;
    Scratch scratch;
    const auto& root = scratch.Dir;
    ClockCheck check;
    WorldMemoryState state;
    REQUIRE(state.Bind(77));
    const auto sample = [&](double day) { return check.Read(root, state, day, false, 3); };
    REQUIRE(sample(10) == Result::kNormal);
    REQUIRE(sample(20) == Result::kNormal);
    REQUIRE(state.RecordDeath({"test.esp", 42}, ""));
    REQUIRE(sample(12) == Result::kUnconfirmed);
    REQUIRE(sample(21) == Result::kUnconfirmed);
    REQUIRE(state.IsPaused());
    REQUIRE_FALSE(state.RecordDeath({"test.esp", 43}, ""));
    REQUIRE(sample(21.001) == Result::kNormal);
    REQUIRE_FALSE(state.IsPaused());
    const auto before = state.ToText();
    REQUIRE(Write(root / kBackups, "blocked"));
    REQUIRE(sample(12) == Result::kUnconfirmed);
    REQUIRE(sample(12.001) == Result::kUnconfirmed);
    REQUIRE(check.BackupFailed);
    REQUIRE(state.IsPaused());
    REQUIRE(state.ToText() == before);
    REQUIRE(fs::remove(root / kBackups));
    REQUIRE(sample(12.002) == Result::kUnconfirmed);
    REQUIRE(sample(12.003) == Result::kRolledBack);
    REQUIRE_FALSE(check.BackupFailed);
    REQUIRE_FALSE(state.IsDead({"test.esp", 42}));
    std::string saved;
    REQUIRE(Read(fs::directory_iterator(root / kBackups)->path(), saved) == Status::Ok);
    REQUIRE(saved == before);
    REQUIRE_FALSE(WorldFiles::Detail::BackupNumber("world-memory-0000000001-20200101-000000-manual.txt"));
}

TEST_CASE("Owner enrollment needs the exact old and live fingerprint and verified backup", "[worldfiles][worldmemory]")
{
    using namespace WorldStore;
    using R = RestoreResult;
    Scratch scratch;
    const auto& root = scratch.Dir;
    WorldMemoryState state;
    REQUIRE(state.Bind(17));
    state.OwnerClock(100, true);
    REQUIRE(state.RecordDeath({"test.esp", 42}, ""));
    const auto before = state.ToText();
    REQUIRE(Write(root / kFile, before));
    REQUIRE_FALSE(state.Bind(31));
    REQUIRE(Enroll(root, state, 31) == R::Pending);
    for (const auto* invalid : {"enroll 0 31", "enroll 17 0", "enroll 17 30", "enroll 17 31\nextra", "31", ""})
    {
        REQUIRE(Write(root / kEnroll, invalid));
        REQUIRE(Enroll(root, state, 31) == R::Pending);
        REQUIRE(state.ToText() == before);
    }
    REQUIRE(Write(root / kEnroll, "enroll 17 31\r\n"));
    REQUIRE(Write(root / kRestore, before));
    REQUIRE(Enroll(root, state, 31) == R::Pending);
    REQUIRE(fs::remove(root / kRestore));
    REQUIRE(Write(root / kBackups, "blocked"));
    REQUIRE(Enroll(root, state, 31) == R::Pending);
    REQUIRE(fs::exists(root / kEnroll));
    REQUIRE(fs::remove(root / kBackups));
    std::string text;
    REQUIRE(Read(root / kFile, text) == Status::Ok);
    REQUIRE(text == before);
    REQUIRE(Enroll(root, state, 31) == R::Applied);
    REQUIRE_FALSE(fs::exists(root / kEnroll));
    REQUIRE(Read(fs::directory_iterator(root / kBackups)->path(), text) == Status::Ok);
    REQUIRE(text == before);
    REQUIRE(state.Identity() == 31);
    REQUIRE(state.Clock() == 100);
    REQUIRE(state.IsDead({"test.esp", 42}));
    REQUIRE(Read(root / kFile, text) == Status::Ok);
    REQUIRE(text == state.ToText());
    REQUIRE(Write(root / kEnroll, "enroll 17 31"));
    REQUIRE(Enroll(root, state, 31) == R::Pending);
}

TEST_CASE("A legacy ledger needs an explicit enrollment too", "[worldfiles][worldmemory]")
{
    using namespace WorldStore;
    Scratch scratch;
    WorldMemoryState state;
    state.OwnerClock(10, true);
    REQUIRE(Write(scratch.Dir / kFile, state.ToText()));
    REQUIRE(Write(scratch.Dir / kEnroll, "enroll 0 29"));
    REQUIRE(Enroll(scratch.Dir, state, 0) == RestoreResult::Pending);
    REQUIRE(Enroll(scratch.Dir, state, 29) == RestoreResult::Applied);
    REQUIRE(state.Identity() == 29);
}

TEST_CASE("Save clock cuts through delayed readings and late stamps, including after restart", "[worldmemory][loadclock]")
{
    using Result = WorldMemoryState::ClockResult;
    Scratch scratch;
    const WorldMemoryState::Key key{"sample.esp", 42};
    for (double scale : {1., 20., 60.})
    for (double gap : {1., 3., 5., 10., 60.})
    for (bool before : {false, true})
    {
        CAPTURE(scale, gap, before);
        WorldMemoryState state, restarted;
        WorldStore::ClockCheck check;
        const auto day = [scale](double seconds) { return double(float(10. + seconds * scale / 86400.)); };
        state.OwnerClock(9, true);
        state.OwnerClock(day(before ? -1 : -2), false);
        REQUIRE(state.RecordDeath(key, ""));
        state.OwnerClock(day(gap), false);
        REQUIRE(restarted.FromText(state.ToText()));
        REQUIRE(check.Read(scratch.Dir, restarted, day(2), true, 3, day(0)) == Result::kUnconfirmed);
        REQUIRE(restarted.IsDead(key));
        REQUIRE(check.Read(scratch.Dir, restarted, day(5), false, 3, day(0)) == Result::kRolledBack);
        REQUIRE(check.Undone.contains(key));
        REQUIRE_FALSE(restarted.IsDead(key));
        REQUIRE_FALSE(restarted.ConfirmCorpse(key, day(0), false));
        if (before)
            REQUIRE(restarted.ConfirmCorpse(key, day(0), true));
        REQUIRE(restarted.IsDead(key) == before);
        REQUIRE(state.FromText(restarted.ToText()));
        REQUIRE(state.IsDead(key) == before);
    }
}

TEST_CASE("Exact save cutoff retains away deaths and never rolls back on reconnect alone", "[worldmemory][loadclock]")
{
    using Result = WorldMemoryState::ClockResult;
    Scratch scratch;
    WorldMemoryState state;
    WorldStore::ClockCheck check;
    const WorldMemoryState::Key away{"sample.esp", 42}, recent{"sample.esp", 43};
    REQUIRE(check.Read(scratch.Dir, state, 10.001, true, 3, 10.) == Result::kNormal);
    state.OwnerLeft();
    REQUIRE(state.RecordDeath(away, ""));
    REQUIRE(check.Read(scratch.Dir, state, 11., true, 3, -1, true) == Result::kNormal);
    REQUIRE(state.RecordDeath(recent, ""));
    state.OwnerLeft();
    REQUIRE(check.Read(scratch.Dir, state, 10., true, 3, -1, true) == Result::kUnconfirmed);
    REQUIRE(check.Read(scratch.Dir, state, 10., false, 3, -1, true) == Result::kRefused);
    REQUIRE(state.IsDead(recent));
    REQUIRE(check.Read(scratch.Dir, state, 10., true, 3, 10.) == Result::kUnconfirmed);
    REQUIRE(check.Read(scratch.Dir, state, 10., false, 3, 10.) == Result::kRolledBack);
    REQUIRE(state.IsDead(away));
    REQUIRE_FALSE(state.IsDead(recent));
    REQUIRE(check.Read(scratch.Dir, state, 10., true, 3, 9.) == Result::kRefused);
}

TEST_CASE("Delayed first reading cannot retain post-save deaths", "[worldmemory][loadclock]")
{
    Scratch scratch;
    for (double stamp : {0., 1., 2., 3., 5., 10.})
    {
        WorldMemoryState state;
        WorldStore::ClockCheck check;
        const auto d = [](double minutes) { return 10. + minutes / 1440.; };
        state.OwnerClock(9, true);
        state.OwnerClock(d(stamp), false);
        REQUIRE(state.RecordDeath({"sample.esp", 42}, ""));
        state.OwnerClock(d(20), false);
        state.OwnerLeft();
        REQUIRE(check.Read(scratch.Dir, state, d(1), true, 3, d(0)) == WorldMemoryState::ClockResult::kUnconfirmed);
        REQUIRE(check.Read(scratch.Dir, state, d(2), false, 3, d(0)) == WorldMemoryState::ClockResult::kRolledBack);
        REQUIRE(state.Dead().empty());
    }
}

TEST_CASE("An interrupted restore or enrollment is never replayed", "[worldfiles][worldmemory]")
{
    using namespace WorldStore;
    for (bool enrollment : {false, true})
        for (bool published : {false, true})
        {
            Scratch scratch;
            const auto& root = scratch.Dir;
            WorldMemoryState state;
            Writes writes;
            REQUIRE(state.Bind(17));
            state.OwnerClock(10, true);
            const auto original = state.ToText();
            REQUIRE(state.RecordDeath({"sample.esp", 42}, ""));
            const auto request = root / (enrollment ? kEnroll : kRestore);
            const std::string text = enrollment ? "enroll 17 31" : original;
            REQUIRE(Write(request, text));
            fs::rename(request, root / kClaim);
            if (published)
            {
                if (enrollment)
                    REQUIRE(state.Rebind(17, 31));
                else
                    REQUIRE(state.FromText(original));
            }
            REQUIRE(state.RecordDeath({"sample.esp", 43}, ""));
            const auto ledger = state.ToText();
            REQUIRE(Write(root / kFile, ledger));
            REQUIRE(Interrupted(root));
            REQUIRE(Restore(root, state, writes) == RestoreResult::Unconsumed);
            REQUIRE(Write(request, text));
            REQUIRE(Enroll(root, state, 31) == RestoreResult::Unconsumed);
            REQUIRE(Restore(root, state, writes) == RestoreResult::Unconsumed);
            REQUIRE(state.ToText() == ledger);
            std::string bytes;
            REQUIRE(Read(root / kFile, bytes) == Status::Ok);
            REQUIRE(bytes == ledger);
            REQUIRE(Read(root / kClaim, bytes) == Status::Ok);
            REQUIRE(bytes == text);
        }
}
