#include <GameServer.h>
#include <Components.h>

#include <World.h>
#include <Services/QuestService.h>

#include <Messages/RequestQuestUpdate.h>
#include <Messages/NotifyQuestUpdate.h>

#include <Services/WorldMemoryService.h>
#include <Messages/QuestSyncRequest.h>
#include <Messages/NotifyQuestSync.h>
#include <Structs/QuestSyncPolicy.h>
#include <Setting.h>
namespace
{
Console::Setting bSharedQuests{"Gameplay:bSharedQuests", "Follow the world owner's quests and party leadership (requires sWorldOwner)", false};
Console::Setting bEnableMiscQuestSync{"Gameplay:bEnableMiscQuestSync", "(Experimental) Syncs miscellaneous quests when possible", false};

}

QuestService::QuestService(World& aWorld, entt::dispatcher& aDispatcher)
    : m_world(aWorld)
{
    bSharedQuests.flags = bSharedQuests.flags | Console::SettingsFlags::kLocked;
    m_syncConnection = aDispatcher.sink<PacketEvent<QuestSyncRequest>>().connect<&QuestService::OnSync>(this);
    m_questUpdateConnection = aDispatcher.sink<PacketEvent<RequestQuestUpdate>>().connect<&QuestService::OnQuestChanges>(this);
}

bool QuestService::Enabled() noexcept
{
    return bSharedQuests && GameServer::Get()->GetWorld().ctx().at<WorldMemoryService>().Enabled();
}

bool QuestService::SyncMisc() noexcept
{
    return bEnableMiscQuestSync;
}

void QuestService::Reset(PartyService::Party& aParty, bool aOwnerLoading) noexcept
{
    if (!Enabled())
        return;

    const auto& memory = m_world.ctx().at<WorldMemoryService>();
    aParty.QuestOpen = memory.Verified(aParty.LeaderPlayerId);
    if (!++m_epoch)
        ++m_epoch;
    aParty.QuestEpoch = m_epoch;
    NotifyQuestSync reset;
    reset.Data.Epoch = aParty.QuestEpoch;
    for (Player* pMember : aParty.Members)
    {
        const bool cOwner = pMember->GetId() == aParty.LeaderPlayerId && aParty.QuestOpen;
        reset.Data.Kind = aOwnerLoading ? QuestSnapshot::Type::OwnerLoading : !aParty.QuestOpen ? QuestSnapshot::Type::Pause : cOwner ? QuestSnapshot::Type::Publish : QuestSnapshot::Type::Reset;
        reset.Nonce = memory.ActiveNonce(pMember->GetId());
        pMember->Send(reset);
    }
}

void QuestService::OnSync(const PacketEvent<QuestSyncRequest>& acMessage) noexcept
{
    if (!Enabled())
        return;

    auto* pPlayer = acMessage.GetSender();
    auto* pParty = m_world.GetPartyService().GetPlayerParty(pPlayer);
    if (!pParty)
        return;

    const auto& data = acMessage.Packet.Data;
    using Type = QuestSnapshot::Type;
    const auto& memory = m_world.ctx().at<WorldMemoryService>();
    const uint32_t nonce = memory.ActiveNonce(pPlayer->GetId());
    if (!nonce)
        return;
    if (data.Kind == Type::Hello && data.Valid() && data.Epoch == nonce)
    {
        Reset(*pParty);
        return;
    }

    const bool cOwner = pParty->QuestOpen && memory.Verified(pPlayer->GetId()) && pParty->LeaderPlayerId == pPlayer->GetId();
    if (QuestSync::AcceptSnapshot(cOwner, pParty->QuestEpoch, data))
    {
        NotifyQuestSync notify;
        notify.Data = data;
        for (Player* pGuest : pParty->Members)
        {
            notify.Nonce = memory.ActiveNonce(pGuest->GetId());
            if (pGuest != pPlayer && notify.Nonce)
                pGuest->Send(notify);
        }
        spdlog::debug("[QuestSync] owner snapshot epoch={} quests={}", data.Epoch, data.Quests.size());
    }
    else if (!cOwner && data.Kind == Type::Report && data.Epoch == pParty->QuestEpoch && data.Valid())
    {
        spdlog::info("[QuestSync] {} epoch={} applied={} unsafe={}", pPlayer->GetUsername().c_str(), data.Epoch, data.Applied, data.Unsafe);
    }
}

