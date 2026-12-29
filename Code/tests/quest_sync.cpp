#include <TiltedCore/Stl.hpp>
#include <TiltedCore/Buffer.hpp>
#include <Structs/QuestSyncPolicy.h>
#include <catch2/catch.hpp>

using namespace QuestSync;

TEST_CASE("CW02A never replays earlier branches or the rubble fragment late", "[quest]")
{
    QuestProgress owner{GameId(0, 0x2D75C), 65, true, false, false, {10, 20, 30, 40, 43, 45, 50, 54, 60, 61, 62, 63, 64, 65}};
    QuestProgress local{owner.Id, 65, true, false, false, {10, 43, 45, 50, 54, 60, 61, 62, 63, 64, 65}};
    for (uint16_t stage : {20, 30, 40})
    {
        const auto plan = Next(owner, local, true);
        REQUIRE_FALSE(plan.Apply);
        REQUIRE(plan.Stage == stage);
        REQUIRE(plan.Reason);
        local.Done.push_back(stage); // manual review outside the synchronizer
    }
    REQUIRE_FALSE(Next(owner, local, true).Reason);
}

TEST_CASE("TG06 finishing through dialogue never turns a stop or stage 60 into a restart", "[quest]")
{
    REQUIRE(AllowLive(false, false, false, true, true)); // stage 200 while running
    REQUIRE_FALSE(SendStart(false, true, false)); // stop callback before flags change
    REQUIRE_FALSE(SendStart(true, false, false)); // queued start already overtaken by stop
    REQUIRE_FALSE(AllowLive(false, false, true, true, true)); // completed before stop
    REQUIRE_FALSE(AllowLive(false, true, false, true, true)); // late stage 60
    REQUIRE_FALSE(AllowLive(true, true, false, true, true)); // duplicate start 0
    REQUIRE_FALSE(AllowLive(true, true, true, true, true));
    REQUIRE(AllowLive(true, true, true, true, false)); // explicit repeat
    REQUIRE_FALSE(AllowLive(false, true, false, true, false));
    REQUIRE(AllowLive(true, true, false, false, true)); // first run
}

TEST_CASE("Only advance an identical running prefix, in owner order", "[quest]")
{
    QuestProgress owner{GameId(0, 5), 50, true, false, false, {10, 30, 50}};
    QuestProgress local{owner.Id, 10, true, false, false, {10}};
    const auto plan = Next(owner, local, true);
    REQUIRE(plan.Stage == 30); // neither save chose 20
    REQUIRE(CheckStage(plan, true, 0).Apply);
    REQUIRE_FALSE(CheckStage(plan, true, 1).Apply);
    REQUIRE_FALSE(CheckStage(plan, false, 0).Apply);
    REQUIRE_FALSE(Next(owner, local, false).Apply);
    local.Current = 30;
    local.Done.push_back(30);
    REQUIRE(Next(owner, local, true).Stage == 50);
    REQUIRE_FALSE(Next(local, owner, true).Apply); // owner behind
    local.Done.push_back(20);
    REQUIRE_FALSE(Next(owner, local, true).Apply); // branch conflict
    local = owner;
    REQUIRE_FALSE(Next(owner, local, true).Apply);
    REQUIRE_FALSE(Next(owner, local, true).Reason);
    owner.Completed = true;
    REQUIRE(Next(owner, local, true).Reason);
    owner.Completed = false;
    owner.Done = {10, 50, 30};
    local = {owner.Id, 10, true, false, false, {10}};
    REQUIRE_FALSE(Next(owner, local, true).Apply);
}

TEST_CASE("Only the owner can publish; reload or disconnect replaces work, never unions it", "[quest]")
{
    QuestSnapshot snapshot;
    snapshot.Kind = QuestSnapshot::Type::Snapshot;
    snapshot.Epoch = 1;
    snapshot.Quests.push_back({GameId(0, 5), 30, true, false, false, {10, 20, 30}});
    REQUIRE(AcceptSnapshot(true, 1, snapshot));
    REQUIRE_FALSE(AcceptSnapshot(false, 1, snapshot)); // simultaneous guest report
    View guest;
    guest.Reset(1);
    guest.Receive(snapshot);
    QuestProgress local{GameId(0, 5), 10, true, false, false, {10}};
    REQUIRE(Next(guest.Targets.front(), local, true).Apply);
    guest.Reset(); // disconnect mid repair
    guest.Receive(snapshot);
    REQUIRE(guest.Targets.empty());
    guest.Reset(2);
    guest.Receive(snapshot);
    REQUIRE(guest.Targets.empty());
    snapshot.Epoch = 2;
    guest.Receive(snapshot);
    REQUIRE(Next(guest.Targets.front(), local, true).Stage == 20); // guest older
    local = snapshot.Quests.front();
    guest.Reset(3);
    snapshot.Epoch = 3;
    snapshot.Quests.front() = {local.Id, 10, true, false, false, {10}};
    guest.Receive(snapshot);
    REQUIRE_FALSE(Next(guest.Targets.front(), local, true).Apply); // owner older
    snapshot.Quests.clear();
    guest.Receive(snapshot);
    REQUIRE(guest.Targets.empty()); // guest-only quest
}

TEST_CASE("TG06 stop waits for every log entry, even over a transport reset", "[quest]")
{
    LiveQueue held;
    held.Track(200, 2);
    held.StopAfter = true;
    REQUIRE_FALSE(held.Idle());
    REQUIRE_FALSE(held.Finish(60));
    REQUIRE(held.Finish(200));
    held.Detached = true;
    REQUIRE_FALSE(held.Idle());
    REQUIRE(held.Finish(200));
    REQUIRE(held.Idle());
    REQUIRE(held.StopAfter);
    REQUIRE_FALSE(held.Finish(200));
}

TEST_CASE("Conditional items and looping scenes cannot freeze live updates", "[quest]")
{
    LiveQueue held;
    held.Track(200, 2);
    REQUIRE(held.Finish(200));
    REQUIRE_FALSE(held.ExpireFragments(4.75));
    held.StopAfter = true;
    REQUIRE_FALSE(held.ExpireFragments(0)); // loading
    REQUIRE_FALSE(held.Finish(210));
    REQUIRE(held.ExpireFragments(.25));
    REQUIRE(held.Idle());
    REQUIRE(held.StopAfter);
    REQUIRE_FALSE(held.Finish(200));

    held.StopAfter = false;
    held.Track(210, 1);
    REQUIRE_FALSE(held.Finish(200)); // late after timeout
    REQUIRE_FALSE(held.ExpireFragments(1));
    REQUIRE(held.Finish(210));
    REQUIRE(held.Idle());
    REQUIRE(held.WaitForScene(119));
    REQUIRE_FALSE(held.WaitForScene(1));
    held.Track(220, 0);
    REQUIRE(held.WaitForScene(1));
}
