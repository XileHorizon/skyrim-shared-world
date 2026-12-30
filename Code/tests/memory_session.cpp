#include <catch2/catch.hpp>
#include "../client/Services/MemorySession.h"

TEST_CASE("Only this save's active answer permits memory work", "[worldmemory]")
{
    MemorySession session;
    session.Reset();
    const auto nonce = session.Nonce;
    REQUIRE_FALSE(session.Accepts(nonce, false));
    session.Hello = true;
    REQUIRE(session.Accepts(nonce, false));
    session.Snapshot(true, {42}, {});
    REQUIRE_FALSE(session.Accepts(nonce, true));
    session.Reset();
    session.Hello = true;
    REQUIRE_FALSE(session.Accepts(nonce, false));
    REQUIRE_FALSE(session.Active);
    REQUIRE(session.Dead.empty());
    session.Snapshot(false, {}, {});
    REQUIRE_FALSE(session.Active);
}

TEST_CASE("Deaths before assignment or during pause survive until acknowledged", "[worldmemory]")
{
    MemorySession s;
    s.Reset();
    s.Actors[1].Observe(true, true, false); // event before first sample
    s.Actors[2].Observe(false, false, false);
    s.Actors[2].Observe(true, false, false);
    s.Actors[3].Observe(true, false, false); // corpse already in save
    REQUIRE_FALSE(s.Report(1, true, true));
    s.Snapshot(true, {}, {});
    REQUIRE_FALSE(s.Report(1, false, true));
    REQUIRE_FALSE(s.Report(1, true, false));
    REQUIRE(s.Report(1, true, true));
    REQUIRE(s.Report(2, true, true));
    REQUIRE_FALSE(s.Report(3, true, true));
    s.Snapshot(false, {}, {});
    REQUIRE_FALSE(s.Report(1, true, true));
    s.Snapshot(true, {1}, {});
    REQUIRE(s.Report(1, true, true)); // receipt lost
    s.Actors[1].Pending = false;
    REQUIRE_FALSE(s.Report(1, true, true));
}

TEST_CASE("Repair failures are bounded; rollback never suppresses a subsequent death", "[worldmemory]")
{
    MemorySession s;
    s.Reset();
    s.Snapshot(true, {42}, {});
    auto& obs = s.Actors[42];
    REQUIRE_FALSE(obs.TryRepair(false, true));
    REQUIRE_FALSE(obs.TryRepair(true, false));
    REQUIRE(obs.TryRepair(true, true));
    obs.Observe(false, false, true);
    REQUIRE(obs.TryRepair(true, true));
    obs.Observe(true, true, true);
    REQUIRE_FALSE(obs.AwaitingResult);
    REQUIRE_FALSE(obs.TryRepair(true, true));
    REQUIRE_FALSE(obs.Pending);
    s.Snapshot(false, {}, {});
    s.Snapshot(true, {}, {42});
    s.Actors[42].Observe(true, false, false);
    REQUIRE_FALSE(s.Report(42, true, true));
    s.Actors[42].Observe(false, false, false);
    s.Actors[42].Observe(true, false, false);
    REQUIRE(s.Report(42, true, true));
}

TEST_CASE("Only the current grant may apply remembered deaths", "[worldmemory]")
{
    MemorySession s;
    s.Snapshot(true, {42}, {});
    REQUIRE_FALSE(s.RepairAllowed(42, 0, true));
    REQUIRE_FALSE(s.RepairAllowed(42, 1, false));
    REQUIRE_FALSE(s.RepairAllowed(43, 1, true));
    REQUIRE(s.RepairAllowed(42, 1, true));
    REQUIRE_FALSE(s.RepairAllowed(42, 0, false));
    s.Snapshot(false, {}, {});
    REQUIRE_FALSE(s.RepairAllowed(42, 1, true));
    REQUIRE_FALSE(s.RepairAllowed(42, 0, false));
    s.Actors[42].Observe(false, false, true, true);
    s.Actors[42].Observe(true, true, true, true);
    s.Snapshot(true, {}, {42});
    REQUIRE_FALSE(s.RepairAllowed(42, 0, false));
    REQUIRE(s.Report(42, true, true));
}

TEST_CASE("Only permanent unique unprotected base records qualify for repair", "[worldmemory]")
{
    constexpr uint32_t unique = 0x20;
    REQUIRE(MemorySession::EligibleBase(unique, false, false, false));
    REQUIRE_FALSE(MemorySession::EligibleBase(0, false, false, false));
    REQUIRE_FALSE(MemorySession::EligibleBase(unique | 8, false, false, false));
    REQUIRE_FALSE(MemorySession::EligibleBase(unique | 0x800, false, false, false));
    REQUIRE_FALSE(MemorySession::EligibleBase(unique, true, false, false));
    REQUIRE_FALSE(MemorySession::EligibleBase(unique, false, true, false));
    REQUIRE_FALSE(MemorySession::EligibleBase(unique, false, false, true));
}

TEST_CASE("Brief repair blocks and unloaded intervals do not warn", "[worldmemory]")
{
    using namespace std::chrono_literals;
    MemorySession::Observation actor;
    const auto start = MemorySession::Observation::Clock::time_point{} + 1s;
    REQUIRE_FALSE(actor.PersistentBlock(start));
    REQUIRE_FALSE(actor.PersistentBlock(start + 500ms));
    for (int i = 0; i < 30; ++i)
        REQUIRE_FALSE(actor.PersistentBlock(start + 20s + i * 500ms));
    REQUIRE(actor.PersistentBlock(start + 35s));
    REQUIRE(actor.TryRepair(true, true));
    REQUIRE_FALSE(actor.PersistentBlock(start + 36s));
    REQUIRE(actor.TryRepair(true, true));
    REQUIRE_FALSE(actor.TryRepair(true, true));
    REQUIRE(actor.PersistentBlock(start + 37s));
}

TEST_CASE("Live death never depends on eligibility, grant or ledger", "[worldmemory]")
{
    enum class State { Off, Paused, Active };
    enum class ActorKind { Alias, Protected, Follower, Ordinary };
    for (auto kind : {ActorKind::Alias, ActorKind::Protected, ActorKind::Follower, ActorKind::Ordinary})
        for (bool local : {false, true})
            for (auto mode : {State::Off, State::Paused, State::Active})
            {
                MemorySession session;
                if (mode != State::Off)
                    session.Snapshot(true, {42}, {});
                if (mode == State::Paused)
                    session.Snapshot(false, {}, {});
                REQUIRE_FALSE(session.KeepDead(42, true));
                REQUIRE_FALSE(session.KeepDead(43, false));
                REQUIRE(session.KeepDead(42, false) == (mode == State::Active));
                const bool repair = session.Actors[42].TryRepair(session.RepairAllowed(42, local ? 1 : 0, local),
                                                                 kind == ActorKind::Ordinary);
                REQUIRE(repair == (mode == State::Active && local && kind == ActorKind::Ordinary));
            }
}
