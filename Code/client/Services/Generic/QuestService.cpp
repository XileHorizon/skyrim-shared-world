#include <TiltedOnlinePCH.h>

#include <Events/ConnectedEvent.h>
#include <Events/DisconnectedEvent.h>
#include <Events/PartyLeftEvent.h>
#include <Events/UpdateEvent.h>

#include <Services/QuestService.h>
#include <Services/ImguiService.h>
#include <Services/OverlayService.h>
#include <Services/TransportService.h>

#include <OverlayApp.hpp>

#include <PlayerCharacter.h>
#include <Forms/TESQuest.h>
#include <Games/TES.h>
#include <Games/Overrides.h>

#include <Events/EventDispatcher.h>

#include <Messages/NotifyQuestSync.h>
#include <Messages/RequestQuestUpdate.h>
#include <Messages/NotifyQuestUpdate.h>

static TESQuest* FindQuestByNameId(const String& name)
{
    auto& questRegistry = ModManager::Get()->quests;
    auto it = std::find_if(questRegistry.begin(), questRegistry.end(), [name](auto* it) { return std::strcmp(it->idName.AsAscii(), name.c_str()); });

    return it != questRegistry.end() ? *it : nullptr;
}

using HeldStages = QuestService::HeldStages;

static bool IsCheckedByPlayingScene(TESQuest* apQuest, uint16_t aStage) noexcept;
static void ApplyHeldStages(TESQuest* apQuest, HeldStages& aHeld, size_t aCount) noexcept;
static void ReleaseStagesForWaitingPhases(TESQuest* apQuest, HeldStages& aHeld, bool aSingle = false) noexcept;
static void ReleaseUncheckedStages(TESQuest* apQuest, HeldStages& aHeld) noexcept;

QuestService::QuestService(World& aWorld, entt::dispatcher& aDispatcher)
    : m_world(aWorld)
{
    m_syncConnection = aDispatcher.sink<NotifyQuestSync>().connect<&QuestService::OnSync>(this);
    m_joinedConnection = aDispatcher.sink<ConnectedEvent>().connect<&QuestService::OnConnected>(this);
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&QuestService::OnUpdate>(this);
    m_disconnectedConnection = aDispatcher.sink<DisconnectedEvent>().connect<&QuestService::OnDisconnected>(this);
    m_leftConnection = aDispatcher.sink<PartyLeftEvent>().connect<&QuestService::OnPartyLeft>(this);
    m_questUpdateConnection = aDispatcher.sink<NotifyQuestUpdate>().connect<&QuestService::OnQuestUpdate>(this);

    // Game events:
    // Starts, stops and stages are sent from TESQuestStartStopEvent and TESQuestStageEvent, which fire while the quest
    // changes. Outside a party they only prompt the overlay.
    // Stage item events acknowledge individual fragments; not every conditional entry must run.
    // The scene, scene action, phase and dialogue line events are only logged, to follow scenes when debugging held
    // stages. OnUpdate explains why they can't trigger the release of held stages.

    auto* pEventList = EventDispatcherManager::Get();
    pEventList->loadGameEvent.RegisterSink(this);
    pEventList->questStartStopEvent.RegisterSink(this);
    pEventList->questStageEvent.RegisterSink(this);
    pEventList->questStageItemDoneEvent.RegisterSink(this);
    pEventList->sceneEvent.RegisterSink(this);
    pEventList->sceneActionEvent.RegisterSink(this);
    pEventList->scenePhaseEvent.RegisterSink(this);
    pEventList->topicInfoEvent.RegisterSink(this);
}

void QuestService::OnConnected(const ConnectedEvent&) noexcept
{
    m_shared = m_world.GetServerSettings().SharedQuests;
    if (!m_shared)
    {
        m_heldStages.clear();
        m_restarts.clear();
        m_starts.clear();
        m_remoteStarts.clear();
        m_observed.clear();
        m_stopped.clear();
        m_failedStarts.clear();
        m_view.NewSave();
        m_inherited.clear();
        m_repaired.clear();
        m_failedStages.clear();
    }
}

bool QuestService::Finished(TESQuest* apQuest) noexcept
{
    if (!(apQuest->flags & TESQuest::Completed) || apQuest->IsStopped())
        m_inherited.erase(apQuest->formID);
    return (apQuest->flags & TESQuest::Failed) ||
           ((apQuest->flags & TESQuest::Completed) && !m_inherited.contains(apQuest->formID));
}

void QuestService::BeginRun(TESQuest* apQuest) noexcept
{
    const uint32_t id = apQuest->formID;
    m_stopped.erase(id);
    m_failedStarts.erase(id);
    m_restarts.erase(id);
    m_observed.erase(id);
    m_repaired.erase(id);
    m_failedStages.erase(id);
    m_view.Conflicts.erase(id);
    m_view.RollbackAhead.erase(id);
    m_view.Warned.erase(id);
    m_view.Notified.erase(id);
    m_inherited.erase(id);
    if (QuestSync::InheritedCompletion(apQuest->flags & TESQuest::RunOnce, !apQuest->IsStopped(),
                                       apQuest->flags & TESQuest::Completed, apQuest->flags & TESQuest::Failed))
    {
        m_inherited.insert(id);
        spdlog::info("[QuestSync] explicit repeat start quest={:X} inherited Completed", id);
    }
}

