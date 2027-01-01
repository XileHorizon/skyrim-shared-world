#pragma once

#include <World.h>
#include <Events/EventDispatcher.h>
#include <Games/Events.h>
#include <Structs/QuestCommand.h>
#include <Services/QuestRestart.h>
#include <atomic>
#include <chrono>
#include <string>

struct NotifyQuestSync;

struct NotifyQuestUpdate;
struct DisconnectedEvent;
struct PartyLeftEvent;
struct UpdateEvent;

struct TESQuest;

/**
 * @brief Syncs quest starts, stops and stages across the party
 *
 * Every client runs the party's quests itself (scripts, scenes, dialogue), and only starts, stops and stages are
 * shared. Anything else a quest holds (aliases, script properties) only matches when the stage fragments produce it.
 *
 * Sending: TESQuestStartStopEvent and TESQuestStageEvent go out as RequestQuestUpdate, only in a party (outside one, an
 * update may prompt the overlay to suggest one). Failed starts, quests without stages and those in
 * kNonSyncableQuestIds are never sent, and the server drops None/Miscellaneous ones unless bEnableMiscQuestSync is set.
 *
 * Relaying: the server sends updates to the rest of the party as NotifyQuestUpdate. Members' scripts often reach the
 * same stage on their own, so it relays each once, from whoever reaches it first, until the quest next starts or stops.
 *
 * Applying: stages go through ScriptSetStage so their fragments run (and a stopped quest restarts), skipping those
 * already reached. Stops skip scripts. ScopedQuestOverride keeps the events this fires from being sent back.
 *
 * Scenes: setting a stage a playing scene waits on can end its phase early, skipping its lines and scripts and leaving
 * the quest stuck. So the leader, whose world the party follows, holds member stages that an upcoming phase checks and
 * queues later ones behind them. Members apply every stage right away.
 */
