#include <TiltedOnlinePCH.h>

#include <Services/QuestService.h>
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
#include <Utils.h>

namespace
{
using Clock = std::chrono::steady_clock;
using SyncType = QuestSnapshot::Type;

QuestProgress ReadProgress(TESQuest* apQuest, GameId aId) noexcept
{
    QuestProgress state;
    state.Id = aId;
    state.Current = apQuest->currentStage;
    state.Running = !apQuest->IsStopped();
    state.Completed = (apQuest->flags & TESQuest::Completed) != 0;
    state.Failed = (apQuest->flags & TESQuest::Failed) != 0;
    for (TESQuest::Stage* pStage : apQuest->stages)
    {
        // Current == 0 is also the initial value. Never manufacture a done stage from it.
        if (pStage && apQuest->IsStageDone(pStage->stageIndex))
            state.Done.push_back(pStage->stageIndex);
    }
    return state;
}
} // namespace

bool QuestService::Eligible(TESQuest* apQuest) const noexcept
{
    return apQuest && !IsNonSyncableQuest(apQuest) &&
           (m_world.GetServerSettings().SyncMiscQuests ||
            (apQuest->type != TESQuest::Type::None && apQuest->type != TESQuest::Type::Miscellaneous));
}

bool QuestService::Busy(TESQuest* apQuest) noexcept
{
    auto* pPlayer = PlayerCharacter::Get();
    auto* pUI = UI::Get();
    if (!pPlayer || !pPlayer->parentCell || !pUI || pUI->GetMenuOpen(BSFixedString("Loading Menu")) ||
        pUI->GetMenuOpen(BSFixedString("Main Menu")) || pUI->GetMenuOpen(BSFixedString("Dialogue Menu")) ||
        pPlayer->IsInCombat() || (apQuest->flags & TESQuest::StageWait))
        return true;

    for (BGSScene* pScene : apQuest->scenes)
        if (pScene && pScene->isPlaying)
            return true;
    return false;
}

BSTEventResult QuestService::OnEvent(const TESLoadGameEvent*, const EventDispatcher<TESLoadGameEvent>*)
{
    ++m_session;
    m_loaded = true;
    return BSTEventResult::kOk;
}

void QuestService::LeaveSync() noexcept
{
    ++m_session;
    m_view.Reset();
    m_readySince = {};
    m_applied = m_unsafe = 0;
    m_hello = false;
    if (!m_shared)
        m_heldStages.clear();
    else
        for (auto it = m_heldStages.begin(); it != m_heldStages.end(); ++it)
            it.value().Detached = true;
}

void QuestService::OnSync(const NotifyQuestSync& acMessage) noexcept
{
    const auto& data = acMessage.Data;
    if (!m_shared || m_loaded || m_hello || !m_world.GetPartyService().IsInParty() || !data.Valid())
        return;

    if (data.Kind == SyncType::Reset || data.Kind == SyncType::Publish)
    {
        m_view.Reset(data.Epoch, data.Kind == SyncType::Publish);
        m_nextSnapshot = {};
    }
    else if (data.Kind == SyncType::Snapshot && !m_world.GetPartyService().IsLeader())
        m_view.Receive(data);
}

