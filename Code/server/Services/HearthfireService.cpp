#include <Services/HearthfireService.h>
#include <Services/WorldFiles.h>
#include <GameServer.h>
#include <World.h>
#include <Events/PlayerLeaveEvent.h>
#include <Messages/HearthfireRequest.h>
#include <Messages/NotifyHearthfire.h>
#include <Setting.h>
#include <fstream>

// Defined once in GameServer.cpp, also used for the authentication settings.
extern Console::Setting<bool> bSharedHouses;

namespace
{
enum class FileResult
{
    Missing,
    Read,
    Error
};

FileResult Read(const std::filesystem::path& acPath, size_t aLimit, std::string& aData) noexcept
{
    std::error_code error;
    const auto cStatus = std::filesystem::symlink_status(acPath, error);
    if (cStatus.type() == std::filesystem::file_type::not_found && (!error || error == std::errc::no_such_file_or_directory))
        return FileResult::Missing;
    if (error || !std::filesystem::is_regular_file(cStatus))
        return FileResult::Error;
    const auto cSize = std::filesystem::file_size(acPath, error);
    if (error || !cSize || cSize > aLimit)
        return FileResult::Error;

    std::ifstream file(acPath, std::ios::binary);
    aData.resize(static_cast<size_t>(cSize));
    if (!file.read(aData.data(), static_cast<std::streamsize>(cSize)) || file.peek() != std::char_traits<char>::eof() || file.bad())
        return FileResult::Error;
    return FileResult::Read;
}

void Send(Player* apPlayer, const HearthfirePayload& acPayload) noexcept
{
    NotifyHearthfire notify;
    notify.Payload = acPayload;
    apPlayer->Send(notify);
}

void Pause(Player* apPlayer, uint32_t aNonce) noexcept
{
    HearthfirePayload paused;
    paused.Kind = HearthfireKind::Paused;
    paused.Nonce = aNonce;
    Send(apPlayer, paused);
}
} // namespace

HearthfireService::HearthfireService(World& aWorld, entt::dispatcher& aDispatcher) noexcept
    : m_world(aWorld)
    , m_playerLeaveConnection(aDispatcher.sink<PlayerLeaveEvent>().connect<&HearthfireService::OnPlayerLeave>(this))
    , m_requestConnection(aDispatcher.sink<PacketEvent<HearthfireRequest>>().connect<&HearthfireService::OnRequest>(this))
{
    // Lock before accepting console input; changing the feature requires a restart.
    bSharedHouses.flags = bSharedHouses.flags | Console::SettingsFlags::kLocked;
    m_enabled = bSharedHouses;
    if (m_enabled)
    {
        m_ready = Load();
        if (!m_ready)
            spdlog::error("[Hearthfire] Cannot safely load houses or apply release. Sharing paused; check files and restart.");
    }
}

void HearthfireService::OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept
{
    m_players.erase(acEvent.pPlayer->GetId());
}

void HearthfireService::OnRequest(const PacketEvent<HearthfireRequest>& acPacket) noexcept
{
    const auto& cReport = acPacket.Packet.Payload;
    if (!m_enabled || !acPacket.Packet.Valid())
        return;

    Player* pPlayer = acPacket.pPlayer;
    const uint32_t cId = pPlayer->GetId();
    const String& cName = pPlayer->GetUsername();
    if (cReport.Kind == HearthfireKind::Hello)
        m_players.erase(cId);
    else if (!m_players.contains(cId) || m_players.at(cId) != cReport.Nonce)
        return;

    bool ambiguous = false;
    for (Player* pOther : m_world.GetPlayerManager())
    {
        if (pOther != pPlayer && pOther->GetUsername() == cName)
        {
            ambiguous = true;
            if (m_players.contains(pOther->GetId()))
            {
                Pause(pOther, m_players.at(pOther->GetId()));
                m_players.erase(pOther->GetId());
            }
        }
    }
    if (!m_ready || ambiguous || cName != cReport.Owner)
    {
        m_players.erase(cId);
        Pause(pPlayer, cReport.Nonce);
        return;
    }
    if (cReport.Kind == HearthfireKind::Hello)
    {
        m_players.emplace(cId, cReport.Nonce);
        for (uint8_t house = 0; house < HearthfirePayload::kHouses; ++house)
            Send(pPlayer, m_state.Snapshot(house, cReport.Nonce));
        return;
    }

    const auto cCurrent = m_state.Snapshot(cReport.House, cReport.Nonce);
    HearthfireState next = m_state;
    if (cCurrent == cReport || !next.Update(cName, cReport))
    {
        Send(pPlayer, cCurrent);
        return;
    }
    if (!WorldFiles::Write(m_path, next.Encode()))
    {
        if (!m_writeWarning)
            spdlog::error("[Hearthfire] Save failed; retaining the last verified houses. Owner will retry.");
        m_writeWarning = true;
        m_players.erase(cId);
        Pause(pPlayer, cReport.Nonce);
        return;
    }
    m_writeWarning = false;
    m_state = std::move(next);
    spdlog::info("[Hearthfire] Saved plot {} ({} pieces)", cReport.House, cReport.Built.size());
    for (const auto& [id, nonce] : m_players)
    {
        if (Player* pRecipient = m_world.GetPlayerManager().GetById(id))
            Send(pRecipient, m_state.Snapshot(cReport.House, nonce));
    }
}

bool HearthfireService::Load() noexcept
{
    const auto cRoot = WorldFiles::Root();
    if (!cRoot.is_absolute())
        return false;
    m_path = cRoot / "hearthfire_houses.bin";
    const auto cRelease = cRoot / "hearthfire_release.txt";
    spdlog::info("[Hearthfire] State: {}; optional startup release: {}", m_path.string(), cRelease.string());

    std::string bytes, request;
    const FileResult cState = Read(m_path, HearthfireState::kMaxBytes, bytes);
    if (cState == FileResult::Error || (cState == FileResult::Read && !m_state.Parse(bytes)))
        return false;
    const FileResult cRequest = Read(cRelease, HearthfirePayload::kMaxName + 4, request);
    if (cRequest == FileResult::Missing)
        return true;
    HearthfireState next = m_state;
    if (cRequest != FileResult::Read || !next.Release(request))
        return false;

    // Preserve all original records, including any secondary owners from legacy servers.
    std::error_code error;
    for (unsigned i = 1; i <= 10000; ++i)
    {
        const auto cBackup = cRoot / ("hearthfire_before_release_" + std::to_string(i) + ".bin");
        const auto cStatus = std::filesystem::symlink_status(cBackup, error);
        if (error && error != std::errc::no_such_file_or_directory)
            return false;
        if (cStatus.type() != std::filesystem::file_type::not_found)
            continue;
        if (!WorldFiles::Write(cBackup, bytes) || !WorldFiles::Write(m_path, next.Encode()))
            return false;
        spdlog::info("[Hearthfire] Plot released; previous state: {}", cBackup.string());
        if (!std::filesystem::remove(cRelease, error))
        {
            spdlog::error("[Hearthfire] Release committed. Remove the already-applied request before restarting.");
            return false;
        }
        m_state = std::move(next);
        return true;
    }
    return false;
}