// True once the quest runs. Otherwise the update waits in m_starts until it does.
bool QuestService::StartRemote(TESQuest* apQuest, const NotifyQuestUpdate& acUpdate) noexcept
{
    ScopedQuestOverride guard;
    bool success = false;
    apQuest->EnsureQuestStarted(success, false);
    if (!apQuest->IsStopped())
        return true;
    m_remoteStarts.insert(apQuest->formID);
    m_starts[apQuest->formID].Push(acUpdate);
    spdlog::info("[QuestSync] starting quest={:X} stage={}", apQuest->formID, acUpdate.Stage);
    return false;
}

void QuestService::OnUpdate(const UpdateEvent& acEvent) noexcept
{
    if (m_shared && !UpdateShared(acEvent.Delta))
        return;

    if (m_shared)
    {
        Vector<uint32_t> cleared;
        for (uint32_t aId : m_inherited)
        {
            auto* pQuest = Cast<TESQuest>(TESForm::GetById(aId));
            if (!pQuest || pQuest->IsStopped() || !(pQuest->flags & TESQuest::Completed))
                cleared.push_back(aId);
        }
        for (uint32_t id : cleared)
            m_inherited.erase(id);
    }
    if (m_shared && !m_restarts.empty() && m_frameSeconds > 0.)
    {
        using Action = QuestSync::PendingRestart::Action;
        Vector<uint32_t> ids;
        for (const auto& [id, _] : m_restarts)
            ids.push_back(id);
        for (uint32_t id : ids)
        {
            auto it = m_restarts.find(id);
            if (it == m_restarts.end() || m_loaded)
                continue;
            auto* quest = Resolve(it->second.Updates.front().Id);
            const auto action = quest && quest->formID == id ? it.value().Advance(quest->IsStopped(), m_frameSeconds) : Action::Discard;
            if (action == Action::Wait)
                continue;
            auto updates = std::move(it.value().Updates);
            m_restarts.erase(it);
            if (action == Action::Discard)
            {
                spdlog::warn("[QuestSync] unconfirmed stop quest={:X}; skipped restart", id);
                Reply("A quest could not restart safely. Check !quests.");
                continue;
            }
            for (const auto& update : updates)
                OnQuestUpdate(update);
        }
    }
    if (m_shared && !m_starts.empty() && m_frameSeconds > 0.)
    {
        using Action = QuestSync::PendingStart::Action;
        Vector<uint32_t> ids;
        for (const auto& [id, _] : m_starts)
            ids.push_back(id);
        for (uint32_t id : ids)
        {
            auto it = m_starts.find(id);
            if (it == m_starts.end() || m_loaded)
                continue;
            auto* quest = Cast<TESQuest>(TESForm::GetById(id));
            const auto action = quest ? it.value().Advance(!quest->IsStopped(), m_frameSeconds) : Action::Discard;
            if (action == Action::Wait)
                continue;
            auto updates = std::move(it.value().Updates);
            m_starts.erase(it);
            if (action == Action::Discard)
            {
                m_remoteStarts.erase(id);
                spdlog::warn("[QuestSync] quest={:X} did not start here", id);
                if (quest)
                    Reply(fmt::format("{}: could not start here. Check !quests.", QuestName(quest)));
                continue;
            }
            BeginRun(quest);
            spdlog::info("[QuestSync] started quest={:X}, applying {} waiting updates", id, updates.size());
            quest->SetActive(true); // as for a quest that starts right away
            for (auto& update : updates)
                if (QuestSync::PendingStart::Replay(update))
                    OnQuestUpdate(update);
        }
    }
    if (m_heldStages.empty())
        return;

    // Checked every frame rather than on scene events: an action's done event fires before its fragment runs, and the
    // action only counts as complete afterwards, with no event of its own
    Vector<uint32_t> questFormIds;
    for (const auto& [questFormId, _] : m_heldStages)
        questFormIds.push_back(questFormId);

    for (uint32_t questFormId : questFormIds)
    {
        TESQuest* pQuest = Cast<TESQuest>(TESForm::GetById(questFormId));
        if (HeldStages* pHeld = GetHeldStages(questFormId, pQuest))
        {
            if (!m_shared)
            {
                ReleaseStagesForWaitingPhases(pQuest, *pHeld);
                ReleaseUncheckedStages(pQuest, *pHeld);
                continue;
            }

            const bool loading = pHeld->OwnerLoading;
            if (pHeld->ExpireDeferral(m_frameSeconds))
            {
                spdlog::warn("[QuestSync] catch-up timeout quest={:X} after 60s; {}", questFormId,
                             loading ? "discarded pre-load updates" : "releasing live updates");
                if (m_repairId == questFormId)
                {
                    if (m_job.Manual)
                        Reply(fmt::format("{}: repair interrupted by live updates.", QuestName(pQuest)));
                    m_job = {};
                    m_repairId = 0;
                }
            }
            if (pHeld->StartOnLive && !pHeld->AfterRepair)
            {
                m_heldStages.erase(questFormId);
                Review(pQuest, {}, "start timed out");
                continue;
            }
            if (!pHeld->PendingItems.empty())
            {
                const uint16_t waiting = pHeld->PendingItems.front();
                if (!pHeld->ExpireFragments(m_frameSeconds))
                    continue;
                spdlog::warn("[QuestSync] fragment timeout quest={:X} stage={} stop={} after 5s; continuing",
                             questFormId, waiting, pHeld->StopAfter);
            }
            if (pHeld->AfterRepair)
            {
                if (WaitForCatchUp(pQuest, *pHeld))
                    continue;
                pHeld->AfterRepair = false;
            }
            if (pHeld->Stages.empty())
            {
                if (pHeld->StopAfter)
                {
                    ScopedQuestOverride guard;
                    StopQuest(questFormId);
                    m_stopped.insert(questFormId);
                    m_heldStages.erase(questFormId);
                }
                continue;
            }

            const uint16_t stage = pHeld->Stages.front();
            if (pHeld->SkipStaleHead(pQuest->currentStage))
            {
                spdlog::warn("[QuestSync] manual review quest={:X} held stage={} unsafe after reconnect", questFormId, stage);
                if (m_view.Warned.insert(questFormId).second)
                    Reply(fmt::format("{}: interrupted quest stage needs review. See the client log.", QuestName(pQuest)));
                continue;
            }
            if (IsCheckedByPlayingScene(pQuest, stage))
            {
                if (pHeld->WaitForScene(m_frameSeconds))
                {
                    ReleaseStagesForWaitingPhases(pQuest, *pHeld, true);
                    continue;
                }
                // Live relay only. A looping scene cannot permanently block all future updates.
                spdlog::warn("[QuestSync] live scene timeout quest={:X} stage={} after 120s", questFormId, stage);
            }
            pHeld->SceneSeconds = 0.;
            spdlog::info("[QuestSync] releasing held quest={:X} stage={}", questFormId, stage);
            ApplyHeldStages(pQuest, *pHeld, 1);
        }
    }
}