class QuestService final : public BSTEventSink<TESLoadGameEvent>,
                           public BSTEventSink<TESQuestStartStopEvent>,
                           BSTEventSink<TESQuestStageEvent>,
                           BSTEventSink<TESQuestStageItemDoneEvent>,
                           BSTEventSink<TESSceneEvent>,
                           BSTEventSink<TESSceneActionEvent>,
                           BSTEventSink<TESScenePhaseEvent>,
                           BSTEventSink<TESTopicInfoEvent>
{
public:
    QuestService(World&, entt::dispatcher&);
    ~QuestService() = default;

    static bool IsNonSyncableQuest(TESQuest* apQuest);
    static void DebugDumpQuests();
    static bool StopQuest(uint32_t aformId);

    bool Shared() const noexcept { return m_shared.load(); }
    void HandleCommand(QuestSync::Command aCommand) noexcept;

    using HeldStages = QuestSync::LiveQueue;

private:
    BSTEventResult OnEvent(const TESLoadGameEvent*, const EventDispatcher<TESLoadGameEvent>*) override;
    void OnSync(const NotifyQuestSync&) noexcept;
    void LeaveSync() noexcept;
    bool UpdateShared(double aDelta) noexcept;
    void Publish() noexcept;
    void SummarizeRollback() noexcept;
    void CatchUp() noexcept;
    bool BeginAutomatic(TESQuest* apQuest, const QuestSync::Listing& acEntry, const QuestSync::Difference& acDiff) noexcept;
    bool WaitForCatchUp(TESQuest* apQuest, HeldStages& aHeld) noexcept;
    bool Eligible(TESQuest*) const noexcept;
    void ResetView(uint32_t aEpoch = 0, bool aPublisher = false, bool aOwnerLoading = false) noexcept;
    TESQuest* Resolve(GameId aId) noexcept;
    QuestProgress ReadProgress(TESQuest* apQuest, GameId aId) noexcept;
    QuestSync::Difference Compare(TESQuest* apQuest, const QuestSync::Listing& acEntry) noexcept;
    bool Finished(TESQuest* apQuest) noexcept;
    bool StartRemote(TESQuest* apQuest, const NotifyQuestUpdate& acUpdate) noexcept;
    void BeginRun(TESQuest* apQuest) noexcept;
    void AdvanceRepair() noexcept;
    static std::string QuestName(TESQuest* apQuest);
    void Reply(const std::string& acMessage) noexcept;
    void Review(TESQuest* apQuest, const QuestSync::Difference& acDiff, const char* acReason) noexcept;
    void OnConnected(const ConnectedEvent&) noexcept;
    void OnUpdate(const UpdateEvent&) noexcept;
    void OnDisconnected(const DisconnectedEvent&) noexcept;
    void OnPartyLeft(const PartyLeftEvent&) noexcept;

    BSTEventResult OnEvent(const TESQuestStartStopEvent*, const EventDispatcher<TESQuestStartStopEvent>*) override;
    BSTEventResult OnEvent(const TESQuestStageEvent*, const EventDispatcher<TESQuestStageEvent>*) override;
    BSTEventResult OnEvent(const TESQuestStageItemDoneEvent*, const EventDispatcher<TESQuestStageItemDoneEvent>*) override;
    BSTEventResult OnEvent(const TESSceneEvent*, const EventDispatcher<TESSceneEvent>*) override;
    BSTEventResult OnEvent(const TESSceneActionEvent*, const EventDispatcher<TESSceneActionEvent>*) override;
    BSTEventResult OnEvent(const TESScenePhaseEvent*, const EventDispatcher<TESScenePhaseEvent>*) override;
    BSTEventResult OnEvent(const TESTopicInfoEvent*, const EventDispatcher<TESTopicInfoEvent>*) override;

    void OnQuestUpdate(const NotifyQuestUpdate&) noexcept;
    void HoldStage(TESQuest* apQuest, uint16_t aStage) noexcept;
    // The quest's held stages, while it has stages to apply or fragments to wait for. Drops the stages that can't be
    // applied anymore.
    HeldStages* GetHeldStages(uint32_t aQuestFormId, TESQuest* apQuest) noexcept;
    void NotifyOverlayOfQuestUpdate(uint32_t aFormId) noexcept;

    World& m_world;
    // Keyed by quest form ID
    Map<uint32_t, HeldStages> m_heldStages{};
    Map<uint32_t, QuestSync::PendingRestart> m_restarts{};
    Map<uint32_t, QuestSync::PendingStart> m_starts{};
    TiltedPhoques::Set<uint32_t> m_remoteStarts{}; // the start event is the other player's, don't send it back

    std::atomic_bool m_shared{};
    std::atomic_bool m_loaded{};
    std::atomic_uint32_t m_session{};
    QuestSync::View m_view{};
    Map<uint32_t, Vector<uint16_t>> m_observed{};
    TiltedPhoques::Set<uint32_t> m_stopped{};
    TiltedPhoques::Set<uint32_t> m_failedStarts{};
    TiltedPhoques::Set<uint32_t> m_inherited{};
    Map<uint32_t, TiltedPhoques::Set<uint16_t>> m_repaired{};
    Map<uint32_t, TiltedPhoques::Set<uint16_t>> m_failedStages{};
    Vector<QuestSync::Listing> m_list{};
    QuestSync::Confirmation m_confirmation{};
    QuestSync::Repair m_job{};
    uint32_t m_repairId{};
    size_t m_unplayed{};
    size_t m_lastUnplayed{};
    std::chrono::steady_clock::time_point m_readySince{};
    std::chrono::steady_clock::time_point m_nextSnapshot{};
    uint16_t m_applied{};
    uint16_t m_unsafe{};
    double m_frameSeconds{};
    uint32_t m_questNonce{};
    bool LiveReady(uint32_t aSession) const noexcept;
    bool QuestReady() const noexcept
    {
        return !m_loaded && m_view.Epoch && m_questNonce && m_questNonce == m_world.GetWorldMemoryService().QuestNonce();
    }
    entt::scoped_connection m_syncConnection;
    entt::scoped_connection m_joinedConnection;
    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_disconnectedConnection;
    entt::scoped_connection m_leftConnection;
    entt::scoped_connection m_questUpdateConnection;
};
