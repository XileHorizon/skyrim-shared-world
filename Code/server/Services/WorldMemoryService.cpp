#include <Services/WorldMemoryService.h>
#include <GameServer.h>
#include <World.h>
#include <Components.h>
#include <Events/PlayerJoinEvent.h>
#include <Events/PlayerLeaveEvent.h>
#include <Events/UpdateEvent.h>
#include <Messages/NotifyWorldMemory.h>
#include <Messages/WorldMemoryRequest.h>
#include <Services/WorldPlugins.h>
#include <Setting.h>
#include <algorithm>

namespace
{
Console::StringSetting sWorldOwner{"Gameplay:sWorldOwner", "Name of the owner whose saves control death memory (restart required); empty disables", ""};
using WorldStore::kFile;
using WorldStore::kBackups;
using State = WorldMemoryState;
using Status = WorldFiles::Status;
using Mode = NotifyWorldMemory::State;

WorldPlugins Plugins(const Player& acPlayer, const ModsComponent& acMods)
{
    return {acPlayer.GetModNames(), acPlayer.GetModIds(), acMods.GetStandardMods(), acMods.GetLiteMods()};
}

}

WorldMemoryService::WorldMemoryService(World& aWorld, entt::dispatcher& aDispatcher) noexcept
    : m_world(aWorld)
    , m_ownerName(sWorldOwner.c_str())
    , m_requestConnection(aDispatcher.sink<PacketEvent<WorldMemoryRequest>>().connect<&WorldMemoryService::OnRequest>(this))
    , m_playerJoinConnection(aDispatcher.sink<PlayerJoinEvent>().connect<&WorldMemoryService::OnPlayerJoin>(this))
    , m_playerLeaveConnection(aDispatcher.sink<PlayerLeaveEvent>().connect<&WorldMemoryService::OnPlayerLeave>(this))
    , m_updateConnection(aDispatcher.sink<UpdateEvent>().connect<&WorldMemoryService::OnUpdate>(this))
{
    sWorldOwner.flags = sWorldOwner.flags | Console::SettingsFlags::kLocked;
    if (!Enabled())
        return;
    m_root = WorldFiles::Root();
    std::string text;
    const auto status = m_root.empty() ? Status::Error : WorldFiles::Read(m_root / kFile, text);
    m_invalid = status == Status::Error || (status == Status::Ok && !m_state.FromText(text));
    spdlog::info("[WorldMemory] {}", (m_root / kFile).string());
    if (m_invalid)
        spdlog::error("[WorldMemory] Unreadable or invalid ledger; paused. Repair offline and restart.");
    else if (WorldStore::Interrupted(m_root))
    {
        m_invalid = true;
        spdlog::error("[WorldMemory] Interrupted request at {}; paused. Inspect ledger and backup offline before restart.",
                      (m_root / WorldStore::kClaim).string());
    }
    else
    {
        const auto request = m_root / WorldStore::kEnroll;
        m_enrollPending = WorldFiles::Read(request, text) != Status::Missing;
        if (m_enrollPending)
            spdlog::warn("[WorldMemory] Enrollment pending at {}; waiting for the sole matching owner.", request.string());
        else
            CheckRestore();
    }
}

WorldMemoryService::~WorldMemoryService() noexcept
{
    if (m_writes.Dirty && !m_invalid)
        Save();
}

bool WorldMemoryService::Active() const noexcept
{
    return Enabled() && !m_invalid && !m_writes.Failed && !m_restorePending && !m_enrollPending && !m_ambiguous &&
           m_owner.Ready() && m_state.HasClock() && m_state.Identity() && !m_state.IsPaused();
}

void WorldMemoryService::OnPlayerJoin(const PlayerJoinEvent& acEvent) noexcept
{
    if (!Enabled() || acEvent.pPlayer->GetUsername() != m_ownerName.c_str())
        return;
    m_owner.Join(acEvent.pPlayer->GetId());
    m_state.OwnerLeft();
    m_ambiguous = m_owner.Connections.size() > 1;
    Broadcast(m_ambiguous ? "Duplicate world owners. Memory paused." : "Checking the world owner's save.");
}