void QuestService::OnDisconnected(const DisconnectedEvent&) noexcept
{
    LeaveSync();
}

void QuestService::OnPartyLeft(const PartyLeftEvent&) noexcept
{
    LeaveSync();
}

BSTEventResult QuestService::OnEvent(const TESQuestStartStopEvent* apEvent, const EventDispatcher<TESQuestStartStopEvent>*)
{
    if (ScopedQuestOverride::IsOverriden())
        return BSTEventResult::kOk;

    // The quest only failed to start here (e.g. a required alias didn't fill), others may be running it
    if (apEvent->started && apEvent->failed)
        return BSTEventResult::kOk;

    if (!m_world.Get().GetPartyService().IsInParty())
    {
        if (apEvent->started)
            NotifyOverlayOfQuestUpdate(apEvent->formId);
        return BSTEventResult::kOk;
    }

    spdlog::info("Quest start/stop event: {:X} started={}", apEvent->formId, apEvent->started);

    if (TESQuest* pQuest = Cast<TESQuest>(TESForm::GetById(apEvent->formId)))
    {
        if (IsNonSyncableQuest(pQuest))
            return BSTEventResult::kOk;
     
        if (pQuest->type == TESQuest::Type::None || pQuest->type == TESQuest::Type::Miscellaneous)
        {
            // Perhaps redundant, but necessary. We need the logging and
            // the lambda coming up is queued and runs later
            GameId Id;
            auto& modSys = m_world.GetModSystem();
            if (modSys.GetServerModId(pQuest->formID, Id))
            {
                spdlog::info(__FUNCTION__ ": queuing type none/misc quest gameId {:X} questStage {} questStatus {} questType {} formId {:X} name {}",
                             Id.LogFormat(),  pQuest->currentStage, pQuest->IsStopped() ? RequestQuestUpdate::Stopped : RequestQuestUpdate::Started,
                             static_cast<std::underlying_type_t<TESQuest::Type>>(pQuest->type), 
                             pQuest->formID, pQuest->fullName.value.AsAscii());
            }
        }
        
        m_world.GetRunner().Queue(
            [this, formId = pQuest->formID, stageId = pQuest->currentStage, stopped = m_shared ? !apEvent->started : pQuest->IsStopped(),
             type = pQuest->type, session = m_session.load()]()
            {
                if (m_shared)
                {
                    if (!LiveReady(session))
                        return;
                    if (stopped)
                    {
                        m_heldStages.erase(formId);
                        m_inherited.erase(formId);
                        if (!m_stopped.insert(formId).second || m_repairId == formId)
                            return;
                    }
                    else
                    {
                        auto* pCurrent = Cast<TESQuest>(TESForm::GetById(formId));
                        if (!pCurrent || m_repairId == formId || pCurrent->IsStopped())
                            return;
                        const bool once = (pCurrent->flags & TESQuest::RunOnce) != 0;
                        if ((m_stopped.contains(formId) && once) || (pCurrent->flags & TESQuest::Failed))
                            return;
                        const bool remote = m_remoteStarts.erase(formId) != 0;
                        if (!remote)
                            BeginRun(pCurrent);
                        if (remote || !QuestSync::SendStart(!stopped, !pCurrent->IsStopped(), Finished(pCurrent)))
                            return;
                    }
                }
                GameId Id;
                auto& modSys = m_world.GetModSystem();
                if (modSys.GetServerModId(formId, Id))
                {
                    RequestQuestUpdate update;
                    update.Id = Id;
                    update.Stage = stageId;
                    update.Status = stopped ? RequestQuestUpdate::Stopped : RequestQuestUpdate::Started;
                    update.ClientQuestType = static_cast<std::underlying_type_t<TESQuest::Type>>(type); 

                    m_world.GetTransport().Send(update);
                }
            });
    }

    return BSTEventResult::kOk;
}

