#include <TiltedOnlinePCH.h>

#include <Services/QuestService.h>
#include <Services/OverlayService.h>
#include <Services/TransportService.h>
#include <Messages/NotifyQuestSync.h>
#include <Messages/QuestSyncRequest.h>
#include <Actor.h>
#include <Games/ActorExtension.h>
#include <Forms/TESQuest.h>
#include <Forms/TESObjectCELL.h>
#include <Games/TES.h>
#include <Interface/UI.h>
#include <PlayerCharacter.h>
#include <Games/Overrides.h>
#include <string>

namespace
{
using Clock = std::chrono::steady_clock;
using SyncType = QuestSnapshot::Type;

const char* Busy(TESQuest* apQuest = nullptr) noexcept
{
    auto* pPlayer = PlayerCharacter::Get();
    auto* pUI = UI::Get();
    if (!pPlayer || !pPlayer->parentCell || !pUI || pUI->GetMenuOpen(BSFixedString("Loading Menu")) ||
        pUI->GetMenuOpen(BSFixedString("Main Menu")))
        return "game loading";
    if (pUI->GetMenuOpen(BSFixedString("Dialogue Menu")))
        return "in dialogue";
    if (pPlayer->IsInCombat())
        return "in combat";
    if (pUI->numPausesGame)
        return "game paused";
    if (apQuest)
        for (BGSScene* pScene : apQuest->scenes)
            if (pScene && pScene->isPlaying)
                return "quest scene playing";
    return nullptr;
}

std::string Numbers(const QuestSync::Stages& acStages)
{
    std::string text;
    for (uint16_t stage : acStages)
        text += fmt::format("{}{}", text.empty() ? "" : ", ", stage);
    return text.empty() ? "none" : text;
}

const char* Label(QuestSync::Kind aType)
{
    if (aType == QuestSync::Kind::Behind)
        return "behind";
    return aType == QuestSync::Kind::Gap ? "gap" : "conflict";
}
} // namespace

std::string QuestService::QuestName(TESQuest* apQuest)
{
    const char* pName = apQuest->fullName.value.AsAscii();
    if (!pName || !*pName)
        pName = apQuest->idName.AsAscii();
    return pName && *pName ? std::string(pName) : fmt::format("Quest {:X}", apQuest->formID);
}

QuestProgress QuestService::ReadProgress(TESQuest* apQuest, GameId aId) noexcept
{
    QuestProgress state;
    state.Id = aId;
    state.Current = apQuest->currentStage;
    state.Running = !apQuest->IsStopped();
    state.Completed = Finished(apQuest) && (apQuest->flags & TESQuest::Completed);
    state.Failed = (apQuest->flags & TESQuest::Failed) != 0;
    for (TESQuest::Stage* pStage : apQuest->stages)
    {
        // Current == 0 is also the initial value. Never manufacture a done stage from it.
        if (pStage && apQuest->IsStageDone(pStage->stageIndex))
            state.Done.push_back(pStage->stageIndex);
    }
    return state;
}

TESQuest* QuestService::Resolve(GameId aId) noexcept
{
    const uint32_t id = m_world.GetModSystem().GetGameId(aId);
    auto* pQuest = id ? Cast<TESQuest>(TESForm::GetById(id)) : nullptr;
    GameId check{};
    return Eligible(pQuest) && m_world.GetModSystem().GetServerModId(id, check) && check == aId ? pQuest : nullptr;
}

QuestSync::Difference QuestService::Compare(TESQuest* apQuest, const QuestSync::Listing& acEntry) noexcept
{
    const bool stopped = m_stopped.contains(apQuest->formID);
    auto diff = QuestSync::Compare(acEntry.Owner, acEntry.Local, stopped || apQuest->alreadyRun);
    if (diff.Listed() && (stopped || (acEntry.Local.Running && !apQuest->IsEnabled())))
        diff.Type = QuestSync::Kind::Conflict;
    return diff;
}

bool QuestService::Eligible(TESQuest* apQuest) const noexcept
{
    return apQuest && !IsNonSyncableQuest(apQuest) &&
           (m_world.GetServerSettings().SyncMiscQuests ||
            (apQuest->type != TESQuest::Type::None && apQuest->type != TESQuest::Type::Miscellaneous));
}

