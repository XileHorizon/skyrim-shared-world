#pragma once

#include <Events/PacketEvent.h>
#include <Structs/GameId.h>
#include <Services/PartyService.h>

struct World;
struct UpdateEvent;
struct RequestQuestUpdate;

struct QuestSyncRequest;
class QuestService
{
public:
    QuestService(World& aWorld, entt::dispatcher& aDispatcher);

    static bool Enabled() noexcept;
    static bool SyncMisc() noexcept;
    void Reset(PartyService::Party& aParty, bool aOwnerLoading = false) noexcept;

private:
    void OnSync(const PacketEvent<QuestSyncRequest>& acMessage) noexcept;
    uint32_t m_epoch{};
    entt::scoped_connection m_syncConnection;
    void OnQuestChanges(const PacketEvent<RequestQuestUpdate>& aChanges) noexcept;

    World& m_world;

    entt::scoped_connection m_questUpdateConnection;
    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_joinConnection;
};