BSTEventResult QuestService::OnEvent(const TESQuestStageEvent* apEvent, const EventDispatcher<TESQuestStageEvent>*)
{
    // Keep actual arrival order, including stages applied under the network override.
    if (m_shared)
    {
        m_world.GetRunner().Queue(
            [this, formId = apEvent->formId, stage = apEvent->stageId, session = m_session.load()]()
            {
                if (session != m_session || m_loaded)
                    return;
                auto& order = m_observed[formId];
                if (order.size() < QuestSnapshot::kMaxStages && std::find(order.begin(), order.end(), stage) == order.end())
                    order.push_back(stage);
            });
    }
    if (ScopedQuestOverride::IsOverriden())
        return BSTEventResult::kOk;

    if (!m_world.Get().GetPartyService().IsInParty())
    {
        NotifyOverlayOfQuestUpdate(apEvent->formId);
        return BSTEventResult::kOk;
    }

    spdlog::info("Quest stage event: {:X}, stage: {}", apEvent->formId, apEvent->stageId);

    // there is no reason to even fetch the quest object, since the event provides everything already....
    if (TESQuest* pQuest = Cast<TESQuest>(TESForm::GetById(apEvent->formId)))
    {
        if (IsNonSyncableQuest(pQuest))
            return BSTEventResult::kOk;

        if (pQuest->type == TESQuest::Type::None || pQuest->type == TESQuest::Type::Miscellaneous)
        {
            // Perhaps redundant, but necessary. We need the logging and
            // the lambda coming up is queued and runs later
            GameId Id;
            auto& modSys = m_world.GetModSystem();
            if (modSys.GetServerModId(pQuest->formID, Id))
            {
                spdlog::info(__FUNCTION__ ": queuing type none/misc quest gameId {:X} questStage {} questStatus {} questType {} formId {:X} name {}",
                             Id.LogFormat(), pQuest->currentStage,
                             RequestQuestUpdate::StageUpdate,
                             static_cast<std::underlying_type_t<TESQuest::Type>>(pQuest->type),
                             pQuest->formID, pQuest->fullName.value.AsAscii());
            }
        }

        m_world.GetRunner().Queue(
            [this, formId = apEvent->formId, stageId = apEvent->stageId, type = pQuest->type,
             session = m_session.load(), stopped = m_shared && pQuest->IsStopped()]()
            {
                if (m_shared)
                {
                    const auto repaired = m_repaired.find(formId);
                    if (!LiveReady(session) || stopped || m_stopped.contains(formId) ||
                        QuestSync::RepairEcho(repaired != m_repaired.end() && repaired->second.contains(stageId),
                                              m_repairId == formId ? &m_job.Owner : nullptr, stageId))
                        return;
                }
                GameId Id;
                auto& modSys = m_world.GetModSystem();
                if (modSys.GetServerModId(formId, Id))
                {
                    RequestQuestUpdate update;
                    update.Id = Id;
                    update.Stage = stageId;
                    update.Status = RequestQuestUpdate::StageUpdate;
                    update.ClientQuestType = static_cast<std::underlying_type_t<TESQuest::Type>>(type);

                    m_world.GetTransport().Send(update);
                }
            });
    }

    return BSTEventResult::kOk;
}

BSTEventResult QuestService::OnEvent(const TESQuestStageItemDoneEvent* apEvent, const EventDispatcher<TESQuestStageItemDoneEvent>*)
{
    // Sent once the fragment of one of the stage's log entries has run, usually from a script thread
    m_world.GetRunner().Queue(
        [this, questFormId = apEvent->formId, stage = apEvent->stageId, session = m_session.load()]()
        {
            if (m_shared && (session != m_session || m_loaded))
                return;
            auto it = m_heldStages.find(questFormId);
            if (it == m_heldStages.end())
                return;

            if (it.value().Finish(stage))
                spdlog::debug("Fragment of applied member quest stage {} for {:X} done, {} left", stage, questFormId, it->second.PendingItems.size());
        });

    return BSTEventResult::kOk;
}

BSTEventResult QuestService::OnEvent(const TESSceneEvent* apEvent, const EventDispatcher<TESSceneEvent>*)
{
    spdlog::debug("Scene {:X} {}", apEvent->sceneFormId, apEvent->type == 0 ? "begin" : "end");
    return BSTEventResult::kOk;
}

BSTEventResult QuestService::OnEvent(const TESSceneActionEvent* apEvent, const EventDispatcher<TESSceneActionEvent>*)
{
    spdlog::debug("Scene {:X} action {} done, quest: {:X}, alias: {}", apEvent->sceneFormId, apEvent->actionIndex, apEvent->questFormId, apEvent->aliasId);
    return BSTEventResult::kOk;
}

BSTEventResult QuestService::OnEvent(const TESScenePhaseEvent* apEvent, const EventDispatcher<TESScenePhaseEvent>*)
{
    if (!spdlog::should_log(spdlog::level::debug))
        return BSTEventResult::kOk;

    BGSScene* pScene = Cast<BGSScene>(TESForm::GetById(apEvent->sceneFormId));
    if (!pScene)
        return BSTEventResult::kOk;

    // A phase without completion conditions ends once every action running in it is complete
    String actions;
    for (BGSSceneAction* pAction : pScene->actions)
    {
        if (!pAction || !pAction->IsInPhase(apEvent->phaseIndex))
            continue;

        constexpr std::array cTypeNames{"dialogue", "package", "timer"};
        const uint32_t cType = static_cast<uint32_t>(pAction->GetType());
        actions += spdlog::fmt_lib::format(
            " [{} {} alias {} {}]", pAction->GetIndex(), cType < cTypeNames.size() ? cTypeNames[cType] : "unknown", pAction->actorId,
            pAction->IsComplete() ? "complete" : "running");
    }

    spdlog::debug("Scene {:X} phase {} {}, actions:{}", apEvent->sceneFormId, apEvent->phaseIndex, apEvent->type == 0 ? "begin" : "end", actions);
    return BSTEventResult::kOk;
}

