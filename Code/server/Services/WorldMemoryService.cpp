#include <Services/WorldMemoryService.h>

#include <GameServer.h>
#include <World.h>

#include <Events/PlayerLeaveEvent.h>
#include <Events/UpdateEvent.h>

#include <Messages/NotifyWorldMemory.h>
#include <Messages/WorldMemoryRequest.h>

#include <Setting.h>

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

namespace
{
Console::StringSetting sWorldOwner{"Gameplay:sWorldOwner", "Character name of the world owner. The server then remembers which unique characters died, and goes back when this player loads an older save. Leave empty to turn it off", ""};

constexpr char kFile[] = "world_memory.txt";
constexpr char kRestoreFile[] = "world_memory_restore.txt";
constexpr char kBackupFolder[] = "world_memory_backups";
constexpr size_t kMaxBackups = 60;
constexpr uint64_t kCheckInterval = 2000;
constexpr uint64_t kClockSaveInterval = 30000;
constexpr size_t kMaxNameLength = 128;

std::string LowerCase(const String& acText)
{
    std::string text(acText.c_str());
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool ReadFile(const fs::path& acPath, std::string& aText)
{
    std::ifstream file(acPath, std::ios::binary);
    if (!file)
        return false;
    aText.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return !file.bad();
}

bool WriteFile(const fs::path& acPath, const std::string& acText)
{
    fs::path temp = acPath;
    temp += ".tmp";
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        file << acText;
        file.flush();
        if (!file)
            return false;
    }
    std::error_code error;
    fs::rename(temp, acPath, error);
    return !error;
}

// Server mod ids are handed out in the order players bring mods, so what's kept is the plugin's name.
bool ToKey(const ModsComponent& acMods, const GameId& acId, WorldMemoryState::Key& aKey)
{
    for (const auto* pMods : {&acMods.GetStandardMods(), &acMods.GetLiteMods()})
    {
        for (const auto& [name, entry] : *pMods)
        {
            if (entry.id == acId.ModId)
            {
                aKey = {LowerCase(name), acId.BaseId};
                return true;
            }
        }
    }
    return false;
}
} // namespace

bool WorldMemoryService::HasOwner() noexcept
{
    return !sWorldOwner.empty();
}

bool WorldMemoryService::IsOwner(Player* apPlayer) noexcept
{
    return HasOwner() && apPlayer && apPlayer->GetUsername() == sWorldOwner.c_str();
}

WorldMemoryService::WorldMemoryService(World& aWorld, entt::dispatcher& aDispatcher) noexcept
    : m_world(aWorld)
    , m_requestConnection(aDispatcher.sink<PacketEvent<WorldMemoryRequest>>().connect<&WorldMemoryService::OnRequest>(this))
    , m_playerLeaveConnection(aDispatcher.sink<PlayerLeaveEvent>().connect<&WorldMemoryService::OnPlayerLeave>(this))
    , m_updateConnection(aDispatcher.sink<UpdateEvent>().connect<&WorldMemoryService::OnUpdate>(this))
{
    if (sWorldOwner.empty())
    {
        spdlog::info("[WorldMemory]: off (no Gameplay:sWorldOwner)");
        return;
    }

    std::string text;
    if (ReadFile(kFile, text) && !m_state.FromText(text))
    {
        std::error_code error;
        fs::rename(kFile, std::string(kFile) + ".damaged", error);
        spdlog::error("[WorldMemory]: {} is damaged, kept as {}.damaged. Starting empty; restore a copy from {} if you have one", kFile, kFile, kBackupFolder);
    }
    spdlog::info("[WorldMemory]: following {}'s saves, {} dead, {} undone, clock {:.3f}", sWorldOwner.c_str(), m_state.Dead().size(), m_state.Undone().size(), m_state.Clock());
}

WorldMemoryService::~WorldMemoryService() noexcept
{
    if (m_dirty)
        Save();
}