BSTEventResult QuestService::OnEvent(const TESLoadGameEvent*, const EventDispatcher<TESLoadGameEvent>*)
{
    ++m_session;
    m_loaded = true;
    return BSTEventResult::kOk;
}

void QuestService::ResetView(uint32_t aEpoch, bool aPublisher, bool aOwnerLoading) noexcept
{
    if (aOwnerLoading && !m_restarts.empty())
    {
        spdlog::info("[QuestSync] discarding {} pending restarts on owner load", m_restarts.size());
        m_restarts.clear();
    }
    if (aOwnerLoading)
        m_starts.clear();
    for (auto it = m_heldStages.begin(); it != m_heldStages.end(); ++it)
        it.value().ResetView(aOwnerLoading);
    if (m_repairId)
        spdlog::info("[QuestSync] cancelling quest={:X} on view reset; waiting for fresh snapshot", m_repairId);
    m_view.Reset(aEpoch, aPublisher);
    m_job = {};
    m_repairId = 0;
    m_list.clear();
    m_confirmation = {};
    m_unplayed = 0;
}

void QuestService::LeaveSync() noexcept
{
    ++m_session;
    m_restarts.clear();
    m_starts.clear();
    m_remoteStarts.clear();
    ResetView();
    m_readySince = {};
    m_applied = m_unsafe = 0;
    m_questNonce = 0;
    if (!m_shared)
        m_heldStages.clear();
    else
        for (auto it = m_heldStages.begin(); it != m_heldStages.end(); ++it)
            it.value().Detached = true;
}

void QuestService::OnSync(const NotifyQuestSync& acMessage) noexcept
{
    const auto& data = acMessage.Data;
    if (!m_shared || m_loaded || !m_world.GetPartyService().IsInParty() || !data.Valid())
        return;

    if (data.Kind == SyncType::Pause || data.Kind == SyncType::OwnerLoading)
    {
        ResetView(0, false, data.Kind == SyncType::OwnerLoading);
        return;
    }
    if (!QuestSync::View::AcceptGate(m_world.GetWorldMemoryService().QuestNonce(), m_questNonce, acMessage.Nonce))
        return;
    if (data.Kind == SyncType::Reset || data.Kind == SyncType::Publish)
    {
        ResetView(data.Epoch, data.Kind == SyncType::Publish);
        m_nextSnapshot = {};
    }
    else if (data.Kind == SyncType::Snapshot && !m_world.GetPartyService().IsLeader())
    {
        if (!QuestSync::AcceptSnapshot(true, m_view.Epoch, data) || m_view.Publisher)
            return;
        m_view.Receive(data);
        for (auto it = m_heldStages.begin(); it != m_heldStages.end(); ++it)
        {
            if (!it->second.AwaitSnapshot)
                continue;
            GameId id{};
            const auto* owner = m_world.GetModSystem().GetServerModId(it->first, id) &&
                                m_world.GetModSystem().GetGameId(id) == it->first ? m_view.Find(id) : nullptr;
            const size_t dropped = it.value().Revalidate(owner);
            if (dropped)
                spdlog::info("[QuestSync] discarded {} stale deferred updates quest={:X} after view reset", dropped, it->first);
        }
        m_unplayed = 0;
    }
}

// Only a different save closes the live relay. Quests often advance while a door's
// loading screen is up, and nothing resends a stage that is dropped here.
bool QuestService::LiveReady(uint32_t aSession) const noexcept
{
    return QuestSync::LiveReady(m_world.GetTransport().IsOnline(), m_world.GetPartyService().IsInParty(), m_loaded, aSession, m_session.load());
}