BSTEventResult QuestService::OnEvent(const TESTopicInfoEvent* apEvent, const EventDispatcher<TESTopicInfoEvent>*)
{
    spdlog::debug(
        "Dialogue line {:X} {}, speaker: {:X}", apEvent->uiTopicInfoFormID, apEvent->eType == 0 ? "begin" : "end", apEvent->pSpeakerRef ? apEvent->pSpeakerRef->formID : 0);
    return BSTEventResult::kOk;
}

static bool Compare(TESConditionItem::OpCode aOpCode, float aLhs, float aRhs) noexcept
{
    switch (aOpCode)
    {
    case TESConditionItem::OpCode::kEqualTo: return aLhs == aRhs;
    case TESConditionItem::OpCode::kNotEqualTo: return aLhs != aRhs;
    case TESConditionItem::OpCode::kGreaterThan: return aLhs > aRhs;
    case TESConditionItem::OpCode::kGreaterThanOrEqualTo: return aLhs >= aRhs;
    case TESConditionItem::OpCode::kLessThan: return aLhs < aRhs;
    case TESConditionItem::OpCode::kLessThanOrEqualTo: return aLhs <= aRhs;
    default: return false;
    }
}

// Whether setting the stage turns a GetStage/GetStageDone check on the quest from false to true. With aOrChecksLater,
// also whether it changes the check's result at all, or the check is on the same or a later stage.
static bool IsCheckedByStage(const TESCondition& acConditions, TESQuest* apQuest, uint16_t aStage, bool aOrChecksLater) noexcept
{
    for (const TESConditionItem* pItem = acConditions.pHead; pItem; pItem = pItem->pNext)
    {
        if (pItem->UsesGlobal() || pItem->params[0] != apQuest)
            continue;

        const TESConditionItem::OpCode cOpCode = pItem->GetOpCode();
        float checkedStage = 0.f;
        bool before = false;
        bool after = false;
        if (pItem->function == TESConditionItem::kGetStage)
        {
            // Stages only go up, GetStage returns the highest one set
            checkedStage = pItem->comparisonValue;
            before = Compare(cOpCode, apQuest->currentStage, pItem->comparisonValue);
            after = Compare(cOpCode, std::max(apQuest->currentStage, aStage), pItem->comparisonValue);
        }
        else if (pItem->function == TESConditionItem::kGetStageDone)
        {
            const uint16_t cStage = static_cast<uint16_t>(reinterpret_cast<uintptr_t>(pItem->params[1]));
            checkedStage = cStage;
            if (cStage == aStage)
            {
                before = Compare(cOpCode, 0.f, pItem->comparisonValue);
                after = Compare(cOpCode, 1.f, pItem->comparisonValue);
            }
        }
        else
        {
            continue;
        }

        if (!before && after)
            return true;

        if (aOrChecksLater && (before != after || checkedStage >= aStage))
            return true;
    }

    return false;
}

// Whether the phase's own lines are done, so passing its completion conditions won't cut one off. Timers and packages
// don't hold such a phase back, and packages never complete on clients that don't own the NPC.
static bool IsPhaseWaitingOnConditions(BGSScene* apScene, uint32_t aPhaseIndex) noexcept
{
    for (BGSSceneAction* pAction : apScene->actions)
    {
        if (!pAction || !pAction->IsInPhase(aPhaseIndex))
            continue;

        if (pAction->GetType() != BGSSceneAction::Type::kDialogue || pAction->IsComplete() || pAction->Loops())
            continue;

        // The player's own lines wait for this player to answer, while a member may have answered instead
        if (apScene->owningQuest && apScene->owningQuest->GetAliasedRef(pAction->actorId) == PlayerCharacter::Get())
            continue;

        return false;
    }

    return true;
}

// Whether a phase the playing scenes have yet to finish checks the stage or a later one, or checks differently with it
// (a phase waiting on GetStage == N). Scenes that only end or repeat on it don't count (MQ105's sprint trial).
static bool IsCheckedByPlayingScene(TESQuest* apQuest, uint16_t aStage) noexcept
{
    for (BGSScene* pScene : apQuest->scenes)
    {
        if (!pScene)
            continue;

        for (uint32_t i = pScene->GetNextPhaseIndex(); i < pScene->phases.length; ++i)
        {
            const BGSScenePhase* pPhase = pScene->phases[i];
            if (!pPhase)
                continue;

            // The running phase is past its start conditions
            const bool cIsRunning = pScene->currentPhaseIndex == i;
            if ((!cIsRunning && IsCheckedByStage(pPhase->startConditions, apQuest, aStage, true)) ||
                IsCheckedByStage(pPhase->completionConditions, apQuest, aStage, true))
            {
                return true;
            }
        }
    }

    return false;
}

void QuestService::HoldStage(TESQuest* apQuest, uint16_t aStage) noexcept
{
    Vector<uint16_t>& stages = m_heldStages[apQuest->formID].Stages;
    if (m_shared)
    {
        // Reliable delivery preserves observed order. Numeric order is only a fallback for saves.
        if (std::find(stages.begin(), stages.end(), aStage) == stages.end())
            stages.push_back(aStage);
    }
    else
    {
        auto it = std::lower_bound(stages.begin(), stages.end(), aStage);
        if (it == stages.end() || *it != aStage)
            stages.insert(it, aStage);
    }

    spdlog::info("Holding live quest stage {} for {:X} behind pending work", aStage, apQuest->formID);
}

static void ApplyHeldStages(TESQuest* apQuest, HeldStages& aHeld, size_t aCount) noexcept
{
    ScopedQuestOverride _;

    // In order, a later stage's scripts can rely on the earlier ones
    for (size_t i = 0; i < aCount; ++i)
    {
        // A scene the fragments start only plays once they've run, and the next stage may be what it waits on. Each log
        // entry reports when its fragment is done.
        const uint16_t cStage = aHeld.Stages[i];
        if (apQuest->ScriptSetStage(cStage))
            aHeld.Track(cStage, apQuest->GetStageItemCount(cStage));
    }

    aHeld.Stages.erase(aHeld.Stages.begin(), aHeld.Stages.begin() + aCount);
}

