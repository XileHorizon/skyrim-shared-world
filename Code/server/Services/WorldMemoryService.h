#pragma once

#include <Events/PacketEvent.h>
#include <Services/WorldMemoryState.h>

struct World;
struct Player;
struct GameId;
struct PlayerLeaveEvent;
struct UpdateEvent;
struct WorldMemoryRequest;
struct NotifyWorldMemory;

/**
 * @brief Remembers which unique characters died, so every player's game agrees even if they were away at the time.
 *
 * It follows the saves of one player, the world owner (Gameplay:sWorldOwner): when they load an older save, the deaths
 * after it are undone for everyone. Kept in world_memory.txt next to the server, with dated copies in
 * world_memory_backups. To go back to one of those by hand, copy it to world_memory_restore.txt.
 * Off while no world owner is set.
 */
struct WorldMemoryService
{
    WorldMemoryService(World& aWorld, entt::dispatcher& aDispatcher) noexcept;
    ~WorldMemoryService() noexcept;

    TP_NOCOPYMOVE(WorldMemoryService);

    static bool HasOwner() noexcept;
    static bool IsOwner(Player* apPlayer) noexcept;

private:
    void OnRequest(const PacketEvent<WorldMemoryRequest>& acPacket) noexcept;
    void OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept;
    void OnUpdate(const UpdateEvent&) noexcept;

    void HandleOwnerClock(float aClock, bool aNewSession) noexcept;
    void CheckRestoreFile() noexcept;
    [[nodiscard]] NotifyWorldMemory MakeNotify(const char* acpNote) const noexcept;
    void Broadcast(const char* acpNote) const noexcept;

    void Save() noexcept;
    void Backup(const WorldMemoryState& acState, const char* acpReason) const noexcept;

    World& m_world;
    WorldMemoryState m_state;
    TiltedPhoques::Set<uint32_t> m_players; // players who said Hello
    uint32_t m_ownerId{};                   // the world owner's player id while they're here
    bool m_refusedNoted{};
    bool m_dirty{};
    uint64_t m_lastCheck{};
    uint64_t m_lastSave{};

    entt::scoped_connection m_requestConnection;
    entt::scoped_connection m_playerLeaveConnection;
    entt::scoped_connection m_updateConnection;
};
