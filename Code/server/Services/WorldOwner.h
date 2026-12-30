#pragma once
#include <cstdint>
#include <set>

// A connection with the configured name pauses the world even before Hello.
// A duplicate or failed identity check requires a fresh reading from the sole survivor.
struct WorldOwner
{
    void Join(uint32_t aId) { Connections.insert(aId); Confirmed = false; }
    void Leave(uint32_t aId) { Connections.erase(aId); Confirmed = false; }
    bool Sole(uint32_t aId) const { return Connections.size() == 1 && Connections.contains(aId); }
    bool CanPublish(uint32_t aId, bool aActive) const { return aActive && Confirmed && Sole(aId); }
    bool Ready() const { return Connections.empty() || (Connections.size() == 1 && Confirmed); }

    std::set<uint32_t> Connections;
    bool Confirmed{};
};

// Global memory may be healthy while a particular player is missing
// plugins. Only the recipient of an Active reply has a snapshot nonce.
struct WorldPeer
{
    uint32_t Nonce{};
    bool Granted{};
    double Load{-1};
    bool Reconnect{true};
    double ConfirmedLoad{-1};

    uint32_t ActiveNonce(bool aHealthy) const noexcept { return aHealthy && Granted ? Nonce : 0; }
};