static void ReleaseStagesForWaitingPhases(TESQuest* apQuest, HeldStages& aHeld, bool aSingle) noexcept
{
    // A phase whose own actions are done and whose completion conditions want a held stage only moves on with it.
    // Release up to the first stage that does it, the leader's scene then carries on at its own pace.
    for (BGSScene* pScene : apQuest->scenes)
    {
        if (aHeld.Stages.empty())
            break;

        if (!pScene || !pScene->isPlaying || pScene->currentPhaseIndex >= pScene->phases.length)
            continue;

        BGSScenePhase* pPhase = pScene->phases[pScene->currentPhaseIndex];
        if (!pPhase)
            continue;

        // Conditions first, they rarely mention a held stage and are cheaper than walking the phase's actions
        const auto cStageIt = std::find_if(
            aHeld.Stages.begin(), aHeld.Stages.end(),
            [&](uint16_t aStage) { return IsCheckedByStage(pPhase->completionConditions, apQuest, aStage, false); });
        if (cStageIt == aHeld.Stages.end() || !IsPhaseWaitingOnConditions(pScene, pScene->currentPhaseIndex))
            continue;

        spdlog::info(
            "Releasing held member quest stages for {:X} up to {}, scene {:X} phase {} waits on it", apQuest->formID, *cStageIt, pScene->formID,
            pScene->currentPhaseIndex);
        ApplyHeldStages(apQuest, aHeld, aSingle ? 1 : cStageIt - aHeld.Stages.begin() + 1);
        if (aSingle)
            return;
    }
}

// Applies held stages in order while no playing scene checks the next one, e.g. once the scenes that did have ended.
// Waits for the fragments of the stages it applied first.
static void ReleaseUncheckedStages(TESQuest* apQuest, HeldStages& aHeld) noexcept
{
    while (!aHeld.Stages.empty() && aHeld.PendingItems.empty() && !IsCheckedByPlayingScene(apQuest, aHeld.Stages.front()))
    {
        spdlog::info("Applying held member quest stage {} for {:X}, no playing scene checks it", aHeld.Stages.front(), apQuest->formID);
        ApplyHeldStages(apQuest, aHeld, 1);
    }
}

HeldStages* QuestService::GetHeldStages(uint32_t aQuestFormId, TESQuest* apQuest) noexcept
{
    auto it = m_heldStages.find(aQuestFormId);
    if (it == m_heldStages.end())
        return nullptr;

    // Setting a stage on a stopped quest starts it again, and scenes also end because their quest stopped
    HeldStages& held = it.value();
    if (!apQuest || (apQuest->IsStopped() && !held.StartOnLive))
    {
        if (!held.Stages.empty())
            spdlog::info("Dropping held member quest stages for {:X}, quest stopped or missing", aQuestFormId);

        m_heldStages.erase(it);
        return nullptr;
    }

    // Reached by the leader's own scripts in the meantime
    std::erase_if(
        held.Stages,
        [apQuest](uint16_t aStage)
        {
            if (!apQuest->IsStageReached(aStage))
                return false;

            spdlog::info("Dropping held member quest stage {} for {:X}, already reached here", aStage, apQuest->formID);
            return true;
        });

    if (held.Stages.empty())
        held.Detached = false;
    if (held.Idle() && !held.StopAfter)
    {
        m_heldStages.erase(it);
        return nullptr;
    }

    return &held;
}

