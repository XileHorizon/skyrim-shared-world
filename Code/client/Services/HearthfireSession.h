#pragma once

#include <Structs/HearthfireTypes.h>
#include <array>
#include <algorithm>

// Per-save handshake. Do not consult any plot until all three answers have arrived.
struct HearthfireSession
{
    std::array<HearthfirePayload, HearthfirePayload::kHouses> Answers{};
    // Only flags actually changed in this save may be restored on disconnect.
    TiltedPhoques::Map<uint32_t, bool> Changed[HearthfirePayload::kHouses]{};
    uint32_t Nonce{};
    String Name{};

    void Reset() noexcept
    {
        for (auto& changed : Changed)
            changed.clear();
        Name.clear();
        Retry();
    }

    // A failed write or ambiguous identity revokes authority, not our undo log.
    void Retry() noexcept
    {
        Answers = {};
        if (!++Nonce)
            ++Nonce;
    }

    bool Accept(const HearthfirePayload& acReply) noexcept
    {
        if (!acReply.Valid() || Name.empty() || acReply.Nonce != Nonce ||
            (acReply.Kind != HearthfireKind::State && acReply.Kind != HearthfireKind::Clear))
            return false;
        Answers[acReply.House] = acReply;
        return true;
    }

    bool Ready() const noexcept
    {
        for (const auto& cAnswer : Answers)
            if (cAnswer.Kind == HearthfireKind::Invalid)
                return false;
        return true;
    }

    bool WantsPiece(uint8_t aHouse, uint32_t aPiece) const noexcept
    {
        const auto& cBuilt = Answers[aHouse].Built;
        return std::binary_search(cBuilt.begin(), cBuilt.end(), aPiece);
    }

    // The server name reserves the plot, but isn't proof that this save
    // owns it. First claims still require the actual deed.
    bool CanReport(uint8_t aHouse, const char* apName, bool aDeed, bool aSiteEnabled) const noexcept
    {
        if (aHouse >= Answers.size() || !Ready() || !apName || !*apName || Name != apName)
            return false;
        if (Answers[aHouse].Kind == HearthfireKind::Clear)
            return aDeed;
        return CanBuild(aHouse, apName) && (aDeed || aSiteEnabled);
    }

    bool CanBuild(uint8_t aHouse, const char* apName) const noexcept
    {
        return aHouse < Answers.size() && apName && *apName && Name == apName && Ready() && Answers[aHouse].Owner == Name;
    }
};

// Main-thread snapshot consumed by the potentially off-thread activation hook.
struct HearthfireTools
{
    bool Enabled{};
    uint32_t Prefix{};
    struct Plot
    {
        bool Allowed{};
        bool Located{};
        float X{};
        float Y{};
        uint32_t Interiors[2]{};
    } Plots[HearthfirePayload::kHouses]{};

    bool Allows(uint32_t aCell, float aX, float aY) const noexcept
    {
        if (!aCell)
            return false;
        for (const auto& cPlot : Plots)
            if (aCell == cPlot.Interiors[0] || aCell == cPlot.Interiors[1])
                return cPlot.Allowed;

        // Exterior tools belong to the nearest plot within this radius. Reject
        // unknown or ambiguous locations rather than unlocking a guest's tools.
        constexpr float kPlotRadius = 6000.f;
        bool allowed = false;
        for (const auto& cPlot : Plots)
        {
            const float cDx = cPlot.X - aX;
            const float cDy = cPlot.Y - aY;
            if (cPlot.Located && cDx * cDx + cDy * cDy < kPlotRadius * kPlotRadius)
            {
                if (allowed || !cPlot.Allowed)
                    return false;
                allowed = true;
            }
        }
        return allowed;
    }
};
