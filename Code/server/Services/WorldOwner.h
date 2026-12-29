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
    bool Ready() const { return Connections.empty() || (Connections.size() == 1 && Confirmed); }

    std::set<uint32_t> Connections;
    bool Confirmed{};
};
