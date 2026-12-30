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

private:
    void OnRequest(const PacketEvent<WorldMemoryRequest>& acPacket) noexcept;
    void OnPlayerJoin(const PlayerJoinEvent& acEvent) noexcept;
    void OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept;
    void OnUpdate(const UpdateEvent&) noexcept;
    void HandleClock(Player& aPlayer, const WorldMemoryRequest& acMessage, bool aHello) noexcept;
    void CheckRestore() noexcept;
    bool Active() const noexcept;
    void Notify(Player& aPlayer, uint32_t aNonce, const char* apNote) const noexcept;
    void Broadcast(const char* apNote) const noexcept;
    bool Save() noexcept;

    World& m_world;
    WorldMemoryState m_state;
    WorldOwner m_owner;
    std::map<uint32_t, uint32_t> m_players;
    std::filesystem::path m_root;
    std::string m_ownerName;
    bool m_invalid{};
    WorldStore::Writes m_writes;
    bool m_restorePending{};
    bool m_ambiguous{};
    WorldStore::ClockCheck m_check;
    uint64_t m_lastReading{};
    uint64_t m_lastCheck{};

    entt::scoped_connection m_requestConnection;
    entt::scoped_connection m_playerJoinConnection;
    entt::scoped_connection m_playerLeaveConnection;
    entt::scoped_connection m_updateConnection;
};