bool QuestService::UpdateShared(double aDelta) noexcept
{
    if (m_loaded.exchange(false))
    {
        // A different save is a hard boundary, unlike a transport interruption.
        LeaveSync();
        m_heldStages.clear();
        m_stopped.clear();
        m_failedStarts.clear();
        m_observed.clear();
        m_view.NewSave();
        m_inherited.clear();
        m_lastUnplayed = 0;
        m_repaired.clear();
        m_failedStages.clear();
    }

    auto& transport = m_world.GetTransport();
    auto& party = m_world.GetPartyService();
    // Loading screens pause the clocks and queues below, not the relay itself.
    auto* pPlayer = PlayerCharacter::Get();
    auto* pUI = UI::Get();
    if (!LiveReady(m_session.load()) || !pPlayer || !pPlayer->parentCell || !pUI || pUI->GetMenuOpen(BSFixedString("Loading Menu")) ||
        pUI->GetMenuOpen(BSFixedString("Main Menu")))
    {
        m_readySince = {};
        return false;
    }

    // Always tick live queues, including during identity and storage failures.
    m_frameSeconds = pUI->numPausesGame ? 0. : std::clamp(aDelta, 0., 0.25);
    const uint32_t nonce = m_world.GetWorldMemoryService().QuestNonce();
    if (m_questNonce != nonce)
    {
        // Revoke historical work without invalidating queued live events,
        // detaching held stages or incrementing the game session.
        ResetView();
        m_questNonce = 0;
        m_applied = m_unsafe = 0;
        if (nonce)
        {
            QuestSyncRequest hello;
            hello.Data.Kind = SyncType::Hello;
            hello.Data.Epoch = nonce;
            if (transport.Send(hello))
                m_questNonce = nonce;
        }
    }
    if (!QuestReady())
        return true;

    m_view.ActiveSeconds += m_frameSeconds;
    const auto now = Clock::now();
    if (m_readySince == Clock::time_point{})
        m_readySince = now;
    if (now - m_readySince < std::chrono::seconds(2))
        return true; // Delay snapshots, not live fragment timeouts.

    if (m_view.Publisher && party.IsLeader() && party.GetPartyMembers().size() > 1 && now >= m_nextSnapshot)
    {
        Publish();
        m_nextSnapshot = now + std::chrono::seconds(30);
    }
    else if (!m_view.Publisher && !party.IsLeader() && m_view.Epoch)
    {
        if (m_view.Received && !Busy())
        {
            if (m_world.GetWorldMemoryService().ConsumeRollbackNotice())
                SummarizeRollback();
            CatchUp();
        }

        if ((m_applied || m_unsafe) && !m_repairId)
        {
            QuestSyncRequest report;
            report.Data.Kind = SyncType::Report;
            report.Data.Epoch = m_view.Epoch;
            report.Data.Applied = m_applied;
            report.Data.Unsafe = m_unsafe;
            if (transport.Send(report))
            {
                m_applied = m_unsafe = 0;
            }
        }
    }
    return true;
}

void QuestService::Publish() noexcept
{
    QuestSyncRequest request;
    auto& data = request.Data;
    data.Kind = SyncType::Snapshot;
    data.Epoch = m_view.Epoch;
    for (TESQuest* pQuest : ModManager::Get()->quests)
    {
        GameId id{};
        if (!Eligible(pQuest) || !m_world.GetModSystem().GetServerModId(pQuest->formID, id) ||
            m_world.GetModSystem().GetGameId(id) != pQuest->formID)
            continue;

        auto state = ReadProgress(pQuest, id);
        if (!state.Running && !state.Completed && !state.Failed && state.Done.empty() && !pQuest->alreadyRun)
            continue;

        // The engine list is sorted, not chronological. Events since load form a known suffix.
        const auto it = m_observed.find(pQuest->formID);
        if (it != m_observed.end())
        {
            for (uint16_t stage : it->second)
            {
                auto found = std::find(state.Done.begin(), state.Done.end(), stage);
                if (found != state.Done.end())
                    std::rotate(found, found + 1, state.Done.end());
            }
        }
        data.Quests.push_back(std::move(state));
    }
    if (!data.Valid())
    {
        spdlog::warn("[QuestSync] skipped invalid or oversized owner snapshot ({} quests)", data.Quests.size());
        return;
    }
    m_world.GetTransport().Send(request);
}

void QuestService::Reply(const std::string& acMessage) noexcept
{
    spdlog::info("[QuestSync] {}", acMessage);
    m_world.GetOverlayService().SendSystemMessage(acMessage);
}

void QuestService::Review(TESQuest* apQuest, const QuestSync::Difference& acDiff, const char* acReason) noexcept
{
    if (!m_view.Warned.insert(apQuest->formID).second)
        return;

    ++m_unsafe;
    spdlog::warn("[QuestSync] review quest={:X} missing=[{}] reason={}", apQuest->formID, Numbers(acDiff.Missing), acReason);
    Reply(fmt::format("{}: {}. Use !quests to review.", QuestName(apQuest), acReason));
}

