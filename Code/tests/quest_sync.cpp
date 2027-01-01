#include <TiltedCore/Stl.hpp>
#include <TiltedCore/Buffer.hpp>
#include <TiltedCore/Serialization.hpp>
#include <Structs/QuestCommand.h>
#include <catch2/catch.hpp>

using namespace QuestSync;

TEST_CASE("CW02A never replays earlier branches or the rubble fragment late", "[quest]")
{
    QuestProgress owner{GameId(0, 0x2D75C), 65, true, false, false, {10, 20, 30, 40, 43, 45, 50, 54, 60, 61, 62, 63, 64, 65}};
    QuestProgress local{owner.Id, 65, true, false, false, {10, 43, 45, 50, 54, 60, 61, 62, 63, 64, 65}};
    const auto diff = Compare(owner, local, true);
    REQUIRE(diff.Type == Kind::Gap);
    REQUIRE_FALSE(diff.Automatic());
    REQUIRE(diff.Missing == Stages{20, 30, 40});
    const Listing listed{owner, local};
    Confirmation pending;
    Stages selection;
    auto choose = [&](const char* cmd) { return Select(Parse(cmd), listed, {owner, local}, diff, pending, selection); };
    REQUIRE(choose("!questfix 1 yes") == Choice::Refuse);
    REQUIRE(choose("!questfix 1 65") == Choice::Refuse);
    REQUIRE(choose("!questfix 1 35") == Choice::Refuse);
    REQUIRE(choose("!questfix 1") == Choice::Ask);
    REQUIRE(selection == diff.Missing);
    REQUIRE(choose("!questfix 2 yes") == Choice::Refuse);
    REQUIRE(choose("!questfix 1 30") == Choice::Ask);
    REQUIRE(selection == Stages{30});
    REQUIRE(choose("!questfix 1 yes") == Choice::Apply);
    REQUIRE(selection == Stages{30});
    REQUIRE(choose("!questfix 1 yes") == Choice::Refuse);
    local.Done.push_back(30);
    REQUIRE(choose("!questfix 1 20") == Choice::Refuse); // stale listing
    REQUIRE(Compare(owner, local, true).Missing == Stages{20, 40});
    local.Done.insert(local.Done.end(), {20, 40});
    REQUIRE(Compare(owner, local, true).Type == Kind::Match);
}