void WorldMemoryService::OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept
{
    const uint32_t id = acEvent.pPlayer->GetId();
    m_players.erase(id);
    m_rollbackNotices.erase(id);
    if (!m_owner.Connections.contains(id))
        return;
    m_ambiguous = m_ambiguous || !m_owner.Confirmed || m_state.IsPaused();
    m_owner.Leave(id);
    m_state.OwnerLeft();
    if (m_writes.Dirty && !m_invalid)
        Save();
    Broadcast(Active() ? "World memory resumed." : "World memory paused; waiting for the verified owner.");
}

void WorldMemoryService::OnRequest(const PacketEvent<WorldMemoryRequest>& acPacket) noexcept
{
    const auto& msg = acPacket.Packet;
    if (!Enabled() || !msg.Valid())
        return;
    Player& player = *acPacket.pPlayer;
    const uint32_t id = player.GetId();
    if (msg.Kind == WorldMemoryRequest::Type::Loading)
    {
        if (m_players.contains(id) && msg.Nonce <= m_players.at(id).Nonce)
            return;
        // The first replayed stage can arrive before a fresh Hello, or
        // while the ledger is already paused and no quest epoch changes.
        if (QuestService::Enabled())
            if (auto* pParty = m_world.GetPartyService().GetPlayerParty(&player))
                pParty->Relay.Reset();
        m_players.erase(id);
        m_rollbackNotices.erase(id);
        if (m_owner.Sole(id))
        {
            m_owner.Confirmed = false;
            m_state.OwnerLeft();
            // Signal the boundary even when a ledger fault already closed publication.
            if (QuestService::Enabled())
                if (auto* party = m_world.GetPartyService().GetPlayerParty(&player))
                    m_world.GetQuestService().Reset(*party, true);
            Broadcast("Owner loading a save. Memory paused.", true);
        }
        return;
    }
    const bool hello = msg.Kind == WorldMemoryRequest::Type::Hello;
    if (hello)
    {
        if (m_players.contains(id) && msg.Nonce <= m_players.at(id).Nonce)
            return;
        m_players[id] = WorldPeer{msg.Nonce, false, msg.Load};
    }
    if (!m_players.contains(id) || m_players.at(id).Nonce != msg.Nonce)
        return;
    const bool corpse = msg.Kind == WorldMemoryRequest::Type::LoadedDead;
    if (!corpse && msg.Kind != WorldMemoryRequest::Type::Death)
    {
        if (!m_invalid && m_owner.Sole(id))
            HandleClock(player, msg, hello);
        else if (hello)
            Notify(player, m_players.at(id), Active() ? "" : "World memory paused. Check owner and server log.");
        return;
    }
    if (!ActiveNonce(id))
        return;

    const auto entity = static_cast<entt::entity>(msg.Entity);
    if (!m_world.valid(entity) || !m_world.all_of<CharacterComponent, FormIdComponent, OwnerComponent>(entity) ||
        !m_world.get<OwnerComponent>(entity).IsCurrentOwner(&player, msg.Epoch) ||
        m_world.get<FormIdComponent>(entity).Id != msg.Id || !m_world.get<CharacterComponent>(entity).IsDead())
        return; // a live update or a new grant may still be in flight

    State::Key key;
    if (!Plugins(player, m_world.ctx().at<ModsComponent>()).Lookup(msg.Id.ModId, msg.Id.BaseId, key))
        return;
    if (!m_state.IsDead(key))
    {
        if (corpse)
        {
            if (!m_recheck.contains(key) || !m_state.ConfirmCorpse(key, m_players.at(id).ConfirmedLoad, Verified(id)))
                return;
        }
        else if (!m_state.RecordDeath(key, msg.Name.c_str(), (GameServer::Get()->GetTick() - m_lastReading) / 1000.0))
        {
            m_invalid = true;
            Broadcast("World memory full. Paused; check server.");
            return;
        }
        m_recheck.erase(key);
        if (!Save())
        {
            Broadcast("World memory write failed; paused until saved.");
            return;
        }
        spdlog::info("[WorldMemory] Recorded {}:{:X}", key.first, key.second);
        Broadcast("");
    }
    NotifyWorldMemory ack;
    ack.Nonce = msg.Nonce;
    ack.Mode = Mode::Receipt;
    ack.Ack = msg.Id;
    player.Send(ack);
}

