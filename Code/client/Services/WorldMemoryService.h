#pragma once

#include <Events/EventDispatcher.h>
#include <Games/Events.h>
#include <Services/MemorySession.h>
#include <atomic>
#include <mutex>

struct World;
struct TransportService;
struct Actor;
struct UpdateEvent;
struct ConnectedEvent;
struct DisconnectedEvent;
struct NotifyWorldMemory;

struct WorldMemoryService final : BSTEventSink<TESLoadGameEvent>, BSTEventSink<TESDeathEvent>
{
    WorldMemoryService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    TP_NOCOPYMOVE(WorldMemoryService);

    // Assignment may observe, never mutate an actor. Defer unique NPC corrections to the main update.
    bool KeepDead(uint32_t aId, bool aIncomingDead = false) const noexcept
    {
        return m_enabled && !m_loaded && m_session.KeepDead(aId, aIncomingDead);
    }
    void Observe(Actor* apActor) noexcept;
    void BeforeDiscovery() noexcept;
    bool ConsumeRollbackNotice() noexcept { return m_enabled && !m_loaded && m_session.ConsumeRollbackNotice(); }
    uint32_t QuestNonce() const noexcept { return m_enabled ? m_session.QuestNonce(m_loaded) : 0; }

private:
    bool Managed(Actor* apActor) const noexcept;
    BSTEventResult OnEvent(const TESLoadGameEvent*, const EventDispatcher<TESLoadGameEvent>*) override;
    BSTEventResult OnEvent(const TESDeathEvent*, const EventDispatcher<TESDeathEvent>*) override;

    void OnUpdate(const UpdateEvent&) noexcept;
    void OnConnected(const ConnectedEvent&) noexcept;
    void OnDisconnected(const DisconnectedEvent&) noexcept;
    void OnNotify(const NotifyWorldMemory& acMessage) noexcept;
    void Forget() noexcept;

    World& m_world;
    TransportService& m_transport;
    MemorySession m_session;
    std::atomic_bool m_enabled{};
    std::atomic_bool m_loaded{};
    bool m_loadingNotice{};
    float m_loadClock{-1};
    bool m_clockWarning{};
    std::set<uint32_t> m_checkCorpses;
    std::mutex m_eventLock;
    std::set<uint32_t> m_events;
    std::chrono::steady_clock::time_point m_readySince{};
    std::chrono::steady_clock::time_point m_nextScan{};
    std::chrono::steady_clock::time_point m_nextClock{};

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_connectedConnection;
    entt::scoped_connection m_disconnectedConnection;
    entt::scoped_connection m_notifyConnection;
};