void QuestService::SummarizeRollback() noexcept
{
    // Include quests absent from the owner's complete snapshot, not just
    // quests the owner already had at the earlier save. Read only; the
    // guest never publishes its progress back to the rolled-back owner.
    Map<GameId, const QuestProgress*> targets;
    for (const auto& owner : m_view.Targets)
        targets.emplace(owner.Id, &owner);
    m_view.RollbackAhead.clear();
    for (TESQuest* pQuest : ModManager::Get()->quests)
    {
        GameId id{};
        if (!Eligible(pQuest) || !m_world.GetModSystem().GetServerModId(pQuest->formID, id) ||
            m_world.GetModSystem().GetGameId(id) != pQuest->formID)
            continue;
        const auto it = targets.find(id);
        const auto* pOwner = it == targets.end() ? nullptr : it->second;
        if (QuestSync::View::Ahead(pOwner, ReadProgress(pQuest, id)))
            m_view.RollbackAhead.insert(pQuest->formID);
    }
    const size_t count = m_view.RollbackAhead.size();
    if (!count)
        return;
    Reply(fmt::format("Owner rolled back. You're ahead on {} quest{}. Loading a matching save is optional.",
                      count, count == 1 ? "" : "s"));
}

void QuestService::CatchUp() noexcept
{
    using namespace QuestSync;
    if (m_repairId)
    {
        AdvanceRepair();
        return;
    }

    for (size_t i = 0; i < 24 && m_view.Cursor < m_view.Targets.size(); ++i)
    {
        const auto& owner = m_view.Targets[m_view.Cursor++];
        auto* pQuest = Resolve(owner.Id);
        if (!pQuest || m_heldStages.contains(pQuest->formID) || m_restarts.contains(pQuest->formID) || m_starts.contains(pQuest->formID))
            continue;
        const auto local = ReadProgress(pQuest, owner.Id);
        const auto diff = Compare(pQuest, {owner, local});
        if (m_view.Settling(pQuest->formID, diff.Type, owner, local))
            continue;
        if (diff.Type == Kind::Unplayed)
            ++m_unplayed;
        if (!diff.Listed() || diff.NeverStarted)
            continue;
        if (!diff.Automatic())
        {
            Review(pQuest, diff, diff.Type == Kind::Behind ? "manual catch-up available" : Label(diff.Type));
            continue;
        }
        if (BeginAutomatic(pQuest, {owner, local}, diff))
            return;
    }
    if (m_view.Cursor == m_view.Targets.size() && m_unplayed != m_lastUnplayed)
    {
        spdlog::info("[QuestSync] skipped {} inactive owner quests never played here", m_unplayed);
        m_lastUnplayed = m_unplayed;
    }
}

bool QuestService::BeginAutomatic(TESQuest* apQuest, const QuestSync::Listing& acEntry, const QuestSync::Difference& acDiff) noexcept
{
    if (m_repairId || Busy(apQuest) || !acDiff.Automatic())
        return false;
    const auto attempts = m_repaired.find(apQuest->formID);
    const auto failed = m_failedStages.find(apQuest->formID);
    if ((attempts != m_repaired.end() && attempts->second.contains(acDiff.Missing.front())) ||
        (failed != m_failedStages.end() && failed->second.contains(acDiff.Missing.front())))
    {
        Review(apQuest, acDiff, "stage already attempted");
        return false;
    }
    m_repairId = apQuest->formID;
    m_job = {acEntry.Owner, acDiff.Missing};
    m_job.Before = acEntry.Local;
    return true;
}