void WorldMemoryService::HandleClock(Player& aPlayer, const WorldMemoryRequest& acMessage, bool aHello) noexcept
{
    const bool wasActive = Active();
    const uint64_t now = GameServer::Get()->GetTick();
    const double elapsed = (now - m_lastReading) / 1000.0;
    m_lastReading = now;
    if (m_enrollPending)
    {
        const uint64_t previous = m_state.Identity();
        const auto result = WorldStore::Enroll(m_root, m_state, acMessage.Identity);
        if (result != WorldStore::RestoreResult::Applied)
        {
            m_invalid = result == WorldStore::RestoreResult::Unconsumed;
            if (m_invalid || !m_ambiguous || aHello)
            {
                spdlog::warn("[WorldMemory] Enrollment {}. Stored: {}, candidate: {}. Check request, restore file and storage.",
                             m_invalid ? "interrupted; inspect world_memory_request.claimed offline" : "not applied", previous, acMessage.Identity);
                Broadcast("Owner enrollment paused; check server log.");
            }
            m_ambiguous = true;
            return;
        }
        m_enrollPending = false;
        spdlog::info("[WorldMemory] Explicit owner enrollment {} -> {} committed; verified before-enroll backup.", previous, acMessage.Identity);
    }
    // Never silently assign a pre-binding ledger to the next character of the same name.
    if ((m_state.HasClock() && !m_state.Identity()) || !m_state.Bind(acMessage.Identity))
    {
        m_owner.Confirmed = false;
        m_state.OwnerLeft();
        if (!m_ambiguous || aHello)
        {
            spdlog::warn("[WorldMemory] Unverified owner. For a confirmed appearance change only, request: enroll {} {}", m_state.Identity(), acMessage.Identity);
            Broadcast("Unverified world owner. Memory paused; check server.");
        }
        m_ambiguous = true;
        return;
    }
    const bool fresh = aHello || !m_owner.Confirmed;
    m_ambiguous = false;
    m_owner.Confirmed = true;
    const bool failed = m_check.BackupFailed;
    auto& peer = m_players.at(aPlayer.GetId());
    if (fresh)
        m_recheck.clear();
    const auto result = m_check.Read(m_root, m_state, acMessage.Clock, fresh, elapsed, peer.Load, peer.Reconnect);
    if (m_check.BackupFailed && (!failed || aHello))
    {
        Broadcast("Backup failed. World memory paused; rollback not applied.");
        return;
    }
    const bool changed = result == State::ClockResult::kRolledBack && !m_check.Undone.empty();
    if (result == State::ClockResult::kRolledBack || result == State::ClockResult::kNormal)
    {
        if (peer.Load >= 0)
        {
            peer.ConfirmedLoad = peer.Load;
            m_recheck = std::move(m_check.Undone);
            peer.Load = -1;
        }
        peer.Reconnect = false;
    }
    if (result == State::ClockResult::kRolledBack && QuestService::Enabled())
    {
        if (auto* pParty = m_world.GetPartyService().GetPlayerParty(&aPlayer))
            for (Player* pGuest : pParty->Members)
                if (pGuest != &aPlayer)
                    m_rollbackNotices.insert(pGuest->GetId());
    }
    if (!m_state.IsPaused())
    {
        m_writes.Dirty = true;
        if (fresh || result == State::ClockResult::kRolledBack)
            Save();
    }
    if (wasActive != Active() || aHello || result == State::ClockResult::kRolledBack)
    {
        // Still broadcast every gate transition. Do not stack transient
        // checking/ready HUD lines on top of the guest's quest summary.
        if (Active())
        {
            Broadcast(changed ? "World rolled back. No NPCs reset." : "", !changed);
        }
        else
        {
            const bool checking = result == State::ClockResult::kUnconfirmed && !m_check.BackupFailed && !m_writes.Failed && !m_restorePending;
            Broadcast("World memory paused. Checking save or server storage.", checking);
        }
    }
}