void WorldMemoryService::OnRequest(const PacketEvent<WorldMemoryRequest>& acPacket) noexcept
{
    if (sWorldOwner.empty())
        return;

    Player* pPlayer = acPacket.pPlayer;
    const auto& cMessage = acPacket.Packet;
    const bool cIsOwner = IsOwner(pPlayer);
    using Type = WorldMemoryRequest::Type;

    if (cMessage.Kind == Type::Hello)
    {
        m_players.insert(pPlayer->GetId());
        if (cIsOwner)
        {
            m_ownerId = pPlayer->GetId();
            m_refusedNoted = false;
            HandleOwnerClock(cMessage.Clock, true);
        }
        pPlayer->Send(MakeNotify(""));
        return;
    }

    if (!m_players.contains(pPlayer->GetId()))
        return;

    if (cMessage.Kind == Type::Clock)
    {
        if (cIsOwner)
            HandleOwnerClock(cMessage.Clock, false);
        return;
    }

    if (cMessage.Kind != Type::Death || cMessage.Name.size() > kMaxNameLength)
        return;

    WorldMemoryState::Key key;
    if (!ToKey(m_world.ctx().at<ModsComponent>(), cMessage.Id, key))
        return;
    if (!m_state.RecordDeath(key, cMessage.Name.c_str()))
        return;

    spdlog::info("[WorldMemory]: {} died ({} {:X}, seen by {})", cMessage.Name.c_str(), key.first, key.second, pPlayer->GetUsername().c_str());
    Save();
    Broadcast("");
}

void WorldMemoryService::HandleOwnerClock(const float aClock, const bool aNewSession) noexcept
{
    const WorldMemoryState cBefore = m_state;
    const bool cWasPaused = m_state.IsPaused();

    switch (m_state.OwnerClock(aClock, aNewSession))
    {
    case WorldMemoryState::ClockResult::kNormal:
        if (aNewSession && !cBefore.Dead().empty())
            Backup(cBefore, "joined");
        if (cWasPaused)
            spdlog::info("[WorldMemory]: {} is back in this world, remembering again", sWorldOwner.c_str());
        m_dirty = true;
        break;
    case WorldMemoryState::ClockResult::kUnconfirmed:
        spdlog::info("[WorldMemory]: {}'s clock went from {:.3f} to {:.3f}, checking again before undoing anything", sWorldOwner.c_str(), cBefore.Clock(), aClock);
        break;
    case WorldMemoryState::ClockResult::kRolledBack:
    {
        Backup(cBefore, "before-rollback");
        Save();
        const size_t cUndone = cBefore.Dead().size() - m_state.Dead().size();
        spdlog::info("[WorldMemory]: {} loaded an older save ({:.3f}, was {:.3f}): {} death(s) undone", sWorldOwner.c_str(), aClock, cBefore.Clock(), cUndone);
        Broadcast(cUndone ? fmt::format("The world went back to {}'s save. Deaths undone: {}", sWorldOwner.c_str(), cUndone).c_str() : "");
        break;
    }
    case WorldMemoryState::ClockResult::kRefused:
        if (!m_refusedNoted)
        {
            m_refusedNoted = true;
            spdlog::warn("[WorldMemory]: {}'s save ({:.3f}) is from before this world's memory began: paused, nothing undone", sWorldOwner.c_str(), aClock);
            Broadcast("The world owner's save is older than the shared world, so its memory is paused.");
        }
        break;
    }
}

void WorldMemoryService::OnPlayerLeave(const PlayerLeaveEvent& acEvent) noexcept
{
    const uint32_t cId = acEvent.pPlayer->GetId();
    if (!m_players.contains(cId))
        return;
    m_players.erase(cId);
    if (cId != m_ownerId)
        return;
    m_ownerId = 0;
    m_state.OwnerLeft();
    Save();
}

void WorldMemoryService::OnUpdate(const UpdateEvent&) noexcept
{
    if (sWorldOwner.empty())
        return;
    const uint64_t cNow = GameServer::Get()->GetTick();
    if (cNow - m_lastCheck < kCheckInterval)
        return;
    m_lastCheck = cNow;

    CheckRestoreFile();
    if (m_dirty && cNow - m_lastSave >= kClockSaveInterval)
        Save();
}

