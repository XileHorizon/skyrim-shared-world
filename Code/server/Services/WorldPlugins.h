#pragma once

#include "WorldMemoryState.h"
#include <set>

// Only the sender's actual mappings, never the union of all players' plugins.
struct WorldPlugins
{
    std::map<std::string, std::pair<uint32_t, bool>> ByName;
    bool Valid{true};

    template <class Names, class Ids, class Mods>
    WorldPlugins(const Names& acNames, const Ids& acIds, const Mods& acStandard, const Mods& acLite)
    {
        std::set<uint32_t> unique;
        Valid = acNames.size() == acIds.size() && !acNames.empty();
        for (size_t i = 0; Valid && i < acNames.size(); ++i)
        {
            const auto matches = [&](const auto& acList)
            {
                const auto it = acList.find(acNames[i]);
                return it != acList.end() && it->second.id == acIds[i];
            };
            const bool lite = matches(acLite);
            const auto name = WorldMemoryState::Canonical({acNames[i].data(), acNames[i].size()});
            Valid = acIds[i] < 65535 && unique.insert(acIds[i]).second && lite != matches(acStandard) &&
                    WorldMemoryState::ValidKey({name, 1}, lite) &&
                    ByName.emplace(name, std::make_pair(acIds[i], lite)).second;
        }
    }

    bool Lookup(uint32_t aMod, uint32_t aBase, WorldMemoryState::Key& aKey) const
    {
        for (const auto& [name, mod] : ByName)
            if (mod.first == aMod)
            {
                aKey = {name, aBase};
                return Valid && WorldMemoryState::ValidKey(aKey, mod.second);
            }
        return false;
    }
};
