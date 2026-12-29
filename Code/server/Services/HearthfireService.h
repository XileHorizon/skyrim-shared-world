#pragma once

#include <Events/PacketEvent.h>
#include <Services/HearthfireState.h>
#include <filesystem>

struct World;
struct PlayerLeaveEvent;
struct HearthfireRequest;

struct HearthfireService
{
    HearthfireService(World& aWorld, entt::dispatcher& aDispatcher) noexcept;
    ~HearthfireService() noexcept = default;
    TP_NOCOPYMOVE(HearthfireService);

private:
    void OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept;
    void OnRequest(const PacketEvent<HearthfireRequest>& acPacket) noexcept;
    bool Load() noexcept;

    World& m_world;
    HearthfireState m_state;
    std::filesystem::path m_path;
    TiltedPhoques::Map<uint32_t, uint32_t> m_players; // player -> current Hello nonce
    bool m_enabled{};
    bool m_ready{};
    bool m_writeWarning{};

    entt::scoped_connection m_playerLeaveConnection;
    entt::scoped_connection m_requestConnection;
};