bool QuestService::UpdateShared(double aDelta) noexcept
{
    if (m_loaded.exchange(false))
    {
        // A different save is a hard boundary, unlike a transport interruption.
        LeaveSync();
        m_heldStages.clear();
        m_stopped.clear();
        m_observed.clear();
        m_warned.clear();
        m_repaired.clear();
        m_hello = true;
    }

    auto& transport = m_world.GetTransport();
    auto& party = m_world.GetPartyService();
    if (!transport.IsOnline() || !party.IsInParty())
        return false;

    if (m_hello)
    {
        QuestSyncRequest hello;
        hello.Data.Kind = SyncType::Hello;
        if (!transport.Send(hello))
            return false;
        m_hello = false;
    }

    auto* pPlayer = PlayerCharacter::Get();
    auto* pUI = UI::Get();
    if (!pPlayer || !pPlayer->parentCell || !pUI || pUI->GetMenuOpen(BSFixedString("Loading Menu")) ||
        pUI->GetMenuOpen(BSFixedString("Main Menu")))
    {
        m_readySince = {};
        return false;
    }

    // World::Update supplies wall seconds per frame. Exclude paused menus, and
    // cap the first frame after a stall (e.g. loading without any frame ticks).
    m_frameSeconds = pUI->numPausesGame ? 0. : std::clamp(aDelta, 0., 0.25);
    const auto now = Clock::now();
    if (m_readySince == Clock::time_point{})
        m_readySince = now;
    if (now - m_readySince < std::chrono::seconds(2))
        return false;

    if (m_view.Publisher && party.IsLeader() && party.GetPartyMembers().size() > 1 && now >= m_nextSnapshot)
    {
        Publish();
        m_nextSnapshot = now + std::chrono::seconds(30);
    }
    else if (!m_view.Publisher && !party.IsLeader() && m_view.Epoch)
    {
        if (!m_view.Targets.empty() && !pPlayer->IsInCombat() && !pUI->GetMenuOpen(BSFixedString("Dialogue Menu")))
            CatchUp();

        if ((m_applied || m_unsafe) && m_view.Targets.empty())
        {
            QuestSyncRequest report;
            report.Data.Kind = SyncType::Report;
            report.Data.Epoch = m_view.Epoch;
            report.Data.Applied = m_applied;
            report.Data.Unsafe = m_unsafe;
            if (transport.Send(report))
            {
                if (m_unsafe)
                    Utils::ShowHudMessage(fmt::format("Quest sync: {} differences need review. See the client log.", m_unsafe).c_str());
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

void QuestService::Warn(uint32_t aId, const QuestProgress& acOwner, const QuestProgress& acLocal, QuestSync::Decision aPlan) noexcept
{
    if (!m_warned.insert((uint64_t(aId) << 16) | aPlan.Stage).second)
        return;
    ++m_unsafe;
    std::string missing;
    for (uint16_t stage : acOwner.Done)
        if (!QuestSync::Contains(acLocal, stage))
            missing += fmt::format("{}{}", missing.empty() ? "" : ",", stage);

    spdlog::warn("[QuestSync] manual review quest={:X} local={} owner={} missing=[{}] reason={}",
                 aId, acLocal.Current, acOwner.Current, missing, aPlan.Reason);
}

void QuestService::CatchUp() noexcept
{
    // Budget comparisons over frames and apply at most one stage. Re-read both the quest
    // flags and its done set each time; a live event can overtake a snapshot.
    for (size_t i = 0; i < 24 && !m_view.Targets.empty(); ++i)
    {
        const auto& owner = m_view.Targets.back();
        const uint32_t id = m_world.GetModSystem().GetGameId(owner.Id);
        GameId check{};
        auto* pQuest = id ? Cast<TESQuest>(TESForm::GetById(id)) : nullptr;
        if (Eligible(pQuest) && m_world.GetModSystem().GetServerModId(id, check) && check == owner.Id &&
            !m_heldStages.contains(id) && !Busy(pQuest))
        {
            const auto local = ReadProgress(pQuest, owner.Id);
            auto plan = QuestSync::Next(owner, local, (pQuest->flags & TESQuest::RunOnce) != 0);
            if (plan.Apply)
            {
                bool defined = false;
                for (TESQuest::Stage* pStage : pQuest->stages)
                    if (pStage && pStage->stageIndex == plan.Stage)
                        defined = true;
                const uint32_t items = pQuest->GetStageItemCount(plan.Stage);
                plan = QuestSync::CheckStage(plan, defined, items);
                if (plan.Apply && !m_loaded && !m_stopped.contains(id))
                {
                    ScopedQuestOverride guard;
                    const uint64_t key = (uint64_t(id) << 16) | plan.Stage;
                    if (m_repaired.insert(key).second && pQuest->ScriptSetStage(plan.Stage))
                    {
                        spdlog::info("[QuestSync] repaired quest={:X} stage={} from={} owner={} epoch={}", id, plan.Stage,
                                     local.Current, owner.Current, m_view.Epoch);
                        ++m_applied;
                        return;
                    }
                    plan.Reason = "engine did not retain stage; no automatic retry";
                }
            }
            if (plan.Reason)
                Warn(id, owner, local, plan);
        }
        // Busy quests are rechecked against the next fresh snapshot.
        m_view.Targets.pop_back();
    }
}