void QuestService::OnQuestUpdate(const NotifyQuestUpdate& aUpdate) noexcept
{
    if (m_shared && !LiveReady(m_session.load()))
        return;
    ModSystem& modSystem = World::Get().GetModSystem();
    uint32_t formId = modSystem.GetGameId(aUpdate.Id);
    TESQuest* pQuest = Cast<TESQuest>(TESForm::GetById(formId));
    if (!pQuest)
    {
        spdlog::error("Failed to find quest, base id: {:X}, mod id: {:X}", aUpdate.Id.BaseId, aUpdate.Id.ModId);
        return;
    }

    if (m_shared)
    {
        if (!Eligible(pQuest))
            return;
        auto pending = m_restarts.find(formId);
        if (pending != m_restarts.end())
        {
            if (!pending.value().Push(aUpdate))
            {
                m_restarts.erase(pending);
                spdlog::warn("[QuestSync] invalid or oversized restart queue quest={:X}", formId);
                Reply("A quest could not restart safely. Check !quests.");
            }
            return;
        }
        auto starting = m_starts.find(formId);
        if (starting != m_starts.end())
        {
            if (!starting.value().Push(aUpdate))
                spdlog::warn("[QuestSync] oversized start queue quest={:X}", formId);
            return;
        }
        const bool start = aUpdate.Status == NotifyQuestUpdate::Started;
        auto queued = m_heldStages.find(formId);
        if (queued != m_heldStages.end() &&
            queued.value().TakeStopForRestart(start, (pQuest->flags & TESQuest::RunOnce) != 0))
        {
            if (m_repairId == formId)
            {
                m_job = {};
                m_repairId = 0;
            }
            m_heldStages.erase(formId);
            m_stopped.insert(formId);
            // Do not catch the new run up to the old run's terminal snapshot.
            std::erase_if(m_view.Targets, [&](const QuestProgress& entry) { return entry.Id == aUpdate.Id; });
            m_view.Cursor = 0;
            m_confirmation = {};
            m_list.clear();
            ScopedQuestOverride guard;
            if (!pQuest->IsStopped())
                StopQuest(formId);
        }
        if (start && !(pQuest->flags & TESQuest::RunOnce) && m_stopped.contains(formId) && !pQuest->IsStopped())
        {
            m_restarts[formId].Push(aUpdate);
            return;
        }
        const bool history = pQuest->alreadyRun || pQuest->currentStage != 0 || m_stopped.contains(formId);
        bool stockStage = false;
        if (aUpdate.Status == NotifyQuestUpdate::StageUpdate && m_stopped.contains(formId))
            return;
        if (aUpdate.Status == NotifyQuestUpdate::StageUpdate && pQuest->IsStopped())
        {
            using First = QuestSync::MissedStart;
            const bool verified = QuestReady() && m_view.Received && !m_world.GetPartyService().IsLeader();
            const auto* owner = verified ? m_view.Find(aUpdate.Id) : nullptr;
            const auto first = QuestSync::OnFirstLiveStage(owner, ReadProgress(pQuest, aUpdate.Id), history, verified);
            if (queued != m_heldStages.end() && queued->second.StartOnLive)
            {
                if (!queued->second.StopAfter)
                    HoldStage(pQuest, aUpdate.Stage);
                return;
            }
            if (first == First::TooLong)
                return Review(pQuest, {}, "more than eight stages behind; start manually");
            if (first == First::Queue)
            {
                if (m_failedStarts.contains(formId))
                    return;
                auto& tail = m_heldStages[formId];
                tail.StartOnLive = true;
                tail.Defer();
                HoldStage(pQuest, aUpdate.Stage);
                return;
            }
            stockStage = first == First::Stock || first == First::StartNow;
            if (stockStage)
            {
                if (!StartRemote(pQuest, aUpdate))
                    return;
                BeginRun(pQuest);
            }
        }
        if (!stockStage && aUpdate.Status != NotifyQuestUpdate::Stopped &&
            !QuestSync::AllowLive(start, pQuest->IsStopped(), Finished(pQuest), history, (pQuest->flags & TESQuest::RunOnce) != 0))
        {
            spdlog::info("[QuestSync] ignored stale quest={:X} stage={} status={}", formId, aUpdate.Stage, aUpdate.Status);
            return;
        }
        if (start)
        {
            m_heldStages.erase(formId);
        }
    }

    if (aUpdate.Status == NotifyQuestUpdate::StageUpdate && pQuest->IsStageReached(aUpdate.Stage))
    {
        spdlog::info("Remote quest {:X} already reached stage {}, current stage: {}", formId, aUpdate.Stage, pQuest->currentStage);
        return;
    }

    // A member stage the leader's playing scene checks can push it past its own scripts (a phase ending before its lines
    // and scripts ran), so hold it, and the stages after it, until the scene gets there or reaches it itself.
    const bool cIsLeaderStage = aUpdate.Status == NotifyQuestUpdate::StageUpdate && m_world.GetPartyService().IsLeader();
    HeldStages* pHeld = m_shared || cIsLeaderStage || aUpdate.Status == NotifyQuestUpdate::Stopped ? GetHeldStages(formId, pQuest) : nullptr;
    if (m_shared && !m_world.GetPartyService().IsLeader() && !pQuest->IsStopped() &&
        (aUpdate.Status == NotifyQuestUpdate::StageUpdate || aUpdate.Status == NotifyQuestUpdate::Stopped))
    {
        // A queued stop seals the tail, but it must not mark the local quest
        // stopped until the earlier repair and live stages have drained.
        if (pHeld && pHeld->StopAfter)
            return;
        const bool repairing = m_repairId == formId;
        QuestSync::Difference diff;
        if (QuestReady() && !repairing && m_view.Received)
        {
            if (const auto* pOwner = m_view.Find(aUpdate.Id))
                diff = Compare(pQuest, {*pOwner, ReadProgress(pQuest, aUpdate.Id)});
        }
        if (HeldStages::ShouldDefer(QuestReady(), m_view.Received, repairing, diff))
        {
            pHeld = &m_heldStages[formId];
            if (pHeld->Defer())
            {
                spdlog::info("[QuestSync] queued behind catch-up quest={:X} stage={} status={}", formId, aUpdate.Stage, aUpdate.Status);
            }
        }
    }
    if ((cIsLeaderStage && (pHeld || IsCheckedByPlayingScene(pQuest, aUpdate.Stage))) ||
        (m_shared && pHeld && aUpdate.Status == NotifyQuestUpdate::StageUpdate))
    {
        HoldStage(pQuest, aUpdate.Stage);
        return;
    }

    if (m_shared && aUpdate.Status == NotifyQuestUpdate::Stopped)
    {
        if (!pHeld)
            m_stopped.insert(formId);
        if (pHeld)
        {
            // Never force the remaining scripts through a scene just because a stop arrived.
            pHeld->StopAfter = true;
            return;
        }
    }

    // The member reached the held stages before stopping the quest, and once it's stopped here they're dropped
    if (pHeld && !pHeld->Stages.empty())
    {
        spdlog::info("Applying {} held member quest stages for {:X} before it stops", pHeld->Stages.size(), formId);
        ApplyHeldStages(pQuest, *pHeld, pHeld->Stages.size());
    }

    if (pQuest->type == TESQuest::Type::None || pQuest->type == TESQuest::Type::Miscellaneous)
    {
        spdlog::info(__FUNCTION__ ": receiving type none/misc quest update gameId {:X} questStage {} questStatus {} questType {} formId {:X} name {}",
                     aUpdate.Id.LogFormat(), aUpdate.Stage, aUpdate.Status,
                     aUpdate.ClientQuestType, formId, pQuest->fullName.value.AsAscii());
    }

    // The quest events fire synchronously while the stage is set, don't send them back
    ScopedQuestOverride _;

    bool bResult = false;
    switch (aUpdate.Status)
    {
    case NotifyQuestUpdate::Started:
    {
        if (m_shared)
        {
            // ScriptSetStage(0) is a no-op when currentStage is already zero.
            if (!StartRemote(pQuest, aUpdate))
                return;
            BeginRun(pQuest);
        }
        if (!m_shared)
            pQuest->ScriptSetStage(aUpdate.Stage);
        else if (aUpdate.Stage && pQuest->ScriptSetStage(aUpdate.Stage))
            m_heldStages[formId].Track(aUpdate.Stage, pQuest->GetStageItemCount(aUpdate.Stage));
        pQuest->SetActive(true);
        bResult = true;
        spdlog::info("Remote quest started: {:X}, stage: {}", formId, aUpdate.Stage);
        break;
    }
    case NotifyQuestUpdate::StageUpdate:
        bResult = pQuest->ScriptSetStage(aUpdate.Stage) || !m_shared;
        if (m_shared && bResult)
        {
            // In particular don't clear Enabled for a remote stop while the last stage's
            // Papyrus fragment is still running. Its own Stop() may finish the quest.
            const uint32_t items = pQuest->GetStageItemCount(aUpdate.Stage);
            if (items)
                m_heldStages[formId].Track(aUpdate.Stage, items);
        }
        spdlog::info("Remote quest updated: {:X}, stage: {}", formId, aUpdate.Stage);
        break;
    case NotifyQuestUpdate::Stopped:
        bResult = StopQuest(formId);
        spdlog::info("Remote quest stopped: {:X}, stage: {}", formId, aUpdate.Stage);
        break;
    default: break;
    }

    if (!bResult)
        spdlog::error("Failed to update the client quest state, quest: {:X}, stage: {}, status: {}", formId, aUpdate.Stage, aUpdate.Status);
}