void WorldMemoryService::CheckRestoreFile() noexcept
{
    std::error_code error;
    if (!fs::exists(kRestoreFile, error))
        return;

    std::string text;
    WorldMemoryState wanted;
    const bool cGood = ReadFile(kRestoreFile, text) && wanted.FromText(text);
    // Out of the way first, so it's never applied twice.
    fs::rename(kRestoreFile, std::string(kRestoreFile) + (cGood ? ".done" : ".damaged"), error);
    if (error)
    {
        spdlog::error("[WorldMemory]: can't move {}, not restoring: {}", kRestoreFile, error.message());
        return;
    }
    if (!cGood)
    {
        spdlog::error("[WorldMemory]: {} isn't a complete memory file, not restoring", kRestoreFile);
        return;
    }

    Backup(m_state, "before-restore");
    m_state.RestoreFrom(wanted);
    Save();
    spdlog::info("[WorldMemory]: restored a backup, {} dead, {} undone", m_state.Dead().size(), m_state.Undone().size());
    Broadcast("The shared world's memory was restored from a backup.");
}

NotifyWorldMemory WorldMemoryService::MakeNotify(const char* acpNote) const noexcept
{
    TiltedPhoques::Map<String, uint32_t> modIds;
    const auto& mods = m_world.ctx().at<ModsComponent>();
    for (const auto* pMods : {&mods.GetStandardMods(), &mods.GetLiteMods()})
        for (const auto& [name, entry] : *pMods)
            modIds[LowerCase(name).c_str()] = entry.id;

    const auto cConvert = [&modIds](const std::vector<WorldMemoryState::Key>& acKeys, Vector<GameId>& aIds)
    {
        for (const auto& [plugin, id] : acKeys)
            if (const auto itor = modIds.find(plugin.c_str()); itor != modIds.end())
                aIds.push_back(GameId(itor->second, id));
    };

    NotifyWorldMemory notify;
    // Another playthrough of the owner's has nothing to do with what this one remembers.
    if (!m_state.IsPaused())
    {
        cConvert(m_state.Dead(), notify.Dead);
        cConvert(m_state.Undone(), notify.Undone);
    }
    notify.Note = acpNote;
    return notify;
}

void WorldMemoryService::Broadcast(const char* acpNote) const noexcept
{
    const NotifyWorldMemory cNotify = MakeNotify(acpNote);
    for (uint32_t id : m_players)
        if (Player* pPlayer = m_world.GetPlayerManager().GetById(id))
            pPlayer->Send(cNotify);
}

void WorldMemoryService::Save() noexcept
{
    m_lastSave = GameServer::Get() ? GameServer::Get()->GetTick() : 0;
    if (!m_state.HasClock())
        return;
    if (WriteFile(kFile, m_state.ToText()))
        m_dirty = false;
    else
        spdlog::error("[WorldMemory]: couldn't write {}", kFile);
}

void WorldMemoryService::Backup(const WorldMemoryState& acState, const char* acpReason) const noexcept
{
    std::error_code error;
    fs::create_directories(kBackupFolder, error);

    char date[32]{};
    const std::time_t cNow = std::time(nullptr);
    if (const std::tm* pTime = std::localtime(&cNow))
        std::strftime(date, sizeof(date), "%Y%m%d-%H%M%S", pTime);
    if (!WriteFile(fs::path(kBackupFolder) / fmt::format("{}-{}.txt", date, acpReason), acState.ToText()))
        spdlog::error("[WorldMemory]: couldn't write a backup");

    // The names start with the date, so the oldest sort first.
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(kBackupFolder, error))
        if (entry.path().extension() == ".txt")
            files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    for (size_t i = 0; i + kMaxBackups < files.size(); ++i)
        fs::remove(files[i], error);
}