TEST_CASE("TG06 finishing through dialogue never turns a stop or stage 60 into a restart", "[quest]")
{
    REQUIRE(AllowLive(false, false, false, true, true)); // stage 200 while running
    REQUIRE_FALSE(SendStart(false, true, false)); // stop callback before flags change
    REQUIRE_FALSE(SendStart(true, false, false)); // queued start already overtaken by stop
    REQUIRE(AllowLive(false, false, true, true, true)); // completion is not a stop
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
    auto diff = Compare(owner, local, true);
    REQUIRE(diff.Automatic());
    REQUIRE(diff.Missing == Stages{30, 50}); // neither chose 20
    local.Current = 30;
    local.Done.push_back(30);
    REQUIRE(Compare(owner, local, true).Missing == Stages{50});
    REQUIRE(Compare(local, owner, true).Type == Kind::Conflict); // older owner
    local.Done.push_back(20);
    REQUIRE(Compare(owner, local, true).Type == Kind::Conflict);
    local = owner;
    REQUIRE(Compare(owner, local, true).Type == Kind::Match);
    owner.Completed = true;
    REQUIRE(Compare(owner, local, true).Type == Kind::Conflict);
    owner.Completed = false;
    owner.Done = {10, 50, 30};
    local = {owner.Id, 10, true, false, false, {10}};
    REQUIRE(Compare(owner, local, true).Missing == Stages{50, 30});
    local.Current = 30; // IsStageReached but no Done
    REQUIRE(Compare(owner, local, true).Type == Kind::Conflict);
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
    REQUIRE(Compare(guest.Targets.front(), local, true).Automatic());
    guest.Reset(); // disconnect mid repair
    guest.Receive(snapshot);
    REQUIRE(guest.Targets.empty());
    guest.Reset(2);
    guest.Receive(snapshot);
    REQUIRE(guest.Targets.empty());
    snapshot.Epoch = 2;
    guest.Receive(snapshot);
    REQUIRE(Compare(guest.Targets.front(), local, true).Missing.front() == 20); // guest older
    local = snapshot.Quests.front();
    guest.Reset(3);
    snapshot.Epoch = 3;
    snapshot.Quests.front() = {local.Id, 10, true, false, false, {10}};
    guest.Receive(snapshot);
    REQUIRE_FALSE(Compare(guest.Targets.front(), local, true).Automatic()); // owner older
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

TEST_CASE("Only quest commands stay local; malformed fixes never become broad selections", "[quest]")
{
    using Action = Command::Action;
    REQUIRE(Parse("!other").Type == Action::Chat);
    REQUIRE(Parse("hello !quests").Type == Action::Chat);
    REQUIRE(Parse(" !quests ").Type == Action::List);
    REQUIRE(Parse("!questfix 2 0").Stage == 0);
    for (const char* bad : {"!quests yes", "!questfix", "!questfix 0", "!questfix 1 -1", "!questfix 1 65536",
                            "!questfix 1 1x", "!questfix 1 yes 10", "!questfix 1 2 3"})
        REQUIRE(Parse(bad).Type == Action::Invalid);
}

TEST_CASE("Behind by several scripted stages through terminal completion", "[quest]")
{
    QuestProgress owner{GameId(0, 5), 200, false, true, false, {10, 40, 30, 200}};
    QuestProgress local{owner.Id, 10, true, false, false, {10}};
    const auto diff = Compare(owner, local, true);
    REQUIRE(diff.Automatic());
    Repair job{owner, diff.Missing};
    LiveQueue live;
    for (uint16_t stage : {40, 30, 200})
    {
        REQUIRE(job.ValidFor(owner, Compare(owner, local, true)));
        REQUIRE(job.Remaining.front() == stage);
        live.Track(stage, 2);
        job.Advance();
        REQUIRE_FALSE(job.Ready(.25, false)); // even with zero items
        REQUIRE(live.Finish(stage));
        REQUIRE_FALSE(job.Ready(.25, !live.Idle()));
        REQUIRE(live.Finish(stage));
        REQUIRE(job.Ready(0, !live.Idle()));
        local.Current = stage;
        local.Done.push_back(stage);
    }
    REQUIRE(job.Remaining.empty());
    local.Running = false;
    local.Completed = true;
    REQUIRE(Compare(owner, local, true).Type == Kind::Match);
    owner.Done.pop_back();
    REQUIRE_FALSE(job.ValidFor(owner, Compare(owner, local, true)));
}

TEST_CASE("Large repairs and new starts require manual choice; unplayed history stays quiet", "[quest]")
{
    QuestProgress owner{GameId(0, 5), 10, true, false, false, {1,2,3,4,5,6,7,8,9,10}};
    QuestProgress local{owner.Id, 1, true, false, false, {1}};
    auto diff = Compare(owner, local, true);
    REQUIRE_FALSE(diff.Automatic());
    Confirmation confirm;
    Stages selection;
    REQUIRE(Select(Parse("!questfix 1"), {owner, local}, {owner, local}, diff, confirm, selection) == Choice::Apply);
    REQUIRE(selection.size() == 9);
    local.Done.push_back(2);
    REQUIRE(Compare(owner, local, true).Automatic());
    local = {owner.Id};
    owner.Done = {10};
    REQUIRE(Compare(owner, local, false).Listed());
    REQUIRE_FALSE(Compare(owner, local, false).Automatic());
    REQUIRE(Compare(owner, local, true).Type == Kind::Conflict); // stopped before
    owner.Completed = true;
    REQUIRE(Compare(owner, local, false).Type == Kind::Unplayed);
    REQUIRE_FALSE(Compare(owner, local, false).Listed());
}

TEST_CASE("A witnessed repeat start can inherit Completed but not Failed", "[quest]")
{
    REQUIRE(InheritedCompletion(false, true, true, false));
    REQUIRE_FALSE(InheritedCompletion(false, false, true, false));
    REQUIRE_FALSE(InheritedCompletion(true, true, true, false));
    REQUIRE_FALSE(InheritedCompletion(false, true, true, true));
    REQUIRE_FALSE(InheritedCompletion(false, true, false, false));
}

TEST_CASE("Two guests consume snapshots independently and reset on another guest's load", "[quest]")
{
    QuestSnapshot snapshot;
    snapshot.Kind = QuestSnapshot::Type::Snapshot;
    snapshot.Epoch = 1;
    QuestProgress owner{GameId(0, 5), 30, true, false, false, {10, 20, 30}};
    snapshot.Quests.push_back(owner);
    View a, b;
    a.Reset(1);
    b.Reset(1);
    a.Receive(snapshot);
    b.Receive(snapshot);
    ++a.Cursor;
    REQUIRE(b.Cursor == 0);
    REQUIRE(Compare(*a.Find(owner.Id), {owner.Id, 20, true, false, false, {10,20}}, true).Automatic());
    REQUIRE(Compare(*b.Find(owner.Id), {owner.Id, 30, true, false, false, {10,30}}, true).Type == Kind::Gap);
    a.Reset(2);
    b.Reset(2);
    a.Receive(snapshot);
    REQUIRE_FALSE(a.Received);
    snapshot.Epoch = 2;
    b.Receive(snapshot);
    REQUIRE(b.Received);
    REQUIRE_FALSE(a.Find(owner.Id));
}

TEST_CASE("Only a verified suffix can mirror terminal completion or stop", "[quest]")
{
    QuestProgress owner{GameId(0, 5), 200, false, true, false, {10, 40, 30, 200}};
    auto local = owner;
    local.Done = {10, 30, 40, 200};
    local.Completed = false;
    local.Running = true;
    REQUIRE(FinishRun(owner, local) == Terminal::Complete);
    local.Completed = true;
    REQUIRE(FinishRun(owner, local) == Terminal::Stop);
    local.Running = false;
    REQUIRE(FinishRun(owner, local) == Terminal::None);
    local.Completed = false;
    REQUIRE(FinishRun(owner, local) == Terminal::Conflict); // never restart
    local.Running = true;
    local.Done[1] = 20;
    REQUIRE(FinishRun(owner, local) == Terminal::Conflict);
    local.Done = {10, 30, 200};
    REQUIRE(FinishRun(owner, local) == Terminal::Conflict);
    local = owner;
    owner.Completed = false;
    REQUIRE(FinishRun(owner, local) == Terminal::Conflict); // no uncompletion
    local.Completed = false;
    local.Running = true;
    REQUIRE(FinishRun(owner, local) == Terminal::Stop);
    local.Failed = true;
    REQUIRE(FinishRun(owner, local) == Terminal::Conflict);
}

TEST_CASE("Reconciliation requires Done and prunes only owner-approved extra stages", "[quest]")
{
    QuestProgress owner{GameId(0, 5), 50, true, false, false, {10, 20, 30, 50}};
    QuestProgress local{owner.Id, 10, true, false, false, {10}};
    Repair job{owner, Compare(owner, local, true).Missing};
    job.Before = local;
    Stages extra;
    REQUIRE(job.Reconcile(local, extra));
    job.Advance();
    local.Current = 20;
    REQUIRE_FALSE(job.Reconcile(local, extra)); // current is not proof of Done
    REQUIRE(Compare(owner, local, true).Type == Kind::Conflict);
    local.Done.push_back(20);
    REQUIRE(job.Reconcile(local, extra));
    local.Current = 50;
    local.Done.push_back(50);
    REQUIRE(Compare(owner, local, true).Type == Kind::Gap);
    REQUIRE(job.Reconcile(local, extra));
    REQUIRE(extra == Stages{50});
    REQUIRE(job.Remaining == Stages{30});
    local.Done.push_back(60);
    REQUIRE_FALSE(job.Reconcile(local, extra));
    REQUIRE(extra == Stages{60});
}

TEST_CASE("Stage zero is not evidence of a start or a done stage", "[quest]")
{
    QuestProgress owner{GameId(0, 5), 10, true, false, false, {0, 10}};
    QuestProgress local{owner.Id};
    const auto diff = Compare(owner, local, false);
    REQUIRE(diff.NeverStarted);
    REQUIRE_FALSE(diff.Automatic());
    REQUIRE(diff.Type == Kind::Behind);
    local.Running = true;
    REQUIRE(Compare(owner, local, true).Type == Kind::Conflict);
    local.Done.push_back(0);
    REQUIRE(Compare(owner, local, true).Automatic());
}

TEST_CASE("An engine start that jumps ahead needs a separate gap confirmation", "[quest]")
{
    QuestProgress owner{GameId(0, 5), 30, true, false, false, {10, 20, 30}};
    QuestProgress local{owner.Id, 20, true, false, false, {20}};
    auto diff = Compare(owner, local, true);
    REQUIRE(diff.Type == Kind::Gap);
    Repair job{owner, diff.Missing, true};
    REQUIRE_FALSE(job.ValidFor(owner, diff));
    job.ConfirmedGap = true;
    REQUIRE(job.ValidFor(owner, diff));
}

TEST_CASE("A stale stage on reconnect cannot discard the next live stage or its stop", "[quest]")
{
    LiveQueue held;
    held.Stages = {20, 40};
    held.StopAfter = true;
    REQUIRE_FALSE(held.SkipStaleHead(30));
    held.Detached = true;
    REQUIRE(held.SkipStaleHead(30));
    REQUIRE_FALSE(held.SkipStaleHead(30));
    REQUIRE(held.Stages == Stages{40});
    REQUIRE(held.StopAfter);
}

TEST_CASE("Party broadcasts refresh the snapshot but notices are per guest and save", "[quest]")
{
    View guest, other;
    guest.Reset(1);
    REQUIRE(guest.Warned.insert(5).second);
    REQUIRE(guest.Notified.insert(6).second);
    guest.Reset(2);
    REQUIRE_FALSE(guest.Warned.insert(5).second);
    REQUIRE_FALSE(guest.Notified.insert(6).second);
    REQUIRE(other.Warned.insert(5).second);
    guest.NewSave();
    REQUIRE(guest.Warned.insert(5).second);
    REQUIRE(guest.Notified.insert(6).second);
}

TEST_CASE("Cleanup after completion survives pending fragments but never crosses Stop", "[quest]")
{
    QuestProgress owner{GameId(0, 5), 200, true, true, false, {10, 200}};
    auto guest = owner;
    LiveQueue queue;
    queue.Track(200, 1);
    REQUIRE(Compare(owner, guest, true).Type == Kind::Match);
    owner.Current = 210;
    owner.Done.push_back(210);
    REQUIRE(AllowLive(false, !guest.Running, guest.Completed, true, true));
    queue.Stages.push_back(210);
    REQUIRE(Compare(owner, guest, true).Automatic()); // also recoverable from snapshot
    owner.Running = false;
    queue.StopAfter = true;
    REQUIRE(Compare(owner, guest, true).Automatic());
    REQUIRE(queue.Finish(200));
    guest.Current = queue.Stages.front();
    guest.Done.push_back(guest.Current);
    REQUIRE(FinishRun(owner, guest) == Terminal::Stop);
    guest.Running = false;
    REQUIRE_FALSE(AllowLive(false, !guest.Running, guest.Completed, true, true));
    REQUIRE_FALSE(Compare(owner, guest, true).Automatic());
}

TEST_CASE("Stage 20 runs 30 during its fragment before the next repair tick", "[quest]")
{
    QuestProgress owner{GameId(0, 5), 40, true, false, false, {10, 20, 30, 40}};
    for (bool single : {false, true})
    {
        QuestProgress guest{owner.Id, 10, true, false, false, {10}};
        Repair job{owner, single ? Stages{20} : Compare(owner, guest, true).Missing, single, false, single};
        job.Before = guest;
        LiveQueue pending;
        pending.Track(20, 1);
        job.Advance();
        guest.Done.push_back(20);
        REQUIRE_FALSE(job.Ready(.5, !pending.Idle()));
        guest.Current = 30;
        guest.Done.push_back(30);
        REQUIRE(pending.Finish(20));
        REQUIRE(job.Ready(0, !pending.Idle()));
        Stages extra;
        REQUIRE(job.Reconcile(guest, extra));
        REQUIRE(extra == Stages{30});
        REQUIRE(job.ValidFor(owner, Compare(owner, guest, true)));
        if (single)
            REQUIRE(job.Remaining.empty());
        else
            REQUIRE(job.Remaining == Stages{40});
        REQUIRE(job.Reconcile(guest, extra));
        REQUIRE(extra.empty());
    }
}

TEST_CASE("Owner scene holds settle quietly; only persistent snapshot conflicts warn once", "[quest]")
{
    View view;
    view.Reset(1);
    QuestSnapshot snapshot;
    snapshot.Kind = QuestSnapshot::Type::Snapshot;
    snapshot.Epoch = 1;
    snapshot.Quests.push_back({GameId(0, 5), 10, true, false, false, {10}});
    QuestProgress guest{GameId(0, 5), 20, true, false, false, {10, 20}};
    unsigned warnings = 0;
    auto check = [&](double seconds)
    {
        view.ActiveSeconds = seconds;
        const auto& owner = view.Targets.front();
        auto diff = Compare(owner, guest, true);
        if (!view.Settling(5, diff.Type, owner, guest) && diff.Type == Kind::Conflict && view.Warned.insert(5).second)
            ++warnings;
    };
    LiveQueue held;
    held.Stages.push_back(20);
    for (int elapsed = 0; elapsed <= 120; elapsed += 30)
    {
        view.Receive(snapshot);
        check(elapsed);
        REQUIRE(warnings == 0);
    }
    REQUIRE_FALSE(held.WaitForScene(120));
    snapshot.Quests.front() = guest;
    view.Receive(snapshot);
    check(150);
    REQUIRE(view.Conflicts.empty());
    guest.Done.push_back(40);
    guest.Current = 40;
    for (int elapsed = 180; elapsed <= 420; elapsed += 30)
    {
        view.Receive(snapshot);
        check(elapsed);
        REQUIRE(warnings == (elapsed < 360 ? 0 : 1));
    }
    view.Reset(2);
    REQUIRE(view.Conflicts.empty());
}

TEST_CASE("A changing conflict or repeated frame is not several matching snapshots", "[quest]")
{
    ConflictWindow window;
    QuestProgress owner{GameId(0, 5), 10, true, false, false, {10}};
    QuestProgress guest{owner.Id, 20, true, false, false, {10, 20}};
    REQUIRE_FALSE(window.Persistent(owner, guest, 1, 0));
    REQUIRE_FALSE(window.Persistent(owner, guest, 1, 180));
    REQUIRE_FALSE(window.Persistent(owner, guest, 2, 210));
    guest.Done.push_back(30);
    REQUIRE_FALSE(window.Persistent(owner, guest, 3, 240));
    REQUIRE_FALSE(window.Persistent(owner, guest, 5, 440));
    REQUIRE_FALSE(window.Persistent(owner, guest, 6, 620));
    REQUIRE(window.Persistent(owner, guest, 7, 650));
}

TEST_CASE("A live 40 cannot overtake 20 and 30 before the first snapshot or while busy", "[quest]")
{
    for (bool busy : {false, true})
    {
        QuestProgress guest{GameId(0, 5), 10, true, false, false, {10}};
        QuestProgress owner{guest.Id, 30, true, false, false, {10, 20, 30}};
        QuestSnapshot snapshot;
        snapshot.Kind = QuestSnapshot::Type::Snapshot;
        snapshot.Epoch = 1;
        snapshot.Quests.push_back(owner);
        View view;
        view.Reset(1);
        if (busy)
            view.Receive(snapshot);
        LiveQueue live;
        const auto diff = view.Received ? Compare(*view.Find(guest.Id), guest, true) : Difference{};
        live.AfterRepair = LiveQueue::ShouldDefer(true, view.Received, false, diff);
        REQUIRE(live.AfterRepair);
        live.Stages.push_back(40);
        REQUIRE_FALSE(live.ExpireDeferral(10));
        REQUIRE_FALSE(live.BlocksRepair());
        if (!busy)
            view.Receive(snapshot);
        Repair job{owner, Compare(*view.Find(guest.Id), guest, true).Missing};
        Stages extra;
        for (uint16_t stage : {20, 30})
        {
            REQUIRE(job.Remaining.front() == stage);
            job.Before = guest;
            job.Advance();
            live.Track(stage, 1);
            REQUIRE_FALSE(job.Ready(.5, live.BlocksRepair()));
            guest.Done.push_back(stage);
            guest.Current = stage;
            REQUIRE(live.Finish(stage));
            REQUIRE(job.Ready(0, live.BlocksRepair()));
            REQUIRE(job.Reconcile(guest, extra));
        }
        REQUIRE(job.Remaining.empty());
        REQUIRE_FALSE(LiveQueue::ShouldDefer(true, true, false, Compare(owner, guest, true)));
        guest.Done.push_back(live.Stages.front());
        REQUIRE(guest.Done == Stages{10, 20, 30, 40});
    }
}

TEST_CASE("An itemless pause and extending owner snapshots keep the live tail ordered", "[quest]")
{
    QuestProgress guest{GameId(0, 5), 10, true, false, false, {10}};
    QuestProgress owner{guest.Id, 30, true, false, false, {10, 20, 30}};
    Repair job{owner, Compare(owner, guest, true).Missing};
    job.Before = guest;
    job.Advance();
    guest.Current = 20;
    guest.Done.push_back(20);
    LiveQueue live;
    REQUIRE_FALSE(job.Ready(.25, live.BlocksRepair()));
    live.AfterRepair = LiveQueue::ShouldDefer(true, true, true, {});
    REQUIRE(live.AfterRepair);
    live.Stages = {40, 50};
    live.StopAfter = true;
    REQUIRE_FALSE(live.BlocksRepair());
    owner.Done.push_back(40);
    owner.Current = 40;
    REQUIRE(job.Refresh(owner));
    REQUIRE(job.Refresh(owner));
    REQUIRE(job.Remaining == Stages{30, 40});
    REQUIRE(job.Ready(.25, live.BlocksRepair()));
    Stages extra;
    for (uint16_t stage : {30, 40})
    {
        REQUIRE(job.Reconcile(guest, extra));
        REQUIRE(job.ValidFor(owner, Compare(owner, guest, true)));
        REQUIRE(job.Remaining.front() == stage);
        job.Advance();
        guest.Current = stage;
        guest.Done.push_back(stage);
        REQUIRE(job.Ready(.5, live.BlocksRepair()));
    }
    REQUIRE(job.Reconcile(guest, extra));
    REQUIRE(job.Remaining.empty());
    std::erase_if(live.Stages, [&](uint16_t stage) { return Contains(guest, stage); });
    REQUIRE(live.Stages == Stages{50});
    REQUIRE(live.StopAfter);
    REQUIRE(FinishRun(owner, guest) == Terminal::None);
}

TEST_CASE("Snapshot extensions do not grow manual choices or bypass the automatic budget", "[quest]")
{
    QuestProgress owner{GameId(0, 5), 30, true, false, false, {10, 20, 30}};
    Repair manual{owner, {20}, true, false, true};
    Repair automatic{owner, {20, 30}};
    automatic.Advance();
    owner.Done.insert(owner.Done.end(), {40, 50, 60, 70, 80, 90, 100});
    owner.Current = 100;
    REQUIRE(manual.Refresh(owner));
    REQUIRE(manual.Remaining == Stages{20});
    REQUIRE(automatic.Refresh(owner));
    REQUIRE(automatic.Limited);
    REQUIRE(automatic.Remaining == Stages{30, 40, 50, 60, 70, 80, 90});
    owner.Done.pop_back();
    REQUIRE_FALSE(automatic.Refresh(owner)); // rollback
    owner.Done.push_back(110);
    REQUIRE_FALSE(manual.Refresh(owner)); // branch change
}

TEST_CASE("A missing snapshot or long busy interval cannot swallow a live stage or stop", "[quest]")
{
    LiveQueue live;
    live.AfterRepair = LiveQueue::ShouldDefer(true, false, false, {});
    live.Stages.push_back(40);
    live.StopAfter = true;
    REQUIRE_FALSE(live.ExpireDeferral(59));
    REQUIRE(live.Defer());
    live.Stages.push_back(50);
    live.Track(30, 1);
    REQUIRE_FALSE(live.ExpireDeferral(0));
    REQUIRE(live.ExpireDeferral(1));
    REQUIRE_FALSE(live.AfterRepair);
    REQUIRE(live.BlocksRepair());
    REQUIRE(live.Finish(30));
    REQUIRE(live.Stages == Stages{40, 50});
    REQUIRE(live.StopAfter);
    REQUIRE_FALSE(live.ExpireDeferral(60));
    REQUIRE_FALSE(live.Defer());
}

#include "../client/Services/MemorySession.h"
#include <WorldOwner.h>
#include <WorldStore.h>
#include <Messages/NotifyQuestSync.h>
#include <Messages/WorldMemoryRequest.h>

TEST_CASE("One load, reconnect and owner rollback gate quest epochs and memory together", "[quest][worldmemory]")
{
    MemorySession owner, guest;
    WorldOwner authority;
    WorldMemoryState ledger;
    WorldStore::ClockCheck checks;
    using Result = WorldMemoryState::ClockResult;
    View view;
    NotifyQuestSync reply;
    reply.Data.Kind = QuestSnapshot::Type::Snapshot;
    reply.Data.Quests.push_back({GameId(0, 80), 10, true, false, false, {10}});
    const auto deliver = [&](uint32_t aHello)
    {
        if (View::AcceptGate(guest.QuestNonce(), aHello, reply.Nonce) &&
            authority.CanPublish(1, owner.Active))
            view.Receive(reply.Data);
    };
    const auto join = [](MemorySession& aSession)
    {
        aSession.Reset();
        REQUIRE_FALSE(aSession.QuestNonce());
        aSession.Hello = true;
        REQUIRE_FALSE(aSession.QuestNonce());
        aSession.Snapshot(true, {}, {});
        REQUIRE(aSession.QuestNonce() == aSession.Nonce);
    };
    REQUIRE(ledger.Bind(123));
    REQUIRE(checks.Read({}, ledger, 10, true, 3) == Result::kNormal);
    authority.Join(1);
    join(owner);
    join(guest);
    REQUIRE_FALSE(authority.CanPublish(1, true));
    authority.Confirmed = true;
    reply.Nonce = guest.Nonce;
    reply.Data.Epoch = 1;
    view.Reset(1);
    deliver(guest.Nonce);
    REQUIRE(view.Received);
    authority.Join(3);
    REQUIRE_FALSE(authority.CanPublish(1, true));
    REQUIRE_FALSE(authority.CanPublish(3, true));
    authority.Leave(3);
    REQUIRE_FALSE(authority.CanPublish(1, true));
    authority.Confirmed = true;

    // Load: revoke before discovery. No quest Hello until the new memory reply.
    const uint32_t previous = guest.Nonce;
    REQUIRE_FALSE(guest.QuestNonce(true));
    guest.Reset();
    view.NewSave();
    WorldMemoryRequest loading;
    loading.Kind = WorldMemoryRequest::Type::Loading;
    loading.Nonce = guest.Nonce;
    REQUIRE(loading.Valid());
    guest.Hello = true;
    REQUIRE_FALSE(guest.Accepts(previous, false));
    REQUIRE_FALSE(guest.QuestNonce());
    guest.Snapshot(true, {}, {});
    view.Reset(2);
    deliver(previous);
    REQUIRE_FALSE(view.Received);
    reply.Nonce = guest.Nonce;
    deliver(guest.Nonce); // old quest epoch
    REQUIRE_FALSE(view.Received);
    reply.Data.Epoch = 2;
    deliver(guest.Nonce);
    REQUIRE(view.Received);

    // Disconnect and reconnect to the same save.
    view.Reset();
    join(guest);
    view.Reset(3);
    reply.Data.Epoch = 3;
    deliver(guest.Nonce); // previous connection's reply
    REQUIRE_FALSE(view.Received);
    reply.Nonce = guest.Nonce;
    deliver(guest.Nonce);
    REQUIRE(view.Received);
    Buffer bytes(512);
    Buffer::Writer writer(&bytes);
    reply.SerializeRaw(writer);
    Buffer packet(bytes.GetData(), writer.Size());
    Buffer::Reader reader(&packet);
    NotifyQuestSync decoded;
    decoded.DeserializeRaw(reader);
    REQUIRE(decoded.Nonce == guest.Nonce);
    REQUIRE(decoded.Data == reply.Data);

    // The guest is ahead on one quest and behind on another. Re-check
    // authority, never rewind or publish guest history, and allow safe catch-up.
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("shared-load-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    REQUIRE(fs::create_directory(dir));
    REQUIRE(checks.Read(dir, ledger, 20, false, 3) == Result::kNormal);
    REQUIRE(ledger.RecordDeath({"sample.esp", 42}, ""));
    owner.Reset();
    authority.Confirmed = false;
    view.Reset();
    guest.Snapshot(false, {}, {});
    REQUIRE_FALSE(authority.CanPublish(1, owner.Active));
    owner.Hello = true;
    authority.Confirmed = true;
    REQUIRE(checks.Read(dir, ledger, 12, true, 3) == Result::kUnconfirmed);
    REQUIRE_FALSE(authority.CanPublish(1, !ledger.IsPaused()));
    REQUIRE_FALSE(guest.QuestNonce());
    REQUIRE(checks.Read(dir, ledger, 12.001, false, 3) == Result::kRolledBack);
    REQUIRE_FALSE(ledger.IsDead({"sample.esp", 42}));
    owner.Snapshot(true, {}, {42});
    guest.Snapshot(true, {}, {42});
    REQUIRE(authority.CanPublish(1, owner.Active));
    guest.RollbackNotice = true;
    REQUIRE(guest.QuestNonce() == reply.Nonce);
    view.Reset(4);
    reply.Data.Epoch = 4;
    reply.Data.Quests.push_back({GameId(0, 81), 20, true, false, false, {10, 20}});
    const QuestProgress ahead{GameId(0, 80), 30, true, false, false, {10, 20, 30}};
    const QuestProgress behind{GameId(0, 81), 10, true, false, false, {10}};
    int notices = 0;
    for (int i = 0; i < 4; ++i)
    {
        deliver(guest.Nonce);
        REQUIRE(view.Received);
        REQUIRE_FALSE(AcceptSnapshot(authority.CanPublish(2, guest.Active), view.Epoch, reply.Data));
        if (guest.ConsumeRollbackNotice())
        {
            ++notices;
            for (const auto& local : {ahead, behind})
                if (View::Ahead(view.Find(local.Id), local))
                    view.RollbackAhead.insert(local.Id.BaseId);
            REQUIRE(view.RollbackAhead.size() == 1);
        }
        const auto& earlier = *view.Find(ahead.Id);
        const auto conflict = Compare(earlier, ahead, true);
        REQUIRE(conflict.Type == Kind::Conflict);
        REQUIRE_FALSE(conflict.Automatic());
        REQUIRE(view.Settling(80, conflict.Type, earlier, ahead)); // no individual warning, even after 180 s
        const auto suffix = Compare(*view.Find(behind.Id), behind, true);
        REQUIRE(suffix.Automatic());
        REQUIRE(suffix.Missing == Stages{20});
        view.ActiveSeconds += 90.;
    }
    REQUIRE(notices == 1);
    REQUIRE(View::Ahead(nullptr, ahead)); // save before quest start
    REQUIRE_FALSE(View::Ahead(nullptr, QuestProgress{}));
    REQUIRE_FALSE(View::Ahead(&ahead, ahead));
    QuestProgress noDone{ahead.Id, 30, true, false, false, {10}};
    QuestProgress branch{ahead.Id, 10, true, false, false, {10, 40}};
    REQUIRE(View::Ahead(&branch, noDone));
    REQUIRE(Compare(branch, noDone, true).Type == Kind::Conflict);
    REQUIRE_FALSE(view.Settling(80, Kind::Match, ahead, ahead));
    REQUIRE(view.RollbackAhead.empty());
    join(guest);
    REQUIRE(guest.QuestNonce());
    REQUIRE_FALSE(guest.ConsumeRollbackNotice());
    fs::remove_all(dir);
}

TEST_CASE("Disabled shared quests leave stock chat and save-gated traffic alone", "[quest][worldmemory]")
{
    for (const char* text : {"!quests", "!questfix 1", "!questfix invalid"})
    {
        REQUIRE(Parse(text, false).Type == Command::Action::Chat);
        REQUIRE(Parse(text, true).Type != Command::Action::Chat);
    }
    MemorySession disabled;
    REQUIRE_FALSE(disabled.QuestNonce());
    REQUIRE_FALSE(disabled.Accepts(1, false));
    REQUIRE_FALSE(disabled.Report(42, true, true));
    REQUIRE_FALSE(disabled.RepairAllowed(42, 1, true));
    REQUIRE_FALSE(View::AcceptGate(disabled.QuestNonce(), 0, 0));
}

#include <QuestRelay.h>

TEST_CASE("Live starts, stages, stops and fragment deadlines need no memory or publisher", "[quest][worldmemory]")
{
    for (const char* reason : {"owner loading", "clock check", "write failure", "bad ledger", "enrollment",
                               "plugin mismatch", "unverified owner", "duplicate owner", "no owner"})
    {
        CAPTURE(reason);
        MemorySession owner, guest;
        owner.Reset();
        guest.Reset();
        owner.Hello = guest.Hello = true;
        // A plugin mismatch can affect only one party member. With no
        // owner the memory may be active, but there is no publisher.
        if (std::string_view(reason) == "plugin mismatch" || std::string_view(reason) == "no owner")
            owner.Snapshot(true, {}, {});
        if (std::string_view(reason) == "no owner")
            guest.Snapshot(true, {}, {});
        QuestRelay party;
        for (bool fromOwner : {false, true})
        {
            CAPTURE(fromOwner);
            const auto& sender = fromOwner ? owner : guest;
            const auto& receiver = fromOwner ? guest : owner;
            const GameId id(0, fromOwner ? 42 : 43);
            REQUIRE_FALSE(View::AcceptGate(sender.QuestNonce(), 0, 0));
            REQUIRE(LiveReady(true, true, false, 7, 7));
            REQUIRE(party.Accept(id, 0, true, false));
            REQUIRE(AllowLive(true, true, false, false, true));
            REQUIRE(party.Accept(id, 10, false, false));
            REQUIRE_FALSE(party.Accept(id, 10, false, false));
            REQUIRE(LiveReady(true, true, false, 9, 9));
            REQUIRE(AllowLive(false, false, false, true, true));
            REQUIRE_FALSE(LiveQueue::ShouldDefer(View::AcceptGate(receiver.QuestNonce(), 0, 0), false, false, {}));
            LiveQueue held;
            held.Track(10, 1);
            held.Stages.push_back(20);
            REQUIRE(party.Accept(id, 20, false, false));
            REQUIRE(party.Accept(id, 20, false, true));
            held.StopAfter = true;
            REQUIRE_FALSE(held.ExpireFragments(4.75));
            REQUIRE(held.ExpireFragments(.25));
            REQUIRE(held.Stages == Stages{20});
            REQUIRE(held.StopAfter);
            REQUIRE_FALSE(party.Accept(id, 30, false, false));
        }
    }
    REQUIRE_FALSE(LiveReady(false, true, false, 1, 1));
    REQUIRE_FALSE(LiveReady(true, false, false, 1, 1));
    REQUIRE_FALSE(LiveReady(true, true, true, 1, 1));
    REQUIRE_FALSE(LiveReady(true, true, false, 1, 2));
}

TEST_CASE("Save load reopens stopped and previously relayed stages even during an existing pause", "[quest]")
{
    QuestRelay party;
    const GameId running(0, 42), stopped(0, 43);
    REQUIRE(party.Accept(running, 20, false, false));
    REQUIRE(party.Accept(stopped, 20, false, true));
    REQUIRE_FALSE(party.Accept(running, 20, false, false));
    REQUIRE_FALSE(party.Accept(stopped, 20, false, false));
    party.Reset();
    REQUIRE(party.Accept(running, 20, false, false));
    REQUIRE(party.Accept(stopped, 20, false, false));
    REQUIRE_FALSE(party.Accept(stopped, 20, false, false));
}

#include <HearthfireState.h>

TEST_CASE("One minute and one hour of real play at default timescale both cross the game-minute margin", "[quest][worldmemory][hearthfire]")
{
    namespace fs = std::filesystem;
    using Result = WorldMemoryState::ClockResult;
    const auto dir = fs::temp_directory_path() / ("reload-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    REQUIRE(fs::create_directory(dir));
    for (double seconds : {60., 3600.})
    {
        CAPTURE(seconds);
        WorldMemoryState ledger;
        WorldStore::ClockCheck checks;
        REQUIRE(ledger.Bind(123));
        REQUIRE(checks.Read(dir, ledger, 10., true, 3) == Result::kNormal);
        const WorldMemoryState::Key early{"sample.esp", 42}, recent{"sample.esp", 43};
        REQUIRE(ledger.RecordDeath(early, ""));
        REQUIRE(checks.Read(dir, ledger, 20., false, 3) == Result::kNormal);
        REQUIRE(ledger.RecordDeath(recent, ""));
        HearthfireState plots;
        HearthfirePayload layout{HearthfireKind::State, 0, "Owner", {0x802, 0x307B}, 1};
        REQUIRE(plots.Update("Owner", layout));
        QuestRelay relay;
        const GameId quest(0, 42);
        REQUIRE(relay.Accept(quest, 20, false, false));

        ledger.OwnerLeft();
        relay.Reset(); // Loading, before the new Hello
        const double loaded = 20. - seconds * 20. / 86400.;
        REQUIRE(checks.Read(dir, ledger, float(loaded + 2. * 20. / 86400.), true, 3) == Result::kUnconfirmed);
        REQUIRE(ledger.IsDead(recent));
        REQUIRE(relay.Accept(quest, 20, false, false)); // owner re-reaches stage while checking
        REQUIRE(checks.Read(dir, ledger, float(loaded + 5. * 20. / 86400.), false, 3) == Result::kRolledBack);
        REQUIRE(ledger.IsDead(early));
        REQUIRE_FALSE(ledger.IsDead(recent));
        layout.Built.clear();
        REQUIRE(plots.Update("Owner", layout));
        REQUIRE(plots.Snapshot(0, 1) == layout);

        // The guest's completed stages are comparison data, not a backlog.
        const QuestProgress guest{quest, 30, true, false, false, {10, 20, 30}};
        const QuestProgress owner{quest, 20, true, false, false, {10, 20}};
        REQUIRE(Compare(owner, guest, true).Type == Kind::Conflict);
        REQUIRE(Contains(guest, 20));
        REQUIRE(relay.Accept(quest, 30, false, false)); // owner replays; guest already reached it
        REQUIRE(Contains(guest, 30));
        REQUIRE(relay.Accept(quest, 40, false, false)); // newly reached guest stage
    }
    fs::remove_all(dir);
}

TEST_CASE("Clock and death boundaries are strict game minutes, not wall minutes", "[worldmemory]")
{
    using Result = WorldMemoryState::ClockResult;
    WorldMemoryState ledger;
    const double margin = WorldMemoryState::kMargin;
    REQUIRE(margin == 60. / 86400.);
    REQUIRE(ledger.OwnerClock(1., true) == Result::kNormal);
    REQUIRE(ledger.OwnerClock(2., false) == Result::kNormal);
    REQUIRE(ledger.RecordDeath({"sample.esp", 42}, ""));
    REQUIRE(ledger.OwnerClock(2. - margin, true) == Result::kNormal);
    REQUIRE(ledger.OwnerClock(2. - 2. * margin, true) == Result::kUnconfirmed);
    REQUIRE(ledger.OwnerClock(2. - margin, false) == Result::kNormal);
    REQUIRE(ledger.IsDead({"sample.esp", 42}));
    ledger.RollBackTo(2. - margin);
    REQUIRE(ledger.IsDead({"sample.esp", 42}));
    REQUIRE(ledger.OwnerClock(1. - 2. * margin, true) == Result::kRefused);
}

TEST_CASE("A Pending owner cannot make an Active guest wait for a snapshot", "[worldmemory][quest]")
{
    WorldOwner authority;
    authority.Join(1);
    authority.Confirmed = true;
    WorldPeer owner{12}, guest{15, true};
    REQUIRE(guest.ActiveNonce(true) == 15);
    REQUIRE_FALSE(owner.ActiveNonce(true)); // ledger healthy, missing plugin on owner
    const auto open = [&] { return authority.CanPublish(1, owner.ActiveNonce(true) != 0); };
    REQUIRE_FALSE(open());
    REQUIRE_FALSE(LiveQueue::ShouldDefer(open(), false, false, {}));
    QuestRelay relay;
    REQUIRE(relay.Accept(GameId(0, 42), 10, false, false));
    owner.Granted = true;
    REQUIRE(open());
    REQUIRE_FALSE(owner.ActiveNonce(false)); // global pause wins immediately
    REQUIRE_FALSE(relay.Accept(GameId(0, 42), 10, false, false)); // recheck is not a reload
    owner = WorldPeer{13};
    REQUIRE_FALSE(open()); // a fresh Hello never inherits the old grant
}

TEST_CASE("Pending fragments do not swallow genuine guest progress", "[quest][echo]")
{
    const QuestProgress owner{GameId(0, 42), 20, true, false, false, {10, 20}};
    LiveQueue held;
    held.Track(20, 2);
    REQUIRE(held.BlocksRepair());
    REQUIRE(RepairEcho(true, nullptr, 20));
    REQUIRE(RepairEcho(false, &owner, 20));
    REQUIRE_FALSE(RepairEcho(false, &owner, 30));
    REQUIRE_FALSE(RepairEcho(false, nullptr, 30));
    REQUIRE(held.Finish(20));
    REQUIRE_FALSE(RepairEcho(false, &owner, 30));
}

TEST_CASE("Deferred stages and stop need proof after a reset, not just an open ledger", "[quest][deferred]")
{
    QuestSnapshot loading;
    loading.Kind = QuestSnapshot::Type::OwnerLoading;
    loading.Epoch = 11;
    REQUIRE(loading.Valid());
    Buffer bytes(64);
    Buffer::Writer out(&bytes);
    loading.Serialize(out);
    Buffer::Reader in(&bytes);
    QuestSnapshot received;
    received.Deserialize(in);
    REQUIRE(received == loading);
    LiveQueue queue;
    REQUIRE(queue.Defer());
    queue.Stages = {30};
    queue.StopAfter = true;
    REQUIRE_FALSE(queue.ExpireDeferral(10));
    queue.ResetView(true);
    queue.ResetView(false);
    REQUIRE(queue.AwaitSnapshot);
    REQUIRE(queue.OwnerLoading);
    REQUIRE_FALSE(queue.ExpireDeferral(49));
    const QuestProgress earlier{GameId(0, 42), 10, true, false, false, {10}};
    auto stale = queue;
    REQUIRE(stale.Revalidate(&earlier) == 2);
    REQUIRE(stale.Stages.empty());
    REQUIRE_FALSE(stale.StopAfter);
    REQUIRE_FALSE(stale.AwaitSnapshot);
    auto valid = queue;
    const QuestProgress finished{earlier.Id, 30, false, true, false, {10, 20, 30}};
    REQUIRE(valid.Revalidate(&finished) == 0);
    REQUIRE(valid.Stages == Stages{30});
    REQUIRE(valid.StopAfter);
    REQUIRE_FALSE(valid.OwnerLoading);
    REQUIRE(queue.ExpireDeferral(1));
    REQUIRE(queue.Stages.empty());
    REQUIRE_FALSE(queue.StopAfter);
    LiveQueue pause;
    REQUIRE(pause.Defer());
    pause.Stages = {30};
    pause.StopAfter = true;
    pause.ResetView(false);
    REQUIRE(pause.AwaitSnapshot);
    REQUIRE(pause.ExpireDeferral(60));
    REQUIRE(pause.Stages == Stages{30});
    REQUIRE(pause.StopAfter);
}

TEST_CASE("Stop Start Stage in one batch ends only the previous repeatable run", "[quest][restart]")
{
    for (bool repair : {false, true})
    {
        CAPTURE(repair);
        QuestRelay relay;
        const GameId id(0, 42);
        LiveQueue live;
        live.Track(20, 2);
        if (repair)
        {
            REQUIRE(live.Defer());
            live.Stages.push_back(30);
        }
        REQUIRE(relay.Accept(id, 0, false, true));
        live.StopAfter = true;
        REQUIRE_FALSE(live.TakeStopForRestart(false, false));
        REQUIRE_FALSE(live.TakeStopForRestart(true, true));
        REQUIRE(relay.Accept(id, 0, true, false));
        const bool stopped = live.TakeStopForRestart(true, false);
        REQUIRE(stopped);
        REQUIRE(live.Idle());
        REQUIRE_FALSE(live.AfterRepair);
        REQUIRE_FALSE(live.StopAfter);
        REQUIRE(AllowLive(true, stopped, true, true, false));
        REQUIRE(relay.Accept(id, 20, false, false));
        REQUIRE(AllowLive(false, false, false, true, false));
        REQUIRE_FALSE(live.Finish(20));
        REQUIRE_FALSE(live.TakeStopForRestart(true, false));
    }
}

#include "../client/Services/QuestRestart.h"

TEST_CASE("StageWait cannot consume a repeat start and the following stages", "[quest][restart]")
{
    using Action = PendingRestart::Action;
    for (bool repairing : {false, true})
    {
        LiveQueue prior;
        prior.Track(20, 1);
        if (repairing)
            REQUIRE(prior.Defer());
        prior.StopAfter = true;
        REQUIRE(prior.TakeStopForRestart(true, false));
        PendingRestart next;
        NotifyQuestUpdate update;
        update.Id = GameId(0, 42);
        update.ClientQuestType = 1;
        update.Status = NotifyQuestUpdate::Started;
        update.Stage = 0;
        REQUIRE(next.Push(update));
        update.Status = NotifyQuestUpdate::StageUpdate;
        update.Stage = 20;
        REQUIRE(next.Push(update));
        REQUIRE(next.Advance(false, 1.) == Action::Wait);
        REQUIRE(next.Advance(false, 0.) == Action::Wait);
        REQUIRE(next.Advance(true, .1) == Action::Deliver);
        REQUIRE(next.Updates.size() == 2);
        REQUIRE(next.Updates[0].Status == NotifyQuestUpdate::Started);
        REQUIRE(next.Updates[1] == update);
        REQUIRE(next.Advance(false, 59.) == Action::Discard);
        next.Updates.resize(QuestSnapshot::kMaxStages);
        REQUIRE_FALSE(next.Push(update));
        next = {};
        REQUIRE_FALSE(next.Push(update));
    }
}

TEST_CASE("An owner load invalidates plain scene and fragment tails but not running fragments", "[quest][deferred]")
{
    for (int mask : {1, 2, 3})
    {
        LiveQueue queue;
        queue.Track(20, 1);
        if (mask & 1)
            queue.Stages = {30};
        queue.StopAfter = (mask & 2) != 0;
        queue.ResetView(false);
        REQUIRE_FALSE(queue.AfterRepair);
        REQUIRE_FALSE(queue.AwaitSnapshot);
        queue.ResetView(true);
        REQUIRE(queue.AfterRepair);
        REQUIRE(queue.AwaitSnapshot);
        REQUIRE_FALSE(queue.TakeStopForRestart(true, false));
        REQUIRE(queue.Finish(20));
        REQUIRE_FALSE(queue.ExpireDeferral(59));
        queue.ResetView(false);
        auto timeout = queue;
        REQUIRE(timeout.ExpireDeferral(1));
        REQUIRE(timeout.Stages.empty());
        REQUIRE_FALSE(timeout.StopAfter);
        auto valid = queue;
        const QuestProgress terminal{GameId(0, 42), 30, false, true, false, {10, 20, 30}};
        REQUIRE(valid.Revalidate(&terminal) == 0);
        const QuestProgress earlier{terminal.Id, 10, true, false, false, {10}};
        REQUIRE(queue.Revalidate(&earlier) == (mask == 3 ? 2 : 1));
        REQUIRE(queue.Stages.empty());
        REQUIRE_FALSE(queue.StopAfter);
    }
    LiveQueue fragment;
    fragment.Track(20, 1);
    fragment.ResetView(true);
    REQUIRE_FALSE(fragment.AfterRepair);
    REQUIRE(fragment.Finish(20));
}

TEST_CASE("Solo acceptance needs live activity before a guest starts and replays ordered history", "[quest]")
{
    QuestProgress owner{GameId(0, 42), 20, true, false, false, {10, 20}};
    QuestProgress guest{owner.Id};
    auto diff = Compare(owner, guest, false);
    REQUIRE(diff.Listed());
    REQUIRE_FALSE(diff.Automatic());
    REQUIRE(OnFirstLiveStage(nullptr, guest, false, false) == MissedStart::Stock);
    // Started since the last snapshot: the live stage is the first we hear of it.
    REQUIRE(OnFirstLiveStage(nullptr, guest, false, true) == MissedStart::StartNow);
    REQUIRE(OnFirstLiveStage(nullptr, guest, true, true) == MissedStart::Ignore);
    REQUIRE(OnFirstLiveStage(&owner, guest, true, true) == MissedStart::Ignore);
    guest.Done = {5};
    REQUIRE(OnFirstLiveStage(&owner, guest, false, true) == MissedStart::Ignore);
    guest.Done.clear();
    REQUIRE(OnFirstLiveStage(&owner, guest, false, true) == MissedStart::Queue);
    LiveQueue queue;
    queue.StartOnLive = queue.Defer();
    queue.Stages = {30};
    REQUIRE_FALSE(queue.BlocksRepair());
    Repair job{owner, diff.Missing, false, true};
    REQUIRE(job.ValidFor(owner, diff));
    job.Start = false;
    for (uint16_t stage : {10, 20})
    {
        REQUIRE(job.Remaining.front() == stage);
        job.Advance();
        REQUIRE_FALSE(job.Ready(.25, false));
        REQUIRE(job.Ready(.25, false));
    }
    REQUIRE(job.Remaining.empty());
    REQUIRE(queue.Stages.front() == 30);
    owner.Done.clear();
    owner.Current = 0;
    REQUIRE(Compare(owner, guest, false).Listed());
    REQUIRE(OnFirstLiveStage(&owner, guest, false, true) == MissedStart::Queue);
    owner.Done = {1,2,3,4,5,6,7,8};
    REQUIRE(OnFirstLiveStage(&owner, guest, false, true) == MissedStart::Queue);
    owner.Done.push_back(9);
    REQUIRE(OnFirstLiveStage(&owner, guest, false, true) == MissedStart::TooLong);
    owner.Running = false;
    owner.Completed = true;
    REQUIRE(OnFirstLiveStage(&owner, guest, false, true) == MissedStart::Ignore);
    REQUIRE(FinishedElsewhere(owner, Compare(owner, guest, false)));
    REQUIRE_FALSE(FinishedElsewhere(owner, Compare(owner, guest, true)));
}

TEST_CASE("Updates wait in order for a quest the game has yet to start", "[quest]")
{
    using namespace QuestSync;
    using Action = PendingStart::Action;
    const auto update = [](auto aStatus, uint16_t aStage, uint32_t aId = 5)
    {
        NotifyQuestUpdate result{};
        result.Id = GameId(0, aId);
        result.Status = aStatus;
        result.Stage = aStage;
        return result;
    };

    // The order seen in game: the first stage, the start, the game's own stage 0, then the next stage and a stop.
    PendingStart pending;
    REQUIRE(pending.Push(update(NotifyQuestUpdate::StageUpdate, 10)));
    REQUIRE(pending.Push(update(NotifyQuestUpdate::Started, 10)));
    REQUIRE(pending.Push(update(NotifyQuestUpdate::StageUpdate, 0)));
    REQUIRE(pending.Push(update(NotifyQuestUpdate::StageUpdate, 20)));
    REQUIRE(pending.Push(update(NotifyQuestUpdate::Stopped, 20)));
    REQUIRE_FALSE(pending.Push(update(NotifyQuestUpdate::StageUpdate, 10, 6)));
    REQUIRE(pending.Advance(false, .03) == Action::Wait);
    REQUIRE(pending.Advance(false, .03) == Action::Wait);
    REQUIRE(pending.Advance(true, .03) == Action::Deliver);

    std::vector<std::pair<int, int>> seen;
    for (auto entry : pending.Updates)
        if (PendingStart::Replay(entry))
            seen.emplace_back(static_cast<int>(entry.Status), entry.Stage);
    const int stage = NotifyQuestUpdate::StageUpdate;
    REQUIRE(seen == std::vector<std::pair<int, int>>{{stage, 10}, {stage, 10}, {stage, 0}, {stage, 20}, {NotifyQuestUpdate::Stopped, 20}});

    // A plain start carries nothing else, and a quest that can't start here gives up.
    auto plain = update(NotifyQuestUpdate::Started, 0);
    REQUIRE_FALSE(PendingStart::Replay(plain));
    PendingStart never;
    never.Push(plain);
    double waited = 0.;
    while (never.Advance(false, .25) == Action::Wait)
        waited += .25;
    REQUIRE(waited > 4.);
    REQUIRE(waited < 6.);
}