// Also covers a snapshot already scanned while this quest was busy or
// waiting on an earlier live fragment. Do not wait another snapshot cycle.
bool QuestService::WaitForCatchUp(TESQuest* apQuest, HeldStages& aHeld) noexcept
{
    if (aHeld.AwaitSnapshot || !QuestReady())
        return true;
    if (m_world.GetPartyService().IsLeader())
        return aHeld.StartOnLive;
    if (!m_view.Received || m_repairId == apQuest->formID)
        return true;

    GameId id{};
    if (!m_world.GetModSystem().GetServerModId(apQuest->formID, id))
        return aHeld.StartOnLive;
    const auto* pOwner = m_view.Find(id);
    if (!pOwner || Resolve(id) != apQuest)
        return aHeld.StartOnLive;
    const QuestSync::Listing entry{*pOwner, ReadProgress(apQuest, id)};
    const auto diff = Compare(apQuest, entry);
    if (aHeld.StartOnLive)
    {
        if (entry.Local.Running)
            aHeld.StartOnLive = false;
        else
        {
            if (m_repairId || Busy(apQuest))
                return true;
            const auto first = QuestSync::OnFirstLiveStage(pOwner, entry.Local, !diff.NeverStarted, true);
            if (first != QuestSync::MissedStart::Queue || aHeld.Stages.empty())
            {
                aHeld = {};
                if (first == QuestSync::MissedStart::TooLong)
                    Review(apQuest, diff, "more than eight stages behind; start manually");
                // The owner finished it while this player was busy. Never start a finished run, but name what was missed.
                else if (!pOwner->Running || pOwner->Completed || pOwner->Failed)
                    Review(apQuest, diff, "finished by the world owner before it could start here");
                return true;
            }
            m_repairId = apQuest->formID;
            m_job = {*pOwner, diff.Missing, false, true};
            m_job.Before = entry.Local;
            return true;
        }
    }
    if (!diff.Automatic())
        return false;
    if (m_repairId || Busy(apQuest) || aHeld.BlocksRepair())
        return true;
    return BeginAutomatic(apQuest, entry, diff);
}

void QuestService::HandleCommand(QuestSync::Command aCommand) noexcept
{
    using namespace QuestSync;
    using Action = Command::Action;
    spdlog::info("[QuestSync] local command action={} entry={} stage={}", static_cast<int>(aCommand.Type), aCommand.Number,
                 aCommand.Stage ? std::to_string(*aCommand.Stage) : "all");
    if (aCommand.Type != Action::Confirm)
        m_confirmation = {};
    if (aCommand.Type == Action::Invalid)
        return Reply("Use !quests, !questfix N, or !questfix N STAGE.");
    const auto& party = m_world.GetPartyService();
    if (!m_shared || !m_world.GetTransport().IsOnline() || !party.IsInParty() || party.IsLeader() || m_view.Publisher)
        return Reply("Quest commands require a guest in the shared owner's party.");
    if (!QuestReady() || !m_view.Received)
        return Reply("Waiting for the owner's quest snapshot.");
    if (const char* reason = Busy())
        return Reply(fmt::format("Quest sync busy: {}.", reason));

    if (aCommand.Type == Action::List)
    {
        m_list.clear();
        size_t finishedElsewhere = 0;
        for (const auto& owner : m_view.Targets)
        {
            auto* pQuest = Resolve(owner.Id);
            if (!pQuest)
                continue;
            Listing entry{owner, ReadProgress(pQuest, owner.Id)};
            const auto diff = Compare(pQuest, entry);
            if (FinishedElsewhere(owner, diff))
                ++finishedElsewhere;
            if (!diff.Listed())
                continue;
            m_list.push_back(std::move(entry));
            const bool settling = diff.Type == Kind::Conflict && !m_view.Warned.contains(pQuest->formID) &&
                                  !m_view.RollbackAhead.contains(pQuest->formID);
            Reply(fmt::format("{}. {} ({}) missing: {}", m_list.size(), QuestName(pQuest),
                              settling ? "conflict, settling" : Label(diff.Type), Numbers(diff.Missing)));
        }
        if (m_list.empty())
            Reply("No active quest differences.");
        else
            Reply("!questfix N or !questfix N STAGE. Gaps need confirmation. Conflicts cannot be replayed.");
        Reply(fmt::format("Finished by the owner but never played here: {}.", finishedElsewhere));
        return;
    }

    if (!aCommand.Number || aCommand.Number > m_list.size())
        return Reply("Unknown quest number. Run !quests first.");
    if (m_repairId)
        return Reply("Quest sync busy: another repair is running.");
    const auto& listed = m_list[aCommand.Number - 1];
    const auto* pOwner = m_view.Find(listed.Owner.Id);
    auto* pQuest = Resolve(listed.Owner.Id);
    if (!pQuest || !pOwner)
        return Reply("Quest no longer available. Run !quests again.");
    if (const char* reason = Busy(pQuest))
        return Reply(fmt::format("Quest sync busy: {}.", reason));
    if (m_heldStages.contains(pQuest->formID) || m_restarts.contains(pQuest->formID))
        return Reply("Quest sync busy: waiting for a live update or fragment.");

    const Listing now{*pOwner, ReadProgress(pQuest, pOwner->Id)};
    const auto diff = Compare(pQuest, now);
    Stages stages;
    const bool single = aCommand.Stage.has_value() || m_confirmation.Stage.has_value();
    const auto choice = Select(aCommand, listed, now, diff, m_confirmation, stages);
    if (choice == Choice::Refuse)
        return Reply("Not confirmed, conflicting, changed, or not missing here. Check !quests.");
    if (choice == Choice::Ask)
        return Reply(fmt::format("{}: run {}? Earlier scripts may move NPCs or restart scenes. Confirm: !questfix {} yes",
                                 QuestName(pQuest), Numbers(stages), aCommand.Number));

    Reply(fmt::format("{}: queued stages {}.", QuestName(pQuest), Numbers(stages)));
    m_repairId = pQuest->formID;
    m_job = {*pOwner, std::move(stages), true, diff.NeverStarted, single};
    m_job.Before = now.Local;
    m_job.ConfirmedGap = diff.Type == Kind::Gap;
}

