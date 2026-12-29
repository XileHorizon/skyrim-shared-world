#pragma once

#include <Events/EventDispatcher.h>
#include <Games/Events.h>
#include <Services/HearthfireSession.h>
#include <atomic>
#include <mutex>

struct World;
struct TransportService;
struct UpdateEvent;
struct ConnectedEvent;
struct DisconnectedEvent;
struct NotifyHearthfire;
struct TESObjectREFR;

struct HearthfireService final : BSTEventSink<TESLoadGameEvent>
{
    static constexpr uint8_t kHouseCount = HearthfirePayload::kHouses;
    HearthfireService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept;
    ~HearthfireService() noexcept = default;
    TP_NOCOPYMOVE(HearthfireService);

    [[nodiscard]] bool BlockActivation(TESObjectREFR* apRef) noexcept;

private:
    BSTEventResult OnEvent(const TESLoadGameEvent*, const EventDispatcher<TESLoadGameEvent>*) override;
    void OnUpdate(const UpdateEvent&) noexcept;
    void OnConnected(const ConnectedEvent&) noexcept;
    void OnDisconnected(const DisconnectedEvent&) noexcept;
    void OnNotify(const NotifyHearthfire& acMessage) noexcept;

    void Reset() noexcept;
    void Publish(const HearthfireTools& acPolicy) noexcept;
    void Warn(const char* apMessage) noexcept;
    [[nodiscard]] bool Resolve() noexcept;
    [[nodiscard]] bool ReadBuilt(uint8_t aHouse, Vector<uint32_t>& aBuilt) const noexcept;
    void Show(uint8_t aHouse) noexcept;
    void Restore(uint8_t aHouse) noexcept;

    World& m_world;
    TransportService& m_transport;
    const struct Mod* m_pMod{};
    bool m_missing{};
    bool m_enabled{};
    bool m_warned{};
    HearthfireSession m_session;
    std::chrono::steady_clock::time_point m_nextScan{};

    std::atomic_bool m_loaded{};
    std::atomic_bool m_blocked{};
    std::mutex m_policyMutex;
    HearthfireTools m_policy{};

    entt::scoped_connection m_updateConnection;
    entt::scoped_connection m_connectedConnection;
    entt::scoped_connection m_disconnectedConnection;
    entt::scoped_connection m_notifyConnection;
};
