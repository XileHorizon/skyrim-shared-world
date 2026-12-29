#pragma once

#include <Structs/HearthfireTypes.h>
#include <array>
#include <algorithm>

// Preserve HHF1, including any secondary records from an old server. They have no
// authority and are never promoted. Only an explicit release clears the plot.
struct HearthfireState
{
    static constexpr uint32_t kMagic = 0x31464848;
    static constexpr size_t kMaxOwners = 64;
    static constexpr size_t kMaxBytes = 1024 * 1024;
    std::array<Vector<HearthfirePayload>, HearthfirePayload::kHouses> Houses{};

    HearthfirePayload Snapshot(uint8_t aHouse, uint32_t aNonce) const noexcept
    {
        HearthfirePayload result;
        if (!Houses[aHouse].empty())
            result = Houses[aHouse].front();
        else
        {
            result.Kind = HearthfireKind::Clear;
            result.House = aHouse;
        }
        result.Nonce = aNonce;
        return result;
    }

    bool Update(const String& acName, const HearthfirePayload& acReport) noexcept
    {
        if (!acReport.ValidState() || acReport.Owner != acName)
            return false;
        auto& owners = Houses[acReport.House];
        if (!owners.empty() && owners.front().Owner != acName)
            return false;
        if (owners.empty())
        {
            if (acReport.Built.empty())
                return false;
            owners.emplace_back();
        }
        owners.front() = acReport;
        owners.front().Nonce = 0;
        return true;
    }

    // Single line: zero-based plot number, a space and the exact current owner's name.
    bool Release(std::string_view aRequest) noexcept
    {
        if (aRequest.ends_with('\n'))
            aRequest.remove_suffix(1);
        if (aRequest.ends_with('\r'))
            aRequest.remove_suffix(1);
        if (aRequest.size() < 3 || aRequest[0] < '0' || aRequest[0] > '2' || aRequest[1] != ' ')
            return false;
        auto& owners = Houses[aRequest[0] - '0'];
        if (owners.empty() || std::string_view(owners.front().Owner) != aRequest.substr(2))
            return false;
        owners.clear();
        return true;
    }

    bool Parse(std::string_view aBytes) noexcept
    {
        if (aBytes.size() < 7 || aBytes.size() > kMaxBytes)
            return false;
        TiltedPhoques::Buffer buffer(reinterpret_cast<const uint8_t*>(aBytes.data()), aBytes.size());
        TiltedPhoques::Buffer::Reader reader(&buffer);
        uint64_t magic{};
        if (!reader.ReadBits(magic, 32) || magic != kMagic)
            return false;
        HearthfireState parsed;
        for (uint8_t house = 0; house < Houses.size(); ++house)
        {
            auto& owners = parsed.Houses[house];
            uint64_t count{};
            // The limit is below 128, so a canonical varint must take one byte.
            if (!reader.ReadBits(count, 8) || count > kMaxOwners)
                return false;
            for (uint64_t i = 0; i < count; ++i)
            {
                HearthfirePayload record;
                if (!HearthfirePayload::ReadRecord(reader, record) || !record.ValidState() || record.House != house ||
                    std::any_of(owners.begin(), owners.end(), [&](const auto& acOther) { return acOther.Owner == record.Owner; }))
                    return false;
                owners.push_back(std::move(record));
            }
        }
        if (reader.GetBytePosition() != aBytes.size())
            return false;
        *this = std::move(parsed);
        return true;
    }

    std::string Encode() const noexcept
    {
        size_t size = 7;
        for (const auto& cOwners : Houses)
            for (const auto& cOwner : cOwners)
                size += 8 + cOwner.Owner.size() + 4 * cOwner.Built.size();

        TiltedPhoques::Buffer buffer(size);
        TiltedPhoques::Buffer::Writer writer(&buffer);
        writer.WriteBits(kMagic, 32);
        for (const auto& cOwners : Houses)
        {
            writer.WriteBits(cOwners.size(), 8);
            for (const auto& cOwner : cOwners)
                cOwner.WriteRecord(writer);
        }
        return {reinterpret_cast<const char*>(buffer.GetData()), writer.Size()};
    }
};