void QuestService::AdvanceRepair() noexcept
{
    using namespace QuestSync;
    const uint32_t id = m_repairId;
    const auto* pOwner = m_view.Find(m_job.Owner.Id);
    auto* pQuest = Resolve(m_job.Owner.Id);
    const auto end = [this]()
    {
        m_job = {};
        m_repairId = 0;
    };
    if (!pQuest || pQuest->formID != id || !pOwner || !m_job.Refresh(*pOwner))
    {
        spdlog::info("[QuestSync] cancelled quest={:X} owner progress changed or unavailable", id);
        if (m_job.Manual)
            Reply("Quest changed. Check !quests again.");
        return end();
    }
    // OnUpdate drains live queues (including the five-second deadline) even
    // during dialogue or combat. Never force a historical stage through a scene.
    auto held = m_heldStages.find(id);
    if (!m_job.Ready(m_frameSeconds, held != m_heldStages.end() && held->second.BlocksRepair()))
        return;
    if (Busy(pQuest))
    {
        m_job.SceneSeconds += m_frameSeconds;
        if (m_job.SceneSeconds < 120.)
            return;
        spdlog::warn("[QuestSync] deferred quest={:X} scene still busy after 120s", id);
        if (m_job.Manual)
            Reply(fmt::format("{}: still busy. Check !quests later.", QuestName(pQuest)));
        return end();
    }

    const auto local = ReadProgress(pQuest, pOwner->Id);
    const auto diff = Compare(pQuest, {*pOwner, local});
    const auto abortRepair = [&](const char* acReason)
    {
        spdlog::warn("[QuestSync] interrupted quest={:X} reason={}", id, acReason);
        if (m_job.Manual)
            Reply(fmt::format("{}: {}. Check !quests.", QuestName(pQuest), acReason));
        else if (!m_view.Settling(id, diff.Type, *pOwner, local))
            Review(pQuest, diff, acReason);
        end();
    };
    if (m_loaded)
        return end();
    if (m_job.Last && !Contains(local, *m_job.Last))
        return abortRepair("stage not marked done by the game");

    const auto startRun = [&]()
    {
        if (held != m_heldStages.end())
            held.value().StartOnLive = false;
        BeginRun(pQuest);
        m_job.Start = m_job.Starting = false;
        m_job.SceneSeconds = 0.;
        m_job.Before = local;
        if (!local.Done.empty())
            Reply(fmt::format("{}: game ran initial stages {}.", QuestName(pQuest), Numbers(local.Done)));
        // The quest may set its own initial stages while starting. Their
        // callbacks are queued on the runner just like ScriptSetStage's.
        for (uint16_t initial : local.Done)
        {
            m_repaired[id].insert(initial);
            const uint32_t items = pQuest->GetStageItemCount(initial);
            if (items)
                m_heldStages[id].Track(initial, items);
        }
        std::erase_if(m_job.Remaining, [&](uint16_t stage) { return Contains(local, stage); });
        m_job.Pause = .5;
        spdlog::info("[QuestSync] catch-up start quest={:X} epoch={}", id, m_view.Epoch);
    };
    if (m_job.Starting)
    {
        // The game starts a quest a few frames after it is asked to.
        if (pQuest->IsEnabled() && !Finished(pQuest))
            return startRun();
        m_job.SceneSeconds += m_frameSeconds;
        if (m_job.SceneSeconds < 5.)
            return;
        if (held != m_heldStages.end())
            held.value().StartOnLive = false;
        m_failedStarts.insert(id);
        return abortRepair("game did not start quest");
    }

    Stages extra;
    const bool compatible = m_job.Reconcile(local, extra);
    if (!extra.empty())
    {
        spdlog::info("[QuestSync] game advanced quest={:X} extra=[{}] compatible={}", id, Numbers(extra), compatible);
        if (m_job.Manual)
            Reply(fmt::format("{}: game also ran stages {}.", QuestName(pQuest), Numbers(extra)));
        for (uint16_t stage : extra)
            if (Contains(*pOwner, stage))
                m_repaired[id].insert(stage);
    }
    if (!compatible)
        return abortRepair("local progress changed");

    ScopedQuestOverride guard;
    if (!m_job.Start && m_job.Remaining.empty())
    {
        // Do not close over an unselected tail, including newer live stages.
        const bool partial = (m_job.Manual || m_job.Limited) && !diff.Missing.empty();
        if (!partial)
        {
            const auto action = FinishRun(*pOwner, local);
            if (action == Terminal::Conflict)
                return abortRepair("quest status or progress differs");
            if (action == Terminal::Complete)
            {
                if (!pQuest->IsEnabled() || m_stopped.contains(id))
                    return abortRepair("quest stopped before completion");
                pQuest->SetCompleted(false);
                m_inherited.erase(id); // This completion was explicitly requested for this run.
                spdlog::info("[QuestSync] complete quest={:X} epoch={}", id, m_view.Epoch);
                if (!Finished(pQuest))
                    return abortRepair("game did not confirm completion");
                m_job.Pause = .5;
                return;
            }
            if (action == Terminal::Stop)
            {
                if (held != m_heldStages.end() && !held->second.Stages.empty())
                {
                    // A newer live stage must drain before this snapshot stop.
                    held.value().StopAfter = true;
                    return end();
                }
                StopQuest(id);
                m_stopped.insert(id);
                spdlog::info("[QuestSync] stop quest={:X} epoch={}", id, m_view.Epoch);
                if (!pQuest->IsStopped())
                    return abortRepair("game did not confirm stop");
            }
        }
        if (m_view.Notified.insert(id).second || m_job.Manual)
            Reply(fmt::format("{}: {}.", QuestName(pQuest), m_job.Single ? "selected stage applied" :
                              (partial ? "selected stages applied" : "caught up")));
        return end();
    }

    if (!m_job.ValidFor(*pOwner, diff) || !diff.Listed())
        return abortRepair("local progress changed");
    if (m_job.Start)
    {
        if (!m_job.Manual)
        {
            if (held == m_heldStages.end() || !held->second.StartOnLive)
                return end();
            if (OnFirstLiveStage(pOwner, local, !diff.NeverStarted, true) != MissedStart::Queue)
                return abortRepair("owner progress changed before start");
        }
        bool success = false;
        pQuest->EnsureQuestStarted(success, false);
        m_job.Starting = true; // ask once, then wait for it above
        m_job.SceneSeconds = 0.;
        return;
    }

    const uint16_t stage = m_job.Remaining.front();
    if (!Contains(*pOwner, stage) || pQuest->IsStageReached(stage) || !pQuest->IsEnabled() || local.Failed ||
        (local.Completed && !pOwner->Completed))
        return abortRepair("stage not safe to replay");
    bool defined = false;
    for (TESQuest::Stage* pStage : pQuest->stages)
        if (pStage && pStage->stageIndex == stage)
            defined = true;
    if (!defined)
        return abortRepair("unknown quest stage");

    auto& attempts = m_repaired[id];
    if (!m_job.Manual && (attempts.contains(stage) || m_failedStages[id].contains(stage)))
        return abortRepair("stage already attempted");
    const uint32_t items = pQuest->GetStageItemCount(stage);
    const bool reached = pQuest->ScriptSetStage(stage);
    spdlog::info("[QuestSync] repair quest={:X} stage={} from={} owner={} epoch={} manual={} items={} reached={}",
                 id, stage, local.Current, pOwner->Current, m_view.Epoch, m_job.Manual, items, reached);
    if (!reached)
    {
        m_failedStages[id].insert(stage);
        return abortRepair("game did not accept stage");
    }
    attempts.insert(stage);
    if (items)
        m_heldStages[id].Track(stage, items);
    ++m_applied;
    m_job.Before = local;
    m_job.Advance();
}
