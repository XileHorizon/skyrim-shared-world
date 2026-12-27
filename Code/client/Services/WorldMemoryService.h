#pragma once

#include <Events/EventDispatcher.h>
#include <Games/Events.h>

#include <atomic>

struct World;
struct TransportService;
struct Actor;
struct UpdateEvent;
struct ConnectedEvent;
struct DisconnectedEvent;
struct NotifyWorldMemory;

/**
 * @brief Keeps this game in step with who the shared world remembers as dead (see the server's WorldMemoryService).
 *
 * Only unique characters count: guards, bandits and anyone else who respawns are left alone, and so are players and
 * characters this game protects as essential. A death is reported when we saw them alive first, so a corpse from an
 * older or newer save never counts as news. The game clock goes along so the server notices an older save.
 */
struct WorldMemoryService final : BSTEventSink<TESLoadGameEvent>
{
    WorldMemoryService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    ~WorldMemoryService() noexcept = default;

    TP_NOCOPYMOVE(WorldMemoryService);

    // Before the server hears about an actor that just loaded: make it match what the world remembers.
    void Apply(Actor* apActor) noexcept;

private:
    BSTEventResult OnEvent(const TESLoadGameEvent*, const EventDispatcher<TESLoadGameEvent>*) override;

    void OnUpdate(const UpdateEvent&) noexcept;
    void OnConnected(const ConnectedEvent&) noexcept;
    void OnDisconnected(const DisconnectedEvent&) noexcept;
    void OnNotify(const NotifyWorldMemory& acMessage) noexcept;

    void Forget() noexcept;
    [[nodiscard]] static bool Counts(Actor* apActor) noexcept;

    World& m_world;
    TransportService& m_transport;

    TiltedPhoques::Set<uint32_t> m_dead{};      // reference form ids in this game
    TiltedPhoques::Set<uint32_t> m_undone{};
    TiltedPhoques::Set<uint32_t> m_seenAlive{}; // since this save was loaded
    TiltedPhoques::Set<uint32_t> m_handled{};   // killed, brought back or skipped because of the memory, once each

    std::atomic_bool m_loaded{};
    bool m_helloSent{};
    bool m_answered{}; // the server's lists arrived: until then nothing we see is reported
    std::chrono::steady_clock::time_point m_readySince{};
    std::chrono::steady_clock::time_point m_nextScan{};
    std::chrono::steady_clock::time_point m_nextClock{};

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_connectedConnection;
    entt::scoped_connection m_disconnectedConnection;
    entt::scoped_connection m_notifyConnection;
};