void QuestService::NotifyOverlayOfQuestUpdate(uint32_t aFormId) noexcept
{
    if (!m_world.GetTransport().IsOnline())
        return;

    // Nobody around to party with, or the invite toast already prompts the player to join one.
    const auto remotePlayerView = m_world.view<PlayerComponent, RemoteComponent>();
    if (m_world.GetPartyService().HasPendingInvitations() || remotePlayerView.begin() == remotePlayerView.end())
        return;

    TESQuest* pQuest = Cast<TESQuest>(TESForm::GetById(aFormId));
    if (!pQuest || IsNonSyncableQuest(pQuest))
        return;

    // Hidden background quests and minor misc tasks are too noisy to prompt about
    if (pQuest->type == TESQuest::Type::None || pQuest->type == TESQuest::Type::Miscellaneous)
        return;

    m_world.GetOverlayService().GetOverlayApp()->ExecuteAsync("questUpdated");
}

bool QuestService::StopQuest(uint32_t aformId)
{
    TESQuest* pQuest = Cast<TESQuest>(TESForm::GetById(aformId));
    if (pQuest)
    {
        pQuest->SetActive(false);
        pQuest->SetStopped();
        return true;
    }

    return false;
}

static constexpr std::array kNonSyncableQuestIds = std::to_array<uint32_t>({
    0x2BA16,   // Werewolf transformation quest
    0x20071D0, // Vampire transformation quest
    0x3AC44,   // MS13BleakFallsBarrowLeverScene
    // 0xFE014801,  // Unknown dynamic ID, kept as note, maybe lookup correct ID this game?
    0xF2593 // Skill experience quest
});

// Hearthfire's houses (HearthFires.esm base ids): BYOHHouseBuilding, BYOHHouseFalkreath, BYOHHouseHjaalmarch,
// BYOHHousePale. Each player owns and builds their own; HearthfireService shows the others' houses instead.
static constexpr std::array kHearthfireHouseQuestIds = std::to_array<uint32_t>({0x305D, 0x305E, 0xBE09, 0x10BEE});

static bool IsHearthfireHouseQuest(TESQuest* apQuest)
{
    const Mod* pHearthFires = ModManager::Get()->GetByName("HearthFires.esm");
    if (!pHearthFires || !pHearthFires->IsLoaded())
        return false;
    return std::any_of(kHearthfireHouseQuestIds.begin(), kHearthfireHouseQuestIds.end(),
                       [&](uint32_t aId) { return pHearthFires->GetFormId(aId) == apQuest->formID; });
}

bool QuestService::IsNonSyncableQuest(TESQuest* apQuest)
{
    // Quests with no quest stages are never synced. Most TESQues::Type:: quests should
    // be synced, including Type::None and Type::Miscellaneous, but there are a few
    // known exceptions that should be excluded that are in the table.
    return    apQuest->stages.Empty() 
           || std::find(kNonSyncableQuestIds.begin(), kNonSyncableQuestIds.end(), apQuest->formID) != kNonSyncableQuestIds.end()
           || IsHearthfireHouseQuest(apQuest);
}

void QuestService::DebugDumpQuests()
{
    auto& quests = ModManager::Get()->quests;
    for (TESQuest* pQuest : quests)
        spdlog::info("{:X}|{}|{}|{}", pQuest->formID, (uint8_t)pQuest->type, pQuest->priority, pQuest->idName.AsAscii());
}
