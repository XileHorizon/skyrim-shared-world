#pragma once

#include <Events/PacketEvent.h>
#include <Services/WorldMemoryState.h>
#include <Services/WorldOwner.h>
#include <Services/WorldStore.h>

struct World;
struct Player;
struct GameId;
struct PlayerJoinEvent;
struct PlayerLeaveEvent;
struct UpdateEvent;
struct WorldMemoryRequest;
struct NotifyWorldMemory;

struct WorldMemoryService
{
    WorldMemoryService(World& aWorld, entt::dispatcher& aDispatcher) noexcept;
    ~WorldMemoryService() noexcept;
    TP_NOCOPYMOVE(WorldMemoryService);

    bool Enabled() const noexcept { return !m_ownerName.empty(); }

    bool Verified(uint32_t aId) const noexcept { return m_owner.CanPublish(aId, ActiveNonce(aId) != 0); }
    uint32_t ActiveNonce(uint32_t aId) const noexcept
    {
        const auto it = m_players.find(aId);
        return it != m_players.end() ? it->second.ActiveNonce(Active()) : 0;
    }

private:
    void OnRequest(const PacketEvent<WorldMemoryRequest>& acPacket) noexcept;
    void OnPlayerJoin(const PlayerJoinEvent& acEvent) noexcept;
    void OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept;
    void OnUpdate(const UpdateEvent&) noexcept;
    void HandleClock(Player& aPlayer, const WorldMemoryRequest& acMessage, bool aHello) noexcept;
    void CheckRestore() noexcept;
    bool Active() const noexcept;
    void Notify(Player& aPlayer, WorldPeer& aPeer, const char* apNote) noexcept;
    void Broadcast(const char* apNote, bool aOwnerNoteOnly = false) noexcept;
    bool Save() noexcept;

    World& m_world;
    WorldMemoryState m_state;
    WorldOwner m_owner;
    std::set<uint32_t> m_rollbackNotices;
    std::set<WorldMemoryState::Key> m_recheck;
    std::map<uint32_t, WorldPeer> m_players;
    std::filesystem::path m_root;
    std::string m_ownerName;
    bool m_invalid{};
    WorldStore::Writes m_writes;
    bool m_restorePending{};
    bool m_enrollPending{};
    bool m_ambiguous{};
    WorldStore::ClockCheck m_check;
    uint64_t m_lastReading{};
    uint64_t m_lastCheck{};

    entt::scoped_connection m_requestConnection;
    entt::scoped_connection m_playerJoinConnection;
    entt::scoped_connection m_playerLeaveConnection;
    entt::scoped_connection m_updateConnection;
};