void QuestService::OnQuestChanges(const PacketEvent<RequestQuestUpdate>& acMessage) noexcept
{
    const auto& message = acMessage.Packet;

    auto* pPlayer = acMessage.pPlayer;

    auto& questComponent = pPlayer->GetQuestLogComponent();
    auto& entries = questComponent.QuestContent.Entries;

    PartyService::Party* pParty = m_world.GetPartyService().GetPlayerParty(pPlayer);
    auto questIt = std::find_if(entries.begin(), entries.end(), [&message](const auto& e) { return e.Id == message.Id; });

    NotifyQuestUpdate notify{};
    notify.Id = message.Id;
    notify.Stage = message.Stage;
    notify.Status = message.Status;
    notify.ClientQuestType = message.ClientQuestType;

    if (notify.ClientQuestType == 0 ||  notify.ClientQuestType == 6) // Types None or Miscellaneous. Hard-coded to avoid client header file.
    {
        if (!bEnableMiscQuestSync)
            return;
        spdlog::debug("{}: syncing type none/misc quest to party, gameId {:X} questStage {} questStatus {} questType {}",
                     __FUNCTION__, notify.Id.LogFormat(), notify.Stage, notify.Status, notify.ClientQuestType);
    }

    // Only snapshots need verified authority. Keep the ordinary live path
    // open in both directions, even if the ledger cannot be read.
    const bool shared = Enabled();
    if (shared && pParty && !pParty->Relay.Accept(message.Id, message.Stage, message.Status == RequestQuestUpdate::Started,
                                                   message.Status == RequestQuestUpdate::Stopped))
        return;

    if (message.Status == RequestQuestUpdate::Started || message.Status == RequestQuestUpdate::StageUpdate)
    {
        // in order to prevent bugs when a quest is in progress
        // and being updated we add it as a new quest record to
        // maintain a proper remote questlog state.
        if (questIt == entries.end())
        {
            auto& newQuest = entries.emplace_back();
            newQuest.Id = message.Id;
            newQuest.Stage = message.Stage;

            if (message.Status == RequestQuestUpdate::Started)
            {
                spdlog::debug("Started quest: {:X} stage: {}", message.Id.LogFormat(), message.Stage);

                notify.Status = NotifyQuestUpdate::Started;
            }
            else
            {
                notify.Status = NotifyQuestUpdate::StageUpdate;
            }
        }
        else
        {
            spdlog::debug("Updated quest: {:X}, stage: {}", message.Id.LogFormat(), message.Stage);

            auto& record = *questIt;
            record.Id = message.Id;
            record.Stage = message.Stage;

            // Never convert an explicit new run into an ordinary (possibly late) stage.
            if (!Enabled())
                notify.Status = NotifyQuestUpdate::StageUpdate;
        }
    }
    else if (message.Status == RequestQuestUpdate::Stopped)
    {
        spdlog::debug("Stopped quest: {:X}, stage: {}", message.Id.LogFormat(), message.Stage);

        if (questIt != entries.end())
            entries.erase(questIt);
        else
            spdlog::warn("Unable to delete quest object {:X}", message.Id.LogFormat());

        notify.Status = NotifyQuestUpdate::Stopped;
    }

    const auto& partyComponent = acMessage.pPlayer->GetParty();
    if (!pParty)
        return;

    // Stock mode still updates the player's log before deduplicating stages.
    if (!shared && !pParty->Relay.Accept(message.Id, message.Stage, message.Status != RequestQuestUpdate::StageUpdate, false))
        return;

    GameServer::Get()->SendToParty(notify, partyComponent, acMessage.GetSender());
}