void WorldMemoryService::Notify(Player& aPlayer, WorldPeer& aPeer, const char* apNote) noexcept
{
    NotifyWorldMemory msg;
    msg.Nonce = aPeer.Nonce;
    msg.Mode = Mode::Pending;
    msg.Note = apNote;
    if (Active())
    {
        const auto mods = Plugins(aPlayer, m_world.ctx().at<ModsComponent>());
        const auto convert = [&](const auto& acKeys, auto& aIds)
        {
            for (const auto& key : acKeys)
            {
                const auto it = mods.ByName.find(key.first);
                if (it == mods.ByName.end() || !State::ValidKey(key, it->second.second))
                    return false;
                aIds.emplace_back(it->second.first, key.second);
            }
            return true;
        };
        auto undone = m_state.Undone();
        if (m_owner.Sole(aPlayer.GetId()) && aPeer.ConfirmedLoad >= 0 && !m_recheck.empty())
        {
            const auto end = std::partition(undone.begin(), undone.end(), [&](const auto& key) { return m_recheck.contains(key); });
            msg.CheckCorpses = static_cast<uint16_t>(end - undone.begin());
        }
        if (mods.Valid && convert(m_state.Dead(), msg.Dead) && convert(undone, msg.Undone))
        {
            msg.Mode = Mode::Active;
            // Defer the guest's one notice until it has an owner snapshot
            // to compare. A failed save or plugin check leaves it pending.
            msg.OwnerRolledBack = m_rollbackNotices.erase(aPlayer.GetId()) != 0;
            if (msg.OwnerRolledBack)
                msg.Note.clear();
        }
        else
        {
            msg.CheckCorpses = 0;
            msg.Dead.clear();
            msg.Undone.clear();
            msg.Note = "World memory paused: missing or ambiguous plugins.";
        }
    }
    aPeer.Granted = msg.Mode == Mode::Active;
    aPlayer.Send(msg);
}

void WorldMemoryService::Broadcast(const char* apNote, bool aOwnerNoteOnly) noexcept
{
    if (*apNote)
        spdlog::info("[WorldMemory] {}", apNote);
    for (auto& [id, peer] : m_players)
        if (Player* pPlayer = m_world.GetPlayerManager().GetById(id))
            Notify(*pPlayer, peer, aOwnerNoteOnly && !m_owner.Sole(id) ? "" : apNote);
    // Send the memory gate before any quest reset or invitation to publish.
    if (!m_players.empty())
        m_world.GetPartyService().RefreshQuestAuthority();
}

bool WorldMemoryService::Save() noexcept
{
    return m_writes.Save(m_root, m_state, GameServer::Get() ? GameServer::Get()->GetTick() : 0);
}

void WorldMemoryService::OnUpdate(const UpdateEvent&) noexcept
{
    if (!Enabled() || m_invalid)
        return;
    const uint64_t now = GameServer::Get()->GetTick();
    if (now - m_lastCheck < 2000)
        return;
    m_lastCheck = now;
    if (m_writes.Due(now))
    {
        const bool failed = m_writes.Failed;
        Save();
        if (m_writes.Failed != failed)
            Broadcast(Active() ? "World memory saved and resumed." : "World memory paused; check storage.");
    }
    CheckRestore();
}

void WorldMemoryService::CheckRestore() noexcept
{
    if (m_enrollPending)
        return;
    using Result = WorldStore::RestoreResult;
    const bool wasPending = m_restorePending;
    const auto result = WorldStore::Restore(m_root, m_state, m_writes);
    m_restorePending = result == Result::Pending;
    if (result == Result::Unconsumed)
    {
        m_invalid = true;
        spdlog::error("[WorldMemory] Interrupted request at {}; paused. Inspect ledger and backup offline.", (m_root / WorldStore::kClaim).string());
        Broadcast("Restore interrupted. Paused; check server log.");
    }
    else if (result == Result::Applied)
    {
        m_recheck.clear();
        Broadcast("Shared world restored. Load matching saves.");
    }
    else if (wasPending != m_restorePending)
        Broadcast(m_restorePending ? "Restore pending. Check the file, owner and backup directory." : "Restore request withdrawn.");
}
